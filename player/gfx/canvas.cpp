#include "canvas.h"

#include <algorithm>

namespace fd {

Rect Rect::unite(const Rect& o) const
{
    if (empty())
        return o;
    if (o.empty())
        return *this;
    return {std::min(x0, o.x0), std::min(y0, o.y0), std::max(x1, o.x1), std::max(y1, o.y1)};
}

Rect Rect::intersect(const Rect& o) const
{
    Rect r{std::max(x0, o.x0), std::max(y0, o.y0), std::min(x1, o.x1), std::min(y1, o.y1)};
    if (r.empty())
        return {};
    return r;
}

Rect mem_rect(Rect p)
{
    p = p.intersect(kScreen);
    if (p.empty())
        return {};
    return {p.y0, kMemH - p.x1, p.y1, kMemH - p.x0};
}

Image Image::from_portrait(const uint32_t* rgb, int w, int h)
{
    Image img;
    img.w = w;
    img.h = h;
    img.mem.resize((size_t)w * h);
    for (int k = 0; k < w; k++)
        for (int j = 0; j < h; j++)
            img.mem[(size_t)k * h + j] = rgb[(size_t)j * w + (w - 1 - k)];
    return img;
}

void Canvas::fill(Rect r, uint32_t rgb)
{
    Rect m = mem_rect(r.intersect(clip_));
    for (int row = m.y0; row < m.y1; row++) {
        uint32_t* d = s_.mem_row(row);
        fill_px(d + m.x0, rgb, m.x1 - m.x0);
    }
}

void Canvas::blend(Rect r, uint32_t rgb, int a)
{
    if (a <= 0)
        return;
    if (a >= 256) {
        fill(r, rgb);
        return;
    }
    Rect m = mem_rect(r.intersect(clip_));
    for (int row = m.y0; row < m.y1; row++) {
        uint32_t* d = s_.mem_row(row);
        for (int c = m.x0; c < m.x1; c++)
            d[c] = blend_px(d[c], rgb, a);
    }
}

void Canvas::vgradient(Rect r, uint32_t base, uint32_t over, int a_top, int a_bottom, int y_top, int y_bottom)
{
    Rect m = mem_rect(r.intersect(clip_));
    if (m.empty())
        return;
    int span = std::max(1, y_bottom - y_top);
    uint32_t line[kMemW];
    for (int c = m.x0; c < m.x1; c++) {
        int t = std::clamp(c - y_top, 0, span);
        int a = a_top + (a_bottom - a_top) * t / span;
        line[c] = blend_px(base, over, a);
    }
    for (int row = m.y0; row < m.y1; row++)
        copy_px(s_.mem_row(row) + m.x0, line + m.x0, m.x1 - m.x0);
}

void Canvas::blit(const Image& img, int x, int y, int a)
{
    Rect pr = Rect{x, y, x + img.w, y + img.h}.intersect(clip_);
    Rect m = mem_rect(pr);
    if (m.empty() || a <= 0)
        return;
    for (int row = m.y0; row < m.y1; row++) {
        int pxc = kMemH - 1 - row;
        int k = img.w - 1 - (pxc - x);
        const uint32_t* s = img.mem.data() + (size_t)k * img.h + (m.x0 - y);
        uint32_t* d = s_.mem_row(row) + m.x0;
        int n = m.x1 - m.x0;
        if (a >= 256)
            copy_px(d, s, n);
        else
            for (int i = 0; i < n; i++)
                d[i] = blend_px(d[i], s[i], a);
    }
}

void Canvas::blit_scaled(const Image& img, int x, int y, int scale, int ox, int oy, int a)
{
    if (a <= 0 || scale <= 0 || img.w <= 0)
        return;
    auto fwd = [&](int v, int o) { return o + (int)(((int64_t)(v - o) * scale) >> 16); };
    int cx = x + ox, cy = y + oy;
    Rect d = Rect{fwd(x, cx) - 1, fwd(y, cy) - 1, fwd(x + img.w, cx) + 1, fwd(y + img.h, cy) + 1}.intersect(clip_);
    int64_t inv = ((int64_t)1 << 32) / scale;
    for (int py = d.y0; py < d.y1; py++) {
        int sy = cy + (int)(((int64_t)(py - cy) * inv + (1 << 15)) >> 16) - y;
        if (sy < 0 || sy >= img.h)
            continue;
        for (int px = d.x0; px < d.x1; px++) {
            int sx = cx + (int)(((int64_t)(px - cx) * inv + (1 << 15)) >> 16) - x;
            if (sx < 0 || sx >= img.w)
                continue;
            uint32_t v = img.mem[(size_t)(img.w - 1 - sx) * img.h + sy];
            uint32_t& o = s_.at(px, py);
            o = a >= 256 ? v : blend_px(o, v, a);
        }
    }
}

void Canvas::coverage(const uint8_t* rot, int w, int h, int x, int y, uint32_t rgb, int a)
{
    Rect pr = Rect{x, y, x + w, y + h}.intersect(clip_);
    Rect m = mem_rect(pr);
    if (m.empty() || a <= 0)
        return;
    for (int row = m.y0; row < m.y1; row++) {
        int pxc = kMemH - 1 - row;
        int k = w - 1 - (pxc - x);
        const uint8_t* s = rot + (size_t)k * h + (m.x0 - y);
        uint32_t* d = s_.mem_row(row) + m.x0;
        int n = m.x1 - m.x0;
        for (int i = 0; i < n; i++) {
            int v = s[i];
            if (!v)
                continue;
            int aa = (v + 1) * a >> 8;
            d[i] = aa >= 256 ? rgb : blend_px(d[i], rgb, aa);
        }
    }
}

}
