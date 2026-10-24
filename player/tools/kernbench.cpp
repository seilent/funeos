#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <time.h>
#include <vector>

#include "../gfx/canvas.h"
#include "../gfx/compose.h"
#include "../gfx/kernels.h"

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
    Surface s{v.data(), kMemW};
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

void same(const char* name, const std::vector<uint32_t>& a, const std::vector<uint32_t>& b)
{
    printf("RESULT %-34s equal %s\n", name, a == b ? "yes" : "NO");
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
    Surface sm{menu.data(), kMemW}, sq{qp.data(), kMemW}, sa{a.data(), kMemW};
    SurfaceT<X888, Rot> pm{menu.data(), kMemW}, pq{qp.data(), kMemW}, pb{b.data(), kMemW};
    std::vector<uint32_t> rm(n), rq(n), rb(n);
    for (int y = 0; y < kPortraitH; y++)
        for (int x = 0; x < kPortraitW; x++) {
            rm[(size_t)y * kPortraitW + x] = sm.at(x, y);
            rq[(size_t)y * kPortraitW + x] = sq.at(x, y);
        }
    SurfaceT<X888, Rows> rpm{rm.data(), kPortraitW}, rpq{rq.data(), kPortraitW}, rpb{rb.data(), kPortraitW};
    Rect qpr{0, 0, px(tok::qpW), kPortraitH};

    Canvas ca(sa);
    bench("fill current", [&] { ca.fill(kScreen, bg); });
    bench("fill new", [&] { kern::fill(pb, kScreen, bg); });
    same("fill", a, b);
    bench("blend current", [&] { ca.blend(kScreen, 0x405060, 100); });
    bench("blend new", [&] { kern::blend(pb, kScreen, 0x405060, 100); });
    same("blend", a, b);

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
        snprintf(nm, sizeof nm, "frame t%d/4 rot", q);
        same(nm, a, b);
        snprintf(nm, sizeof nm, "frame t%d/4 rows new", q);
        bench(nm, [&] { frame_new(rpq, rpm, rpb); });
        bool eq = true;
        for (int y = 0; y < kPortraitH && eq; y++)
            for (int x = 0; x < kPortraitW; x++)
                if (rb[(size_t)y * kPortraitW + x] != sa.at(x, y)) {
                    eq = false;
                    break;
                }
        snprintf(nm, sizeof nm, "frame t%d/4 rows", q);
        printf("RESULT %-34s equal %s\n", nm, eq ? "yes" : "NO");
    }
    return 0;
}
