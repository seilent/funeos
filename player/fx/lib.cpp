#include "lib.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <elf.h>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../board/board.h"
#include "mbedtls/sha256.h"

#if defined(__aarch64__) || defined(__arm__)

#ifdef __arm__
extern "C" {
unsigned long long __aeabi_uldivmod(unsigned long long, unsigned long long);
long long __aeabi_ldivmod(long long, long long);
long long __aeabi_f2lz(float);
unsigned __aeabi_uidiv(unsigned, unsigned);
unsigned long long __aeabi_uidivmod(unsigned, unsigned);
int __aeabi_idiv(int, int);
long long __aeabi_idivmod(int, int);
}
#endif

namespace fd {

namespace {

#ifdef __aarch64__
constexpr const char *kDseeName = "DPFDSX", *kVinylName = "Vinyl";
constexpr uint32_t kDcAt[] = {0x10efcc, 0x10f068, 0x10f1e0, 0x10f050};
static_assert(std::string_view(board::kFxSha).substr(0, 16) == "951c4c5606ca1cd1", "kDcAt holds for one library alone");
using Ehdr = Elf64_Ehdr;
using Phdr = Elf64_Phdr;
using Dyn = Elf64_Dyn;
using Sym = Elf64_Sym;
constexpr unsigned kStubMax = 512, kStubWords = 6;
constexpr size_t kWork = 0x40000, kScratch = 0x20000;
#else
constexpr const char *kDseeName = "DSX", *kDcName = "DCPhaseLinearizer", *kVinylName = "RealVinyl";
using Ehdr = Elf32_Ehdr;
using Phdr = Elf32_Phdr;
using Dyn = Elf32_Dyn;
using Sym = Elf32_Sym;
constexpr unsigned kStubMax = 1024, kStubWords = 4;
constexpr size_t kWork = 0x2c39c, kScratch = 0x4000;
constexpr uint32_t kDseeId = 6000, kDcId = 30000;
#endif
constexpr size_t kParam = 0xeaa8, kPage = 4096;
constexpr size_t kDcWork = 0x60, kDcScratch = 0x400;
constexpr size_t kVinylWork = 0xc340, kVinylScratch = 0x14010;
constexpr float kDseeLevel = 0.94406f, kDcLevel = 0.79433f, kVinylLevel = 0.89125f;

uint8_t* base;
size_t span;
const Sym* syms;
const char* strs;
size_t nsyms;
uint32_t* stubs;
unsigned nstubs;
const char* stub_name[kStubMax];
uintptr_t guard_word, no_file;

struct Calls {
    int (*init)(void*, void*, size_t, void*, size_t);
    int (*set)(void*, void*, size_t, int);
    int (*exec)(void*, void*);
    int (*reset)(void*);
};
int (*do_delay)(void*, int);

bool refuse(const char* what)
{
    fprintf(stderr, "funeos-fx: %s\n", what);
    return false;
}

[[noreturn]] void trapped(unsigned n)
{
    fprintf(stderr, "funeos-fx: the library called %s\n", n < nstubs ? stub_name[n] : "?");
    _exit(103);
}

[[noreturn]] void guard_fail()
{
    fprintf(stderr, "funeos-fx: the library wrote over its stack\n");
    _exit(104);
}

int no_print(void*, const char*, ...) { return 0; }
size_t no_write(const void*, size_t, size_t, void*) { return 0; }

template <typename F>
void* at(F* f)
{
    return reinterpret_cast<void*>(f);
}

void* bound(const char* n)
{
    static const struct {
        const char* n;
        void* p;
    } t[] = {
        {"memcpy", at(memcpy)},
        {"memmove", at(memmove)},
        {"memset", at(memset)},
        {"memcmp", at(memcmp)},
        {"powf", at(powf)},
        {"pow", at(static_cast<double (*)(double, double)>(pow))},
        {"expf", at(expf)},
        {"exp", at(static_cast<double (*)(double)>(exp))},
        {"logf", at(logf)},
        {"log10f", at(log10f)},
        {"log10", at(static_cast<double (*)(double)>(log10))},
        {"sqrtf", at(sqrtf)},
        {"sqrt", at(static_cast<double (*)(double)>(sqrt))},
        {"sinf", at(sinf)},
        {"cosf", at(cosf)},
        {"sin", at(static_cast<double (*)(double)>(sin))},
        {"cos", at(static_cast<double (*)(double)>(cos))},
        {"tan", at(static_cast<double (*)(double)>(tan))},
        {"tanf", at(tanf)},
        {"sincos", at(sincos)},
        {"floorf", at(floorf)},
        {"floor", at(static_cast<double (*)(double)>(floor))},
        {"ceilf", at(ceilf)},
#ifdef __arm__
        {"__aeabi_uldivmod", at(__aeabi_uldivmod)},
        {"__aeabi_ldivmod", at(__aeabi_ldivmod)},
        {"__aeabi_f2lz", at(__aeabi_f2lz)},
        {"__aeabi_uidiv", at(__aeabi_uidiv)},
        {"__aeabi_uidivmod", at(__aeabi_uidivmod)},
        {"__aeabi_idiv", at(__aeabi_idiv)},
        {"__aeabi_idivmod", at(__aeabi_idivmod)},
#endif
        {"fprintf", at(no_print)},
        {"fwrite", at(no_write)},
        {"stdout", &no_file},
        {"stderr", &no_file},
        {"__stack_chk_fail", at(guard_fail)},
        {"__stack_chk_guard", &guard_word},
    };
    for (const auto& e : t)
        if (!strcmp(e.n, n))
            return e.p;
    for (unsigned i = 0; i < nstubs; i++)
        if (!strcmp(stub_name[i], n))
            return stubs + i * kStubWords;
    if (nstubs == kStubMax)
        return nullptr;
    uint32_t* p = stubs + nstubs * kStubWords;
    auto to = reinterpret_cast<uintptr_t>(trapped);
#ifdef __aarch64__
    p[0] = 0x52800000u | (nstubs << 5);
    p[1] = 0x58000070u;
    p[2] = 0xd61f0200u;
    p[3] = 0xd503201fu;
    memcpy(p + 4, &to, sizeof to);
#else
    p[0] = 0xe59f0000u;
    p[1] = 0xe59ff000u;
    p[2] = nstubs;
    p[3] = (uint32_t)to;
#endif
    stub_name[nstubs++] = n;
    return p;
}

bool inside(uint64_t off, uint64_t n) { return off <= span && n <= span - off; }

bool place(uint64_t off, uint32_t type, uint32_t sy, int64_t add, bool has_add)
{
    if (!inside(off, sizeof(uintptr_t)) || off % sizeof(uintptr_t) || sy >= nsyms)
        return refuse("a relocation lies outside the library");
    auto* w = reinterpret_cast<uintptr_t*>(base + off);
#ifdef __aarch64__
    constexpr uint32_t kRel = R_AARCH64_RELATIVE, kGot = R_AARCH64_GLOB_DAT, kJump = R_AARCH64_JUMP_SLOT,
                       kAbs = R_AARCH64_ABS64;
#else
    constexpr uint32_t kRel = R_ARM_RELATIVE, kGot = R_ARM_GLOB_DAT, kJump = R_ARM_JUMP_SLOT, kAbs = R_ARM_ABS32;
    if (type == R_ARM_TLS_DTPMOD32)
        return true;
#endif
    uintptr_t more = has_add ? (uintptr_t)add : type == kRel || type == kAbs ? *w : 0;
    if (type == kRel) {
        *w = reinterpret_cast<uintptr_t>(base) + more;
        return true;
    }
    if (type != kGot && type != kJump && type != kAbs)
        return refuse("a relocation of an unknown type");
    const Sym& s = syms[sy];
    void* v = s.st_shndx ? base + s.st_value : bound(strs + s.st_name);
    if (!v)
        return refuse("more outside names than room");
    *w = reinterpret_cast<uintptr_t>(v) + more;
    return true;
}

#ifdef __aarch64__
int64_t leb(const uint8_t*& p, const uint8_t* end)
{
    uint64_t r = 0;
    unsigned s = 0;
    uint8_t b = 0;
    do {
        if (p == end)
            return 0;
        b = *p++;
        if (s < 64)
            r |= (uint64_t)(b & 0x7f) << s;
        s += 7;
    } while (b & 0x80);
    if (s < 64 && (b & 0x40))
        r |= ~0ull << s;
    return (int64_t)r;
}

bool packed(uint64_t from, uint64_t size)
{
    if (size < 4 || !inside(from, size) || memcmp(base + from, "APS2", 4))
        return refuse("its packed relocations are of another form");
    const uint8_t *p = base + from + 4, *end = base + from + size;
    int64_t left = leb(p, end), off = leb(p, end), add = 0, info = 0;
    while (left > 0 && p < end) {
        int64_t n = leb(p, end), fl = leb(p, end), step = 0;
        bool by_info = fl & 1, by_step = fl & 2, by_add = fl & 4, has_add = fl & 8;
        if (n <= 0 || n > left)
            return refuse("its packed relocations do not add up");
        if (by_step)
            step = leb(p, end);
        if (by_info)
            info = leb(p, end);
        if (has_add && by_add)
            add += leb(p, end);
        if (!has_add)
            add = 0;
        for (int64_t i = 0; i < n; i++) {
            off += by_step ? step : leb(p, end);
            if (!by_info)
                info = leb(p, end);
            if (has_add && !by_add)
                add += leb(p, end);
            if (!place((uint64_t)off, (uint32_t)info, (uint32_t)((uint64_t)info >> 32), add, true))
                return false;
        }
        left -= n;
    }
    return left == 0 || refuse("its packed relocations end early");
}

using Rel = Elf64_Rela;
constexpr auto kTagRel = DT_RELA, kTagRelSize = DT_RELASZ;
#else
using Rel = Elf32_Rel;
constexpr auto kTagRel = DT_REL, kTagRelSize = DT_RELSZ;
#endif

bool table(uint64_t from, uint64_t size)
{
    if (!inside(from, size))
        return refuse("a relocation table lies outside the library");
    auto* r = reinterpret_cast<const Rel*>(base + from);
    for (size_t i = 0; i < size / sizeof(Rel); i++) {
#ifdef __aarch64__
        bool ok = place(r[i].r_offset, (uint32_t)r[i].r_info, (uint32_t)(r[i].r_info >> 32), r[i].r_addend, true);
#else
        bool ok = place(r[i].r_offset, r[i].r_info & 0xff, r[i].r_info >> 8, 0, false);
#endif
        if (!ok)
            return false;
    }
    return true;
}

template <typename F>
bool find(const char* n, F*& f)
{
    for (size_t i = 0; i < nsyms; i++)
        if (syms[i].st_shndx && !strcmp(strs + syms[i].st_name, n)) {
            f = reinterpret_cast<F*>(base + syms[i].st_value);
            return true;
        }
    fprintf(stderr, "funeos-fx: no %s in the library\n", n);
    return false;
}

bool find_calls(const char* x, Calls& c)
{
    std::string n(x);
    return find(("EffectInit" + n).c_str(), c.init) && find(("EffectSetParam" + n).c_str(), c.set) &&
           find(("EffectExecute" + n).c_str(), c.exec) && find(("EffectReset" + n).c_str(), c.reset);
}

bool find_dc(Calls& c)
{
#ifdef __aarch64__
    for (uint32_t a : kDcAt)
        if (!inside(a, 4))
            return refuse("the dc phase calls lie outside the library");
    c.init = reinterpret_cast<decltype(c.init)>(base + kDcAt[0]);
    c.set = reinterpret_cast<decltype(c.set)>(base + kDcAt[1]);
    c.exec = reinterpret_cast<decltype(c.exec)>(base + kDcAt[2]);
    c.reset = reinterpret_cast<decltype(c.reset)>(base + kDcAt[3]);
    return true;
#else
    return find_calls(kDcName, c);
#endif
}

bool same_file(const uint8_t* f, size_t n)
{
    uint8_t h[32];
    char hex[65];
    if (mbedtls_sha256(f, n, h, 0) != 0)
        return refuse("the library was not hashed");
    for (int i = 0; i < 32; i++)
        snprintf(hex + i * 2, 3, "%02x", h[i]);
    if (!strcmp(hex, board::kFxSha))
        return true;
    fprintf(stderr, "funeos-fx: the library is sha256 %s, not %s\n", hex, board::kFxSha);
    return false;
}

bool load(const uint8_t* f, size_t n)
{
    auto* eh = reinterpret_cast<const Ehdr*>(f);
    if (n < sizeof(Ehdr) || eh->e_phoff > n || eh->e_phnum > (n - eh->e_phoff) / sizeof(Phdr))
        return refuse("the library has no load table");
    auto* ph = reinterpret_cast<const Phdr*>(f + eh->e_phoff);
    uint64_t hi = 0, dy_at = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_DYNAMIC)
            dy_at = ph[i].p_vaddr;
        if (ph[i].p_type != PT_LOAD)
            continue;
        if (ph[i].p_offset > n || ph[i].p_filesz > n - ph[i].p_offset || ph[i].p_filesz > ph[i].p_memsz)
            return refuse("a part of the library lies outside its file");
        hi = std::max<uint64_t>(hi, (uint64_t)ph[i].p_vaddr + ph[i].p_memsz);
    }
    span = (size_t)((hi + kPage - 1) & ~(uint64_t)(kPage - 1));
    size_t room = (kStubMax * kStubWords * 4 + kPage - 1) & ~(kPage - 1);
    void* b = mmap(nullptr, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    void* s = mmap(nullptr, room, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (b == MAP_FAILED || s == MAP_FAILED)
        return refuse("no memory for the library");
    base = static_cast<uint8_t*>(b);
    stubs = static_cast<uint32_t*>(s);
    for (int i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_LOAD)
            memcpy(base + ph[i].p_vaddr, f + ph[i].p_offset, ph[i].p_filesz);
    uint64_t rel = 0, rel_n = 0, jump = 0, jump_n = 0, sy = 0, st = 0;
#ifdef __aarch64__
    uint64_t pack = 0, pack_n = 0;
#endif
    if (!dy_at || !inside(dy_at, sizeof(Dyn)))
        return refuse("the library has no dynamic table");
    for (auto* d = reinterpret_cast<const Dyn*>(base + dy_at); d->d_tag; d++)
        switch (d->d_tag) {
        case DT_SYMTAB: sy = d->d_un.d_ptr; break;
        case DT_STRTAB: st = d->d_un.d_ptr; break;
        case DT_JMPREL: jump = d->d_un.d_ptr; break;
        case DT_PLTRELSZ: jump_n = d->d_un.d_val; break;
        case kTagRel: rel = d->d_un.d_ptr; break;
        case kTagRelSize: rel_n = d->d_un.d_val; break;
#ifdef __aarch64__
        case 0x60000011: pack = d->d_un.d_ptr; break;
        case 0x60000012: pack_n = d->d_un.d_val; break;
#endif
        }
    if (!sy || st <= sy || !inside(st, 1) || !jump)
        return refuse("the library has no name table");
    syms = reinterpret_cast<const Sym*>(base + sy);
    strs = reinterpret_cast<const char*>(base + st);
    nsyms = (size_t)(st - sy) / sizeof(Sym);
#ifdef __aarch64__
    if (pack && !packed(pack, pack_n))
        return false;
#endif
    if ((rel && !table(rel, rel_n)) || !table(jump, jump_n))
        return false;
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD || !(ph[i].p_flags & PF_X))
            continue;
        uint64_t a = ph[i].p_vaddr & ~(uint64_t)(kPage - 1);
        uint64_t z = ((uint64_t)ph[i].p_vaddr + ph[i].p_memsz + kPage - 1) & ~(uint64_t)(kPage - 1);
        auto* c = reinterpret_cast<char*>(base);
        __builtin___clear_cache(c + a, c + z);
        if (mprotect(base + a, (size_t)(z - a), PROT_READ | PROT_EXEC) != 0)
            return refuse("the library was not made runnable");
    }
    auto* c = reinterpret_cast<char*>(stubs);
    __builtin___clear_cache(c, c + room);
    return mprotect(stubs, room, PROT_READ | PROT_EXEC) == 0 || refuse("its outside calls were not made runnable");
}

#ifdef __aarch64__
__thread uint64_t tls_pad[16] = {1};

bool guard_ready()
{
    uintptr_t tp;
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    auto lo = reinterpret_cast<uintptr_t>(tls_pad), hi = reinterpret_cast<uintptr_t>(tls_pad + 16);
    if (tp + 0x28 < lo || tp + 0x30 > hi)
        return refuse("its stack guard has no place");
    memcpy(&guard_word, reinterpret_cast<const void*>(tp + 0x28), sizeof guard_word);
    return true;
}

struct Handle {
    void *work, *scratch;
};

struct Block {
    uint32_t version, header;
    float* in[24];
    float* out[24];
    uint32_t channels, frames, bits, valid, zero, form, layout, rate, map0, map1;
    uint32_t role[24];
    uint32_t tail[32];
};
static_assert(offsetof(Block, in) == 8 && offsetof(Block, out) == 200 && offsetof(Block, channels) == 0x188 &&
                  offsetof(Block, rate) == 0x1a4 && offsetof(Block, map0) == 0x1a8,
              "the library's block");
#else
bool guard_ready()
{
    guard_word = 0x5a17c300u;
    return true;
}

struct Handle {
    uint32_t id;
    void *work, *scratch;
};

struct Block {
    float* in[10];
    float* out[10];
    uint16_t channels, bytes, zero, frames;
    uint8_t bits, valid, zero2, form, layout, pad[3];
    int32_t rate;
    uint32_t tail[16];
};
static_assert(offsetof(Block, out) == 0x28 && offsetof(Block, channels) == 0x50 && offsetof(Block, frames) == 0x56 &&
                  offsetof(Block, form) == 0x5b && offsetof(Block, rate) == 0x60,
              "the library's block");
#endif

alignas(64) uint8_t dsee_work[(kWork + 63) & ~(size_t)63], dsee_scratch[kScratch];
alignas(64) uint8_t dc_work[kDcWork], dc_scratch[kDcScratch];
alignas(64) uint8_t vinyl_work[kVinylWork], vinyl_scratch[kVinylScratch + 16];
alignas(64) uint32_t dsee_param[(kParam + 3) / 4], dc_param[4], vinyl_param[kFxVinylWords];

struct Part {
    const char* name;
    uint32_t id;
    uint8_t* work;
    size_t work_n;
    uint8_t* scratch;
    size_t scratch_n, scratch_room;
    Calls c{};
    Handle h{};
    bool on = false;
};
#ifdef __aarch64__
constexpr uint32_t kDseeId = 0, kDcId = 0;
#endif
Part dsee{"dsee hx", kDseeId, dsee_work, kWork, dsee_scratch, kScratch, kScratch};
Part dc{"dc phase", kDcId, dc_work, kDcWork, dc_scratch, kDcScratch, kDcScratch};
Part vinyl{"vinyl", 0, vinyl_work, kVinylWork, vinyl_scratch, kVinylScratch, kVinylScratch + 16};

int said(const Part& p, const char* step, int e)
{
    int16_t s = (int16_t)e;
    if (s)
        fprintf(stderr, "funeos-fx: %s answered %d to its %s\n", p.name, s, step);
    return s;
}

int begin(Part& p, void* param, size_t n)
{
    memset(p.work, 0, p.work_n);
    memset(p.scratch, 0, p.scratch_room);
    p.h = Handle{};
#ifdef __arm__
    p.h.id = p.id;
#endif
    int e = said(p, "start", p.c.init(&p.h, p.work, p.work_n, p.scratch, p.scratch_n));
    return e ? e : said(p, "settings", p.c.set(&p.h, param, n, 1));
}

void scale(float* p, float by)
{
    for (uint32_t i = 0; i < kFxBlock * 2; i++)
        p[i] *= by;
}

int exec(Part& p, const float* in, float* out, uint32_t rate)
{
    Block block{};
#ifdef __aarch64__
    alignas(64) static float left[2][kFxBlock], right[2][kFxBlock];
    for (uint32_t i = 0; i < kFxBlock; i++) {
        left[0][i] = in[i * 2];
        right[0][i] = in[i * 2 + 1];
    }
    block.version = 1;
    block.header = 24;
    block.in[0] = left[0];
    block.in[1] = right[0];
    block.out[0] = left[1];
    block.out[1] = right[1];
    block.channels = 2;
    block.frames = kFxBlock;
    block.bits = block.valid = 32;
    block.form = 1;
    block.rate = rate;
    block.map0 = 3;
    block.map1 = 4;
    for (uint32_t& r : block.role)
        r = 1;
    if (int e = said(p, "block", p.c.exec(&p.h, &block)))
        return e;
    for (uint32_t i = 0; i < kFxBlock; i++) {
        out[i * 2] = left[1][i];
        out[i * 2 + 1] = right[1][i];
    }
    return 0;
#else
    block.in[0] = const_cast<float*>(in);
    block.out[0] = out;
    block.channels = 2;
    block.bytes = kFxBlock * 4;
    block.frames = kFxBlock;
    block.bits = block.valid = 32;
    block.form = block.layout = 1;
    block.rate = (int32_t)rate;
    return said(p, "block", p.c.exec(&p.h, &block));
#endif
}

}

bool fx_lib_open(int fd)
{
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
        return refuse("no library file");
    size_t n = (size_t)st.st_size;
    void* f = mmap(nullptr, n, PROT_READ, MAP_PRIVATE, fd, 0);
    if (f == MAP_FAILED)
        return refuse("the library was not mapped");
    auto* b = static_cast<const uint8_t*>(f);
    bool ok = same_file(b, n) && guard_ready() && load(b, n) && find_calls(kDseeName, dsee.c) &&
              find((std::string("EffectGetDelaySize") + kDseeName).c_str(), do_delay) && find_dc(dc.c) &&
              find_calls(kVinylName, vinyl.c);
    munmap(f, n);
    return ok;
}

int fx_set(const FxArea& a, const FxAsk& q, uint32_t& delay)
{
    delay = 0;
    dsee.on = dc.on = vinyl.on = false;
    if (q.dsee) {
        bool known = q.codec >= 0;
        uint32_t* p = dsee_param;
        memset(p, 0, sizeof dsee_param);
        p[0] = 3;
        p[1] = 2;
        p[2] = p[3] = q.rate;
        p[4] = known ? (uint32_t)q.codec : ~0u;
        p[5] = known ? q.rate : ~0u;
        p[6] = known ? 0 : ~0u;
        p[7] = known ? (uint32_t)q.kbps : ~0u;
        p[8] = a.words[0];
        p[9] = a.words[1];
        p[10] = a.words[2];
        p[12] = a.words[3];
        p[13] = a.words[4];
        static_assert(18 * 4 + kFxTable == kParam, "the table ends the parameters");
        memcpy(p + 18, a.table, kFxTable);
        if (int e = begin(dsee, p, kParam))
            return e;
        int d = do_delay(&dsee.h, (int)kFxBlock);
        if (d < 0 || d > (int)q.rate)
            return -1;
        if (int e = said(dsee, "reset", dsee.c.reset(&dsee.h)))
            return e;
        delay = d ? (uint32_t)d - 1 : 0;
        dsee.on = delay != 0;
    }
    if (q.dc) {
        uint32_t shelf = q.dc <= kFxDcTypes / 2 ? 2 : 3;
        dc_param[0] = q.rate;
        dc_param[1] = (q.dc - 1) % (kFxDcTypes / 2) + 1;
        dc_param[2] = dc_param[3] = shelf;
        if (int e = begin(dc, dc_param, sizeof dc_param))
            return e;
        if (int e = said(dc, "reset", dc.c.reset(&dc.h)))
            return e;
        dc.on = true;
    }
    if (q.vinyl) {
        memcpy(vinyl_param, a.vinyl, sizeof vinyl_param);
        if (int e = begin(vinyl, vinyl_param, sizeof vinyl_param))
            return e;
        if (int e = said(vinyl, "reset", vinyl.c.reset(&vinyl.h)))
            return e;
        vinyl.on = true;
    }
    return 0;
}

int fx_run(const float* in, float* out, uint32_t rate)
{
    if (!dsee.on)
        memcpy(out, in, kFxBlock * 8);
    else if (int e = exec(dsee, in, out, rate))
        return e;
    if (dsee.on || dc.on)
        scale(out, (dsee.on ? kDseeLevel : 1.0f) * (dc.on ? kDcLevel : 1.0f));
    if (dc.on)
        if (int e = exec(dc, out, out, rate))
            return e;
    if (vinyl.on) {
        if (int e = exec(vinyl, out, out, rate))
            return e;
        scale(out, kVinylLevel);
    }
    return 0;
}

}

#else

namespace fd {

bool fx_lib_open(int)
{
    fprintf(stderr, "funeos-fx: no library runs on this machine\n");
    return false;
}

int fx_set(const FxArea&, const FxAsk&, uint32_t&) { return -1; }
int fx_run(const float*, float*, uint32_t) { return -1; }

}

#endif
