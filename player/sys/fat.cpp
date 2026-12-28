#include "fat.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <string_view>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/cards.h"
#include "../lib/util.h"
#include "fatdir.h"

namespace fd {

namespace {

constexpr size_t kChunk = 256 << 10;
constexpr size_t kPage = 16 << 10;
static_assert((0xFF6u * 12 + 7) / 8 <= kPage, "fat12 fat is one page");
constexpr int kPages = 16;
constexpr size_t kUnit = 64 << 10;
constexpr int kDepthCap = 130;
constexpr uint64_t kBudgetFloor = 16 << 20;
constexpr uint64_t kWalkCap = 512 << 20;
constexpr size_t kSlack = 768 << 10;

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

int64_t now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

uint32_t bad_value(int bits) { return bits == 32 ? 0x0FFFFFF7u : bits == 16 ? 0xFFF7u : 0xFF7u; }

uint32_t extd(int bits) { return bits == 32 ? 0x0FFFFF00u : bits == 16 ? 0xFF00u : 0xF00u; }

uint32_t clean_bit(int bits) { return bits == 32 ? 0x08000000u : bits == 16 ? 0x8000u : 0; }

uint32_t entry1_flags(int bits) { return bits == 32 ? 0x0C000000u : bits == 16 ? 0xC000u : 0; }

uint32_t low_mask(int bits) { return bits == 32 ? 0x0FFFFFFFu : bits == 16 ? 0xFFFFu : 0xFFFu; }

uint32_t entry_at(const uint8_t* p, uint32_t c, int bits) { return fat_entry(p, c, bits) & low_mask(bits); }

void raw_put(uint8_t* p, uint32_t c, int bits, uint32_t v)
{
    if (bits == 12) {
        if (c & 1) {
            p[0] = (uint8_t)((p[0] & 0x0F) | (v & 0x0F) << 4);
            p[1] = (uint8_t)(v >> 4);
        } else {
            p[0] = (uint8_t)v;
            p[1] = (uint8_t)((p[1] & 0xF0) | (v >> 8 & 0x0F));
        }
        return;
    }
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    if (bits == 32) {
        p[2] = (uint8_t)(v >> 16);
        p[3] = (uint8_t)(v >> 24);
    }
}

uint64_t entry_off(uint32_t c, int bits) { return (uint64_t)c * (uint64_t)bits / 8; }

uint64_t last_sector(uint32_t c, int bits) { return ((uint64_t)c * (uint64_t)bits + (uint64_t)bits - 1) / 4096; }

bool in_sector(uint64_t at, uint64_t rel) { return at >= rel && at < rel + 512; }

uint32_t piece(const uint8_t* s, uint64_t rel, uint64_t e, int bits, uint32_t* mask)
{
    uint8_t v[4] = {}, m[4] = {};
    uint64_t at = e * (uint64_t)bits / 8;
    for (int i = 0; i < 4; i++)
        if (in_sector(at + i, rel)) {
            v[i] = s[at + i - rel];
            m[i] = 0xFF;
        }
    if (mask)
        *mask = fat_entry(m, (uint32_t)e, bits);
    return fat_entry(v, (uint32_t)e, bits);
}

void piece_put(uint8_t* s, uint64_t rel, uint64_t e, int bits, uint32_t x)
{
    uint8_t v[4] = {};
    uint64_t at = e * (uint64_t)bits / 8;
    for (int i = 0; i < 4; i++)
        if (in_sector(at + i, rel))
            v[i] = s[at + i - rel];
    raw_put(v, (uint32_t)e, bits, x);
    for (int i = 0; i < 4; i++)
        if (in_sector(at + i, rel))
            s[at + i - rel] = v[i];
}

size_t bit_bytes(uint32_t n) { return ((size_t)n + 7) / 8; }

size_t page_count(const FatGeom& g) { return (g.fat_bytes() + kPage - 1) / kPage; }

constexpr size_t kLoopSlots = kDepthCap + 2;
static_assert(board::kFatClusterCap >= kFatUnitClusters, "a pass covers at least one unit");

size_t cap_need(bool repair)
{
    FatGeom g;
    g.bits = 32;
    g.max_cluster = board::kFatClusterCap + 2;
    return repair ? g.repair_need() : g.need();
}

uint64_t window_of(const FatGeom& g, bool repair)
{
    if (!fat_over_cap(g))
        return g.max_cluster;
    size_t rest = (repair ? g.repair_need() : g.need()) - bit_bytes(g.max_cluster);
    size_t more = kLoopSlots * 3 * sizeof(uint32_t) + bit_bytes(kFatFixClusters) +
                  (repair ? 0 : (size_t)kFatFixClusters * sizeof(uint32_t));
    return (uint64_t)(cap_need(repair) - rest - more) * 8;
}

uint32_t fat_scale(const FatGeom& g, bool repair)
{
    uint64_t w = window_of(g, repair), p = (g.max_cluster + w - 1) / w;
    uint64_t u = ((uint64_t)g.max_cluster - 2 + kFatUnitClusters - 1) / kFatUnitClusters;
    return (uint32_t)(p > u ? p : u);
}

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
    void clear(uint32_t i) { p_[i >> 3] &= (uint8_t)~(1 << (i & 7)); }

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
    uint32_t cluster, block, next, zeros, start, at_i;
    uint64_t at;
    bool scanned, first;
    uint8_t place, sum, name, seen;
    uint8_t subs[kUnit / 32 / 8];
};

constexpr uint32_t kLfnMax = 20;
constexpr size_t kNamed = 16, kPathCap = 1024;

struct Slot {
    uint64_t off;
    uint8_t e[32];
};

enum : uint8_t { kAtOther, kAtCard, kAtSvc, kAtArt, kAtOwn };

struct List {
    Buf<uint32_t> b;
    uint32_t n = 0, cap = 0;
    bool make(FatAlloc& a, uint32_t c)
    {
        cap = c;
        return b.make(a, c);
    }
    void add(uint32_t v)
    {
        if (n < cap)
            b.p[n] = v;
        n++;
    }
    const uint32_t* begin() const { return b.p; }
    const uint32_t* end() const { return b.p + (n < cap ? n : cap); }
};

struct Trim {
    uint64_t off;
    uint8_t e[32];
    uint32_t keep, kept;
    bool cut;
};

constexpr uint32_t kReviveCands = 4;

struct Revive {
    uint64_t off;
    uint8_t e[32];
    uint32_t start[kReviveCands], size[kReviveCands], n;
};

struct Scan {
    List lost, mirror, heads, tail, into, split;
    uint32_t ends[kFatFixHeads], from[kFatFixHeads], slots = 0, longs = 0;
    uint32_t order[kFatFixHeads], orders = 0;
    Slot del[kFatFixHeads * (kLfnMax + 1)];
    uint32_t dels = 0;
    Trim trims[kFatFixHeads];
    uint32_t ntrims = 0, twins = 0;
    Revive revives[kFatFixHeads];
    uint32_t nrevives = 0, deads = 0;
    bool entry1 = false, lostdir = false, cycle = false, knot = false;
    const char* veto = nullptr;
    bool make(FatAlloc& a)
    {
        return lost.make(a, kFatFixClusters) && mirror.make(a, kFatFixClusters) && heads.make(a, kFatFixFew) &&
               tail.make(a, kFatFixClusters) && into.make(a, kFatFixClusters) && split.make(a, kFatFixFew);
    }
    void drop(FatAlloc& a)
    {
        lost.b.drop(a);
        mirror.b.drop(a);
        heads.b.drop(a);
        tail.b.drop(a);
        into.b.drop(a);
        split.b.drop(a);
    }
    uint32_t cuts() const { return slots < kFatFixHeads ? slots : kFatFixHeads; }
    void end(uint32_t keep, uint32_t at)
    {
        if (slots < kFatFixHeads) {
            ends[slots] = keep;
            from[slots] = at;
        }
        slots++;
    }
};

class Checker {
public:
    Checker(FatReader& r, FatAlloc& a, FatCheck& c, Scan* scan = nullptr, FatProgress* prog = nullptr,
            int64_t until = 0)
        : r_(r), a_(a), c_(c), g_(c.g), scan_(scan), prog_(prog), until_(until)
    {
    }
    ~Checker()
    {
        b_bits_.drop(a_);
        flags_.drop(a_);
        own_.b.drop(a_);
        loop_.drop(a_);
        crc_.drop(a_);
        crc2_.drop(a_);
        c1_.drop(a_);
        c2_.drop(a_);
        lru_.drop(a_);
        unit_.drop(a_);
        stack_.drop(a_);
    }
    void run();
    uint32_t* crc1() { return crc_.p; }
    uint32_t* crc2() { return crc2_.p; }
    const uint8_t* fsinfo() const { return fsinfo_; }
    bool lost_chain(uint32_t start, uint64_t want, std::vector<uint32_t>& out)
    {
        uint32_t c = start, v = 0, bad = bad_value(g_.bits);
        for (uint64_t n = 1;; n++) {
            if (c < 2 || c >= g_.max_cluster || !lost_at(c) || out.size() >= kFatFixClusters || !fat(c, &v))
                return false;
            out.push_back(c);
            if (v > bad)
                return n == want;
            if (v == 0 || v == bad || n >= want)
                return false;
            c = v;
        }
    }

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
        if (until_ && now_ms() >= until_)
            return fail(kFatNotChecked, "time");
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
    bool phase_ln(const char* phase, bool l3);
    bool fat(uint32_t c, uint32_t* v);
    bool walked(uint64_t n, bool page)
    {
        if (!pass_) {
            c_.walk_reads++;
            c_.walk_bytes += n;
        }
        walk_ += n;
        if (!blocked_ && c_.blocking()) {
            blocked_ = true;
            c_.budget = charged_ + kBudgetFloor;
        }
        if (page || blocked_)
            charged_ += n;
        if (charged_ > c_.budget || walk_ > kWalkCap + range_bytes_)
            return fail(kFatNotChecked, "budget");
        return true;
    }
    bool seen(uint32_t c) const { return c - lo_ < span_ && b_bits_.get(c - lo_); }
    void see(uint32_t c)
    {
        if (c - lo_ < span_)
            b_bits_.set(c - lo_);
    }
    void unsee(uint32_t c)
    {
        if (c - lo_ < span_)
            b_bits_.clear(c - lo_);
    }
    uint32_t* loop_at(size_t slot) { return loop_.p ? loop_.p + slot * 3 : nullptr; }
    void loop_from(size_t slot, uint32_t start)
    {
        if (uint32_t* s = loop_at(slot)) {
            s[0] = start;
            s[1] = 1;
            s[2] = 0;
        }
    }
    size_t lost_ix(uint32_t c) const
    {
        const uint32_t* at = std::lower_bound(lost_->begin(), lost_->end(), c);
        return at != lost_->end() && *at == c ? (size_t)(at - lost_->begin()) : SIZE_MAX;
    }
    bool step(uint32_t* c, bool* end, uint32_t* loop);
    void phase_lost();
    void heads();
    void order();
    bool cut_to(uint32_t c, uint32_t w) const;
    bool lost_at(uint32_t c) const;
    int file(uint32_t start, uint32_t size, uint8_t place, uint64_t off, const uint8_t* e);
    void trim(uint64_t off, const uint8_t* e, uint32_t keep, uint32_t kept, bool cut);
    void note(const char* form, uint32_t i);
    void path_of(uint32_t i, std::string& out);
    void twin(const Level& l, uint32_t i, const uint8_t* e);
    void revive(const Level& l, uint32_t i, uint32_t n, const uint8_t* e);
    bool enter(uint32_t start, uint8_t place, uint64_t at, uint32_t at_i);
    bool drop(const Level& l, uint32_t i, const uint8_t* e);
    bool load(const Level& l, uint32_t* n);
    bool scan(Level& l, uint32_t n);
    uint64_t unit_off(const Level& l) const;

    FatReader& r_;
    FatAlloc& a_;
    FatCheck& c_;
    const FatGeom& g_;
    int stop_ = 0;
    Scan* scan_;
    FatProgress* prog_;
    int64_t until_;
    uint64_t reached_ = 0, charged_ = 0, walk_ = 0;
    bool blocked_ = false;
    uint32_t pass_ = 0, passes_ = 1, lo_ = 0, span_ = 0;
    Bits b_bits_, flags_;
    List own_;
    List* lost_ = nullptr;
    Buf<uint32_t> crc_, crc2_, loop_;
    Buf<uint8_t> c1_, c2_, lru_, unit_;
    Buf<Level> stack_;
    int32_t tag_[kPages];
    uint32_t age_[kPages];
    uint32_t clock_ = 0;
    size_t range_bytes_ = 0;
    int top_ = 0, held_ = -1;
    uint8_t s0_[512], fsinfo_[512];
    uint8_t hit_[2][kUnit / 32 / 8], art_hit_[kUnit / 32 / 8], own_hit_[kUnit / 32 / 8];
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
    int bits = g_.bits;
    uint32_t low = low_mask(bits);
    size_t used_bytes = g_.fat_bytes();
    bool pad = (uint64_t)g_.max_cluster * (uint64_t)bits % 8 != 0;
    range_bytes_ = page_count(g_) * kPage;
    if (range_bytes_ > (uint64_t)g_.fat_len * 512)
        range_bytes_ = (size_t)g_.fat_len * 512;
    bool two = scan_ && g_.fats == 2;
    if (prog_)
        prog_->begin("f", range_bytes_);
    if (!crc_.make(a_, page_count(g_)) || !c1_.make(a_, kChunk) || (g_.fats == 2 && !c2_.make(a_, kChunk)) ||
        (two && !crc2_.make(a_, page_count(g_)))) {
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
        if (prog_)
            prog_->at(off + n);
        for (size_t p = 0; p < n; p += kPage) {
            crc_.p[(off + p) / kPage] = crc32(c1_.p + p, n - p < kPage ? n - p : kPage);
            if (two)
                crc2_.p[(off + p) / kPage] = crc32(c2_.p + p, n - p < kPage ? n - p : kPage);
        }
        if (g_.fats == 2)
            for (size_t s = 0; s < n && off + s < used_bytes; s += 512) {
                size_t m = used_bytes - (off + s) < 512 ? used_bytes - (off + s) : 512;
                if (m > n - s)
                    m = n - s;
                size_t half = pad && off + s + m == used_bytes;
                if (memcmp(c1_.p + s, c2_.p + s, m - half) != 0 ||
                    (half && ((c1_.p[s + m - 1] ^ c2_.p[s + m - 1]) & 0x0F)))
                    c_.fat2_sectors++;
            }
        uint32_t first = (uint32_t)((uint64_t)off * 8 / (uint64_t)bits);
        uint32_t last = (uint32_t)((uint64_t)(off + n) * 8 / (uint64_t)bits);
        if (last > g_.max_cluster)
            last = g_.max_cluster;
        for (uint32_t c = first; c < last; c++) {
            uint32_t v = fat_entry(c1_.p + (size_t)(c - first) * (size_t)bits / 8, c, bits) & low;
            if (c == 0) {
                f1_ok = (v & extd(g_.bits)) == extd(g_.bits);
                if (g_.fats == 2) {
                    uint32_t w = entry_at(c2_.p, 0, g_.bits);
                    f2_ok = (w & extd(g_.bits)) == extd(g_.bits);
                }
                continue;
            }
            if (c == 1) {
                uint32_t cb = clean_bit(g_.bits);
                c_.dirty_fat1 = cb && !(v & cb);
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
    c_.has_crc = true;
    c_.fat_crc = crc32(crc_.p, page_count(g_) * 4);
    c_.ms_f = now_ms() - t0;
    if (prog_)
        prog_->end(range_bytes_);
}

bool Checker::fat(uint32_t c, uint32_t* v)
{
    size_t byte = (size_t)entry_off(c, g_.bits);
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
        if (!walked(n, true) || !read(g_.fat_off(0) + at, lru_.p + (size_t)slot * kPage, n))
            return false;
        if (crc32(lru_.p + (size_t)slot * kPage, n) != crc_.p[page])
            return fail(kFatMismatch, "mismatch");
        tag_[slot] = page;
    }
    age_[slot] = ++clock_;
    *v = entry_at(lru_.p + (size_t)slot * kPage + byte % kPage, c, g_.bits);
    return true;
}

bool Checker::step(uint32_t* c, bool* end, uint32_t* loop)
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
    if (seen(v)) {
        c_.revisit++;
        return false;
    }
    see(v);
    if (loop) {
        if (v == loop[0]) {
            c_.revisit++;
            return false;
        }
        if (++loop[2] == loop[1]) {
            loop[0] = v;
            loop[1] *= 2;
            loop[2] = 0;
        }
    }
    reached_++;
    *c = v;
    return true;
}

void Checker::trim(uint64_t off, const uint8_t* e, uint32_t keep, uint32_t kept, bool cut)
{
    if (off < (uint64_t)g_.data_start * 512)
        return;
    if (cut)
        c_.cut_free++;
    else
        c_.cut_short++;
    note("trim", (uint32_t)((off - unit_off(stack_.p[top_])) / 32));
    if (!scan_ || scan_->ntrims >= kFatFixHeads)
        return;
    Trim& t = scan_->trims[scan_->ntrims++];
    t.off = off;
    memcpy(t.e, e, 32);
    t.keep = keep;
    t.kept = kept;
    t.cut = cut;
}

int Checker::file(uint32_t start, uint32_t size, uint8_t place, uint64_t off, const uint8_t* e)
{
    bool ours = place == kAtSvc || place == kAtArt;
    if (!pass_) {
        c_.files++;
        if (!blocked_)
            c_.budget += kPage;
    }
    if (start == 0) {
        if (size > 0)
            c_.start0_size++;
        return 0;
    }
    if (start < 2 || start >= g_.max_cluster) {
        c_.start_range++;
        return 0;
    }
    if (seen(start)) {
        c_.revisit++;
        return 1;
    }
    see(start);
    reached_++;
    uint64_t want = ((uint64_t)size + g_.csize() - 1) / g_.csize(), n = 1;
    uint32_t c = start, keep = start, prev = start, from = scan_ ? scan_->tail.n : 0, frees = c_.into_free;
    bool end = false, cut = ours && size && scan_ && !pass_;
    loop_from(kLoopSlots - 1, start);
    for (;;) {
        uint32_t at = c;
        if (!step(&c, &end, loop_at(kLoopSlots - 1)) || end)
            break;
        prev = at;
        n++;
        if (n == want)
            keep = c;
        else if (n > want && cut)
            scan_->tail.add(c);
    }
    if (cut && (stop_ || !end))
        scan_->tail.n = from;
    if (!stop_ && !end && !pass_ && n >= 2 && n - 1 < want && c_.into_free > frees)
        trim(off, e, prev, (uint32_t)(n - 1), true);
    if (!stop_ && !end && !pass_ && n == 1 && c_.into_free > frees)
        return 2;
    if (stop_ || !end || pass_)
        return 0;
    if (size == 0)
        c_.size0_start++;
    else if (n < want) {
        c_.short_chain++;
        trim(off, e, c, (uint32_t)n, false);
    } else if (n > want && !ours)
        c_.long_chain++;
    else if (n > want) {
        if (place == kAtArt)
            c_.long_art++;
        else
            c_.long_svc++;
        if (scan_) {
            scan_->end(keep, from);
            scan_->longs++;
        }
    }
    return 0;
}

bool Checker::enter(uint32_t start, uint8_t place, uint64_t at, uint32_t at_i)
{
    if (!pass_) {
        c_.dirs++;
        if (!blocked_)
            c_.budget += kPage;
    }
    if (start < 2 || start >= g_.max_cluster) {
        c_.start_range++;
        return false;
    }
    if (seen(start)) {
        c_.revisit++;
        return false;
    }
    if (passes_ > 1 && !pass_)
        for (int i = 0; i <= top_; i++)
            if (stack_.p[i].start == start) {
                c_.revisit++;
                return false;
            }
    see(start);
    reached_++;
    if (top_ >= kDepthCap) {
        c_.depth++;
        return false;
    }
    Level& l = stack_.p[++top_];
    l.cluster = l.start = start;
    l.block = l.zeros = 0;
    l.scanned = false;
    l.first = true;
    l.place = place;
    l.name = l.seen = 0;
    l.at = at;
    l.at_i = at_i;
    loop_from((size_t)top_, start);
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
    if (!walked(m, false) || !read(unit_off(l), unit_.p, m))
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

bool edit_before(const FatEdit& a, const FatEdit& b) { return a.off < b.off; }

bool skipped(const uint8_t* e)
{
    return e[0] == 0 || e[0] == 0xE5 || (e[11] & 0x08) || !memcmp(e, ".          ", 11) ||
           !memcmp(e, "..         ", 11);
}

char shown(uint8_t c, bool lower) { return (char)(lower && c >= 'A' && c <= 'Z' ? c + 32 : c); }

size_t short_name(const uint8_t* e, char* n)
{
    size_t len = 0, k = 0;
    for (int i = 0; i < 8 && e[i]; i++) {
        n[k++] = i == 0 && e[i] == 0x05 ? (char)0xE5 : shown(e[i], e[12] & 0x08);
        if (e[i] != ' ')
            len = k;
    }
    n[len] = '.';
    k = len + 1;
    for (int i = 8; i < 11 && e[i]; i++) {
        n[k++] = shown(e[i], e[12] & 0x10);
        if (e[i] != ' ')
            len = k;
    }
    return len;
}

bool lfn_is(const uint8_t* e, const char* want)
{
    static const int at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
    size_t n = strlen(want);
    if (le16(e + 26))
        return false;
    for (size_t i = 0; i < 13; i++)
        if (le16(e + at[i]) != (i < n ? (uint8_t)want[i] : i == n ? 0 : 0xFFFF))
            return false;
    return true;
}

uint8_t alias_sum(const uint8_t* e)
{
    uint8_t s = 0;
    for (int i = 0; i < 11; i++)
        s = (uint8_t)(((s & 1) << 7) + (s >> 1) + e[i]);
    return s;
}

size_t long_name(const uint8_t* unit, uint32_t i, uint16_t* out, uint32_t* run)
{
    static const int at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
    uint8_t sum = alias_sum(unit + (size_t)i * 32);
    size_t len = 0;
    for (uint32_t k = 1; k <= kLfnMax && k <= i; k++) {
        const uint8_t* x = unit + (size_t)(i - k) * 32;
        if (x[11] != 0x0F || x[13] != sum || (x[0] & 0x3F) != k)
            return 0;
        for (int c = 0; c < 13; c++) {
            uint16_t v = le16(x + at[c]);
            if (v == 0 || v == 0xFFFF)
                break;
            out[len++] = v;
        }
        if (x[0] & 0x40) {
            *run = k;
            return len;
        }
    }
    return 0;
}

void name_put(const uint8_t* unit, uint32_t i, std::string& out)
{
    uint16_t u[kLfnMax * 13];
    uint32_t run = 0;
    size_t n = long_name(unit, i, u, &run);
    for (size_t k = 0; k < n; k++) {
        uint32_t c = u[k];
        if (c >= 0xD800 && c < 0xDC00 && k + 1 < n && u[k + 1] >= 0xDC00 && u[k + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (u[++k] - 0xDC00u);
        utf8_put(out, c < 0x20 || (c >= 0xD800 && c < 0xE000) ? (uint32_t)'?' : c);
    }
    if (n)
        return;
    char s[12];
    size_t len = short_name(unit + (size_t)i * 32, s);
    for (size_t k = 0; k < len; k++)
        out += (uint8_t)s[k] < 0x20 || (uint8_t)s[k] >= 0x80 ? '?' : s[k];
}

void Checker::note(const char* form, uint32_t i)
{
    if (c_.named.size() >= kNamed)
        return;
    std::string p;
    path_of(i, p);
    if (p.size() > kPathCap) {
        size_t at = p.size() - kPathCap;
        while (at < p.size() && ((uint8_t)p[at] & 0xC0) == 0x80)
            at++;
        p = "..." + p.substr(at);
    }
    c_.named.push_back(std::string(form) + " " + p);
}

void Checker::path_of(uint32_t i, std::string& out)
{
    uint8_t got[(kLfnMax + 1) * 32];
    for (int k = 1; k <= top_; k++) {
        const Level& d = stack_.p[k];
        uint32_t back = d.at_i < kLfnMax ? d.at_i : kLfnMax;
        out += '/';
        if (r_.read(d.at - (uint64_t)back * 32, got, ((size_t)back + 1) * 32))
            out += '?';
        else
            name_put(got, back, out);
    }
    out += '/';
    name_put(unit_.p, i, out);
}

bool temp_of(const uint16_t* t, size_t lt, const uint16_t* n, size_t ln)
{
    static const char* const kTemps[] = {".tmp", ".part", ".new"};
    for (const char* s : kTemps) {
        size_t ls = strlen(s);
        if (lt != ln + ls || memcmp(t, n, ln * 2))
            continue;
        bool same = true;
        for (size_t k = 0; k < ls && same; k++)
            same = t[ln + k] == (uint16_t)(uint8_t)s[k];
        if (same)
            return true;
    }
    return false;
}

void Checker::twin(const Level& l, uint32_t i, const uint8_t* e)
{
    uint32_t start = entry_start(e, g_.bits), size = le32(e + 28), ra = 0, rb = 0;
    uint16_t a[kLfnMax * 13], b[kLfnMax * 13];
    size_t la = long_name(unit_.p, i, a, &ra);
    if (!la)
        return;
    for (uint32_t j = 0; j < i; j++) {
        const uint8_t* x = unit_.p + (size_t)j * 32;
        if (skipped(x) || (x[11] & 0x10) || entry_start(x, g_.bits) != start || le32(x + 28) != size)
            continue;
        size_t lb = long_name(unit_.p, j, b, &rb);
        int t = !lb ? 0 : temp_of(a, la, b, lb) ? 1 : temp_of(b, lb, a, la) ? 2 : 0;
        if (!t)
            continue;
        uint32_t k = t == 1 ? i : j, run = t == 1 ? ra : rb;
        c_.twin_temp++;
        note("twin", k);
        if (!scan_ || scan_->dels + run + 1 > kFatFixHeads * (kLfnMax + 1))
            return;
        for (uint32_t m = 0; m <= run; m++) {
            Slot& s = scan_->del[scan_->dels++];
            s.off = unit_off(l) + (uint64_t)(k - m) * 32;
            memcpy(s.e, unit_.p + (size_t)(k - m) * 32, 32);
        }
        scan_->twins++;
        return;
    }
}

bool short_lead(int b)
{
    return b == 0x05 || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') ||
           (b > 0x20 && b < 0x7F && strchr("!#$%&'()-@^_`{}~", b));
}

size_t gone_name(const uint8_t* unit, uint32_t j, uint16_t* out)
{
    static const int at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
    const uint8_t* e = unit + (size_t)j * 32;
    if (j == 0 || unit[(size_t)(j - 1) * 32 + 11] != 0x0F)
        return 0;
    uint8_t sum = unit[(size_t)(j - 1) * 32 + 13], t[11];
    memcpy(t, e, 11);
    bool named = false;
    for (int b = 1; b < 256 && !named; b++) {
        t[0] = (uint8_t)b;
        named = alias_sum(t) == sum && short_lead(b);
    }
    if (!named)
        return 0;
    size_t len = 0;
    for (uint32_t k = 1; k <= kLfnMax; k++) {
        const uint8_t* x = k <= j ? unit + (size_t)(j - k) * 32 : nullptr;
        if (!x || x[11] != 0x0F || x[0] != 0xE5 || x[13] != sum)
            return len && len % 13 == 0 ? len : 0;
        for (int c = 0; c < 13; c++) {
            uint16_t v = le16(x + at[c]);
            if (v == 0 || v == 0xFFFF)
                return len;
            out[len++] = v;
        }
    }
    return 0;
}

void Checker::revive(const Level& l, uint32_t i, uint32_t n, const uint8_t* e)
{
    uint16_t a[kLfnMax * 13], b[kLfnMax * 13];
    uint32_t ra = 0;
    size_t la = long_name(unit_.p, i, a, &ra);
    Revive r{};
    for (uint32_t j = 0; la && j < n && r.n < kReviveCands; j++) {
        const uint8_t* x = unit_.p + (size_t)j * 32;
        if (j == i || x[0] != 0xE5 || x[11] == 0x0F || (x[11] & 0x18))
            continue;
        uint32_t start = entry_start(x, g_.bits), size = le32(x + 28);
        size_t lb = size && start >= 2 && start < g_.max_cluster ? gone_name(unit_.p, j, b) : 0;
        if (!lb || !temp_of(b, lb, a, la))
            continue;
        r.start[r.n] = start;
        r.size[r.n++] = size;
    }
    if (!r.n) {
        uint32_t v = 0;
        bool ours = l.place == kAtCard || l.place == kAtSvc || l.place == kAtArt || l.place == kAtOwn;
        bool one = l.first && fat(l.cluster, &v) && v > bad_value(g_.bits);
        if (!ours || !one || i == 0 || !(la || unit_.p[(size_t)(i - 1) * 32 + 11] != 0x0F)) {
            c_.dead_user++;
            note(ours ? "dead" : "user", i);
            return;
        }
        c_.dead_ours++;
        note("drop", i);
        if (!scan_ || scan_->dels + ra + 1 > kFatFixHeads * (kLfnMax + 1))
            return;
        for (uint32_t m = 0; m <= ra; m++) {
            Slot& s = scan_->del[scan_->dels++];
            s.off = unit_off(l) + (uint64_t)(i - m) * 32;
            memcpy(s.e, unit_.p + (size_t)(i - m) * 32, 32);
        }
        scan_->deads++;
        return;
    }
    c_.twin_dead++;
    note("revive", i);
    if (!scan_ || scan_->nrevives >= kFatFixHeads)
        return;
    r.off = unit_off(l) + (uint64_t)i * 32;
    memcpy(r.e, e, 32);
    scan_->revives[scan_->nrevives++] = r;
}

int named(Level& l, const uint8_t* e, const char* const* want, int n)
{
    int lfn = l.name;
    l.name = 0;
    if (e[0] == 0xE5)
        return 0;
    if (e[11] == 0x0F) {
        for (int k = 0; k < n && e[0] == 0x41; k++)
            if (lfn_is(e, want[k])) {
                l.name = (uint8_t)(k + 1);
                l.sum = e[13];
            }
        return 0;
    }
    char s[12];
    size_t len = e[0] && !(e[11] & 0x08) ? short_name(e, s) : 0;
    for (int k = 0; k < n && len; k++)
        if (strlen(want[k]) == len && !memcmp(s, want[k], len))
            return k + 1;
    return len && lfn && alias_sum(e) == l.sum ? lfn : 0;
}

bool Checker::scan(Level& l, uint32_t n)
{
    static const char* const kRoots[] = {kCardDir, "funeos-backup", "funeos-logs"};
    static const char* const kTiers[] = {"svc", "art"};
    bool look = top_ == 0 || l.place == kAtCard;
    memset(l.subs, 0, sizeof l.subs);
    if (top_ < 2)
        memset(hit_[top_], 0, sizeof hit_[0]);
    if (top_ == 1)
        memset(art_hit_, 0, sizeof art_hit_);
    if (top_ == 0)
        memset(own_hit_, 0, sizeof own_hit_);
    bool live = false, wiped = false;
    for (uint32_t i = 0; i < n && !stop_; i++) {
        const uint8_t* e = unit_.p + (size_t)i * 32;
        if (e[0] && e[0] != 0xE5) {
            live = true;
            wiped = wiped || e[11] == 0xFF;
        }
        int k = !look ? 0 : top_ == 0 ? named(l, e, kRoots, 3) : named(l, e, kTiers, 2);
        bool hit = k && !(l.seen >> (k - 1) & 1);
        if (k)
            l.seen |= (uint8_t)(1 << (k - 1));
        if (skipped(e))
            continue;
        if (e[11] & 0x10) {
            l.subs[i >> 3] |= (uint8_t)(1 << (i & 7));
            if (hit)
                (top_ == 0 && k > 1 ? own_hit_ : k == 2 ? art_hit_ : hit_[top_])[i >> 3] |= (uint8_t)(1 << (i & 7));
        } else {
            int r = file(entry_start(e, g_.bits), le32(e + 28), l.place, unit_off(l) + (uint64_t)i * 32, e);
            if (r == 1 && !pass_ && l.cluster)
                twin(l, i, e);
            else if (r == 2 && l.cluster)
                revive(l, i, n, e);
        }
    }
    bool zero = !live && l.cluster;
    bool dots = n >= 2 && !memcmp(unit_.p, ".          ", 11) && !memcmp(unit_.p + 32, "..         ", 11);
    for (size_t b = 0; zero && b < (size_t)n * 32; b++)
        zero = !unit_.p[b];
    uint32_t erased = wiped || (l.first && !dots);
    if (!erased && zero) {
        l.zeros++;
    } else if (live) {
        erased += l.zeros;
        l.zeros = 0;
    }
    l.first = false;
    if (!pass_) {
        if (l.place == kAtArt && top_ >= 3)
            c_.erased_art += erased;
        else
            c_.erased += erased;
    }
    l.scanned = true;
    l.next = 0;
    return !stop_;
}

bool Checker::drop(const Level& l, uint32_t i, const uint8_t* e)
{
    uint32_t back = i < kLfnMax ? i : kLfnMax, run = 0;
    uint8_t got[(kLfnMax + 1) * 32];
    const uint8_t* p = unit_.p + (size_t)(i - back) * 32;
    uint64_t at = unit_off(l) + (uint64_t)(i - back) * 32;
    if (held_ != top_) {
        size_t m = ((size_t)back + 1) * 32;
        if (!walked(m, false) || !read(at, got, m))
            return false;
        p = got;
    }
    uint8_t sum = alias_sum(e);
    bool more = true;
    for (uint32_t j = 1; j <= back && more; j++) {
        const uint8_t* x = p + (size_t)(back - j) * 32;
        if (x[11] != 0x0F || x[13] != sum || (x[0] & 0xBF) != j)
            more = false;
        else if (x[0] & 0x40)
            run = j;
        more = more && !run;
    }
    if (more && back == i) {
        c_.into_free++;
        return true;
    }
    if (pass_)
        return true;
    if (scan_ && c_.art_drop < kFatFixHeads && scan_->dels + run + 1 <= kFatFixHeads * (kLfnMax + 1))
        for (uint32_t j = 0; j <= run; j++) {
            Slot& s = scan_->del[scan_->dels++];
            s.off = at + (uint64_t)(back - j) * 32;
            memcpy(s.e, j ? p + (size_t)(back - j) * 32 : e, 32);
        }
    c_.art_drop++;
    return true;
}

void Checker::phase_d()
{
    int64_t t0 = now_ms();
    if (!pass_)
        c_.budget = (uint64_t)range_bytes_ * 8 > kBudgetFloor ? (uint64_t)range_bytes_ * 8 : kBudgetFloor;
    if (!b_bits_.make(a_, span_) || (!lru_.p && !lru_.make(a_, (size_t)kPages * kPage)) ||
        (!unit_.p && !unit_.make(a_, kUnit)) || !stack_.make(a_, kDepthCap + 1)) {
        nomem();
        return;
    }
    for (int i = 0; i < kPages; i++) {
        tag_[i] = -1;
        age_[i] = 0;
    }
    top_ = 0;
    Level& root = stack_.p[0];
    root.cluster = root.start = g_.bits == 32 ? g_.root_cluster : 0;
    root.block = root.zeros = 0;
    root.scanned = root.first = false;
    root.place = kAtOther;
    root.name = root.seen = 0;
    reached_ = 0;
    if (g_.bits == 32) {
        see(g_.root_cluster);
        reached_++;
    }
    loop_from(0, root.cluster);
    uint64_t used = (uint64_t)g_.max_cluster - 2 - c_.free - c_.bad;
    if (prog_)
        prog_->begin("d", used);
    uint32_t n = 0;
    while (top_ >= 0 && !stop_) {
        Level& l = stack_.p[top_];
        if (!l.scanned) {
            if (prog_)
                prog_->at(reached_);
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
                if (!walked(32, false) || !read(unit_off(l) + (uint64_t)i * 32, one, 32))
                    return;
                e = one;
            }
            uint8_t place = l.place == kAtSvc || l.place == kAtArt              ? l.place
                            : l.place == kAtCard || l.place == kAtOwn ? kAtOwn
                                                                      : kAtOther;
            if (top_ < 2 && (hit_[top_][i >> 3] >> (i & 7) & 1))
                place = top_ == 0 ? kAtCard : kAtSvc;
            else if (top_ == 1 && (art_hit_[i >> 3] >> (i & 7) & 1))
                place = kAtArt;
            else if (top_ == 0 && (own_hit_[i >> 3] >> (i & 7) & 1))
                place = kAtOwn;
            uint32_t s = entry_start(e, g_.bits), v = 1;
            if (place == kAtArt && top_ >= 2 && s >= 2 && s < g_.max_cluster && !seen(s) && !fat(s, &v))
                return;
            if (v == 0) {
                if (!drop(l, i, e))
                    return;
                continue;
            }
            enter(s, place, unit_off(l) + (uint64_t)i * 32, i);
            continue;
        }
        l.scanned = false;
        if (l.cluster == 0) {
            l.block++;
            continue;
        }
        uint32_t c = l.cluster;
        bool end = false;
        if (!step(&c, &end, loop_at((size_t)top_)) || end) {
            if (stop_)
                return;
            top_--;
            continue;
        }
        uint32_t v = 1;
        if (l.place == kAtArt && top_ >= 3 && !fat(c, &v))
            return;
        if (v == 0) {
            unsee(c);
            reached_--;
            if (!pass_) {
                c_.art_cut++;
                if (scan_)
                    scan_->end(l.cluster, scan_->tail.n);
            }
            top_--;
            continue;
        }
        l.cluster = c;
    }
    if (stop_)
        return;
    if (!scan_) {
        lru_.drop(a_);
        unit_.drop(a_);
    }
    stack_.drop(a_);
    c_.ms_d += now_ms() - t0;
    if (prog_)
        prog_->end(reached_);
}

void Checker::phase_l()
{
    int64_t t0 = now_ms();
    bool two = scan_ && g_.fats == 2 && c_.fat2_sectors;
    size_t chunk = two ? kChunk / 2 : kChunk;
    int bits = g_.bits;
    uint32_t hi = lo_ + span_;
    size_t from = (size_t)(entry_off(lo_, bits) / kPage * kPage);
    size_t to = (size_t)((((uint64_t)hi * (uint64_t)bits + 7) / 8 + kPage - 1) / kPage * kPage);
    if (to > range_bytes_)
        to = range_bytes_;
    if (prog_)
        prog_->begin("l", to - from);
    if (!c1_.make(a_, chunk) || (two && !c2_.make(a_, chunk))) {
        nomem();
        return;
    }
    uint32_t bad = bad_value(bits), low = low_mask(bits), flags = entry1_flags(bits);
    for (size_t off = from; off < to; off += chunk) {
        size_t n = to - off < chunk ? to - off : chunk;
        if (!read(g_.fat_off(0) + off, c1_.p, n))
            return;
        r_.done(g_.fat_off(0) + off, n);
        if (two) {
            if (!read(g_.fat_off(1) + off, c2_.p, n))
                return;
            r_.done(g_.fat_off(1) + off, n);
        }
        if (prog_)
            prog_->at(off - from + n);
        for (size_t p = 0; p < n; p += kPage)
            if (crc32(c1_.p + p, n - p < kPage ? n - p : kPage) != crc_.p[(off + p) / kPage] ||
                (two && crc32(c2_.p + p, n - p < kPage ? n - p : kPage) != crc2_.p[(off + p) / kPage])) {
                fail(kFatMismatch, "mismatch");
                return;
            }
        uint32_t first = (uint32_t)((uint64_t)off * 8 / (uint64_t)bits);
        uint32_t last = (uint32_t)((uint64_t)(off + n) * 8 / (uint64_t)bits);
        if (last > hi)
            last = hi;
        for (uint32_t c = first < lo_ ? lo_ : first; c < last; c++) {
            size_t at = (size_t)(c - first) * (size_t)bits / 8;
            uint32_t raw1 = fat_entry(c1_.p + at, c, bits), v = raw1 & low;
            uint32_t raw2 = two ? fat_entry(c2_.p + at, c, bits) : raw1;
            if (raw1 != raw2) {
                uint32_t w = raw2 & low;
                if (c == 0)
                    scan_->veto = "veto";
                else if (c == 1) {
                    if (((raw1 ^ raw2) & ~flags) != 0)
                        scan_->veto = "veto";
                    else
                        scan_->entry1 = true;
                } else if (v == w) {
                } else if (seen(c) && v != bad && w != bad && cut_to(c, w)) {
                } else if (seen(c) || v == bad || w == bad) {
                    scan_->veto = "veto";
                } else if (v == 0) {
                    scan_->mirror.add(c);
                } else {
                    scan_->split.add(c);
                }
            }
            if (c < 2 || v == 0 || v == bad || seen(c))
                continue;
            c_.lost++;
            if (lost_)
                lost_->add(c);
            if (scan_ && passes_ == 1 && v >= 2 && v < g_.max_cluster && seen(v))
                scan_->into.add(c);
            if (v < 2 || (v < bad && v >= g_.max_cluster))
                c_.range_lost++;
        }
    }
    c2_.drop(a_);
    if (prog_)
        prog_->end(to - from);
    if (passes_ == 1) {
        if (c_.lost && !phase_ln("l2", false))
            return;
        if (c_.lost && scan_ && scan_->lost.n <= kFatFixClusters) {
            if (prog_)
                prog_->begin("l3", scan_->lost.n);
            for (uint32_t c : scan_->lost)
                if (!b_bits_.get(c)) {
                    c_.lost_chains++;
                    scan_->heads.add(c);
                }
            if (prog_)
                prog_->end(scan_->lost.n);
        } else if (c_.lost && !phase_ln("l3", true)) {
            return;
        }
    }
    c1_.drop(a_);
    c_.ms_l += now_ms() - t0;
}

void Checker::phase_lost()
{
    int64_t t0 = now_ms();
    const List& lost = *lost_;
    if (!c_.lost || lost.n > kFatFixClusters)
        return;
    if (!flags_.make(a_, lost.n) || !c1_.make(a_, kChunk)) {
        nomem();
        return;
    }
    if (prog_)
        prog_->begin("l2", range_bytes_);
    int bits = g_.bits;
    uint32_t bad = bad_value(bits), low = low_mask(bits), lo = *lost.begin(), hi = lost.end()[-1];
    for (size_t off = 0; off < range_bytes_; off += kChunk) {
        size_t n = range_bytes_ - off < kChunk ? range_bytes_ - off : kChunk;
        if (!read(g_.fat_off(0) + off, c1_.p, n))
            return;
        r_.done(g_.fat_off(0) + off, n);
        if (prog_)
            prog_->at(off + n);
        for (size_t p = 0; p < n; p += kPage)
            if (crc32(c1_.p + p, n - p < kPage ? n - p : kPage) != crc_.p[(off + p) / kPage]) {
                fail(kFatMismatch, "mismatch");
                return;
            }
        uint32_t first = (uint32_t)((uint64_t)off * 8 / (uint64_t)bits);
        uint32_t last = (uint32_t)((uint64_t)(off + n) * 8 / (uint64_t)bits);
        if (last > g_.max_cluster)
            last = g_.max_cluster;
        for (uint32_t c = first < 2 ? 2 : first; c < last; c++) {
            uint32_t v = fat_entry(c1_.p + (size_t)(c - first) * (size_t)bits / 8, c, bits) & low;
            size_t i = v >= lo && v <= hi && v < bad ? lost_ix(v) : SIZE_MAX;
            if (i != SIZE_MAX)
                flags_.set((uint32_t)i);
        }
    }
    if (prog_) {
        prog_->end(range_bytes_);
        prog_->begin("l3", lost.n);
    }
    for (uint32_t i = 0; i < lost.n; i++)
        if (!flags_.get(i)) {
            c_.lost_chains++;
            if (scan_)
                scan_->heads.add(lost.b.p[i]);
        }
    if (prog_)
        prog_->end(lost.n);
    c1_.drop(a_);
    c_.ms_l += now_ms() - t0;
}

bool Checker::phase_ln(const char* phase, bool l3)
{
    if (prog_)
        prog_->begin(phase, range_bytes_);
    int bits = g_.bits;
    uint32_t bad = bad_value(bits), low = low_mask(bits);
    for (size_t off = 0; off < range_bytes_; off += c1_.n) {
        size_t n = range_bytes_ - off < c1_.n ? range_bytes_ - off : c1_.n;
        if (!read(g_.fat_off(0) + off, c1_.p, n))
            return false;
        r_.done(g_.fat_off(0) + off, n);
        if (prog_)
            prog_->at(off + n);
        for (size_t p = 0; p < n; p += kPage)
            if (crc32(c1_.p + p, n - p < kPage ? n - p : kPage) != crc_.p[(off + p) / kPage])
                return fail(kFatMismatch, "mismatch");
        uint32_t first = (uint32_t)((uint64_t)off * 8 / (uint64_t)bits);
        uint32_t last = (uint32_t)((uint64_t)(off + n) * 8 / (uint64_t)bits);
        if (last > g_.max_cluster)
            last = g_.max_cluster;
        for (uint32_t c = first < 2 ? 2 : first; c < last; c++) {
            uint32_t v = fat_entry(c1_.p + (size_t)(c - first) * (size_t)bits / 8, c, bits) & low;
            if (!l3 && v >= 2 && v < bad && v < g_.max_cluster) {
                b_bits_.set(v);
            } else if (l3 && v != 0 && v != bad && !b_bits_.get(c)) {
                c_.lost_chains++;
                if (scan_)
                    scan_->heads.add(c);
            }
        }
    }
    if (prog_)
        prog_->end(range_bytes_);
    return true;
}

void Checker::order()
{
    Scan& s = *scan_;
    uint32_t n = s.cuts(), per = g_.bits == 12 ? 1024 : 4096 / (uint32_t)g_.bits, sec[kFatFixHeads];
    bool before[kFatFixHeads][kFatFixHeads] = {}, done[kFatFixHeads] = {};
    for (uint32_t i = 0; i < n; i++)
        sec[i] = s.ends[i] / per;
    for (uint32_t i = 0; i < n && s.tail.n <= s.tail.cap; i++)
        for (uint32_t k = s.from[i]; k < (i + 1 < n ? s.from[i + 1] : s.tail.n); k++)
            for (uint32_t j = 0; j < n; j++)
                before[i][j] = before[i][j] || (sec[j] == s.tail.b.p[k] / per && sec[j] != sec[i]);
    for (;;) {
        uint32_t best = UINT32_MAX;
        for (uint32_t j = 0; j < n; j++) {
            bool ready = !done[j] && sec[j] < best;
            for (uint32_t m = 0; m < n && ready; m++)
                for (uint32_t k = 0; k < n && ready && sec[m] == sec[j]; k++)
                    ready = !before[k][m] || done[k];
            if (ready)
                best = sec[j];
        }
        if (best == UINT32_MAX)
            break;
        s.order[s.orders++] = best;
        for (uint32_t j = 0; j < n; j++)
            done[j] = done[j] || sec[j] == best;
    }
    for (uint32_t j = 0; j < n; j++)
        s.cycle = s.cycle || !done[j];
    std::sort(s.tail.b.p, s.tail.b.p + (s.tail.n < s.tail.cap ? s.tail.n : s.tail.cap));
    std::sort(s.ends, s.ends + n);
}

bool Checker::cut_to(uint32_t c, uint32_t w) const
{
    const Scan& s = *scan_;
    if (w == 0)
        return std::binary_search(s.tail.begin(), s.tail.end(), c);
    if (w != low_mask(g_.bits))
        return false;
    for (uint32_t i = 0; i < s.ntrims; i++)
        if (s.trims[i].cut && s.trims[i].keep == c)
            return true;
    return std::binary_search(s.ends, s.ends + s.cuts(), c);
}

bool Checker::lost_at(uint32_t c) const
{
    return scan_ && std::binary_search(scan_->lost.begin(), scan_->lost.end(), c);
}

void Checker::heads()
{
    uint32_t bad = bad_value(g_.bits);
    uint64_t done = 0;
    if (prog_)
        prog_->begin("heads", scan_->heads.n);
    for (uint32_t h : scan_->heads) {
        if (prog_)
            prog_->at(done++);
        uint32_t c = h, v;
        while (!stop_) {
            if (!fat(c, &v))
                return;
            if (v == 0 || v >= bad || v < 2 || v >= g_.max_cluster)
                break;
            if (passes_ == 1) {
                if (std::binary_search(scan_->into.begin(), scan_->into.end(), c)) {
                    scan_->knot = true;
                    return;
                }
                if (!b_bits_.get(v))
                    break;
                b_bits_.clear(v);
            } else {
                size_t i = lost_ix(v);
                if (i == SIZE_MAX) {
                    uint32_t w;
                    if (!fat(v, &w))
                        return;
                    if (w != 0 && w != bad) {
                        scan_->knot = true;
                        return;
                    }
                    break;
                }
                if (!flags_.get((uint32_t)i))
                    break;
                flags_.clear((uint32_t)i);
            }
            c = v;
        }
        size_t m = g_.csize();
        if (!walked(m, false) || !read(g_.cluster_off(h), unit_.p, m))
            return;
        bool dots = !memcmp(unit_.p, ".          ", 11) && !memcmp(unit_.p + 32, "..         ", 11);
        for (size_t i = 0; i < m / 32; i++) {
            const uint8_t* e = unit_.p + i * 32;
            if (e[0] == 0 || e[0] == 0xE5 || (dots && i < 2))
                continue;
            if (dots || ((e[11] & 0x3F) != 0x0F && !(e[11] & 0x08) && lost_at(entry_start(e, g_.bits)))) {
                scan_->lostdir = true;
                return;
            }
        }
    }
    for (const uint32_t* c = scan_->lost.begin(); c != scan_->lost.end(); c++)
        if (passes_ == 1 ? b_bits_.get(*c) : flags_.get((uint32_t)(c - scan_->lost.begin()))) {
            scan_->knot = true;
            return;
        }
    if (prog_)
        prog_->end(scan_->heads.n);
}

void Checker::run()
{
    uint64_t w = window_of(g_, scan_ != nullptr);
    passes_ = (uint32_t)((g_.max_cluster + w - 1) / w);
    if (prog_)
        prog_->need((scan_ ? 7 : 5) + 2 * (passes_ - 1));
    boot_sectors();
    if (!stop_)
        phase_f();
    lost_ = scan_ ? &scan_->lost : passes_ > 1 ? &own_ : nullptr;
    if (!stop_ && passes_ > 1 &&
        ((!scan_ && !own_.make(a_, kFatFixClusters)) || !loop_.make(a_, kLoopSlots * 3)))
        nomem();
    uint64_t charged = 0, walk = 0;
    uint32_t p = 0;
    for (; p < passes_ && !stop_ && !(p && c_.blocking()); p++) {
        pass_ = p;
        if (p == 1) {
            charged = charged_;
            walk = walk_;
            loop_.drop(a_);
        }
        if (p) {
            charged_ = walk_ = 0;
            b_bits_.drop(a_);
        }
        lo_ = (uint32_t)(p * w);
        span_ = (uint32_t)std::min<uint64_t>(w, g_.max_cluster - lo_);
        phase_d();
        if (!stop_ && scan_ && !p)
            order();
        if (!stop_)
            phase_l();
    }
    c_.partial = p < passes_;
    pass_ = 0;
    bool post = passes_ == 1;
    if (!post) {
        b_bits_.drop(a_);
        span_ = 0;
        charged_ = charged;
        walk_ = walk;
        post = !stop_ && p == passes_;
        if (post)
            phase_lost();
    }
    if (post && !stop_ && scan_ && c_.lost && scan_->lost.n <= kFatFixClusters &&
        (scan_->heads.n <= kFatFixHeads || scan_->lost.n <= kFatFixFew))
        heads();
    bool broken = c_.blocking() || ((c_.art_drop || c_.art_cut) && stop_ != kFatNotChecked);
    if (stop_)
        c_.exit = stop_ != kFatMismatch && broken ? kFatBlocking : stop_;
    else
        c_.exit = broken ? kFatBlocking : c_.report() ? kFatReport : kFatClean;
}

}

namespace {

constexpr uint64_t kWin = kFatWindow;
constexpr size_t kSpan = 3 * kPage;
constexpr int kWinSides = kFatWindows;
constexpr size_t kDirWins = kFatDirWindows, kRunPlan = 1024, kLogBlock = 64 << 10;

int64_t uptime_ms()
{
    timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

std::string hexs(const uint8_t* p, size_t n)
{
    static const char* d = "0123456789abcdef";
    std::string o(n * 2, '0');
    for (size_t i = 0; i < n; i++) {
        o[i * 2] = d[p[i] >> 4];
        o[i * 2 + 1] = d[p[i] & 15];
    }
    return o;
}

int nib(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

bool unhexs(const std::string& s, uint8_t* out, size_t n)
{
    if (s.size() != n * 2)
        return false;
    for (size_t i = 0; i < n; i++) {
        int a = nib(s[i * 2]), b = nib(s[i * 2 + 1]);
        if (a < 0 || b < 0)
            return false;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return true;
}

std::string hex32(uint32_t v)
{
    char b[12];
    snprintf(b, sizeof b, "%08x", v);
    return b;
}

bool parse32(const std::string& s, uint32_t* v)
{
    if (s.empty() || s.size() > 8)
        return false;
    uint32_t r = 0;
    for (char c : s) {
        int n = nib(c);
        if (n < 0)
            return false;
        r = r << 4 | (uint32_t)n;
    }
    *v = r;
    return true;
}

bool parse64(const std::string& s, uint64_t* v)
{
    if (s.empty() || s.size() > 20)
        return false;
    uint64_t r = 0;
    for (char c : s) {
        if (c < '0' || c > '9')
            return false;
        r = r * 10 + (uint64_t)(c - '0');
    }
    *v = r;
    return true;
}

std::string num(uint64_t v) { return std::to_string(v); }

std::string seal(const std::string& text) { return text + " " + hex32(crc32(text.data(), text.size())) + "\n"; }

bool unseal(const std::string& line, std::string* text)
{
    size_t sp = line.rfind(' ');
    uint32_t c;
    if (sp == std::string::npos || !parse32(line.substr(sp + 1), &c) || line.size() - sp - 1 != 8)
        return false;
    *text = line.substr(0, sp);
    return crc32(text->data(), text->size()) == c;
}

std::vector<std::string> words(const std::string& s)
{
    std::vector<std::string> w;
    for (size_t at = 0; at < s.size();) {
        size_t e = s.find(' ', at);
        if (e == std::string::npos)
            e = s.size();
        if (e > at)
            w.push_back(s.substr(at, e - at));
        at = e + 1;
    }
    return w;
}

std::vector<std::string> lines_of(const std::string& text, bool* torn)
{
    std::vector<std::string> out;
    size_t at = 0;
    for (;;) {
        size_t e = text.find('\n', at);
        if (e == std::string::npos)
            break;
        out.push_back(text.substr(at, e - at));
        at = e + 1;
    }
    if (torn)
        *torn = at < text.size();
    return out;
}

int state_off(const FatGeom& g) { return g.bits == 32 ? 65 : 37; }

void le32_put(uint8_t* p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

int fat_copy(const FatGeom& g, uint64_t s)
{
    if (s < g.reserved)
        return -1;
    uint64_t k = (s - g.reserved) / g.fat_len;
    return k < g.fats ? (int)k : -1;
}

std::string geom_text(const FatGeom& g)
{
    char b[200];
    snprintf(b, sizeof b, "%d %u %u %u %u %u %u %u %u %u %u %u %08x %u", g.bits, g.spc, g.reserved, g.fats, g.fat_len,
             g.root_entries, g.total, g.root_cluster, g.fsinfo, g.backup, g.data_start, g.max_cluster, g.serial,
             g.ext_flags);
    return b;
}

bool geom_parse(const std::vector<std::string>& w, size_t at, FatGeom* g)
{
    if (w.size() < at + 14)
        return false;
    uint64_t v[14];
    for (int i = 0; i < 14; i++) {
        uint32_t h;
        if (i == 12) {
            if (!parse32(w[at + i], &h))
                return false;
            v[i] = h;
        } else if (!parse64(w[at + i], &v[i]) || v[i] > 0xFFFFFFFFu) {
            return false;
        }
    }
    *g = FatGeom{};
    g->bits = (int)v[0];
    g->spc = (uint32_t)v[1];
    g->reserved = (uint32_t)v[2];
    g->fats = (uint32_t)v[3];
    g->fat_len = (uint32_t)v[4];
    g->root_entries = (uint32_t)v[5];
    g->total = (uint32_t)v[6];
    g->root_cluster = (uint32_t)v[7];
    g->fsinfo = (uint32_t)v[8];
    g->backup = (uint32_t)v[9];
    g->data_start = (uint32_t)v[10];
    g->max_cluster = (uint32_t)v[11];
    g->serial = (uint32_t)v[12];
    g->ext_flags = (uint16_t)v[13];
    return (g->bits == 12 || g->bits == 16 || g->bits == 32) && g->fats >= 1 && g->fats <= 2 && g->fat_len &&
           g->reserved && g->max_cluster > 2 && g->total > g->data_start;
}

bool same_geom(const FatGeom& a, const FatGeom& b) { return geom_text(a) == geom_text(b); }

std::string ranges_of(const uint8_t* before, const uint8_t* after)
{
    std::string o;
    for (size_t i = 0; i < 512;) {
        if (before[i] == after[i]) {
            i++;
            continue;
        }
        size_t j = i;
        while (j < 512 && before[j] != after[j])
            j++;
        o += (o.empty() ? "" : ",") + num(i) + "+" + hexs(after + i, j - i);
        i = j;
    }
    return o.empty() ? "-" : o;
}

bool apply_ranges(const std::string& r, uint8_t* sector)
{
    if (r == "-")
        return true;
    for (size_t at = 0; at < r.size();) {
        size_t e = r.find(',', at);
        if (e == std::string::npos)
            e = r.size();
        std::string part = r.substr(at, e - at);
        size_t plus = part.find('+');
        uint64_t off;
        if (plus == std::string::npos || !parse64(part.substr(0, plus), &off))
            return false;
        std::string h = part.substr(plus + 1);
        if (h.empty() || h.size() % 2 || off + h.size() / 2 > 512 || !unhexs(h, sector + off, h.size() / 2))
            return false;
        at = e + 1;
    }
    return true;
}

struct Pend {
    std::string vol;
    uint64_t run = 0, off = 0;
};

std::vector<Pend> pend_parse(const std::string& text, std::vector<std::string>* bad)
{
    std::vector<Pend> out;
    bool torn = false;
    bad->clear();
    for (auto& l : lines_of(text, &torn)) {
        std::string t;
        std::vector<std::string> w;
        Pend p;
        if (!unseal(l, &t) || (w = words(t)).size() != 3 || !parse64(w[1], &p.run) || !parse64(w[2], &p.off)) {
            bad->push_back(l);
            continue;
        }
        p.vol = w[0];
        out.push_back(p);
    }
    if (torn)
        bad->push_back(text.substr(text.rfind('\n') == std::string::npos ? 0 : text.rfind('\n') + 1));
    return out;
}

std::string pend_text(const std::vector<Pend>& v, const std::vector<std::string>& bad)
{
    std::string o;
    for (auto& l : bad)
        o += l + "\n";
    for (auto& p : v)
        o += seal(p.vol + " " + num(p.run) + " " + num(p.off));
    return o;
}

struct Pl {
    uint64_t sector;
    uint32_t before, after;
};

struct Wl {
    uint64_t seq = 0, sector = 0, lo = 0;
    std::string kind, ranges;
    uint32_t before = 0, after = 0;
    std::vector<uint32_t> wcrc;
    uint8_t image[512];
    bool done = false;
};

struct Run {
    uint64_t id = 0, start = 0;
    FatGeom g;
    uint32_t tab = 0;
    std::vector<Pl> p;
    std::vector<Wl> w;
    std::map<uint64_t, std::vector<uint8_t>> afters;
    bool planned = false;
};

const Pl* find_p_in(const std::vector<Pl>& v, uint64_t s)
{
    for (auto& p : v)
        if (p.sector == s)
            return &p;
    return nullptr;
}

const Pl* find_p(const Run& r, uint64_t s) { return find_p_in(r.p, s); }

size_t run_at(std::string_view text, uint64_t id, uint64_t off)
{
    std::string key = "run " + num(id) + " ";
    if (off < text.size() && text.compare(off, key.size(), key) == 0 && (off == 0 || text[off - 1] == '\n'))
        return off;
    size_t at = std::string_view::npos;
    for (size_t f = 0; (f = text.find(key, f)) != std::string_view::npos; f++)
        if (f == 0 || text[f - 1] == '\n')
            at = f;
    return at;
}

int load_run(std::string_view text, uint64_t id, uint64_t off, Run* run)
{
    size_t at = run_at(text, id, off);
    if (at == std::string_view::npos)
        return ENOENT;
    bool bad = false;
    size_t held = 0;
    std::string ids = num(id);
    for (size_t e; (e = text.find('\n', at)) != std::string_view::npos; at = e + 1) {
        std::string l(text.substr(at, e - at)), t;
        if (!unseal(l, &t)) {
            bad = true;
            continue;
        }
        auto w = words(t);
        if (w.size() < 2 || w[1] != ids)
            continue;
        held += l.size() + 1;
        if (bad || held > kFatRunMost)
            return EBADMSG;
        if (w[0] == "run") {
            if (run->id)
                continue;
            uint32_t tab;
            if (w.size() != 18 || !parse64(w[2], &run->start) || !geom_parse(w, 3, &run->g) || !parse32(w[17], &tab))
                return EBADMSG;
            run->id = id;
            run->tab = tab;
        } else if (!run->id) {
            continue;
        } else if (w[0] == "p") {
            for (size_t i = 2; i < w.size(); i++) {
                size_t a = w[i].find(':'), b = w[i].rfind(':');
                Pl p;
                if (run->p.size() >= kRunPlan || a == std::string::npos || a == b ||
                    !parse64(w[i].substr(0, a), &p.sector) ||
                    !parse32(w[i].substr(a + 1, b - a - 1), &p.before) || !parse32(w[i].substr(b + 1), &p.after))
                    return EBADMSG;
                run->p.push_back(p);
            }
            run->planned = true;
        } else if (w[0] == "w") {
            Wl x;
            if (w.size() != 11 || !parse64(w[2], &x.seq) || !parse64(w[3], &x.sector) || !parse32(w[5], &x.before) ||
                !parse32(w[6], &x.after) || !parse64(w[8], &x.lo) || !unhexs(w[10], x.image, 512))
                return EBADMSG;
            x.kind = w[4];
            x.ranges = w[7];
            for (size_t a = 0; a < w[9].size();) {
                size_t e = w[9].find(',', a);
                if (e == std::string::npos)
                    e = w[9].size();
                uint32_t c;
                if (x.wcrc.size() >= kWin || !parse32(w[9].substr(a, e - a), &c))
                    return EBADMSG;
                x.wcrc.push_back(c);
                a = e + 1;
            }
            uint8_t chk[512];
            memcpy(chk, x.image, 512);
            if (crc32(x.image, 512) != x.before || !apply_ranges(x.ranges, chk) || crc32(chk, 512) != x.after ||
                x.sector < x.lo || x.sector - x.lo >= x.wcrc.size())
                return EBADMSG;
            run->w.push_back(x);
        } else if (w[0] == "a") {
            uint64_t s;
            std::vector<uint8_t> img(512);
            if (w.size() != 4 || run->g.bits != 12 || !parse64(w[2], &s) || !unhexs(w[3], img.data(), 512) ||
                fat_copy(run->g, s) < 0)
                return EBADMSG;
            const Pl* p = find_p_in(run->p, s);
            if (!p || p->before == p->after || crc32(img.data(), 512) != p->after)
                return EBADMSG;
            run->afters[s] = img;
        } else if (w[0] == "d" && w.size() == 3) {
            uint64_t s;
            if (parse64(w[2], &s))
                for (auto& x : run->w)
                    if (x.seq == s)
                        x.done = true;
        }
    }
    return run->id && run->planned ? 0 : EBADMSG;
}

struct Assess {
    const Wl* f = nullptr;
    const Wl* first = nullptr;
    const Pl* plan = nullptr;
    uint64_t lo = 0, hi = 0;
    uint32_t tc = 0;
    bool clean = false;
    std::map<uint64_t, uint32_t> now;
    std::map<uint64_t, std::vector<uint8_t>> img;
    std::vector<std::pair<uint64_t, uint64_t>> wins;
    std::vector<std::pair<int, size_t>> changed;
    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> fixes;
    std::map<std::pair<int, size_t>, std::vector<uint32_t>> sums;
};

class Repair {
public:
    Repair(FatReader& r, FatWriter& w, FatStore& s, uint64_t size, FatAlloc& a, const FatRepairOpts& o, FatCheck& c)
        : r_(r), w_(w), s_(s), size_(size), a_(a), o_(o), c_(c)
    {
    }
    ~Repair()
    {
        pre_.drop(a_);
        post_.drop(a_);
        t1_.drop(a_);
        t2_.drop(a_);
        f1_.drop(a_);
        f2_.drop(a_);
    }
    void run()
    {
        body();
        if (stop_)
            c_.exit = stop_;
    }

private:
    struct Item {
        uint64_t sector;
        int kind;
        uint32_t before, after;
    };
    bool fail(int code, const char* why)
    {
        if (!stop_) {
            stop_ = code;
            c_.why = why;
        }
        return false;
    }
    bool log(const std::string& text, bool sync) { return s_.append(o_.log, seal(text), sync); }
    std::string side(uint64_t run, const std::string& what) const
    {
        return o_.side + "/fatfix." + hex32(o_.serial) + "." + num(run) + "." + what;
    }
    void setup(const FatGeom& g, uint64_t start)
    {
        g_ = g;
        start_ = start;
        pages_ = page_count(g_);
        uint64_t whole = (uint64_t)pages_ * kPage, fat = (uint64_t)g_.fat_len * 512;
        range_ = (size_t)(whole < fat ? whole : fat);
        guard_ = FatGuard{};
        guard_.g = g_;
        known_.clear();
    }
    void window(uint64_t s, uint64_t* lo, uint64_t* hi) const
    {
        uint64_t d = start_ + s, b = d / kWin * kWin;
        *lo = b < start_ ? 0 : b - start_;
        *hi = b + kWin - start_;
        if (*hi > g_.total)
            *hi = g_.total;
    }
    bool paged(uint64_t s, int* k, size_t* p) const
    {
        int f = fat_copy(g_, s);
        if (f < 0)
            return false;
        uint64_t rel = (s - g_.reserved - (uint64_t)f * g_.fat_len) * 512;
        if (rel >= range_)
            return false;
        *k = f;
        *p = (size_t)(rel / kPage);
        return true;
    }
    uint64_t page_lo(int k, size_t p) const { return g_.reserved + (uint64_t)k * g_.fat_len + p * (kPage / 512); }
    uint64_t page_hi(int k, size_t p) const
    {
        uint64_t end = (uint64_t)(p + 1) * kPage < range_ ? (uint64_t)(p + 1) * kPage : range_;
        return g_.reserved + (uint64_t)k * g_.fat_len + end / 512;
    }
    uint32_t* table(int k) { return tab_[k]; }
    bool outside(uint64_t t, uint64_t s) const
    {
        uint64_t c0 = g_.data_start + (t - g_.data_start) / g_.spc * g_.spc;
        return s < c0 || s >= c0 + g_.spc;
    }
    bool mixed(uint64_t lo, uint64_t hi) const
    {
        for (uint64_t s = lo; s < hi; s++) {
            int k = fat_copy(g_, s);
            uint64_t o = k == 1 ? s - g_.fat_len : s + g_.fat_len;
            if (k < 0 || (g_.fats == 2 && o >= lo && o < hi))
                return true;
        }
        return false;
    }
    void span(uint64_t lo, uint64_t hi, uint64_t* a, uint64_t* b) const
    {
        *a = lo;
        *b = hi;
        for (uint64_t s = lo; s < hi; s++) {
            int k;
            size_t p;
            if (paged(s, &k, &p)) {
                *a = page_lo(k, p) < *a ? page_lo(k, p) : *a;
                *b = page_hi(k, p) > *b ? page_hi(k, p) : *b;
            }
        }
    }
    bool pages_ok(const uint8_t* buf, uint64_t a, uint64_t lo, uint64_t hi)
    {
        int lk = -1;
        size_t lp = 0;
        for (uint64_t s = lo; s < hi; s++) {
            int k;
            size_t p;
            if (!paged(s, &k, &p) || (k == lk && p == lp))
                continue;
            lk = k;
            lp = p;
            uint64_t pl = page_lo(k, p), ph = page_hi(k, p);
            if (crc32(buf + (pl - a) * 512, (ph - pl) * 512) != table(k)[p])
                return false;
        }
        return true;
    }
    void retable(const uint8_t* buf, uint64_t a, uint64_t lo, uint64_t hi)
    {
        for (uint64_t s = lo; s < hi; s++) {
            int k;
            size_t p;
            if (paged(s, &k, &p)) {
                uint64_t pl = page_lo(k, p), ph = page_hi(k, p);
                table(k)[p] = crc32(buf + (pl - a) * 512, (ph - pl) * 512);
            }
        }
    }
    bool sector(uint64_t s, uint8_t* out)
    {
        if (w_.read_direct(s * 512, out, 512))
            return fail(kFatIo, "write");
        return true;
    }
    bool tables(Buf<uint32_t>& t1, Buf<uint32_t>& t2);
    void body();
    bool put(uint64_t t, const uint8_t* n, const char* kind, const uint32_t* expect, const Wl* redo);
    bool restore(uint64_t seq, uint64_t s, const uint8_t* data, uint32_t logged, const uint8_t* other);
    int text(const std::string& path, Buf<char>& b, size_t* n);
    bool load(const Pend& e, Run* run, int* err);
    void finish_run(uint64_t id);
    void drop(const Run& run, const char* why);
    bool look(Assess& a, uint64_t s);
    bool prepare(const Run& run, Assess& a, const char** why);
    bool assess(const Run& run, Assess& a, const char** why);
    bool torn(const Run& run, Assess& a);
    bool apply(const Run& run, Assess& a);
    bool refresh(const Run& run, uint64_t skip);
    bool redo(const Run& run);
    bool unfinished(const Run& run);
    void rotate(bool torn);
    void check(Scan& scan, bool* refused);
    void repair(Checker& ck, Scan& scan);
    bool after_of(const Item& it, const uint8_t* before, uint8_t* out);
    void end_stop(uint64_t id, bool fresh);
    void second_pass();

    FatReader& r_;
    FatWriter& w_;
    FatStore& s_;
    uint64_t size_;
    FatAlloc& a_;
    const FatRepairOpts& o_;
    FatCheck& c_;
    int stop_ = 0;
    FatGeom g_;
    uint64_t start_ = 0, run_ = 0, seq_ = 0, open_ = 0;
    size_t pages_ = 0, range_ = 0;
    Buf<uint8_t> pre_, post_;
    Buf<uint32_t> t1_, t2_, f1_, f2_;
    uint32_t* tab_[2] = {nullptr, nullptr};
    FatGuard guard_;
    std::map<uint64_t, std::vector<uint8_t>> known_;
    std::vector<Pend> pend_;
    std::vector<std::string> pend_bad_;
    bool pend_err_ = false, due_ = false, fsinfo_due_ = false, fi_next_ = false, torn_ = false;
    std::vector<uint32_t> targets_, ends_;
    std::vector<uint64_t> dels_;
    std::vector<FatEdit> edits_;
    bool art_ = false, second_ = false;
    uint32_t entry1_raw_ = 0, fi_free_ = 0, run_writes_ = 0;
    uint64_t redo_run_ = 0;
    bool entry1_ = false;
    uint8_t s0_[512];
};

bool Repair::tables(Buf<uint32_t>& t1, Buf<uint32_t>& t2)
{
    Buf<uint8_t> chunk;
    if (!t1.make(a_, pages_) || (g_.fats == 2 && !t2.make(a_, pages_)) || !chunk.make(a_, kChunk)) {
        chunk.drop(a_);
        return fail(kFatIo, "nomem");
    }
    for (int k = 0; k < (int)g_.fats; k++)
        for (size_t off = 0; off < range_; off += kChunk) {
            size_t n = range_ - off < kChunk ? range_ - off : kChunk;
            if (r_.read(g_.fat_off((uint32_t)k) + off, chunk.p, n)) {
                chunk.drop(a_);
                return fail(kFatIo, "io");
            }
            r_.done(g_.fat_off((uint32_t)k) + off, n);
            for (size_t p = 0; p < n; p += kPage)
                (k ? t2 : t1).p[(off + p) / kPage] = crc32(chunk.p + p, n - p < kPage ? n - p : kPage);
        }
    chunk.drop(a_);
    return true;
}

bool Repair::put(uint64_t t, const uint8_t* n, const char* kind, const uint32_t* expect, const Wl* redo)
{
    uint64_t lo, hi, a, b;
    window(t, &lo, &hi);
    span(lo, hi, &a, &b);
    size_t bytes = (size_t)(b - a) * 512;
    if (w_.read_direct(a * 512, pre_.p, bytes))
        return fail(kFatIo, "write");
    if (!pages_ok(pre_.p, a, lo, hi))
        return fail(kFatMismatch, "mismatch");
    for (uint64_t s = lo; s < hi; s++) {
        auto it = known_.find(s);
        if (s != t && fat_copy(g_, s) < 0 && it != known_.end() &&
            memcmp(it->second.data(), pre_.p + (s - a) * 512, 512))
            return fail(kFatMismatch, "mismatch");
    }
    const uint8_t* before = pre_.p + (t - a) * 512;
    if (!memcmp(before, n, 512))
        return true;
    if (expect && crc32(before, 512) != *expect)
        return fail(kFatMismatch, "mismatch");
    if (redo ? !guard_.restore(t, n, redo->after, nullptr) || !guard_.change(t, redo->image, n)
             : !guard_.change(t, before, n)) {
        c_.guard++;
        return fail(kFatIo, "guard");
    }
    std::string crcs;
    std::vector<uint32_t> wcrc;
    for (uint64_t s = lo; s < hi; s++) {
        wcrc.push_back(crc32(pre_.p + (s - a) * 512, 512));
        crcs += (crcs.empty() ? "" : ",") + hex32(wcrc.back());
    }
    uint64_t seq = ++seq_;
    if (!log("w " + num(run_) + " " + num(seq) + " " + num(t) + " " + kind + " " + hex32(crc32(before, 512)) + " " +
                 hex32(crc32(n, 512)) + " " + ranges_of(before, n) + " " + num(lo) + " " + crcs + " " +
                 hexs(before, 512),
             true))
        return fail(kFatIo, "log");
    open_ = seq;
    if (w_.write(t * 512, n, 512))
        return fail(kFatIo, "write");
    c_.writes++;
    memset(post_.p, 0xA5, bytes);
    if (w_.read_direct(a * 512, post_.p, bytes))
        return fail(kFatIo, "write");
    if (memcmp(post_.p + (t - a) * 512, n, 512))
        return fail(kFatIo, "readback");
    bool again = false, de = !strcmp(kind, "de");
    for (uint64_t s = lo; s < hi; s++)
        if (s != t && crc32(post_.p + (s - a) * 512, 512) != wcrc[s - lo]) {
            if (de && outside(t, s))
                return fail(kFatIo, "neighbour");
            if (!restore(seq, s, pre_.p + (s - a) * 512, wcrc[s - lo], nullptr))
                return false;
            again = true;
        }
    if (again) {
        memset(post_.p, 0xA5, bytes);
        if (w_.read_direct(a * 512, post_.p, bytes))
            return fail(kFatIo, "write");
        for (uint64_t s = lo; s < hi; s++)
            if (s == t ? memcmp(post_.p + (s - a) * 512, n, 512) != 0
                       : crc32(post_.p + (s - a) * 512, 512) != wcrc[s - lo])
                return fail(kFatIo, "neighbour");
    }
    retable(post_.p, a, lo, hi);
    auto it = known_.find(t);
    if (it != known_.end())
        memcpy(it->second.data(), n, 512);
    log("d " + num(run_) + " " + num(seq), false);
    open_ = 0;
    return true;
}

bool Repair::restore(uint64_t seq, uint64_t s, const uint8_t* data, uint32_t logged, const uint8_t* other)
{
    if (!guard_.restore(s, data, logged, other)) {
        c_.guard++;
        return fail(kFatIo, "guard");
    }
    if (!log("r " + num(run_) + " " + num(seq) + " " + num(s) + " " + hex32(crc32(data, 512)), true))
        return fail(kFatIo, "log");
    open_ = seq;
    if (w_.write(s * 512, data, 512))
        return fail(kFatIo, "write");
    c_.writes++;
    c_.restored++;
    uint8_t back[512];
    memset(back, 0xA5, sizeof back);
    if (w_.read_direct(s * 512, back, 512))
        return fail(kFatIo, "write");
    if (memcmp(back, data, 512))
        return fail(kFatIo, "neighbour");
    log("rd " + num(run_) + " " + num(seq) + " " + num(s), false);
    return true;
}

void Repair::finish_run(uint64_t id)
{
    std::vector<Pend> keep;
    for (auto& p : pend_)
        if (p.run != id || p.vol != fat_vol(o_.serial, o_.total))
            keep.push_back(p);
    pend_ = keep;
    s_.put(o_.pend, pend_text(pend_, pend_bad_));
    std::string pre = "fatfix." + hex32(o_.serial) + "." + num(id) + ".";
    for (auto& f : s_.list(o_.side))
        if (f.compare(0, pre.size(), pre) == 0)
            s_.remove(o_.side + "/" + f);
}

void Repair::drop(const Run& run, const char* why)
{
    log("drop " + num(run.id) + " " + why, true);
    c_.redo_drop = why;
    finish_run(run.id);
}

int Repair::text(const std::string& path, Buf<char>& b, size_t* n)
{
    long long size = s_.size(path);
    if (size < 0)
        return ENOENT;
    if ((unsigned long long)size > kFatLogCap)
        return EFBIG;
    if (!b.make(a_, (size_t)size + 1))
        return ENOMEM;
    return s_.read(path, b.p, (size_t)size, n);
}

bool Repair::load(const Pend& e, Run* run, int* err)
{
    for (const std::string& path : {o_.log, o_.log + ".1"}) {
        *run = Run{};
        Buf<char> b;
        size_t n = 0;
        *err = text(path, b, &n);
        if (!*err)
            *err = load_run(std::string_view(b.p, n), e.run, e.off, run);
        b.drop(a_);
        if (*err != ENOENT)
            break;
    }
    return *err == 0;
}

bool Repair::look(Assess& a, uint64_t s)
{
    if (a.now.count(s))
        return true;
    std::vector<uint8_t> b(512);
    if (!sector(s, b.data()))
        return false;
    a.now[s] = crc32(b.data(), 512);
    a.img[s] = b;
    return true;
}

bool Repair::prepare(const Run& run, Assess& a, const char** why)
{
    for (auto& x : run.w)
        if (!a.f || x.seq > a.f->seq)
            a.f = &x;
    if (a.f) {
        a.lo = a.f->lo;
        a.hi = a.f->lo + a.f->wcrc.size();
        for (auto& x : run.w)
            if (x.sector == a.f->sector && (!a.first || x.seq < a.first->seq))
                a.first = &x;
        a.plan = find_p(run, a.f->sector);
    }
    std::string fp;
    size_t tabs = (size_t)g_.fats * pages_ * 4;
    if (s_.get(side(run.id, "fp"), &fp) || fp.size() < tabs + 8 ||
        crc32(fp.data(), fp.size() - 4) != le32((const uint8_t*)fp.data() + fp.size() - 4) ||
        crc32(fp.data(), fp.size() - 4) != run.tab) {
        *why = "side";
        return true;
    }
    if (!f1_.make(a_, pages_) || (g_.fats == 2 && !f2_.make(a_, pages_)))
        return fail(kFatIo, "nomem");
    memcpy(f1_.p, fp.data(), pages_ * 4);
    if (g_.fats == 2)
        memcpy(f2_.p, fp.data() + pages_ * 4, pages_ * 4);
    const uint8_t* q = (const uint8_t*)fp.data() + tabs;
    const uint8_t* end = (const uint8_t*)fp.data() + fp.size() - 4;
    uint32_t count = le32(q);
    q += 4;
    for (uint32_t i = 0; i < count; i++) {
        if (end - q < 12) {
            *why = "side";
            return true;
        }
        uint32_t k = le32(q), p = le32(q + 4), n = le32(q + 8);
        q += 12;
        if (k >= g_.fats || p >= pages_ || n != page_hi((int)k, p) - page_lo((int)k, p) || (size_t)(end - q) < n * 4) {
            *why = "side";
            return true;
        }
        auto& v = a.sums[{(int)k, (size_t)p}];
        for (uint32_t j = 0; j < n; j++)
            v.push_back(le32(q + j * 4));
        q += n * 4;
    }
    if (q != end) {
        *why = "side";
        return true;
    }
    if (!tables(t1_, t2_))
        return false;
    tab_[0] = t1_.p;
    tab_[1] = t2_.p;
    for (auto& p : run.p) {
        uint64_t lo, hi;
        window(p.sector, &lo, &hi);
        if (p.before == p.after || std::find(a.wins.begin(), a.wins.end(), std::make_pair(lo, hi)) != a.wins.end())
            continue;
        a.wins.push_back({lo, hi});
        if (!mixed(lo, hi))
            continue;
        std::string sc;
        if (s_.get(side(run.id, "w" + num(lo)), &sc) || sc.size() != (hi - lo) * 512 + 4 ||
            crc32(sc.data(), sc.size() - 4) != le32((const uint8_t*)sc.data() + sc.size() - 4)) {
            *why = "side";
            return true;
        }
        for (uint64_t s = lo; s < hi; s++)
            known_[s].assign(sc.begin() + (long)((s - lo) * 512), sc.begin() + (long)((s - lo + 1) * 512));
    }
    std::map<uint64_t, std::vector<uint8_t>> read_before;
    auto before_of = [&](uint64_t s, const uint8_t** out) -> int {
        const Wl* w = nullptr;
        for (auto& x : run.w)
            if (x.sector == s && (!w || x.seq < w->seq))
                w = &x;
        if (w) {
            *out = w->image;
            return 1;
        }
        auto it = read_before.find(s);
        if (it == read_before.end()) {
            std::vector<uint8_t> b(512);
            if (!sector(s, b.data()))
                return -1;
            const Pl* p = find_p(run, s);
            if (!p || crc32(b.data(), 512) != p->before)
                b.clear();
            it = read_before.emplace(s, b).first;
        }
        *out = it->second.data();
        return it->second.empty() ? 0 : 1;
    };
    auto pieces = [&](uint64_t s, const uint8_t* from, const uint8_t* to) {
        uint64_t rel = (s - g_.reserved - (uint64_t)fat_copy(g_, s) * g_.fat_len) * 512, bits = (uint64_t)g_.bits;
        uint32_t low = low_mask(g_.bits);
        for (uint64_t e = rel * 8 / bits; e * bits < (rel + 512) * 8; e++) {
            uint32_t m, x = piece(from, rel, e, g_.bits, &m), y = piece(to, rel, e, g_.bits, nullptr);
            if (x == y)
                continue;
            ((y & low) == (low & m) ? guard_.ends : guard_.entries).push_back((uint32_t)e);
            guard_.entry1 = guard_.entry1 || e == 1;
        }
    };
    for (auto& x : run.w) {
        guard_.windows.push_back({x.lo, x.lo + x.wcrc.size()});
        uint8_t after[512];
        memcpy(after, x.image, 512);
        apply_ranges(x.ranges, after);
        if (fat_copy(g_, x.sector) >= 0) {
            pieces(x.sector, x.image, after);
        } else if (x.kind == "de" && x.sector >= g_.data_start) {
            for (int i = 0; i < 512; i += 32) {
                if (x.image[i] != after[i])
                    guard_.dels.push_back(x.sector * 512 + (uint64_t)i);
                if (memcmp(x.image + i + 20, after + i + 20, 2) || memcmp(x.image + i + 26, after + i + 26, 6))
                    guard_.edits.push_back(
                        {x.sector * 512 + (uint64_t)i, entry_start(after + i, g_.bits), le32(after + i + 28)});
            }
        }
    }
    for (auto& [s, img] : run.afters) {
        uint64_t at = s;
        if (!a.f || std::any_of(run.w.begin(), run.w.end(), [&](const Wl& x) { return x.sector == at; }))
            continue;
        uint64_t lo, hi;
        window(s, &lo, &hi);
        guard_.windows.push_back({lo, hi});
        const uint8_t* b = nullptr;
        int got = before_of(s, &b);
        if (got < 0)
            return false;
        if (got)
            pieces(s, b, img.data());
    }
    for (auto* v : {&guard_.entries, &guard_.ends}) {
        std::sort(v->begin(), v->end());
        v->erase(std::unique(v->begin(), v->end()), v->end());
    }
    std::sort(guard_.dels.begin(), guard_.dels.end());
    guard_.dels.erase(std::unique(guard_.dels.begin(), guard_.dels.end()), guard_.dels.end());
    std::sort(guard_.edits.begin(), guard_.edits.end(), edit_before);
    for (uint32_t e : guard_.ends) {
        uint64_t s1 = g_.reserved + entry_off(e, g_.bits) / 512, s2 = g_.reserved + last_sector(e, g_.bits);
        if (!a.f || s1 == s2)
            continue;
        const uint8_t *b1 = nullptr, *b2 = nullptr;
        int got1 = before_of(s1, &b1), got2 = got1 > 0 ? before_of(s2, &b2) : 0;
        if (got1 < 0 || got2 < 0)
            return false;
        if (got1 && got2)
            guard_.olds.push_back({e, piece(b1, (s1 - g_.reserved) * 512, e, g_.bits, nullptr) |
                                          piece(b2, (s2 - g_.reserved) * 512, e, g_.bits, nullptr)});
    }
    if (a.f && (!a.plan || a.plan->before != a.first->before || a.plan->after != a.f->after)) {
        *why = "log";
        return true;
    }
    return true;
}

bool Repair::assess(const Run& run, Assess& a, const char** why)
{
    const Wl& f = *a.f;
    uint64_t lo = a.lo, hi = a.hi;
    std::vector<uint64_t> neither, damaged;
    for (auto& p : run.p) {
        if (!look(a, p.sector))
            return false;
        uint32_t c = a.now[p.sector];
        if ((p.sector < lo || p.sector >= hi) && c != p.before && c != p.after)
            neither.push_back(p.sector);
    }
    for (uint64_t s = lo; s < hi; s++) {
        if (!look(a, s))
            return false;
        if (s == f.sector || a.now[s] == f.wcrc[s - lo])
            continue;
        const Pl* p = find_p(run, s);
        if (!p || (a.now[s] != p->before && a.now[s] != p->after))
            damaged.push_back(s);
    }
    a.tc = a.now[f.sector];
    auto planned = [&](int k, size_t p) {
        for (auto& w : a.wins)
            if (w.first < page_hi(k, p) && page_lo(k, p) < w.second)
                return true;
        return false;
    };
    for (int k = 0; k < (int)g_.fats; k++)
        for (size_t p = 0; p < pages_; p++)
            if (!planned(k, p) && table(k)[p] != (k ? f2_.p : f1_.p)[p])
                a.changed.push_back({k, p});
    for (auto& [kp, sums] : a.sums)
        for (uint64_t s = page_lo(kp.first, kp.second), i = 0; s < page_hi(kp.first, kp.second); s++, i++) {
            const Pl* p = find_p(run, s);
            if ((s >= lo && s < hi) || (p && p->before != p->after))
                continue;
            if (!look(a, s))
                return false;
            if (a.now[s] != sums[i]) {
                *why = "changed";
                return true;
            }
        }
    if (neither.empty() && damaged.empty() && a.changed.empty() &&
        (a.tc == a.plan->before || a.tc == a.plan->after)) {
        a.clean = true;
        return true;
    }
    if (!neither.empty()) {
        *why = "plan";
        return true;
    }
    for (auto& [k, p] : a.changed) {
        int o = 1 - k;
        if (g_.fats != 2 || table(o)[p] != (o ? f2_.p : f1_.p)[p] || f1_.p[p] != f2_.p[p]) {
            *why = "changed";
            return true;
        }
    }
    const Pl* p0 = find_p(run, 0);
    if (lo != 0 && (!p0 || a.now[0] != p0->before)) {
        *why = "dirty";
        return true;
    }
    bool past = true;
    for (auto& p : run.p) {
        if (p.before == p.after)
            continue;
        if (p.sector == f.sector) {
            past = false;
            continue;
        }
        if ((p.sector < lo || p.sector >= hi) && a.now[p.sector] != (past ? p.after : p.before)) {
            *why = "pair";
            return true;
        }
    }
    for (uint64_t s : damaged)
        if (f.kind == "de" && outside(f.sector, s)) {
            *why = "neighbour";
            return true;
        }
    for (uint64_t s : damaged) {
        uint32_t want = f.wcrc[s - lo];
        std::vector<uint8_t> pick;
        int k = fat_copy(g_, s);
        if (k >= 0 && g_.fats == 2) {
            uint64_t o = k ? s - g_.fat_len : s + g_.fat_len;
            bool bad = o == f.sector || std::find(damaged.begin(), damaged.end(), o) != damaged.end();
            if (!bad && look(a, o) && a.now[o] == want)
                pick = a.img[o];
        }
        for (auto& x : run.w) {
            if (!pick.empty() || x.sector != s)
                continue;
            uint8_t after[512];
            memcpy(after, x.image, 512);
            apply_ranges(x.ranges, after);
            if (crc32(after, 512) == want)
                pick.assign(after, after + 512);
            else if (x.before == want)
                pick.assign(x.image, x.image + 512);
        }
        auto it = known_.find(s);
        if (pick.empty() && it != known_.end() && crc32(it->second.data(), 512) == want)
            pick = it->second;
        if (pick.empty()) {
            *why = "neighbour";
            return true;
        }
        a.fixes.push_back({s, pick});
    }
    return !stop_;
}

bool Repair::torn(const Run& run, Assess& a)
{
    for (auto& p : run.p) {
        if (!look(a, p.sector))
            return false;
        uint32_t c = a.now[p.sector];
        bool in = a.f && p.sector >= a.lo && p.sector < a.hi;
        torn_ = torn_ || (c != p.before && c != p.after && !(in && c == a.f->wcrc[p.sector - a.lo]));
    }
    if (!a.f)
        return true;
    for (uint64_t s = a.lo; s < a.hi; s++) {
        if (!look(a, s))
            return false;
        uint32_t c = a.now[s];
        const Pl* p = find_p(run, s);
        bool known = c == a.f->wcrc[s - a.lo] || (p && (c == p->before || c == p->after)) ||
                     (s == a.f->sector && a.plan && (c == a.plan->before || c == a.plan->after));
        torn_ = torn_ || !known;
    }
    return true;
}

bool Repair::apply(const Run& run, Assess& a)
{
    const Wl& f = *a.f;
    uint8_t mine[512], other[512];
    for (auto& [k, p] : a.changed) {
        int o = 1 - k;
        for (uint64_t s = page_lo(k, p); s < page_hi(k, p); s++) {
            uint64_t src = o ? s + g_.fat_len : s - g_.fat_len;
            if (!sector(s, mine) || !sector(src, other))
                return false;
            if (!memcmp(mine, other, 512))
                continue;
            uint8_t again[512];
            if (!sector(src, again) || !restore(f.seq, s, other, crc32(other, 512), again))
                return false;
        }
        uint64_t pl = page_lo(k, p), ph = page_hi(k, p);
        if (w_.read_direct(pl * 512, pre_.p, (size_t)(ph - pl) * 512))
            return fail(kFatIo, "write");
        table(k)[p] = crc32(pre_.p, (size_t)(ph - pl) * 512);
        if (table(k)[p] != (k ? f2_.p : f1_.p)[p])
            return fail(kFatIo, "neighbour");
    }
    for (auto& [s, data] : a.fixes) {
        if (!restore(f.seq, s, data.data(), f.wcrc[s - a.lo], nullptr))
            return false;
        int k;
        size_t p;
        if (paged(s, &k, &p)) {
            uint64_t pl = page_lo(k, p), ph = page_hi(k, p);
            if (w_.read_direct(pl * 512, pre_.p, (size_t)(ph - pl) * 512))
                return fail(kFatIo, "write");
            table(k)[p] = crc32(pre_.p, (size_t)(ph - pl) * 512);
        }
    }
    if (!refresh(run, f.seq))
        return false;
    if (a.tc != a.plan->before && a.tc != a.plan->after) {
        uint8_t after[512];
        memcpy(after, a.first->image, 512);
        apply_ranges(a.first->ranges, after);
        if (!put(f.sector, after, f.kind.c_str(), nullptr, a.first))
            return false;
        c_.redo++;
    }
    return true;
}

bool Repair::refresh(const Run& run, uint64_t skip)
{
    for (auto& x : run.w)
        if (fat_copy(g_, x.sector) < 0 && x.seq != skip && known_.count(x.sector)) {
            uint8_t after[512], mine[512];
            memcpy(after, x.image, 512);
            apply_ranges(x.ranges, after);
            if (!sector(x.sector, mine))
                return false;
            if (!memcmp(mine, after, 512))
                memcpy(known_[x.sector].data(), after, 512);
        }
    return true;
}

bool Repair::redo(const Run& run)
{
    setup(run.g, run.start);
    run_ = run.id;
    seq_ = 0;
    for (auto& x : run.w)
        seq_ = x.seq > seq_ ? x.seq : seq_;
    Assess a;
    const char* why = nullptr;
    if (!prepare(run, a, &why))
        return false;
    if (!why && !a.f) {
        finish_run(run.id);
        return true;
    }
    if (!why && !assess(run, a, &why))
        return false;
    if (why) {
        if (!torn(run, a))
            return false;
        torn_ = torn_ || !strcmp(why, "side") || !strcmp(why, "log");
        drop(run, why);
        return true;
    }
    if (!a.clean && !apply(run, a))
        return false;
    for (auto& x : run.w)
        if (!x.done) {
            uint8_t cur[512];
            if (!sector(x.sector, cur))
                return false;
            if (crc32(cur, 512) == x.after)
                log("d " + num(run.id) + " " + num(x.seq), false);
        }
    bool roll = !run.afters.empty() &&
                std::any_of(run.w.begin(), run.w.end(), [&](const Wl& x) { return fat_copy(g_, x.sector) >= 0; });
    if (roll && !refresh(run, 0))
        return false;
    for (auto& p : run.p) {
        auto it = run.afters.find(p.sector);
        if (!roll || it == run.afters.end())
            continue;
        uint8_t cur[512];
        if (!sector(p.sector, cur))
            return false;
        uint32_t c = crc32(cur, 512);
        if (c == p.after)
            continue;
        if (c != p.before) {
            c_.guard++;
            return fail(kFatIo, "guard");
        }
        if (!put(p.sector, it->second.data(), fat_copy(g_, p.sector) ? "f2" : "f1", &p.before, nullptr))
            return false;
        c_.redo++;
    }
    if (!unfinished(run))
        return false;
    log("end " + num(run.id) + " redo " + num(c_.redo), true);
    finish_run(run.id);
    return true;
}

bool Repair::unfinished(const Run& run)
{
    for (auto& p : run.p) {
        if (p.before == p.after)
            continue;
        uint8_t cur[512];
        if (!sector(p.sector, cur))
            return false;
        if (crc32(cur, 512) != p.before)
            continue;
        due_ = true;
        fsinfo_due_ = fsinfo_due_ || (g_.bits == 32 && p.sector == g_.fsinfo);
    }
    return true;
}

void Repair::end_stop(uint64_t id, bool fresh)
{
    log("end " + num(id) + " " + num((uint64_t)stop_) + (open_ ? " open " + num(open_) : ""), true);
    if (fresh && !run_writes_ && !open_)
        finish_run(id);
}

void Repair::rotate(bool torn)
{
    if (pend_err_ || (!torn && s_.size(o_.log) < (long long)kFatLogRotate))
        return;
    Buf<char> b;
    size_t n = 0;
    if (text(o_.log, b, &n)) {
        b.drop(a_);
        if (std::none_of(pend_.begin(), pend_.end(), [](const Pend& p) { return p.run != 0; }))
            s_.rename(o_.log, o_.log + ".1");
        return;
    }
    if (torn && (!n || b.p[n - 1] == '\n')) {
        b.drop(a_);
        return;
    }
    std::string fresh = o_.log + ".new", block;
    bool ok = s_.put(fresh, ""), old = false;
    uint64_t size = 0;
    std::vector<uint64_t> offs(pend_.size());
    std::vector<bool> due;
    for (auto& p : pend_)
        due.push_back(p.run != 0);
    auto flush = [&] {
        bool put = block.empty() || s_.append(fresh, block, false);
        block.clear();
        return put;
    };
    auto take = [&](std::string_view t, bool from_old) {
        for (size_t i = 0; ok && i < pend_.size(); i++) {
            if (!due[i])
                continue;
            uint64_t at = size;
            int e = fat_log_part(t, pend_[i].run, pend_[i].off, [&](const std::string& l) {
                block += l;
                size += l.size();
                ok = ok && (block.size() < kLogBlock || flush());
            });
            if (e == ENOENT)
                continue;
            offs[i] = at;
            due[i] = false;
            old = old || from_old;
        }
    };
    take(std::string_view(b.p, n), false);
    b.drop(a_);
    if (ok && std::find(due.begin(), due.end(), true) != due.end()) {
        int e = text(o_.log + ".1", b, &n);
        if (!e)
            take(std::string_view(b.p, n), true);
        ok = ok && (!e || e == ENOENT);
        b.drop(a_);
    }
    if (!ok || !flush() || !s_.append(fresh, "", true) || (!old && !s_.rename(o_.log, o_.log + ".1")) ||
        !s_.rename(fresh, o_.log)) {
        s_.remove(fresh);
        return;
    }
    for (size_t i = 0; i < pend_.size(); i++)
        pend_[i].off = offs[i];
    s_.put(o_.pend, pend_text(pend_, pend_bad_));
}

bool Repair::after_of(const Item& it, const uint8_t* before, uint8_t* out)
{
    memcpy(out, before, 512);
    if (it.kind == 3) {
        out[state_off(g_)] &= (uint8_t)~1;
        return true;
    }
    if (it.kind == 2) {
        le32_put(out + 488, fi_free_);
        if (fi_next_)
            le32_put(out + 492, 0xFFFFFFFFu);
        return true;
    }
    if (it.kind == 4) {
        for (uint64_t d : dels_)
            if (d / 512 == it.sector)
                out[d % 512] = 0xE5;
        for (const FatEdit& x : edits_)
            if (x.off / 512 == it.sector) {
                uint8_t* e = out + x.off % 512;
                le32_put(e + 28, x.size);
                e[26] = (uint8_t)x.start;
                e[27] = (uint8_t)(x.start >> 8);
                if (g_.bits == 32) {
                    e[20] = (uint8_t)(x.start >> 16);
                    e[21] = (uint8_t)(x.start >> 24);
                }
            }
        return true;
    }
    uint64_t rel = (it.sector - g_.reserved - (uint64_t)it.kind * g_.fat_len) * 512, bits = (uint64_t)g_.bits;
    uint32_t low = low_mask(g_.bits);
    for (uint64_t e = rel * 8 / bits; e * bits < (rel + 512) * 8; e++) {
        uint32_t v = piece(out, rel, e, g_.bits, nullptr);
        if (e == 1 && entry1_)
            v = entry1_raw_ | clean_bit(g_.bits);
        else if (e >= 2 && std::binary_search(targets_.begin(), targets_.end(), (uint32_t)e))
            v &= ~low;
        else if (e >= 2 && std::binary_search(ends_.begin(), ends_.end(), (uint32_t)e))
            v |= low;
        else
            continue;
        piece_put(out, rel, e, g_.bits, v);
    }
    return true;
}

void Repair::check(Scan& scan, bool* refused)
{
    uint8_t s[512];
    *refused = true;
    if (r_.read(0, s, 512)) {
        c_.exit = kFatIo;
        c_.why = "io";
        return;
    }
    int gr = fat_geom(s, size_, &c_.g, &c_.why);
    if (gr == kFatBlocking) {
        c_.bad_bpb = true;
        c_.exit = kFatBlocking;
        return;
    }
    if (gr != kFatClean) {
        c_.exit = gr;
        return;
    }
    if (c_.g.serial != o_.serial || c_.g.total != o_.total) {
        c_.exit = kFatNotChecked;
        c_.why = "volume";
        return;
    }
    memcpy(s0_, s, 512);
    c_.dirty_state = c_.g.state & 1;
    if (!scan.make(a_)) {
        scan.drop(a_);
        fail(kFatIo, "nomem");
        return;
    }
    if (o_.progress)
        o_.progress->need(7);
    {
        Checker ck(r_, a_, c_, &scan, o_.progress);
        ck.run();
        *refused = false;
        repair(ck, scan);
    }
    scan.drop(a_);
}

void Repair::repair(Checker& ck, Scan& scan)
{
    const FatGeom& g = c_.g;
    bool art = !second_ && c_.exit == kFatBlocking && (c_.art_drop || c_.art_cut) && !c_.blocking() &&
               c_.why.empty() && !c_.long_chain && !c_.long_svc && !c_.size0_start && !c_.erased && !c_.backup_boot &&
               !c_.fsinfo_sig;
    bool fixes = !second_ && !art && !c_.partial && c_.exit == kFatBlocking && c_.why.empty() &&
                 (scan.ntrims || scan.twins || scan.nrevives || scan.deads) && c_.short_chain == c_.cut_short &&
                 c_.into_free == c_.cut_free + c_.twin_dead + c_.dead_ours && scan.nrevives == c_.twin_dead &&
                 scan.deads == c_.dead_ours && !c_.dead_user &&
                 scan.ntrims == c_.cut_short + c_.cut_free && c_.revisit == c_.twin_temp &&
                 scan.twins == c_.twin_temp && !c_.through_bad && !c_.start_range && !c_.start0_size &&
                 !c_.range_reached && !c_.depth && !c_.bad_bpb && !c_.art_drop && !c_.art_cut && !c_.long_svc &&
                 !c_.erased;
    if (!art && !fixes && c_.exit != kFatClean && c_.exit != kFatReport)
        return;
    bool info = g.bits == 32 && !c_.fsinfo_sig;
    if (!art && !fixes && !c_.lost && !c_.long_svc && !c_.long_art && !due_)
        return;
    auto refuse = [&](const char* why) { c_.why = why; };
    if (g.fats != 2) {
        if (!art)
            c_.exit = kFatNotChecked;
        return refuse("onefat");
    }
    if (c_.long_chain || c_.size0_start || c_.backup_boot || c_.fsinfo_sig || c_.media_both || c_.media_fat1)
        return refuse("veto");
    if (art ? scan.tail.n > kFatFixClusters || scan.slots > kFatFixHeads || c_.art_drop > kFatFixHeads
            : scan.lost.n > kFatFixClusters || scan.lost.n + scan.mirror.n + scan.tail.n > kFatFixClusters ||
                  (scan.heads.n > kFatFixHeads && scan.lost.n > kFatFixFew) || scan.slots > kFatFixHeads)
        return refuse("cap");
    if (scan.veto || scan.cycle || (!art && scan.knot))
        return refuse("veto");
    if (!art && scan.lostdir)
        return refuse("lostdir");
    if (pend_err_ || !pend_bad_.empty())
        return refuse("pend");
    std::string vol = fat_vol(o_.serial, o_.total);
    size_t others = 0;
    for (auto& p : pend_)
        others += p.vol != vol;
    if (others >= kFatPendLines)
        return refuse("pend");
    setup(g, o_.start);
    tab_[0] = ck.crc1();
    tab_[1] = ck.crc2();
    targets_.assign(scan.tail.begin(), scan.tail.end());
    if (!art) {
        targets_.insert(targets_.end(), scan.lost.begin(), scan.lost.end());
        targets_.insert(targets_.end(), scan.mirror.begin(), scan.mirror.end());
    }
    std::sort(targets_.begin(), targets_.end());
    ends_.assign(scan.ends, scan.ends + scan.slots);
    dels_.clear();
    for (uint32_t d = 0; (art || fixes) && d < scan.dels; d++)
        dels_.push_back(scan.del[d].off);
    std::sort(dels_.begin(), dels_.end());
    dels_.erase(std::unique(dels_.begin(), dels_.end()), dels_.end());
    edits_.clear();
    for (uint32_t t = 0; fixes && t < scan.ntrims; t++) {
        const Trim& x = scan.trims[t];
        uint64_t held = (uint64_t)x.kept * g.csize(), had = le32(x.e + 28);
        if (x.cut)
            ends_.push_back(x.keep);
        edits_.push_back({x.off, entry_start(x.e, g.bits), (uint32_t)(held < had ? held : had)});
    }
    uint32_t revived = 0;
    for (uint32_t t = 0; fixes && t < scan.nrevives; t++) {
        const Revive& x = scan.revives[t];
        std::vector<uint32_t> keep, chain;
        uint32_t pick = kReviveCands;
        for (uint32_t k = 0; k < x.n; k++) {
            chain.clear();
            if (!std::binary_search(scan.heads.begin(), scan.heads.end(), x.start[k]) ||
                !ck.lost_chain(x.start[k], ((uint64_t)x.size[k] + g.csize() - 1) / g.csize(), chain))
                continue;
            if (pick != kReviveCands)
                return refuse("veto");
            pick = k;
            keep.swap(chain);
        }
        if (pick == kReviveCands || scan.split.n > scan.split.cap)
            return refuse("veto");
        edits_.push_back({x.off, x.start[pick], x.size[pick]});
        for (uint32_t c : keep) {
            if (std::binary_search(scan.split.begin(), scan.split.end(), c))
                return refuse("veto");
            auto at = std::lower_bound(targets_.begin(), targets_.end(), c);
            if (at != targets_.end() && *at == c)
                targets_.erase(at);
        }
        revived += (uint32_t)keep.size();
    }
    std::sort(ends_.begin(), ends_.end());
    std::sort(edits_.begin(), edits_.end(), edit_before);
    entry1_ = !art && (c_.dirty_fat1 || scan.entry1);
    uint8_t e1[4] = {};
    if (r_.read(g.fat_off(0) + entry_off(1, g.bits), e1, g.bits == 32 ? 4 : 2)) {
        c_.exit = kFatIo;
        return refuse("io");
    }
    entry1_raw_ = fat_entry(e1, 1, g.bits);
    std::vector<uint32_t> secs, end_secs;
    bool lost0 = false;
    for (auto* v : {&targets_, &ends_})
        for (uint32_t e : *v) {
            secs.push_back((uint32_t)(entry_off(e, g.bits) / 512));
            lost0 = lost0 || secs.back() == 0;
            secs.push_back((uint32_t)last_sector(e, g.bits));
            if (v == &ends_)
                end_secs.insert(end_secs.end(), secs.end() - 2, secs.end());
        }
    std::sort(end_secs.begin(), end_secs.end());
    if (entry1_)
        secs.push_back(0);
    std::sort(secs.begin(), secs.end());
    secs.erase(std::unique(secs.begin(), secs.end()), secs.end());
    if (secs.size() > kFatFixSectors)
        return refuse("cap");
    std::vector<uint32_t> order(scan.order, scan.order + scan.orders);
    auto unit = [&](uint32_t i) { return g.bits == 12 ? i / 3 : i; };
    for (uint32_t i : secs)
        if (std::find(order.begin(), order.end(), unit(i)) == order.end())
            order.push_back(unit(i));
    fi_free_ = c_.free + (art ? 0 : c_.lost - revived) + scan.tail.n;
    fi_next_ = c_.fsinfo_next;
    std::vector<Item> items, late;
    std::vector<Pl> plan, seen;
    uint8_t cur[512], aft[512];
    std::map<uint64_t, std::vector<uint8_t>> befores, afters;
    auto add = [&](uint64_t sector, int kind, std::vector<Item>& to) -> bool {
        if (r_.read(sector * 512, cur, 512))
            return false;
        Item it{sector, kind, crc32(cur, 512), 0};
        after_of(it, cur, aft);
        it.after = crc32(aft, 512);
        if (g.bits == 12 && kind <= 1) {
            befores[sector].assign(cur, cur + 512);
            if (it.before != it.after)
                afters[sector].assign(aft, aft + 512);
        }
        if (it.before != it.after)
            to.push_back(it);
        else
            seen.push_back({sector, it.before, it.after});
        return true;
    };
    auto edited = [&](uint64_t s) {
        auto e = std::lower_bound(edits_.begin(), edits_.end(), FatEdit{s * 512, 0, 0}, edit_before);
        return e != edits_.end() && e->off / 512 == s;
    };
    auto same = [&](uint64_t s) {
        for (uint32_t j = 0; j < scan.dels; j++)
            if (scan.del[j].off / 512 == s && memcmp(cur + scan.del[j].off % 512, scan.del[j].e, 32))
                return false;
        for (uint32_t j = 0; j < scan.ntrims; j++)
            if (scan.trims[j].off / 512 == s && memcmp(cur + scan.trims[j].off % 512, scan.trims[j].e, 32))
                return false;
        for (uint32_t j = 0; j < scan.nrevives; j++)
            if (scan.revives[j].off / 512 == s && memcmp(cur + scan.revives[j].off % 512, scan.revives[j].e, 32))
                return false;
        return true;
    };
    for (size_t d = 0; d < dels_.size(); d++) {
        uint64_t s = dels_[d] / 512;
        if ((d && dels_[d - 1] / 512 == s) || edited(s))
            continue;
        if (!add(s, 4, items)) {
            c_.exit = kFatIo;
            return refuse("io");
        }
        if (!same(s))
            return refuse("veto");
    }
    for (uint32_t u : order)
        for (int k : {1, 0})
            for (bool end : {true, false})
                for (uint32_t i : secs)
                    if (unit(i) == u && std::binary_search(end_secs.begin(), end_secs.end(), i) == end &&
                        !add(g.reserved + (uint64_t)k * g.fat_len + i, k, i == 0 && !lost0 ? late : items)) {
                        c_.exit = kFatIo;
                        return refuse("io");
                    }
    for (size_t d = 0; d < edits_.size(); d++) {
        uint64_t s = edits_[d].off / 512;
        if (d && edits_[d - 1].off / 512 == s)
            continue;
        if (!add(s, 4, items)) {
            c_.exit = kFatIo;
            return refuse("io");
        }
        if (!same(s))
            return refuse("veto");
    }
    bool fsinfo = art ? scan.tail.n > 0 : c_.lost || scan.longs || fsinfo_due_ || (fixes && c_.fsinfo_free);
    if (info && fsinfo && !add(g.fsinfo, 2, items)) {
        c_.exit = kFatIo;
        return refuse("io");
    }
    items.insert(items.end(), late.begin(), late.end());
    if (!art && c_.dirty_state && !add(0, 3, items)) {
        c_.exit = kFatIo;
        return refuse("io");
    }
    for (auto& it : items)
        plan.push_back({it.sector, it.before, it.after});
    plan.insert(plan.end(), seen.begin(), seen.end());
    if (!find_p_in(plan, 0))
        plan.push_back({0, crc32(s0_, 512), crc32(s0_, 512)});
    if (g.bits == 32 && g.fsinfo < g.reserved && !find_p_in(plan, g.fsinfo)) {
        uint32_t c = crc32(ck.fsinfo(), 512);
        plan.push_back({g.fsinfo, c, c});
    }
    if (items.empty())
        return;
    std::vector<std::pair<uint64_t, uint64_t>> mix, dirs;
    for (auto& it : items) {
        uint64_t lo, hi;
        window(it.sector, &lo, &hi);
        guard_.windows.push_back({lo, hi});
        auto w = std::make_pair(lo, hi);
        if (mixed(lo, hi) && std::find(mix.begin(), mix.end(), w) == mix.end() &&
            std::find(dirs.begin(), dirs.end(), w) == dirs.end())
            (it.kind == 4 ? dirs : mix).push_back(w);
    }
    if (mix.size() > (size_t)kWinSides || dirs.size() > kDirWins)
        return refuse("cap");
    mix.insert(mix.end(), dirs.begin(), dirs.end());
    guard_.entries = targets_;
    guard_.ends = ends_;
    for (uint32_t e : ends_) {
        uint64_t s1 = g.reserved + entry_off(e, g.bits) / 512, s2 = g.reserved + last_sector(e, g.bits);
        if (s1 != s2 && befores.count(s1) && befores.count(s2))
            guard_.olds.push_back({e, piece(befores[s1].data(), (s1 - g.reserved) * 512, e, g.bits, nullptr) |
                                          piece(befores[s2].data(), (s2 - g.reserved) * 512, e, g.bits, nullptr)});
    }
    guard_.dels = dels_;
    guard_.edits = edits_;
    guard_.entry1 = entry1_;
    uint64_t id = o_.run ? o_.run : (uint64_t)uptime_ms();
    for (bool clash = true; clash;) {
        clash = id == redo_run_;
        for (auto& p : pend_)
            clash = clash || p.run == id;
        id += clash;
    }
    run_ = id;
    seq_ = 0;
    open_ = 0;
    run_writes_ = 0;
    std::string fp((const char*)tab_[0], pages_ * 4);
    fp.append((const char*)tab_[1], pages_ * 4);
    std::vector<std::pair<int, size_t>> pages;
    for (auto& [lo, hi] : guard_.windows)
        for (uint64_t s = lo; s < hi; s++) {
            int k;
            size_t p;
            if (paged(s, &k, &p) && std::find(pages.begin(), pages.end(), std::make_pair(k, p)) == pages.end())
                pages.push_back({k, p});
        }
    if (!pre_.make(a_, kSpan) || !post_.make(a_, kSpan)) {
        c_.exit = kFatIo;
        return refuse("nomem");
    }
    uint8_t tc[4];
    le32_put(tc, (uint32_t)pages.size());
    fp.append((const char*)tc, 4);
    for (auto& [k, p] : pages) {
        uint64_t pl = page_lo(k, p), ph = page_hi(k, p);
        if (r_.read(pl * 512, pre_.p, (size_t)(ph - pl) * 512)) {
            c_.exit = kFatIo;
            return refuse("io");
        }
        uint8_t h[12];
        le32_put(h, (uint32_t)k);
        le32_put(h + 4, (uint32_t)p);
        le32_put(h + 8, (uint32_t)(ph - pl));
        fp.append((const char*)h, 12);
        for (uint64_t i = 0; i < ph - pl; i++) {
            le32_put(tc, crc32(pre_.p + i * 512, 512));
            fp.append((const char*)tc, 4);
        }
    }
    uint32_t tab = crc32(fp.data(), fp.size());
    le32_put(tc, tab);
    fp.append((const char*)tc, 4);
    if (!s_.put(side(id, "fp"), fp)) {
        c_.exit = kFatIo;
        return refuse("store");
    }
    for (auto& [lo, hi] : mix) {
        std::string img((size_t)(hi - lo) * 512, '\0');
        if (w_.read_direct(lo * 512, &img[0], img.size())) {
            c_.exit = kFatIo;
            return refuse("write");
        }
        for (uint64_t s = lo; s < hi; s++)
            known_[s].assign(img.begin() + (long)((s - lo) * 512), img.begin() + (long)((s - lo + 1) * 512));
        le32_put(tc, crc32(img.data(), img.size()));
        img.append((const char*)tc, 4);
        if (!s_.put(side(id, "w" + num(lo)), img)) {
            c_.exit = kFatIo;
            return refuse("store");
        }
    }
    long long size = s_.size(o_.log);
    uint64_t off = size > 0 ? (uint64_t)size + 1 : 0;
    std::string pl = "p " + num(id);
    for (auto& p : plan)
        pl += " " + num(p.sector) + ":" + hex32(p.before) + ":" + hex32(p.after);
    std::string head = (size > 0 ? "\n" : "") + seal("run " + num(id) + " " + num(o_.start) + " " + geom_text(g) + " " +
                                                      hex32(tab));
    std::string al;
    for (auto& [s, img] : afters)
        al += seal("a " + num(id) + " " + num(s) + " " + hexs(img.data(), 512));
    if (!s_.append(o_.log, head, false) || !log(pl, true) || (!al.empty() && !s_.append(o_.log, al, true))) {
        c_.exit = kFatIo;
        return refuse("store");
    }
    pend_.push_back({vol, id, off});
    if (!s_.put(o_.pend, pend_text(pend_, pend_bad_))) {
        pend_.pop_back();
        c_.exit = kFatIo;
        return refuse("store");
    }
    int64_t t0 = now_ms();
    static const char* const kind[] = {"f1", "f2", "fi", "s0", "de"};
    uint64_t done = 0;
    if (o_.progress)
        o_.progress->begin("writes", items.size());
    for (auto& it : items) {
        if (o_.progress)
            o_.progress->at(done++);
        if (!sector(it.sector, cur))
            break;
        if (crc32(cur, 512) == it.after)
            continue;
        after_of(it, cur, aft);
        uint32_t before = c_.writes;
        if (!put(it.sector, aft, kind[it.kind], &it.before, nullptr))
            break;
        run_writes_ += c_.writes - before;
    }
    c_.ms_w = now_ms() - t0;
    if (stop_) {
        end_stop(id, true);
        return;
    }
    if (o_.progress)
        o_.progress->end(items.size());
    c_.fix_lost = art ? 0 : scan.lost.n - revived;
    c_.fix_mirror = art ? 0 : scan.mirror.n;
    c_.fix_long = scan.longs;
    c_.fix_drop = art ? c_.art_drop : 0;
    c_.fix_cut = art ? c_.art_cut : 0;
    c_.fix_trim = fixes ? scan.ntrims : 0;
    c_.fix_twin = fixes ? scan.twins : 0;
    c_.fix_revive = fixes ? scan.nrevives : 0;
    c_.fix_dead = fixes ? scan.deads : 0;
    c_.fix_dirty_state = !art && c_.dirty_state;
    c_.fix_dirty_fat1 = entry1_ && c_.dirty_fat1;
    if (info && fsinfo) {
        const uint8_t* f = ck.fsinfo();
        c_.fix_fsinfo_free = le32(f + 488) != fi_free_;
        c_.fix_fsinfo_next = fi_next_;
    }
    log("end " + num(id) + " 7 " + num(run_writes_), true);
    finish_run(id);
    uint8_t s0[512], fi[512];
    bool has = g.bits == 32 && g.fsinfo < g.reserved;
    if (sector(0, s0) && (!has || sector(g.fsinfo, fi)))
        c_.fp = fat_fingerprint(s0, has ? fi : nullptr);
    if (!stop_) {
        c_.exit = kFatRepaired;
        art_ = art;
    }
}

void Repair::second_pass()
{
    FatCheck first = c_;
    c_ = FatCheck{};
    c_.vol = first.vol;
    second_ = true;
    tab_[0] = tab_[1] = nullptr;
    pre_.drop(a_);
    post_.drop(a_);
    Scan scan;
    bool refused = false;
    check(scan, &refused);
    c_.fix_drop = first.fix_drop;
    c_.fix_cut = first.fix_cut;
    c_.fix_long += first.fix_long;
    c_.fix_fsinfo_free = c_.fix_fsinfo_free || first.fix_fsinfo_free;
    c_.fix_fsinfo_next = c_.fix_fsinfo_next || first.fix_fsinfo_next;
    c_.redo = first.redo;
    c_.restored += first.restored;
    c_.writes += first.writes;
    c_.guard += first.guard;
    c_.ms_w += first.ms_w;
    c_.redo_drop = first.redo_drop;
    if (c_.fp.empty())
        c_.fp = first.fp;
    if (!stop_)
        c_.exit = kFatRepaired;
}

void Repair::body()
{
    int64_t t0 = now_ms();
    if (!pre_.make(a_, kSpan) || !post_.make(a_, kSpan)) {
        c_.exit = kFatIo;
        c_.why = "nomem";
        return;
    }
    std::string text;
    int e = s_.get(o_.pend, &text);
    if (e && e != ENOENT) {
        pend_err_ = true;
    } else if (!e) {
        pend_ = pend_parse(text, &pend_bad_);
    }
    std::string vol = fat_vol(o_.serial, o_.total);
    const Pend* mine = nullptr;
    for (auto& p : pend_)
        if (p.vol == vol)
            mine = &p;
    if (mine) {
        rotate(true);
        Pend en = *mine;
        uint8_t s[512];
        if (r_.read(0, s, 512)) {
            c_.exit = kFatIo;
            c_.why = "io";
            return;
        }
        FatGeom g;
        std::string why;
        bool ident = fat_geom(s, size_, &g, &why) == kFatClean && g.serial == o_.serial && g.total == o_.total;
        Run run;
        int err = 0;
        if (!load(en, &run, &err)) {
            if (err != ENOENT && err != EBADMSG && err != EFBIG) {
                c_.exit = kFatIo;
                c_.why = "log";
                return;
            }
            run = Run{};
            run.id = en.run;
            drop(run, "log");
            torn_ = true;
        } else if (fat_vol(run.g.serial, run.g.total) != vol || (ident && !same_geom(run.g, g))) {
            drop(run, "changed");
        } else {
            bool b0 = false;
            uint64_t last = 0;
            for (auto& x : run.w)
                if (x.seq >= last) {
                    last = x.seq;
                    b0 = x.lo == 0;
                }
            if (ident || b0) {
                redo_run_ = run.id;
                if (o_.progress) {
                    o_.progress->need(8);
                    o_.progress->begin("redo", run.w.size());
                }
                if (!redo(run)) {
                    end_stop(run.id, false);
                    return;
                }
                if (o_.progress)
                    o_.progress->end(run.w.size());
            }
        }
    }
    std::string pre = "fatfix." + hex32(o_.serial) + ".";
    for (auto& f : s_.list(o_.side)) {
        if (f.compare(0, pre.size(), pre) != 0)
            continue;
        uint64_t id = 0;
        size_t dot = f.find('.', pre.size());
        if (dot == std::string::npos || !parse64(f.substr(pre.size(), dot - pre.size()), &id))
            continue;
        bool live = false;
        for (auto& p : pend_)
            live = live || p.run == id;
        if (!live)
            s_.remove(o_.side + "/" + f);
    }
    if (torn_) {
        c_.exit = kFatBlocking;
        c_.why = "torn";
        return;
    }
    rotate(false);
    tab_[0] = tab_[1] = nullptr;
    pre_.drop(a_);
    post_.drop(a_);
    t1_.drop(a_);
    t2_.drop(a_);
    f1_.drop(a_);
    f2_.drop(a_);
    Scan scan;
    bool refused = false;
    uint32_t redo_writes = c_.writes;
    check(scan, &refused);
    if (!stop_ && !refused && c_.exit == kFatClean && redo_writes)
        c_.exit = kFatRepaired;
    if (!stop_ && art_ && o_.bound && now_ms() - t0 < (int64_t)(o_.bound / 3))
        second_pass();
}

}

FatProgress::FatProgress(std::string path) : path_(std::move(path)) {}

void FatProgress::need(uint32_t phases) { n_ = std::max(n_, k_ + phases); }

void FatProgress::begin(const char* phase, uint64_t total)
{
    phase_ = phase;
    k_++;
    n_ = std::max(n_, k_);
    done_ = 0;
    total_ = total;
    put();
}

void FatProgress::at(uint64_t done)
{
    done = std::min(done, total_);
    if (done == done_)
        return;
    int64_t now = clock ? clock() : now_ms();
    if (now - last_ < 100)
        return;
    done_ = done;
    put();
}

void FatProgress::end(uint64_t done)
{
    done_ = std::min(done, total_);
    put();
}

void FatProgress::put()
{
    last_ = clock ? clock() : now_ms();
    char b[96];
    int n = snprintf(b, sizeof b, "%s %u %u %llu %llu\n", phase_, k_, n_, (unsigned long long)done_,
                     (unsigned long long)total_);
    std::string line(b, n > 0 ? (size_t)n : 0);
    if (sink)
        sink(line);
    else if (!path_.empty())
        write_atomic(path_, line.data(), line.size());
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

int fat_limits(size_t need, uint64_t* as, uint64_t* data)
{
    unsigned long size = 0, ds = 0, skip;
    FILE* f = fopen("/proc/self/statm", "r");
    if (!f)
        return errno;
    int n = fscanf(f, "%lu %lu %lu %lu %lu %lu", &size, &skip, &skip, &skip, &skip, &ds);
    fclose(f);
    if (n != 6)
        return EINVAL;
    size_t page = (size_t)sysconf(_SC_PAGESIZE), more = need + kSlack;
    *as = (uint64_t)size * page + more;
    *data = (uint64_t)ds * page + more;
    return 0;
}

int fat_limit(size_t need)
{
    if (!kFatRlimits)
        return 0;
    uint64_t a = 0, d = 0;
    if (int e = fat_limits(need, &a, &d))
        return e;
    rlimit as{(rlim_t)a, (rlim_t)a};
    rlimit ds{(rlim_t)d, (rlim_t)d};
    if (setrlimit(RLIMIT_DATA, &ds) != 0 || setrlimit(RLIMIT_AS, &as) != 0)
        return errno;
    return 0;
}

size_t FatGeom::need() const { return bit_bytes(max_cluster) + page_count(*this) * 4 + kSlack; }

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
    uint64_t fat_clusters = (uint64_t)g->fat_len * 512 * 8 / (uint64_t)g->bits;
    if (fat_clusters < 3)
        return bad("fat");
    if (clusters > fat_clusters - 2)
        clusters = fat_clusters - 2;
    if (!clusters || clusters > (g->bits == 32 ? 0x0FFFFFF6u : g->bits == 16 ? 0xFFF4u : 0xFF4u))
        return bad("clusters");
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

bool fat_over_cap(const FatGeom& g) { return g.max_cluster > 2 && g.max_cluster - 2 > board::kFatClusterCap; }

size_t fat_check_need(const FatGeom& g) { return fat_over_cap(g) ? cap_need(false) : g.need(); }

bool FatCheck::blocking() const
{
    return revisit || into_free || through_bad || short_chain || start_range || start0_size || range_reached ||
           depth || bad_bpb || media_both || media_fat1;
}

bool FatCheck::report() const
{
    return lost || lost_chains || range_lost || long_chain || long_svc || long_art || size0_start;
}

FatCheck fat_check(FatReader& r, uint64_t size, FatAlloc& a, FatProgress* p, int64_t bound_ms)
{
    int64_t now = now_ms();
    int64_t until = bound_ms <= 0 ? 0 : bound_ms > INT64_MAX - now ? INT64_MAX : now + bound_ms;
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
        c.vol = fat_vol(c.g.serial, c.g.total);
        c.dirty_state = c.g.state & 1;
        size_t limit = a.limit;
        if (a.limit == SIZE_MAX)
            a.limit = fat_check_need(c.g);
        Checker(r, a, c, nullptr, p, until).run();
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
    n("partial", c.partial);
    n("revisit", c.revisit);
    n("into_free", c.into_free);
    n("through_bad", c.through_bad);
    n("short_chain", c.short_chain);
    n("start_range", c.start_range);
    n("start0_size", c.start0_size);
    n("range_reached", c.range_reached);
    n("depth", c.depth);
    n("art_drop", c.art_drop);
    n("art_cut", c.art_cut);
    n("lost", c.lost);
    n("lost_chains", c.lost_chains);
    n("range_lost", c.range_lost);
    n("long_chain", c.long_chain);
    n("long_svc", c.long_svc);
    n("long_art", c.long_art);
    n("size0_start", c.size0_start);
    n("cut_short", c.cut_short);
    n("cut_free", c.cut_free);
    n("twin_temp", c.twin_temp);
    n("twin_dead", c.twin_dead);
    n("dead_ours", c.dead_ours);
    n("dead_user", c.dead_user);
    n("erased", c.erased);
    n("erased_art", c.erased_art);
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
        snprintf(b, sizeof b, "fat %d clusters %u free %u\nfats %u\n", c.g.bits,
                 c.g.max_cluster ? c.g.max_cluster - 2 : 0, c.free, c.g.fats);
        o += b;
    }
    if (c.has_crc) {
        snprintf(b, sizeof b, "fatcrc %08x\n", c.fat_crc);
        o += b;
    }
    n("fix_lost", c.fix_lost);
    n("fix_mirror", c.fix_mirror);
    n("fix_long", c.fix_long);
    n("fix_drop", c.fix_drop);
    n("fix_cut", c.fix_cut);
    n("fix_trim", c.fix_trim);
    n("fix_twin", c.fix_twin);
    n("fix_revive", c.fix_revive);
    n("fix_dead", c.fix_dead);
    n("fix_dirty_state", c.fix_dirty_state);
    n("fix_dirty_fat1", c.fix_dirty_fat1);
    n("fix_fsinfo_free", c.fix_fsinfo_free);
    n("fix_fsinfo_next", c.fix_fsinfo_next);
    n("redo", c.redo);
    n("restored", c.restored);
    n("writes", c.writes);
    n("guard", c.guard);
    if (!c.redo_drop.empty())
        o += "redo_drop " + c.redo_drop + "\n";
    if (!c.fp.empty())
        o += "fp " + c.fp + "\n";
    if (!c.vol.empty())
        o += "vol " + c.vol + "\n";
    for (auto& s : c.named)
        o += "entry " + s + "\n";
    snprintf(b, sizeof b, "walk %llu files %llu dirs %llu bytes %llu reads\nms %lld %lld %lld %lld\nheap %zu\n",
             (unsigned long long)c.files, (unsigned long long)c.dirs, (unsigned long long)c.walk_bytes,
             (unsigned long long)c.walk_reads, (long long)c.ms_f, (long long)c.ms_d, (long long)c.ms_l,
             (long long)c.ms_w, c.heap_peak);
    return o + b;
}

namespace {

int exfat_volume(const uint8_t* s, uint64_t size, FatVolume* v)
{
    ExfatGeom g;
    std::string why;
    if (!exfat_geom(s, size, &g, &why))
        return why == "sector" ? kFatNotChecked : kFatBlocking;
    uint8_t m[512];
    memcpy(m, s, sizeof m);
    m[106] &= 0x06;
    m[107] = 0;
    m[112] = 0;
    v->total = g.clusters;
    v->dirty = s[106] & 0x02;
    v->fp = fat_fingerprint(m, nullptr);
    return kFatClean;
}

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
    fat_ident(s, v);
    v->hash = fat_fmt_hash(s);
    if (!v->has_serial)
        v->serial = g.serial;
    v->total = g.total;
    if (v->fs == "exfat" && *board::kFsckExfat)
        return exfat_volume(s, size, v);
    if (rc != kFatClean)
        return rc;
    v->scale = fat_scale(g, false);
    v->fix_scale = fat_scale(g, true);
    uint32_t cb = clean_bit(g.bits);
    if (cb && r.read(g.fat_off(0) + (uint64_t)(g.bits / 8), e, (size_t)(g.bits / 8)))
        return kFatIo;
    v->dirty = (g.state & 1) || (cb && !(entry_at(e, 1, g.bits) & cb));
    bool info = g.bits == 32 && g.fsinfo < g.reserved;
    if (info && r.read((uint64_t)g.fsinfo * 512, fsinfo, 512))
        return kFatIo;
    v->fp = fat_fingerprint(s, info ? fsinfo : nullptr);
    return kFatClean;
}

int fat_backup_volume(FatReader& r, uint64_t size, FatVolume* v)
{
    *v = FatVolume{};
    uint8_t s[512];
    if (r.read(6 * 512, s, 512))
        return kFatIo;
    FatGeom g;
    std::string why;
    int rc = fat_geom(s, size, &g, &why);
    if (rc != kFatClean || g.bits != 32)
        return rc == kFatClean ? kFatNotChecked : rc;
    v->serial = g.serial;
    v->total = g.total;
    v->has_serial = true;
    v->scale = fat_scale(g, false);
    v->fix_scale = fat_scale(g, true);
    return kFatClean;
}

FatRecord fat_record(const std::string& rest)
{
    FatRecord r;
    auto w = words(rest);
    for (size_t i = 0; i < w.size(); i++) {
        if (i == 0)
            r.cls = w[i];
        else if (w[i] == "fix")
            r.fix = true;
        else if (w[i] == "torn")
            r.torn = true;
        else if (w[i] == "fixfail" && i + 1 < w.size())
            r.fixfail = atoi(w[++i].c_str());
        else if (w[i] == "veto" && i + 2 < w.size()) {
            r.veto = w[i + 1];
            r.veto_crc = w[i + 2];
            i += 2;
        } else if (w[i] == "rerun" && i + 1 < w.size())
            r.rerun = w[++i];
        else if (w[i] == "caprerun" && i + 1 < w.size())
            r.cap_rerun = w[++i];
        else if (w[i] == "closed" && i + 1 < w.size())
            r.closed = w[++i];
    }
    return r;
}

std::string fat_record_text(const FatRecord& r)
{
    if (r.cls.empty())
        return "";
    std::string o = r.cls;
    if (r.fix)
        o += " fix";
    if (r.fixfail > 0)
        o += " fixfail " + std::to_string(r.fixfail);
    if (r.torn)
        o += " torn";
    if (!r.veto.empty())
        o += " veto " + r.veto + " " + r.veto_crc;
    if (!r.rerun.empty())
        o += " rerun " + r.rerun;
    if (!r.cap_rerun.empty())
        o += " caprerun " + r.cap_rerun;
    if (!r.closed.empty())
        o += " closed " + r.closed;
    return o;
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

std::string fat_reopen(const std::string& record)
{
    std::string out;
    for (size_t at = 0; at < record.size();) {
        size_t end = std::min(record.find('\n', at), record.size());
        std::string line = record.substr(at, end - at);
        out += line.substr(0, line.find(" closed ")) + "\n";
        at = end + 1;
    }
    return out;
}

int fat_probe(const FatVolume& v, const std::string& record, const std::string& pend)
{
    if (fat_pend_has(pend, v))
        return kFatProbeCheck;
    if (v.scale >= 2)
        return kFatClean;
    std::string line = fat_line(record, v);
    if (line.empty())
        return v.dirty ? kFatProbeCheck : kFatClean;
    auto w = words(line);
    if (w.empty())
        return kFatProbeCheck;
    for (auto& t : w)
        if (t == "fix")
            return kFatProbeCheck;
    bool cls = w[0] == "checked" || w[0] == "reported" || w[0] == "partial";
    return cls && w.size() >= 3 && w[w.size() - 2] == "closed" && w.back() == v.fp ? kFatClean : kFatProbeCheck;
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

FatFdWriter::FatFdWriter(int fd, bool direct) : fd(fd), direct(direct)
{
    void* p = nullptr;
    if (posix_memalign(&p, 4096, kSpan) == 0)
        bounce = (uint8_t*)p;
}

FatFdWriter::~FatFdWriter() { free(bounce); }

namespace {

int fd_io(FatFdWriter& w, bool put, uint64_t off, void* buf, size_t n)
{
    if (n > kSpan || (w.direct && !w.bounce))
        return EINVAL;
    int fl = fcntl(w.fd, F_GETFL);
    if (w.direct && (fl < 0 || fcntl(w.fd, F_SETFL, fl | O_DIRECT) != 0))
        return errno ? errno : EINVAL;
    uint8_t* p = w.direct ? w.bounce : (uint8_t*)buf;
    if (put && w.direct)
        memcpy(p, buf, n);
    int e = 0;
    for (size_t got = 0; got < n && !e;) {
        ssize_t r = put ? pwrite_at(w.fd, p + got, n - got, (off_t)(off + got))
                        : pread(w.fd, p + got, n - got, (off_t)(off + got));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            e = r < 0 && errno ? errno : EIO;
        else
            got += (size_t)r;
    }
    if (w.direct)
        fcntl(w.fd, F_SETFL, fl);
    if (!e && !put && w.direct)
        memcpy(buf, p, n);
    if (!e && put && !w.direct && fdatasync(w.fd) != 0)
        e = errno ? errno : EIO;
    return e;
}

}

int FatFdWriter::write(uint64_t off, const void* buf, size_t n) { return fd_io(*this, true, off, (void*)buf, n); }

int FatFdWriter::read_direct(uint64_t off, void* buf, size_t n) { return fd_io(*this, false, off, buf, n); }

int FatFileStore::get(const std::string& path, std::string* out)
{
    out->clear();
    if (access(path.c_str(), F_OK) != 0)
        return errno == ENOENT ? ENOENT : (errno ? errno : EIO);
    std::vector<uint8_t> b;
    errno = 0;
    if (!read_file(path, b, kFatLogCap))
        return errno ? errno : EFBIG;
    out->assign(b.begin(), b.end());
    return 0;
}

int FatFileStore::read(const std::string& path, char* buf, size_t cap, size_t* n)
{
    *n = 0;
    int f = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return errno ? errno : EIO;
    int e = 0;
    for (;;) {
        if (*n == cap) {
            char extra;
            ssize_t r = pread(f, &extra, 1, (off_t)*n);
            e = r > 0 ? EFBIG : r < 0 ? (errno ? errno : EIO) : 0;
            break;
        }
        ssize_t r = pread(f, buf + *n, cap - *n, (off_t)*n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0) {
            e = errno ? errno : EIO;
            break;
        }
        if (r == 0)
            break;
        *n += (size_t)r;
    }
    close(f);
    return e;
}

long long FatFileStore::size(const std::string& path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 ? (long long)st.st_size : -1;
}

bool FatFileStore::put(const std::string& path, const std::string& data)
{
    return write_atomic(path, data.data(), data.size(), "", board::kDataMode);
}

bool FatFileStore::append(const std::string& path, const std::string& data, bool sync)
{
    bool fresh = access(path.c_str(), F_OK) != 0;
    int f = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, board::kDataMode);
    if (f < 0)
        return false;
    bool ok = true;
    for (size_t got = 0; got < data.size() && ok;) {
        ssize_t r = ::write(f, data.data() + got, data.size() - got);
        if (r < 0 && errno == EINTR)
            continue;
        ok = r > 0;
        got += ok ? (size_t)r : 0;
    }
    ok = ok && (!sync || fsync(f) == 0);
    ok = close(f) == 0 && ok;
    return ok && (!fresh || fsync_dir(dir_of(path)));
}

bool FatFileStore::remove(const std::string& path) { return unlink(path.c_str()) == 0 || errno == ENOENT; }

bool FatFileStore::rename(const std::string& from, const std::string& to)
{
    return ::rename(from.c_str(), to.c_str()) == 0 && fsync_dir(dir_of(to));
}

std::vector<std::string> FatFileStore::list(const std::string& dir)
{
    std::vector<std::string> out;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d))
            if (e->d_name[0] != '.')
                out.push_back(e->d_name);
        closedir(d);
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool FatGuard::change(uint64_t s, const uint8_t* b, const uint8_t* a)
{
    auto fire = [&] {
        fires++;
        return false;
    };
    if (!memcmp(b, a, 512))
        return true;
    if (s == 0) {
        int so = state_off(g);
        for (int i = 0; i < 512; i++)
            if (b[i] != a[i] && !(i == so && a[i] == (uint8_t)(b[i] & ~1)))
                return fire();
        return true;
    }
    if (g.bits == 32 && g.fsinfo && s == g.fsinfo && g.fsinfo < g.reserved) {
        for (int i = 0; i < 512; i++)
            if (b[i] != a[i] && (i < 488 || i >= 496))
                return fire();
        return true;
    }
    if (s >= g.data_start) {
        for (int i = 0; i < 512; i++) {
            if (b[i] == a[i])
                continue;
            int f = i % 32;
            uint64_t at = s * 512 + (uint64_t)(i - f);
            auto x = std::lower_bound(edits.begin(), edits.end(), at,
                                      [](const FatEdit& e, uint64_t o) { return e.off < o; });
            const uint8_t* ae = a + (i - f);
            bool field = f == 26 || f == 27 || f >= 28 || (g.bits == 32 && (f == 20 || f == 21));
            if (field && x != edits.end() && x->off == at && entry_start(ae, g.bits) == x->start &&
                le32(ae + 28) == x->size)
                continue;
            if (f || !b[i] || b[i] == 0xE5 || a[i] != 0xE5 ||
                !std::binary_search(dels.begin(), dels.end(), s * 512 + (uint64_t)i))
                return fire();
        }
        return true;
    }
    int k = fat_copy(g, s);
    if (k < 0)
        return fire();
    uint32_t low = low_mask(g.bits), flags = entry1_flags(g.bits);
    uint64_t rel = (s - g.reserved - (uint64_t)k * g.fat_len) * 512, bits = (uint64_t)g.bits;
    for (uint64_t e = rel * 8 / bits; e * bits < (rel + 512) * 8; e++) {
        uint32_t m, x = piece(b, rel, e, g.bits, &m), y = piece(a, rel, e, g.bits, nullptr);
        if (x == y)
            continue;
        if (e == 1) {
            if (!entry1 || ((x ^ y) & ~flags))
                return fire();
            continue;
        }
        bool end = std::binary_search(ends.begin(), ends.end(), (uint32_t)e);
        uint32_t old = x & low;
        if (end && (m & low) != low) {
            auto o = std::lower_bound(olds.begin(), olds.end(), std::make_pair((uint32_t)e, 0u));
            if (o == olds.end() || o->first != e || ((o->second ^ x) & m & low))
                return fire();
            old |= o->second & low & ~m;
        }
        if (e < 2 || e >= g.max_cluster || ((x ^ y) & ~low) != 0 ||
            (end ? (y & low) != (low & m) || old < 2 || old >= g.max_cluster
                 : !std::binary_search(entries.begin(), entries.end(), (uint32_t)e) || (y & low) != 0))
            return fire();
    }
    return true;
}

bool FatGuard::restore(uint64_t s, const uint8_t* data, uint32_t logged, const uint8_t* other)
{
    if (other) {
        if (fat_copy(g, s) >= 0 && g.fats == 2 && !memcmp(data, other, 512) && crc32(data, 512) == logged)
            return true;
    } else {
        for (auto& w : windows)
            if (s >= w.first && s < w.second && crc32(data, 512) == logged)
                return true;
    }
    fires++;
    return false;
}

size_t FatGeom::repair_need() const { return need() + page_count(*this) * 12 + (1152 << 10) + kFatLogCap; }

size_t fat_repair_bound(uint64_t size)
{
    FatGeom g;
    uint64_t clusters = size / 512;
    g.bits = 32;
    g.max_cluster = (uint32_t)(clusters < board::kFatClusterCap ? clusters : board::kFatClusterCap) + 2;
    return g.repair_need();
}

FatCheck fat_repair(FatReader& r, FatWriter& w, FatStore& s, uint64_t size, FatAlloc& a, const FatRepairOpts& o)
{
    FatCheck c;
    size_t limit = a.limit;
    if (a.limit == SIZE_MAX) {
        uint8_t b[512];
        FatGeom g;
        std::string why;
        a.limit = r.read(0, b, 512) == 0 && fat_geom(b, size, &g, &why) == kFatClean && !fat_over_cap(g)
                      ? g.repair_need()
                      : fat_repair_bound(size);
    }
    c.vol = fat_vol(o.serial, o.total);
    Repair(r, w, s, size, a, o, c).run();
    a.limit = limit;
    c.heap_peak = a.peak;
    return c;
}

bool fat_repairable(const std::string& results, bool* few)
{
    if (results.empty() || results[0] < '0' || results[0] > '9')
        return false;
    int cls = atoi(results.c_str());
    auto all = lines_of(results, nullptr);
    if (std::find(all.begin(), all.end(), "fs exfat") != all.end()) {
        uint64_t rc = 0, keep = 0, other = 0;
        for (auto& l : all) {
            auto w = words(l);
            uint64_t v = 0;
            if (w.size() != 2 || !parse64(w[1], &v))
                continue;
            if (w[0] == "exfat")
                rc = v;
            else if (w[0] == "exfat_keep")
                keep = v;
            else if (w[0] == "exfat_fix" || w[0] == "exfat_cut" || w[0] == "exfat_drop" || w[0] == "exfat_name")
                other += v;
        }
        if (few)
            *few = false;
        return cls == kFatBlocking && rc == 4 && keep && !other;
    }
    if (cls != kFatClean && cls != kFatReport && cls != kFatBlocking)
        return false;
    bool trig = false, art = false, two = false;
    uint64_t drops = 0, cuts = 0, lost = 0, chains = 0, shorts = 0, frees = 0, cut_shorts = 0, cut_frees = 0;
    uint64_t visits = 0, twins = 0, deads = 0, ours = 0;
    static const char* const kNo[] = {"why",         "bad_bpb",     "media_both", "media_fat1", "long_chain",
                                      "size0_start", "backup_boot", "fsinfo_sig", "partial"};
    static const char* const kOut[] = {"through_bad", "start_range", "start0_size", "range_reached",
                                       "depth",       "long_svc",    "erased"};
    for (auto& l : lines_of(results, nullptr)) {
        auto w = words(l);
        if (w.empty())
            continue;
        for (const char* k : kNo)
            if (w[0] == k)
                return false;
        for (const char* k : kOut)
            if (cls == kFatBlocking && w[0] == k)
                return false;
        trig = trig || w[0] == "lost" || w[0] == "long_svc" || w[0] == "long_art";
        art = art || w[0] == "art_drop" || w[0] == "art_cut";
        two = two || (w[0] == "fats" && w.size() == 2 && w[1] == "2");
        uint64_t v = w.size() == 2 ? strtoull(w[1].c_str(), nullptr, 10) : 0;
        if (w[0] == "art_drop")
            drops = v;
        else if (w[0] == "lost")
            lost = v;
        else if (w[0] == "lost_chains")
            chains = v;
        else if (w[0] == "art_cut" || w[0] == "long_art")
            cuts += v;
        else if (w[0] == "short_chain")
            shorts = v;
        else if (w[0] == "into_free")
            frees = v;
        else if (w[0] == "cut_short")
            cut_shorts = v;
        else if (w[0] == "cut_free")
            cut_frees = v;
        else if (w[0] == "revisit")
            visits = v;
        else if (w[0] == "twin_temp")
            twins = v;
        else if (w[0] == "twin_dead")
            deads = v;
        else if (w[0] == "dead_ours")
            ours = v;
    }
    bool found = shorts || frees || visits;
    bool fixes = cls == kFatBlocking && !art && found && shorts == cut_shorts && frees == cut_frees + deads + ours &&
                 shorts + cut_frees <= kFatFixHeads && deads <= kFatFixHeads && ours <= kFatFixHeads &&
                 visits == twins && twins <= kFatFixHeads;
    if (cls == kFatBlocking && found && !fixes)
        return false;
    art = art && drops <= kFatFixHeads && cuts <= kFatFixHeads;
    bool within = lost <= kFatFixClusters && (chains <= kFatFixHeads || lost <= kFatFixFew);
    if (few)
        *few = chains > kFatFixHeads && lost <= kFatFixFew;
    return two && (art || (cls != kFatBlocking && trig && within) || (fixes && within));
}

std::string fat_rerun_state(int cls, bool dirty, const std::string& crc)
{
    return (crc.empty() ? "-" : crc) + (cls == kFatClean && !dirty ? "/c" : "/d");
}

std::string fat_vol(uint32_t serial, uint32_t total) { return hex32(serial) + ":" + num(total); }

std::string fat_pend_drop(const std::string& pend, const FatVolume& v, std::vector<uint64_t>* runs)
{
    std::vector<std::string> bad;
    std::vector<Pend> keep;
    for (auto& p : pend_parse(pend, &bad)) {
        if (p.vol == fat_vol(v.serial, v.total))
            runs->push_back(p.run);
        else
            keep.push_back(p);
    }
    return pend_text(keep, bad);
}

std::string fat_pend_add(const std::string& pend, const FatVolume& v)
{
    std::vector<std::string> bad;
    std::vector<Pend> keep;
    for (auto& p : pend_parse(pend, &bad))
        if (p.vol != fat_vol(v.serial, v.total))
            keep.push_back(p);
    keep.push_back({fat_vol(v.serial, v.total), 0, 0});
    return pend_text(keep, bad);
}

bool fat_pend_has(const std::string& pend, const FatVolume& v)
{
    std::vector<std::string> bad;
    for (auto& p : pend_parse(pend, &bad))
        if (p.vol == fat_vol(v.serial, v.total))
            return true;
    return !bad.empty();
}

std::vector<std::pair<uint64_t, uint64_t>> fat_pend_runs(const std::string& pend, const std::string& vol, bool own)
{
    std::vector<std::string> bad;
    std::vector<std::pair<uint64_t, uint64_t>> runs;
    for (auto& p : pend_parse(pend, &bad))
        if ((p.vol == vol) == own)
            runs.push_back({p.run, p.off});
    return runs;
}

bool fat_pend_keeps(const std::string& was, const std::string& now, const std::string& vol)
{
    std::vector<std::string> bad[2];
    std::vector<std::pair<std::string, uint64_t>> others[2];
    const std::string* text[2] = {&was, &now};
    for (int i = 0; i < 2; i++)
        for (auto& p : pend_parse(*text[i], &bad[i]))
            if (p.vol != vol)
                others[i].push_back({p.vol, p.run});
    return bad[0] == bad[1] && others[0] == others[1];
}

bool fat_log_whole(const std::string& text, const std::function<bool(uint64_t)>& run)
{
    bool torn = false;
    size_t at = 0;
    for (auto& l : lines_of(text, &torn)) {
        std::string t;
        uint64_t id = 0;
        if (l.empty() && at++ == 0)
            continue;
        if (l.size() >= kFatLogLine || !unseal(l, &t))
            return false;
        auto w = words(t);
        if (w.size() < 2 || !parse64(w[1], &id) || w[1] != num(id) || !run(id))
            return false;
    }
    return !torn;
}

int fat_log_part(std::string_view text, uint64_t run, uint64_t off, const std::function<void(const std::string&)>& line)
{
    std::string ids = num(run);
    int e = 0;
    {
        Run r;
        e = load_run(text, run, off, &r);
    }
    if (e == EBADMSG)
        line(seal("run " + ids + " bad"));
    if (e)
        return e;
    bool first = true;
    for (size_t at = run_at(text, run, off), z; (z = text.find('\n', at)) != std::string_view::npos; at = z + 1) {
        std::string l(text.substr(at, z - at)), t;
        if (!unseal(l, &t))
            continue;
        auto w = words(t);
        if (w.size() < 2 || w[1] != ids || (w[0] == "run" && !first))
            continue;
        first = false;
        line(l + "\n");
    }
    return 0;
}

std::string fat_log_run(const std::string& text, uint64_t run)
{
    std::string out, ids = num(run);
    for (size_t at = 0, e; (e = text.find('\n', at)) != std::string::npos; at = e + 1) {
        std::string l = text.substr(at, e - at), t;
        if (!unseal(l, &t)) {
            out = "?";
            break;
        }
        auto w = words(t);
        if (w.size() > 1 && w[1] == ids)
            out += l + "\n";
    }
    return out;
}

std::string fat_fmt_hash(const uint8_t* sector0)
{
    uint8_t m[512];
    memcpy(m, sector0, sizeof m);
    if (!memcmp(m + 3, "EXFAT   ", 8)) {
        m[106] = 0;
        m[107] = 0;
    } else if (!le16(m + 22) && le32(m + 36)) {
        m[65] = 0;
    } else {
        m[37] = 0;
    }
    return fat_fingerprint(m, nullptr);
}

std::vector<FatFmtLine> fat_fmt_lines(const std::string& text)
{
    std::vector<FatFmtLine> out;
    for (auto& l : lines_of(text, nullptr)) {
        std::string t;
        std::vector<std::string> w;
        if (!unseal(l, &t))
            continue;
        w = words(t);
        bool start = w.size() == 5 && w[4].size() < 20 && w[4].find_first_not_of("0123456789") == std::string::npos;
        if (w.size() == 4 || start)
            out.push_back({w[0], w[1], w[2], w[3], start ? w[4] : ""});
    }
    return out;
}

namespace {

std::string fmt_side(const std::string& path) { return path.substr(0, path.rfind('/') + 1) + "format.start"; }

}

bool fat_fmt_read(const std::string& path, std::vector<FatFmtLine>* lines, int* err)
{
    std::string text, side;
    FatFileStore s;
    int e = s.get(path, &text);
    lines->clear();
    if (!e || e == ENOENT)
        e = s.get(fmt_side(path), &side);
    if (e && e != ENOENT) {
        *err = e;
        return false;
    }
    *lines = fat_fmt_lines(text);
    for (auto& l : lines_of(side, nullptr)) {
        std::string t;
        std::vector<std::string> w;
        if (!unseal(l, &t))
            continue;
        w = words(t);
        if (w.size() != 4 || w[3].empty() || w[3].size() >= 20 ||
            w[3].find_first_not_of("0123456789") != std::string::npos)
            continue;
        for (FatFmtLine& f : *lines)
            if (f.cid == w[0] && f.serial == w[1] && f.hash == w[2] && f.start.empty())
                f.start = w[3];
    }
    return true;
}

int fat_fmt_put(const std::string& path, const std::vector<FatFmtLine>& lines)
{
    std::string text, side, at = fmt_side(path);
    for (auto& l : lines) {
        text += seal(l.cid + " " + l.serial + " " + l.hash + " " + l.seen);
        if (!l.start.empty())
            side += seal(l.cid + " " + l.serial + " " + l.hash + " " + l.start);
    }
    errno = 0;
    if (side.empty() ? unlink(at.c_str()) != 0 && errno != ENOENT
                     : !write_atomic(at, side.data(), side.size(), "", board::kDataMode))
        return errno ? errno : EIO;
    errno = 0;
    if (write_atomic(path, text.data(), text.size(), "", board::kDataMode))
        return 0;
    return errno ? errno : EIO;
}

bool fat_fmt_capped(const std::vector<FatFmtLine>& lines, const std::string& cid, std::string* held)
{
    held->clear();
    for (auto& l : lines) {
        if (l.cid == cid)
            return false;
        *held += (held->empty() ? "" : " ") + l.cid;
    }
    return lines.size() >= kFatPendLines;
}

int64_t fat_fmt_start(const std::vector<FatFmtLine>& lines, const std::string& cid)
{
    for (auto& l : lines)
        if (l.cid == cid && !l.start.empty())
            return (int64_t)strtoull(l.start.c_str(), nullptr, 10);
    return -1;
}

FatFmtGate fat_fmt_gate(const std::string& path, const std::string& cid, const std::string& hash, FatFmtLine* line,
                        int* err)
{
    std::vector<FatFmtLine> lines;
    if (!fat_fmt_read(path, &lines, err))
        return FatFmtGate::Unread;
    auto it = std::find_if(lines.begin(), lines.end(), [&](const FatFmtLine& l) { return l.cid == cid; });
    if (it == lines.end())
        return FatFmtGate::None;
    *line = *it;
    if (hash.empty() || it->hash != hash)
        return FatFmtGate::Held;
    lines.erase(it);
    *err = fat_fmt_put(path, lines);
    return *err ? FatFmtGate::DropFailed : FatFmtGate::Dropped;
}

}
