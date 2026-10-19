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

namespace {

int span64(int p, int a, int b) { return std::max(0, std::min(p + 64, b) - std::max(p, a)); }

struct ArtKeep {
    const uint32_t* src = nullptr;
    int w = 0, h = 0, ox = 0, oy = 0, dw = 0, dh = 0;
    uint32_t probe = 0;
    int ow = 0, oh = 0;
    std::vector<uint32_t> rgb;
    std::vector<uint8_t> cov;
    int64_t used = 0;
};

ArtKeep g_keep[2];
int64_t g_keep_tick = 0;

uint32_t art_probe(const Image& img)
{
    size_t n = img.mem.size();
    return img.mem[0] ^ img.mem[n / 2] * 3u ^ img.mem[n - 1] * 7u ^ img.mem[n / 3] * 13u;
}

struct Tap {
    int i0, i1, w, cov;
};

void taps(int n, int r0, int r1, int src, std::vector<Tap>& out)
{
    out.resize((size_t)n);
    int64_t d = r1 - r0;
    for (int k = 0; k < n; k++) {
        int p = k * 64;
        int64_t v = std::clamp<int64_t>(((int64_t)(p + 32 - r0) * src * 256) / d - 128, 0, (int64_t)(src - 1) * 256);
        Tap& t = out[(size_t)k];
        t.i0 = (int)(v >> 8);
        t.w = (int)(v & 255);
        t.i1 = std::min(t.i0 + 1, src - 1);
        t.cov = span64(p, r0, r1);
    }
}

void bilinear(const Image& img, Rect64 r, Rect out, std::vector<uint32_t>& rgb, std::vector<uint8_t>& cov)
{
    static std::vector<Tap> cols, rows;
    int ow = out.x1 - out.x0, oh = out.y1 - out.y0;
    rgb.assign((size_t)ow * oh, 0);
    cov.assign((size_t)ow * oh, 0);
    taps(ow, r.x0, r.x1, img.w, cols);
    taps(oh, r.y0, r.y1, img.h, rows);
    auto at = [&](int sx, int sy) { return img.mem[(size_t)(img.w - 1 - sx) * img.h + sy]; };
    for (int j = 0; j < oh; j++) {
        const Tap& ty = rows[(size_t)j];
        if (!ty.cov)
            continue;
        for (int i = 0; i < ow; i++) {
            const Tap& tx = cols[(size_t)i];
            if (!tx.cov)
                continue;
            uint32_t p00 = at(tx.i0, ty.i0), p10 = at(tx.i1, ty.i0), p01 = at(tx.i0, ty.i1), p11 = at(tx.i1, ty.i1);
            uint32_t o = 0;
            for (int sh = 0; sh < 24; sh += 8) {
                int c00 = p00 >> sh & 255, c10 = p10 >> sh & 255, c01 = p01 >> sh & 255, c11 = p11 >> sh & 255;
                int top = c00 * (256 - tx.w) + c10 * tx.w, bot = c01 * (256 - tx.w) + c11 * tx.w;
                o |= (uint32_t)((top * (256 - ty.w) + bot * ty.w + 32768) >> 16) << sh;
            }
            size_t k = (size_t)j * ow + i;
            rgb[k] = o;
            cov[k] = (uint8_t)std::min(255, tx.cov * ty.cov * 255 / 4096);
        }
    }
}

}

void Canvas::fill_aa(Rect64 r, uint32_t rgb, int a)
{
    if (a <= 0 || r.x1 <= r.x0 || r.y1 <= r.y0)
        return;
    Rect o = r.outer().intersect(clip_);
    for (int y = o.y0; y < o.y1; y++) {
        int cy = span64(y * 64, r.y0, r.y1);
        for (int x = o.x0; x < o.x1; x++) {
            int c = span64(x * 64, r.x0, r.x1) * cy;
            if (c <= 0)
                continue;
            uint32_t& d = s_.at(x, y);
            int aa = a * c >> 12;
            d = aa >= 256 ? rgb : blend_px(d, rgb, aa);
        }
    }
}

void Canvas::frame_aa(Rect64 r, Rect64 in, uint32_t rgb, int a)
{
    if (a <= 0 || r.x1 <= r.x0 || r.y1 <= r.y0)
        return;
    Rect o = r.outer().intersect(clip_);
    for (int y = o.y0; y < o.y1; y++) {
        int cy = span64(y * 64, r.y0, r.y1), iy = span64(y * 64, in.y0, in.y1);
        for (int x = o.x0; x < o.x1; x++) {
            int c = span64(x * 64, r.x0, r.x1) * cy - span64(x * 64, in.x0, in.x1) * iy;
            if (c <= 0)
                continue;
            uint32_t& d = s_.at(x, y);
            int aa = a * c >> 12;
            d = aa >= 256 ? rgb : blend_px(d, rgb, aa);
        }
    }
}

void Canvas::blit_bilinear(const Image& img, Rect64 r, int a, bool keep)
{
    if (a <= 0 || img.w <= 0 || img.h <= 0 || r.x1 <= r.x0 || r.y1 <= r.y0)
        return;
    Rect out = r.outer();
    int ox = out.x0, oy = out.y0;
    Rect64 local{r.x0 - ox * 64, r.y0 - oy * 64, r.x1 - ox * 64, r.y1 - oy * 64};
    Rect lo{0, 0, out.x1 - ox, out.y1 - oy};
    static ArtKeep tmp;
    ArtKeep* k = &tmp;
    if (keep) {
        uint32_t probe = art_probe(img);
        ArtKeep* hit = nullptr;
        for (ArtKeep& e : g_keep)
            if (e.src == img.mem.data() && e.w == img.w && e.h == img.h && e.ox == local.x0 && e.oy == local.y0 &&
                e.dw == local.x1 - local.x0 && e.dh == local.y1 - local.y0 && e.probe == probe)
                hit = &e;
        if (!hit) {
            hit = g_keep[0].used <= g_keep[1].used ? &g_keep[0] : &g_keep[1];
            hit->src = img.mem.data();
            hit->w = img.w;
            hit->h = img.h;
            hit->ox = local.x0;
            hit->oy = local.y0;
            hit->dw = local.x1 - local.x0;
            hit->dh = local.y1 - local.y0;
            hit->probe = probe;
            hit->ow = lo.x1;
            hit->oh = lo.y1;
            bilinear(img, local, lo, hit->rgb, hit->cov);
        }
        hit->used = ++g_keep_tick;
        k = hit;
    } else {
        k->ow = lo.x1;
        k->oh = lo.y1;
        bilinear(img, local, lo, k->rgb, k->cov);
    }
    Rect d = Rect{ox, oy, ox + k->ow, oy + k->oh}.intersect(clip_);
    for (int y = d.y0; y < d.y1; y++)
        for (int x = d.x0; x < d.x1; x++) {
            size_t i = (size_t)(y - oy) * k->ow + (x - ox);
            int c = k->cov[i];
            if (!c)
                continue;
            uint32_t& o = s_.at(x, y);
            int aa = (c + 1) * a >> 8;
            o = aa >= 256 ? k->rgb[i] : blend_px(o, k->rgb[i], aa);
        }
}

}
