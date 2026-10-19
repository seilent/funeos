#pragma once
#include <cstdint>
#include <vector>

#include "../board/board.h"
#include "../core/fx.h"

namespace fd {

constexpr int kPortraitW = board::kScreenW;
constexpr int kPortraitH = board::kScreenH;
constexpr int kMemW = kPortraitH;
constexpr int kMemH = kPortraitW;

struct Rect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;

    bool empty() const { return x0 >= x1 || y0 >= y1; }
    Rect unite(const Rect& o) const;
    Rect intersect(const Rect& o) const;
    Rect grow(int d) const { return {x0 - d, y0 - d, x1 + d, y1 + d}; }
};

constexpr Rect kScreen{0, 0, kPortraitW, kPortraitH};

struct Zoom {
    fx s = kOne;
    int x64 = 0, y64 = 0;

    bool on() const { return s != kOne; }
    int x(int v64) const { return x64 + (int)(((int64_t)(v64 - x64) * s) >> kFxBits); }
    int y(int v64) const { return y64 + (int)(((int64_t)(v64 - y64) * s) >> kFxBits); }
    int px_x(int v) const { return (x(v * 64) + 32) >> 6; }
    int px_y(int v) const { return (y(v * 64) + 32) >> 6; }
    Rect rect(Rect r) const { return on() ? Rect{px_x(r.x0), px_y(r.y0), px_x(r.x1), px_y(r.y1)} : r; }
};

struct Rect64 {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;

    static Rect64 of(Rect r, const Zoom& z) { return {z.x(r.x0 * 64), z.y(r.y0 * 64), z.x(r.x1 * 64), z.y(r.y1 * 64)}; }
    Rect outer() const { return {x0 >> 6, y0 >> 6, (x1 + 63) >> 6, (y1 + 63) >> 6}; }
};

struct Surface {
    uint32_t* px = nullptr;
    int stride = kMemW;

    uint32_t* mem_row(int r) const { return px + (size_t)r * stride; }
    uint32_t& at(int x, int y) const { return px[(size_t)(kMemH - 1 - x) * stride + y]; }
};

struct Buffer {
    std::vector<uint32_t> pix;
    Buffer() : pix((size_t)kMemW * kMemH) {}
    Surface surface() { return {pix.data(), kMemW}; }
};

struct Image {
    int w = 0, h = 0;
    std::vector<uint32_t> mem;

    static Image from_portrait(const uint32_t* rgb, int w, int h);
};

inline void copy_px(uint32_t* dst, const uint32_t* s, int n)
{
    volatile uint32_t* d = dst;
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        uint32_t a = s[i], b = s[i + 1], c = s[i + 2], e = s[i + 3];
        d[i] = a;
        d[i + 1] = b;
        d[i + 2] = c;
        d[i + 3] = e;
    }
    for (; i < n; i++)
        d[i] = s[i];
}

inline void fill_px(uint32_t* dst, uint32_t v, int n)
{
    volatile uint32_t* d = dst;
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        d[i] = v;
        d[i + 1] = v;
        d[i + 2] = v;
        d[i + 3] = v;
    }
    for (; i < n; i++)
        d[i] = v;
}

inline uint32_t blend_px(uint32_t d, uint32_t s, int a)
{
    uint32_t rb = d & 0xFF00FF, g = d & 0xFF00;
    rb = (rb + ((((s & 0xFF00FF) - rb) * a) >> 8)) & 0xFF00FF;
    g = (g + ((((s & 0xFF00) - g) * a) >> 8)) & 0xFF00;
    return rb | g;
}

class Canvas {
public:
    Canvas() = default;
    explicit Canvas(Surface s) : s_(s) {}

    Surface surface() const { return s_; }
    void set_clip(Rect r) { clip_ = r.intersect(kScreen); }
    Rect clip() const { return clip_; }

    void fill(Rect r, uint32_t rgb);
    void blend(Rect r, uint32_t rgb, int a256);
    void vgradient(Rect r, uint32_t base, uint32_t over, int a_top, int a_bottom, int y_top, int y_bottom);
    void blit(const Image& img, int x, int y, int a256 = 256);
    void blit_scaled(const Image& img, int x, int y, int scale_q16, int ox, int oy, int a256);
    void coverage(const uint8_t* rot, int w, int h, int x, int y, uint32_t rgb, int a256);
    void fill_aa(Rect64 r, uint32_t rgb, int a256);
    void frame_aa(Rect64 outer, Rect64 inner, uint32_t rgb, int a256);
    void blit_bilinear(const Image& img, Rect64 r, int a256, bool keep = false);

private:
    Surface s_;
    Rect clip_ = kScreen;
};

Rect mem_rect(Rect portrait);

}
