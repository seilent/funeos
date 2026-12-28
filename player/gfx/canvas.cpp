#include "canvas.h"

#include <algorithm>
#include <cstddef>

#include "../core/prof.h"
#include "../ui/tokens.h"
#include "kernels.h"
#include "pairs.h"

namespace fd {

namespace {

using CovWord = uint32_t __attribute__((may_alias));

template <class Full, class Part> inline void cov_runs(const uint8_t* c, int n, bool solid, Full&& full, Part&& part)
{
    int i = 0;
    for (; i < n && ((uintptr_t)(c + i) & 3); i++)
        part(i);
    while (i + 4 <= n) {
        uint32_t w = *(const CovWord*)(c + i);
        int at = i;
        i += 4;
        if (!w)
            continue;
        if (solid && w == 0xFFFFFFFF) {
            while (i + 4 <= n && *(const CovWord*)(c + i) == 0xFFFFFFFF)
                i += 4;
            full(at, i - at);
            continue;
        }
        for (int k = at; k < i; k++)
            part(k);
    }
    for (; i < n; i++)
        part(i);
}

}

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

int row_merge(const Rect* in, int n, Rect* out, int cap)
{
    Rect v[36];
    if (n > 36)
        return -1;
    int m = 0;
    for (int i = 0; i < n; i++)
        if (!in[i].empty())
            v[m++] = in[i];
    for (int i = 0; i < m;) {
        int j = i + 1;
        while (j < m && !(v[i].y0 < v[j].y1 && v[j].y0 < v[i].y1))
            j++;
        if (j == m) {
            i++;
            continue;
        }
        v[i] = v[i].unite(v[j]);
        std::copy(v + j + 1, v + m, v + j);
        m--;
        i = 0;
    }
    if (m > cap)
        return -1;
    std::copy(v, v + m, out);
    return m;
}

Rect mem_rect(Rect p) { return SurfaceT<X888, Rot>{}.mem_rect(p); }

void InkRecs::clear(Rect r)
{
    for (size_t i = 0; i < v.size();) {
        Rect& b = v[i].box;
        if (b.intersect(r).empty() || r.x0 > b.x0 || r.x1 < b.x1) {
            i++;
            continue;
        }
        if (r.y0 <= b.y0 && r.y1 >= b.y1) {
            v.erase(v.begin() + (ptrdiff_t)i);
            continue;
        }
        if (r.y0 <= b.y0)
            b.y0 = r.y1;
        else if (r.y1 >= b.y1)
            b.y1 = r.y0;
        i++;
    }
}

void InkRecs::add(Rect box, const InkRec& k)
{
    if (box.empty())
        return;
    if constexpr (kPageParts)
        if (k.line == kLineTop) {
            InkRec q = k;
            q.line = box.y0;
            add(box, q);
            return;
        }
    for (InkRec& o : v)
        if (o.same(k)) {
            o.box = o.box.unite(box);
            return;
        }
    v.push_back(k);
    v.back().box = box;
}

bool InkTints::solid(Rect r, uint32_t rgb)
{
    if (rgb == ink)
        return true;
    if (rgb != ground && !r.empty())
        v.push_back({r, rgb, true});
    return false;
}

void InkTints::tint(Rect r, uint32_t rgb)
{
    if (rgb == ink || r.empty())
        return;
    if (!v.empty()) {
        InkTint& b = v.back();
        if (!b.fill && b.rgb == rgb && b.r.y0 < r.y1 && r.y0 < b.r.y1) {
            b.r = b.r.unite(r);
            return;
        }
    }
    v.push_back({r, rgb, false});
}

template <class F, class L> bool CanvasT<F, L>::take(Rect r)
{
    if (only_ >= 0 && !(rec_on_ && (int)rec_.role == only_ && (only_parts_ & part_bit(rec_.part))))
        return false;
    if (recs_)
        recs_->add(r.intersect(clip_), rec_on_ ? rec_ : InkRec{});
    return true;
}

template <class F, class L> ImageT<F, L> ImageT<F, L>::from_portrait(const uint32_t* rgb, int w, int h)
{
    ImageT img;
    img.w = w;
    img.h = h;
    img.mem.resize((size_t)w * h);
    for (size_t i = 0; i < img.mem.size(); i++)
        img.mem[i] = F::pack(rgb[i]);
    return img;
}

template <class F, class L> void CanvasT<F, L>::paint(Rect r, uint32_t rgb, uint8_t m)
{
    T v = F::pack(rgb);
    Rect p = r.intersect(clip_);
    if (tints_) {
        uint8_t k = m && tints_->solid(p, rgb) ? m : 0;
        for (int y = p.y0; y < p.y1; y++)
            std::fill_n(mask_ + s_.index(p.x0, y), p.x1 - p.x0, k);
        return;
    }
    for (int y = p.y0; y < p.y1; y++) {
        kern::fill_lines(s_.row(y) + (p.x0 - s_.x0), v, p.x1 - p.x0);
        if (mask_)
            std::fill_n(mask_ + s_.index(p.x0, y), p.x1 - p.x0, m);
    }
}

template <class F, class L> void CanvasT<F, L>::fill(Rect r, uint32_t rgb)
{
    if (inks(r))
        paint(r, rgb, 255);
}

template <class F, class L> void CanvasT<F, L>::ground(Rect r, uint32_t rgb)
{
    prof::Scope ps(prof::Ground);
    paint(r, rgb, 0);
}

template <class F, class L> void CanvasT<F, L>::blend(Rect r, uint32_t rgb, int a)
{
    if (a <= 0 || !inks(r))
        return;
    if (a >= 256) {
        paint(r, rgb, 255);
        return;
    }
    T v = F::pack(rgb);
    if constexpr (std::is_same_v<F, R565>) {
        if (!mask_) {
            Blend565 k(v, a);
            Rect p = r.intersect(clip_);
            for (int y = p.y0; y < p.y1; y++)
                k.span(s_.row(y) + (p.x0 - s_.x0), s_.row(y) + (p.x0 - s_.x0), p.x1 - p.x0);
            return;
        }
    } else if (!mask_ && !tints_) {
        Blend888 k(v, a);
        Rect p = r.intersect(clip_);
        for (int y = p.y0; p.x0 < p.x1 && y < p.y1; y++)
            k.span(s_.row(y) + (p.x0 - s_.x0), s_.row(y) + (p.x0 - s_.x0), p.x1 - p.x0);
        return;
    }
    Rect p = r.intersect(clip_);
    if (tints_) {
        tints_->tint(p, rgb);
        for (int y = p.y0; y < p.y1; y++)
            for (int x = p.x0; x < p.x1; x++)
                cover(s_.index(x, y), a);
        return;
    }
    for (int y = p.y0; y < p.y1; y++) {
        T* d = s_.row(y);
        for (int x = p.x0; x < p.x1; x++) {
            d[x - s_.x0] = F::blend(d[x - s_.x0], v, a);
            cover(s_.index(x, y), a);
        }
    }
}

template <class F, class L>
void CanvasT<F, L>::vgradient(Rect r, uint32_t base, uint32_t over, int a_top, int a_bottom, int y_top, int y_bottom)
{
    if (keyed_) {
        ground(r, key_ground_);
        return;
    }
    Rect p = r.intersect(clip_);
    if (p.empty() || !inks(r))
        return;
    int span = std::max(1, y_bottom - y_top);
    auto color = [&](int y) {
        int t = std::clamp(y - y_top, 0, span);
        int a = a_top + (a_bottom - a_top) * t / span;
        return a ? pack_row<F>(blend_px(base, over, a), y - y_top) : F::pack(base);
    };
    for (int y = p.y0; y < p.y1; y++) {
        fill_px(s_.row(y) + (p.x0 - s_.x0), color(y), p.x1 - p.x0);
        if (mask_)
            std::fill_n(mask_ + s_.index(p.x0, y), p.x1 - p.x0, (uint8_t)255);
    }
}

template <class F, class L> void CanvasT<F, L>::blit(const ImageT<F, L>& img, int x, int y, int a)
{
    Rect pr = Rect{x, y, x + img.w, y + img.h}.intersect(clip_);
    if (pr.empty() || a <= 0)
        return;
    if (tints_) {
        tints_->arts.push_back({&img, img.id, Rect{x, y, x + img.w, y + img.h}});
        return;
    }
    if (!inks(pr))
        return;
    int n = pr.x1 - pr.x0;
    for (int py = pr.y0; py < pr.y1; py++) {
        const T* s = img.mem.data() + (size_t)(py - y) * img.w + (pr.x0 - x);
        T* d = s_.row(py) + (pr.x0 - s_.x0);
        if (a >= 256)
            kern::copy_lines(d, s, n);
        else
            for (int i = 0; i < n; i++)
                d[i] = F::blend(d[i], s[i], a);
        if (mask_)
            for (int i = 0; i < n; i++)
                cover(s_.index(pr.x0 + i, py), a);
    }
}

template <class F, class L>
void CanvasT<F, L>::coverage(const uint8_t* cov, int w, int h, int x, int y, uint32_t rgb, int a, const uint32_t* aa_of)
{
    Rect pr = Rect{x, y, x + w, y + h}.intersect(clip_);
    T v = F::pack(rgb);
    a = even_alpha<F>(v, a);
    if (pr.empty() || a <= 0 || !inks(pr))
        return;
    auto put = [&](auto& store, T& d, size_t i, int c) {
        int aa = (c + 1) * a >> 8;
        d = aa >= 256 ? v : F::blend(d, v, aa);
        store(i, aa);
    };
    int n = pr.x1 - pr.x0;
    if (tints_) {
        tints_->tint(pr, rgb);
        for (int py = pr.y0; py < pr.y1; py++) {
            const uint8_t* s = cov + (size_t)(py - y) * w + (pr.x0 - x);
            uint8_t* m = mask_ + s_.index(pr.x0, py);
            if (a >= 256)
                for (int i = 0; i < n; i++)
                    m[i] = union8(m[i], s[i]);
            else
                for (int i = 0; i < n; i++)
                    if (s[i])
                        m[i] = cover8(m[i], (s[i] + 1) * a >> 8);
        }
        return;
    }
    if constexpr (std::is_same_v<F, R565>) {
        if (!mask_) {
            uint32_t vrb = lanes565(v), vg = v >> 5 & 63;
            auto rows = [&](auto aa_at) {
                bool solid = aa_at(255) >= 256;
                for (int py = pr.y0; py < pr.y1; py++) {
                    const uint8_t* s = cov + (size_t)(py - y) * w + (pr.x0 - x);
                    T* d = s_.row(py) + (pr.x0 - s_.x0);
                    auto part = [&](int i) {
                        int c = s[i];
                        if (!c)
                            return;
                        uint32_t aa = aa_at(c);
                        d[i] = aa >= 256 ? v : blend565_lanes(d[i], vrb, vg, aa);
                    };
                    cov_runs(s, n, solid, [&](int i, int k) { fill_px(d + i, v, k); }, part);
                }
            };
            if (aa_of)
                rows([aa_of](int c) { return aa_of[c]; });
            else
                rows([a](int c) { return (uint32_t)((c + 1) * a >> 8); });
            return;
        }
    }
    glyph_mask(a, [&](auto store) {
        for (int py = pr.y0; py < pr.y1; py++) {
            const uint8_t* s = cov + (size_t)(py - y) * w + (pr.x0 - x);
            T* d = s_.row(py) + (pr.x0 - s_.x0);
            auto part = [&](int i) {
                if (s[i])
                    put(store, d[i], s_.index(pr.x0 + i, py), s[i]);
            };
            cov_runs(s, n, a >= 256 && !mask_, [&](int i, int k) { fill_px(d + i, v, k); }, part);
        }
    });
}

template <class F, class L>
void CanvasT<F, L>::spans(const uint8_t* rows, int h, int x, int y, uint32_t rgb, int a)
{
    T v = F::pack(rgb);
    a = even_alpha<F>(v, a);
    if (a <= 0 || y >= clip_.y1 || y + h <= clip_.y0)
        return;
    if (recs_ || only_ >= 0 || tints_) {
        Rect box;
        for (int r = 0; r < h; r++) {
            const uint8_t* hd = rows + (size_t)r * 4;
            int c0 = x + (hd[0] | hd[1] << 8), n = hd[2] | hd[3] << 8;
            if (n > 0)
                box = box.unite(Rect{c0, y + r, c0 + n, y + r + 1});
        }
        if (!inks(box))
            return;
        if (tints_)
            tints_->tint(box.intersect(clip_), rgb);
    }
    glyph_mask(a, [&](auto store) {
        const uint8_t* run = rows + (size_t)h * 4;
        for (int r = 0; r < h; r++) {
            const uint8_t* hd = rows + (size_t)r * 4;
            int py = y + r, c0 = x + (hd[0] | hd[1] << 8), n = hd[2] | hd[3] << 8;
            int x0 = std::max(c0, clip_.x0), x1 = std::min(c0 + n, clip_.x1);
            if (py >= clip_.y0 && py < clip_.y1 && x0 < x1) {
                const uint8_t* s = run + (x0 - c0);
                size_t at = s_.index(x0, py);
                T* d = s_.px + at;
                auto part = [&](int i) {
                    int c = s[i];
                    if (!c)
                        return;
                    int aa = (c + 1) * a >> 8;
                    if (!tints_)
                        d[i] = aa >= 256 ? v : F::blend(d[i], v, aa);
                    store(at + (size_t)i, aa);
                };
                cov_runs(s, x1 - x0, a >= 256 && !mask_ && !tints_, [&](int i, int k) { fill_px(d + i, v, k); }, part);
            }
            run += n;
        }
    });
}

template <class F, class L>
void CanvasT<F, L>::blit_cov(const ImageT<F, L>& img, const uint8_t* cov, int x, int y, int a)
{
    Rect pr = Rect{x, y, x + img.w, y + img.h}.intersect(clip_);
    if (pr.empty() || a <= 0 || tints_ || !inks(pr))
        return;
    glyph_mask(a, [&](auto store) {
        for (int py = pr.y0; py < pr.y1; py++) {
            size_t rb = s_.row_at(py);
            for (int px = pr.x0; px < pr.x1; px++) {
                size_t k = img.index(px - x, py - y);
                int c = cov[k];
                if (!c)
                    continue;
                size_t i = rb + s_.col_at(px);
                int aa = (c + 1) * a >> 8;
                s_.px[i] = aa >= 256 ? img.mem[k] : F::blend(s_.px[i], img.mem[k], aa);
                store(i, aa);
            }
        }
    });
}

template <class F, class L> void CanvasT<F, L>::blit_spans(const SpanTileT<F, L>& t, int x, int y, int a)
{
    Rect pr = Rect{x, y, x + t.w, y + t.h}.intersect(clip_);
    if (pr.empty() || a <= 0 || tints_ || !inks(pr))
        return;
    glyph_mask(a, [&](auto store) {
        for (int py = pr.y0; py < pr.y1; py++) {
            size_t ly = (size_t)(py - y);
            int x0 = std::max(pr.x0, x + (int)t.x0[ly]), x1 = std::min(pr.x1, x + (int)t.x1[ly]);
            if (x0 >= x1)
                continue;
            size_t k = t.at[ly] + (size_t)(x0 - x - (int)t.x0[ly]), at = s_.index(x0, py);
            const uint8_t* cov = t.cov.data() + k;
            const T* s = t.mem.data() + k;
            T* d = s_.px + at;
            auto part = [&](int i) {
                int c = cov[i];
                if (!c)
                    return;
                int aa = (c + 1) * a >> 8;
                d[i] = aa >= 256 ? s[i] : F::blend(d[i], s[i], aa);
                store(at + (size_t)i, aa);
            };
            cov_runs(cov, x1 - x0, a >= 256 && !mask_, [&](int i, int n) { copy_px(d + i, s + i, n); }, part);
        }
    });
}

template <class F, class L>
void CanvasT<F, L>::blit_edges(const ImageT<F, L>& img, const uint8_t* edge, bool rows, int x, int y, int a)
{
    Rect pr = Rect{x, y, x + img.w, y + img.h}.intersect(clip_);
    if (pr.empty() || a <= 0 || tints_ || !inks(pr))
        return;
    for (int py = pr.y0; py < pr.y1; py++) {
        size_t rb = s_.row_at(py);
        int ly = py - y, in0 = pr.x1, in1 = pr.x1;
        if (a >= 256 && !mask_ && (!rows || (ly && ly != img.h - 1))) {
            in0 = rows ? pr.x0 : std::min(pr.x1, std::max(pr.x0, x + 1));
            in1 = rows ? pr.x1 : std::max(in0, std::min(pr.x1, x + img.w - 1));
            copy_px(s_.row(py) + (in0 - s_.x0), img.mem.data() + img.index(in0 - x, ly), in1 - in0);
        }
        for (int px = pr.x0; px < pr.x1; px++) {
            if (px == in0)
                px = in1;
            if (px >= pr.x1)
                break;
            int lx = px - x, c = 255;
            if (rows && (ly == 0 || ly == img.h - 1))
                c = edge[(size_t)(ly ? img.w : 0) + (size_t)lx];
            else if (!rows && (lx == 0 || lx == img.w - 1))
                c = edge[(size_t)(lx ? img.h : 0) + (size_t)ly];
            if (!c)
                continue;
            size_t k = img.index(lx, ly), i = rb + s_.col_at(px);
            int aa = (c + 1) * a >> 8;
            s_.px[i] = aa >= 256 ? img.mem[k] : F::blend(s_.px[i], img.mem[k], aa);
            cover(i, aa);
        }
    }
}

template <class F, class L>
void tile_into(const ImageT<F, L>& src, int w, int h, int angle, ImageT<F, L>& out, std::vector<uint8_t>& cov, fx sx,
               fx sy, bool edges)
{
    constexpr int64_t kR = 46341;
    const int64_t half = (int64_t)w << 15, full = (int64_t)w << 16;
    if (angle)
        h = w;
    int bw = angle ? (int)(((int64_t)w * 92682 + 65535) >> 16) : w, bh = angle ? bw : h;
    bool shifted = sx || sy;
    out.w = bw + (sx ? 1 : 0);
    out.h = bh + (sy ? 1 : 0);
    out.mem.assign((size_t)out.w * out.h, F::pack(0));
    bool strip = edges && !angle && shifted && !(sx && sy);
    cov.assign(strip ? (size_t)2 * (sx ? out.h : out.w) : angle || shifted ? (size_t)out.w * out.h : 0, 0);
    auto part = [](int64_t at, int64_t lo, int64_t hi) {
        return std::clamp<int64_t>(std::min(at + 65536, hi) - std::max(at, lo), 0, 65536);
    };
    int64_t dx = kR, dy = angle > 0 ? kR : -kR, center = (int64_t)bw << 15;
    auto edge = [&](int64_t e) -> int64_t {
        if (e >= kR)
            return 65536;
        if (e <= -kR)
            return 0;
        return e >= 0 ? 65536 - ((kR - e) * (kR - e) >> 16) : (kR + e) * (kR + e) >> 16;
    };
    const int64_t kx = ((int64_t)src.w << 16) / w, ky = ((int64_t)src.h << 16) / h;
    auto tap = [&](int64_t t, int n, int64_t k, int& i0, int& i1, int& f) {
        int64_t s = std::clamp<int64_t>((t * k >> 16) - 32768, 0, (int64_t)(n - 1) << 16);
        i0 = (int)(s >> 16);
        i1 = std::min(i0 + 1, n - 1);
        f = (int)(s >> 8 & 255);
    };
    for (int y = 0; y < out.h; y++)
        for (int x = 0; x < out.w; x++) {
            int64_t tx = ((int64_t)x << 16) + 32768 - sx, ty = ((int64_t)y << 16) + 32768 - sy;
            size_t k = out.index(x, y);
            if (!angle && shifted) {
                int64_t c = part((int64_t)x << 16, sx, sx + ((int64_t)w << 16)) *
                                part((int64_t)y << 16, sy, sy + ((int64_t)h << 16)) >>
                            16;
                uint8_t v = (uint8_t)std::min<int64_t>(255, (c * 255 + 32768) >> 16);
                if (!strip)
                    cov[k] = v;
                else if (sx && (x == 0 || x == out.w - 1))
                    cov[(size_t)(x ? out.h : 0) + (size_t)y] = v;
                else if (sy && (y == 0 || y == out.h - 1))
                    cov[(size_t)(y ? out.w : 0) + (size_t)x] = v;
                if (!v)
                    continue;
            }
            if (angle) {
                int64_t px = tx - center, py = ty - center;
                tx = ((px * dx + py * dy) >> 16) + half;
                ty = ((py * dx - px * dy) >> 16) + half;
                int64_t c = edge(std::min(tx, full - tx)) * edge(std::min(ty, full - ty)) >> 16;
                cov[k] = (uint8_t)std::min<int64_t>(255, (c * 255 + 32768) >> 16);
                if (!cov[k])
                    continue;
            }
            int x0, x1, wx, y0, y1, wy;
            tap(tx, src.w, kx, x0, x1, wx);
            tap(ty, src.h, ky, y0, y1, wy);
            uint32_t p00 = F::unpack(src.at(x0, y0)), p10 = F::unpack(src.at(x1, y0)), p01 = F::unpack(src.at(x0, y1)),
                     p11 = F::unpack(src.at(x1, y1)), o = 0;
            for (int sh = 0; sh < 24; sh += 8) {
                int c00 = p00 >> sh & 255, c10 = p10 >> sh & 255, c01 = p01 >> sh & 255, c11 = p11 >> sh & 255;
                int top = c00 * (256 - wx) + c10 * wx, bot = c01 * (256 - wx) + c11 * wx;
                o |= (uint32_t)((top * (256 - wy) + bot * wy + 32768) >> 16) << sh;
            }
            out.mem[k] = F::pack(o);
        }
}

template void tile_into(const ImageT<X888, Rows>&, int, int, int, ImageT<X888, Rows>&, std::vector<uint8_t>&, fx,
                        fx, bool);
template void tile_into(const ImageT<R565, Rows>&, int, int, int, ImageT<R565, Rows>&, std::vector<uint8_t>&, fx,
                        fx, bool);

namespace {

struct AreaTap {
    int j0 = 0, n = 0;
    size_t at = 0;
    uint64_t sum = 0;
};

void area_axis(int n_out, int n_src, int len, fx s, std::vector<AreaTap>& taps, std::vector<uint32_t>& wt)
{
    taps.assign((size_t)n_out, AreaTap{});
    wt.clear();
    for (int i = 0; i < n_out; i++) {
        AreaTap& t = taps[(size_t)i];
        t.at = wt.size();
        int64_t a = std::max<int64_t>((int64_t)i << 16, s);
        int64_t b = std::min<int64_t>((int64_t)(i + 1) << 16, s + ((int64_t)len << 16));
        if (b <= a)
            continue;
        int64_t sa = (a - s) * n_src / len, sb = (b - s) * n_src / len;
        t.j0 = (int)(sa >> 16);
        int j1 = (int)std::min<int64_t>((sb - 1) >> 16, n_src - 1);
        for (int j = t.j0; j <= j1; j++) {
            int64_t lo = std::max<int64_t>(sa, (int64_t)j << 16), hi = std::min<int64_t>(sb, (int64_t)(j + 1) << 16);
            uint32_t v = (uint32_t)std::max<int64_t>(hi - lo, 0);
            wt.push_back(v);
            t.sum += v;
        }
        t.n = (int)(wt.size() - t.at);
    }
}

}

template <class F, class L>
void area_into(const ImageT<F, L>& src, int w, int h, ImageT<F, L>& out, std::vector<uint8_t>& cov, fx sx, fx sy,
               bool edges)
{
    bool shifted = sx || sy;
    out.w = w + (sx ? 1 : 0);
    out.h = h + (sy ? 1 : 0);
    out.mem.assign((size_t)out.w * out.h, F::pack(0));
    bool strip = edges && shifted && !(sx && sy);
    cov.assign(strip ? (size_t)2 * (sx ? out.h : out.w) : shifted ? (size_t)out.w * out.h : 0, 0);
    if (src.w <= 0 || src.h <= 0 || w <= 0 || h <= 0)
        return;
    auto part = [](int64_t at, int64_t lo, int64_t hi) {
        return std::clamp<int64_t>(std::min(at + 65536, hi) - std::max(at, lo), 0, 65536);
    };
    std::vector<AreaTap> tx, ty;
    std::vector<uint32_t> wx, wy;
    area_axis(out.w, src.w, w, sx, tx, wx);
    area_axis(out.h, src.h, h, sy, ty, wy);
    std::vector<uint64_t> row((size_t)out.w * 3), acc((size_t)out.w * 3);
    int have = -1;
    for (int y = 0; y < out.h; y++) {
        const AreaTap& t = ty[(size_t)y];
        if (!t.n)
            continue;
        std::fill(acc.begin(), acc.end(), 0);
        for (int k = 0; k < t.n; k++) {
            int j = t.j0 + k;
            if (j != have) {
                for (int x = 0; x < out.w; x++) {
                    const AreaTap& c = tx[(size_t)x];
                    uint64_t r = 0, g = 0, b = 0;
                    for (int i = 0; i < c.n; i++) {
                        uint32_t p = F::unpack(src.at(c.j0 + i, j));
                        uint64_t v = wx[c.at + (size_t)i];
                        r += (p >> 16 & 255) * v;
                        g += (p >> 8 & 255) * v;
                        b += (p & 255) * v;
                    }
                    row[(size_t)x * 3] = r;
                    row[(size_t)x * 3 + 1] = g;
                    row[(size_t)x * 3 + 2] = b;
                }
                have = j;
            }
            uint64_t v = wy[t.at + (size_t)k];
            for (size_t i = 0; i < acc.size(); i++)
                acc[i] += row[i] * v;
        }
        for (int x = 0; x < out.w; x++) {
            uint64_t den = tx[(size_t)x].sum * t.sum;
            if (!den)
                continue;
            size_t k = out.index(x, y);
            if (shifted) {
                int64_t c = part((int64_t)x << 16, sx, sx + ((int64_t)w << 16)) *
                                part((int64_t)y << 16, sy, sy + ((int64_t)h << 16)) >>
                            16;
                uint8_t v = (uint8_t)std::min<int64_t>(255, (c * 255 + 32768) >> 16);
                if (!strip)
                    cov[k] = v;
                else if (sx && (x == 0 || x == out.w - 1))
                    cov[(size_t)(x ? out.h : 0) + (size_t)y] = v;
                else if (sy && (y == 0 || y == out.h - 1))
                    cov[(size_t)(y ? out.w : 0) + (size_t)x] = v;
                if (!v)
                    continue;
            }
            const uint64_t* a = acc.data() + (size_t)x * 3;
            out.mem[k] = F::pack((uint32_t)((a[0] + den / 2) / den) << 16 | (uint32_t)((a[1] + den / 2) / den) << 8 |
                                 (uint32_t)((a[2] + den / 2) / den));
        }
    }
}

template void area_into(const ImageT<X888, Rows>&, int, int, ImageT<X888, Rows>&, std::vector<uint8_t>&, fx, fx, bool);
template void area_into(const ImageT<R565, Rows>&, int, int, ImageT<R565, Rows>&, std::vector<uint8_t>&, fx, fx, bool);

int cut_form(int side, int w, int h, int angle, bool slot)
{
    int m = std::max(w, h);
    if (!slot || side < m)
        return kCutTile;
    if (angle)
        return 4 * side >= 5 * w ? kCutBoxTurn : kCutTile;
    if (side >= 2 * m)
        return kCutBoxArea;
    return 20 * side >= 23 * m ? kCutArea : kCutBoxUp;
}

uint32_t cut_src(int side, int w, int h, int angle, bool slot, int phases)
{
    uint32_t s = (uint32_t)side * (uint32_t)side, b = (uint32_t)((5 * w + 2) / 4) * (uint32_t)((5 * h + 2) / 4);
    switch (cut_form(side, w, h, angle, slot)) {
    case kCutArea:
        return (uint32_t)phases * s;
    case kCutBoxArea:
        return s + (uint32_t)phases * b;
    case kCutBoxUp:
    case kCutBoxTurn:
        return s;
    default:
        return 0;
    }
}

template <class F, class L>
const ImageT<F, L>& cut_box(const ImageT<F, L>& src, int form, int w, int h, ImageT<F, L>& box)
{
    std::vector<uint8_t> none;
    if (form == kCutBoxArea)
        area_into(src, (5 * w + 2) / 4, (5 * h + 2) / 4, box, none);
    else if (form == kCutBoxUp)
        area_into(src, (4 * w + 2) / 5, (4 * h + 2) / 5, box, none);
    else if (form == kCutBoxTurn)
        area_into(src, (5 * w + 2) / 4, (5 * w + 2) / 4, box, none);
    return form == kCutTile || form == kCutArea ? src : box;
}

template <class F, class L>
void cut_phase(const ImageT<F, L>& from, int form, int w, int h, int angle, fx sx, fx sy, ImageT<F, L>& tile,
               std::vector<uint8_t>& cover)
{
    if (form == kCutArea || form == kCutBoxArea)
        area_into(from, w, h, tile, cover, sx, sy, true);
    else
        tile_into(from, w, h, angle, tile, cover, sx, sy, !angle);
}

template <class F, class L>
void pack_spans(const ImageT<F, L>& img, const std::vector<uint8_t>& cov, SpanTileT<F, L>& out)
{
    out.w = img.w;
    out.h = img.h;
    out.at.assign((size_t)img.h, 0);
    out.x0.assign((size_t)img.h, 0);
    out.x1.assign((size_t)img.h, 0);
    size_t n = 0;
    for (int y = 0; y < img.h; y++) {
        int a = 0, b = img.w;
        while (a < b && !cov[img.index(a, y)])
            a++;
        while (b > a && !cov[img.index(b - 1, y)])
            b--;
        out.at[(size_t)y] = (uint32_t)n;
        out.x0[(size_t)y] = (uint16_t)a;
        out.x1[(size_t)y] = (uint16_t)b;
        n += (size_t)(b - a);
    }
    out.mem.resize(n);
    out.cov.resize(n);
    for (int y = 0; y < img.h; y++)
        for (int x = out.x0[(size_t)y]; x < out.x1[(size_t)y]; x++) {
            size_t k = img.index(x, y), d = out.at[(size_t)y] + (size_t)(x - out.x0[(size_t)y]);
            out.mem[d] = img.mem[k];
            out.cov[d] = cov[k];
        }
}

template const ImageT<X888, Rows>& cut_box(const ImageT<X888, Rows>&, int, int, int, ImageT<X888, Rows>&);
template const ImageT<R565, Rows>& cut_box(const ImageT<R565, Rows>&, int, int, int, ImageT<R565, Rows>&);
template void cut_phase(const ImageT<X888, Rows>&, int, int, int, int, fx, fx, ImageT<X888, Rows>&,
                        std::vector<uint8_t>&);
template void cut_phase(const ImageT<R565, Rows>&, int, int, int, int, fx, fx, ImageT<R565, Rows>&,
                        std::vector<uint8_t>&);
template void pack_spans(const ImageT<X888, Rot>&, const std::vector<uint8_t>&, SpanTileT<X888, Rot>&);
template void pack_spans(const ImageT<X888, Rows>&, const std::vector<uint8_t>&, SpanTileT<X888, Rows>&);
template void pack_spans(const ImageT<R565, Rows>&, const std::vector<uint8_t>&, SpanTileT<R565, Rows>&);

template <class F, class L>
void CanvasT<F, L>::coverage_turn(const uint8_t* cov, int w, int h, int x, int y, uint32_t rgb, int a)
{
    Rect pr = Rect{x, y, x + h, y + w}.intersect(clip_);
    T v = F::pack(rgb);
    a = even_alpha<F>(v, a);
    if (pr.empty() || a <= 0 || !inks(pr))
        return;
    if (tints_)
        tints_->tint(pr, rgb);
    glyph_mask(a, [&](auto store) {
        for (int py = pr.y0; py < pr.y1; py++) {
            size_t rb = s_.row_at(py);
            for (int px = pr.x0; px < pr.x1; px++) {
                int c = cov[L::index(w, h, w - 1 - (py - y), px - x)];
                if (!c)
                    continue;
                size_t i = rb + s_.col_at(px);
                int aa = (c + 1) * a >> 8;
                if (!tints_)
                    s_.px[i] = aa >= 256 ? v : F::blend(s_.px[i], v, aa);
                store(i, aa);
            }
        }
    });
}

namespace {

int span64(int p, int a, int b) { return std::max(0, std::min(p + 64, b) - std::max(p, a)); }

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

template <class F, class L> std::vector<Tap> bil_cols;
template <class F, class L> std::vector<Tap> bil_rows;
template <class F, class L> std::vector<uint32_t> bil_lines;
template <class F, class L> std::vector<typename F::T> bil_px;
template <class F, class L> std::vector<uint8_t> bil_cov;

template <class F, class L> constexpr bool kBilWide = false;
#if defined(__aarch64__)
template <> constexpr bool kBilWide<X888, Rows> = true;

inline void bil_across(uint32_t* h, const uint32_t* src, const Tap* tx, int n)
{
    uint16_t* d = reinterpret_cast<uint16_t*>(h);
    int i = 0;
    for (; i + 2 <= n; i += 2) {
        const Tap &a = tx[i], &b = tx[i + 1];
        uint32x2_t p = vld1_lane_u32(src + b.i0, vld1_dup_u32(src + a.i0), 1);
        uint32x2_t q = vld1_lane_u32(src + b.i1, vld1_dup_u32(src + a.i1), 1);
        uint16x8_t w = vcombine_u16(vdup_n_u16((uint16_t)a.w), vdup_n_u16((uint16_t)b.w));
        uint8x8_t pb = vreinterpret_u8_u32(p);
        vst1q_u16(d + 4 * i, vmlaq_u16(vshlq_n_u16(vmovl_u8(pb), 8), vsubl_u8(vreinterpret_u8_u32(q), pb), w));
    }
    for (; i < n; i++) {
        uint8x8_t pb = vreinterpret_u8_u32(vld1_dup_u32(src + tx[i].i0)),
                  qb = vreinterpret_u8_u32(vld1_dup_u32(src + tx[i].i1));
        vst1_u16(d + 4 * i,
                 vget_low_u16(vmlaq_n_u16(vshlq_n_u16(vmovl_u8(pb), 8), vsubl_u8(qb, pb), (uint16_t)tx[i].w)));
    }
}

inline void bil_down(uint32_t* o, const uint32_t* top, const uint32_t* bot, int wy, int n)
{
    const uint16_t *t = reinterpret_cast<const uint16_t*>(top), *b = reinterpret_cast<const uint16_t*>(bot);
    const uint16_t w0 = (uint16_t)(256 - wy), w1 = (uint16_t)wy;
    auto two = [&](int i) {
        uint16x8_t x = vld1q_u16(t + 4 * i), y = vld1q_u16(b + 4 * i);
        uint32x4_t lo = vmlal_n_u16(vmull_n_u16(vget_low_u16(x), w0), vget_low_u16(y), w1);
        uint32x4_t hi = vmlal_high_n_u16(vmull_high_n_u16(x, w0), y, w1);
        return vrshrn_high_n_u32(vrshrn_n_u32(lo, 16), hi, 16);
    };
    const uint32x4_t rgb = vdupq_n_u32(0xFFFFFF);
    int i = 0;
    for (; i + 4 <= n; i += 4)
        vst1q_u32(o + i, vandq_u32(vreinterpretq_u32_u8(vmovn_high_u16(vmovn_u16(two(i)), two(i + 2))), rgb));
    for (; i < n; i++) {
        uint32x4_t v = vmlal_n_u16(vmull_n_u16(vld1_u16(t + 4 * i), w0), vld1_u16(b + 4 * i), w1);
        uint8x8_t c = vmovn_u16(vcombine_u16(vrshrn_n_u32(v, 16), vdup_n_u16(0)));
        o[i] = vget_lane_u32(vreinterpret_u32_u8(c), 0) & 0xFFFFFF;
    }
}
#endif

template <class F, class L, class Put>
void bilinear_each(const ImageT<F, L>& img, Rect64 r, Rect out, Rect part, Put&& put)
{
    std::vector<Tap>& cols = bil_cols<F, L>;
    std::vector<Tap>& rows = bil_rows<F, L>;
    std::vector<uint32_t>& lines = bil_lines<F, L>;
    std::vector<typename F::T>& px = bil_px<F, L>;
    std::vector<uint8_t>& cov = bil_cov<F, L>;
    int ow = out.x1 - out.x0, oh = out.y1 - out.y0, pw = part.x1 - part.x0;
    taps(ow, r.x0, r.x1, img.w, cols);
    taps(oh, r.y0, r.y1, img.h, rows);
    lines.resize((size_t)pw * 4);
    px.resize((size_t)pw);
    cov.resize((size_t)pw);
    const Tap* across = cols.data() + part.x0;
    int f0 = 0, f1 = pw;
    while (f0 < f1 && across[f0].cov != 64)
        f0++;
    while (f1 > f0 && across[f1 - 1].cov != 64)
        f1--;
    int held[2] = {-1, -1}, was = -1;
    auto line = [&](int sy, int other) {
        int s = held[0] == sy ? 0 : held[1] == sy ? 1 : held[0] == other ? 1 : 0;
        uint32_t* h = lines.data() + (size_t)s * pw * 2;
        if (held[s] != sy) {
            held[s] = sy;
            if constexpr (kBilWide<F, L>) {
#if defined(__aarch64__)
                bil_across(h, img.mem.data() + img.index(0, sy), across, pw);
#endif
            } else {
                for (int i = 0; i < pw; i++) {
                    const Tap& tx = across[i];
                    uint32_t p = F::unpack(img.at(tx.i0, sy)), q = F::unpack(img.at(tx.i1, sy));
                    uint32_t w0 = 256 - tx.w, w1 = tx.w;
                    h[2 * i] = (p & 0xFF00FF) * w0 + (q & 0xFF00FF) * w1;
                    h[2 * i + 1] = (p & 0xFF00) * w0 + (q & 0xFF00) * w1;
                }
            }
        }
        return (const uint32_t*)h;
    };
    for (int j = part.y0; j < part.y1; j++) {
        const Tap& ty = rows[(size_t)j];
        if (!ty.cov)
            continue;
        int wy = ty.w;
        const uint32_t* t = line(ty.i0, ty.i1);
        const uint32_t* b = wy ? line(ty.i1, ty.i0) : t;
        if constexpr (kBilWide<F, L>) {
#if defined(__aarch64__)
            bil_down(px.data(), t, b, wy, pw);
#endif
        } else {
            auto mix = [wy](int top, int bot) { return (uint32_t)((top * 256 + (bot - top) * wy + 32768) >> 16); };
            for (int i = 0; i < pw; i++) {
                uint32_t rbt = t[2 * i], rbb = b[2 * i], gt = t[2 * i + 1] >> 8, gb = b[2 * i + 1] >> 8;
                px[(size_t)i] = F::pack(mix(rbt >> 16, rbb >> 16) << 16 | mix(gt, gb) << 8 |
                                        mix(rbt & 0xFFFF, rbb & 0xFFFF));
            }
        }
        if (was != ty.cov) {
            was = ty.cov;
            for (int i = 0; i < pw; i++)
                cov[(size_t)i] = (uint8_t)std::min(255, across[i].cov * ty.cov * 255 / 4096);
        }
        put(j, px.data(), cov.data(), ty.cov == 64 ? f0 : pw, ty.cov == 64 ? f1 : pw);
    }
}

template <class F, class L>
void bilinear(const ImageT<F, L>& img, Rect64 r, Rect out, Rect part, std::vector<typename F::T>& rgb,
              std::vector<uint8_t>& cov)
{
    int pw = part.x1 - part.x0;
    rgb.assign((size_t)pw * (part.y1 - part.y0), 0);
    cov.assign((size_t)pw * (part.y1 - part.y0), 0);
    bilinear_each(img, r, out, part, [&](int j, const typename F::T* v, const uint8_t* c, int, int) {
        size_t k = (size_t)(j - part.y0) * pw;
        std::copy_n(v, pw, rgb.begin() + k);
        std::copy_n(c, pw, cov.begin() + k);
    });
}

}

template <class F, class L> void CanvasT<F, L>::fill_aa(Rect64 r, uint32_t rgb, int a)
{
    prof::Scope ps(prof::Fill);
    if (a <= 0 || r.x1 <= r.x0 || r.y1 <= r.y0)
        return;
    T v = F::pack(rgb);
    Rect o = r.outer().intersect(clip_);
    if (o.empty() || !inks(o))
        return;
    if (tints_) {
        if (a >= 256)
            paint(o, rgb, 255);
        else
            blend(o, rgb, a);
        return;
    }
    int l0 = o.y0, l1 = o.y1, k0 = o.x0, k1 = o.x1;
    int e0 = r.y0, e1 = r.y1, q0 = r.x0, q1 = r.x1;
    int f0 = std::clamp((q0 + 63) >> 6, k0, k1), f1 = std::clamp(q1 >> 6, f0, k1);
    auto at = [&](int l, int k) { return s_.index(k, l); };
    auto b = [&] {
        if constexpr (std::is_same_v<F, R565>)
            return Blend565(v, std::min(a, 255));
        else
            return 0;
    }();
    for (int l = l0; l < l1; l++) {
        int cl = span64(l * 64, e0, e1);
        int s0 = cl == 64 ? f0 : k1, s1 = cl == 64 ? f1 : k1;
        auto edge = [&](int k) {
            int c = span64(k * 64, q0, q1) * cl;
            if (c <= 0)
                return;
            size_t i = at(l, k);
            T& d = s_.px[i];
            int aa = a * c >> 12;
            d = aa >= 256 ? v : F::blend(d, v, aa);
            cover(i, aa);
        };
        for (int k = k0; k < s0; k++)
            edge(k);
        if (s1 > s0) {
            size_t i = at(l, s0);
            T* d = s_.px + i;
            int n = s1 - s0;
            if (a >= 256)
                fill_px(d, v, n);
            else if constexpr (std::is_same_v<F, R565>)
                b.span(d, d, n);
            else
                for (int j = 0; j < n; j++)
                    d[j] = F::blend(d[j], v, a);
            if (mask_)
                for (int j = 0; j < n; j++)
                    mask_[i + j] = cover8(mask_[i + j], a);
        }
        for (int k = s1; k < k1; k++)
            edge(k);
    }
}

template <class F, class L> void CanvasT<F, L>::frame_aa(Rect64 r, Rect64 in, uint32_t rgb, int a)
{
    if (a <= 0 || r.x1 <= r.x0 || r.y1 <= r.y0)
        return;
    T v = F::pack(rgb);
    Rect o = r.outer().intersect(clip_);
    if (o.empty() || !inks(o))
        return;
    if (tints_)
        tints_->tint(o, rgb);
    for (int y = o.y0; y < o.y1; y++) {
        int cy = span64(y * 64, r.y0, r.y1), iy = span64(y * 64, in.y0, in.y1);
        size_t rb = s_.row_at(y);
        for (int x = o.x0; x < o.x1; x++) {
            int c = span64(x * 64, r.x0, r.x1) * cy - span64(x * 64, in.x0, in.x1) * iy;
            if (c <= 0)
                continue;
            size_t i = rb + s_.col_at(x);
            int aa = a * c >> 12;
            if (!tints_)
                s_.px[i] = aa >= 256 ? v : F::blend(s_.px[i], v, aa);
            cover(i, aa);
        }
    }
}

template <class F, class L>
void CanvasT<F, L>::blit_bilinear(const ImageT<F, L>& img, Rect64 r, int a, ArtKeep<T>* keep, uint32_t key)
{
    if (a <= 0 || img.w <= 0 || img.h <= 0 || r.x1 <= r.x0 || r.y1 <= r.y0)
        return;
    Rect out = r.outer();
    Rect part = out.intersect(clip_);
    if (part.empty() || tints_ || !inks(part))
        return;
    int ox = out.x0, oy = out.y0;
    Rect64 local{r.x0 - ox * 64, r.y0 - oy * 64, r.x1 - ox * 64, r.y1 - oy * 64};
    Rect lo{0, 0, out.x1 - ox, out.y1 - oy};
    if (!keep || !key) {
        Rect in{part.x0 - ox, part.y0 - oy, part.x1 - ox, part.y1 - oy};
        bilinear_each(img, local, lo, in, [&](int j, const T* v, const uint8_t* cv, int f0, int f1) {
            size_t rb = s_.row_at(oy + j);
            auto one = [&](int i) {
                int c = cv[i];
                if (!c)
                    return;
                size_t si = rb + s_.col_at(part.x0 + i);
                T& o = s_.px[si];
                int aa = (c + 1) * a >> 8;
                o = aa >= 256 ? v[i] : F::blend(o, v[i], aa);
                cover(si, aa);
            };
            if (a < 256)
                f0 = f1 = part.x1 - part.x0;
            for (int i = 0; i < f0; i++)
                one(i);
            if (f0 < f1) {
                static_assert(std::is_same_v<L, Rows>);
                size_t si = rb + s_.col_at(part.x0 + f0);
                std::copy(v + f0, v + f1, s_.px + si);
                if (mask_)
                    std::fill_n(mask_ + si, f1 - f0, 255);
            }
            for (int i = f1; i < part.x1 - part.x0; i++)
                one(i);
        });
        return;
    }
    static ArtKeep<T> tmp;
    ArtKeep<T>* k = &tmp;
    Rect shown = out.intersect(s_.rect());
    bool whole = part.x0 == shown.x0 && part.y0 == shown.y0 && part.x1 == shown.x1 && part.y1 == shown.y1 &&
                 !(keep->rows && s_.rect().y1 - s_.rect().y0 < lo.y1);
    bool same = keep->w == img.w && keep->h == img.h && keep->ox == local.x0 && keep->oy == local.y0 &&
                keep->dw == local.x1 - local.x0 && keep->dh == local.y1 - local.y0;
    auto place = [&] {
        keep->w = img.w;
        keep->h = img.h;
        keep->ox = local.x0;
        keep->oy = local.y0;
        keep->dw = local.x1 - local.x0;
        keep->dh = local.y1 - local.y0;
        keep->ow = lo.x1;
        keep->oh = lo.y1;
    };
    if (keep->key == key && same) {
        k = keep;
    } else if (whole) {
        place();
        keep->key = keep->pend = key;
        keep->writes = 0;
        bilinear(img, local, lo, lo, keep->rgb, keep->cov);
        keep->marks.assign((size_t)lo.y1, 1);
        keep->marked = lo.y1;
        k = keep;
    } else {
        k->x0 = part.x0 - ox;
        k->y0 = part.y0 - oy;
        k->ow = part.x1 - part.x0;
        k->oh = part.y1 - part.y0;
        bilinear(img, local, lo, Rect{k->x0, k->y0, k->x0 + k->ow, k->y0 + k->oh}, k->rgb, k->cov);
        if (part.x0 == out.x0 && part.x1 == out.x1) {
            size_t n = (size_t)lo.x1 * lo.y1;
            if (keep->pend != key || !same || keep->rgb.size() != n || keep->cov.size() != n ||
                keep->marks.size() != (size_t)lo.y1) {
                place();
                keep->key = 0;
                keep->pend = key;
                keep->rgb.assign(n, 0);
                keep->cov.assign(n, 0);
                keep->marks.assign((size_t)lo.y1, 0);
                keep->marked = keep->writes = 0;
            }
            for (int j = 0; j < k->oh; j++) {
                size_t from = (size_t)j * k->ow, to = (size_t)(k->y0 + j) * lo.x1;
                std::copy(k->rgb.begin() + from, k->rgb.begin() + from + k->ow, keep->rgb.begin() + to);
                std::copy(k->cov.begin() + from, k->cov.begin() + from + k->ow, keep->cov.begin() + to);
                uint8_t& m = keep->marks[(size_t)(k->y0 + j)];
                keep->marked += !m;
                m = 1;
            }
            keep->writes++;
            if (keep->marked == lo.y1)
                keep->key = key;
        }
    }
    int kx = ox + k->x0, ky = oy + k->y0;
    Rect d = Rect{kx, ky, kx + k->ow, ky + k->oh}.intersect(clip_);
    for (int y = d.y0; y < d.y1; y++) {
        size_t rb = s_.row_at(y);
        for (int x = d.x0; x < d.x1; x++) {
            size_t i = (size_t)(y - ky) * k->ow + (x - kx);
            int c = k->cov[i];
            if (!c)
                continue;
            size_t si = rb + s_.col_at(x);
            T& o = s_.px[si];
            int aa = (c + 1) * a >> 8;
            o = aa >= 256 ? k->rgb[i] : F::blend(o, k->rgb[i], aa);
            cover(si, aa);
        }
    }
}

template struct ImageT<X888, Rows>;
template struct ImageT<R565, Rows>;
template class CanvasT<X888, Rows>;
template class CanvasT<R565, Rows>;

}
