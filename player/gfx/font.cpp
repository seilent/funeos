#include "font.h"

#include <cstdio>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "stb_truetype.h"

#include <algorithm>

#include "../core/press.h"
#include "../core/prof.h"

namespace fd {

namespace {

constexpr size_t kCacheCap = 1 << 20;
constexpr size_t kScaledCap = 256 << 10;

const char* kFaceFiles[3] = {"selawkl.ttf", "selawk.ttf", "selawkb.ttf"};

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

uint32_t apply_case(uint32_t c, Case k)
{
    if (k == Case::Lower && c >= 'A' && c <= 'Z')
        return c + 32;
    if (k == Case::Upper && c >= 'a' && c <= 'z')
        return c - 32;
    return c;
}

int scale64(int fu, int px, int upem) { return (int)((int64_t)fu * px * 64 / upem); }

}

Fonts::Fonts()
{
    plain_.cap = kCacheCap;
    scaled_.cap = kScaledCap;
}

Fonts::~Fonts()
{
    auto drop = [](Face& f) {
        delete f.info;
        if (f.map)
            munmap(f.map, f.len);
    };
    for (Face& f : prim_)
        drop(f);
    for (Face& f : fall_)
        drop(f);
}

bool Fonts::load(Face& f, bool mapped)
{
    f.state = -1;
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
    f.info = new stbtt_fontinfo;
    if (!stbtt_InitFont(f.info, bytes, stbtt_GetFontOffsetForIndex(bytes, 0))) {
        delete f.info;
        f.info = nullptr;
        return false;
    }
    const uint8_t* head = f.info->data + f.info->head;
    f.upem = (head[18] << 8) | head[19];
    if (f.upem <= 0) {
        delete f.info;
        f.info = nullptr;
        return false;
    }
    f.state = 1;
    return true;
}

bool Fonts::open(const std::string& dir, const std::vector<std::string>& fallback)
{
    bool ok = true;
    for (int i = 0; i < 3; i++) {
        prim_[i].path = dir + "/" + kFaceFiles[i];
        if (!load(prim_[i], false)) {
            fprintf(stderr, "funeos: font %s missing\n", prim_[i].path.c_str());
            ok = false;
        }
    }
    for (const std::string& p : fallback) {
        Face f;
        f.path = p;
        fall_.push_back(std::move(f));
    }
    return ok;
}

Fonts::Face& Fonts::face(int i) { return i < 3 ? prim_[i] : fall_[i - 3]; }

bool Fonts::resolve(Weight w, uint32_t cp, int& fi, int& gid)
{
    int p = (int)w;
    if (prim_[p].state == 1) {
        gid = stbtt_FindGlyphIndex(prim_[p].info, (int)cp);
        if (gid) {
            fi = p;
            return true;
        }
    }
    for (size_t i = 0; i < fall_.size(); i++) {
        Face& f = fall_[i];
        if (f.state == 0 && !load(f, true))
            fprintf(stderr, "funeos: fallback font %s unavailable\n", f.path.c_str());
        if (f.state != 1)
            continue;
        gid = stbtt_FindGlyphIndex(f.info, (int)cp);
        if (gid) {
            fi = 3 + (int)i;
            return true;
        }
    }
    fi = prim_[p].state == 1 ? p : -1;
    gid = 0;
    return false;
}

Fonts::Glyph* Fonts::find(Cache& c, uint64_t key)
{
    auto it = c.map.find(key);
    if (it == c.map.end())
        return nullptr;
    c.lru.splice(c.lru.begin(), c.lru, it->second.lru);
    return &it->second;
}

Fonts::Glyph* Fonts::raster(Cache& c, uint64_t key, int fi, int px, int gid, float factor)
{
    Face& f = face(fi);
    float sc = stbtt_ScaleForMappingEmToPixels(f.info, (float)px) * factor;
    int x0, y0, x1, y1;
    stbtt_GetGlyphBitmapBox(f.info, gid, sc, sc, &x0, &y0, &x1, &y1);
    Glyph g;
    g.w = x1 - x0;
    g.h = y1 - y0;
    g.xoff = x0;
    g.yoff = y0;
    if (g.w > 0 && g.h > 0) {
        std::vector<uint8_t> tmp((size_t)g.w * g.h);
        stbtt_MakeGlyphBitmap(f.info, tmp.data(), g.w, g.h, g.w, sc, sc, gid);
        g.rot.resize(tmp.size());
        for (int y = 0; y < g.h; y++)
            for (int x = 0; x < g.w; x++)
                g.rot[LiveL::index(g.w, g.h, x, y)] = tmp[(size_t)y * g.w + x];
    } else {
        g.w = g.h = 0;
    }
    size_t cost = g.rot.size() + 64;
    while (c.bytes + cost > c.cap && !c.lru.empty()) {
        auto old = c.map.find(c.lru.back());
        c.bytes -= old->second.rot.size() + 64;
        c.map.erase(old);
        c.lru.pop_back();
    }
    c.lru.push_front(key);
    g.lru = c.lru.begin();
    c.bytes += cost;
    return &c.map.emplace(key, std::move(g)).first->second;
}

Fonts::Glyph* Fonts::glyph(int fi, int px, int gid, bool& pending)
{
    uint64_t key = ((uint64_t)fi << 40) | ((uint64_t)px << 24) | (uint64_t)gid;
    if (Glyph* g = find(plain_, key))
        return g;
    if (budget_ == 0) {
        pending = true;
        return nullptr;
    }
    if (budget_ > 0)
        budget_--;
    return raster(plain_, key, fi, px, gid, 1.0f);
}

int Fonts::press_buckets(int px)
{
    int64_t span = (int64_t)px * (kOne - tok::motion_pressScale) * 4;
    return std::max(1, (int)((span + kOne - 1) / kOne));
}

int Fonts::press_bucket(int px, fx s)
{
    int n = press_buckets(px);
    return (press_step(s) * n + kPressSteps / 2) / kPressSteps;
}

Fonts::Glyph* Fonts::scaled(int fi, int px, int gid, int b, bool& pending)
{
    int n = press_buckets(px);
    auto key = [&](int k) { return ((uint64_t)k << 56) | ((uint64_t)fi << 40) | ((uint64_t)px << 24) | (uint64_t)gid; };
    auto factor = [&](int k) { return 1.0f - (float)(kOne - tok::motion_pressScale) / kOne * (float)k / (float)n; };
    if (Glyph* g = find(scaled_, key(b)))
        return g;
    if (b != n && press_budget_ != 0 && !find(scaled_, key(n))) {
        if (press_budget_ > 0)
            press_budget_--;
        raster(scaled_, key(n), fi, px, gid, factor(n));
    }
    if (press_budget_ != 0) {
        if (press_budget_ > 0)
            press_budget_--;
        return raster(scaled_, key(b), fi, px, gid, factor(b));
    }
    pending = true;
    for (int d = 1; d <= n; d++) {
        if (b - d >= 1)
            if (Glyph* g = find(scaled_, key(b - d)))
                return g;
        if (b + d <= n)
            if (Glyph* g = find(scaled_, key(b + d)))
                return g;
    }
    bool more = false;
    return glyph(fi, px, gid, more);
}

int Fonts::width64(const TextStyle& st, const char* s)
{
    int pen = 0, prev_face = -1, prev_gid = 0;
    while (*s) {
        uint32_t cp = apply_case(next_cp(s), st.tcase);
        int fi, gid;
        resolve(st.weight, cp, fi, gid);
        if (fi < 0)
            continue;
        Face& f = face(fi);
        if (fi == prev_face)
            pen += scale64(stbtt_GetGlyphKernAdvance(f.info, prev_gid, gid), st.px, f.upem);
        int adv, lsb;
        stbtt_GetGlyphHMetrics(f.info, gid, &adv, &lsb);
        pen += scale64(adv, st.px, f.upem) + st.track64;
        prev_face = fi;
        prev_gid = gid;
    }
    return pen;
}

bool Fonts::draw(Canvas& c, const TextStyle& st, const char* s, int x64, int baseline, uint32_t rgb, int a)
{
    prof::Scope ps(prof::Glyph);
    bool complete = true;
    int pen = x64, prev_face = -1, prev_gid = 0;
    int right = (c.clip().x1 + st.px) * 64;
    while (*s && pen < right) {
        uint32_t cp = apply_case(next_cp(s), st.tcase);
        int fi, gid;
        resolve(st.weight, cp, fi, gid);
        if (fi < 0)
            continue;
        Face& f = face(fi);
        if (fi == prev_face)
            pen += scale64(stbtt_GetGlyphKernAdvance(f.info, prev_gid, gid), st.px, f.upem);
        bool pending = false;
        Glyph* g = a > 0 ? glyph(fi, st.px, gid, pending) : nullptr;
        if (pending)
            complete = false;
        if (g && g->w > 0)
            c.coverage(g->rot.data(), g->w, g->h, ((pen + 32) >> 6) + g->xoff, baseline + g->yoff, rgb, a);
        int adv, lsb;
        stbtt_GetGlyphHMetrics(f.info, gid, &adv, &lsb);
        pen += scale64(adv, st.px, f.upem) + st.track64;
        prev_face = fi;
        prev_gid = gid;
    }
    return complete;
}

bool Fonts::draw(Canvas& c, const TextStyle& st, const char* s, int x64, int baseline, uint32_t rgb, int a, const Zoom& z)
{
    if (!z.on())
        return draw(c, st, s, x64, baseline, rgb, a);
    prof::Scope ps(prof::Glyph);
    bool complete = true;
    int b = press_bucket(st.px, z.s);
    int base = (z.y(baseline * 64) + 32) >> 6;
    int pen = x64, prev_face = -1, prev_gid = 0;
    int right = (c.clip().x1 + st.px) * 64;
    while (*s && z.x(pen) < right) {
        uint32_t cp = apply_case(next_cp(s), st.tcase);
        int fi, gid;
        resolve(st.weight, cp, fi, gid);
        if (fi < 0)
            continue;
        Face& f = face(fi);
        if (fi == prev_face)
            pen += scale64(stbtt_GetGlyphKernAdvance(f.info, prev_gid, gid), st.px, f.upem);
        bool pending = false;
        Glyph* g = a > 0 ? b ? scaled(fi, st.px, gid, b, pending) : glyph(fi, st.px, gid, pending) : nullptr;
        if (pending)
            complete = false;
        if (g && g->w > 0)
            c.coverage(g->rot.data(), g->w, g->h, ((z.x(pen) + 32) >> 6) + g->xoff, base + g->yoff, rgb, a);
        int adv, lsb;
        stbtt_GetGlyphHMetrics(f.info, gid, &adv, &lsb);
        pen += scale64(adv, st.px, f.upem) + st.track64;
        prev_face = fi;
        prev_gid = gid;
    }
    return complete;
}

int Fonts::ascent(int px) const
{
    const Face& f = prim_[1];
    if (f.state != 1)
        return px;
    int a, d, g;
    stbtt_GetFontVMetrics(f.info, &a, &d, &g);
    return (int)(((int64_t)a * px + f.upem - 1) / f.upem);
}

int Fonts::descent(int px) const
{
    const Face& f = prim_[1];
    if (f.state != 1)
        return px / 4;
    int a, d, g;
    stbtt_GetFontVMetrics(f.info, &a, &d, &g);
    return (int)(((int64_t)-d * px + f.upem - 1) / f.upem);
}

}
