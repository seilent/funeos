#include <algorithm>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <time.h>
#include <vector>

#include "../gfx/canvas.h"
#include "../gfx/compose.h"
#include "../gfx/kernels.h"
#include "../gfx/mip.h"
#include "../ui/qppan.h"

using namespace fd;

namespace {

constexpr int kRuns = 30;
uint32_t bg = 0x101010;

int64_t now_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

uint32_t seed = 0x12345678;

uint32_t rnd()
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

void layer(std::vector<uint32_t>& v, int bg_share)
{
    for (auto& p : v)
        p = (int)(rnd() % 100) < bg_share ? bg : rnd() & 0xFFFFFF;
}

bool load(const char* path, std::vector<uint32_t>& v)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return false;
    std::vector<uint32_t> rows(v.size());
    bool ok = fread(rows.data(), 4, rows.size(), f) == rows.size();
    fclose(f);
    SurfaceT<X888, Rot> s{v.data(), kPortraitH};
    for (int y = 0; y < kPortraitH; y++)
        for (int x = 0; x < kPortraitW; x++)
            s.at(x, y) = rows[(size_t)y * kPortraitW + x] & 0xFFFFFF;
    return ok;
}

void bench(const char* name, const std::function<void()>& f)
{
    std::vector<int64_t> t;
    f();
    for (int i = 0; i < kRuns; i++) {
        int64_t a = now_ns();
        f();
        t.push_back(now_ns() - a);
    }
    std::sort(t.begin(), t.end());
    printf("RESULT %-34s p50 %7.2f ms  p95 %7.2f ms  min %7.2f ms\n", name, t[t.size() / 2] / 1e6,
           t[t.size() * 95 / 100] / 1e6, t.front() / 1e6);
    fflush(stdout);
}

template <class A, class B>
void same(const char* name, const A& a, const B& b)
{
    bool eq = true;
    for (int y = 0; y < kPortraitH && eq; y++)
        for (int x = 0; x < kPortraitW && eq; x++)
            eq = a.at(x, y) == b.at(x, y);
    printf("RESULT %-34s equal %s\n", name, eq ? "yes" : "NO");
}

Projection menu_at(fx t)
{
    Projection pr;
    pr.x = to_px(fx_mul(t, tok::motion_quickplayMenuX));
    pr.y = to_px(fx_mul(t, tok::motion_quickplayMenuY));
    pr.scale = kOne + fx_mul(t, tok::motion_quickplayScale - kOne);
    pr.angle = fx_mul(t, tok::motion_quickplayAngle);
    pr.hinge = fx_floor(kPortraitW * pr.scale);
    pr.d = px(tok::motion_perspective);
    return pr;
}

Projection qp_at(fx t)
{
    Projection pr;
    pr.x = to_px(fx_mul(kOne - t, tok::qpPeekX));
    pr.y = to_px(fx_mul(kOne - t, tok::qpPeekY));
    pr.scale = tok::qpPeekScale + fx_mul(kOne - tok::qpPeekScale, t);
    return pr;
}

}

int main(int argc, char** argv)
{
    size_t n = (size_t)kPortraitW * kPortraitH;
    std::vector<uint32_t> menu(n), qp(n), a(n), b(n);
    if (argc > 2) {
        bg = tok::color_bg;
        if (!load(argv[1], menu) || !load(argv[2], qp)) {
            fprintf(stderr, "kernbench: want menu and qp as %dx%d XRGB rows\n", kPortraitW, kPortraitH);
            return 1;
        }
        printf("kernbench %dx%d, %d runs, layers: menu %s, qp %s, bg %06x\n", kPortraitW, kPortraitH, kRuns, argv[1],
               argv[2], bg);
    } else {
        layer(menu, 85);
        layer(qp, 30);
        printf("kernbench %dx%d, %d runs, layers: menu 85%% bg, qp 30%% bg\n", kPortraitW, kPortraitH, kRuns);
    }
    SurfaceT<X888, Rot> pm{menu.data(), kPortraitH}, pq{qp.data(), kPortraitH}, pb{b.data(), kPortraitH};
    std::vector<uint32_t> rm(n), rq(n), rb(n);
    for (int y = 0; y < kPortraitH; y++)
        for (int x = 0; x < kPortraitW; x++) {
            rm[(size_t)y * kPortraitW + x] = pm.at(x, y);
            rq[(size_t)y * kPortraitW + x] = pq.at(x, y);
        }
    Surface sm{rm.data(), kPortraitW}, sq{rq.data(), kPortraitW}, sa{a.data(), kPortraitW};
    SurfaceT<X888, Rows> rpm{rm.data(), kPortraitW}, rpq{rq.data(), kPortraitW}, rpb{rb.data(), kPortraitW};
    Rect qpr{0, 0, px(home_lay().qp_w), kPortraitH};
    std::vector<uint8_t> mm(n);
    for (size_t i = 0; i < n; i++)
        mm[i] = rm[i] == bg ? 0 : 255;
    printf("kernbench mip menu mask is binary: 255 where the menu layer is not bg %06x, no partial coverage\n", bg);
    MipLevelT<X888> mq1, mm1;
    MipBlocks mm0;
    MipScratch msc;
    mip_alloc(mq1, qpr, false);
    mip_alloc(mm1, kScreen, true);
    bench("mip build menu level1 blocks0", [&] {
        mip_build(rpm, mm.data(), kScreen, bg, mm1);
        mip_blocks(rpm, mm.data(), kScreen, bg, kScreen, mm0);
    });
    bench("mip build qp level1", [&] { mip_build(rpq, nullptr, qpr, bg, mq1); });
    MipLayerT<X888> mlq{mip_view(rpq, nullptr, qpr, bg), mip_view(mq1)};
    MipLayerT<X888> mlm{mip_view(rpm, mm.data(), kScreen, bg, &mm0), mip_view(mm1)};

    Canvas ca(sa);
    bench("fill current", [&] { ca.fill(kScreen, bg); });
    bench("fill new", [&] { kern::fill(pb, kScreen, bg); });
    same("fill", sa, pb);
    bench("blend current", [&] { ca.blend(kScreen, 0x405060, 100); });
    bench("blend new", [&] { kern::blend(pb, kScreen, 0x405060, 100); });
    same("blend", sa, pb);

    for (int q : {1, 2, 3}) {
        fx t = kOne * q / 4;
        Projection m = menu_at(t), p = qp_at(t);
        int ma = alpha256(kOne + fx_mul(t, tok::motion_quickplayAlpha - kOne));
        int pa = alpha256(tok::qpPeekAlpha + fx_mul(kOne - tok::qpPeekAlpha, t));
        Rect mo = projected_bounds(kScreen, m).intersect(kScreen);
        Rect po = projected_bounds(qpr, p).intersect(kScreen);
        char nm[80];
        auto frame_old = [&] {
            ca.fill(kScreen, bg);
            project(sq, qpr, sa, kScreen, p, bg, pa);
            project(sm, kScreen, sa, kScreen, m, bg, ma);
        };
        auto frame_new = [&](const auto& sq2, const auto& sm2, const auto& d) {
            kern::fill(d, kScreen, bg);
            kern::project(sq2, qpr, d, po, p, bg, pa);
            kern::project(sm2, kScreen, d, mo, m, bg, ma);
        };
        snprintf(nm, sizeof nm, "menu t%d/4 current", q);
        bench(nm, [&] { project(sm, kScreen, sa, kScreen, m, bg, ma); });
        snprintf(nm, sizeof nm, "menu t%d/4 new", q);
        bench(nm, [&] { kern::project(pm, kScreen, pb, mo, m, bg, ma); });
        snprintf(nm, sizeof nm, "qp t%d/4 current", q);
        bench(nm, [&] { project(sq, qpr, sa, kScreen, p, bg, pa); });
        snprintf(nm, sizeof nm, "qp t%d/4 new", q);
        bench(nm, [&] { kern::project(pq, qpr, pb, po, p, bg, pa); });
        snprintf(nm, sizeof nm, "frame t%d/4 current", q);
        bench(nm, frame_old);
        snprintf(nm, sizeof nm, "frame t%d/4 new", q);
        bench(nm, [&] { frame_new(pq, pm, pb); });
        frame_old();
        frame_new(pq, pm, pb);
        snprintf(nm, sizeof nm, "frame t%d/4 current = rot new", q);
        same(nm, sa, pb);
        snprintf(nm, sizeof nm, "frame t%d/4 rows new", q);
        bench(nm, [&] { frame_new(rpq, rpm, rpb); });
        snprintf(nm, sizeof nm, "frame t%d/4 rows new = current", q);
        same(nm, rpb, sa);
        int lq = mip_pick(qpr, p, kMipSwitch), lm = mip_pick(kScreen, m, kMipSwitch);
        for (MipForm f : {MipForm::Bilinear, MipForm::Nearest}) {
            snprintf(nm, sizeof nm, "frame t%d/4 mip %s L%d L%d", q, f == MipForm::Bilinear ? "bil" : "near", lq, lm);
            bench(nm, [&] {
                MipDraw d = mip_qp(mlq, rpb, p, pa, f, lq, tok::color_bg, msc);
                mip_ground(rpb, d.r, bg);
                mip_menu(mlm, rpb, m, ma, f, lm, msc, d.r);
            });
            MipDraw dq = mip_qp(mlq, rpb, p, pa, f, lq, tok::color_bg, msc);
            mip_ground(rpb, dq.r, bg);
            std::vector<uint32_t> page = rb;
            if (q == 1 && f == MipForm::Bilinear)
                bench("page copy, subtract from menu", [&] { std::copy(page.begin(), page.end(), rb.begin()); });
            snprintf(nm, sizeof nm, "menu t%d/4 mip %s L%d", q, f == MipForm::Bilinear ? "bil" : "near", lm);
            bench(nm, [&] {
                std::copy(page.begin(), page.end(), rb.begin());
                mip_menu(mlm, rpb, m, ma, f, lm, msc, dq.r);
            });
            uint32_t h = 2166136261u;
            for (uint32_t v : rb)
                h = (h ^ v) * 16777619u;
            snprintf(nm, sizeof nm, "frame t%d/4 mip %s", q, f == MipForm::Bilinear ? "bil" : "near");
            printf("RESULT %-34s fnv %08x\n", nm, h);
        }
        if (q == 2) {
            frame_new(rpq, rpm, rpb);
            std::vector<uint32_t> ref = rb;
            MipDraw d = mip_qp(mlq, rpb, p, pa, MipForm::Bilinear, lq, tok::color_bg, msc);
            mip_ground(rpb, d.r, bg);
            mip_menu(mlm, rpb, m, ma, MipForm::Bilinear, lm, msc, d.r);
            int64_t sum = 0, far = 0;
            for (size_t i = 0; i < n; i++)
                for (int sh = 0; sh < 24; sh += 8) {
                    int e = std::abs((int)(rb[i] >> sh & 255) - (int)(ref[i] >> sh & 255));
                    sum += e;
                    far += e > 32;
                }
            double mean = (double)sum / (3.0 * n), share = 100.0 * far / (3.0 * n);
            printf("RESULT %-34s mean %.2f LSB, %.2f%% lanes over 32, sane %s\n", "frame t2/4 mip bil vs project", mean,
                   share, mean < 8 && share < 5 ? "yes" : "NO");
        }
    }
    return 0;
}
