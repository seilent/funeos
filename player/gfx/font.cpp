#include "font.h"

#include <cerrno>
#include <cfloat>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "stb_truetype.h"

#include <algorithm>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/memledger.h"
#include "../core/press.h"
#include "../core/prof.h"
#include "../lib/kana.h"
#include "../lib/util.h"
#include "fontkey.h"
#include "rscratch.h"
#include "shape.h"
#include "turn.h"

namespace fd {

using namespace fontkey;

namespace {

constexpr size_t kJobCap = 256;
constexpr size_t kJobGrow = 256;
constexpr bool kDeferWarm = board::kBackend == board::BackendKind::Cpu;
constexpr int kDirect = 0xFE;
constexpr int kTurnCw = 0xFD;
constexpr int kTurnCcw = 0xFC;
constexpr int kPhase = 0xC0;
constexpr int kQuarter = 0xB0;
constexpr int kQuarterCcw = 0xA0;
constexpr int kTilt = 0x80;
constexpr int kWarmNice = 10;
constexpr unsigned long kSquashfsMagic = 0x73717368;
constexpr uint64_t kCopyBlock = 131072;
constexpr size_t kTableCap = 64;
constexpr int kEdgeCut = 16;
constexpr char kMarks[] = {'.', ':', ',', ';'};
constexpr uint32_t kEdgeUnset = UINT32_MAX;
constexpr int kEdgeIdleCps = 36;
constexpr int kEdgeIdleGlyphs = 4;
constexpr int64_t kEdgeIdleUs = 1000;
constexpr int kCapsSetBits = 10, kCapsWays = 4;
constexpr size_t kCapsSteps = (size_t)kCapsWays << kCapsSetBits;
constexpr int kCapsZoom = 15;

template <class Seg>
[[gnu::cold]] int outline_segs(const stbtt_fontinfo* info, int gid, const Seg& seg)
{
    stbtt_vertex* v = nullptr;
    int n = glyph_matched(info, gid) ? 0 : stbtt_GetGlyphShape(info, gid, &v);
    float x = 0, y = 0, sx = 0, sy = 0;
    bool open = false;
    for (int i = 0; i < n; i++) {
        float nx = v[i].x, ny = v[i].y;
        if (v[i].type == STBTT_vmove) {
            if (open)
                seg(x, y, sx, sy);
            sx = nx;
            sy = ny;
            open = true;
        } else if (v[i].type == STBTT_vline) {
            seg(x, y, nx, ny);
        } else {
            bool cubic = v[i].type == STBTT_vcubic;
            float qx[kEdgeCut + 1], qy[kEdgeCut + 1];
            for (int k = 0; k <= kEdgeCut; k++) {
                float t = (float)k / kEdgeCut, s = 1 - t;
                if (cubic) {
                    qx[k] = s * s * s * x + 3 * s * s * t * v[i].cx + 3 * s * t * t * v[i].cx1 + t * t * t * nx;
                    qy[k] = s * s * s * y + 3 * s * s * t * v[i].cy + 3 * s * t * t * v[i].cy1 + t * t * t * ny;
                } else {
                    qx[k] = s * s * x + 2 * s * t * v[i].cx + t * t * nx;
                    qy[k] = s * s * y + 2 * s * t * v[i].cy + t * t * ny;
                }
            }
            for (int d = 1; d <= kEdgeCut; d *= 2)
                if (cubic || d == 1 || d == kEdgeCut)
                    for (int k = 0; k < kEdgeCut; k += d)
                        seg(qx[k], qy[k], qx[k + d], qy[k + d]);
        }
        x = nx;
        y = ny;
    }
    if (open)
        seg(x, y, sx, sy);
    if (v)
        stbtt_FreeShape(info, v);
    return n;
}

const char* kFaceFiles[Fonts::kPrimFaces] = {"selawkl.ttf", "selawk.ttf", "selawkb.ttf", "selawksl.ttf", "selawksb.ttf"};
const char* kLetterFace = "NotoSans-Regular.ttf";
const char* kSerifFace = "NotoSerifJP-Regular.otf";
static_assert((int)Weight::SemiBold + 1 == Fonts::kPrimFaces);
const char* kStyleFiles[Fonts::kStyleFaces] = {"Gabarito-Regular.ttf", "Gabarito-Medium.ttf", "Gabarito-SemiBold.ttf",
                                               "Gabarito-Bold.ttf", "Gabarito-ExtraBold.ttf"};
static_assert((int)Weight::StyleRegular == Fonts::kPrimFaces);
static_assert((int)Weight::StyleExtraBold + 1 == Fonts::kPrimFaces + Fonts::kStyleFaces);

const struct {
    const char* file;
    fx em, rise;
} kHanFaces[] = {{"default.otf", tok::fontHanEm, tok::fontHanRise}};

const std::pair<uint32_t, uint32_t> kHanRanges[] = {{0x3400, 0x4DBF},   {0x4E00, 0x9FFF},   {0xF900, 0xFAFF},
                                                    {0x20000, 0x3134F}, {0x2F800, 0x2FA1F}, {0x3005, 0x3007},
                                                    {0x3021, 0x3029},   {0x303B, 0x303B}};

const std::pair<uint32_t, uint32_t> kHalfKanaRanges[] = {{0xFF61, 0xFF9F}};

const std::pair<uint32_t, uint32_t> kHangulRanges[] = {{0x1100, 0x11FF}, {0xAC00, 0xD7AF}};

const std::pair<uint32_t, uint32_t> kCasedRanges[] = {{0x386, 0x3AB}, {0x400, 0x42F}, {0x490, 0x4F9}};

constexpr std::pair<uint32_t, uint32_t> kNoLetters[] = {{0x05BE, 0x05BE}, {0x05C0, 0x05C0}, {0x05C3, 0x05C3},
                                                        {0x05C6, 0x05C6}, {0x05F3, 0x05F4}, {0x0600, 0x060F},
                                                        {0x061B, 0x061F}, {0x0660, 0x066D}, {0x06D4, 0x06D4},
                                                        {0x06DD, 0x06DE}, {0x06E9, 0x06E9}, {0x06F0, 0x06F9},
                                                        {0x06FD, 0x06FE}, {0x0888, 0x0888}, {0x0890, 0x0891},
                                                        {0x08E2, 0x08E2}, {0x0964, 0x0970}, {0x0E3F, 0x0E3F},
                                                        {0x0E4F, 0x0E5B}, {0x2000, 0x2BFF}, {0x2E00, 0x2FFF},
                                                        {0x3000, 0x303F}, {0x309B, 0x309C}, {0x30A0, 0x30A0},
                                                        {0x30FB, 0x30FB}, {0x3190, 0x319F}, {0x31C0, 0x31EF},
                                                        {0x3200, 0x33FF}, {0x4DC0, 0x4DFF}, {0xE000, 0xF8FF},
                                                        {0xFB29, 0xFB29}, {0xFBB2, 0xFBC2}, {0xFD3E, 0xFD4F},
                                                        {0xFDCF, 0xFDCF}, {0xFDFC, 0xFDFF}, {0xFE00, 0xFE6F},
                                                        {0xFEFF, 0xFEFF}, {0xFF00, 0xFF65}, {0xFFE0, 0xFFEE},
                                                        {0xFFFD, 0xFFFD}};

constexpr uint8_t utf8_lead(uint32_t c)
{
    return (uint8_t)(c < 0x80 ? c : c < 0x800 ? 0xC0 | c >> 6 : c < 0x10000 ? 0xE0 | c >> 12 : 0xF0 | c >> 18);
}

bool caseless_letter(uint32_t c)
{
    if (c < 0x0590 || (c > 0xFFFF && !cjk_cp(c)))
        return false;
    for (const std::pair<uint32_t, uint32_t>& r : kNoLetters)
        if (c >= r.first && c <= r.second)
            return false;
    return true;
}

enum SaverSet { kSaverHan, kSaverOther, kSaverHalf, kSaverHangul };

struct SaverFace {
    const char* file;
    fx em, rise;
    SaverSet set;
};

const SaverFace kSaverFaces[] = {
    {"default.otf", fx_mul(tok::fontHanEm, tok::saverCjkEm),
     fx_mul(tok::fontHanRise, tok::saverCjkEm) + tok::saverCjkRise, kSaverHan},
    {"default.otf", tok::saverCjkEm, tok::saverCjkRise, kSaverOther},
    {"default.otf", tok::saverCjkEm, tok::saverHalfRise, kSaverHalf},
    {"Korean.ttf", tok::saverHangulEm, tok::saverHangulRise, kSaverHangul}};

template <size_t N>
std::vector<std::pair<uint32_t, uint32_t>> cut_ranges(std::vector<std::pair<uint32_t, uint32_t>> v,
                                                      const std::pair<uint32_t, uint32_t> (&cut)[N])
{
    for (const std::pair<uint32_t, uint32_t>& c : cut) {
        std::vector<std::pair<uint32_t, uint32_t>> out;
        for (const std::pair<uint32_t, uint32_t>& r : v) {
            if (c.second < r.first || c.first > r.second) {
                out.push_back(r);
                continue;
            }
            if (r.first < c.first)
                out.push_back({r.first, c.first - 1});
            if (r.second > c.second)
                out.push_back({c.second + 1, r.second});
        }
        v = std::move(out);
    }
    return v;
}

std::vector<std::pair<uint32_t, uint32_t>> saver_ranges(SaverSet set)
{
    switch (set) {
    case kSaverHan:
        return {std::begin(kHanRanges), std::end(kHanRanges)};
    case kSaverHalf:
        return {std::begin(kHalfKanaRanges), std::end(kHalfKanaRanges)};
    case kSaverHangul:
        return {std::begin(kHangulRanges), std::end(kHangulRanges)};
    default:
        return cut_ranges(cut_ranges({std::begin(kCjkRanges), std::end(kCjkRanges)}, kHanRanges), kHalfKanaRanges);
    }
}

bool heavy(int fi) { return fi == (int)Weight::Bold || fi == (int)Weight::SemiBold; }

int zoom_px(int v64, int px, int lay, fx s)
{
    return (int)(((int64_t)v64 * px * s / lay + ((int64_t)1 << (kFxBits + 5))) >> (kFxBits + 6));
}

uint32_t next_cp(const char*& s)
{
    const unsigned char* p = (const unsigned char*)s;
    uint32_t c = *p++;
    int n = 0;
    if (c >= 0xF8) {
        c = 0xFFFD;
    } else if (c >= 0xF0) {
        c &= 0x07;
        n = 3;
    } else if (c >= 0xE0) {
        c &= 0x0F;
        n = 2;
    } else if (c >= 0xC0) {
        c &= 0x1F;
        n = 1;
    } else if (c >= 0x80) {
        c = 0xFFFD;
    }
    for (; n > 0; n--) {
        if ((*p & 0xC0) != 0x80) {
            c = 0xFFFD;
            break;
        }
        c = (c << 6) | (*p++ & 0x3F);
    }
    s = (const char*)p;
    return c;
}

int key_face(uint64_t k) { return (int)((k >> 40) & 0xFFFF); }
int key_px(uint64_t k) { return (int)((k >> 24) & 0xFFFF); }
int key_gid(uint64_t k) { return (int)(k & 0xFFFFFF); }

int direct_bucket(int angle, int phase = 0)
{
    bool fine = phase > 0 && phase < Fonts::kPhaseSteps * Fonts::kPhaseSteps;
    if (angle == 90)
        return kQuarter + (fine ? phase : 0);
    if (angle == -90)
        return kQuarterCcw + (fine ? phase : 0);
    if (angle && angle >= -kGlyphTiltMax && angle <= kGlyphTiltMax)
        return kTilt + kGlyphTiltMax + angle;
    if (fine)
        return kPhase + (angle > 0 ? 16 : angle < 0 ? 32 : 0) + phase;
    return angle > 0 ? kTurnCw : angle < 0 ? kTurnCcw : kDirect;
}

void bucket_shift(int b, int& angle, float& sx, float& sy)
{
    angle = b == kTurnCw ? 45 : b == kTurnCcw ? -45 : 0;
    sx = sy = 0;
    int q = 0;
    if (b >= kQuarter && b < kQuarter + 16) {
        angle = 90;
        q = b - kQuarter;
    } else if (b >= kQuarterCcw && b < kQuarterCcw + 16) {
        angle = -90;
        q = b - kQuarterCcw;
    } else if (b >= kTilt && b <= kTilt + 2 * kGlyphTiltMax) {
        angle = b - kTilt - kGlyphTiltMax;
        return;
    } else if (b >= kPhase && b < kPhase + 48) {
        int kind = (b - kPhase) / 16;
        angle = kind == 1 ? 45 : kind == 2 ? -45 : 0;
        q = (b - kPhase) % 16;
    } else {
        return;
    }
    sx = (float)(q / Fonts::kPhaseSteps) / Fonts::kPhaseSteps;
    sy = (float)(q % Fonts::kPhaseSteps) / Fonts::kPhaseSteps;
}

bool printable(const char* s)
{
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || (unsigned char)*s > 0x7E)
            return false;
    return true;
}

int64_t mono_ms()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

thread_local bool t_worker = false;

int64_t mono_us()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

bool squashfs(const std::string& path)
{
    struct statfs sf;
    return statfs(path.c_str(), &sf) == 0 && (unsigned long)sf.f_type == kSquashfsMagic;
}

uint32_t be32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

bool table_hash(const uint8_t* d, size_t n, uint64_t& h)
{
    size_t k = n >= 12 ? ((size_t)d[4] << 8) | d[5] : 0;
    if (k == 0 || k > kTableCap || 12 + 16 * k > n)
        return false;
    h = hash64(std::string_view((const char*)d, 12 + 16 * k));
    return true;
}

bool table_hash(int fd, uint64_t& h)
{
    uint8_t d[12 + 16 * kTableCap];
    ssize_t n;
    do
        n = pread(fd, d, sizeof d, 0);
    while (n < 0 && errno == EINTR);
    return n > 0 && table_hash(d, (size_t)n, h);
}

}

Fonts::Fonts() : pool_(kLayoutHeads, kHeadSlot, kLayoutPool), text_run_(std::make_unique<GlyphRun>())
{
    std::fill(std::begin(lay_head_), std::end(lay_head_), (int16_t)-1);
    for (size_t i = 0; i < kLayoutEntries; i++)
        lay_[i].next = i + 1 < kLayoutEntries ? (int16_t)(i + 1) : (int16_t)-1;
    lay_free_ = 0;
    pool_.set_drop(&Fonts::pool_drop, this);
    if (pool_.ok()) {
        std::shared_ptr<TextLayout> none = std::allocate_shared<TextLayout>(FitAlloc<TextLayout>(&pool_), &pool_);
        none->complete = false;
        none_ = std::move(none);
    }
    plain_.cap = board::kMem.glyphs;
    scaled_.cap = board::kMem.glyphs_scaled;
    if constexpr (board::kMem.ledger) {
        mem::set(&plain_, mem::Class::Glyphs, plain_.cap, 0);
        mem::set(&scaled_, mem::Class::Glyphs, scaled_.cap, 0);
    }
    order_.reserve(kRunReserve);
    at_.reserve(kRunReserve);
    starts_.reserve(kRunReserve);
    unit_.reserve(kRunReserve);
    bidi_out_.reserve(kRunReserve);
    bidi_lv_.reserve(kRunReserve);
    bidi_map_.reserve(kRunReserve);
    text_run_->g.reserve(kRunReserve);
}

Fonts::~Fonts()
{
    if (th_.joinable()) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            quit_ = true;
        }
        cv_.notify_all();
        th_.join();
    }
    if (copy_.src >= 0)
        close(copy_.src);
    if (efd_ >= 0)
        close(efd_);
    drop_hb();
    auto drop = [](Face& f) {
        delete f.info;
        if (f.map)
            munmap(f.map, f.len);
    };
    for (Face& f : prim_) {
        delete[] f.cbox.load(std::memory_order_acquire);
        drop(f);
    }
    for (Face& f : fall_) {
        delete[] f.cbox.load(std::memory_order_acquire);
        if (!f.limited)
            drop(f);
    }
    if constexpr (board::kMem.ledger) {
        mem::drop(&plain_);
        mem::drop(&scaled_);
    }
}

bool Fonts::load(Face& f, bool mapped)
{
    int fd = ::open(f.path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st;
    if (fstat(fd, &st) || st.st_size <= 0) {
        ::close(fd);
        return false;
    }
    const uint8_t* bytes = nullptr;
    if (mapped) {
        void* m = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m != MAP_FAILED) {
            f.map = m;
            f.len = (size_t)st.st_size;
            bytes = (const uint8_t*)m;
        }
    } else {
        f.data.resize((size_t)st.st_size);
        if (read(fd, f.data.data(), f.data.size()) == (ssize_t)f.data.size())
            bytes = f.data.data();
    }
    ::close(fd);
    if (!bytes)
        return false;
    int off = stbtt_GetFontOffsetForIndex(bytes, 0);
    if (off < 0) {
        if (f.map)
            munmap(f.map, f.len);
        f.map = nullptr;
        f.len = 0;
        return false;
    }
    f.info = new stbtt_fontinfo;
    if (!stbtt_InitFont(f.info, bytes, off)) {
        delete f.info;
        f.info = nullptr;
        return false;
    }
    const uint8_t* head = f.info->data + f.info->head;
    f.upem_raw = (head[18] << 8) | head[19];
    if (f.upem_raw <= 0) {
        delete f.info;
        f.info = nullptr;
        return false;
    }
    int x0, y0, x1, y1;
    stbtt_GetFontBoundingBox(f.info, &x0, &y0, &x1, &y1);
    f.top = std::max(y1, 0);
    f.bottom = std::max(-y0, 0);
    return true;
}

void Fonts::edge_keep(Face& f, bool prim)
{
    std::vector<bool> keep((size_t)f.info->numGlyphs, prim);
    if (!prim)
        for (const std::pair<uint32_t, uint32_t>& r : kCasedRanges)
            for (uint32_t c = r.first; c <= r.second; c++)
                if (int g = stbtt_FindGlyphIndex(f.info, (int)apply_case(c, Case::Upper));
                    g > 0 && g < f.info->numGlyphs)
                    keep[(size_t)g] = true;
    for (size_t i = 0; prim && i < std::size(kMarks); i++)
        f.mark[i] = stbtt_FindGlyphIndex(f.info, kMarks[i]);
    f.edge_lo = -(float)f.bottom;
    f.edge_h = (float)(f.top + f.bottom) / kEdgeBands;
    if (f.edge_h <= 0)
        return;
    for (int g = 0; g < f.info->numGlyphs && g <= 0xFFFF; g++)
        if (keep[(size_t)g])
            f.edges.push_back({(uint16_t)g, 0, 0, kEdgeUnset});
    f.edges.shrink_to_fit();
}

void Fonts::edge_fill(Face& f, Edge& e)
{
    int64_t t0 = mono_us();
    float lo[kEdgeBands], hi[kEdgeBands];
    auto seg = [&](float x0, float y0, float x1, float y1) {
        float ylo = std::min(y0, y1), yhi = std::max(y0, y1);
        int b0 = std::max(0, (int)std::floor((ylo - f.edge_lo) / f.edge_h));
        int b1 = std::min(kEdgeBands - 1, (int)std::floor((yhi - f.edge_lo) / f.edge_h));
        for (int b = b0; b <= b1; b++) {
            float c0 = f.edge_lo + b * f.edge_h, ya = std::max(ylo, c0), yb = std::min(yhi, c0 + f.edge_h);
            if (ya > yb)
                continue;
            float xa = x0, xb = x1;
            if (y0 != y1) {
                xa = x0 + (ya - y0) * (x1 - x0) / (y1 - y0);
                xb = x0 + (yb - y0) * (x1 - x0) / (y1 - y0);
            }
            lo[b] = std::min({lo[b], xa, xb});
            hi[b] = std::max({hi[b], xa, xb});
        }
    };
    std::fill(lo, lo + kEdgeBands, FLT_MAX);
    std::fill(hi, hi + kEdgeBands, -FLT_MAX);
    outline_segs(f.info, e.gid, seg);
    int b0 = 0, b1 = kEdgeBands - 1;
    while (b0 <= b1 && lo[b0] > hi[b0])
        b0++;
    while (b1 >= b0 && lo[b1] > hi[b1])
        b1--;
    e.at = (uint32_t)f.edge.size();
    if (b0 <= b1) {
        e.first = (uint8_t)b0;
        e.n = (uint8_t)(b1 - b0 + 1);
        for (int b = b0; b <= b1; b++) {
            bool ink = lo[b] <= hi[b];
            f.edge.push_back(ink ? (int16_t)std::floor(lo[b]) : INT16_MAX);
            f.edge.push_back(ink ? (int16_t)std::ceil(hi[b]) : INT16_MIN);
        }
    }
    edge_n_++;
    edge_us_ += (uint32_t)(mono_us() - t0);
}

const Fonts::Edge* Fonts::edge_of(Face& f, int gid)
{
    auto it = std::lower_bound(f.edges.begin(), f.edges.end(), gid, [](const Edge& e, int g) { return e.gid < g; });
    if (it == f.edges.end() || it->gid != gid)
        return nullptr;
    if (it->at == kEdgeUnset)
        edge_fill(f, *it);
    return it->n ? &*it : nullptr;
}

int Fonts::edge_row(const Face& f, const Edge& e, float sc, int j, float fy, float* l, float* r, float* w)
{
    float ylo = -((float)(j + 1) - fy) / sc, yhi = -((float)j - fy) / sc;
    int b0 = std::max((int)e.first, (int)std::floor((ylo - f.edge_lo) / f.edge_h));
    int b1 = std::min(e.first + e.n - 1, (int)std::floor((yhi - f.edge_lo) / f.edge_h));
    int n = 0;
    for (int b = b0; b <= b1; b++) {
        const int16_t* v = &f.edge[e.at + 2 * (size_t)(b - e.first)];
        float y0 = f.edge_lo + b * f.edge_h, part = (std::min(y0 + f.edge_h, yhi) - std::max(y0, ylo)) * sc;
        if (v[0] > v[1] || part <= 1e-6f)
            continue;
        l[n] = v[0] * sc;
        r[n] = v[1] * sc;
        w[n++] = std::min(part, 1.0f);
    }
    return n;
}

bool Fonts::mark_of(const Face& f, int gid) { return gid > 0 && std::count(f.mark, std::end(f.mark), gid) > 0; }

float Fonts::mark_dx(const Face& f, float sc, int gid)
{
    int x0, y0, x1, y1;
    if (!mark_of(f, gid) || !stbtt_GetGlyphBox(f.info, gid, &x0, &y0, &x1, &y1))
        return 0;
    float l = (float)x0 * sc;
    return std::ceil(l) + 1 > (float)x1 * sc ? std::floor(l + 0.5f) - l : 0;
}

bool Fonts::caps_apart(const Face& f, const Edge& a, const Edge& b, float sc, int step, float fx, float fy)
{
    const uint8_t* cv = cover_curve();
    int t = (tok::capsInkGap >> kFxBits) - kCapsMargin;
    float al[kEdgeBands], ar[kEdgeBands], aw[kEdgeBands], bl[kEdgeBands], br[kEdgeBands], bw[kEdgeBands];
    auto cov = [&](const float* l, const float* r, const float* w, int n, float dx, int x) {
        double c = 0;
        for (int i = 0; i < n; i++)
            c += w[i] * std::max(0.0, std::min(x + 1.0, (double)r[i] + dx) - std::max((double)x, (double)l[i] + dx));
        return (int)cv[std::clamp((int)std::floor(std::min(c, 1.0) * 255 + 0.5), 0, 255)];
    };
    auto top = [&](const Edge& e) { return (int)std::floor(-(f.edge_lo + (e.first + e.n) * f.edge_h) * sc + fy); };
    auto bottom = [&](const Edge& e) { return (int)std::ceil(-(f.edge_lo + e.first * f.edge_h) * sc + fy) - 1; };
    float ax = fx + mark_dx(f, sc, a.gid), bx = (float)step + fx + mark_dx(f, sc, b.gid);
    for (int j = std::max(top(a), top(b)), last = std::min(bottom(a), bottom(b)); j <= last; j++) {
        int na = edge_row(f, a, sc, j, fy, al, ar, aw), nb = edge_row(f, b, sc, j, fy, bl, br, bw);
        if (!na || !nb)
            continue;
        float la = *std::min_element(al, al + na) + ax, ra = *std::max_element(ar, ar + na) + ax;
        float lb = *std::min_element(bl, bl + nb) + bx, rb = *std::max_element(br, br + nb) + bx;
        int xa = INT_MIN, xb = INT_MAX;
        for (int x = (int)std::ceil(ra) - 1; x >= (int)std::floor(la) && xa == INT_MIN; x--)
            if (cov(al, ar, aw, na, ax, x) > t)
                xa = x;
        if (xa == INT_MIN)
            continue;
        for (int x = (int)std::floor(lb); x < (int)std::ceil(rb) && xb == INT_MAX; x++)
            if (cov(bl, br, bw, nb, bx, x) > t)
                xb = x;
        if (xb == INT_MAX)
            continue;
        bool gap = false;
        for (int x = xa + 1; x < xb && !gap; x++)
            gap = union8((uint8_t)cov(al, ar, aw, na, ax, x), (uint8_t)cov(bl, br, bw, nb, bx, x)) <= t;
        if (!gap)
            return false;
    }
    return true;
}

bool Fonts::caps_holds(const Face& f, const Edge& a, const Edge& b, float sc, int mode, int step)
{
    for (int q = 0; q < (mode ? kPhaseSteps : 1); q++)
        if (!caps_apart(f, a, b, sc, step, (float)q / kPhaseSteps))
            return false;
    return true;
}

float Fonts::caps_gap(const Face& f, const Edge& a, const Edge& b, float sc, float step)
{
    float al[kEdgeBands], ar[kEdgeBands], aw[kEdgeBands], bl[kEdgeBands], br[kEdgeBands], bw[kEdgeBands];
    float gap = FLT_MAX;
    step += mark_dx(f, sc, b.gid) - mark_dx(f, sc, a.gid);
    auto top = [&](const Edge& e) { return (int)std::floor(-(f.edge_lo + (e.first + e.n) * f.edge_h) * sc); };
    auto bottom = [&](const Edge& e) { return (int)std::ceil(-(f.edge_lo + e.first * f.edge_h) * sc) - 1; };
    for (int j = std::max(top(a), top(b)), last = std::min(bottom(a), bottom(b)); j <= last; j++) {
        int na = edge_row(f, a, sc, j, 0, al, ar, aw), nb = edge_row(f, b, sc, j, 0, bl, br, bw);
        if (na && nb)
            gap = std::min(gap, step + *std::min_element(bl, bl + nb) - *std::max_element(ar, ar + na));
    }
    return gap;
}

bool Fonts::caps_key(int fi, int lay, int track, int kern64, int mode, int bucket, int from, int ga, int gb,
                     CapsKey& k)
{
    auto in = [](int v, int lo, int hi) { return v >= lo && v <= hi; };
    if (!in(fi, 0, 0xFFFF) || !in(lay, 0, 0xFFFF) || !in(track, INT16_MIN, INT16_MAX) ||
        !in(kern64, INT16_MIN, INT16_MAX) || !in(mode, 0, 15) || !in(bucket, 0, 255) || !in(from, -2048, 2047) ||
        !in(ga, 0, 0xFFFF) || !in(gb, 0, 0xFFFF))
        return false;
    k.a = (uint64_t)ga << 48 | (uint64_t)gb << 32 | (uint64_t)fi << 16 | (uint64_t)lay;
    k.b = (uint64_t)(uint16_t)track << 48 | (uint64_t)(uint16_t)kern64 << 32 | (uint64_t)mode << 28 |
          (uint64_t)bucket << 20 | (uint64_t)(from + 2048);
    return true;
}

bool (*Fonts::turned_)(const Face&, const Edge&, const Edge&, float, int, int) = nullptr;

Fonts::Caps Fonts::caps_of(const TextStyle& st, const Zoom* z, int bucket) const
{
    Caps c;
    int px = std::max(1, st.px);
    bool own = st.tcase == Case::Upper && st.lay_px > 0;
    c.lay = own ? st.lay_px : px;
    c.track = own ? st.lay_track64 : st.track64;
    c.mode = !st.phased ? 0 : st.turn == 45 ? 2 : st.turn == -45 ? 3 : 1;
    c.z = z;
    c.zf = bucket ? factor(px, bucket) : 1.0f;
    return c;
}

int Fonts::caps_kern(const Caps& c, int fi, int gid)
{
    return c.face >= 0 && owner_of(fi) == owner_of(c.face) ? stbtt_GetGlyphKernAdvance(face(fi).info, c.gid, gid) : 0;
}

int Fonts::caps_step(const Caps& c, int fi, int gid, int kern64, bool track, bool& open)
{
    int t = track ? c.track : 0, s = (c.adv + kern64 + t) >> 6;
    open = false;
    if (fi != c.face)
        return s;
    Face& f = face(fi);
    const Edge* a = edge_of(f, c.gid);
    const Edge* b = a ? edge_of(f, gid) : nullptr;
    if (!b)
        return s;
    CapsKey key;
    bool keyed = caps_key(fi, c.lay, t, kern64, c.mode, 0, 0, c.gid, gid, key);
    if (const int16_t* v = keyed ? caps_find(key) : nullptr) {
        open = *v & 1;
        s = *v >> 1;
    } else {
        int64_t t0 = mono_us();
        float sc = em_scale(f, c.lay);
        open = !heavy(fi) || caps_gap(f, *a, *b, sc, (float)(c.adv + kern64 + t) / 64) > 0;
        int most = s + c.lay;
        while (open && s < most &&
               !(c.mode >= 2 ? turned_(f, *a, *b, sc, c.mode, s) : caps_holds(f, *a, *b, sc, c.mode, s)))
            s++;
        if (keyed)
            caps_keep(key, (int16_t)(s * 2 + open), t0, c.mode >= 2);
    }
    return s;
}

Fonts::CapsSlot* Fonts::caps_set(const CapsKey& key)
{
    if (!caps_steps_)
        caps_steps_.reset(new CapsSlot[kCapsSteps]);
    uint64_t h = (key.a ^ (key.b * 0x9E3779B97F4A7C15ull)) * 0xBF58476D1CE4E5B9ull;
    return &caps_steps_[(size_t)(h >> (64 - kCapsSetBits)) * kCapsWays];
}

const int16_t* Fonts::caps_find(const CapsKey& key)
{
    CapsSlot* set = caps_set(key);
    for (int i = 0; i < kCapsWays && set[i].on; i++)
        if (set[i].key == key)
            return &set[i].v;
    return nullptr;
}

void Fonts::caps_keep(const CapsKey& key, int16_t v, int64_t t0, bool turned)
{
    CapsSlot* set = caps_set(key);
    int w = 0;
    while (w < kCapsWays && set[w].on)
        w++;
    set[w < kCapsWays ? w : caps_n_ % kCapsWays] = {key, v, true};
    uint32_t us = (uint32_t)(mono_us() - t0);
    caps_us_ += us;
    caps_turn_us_ += turned ? us : 0;
    caps_n_++;
    if (caps_n_ >= 64 && (caps_n_ & (caps_n_ - 1)) == 0)
        log_info("text: caps steps %u, %u us, %u us turned, edges %u glyphs, %u us\n", caps_n_, caps_us_,
                 caps_turn_us_, edge_n_, edge_us_);
}

int Fonts::caps_x64(const TextStyle& st, const Caps& c, int past)
{
    int at = c.at * 64;
    if (st.px != c.lay && std::abs(at - c.pen) <= 32)
        at = c.pen;
    return (int)((int64_t)(at + past * 64) * st.px / c.lay);
}

int Fonts::caps_at(const TextStyle& st, Caps& c, int fi, int gid, int adv, int kern, bool track)
{
    if (adv == 0) {
        if (c.face < 0)
            return 0;
        return c.z ? (c.zat + zoom_px(c.adv, st.px, c.lay, c.z->s)) * 64
                   : caps_x64(st, c, (c.adv + 32) >> 6);
    }
    Face& f = face(fi);
    int u = upem_at(f, st.px);
    int a64 = u != f.upem_raw || f.ranged ? rpx64(adv, c.lay, u) : scale64(adv, c.lay, u);
    if (c.face >= 0) {
        bool open = false;
        int k64 = scale64(kern, c.lay, u), d64 = c.adv + k64 + (track ? c.track : 0);
        int s = caps_step(c, fi, gid, k64, track, open);
        c.pen += d64;
        s = std::max({s, ((c.pen + 32) >> 6) - c.at, open ? s : (d64 + 32) >> 6});
        c.at += s;
        if (c.z) {
            int zs = zoom_px(s * 64, st.px, c.lay, c.z->s);
            if (open)
                zs = caps_zoom(st, c, fi, gid, zs);
            c.zat += zs;
        }
    }
    c.face = fi;
    c.gid = gid;
    c.adv = a64;
    c.end = (a64 + c.track + 32) >> 6;
    if (c.z)
        c.zend = c.zat + zoom_px(a64 + c.track, st.px, c.lay, c.z->s);
    return c.z ? c.zat * 64 : caps_x64(st, c, 0);
}

int Fonts::caps_zoom(const TextStyle& st, const Caps& c, int fi, int gid, int zs)
{
    Face& f = face(fi);
    const Edge* a = edge_of(f, c.gid);
    const Edge* b = edge_of(f, gid);
    int bucket = press_bucket(st.px, c.z->s);
    CapsKey key;
    bool keyed = caps_key(fi, st.px, 0, 0, kCapsZoom, bucket, zs, c.gid, gid, key);
    if (const int16_t* v = keyed ? caps_find(key) : nullptr)
        return *v;
    int64_t t0 = mono_us();
    float sc = em_scale(f, st.px) * c.zf;
    int s = zs, most = zs + st.px;
    while (s < most && !caps_apart(f, *a, *b, sc, s))
        s++;
    if (keyed)
        caps_keep(key, (int16_t)s, t0, false);
    return s;
}

int Fonts::caps_end(const TextStyle& st, const Caps& c) const
{
    if (c.face < 0)
        return 0;
    return c.z ? c.zend * 64 : caps_x64(st, c, c.end);
}

int Fonts::mark_at(const TextStyle& st, Caps& c, int fi, int gid, int adv, int pen)
{
    if (adv == 0)
        return pen;
    if (fi >= kPrimFaces) {
        c.face = -1;
        return pen;
    }
    Face& f = face(fi);
    int u = upem_at(f, st.px);
    if (c.face == fi && (mark_of(f, c.gid) || mark_of(f, gid))) {
        const Edge* a = edge_of(f, c.gid);
        const Edge* b = edge_of(f, gid);
        if (a && b && a->n && b->n) {
            bool open = false;
            int k64 = scale64(caps_kern(c, fi, gid), st.px, u);
            int s = std::max(caps_step(c, fi, gid, k64, true, open), (c.adv + k64 + c.track + 32) >> 6);
            pen = (((c.at + c.org + 32) >> 6) + s) * 64 - c.org;
        }
    }
    c.face = fi;
    c.gid = gid;
    c.adv = scale64(adv, st.px, u);
    c.at = pen;
    return pen;
}

int Fonts::caps_over(const TextStyle& st, const Caps& c, int step64) const
{
    return caps_end(st, c) - (c.z ? zoom_px(step64, st.px, st.px, c.z->s) * 64 : step64);
}

bool Fonts::load_face(Face& f, bool worker)
{
    if (f.limited) {
        Face& o = fall_[(size_t)f.owner];
        if (!load_face(o, worker) && !worker && o.state.load(std::memory_order_acquire) == 2)
            wait_face(o);
        return f.state.load(std::memory_order_acquire) == 1;
    }
    {
        std::lock_guard<std::mutex> lk(face_mu_);
        if (f.state.load(std::memory_order_relaxed) != 0)
            return false;
        f.state.store(2, std::memory_order_relaxed);
    }
    if (worker && gate_)
        gate_(0);
    bool ok = false;
    if (!f.image.empty()) {
        {
            std::lock_guard<std::mutex> lk(copy_mu_);
            ok = load(f, true);
            copy_.mapped = ok;
        }
        if (!ok) {
            if (f.map)
                munmap(f.map, f.len);
            f.map = nullptr;
            f.len = 0;
            fprintf(stderr, "funeos: font copy %s unavailable, %s used\n", f.path.c_str(), f.image.c_str());
            f.path = f.image;
        }
        f.copy = ok;
    }
    if (!ok)
        ok = load(f, true);
    if (ok) {
        f.draw = lock_ranges((const uint8_t*)f.map, f.len, f.ranged);
        lock_face(f);
    } else if (f.serif)
        fprintf(stderr, "funeos: font %s unavailable, static mv text in it is not drawn\n", f.path.c_str());
    else
        fprintf(stderr, "funeos: fallback font %s unavailable\n", f.path.c_str());
    if (ok && f.ranged) {
        f.box.assign((size_t)f.info->numGlyphs * 4, 0);
        f.comp.assign((size_t)f.info->numGlyphs, 0);
        for (int g = 0; g < f.info->numGlyphs; g++) {
            int x0, y0, x1, y1;
            if (!stbtt_GetGlyphBox(f.info, g, &x0, &y0, &x1, &y1))
                continue;
            f.comp[(size_t)g] = glyph_contours(f.info, g) < 0;
            int16_t* b = &f.box[(size_t)g * 4];
            b[0] = (int16_t)x0;
            b[1] = (int16_t)y0;
            b[2] = (int16_t)x1;
            b[3] = (int16_t)y1;
        }
        log_info("fonts: %s loaded\n", base_of(f.path).c_str());
    }
    if (ok && base_of(f.path) == kLetterFace)
        edge_keep(f, false);
    {
        std::lock_guard<std::mutex> lk(face_mu_);
        for (Face& v : fall_) {
            if (!v.limited || &fall_[(size_t)v.owner] != &f)
                continue;
            if (ok) {
                v.info = f.info;
                v.upem_raw = f.upem_raw;
                v.upem_han = han_upem(f.upem_raw, v.han_em);
                v.rise = han_rise(f.upem_raw, v.han_rise);
                v.top = f.top;
                v.bottom = f.bottom;
            }
            v.state.store(ok ? 1 : -1, std::memory_order_release);
            face_gen_.fetch_add(1, std::memory_order_release);
        }
        f.state.store(ok ? 1 : -1, std::memory_order_release);
        face_gen_.fetch_add(1, std::memory_order_release);
    }
    face_cv_.notify_all();
    return ok;
}

bool Fonts::edge_idle()
{
    int64_t t0 = mono_us();
    int n = 0;
    bool more = false;
    auto spent = [&] { return ++n >= kEdgeIdleGlyphs || mono_us() - t0 >= kEdgeIdleUs; };
    for (; edge_idle_ < kPrimFaces * kEdgeIdleCps && !more; edge_idle_++) {
        Face& f = prim_[edge_idle_ / kEdgeIdleCps];
        int k = edge_idle_ % kEdgeIdleCps;
        if (f.state.load(std::memory_order_acquire) != 1 || f.edges.empty())
            continue;
        int gid = stbtt_FindGlyphIndex(f.info, k < 26 ? 'A' + k : '0' + k - 26);
        uint32_t was = edge_n_;
        if (gid > 0)
            edge_of(f, gid);
        if (edge_n_ != was)
            more = spent();
    }
    for (size_t i = 0; i < fall_.size() && !more; i++) {
        Face& f = fall_[i];
        if (f.limited || f.state.load(std::memory_order_acquire) != 1)
            continue;
        for (size_t j = 0; j < f.edges.size() && !more; j++)
            if (f.edges[j].at == kEdgeUnset) {
                edge_fill(f, f.edges[j]);
                more = spent();
            }
    }
    edge_idle_n_ += (uint32_t)n;
    edge_idle_us_ += (uint32_t)(mono_us() - t0);
    if (!more)
        log_info("text: edges idle done, %u glyphs, %u us; edges %u glyphs, %u us\n", edge_idle_n_, edge_idle_us_,
                 edge_n_, edge_us_);
    return more;
}

void Fonts::wait_face(Face& f)
{
    waits_++;
    boost();
    std::unique_lock<std::mutex> lk(face_mu_);
    face_cv_.wait(lk, [&] { return f.state.load(std::memory_order_acquire) != 2; });
}

std::vector<std::pair<size_t, size_t>> Fonts::lock_ranges(const uint8_t* d, size_t len, bool shaped)
{
    std::vector<std::pair<size_t, size_t>> out;
    if (len < 12)
        return out;
    size_t base = be32(d) == 0x74746366 && len >= 16 ? be32(d + 12) : 0;
    if (base + 12 > len)
        return out;
    size_t n = ((size_t)d[base + 4] << 8) | d[base + 5];
    for (size_t i = 0; i < n && base + 12 + 16 * (i + 1) <= len; i++) {
        const uint8_t* r = d + base + 12 + 16 * i;
        uint32_t tag = be32(r);
        size_t off = be32(r + 8), size = be32(r + 12);
        bool per_draw = tag == 0x636D6170 || tag == 0x68686561 || tag == 0x686D7478 || tag == 0x6B65726E ||
                        tag == 0x47504F53 || (shaped && (tag == 0x47535542 || tag == 0x47444546));
        if (per_draw && size > 0 && off <= len && size <= len - off)
            out.push_back({off, size});
    }
    return out;
}

void Fonts::lock_face(Face& f)
{
    bool locks = f.copy ? board::kFontCopyLock : rootfs_ ? rootfs_(f.path) : squashfs(f.path);
    if (!f.map || !locks)
        return;
    static std::atomic<bool> told{false};
    for (const std::pair<size_t, size_t>& r : f.draw) {
        lock_tries_++;
        uint8_t* at = (uint8_t*)f.map + r.first;
        if (mlock(at, r.second) == 0)
            continue;
        int e = errno;
        munlock(at, r.second);
        if (!told.exchange(true))
            fprintf(stderr, "funeos: font lock of %s failed: %s\n", f.path.c_str(), strerror(e));
    }
}

bool Fonts::open(const std::string& dir, const std::vector<std::string>& fallback)
{
    if (!pool_.ok())
        return false;
    bool ok = open_faces(dir, fallback);
    add_saver_views();
    return ok;
}

void Fonts::add_saver_views()
{
    saver_at_ = fall_.size();
    for (size_t i = 0; i < saver_at_; i++) {
        if (fall_[i].limited || fall_[i].ranged)
            continue;
        for (const auto& h : kSaverFaces) {
            if (base_of(fall_[i].path) != h.file)
                continue;
            fall_.emplace_back();
            Face& v = fall_.back();
            v.path = fall_[i].path;
            v.ranges = saver_ranges(h.set);
            v.limited = true;
            v.saver = true;
            v.owner = (int)i;
            v.han_em = h.em;
            v.han_rise = h.rise;
        }
    }
}

bool Fonts::open_faces(const std::string& dir, const std::vector<std::string>& fallback)
{
    bool ok = true;
    for (int i = 0; i < kPrimFaces; i++) {
        prim_[i].path = dir + "/" + kFaceFiles[i];
        bool got = load(prim_[i], false);
        if (got)
            edge_keep(prim_[i], true);
        prim_[i].state.store(got ? 1 : -1, std::memory_order_release);
        face_gen_.fetch_add(1, std::memory_order_release);
        if (got)
            continue;
        if (i == (int)Weight::SemiLight) {
            prim_at_[i] = (int)Weight::Light;
            fprintf(stderr, "funeos: font %s missing, %s used\n", prim_[i].path.c_str(), kFaceFiles[prim_at_[i]]);
        } else {
            fprintf(stderr, "funeos: font %s missing\n", prim_[i].path.c_str());
            ok = false;
        }
    }
    if (!fallback.empty()) {
        fall_.emplace_back();
        fall_.back().path = dir + "/" + kLetterFace;
    }
    for (const std::string& p : fallback) {
        for (const auto& h : kHanFaces) {
            if (base_of(p) != h.file)
                continue;
            fall_.emplace_back();
            Face& v = fall_.back();
            v.path = p;
            v.ranges.assign(std::begin(kHanRanges), std::end(kHanRanges));
            v.limited = true;
            v.owner = (int)fall_.size();
            v.han_em = h.em;
            v.han_rise = h.rise;
        }
        fall_.emplace_back();
        fall_.back().path = p;
    }
    return ok;
}

bool Fonts::open(const std::string& dir, const std::vector<std::string>& fallback, const std::vector<RangedFace>& ranged)
{
    if (!pool_.ok())
        return false;
    bool ok = open_faces(dir, fallback);
    ranged_at_ = fall_.size();
    for (const RangedFace& r : ranged) {
        if (access(r.path.c_str(), F_OK) != 0)
            continue;
        Face probe;
        probe.path = r.path;
        bool good = load(probe, true);
        if (good) {
            stbtt_GetFontVMetrics(probe.info, &probe.line[0], &probe.line[1], &probe.line[2]);
            probe.line[2] = probe.upem_raw;
        }
        delete probe.info;
        if (probe.map)
            munmap(probe.map, probe.len);
        if (!good) {
            fprintf(stderr, "funeos: fallback font %s unavailable\n", r.path.c_str());
            continue;
        }
        fall_.emplace_back();
        Face& f = fall_.back();
        f.path = r.path;
        f.ranges = r.ranges;
        f.script = r.script;
        f.ranged = true;
        f.joined = r.joined;
        f.weights = r.weights;
        std::copy(std::begin(probe.line), std::end(probe.line), f.line);
    }
    ranged_n_ = fall_.size() - ranged_at_;
    add_saver_views();
    return ok;
}

bool Fonts::open_serif(const std::string& dir)
{
    std::string path = dir + "/" + kSerifFace;
    if (access(path.c_str(), R_OK) != 0) {
        fprintf(stderr, "funeos: font %s missing, static mv text in it is not drawn\n", path.c_str());
        return false;
    }
    serif_at_ = (int)fall_.size();
    fall_.emplace_back();
    fall_.back().path = path;
    fall_.back().serif = true;
    return true;
}

bool Fonts::style_present(const std::string& dir)
{
    struct stat st;
    for (const char* f : kStyleFiles)
        if (stat((dir + "/" + f).c_str(), &st) != 0 || !S_ISREG(st.st_mode))
            return false;
    return true;
}

bool Fonts::open_style(const std::string& dir)
{
    if (!style_present(dir))
        return false;
    style_at_ = (int)fall_.size();
    for (const char* f : kStyleFiles) {
        fall_.emplace_back();
        fall_.back().path = dir + "/" + f;
        fall_.back().style = true;
    }
    return true;
}

void Fonts::use_copy(const std::string& image, const std::string& dir, mode_t mode)
{
    std::lock_guard<std::mutex> lk(copy_mu_);
    Copy& c = copy_;
    c.image = image;
    c.dir = dir;
    c.mode = mode;
    c.file = dir + "/" + base_of(image);
    c.stamp = c.file + ".src";
    c.tmp = c.file + ".tmp";
    int64_t t0 = mono_us();
    struct stat st;
    c.size = 0;
    c.hash = 0;
    c.mtime = 0;
    int fd = ::open(image.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        if (fstat(fd, &st) == 0 && st.st_size > 0 && table_hash(fd, c.hash)) {
            c.size = (uint64_t)st.st_size;
            c.mtime = (int64_t)st.st_mtime;
        }
        posix_fadvise(fd, 0, (off_t)kCopyBlock, POSIX_FADV_DONTNEED);
        ::close(fd);
    }
    char hex[17];
    snprintf(hex, sizeof hex, "%016llx", (unsigned long long)c.hash);
    c.source = "img " + image + " " + std::to_string(c.mtime) + " " + std::to_string(c.size) + " " + hex + "\n";
    std::vector<uint8_t> have;
    uint64_t h = 0;
    int cf = -1;
    bool valid = c.size > 0 && read_file(c.stamp, have, PATH_MAX + 64) &&
                 std::string(have.begin(), have.end()) == c.source && stat(c.file.c_str(), &st) == 0 &&
                 (uint64_t)st.st_size == c.size && (cf = ::open(c.file.c_str(), O_RDONLY | O_CLOEXEC)) >= 0 &&
                 table_hash(cf, h) && h == c.hash;
    if (cf >= 0)
        ::close(cf);
    log_info("funeos: font copy check %.1f ms\n", (double)(mono_us() - t0) / 1000.0);
    bool gone = unlink(c.tmp.c_str()) == 0;
    gone = unlink((c.stamp + ".tmp").c_str()) == 0 || gone;
    if (!valid) {
        bool had = unlink(c.file.c_str()) == 0;
        gone = unlink(c.stamp.c_str()) == 0 || had || gone;
    }
    if (gone)
        fsync_dir(dir);
    Face* f = nullptr;
    for (Face& x : fall_)
        if (!x.limited && x.path == image)
            f = &x;
    if (!f || !th_.joinable() || c.size == 0)
        return;
    if (valid) {
        f->image = image;
        f->path = c.file;
        return;
    }
    std::lock_guard<std::mutex> wl(mu_);
    c.want = true;
    c.pass = true;
    cv_.notify_one();
}

uint64_t Fonts::drop_copy()
{
    std::lock_guard<std::mutex> lk(copy_mu_);
    Copy& c = copy_;
    c.stop = true;
    if (c.file.empty())
        return 0;
    uint64_t freed = 0;
    bool any = false;
    for (const std::string& p : {c.file, c.stamp, c.tmp, c.stamp + ".tmp"}) {
        struct stat st;
        if (stat(p.c_str(), &st) != 0 || unlink(p.c_str()) != 0)
            continue;
        any = true;
        if (p != c.file || !c.mapped)
            freed += (uint64_t)st.st_size;
    }
    if (any) {
        fsync_dir(c.dir);
        fprintf(stderr, "funeos: font copy removed for space, %llu kB freed%s\n", (unsigned long long)(freed >> 10),
                c.mapped ? ", the mapped copy frees its space at the next start" : "");
    }
    return freed;
}

uint64_t Fonts::drop_old_copy(const std::string& image, const std::string& dir)
{
    std::string file = dir + "/" + base_of(image);
    uint64_t freed = 0;
    bool any = false;
    for (const std::string& p : {file, file + ".src", file + ".tmp", file + ".src.tmp"}) {
        struct stat st;
        if (stat(p.c_str(), &st) != 0 || unlink(p.c_str()) != 0)
            continue;
        any = true;
        freed += (uint64_t)st.st_size;
    }
    if (any) {
        fsync_dir(dir);
        fprintf(stderr, "funeos: font copy of an earlier build removed, %llu kB freed\n",
                (unsigned long long)(freed >> 10));
    }
    return freed;
}

void Fonts::set_copy_need(std::function<uint64_t(const std::string& card)> f)
{
    std::lock_guard<std::mutex> lk(copy_mu_);
    copy_need_ = std::move(f);
}

void Fonts::set_copy_card(const std::string& dir)
{
    std::lock_guard<std::mutex> lk(mu_);
    copy_.card = dir;
    if (!copy_.known) {
        copy_.known = true;
        cv_.notify_one();
    }
}

void Fonts::set_copy_hold(bool hold)
{
    if (!th_.joinable())
        return;
    std::lock_guard<std::mutex> lk(mu_);
    if (hold == copy_.hold)
        return;
    copy_.hold = hold;
    if (!hold)
        cv_.notify_one();
}

bool Fonts::copying() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return copy_.want;
}

bool Fonts::start_worker()
{
    if (th_.joinable())
        return true;
    auto scratch = std::make_unique<RasterScratch>();
    if (!scratch->ok())
        return false;
    efd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd_ < 0) {
        fprintf(stderr, "funeos: font worker not started: eventfd failed: %s\n", strerror(errno));
        return false;
    }
    th_ = std::thread([this, scratch = std::move(scratch)] {
        t_worker = true;
        scratch->bind();
        run();
    });
    pthread_setname_np(th_.native_handle(), "fd-font");
    return true;
}

bool Fonts::cpu_clock(clockid_t& id) { return th_.joinable() && pthread_getcpuclockid(th_.native_handle(), &id) == 0; }

Fonts::Face& Fonts::face(int i) { return i < kPrimFaces ? prim_[i] : fall_[(size_t)(i - kPrimFaces)]; }

bool Fonts::bounds(Face& f, int gid, int& x0, int& y0, int& x1, int& y1)
{
    if (!stbtt_GetGlyphBox(f.info, gid, &x0, &y0, &x1, &y1))
        return false;
    if (glyph_contours(f.info, gid) < 0)
        composite_box(f, gid, x0, y0, x1, y1);
    return true;
}

void Fonts::composite_box(Face& f, int gid, int& x0, int& y0, int& x1, int& y1)
{
    if (gid < 0 || gid >= f.info->numGlyphs)
        return;
    int p[4] = {x0, y0, x1, y1};
    if (glyph_parts_box(f.info, gid, p[0], p[1], p[2], p[3]) && p[0] == x0 && p[1] == y0 && p[2] == x1 && p[3] == y1)
        return;
    Face& o = f.limited ? fall_[(size_t)f.owner] : f;
    CBox* t = o.cbox.load(std::memory_order_acquire);
    if (!t) {
        CBox* made = new CBox[(size_t)f.info->numGlyphs]();
        if (o.cbox.compare_exchange_strong(t, made, std::memory_order_acq_rel, std::memory_order_acquire))
            t = made;
        else
            delete[] made;
    }
    CBox& e = t[gid];
    if (!e.ready.load(std::memory_order_acquire)) {
        if (glyph_outline_box(f.info, gid, x0, y0, x1, y1) <= 0)
            return;
        e.lo.store((uint32_t)(uint16_t)x0 | (uint32_t)(uint16_t)y0 << 16, std::memory_order_relaxed);
        e.hi.store((uint32_t)(uint16_t)x1 | (uint32_t)(uint16_t)y1 << 16, std::memory_order_relaxed);
        e.ready.store(1, std::memory_order_release);
        return;
    }
    uint32_t lo = e.lo.load(std::memory_order_relaxed), hi = e.hi.load(std::memory_order_relaxed);
    x0 = (int16_t)(lo & 0xFFFF);
    y0 = (int16_t)(lo >> 16);
    x1 = (int16_t)(hi & 0xFFFF);
    y1 = (int16_t)(hi >> 16);
}

bool Fonts::bitmap_box(Face& f, int gid, float sx, float sy, float dx, float dy, int& ix0, int& iy0, int& ix1,
                       int& iy1)
{
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0, h[4] = {0, 0, 0, 0};
    bool composite = stbtt_GetGlyphBox(f.info, gid, &h[0], &h[1], &h[2], &h[3]) && glyph_contours(f.info, gid) < 0;
    if (composite) {
        x0 = h[0];
        y0 = h[1];
        x1 = h[2];
        y1 = h[3];
        composite_box(f, gid, x0, y0, x1, y1);
    }
    if (!composite || (x0 == h[0] && y0 == h[1] && x1 == h[2] && y1 == h[3])) {
        stbtt_GetGlyphBitmapBoxSubpixel(f.info, gid, sx, sy, dx, dy, &ix0, &iy0, &ix1, &iy1);
        return false;
    }
    ix0 = (int)std::floor(x0 * sx + dx);
    iy0 = (int)std::floor(-y1 * sy + dy);
    ix1 = (int)std::ceil(x1 * sx + dx);
    iy1 = (int)std::ceil(-y0 * sy + dy);
    return true;
}

bool Fonts::table_box(Face& f, int gid, int* b)
{
    if ((size_t)gid * 4 + 3 >= f.box.size())
        return false;
    const int16_t* s = &f.box[(size_t)gid * 4];
    for (int k = 0; k < 4; k++)
        b[k] = s[k];
    if ((size_t)gid < f.comp.size() && f.comp[(size_t)gid])
        composite_box(f, gid, b[0], b[1], b[2], b[3]);
    return true;
}

int Fonts::settle(Face& f)
{
    int s = f.state.load(std::memory_order_acquire), was = s;
    if (s == 1 || s == -1)
        return s;
    int64_t t0 = mono_us();
    if (s == 0) {
        load_face(f, false);
        landed_ += f.ranged;
        s = f.state.load(std::memory_order_acquire);
    }
    if (s == 2) {
        wait_face(f);
        s = f.state.load(std::memory_order_acquire);
    }
    if (f.ranged)
        log_info("text: %s %s on the ui thread in %lld ms\n", base_of(f.path).c_str(),
                 was == 0 ? "loaded" : "waited for", (long long)((mono_us() - t0) / 1000));
    return s;
}

bool Fonts::resolve(Weight w, uint32_t cp, int& fi, int& gid, bool ranged, bool saver, bool serif)
{
    if (band_)
        return resolve_ready(w, cp, fi, gid, ranged, saver, serif);
    auto take = [&](size_t i) {
        Face& f = fall_[i];
        if (settle(f) != 1)
            return false;
        gid = stbtt_FindGlyphIndex(f.info, (int)cp);
        if (!gid)
            return false;
        fi = kPrimFaces + (int)i;
        return true;
    };
    if (serif && serif_at_ >= 0 && take((size_t)serif_at_))
        return true;
    if (w >= Weight::StyleRegular && style_at_ >= 0 && take((size_t)(style_at_ + (int)w - kPrimFaces)))
        return true;
    int p = prim_at_[(int)w];
    if (prim_[p].state.load(std::memory_order_acquire) == 1) {
        gid = stbtt_FindGlyphIndex(prim_[p].info, (int)cp);
        if (gid) {
            fi = p;
            return true;
        }
    }
    for (size_t i = 0; i < fall_.size(); i++) {
        Face& f = fall_[i];
        if (f.saver || f.serif || f.style || (saver && f.limited))
            continue;
        for (size_t v = saver ? saver_at_ : fall_.size(); v < fall_.size(); v++)
            if (fall_[v].owner == (int)i && in_ranges(fall_[v], cp) && take(v))
                return true;
        if ((f.ranged && (!ranged || !(f.weights & weight_bit(w)))) || ((f.ranged || f.limited) && !in_ranges(f, cp)))
            continue;
        if (take(i))
            return true;
    }
    if (uint32_t alike = same_shape(cp))
        return resolve(w, alike, fi, gid, ranged, saver, serif);
    fi = prim_[p].state.load(std::memory_order_acquire) == 1 ? p : -1;
    gid = 0;
    return false;
}

bool Fonts::resolve_ready(Weight w, uint32_t cp, int& fi, int& gid, bool ranged, bool saver, bool serif)
{
    int p = prim_at_[(int)w];
    fi = -1;
    gid = 0;
    auto take = [&](size_t i) {
        Face& f = fall_[i];
        int s = band_ && f.ranged ? settle(f) : f.state.load(std::memory_order_acquire);
        if (s == 0 || s == 2) {
            if (band_) {
                band_face(kPrimFaces + (int)i, s);
            } else if (s == 0 && (f.ranged || f.serif || f.style) && th_.joinable()) {
                std::lock_guard<std::mutex> lk(mu_);
                if (std::find(loads_.begin(), loads_.end(), kPrimFaces + (int)i) == loads_.end())
                    loads_.push_back(kPrimFaces + (int)i);
                cv_.notify_one();
            }
            return -1;
        }
        if (s != 1)
            return 0;
        gid = stbtt_FindGlyphIndex(f.info, (int)cp);
        if (!gid)
            return 0;
        fi = kPrimFaces + (int)i;
        return 1;
    };
    if (serif && serif_at_ >= 0) {
        int t = take((size_t)serif_at_);
        if (t)
            return t > 0;
    }
    if (w >= Weight::StyleRegular && style_at_ >= 0) {
        int t = take((size_t)(style_at_ + (int)w - kPrimFaces));
        if (t)
            return t > 0;
    }
    if (prim_[p].state.load(std::memory_order_acquire) == 1) {
        gid = stbtt_FindGlyphIndex(prim_[p].info, (int)cp);
        if (gid) {
            fi = p;
            return true;
        }
    }
    for (size_t i = 0; i < fall_.size(); i++) {
        Face& f = fall_[i];
        if (f.saver || f.serif || f.style || (saver && f.limited))
            continue;
        for (size_t v = saver ? saver_at_ : fall_.size(); v < fall_.size(); v++) {
            if (fall_[v].owner != (int)i || !in_ranges(fall_[v], cp))
                continue;
            int t = take(v);
            if (t)
                return t > 0;
        }
        if ((f.ranged && (!ranged || !(f.weights & weight_bit(w)))) || ((f.ranged || f.limited) && !in_ranges(f, cp)))
            continue;
        int t = take(i);
        if (t)
            return t > 0;
    }
    if (uint32_t alike = same_shape(cp))
        return resolve_ready(w, alike, fi, gid, ranged, saver, serif);
    fi = prim_[p].state.load(std::memory_order_acquire) == 1 ? p : -1;
    gid = 0;
    return true;
}

bool Fonts::voiced(int fi, int prev_face, uint32_t prev_cp, uint32_t& cp, const char*& s, int& gid)
{
    if (cp == 0x3099 || cp == 0x309A)
        return fi == prev_face && !bidi_mark(prev_cp);
    if (cp < 0x3046 || cp > 0x30FD)
        return false;
    const unsigned char* p = (const unsigned char*)s;
    if (p[0] != 0xE3 || p[1] != 0x82 || (p[2] != 0x99 && p[2] != 0x9A))
        return false;
    uint32_t to = kana_voiced(cp, p[2] == 0x99 ? 0x3099 : 0x309A);
    int g = to ? stbtt_FindGlyphIndex(face(fi).info, (int)to) : 0;
    if (g) {
        cp = to;
        gid = g;
        s += 3;
    }
    return false;
}

Fonts::Glyph* Fonts::find(Cache& c, uint64_t key)
{
    auto it = c.map.find(key);
    if (it == c.map.end())
        return nullptr;
    raise(c, it->second, false);
    it->second.seen = frame_;
    return &it->second;
}

void Fonts::raise(Cache& c, Glyph& g, bool spare)
{
    size_t n = g.rot.size() + 64;
    std::list<uint64_t>& to = spare ? c.spare : c.lru;
    to.splice(to.begin(), g.spare ? c.spare : c.lru, g.lru);
    if (g.spare)
        c.spare_bytes -= n;
    if (spare)
        c.spare_bytes += n;
    g.spare = spare;
}

bool Fonts::ready(Cache& c, uint64_t key)
{
    auto it = c.map.find(key);
    if (it == c.map.end())
        return false;
    if (it->second.spare || keep_)
        raise(c, it->second, it->second.spare && spare_);
    return true;
}

float Fonts::factor(int px, int b)
{
    int n = press_buckets(px);
    return 1.0f - (float)(kOne - tok::motion_pressScale) / kOne * (float)b / (float)n;
}

Fonts::Glyph Fonts::make(int fi, int px, int gid, float factor, float sx, float sy)
{
    int64_t t0 = t_worker ? mono_us() : -1;
    Face& f = face(fi);
    float sc = em_scale(f, px) * factor, ry = sy - (float)rise_at(f, px) * factor / 64, wy = std::floor(ry);
    ry -= wy;
    sx += mark_dx(f, sc, gid);
    int x0, y0, x1, y1;
    bool own = bitmap_box(f, gid, sc, sc, sx, ry, x0, y0, x1, y1);
    Glyph g;
    g.w = x1 - x0;
    g.h = y1 - y0;
    g.xoff = x0;
    g.yoff = y0 + (int)wy;
    if (g.w > 0 && g.h > 0) {
        g.rot.resize((size_t)g.w * g.h);
        constexpr int kRows = 64;
        RasterScope whole;
        int rows = std::min(g.h, kRows);
        auto* block = own || !glyph_matched(f.info, gid) ? (uint8_t*)raster_alloc((size_t)g.w * rows) : nullptr;
        if (block) {
            struct Put {
                Glyph& g;
                const uint8_t* block;
                const uint8_t* cv;
            } put{g, block, cover_curve()};
            glyph_rows(f.info, block, g.w, g.h, rows, sc, sc, sx, ry, x0, y0, gid,
                       [](void* user, int y, int n) {
                           Put& p = *(Put*)user;
                           int w = p.g.w, h = p.g.h;
                           uint8_t* rot = p.g.rot.data();
                           const uint8_t *src = p.block, *cv = p.cv;
                           for (int r = 0; r < n; r++)
                               for (int x = 0; x < w; x++)
                                   rot[LiveL::index(w, h, x, y + r)] = cv[src[(size_t)r * w + x]];
                       },
                       &put);
        }
        raster_free(block);
        if (raster_failed()) {
            g.w = g.h = 0;
            g.rot = {};
        }
    } else {
        g.w = g.h = 0;
    }
    if (t0 >= 0)
        count_job(px, t0);
    return g;
}

void Fonts::count_job(int px, int64_t t0)
{
    int need = std::clamp(job_need_, 0, 3);
    uint32_t us = (uint32_t)(mono_us() - t0);
    jobs_n_[need].fetch_add(1, std::memory_order_relaxed);
    jobs_us_[need].fetch_add(us, std::memory_order_relaxed);
    if (us > jobs_top_us_.load(std::memory_order_relaxed)) {
        jobs_top_us_.store(us, std::memory_order_relaxed);
        jobs_top_px_.store((uint32_t)px, std::memory_order_relaxed);
    }
    if (!trace_.load(std::memory_order_relaxed))
        return;
    int s = SrcOther;
    {
        std::lock_guard<std::mutex> lk(src_mu_);
        auto it = src_of_.find(job_key_);
        if (it != src_of_.end())
            s = it->second;
    }
    src_n_[s].fetch_add(1, std::memory_order_relaxed);
    src_us_[s].fetch_add(us, std::memory_order_relaxed);
}

void Fonts::note_src(uint64_t key, int s)
{
    if (!trace_.load(std::memory_order_relaxed))
        return;
    std::lock_guard<std::mutex> lk(src_mu_);
    if (src_of_.size() >= 4096)
        src_of_.clear();
    src_of_[key] = (uint8_t)s;
}

Fonts::Jobs Fonts::take_jobs()
{
    Jobs j;
    for (int i = 0; i < 4; i++) {
        j.n[i] = jobs_n_[i].exchange(0, std::memory_order_relaxed);
        j.us[i] = jobs_us_[i].exchange(0, std::memory_order_relaxed);
    }
    for (int i = 0; i < kSrcs; i++) {
        j.sn[i] = src_n_[i].exchange(0, std::memory_order_relaxed);
        j.sus[i] = src_us_[i].exchange(0, std::memory_order_relaxed);
    }
    jobs_top_us_.store(0, std::memory_order_relaxed);
    j.px = (int)jobs_top_px_.exchange(0, std::memory_order_relaxed);
    j.wait_key = std::exchange(wait_key_, 0);
    j.waits = std::exchange(wait_n_, 0);
    j.wait_us = std::exchange(wait_us_, 0);
    j.deferred = deferrals_ - jobs_d0_;
    jobs_d0_ = deferrals_;
    return j;
}

Fonts::Glyph Fonts::turned(int fi, int px, int gid, int angle, float sx, float sy)
{
    int64_t t0 = t_worker ? mono_us() : -1;
    Face& f = face(fi);
    float lift = han_on(f, px) ? (float)f.rise * f.upem_han / f.upem_raw : 0;
    Glyph g;
    if (!turn_glyph(f.info, em_scale(f, px), gid, angle, g.w, g.h, g.xoff, g.yoff, g.rot, sx, sy, lift))
        g.w = g.h = 0;
    if (t0 >= 0)
        count_job(px, t0);
    return g;
}

GlyphRaster Fonts::direct(int fi, int px, int gid, int angle, int phase)
{
    direct_rasters_++;
    int a = 0;
    float sx = 0, sy = 0;
    bucket_shift(direct_bucket(angle, phase), a, sx, sy);
    Glyph g = a ? turned(fi, px, gid, a, sx, sy) : make(fi, px, gid, 1.0f, sx, sy);
    return {g.w, g.h, g.xoff, g.yoff, std::move(g.rot), a != 0};
}

Fonts::Glyph* Fonts::page_glyph(int fi, int px, int gid, int angle)
{
    int b = angle ? direct_bucket(angle) : 0, a = 0;
    float sx = 0, sy = 0;
    if (b)
        bucket_shift(b, a, sx, sy);
    uint64_t key = key_of(b, fi, px, gid);
    Cache& cache = b ? scaled_ : plain_;
    Glyph* g = find(cache, key);
    if (!g)
        g = b ? insert(cache, key, turned(fi, px, gid, a, sx, sy), true) : claim(cache, key, fi, px, gid, 1.0f);
    return g;
}

void Fonts::prime_glyph(int fi, int px, int gid, int angle) { page_glyph(fi, px, gid, angle); }

void Fonts::put_glyph(Canvas& c, int fi, int px, int gid, int angle, int x, int y, uint32_t rgb)
{
    Glyph* g = page_glyph(fi, px, gid, angle);
    if (!g || g->w <= 0 || g->h <= 0)
        return;
    if (angle && direct_bucket(angle))
        c.spans(g->rot.data(), g->h, x + g->xoff, y + g->yoff, rgb, 256);
    else
        c.coverage(g->rot.data(), g->w, g->h, x + g->xoff, y + g->yoff, rgb, 256);
}

GlyphRaster Fonts::ink(int fi, int px, int gid)
{
    Glyph g = make(fi, px, gid, 1.0f);
    return {g.w, g.h, g.xoff, g.yoff, std::move(g.rot), false};
}

bool Fonts::glyph_box(int fi, int px, int gid, Rect& box)
{
    Face& f = face(fi);
    if (f.state.load(std::memory_order_acquire) != 1)
        return false;
    float sc = em_scale(f, px), ry = -(float)rise_at(f, px) / 64, wy = std::floor(ry);
    bitmap_box(f, gid, sc, sc, mark_dx(f, sc, gid), ry - wy, box.x0, box.y0, box.x1, box.y1);
    if (box.x1 <= box.x0 || box.y1 <= box.y0) {
        box = {};
    } else {
        box.y0 += (int)wy;
        box.y1 += (int)wy;
    }
    return true;
}

bool Fonts::glyph_vbox(int fi, int px, int gid, int& y0, int& y1)
{
    Face& f = face(fi);
    int a = 0, b = 0, c = 0, d = 0;
    if (f.state.load(std::memory_order_acquire) != 1 || f.upem_raw <= 0 ||
        !bounds(f, gid, a, b, c, d) || d <= b)
        return false;
    int u = upem_at(f, px), r = rise_at(f, px);
    y0 = -scale64(d, px, u) - r - 1;
    y1 = -scale64(b, px, u) - r + 1;
    return true;
}

bool Fonts::glyph_hbox(int fi, int px, int gid, int& x0, int& x1)
{
    Face& f = face(fi);
    int a = 0, b = 0, c = 0, d = 0;
    if (f.state.load(std::memory_order_acquire) != 1 || f.upem_raw <= 0 ||
        !bounds(f, gid, a, b, c, d) || c <= a)
        return false;
    int dx = (int)std::lround(mark_dx(f, em_scale(f, px), gid) * 64);
    x0 = scale64(a, px, upem_at(f, px)) + dx;
    x1 = scale64(c, px, upem_at(f, px)) + dx;
    return true;
}

int Fonts::rows_ink64(int fi, int px, int gid, int up64, int down64, int& left64, int& right64)
{
    Face& f = face(fi);
    if (f.state.load(std::memory_order_acquire) != 1)
        return -1;
    int u = upem_at(f, px), rise = rise_at(f, px);
    float k = (float)u / (float)(px * 64), top = (float)(up64 - rise) * k, low = (float)(-down64 - rise) * k;
    float lo = FLT_MAX, hi = -FLT_MAX;
    int n = outline_segs(f.info, gid, [&](float x0, float y0, float x1, float y1) {
        float ya = std::max(std::min(y0, y1), low), yb = std::min(std::max(y0, y1), top);
        if (ya > yb)
            return;
        float xa = x0, xb = x1;
        if (y0 != y1) {
            xa = x0 + (ya - y0) * (x1 - x0) / (y1 - y0);
            xb = x0 + (yb - y0) * (x1 - x0) / (y1 - y0);
        }
        lo = std::min({lo, xa, xb});
        hi = std::max({hi, xa, xb});
    });
    if (n <= 0)
        return -1;
    if (lo >= hi)
        return 0;
    int dx = (int)std::lround(mark_dx(f, em_scale(f, px), gid) * 64);
    left64 = scale64((int)std::floor(lo), px, u) + dx;
    right64 = scale64((int)std::ceil(hi), px, u) + dx;
    return 1;
}

bool Fonts::ink_box(int fi, int px, int gid, int angle, int phases, float& x0, float& y0, float& x1, float& y1)
{
    Face& f = face(fi);
    if (f.state.load(std::memory_order_acquire) != 1 || f.upem_raw <= 0 || phases <= 0)
        return false;
    float sc = em_scale(f, px);
    if (angle == 45 || angle == -45) {
        int a = 0, b = 0, c = 0, d = 0;
        if (!bounds(f, gid, a, b, c, d) || c <= a || d <= b)
            return false;
        float lift = han_on(f, px) ? (float)f.rise * f.upem_han / f.upem_raw : 0, e = 1.41421356f;
        x0 = (float)a * sc - e;
        x1 = (float)c * sc + e;
        y0 = -((float)d + lift) * sc - e;
        y1 = -((float)b + lift) * sc + e;
        return true;
    }
    float ry = -(float)rise_at(f, px) / 64, wy = std::floor(ry);
    int u0 = 0, v0 = 0, u1 = 0, v1 = 0;
    if (!bounds(f, gid, u0, v0, u1, v1))
        return false;
    float sy = ry - wy, dx = mark_dx(f, sc, gid);
    x0 = y0 = 1e9f;
    x1 = y1 = -1e9f;
    for (int q = 0; q < phases; q++) {
        float sx = (float)q / (float)phases;
        int a = (int)std::floor((float)u0 * sc + sx + dx), b = (int)std::floor((float)-v1 * sc + sy),
            c = (int)std::ceil((float)u1 * sc + sx + dx), d = (int)std::ceil((float)-v0 * sc + sy);
        if (c <= a || d <= b)
            continue;
        x0 = std::min(x0, (float)a - sx);
        x1 = std::max(x1, (float)c - sx);
        y0 = std::min(y0, (float)b + wy);
        y1 = std::max(y1, (float)d + wy);
    }
    return x1 > x0 && y1 > y0;
}

bool Fonts::direct_key(uint64_t key)
{
    int b = key_bucket(key);
    return (b >= kTurnCcw && b <= kDirect) || (b >= kPhase && b < kPhase + 48) ||
           (b >= kQuarter && b < kQuarter + 16) || (b >= kQuarterCcw && b < kQuarterCcw + 16) ||
           (b >= kTilt && b <= kTilt + 2 * kGlyphTiltMax);
}

void Fonts::ahead_round()
{
    uint32_t now = ahead_us_.load();
    round_used_ = now - round_mark_;
    round_mark_ = now;
    round_held0_ = ahead_held_;
}

uint32_t Fonts::ahead_cost(int kind, uint32_t px, uint32_t src) const
{
    if (kind != kAheadTile)
        return cost_us_[kind].load();
    uint32_t r = tile_rate_.load(), q = src_rate_.load();
    if (!r || (src && !q))
        return kAheadBudgetUs;
    return (uint32_t)std::clamp<int64_t>(((int64_t)r * px + (int64_t)q * src) / 1000000, 1, UINT32_MAX);
}

bool Fonts::ahead_take(int kind, uint32_t px, uint32_t src, uint32_t n)
{
    if (!th_.joinable() || !ahead_budget_)
        return true;
    uint32_t c = ahead_cost(kind, px, src) * n;
    if (round_used_ > 0 && round_used_ + c > ahead_budget_) {
        ahead_held_++;
        return false;
    }
    round_used_ += c;
    return true;
}

void Fonts::ask_direct(int fi, int px, int gid, int angle, Need n, int phase)
{
    if (th_.joinable())
        ask(key_of(direct_bucket(angle, phase), fi, px, gid), n, false, false, -1, -1);
}

Fonts::Fetch Fonts::ahead_fetch(int fi, int px, int gid, int angle, int phase, GlyphRaster& out, bool paid)
{
    if (!th_.joinable())
        return Fetch::Held;
    uint64_t key = key_of(direct_bucket(angle, phase), fi, px, gid);
    std::lock_guard<std::mutex> lk(mu_);
    if (take_in(key, angle, out))
        return Fetch::Taken;
    bool known = busy_on_ && busy_.key == key;
    if (known)
        busy_.dropped = false;
    bool raised = false;
    for (size_t i = 0; i < jobs_.size() && !known; i++)
        if (jobs_[i].key == key) {
            jobs_[i].dropped = false;
            raised = board::kGlyphsAhead && jobs_[i].need == Need::Warm;
            if (raised)
                jobs_[i].need = Need::Predicted;
            known = true;
        }
    if (raised)
        cv_.notify_one();
    if (known)
        return Fetch::Asked;
    if (!paid && !ahead_take(angle ? kAheadTurned : kAheadUpright))
        return Fetch::Held;
    push_job(key, Need::Predicted, false, false, -1, -1);
    cv_.notify_one();
    return Fetch::Asked;
}

bool Fonts::take_in(uint64_t key, int angle, GlyphRaster& out)
{
    for (size_t i = 0; i < direct_done_.size(); i++)
        if (direct_done_[i].job.key == key) {
            Glyph& g = direct_done_[i].g;
            out = {g.w, g.h, g.xoff, g.yoff, std::move(g.rot), angle != 0};
            direct_done_.erase(direct_done_.begin() + (long)i);
            return true;
        }
    return false;
}

uint64_t Fonts::direct_id(int fi, int px, int gid, int angle, int phase)
{
    return key_of(direct_bucket(angle, phase), fi, px, gid);
}

bool Fonts::direct_waiting(const std::vector<uint64_t>& keys) const
{
    if (!th_.joinable())
        return false;
    std::lock_guard<std::mutex> lk(mu_);
    for (size_t k = keys.size(); k-- > 0;) {
        if (busy_on_ && busy_.key == keys[k])
            return true;
        for (const Job& j : jobs_)
            if (j.key == keys[k])
                return true;
    }
    return false;
}

bool Fonts::direct_landed(int fi, int px, int gid, int angle, int phase, size_t& bytes) const
{
    if (!th_.joinable())
        return false;
    uint64_t key = key_of(direct_bucket(angle, phase), fi, px, gid);
    std::lock_guard<std::mutex> lk(mu_);
    for (const Done& d : direct_done_)
        if (d.job.key == key) {
            bytes += d.g.rot.capacity();
            return true;
        }
    return false;
}

bool Fonts::take_direct(int fi, int px, int gid, GlyphRaster& out, int angle, int phase)
{
    if (!th_.joinable())
        return false;
    uint64_t key = key_of(direct_bucket(angle, phase), fi, px, gid);
    std::lock_guard<std::mutex> lk(mu_);
    return take_in(key, angle, out);
}

bool Fonts::take_plain(int fi, int px, int gid, GlyphRaster& out)
{
    if (!th_.joinable())
        return false;
    auto it = plain_.map.find(key_of(0, fi, px, gid));
    if (it == plain_.map.end())
        return false;
    const Glyph& g = it->second;
    out = {g.w, g.h, g.xoff, g.yoff, g.rot, false};
    return true;
}

bool Fonts::plain_queued(int fi, int px, int gid) const
{
    if (!th_.joinable())
        return false;
    uint64_t key = key_of(0, fi, px, gid);
    std::lock_guard<std::mutex> lk(mu_);
    if (busy_on_ && busy_.key == key)
        return true;
    for (const Done& d : done_)
        if (d.job.key == key)
            return true;
    for (const Job& j : jobs_)
        if (j.key == key)
            return true;
    return false;
}

void Fonts::drop_direct(int fi, int px, int gid, int angle, int phase)
{
    if (!th_.joinable())
        return;
    uint64_t key = key_of(direct_bucket(angle, phase), fi, px, gid);
    std::lock_guard<std::mutex> lk(mu_);
    auto is = [key](const auto& v) { return v.key == key; };
    size_t queued = jobs_.size();
    jobs_.erase(std::remove_if(jobs_.begin(), jobs_.end(), is), jobs_.end());
    direct_done_.erase(
        std::remove_if(direct_done_.begin(), direct_done_.end(), [key](const Done& d) { return d.job.key == key; }),
        direct_done_.end());
    if (jobs_.size() != queued && !direct_done_.empty())
        signal();
    if (busy_on_ && busy_.key == key)
        busy_.dropped = true;
}

size_t Fonts::direct_held() const
{
    std::lock_guard<std::mutex> lk(mu_);
    size_t n = 0;
    for (const Done& d : direct_done_)
        n += d.g.rot.size();
    return n;
}

void Fonts::evict(Cache& c, uint64_t key)
{
    gone(key);
    auto old = c.map.find(key);
    size_t n = old->second.rot.size() + 64, was = c.bytes;
    c.bytes -= n;
    if constexpr (board::kMem.ledger)
        mem::shift(&c, was, c.bytes);
    if (old->second.spare)
        c.spare_bytes -= n;
    (old->second.spare ? c.spare : c.lru).erase(old->second.lru);
    c.map.erase(old);
    c.rev++;
}

Fonts::Glyph* Fonts::insert(Cache& c, uint64_t key, Glyph&& g, bool any, bool spare)
{
    auto at = c.map.find(key);
    if (at != c.map.end())
        return &at->second;
    size_t cost = g.rot.size() + 64;
    while (spare && c.spare_bytes + cost > c.cap / 4 && !c.spare.empty())
        evict(c, c.spare.back());
    if (!any && c.bytes + cost > c.cap) {
        if (c.dry_cost && cost >= c.dry_cost && c.dry_mark == mark_ && c.dry_rev == c.rev) {
            if (trace_.load(std::memory_order_relaxed))
                ui_rasters_.dropped++;
            return nullptr;
        }
        size_t free = c.cap > c.bytes ? c.cap - c.bytes : 0;
        drop_.clear();
        for (std::list<uint64_t>* l : {&c.lru, &c.spare})
            for (auto it = l->end(); free < cost && it != l->begin();) {
                --it;
                walked_++;
                const Glyph& o = c.map.find(*it)->second;
                if (o.seen >= mark_)
                    continue;
                free += o.rot.size() + 64;
                drop_.push_back(*it);
            }
        if (free < cost) {
            c.dry_mark = mark_;
            c.dry_rev = c.rev;
            c.dry_cost = cost;
            if (trace_.load(std::memory_order_relaxed))
                ui_rasters_.dropped++;
            return nullptr;
        }
        for (uint64_t k : drop_)
            evict(c, k);
    }
    while (c.bytes + cost > c.cap && !c.map.empty()) {
        bool lru = c.spare.empty() || (!c.lru.empty() && c.map.find(c.lru.back())->second.seen < mark_);
        evict(c, lru ? c.lru.back() : c.spare.back());
    }
    c.rev++;
    std::list<uint64_t>& l = spare ? c.spare : c.lru;
    l.push_front(key);
    g.lru = l.begin();
    g.spare = spare;
    c.spare_bytes += spare ? cost : 0;
    g.seen = any ? frame_ : mark_ - 1;
    c.bytes += cost;
    if constexpr (board::kMem.ledger)
        mem::shift(&c, c.bytes - cost, c.bytes);
    if (&c == &plain_ && trace_.load(std::memory_order_relaxed))
        churn_ += cost;
    return &c.map.emplace(key, std::move(g)).first->second;
}

void Fonts::set_trace(bool on)
{
    if (!on && trace_.load(std::memory_order_relaxed)) {
        std::vector<uint64_t>().swap(gone_);
        gone_n_ = 0;
        ui_rasters_ = Rasters{};
        churn_ = 0;
    }
    trace_.store(on, std::memory_order_relaxed);
}

void Fonts::gone(uint64_t key)
{
    if (!trace_.load(std::memory_order_relaxed))
        return;
    if (gone_.size() < kGoneRing)
        gone_.push_back(key);
    else
        gone_[gone_n_ % kGoneRing] = key;
    gone_n_++;
}

Fonts::Rasters Fonts::take_rasters()
{
    Rasters r = ui_rasters_;
    ui_rasters_ = Rasters{};
    return r;
}

Fonts::Glyph* Fonts::raster(Cache& c, uint64_t key, int fi, int px, int gid, float factor)
{
    rasters_++;
    if (fi >= kPrimFaces)
        fallback_rasters_++;
    if (!trace_.load(std::memory_order_relaxed) || std::this_thread::get_id() != ui_id_)
        return insert(c, key, make(fi, px, gid, factor), true);
    Rasters& r = ui_rasters_;
    bool was = std::find(gone_.begin(), gone_.end(), key) != gone_.end();
    int64_t t0 = mono_us();
    Glyph* g = insert(c, key, make(fi, px, gid, factor), true);
    uint32_t us = (uint32_t)(mono_us() - t0);
    r.n++;
    r.us += us;
    if (g)
        r.bytes += g->rot.size() + 64;
    (was ? r.evicted : gone_n_ > kGoneRing ? r.unknown : r.never)++;
    if (px > r.top_px) {
        r.top_px = px;
        r.top_face = fi;
        r.top_gid = gid;
        r.top_us = us;
    }
    return g;
}

Fonts::Glyph* Fonts::claim(Cache& c, uint64_t key, int fi, int px, int gid, float factor, bool* busy, bool mark)
{
    if (!th_.joinable())
        return raster(c, key, fi, px, gid, factor);
    bool owed = false;
    {
        std::unique_lock<std::mutex> lk(mu_);
        bool now = busy && !band_ && need_ == Need::Visible && busy_.need > Need::Visible;
        if (busy_on_ && busy_.key == key && !now) {
            busy_.dropped = false;
            if (busy) {
                if (band_ && mark)
                    busy_.owed = busy_.kept = true;
                *busy = true;
                return nullptr;
            }
            waits_++;
            busy_nice_ = false;
            boost();
            int64_t w0 = mono_us();
            done_cv_.wait(lk, [&] { return !(busy_on_ && busy_.key == key); });
            uint32_t us = (uint32_t)(mono_us() - w0);
            wait_n_++;
            if (us > wait_us_) {
                wait_us_ = us;
                wait_key_ = key;
            }
        }
        for (size_t i = 0; i < done_.size(); i++)
            if (done_[i].job.key == key) {
                Done d = std::move(done_[i]);
                done_.erase(done_.begin() + (long)i);
                landed_++;
                lk.unlock();
                if (d.job.owed) {
                    owed_in_ = true;
                    signal();
                }
                return insert(c, key, std::move(d.g), true);
            }
        for (size_t i = 0; i < jobs_.size(); i++)
            if (jobs_[i].key == key) {
                owed = jobs_[i].owed;
                jobs_.erase(jobs_.begin() + (long)i);
                landed_++;
                break;
            }
    }
    Glyph* g = raster(c, key, fi, px, gid, factor);
    if (owed) {
        owed_in_ = true;
        signal();
    }
    return g;
}

Fonts::Glyph* Fonts::glyph(int fi, int px, int gid, int x, int y, bool& pending, bool& miss, bool asks)
{
    uint64_t key = key_of(0, fi, px, gid);
    if (Glyph* g = find(plain_, key))
        return g;
    if (th_.joinable() && fi >= kPrimFaces && budget_ >= 0) {
        misses_++;
        note_src(key, SrcDraw);
        ask(key, need_, need_ == Need::Visible, false, x, y);
        miss = true;
        return nullptr;
    }
    if (budget_ == 0) {
        if (asks && th_.joinable()) {
            note_src(key, SrcDraw);
            ask(key, kDeferWarm ? Need::Warm : need_, false, false, x, y);
        }
        pending = true;
        deferrals_++;
        return nullptr;
    }
    bool busy = false;
    Glyph* g = claim(plain_, key, fi, px, gid, 1.0f, budget_ > 0 || band_ ? &busy : nullptr);
    if (busy) {
        pending = true;
        deferrals_++;
        return nullptr;
    }
    if (budget_ > 0)
        budget_--;
    return g;
}

int Fonts::press_buckets(int px)
{
    int64_t span = (int64_t)px * (kOne - tok::motion_pressScale) * 4;
    return (int)std::clamp<int64_t>((span + kOne - 1) / kOne, 1, kTilt - 1);
}

int Fonts::press_bucket(int px, fx s)
{
    int n = press_buckets(px);
    return (press_step(s) * n + kPressSteps / 2) / kPressSteps;
}

Fonts::Glyph* Fonts::scaled(int fi, int px, int gid, int b, int x, int y, bool& pending, bool& miss, bool& subst,
                           uint64_t& got)
{
    int n = press_buckets(px);
    auto key = [&](int k) { return key_of(k, fi, px, gid); };
    got = key(b);
    if (Glyph* g = find(scaled_, got))
        return g;
    bool later = th_.joinable() && fi >= kPrimFaces;
    if (later) {
        bool whole = budget_ < 0;
        misses_++;
        note_src(got, SrcDraw);
        ask(got, whole ? Need::Visible : need_, whole || need_ == Need::Visible, whole, x, y);
        subst = true;
    } else {
        bool busy = false;
        if (b != n && press_budget_ != 0 && !find(scaled_, key(n))) {
            if (press_budget_ > 0)
                press_budget_--;
            claim(scaled_, key(n), fi, px, gid, factor(px, n), press_budget_ >= 0 || band_ ? &busy : nullptr, false);
            busy = false;
        }
        if (press_budget_ != 0) {
            Glyph* g = claim(scaled_, got, fi, px, gid, factor(px, b), press_budget_ > 0 || band_ ? &busy : nullptr);
            if (!busy) {
                if (press_budget_ > 0)
                    press_budget_--;
                return g;
            }
        } else if (th_.joinable()) {
            note_src(got, SrcDraw);
            ask(got, kDeferWarm ? Need::Warm : need_, false, false, x, y);
        }
        pending = true;
        deferrals_++;
    }
    for (int d = 1; d <= n; d++) {
        if (b - d >= 1)
            if (Glyph* g = find(scaled_, got = key(b - d)))
                return g;
        if (b + d <= n)
            if (Glyph* g = find(scaled_, got = key(b + d)))
                return g;
    }
    got = key(0);
    if (later)
        return glyph(fi, px, gid, x, y, pending, miss);
    bool more = false, lost = false;
    return glyph(fi, px, gid, x, y, more, lost, false);
}

int Fonts::width64(const TextStyle& st, const char* s)
{
    if (st.ink_cap)
        return width64(capped(st, s), s);
    if (runs_ && !printable(s) && !bidi_plain(s, Dir::Auto)) {
        std::shared_ptr<const TextLayout> l = find_layout(st, s, Dir::Auto, band_, 0);
        return span64(st, *l, 0, l->text.size());
    }
    int pen = 0, prev_face = -1, prev_gid = 0;
    uint32_t prev_cp = 0;
    bool caps = st.tcase == Case::Upper;
    Caps c = caps_of(st);
    while (*s) {
        uint32_t cp = apply_case(next_cp(s), st.tcase);
        if (bidi_ignorable(cp))
            continue;
        int fi, gid;
        resolve(st.weight, cp, fi, gid, false, st.saver, st.serif);
        if (fi < 0)
            continue;
        bool over = voiced(fi, prev_face, prev_cp, cp, s, gid);
        prev_cp = cp;
        if (over)
            continue;
        Face& f = face(fi);
        int u = upem_at(f, st.px);
        int adv, lsb;
        stbtt_GetGlyphHMetrics(f.info, gid, &adv, &lsb);
        if (caps) {
            caps_at(st, c, fi, gid, adv, caps_kern(c, fi, gid));
            continue;
        }
        if (owner_of(fi) == owner_of(prev_face))
            pen += scale64(stbtt_GetGlyphKernAdvance(f.info, prev_gid, gid), st.px, u);
        if (u != f.upem_raw)
            pen = round64(pen);
        pen = mark_at(st, c, fi, gid, adv, pen);
        pen += (u != f.upem_raw ? rpx64(adv, st.px, u) : scale64(adv, st.px, u)) + st.track64;
        prev_face = fi;
        prev_gid = gid;
    }
    return caps ? caps_end(st, c) : pen;
}

void Fonts::ink64(const TextStyle& st, const char* s, int& left64, int& right64)
{
    if (st.ink_cap)
        return ink64(capped(st, s), s, left64, right64);
    left64 = right64 = 0;
    if (runs_ && !printable(s) && !bidi_plain(s, Dir::Auto)) {
        right64 = width64(st, s);
        return;
    }
    bool any = false, caps = st.tcase == Case::Upper;
    int pen = 0, prev_face = -1, prev_gid = 0;
    uint32_t prev_cp = 0;
    Caps c = caps_of(st);
    while (*s) {
        uint32_t cp = apply_case(next_cp(s), st.tcase);
        if (bidi_ignorable(cp))
            continue;
        int fi, gid;
        resolve(st.weight, cp, fi, gid, false, st.saver, st.serif);
        if (fi < 0)
            continue;
        bool over = voiced(fi, prev_face, prev_cp, cp, s, gid);
        prev_cp = cp;
        Face& f = face(fi);
        int u = upem_at(f, st.px);
        int adv, lsb;
        stbtt_GetGlyphHMetrics(f.info, gid, &adv, &lsb);
        int step = (u != f.upem_raw ? rpx64(adv, st.px, u) : scale64(adv, st.px, u)) + st.track64;
        if (caps) {
            pen = over ? caps_over(st, c, step) : caps_at(st, c, fi, gid, adv, caps_kern(c, fi, gid));
        } else {
            if (over)
                pen -= step;
            else if (owner_of(fi) == owner_of(prev_face))
                pen += scale64(stbtt_GetGlyphKernAdvance(f.info, prev_gid, gid), st.px, u);
            if (!over)
                pen = mark_at(st, c, fi, gid, adv, u != f.upem_raw ? round64(pen) : pen);
        }
        int x0, y0, x1, y1;
        if (bounds(f, gid, x0, y0, x1, y1)) {
            int at = pen + (int)std::lround(mark_dx(f, em_scale(f, st.px), gid) * 64);
            int l = at + scale64(x0, st.px, u), r = at + scale64(x1, st.px, u);
            left64 = any ? std::min(left64, l) : l;
            right64 = any ? std::max(right64, r) : r;
            any = true;
        }
        pen += step;
        prev_face = fi;
        if (!over)
            prev_gid = gid;
    }
    if (caps)
        pen = caps_end(st, c);
    if (!any)
        right64 = pen;
}

void Fonts::letters(const TextStyle& st, const char* s, std::vector<LetterBox>& out)
{
    if (st.ink_cap)
        return letters(capped(st, s), s, out);
    out.clear();
    if (runs_ && !printable(s) && !bidi_plain(s, Dir::Auto)) {
        out.push_back({0, 0, 0, width64(st, s)});
        return;
    }
    const char* from = s;
    int pen = 0, prev_face = -1, prev_gid = 0;
    uint32_t prev_cp = 0;
    bool caps = st.tcase == Case::Upper;
    Caps c = caps_of(st);
    while (*s) {
        uint32_t byte = (uint32_t)(s - from), cp = apply_case(next_cp(s), st.tcase);
        if (bidi_ignorable(cp))
            continue;
        int fi, gid;
        resolve(st.weight, cp, fi, gid, false, st.saver, st.serif);
        if (fi < 0)
            continue;
        bool over = voiced(fi, prev_face, prev_cp, cp, s, gid);
        prev_cp = cp;
        if (over)
            continue;
        Face& f = face(fi);
        int u = upem_at(f, st.px);
        int adv, lsb;
        stbtt_GetGlyphHMetrics(f.info, gid, &adv, &lsb);
        if (caps) {
            pen = caps_at(st, c, fi, gid, adv, caps_kern(c, fi, gid));
        } else {
            if (owner_of(fi) == owner_of(prev_face))
                pen += scale64(stbtt_GetGlyphKernAdvance(f.info, prev_gid, gid), st.px, u);
            pen = mark_at(st, c, fi, gid, adv, u != f.upem_raw ? round64(pen) : pen);
        }
        LetterBox l{byte, pen, pen, pen};
        int x0, x1;
        if (glyph_hbox(fi, st.px, gid, x0, x1)) {
            l.left64 = pen + x0;
            l.right64 = pen + x1;
        }
        out.push_back(l);
        pen += (u != f.upem_raw ? rpx64(adv, st.px, u) : scale64(adv, st.px, u)) + st.track64;
        prev_face = fi;
        prev_gid = gid;
    }
}

bool Fonts::raster_box(const TextStyle& st, const char* s, int x64, int baseline, int from, Rect& box)
{
    if (st.ink_cap)
        return raster_box(capped(st, s), s, x64, baseline, from, box);
    box = {};
    if (runs_ && !printable(s) && !bidi_plain(s, Dir::Auto))
        return false;
    int pen = x64, prev_face = -1, prev_gid = 0, i = 0;
    uint32_t prev_cp = 0;
    bool caps = st.tcase == Case::Upper;
    Caps c = caps_of(st);
    c.org = x64 & 63;
    while (*s) {
        uint32_t cp = apply_case(next_cp(s), st.tcase);
        if (bidi_ignorable(cp))
            continue;
        int fi, gid;
        resolve(st.weight, cp, fi, gid, false, st.saver, st.serif);
        if (fi < 0)
            continue;
        bool over = voiced(fi, prev_face, prev_cp, cp, s, gid);
        prev_cp = cp;
        Face& f = face(fi);
        int u = upem_at(f, st.px);
        int adv, lsb;
        stbtt_GetGlyphHMetrics(f.info, gid, &adv, &lsb);
        int step = (u != f.upem_raw ? rpx64(adv, st.px, u) : scale64(adv, st.px, u)) + st.track64;
        if (caps) {
            pen = x64 + (over ? caps_over(st, c, step) : caps_at(st, c, fi, gid, adv, caps_kern(c, fi, gid)));
        } else {
            if (over)
                pen -= step;
            else if (owner_of(fi) == owner_of(prev_face))
                pen += scale64(stbtt_GetGlyphKernAdvance(f.info, prev_gid, gid), st.px, u);
            if (!over)
                pen = x64 + mark_at(st, c, fi, gid, adv, u != f.upem_raw ? round64(pen - x64) : pen - x64);
        }
        if (i++ >= from) {
            Rect g;
            if (!glyph_box(fi, st.px, gid, g))
                return false;
            int gx = (pen + 32) >> 6;
            if (!g.empty())
                box = box.unite(Rect{gx + g.x0, baseline + g.y0, gx + g.x1, baseline + g.y1});
        }
        pen += step;
        prev_face = fi;
        if (!over)
            prev_gid = gid;
    }
    return true;
}

bool Fonts::line_box(const TextStyle& st, const char* s, int x64, int baseline, Rect& box)
{
    if (st.ink_cap)
        return line_box(capped(st, s), s, x64, baseline, box);
    if (!runs_ || printable(s) || bidi_plain(s, Dir::Auto))
        return raster_box(st, s, x64, baseline, 0, box);
    run_into(*text_run_, st, s, Dir::Auto);
    return line_box(*text_run_, x64, baseline, box);
}

bool Fonts::line_box(const GlyphRun& r, int x64, int baseline, Rect& box)
{
    if (r.is_plain)
        return raster_box(r.st, r.plain.c_str(), x64, baseline, 0, box);
    box = {};
    x64 = round64(x64);
    for (const GlyphRun::G& g : r.g) {
        Rect gb;
        if (!glyph_box(g.face, r.st.px, (int)g.gid, gb))
            return false;
        if (gb.empty())
            continue;
        int sx = (x64 + g.x64 + g.dx64 + 32) >> 6, gy = baseline + (g.dy64 >> 6);
        box = box.unite(Rect{sx + gb.x0, gy + gb.y0, sx + gb.x1, gy + gb.y1});
    }
    return true;
}

void Fonts::ink_rows(const TextStyle& st, const char* s, int& top, int& bottom)
{
    if (st.ink_cap)
        return ink_rows(capped(st, s), s, top, bottom);
    top = -ascent(st.px);
    bottom = descent(st.px);
    if (runs_ && !printable(s) && !bidi_plain(s, Dir::Auto))
        return;
    int t = 0, b = 0;
    bool any = false;
    while (*s) {
        uint32_t cp = apply_case(next_cp(s), st.tcase);
        if (bidi_ignorable(cp))
            continue;
        int fi, gid;
        resolve(st.weight, cp, fi, gid, false, st.saver, st.serif);
        if (fi < 0)
            continue;
        voiced(fi, -1, 0, cp, s, gid);
        Rect r;
        if (!glyph_box(fi, st.px, gid, r))
            return;
        if (r.empty())
            continue;
        t = any ? std::min(t, r.y0) : r.y0;
        b = any ? std::max(b, r.y1) : r.y1;
        any = true;
    }
    top = t;
    bottom = b;
}

bool Fonts::ink_reach64(const TextStyle& st, std::string_view s, int px, int& top64, int& low64)
{
    top64 = low64 = 0;
    int tail64 = 0;
    auto low = [&](bool mark, bool ranged, int v) {
        low64 = mark ? std::max(low64, v) : low64;
        tail64 = ranged ? std::max(tail64, v) : tail64;
    };
    auto whole = [&] { low64 = low64 > st.ink_low * 64 ? std::max(low64, tail64) : low64; };
    TextStyle q = st;
    q.ink_cap = 0;
    q.px = px;
    q.track64 = (int)((int64_t)st.track64 * px / st.px);
    int x64 = cap_x64(st.ink_x64, px, st.px), room64 = st.ink_room * 64, bx[4];
    auto box = [&](Face& f, int gid) {
        return table_box(f, gid, bx) || stbtt_GetGlyphBox(f.info, gid, &bx[0], &bx[1], &bx[2], &bx[3]);
    };
    auto shown = [&](int gx, int u) {
        return gx + scale64(bx[2], px, u) > 0 && gx + scale64(bx[0], px, u) < room64;
    };
    bool ascii = true;
    for (char ch : s)
        ascii = ascii && (unsigned char)ch >= 0x20 && (unsigned char)ch <= 0x7E;
    if (runs_ && !ascii && !bidi_plain(s, Dir::Auto)) {
        std::shared_ptr<const TextLayout> l = find_layout(q, s, Dir::Auto, band_, 0);
        visual_order(*l, 0, l->text.size());
        place(q, *l, order_, at_);
        for (size_t k = 0; k < order_.size(); k++) {
            const TextLayout::G& g = l->g[(size_t)order_[k]];
            Face& f = face(g.face);
            int u = upem_at(f, px), dx = f.ranged ? rpx64(g.dx, px, u) : 0, dy = f.ranged ? rpx64(g.dy, px, u) : 0;
            if (!box(f, (int)g.gid) || !shown(x64 + at_[k].first + dx, u))
                continue;
            top64 = std::max(top64, scale64(bx[3], px, u) + dy + rise_at(f, px));
            low(!g.adv || headline(f), f.ranged && !f.joined, -(scale64(bx[1], px, u) + dy + rise_at(f, px)));
        }
        whole();
        return l->complete;
    }
    bool ok = true;
    int pen = 0, prev_face = -1, prev_gid = 0;
    uint32_t prev_cp = 0;
    for (const char *p = s.data(), *e = p + s.size(); p < e;) {
        uint32_t cp = apply_case(utf8_next(p, e), st.tcase);
        if (bidi_ignorable(cp))
            continue;
        int fi, gid;
        resolve(st.weight, cp, fi, gid, false, st.saver, st.serif);
        if (fi < 0) {
            ok = false;
            continue;
        }
        bool over = (cp == 0x3099 || cp == 0x309A || e - p >= 3) && voiced(fi, prev_face, prev_cp, cp, p, gid);
        prev_cp = cp;
        Face& f = face(fi);
        int u = upem_at(f, px), adv, lsb;
        stbtt_GetGlyphHMetrics(f.info, gid, &adv, &lsb);
        int step = (u != f.upem_raw ? rpx64(adv, px, u) : scale64(adv, px, u)) + q.track64;
        if (over)
            pen -= step;
        else if (owner_of(fi) == owner_of(prev_face))
            pen += scale64(stbtt_GetGlyphKernAdvance(f.info, prev_gid, gid), px, u);
        if (!over && u != f.upem_raw)
            pen = round64(pen);
        if (box(f, gid) && shown(x64 + pen, u)) {
            top64 = std::max(top64, scale64(bx[3], px, u) + rise_at(f, px));
            low(!adv, f.ranged && !f.joined, -(scale64(bx[1], px, u) + rise_at(f, px)));
        }
        pen += step;
        prev_face = fi;
        if (!over)
            prev_gid = gid;
    }
    whole();
    return ok;
}

TextStyle Fonts::capped(const TextStyle& st, std::string_view s)
{
    TextStyle o = st;
    o.ink_cap = o.ink_x64 = o.ink_room = o.ink_low = o.lift = 0;
    bool letter = false;
    for (const char *p = s.data(), *e = p + s.size(); p < e;) {
        uint32_t c = utf8_next(p, e);
        if (apply_case(c, Case::Upper) != c || apply_case(c, Case::Lower) != c)
            return o;
        letter = letter || caseless_letter(c);
    }
    if (!letter)
        return o;
    uint64_t salt = ((uint64_t)st.px << 40) ^ ((uint64_t)(uint32_t)st.ink_cap << 20) ^ ((uint64_t)st.weight << 12) ^
                    ((uint64_t)st.tcase << 8) ^ ((uint64_t)st.tabular << 2) ^ ((uint64_t)st.saver << 1) ^
                    (uint64_t)st.serif;
    uint64_t room[2] = {((uint64_t)(uint32_t)st.ink_x64 << 32) | (uint32_t)st.ink_room,
                        ((uint64_t)(uint32_t)st.ink_low << 32) | (uint32_t)st.track64};
    uint64_t key = hash64(s, hash64({(const char*)room, sizeof room}, salt)) | 1;
    CapFit& at = cap_fits_[(size_t)(key % kCapFits)];
    if (at.key == key) {
        o.px = at.px;
        o.lift = at.lift;
        o.track64 = (int)((int64_t)st.track64 * at.px / st.px);
        return o;
    }
    int cap64 = st.ink_cap * 64, foot64 = st.ink_low * 64, top64 = 0, low64 = 0;
    auto lift = [&] { return std::max(0, (low64 - foot64 + 63) >> 6); };
    auto fits = [&] { return top64 + lift() * 64 <= cap64; };
    bool ok = ink_reach64(st, s, st.px, top64, low64);
    int p = st.px;
    if (!fits()) {
        p = std::max(1, (int)((int64_t)st.px * cap64 / std::max(top64, cap64)));
        if (low64 > foot64)
            p = std::min(p, std::max(1, (int)((int64_t)st.px * (cap64 + foot64) / (top64 + low64))));
        ok = ink_reach64(st, s, p, top64, low64) && ok;
        while (p > 1 && !fits()) {
            p--;
            ok = ink_reach64(st, s, p, top64, low64) && ok;
        }
        while (p < st.px && ink_reach64(st, s, p + 1, top64, low64) && fits())
            p++;
        if (p < st.px)
            ink_reach64(st, s, p, top64, low64);
    }
    o.px = p;
    o.lift = lift();
    o.track64 = (int)((int64_t)st.track64 * p / st.px);
    if (ok)
        at = {key, p, o.lift};
    return o;
}

bool Fonts::draw(Canvas& c, const TextStyle& st, const char* s, int x64, int baseline, uint32_t rgb, int a)
{
    return lay({&c, nullptr, c.clip()}, st, s, x64, baseline, rgb, a);
}

bool Fonts::cover(AlphaRows& o, const TextStyle& st, const char* s, int x64, int baseline)
{
    return lay({nullptr, &o, o.clip}, st, s, x64, baseline, 0, 256);
}

uint64_t Fonts::laid_key(const TextStyle& st, const char* s) const
{
    const int style[] = {st.track64, st.px, st.lay_px, st.lay_track64, (int)fall_.size(),
                         (int)st.weight << 16 | (int)st.tcase << 12 | (int)(uint8_t)st.turn << 4 | st.phased << 2 |
                             st.saver << 1 | (int)st.serif};
    return hash64(s, hash64({(const char*)style, sizeof style}, 0)) | 1;
}

bool Fonts::lay(const Sink& k, const TextStyle& st, const char* s, int x64, int baseline, uint32_t rgb, int a)
{
    if (st.ink_cap)
        return lay(k, capped(st, s), s, x64, baseline, rgb, a);
#ifndef FD_ALSA
    if (draws_)
        draws_->push_back({x64, baseline, width64(st, s), st.px, k.clip, st.name, a,
                           k.c ? k.c->rec_state() : Canvas::RecState{}});
#endif
    if (runs_ && !printable(s) && !bidi_plain(s, Dir::Auto)) {
        run_into(*text_run_, st, s, Dir::Auto);
        return lay_run(k, *text_run_, x64, baseline, rgb, a, nullptr);
    }
    prof::Scope ps(prof::Glyph);
    bool hold = th_.joinable() && (budget_ >= 0 || band_) && a > 0 && !printable(s);
    bool merge = a > 0;
    if (merge)
        run_puts_.clear();
    bool complete = true, miss = false, caps = st.tcase == Case::Upper;
    uint32_t d0 = deferrals_;
    Rect clip = k.clip;
    if (th_.joinable() && outside(clip, baseline, st, s))
        return true;
    int right = (clip.x1 + st.px) * 64, ay = inside(baseline - st.px / 2, clip.y0, clip.y1);
    auto put = [&](int pen, int fi, int gid) {
        bool pending = false;
        int ax = inside((pen + 32) >> 6, clip.x0, clip.x1);
        Glyph* g = a > 0 ? glyph(fi, st.px, gid, ax, ay, pending, miss) : nullptr;
        if (pending)
            complete = false;
        if (g && g->w > 0)
            run_puts_.push_back({key_of(0, fi, st.px, gid), ((pen + 32) >> 6) + g->xoff, baseline + g->yoff});
    };
    uint64_t key = laid_key(st, s);
    Laid& kept = laid_[(key >> 1) % kLaidLines];
    int pen = x64, org = x64 & 63;
    if (kept.key == key && (kept.org < 0 || kept.org == org) && (kept.whole || x64 + kept.end64 >= right)) {
        for (const LaidGlyph& g : kept.g) {
            if (x64 + g.x64 >= right)
                break;
            put(x64 + g.x64, g.face, g.gid);
        }
        pen += kept.end64;
    } else {
        int prev_face = -1, prev_gid = 0;
        uint32_t prev_cp = 0;
        bool marks = false;
        Caps cs = caps_of(st);
        cs.org = org;
        laying_.clear();
        laying_.reserve(kLaidGlyphs);
        while (*s && pen < right) {
            uint32_t cp = apply_case(next_cp(s), st.tcase);
            if (bidi_ignorable(cp))
                continue;
            int fi, gid;
            resolve(st.weight, cp, fi, gid, false, st.saver, st.serif);
            if (fi < 0)
                continue;
            bool over = voiced(fi, prev_face, prev_cp, cp, s, gid);
            prev_cp = cp;
            Face& f = face(fi);
            int u = upem_at(f, st.px);
            int adv, lsb;
            stbtt_GetGlyphHMetrics(f.info, gid, &adv, &lsb);
            int step = (u != f.upem_raw ? rpx64(adv, st.px, u) : scale64(adv, st.px, u)) + st.track64;
            if (caps) {
                pen = x64 + (over ? caps_over(st, cs, step) : caps_at(st, cs, fi, gid, adv, caps_kern(cs, fi, gid)));
            } else {
                if (over)
                    pen -= step;
                else if (owner_of(fi) == owner_of(prev_face))
                    pen += scale64(stbtt_GetGlyphKernAdvance(f.info, prev_gid, gid), st.px, u);
                if (!over)
                    pen = x64 + mark_at(st, cs, fi, gid, adv, u != f.upem_raw ? round64(pen - x64) : pen - x64);
                marks = marks || (fi < kPrimFaces && mark_of(f, gid));
            }
            put(pen, fi, gid);
            laying_.push_back({pen - x64, (uint16_t)fi, (uint16_t)gid});
            if (caps)
                pen = x64 + caps_end(st, cs);
            else
                pen += step;
            prev_face = fi;
            if (!over)
                prev_gid = gid;
        }
        if (!band_ && laying_.size() <= kLaidGlyphs) {
            kept.key = key;
            kept.end64 = pen - x64;
            kept.org = marks ? org : -1;
            kept.whole = !*s;
            kept.g = laying_;
        }
    }
    if (deferrals_ != d0)
        complete = false;
    if (merge && (!hold || (!miss && complete)))
        complete = sink_puts(k, rgb, a) && complete;
    if (miss && need_ == Need::Visible)
        owed_epoch_++;
    if (a > 0)
        note(clip, x64 >> 6, pen >> 6, baseline, st.px);
    return complete;
}

bool Fonts::draw(Canvas& c, const TextStyle& st, const char* s, int x64, int baseline, uint32_t rgb, int a, const Zoom& z)
{
    if (st.ink_cap)
        return draw(c, capped(st, s), s, x64, baseline, rgb, a, z);
    if (!z.on())
        return draw(c, st, s, x64, baseline, rgb, a);
#ifndef FD_ALSA
    if (draws_)
        draws_->push_back({x64, baseline, width64(st, s), st.px, c.clip(), st.name, a, c.rec_state()});
#endif
    if (runs_ && !printable(s) && !bidi_plain(s, Dir::Auto)) {
        run_into(*text_run_, st, s, Dir::Auto);
        return draw(c, *text_run_, x64, baseline, rgb, a, z);
    }
    prof::Scope ps(prof::Glyph);
    bool hold = th_.joinable() && (budget_ >= 0 || band_) && a > 0 && !printable(s);
    bool merge = a > 0;
    if (merge)
        run_puts_.clear();
    bool complete = true, miss = false, subst = false, gap = false, caps = st.tcase == Case::Upper;
    uint32_t d0 = deferrals_;
    int b = press_bucket(st.px, z.s);
    int base = (z.y(baseline * 64) + 32) >> 6;
    int pen = x64, prev_face = -1, prev_gid = 0, zx = z.x(x64);
    uint32_t prev_cp = 0;
    Caps cs = caps_of(st, &z, b);
    cs.org = x64 & 63;
    Rect clip = c.clip();
    if (th_.joinable() && z.s <= kOne && outside(clip, base, st, s))
        return true;
    int right = (clip.x1 + st.px) * 64, ay = inside(base - st.px / 2, clip.y0, clip.y1);
    while (*s && (caps ? zx : z.x(pen)) < right) {
        uint32_t cp = apply_case(next_cp(s), st.tcase);
        if (bidi_ignorable(cp))
            continue;
        int fi, gid;
        resolve(st.weight, cp, fi, gid, false, st.saver, st.serif);
        if (fi < 0)
            continue;
        bool over = voiced(fi, prev_face, prev_cp, cp, s, gid);
        prev_cp = cp;
        Face& f = face(fi);
        int u = upem_at(f, st.px);
        int adv, lsb;
        stbtt_GetGlyphHMetrics(f.info, gid, &adv, &lsb);
        int step = (u != f.upem_raw ? rpx64(adv, st.px, u) : scale64(adv, st.px, u)) + st.track64;
        if (caps) {
            zx = z.x(x64) + (over ? caps_over(st, cs, step) : caps_at(st, cs, fi, gid, adv, caps_kern(cs, fi, gid)));
        } else {
            if (over)
                pen -= step;
            else if (owner_of(fi) == owner_of(prev_face))
                pen += scale64(stbtt_GetGlyphKernAdvance(f.info, prev_gid, gid), st.px, u);
            if (!over)
                pen = x64 + mark_at(st, cs, fi, gid, adv, u != f.upem_raw ? round64(pen - x64) : pen - x64);
            zx = z.x(pen);
        }
        bool pending = false;
        uint64_t got = key_of(0, fi, st.px, gid);
        int ax = inside((zx + 32) >> 6, clip.x0, clip.x1);
        Glyph* g = a > 0 ? b ? scaled(fi, st.px, gid, b, ax, ay, pending, miss, subst, got)
                             : glyph(fi, st.px, gid, ax, ay, pending, miss)
                         : nullptr;
        if (pending)
            complete = false;
        if (pending && !g)
            gap = true;
        if (g && g->w > 0) {
            int gx = ((zx + 32) >> 6) + g->xoff, gy = base + g->yoff;
            run_puts_.push_back({got, gx, gy});
        }
        if (caps)
            zx = z.x(x64) + caps_end(st, cs);
        else
            pen += step;
        prev_face = fi;
        if (!over)
            prev_gid = gid;
    }
    if (deferrals_ != d0)
        complete = false;
    if (band_ && !complete)
        gap = true;
    if (merge && (!hold || (!miss && !gap)))
        complete = blend_puts(c, rgb, a) && complete;
    if ((miss && need_ == Need::Visible) || (subst && (budget_ < 0 || need_ == Need::Visible)))
        owed_epoch_++;
    if (a > 0)
        note(clip, z.x(x64) >> 6, (caps ? zx : z.x(pen)) >> 6, base, st.px);
    return complete;
}

bool Fonts::outside(const Rect& clip, int baseline, const TextStyle& st, const char* s) const
{
    int px = st.px, up = 0, down = 0;
    auto take = [&](const Face& f) {
        int u = upem_at(f, px);
        up = std::max(up, (f.top * px + u - 1) / u + 1 + (rise_at(f, px) + 63) / 64);
        down = std::max(down, (f.bottom * px + u - 1) / u + 1);
    };
    for (const Face& f : prim_)
        if (f.state.load(std::memory_order_acquire) == 1)
            take(f);
    int own = st.weight >= Weight::StyleRegular && style_at_ >= 0 ? style_at_ + (int)st.weight - kPrimFaces : -1;
    const Face& lead = own >= 0 ? fall_[(size_t)own] : prim_[prim_at_[(int)st.weight]];
    bool ascii = !st.serif && printable(s) && lead.state.load(std::memory_order_acquire) == 1;
    for (size_t i = 0; i < fall_.size(); i++) {
        const Face& f = fall_[i];
        if (f.ranged || (f.serif && !st.serif) || (f.style && (int)i != own))
            continue;
        int state = f.state.load(std::memory_order_acquire);
        if (state == 1)
            take(f);
        else if (state != -1 && !ascii)
            return false;
    }
    return baseline + down <= clip.y0 || baseline - up >= clip.y1;
}

void Fonts::note(const Rect& clip, int x0, int x1, int baseline, int px)
{
    if (!th_.joinable() || budget_ < 0 || need_ != Need::Visible)
        return;
    Rect r = Rect{x0, baseline - px, x1 + 1, baseline + px / 4 + 1}.intersect(clip);
    if (!r.empty())
        boxes_.push_back(r);
}

void Fonts::ask(uint64_t key, Need n, bool owed, bool kept, int x, int y)
{
    std::lock_guard<std::mutex> lk(mu_);
    bool arm = board::kGlyphsAhead && arm_ && n == Need::Predicted, low = low_ && n == Need::Predicted;
    auto renew = [&](Job& j) {
        if (n < j.need) {
            j.need = n;
            j.arm = arm;
            j.low = low;
        } else if (n == j.need) {
            j.arm = j.arm && arm;
            j.low = j.low && low;
        }
        j.owed = j.owed || owed;
        j.kept = j.kept || kept;
        j.dropped = false;
        j.spare = j.spare && spare_;
        if (n == Need::Visible) {
            j.asked = frame_;
            j.x = x;
            j.y = y;
        }
        if (fresh_ && j.fresh != fresh_ && j.need == Need::Predicted) {
            j.fresh = fresh_;
            j.seq = seq_++;
        }
    };
    bool found = false, drawn = false;
    if (busy_on_ && busy_.key == key) {
        renew(busy_);
        found = true;
    }
    for (size_t i = 0; i < done_.size() && !found; i++)
        if (done_[i].job.key == key) {
            renew(done_[i].job);
            found = drawn = true;
        }
    for (size_t i = 0; i < direct_done_.size() && !found; i++)
        found = drawn = direct_done_[i].job.key == key;
    for (size_t i = 0; i < jobs_.size() && !found; i++)
        if (jobs_[i].key == key) {
            renew(jobs_[i]);
            found = true;
        }
    if (!found && !push_job(key, n, owed, kept, x, y))
        return;
    if (!found) {
        jobs_.back().arm = arm;
        jobs_.back().spare = spare_;
        jobs_.back().low = low;
    }
    if (busy_on_ && busy_nice_ &&
        ((busy_.need < Need::Warm && !direct_key(busy_.key) && !busy_.arm && !busy_.low) || n <= Need::Visible)) {
        busy_nice_ = false;
        boost();
    }
    if (!drawn)
        cv_.notify_one();
}

bool Fonts::push_job(uint64_t key, Need n, bool owed, bool kept, int x, int y)
{
    if (jobs_.size() >= kJobCap) {
        auto oldest = [&](Need c, bool stale) {
            int at = -1;
            for (size_t i = 0; i < jobs_.size(); i++)
                if (jobs_[i].need == c && (!stale || jobs_[i].asked < frame_) && !direct_key(jobs_[i].key) &&
                    (at < 0 || jobs_[i].seq < jobs_[(size_t)at].seq))
                    at = (int)i;
            return at;
        };
        int at = oldest(Need::Warm, false);
        if (at < 0 && n <= Need::Predicted)
            at = oldest(Need::Predicted, false);
        if (at < 0 && n <= Need::Visible)
            at = oldest(Need::Visible, true);
        bool full = at < 0 && (n > Need::Visible || jobs_.size() >= kJobCap + kJobGrow);
        if (full ? owed : at >= 0 && jobs_[(size_t)at].owed) {
            owed_in_ = true;
            signal();
        }
        if (full)
            return false;
        if (at >= 0)
            jobs_.erase(jobs_.begin() + at);
    }
    Job j;
    j.key = key;
    j.need = n;
    j.seq = seq_++;
    j.asked = frame_;
    j.fresh = n == Need::Predicted ? fresh_ : 0;
    j.x = x;
    j.y = y;
    j.owed = owed;
    j.kept = kept;
    jobs_.push_back(j);
    return true;
}

void Fonts::boost()
{
    boosts_++;
    if (tid_.load())
        renice(0);
}

void Fonts::renice(int nice)
{
    nice_.store(nice, std::memory_order_relaxed);
    setpriority(PRIO_PROCESS, (id_t)tid_.load(), nice);
}

void Fonts::post(std::function<void()> task)
{
    if (!th_.joinable()) {
        task();
        return;
    }
    std::lock_guard<std::mutex> lk(mu_);
    tasks_.push_back(std::move(task));
    cv_.notify_all();
}

void Fonts::post_ahead(std::function<bool()> task, uint32_t px, uint32_t src)
{
    if (!th_.joinable()) {
        task();
        return;
    }
    std::lock_guard<std::mutex> lk(mu_);
    ahead_tasks_.push_back({seq_++, px, src, std::move(task)});
    cv_.notify_all();
}

void Fonts::cost_note(int kind, uint32_t us, uint32_t px, uint32_t src)
{
    constexpr int64_t kRoll = 8;
    if (kind == kAheadTile && src) {
        int64_t t = (int64_t)us * 1000000, a = tile_rate_.load(), b = src_rate_.load();
        if (!a) {
            a = b = std::max<int64_t>(1, t / ((int64_t)px + src));
        } else if (!b) {
            b = std::max<int64_t>(1, (t - a * px) / src);
        } else {
            double e = (double)t - (double)a * px - (double)b * src, n = kRoll * ((double)px * px + (double)src * src);
            a = (int64_t)std::clamp(a + e * px / n, 1.0, (double)UINT32_MAX);
            b = (int64_t)std::clamp(b + e * src / n, 1.0, (double)UINT32_MAX);
        }
        cost_n_[kind]++;
        tile_rate_ = (uint32_t)std::min<int64_t>(UINT32_MAX, a);
        src_rate_ = (uint32_t)std::min<int64_t>(UINT32_MAX, b);
        return;
    }
    std::atomic<uint32_t>& c = kind == kAheadTile ? tile_rate_ : cost_us_[kind];
    int64_t v = std::max<int64_t>(1, kind == kAheadTile ? (int64_t)us * 1000000 / std::max<uint32_t>(px, 1) : us);
    int64_t m = c.load();
    c = (uint32_t)std::min<int64_t>(UINT32_MAX, cost_n_[kind]++ ? std::max<int64_t>(1, m + (v - m) / kRoll) : v);
}

void Fonts::signal()
{
    uint64_t one = 1;
    ssize_t n = write(efd_, &one, sizeof one);
    (void)n;
}

void Fonts::input()
{
    if (!th_.joinable())
        return;
    std::lock_guard<std::mutex> lk(mu_);
    last_input_ = mono_ms();
    if (busy_on_ && busy_nice_ && !busy_.low) {
        busy_nice_ = false;
        boost();
    }
}

void Fonts::set_busy(bool busy)
{
    if (!th_.joinable())
        return;
    std::lock_guard<std::mutex> lk(mu_);
    if (busy == ui_busy_)
        return;
    ui_busy_ = busy;
    if (!busy)
        cv_.notify_one();
}

void Fonts::set_idle_ahead(bool pending)
{
    if (!th_.joinable())
        return;
    std::lock_guard<std::mutex> lk(mu_);
    if (pending == idle_ahead_)
        return;
    idle_ahead_ = pending;
    if (!pending)
        cv_.notify_one();
}

void Fonts::set_ui(bool busy, bool ahead)
{
    if (!th_.joinable())
        return;
    std::lock_guard<std::mutex> lk(mu_);
    bool freed = (ui_busy_ && !busy) || (idle_ahead_ && !ahead);
    ui_busy_ = busy;
    idle_ahead_ = ahead;
    if (freed)
        cv_.notify_one();
}

uint32_t Fonts::rests() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return rests_;
}

bool Fonts::warm_queued() const
{
    if (!th_.joinable())
        return false;
    std::lock_guard<std::mutex> lk(mu_);
    if (busy_on_ && busy_.need == Need::Warm)
        return true;
    for (const Job& j : jobs_)
        if (j.need == Need::Warm)
            return true;
    return false;
}

bool Fonts::fetching() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return loading_ || !loads_.empty() || !done_.empty() || (busy_on_ && busy_.need < Need::Warm) ||
           std::any_of(jobs_.begin(), jobs_.end(), [](const Job& j) { return j.need < Need::Warm; });
}

bool Fonts::owes() const
{
    if (!th_.joinable())
        return false;
    if (owed_in_)
        return true;
    std::lock_guard<std::mutex> lk(mu_);
    if (busy_on_ && busy_.owed)
        return true;
    for (const Job& j : jobs_)
        if (j.owed)
            return true;
    for (const Done& d : done_)
        if (d.job.owed)
            return true;
    return false;
}

void Fonts::shown(bool full)
{
    if (full)
        mark_ = frame_;
    if (!th_.joinable() || (!full && boxes_.empty())) {
        boxes_.clear();
        return;
    }
    std::lock_guard<std::mutex> lk(mu_);
    auto decay = [&](Job& j) {
        if (j.need != Need::Visible || j.asked >= frame_ || j.kept)
            return;
        bool gone = full;
        for (size_t i = 0; i < boxes_.size() && !gone; i++) {
            const Rect& r = boxes_[i];
            gone = j.x >= r.x0 && j.x < r.x1 && j.y >= r.y0 && j.y < r.y1;
        }
        if (gone) {
            j.need = Need::Warm;
            j.owed = false;
        }
    };
    for (Job& j : jobs_)
        decay(j);
    for (Done& d : done_)
        decay(d.job);
    if (busy_on_)
        decay(busy_);
    boxes_.clear();
}

bool Fonts::warm(const TextStyle& st, const char* s, Need n, int bucket)
{
    if (st.ink_cap && th_.joinable() && text_ahead(s))
        return false;
    if (st.ink_cap)
        return warm(capped(st, s), s, n, bucket);
    if (!th_.joinable())
        return false;
    if (runs_ && !printable(s) && !bidi_plain(s, Dir::Auto))
        return warm(st, std::string_view(s), Dir::Auto, n, bucket);
    bool all = true;
    while (*s) {
        uint32_t cp = apply_case(next_cp(s), st.tcase);
        if (bidi_ignorable(cp))
            continue;
        int fi, gid;
        if (!resolve_ready(st.weight, cp, fi, gid, false, st.saver, st.serif)) {
            all = false;
            continue;
        }
        if (fi < 0)
            continue;
        voiced(fi, -1, 0, cp, s, gid);
        uint64_t k = key_of(bucket, fi, st.px, gid);
        if (!ready(bucket ? scaled_ : plain_, k)) {
            note_src(k, src_);
            ask(k, n, false, false, -1, -1);
        }
    }
    return all;
}

bool Fonts::cached(const TextStyle& st, const char* s, int bucket)
{
    if (st.ink_cap && th_.joinable() && text_ahead(s))
        return false;
    if (st.ink_cap)
        return cached(capped(st, s), s, bucket);
    if (!th_.joinable())
        return true;
    if (runs_ && !printable(s) && !bidi_plain(s, Dir::Auto))
        return cached(st, std::string_view(s), Dir::Auto, bucket);
    while (*s) {
        uint32_t cp = apply_case(next_cp(s), st.tcase);
        if (bidi_ignorable(cp))
            continue;
        int fi, gid;
        if (!resolve_ready(st.weight, cp, fi, gid, false, st.saver, st.serif))
            return false;
        if (fi < 0)
            continue;
        voiced(fi, -1, 0, cp, s, gid);
        if (!(bucket ? scaled_ : plain_).map.count(key_of(bucket, fi, st.px, gid)))
            return false;
    }
    return true;
}

void Fonts::unhold(Need to)
{
    if (!th_.joinable())
        return;
    std::lock_guard<std::mutex> lk(mu_);
    auto drop = [to](Job& j) {
        if (j.need == Need::Hold && !direct_key(j.key))
            j.need = j.owed ? Need::Visible : to;
    };
    for (Job& j : jobs_)
        drop(j);
    for (Done& d : done_)
        drop(d.job);
    if (busy_on_)
        drop(busy_);
}

void Fonts::preload()
{
    if (!th_.joinable())
        return;
    std::lock_guard<std::mutex> lk(mu_);
    for (size_t i = 0; i < fall_.size(); i++)
        if (!fall_[i].ranged && !fall_[i].saver && !fall_[i].serif && !fall_[i].style &&
            fall_[i].state.load(std::memory_order_acquire) == 0 &&
            std::find(loads_.begin(), loads_.end(), kPrimFaces + (int)i) == loads_.end())
            loads_.push_back(kPrimFaces + (int)i);
    cv_.notify_one();
}

bool Fonts::text_ahead(std::string_view s, bool here)
{
    uint32_t open = 0, want = 0;
    bool lead[256] = {};
    for (size_t i = 0; i < ranged_n_; i++) {
        const Face& f = fall_[ranged_at_ + i];
        int st = f.state.load(std::memory_order_acquire);
        if (st == 1 || st == -1)
            continue;
        open |= 1u << i;
        for (const std::pair<uint32_t, uint32_t>& r : f.ranges)
            for (int b = utf8_lead(r.first); b <= utf8_lead(r.second); b++)
                lead[b] = true;
    }
    for (const char *p = s.data(), *e = p + s.size(); p < e && want != open;) {
        if (!lead[(unsigned char)*p]) {
            p++;
            continue;
        }
        uint32_t c = utf8_next(p, e);
        for (size_t i = 0; i < ranged_n_; i++)
            if (((open & ~want) >> i & 1) && in_ranges(fall_[ranged_at_ + i], c))
                want |= 1u << i;
    }
    bool late = false;
    auto landed = [this] {
        std::lock_guard<std::mutex> lk(mu_);
        face_in_ = true;
        signal();
    };
    for (size_t i = 0; i < ranged_n_; i++) {
        if (!(want >> i & 1))
            continue;
        Face& f = fall_[ranged_at_ + i];
        if (here || !th_.joinable()) {
            if (!load_face(f, false) && f.state.load(std::memory_order_acquire) == 2)
                wait_face(f);
            if (th_.joinable())
                landed();
            continue;
        }
        if (!f.asked.exchange(true))
            post_ahead(
                [this, landed, &f] {
                    load_face(f, true);
                    landed();
                    return false;
                },
                0);
        late = true;
    }
    return late;
}

bool Fonts::serif_lost() const
{
    return serif_at_ < 0 || fall_[(size_t)serif_at_].state.load(std::memory_order_acquire) == -1;
}

bool Fonts::serif_on()
{
    return serif_at_ >= 0 && settle(fall_[(size_t)serif_at_]) == 1;
}

bool Fonts::serif_ready()
{
    if (serif_at_ < 0)
        return true;
    if (!th_.joinable()) {
        serif_on();
        return true;
    }
    int s = fall_[(size_t)serif_at_].state.load(std::memory_order_acquire);
    if (s == 0) {
        std::lock_guard<std::mutex> lk(mu_);
        if (std::find(loads_.begin(), loads_.end(), kPrimFaces + serif_at_) == loads_.end())
            loads_.push_back(kPrimFaces + serif_at_);
        cv_.notify_one();
    }
    return s == 1 || s == -1;
}

void Fonts::band_face(int fi, int state)
{
    deferrals_++;
    if (std::find(band_faces_.begin(), band_faces_.end(), fi) == band_faces_.end())
        band_faces_.push_back(fi);
    if (state != 0 || !th_.joinable())
        return;
    std::lock_guard<std::mutex> lk(mu_);
    if (std::find(loads_.begin(), loads_.end(), fi) == loads_.end())
        loads_.push_back(fi);
    cv_.notify_one();
}

bool Fonts::face_settled(int fi) const
{
    const Face& f = fi < kPrimFaces ? prim_[fi] : fall_[(size_t)(fi - kPrimFaces)];
    int s = f.state.load(std::memory_order_acquire);
    return s == 1 || s == -1;
}

bool Fonts::faces_ready() const
{
    for (const Face& f : fall_) {
        if (f.ranged || f.serif || f.style)
            continue;
        int s = f.state.load(std::memory_order_acquire);
        if (s == 0 || s == 2)
            return false;
    }
    return true;
}

void Fonts::drop_warm()
{
    if (!th_.joinable())
        return;
    std::lock_guard<std::mutex> lk(mu_);
    jobs_.erase(std::remove_if(jobs_.begin(), jobs_.end(), [](const Job& j) { return j.need == Need::Warm; }),
                jobs_.end());
}

void Fonts::wipe_laid()
{
    auto wipe = [](std::vector<LaidGlyph>& g) {
        g.resize(g.capacity());
        explicit_bzero(g.data(), g.size() * sizeof(LaidGlyph));
        g.clear();
    };
    for (Laid& l : laid_) {
        l.key = 0;
        wipe(l.g);
    }
    wipe(laying_);
}

void Fonts::drop_px(int px)
{
    wipe_laid();
    auto at = [px](uint64_t k) { return key_bucket(k) == 0 && key_px(k) == px; };
    for (std::list<uint64_t>* l : {&plain_.lru, &plain_.spare})
        for (auto it = l->begin(); it != l->end();) {
            uint64_t k = *it++;
            if (!at(k))
                continue;
            std::vector<uint8_t>& rot = plain_.map.find(k)->second.rot;
            explicit_bzero(rot.data(), rot.size());
            evict(plain_, k);
        }
    if (!th_.joinable())
        return;
    std::lock_guard<std::mutex> lk(mu_);
    jobs_.erase(std::remove_if(jobs_.begin(), jobs_.end(), [&at](const Job& j) { return at(j.key); }), jobs_.end());
    if (busy_on_ && at(busy_.key))
        busy_.dropped = true;
    for (Done& d : done_)
        if (at(d.job.key))
            explicit_bzero(d.g.rot.data(), d.g.rot.size());
    done_.erase(std::remove_if(done_.begin(), done_.end(), [&at](const Done& d) { return at(d.job.key); }),
                done_.end());
}

size_t Fonts::queued()
{
    std::lock_guard<std::mutex> lk(mu_);
    return jobs_.size() + loads_.size() + done_.size() + tasks_.size() + ahead_tasks_.size() + (busy_on_ ? 1 : 0) +
           (loading_ ? 1 : 0) + (task_on_ ? 1 : 0);
}

bool Fonts::ahead_room()
{
    std::lock_guard<std::mutex> lk(mu_);
    auto soon = std::count_if(jobs_.begin(), jobs_.end(), [](const Job& j) { return j.need < Need::Warm; });
    return (size_t)soon < kJobCap / 2 && (jobs_.size() < kJobCap * 3 / 4 || (size_t)soon < kJobCap / 4);
}

void Fonts::ahead_end()
{
    std::lock_guard<std::mutex> lk(mu_);
    for (Job& j : jobs_)
        if ((j.low || j.fresh) && j.need == Need::Predicted && !j.owed && !j.kept) {
            j.need = Need::Warm;
            j.low = false;
        }
}

bool Fonts::pump()
{
    if (!th_.joinable())
        return false;
    uint64_t v;
    ssize_t r = read(efd_, &v, sizeof v);
    (void)r;
    bool face = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        got_.clear();
        got_.swap(done_);
        face = std::exchange(face_in_, false);
    }
    landed_ += face || !got_.empty();
    bool owed = owed_in_;
    owed_in_ = false;
    for (Done& d : got_) {
        uint64_t k = d.job.key;
        Cache& c = key_bucket(k) ? scaled_ : plain_;
        bool any = d.job.owed || d.job.need == Need::Hold;
        insert(c, k, std::move(d.g), any, d.job.spare && !any);
        owed = owed || d.job.owed;
    }
    got_.clear();
    return owed;
}

int Fonts::pick(int64_t now, int64_t& until) const
{
    until = -1;
    bool held = ui_busy_ || idle_ahead_;
    bool quiet = !held && now >= last_input_ + kQuietMs;
    int best = -1;
    for (size_t i = 0; i < jobs_.size(); i++) {
        const Job& j = jobs_[i];
        if (j.need == Need::Warm && !quiet) {
            if (!held)
                until = last_input_ + kQuietMs;
            continue;
        }
        if (best < 0) {
            best = (int)i;
            continue;
        }
        const Job& o = jobs_[(size_t)best];
        bool better = j.need != o.need                ? j.need < o.need
                      : j.need == Need::Visible ? (j.asked != o.asked ? j.asked > o.asked : j.seq > o.seq)
                      : j.fresh != o.fresh      ? j.fresh > o.fresh
                                                : j.seq < o.seq;
        if (better)
            best = (int)i;
    }
    return best;
}

void Fonts::run()
{
    tid_ = (int)syscall(SYS_gettid);
    std::unique_lock<std::mutex> lk(mu_);
    while (!quit_) {
        if (!loads_.empty()) {
            int fi = loads_.front();
            loads_.erase(loads_.begin());
            loading_ = true;
            lk.unlock();
            renice(0);
            load_face(face(fi), true);
            lk.lock();
            loading_ = false;
            face_in_ = true;
            signal();
            continue;
        }
        if (!tasks_.empty()) {
            std::function<void()> task = std::move(tasks_.front());
            tasks_.pop_front();
            task_on_ = true;
            job_need_ = (int)Need::Warm;
            job_key_ = 0;
            lk.unlock();
            renice(0);
            task();
            tasks_run_++;
            lk.lock();
            task_on_ = false;
            signal();
            continue;
        }
        int64_t until, now = mono_ms();
        int i = pick(now, until);
        if (!ahead_tasks_.empty() &&
            (i < 0 || jobs_[(size_t)i].need == Need::Warm ||
             (jobs_[(size_t)i].need == Need::Predicted && !jobs_[(size_t)i].fresh &&
              ahead_tasks_.front().seq < jobs_[(size_t)i].seq))) {
            std::function<bool()> task = std::move(ahead_tasks_.front().task);
            uint32_t tpx = ahead_tasks_.front().px, tsrc = ahead_tasks_.front().src;
            ahead_tasks_.pop_front();
            task_on_ = true;
            job_need_ = (int)Need::Warm;
            job_key_ = 0;
            lk.unlock();
            renice(kWarmNice);
            auto t0 = std::chrono::steady_clock::now();
            bool built = task();
            uint32_t us = job_us_ ? job_us_(kAheadTile)
                                  : (uint32_t)std::chrono::duration_cast<std::chrono::microseconds>(
                                        std::chrono::steady_clock::now() - t0)
                                        .count();
            ahead_us_ += us;
            busy_us_.fetch_add(us, std::memory_order_relaxed);
            if (built)
                cost_note(kAheadTile, us, tpx, tsrc);
            tasks_run_++;
            lk.lock();
            task_on_ = false;
            signal();
            continue;
        }
        if (i < 0) {
            int64_t at = copy_at(now);
            if (at == 0) {
                lk.unlock();
                copy_item();
                lk.lock();
                continue;
            }
            if (at > 0 && (until < 0 || at < until))
                until = at;
            rests_++;
            if (until >= 0)
                cv_.wait_until(lk, std::chrono::steady_clock::time_point(std::chrono::milliseconds(until)));
            else
                cv_.wait(lk);
            continue;
        }
        busy_ = jobs_[(size_t)i];
        jobs_.erase(jobs_.begin() + i);
        busy_on_ = true;
        busy_nice_ = busy_.need == Need::Warm || (busy_.need != Need::Hold && direct_key(busy_.key)) || busy_.arm ||
                     busy_.low;
        job_need_ = (int)busy_.need;
        job_key_ = busy_.key;
        uint64_t k = busy_.key;
        bool warm = busy_nice_;
        lk.unlock();
        renice(warm ? kWarmNice : 0);
        if (warm) {
            lk.lock();
            bool raised = !busy_nice_;
            lk.unlock();
            if (raised)
                renice(0);
        }
        if (gate_)
            gate_(k);
        int b = key_bucket(k);
        bool direct = direct_key(k);
        int angle = 0;
        float sx = 0, sy = 0;
        if (direct)
            bucket_shift(b, angle, sx, sy);
        auto t0 = std::chrono::steady_clock::now();
        Glyph g = angle ? turned(key_face(k), key_px(k), key_gid(k), angle, sx, sy)
                        : make(key_face(k), key_px(k), key_gid(k), direct ? 1.0f : factor(key_px(k), b), sx, sy);
        uint32_t spent =
            (uint32_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0)
                .count();
        if (direct) {
            int kind = angle ? kAheadTurned : kAheadUpright;
            if (job_us_)
                spent = job_us_(kind);
            ahead_us_ += spent;
            cost_note(kind, spent, 0);
        }
        busy_us_.fetch_add(spent, std::memory_order_relaxed);
        (direct ? ahead_rasters_ : worker_rasters_)++;
        lk.lock();
        if (!busy_.dropped)
            (direct ? direct_done_ : done_).push_back({busy_, std::move(g)});
        else if (!direct)
            explicit_bzero(g.rot.data(), g.rot.size());
        bool more = direct && busy_.need == Need::Hold &&
                    std::any_of(jobs_.begin(), jobs_.end(),
                                [](const Job& j) { return j.need == Need::Hold && direct_key(j.key); });
        busy_on_ = busy_nice_ = false;
        done_cv_.notify_all();
        if (!more)
            signal();
    }
}

int64_t Fonts::copy_at(int64_t now)
{
    if (!copy_.want)
        return -1;
    if (ui_busy_ || idle_ahead_ || copy_.hold || !copy_.known) {
        copy_.pass = true;
        return -1;
    }
    if (now < last_input_ + kQuietMs)
        copy_.pass = true;
    int64_t at = std::max(last_input_ + kQuietMs, copy_.next);
    return at > now ? at : 0;
}

void Fonts::copy_end()
{
    if (copy_.src >= 0)
        ::close(copy_.src);
    copy_.src = -1;
    std::lock_guard<std::mutex> lk(mu_);
    copy_.want = false;
}

void Fonts::copy_item()
{
    if (gate_)
        gate_(kCopyItem + copy_.off / kCopyBlock);
    renice(0);
    std::string card;
    {
        std::lock_guard<std::mutex> lk(mu_);
        card = copy_.card;
    }
    std::lock_guard<std::mutex> lk(copy_mu_);
    Copy& c = copy_;
    if (c.stop)
        return copy_end();
    if (!c.checked) {
        c.checked = true;
        uint64_t need = c.size + (copy_need_ ? copy_need_(card) : 0);
        struct statvfs v;
        uint64_t free =
            mkdirs(c.dir, dir_mode(c.mode)) && statvfs(c.dir.c_str(), &v) == 0 ? (uint64_t)v.f_bavail * v.f_frsize : 0;
        if (free < need) {
            log_info("funeos: font copy skipped, %llu kB free of %llu kB wanted\n", (unsigned long long)(free >> 10),
                     (unsigned long long)(need >> 10));
            return copy_end();
        }
        c.began = mono_ms();
    }
    const char* why = nullptr;
    int fd = -1, err = 0;
    struct stat st{};
    bool fresh = c.src < 0;
    if (fresh && (c.src = ::open(c.image.c_str(), O_RDONLY | O_CLOEXEC)) < 0) {
        why = "source missing";
    } else if (fresh && (fstat(c.src, &st) != 0 || (uint64_t)st.st_size != c.size || (int64_t)st.st_mtime != c.mtime)) {
        why = "source changed";
        unlink(c.tmp.c_str());
    } else if ((fd = ::open(c.tmp.c_str(), O_WRONLY | O_CLOEXEC | (c.off ? 0 : O_CREAT), c.mode)) < 0) {
        why = "tmp missing";
    } else if (fstat(fd, &st) != 0 || (uint64_t)st.st_size < c.off) {
        why = "tmp short";
    }
    if (!why && c.pass) {
        uint64_t at = (uint64_t)st.st_size / kCopyBlock * kCopyBlock;
        if (at != (uint64_t)st.st_size && ftruncate(fd, (off_t)at) != 0)
            why = "tmp truncate";
        c.off = at;
        c.pass = false;
    }
    if (!why && c.off < c.size) {
        size_t n = (size_t)std::min(kCopyBlock, c.size - c.off), got = 0, put = 0;
        std::vector<uint8_t> buf(n);
        int64_t t0 = mono_us();
        while (got < n) {
            ssize_t r = pread(c.src, buf.data() + got, n - got, (off_t)(c.off + got));
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0)
                break;
            got += (size_t)r;
        }
        int64_t t1 = mono_us();
        uint64_t h = 0;
        bool same = got != n || c.off > 0 || (table_hash(buf.data(), n, h) && h == c.hash);
        while (same && got == n && put < n) {
            ssize_t w = copy_write_ ? copy_write_(fd, buf.data() + put, n - put, (off_t)(c.off + put))
                                    : pwrite_at(fd, buf.data() + put, n - put, (off_t)(c.off + put));
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0) {
                err = w < 0 ? errno : EIO;
                break;
            }
            put += (size_t)w;
        }
        int64_t t2 = mono_us();
        if (got != n) {
            why = "source short";
        } else if (!same || put != n) {
            why = same ? strerror(err) : "source changed";
            ::close(fd);
            fd = -1;
            unlink(c.tmp.c_str());
        } else {
            log_info("funeos: font copy block %llu read %lld us write %lld us\n",
                     (unsigned long long)(c.off / kCopyBlock), (long long)(t1 - t0), (long long)(t2 - t1));
            c.off += n;
        }
    }
    if (!why && c.off >= c.size && (copy_sync_ ? copy_sync_(fd) : fdatasync(fd)) != 0) {
        why = strerror(errno);
        ::close(fd);
        fd = -1;
        unlink(c.tmp.c_str());
    }
    if (fd >= 0)
        ::close(fd);
    if (why) {
        fprintf(stderr, "funeos: font copy stopped at %llu: %s\n", (unsigned long long)c.off, why);
        return copy_end();
    }
    {
        std::lock_guard<std::mutex> wl(mu_);
        c.next = mono_ms() + copy_gap_;
    }
    if (c.off < c.size)
        return;
    if (rename(c.tmp.c_str(), c.file.c_str()) != 0 || !fsync_dir(c.dir) ||
        !write_atomic(c.stamp, c.source.data(), c.source.size(), "", c.mode))
        fprintf(stderr, "funeos: font copy %s not kept: %s\n", c.file.c_str(), strerror(errno));
    else
        log_info("funeos: font copy %s done, %llu kB in %lld ms\n", c.file.c_str(), (unsigned long long)(c.size >> 10),
                 (long long)(mono_ms() - c.began));
    copy_end();
}

bool Fonts::in_ranges(const Face& f, uint32_t cp)
{
    for (const std::pair<uint32_t, uint32_t>& r : f.ranges)
        if (cp >= r.first && cp <= r.second)
            return true;
    return false;
}

bool Fonts::han_on(const Face& f, int px) { return f.limited && fx_int(px) >= tok::fontHanMinPx; }

int Fonts::upem_at(const Face& f, int px) { return han_on(f, px) ? f.upem_han : f.upem_raw; }

int Fonts::rise_at(const Face& f, int px) { return han_on(f, px) ? scale64(f.rise, px, f.upem_raw) : 0; }

float Fonts::em_scale(const Face& f, int px) { return (float)px / upem_at(f, px); }

int Fonts::owner_of(int fi) const
{
    if (fi < kPrimFaces)
        return fi;
    const Face& f = fall_[(size_t)(fi - kPrimFaces)];
    return f.limited ? kPrimFaces + f.owner : fi;
}

bool Fonts::covers(uint32_t cp) const
{
    for (const Face& f : prim_)
        if (f.state.load(std::memory_order_acquire) == 1 && stbtt_FindGlyphIndex(f.info, (int)cp))
            return true;
    for (const Face& f : fall_) {
        int s = f.state.load(std::memory_order_acquire);
        if (f.ranged ? in_ranges(f, cp) && s != -1 : s == 1 && stbtt_FindGlyphIndex(f.info, (int)cp))
            return true;
    }
    uint32_t alike = same_shape(cp);
    return alike && covers(alike);
}

int Fonts::face_state(int i) const
{
    const Face& f = i < kPrimFaces ? prim_[i] : fall_[(size_t)(i - kPrimFaces)];
    return f.state.load(std::memory_order_acquire);
}

std::string Fonts::face_file(int i) const
{
    return base_of(i < kPrimFaces ? prim_[i].path : fall_[(size_t)(i - kPrimFaces)].path);
}

bool Fonts::face_metrics(int i, int& upem, int& top, int& bottom, int& ascent, int& descent, int& gap) const
{
    if (i < 0 || (size_t)i >= face_count())
        return false;
    const Face& f = i < kPrimFaces ? prim_[i] : fall_[(size_t)(i - kPrimFaces)];
    if (f.state.load(std::memory_order_acquire) != 1 || !f.info)
        return false;
    upem = f.upem_raw;
    top = f.top;
    bottom = f.bottom;
    stbtt_GetFontVMetrics(f.info, &ascent, &descent, &gap);
    return true;
}

void Fonts::mem_regions(const std::function<void(const std::string&, const void*, size_t)>& add)
{
    {
        std::lock_guard<std::mutex> lk(face_mu_);
        for (const Face& f : prim_)
            if (f.state.load(std::memory_order_relaxed) == 1 && f.data.capacity())
                add("selawik", f.data.data(), f.data.capacity());
        for (const Face& f : prim_)
            if (f.edge.capacity())
                add("edges", f.edge.data(), f.edge.capacity() * sizeof(int16_t));
        for (const Face& f : fall_)
            if (!f.limited && f.state.load(std::memory_order_relaxed) == 1 && f.edge.capacity())
                add("edges", f.edge.data(), f.edge.capacity() * sizeof(int16_t));
        for (const Face& f : fall_) {
            if (f.limited || f.state.load(std::memory_order_relaxed) != 1 || !f.map)
                continue;
            std::string name = "face." + base_of(f.path);
            const uint8_t* m = (const uint8_t*)f.map;
            std::vector<std::pair<size_t, size_t>> d = f.draw;
            std::sort(d.begin(), d.end());
            size_t at = 0;
            for (const std::pair<size_t, size_t>& r : d) {
                if (r.first > at)
                    add(name + ".rest", m + at, r.first - at);
                add(name + ".draw", m + r.first, r.second);
                at = std::max(at, r.first + r.second);
            }
            if (at < f.len)
                add(name + ".rest", m + at, f.len - at);
        }
    }
    for (const Cache* c : {&plain_, &scaled_})
        for (const auto& g : c->map)
            if (g.second.rot.capacity())
                add("glyphs", g.second.rot.data(), g.second.rot.capacity());
    if (pool_.ok())
        add("layouts", pool_.base(), pool_.mapped());
    if (caps_steps_)
        add("caps", caps_steps_.get(), kCapsSteps * sizeof(CapsSlot));
}

int Fonts::ascent(int px) const
{
    const Face& f = prim_[1];
    if (f.state.load(std::memory_order_acquire) != 1)
        return px;
    int a, d, g;
    stbtt_GetFontVMetrics(f.info, &a, &d, &g);
    return (int)(((int64_t)a * px + f.upem_raw - 1) / f.upem_raw);
}

int Fonts::descent(int px) const
{
    const Face& f = prim_[1];
    if (f.state.load(std::memory_order_acquire) != 1)
        return px / 4;
    int a, d, g;
    stbtt_GetFontVMetrics(f.info, &a, &d, &g);
    return (int)(((int64_t)-d * px + f.upem_raw - 1) / f.upem_raw);
}

bool Fonts::vmetrics(int& ascent, int& descent, int& upem) const
{
    const Face& f = prim_[1];
    if (f.state.load(std::memory_order_acquire) != 1)
        return false;
    int g;
    stbtt_GetFontVMetrics(f.info, &ascent, &descent, &g);
    descent = -descent;
    upem = f.upem_raw;
    return true;
}

void Fonts::ink_px(int px, int& up, int& down) const
{
    constexpr uint32_t k12 = 0xFFF;
    bool keep = px > 0 && px < (int)std::size(ink_kept_);
    uint32_t gen = face_gen_.load(std::memory_order_acquire) & 0xFF;
    uint32_t v = keep ? ink_kept_[px].load(std::memory_order_relaxed) : 0;
    if (v && (v >> 24) == gen) {
        up = (int)(v >> 12 & k12);
        down = (int)(v & k12);
        return;
    }
    up = ascent(px);
    down = descent(px);
    auto each = [&](const Face& f) {
        int a = f.line[0], d = f.line[1], u = f.line[2], rise = 0, g;
        if (!f.ranged) {
            if (f.serif || f.style || f.state.load(std::memory_order_acquire) != 1 || !f.info || f.upem_raw <= 0)
                return;
            u = upem_at(f, px);
            rise = rise_at(f, px);
            stbtt_GetFontVMetrics(f.info, &a, &d, &g);
        }
        up = std::max(up, (int)(((int64_t)a * px + u - 1) / u) + (std::max(0, rise) + 63) / 64);
        down = std::max(down, (int)(((int64_t)-d * px + u - 1) / u) + (std::max(0, -rise) + 63) / 64);
    };
    for (const Face& f : prim_)
        each(f);
    for (const Face& f : fall_)
        each(f);
    if (keep && up >= 0 && up <= (int)k12 && down >= 0 && down <= (int)k12)
        ink_kept_[px].store(gen << 24 | (uint32_t)up << 12 | (uint32_t)down, std::memory_order_relaxed);
}

int Fonts::ink_ascent(int px) const
{
    int up, down;
    ink_px(px, up, down);
    return up;
}

int Fonts::ink_descent(int px) const
{
    int up, down;
    ink_px(px, up, down);
    return down;
}

}
