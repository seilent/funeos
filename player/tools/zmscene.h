#pragma once
#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstring>
#include <vector>

#include "../core/curves.h"
#include "../core/fx.h"
#include "../gfx/backdrop.h"
#include "../gfx/canvas.h"
#include "../gfx/glyph.h"
#include "../gfx/mip.h"
#include "../ui/frame.h"

namespace fd {

struct ZmNpScene {
    const char* name;
    int a, old_a, dim;
    bool old, mix, folded, art;
};

inline int zm_np_rest() { return alpha256(fx_mul(kOne, tok::scrim_sheet_alpha)); }

inline const std::vector<ZmNpScene>& zm_np_scenes()
{
    static const std::vector<ZmNpScene> s = {
        {"np t10 64", 64, 192, 0, true, false, false, true},
        {"np t10 128", 128, 128, 0, true, false, false, true},
        {"np t10 192", 192, 64, 0, true, false, false, true},
        {"np rest", 256, 0, 0, false, false, false, true},
        {"np lyr rest", 256, 0, zm_np_rest(), false, false, true, false},
        {"np landing", 128, 128, 0, true, true, false, true},
        {"np slide", 256, 0, 0, false, false, false, false},
    };
    return s;
}

inline void zm_np_shade(int* a, int k)
{
    for (int y = 0; y < kPortraitH; y++) {
        fx t = (fx)(((int64_t)2 * y + 1) * kOne / (2 * kPortraitH));
        bool top = t <= tok::backdrop_stop1_pos;
        fx p0 = top ? tok::backdrop_stop0_pos : tok::backdrop_stop1_pos;
        fx p1 = top ? tok::backdrop_stop1_pos : tok::backdrop_stop2_pos;
        fx a0 = top ? tok::backdrop_stop0_alpha : tok::backdrop_stop1_alpha;
        fx a1 = top ? tok::backdrop_stop1_alpha : tok::backdrop_stop2_alpha;
        a[y] = alpha256(fx_lerp(a0, a1, p1 > p0 ? fx_div(t - p0, p1 - p0) : 0));
        if (k > 0)
            a[y] += ((256 - a[y]) * k + 128) >> 8;
    }
}

inline void zm_np_photo(ImageT<X888, LiveL>& out, uint32_t seed)
{
    const int w = kPortraitW, h = kPortraitH, r = 12;
    std::vector<uint32_t> px((size_t)w * h), tmp((size_t)std::max(w, h));
    for (uint32_t& v : px) {
        seed = seed * 1664525u + 1013904223u;
        v = seed >> 8 & 0xFFFFFF;
    }
    auto pass = [&](uint32_t* p, int n, int step) {
        for (int i = 0; i < n; i++)
            tmp[(size_t)i] = p[(size_t)i * step];
        for (int i = 0; i < n; i++) {
            int s[3] = {}, c = 0;
            for (int j = std::max(0, i - r); j <= std::min(n - 1, i + r); j++, c++)
                for (int k = 0; k < 3; k++)
                    s[k] += (int)(tmp[(size_t)j] >> (16 - 8 * k) & 0xFF);
            p[(size_t)i * step] = (uint32_t)(s[0] / c) << 16 | (uint32_t)(s[1] / c) << 8 | (uint32_t)(s[2] / c);
        }
    };
    for (int k = 0; k < 2; k++) {
        for (int y = 0; y < h; y++)
            pass(px.data() + (size_t)y * w, w, 1);
        for (int x = 0; x < w; x++)
            pass(px.data() + x, h, w);
    }
    out.w = w;
    out.h = h;
    out.mem.resize((size_t)w * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            out.mem[out.index(x, y)] = px[(size_t)y * w + x];
}

inline void zm_np_frame(const ImageT<X888, LiveL>& x, Image& out, const int* shade)
{
    out.w = x.w;
    out.h = x.h;
    out.mem.resize((size_t)x.w * x.h);
    for (int y = 0; y < x.h; y++)
        for (int i = 0; i < x.w; i++)
            out.mem[out.index(i, y)] = LiveF::pack(blend_px(x.mem[x.index(i, y)], tok::color_bg, shade[y]));
}

inline BackdropProgram zm_np_program(const ZmNpScene& z, const Image& was, const Image& cur, const Image& folded)
{
    BackdropProgram p;
    p.fill = p.dim = tok::color_bg;
    if (z.mix) {
        p.src[0] = frame_view(&was);
        p.a[0] = 256;
    } else if (z.old) {
        p.copy = frame_view(&was);
        p.src[0] = frame_view(&cur);
        p.a[0] = z.a;
        p.k = z.dim;
    } else if (z.folded) {
        p.copy = frame_view(&folded);
    } else {
        p.copy = frame_view(&cur);
        p.k = z.dim;
    }
    return p;
}

inline int zm_np_rects(bool art, Rect* out)
{
    if (!art) {
        out[0] = kScreen;
        return 1;
    }
    int side = std_px(tok::npArt), ax = px(tok::npArtX), ay = px(tok::npArtTop);
    Rect k = Rect{ax, ay, ax + side, ay + side}.intersect(kScreen);
    out[0] = {0, 0, kPortraitW, k.y0};
    out[1] = {0, k.y0, k.x0, k.y1};
    out[2] = {k.x1, k.y0, kPortraitW, k.y1};
    out[3] = {0, k.y1, kPortraitW, kPortraitH};
    return 4;
}

constexpr fx zm_fx(double v) { return (fx)(v * 65536 + (v < 0 ? -0.5 : 0.5)); }

struct ZmKey {
    int t;
    fx v;
};

inline int zm_ms(int32_t t) { return t >> kFxBits; }

inline fx zm_prog(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }

inline fx zm_leg(fx from, fx to, int64_t delay, int64_t dur, Curve c, int64_t e)
{
    if (dur <= 0)
        return e >= delay ? to : from;
    if (e <= delay)
        return from;
    if (e >= delay + dur)
        return to;
    return fx_lerp(from, to, curve(c, (fx)((e - delay) * kOne / dur)));
}

template <int N> fx zm_keys(const ZmKey (&k)[N], int64_t e, int delay = 0, fx scale = kOne)
{
    static_assert(N >= 2, "a key leg has two keys");
    int i = 0;
    while (i + 2 < N && delay + k[i + 1].t <= e)
        i++;
    return zm_leg(fx_mul(k[i].v, scale), fx_mul(k[i + 1].v, scale), delay + k[i].t, std::max(0, k[i + 1].t - k[i].t),
                  Curve::Linear, e);
}

struct ZmShare {
    int zero = 0, part = 0, full = 0;
};

inline ZmShare zm_share(const uint8_t* m, size_t n)
{
    ZmShare s;
    if (!m || n == 0)
        return s;
    size_t z = 0, f = 0;
    for (size_t i = 0; i < n; i++) {
        z += m[i] == 0;
        f += m[i] == 255;
    }
    s.zero = (int)(z * 100 / n);
    s.full = (int)(f * 100 / n);
    s.part = 100 - s.zero - s.full;
    return s;
}

inline int zm_key_share(const Surface& s, uint32_t key)
{
    Pix k = LiveF::pack(key);
    size_t n = 0, all = (size_t)std::max(0, s.w) * std::max(0, s.h);
    for (int y = 0; y < s.h; y++)
        for (int x = 0; x < s.w; x++)
            n += s.at(x, y) == k;
    return all ? (int)(n * 100 / all) : 0;
}

inline std::vector<uint8_t> zm_ink(int w, int h)
{
    std::vector<uint8_t> cov((size_t)std::max(0, w) * std::max(0, h));
    int gw = std::max(4, h * 6 / 10), sw = std::max(1, h / 8);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int u = i % gw;
            bool body = j >= h / 6 && j <= h * 5 / 6 && u <= gw * 3 / 4;
            bool stem = u < sw || (u >= gw / 2 && u < gw / 2 + sw);
            bool bar = j >= h / 2 - sw / 2 && j < h / 2 - sw / 2 + sw;
            bool edge = u == sw || u == gw / 2 + sw;
            cov[(size_t)j * w + i] = (uint8_t)(!body ? 0 : stem || bar ? 255 : edge ? 110 : 0);
        }
    return cov;
}

inline void zm_text(Canvas& c, int x, int base, int w, int size_px, uint32_t rgb, int a)
{
    int h = std::max(4, size_px);
    if (w <= 0)
        return;
    std::vector<uint8_t> cov = zm_ink(w, h);
    c.coverage(cov.data(), w, h, x, base - h * 3 / 4, rgb, a);
}

inline void zm_grad(std::vector<uint32_t>& g, bool accent)
{
    int top = alpha256(tok::pageSurface_alphaTop), h = kPortraitH;
    g.resize((size_t)h);
    for (int y = 0; y < h; y++)
        g[(size_t)y] =
            accent ? blend_px(tok::color_bg, tok::accent_default, top - top * y / std::max(1, h)) : tok::color_bg;
}

enum : uint16_t {
    kZsStrip = 1,
    kZsPage,
    kZsPanel,
    kZsGround,
    kZsFrame,
    kZsNp,
    kZsRing,
    kZsLeave,
    kZsArrive,
    kZsTail,
    kZsPivRow,
    kZsTile,
    kZsWord,
    kZsZoom = kZsWord + 2,
    kZsLeaveWord = kZsZoom + 2,
    kZsDeco = kZsLeaveWord + 2,
    kZsQpText,
    kZsSlots = kZsQpText + 1
};

struct ZmSlot {
    Surface s;
    const uint8_t* mask = nullptr;
    LayerFmt fmt = LayerFmt::Opaque;
    const MipLayer* mip = nullptr;
    int ox = 0, oy = 0;
    uint32_t key = tok::key_layer, gen = 0;
    bool keyed = true;
    bool on = false;
};

struct ZmSceneSrc : FrameSources {
    ZmSlot slots[kZsSlots];
    std::vector<uint32_t> grad;
    std::vector<uint8_t> ink;
    int ink_w = 0, ink_h = 0, ink_pitch = 1;

    void put(uint16_t id, Layer& l, LayerFmt fmt, int ox = 0, int oy = 0)
    {
        ZmSlot& z = slots[id];
        z = ZmSlot{};
        z.s = l.surface();
        z.mask = fmt == LayerFmt::Opaque ? nullptr : l.mask.data();
        z.fmt = fmt;
        z.ox = ox;
        z.oy = oy;
        z.on = true;
    }
    void put(uint16_t id, Image& img)
    {
        ZmSlot& z = slots[id];
        z = ZmSlot{};
        z.s = Surface{img.mem.data(), img.w, img.w, img.h};
        z.on = true;
    }
    void put_mip(uint16_t id, const MipLayer* m)
    {
        ZmSlot& z = slots[id];
        z = ZmSlot{};
        z.fmt = LayerFmt::Mip;
        z.mip = m;
        z.on = m != nullptr;
    }
    void set_ink(int pitch, int size_px)
    {
        ink_w = kPortraitW * 2 / 3;
        ink_h = std::max(4, size_px);
        ink_pitch = std::max(ink_h + 1, pitch);
        ink = zm_ink(ink_w, ink_h);
    }
    bool layer(uint16_t id, LayerRef& r) const override
    {
        if (id >= kZsSlots || !slots[id].on)
            return false;
        const ZmSlot& z = slots[id];
        r.s = z.s;
        r.mask = z.mask;
        r.key = z.key;
        r.fmt = z.fmt;
        r.ox = z.ox;
        r.oy = z.oy;
        r.mip = z.mip;
        r.gen = z.gen;
        r.keyed = z.keyed;
        return true;
    }
    bool strip(uint16_t id, int row, uint32_t& rgb, int& a) const override
    {
        if (id != kZsStrip || row < 0 || row >= (int)grad.size())
            return false;
        rgb = grad[(size_t)row];
        a = 256;
        return true;
    }
    bool paint(const Op& o, Canvas& c) const override
    {
        Rect b = (o.bounds.empty() ? o.src : o.bounds).intersect(c.clip());
        for (int y = b.y0; !ink.empty() && y < b.y1; y += ink_pitch)
            c.coverage(ink.data(), ink_w, ink_h, b.x0, y, 0xFFFFFF, 256);
        return true;
    }
};

inline void zm_list_rows(Canvas& c, int top, int pitch, int title_px, int sub_px, int thumb_px)
{
    int x0 = px(tok::hubEdge), pitch_px = std::max(4, pitch);
    for (int y = top; y < kPortraitH; y += pitch_px) {
        int x = x0;
        if (thumb_px > 0) {
            int ty = y + (pitch_px - thumb_px) / 2;
            c.fill(Rect{x, ty, x + thumb_px, ty + thumb_px}, 0x6A5A4A);
            x += thumb_px + px(tok::edge) / 2;
        }
        zm_text(c, x, y + pitch_px * 45 / 100, kPortraitW * 55 / 100, title_px, 0xFFFFFF, 256);
        if (sub_px > 0)
            zm_text(c, x, y + pitch_px * 80 / 100, kPortraitW * 35 / 100, sub_px, 0xFFFFFF, 153);
    }
}

inline void zm_list_layer(Layer& l, int top, int pitch, int title_px, int sub_px, int thumb_px)
{
    Canvas c(l);
    c.ground(kScreen, tok::color_bg);
    zm_list_rows(c, top, pitch, title_px, sub_px, thumb_px);
}

inline void zm_page_ground(Canvas& c, const std::vector<uint32_t>& grad)
{
    for (int y = 0; y < kPortraitH && y < (int)grad.size(); y++)
        c.fill(Rect{0, y, kPortraitW, y + 1}, grad[(size_t)y]);
}

inline int zm_rows_of(int top, int pitch, int bottom, int* y, int max)
{
    int n = 0;
    y[n++] = top;
    for (int r = 1; n < max && top + r * pitch < bottom; r++)
        y[n++] = top + r * pitch;
    y[n] = std::max(bottom, y[n - 1] + 1);
    return n;
}

struct ZmPanel {
    fx dy = 0, alpha = kOne;
};

inline ZmPanel zm_panel_open(int64_t e)
{
    fx rise = curve(Curve::Linear, zm_prog(e - zm_ms(tok::motion_panelInDelay), zm_ms(tok::motion_panelIn)));
    fx fade = curve(Curve::EaseOut, zm_prog(e - zm_ms(tok::motion_panelFadeDelay), zm_ms(tok::motion_panelFade)));
    return {fx_lerp(tok::motion_panelRise, 0, rise), fx_lerp(0, kOne, fade)};
}

inline void zm_pull_ops(Frame& f, int64_t e, bool panel_only)
{
    ZmPanel l = zm_panel_open(e);
    f.reset(tok::color_bg, "zm pull", 0, 0, 0);
    if (!panel_only) {
        if (Op* o = f.add(OpKind::Quad, 1)) {
            o->layer = kZsPage;
            o->src = kScreen;
        }
        if (Op* o = f.add(OpKind::Fill, 2)) {
            o->src = kScreen;
            o->rgb = tok::color_black;
            o->a = alpha256(fx_mul(l.alpha, tok::scrim_overlay_alpha));
        }
    }
    if (Op* o = f.add(OpKind::Quad, 3)) {
        o->layer = kZsPanel;
        o->src = kScreen;
        o->xf = Xform::at(0, -fx_int(px(l.dy)));
        o->a = alpha256(l.alpha);
    }
}

inline void zm_pull_layer(Layer& l)
{
    Canvas c(l);
    c.ground(kScreen, tok::color_bg);
    fx top = tok::qpFirstBaseline + tok::qpContentDrop, w = tok::kb_keyW, g = tok::qpGutter;
    auto box = [](fx x0, fx y0, fx x1, fx y1) { return Rect{px(x0), px(y0), px(x1), px(y1)}; };
    auto col = [&](int k) { return tok::edge + k * (w + g); };
    int gp = std::max(4, px(tok::overlayGlyph));
    std::vector<uint8_t> glyph = zm_ink(gp, gp);
    auto tile = [&](Rect t) {
        c.fill_aa(Rect64::of(t, Zoom{}), tok::color_tile, 256);
        c.coverage(glyph.data(), gp, gp, (t.x0 + t.x1 - gp) / 2, (t.y0 + t.y1 - gp) / 2, 0xFFFFFF, 256);
    };
    for (int k = 0; k < (board::kHasWifi ? 4 : 3); k++)
        tile(box(col(k), top, col(k) + w, top + w));
    fx row2 = top + w + g;
    if (!board::kHosted) {
        tile(box(col(0), row2, col(0) + w, row2 + w));
        tile(box(col(3), row2, col(3) + w, row2 + w));
    }
    Rect v = box(col(1), row2, col(3) - g, row2 + w);
    zm_text(c, v.x0, (v.y0 + v.y1) / 2 + gp / 3, (v.x1 - v.x0) * 2 / 3, gp, 0xFFFFFF, 256);
    fx ring_y = tok::canvasH - tok::overlayBottomMargin - tok::overlayRing / 2;
    fx y1 = ring_y - tok::overlayRing / 2 - tok::gutter;
    Rect track = box(tok::edge, y1 - tok::overlayTextPitch * 2, tok::canvasW - tok::edge, y1);
    zm_text(c, track.x0, track.y0 + (track.y1 - track.y0) / 2, (track.x1 - track.x0) * 3 / 4, gp, 0xFFFFFF, 256);
    zm_text(c, track.x0, track.y1, (track.x1 - track.x0) / 2, gp * 3 / 4, 0xFFFFFF, 153);
    Coverage ring;
    ring_coverage(px(tok::overlayRing), std::max(1, px(tok::homeRingStroke)), ring);
    for (int k = -1; k <= 1; k++) {
        int cx = px(tok::canvasW / 2 + k * tok::overlayGlyphOffset), cy = px(ring_y);
        if (k == 0)
            c.coverage(ring.rot.data(), ring.w, ring.h, cx - ring.w / 2, cy - ring.h / 2, 0xFFFFFF, 256);
        c.coverage(glyph.data(), gp, gp, cx - gp / 2, cy - gp / 2, 0xFFFFFF, 256);
    }
}

struct ZmJump {
    fx page = 0, alpha = kOne;
    int dy = 0;
};

inline ZmJump zm_jump_open(int64_t e, int lead)
{
    ZmJump l;
    int64_t t = e - lead, r = t - zm_ms(tok::motion_jumpInDelay);
    l.page = kOne - curve(Curve::ExpOut6, zm_prog(t, zm_ms(tok::motion_jumpPageOut)));
    l.dy = fx_round(
        fx_mul(kOne - curve(Curve::EaseOut, zm_prog(r, zm_ms(tok::motion_jumpRiseIn))), to_px(tok::jumpPitch)));
    l.alpha = curve(Curve::EaseOut, zm_prog(r, zm_ms(tok::motion_jumpIn)));
    return l;
}

inline ZmJump zm_jump_close(int64_t e, int lead, const ZmJump& from)
{
    ZmJump l;
    int64_t t = e - lead;
    fx rise = curve(Curve::EaseOut, zm_prog(t, zm_ms(tok::motion_jumpCloseIn)));
    l.dy = fx_round(fx_lerp(fx_int(from.dy), -to_px(tok::motion_jumpCloseRise), rise));
    l.alpha = fx_mul(from.alpha, kOne - curve(Curve::CubicOut, zm_prog(t, zm_ms(tok::motion_jumpOut))));
    l.page = fx_lerp(from.page, kOne, zm_prog(t - zm_ms(tok::motion_jumpPageInDelay), zm_ms(tok::motion_jumpPageIn)));
    return l;
}

inline void zm_jump_ops(Frame& f, const ZmJump& l, bool page, bool grid, Rect deco = {})
{
    f.reset(tok::color_bg, "zm jump", 0, 0, 0);
    int pa = alpha256(l.page), ga = alpha256(l.alpha);
    Xform gx = Xform::at(0, fx_int(l.dy));
    if (page && pa > 0)
        if (Op* o = f.add(OpKind::Quad, 1)) {
            o->layer = kZsPage;
            o->src = kScreen;
            o->a = pa;
        }
    if (!grid)
        return;
    if (deco.empty()) {
        if (Op* o = f.add(OpKind::Quad, 3)) {
            o->layer = kZsPanel;
            o->src = kScreen;
            o->xf = gx;
            o->a = ga;
        }
        return;
    }
    Rect hole{deco.x0, deco.y0 + l.dy, deco.x1, deco.y1 + l.dy};
    const Rect bands[4] = {{0, 0, kPortraitW, hole.y0},
                           {0, hole.y1, kPortraitW, kPortraitH},
                           {0, hole.y0, hole.x0, hole.y1},
                           {hole.x1, hole.y0, kPortraitW, hole.y1}};
    for (int k = 0; k < 4; k++)
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(3 + k))) {
            o->layer = kZsPanel;
            o->src = kScreen;
            o->xf = gx;
            o->a = ga;
            o->clip = bands[k];
        }
    if (Op* o = f.add(OpKind::Quad, 7)) {
        o->layer = kZsDeco;
        o->src = deco;
        o->xf = gx;
        o->a = ga;
    }
}

inline void zm_grid_layer(Layer& l)
{
    Canvas c(l);
    c.ground(kScreen, tok::color_bg);
    int cols = std::max(1, tok::jumpCols >> kFxBits), n = std::max(1, tok::jumpCells >> kFxBits);
    fx tile = tok::jumpPitch - tok::jumpGap;
    int side = px(tile), bw = std::max(1, px(tok::letterTileBorder)), gp = std::max(4, px(tok::type_letterGlyph_size));
    int ba = alpha256(tok::letterTileBorderAlpha);
    std::vector<uint8_t> glyph = zm_ink(gp * 3 / 5, gp);
    for (int i = 0; i < n; i++) {
        int x = px(tok::jumpLeft + (i % cols) * tok::jumpPitch), y = px(tok::jumpTop + (i / cols) * tok::jumpPitch);
        if (y >= kPortraitH)
            break;
        Rect r{x, y, x + side, y + side};
        c.frame_aa(Rect64::of(r, Zoom{}), Rect64::of(r.grow(-bw), Zoom{}), 0xFFFFFF, ba);
        c.coverage(glyph.data(), gp * 3 / 5, gp, x + px(tok::jumpLetterInsetX),
                   y + side - px(tok::jumpLetterInsetBaseline) - gp * 3 / 4, 0xFFFFFF, 256);
    }
}

inline void zm_np_layer(Layer& l, std::vector<Rect>* rings)
{
    Canvas c(l);
    c.ground(kScreen, tok::color_bg);
    int side = std_px(tok::npArt), ax = px(tok::npArtX), ay = px(tok::npArtTop);
    std::vector<uint32_t> rgb((size_t)side * side);
    uint32_t seed = 0x5EED1234;
    for (uint32_t& v : rgb) {
        seed = seed * 1664525u + 1013904223u;
        v = seed >> 8 & 0xFFFFFF;
    }
    c.blit(Image::from_portrait(rgb.data(), side, side), ax, ay);
    c.fill(Rect{ax, ay + side + px(tok::npBarGap), ax + side, ay + side + px(tok::npBarGap) + px(tok::npBarHeight)},
           0xFFFFFF);
    int tx = px(tok::npTextX), tw = std::max(8, px(tok::npTextRight) - tx);
    zm_text(c, tx, px(tok::npArtistY), tw * 2 / 3, text_px(tok::type_npArtist_size), 0xFFFFFF, 256);
    zm_text(c, tx, px(tok::npAlbumY), tw / 2, text_px(tok::type_npAlbum_size), 0xFFFFFF, 256);
    zm_text(c, tx, px(tok::npProgressY + tok::npTimeBaseline), tw / 6, text_px(tok::type_npCount_size), 0xFFFFFF,
            256);
    zm_text(c, tx + tw * 5 / 6, px(tok::npProgressY + tok::npTimeBaseline), tw / 6, text_px(tok::type_npCount_size),
            0xFFFFFF, 256);
    zm_text(c, tx, px(tok::npTitleY), tw * 3 / 4, text_px(tok::type_npTitle_size), 0xFFFFFF, 256);
    zm_text(c, tx, px(tok::npTitleY + tok::npNextDrop), tw / 2, text_px(tok::type_npArtist_size), 0xFFFFFF, 153);
    Coverage ring, back;
    ring_coverage(px(tok::npRing), std::max(1, px(tok::npRingStroke)), ring);
    for (fx cx : {tok::npRingCx0, tok::npRingCx1, tok::npRingCx2}) {
        int x = px(cx) - ring.w / 2, y = px(tok::npRingY) - ring.h / 2;
        c.coverage(ring.rot.data(), ring.w, ring.h, x, y, 0xFFFFFF, 256);
    }
    ring_coverage(px(tok::npBackRing), std::max(1, px(tok::npBackRingStroke)), back);
    int bx = px(tok::npBackRingX), by = px(tok::npBackRingY);
    c.coverage(back.rot.data(), back.w, back.h, bx, by, 0xFFFFFF, 256);
    if (rings)
        rings->push_back(Rect{bx, by, bx + back.w, by + back.h}.intersect(kScreen));
}

inline void zm_wake_bands(Rect* out)
{
    constexpr int n = 7;
    fx title_top = tok::npTitleY - fx_mul(tok::capHeight, tok::type_npViewTitle_size);
    int bar = px(tok::npArtTop) + std_px(tok::npArt) + px(tok::npBarGap) + px(tok::npBarHeight);
    int e[n + 1] = {0,
                    px(tok::npBackRingY + tok::npBackRing),
                    px(tok::npArtTop),
                    bar,
                    px((tok::npProgressY + tok::npTimeBaseline + title_top) / 2),
                    px(tok::npTitleY + tok::npNextDrop / 3),
                    px(tok::npRingY - tok::npRing / 2 - tok::npRingStroke),
                    kPortraitH};
    for (int i = 1; i <= n; i++)
        e[i] = std::min(std::max(e[i], e[i - 1]), kPortraitH);
    for (int i = 0; i < n; i++)
        out[i] = {0, e[i], kPortraitW, e[i + 1]};
}

inline int zm_wake_leg(int band, int64_t e)
{
    fx delay = band == 0   ? tok::motion_npWakeBackDelay
               : band == 6 ? tok::motion_npWakeRingsDelay
               : band == 5 ? tok::motion_npWakeNextDelay
               : band == 1 ? tok::motion_npWakeLinesDelay
                           : tok::motion_npWakeContentDelay;
    fx dur = band == 0   ? tok::motion_npWakeBack
             : band == 6 ? tok::motion_npWakeRings
             : band == 5 ? tok::motion_npWakeNext
                         : tok::motion_npWakeContent;
    int64_t t = e - zm_ms(delay), d = zm_ms(dur);
    fx k = t <= 0 ? 0 : d <= 0 || t >= d ? kOne : (fx)(t * kOne / d);
    Curve c = band == 0   ? Curve::EaseOut
              : band == 6 ? Curve::SmoothStep
              : band == 5 ? Curve::CubicOut
                          : Curve::Sine;
    return alpha256(curve(c, k));
}

inline Xform zm_zoom_about(fx scale, fx cx, fx cy)
{
    Xform xf = Xform::at(cx - fx_mul(scale, cx), cy - fx_mul(scale, cy));
    xf.scale = scale;
    return xf;
}

inline fx zm_wake_scale(int band, int64_t e)
{
    if (std::strcmp(tok::motion_npWakeZoom, "zoom") != 0)
        return kOne;
    bool title = band == 4 || band == 5;
    int64_t d = zm_ms(tok::motion_npWake);
    fx p = e <= 0 ? 0 : e >= d ? kOne : (fx)(e * kOne / d);
    fx s0 = title ? tok::motion_npWakeTitleScale : tok::motion_npWakeScale;
    return s0 - fx_mul(s0 - kOne, curve(Curve::EaseOut, p));
}

inline Xform zm_wake_xf(int band, int64_t e)
{
    if (band == 4 || band == 5)
        return zm_zoom_about(zm_wake_scale(band, e), fx_int(px(tok::npWakeTitleX)),
                             fx_int(px(tok::npTitleY + tok::npWakeTitleDrop)));
    int ay0 = px(tok::npArtTop);
    fx ay = fx_int(ay0 + ay0 + std_px(tok::npArt)) / 2;
    if (band == 2)
        return zm_zoom_about(zm_wake_scale(band, e), fx_int(kPortraitW / 2), ay);
    fx s = zm_wake_scale(band, e + zm_ms(tok::motion_npZoomLead));
    if (band == 0)
        return zm_zoom_about(s, to_px(tok::npWakeBackX), to_px(tok::npWakeBackY));
    return zm_zoom_about(s, fx_int(kPortraitW / 2), ay + to_px(tok::npWakePageDrop));
}

enum class ZmWakeForm { Device, GroundOnly, BothPartial, BandsOnly, BlurOff };

inline void zm_pair_a(int g, int f, int& a1, int& a2)
{
    int fg = f * g;
    a1 = fg >= 65536 ? 0 : (int)((int64_t)g * (256 - f) * 256 / (65536 - fg));
    a2 = fg >> 8;
}

inline void zm_wake_ops(Frame& f, int64_t e, ZmWakeForm form)
{
    f.reset(tok::color_bg, "zm wake", 0, 0, kFrameFull | (board::kGround5 ? kFrameFive : 0));
    f.damage = kScreen;
    int fv = std::clamp(256 - zm_wake_leg(2, e), 0, 256), g = form == ZmWakeForm::BothPartial ? zm_wake_leg(3, e) : 256;
    int a1 = 0, a2 = 0;
    zm_pair_a(g, form == ZmWakeForm::BlurOff ? 0 : fv, a1, a2);
    if (form != ZmWakeForm::BandsOnly) {
        if (a1 > 0)
            if (Op* o = f.add(OpKind::Quad, 1)) {
                o->layer = kZsGround;
                o->src = kScreen;
                o->a = a1;
            }
        if (a2 > 0)
            if (Op* o = f.add(OpKind::Quad, 2)) {
                o->layer = kZsFrame;
                o->src = kScreen;
                o->a = a2;
            }
    }
    if (form == ZmWakeForm::GroundOnly)
        return;
    Rect bands[7];
    zm_wake_bands(bands);
    for (int b = 0; b < 7; b++) {
        int a = zm_wake_leg(b, e);
        if (a <= 0 || bands[b].empty())
            continue;
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(10 + b))) {
            o->layer = kZsNp;
            o->src = bands[b];
            o->xf = zm_wake_xf(b, e);
            o->a = a;
            o->part = true;
            o->join = b == 2;
        }
    }
}

inline void zm_t16_parts(Rect* out)
{
    constexpr int n = 9;
    fx title_top = tok::npTitleY - fx_mul(tok::capHeight, tok::type_npViewTitle_size);
    int ap = text_px(tok::type_npArtist_size), lp = text_px(tok::type_npAlbum_size);
    int ay = px(tok::npArtTop), side = std_px(tok::npArt), bar0 = ay + side + px(tok::npBarGap);
    int e[n + 1] = {0,
                    px(tok::npArtistY) - ap * 4 / 5,
                    (px(tok::npArtistY) + ap / 5 + px(tok::npAlbumY) - lp * 4 / 5 + 1) / 2,
                    ay,
                    bar0,
                    bar0 + px(tok::npBarHeight),
                    px((tok::npProgressY + tok::npTimeBaseline + title_top) / 2),
                    px(tok::npTitleY + tok::npNextDrop / 3),
                    px(tok::npRingY - tok::npRing / 2 - tok::npRingStroke),
                    kPortraitH};
    for (int i = 1; i <= n; i++)
        e[i] = std::min(std::max(e[i], e[i - 1]), kPortraitH);
    int tx = px(tok::npArtX) + side / 2, rx = px((tok::npRingCx0 + tok::npRingCx1) / 2);
    auto row = [&](int i) { return Rect{0, e[i], kPortraitW, e[i + 1]}; };
    out[0] = row(1);
    out[1] = row(2);
    out[2] = row(3);
    out[3] = row(4);
    out[4] = {0, e[5], tx, e[6]};
    out[5] = {tx, e[5], kPortraitW, e[6]};
    out[6] = {0, e[8], rx, e[9]};
    out[7] = {rx, e[8], kPortraitW, e[9]};
}

inline fx zm_t16_scale(int64_t e)
{
    int d = zm_ms(tok::motion_saverFade);
    fx k = d > 0 ? (fx)(std::clamp<int64_t>(e, 0, d) * kOne / d) : kOne;
    return kOne + fx_mul(tok::motion_saverZoom - kOne, k);
}

inline fx zm_t16_page(int64_t e)
{
    int d = zm_ms(tok::motion_saverFade);
    int64_t p = e + zm_ms(tok::motion_npT16PageLead);
    fx k = d > 0 ? (fx)(std::clamp<int64_t>(p, 0, d) * kOne / d) : kOne;
    return kOne + fx_mul(tok::motion_npT16PageZoom - kOne, k);
}

inline int zm_t16_fade(int64_t e, int32_t dur)
{
    int d = zm_ms(dur);
    return d > 0 ? 256 - (int)std::clamp<int64_t>(e * 256 / d, 0, 256) : e > 0 ? 0 : 256;
}

inline void zm_t16_ops(Frame& f, int64_t e, bool ground, bool parts, Rect ring, bool blur = true,
                       bool art_only = false)
{
    f.reset(tok::color_bg, "zm t16", 0, 0,
            kFrameFull | (board::kGround5 && e < zm_ms(tok::motion_saverFade) ? kFrameFive : 0));
    f.damage = kScreen;
    int content = zm_t16_fade(e, tok::motion_saverFade), rings = zm_t16_fade(e, tok::motion_saverFadeRings);
    if (ground && !blur)
        if (Op* o = f.add(OpKind::Quad, 1)) {
            o->layer = kZsGround;
            o->src = kScreen;
        }
    if (ground && blur) {
        if (Op* o = f.add(OpKind::Quad, 1)) {
            o->layer = kZsGround;
            o->src = o->bounds = kScreen;
        }
        if (256 - content > 0)
            if (Op* o = f.add(OpKind::Quad, 2)) {
                o->layer = kZsFrame;
                o->src = o->bounds = kScreen;
                o->a = 256 - content;
            }
    }
    if (!parts)
        return;
    fx lead = zm_t16_page(e);
    int ay0 = px(tok::npArtTop), side = std_px(tok::npArt);
    fx ax = fx_int(px(tok::npArtX) + px(tok::npArtX) + side) / 2, ay = fx_int(ay0 + ay0 + side) / 2;
    Xform art = zm_zoom_about(zm_t16_scale(e), fx_int(kPortraitW / 2), ay);
    Xform page = zm_zoom_about(lead, ax, ay + to_px(tok::npT16PageDrop));
    if (content > 0 && !ring.empty() && !art_only)
        if (Op* o = f.add(OpKind::Quad, 3)) {
            o->layer = kZsRing;
            o->src = ring;
            o->xf = zm_zoom_about(lead, to_px(tok::npT16BackX), to_px(tok::npT16BackY));
            o->rgb = 0xFFFFFF;
            o->a = content;
            o->rest = lead == kOne && content >= 256;
        }
    Rect rs[8];
    zm_t16_parts(rs);
    for (int i = 0; i < 8; i++) {
        int a = i >= 6 ? rings : content;
        if (a <= 0 || rs[i].empty() || (art_only && i != 2))
            continue;
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(10 + i))) {
            o->layer = kZsNp;
            o->src = rs[i];
            o->xf = i == 2 || i == 3 ? art : page;
            o->a = a;
            o->part = true;
            o->join = true;
        }
    }
}

struct ZmRaster {
    int px = 0, w = 0, h = 0, pen = 0, base = 0;
    std::vector<uint8_t> cov;
    MipLevel l1;
    MipBlocks b0;
    Layer color{0, 0};
    MipLayer layer;
};

inline void zm_raster_mip(ZmRaster& r)
{
    Rect area{0, 0, r.w, r.h};
    if constexpr (board::kWordColor) {
        r.color = Layer(r.w, r.h);
        Canvas c(r.color);
        c.ground(area, tok::color_bg);
        c.coverage(r.cov.data(), r.w, r.h, 0, 0, 0xFFFFFF, 256);
        mip_build(r.color.surface(), r.color.mask.data(), area, tok::key_layer, r.l1);
        mip_blocks(r.color.surface(), r.color.mask.data(), area, tok::key_layer, area, r.b0);
        r.layer = {mip_view(r.color.surface(), r.color.mask.data(), area, tok::key_layer, &r.b0), mip_view(r.l1)};
    } else {
        mip_build(r.cov.data(), (size_t)r.w, area, 0xFFFFFF, r.l1);
        mip_blocks(r.cov.data(), (size_t)r.w, area, area, r.b0);
        r.layer = {mip_cover(r.cov.data(), (size_t)r.w, area, 0xFFFFFF, &r.b0), mip_view(r.l1)};
    }
}

inline void zm_raster_cov(ZmRaster& r, int size_px, const uint8_t* cov, int w, int h, int x0, int y0)
{
    r.px = size_px;
    r.w = w + 2;
    r.h = h + 2;
    r.pen = -x0 + 1;
    r.base = -y0 + 1;
    r.cov.assign((size_t)r.w * r.h, 0);
    for (int y = 0; y < h; y++)
        std::copy_n(cov + (size_t)y * w, w, r.cov.data() + (size_t)(y + 1) * r.w + 1);
    zm_raster_mip(r);
}

inline void zm_raster_box(ZmRaster& r, int size_px, int chars)
{
    int w = std::max(4, size_px * chars * 11 / 20), h = std::max(4, size_px * 3 / 4);
    std::vector<uint8_t> ink = zm_ink(w, h);
    zm_raster_cov(r, size_px, ink.data(), w, h, 0, -h * 4 / 5);
}

struct ZmWordSet {
    ZmRaster r[2];
    uint16_t slot = 0;
};

inline Sample zm_word_sample()
{
    return std::strcmp(tok::motion_wordSample, "linear") == 0 ? Sample::Linear : Sample::Nearest;
}

inline bool zm_sprite(Frame& f, uint16_t op, const ZmWordSet& w, fx s, fx x, fx y, int a, int bottom)
{
    int k = s >= kOne / 4 || w.r[1].px == w.r[0].px ? 0 : 1;
    const ZmRaster& r = w.r[k];
    if (r.w <= 0 || r.h <= 0 || r.px <= 0)
        return false;
    Op* o = f.add(OpKind::Quad, op);
    if (!o)
        return false;
    fx rs = k ? fx_div(fx_mul(s, fx_int(w.r[0].px)), fx_int(r.px)) : s;
    Projection pr;
    pr.scale = std::max(rs, (fx)1);
    pr.x = x - fx_mul(fx_int(r.pen), pr.scale);
    pr.y = y - fx_mul(fx_int(r.base), pr.scale);
    o->layer = (uint16_t)(w.slot + k);
    o->src = Rect{0, 0, r.w, r.h};
    o->xf = Xform::of(pr);
    o->a = a;
    o->clip = Rect{0, 0, kPortraitW, std::clamp(bottom, 0, kPortraitH)};
    o->sample = zm_word_sample();
    o->level = mip_pick(o->src, pr, kMipSwitch);
    return true;
}

inline void zm_place(Op* o, fx s, fx tx, fx ty)
{
    o->xf.scale = s;
    o->xf.x = tx;
    o->xf.y = ty;
    if (s == kOne) {
        o->xf.x = fx_int(fx_round(o->xf.x));
        o->xf.y = fx_int(fx_round(o->xf.y));
    } else {
        o->part = true;
    }
}

inline void zm_band_ops(Frame& f, uint16_t op, uint16_t layer, int n, const int* y, int x1, fx s, fx tx, fx ty, int a)
{
    for (int i = 0; i < n; i++)
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(op + i))) {
            o->layer = layer;
            o->src = Rect{0, y[i], x1, y[i + 1]};
            o->a = a;
            o->sample = s == kOne ? Sample::Nearest : Sample::Linear;
            zm_place(o, s, tx, ty);
        }
}

inline fx zm_word_progress(fx v, fx from, fx to)
{
    return to != from ? std::clamp(fx_div(v - from, to - from), (fx)0, kOne) : kOne;
}

inline constexpr ZmKey kZmT2Scale[] = {
    {17, zm_fx(0.476)}, {50, zm_fx(0.548)}, {67, zm_fx(0.599)}, {83, zm_fx(0.646)}, {100, zm_fx(0.686)},
    {117, zm_fx(0.724)}, {133, zm_fx(0.762)}, {150, zm_fx(0.791)}, {167, zm_fx(0.823)}, {183, zm_fx(0.845)},
    {200, zm_fx(0.867)}, {233, zm_fx(0.910)}, {267, zm_fx(0.940)}, {300, zm_fx(0.965)}, {333, zm_fx(0.982)},
    {367, zm_fx(0.994)}, {383, zm_fx(0.997)}, {400, zm_fx(1.0)}};
inline constexpr ZmKey kZmT2Base[] = {{0, 0},              {17, zm_fx(0.158)},  {33, zm_fx(0.172)},  {50, zm_fx(0.219)},
                               {67, zm_fx(0.264)},  {83, zm_fx(0.314)},  {100, zm_fx(0.360)}, {117, zm_fx(0.408)},
                               {133, zm_fx(0.458)}, {150, zm_fx(0.503)}, {167, zm_fx(0.553)}, {183, zm_fx(0.597)},
                               {200, zm_fx(0.640)}, {233, zm_fx(0.726)}, {267, zm_fx(0.800)}, {300, zm_fx(0.868)},
                               {333, zm_fx(0.922)}, {367, zm_fx(0.963)}, {383, zm_fx(0.978)}, {400, zm_fx(0.989)},
                               {417, zm_fx(0.997)}, {434, zm_fx(1.0)}};
inline constexpr ZmKey kZmT2Face[] = {{0, zm_fx(1.0)}, {83, 0}};
inline constexpr ZmKey kZmT2PivS[] = {{233, zm_fx(0.48)},  {250, zm_fx(0.556)}, {267, zm_fx(0.627)}, {283, zm_fx(0.69)},
                               {300, zm_fx(0.754)}, {317, zm_fx(0.805)}, {333, zm_fx(0.849)}, {367, zm_fx(0.891)},
                               {383, zm_fx(0.93)},  {400, zm_fx(0.955)}, {417, zm_fx(0.98)},  {434, zm_fx(0.994)},
                               {450, zm_fx(1.0)}};
inline constexpr ZmKey kZmT2PivA[] = {{233, zm_fx(0.10)}, {250, zm_fx(0.18)}, {267, zm_fx(0.29)}, {283, zm_fx(0.40)},
                               {300, zm_fx(0.54)}, {317, zm_fx(0.61)}, {333, zm_fx(0.68)}, {367, zm_fx(0.76)},
                               {383, zm_fx(0.79)}, {400, zm_fx(0.85)}, {434, zm_fx(0.87)}, {450, zm_fx(0.96)},
                               {467, zm_fx(0.99)}, {483, zm_fx(1.0)}};
inline constexpr ZmKey kZmT2PivX[] = {{233, zm_fx(-33.5)}, {250, zm_fx(-22.6)}, {267, zm_fx(-14.4)}, {283, zm_fx(-8.6)},
                               {300, zm_fx(-3.9)},  {317, zm_fx(-1.3)},  {333, zm_fx(-0.3)},  {367, 0}};
inline constexpr int kZmT2RowsInk = 17, kZmTail = 17, kZmFrameMs = 16;

struct ZmT2Pose {
    fx ca = 0, cs = kOne, cx = 0, pa = 0, ps = kOne, pvx = 0, ws = kOne, wx = 0, wy = 0, wa = 0, face = 0;
};

struct ZmT2 {
    int bands = 0, band_y[13] = {}, bar_x = kPortraitW, tail_y = 0, tail_h = 0, hold = 0;
    int pivrow_y = 0, pivrow_w = 0, pivrow_h = 0;
    Rect home, chrome;
    fx xa = 0, ya = 0, rows_dx = 0, look = kOne, hext = 0, ppx = 0, ppy = 0;
    fx s0 = kOne, x0 = 0, x1 = 0, y0 = 0, y1 = 0;
    bool pivrow = true, ground = true, tail = true;
    const ZmWordSet* word = nullptr;
    const ZmWordSet* zoom = nullptr;
};

inline ZmT2Pose zm_t2_pose(const ZmT2& g, int64_t e)
{
    ZmT2Pose p;
    int rl = zm_ms(tok::motion_rowsT2);
    int64_t c = e - g.hold;
    p.cs = zm_leg(tok::motion_rowsDy, kOne, 0, rl, Curve::PowOut15, c);
    p.cx = zm_leg(g.rows_dx, 0, 0, rl, Curve::PowOut15, c);
    p.ca = c < kZmT2RowsInk ? 0
                            : zm_leg(tok::motion_rowsT2Alpha, kOne, kZmT2RowsInk, zm_ms(tok::motion_rowsT2Fade),
                                     Curve::Linear, c);
    p.ps = zm_keys(kZmT2PivS, e);
    p.pa = e < kZmT2PivA[0].t ? 0 : zm_keys(kZmT2PivA, e);
    p.pvx = zm_keys(kZmT2PivX, e, 0, ppu());
    p.ws = e < kZmT2Scale[0].t ? zm_leg(g.s0, kZmT2Scale[0].v, 0, kZmT2Scale[0].t, Curve::Linear, e)
                               : zm_keys(kZmT2Scale, e);
    int bd = zm_ms(tok::motion_t2BaseDelay), bl = zm_ms(tok::motion_t2Base);
    p.wx = zm_leg(g.x0, g.x1, bd, bl, Curve::EaseOut, e);
    p.wy = fx_lerp(g.y0, g.y1, zm_keys(kZmT2Base, e));
    p.face = zm_keys(kZmT2Face, e);
    p.wa = e >= std::max(zm_ms(tok::motion_t2Word), bd + bl) ? 0 : kOne;
    return p;
}

inline void zm_t2_ops(Frame& f, const ZmT2& g, int64_t e, bool bands_only)
{
    f.reset(tok::color_bg, "zm t2", 0, 0, kFrameFull);
    ZmT2Pose p = zm_t2_pose(g, e);
    int ag = alpha256(p.ca);
    if (!bands_only && g.ground && ag > 0)
        if (Op* o = f.add(OpKind::Strip, 1)) {
            o->layer = kZsStrip;
            o->src = kScreen;
            o->a = ag;
        }
    if (!bands_only)
        if (Op* o = f.add(OpKind::Paint, 2))
            o->src = o->bounds = g.home;
    fx rx = fx_int(fx_round(p.cx)) + fx_mul(kOne - p.cs, g.xa), ry = fx_mul(kOne - p.cs, g.ya);
    if (p.ca > 0 && g.bands > 0) {
        int a = alpha256(p.ca);
        zm_band_ops(f, 10, kZsArrive, g.bands, g.band_y, g.bar_x, p.cs, rx, ry, a);
        if (g.tail && g.tail_h > 0 && p.cs != kOne)
            if (Op* o = f.add(OpKind::Quad, 30)) {
                o->layer = kZsTail;
                o->src = Rect{0, g.tail_y, g.bar_x, g.tail_y + g.tail_h};
                o->a = a;
                o->clip = Rect{0, 0, kPortraitW, g.tail_y};
                o->sample = Sample::Linear;
                zm_place(o, p.cs, rx, ry);
            }
        if (g.bar_x < kPortraitW)
            if (Op* o = f.add(OpKind::Quad, 31)) {
                o->layer = kZsArrive;
                o->src = Rect{g.bar_x, g.band_y[0], kPortraitW, g.band_y[g.bands]};
                o->a = a;
                zm_place(o, kOne, 0, 0);
            }
    }
    if (bands_only)
        return;
    if (g.pivrow && p.pa > 0)
        if (Op* o = f.add(OpKind::Quad, 32)) {
            o->layer = kZsPivRow;
            o->src = Rect{0, g.pivrow_y, g.pivrow_w, g.pivrow_y + g.pivrow_h};
            o->a = alpha256(p.pa);
            zm_place(o, p.ps, g.ppx - fx_mul(g.ppx, p.ps) + p.pvx, g.ppy - fx_mul(g.ppy, p.ps));
        }
    if (Op* o = f.add(OpKind::Paint, 33)) {
        o->src = kScreen;
        o->bounds = g.chrome;
    }
    if (p.wa <= 0 || !g.word)
        return;
    fx wp = std::min(zm_word_progress(p.ws, g.s0, kOne), zm_word_progress(p.wy, g.y0, g.y1));
    fx wa = g.look;
    int bottom = fx_round(fx_lerp(fx_int(kPortraitH), p.wy + fx_mul(g.hext, p.ws), wp));
    fx face = g.zoom ? p.face : 0, fa = fx_mul(wa, face);
    bool faced = face > 0 && g.s0 > 0 &&
                 zm_sprite(f, 40, *g.zoom, fx_div(p.ws, g.s0), p.wx, p.wy, alpha256(fa), bottom);
    fx wl = !faced ? wa : face >= kOne ? 0 : fx_div(fx_mul(wa, kOne - face), kOne - fa);
    if (!faced || wl > 0)
        zm_sprite(f, 41, *g.word, p.ws, p.wx, p.wy, alpha256(wl), bottom);
}

inline constexpr ZmKey kZmT3List[] = {{0, zm_fx(1.0)}, {117, zm_fx(1.11)}, {200, zm_fx(1.19)}};
inline constexpr ZmKey kZmT3ListA[] = {{0, zm_fx(1.0)},   {33, zm_fx(0.94)},  {83, zm_fx(0.65)},
                                {150, zm_fx(0.35)}, {200, zm_fx(0.14)}, {233, 0}};
inline constexpr ZmKey kZmT3PivHeader[] = {{0, zm_fx(1.0)}, {17, zm_fx(1.07)}, {33, zm_fx(1.15)}, {50, zm_fx(1.25)},
                                    {67, zm_fx(1.37)}};
inline constexpr ZmKey kZmT3PivHeaderA[] = {{0, zm_fx(1.0)},   {17, zm_fx(0.86)}, {33, zm_fx(0.66)},  {50, zm_fx(0.52)},
                                     {67, zm_fx(0.45)}, {83, zm_fx(0.20)}, {100, zm_fx(0.10)}, {117, 0}};
inline constexpr ZmKey kZmT3PivRow[] = {{267, zm_fx(0.63)},  {283, zm_fx(0.68)},  {300, zm_fx(0.75)},
                                 {317, zm_fx(0.82)},  {333, zm_fx(0.876)}, {350, zm_fx(0.924)},
                                 {367, zm_fx(0.959)}, {383, zm_fx(0.979)}, {400, zm_fx(1.0)}};
inline constexpr ZmKey kZmT3Thumb[] = {
    {33, 0}, {100, zm_fx(0.4306)}, {200, zm_fx(0.7222)}, {300, zm_fx(0.9167)}, {383, zm_fx(1.0)}};
inline constexpr ZmKey kZmT4PivLeave[] = {{0, zm_fx(1.0)},   {17, zm_fx(0.97)},  {33, zm_fx(0.87)},  {50, zm_fx(0.68)},
                                   {67, zm_fx(0.60)},  {83, zm_fx(0.48)},  {100, zm_fx(0.35)}, {117, zm_fx(0.23)},
                                   {133, zm_fx(0.15)}, {150, zm_fx(0.09)}, {167, zm_fx(0.06)}, {183, zm_fx(0.05)},
                                   {200, 0}};
inline constexpr ZmKey kZmT4PivWordA[] = {{0, zm_fx(1.0)},   {17, zm_fx(0.97)},  {33, zm_fx(0.87)},  {50, zm_fx(0.68)},
                                   {67, zm_fx(0.60)},  {83, zm_fx(0.48)},  {100, zm_fx(0.35)}, {117, zm_fx(0.23)},
                                   {133, zm_fx(0.15)}, {150, zm_fx(0.09)}, {167, zm_fx(0.06)}, {183, 0}};
inline constexpr ZmKey kZmT4PivPivotsA[] = {{17, zm_fx(1.0)},  {33, zm_fx(0.63)},  {50, zm_fx(0.55)}, {67, zm_fx(0.43)},
                                     {83, zm_fx(0.26)}, {100, zm_fx(0.15)}, {117, 0}};
inline constexpr ZmKey kZmT4PivZoomA[] = {
    {183, zm_fx(0.25)}, {200, zm_fx(0.34)}, {217, zm_fx(0.43)}, {233, zm_fx(0.53)}, {250, zm_fx(0.65)},
    {267, zm_fx(0.76)}, {283, zm_fx(0.92)}, {300, zm_fx(1.0)}};
inline constexpr ZmKey kZmT4PivRows[] = {{333, zm_fx(0.16)}, {350, zm_fx(0.30)}, {367, zm_fx(0.41)}, {383, zm_fx(0.54)},
                                  {400, zm_fx(0.67)}, {417, zm_fx(0.77)}, {433, zm_fx(0.83)}, {450, zm_fx(0.88)},
                                  {467, zm_fx(0.92)}, {483, zm_fx(0.95)}, {500, zm_fx(0.99)}, {516, zm_fx(1.0)}};
inline constexpr int kZmT3PivRowIn = 267, kZmT3PivRowLand = 400, kZmT3PivContent = 400, kZmT3PivRiseEnd = 100;
inline constexpr int kZmT4PivWordOut = 183, kZmT4PivZoomIn = 183, kZmT4PivHeader = 300, kZmT4PivPivotsMove = 50;
inline constexpr fx kZmT3PivRowA0 = zm_fx(0.20), kZmT3PivRowX = zm_fx(0.59), kZmT3PivRowY = zm_fx(0.46);
inline constexpr fx kZmT3PivHeaderX = zm_fx(0.38), kZmT3PivRise = zm_fx(-74.1), kZmT4PivZoomX = zm_fx(0.4);
inline constexpr fx kZmT4PivPivotsDx = zm_fx(19.9), kZmT4PivPivotsDy = zm_fx(26.5);

struct ZmPivot {
    fx tap_x = 0, tap_y = 0, ox = 0, oy = 0, hext = 0;
    fx s0 = kOne, s1 = kOne, x0 = 0, x1 = 0, y0 = 0, y1 = 0, word_look = kOne, head_look = kOne;
    fx leave_pen = 0, leave_base = 0, zoom_pen = 0, zoom_base = 0;
    fx tile_s0 = kOne, tile_s1 = kOne, tile_x0 = 0, tile_x1 = 0, tile_y0 = 0, tile_y1 = 0;
    Rect line, leave_chrome, chrome;
    int pivrow_y = 0, pivrow_w = 0, pivrow_h = 0, tile_w = 0, tile_h = 0;
    bool gradient = true, header_end = true, pivrow = true, tile = false;
    const ZmWordSet* word = nullptr;
    const ZmWordSet* leave_word = nullptr;
    const ZmWordSet* zoom = nullptr;
};

inline void zm_pivot_word(Frame& f, const ZmPivot& g, int64_t e, int len, fx a)
{
    if (!g.word || a <= 0)
        return;
    int d = zm_ms(tok::motion_t4mDelay);
    fx s = zm_leg(g.s0, g.s1, d, len, Curve::CubicOut, e), x = zm_leg(g.x0, g.x1, d, len, Curve::CubicOut, e);
    fx y = zm_leg(g.y0, g.y1, d, len, Curve::CubicOut, e), p = zm_word_progress(s, g.s0, g.s1);
    int bottom = fx_round(fx_lerp(fx_int(kPortraitH), y + fx_mul(g.hext, s), g.header_end ? p : kOne - p));
    int wa = alpha256(fx_mul(g.word_look, a));
    if (wa > 0)
        zm_sprite(f, 41, *g.word, s, x, y, wa, bottom);
}

inline void zm_t3_push_ops(Frame& f, const ZmPivot& g, int64_t e, bool leave_only)
{
    f.reset(tok::color_bg, "zm t3", 0, 0, kFrameFull);
    int lg = g.gradient ? alpha256(zm_leg(kOne, 0, 0, zm_ms(tok::motion_leave), Curve::Linear, e)) : 0;
    if (lg > 0)
        if (Op* o = f.add(OpKind::Strip, 1)) {
            o->layer = kZsStrip;
            o->src = kScreen;
            o->a = lg;
        }
    fx la = zm_keys(kZmT3ListA, e), ls = zm_keys(kZmT3List, e);
    if (la > 0)
        if (Op* o = f.add(OpKind::Quad, 3)) {
            o->layer = kZsLeave;
            o->src = kScreen;
            o->a = alpha256(la);
            zm_place(o, ls, g.tap_x - fx_mul(g.tap_x, ls), g.tap_y - fx_mul(g.tap_y, ls));
        }
    if (leave_only)
        return;
    if (Op* o = f.add(OpKind::Paint, 4))
        o->src = o->bounds = g.leave_chrome;
    if (g.tile && g.tile_w > 0)
        if (Op* o = f.add(OpKind::Quad, 9)) {
            fx k = zm_keys(kZmT3Thumb, e), side = g.tile_s0 + fx_mul(g.tile_s1 - g.tile_s0, k);
            fx cx = g.tile_x0 + fx_mul(g.tile_x1 - g.tile_x0, k), cy = g.tile_y0 + fx_mul(g.tile_y1 - g.tile_y0, k);
            o->layer = kZsTile;
            o->src = Rect{0, 0, g.tile_w, g.tile_h};
            o->xf.scale = fx_div(side, fx_int(g.tile_w));
            o->xf.x = cx - side / 2;
            o->xf.y = cy - side / 2;
        }
    fx pva = !g.pivrow || e < kZmT3PivRowIn
                 ? 0
                 : zm_leg(kZmT3PivRowA0, kOne, kZmT3PivRowIn, kZmT3PivRowLand - kZmT3PivRowIn, Curve::Linear, e);
    if (e >= kZmT3PivContent)
        if (Op* o = f.add(OpKind::Quad, 5)) {
            bool cut = pva > 0 && !g.line.empty();
            o->layer = kZsArrive;
            o->src = cut ? Rect{0, g.line.y1, kPortraitW, kPortraitH} : kScreen;
            zm_place(o, kOne, 0, 0);
        }
    if (pva > 0)
        if (Op* o = f.add(OpKind::Quad, 6)) {
            fx s = zm_keys(kZmT3PivRow, e), ox = fx_mul(kZmT3PivRowX, fx_int(kPortraitW)),
               oy = fx_mul(kZmT3PivRowY, fx_int(kPortraitH));
            o->layer = kZsPivRow;
            o->src = Rect{0, g.pivrow_y, g.pivrow_w, g.pivrow_y + g.pivrow_h};
            o->a = alpha256(pva);
            zm_place(o, s, ox - fx_mul(ox, s), oy - fx_mul(oy, s));
        }
    if (Op* o = f.add(OpKind::Paint, 7)) {
        o->src = kScreen;
        o->bounds = g.chrome;
    }
    int len = zm_ms(tok::motion_morphPush);
    if (e < zm_ms(tok::motion_t4mDelay) + len)
        zm_pivot_word(f, g, e, len, kOne);
    fx lwa = zm_keys(kZmT3PivHeaderA, e);
    if (g.leave_word && lwa > 0) {
        fx s = zm_keys(kZmT3PivHeader, e), wpx = fx_mul(kZmT3PivHeaderX, fx_int(kPortraitW)), wpy = g.leave_base;
        fx ly = zm_leg(0, fx_mul(kZmT3PivRise, ppu()), 0, kZmT3PivRiseEnd, Curve::Linear, e);
        fx x = wpx + fx_mul(g.leave_pen - wpx, s), y = wpy + fx_mul(g.leave_base - wpy, s) + ly;
        zm_sprite(f, 42, *g.leave_word, s, x, y, alpha256(fx_mul(g.head_look, lwa)), fx_round(y + fx_mul(g.hext, s)));
    }
}

inline void zm_t4_pop_ops(Frame& f, const ZmPivot& g, int64_t e, bool leave_only)
{
    f.reset(tok::color_bg, "zm t4", 0, 0, kFrameFull);
    int ag = g.gradient ? alpha256(zm_leg(0, kOne, zm_ms(tok::motion_groundDelay), zm_ms(tok::motion_ground),
                                        Curve::Linear, e))
                      : 0;
    if (ag > 0)
        if (Op* o = f.add(OpKind::Strip, 2)) {
            o->layer = kZsStrip;
            o->src = kScreen;
            o->a = ag;
        }
    fx la = zm_keys(kZmT4PivLeave, e);
    if (la > 0)
        if (Op* o = f.add(OpKind::Quad, 3)) {
            o->layer = kZsLeave;
            o->src = g.line.empty() ? kScreen : Rect{0, g.line.y1, kPortraitW, kPortraitH};
            o->a = alpha256(la);
            zm_place(o, kOne, 0, 0);
        }
    fx lpa = g.line.empty() ? 0 : e < kZmT4PivPivotsA[0].t ? kOne : zm_keys(kZmT4PivPivotsA, e);
    if (lpa > 0)
        if (Op* o = f.add(OpKind::Quad, 8)) {
            fx dx = zm_leg(0, fx_mul(kZmT4PivPivotsDx, ppu()), 0, kZmT4PivPivotsMove, Curve::EaseOut, e);
            fx dy = zm_leg(0, fx_mul(kZmT4PivPivotsDy, ppu()), 0, kZmT4PivPivotsMove, Curve::EaseOut, e);
            o->layer = kZsLeave;
            o->src = g.line;
            o->a = alpha256(lpa);
            zm_place(o, kOne, fx_int(fx_round(dx)), fx_int(fx_round(dy)));
        }
    if (leave_only)
        return;
    if (Op* o = f.add(OpKind::Paint, 4))
        o->src = o->bounds = g.leave_chrome;
    fx ca = e < kZmT4PivRows[0].t ? 0 : zm_keys(kZmT4PivRows, e);
    if (ca > 0)
        if (Op* o = f.add(OpKind::Quad, 5)) {
            o->layer = kZsArrive;
            o->src = kScreen;
            o->a = alpha256(ca);
            zm_place(o, kOne, 0, 0);
        }
    if (Op* o = f.add(OpKind::Paint, 7)) {
        o->src = kScreen;
        o->bounds = g.chrome;
    }
    if (e < kZmT4PivWordOut)
        zm_pivot_word(f, g, e, zm_ms(tok::motion_morphPop), zm_keys(kZmT4PivWordA, e));
    fx za = e < kZmT4PivZoomIn ? 0 : zm_keys(kZmT4PivZoomA, e);
    if (g.zoom && za > 0 && e < kZmT4PivHeader) {
        fx s = zm_leg(tok::motion_headerZoom, kOne, kZmT4PivZoomIn, kZmT4PivHeader - kZmT4PivZoomIn, Curve::EaseOut, e);
        fx zpx = fx_mul(kZmT4PivZoomX, fx_int(kPortraitW)), zpy = g.zoom_base;
        fx y = zpy + fx_mul(g.zoom_base - zpy, s);
        zm_sprite(f, 43, *g.zoom, s, zpx + fx_mul(g.zoom_pen - zpx, s), y, alpha256(fx_mul(g.head_look, za)),
                  fx_round(y + fx_mul(g.hext, s)));
    }
}

inline fx zm_header_ext() { return fx_int(std_px(tok::pivotTop) - std_px(tok::page_headerBaseline)); }

inline int zm_header_px() { return std::max(1, std_text_px(tok::type_pageHeader_size)); }

inline void zm_t2_tail(ZmT2& g)
{
    int top = px(tok::page_contentTop), hb = g.band_y[g.bands];
    fx lift = fx_int(hb) - g.ya, extra = fx_mul(lift, fx_div(kOne - tok::motion_rowsDy, tok::motion_rowsDy));
    g.tail_y = hb;
    g.tail_h = lift > 0 ? std::min((extra + kOne - 1) / kOne + 2, hb - top) : 0;
}

inline void zm_t2_settings(ZmT2& g)
{
    int top = px(tok::page_contentTop), ip = text_px(tok::type_homeItem_size);
    g.bands = zm_rows_of(top, std::max(4, px(tok::settingsPitch)), kPortraitH, g.band_y, 12);
    g.bar_x = std::clamp(px(tok::canvasW - tok::scrollbar_width), 0, kPortraitW);
    g.xa = to_px(tok::hubEdge);
    g.ya = fx_int(kPortraitH) - to_px(tok::motion_rowsYa);
    g.rows_dx = to_px(tok::motion_rowsDx);
    g.look = tok::page_settingsHeaderAlpha;
    g.hext = zm_header_ext();
    g.ppx = to_px(tok::motion_t2PivotX);
    g.ppy = to_px(tok::motion_t2PivotY);
    g.x0 = to_px(tok::homeTextX);
    g.y0 = fx_int(px(tok::homeFirstBaseline + 5 * tok::homePitch));
    g.x1 = to_px(tok::page_settingsHeaderX);
    g.y1 = fx_int(std_px(tok::page_headerBaseline));
    g.s0 = fx_div(fx_int(ip), fx_int(zm_header_px()));
    g.hold = (std::max(1, tok::motion_slicesSettings >> kFxBits) + 1) * kZmFrameMs - kZmTail;
    zm_t2_tail(g);
    g.pivrow_y = px(tok::pivotTop);
    g.pivrow_h = std::max(1, px(tok::page_pivotBaseline) - g.pivrow_y + text_px(tok::type_pivotActive_size) / 3);
    g.pivrow_w = kPortraitW;
    int reach = px(tok::pressGlowDilate) + px(tok::pressGlow), last = px(tok::homeFirstBaseline + 5 * tok::homePitch);
    g.home = Rect{0, px(tok::homeFirstBaseline) - ip, kPortraitW, last + ip / 2}.grow(reach).intersect(kScreen);
    g.chrome = Rect{0, 0, kPortraitW, g.pivrow_y + g.pivrow_h}.intersect(kScreen);
}

inline void zm_pivot_common(ZmPivot& g)
{
    g.tap_x = fx_int(kPortraitW / 2);
    g.tap_y = to_px(tok::page_contentTop + tok::rowHeight * 3 / 2);
    g.ox = fx_mul(tok::motion_contentX, fx_int(kPortraitW));
    g.oy = fx_mul(tok::motion_contentY, fx_int(kPortraitH));
    g.hext = zm_header_ext();
    g.head_look = g.word_look = tok::type_pageHeader_alpha;
    g.leave_pen = g.zoom_pen = to_px(tok::page_headerX);
    g.leave_base = g.zoom_base = fx_int(std_px(tok::page_headerBaseline));
    int name = px(tok::detailNameBaseline) + std::max(1, text_px(tok::type_detailName_size) / 4);
    g.line = Rect{0, px(tok::pivotTop), kPortraitW, name}.intersect(kScreen);
    g.pivrow_y = g.line.y0;
    g.pivrow_h = std::max(1, g.line.y1 - g.line.y0);
    g.pivrow_w = kPortraitW;
    g.leave_chrome = g.chrome = Rect{0, 0, kPortraitW, px(tok::pivotTop) + text_px(tok::type_pivotActive_size)};
}

inline void zm_pivot_push(ZmPivot& g)
{
    zm_pivot_common(g);
    fx sp = fx_div(fx_int(text_px(tok::type_pivotActive_size)), fx_int(zm_header_px()));
    g.s0 = sp;
    g.s1 = kOne;
    g.x0 = to_px(tok::hubEdge);
    g.x1 = to_px(tok::page_headerX);
    g.y0 = fx_int(px(tok::page_pivotBaseline));
    g.y1 = fx_int(std_px(tok::page_headerBaseline));
    g.header_end = true;
    int thumb = std::max(1, std_px(tok::rowThumb)), art = std::max(1, std_px(tok::tileL));
    g.tile = true;
    g.tile_w = g.tile_h = art;
    g.tile_s0 = fx_int(thumb);
    g.tile_s1 = fx_int(art);
    g.tile_x0 = to_px(tok::hubEdge) + fx_int(thumb) / 2;
    g.tile_y0 = g.tap_y;
    g.tile_x1 = to_px(tok::hubEdge) + fx_int(art) / 2;
    g.tile_y1 = fx_int(g.line.y1 + art / 2);
}

inline void zm_pivot_pop(ZmPivot& g)
{
    zm_pivot_common(g);
    fx sp = fx_div(fx_int(text_px(tok::type_pivotActive_size)), fx_int(zm_header_px()));
    g.s0 = kOne;
    g.s1 = sp;
    g.x0 = to_px(tok::page_headerX);
    g.x1 = to_px(tok::hubEdge);
    g.y0 = fx_int(std_px(tok::page_headerBaseline));
    g.y1 = fx_int(px(tok::page_pivotBaseline));
    g.header_end = false;
    g.pivrow = false;
    g.tile = false;
}

inline void zm_noise_image(Canvas& c, int x, int y, int w, int h, uint32_t seed)
{
    std::vector<uint32_t> rgb((size_t)std::max(1, w) * std::max(1, h));
    for (uint32_t& v : rgb) {
        seed = seed * 1664525u + 1013904223u;
        v = seed >> 8 & 0xFFFFFF;
    }
    c.blit(Image::from_portrait(rgb.data(), std::max(1, w), std::max(1, h)), x, y);
}

struct ZmMoveSet {
    ZmT2 t2;
    ZmPivot push, pop;
    Layer hub, detail, settings, pivrow, tail{1, 1}, tile{1, 1};
};

inline void zm_move_tail(ZmMoveSet& m)
{
    m.tail = Layer(kPortraitW, std::max(1, m.t2.tail_h));
    Canvas c(m.tail);
    c.ground(c.bound(), tok::color_bg);
    zm_list_rows(c, 0, std::max(4, px(tok::settingsPitch)), text_px(tok::page_rowTitle),
                 text_px(tok::type_listSecondary_size), 0);
}

inline void zm_t2_rows(ZmMoveSet& m, const int* y, int n)
{
    ZmT2& g = m.t2;
    g.bands = std::clamp(n, 1, 12);
    std::copy(y, y + g.bands + 1, g.band_y);
    zm_t2_tail(g);
    zm_move_tail(m);
}

inline void zm_detail_layer(Layer& l, int sub_px, int albums = INT_MAX)
{
    Canvas c(l);
    c.ground(kScreen, tok::color_bg);
    zm_text(c, px(tok::hubEdge), px(tok::detailNameBaseline), kPortraitW * 3 / 4, text_px(tok::type_detailName_size),
            0xFFFFFF, 256);
    int pitch = std::max(4, px(tok::detailRow)), side = std_px(tok::tileL), x = px(tok::hubEdge);
    int tx = px(tok::detailTextX), tp = text_px(tok::type_detailTitle_size), rp = px(tok::detailRing);
    Coverage ring;
    ring_coverage(rp, std::max(1, px(tok::homeRingStroke)), ring);
    for (int y = px(tok::detailRowsTop), k = 0; y < kPortraitH && k < albums; y += pitch, k++) {
        if (k > 0)
            c.fill(Rect{x, y, x + side, y + side}, 0x6A5A4A);
        int cx = x + side - px(tok::detailRingInset) - rp / 2, cy = y + px(tok::detailRingInset) + rp / 2;
        c.coverage(ring.rot.data(), ring.w, ring.h, cx - ring.w / 2, cy - ring.h / 2, 0xFFFFFF, 256);
        int base = y + px(tok::detailTitleDrop);
        zm_text(c, tx, base, (kPortraitW - tx) * 3 / 5, tp, 0xFFFFFF, 256);
        zm_text(c, tx, base + px(tok::detailTitlePitch + tok::detailSubPitch), (kPortraitW - tx) / 4, sub_px, 0xFFFFFF,
                153);
    }
}

inline void zm_move_set(ZmMoveSet& m)
{
    zm_t2_settings(m.t2);
    zm_pivot_push(m.push);
    zm_pivot_pop(m.pop);
    int top = px(tok::page_contentTop), lp = text_px(tok::type_listPrimary_size);
    int sp = text_px(tok::type_listSecondary_size), row = std::max(4, px(tok::rowHeight));
    int pitch = std::max(4, px(tok::settingsPitch)), title = text_px(tok::page_rowTitle);
    zm_list_layer(m.hub, top, row, lp, 0, std_px(tok::rowThumb));
    zm_detail_layer(m.detail, sp);
    zm_list_layer(m.settings, top, pitch, title, sp, 0);
    {
        Canvas c(m.pivrow);
        c.ground(kScreen, tok::color_bg);
        int pp = text_px(tok::type_pivotActive_size), x = px(tok::hubEdge);
        for (int k = 0; k < 3; k++)
            zm_text(c, x + k * kPortraitW / 3, px(tok::page_pivotBaseline), kPortraitW / 4, pp, 0xFFFFFF,
                    k ? alpha256(tok::type_pivotInactive_alpha) : 256);
    }
    zm_move_tail(m);
    m.tile = Layer(std::max(1, m.push.tile_w), std::max(1, m.push.tile_h));
    {
        Canvas c(m.tile);
        zm_noise_image(c, 0, 0, m.push.tile_w, m.push.tile_h, 0x7117E5);
    }
}

inline void zm_move_slots(ZmSceneSrc& src, ZmMoveSet& m, int scene)
{
    if (scene == 0) {
        src.put(kZsArrive, m.settings, LayerFmt::Masked);
        src.put(kZsTail, m.tail, LayerFmt::Masked, 0, m.t2.tail_y);
        src.put(kZsPivRow, m.pivrow, LayerFmt::Masked);
        return;
    }
    src.put(kZsLeave, scene == 1 ? m.hub : m.detail, LayerFmt::Masked);
    src.put(kZsArrive, scene == 1 ? m.detail : m.hub, LayerFmt::Masked);
    src.put(kZsPivRow, m.pivrow, LayerFmt::Masked);
    src.put(kZsTile, m.tile, LayerFmt::Masked);
}

inline void zm_word_slots(ZmSceneSrc& src, const ZmWordSet& w)
{
    for (int k = 0; k < 2; k++)
        src.put_mip((uint16_t)(w.slot + k), &w.r[k].layer);
}

inline void zm_word_boxes(ZmWordSet& w, uint16_t slot, int size_px, int chars)
{
    w.slot = slot;
    zm_raster_box(w.r[0], size_px, chars);
    zm_raster_box(w.r[1], std::max(1, size_px / 4), chars);
}

struct ZmOverSet {
    Layer page, panel, grid, deco{1, 1};
    Rect deco_at;
};

inline void zm_over_set(ZmOverSet& o)
{
    std::vector<uint32_t> grad;
    zm_grad(grad, true);
    {
        Canvas c(o.page);
        zm_page_ground(c, grad);
        zm_list_rows(c, px(tok::page_contentTop), std::max(4, px(tok::rowHeight)), text_px(tok::type_listPrimary_size),
                     text_px(tok::type_listSecondary_size), 0);
    }
    zm_pull_layer(o.panel);
    zm_grid_layer(o.grid);
    int side = px(tok::jumpPitch - tok::jumpGap), x = px(tok::jumpLeft), y = px(tok::jumpTop);
    int bw = std::max(1, px(tok::letterTileBorderFocused)), gp = std::max(4, px(tok::type_letterGlyph_size));
    o.deco_at = Rect{x, y, x + side, y + side}.grow(1).intersect(kScreen);
    int w = std::max(1, o.deco_at.x1 - o.deco_at.x0), h = std::max(1, o.deco_at.y1 - o.deco_at.y0);
    o.deco = Layer(w, h);
    Canvas c(o.deco);
    Rect all{0, 0, w, h};
    c.ground(all, tok::color_bg);
    c.frame_aa(Rect64::of(all, Zoom{}), Rect64::of(all.grow(-bw), Zoom{}), 0xFFFFFF, 256);
    std::vector<uint8_t> glyph = zm_ink(gp * 3 / 5, gp);
    int gy = h - px(tok::jumpLetterInsetBaseline) - gp * 3 / 4;
    c.coverage(glyph.data(), gp * 3 / 5, gp, px(tok::jumpLetterInsetX), gy, 0xFFFFFF, 256);
}

inline void zm_page_letters(Layer& page, const std::vector<Rect>& tiles)
{
    Canvas c(page);
    int bw = px(tok::letterTileBorder), ba = alpha256(tok::letterTileBorderAlpha);
    int gp = std::max(4, text_px(tok::type_letterGlyph_size));
    for (Rect t : tiles) {
        t = t.intersect(kScreen);
        if (t.empty())
            continue;
        c.fill(t, tok::color_bg);
        c.blend({t.x0, t.y0, t.x1, t.y0 + bw}, 0xFFFFFF, ba);
        c.blend({t.x0, t.y1 - bw, t.x1, t.y1}, 0xFFFFFF, ba);
        c.blend({t.x0, t.y0 + bw, t.x0 + bw, t.y1 - bw}, 0xFFFFFF, ba);
        c.blend({t.x1 - bw, t.y0 + bw, t.x1, t.y1 - bw}, 0xFFFFFF, ba);
        zm_text(c, t.x1 - px(tok::letterInsetX) - gp * 3 / 5, t.y1 - px(tok::letterInsetBaseline), gp * 3 / 5, gp,
                0xFFFFFF, 256);
    }
}

struct ZmGlow {
    int w = 0, h = 0, text_w = 0, text_h = 0, dilate = 0, grow = 0;
};

inline ZmGlow zm_glow_box()
{
    ZmGlow g;
    int p = text_px(tok::type_homeItem_size);
    g.dilate = px(tok::homeGlowDilate);
    g.grow = px(tok::homeGlow);
    g.text_w = p * 8 * 11 / 20 + 2;
    g.text_h = p * 6 / 5 + 2;
    g.w = g.text_w + 2 * g.dilate;
    g.h = g.text_h + 2 * g.dilate;
    return g;
}

inline int zm_pan_qa(fx t) { return alpha256(tok::qpPeekAlpha + fx_mul(kOne - tok::qpPeekAlpha, t)); }

inline int zm_pan_ma(fx t) { return alpha256(kOne + fx_mul(t, tok::motion_quickplayAlpha - kOne)); }

inline fx zm_pivot_alpha(int64_t e)
{
    int out = zm_ms(tok::motion_pivotOut), fade = zm_ms(tok::motion_pivotRowFade);
    if (e < out)
        return kOne - (fx)(e * kOne / out);
    int64_t k = e - out;
    return k >= fade ? kOne : (fx)(k * kOne / fade);
}

inline int zm_pivot_dx(int64_t e, int dir)
{
    int out = zm_ms(tok::motion_pivotOut);
    e = std::max<int64_t>(0, e);
    if (e < out)
        return fx_round(to_px(-dir * (fx)((int64_t)tok::motion_pivotPaneSpeed * e / 1000)));
    int rows = zm_ms(tok::motion_pivotRows);
    int64_t k = std::clamp<int64_t>(e - out, 0, rows);
    fx s = kOne - curve(Curve::EaseOut, (fx)(k * kOne / rows));
    return dir * fx_round(to_px(fx_mul(tok::motion_pivotRowInShift, s)));
}

}
