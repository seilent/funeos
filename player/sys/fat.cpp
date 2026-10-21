#include "fat.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../lib/util.h"

namespace fd {

namespace {

constexpr size_t kChunk = 256 << 10;
constexpr size_t kPage = 16 << 10;
constexpr int kPages = 16;
constexpr size_t kUnit = 64 << 10;
constexpr int kDepthCap = 130;
constexpr uint64_t kBudgetFloor = 16 << 20;
constexpr size_t kSlack = 768 << 10;

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

int64_t now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

uint32_t bad_value(int bits) { return bits == 32 ? 0x0FFFFFF7u : 0xFFF7u; }

uint32_t extd(int bits) { return bits == 32 ? 0x0FFFFF00u : 0xFF00u; }

uint32_t clean_bit(int bits) { return bits == 32 ? 0x08000000u : 0x8000u; }

uint32_t entry_at(const uint8_t* p, int bits) { return bits == 32 ? le32(p) & 0x0FFFFFFFu : le16(p); }

size_t bit_bytes(uint32_t n) { return ((size_t)n + 7) / 8; }

size_t page_count(const FatGeom& g) { return ((size_t)g.max_cluster * (g.bits / 8) + kPage - 1) / kPage; }

class Bits {
public:
    bool make(FatAlloc& a, uint32_t n)
    {
        n_ = bit_bytes(n);
        p_ = (uint8_t*)a.get(n_);
        if (p_)
            memset(p_, 0, n_);
        return p_ != nullptr;
    }
    void drop(FatAlloc& a)
    {
        if (p_)
            a.put(p_, n_);
        p_ = nullptr;
    }
    bool get(uint32_t i) const { return p_[i >> 3] >> (i & 7) & 1; }
    void set(uint32_t i) { p_[i >> 3] |= (uint8_t)(1 << (i & 7)); }

private:
    uint8_t* p_ = nullptr;
    size_t n_ = 0;
};

template <class T>
struct Buf {
    T* p = nullptr;
    size_t n = 0;
    bool make(FatAlloc& a, size_t count)
    {
        n = count * sizeof(T);
        p = (T*)a.get(n);
        return p != nullptr;
    }
    void drop(FatAlloc& a)
    {
        if (p)
            a.put(p, n);
        p = nullptr;
    }
};

struct Level {
    uint32_t cluster, block, next;
    bool scanned;
    uint8_t subs[kUnit / 32 / 8];
};

class Checker {
public:
    Checker(FatReader& r, FatAlloc& a, FatCheck& c) : r_(r), a_(a), c_(c), g_(c.g) {}
    ~Checker()
    {
        a_bits_.drop(a_);
        b_bits_.drop(a_);
        crc_.drop(a_);
        c1_.drop(a_);
        c2_.drop(a_);
        lru_.drop(a_);
        unit_.drop(a_);
        stack_.drop(a_);
    }
    void run();

private:
    bool fail(int code, const char* why)
    {
        if (!stop_) {
            stop_ = code;
            c_.why = why;
        }
        return false;
    }
    bool read(uint64_t off, void* buf, size_t n)
    {
        int e = r_.read(off, buf, n);
        if (e == 0)
            return true;
        return fail(kFatIo, e == ENOMEM ? "nomem" : "io");
    }
    bool nomem() { return fail(kFatIo, "nomem"); }
    void boot_sectors();
    void phase_f();
    void phase_d();
    void phase_l();
    bool fat(uint32_t c, uint32_t* v);
    bool walked(uint64_t n)
    {
        c_.walk_reads++;
        c_.walk_bytes += n;
        if (c_.walk_bytes > c_.budget)
            return fail(kFatNotChecked, "budget");
        return true;
    }
    bool step(uint32_t* c, bool* end);
    void file(uint32_t start, uint32_t size);
    bool enter(uint32_t start);
    bool load(const Level& l, uint32_t* n);
    bool scan(Level& l, uint32_t n);
    uint64_t unit_off(const Level& l) const;

    FatReader& r_;
    FatAlloc& a_;
    FatCheck& c_;
    const FatGeom& g_;
    int stop_ = 0;
    Bits a_bits_, b_bits_;
    Buf<uint32_t> crc_;
    Buf<uint8_t> c1_, c2_, lru_, unit_;
    Buf<Level> stack_;
    int32_t tag_[kPages];
    uint32_t age_[kPages];
    uint32_t clock_ = 0;
    size_t range_bytes_ = 0;
    int top_ = 0, held_ = -1;
    uint8_t s0_[512], fsinfo_[512];
};

void Checker::boot_sectors()
{
    if (!read(0, s0_, 512))
        return;
    if (g_.bits != 32)
        return;
    if (g_.fsinfo == 0 || g_.fsinfo >= g_.reserved) {
        c_.fsinfo_sig = true;
    } else {
        if (!read((uint64_t)g_.fsinfo * 512, fsinfo_, 512))
            return;
        c_.fsinfo_sig = le32(fsinfo_) != 0x41615252u || le32(fsinfo_ + 484) != 0x61417272u ||
                        le32(fsinfo_ + 508) != 0xAA550000u;
    }
    if (g_.backup == 0 || g_.backup >= g_.reserved)
        return;
    uint8_t b[512];
    if (!read((uint64_t)g_.backup * 512, b, 512))
        return;
    for (int i = 0; i < 512; i++)
        if (i != 65 && b[i] != s0_[i])
            c_.backup_boot = true;
    if (c_.fsinfo_sig || (uint64_t)g_.backup + g_.fsinfo >= g_.reserved)
        return;
    if (!read((uint64_t)(g_.backup + g_.fsinfo) * 512, b, 512))
        return;
    c_.backup_fsinfo = memcmp(b, fsinfo_, 488) != 0 || memcmp(b + 496, fsinfo_ + 496, 16) != 0;
}

void Checker::phase_f()
{
    int64_t t0 = now_ms();
    int es = g_.bits / 8;
    size_t used_bytes = (size_t)g_.max_cluster * es;
    range_bytes_ = page_count(g_) * kPage;
    if (range_bytes_ > (uint64_t)g_.fat_len * 512)
        range_bytes_ = (size_t)g_.fat_len * 512;
    if (!a_bits_.make(a_, g_.max_cluster) || !crc_.make(a_, page_count(g_)) || !c1_.make(a_, kChunk) ||
        (g_.fats == 2 && !c2_.make(a_, kChunk))) {
        nomem();
        return;
    }
    uint32_t bad = bad_value(g_.bits);
    bool f1_ok = true, f2_ok = true;
    for (size_t off = 0; off < range_bytes_ && !stop_; off += kChunk) {
        size_t n = range_bytes_ - off < kChunk ? range_bytes_ - off : kChunk;
        if (!read(g_.fat_off(0) + off, c1_.p, n))
            return;
        if (g_.fats == 2 && !read(g_.fat_off(1) + off, c2_.p, n))
            return;
        r_.done(g_.fat_off(0) + off, n);
        if (g_.fats == 2)
            r_.done(g_.fat_off(1) + off, n);
        for (size_t p = 0; p < n; p += kPage)
            crc_.p[(off + p) / kPage] = crc32(c1_.p + p, n - p < kPage ? n - p : kPage);
        if (g_.fats == 2)
            for (size_t s = 0; s < n && off + s < used_bytes; s += 512) {
                size_t m = used_bytes - (off + s) < 512 ? used_bytes - (off + s) : 512;
                if (m > n - s)
                    m = n - s;
                if (memcmp(c1_.p + s, c2_.p + s, m) != 0)
                    c_.fat2_sectors++;
            }
        uint32_t first = (uint32_t)(off / es), last = (uint32_t)((off + n) / es);
        if (last > g_.max_cluster)
            last = g_.max_cluster;
        for (uint32_t c = first; c < last; c++) {
            uint32_t v = entry_at(c1_.p + (size_t)(c - first) * es, g_.bits);
            if (c == 0) {
                f1_ok = (v & extd(g_.bits)) == extd(g_.bits);
                if (g_.fats == 2) {
                    uint32_t w = entry_at(c2_.p, g_.bits);
                    f2_ok = (w & extd(g_.bits)) == extd(g_.bits);
                }
                continue;
            }
            if (c == 1) {
                c_.dirty_fat1 = !(v & clean_bit(g_.bits));
                continue;
            }
            if (v == 0) {
                c_.free++;
            } else if (v == bad) {
                c_.bad++;
            } else if (v > bad) {
            } else if (v < 2 || v >= g_.max_cluster) {
                if (c_.range_n < 64)
                    c_.range[c_.range_n] = c;
                c_.range_n++;
            } else {
                a_bits_.set(v);
            }
        }
    }
    if (stop_)
        return;
    if (!f1_ok && (g_.fats == 1 || !f2_ok))
        c_.media_both = true;
    else if (!f1_ok)
        c_.media_fat1 = true;
    if (g_.bits == 32 && !c_.fsinfo_sig) {
        uint32_t fc = le32(fsinfo_ + 488), nf = le32(fsinfo_ + 492);
        c_.fsinfo_free = fc != 0xFFFFFFFFu && fc != c_.free;
        c_.fsinfo_next = nf != 0xFFFFFFFFu && (nf < 2 || nf >= g_.max_cluster);
    }
    c1_.drop(a_);
    c2_.drop(a_);
    c_.ms_f = now_ms() - t0;
}

bool Checker::fat(uint32_t c, uint32_t* v)
{
    size_t byte = (size_t)c * (g_.bits / 8);
    int32_t page = (int32_t)(byte / kPage);
    int slot = -1, old = 0;
    for (int i = 0; i < kPages && slot < 0; i++)
        if (tag_[i] == page)
            slot = i;
        else if (age_[i] < age_[old])
            old = i;
    if (slot < 0) {
        slot = old;
        size_t at = (size_t)page * kPage, n = range_bytes_ - at < kPage ? range_bytes_ - at : kPage;
        tag_[slot] = -1;
        if (!walked(n) || !read(g_.fat_off(0) + at, lru_.p + (size_t)slot * kPage, n))
            return false;
        if (crc32(lru_.p + (size_t)slot * kPage, n) != crc_.p[page])
            return fail(kFatMismatch, "mismatch");
        tag_[slot] = page;
    }
    age_[slot] = ++clock_;
    *v = entry_at(lru_.p + (size_t)slot * kPage + byte % kPage, g_.bits);
    return true;
}

bool Checker::step(uint32_t* c, bool* end)
{
    uint32_t v;
    if (!fat(*c, &v))
        return false;
    *end = false;
    if (v == 0) {
        c_.into_free++;
        return false;
    }
    uint32_t bad = bad_value(g_.bits);
    if (v == bad) {
        c_.through_bad++;
        return false;
    }
    if (v > bad) {
        *end = true;
        return true;
    }
    if (v < 2 || v >= g_.max_cluster) {
        c_.range_reached++;
        return false;
    }
    if (b_bits_.get(v)) {
        c_.revisit++;
        return false;
    }
    b_bits_.set(v);
    *c = v;
    return true;
}

void Checker::file(uint32_t start, uint32_t size)
{
    c_.files++;
    if (start == 0) {
        if (size > 0)
            c_.start0_size++;
        return;
    }
    if (start < 2 || start >= g_.max_cluster) {
        c_.start_range++;
        return;
    }
    if (b_bits_.get(start)) {
        c_.revisit++;
        return;
    }
    b_bits_.set(start);
    uint64_t want = ((uint64_t)size + g_.csize() - 1) / g_.csize(), n = 1;
    uint32_t c = start;
    bool end = false;
    while (step(&c, &end) && !end)
        n++;
    if (stop_ || !end)
        return;
    if (size == 0)
        c_.size0_start++;
    else if (n < want)
        c_.short_chain++;
    else if (n > want)
        c_.long_chain++;
}

bool Checker::enter(uint32_t start)
{
    c_.dirs++;
    if (start < 2 || start >= g_.max_cluster) {
        c_.start_range++;
        return false;
    }
    if (b_bits_.get(start)) {
        c_.revisit++;
        return false;
    }
    b_bits_.set(start);
    if (top_ >= kDepthCap) {
        c_.depth++;
        return false;
    }
    Level& l = stack_.p[++top_];
    l.cluster = start;
    l.block = 0;
    l.scanned = false;
    return true;
}

uint64_t Checker::unit_off(const Level& l) const
{
    return l.cluster ? g_.cluster_off(l.cluster) : g_.root_off() + (uint64_t)l.block * kUnit;
}

bool Checker::load(const Level& l, uint32_t* n)
{
    size_t m = g_.csize();
    if (l.cluster == 0) {
        size_t root = (size_t)g_.root_entries * 32, at = (size_t)l.block * kUnit;
        if (at >= root) {
            *n = 0;
            return true;
        }
        m = root - at < kUnit ? root - at : kUnit;
    }
    if (!walked(m) || !read(unit_off(l), unit_.p, m))
        return false;
    held_ = top_;
    *n = (uint32_t)(m / 32);
    return true;
}

uint32_t entry_start(const uint8_t* e, int bits)
{
    uint32_t start = le16(e + 26);
    if (bits == 32)
        start |= (uint32_t)le16(e + 20) << 16;
    return start;
}

bool skipped(const uint8_t* e)
{
    return e[0] == 0 || e[0] == 0xE5 || (e[11] & 0x08) || !memcmp(e, ".          ", 11) ||
           !memcmp(e, "..         ", 11);
}

bool Checker::scan(Level& l, uint32_t n)
{
    memset(l.subs, 0, sizeof l.subs);
    for (uint32_t i = 0; i < n && !stop_; i++) {
        const uint8_t* e = unit_.p + (size_t)i * 32;
        if (skipped(e))
            continue;
        if (e[11] & 0x10)
            l.subs[i >> 3] |= (uint8_t)(1 << (i & 7));
        else
            file(entry_start(e, g_.bits), le32(e + 28));
    }
    l.scanned = true;
    l.next = 0;
    return !stop_;
}

void Checker::phase_d()
{
    int64_t t0 = now_ms();
    c_.budget = (uint64_t)range_bytes_ * 8 > kBudgetFloor ? (uint64_t)range_bytes_ * 8 : kBudgetFloor;
    if (!b_bits_.make(a_, g_.max_cluster) || !lru_.make(a_, (size_t)kPages * kPage) || !unit_.make(a_, kUnit) ||
        !stack_.make(a_, kDepthCap + 1)) {
        nomem();
        return;
    }
    for (int i = 0; i < kPages; i++) {
        tag_[i] = -1;
        age_[i] = 0;
    }
    top_ = 0;
    Level& root = stack_.p[0];
    root.cluster = g_.bits == 32 ? g_.root_cluster : 0;
    root.block = 0;
    root.scanned = false;
    if (g_.bits == 32)
        b_bits_.set(g_.root_cluster);
    uint32_t n = 0;
    while (top_ >= 0 && !stop_) {
        Level& l = stack_.p[top_];
        if (!l.scanned) {
            if (!load(l, &n))
                return;
            if (n == 0) {
                top_--;
                continue;
            }
            if (!scan(l, n))
                return;
        }
        uint32_t i = l.next, cap = (uint32_t)(sizeof l.subs * 8);
        while (i < cap && !(l.subs[i >> 3] >> (i & 7) & 1))
            i++;
        if (i < cap) {
            l.next = i + 1;
            uint8_t one[32];
            const uint8_t* e = unit_.p + (size_t)i * 32;
            if (held_ != top_) {
                if (!walked(32) || !read(unit_off(l) + (uint64_t)i * 32, one, 32))
                    return;
                e = one;
            }
            enter(entry_start(e, g_.bits));
            continue;
        }
        l.scanned = false;
        if (l.cluster == 0) {
            l.block++;
            continue;
        }
        uint32_t c = l.cluster;
        bool end = false;
        if (!step(&c, &end) || end) {
            if (stop_)
                return;
            top_--;
            continue;
        }
        l.cluster = c;
    }
    if (stop_)
        return;
    lru_.drop(a_);
    unit_.drop(a_);
    stack_.drop(a_);
    c_.ms_d = now_ms() - t0;
}

void Checker::phase_l()
{
    int64_t t0 = now_ms();
    if (!c1_.make(a_, kChunk)) {
        nomem();
        return;
    }
    int es = g_.bits / 8;
    uint32_t bad = bad_value(g_.bits);
    for (size_t off = 0; off < range_bytes_; off += kChunk) {
        size_t n = range_bytes_ - off < kChunk ? range_bytes_ - off : kChunk;
        if (!read(g_.fat_off(0) + off, c1_.p, n))
            return;
        r_.done(g_.fat_off(0) + off, n);
        for (size_t p = 0; p < n; p += kPage)
            if (crc32(c1_.p + p, n - p < kPage ? n - p : kPage) != crc_.p[(off + p) / kPage]) {
                fail(kFatMismatch, "mismatch");
                return;
            }
        uint32_t first = (uint32_t)(off / es), last = (uint32_t)((off + n) / es);
        if (last > g_.max_cluster)
            last = g_.max_cluster;
        for (uint32_t c = first < 2 ? 2 : first; c < last; c++) {
            uint32_t v = entry_at(c1_.p + (size_t)(c - first) * es, g_.bits);
            if (v == 0 || v == bad || b_bits_.get(c))
                continue;
            c_.lost++;
            if (!a_bits_.get(c))
                c_.lost_chains++;
            if (v < 2 || (v < bad && v >= g_.max_cluster))
                c_.range_lost++;
        }
    }
    c1_.drop(a_);
    c_.ms_l = now_ms() - t0;
}

void Checker::run()
{
    boot_sectors();
    if (!stop_)
        phase_f();
    if (!stop_)
        phase_d();
    if (!stop_)
        phase_l();
    if (stop_)
        c_.exit = stop_ != kFatMismatch && c_.blocking() ? kFatBlocking : stop_;
    else
        c_.exit = c_.blocking() ? kFatBlocking : c_.report() ? kFatReport : kFatClean;
}

}

int FatFdReader::read(uint64_t off, void* buf, size_t n)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = pread(fd, (uint8_t*)buf + got, n - got, (off_t)(off + got));
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            return errno ? errno : EIO;
        if (r == 0)
            return EIO;
        got += (size_t)r;
    }
    return 0;
}

void FatFdReader::done(uint64_t off, uint64_t n) { posix_fadvise(fd, (off_t)off, (off_t)n, POSIX_FADV_DONTNEED); }

void* FatAlloc::get(size_t n)
{
    if (n > limit || now + n > limit)
        return nullptr;
    void* p = malloc(n);
    if (!p)
        return nullptr;
    now += n;
    if (now > peak)
        peak = now;
    return p;
}

void FatAlloc::put(void* p, size_t n)
{
    free(p);
    now -= n;
}

int fat_limit(size_t need)
{
    if (!kFatRlimits)
        return 0;
    unsigned long size = 0, data = 0, skip;
    FILE* f = fopen("/proc/self/statm", "r");
    if (!f)
        return errno;
    int n = fscanf(f, "%lu %lu %lu %lu %lu %lu", &size, &skip, &skip, &skip, &skip, &data);
    fclose(f);
    if (n != 6)
        return EINVAL;
    size_t page = (size_t)sysconf(_SC_PAGESIZE), more = need + kSlack;
    rlimit as{(rlim_t)(size * page + more), (rlim_t)(size * page + more)};
    rlimit ds{(rlim_t)(data * page + more), (rlim_t)(data * page + more)};
    if (setrlimit(RLIMIT_DATA, &ds) != 0 || setrlimit(RLIMIT_AS, &as) != 0)
        return errno;
    return 0;
}

size_t FatGeom::need() const { return 2 * bit_bytes(max_cluster) + page_count(*this) * 4 + kSlack; }

int fat_geom(const uint8_t* s, uint64_t size, FatGeom* g, std::string* why)
{
    *g = FatGeom{};
    auto bad = [&](const char* w) {
        *why = w;
        return kFatBlocking;
    };
    auto skip = [&](const char* w) {
        *why = w;
        return kFatNotChecked;
    };
    if (!memcmp(s + 3, "EXFAT   ", 8))
        return skip("exfat");
    if (s[510] != 0x55 || s[511] != 0xAA)
        return bad("signature");
    uint32_t bps = le16(s + 11);
    if (bps != 512) {
        if (bps >= 1024 && bps <= 4096 && !(bps & (bps - 1)))
            return skip("sector");
        return bad("sector");
    }
    g->spc = s[13];
    g->reserved = le16(s + 14);
    g->fats = s[16];
    g->root_entries = le16(s + 17);
    g->total = le16(s + 19) ? le16(s + 19) : le32(s + 32);
    g->media = s[21];
    g->fat_len = le16(s + 22);
    if (!g->spc || (g->spc & (g->spc - 1)))
        return bad("cluster");
    if (!g->reserved)
        return bad("reserved");
    if (g->fats != 1 && g->fats != 2)
        return bad("fats");
    if (g->media != 0xF0 && g->media < 0xF8)
        return bad("media");
    if (g->root_entries % 16)
        return bad("root");
    if (!g->fat_len && le32(s + 36)) {
        g->bits = 32;
        g->fat_len = le32(s + 36);
        g->ext_flags = le16(s + 40);
        g->root_cluster = le32(s + 44);
        g->fsinfo = le16(s + 48) ? le16(s + 48) : 1;
        g->backup = le16(s + 50);
        g->state = s[65];
        g->serial = le32(s + 67);
    } else {
        g->state = s[37];
        g->serial = le32(s + 39);
    }
    if (!g->fat_len)
        return bad("fat");
    uint64_t data = (uint64_t)g->reserved + (uint64_t)g->fats * g->fat_len + g->root_entries / 16;
    if (data >= g->total)
        return bad("size");
    g->data_start = (uint32_t)data;
    uint64_t clusters = (g->total - data) / g->spc;
    if (g->bits != 32)
        g->bits = clusters > 0xFF4 ? 16 : 12;
    if (g->bits == 12)
        return skip("fat12");
    uint64_t fat_clusters = (uint64_t)(512 * 8 / g->bits) * g->fat_len;
    if (fat_clusters < 3)
        return bad("fat");
    if (clusters > fat_clusters - 2)
        clusters = fat_clusters - 2;
    if (!clusters || clusters > (g->bits == 32 ? 0x0FFFFFF6u : 0xFFF4u))
        return bad("clusters");
    if (clusters > kFatClusterCap)
        return skip("cap");
    g->max_cluster = (uint32_t)clusters + 2;
    if (g->bits == 32 && (g->ext_flags & 0x80))
        return skip("mirror");
    if (g->bits == 32 && (g->root_cluster < 2 || g->root_cluster >= g->max_cluster))
        return bad("rootcluster");
    if ((uint64_t)g->total * 512 > size) {
        *why = "short";
        return kFatIo;
    }
    return kFatClean;
}

bool FatCheck::blocking() const
{
    return revisit || into_free || through_bad || short_chain || start_range || start0_size || range_reached ||
           depth || bad_bpb || media_both || media_fat1;
}

bool FatCheck::report() const { return lost || lost_chains || range_lost || long_chain || size0_start; }

FatCheck fat_check(FatReader& r, uint64_t size, FatAlloc& a)
{
    FatCheck c;
    uint8_t s[512];
    int e = r.read(0, s, 512);
    if (e) {
        c.exit = kFatIo;
        c.why = "io";
        return c;
    }
    int g = fat_geom(s, size, &c.g, &c.why);
    if (g == kFatBlocking) {
        c.bad_bpb = true;
        c.exit = kFatBlocking;
    } else if (g != kFatClean) {
        c.exit = g;
    } else {
        c.dirty_state = c.g.state & 1;
        size_t limit = a.limit;
        if (a.limit == SIZE_MAX)
            a.limit = c.g.need();
        Checker(r, a, c).run();
        a.limit = limit;
    }
    c.heap_peak = a.peak;
    return c;
}

std::string fat_results(const FatCheck& c)
{
    std::string o;
    char b[160];
    auto line = [&](const char* k, unsigned long long v) {
        snprintf(b, sizeof b, "%s %llu\n", k, v);
        o += b;
    };
    auto n = [&](const char* k, unsigned long long v) {
        if (v)
            line(k, v);
    };
    snprintf(b, sizeof b, "%d\n", c.exit);
    o += b;
    if (!c.why.empty())
        o += "why " + c.why + "\n";
    line("dirty", c.dirty());
    n("dirty_state", c.dirty_state);
    n("dirty_fat1", c.dirty_fat1);
    n("bad_bpb", c.bad_bpb);
    n("media_both", c.media_both);
    n("media_fat1", c.media_fat1);
    n("revisit", c.revisit);
    n("into_free", c.into_free);
    n("through_bad", c.through_bad);
    n("short_chain", c.short_chain);
    n("start_range", c.start_range);
    n("start0_size", c.start0_size);
    n("range_reached", c.range_reached);
    n("depth", c.depth);
    n("lost", c.lost);
    n("lost_chains", c.lost_chains);
    n("range_lost", c.range_lost);
    n("long_chain", c.long_chain);
    n("size0_start", c.size0_start);
    n("fat2_sectors", c.fat2_sectors);
    n("fsinfo_sig", c.fsinfo_sig);
    n("fsinfo_free", c.fsinfo_free);
    n("fsinfo_next", c.fsinfo_next);
    n("backup_boot", c.backup_boot);
    n("backup_fsinfo", c.backup_fsinfo);
    n("bad", c.bad);
    if (c.range_n) {
        snprintf(b, sizeof b, "range %u", c.range_n);
        o += b;
        for (uint32_t i = 0; i < c.range_n && i < 64; i++) {
            snprintf(b, sizeof b, " %u", c.range[i]);
            o += b;
        }
        o += "\n";
    }
    if (c.g.bits) {
        snprintf(b, sizeof b, "fat %d clusters %u free %u\n", c.g.bits, c.g.max_cluster ? c.g.max_cluster - 2 : 0,
                 c.free);
        o += b;
    }
    snprintf(b, sizeof b, "walk %llu files %llu dirs %llu bytes %llu reads\nms %lld %lld %lld\nheap %zu\n",
             (unsigned long long)c.files, (unsigned long long)c.dirs, (unsigned long long)c.walk_bytes,
             (unsigned long long)c.walk_reads,
             (long long)c.ms_f, (long long)c.ms_d, (long long)c.ms_l, c.heap_peak);
    return o + b;
}

int fat_volume(FatReader& r, uint64_t size, FatVolume* v)
{
    *v = FatVolume{};
    uint8_t s[512], fsinfo[512], e[4];
    if (r.read(0, s, 512))
        return kFatIo;
    FatGeom g;
    std::string why;
    int rc = fat_geom(s, size, &g, &why);
    v->serial = g.serial;
    v->total = g.total;
    if (rc != kFatClean)
        return rc;
    if (r.read(g.fat_off(0) + (uint64_t)(g.bits / 8), e, (size_t)(g.bits / 8)))
        return kFatIo;
    v->dirty = (g.state & 1) || !(entry_at(e, g.bits) & clean_bit(g.bits));
    bool info = g.bits == 32 && g.fsinfo < g.reserved;
    if (info && r.read((uint64_t)g.fsinfo * 512, fsinfo, 512))
        return kFatIo;
    v->fp = fat_fingerprint(s, info ? fsinfo : nullptr);
    return kFatClean;
}

std::string fat_key(const FatVolume& v)
{
    char key[32];
    snprintf(key, sizeof key, "%08x %u", v.serial, v.total);
    return key;
}

std::string fat_line(const std::string& record, const FatVolume& v)
{
    std::string key = fat_key(v) + " ";
    for (size_t at = 0; at < record.size();) {
        size_t end = record.find('\n', at);
        if (end == std::string::npos)
            end = record.size();
        if (record.compare(at, key.size(), key) == 0)
            return record.substr(at + key.size(), end - at - key.size());
        at = end + 1;
    }
    return "";
}

std::string fat_put(const std::string& record, const FatVolume& v, const std::string& rest)
{
    std::string key = fat_key(v) + " ";
    std::vector<std::string> lines;
    for (size_t at = 0; at < record.size();) {
        size_t end = record.find('\n', at);
        if (end == std::string::npos)
            end = record.size();
        if (end > at && record.compare(at, key.size(), key) != 0)
            lines.push_back(record.substr(at, end - at));
        at = end + 1;
    }
    if (!rest.empty())
        lines.push_back(key + rest);
    size_t from = lines.size() > kFatRecordLines ? lines.size() - kFatRecordLines : 0;
    std::string out;
    for (size_t i = from; i < lines.size(); i++)
        out += lines[i] + "\n";
    return out;
}

int fat_probe(const FatVolume& v, const std::string& record)
{
    std::string line = fat_line(record, v);
    if (line.empty())
        return v.dirty ? kFatProbeCheck : kFatClean;
    for (const char* cls : {"checked", "reported"})
        if (line == std::string(cls) + " closed " + v.fp)
            return kFatClean;
    return kFatProbeCheck;
}

std::string fat_fingerprint(const uint8_t* sector0, const uint8_t* fsinfo)
{
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](const uint8_t* p) {
        for (int i = 0; i < 512; i++) {
            h ^= p[i];
            h *= 1099511628211ull;
        }
    };
    mix(sector0);
    if (fsinfo)
        mix(fsinfo);
    char b[17];
    snprintf(b, sizeof b, "%016llx", (unsigned long long)h);
    return b;
}

}
