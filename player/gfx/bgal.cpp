#include "bgal.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <drm/drm.h>
#include <elf.h>
#include <fenv.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <sys/auxv.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/crash.h"

namespace bgal {

namespace {

char g_err[256];

bool g_dbg = false;
void (*g_log)(const char* line, size_t n) = nullptr;
std::atomic<const char*> g_at{"up"};
std::atomic<uint32_t> g_at_id{0};

int vemit(const char* pre, const char* fmt, va_list ap)
{
    char s[kLineMax];
    size_t p = g_log ? sizeof "v: " - 1 : 0;
    memcpy(s, "v: ", p);
    size_t q = std::min(strlen(pre), sizeof s - 2 - p);
    memcpy(s + p, pre, q);
    p += q;
    int n = vsnprintf(s + p, sizeof s - p - 1, fmt, ap);
    if (n < 0)
        return n;
    size_t len = std::min(p + (size_t)n, sizeof s - 2);
    if (len > p && s[len - 1] == '\n')
        len--;
    if (g_log)
        std::replace(s, s + len, '\n', ' ');
    s[len] = '\n';
    if (g_log)
        g_log(s, len + 1);
    else
        fwrite(s, 1, len + 1, stderr);
    return n;
}

int emit(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vemit("", fmt, ap);
    va_end(ap);
    return n;
}

void dbg(const char* fmt, ...)
{
    if (!g_dbg)
        return;
    va_list ap;
    va_start(ap, fmt);
    vemit("", fmt, ap);
    va_end(ap);
}

void set_err(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_err, sizeof g_err, fmt, ap);
    va_end(ap);
}

constexpr uint32_t kDtAndroidRela = 0x60000011;
constexpr uint32_t kDtAndroidRelaSz = 0x60000012;
constexpr uint32_t kDtRelrSz = 35;
constexpr uint32_t kDtRelr = 36;
constexpr uint32_t kDtRelrEnt = 37;
constexpr uint32_t kDtAndroidRelr = 0x6fffe000;
constexpr uint32_t kDtAndroidRelrSz = 0x6fffe001;
constexpr uint32_t kDtAndroidRelrEnt = 0x6fffe003;

using InitFn = void (*)(int, char**, char**);

struct Image {
    uint8_t* base = nullptr;
    uint8_t* low = nullptr;
    size_t span = 0;
    Elf64_Sym* sym = nullptr;
    const char* str = nullptr;
    size_t sym_count = 0;
    char name[64] = {};
    InitFn dt_init = nullptr;
    InitFn* init = nullptr;
    size_t init_count = 0;
};

constexpr int kMaxImages = 8;
Image g_img[kMaxImages];
int g_count = 0;
int g_inited = 0;

void* find_export(const Image& im, const char* name)
{
    for (size_t i = 0; i < im.sym_count; i++) {
        const Elf64_Sym& s = im.sym[i];
        if (s.st_shndx == SHN_UNDEF)
            continue;
        if (strcmp(im.str + s.st_name, name) == 0)
            return im.base + s.st_value;
    }
    return nullptr;
}

void* shim_lookup(const char* name);

void* find_any(const char* name)
{
    for (int i = 0; i < g_count; i++)
        if (void* p = find_export(g_img[i], name))
            return p;
    return nullptr;
}

const char* base_name(const char* path)
{
    const char* s = strrchr(path, '/');
    return s ? s + 1 : path;
}

Image* find_image(const char* path)
{
    for (int i = 0; i < g_count; i++)
        if (strcmp(g_img[i].name, base_name(path)) == 0)
            return &g_img[i];
    return nullptr;
}

void* resolve(const char* name)
{
    if (void* p = find_any(name))
        return p;
    if (void* p = board_shim_lookup(name))
        return p;
    return shim_lookup(name);
}

int64_t sleb128(const uint8_t*& p)
{
    int64_t r = 0;
    int s = 0;
    uint8_t b;
    do {
        b = *p++;
        r |= (int64_t)(b & 0x7f) << s;
        s += 7;
    } while (b & 0x80);
    if (s < 64 && (b & 0x40))
        r |= (int64_t)(~0ull << s);
    return r;
}

bool apply_rela(const Image& im, const Elf64_Rela* r, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        uint64_t* where = (uint64_t*)(im.base + r[i].r_offset);
        uint32_t type = ELF64_R_TYPE(r[i].r_info);
        uint32_t symx = ELF64_R_SYM(r[i].r_info);
        switch (type) {
        case R_AARCH64_RELATIVE:
            *where = (uint64_t)im.base + r[i].r_addend;
            break;
        case R_AARCH64_GLOB_DAT:
        case R_AARCH64_JUMP_SLOT:
        case R_AARCH64_ABS64: {
            const char* nm = im.str + im.sym[symx].st_name;
            void* v = im.sym[symx].st_shndx != SHN_UNDEF ? im.base + im.sym[symx].st_value : resolve(nm);
            if (!v) {
                set_err("%s: unresolved %s", im.name, nm);
                return false;
            }
            *where = (uint64_t)v + r[i].r_addend;
            break;
        }
        default:
            set_err("%s: reloc type %u", im.name, type);
            return false;
        }
    }
    return true;
}

bool apply_packed(const Image& im, const uint8_t* p, size_t sz, uint64_t relacount)
{
    const uint8_t* end = p + sz;
    if (sz < 4 || memcmp(p, "APS2", 4) != 0) {
        set_err("%s: bad APS2 magic", im.name);
        return false;
    }
    p += 4;
    int64_t total = sleb128(p);
    int64_t offset = sleb128(p);
    int64_t addend = 0;
    int64_t done = 0;
    while (done < total && p < end) {
        int64_t group_size = sleb128(p);
        int64_t group_flags = sleb128(p);
        bool by_info = group_flags & 1;
        bool by_offset = group_flags & 2;
        bool by_addend = group_flags & 4;
        bool has_addend = group_flags & 8;
        int64_t group_offset_delta = by_offset ? sleb128(p) : 0;
        int64_t group_info = by_info ? sleb128(p) : 0;
        if (has_addend && by_addend)
            addend += sleb128(p);
        for (int64_t i = 0; i < group_size; i++) {
            offset += by_offset ? group_offset_delta : sleb128(p);
            int64_t info = by_info ? group_info : sleb128(p);
            if (has_addend) {
                if (!by_addend)
                    addend += sleb128(p);
            } else {
                addend = 0;
            }
            Elf64_Rela rr;
            rr.r_offset = offset;
            rr.r_info = info;
            rr.r_addend = addend;
            if (!apply_rela(im, &rr, 1))
                return false;
        }
        done += group_size;
    }
    if (done != total || done < (int64_t)relacount) {
        set_err("%s: APS2 applied %lld total %lld relacount %llu", im.name, (long long)done, (long long)total,
                (unsigned long long)relacount);
        return false;
    }
    return true;
}

bool relr_word(const Image& im, uint64_t at, uint64_t lo, uint64_t hi)
{
    if ((at & 7) || at < lo || at > hi - 8) {
        set_err("%s: relr target %llx outside the image", im.name, (unsigned long long)at);
        return false;
    }
    *(uint64_t*)(im.base + at) += (uint64_t)im.base;
    return true;
}

bool apply_relr(const Image& im, const uint64_t* r, size_t n, uint64_t lo, uint64_t hi, size_t& done)
{
    uint64_t at = 0;
    bool started = false;
    for (size_t i = 0; i < n; i++) {
        uint64_t e = r[i];
        if (!(e & 1)) {
            if (!relr_word(im, e, lo, hi))
                return false;
            done++;
            at = e + 8;
            started = true;
            continue;
        }
        if (!started) {
            set_err("%s: relr bitmap before its first address", im.name);
            return false;
        }
        for (int b = 1; b < 64; b++)
            if ((e >> b) & 1) {
                if (!relr_word(im, at + (uint64_t)(b - 1) * 8, lo, hi))
                    return false;
                done++;
            }
        at += 63 * 8;
    }
    return true;
}

constexpr int kMaxText = 4;

bool no_init(InitFn f) { return !f || (uintptr_t)f == (uintptr_t)-1; }

bool in_text(const Image& im, InitFn f, const uint64_t* xlo, const uint64_t* xhi, int nx)
{
    uint64_t off = (uint64_t)((uintptr_t)f - (uintptr_t)im.base);
    for (int i = 0; i < nx; i++)
        if (off >= xlo[i] && off < xhi[i])
            return true;
    return false;
}

bool init_ok(const Image& im, uint64_t lo, uint64_t hi, const uint64_t* xlo, const uint64_t* xhi, int nx)
{
    if (!no_init(im.dt_init) && !in_text(im, im.dt_init, xlo, xhi, nx)) {
        set_err("%s: DT_INIT outside its text", im.name);
        return false;
    }
    if (im.init_count && !im.init) {
        set_err("%s: DT_INIT_ARRAYSZ without DT_INIT_ARRAY", im.name);
        return false;
    }
    if (!im.init)
        return true;
    uint64_t off = (uint64_t)((uint8_t*)im.init - im.base);
    if (off < lo || off > hi || (off & 7) || im.init_count > (hi - off) / sizeof(InitFn)) {
        set_err("%s: init array outside the image", im.name);
        return false;
    }
    for (size_t k = 0; k < im.init_count; k++)
        if (!no_init(im.init[k]) && !in_text(im, im.init[k], xlo, xhi, nx)) {
            set_err("%s: init array %zu outside its text", im.name, k);
            return false;
        }
    return true;
}

bool hash_count(Image& im, const uint32_t* sysv, const uint32_t* h, uint64_t lo, uint64_t hi)
{
    if (sysv) {
        uint64_t at = (uint64_t)((const uint8_t*)sysv - im.base);
        if ((at & 3) || at < lo || at > hi - 8) {
            set_err("%s: hash outside the image", im.name);
            return false;
        }
        im.sym_count = sysv[1];
        return true;
    }
    if (!h) {
        set_err("%s: no DT_HASH or DT_GNU_HASH", im.name);
        return false;
    }
    uint64_t at = (uint64_t)((const uint8_t*)h - im.base);
    if ((at & 3) || at < lo || at > hi - 16) {
        set_err("%s: gnu hash outside the image", im.name);
        return false;
    }
    uint32_t nbucket = h[0], symoffset = h[1], bloom = h[2];
    uint64_t chain = at + 16 + (uint64_t)bloom * 8 + (uint64_t)nbucket * 4;
    if (chain > hi) {
        set_err("%s: gnu hash buckets outside the image", im.name);
        return false;
    }
    const uint32_t* bucket = h + 4 + (size_t)bloom * 2;
    uint32_t last = 0;
    for (uint32_t i = 0; i < nbucket; i++)
        last = std::max(last, bucket[i]);
    if (last < symoffset) {
        im.sym_count = symoffset;
        return true;
    }
    for (uint64_t c = chain + (uint64_t)(last - symoffset) * 4;; c += 4, last++) {
        if (c > hi - 4) {
            set_err("%s: gnu hash chain outside the image", im.name);
            return false;
        }
        if (*(const uint32_t*)(im.base + c) & 1)
            break;
    }
    im.sym_count = (size_t)last + 1;
    return true;
}

bool seg_protect(const Image& im, const Elf64_Phdr& p, uint64_t lo, uint64_t hi, int prot, const char* what)
{
    if (p.p_vaddr < lo || p.p_vaddr > hi || p.p_memsz > hi - p.p_vaddr) {
        set_err("%s: %s outside the image", im.name, what);
        return false;
    }
    uint64_t s = p.p_vaddr & ~0xfffull;
    uint64_t e = (p.p_vaddr + p.p_memsz + 0xfff) & ~0xfffull;
    if (e > s && mprotect(im.base + s, e - s, prot) != 0) {
        set_err("%s: %s mprotect: %s", im.name, what, strerror(errno));
        return false;
    }
    return true;
}

bool map_image(const char* path, Image& im)
{
    snprintf(im.name, sizeof im.name, "%s", base_name(path));
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        set_err("open %s", path);
        return false;
    }
    struct stat st;
    fstat(fd, &st);
    uint8_t* hdrmap = (uint8_t*)mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (hdrmap == MAP_FAILED) {
        set_err("mmap hdr %s", path);
        close(fd);
        return false;
    }
    const Elf64_Ehdr* eh = (const Elf64_Ehdr*)hdrmap;
    const Elf64_Phdr* ph = (const Elf64_Phdr*)(hdrmap + eh->e_phoff);

    uint64_t lo = ~0ull, hi = 0;
    uint64_t xlo[kMaxText] = {}, xhi[kMaxText] = {};
    int nx = 0;
    for (int i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_LOAD) {
            lo = std::min<uint64_t>(lo, ph[i].p_vaddr & ~0xfffull);
            hi = std::max<uint64_t>(hi, (ph[i].p_vaddr + ph[i].p_memsz + 0xfff) & ~0xfffull);
            if ((ph[i].p_flags & PF_X) && nx < kMaxText) {
                xlo[nx] = ph[i].p_vaddr;
                xhi[nx++] = ph[i].p_vaddr + ph[i].p_memsz;
            }
        }
    im.span = hi - lo;
    uint8_t* region = (uint8_t*)mmap(nullptr, im.span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (region == MAP_FAILED) {
        set_err("reserve %s", path);
        munmap(hdrmap, st.st_size);
        close(fd);
        return false;
    }
    im.base = region - lo;
    im.low = region;

    for (int i = 0; i < eh->e_phnum; i++) {
        const Elf64_Phdr& p = ph[i];
        if (p.p_type != PT_LOAD)
            continue;
        uint64_t vstart = p.p_vaddr & ~0xfffull;
        uint64_t foff = p.p_offset & ~0xfffull;
        uint64_t fend = p.p_offset + p.p_filesz;
        uint64_t file_pages_end = (fend + 0xfff) & ~0xfffull;
        int prot = (p.p_flags & PF_R ? PROT_READ : 0) | (p.p_flags & PF_W ? PROT_WRITE : 0) |
            (p.p_flags & PF_X ? PROT_EXEC : 0);
        void* seg = mmap(im.base + vstart, file_pages_end - foff, prot | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, fd, foff);
        if (seg == MAP_FAILED) {
            set_err("map seg %s", path);
            munmap(region, im.span);
            munmap(hdrmap, st.st_size);
            close(fd);
            return false;
        }
        uint64_t bss = p.p_vaddr + p.p_filesz;
        uint64_t bss_end = p.p_vaddr + p.p_memsz;
        uint64_t page_fill_end = (bss + 0xfff) & ~0xfffull;
        if (bss_end > bss)
            memset(im.base + bss, 0, std::min(page_fill_end, bss_end) - bss);
        if (bss_end > page_fill_end)
            mmap(im.base + page_fill_end, bss_end - page_fill_end, prot | PROT_WRITE,
                 MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1, 0);
    }

    const Elf64_Dyn* dyn = nullptr;
    for (int i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_DYNAMIC)
            dyn = (const Elf64_Dyn*)(im.base + ph[i].p_vaddr);

    const Elf64_Rela* jmprel = nullptr;
    size_t pltrelsz = 0;
    const Elf64_Rela* rela = nullptr;
    size_t relasz = 0;
    const uint8_t* android = nullptr;
    size_t androidsz = 0;
    uint64_t relacount = 0;
    const uint64_t* relr = nullptr;
    size_t relrsz = 0;
    size_t relrent = 0;
    const uint32_t* sysvhash = nullptr;
    const uint32_t* gnuhash = nullptr;
    for (const Elf64_Dyn* d = dyn; d && d->d_tag != DT_NULL; d++) {
        switch (d->d_tag) {
        case DT_SYMTAB: im.sym = (Elf64_Sym*)(im.base + d->d_un.d_ptr); break;
        case DT_STRTAB: im.str = (const char*)(im.base + d->d_un.d_ptr); break;
        case DT_STRSZ: break;
        case DT_HASH: sysvhash = (const uint32_t*)(im.base + d->d_un.d_ptr); break;
        case DT_GNU_HASH: gnuhash = (const uint32_t*)(im.base + d->d_un.d_ptr); break;
        case DT_JMPREL: jmprel = (Elf64_Rela*)(im.base + d->d_un.d_ptr); break;
        case DT_PLTRELSZ: pltrelsz = d->d_un.d_val; break;
        case DT_RELA: rela = (Elf64_Rela*)(im.base + d->d_un.d_ptr); break;
        case DT_RELASZ: relasz = d->d_un.d_val; break;
        case DT_RELACOUNT: relacount = d->d_un.d_val; break;
        case kDtAndroidRela: android = (const uint8_t*)(im.base + d->d_un.d_ptr); break;
        case kDtAndroidRelaSz: androidsz = d->d_un.d_val; break;
        case kDtRelr:
        case kDtAndroidRelr: relr = (const uint64_t*)(im.base + d->d_un.d_ptr); break;
        case kDtRelrSz:
        case kDtAndroidRelrSz: relrsz = d->d_un.d_val; break;
        case kDtRelrEnt:
        case kDtAndroidRelrEnt: relrent = d->d_un.d_val; break;
        case DT_INIT: im.dt_init = (InitFn)(im.base + d->d_un.d_ptr); break;
        case DT_INIT_ARRAY: im.init = (InitFn*)(im.base + d->d_un.d_ptr); break;
        case DT_INIT_ARRAYSZ: im.init_count = d->d_un.d_val / sizeof(void*); break;
        }
    }
    bool ok = hash_count(im, sysvhash, gnuhash, lo, hi);

    dbg("%s: base=%p span=%zx sym=%p str=%p count=%zu android=%p/%zx plt=%p/%zu", im.name, im.base, im.span,
        (void*)im.sym, (void*)im.str, im.sym_count, (void*)android, androidsz, (void*)jmprel, pltrelsz);
    if (ok && android && androidsz) {
        dbg("%s: applying packed", im.name);
        ok = apply_packed(im, android, androidsz, relacount);
    }
    if (ok && (relr || relrsz)) {
        size_t done = 0;
        uint64_t at = relr ? (uint64_t)((uintptr_t)relr - (uintptr_t)im.base) : 0;
        if (!relr || (relrent && relrent != sizeof(uint64_t)) || (relrsz % sizeof(uint64_t)) || at < lo || at > hi ||
            relrsz > hi - at) {
            set_err("%s: relr table %llx size %zu entry %zu", im.name, (unsigned long long)at, relrsz, relrent);
            ok = false;
        } else {
            ok = apply_relr(im, relr, relrsz / sizeof(uint64_t), lo, hi, done);
        }
        dbg("%s: relr %zu words, %zu relocations, ok=%d", im.name, relrsz / sizeof(uint64_t), done, ok);
    }
    if (ok && rela && relasz) {
        dbg("%s: applying rela", im.name);
        ok = apply_rela(im, rela, relasz / sizeof(Elf64_Rela));
    }
    if (ok && jmprel && pltrelsz) {
        dbg("%s: applying plt", im.name);
        ok = apply_rela(im, jmprel, pltrelsz / sizeof(Elf64_Rela));
    }
    dbg("%s: relocs done ok=%d", im.name, ok);
    if (ok)
        ok = init_ok(im, lo, hi, xlo, xhi, nx);

    for (int i = 0; ok && i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_LOAD && !(ph[i].p_flags & PF_W))
            ok = seg_protect(im, ph[i], lo, hi,
                             (ph[i].p_flags & PF_R ? PROT_READ : 0) | (ph[i].p_flags & PF_X ? PROT_EXEC : 0), "text");
    for (int i = 0; ok && i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_GNU_RELRO)
            ok = seg_protect(im, ph[i], lo, hi, PROT_READ, "relro");

    if (!ok)
        munmap(region, im.span);
    munmap(hdrmap, st.st_size);
    close(fd);
    return ok;
}

char* g_init_argv[] = {nullptr};

void call_init(InitFn f)
{
    if (!no_init(f))
        f(0, g_init_argv, environ);
}

}

bool open_lib(const char* path)
{
    g_dbg = getenv("BGAL_DEBUG") != nullptr;
    if (find_image(path))
        return true;
    if (g_count == kMaxImages) {
        set_err("too many images for %s", path);
        return false;
    }
    if (strlen(base_name(path)) >= sizeof g_img[0].name) {
        set_err("name too long %s", path);
        return false;
    }
    dbg("load %s", path);
    Image& im = g_img[g_count++];
    if (map_image(path, im)) {
        fd::crash::add_image(im.name, im.base, im.span);
        return true;
    }
    im = Image{};
    g_count--;
    return false;
}

uintptr_t stack_guard;

void run_init()
{
    if (!stack_guard)
        memcpy(&stack_guard, (const void*)getauxval(AT_RANDOM), sizeof stack_guard);
    thread_init();
    for (; g_inited < g_count; g_inited++) {
        Image& im = g_img[g_inited];
        call_init(im.dt_init);
        for (size_t k = 0; k < im.init_count; k++)
            call_init(im.init[k]);
    }
}

bool load(const char* gal_path, const char* g2d_path, G2dApi* api)
{
    if (!open_lib(gal_path) || !open_lib(g2d_path))
        return false;
    run_init();

    struct {
        void (**fp)();
        const char* name;
    } binds[] = {
        {(void (**)())&api->open, "g2d_open"},
        {(void (**)())&api->close, "g2d_close"},
        {(void (**)())&api->make_current, "g2d_make_current"},
        {(void (**)())&api->clear, "g2d_clear"},
        {(void (**)())&api->blit, "g2d_blit"},
        {(void (**)())&api->blit_ex, "g2d_blitEx"},
        {(void (**)())&api->finish, "g2d_finish"},
        {(void (**)())&api->flush, "g2d_flush"},
        {(void (**)())&api->alloc, "g2d_alloc"},
        {(void (**)())&api->free, "g2d_free"},
        {(void (**)())&api->cache_op, "g2d_cache_op"},
    };
    for (auto& b : binds) {
        void* v = sym(b.name);
        *b.fp = (void (*)())v;
        if (!v)
            set_err("missing %s", b.name);
    }
    return api->open && api->clear && api->alloc && api->finish;
}

void* sym(const char* name)
{
    for (int i = g_count - 1; i >= 0; i--)
        if (void* p = find_export(g_img[i], name))
            return p;
    return nullptr;
}

const char* last_error() { return g_err; }

void log_to(void (*put)(const char* line, size_t n)) { g_log = put; }

void set_at(const char* what, uint32_t id)
{
    g_at_id.store(id, std::memory_order_relaxed);
    g_at.store(what, std::memory_order_relaxed);
}

namespace {

__thread uint64_t g_tls_pad[16] __attribute__((section(".tdata")));

char g_trace[16384];
const size_t kTraceLostRoom = 24;
size_t g_trace_len = 0;
unsigned g_trace_lost = 0;
pthread_mutex_t g_trace_mu = PTHREAD_MUTEX_INITIALIZER;

void trace_add(const char* fmt, ...)
{
    if (!g_dbg)
        return;
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    size_t len = std::min((size_t)n, sizeof line - 1);
    emit("%s", line);
    pthread_mutex_lock(&g_trace_mu);
    if (g_trace_len + len + 2 + kTraceLostRoom <= sizeof g_trace) {
        memcpy(g_trace + g_trace_len, line, len);
        g_trace_len += len;
        g_trace[g_trace_len++] = '\n';
        g_trace[g_trace_len] = 0;
    } else {
        g_trace_lost++;
    }
    pthread_mutex_unlock(&g_trace_mu);
}

using SigFn = void (*)(int);

SigFn sh_signal(int sig, SigFn fn)
{
    trace_add("signal %d handler %p", sig, (void*)fn);
    return SIG_DFL;
}

std::atomic<uint32_t> g_raised[2];

#ifdef FD_GL
constexpr bool kRaiseEnds = fd::board::kGlLoss == fd::board::GlLoss::End;
#else
constexpr bool kRaiseEnds = true;
#endif

int sh_raise(int sig)
{
    trace_add("raise %d", sig);
    if constexpr (kRaiseEnds) {
        emit("bgal: vendor raise %d", sig);
        return raise(sig);
    }
    uint32_t bit = 1u << (sig & 31);
    if (sig > 0 && sig < 64 && !(g_raised[sig >> 5].fetch_or(bit) & bit))
        emit("bgal: vendor raise %d", sig);
    return 0;
}

void sh_exit(int code)
{
    trace_add("exit %d", code);
    emit("bgal: vendor exit %d", code);
    _exit(code);
}

constexpr size_t kVendorStack = 1 << 20;

struct ThreadStart {
    void* (*fn)(void*);
    void* arg;
};

void* thread_start(void* p)
{
    ThreadStart s = *(ThreadStart*)p;
    free(p);
    thread_init();
    return s.fn(s.arg);
}

int sh_pthread_create(pthread_t* t, const pthread_attr_t* attr, void* (*fn)(void*), void* arg)
{
    trace_add("pthread_create attr %p fn %p", (const void*)attr, (void*)fn);
    if (attr)
        return EINVAL;
    pthread_attr_t own;
    pthread_attr_init(&own);
    pthread_attr_setstacksize(&own, kVendorStack);
    int r = EAGAIN;
    if (ThreadStart* s = (ThreadStart*)malloc(sizeof *s)) {
        *s = {fn, arg};
        r = pthread_create(t, &own, thread_start, s);
        if (r)
            free(s);
    }
    pthread_attr_destroy(&own);
    return r;
}

FILE* sh_fopen(const char* path, const char* mode)
{
    trace_add("fopen %s mode %s", path ? path : "(null)", mode ? mode : "(null)");
    char m[16];
    if (!mode || strlen(mode) + 2 > sizeof m || strchr(mode, 'e'))
        return fopen(path, mode);
    snprintf(m, sizeof m, "%se", mode);
    return fopen(path, m);
}

int sh_property_get(const char* key, char* value, const char* dflt)
{
    (void)key;
    const char* s = dflt ? dflt : "";
    size_t n = strlen(s);
    memcpy(value, s, n + 1);
    return (int)n;
}

int sh_android_log_write(int, const char*, const char*) { return 0; }
int sh_android_log_print(int prio, const char* tag, const char* fmt, ...)
{
    if (!g_dbg)
        return 0;
    char pre[128];
    snprintf(pre, sizeof pre, "alog %d %s: ", prio, tag ? tag : "");
    va_list ap;
    va_start(ap, fmt);
    vemit(pre, fmt, ap);
    va_end(ap);
    return 0;
}
bool logged(FILE* f) { return g_log && (f == stdout || f == stderr); }
int sh_fprintf(FILE* f, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = logged(f) ? vemit("", fmt, ap) : vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}
int sh_fputs(const char* s, FILE* f)
{
    if (!logged(f))
        return fputs(s, f);
    return emit("%s", s) < 0 ? EOF : 1;
}
size_t sh_fwrite(const void* p, size_t size, size_t n, FILE* f)
{
    if (!logged(f))
        return fwrite(p, size, n, f);
    if (size && n > SIZE_MAX / size) {
        errno = EOVERFLOW;
        return 0;
    }
    size_t b = std::min(size * n, kLineMax);
    if (!b)
        return 0;
    if (emit("%.*s", (int)b, (const char*)p) < 0)
        return 0;
    return n;
}
int sh_sigaction(int, const void*, void*) { return 0; }
int sh_register_atfork(void (*)(), void (*)(), void (*)(), void*) { return 0; }
int sh_cxa_atexit(void (*)(void*), void*, void*) { return 0; }
void sh_cxa_finalize(void*) {}
int* sh_errno() { return &errno; }
pid_t sh_gettid() { return (pid_t)syscall(SYS_gettid); }

char g_global_handle;
char g_dlerr[160];

void* sh_dlopen(const char* name, int)
{
    if (!name)
        return &g_global_handle;
    void* h = find_image(name);
    const BoardLib* own = board_lib();
    if (!h && own && strcmp(own->name, base_name(name)) == 0)
        h = (void*)own;
    dbg("dlopen %s %s at %s %u", name, h ? "loaded" : "absent", g_at.load(std::memory_order_relaxed),
        g_at_id.load(std::memory_order_relaxed));
    if (!h)
        snprintf(g_dlerr, sizeof g_dlerr, "bgal: %s is not loaded", base_name(name));
    return h;
}

char* sh_dlerror()
{
    static char out[sizeof g_dlerr];
    if (!g_dlerr[0])
        return nullptr;
    memcpy(out, g_dlerr, sizeof out);
    g_dlerr[0] = 0;
    return out;
}

struct DlInfo {
    const char* fname;
    void* fbase;
    const char* sname;
    void* saddr;
};

int sh_dladdr(const void* addr, DlInfo* info)
{
    const uint8_t* a = (const uint8_t*)addr;
    for (int i = 0; i < g_count; i++) {
        const Image& im = g_img[i];
        if (a < im.low || a >= im.low + im.span)
            continue;
        info->fname = im.name;
        info->fbase = im.low;
        info->sname = nullptr;
        info->saddr = nullptr;
        uint64_t off = (uint64_t)(a - im.base), best = 0;
        for (size_t k = 0; k < im.sym_count; k++) {
            const Elf64_Sym& s = im.sym[k];
            if (s.st_shndx == SHN_UNDEF || s.st_value > off || s.st_value < best || !s.st_value)
                continue;
            best = s.st_value;
            info->sname = im.str + s.st_name;
            info->saddr = im.base + s.st_value;
        }
        return 1;
    }
    return 0;
}
void* sh_dlsym(void* h, const char* name)
{
    for (int i = 0; i < g_count; i++)
        if (h == &g_img[i])
            return find_export(g_img[i], name);
    const BoardLib* own = board_lib();
    if (own && h == own)
        return own->sym(name);
    return find_any(name);
}
int sh_dlclose(void*) { return 0; }

int sh_sync_wait(int fd, int timeout)
{
    if (fd < 0) {
        errno = EINVAL;
        return -1;
    }
    struct pollfd pfd = {fd, POLLIN, 0};
    int r;
    do {
        r = poll(&pfd, 1, timeout);
        if (r > 0) {
            if (pfd.revents & (POLLERR | POLLNVAL)) {
                errno = EINVAL;
                return -1;
            }
            return 0;
        }
        if (r == 0) {
            errno = ETIME;
            return -1;
        }
    } while (errno == EINTR || errno == EAGAIN);
    return r;
}

void* sh_memcpy_chk(void* d, const void* s, size_t n, size_t dn)
{
    if (dn != (size_t)-1 && n > dn)
        abort();
    return memcpy(d, s, n);
}
void* sh_memset_chk(void* d, int c, size_t n, size_t dn)
{
    if (dn != (size_t)-1 && n > dn)
        abort();
    return memset(d, c, n);
}
char* sh_strcat_chk(char* d, const char* s, size_t dn)
{
    if (dn != (size_t)-1 && strlen(d) + strlen(s) >= dn)
        abort();
    return strcat(d, s);
}
size_t sh_strlen_chk(const char* s, size_t sn)
{
    size_t n = strlen(s);
    if (sn != (size_t)-1 && n >= sn)
        abort();
    return n;
}
int sh_vsnprintf_chk(char* d, size_t n, int, size_t dn, const char* fmt, va_list ap)
{
    if (n > SSIZE_MAX || (dn != (size_t)-1 && n > dn))
        abort();
    return vsnprintf(d, n, fmt, ap);
}
ssize_t sh_read_chk(int fd, void* buf, size_t n, size_t bn)
{
    if (n > SSIZE_MAX || (bn != (size_t)-1 && n > bn))
        abort();
    return read(fd, buf, n);
}
int sh_dup(int fd) { return fcntl(fd, F_DUPFD_CLOEXEC, 0); }
int sh_open_2(const char* path, int flags)
{
    trace_add("__open_2 %s flags 0x%x", path ? path : "(null)", flags);
    return open(path, flags | O_CLOEXEC);
}
void sh_fd_set_chk(int fd, fd_set* set, size_t sn)
{
    if (fd < 0 || fd >= FD_SETSIZE || sn < sizeof *set)
        abort();
    FD_SET(fd, set);
}
char* sh_strchr(const char* s, int c) { return (char*)strchr(s, c); }
char* sh_strrchr(const char* s, int c) { return (char*)strrchr(s, c); }
char* sh_strstr(const char* s, const char* n) { return (char*)strstr(s, n); }
char* sh_strchr_chk(const char* s, int c, size_t sn)
{
    for (;; s++, sn--) {
        if (sn == 0)
            abort();
        if (*s == (char)c)
            return (char*)s;
        if (!*s)
            return nullptr;
    }
}
char* sh_strncat_chk(char* d, const char* s, size_t n, size_t dn)
{
    if (!n)
        return d;
    if (dn != (size_t)-1 && strlen(d) + strnlen(s, n) >= dn)
        abort();
    return strncat(d, s, n);
}
char* sh_strncpy_chk2(char* d, const char* s, size_t n, size_t dn, size_t sn)
{
    if ((dn != (size_t)-1 && n > dn) || (sn < n && strnlen(s, sn) == sn))
        abort();
    return strncpy(d, s, n);
}

struct HwMethods {
    int (*open)(const void*, const char*, void**);
};

int sh_hw_open(const void*, const char* id, void**)
{
    dbg("hw open %s", id ? id : "");
    return -ENODEV;
}

const HwMethods kHwMethods = {sh_hw_open};

struct HwModule {
    uint32_t tag;
    uint16_t module_api;
    uint16_t hal_api;
    const char* id;
    const char* name;
    const char* author;
    const HwMethods* methods;
    void* dso;
    uint64_t pad[512];
};

HwModule g_gralloc = {0, 0, 0, "gralloc", "funeos", "funeos", &kHwMethods, nullptr, {}};

int sh_hw_get_module(const char* id, const void** module)
{
    dbg("hw_get_module %s", id ? id : "");
    if (module)
        *module = nullptr;
    if (!id || strcmp(id, "gralloc") != 0 || !module)
        return -ENOENT;
    *module = &g_gralloc;
    return 0;
}

struct DrmVersion {
    int major, minor, patch;
    int name_len;
    char* name;
    int date_len;
    char* date;
    int desc_len;
    char* desc;
};

int sh_drm_ioctl(int fd, unsigned long req, void* arg)
{
    int r;
    do
        r = ioctl(fd, req, arg);
    while (r == -1 && (errno == EINTR || errno == EAGAIN));
    return r;
}

DrmVersion* sh_drm_get_version(int fd)
{
    drm_version v{};
    if (sh_drm_ioctl(fd, DRM_IOCTL_VERSION, &v))
        return nullptr;
    DrmVersion* o = (DrmVersion*)calloc(1, sizeof(DrmVersion));
    o->name = (char*)calloc(1, v.name_len + 1);
    o->date = (char*)calloc(1, v.date_len + 1);
    o->desc = (char*)calloc(1, v.desc_len + 1);
    v.name = o->name;
    v.date = o->date;
    v.desc = o->desc;
    if (sh_drm_ioctl(fd, DRM_IOCTL_VERSION, &v)) {
        free(o->name);
        free(o->date);
        free(o->desc);
        free(o);
        return nullptr;
    }
    o->major = v.version_major;
    o->minor = v.version_minor;
    o->patch = v.version_patchlevel;
    o->name_len = (int)v.name_len;
    o->date_len = (int)v.date_len;
    o->desc_len = (int)v.desc_len;
    return o;
}

void sh_drm_free_version(DrmVersion* v)
{
    if (!v)
        return;
    free(v->name);
    free(v->date);
    free(v->desc);
    free(v);
}

int sh_drm_prime_handle_to_fd(int fd, uint32_t handle, uint32_t flags, int* out)
{
    drm_prime_handle a{};
    a.handle = handle;
    a.flags = flags;
    a.fd = -1;
    int r = sh_drm_ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &a);
    if (r)
        return r;
    *out = a.fd;
    return 0;
}

int sh_drm_prime_fd_to_handle(int fd, int prime, uint32_t* handle)
{
    drm_prime_handle a{};
    a.fd = prime;
    int r = sh_drm_ioctl(fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &a);
    if (r)
        return r;
    *handle = a.handle;
    return 0;
}

int sh_net_fail() { return -1; }
void* sh_null() { return nullptr; }

struct Entry {
    const char* name;
    void* fn;
};

const Entry kShim[] = {
    {"malloc", (void*)(void* (*)(size_t))malloc},
    {"free", (void*)(void (*)(void*))free},
    {"calloc", (void*)(void* (*)(size_t, size_t))calloc},
    {"realloc", (void*)(void* (*)(void*, size_t))realloc},
    {"memmove", (void*)(void* (*)(void*, const void*, size_t))memmove},
    {"stdin", (void*)&stdin},
    {"stdout", (void*)&stdout},
    {"stderr", (void*)&stderr},
    {"fprintf", (void*)sh_fprintf},
    {"fileno", (void*)fileno},
    {"flock", (void*)flock},
    {"fegetround", (void*)fegetround},
    {"fesetround", (void*)fesetround},
    {"expf", (void*)(float (*)(float))expf},
    {"acosf", (void*)(float (*)(float))acosf},
    {"asinf", (void*)(float (*)(float))asinf},
    {"atanf", (void*)(float (*)(float))atanf},
    {"cosf", (void*)(float (*)(float))cosf},
    {"tanf", (void*)(float (*)(float))tanf},
    {"__strchr_chk", (void*)sh_strchr_chk},
    {"__strncat_chk", (void*)sh_strncat_chk},
    {"__strncpy_chk2", (void*)sh_strncpy_chk2},
    {"hw_get_module", (void*)sh_hw_get_module},
    {"drmIoctl", (void*)sh_drm_ioctl},
    {"drmGetVersion", (void*)sh_drm_get_version},
    {"drmFreeVersion", (void*)sh_drm_free_version},
    {"drmPrimeHandleToFD", (void*)sh_drm_prime_handle_to_fd},
    {"drmPrimeFDToHandle", (void*)sh_drm_prime_fd_to_handle},
    {"memcpy", (void*)(void* (*)(void*, const void*, size_t))memcpy},
    {"memset", (void*)(void* (*)(void*, int, size_t))memset},
    {"memcmp", (void*)(int (*)(const void*, const void*, size_t))memcmp},
    {"strcmp", (void*)(int (*)(const char*, const char*))strcmp},
    {"strncmp", (void*)strncmp},
    {"strcpy", (void*)(char* (*)(char*, const char*))strcpy},
    {"strncpy", (void*)strncpy},
    {"strlen", (void*)(size_t(*)(const char*))strlen},
    {"strchr", (void*)sh_strchr},
    {"strrchr", (void*)sh_strrchr},
    {"strstr", (void*)sh_strstr},
    {"strerror", (void*)strerror},
    {"strtok_r", (void*)strtok_r},
    {"atoi", (void*)atoi},
    {"atof", (void*)atof},
    {"sscanf", (void*)sscanf},
    {"fscanf", (void*)fscanf},
    {"fopen", (void*)sh_fopen},
    {"fclose", (void*)fclose},
    {"fread", (void*)fread},
    {"fwrite", (void*)sh_fwrite},
    {"fputs", (void*)sh_fputs},
    {"fflush", (void*)fflush},
    {"fseek", (void*)fseek},
    {"ftell", (void*)ftell},
    {"getcwd", (void*)getcwd},
    {"exit", (void*)sh_exit},
    {"usleep", (void*)usleep},
    {"close", (void*)close},
    {"read", (void*)read},
    {"lseek", (void*)lseek},
    {"dup", (void*)sh_dup},
    {"ioctl", (void*)(int (*)(int, unsigned long, ...))ioctl},
    {"opendir", (void*)opendir},
    {"closedir", (void*)closedir},
    {"readdir", (void*)readdir},
    {"rewinddir", (void*)rewinddir},
    {"stat", (void*)(int (*)(const char*, struct stat*))stat},
    {"gettimeofday", (void*)gettimeofday},
    {"clock_gettime", (void*)clock_gettime},
    {"clock_getres", (void*)clock_getres},
    {"getpid", (void*)getpid},
    {"getrusage", (void*)getrusage},
    {"sysinfo", (void*)sysinfo},
    {"raise", (void*)sh_raise},
    {"signal", (void*)sh_signal},
    {"select", (void*)select},
    {"exp", (void*)(double (*)(double))exp},
    {"exp2", (void*)(double (*)(double))exp2},
    {"exp2f", (void*)(float (*)(float))exp2f},
    {"logf", (void*)(float (*)(float))logf},
    {"powf", (void*)(float (*)(float, float))powf},
    {"sinf", (void*)(float (*)(float))sinf},
    {"sqrtf", (void*)(float (*)(float))sqrtf},
    {"ldexpf", (void*)(float (*)(float, int))ldexpf},
    {"pthread_create", (void*)sh_pthread_create},
    {"pthread_join", (void*)pthread_join},
    {"pthread_self", (void*)pthread_self},
    {"pthread_once", (void*)pthread_once},
    {"pthread_key_create", (void*)pthread_key_create},
    {"pthread_key_delete", (void*)pthread_key_delete},
    {"pthread_getspecific", (void*)pthread_getspecific},
    {"pthread_setspecific", (void*)pthread_setspecific},
    {"pthread_mutex_init", (void*)pthread_mutex_init},
    {"pthread_mutex_destroy", (void*)pthread_mutex_destroy},
    {"pthread_mutex_lock", (void*)pthread_mutex_lock},
    {"pthread_mutex_trylock", (void*)pthread_mutex_trylock},
    {"pthread_mutex_unlock", (void*)pthread_mutex_unlock},
    {"pthread_mutexattr_init", (void*)pthread_mutexattr_init},
    {"pthread_mutexattr_destroy", (void*)pthread_mutexattr_destroy},
    {"pthread_mutexattr_settype", (void*)pthread_mutexattr_settype},
    {"property_get", (void*)sh_property_get},
    {"__android_log_write", (void*)sh_android_log_write},
    {"__android_log_print", (void*)sh_android_log_print},
    {"sigaction", (void*)sh_sigaction},
    {"sigemptyset", (void*)sigemptyset},
    {"__register_atfork", (void*)sh_register_atfork},
    {"__cxa_atexit", (void*)sh_cxa_atexit},
    {"__cxa_finalize", (void*)sh_cxa_finalize},
    {"__errno", (void*)sh_errno},
    {"gettid", (void*)sh_gettid},
    {"dlopen", (void*)sh_dlopen},
    {"dlsym", (void*)sh_dlsym},
    {"dlclose", (void*)sh_dlclose},
    {"dlerror", (void*)sh_dlerror},
    {"dladdr", (void*)sh_dladdr},
    {"sync_wait", (void*)sh_sync_wait},
    {"__memcpy_chk", (void*)sh_memcpy_chk},
    {"__memset_chk", (void*)sh_memset_chk},
    {"__strcat_chk", (void*)sh_strcat_chk},
    {"__strlen_chk", (void*)sh_strlen_chk},
    {"__vsnprintf_chk", (void*)sh_vsnprintf_chk},
    {"__read_chk", (void*)sh_read_chk},
    {"__open_2", (void*)sh_open_2},
    {"__FD_SET_chk", (void*)sh_fd_set_chk},
    {"__stack_chk_fail", (void*)(void (*)())abort},
    {"socket", (void*)sh_net_fail},
    {"connect", (void*)sh_net_fail},
    {"sendto", (void*)sh_net_fail},
    {"getsockopt", (void*)sh_net_fail},
    {"shutdown", (void*)sh_net_fail},
    {"inet_addr", (void*)sh_net_fail},
    {"gethostbyname", (void*)sh_null},
};

void* shim_lookup(const char* name)
{
    for (const Entry& e : kShim)
        if (strcmp(e.name, name) == 0)
            return e.fn;
    set_err("no shim for %s", name);
    return nullptr;
}

}

void thread_init()
{
    long off = 0;
    if (!tls_guard_ok(&off))
        abort();
    memcpy((char*)g_tls_pad + off, &stack_guard, sizeof stack_guard);
}

const char* trace()
{
    pthread_mutex_lock(&g_trace_mu);
    if (g_trace_lost) {
        int n = snprintf(g_trace + g_trace_len, sizeof g_trace - g_trace_len, "lost %u\n", g_trace_lost);
        if (n > 0 && g_trace_len + n < sizeof g_trace) {
            g_trace_len += n;
            g_trace_lost = 0;
        } else {
            g_trace[g_trace_len] = 0;
        }
    }
    pthread_mutex_unlock(&g_trace_mu);
    return g_trace;
}

bool tls_guard_ok(long* offset)
{
#if defined(__aarch64__)
    const char* p = (const char*)__builtin_thread_pointer() + 40;
    const char* lo = (const char*)g_tls_pad;
    long off = (long)(p - lo);
    if (offset)
        *offset = off;
    return off >= 0 && off + 8 <= (long)sizeof g_tls_pad;
#else
    if (offset)
        *offset = 0;
    return false;
#endif
}

}

