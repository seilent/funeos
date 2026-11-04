#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <random>
#include <time.h>
#include <vector>

#include "../core/curves.h"
#include "../core/fx.h"
#include "../gfx/canvas.h"
#include "../gfx/glyph.h"
#include "../gfx/mip.h"
#include "../ui/qppan.h"
#include "../ui/roles.h"

using namespace fd;

namespace {

using L16 = LayerT<R565, Rows>;
using B16 = BufferT<R565, Rows>;
using S16 = SurfaceT<R565, Rows>;
using C16 = CanvasT<R565, Rows>;
using Level16 = MipLevelT<R565>;
using Layer16 = MipLayerT<R565>;
using View16 = MipViewT<R565>;

const Rect kQp{0, 0, px(tok::qpW), kPortraitH};

int64_t now_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

double median_ms(int reps, const std::function<void()>& f)
{
    std::vector<int64_t> v;
    f();
    for (int i = 0; i < reps; i++) {
        int64_t a = now_ns();
        f();
        v.push_back(now_ns() - a);
    }
    std::sort(v.begin(), v.end());
    return v[v.size() / 2] / 1e6;
}

void paint_qp(L16& l, std::mt19937& g)
{
    C16 c(l);
    c.ground(c.surface().rect(), tok::color_bg);
    auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(g); };
    int tile = kQp.x1 / 3;
    for (int y = 0; y < kQp.y1; y += tile)
        for (int x = 0; x < kQp.x1; x += tile) {
            Rect r{x + 4, y + 4, x + tile - 4, y + tile - 4};
            for (int yy = r.y0; yy < std::min(r.y1, kPortraitH); yy += 4)
                c.fill({r.x0, yy, r.x1, std::min(yy + 4, r.y1)},
                       (uint32_t)(pick(0, 255) << 16 | pick(0, 255) << 8 | pick(0, 255)));
        }
}

void paint_menu(L16& l, std::mt19937& g)
{
    C16 c(l);
    c.ground(c.surface().rect(), tok::color_bg);
    auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(g); };
    int x0 = px(tok::homeTextX);
    for (int line = 0; line < kPortraitH / 24; line++) {
        int y = 24 * line + 6, x = x0, end = x0 + pick(kPortraitW / 4, kPortraitW / 2);
        while (x < end) {
            int w = pick(4, 12);
            c.fill_aa({x * 64 + pick(0, 63), y * 64 + pick(0, 63), (x + w) * 64 + pick(0, 63), (y + 14) * 64}, 0xFFFFFF,
                      256);
            x += w + pick(1, 4);
        }
    }
}

fx frame_t(int i)
{
    int dur = tok::motion_quickplay >> kFxBits;
    return curve(Curve::Decel, (fx)std::min<int64_t>(kOne, (int64_t)i * 163 * kOne / (10 * dur)));
}

int qp_a5(fx t) { return alpha5(alpha256(tok::qpPeekAlpha + fx_mul(kOne - tok::qpPeekAlpha, t))); }
int menu_a5(fx t) { return alpha5(alpha256(kOne + fx_mul(t, tok::motion_quickplayAlpha - kOne))); }

int area(Rect r) { return r.empty() ? 0 : (r.x1 - r.x0) * (r.y1 - r.y0); }

}

int main(int argc, char** argv)
{
    int reps = argc > 1 ? std::max(1, atoi(argv[1])) : 9;
    std::mt19937 g(5661);
    L16 qp, menu;
    paint_qp(qp, g);
    paint_menu(menu, g);
    S16 qs = qp.surface(), ms = menu.surface();
    Level16 qp1, menu1;
    MipBlocks menu0;
    MipScratch sc;
    mip_alloc(qp1, kQp, false);
    mip_alloc(menu1, kScreen, true);
    printf("mipbench %dx%d, qp %dx%d, median of %d\n", kPortraitW, kPortraitH, kQp.x1, kQp.y1, reps);
    printf("build menu level1 %.3f ms\n", median_ms(reps, [&] { mip_build(ms, menu.mask.data(), kScreen, tok::color_bg, menu1); }));
    printf("build menu blocks0 %.3f ms\n",
           median_ms(reps, [&] { mip_blocks(ms, menu.mask.data(), kScreen, tok::color_bg, kScreen, menu0); }));
    printf("build qp level1 %.3f ms\n", median_ms(reps, [&] { mip_build(qs, nullptr, kQp, tok::color_bg, qp1); }));
    Layer16 lq{mip_view(qs, nullptr, kQp, tok::color_bg), mip_view(qp1)};
    Layer16 lm{mip_view(ms, menu.mask.data(), kScreen, tok::color_bg, &menu0), mip_view(menu1)};
    B16 page, dst;
    const MipForm forms[2] = {MipForm::Nearest, MipForm::Bilinear};
    const char* fname[2] = {"near", "bil"};
    double sum[2][2][2] = {};
    int n[2] = {};
    for (int dir = 0; dir < 2; dir++)
        for (int i = 1; i < 26; i++) {
            fx t = dir ? kOne - frame_t(i) : frame_t(i);
            Projection pq = qp_projection(t), pm = menu_projection(t);
            int lq1 = mip_pick(kQp, pq, kMipSwitch), lm1 = mip_pick(kScreen, pm, kMipSwitch);
            int pq_px = area(projected_bounds(kQp, pq).intersect(kScreen));
            int pm_px = area(projected_bounds(kScreen, pm).intersect(kScreen));
            bool show = i == 1 || i == 4 || i == 8 || i == 16 || i == 25;
            for (int f = 0; f < 2; f++) {
                double q = median_ms(reps, [&] { mip_qp(lq, dst.surface(), pq, qp_a5(t), forms[f], lq1, sc); });
                MipDraw d = mip_qp(lq, page.surface(), pq, qp_a5(t), MipForm::Nearest, lq1, sc);
                mip_ground(page.surface(), d.r, tok::color_bg);
                double m = median_ms(reps, [&] {
                    dst.pix = page.pix;
                    mip_menu(lm, dst.surface(), pm, menu_a5(t), forms[f], lm1, sc, d.r);
                });
                double cp = median_ms(reps, [&] { dst.pix = page.pix; });
                m = std::max(0.0, m - cp);
                sum[dir][f][0] += q;
                sum[dir][f][1] += m;
                if (show)
                    printf("pan %s %2d t %.3f qp %s L%d %6d px %7.3f ms %6.1f ns/px | menu %s L%d %6d px %7.3f ms "
                           "%6.1f ns/px\n",
                           dir ? "out" : "in ", i, t / 65536.0, fname[f], lq1, pq_px, q, q * 1e6 / std::max(1, pq_px),
                           fname[f], lm1, pm_px, m, m * 1e6 / std::max(1, pm_px));
            }
            n[dir]++;
        }
    for (int dir = 0; dir < 2; dir++)
        printf("pan %s mean per frame: qp near %.3f bil %.3f | menu near %.3f bil %.3f | mixed (qp near, menu bil) "
               "%.3f ms\n",
               dir ? "out" : "in ", sum[dir][0][0] / n[dir], sum[dir][1][0] / n[dir], sum[dir][0][1] / n[dir],
               sum[dir][1][1] / n[dir], (sum[dir][0][0] + sum[dir][1][1]) / n[dir]);
    Level16 menu2;
    S16 s1{menu1.v.data(), menu1.w, menu1.w, menu1.h};
    mip_build(s1, menu1.m.data(), menu1.r, tok::color_bg, menu2);
    View16 v2 = mip_view(menu2);
    v2.shift = 2;
    v2.src = kScreen;
    Layer16 lm2{lm.l0, v2};
    double lsum[2][4] = {}, tilt[2][2] = {};
    for (int dir = 0; dir < 2; dir++)
        for (int i = 1; i < 26; i++) {
            fx t = dir ? kOne - frame_t(i) : frame_t(i);
            Projection pq = qp_projection(t), pm = menu_projection(t), pn = pm;
            pn.angle = 0;
            MipDraw d = mip_qp(lq, page.surface(), pq, qp_a5(t), MipForm::Nearest, mip_pick(kQp, pq, kMipSwitch), sc);
            mip_ground(page.surface(), d.r, tok::color_bg);
            double cp = median_ms(reps, [&] { dst.pix = page.pix; });
            auto menu_ms = [&](const Layer16& l, const Projection& pr, MipForm f, int lev) {
                return std::max(0.0, median_ms(reps, [&] {
                                         dst.pix = page.pix;
                                         mip_menu(l, dst.surface(), pr, menu_a5(t), f, lev, sc, d.r);
                                     }) - cp);
            };
            double row[4] = {menu_ms(lm, pm, MipForm::Nearest, 0), menu_ms(lm, pm, MipForm::Nearest, 1),
                             menu_ms(lm2, pm, MipForm::Nearest, 1), menu_ms(lm2, pm, MipForm::Bilinear, 1)};
            int ln = mip_pick(kScreen, pn, kMipSwitch);
            double nt[2] = {menu_ms(lm, pn, MipForm::Nearest, ln), menu_ms(lm, pn, MipForm::Bilinear, ln)};
            for (int q = 0; q < 4; q++)
                lsum[dir][q] += row[q];
            tilt[dir][0] += nt[0];
            tilt[dir][1] += nt[1];
            if (i == 1 || i == 4 || i == 8 || i == 16 || i == 25)
                printf("levels %s %2d t %.3f menu near L0 %7.3f L1 %7.3f L2 %7.3f | L2 bil %7.3f | no tilt near L%d %7.3f "
                       "bil %7.3f ms\n",
                       dir ? "out" : "in ", i, t / 65536.0, row[0], row[1], row[2], row[3], ln, nt[0], nt[1]);
        }
    for (int dir = 0; dir < 2; dir++)
        printf("levels %s mean per frame: menu near L0 %.3f L1 %.3f L2 %.3f | L2 bil %.3f | no tilt near %.3f bil %.3f "
               "ms\n",
               dir ? "out" : "in ", lsum[dir][0] / 25, lsum[dir][1] / 25, lsum[dir][2] / 25, lsum[dir][3] / 25,
               tilt[dir][0] / 25, tilt[dir][1] / 25);
    for (int dir = 0; dir < 2; dir++)
        for (int i = 1; i < 26; i++) {
            fx t = dir ? kOne - frame_t(i) : frame_t(i);
            Projection pq = qp_projection(t), pm = menu_projection(t);
            MipDraw d = mip_qp(lq, page.surface(), pq, qp_a5(t), MipForm::Nearest, mip_pick(kQp, pq, kMipSwitch), sc);
            mip_ground(page.surface(), d.r, tok::color_bg);
            int lm1 = mip_pick(kScreen, pm, kMipSwitch);
            double cp = median_ms(reps, [&] { dst.pix = page.pix; });
            double m = std::max(0.0, median_ms(reps, [&] {
                                         dst.pix = page.pix;
                                         mip_menu(lm, dst.surface(), pm, menu_a5(t), MipForm::Nearest, lm1, sc, d.r);
                                     }) - cp);
            int px = area(projected_bounds(kScreen, pm).intersect(kScreen));
            printf("frame %s %2d t %.3f angle %.2f menu near L%d %6d px %7.3f ms %6.1f ns/px\n", dir ? "out" : "in ", i,
                   t / 65536.0, pm.angle / 65536.0, lm1, px, m, m * 1e6 / std::max(1, px));
        }
    {
        C16 mc(menu);
        mc.fill({px(tok::homeBarX), px(fx_int(134)), px(tok::homeBarX + tok::focus_barWidth), px(fx_int(172))}, 0xFFFFFF);
    }
    mip_build(ms, menu.mask.data(), kScreen, tok::color_bg, menu1);
    mip_blocks(ms, menu.mask.data(), kScreen, tok::color_bg, kScreen, menu0);
    Rect bar{px(tok::homeBarX), px(fx_int(134)), px(tok::homeBarX + tok::focus_barWidth), px(fx_int(172))};
    Level16 qp1c;
    MipBlocks qp0;
    mip_alloc(qp1c, kQp, true);
    printf("build qp blocks0 %.3f ms\n",
           median_ms(reps, [&] { mip_blocks(qs, qp.mask.data(), kQp, tok::color_bg, kQp, qp0); }));
    printf("build qp level1 coverage %.3f ms\n",
           median_ms(reps, [&] { mip_build(qs, qp.mask.data(), kQp, tok::color_bg, qp1c); }));
    Layer16 lqm{mip_view(qs, qp.mask.data(), kQp, tok::color_bg, &qp0), mip_view(qp1c)};
    Layer16 lb{mip_view(ms, menu.mask.data(), bar, tok::color_bg), View16{}};
    Layer16 ink = lm;
    ink.l0.src = Rect{bar.x0 - 2, 0, kPortraitW, kPortraitH};
    double zsum[2][2] = {};
    for (int dir = 0; dir < 2; dir++)
        for (int i = 1; i < 26; i++) {
            fx t = dir ? kOne - frame_t(i) : frame_t(i);
            Projection pq = qp_projection(t), pm = menu_projection(t);
            int lq1 = mip_pick(kQp, pq, kMipSwitch), lm1 = mip_pick(kScreen, pm, kMipSwitch);
            int ab = alpha5(alpha256(fx_mul(kOne + fx_mul(t, tok::motion_quickplayAlpha - kOne), kOne - t)));
            double before = median_ms(reps, [&] {
                MipDraw d = mip_qp(lq, dst.surface(), pq, qp_a5(t), MipForm::Nearest, lq1, sc);
                mip_ground(dst.surface(), d.r, tok::color_bg);
                mip_menu(lm, dst.surface(), pm, menu_a5(t), MipForm::Nearest, lm1, sc, d.r);
            });
            double after = median_ms(reps, [&] {
                mip_pan(lqm, ink, dst.surface(), pq, qp_a5(t), MipForm::Nearest, lq1, pm, menu_a5(t), MipForm::Nearest,
                        lm1, tok::color_bg, sc);
                if (ab > 0)
                    mip_menu(lb, dst.surface(), pm, ab, MipForm::Nearest, 0, sc, kScreen);
            });
            zsum[dir][0] += before;
            zsum[dir][1] += after;
            printf("order %s %2d t %.3f qp over menu: before %7.3f ms after %7.3f ms\n", dir ? "out" : "in ", i,
                   t / 65536.0, before, after);
        }
    for (int dir = 0; dir < 2; dir++)
        printf("order %s mean per frame: before %.3f after %.3f ms\n", dir ? "out" : "in ", zsum[dir][0] / 25,
               zsum[dir][1] / 25);
    int rr = px(tok::homeRingSize) / 2 + 1, rcx = px(tok::homeRingX), rcy = px(tok::homeRingY);
    int ra = alpha256(tok::alpha_mid);
    L16 ring(2 * rr, 2 * rr);
    {
        C16 rc(ring);
        rc.ground(rc.surface().rect(), tok::color_bg);
        rc.frame_aa({64, 64, (2 * rr - 1) * 64, (2 * rr - 1) * 64}, {4 * 64, 4 * 64, (2 * rr - 4) * 64, (2 * rr - 4) * 64},
                    kWhite, ra);
        rc.fill_aa({rr * 64 - 4 * 64, rr * 64 - 6 * 64, rr * 64 + 5 * 64, rr * 64 + 6 * 64}, kWhite, ra);
    }
    Layer16 lr{mip_view(ring.surface(), ring.mask.data(), rcx - rr, rcy - rr, tok::color_bg), View16{}};
    {
        Layer live(2 * rr, 2 * rr);
        int size = px(tok::homeRingSize);
        auto draw = [&](GlyphCache& gc) {
            Canvas c(live);
            c.ground(c.surface().rect(), tok::color_bg);
            draw_centered(c, gc.ring(size, px(tok::homeRingStroke)), rr, rr, kWhite, ra);
            draw_centered(c, gc.glyph("play", size / 2), rr, rr, kWhite, ra);
        };
        GlyphCache cold;
        int64_t a = now_ns();
        draw(cold);
        double first = (now_ns() - a) / 1e6;
        printf("ring layer %dx%d draw %.3f ms, first with an empty glyph cache %.3f ms\n", 2 * rr, 2 * rr,
               median_ms(reps, [&] { draw(cold); }), first);
    }
    double rsum[2][2][2] = {};
    for (int dir = 0; dir < 2; dir++)
        for (int i = 1; i < 26; i++) {
            fx t = dir ? kOne - frame_t(i) : frame_t(i);
            Projection pq = qp_projection(t), pm = menu_projection(t);
            int lq1 = mip_pick(kQp, pq, kMipSwitch), lm1 = mip_pick(kScreen, pm, kMipSwitch);
            int ab = alpha5(alpha256(fx_mul(kOne + fx_mul(t, tok::motion_quickplayAlpha - kOne), kOne - t)));
            int rpx = area(projected_bounds(lr.l0.src, pm).intersect(kScreen));
            double r[2][2];
            for (int f = 0; f < 2; f++)
                for (int with = 0; with < 2; with++)
                    r[f][with] = median_ms(reps, [&] {
                        mip_pan(lqm, ink, dst.surface(), pq, qp_a5(t), forms[f], lq1, pm, menu_a5(t), forms[f], lm1,
                                tok::color_bg, sc, with ? lr : Layer16{}, with ? ab : 0);
                    });
            for (int f = 0; f < 2; f++)
                for (int with = 0; with < 2; with++)
                    rsum[dir][f][with] += r[f][with];
            printf("ring %s %2d t %.3f a5 %2d %4d px | near %7.3f to %7.3f ms | bil %7.3f to %7.3f ms\n",
                   dir ? "out" : "in ", i, t / 65536.0, ab, rpx, r[0][0], r[0][1], r[1][0], r[1][1]);
        }
    for (int dir = 0; dir < 2; dir++)
        printf("ring %s mean per frame: near %.3f to %.3f (+%.3f) | bil %.3f to %.3f (+%.3f) ms\n", dir ? "out" : "in ",
               rsum[dir][0][0] / 25, rsum[dir][0][1] / 25, (rsum[dir][0][1] - rsum[dir][0][0]) / 25, rsum[dir][1][0] / 25,
               rsum[dir][1][1] / 25, (rsum[dir][1][1] - rsum[dir][1][0]) / 25);
    printf("ground %.3f ms\n", median_ms(reps, [&] { mip_ground(dst.surface(), kQp, tok::color_bg); }));
    SpriteT<R565, Rows> sp;
    Projection end_m = menu_projection(kOne), end_q = qp_projection(0);
    for (int f = 0; f < 2; f++) {
        printf("sprite menu %s %.3f ms\n", fname[f], median_ms(reps, [&] {
                   mip_sprite(lm, end_m, forms[f], mip_pick(kScreen, end_m, kMipSwitch), sc, sp);
               }));
        printf("sprite peek %s %.3f ms\n", fname[f], median_ms(reps, [&] {
                   mip_sprite(lq, end_q, forms[f], mip_pick(kQp, end_q, kMipSwitch), sc, sp);
               }));
    }
    uint32_t h = 2166136261u;
    for (uint16_t p : dst.pix)
        h = (h ^ p) * 16777619u;
    printf("check %08x\n", h);
    return 0;
}
