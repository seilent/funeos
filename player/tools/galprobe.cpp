#include "../gfx/bgal.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

namespace {

struct g2d_buf {
    void* handle;
    void* vaddr;
    int paddr;
    int size;
};

struct g2d_surface {
    int format;
    int planes[3];
    int left, top, right, bottom;
    int stride, width, height;
    int blendfunc;
    int global_alpha;
    int clrcolor;
    int rot;
};

enum { G2D_BGRA8888 = 3, G2D_BGRX8888 = 4 };
enum { G2D_ONE = 1, G2D_ONE_MINUS_SRC_ALPHA = 3 };
enum { G2D_BLEND = 0 };
enum { G2D_ROTATION_0 = 0, G2D_ROTATION_90 = 1 };

const int kW = 720, kH = 1280, kPx = kW * kH;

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

inline uint32_t mul_un8(uint32_t a, uint32_t b)
{
    uint32_t t = a * b + 0x80;
    return (t + (t >> 8)) >> 8;
}

g2d_surface surface(const g2d_buf* b, int format, int w, int h)
{
    g2d_surface s{};
    s.format = format;
    s.planes[0] = b->paddr;
    s.right = w;
    s.bottom = h;
    s.stride = w;
    s.width = w;
    s.height = h;
    s.global_alpha = 255;
    return s;
}

int compare(const char* name, const uint32_t* got, const std::vector<uint32_t>& want, uint32_t mask)
{
    int diff = 0, worst = 0, first = -1;
    for (int i = 0; i < kPx; i++) {
        uint32_t x = got[i] & mask, y = want[i] & mask;
        if (x == y)
            continue;
        if (first < 0)
            first = i;
        diff++;
        for (int k = 0; k < 32; k += 8)
            worst = std::max(worst, std::abs((int)(x >> k & 0xFF) - (int)(y >> k & 0xFF)));
    }
    printf("RESULT match %s diff_px %d max_channel_diff %d", name, diff, worst);
    if (first >= 0)
        printf(" first %d got 0x%08x want 0x%08x", first, got[first], want[first]);
    printf("\n");
    return worst;
}

void timed(const char* name, bgal::G2dApi& api, void* handle, g2d_surface& src, g2d_surface& dst)
{
    std::vector<int64_t> t;
    for (int i = 0; i < 50; i++) {
        int64_t a = now_ns();
        api.blit(handle, &src, &dst);
        api.finish(handle);
        t.push_back(now_ns() - a);
    }
    std::sort(t.begin(), t.end());
    printf("RESULT time %s p50 %.3f ms p95 %.3f ms min %.3f ms max %.3f ms\n", name, t[25] / 1e6, t[47] / 1e6,
           t[0] / 1e6, t[49] / 1e6);
}

void over720(bgal::G2dApi& api, void* handle, g2d_buf* sb, g2d_buf* db)
{
    auto g2d_enable = (int (*)(void*, int))bgal::sym("g2d_enable");
    auto g2d_disable = (int (*)(void*, int))bgal::sym("g2d_disable");
    if (!g2d_enable || !g2d_disable) {
        printf("RESULT over enable missing\n");
        return;
    }
    std::vector<uint32_t> src(kPx), base(kPx), want(kPx);
    for (auto& p : base)
        p = rnd() | 0xFF000000;
    for (auto& p : src) {
        uint32_t v = rnd(), a = v >> 24;
        p = a << 24 | mul_un8(v >> 16 & 0xFF, a) << 16 | mul_un8(v >> 8 & 0xFF, a) << 8 | mul_un8(v & 0xFF, a);
    }
    for (int i = 0; i < kPx; i++) {
        uint32_t sp = src[i], dp = base[i], ia = 255 - (sp >> 24), o = 0;
        for (int k = 0; k < 32; k += 8)
            o |= std::min(mul_un8(dp >> k & 0xFF, ia) + (sp >> k & 0xFF), 255u) << k;
        want[i] = o;
    }
    memcpy(sb->vaddr, src.data(), kPx * 4);
    memcpy(db->vaddr, base.data(), kPx * 4);
    g2d_surface s = surface(sb, G2D_BGRA8888, kW, kH);
    g2d_surface d = surface(db, G2D_BGRX8888, kW, kH);
    s.blendfunc = G2D_ONE;
    d.blendfunc = G2D_ONE_MINUS_SRC_ALPHA;
    if (g2d_enable(handle, G2D_BLEND) != 0) {
        printf("RESULT over enable fail %s\n", bgal::last_error());
        return;
    }
    if (api.blit(handle, &s, &d) != 0 || api.finish(handle) != 0) {
        printf("RESULT over blit fail %s\n", bgal::last_error());
        g2d_disable(handle, G2D_BLEND);
        return;
    }
    int worst = compare("over cpu", (uint32_t*)db->vaddr, want, 0xFFFFFF);
    printf("RESULT over %s\n", worst <= 1 ? "ok" : "mismatch");
    timed("over", api, handle, s, d);
    g2d_disable(handle, G2D_BLEND);
}

void rot720(bgal::G2dApi& api, void* handle, g2d_buf* sb, g2d_buf* db)
{
    std::vector<uint32_t> src(kPx), cw(kPx), ccw(kPx);
    for (auto& p : src)
        p = rnd() | 0xFF000000;
    for (int y = 0; y < kW; y++)
        for (int x = 0; x < kH; x++) {
            uint32_t v = src[y * kH + x];
            cw[x * kW + (kW - 1 - y)] = v;
            ccw[(kH - 1 - x) * kW + y] = v;
        }
    memcpy(sb->vaddr, src.data(), kPx * 4);
    memset(db->vaddr, 0, kPx * 4);
    g2d_surface s = surface(sb, G2D_BGRX8888, kH, kW);
    g2d_surface d = surface(db, G2D_BGRX8888, kW, kH);
    s.blendfunc = G2D_ONE;
    d.rot = G2D_ROTATION_90;
    if (api.blit(handle, &s, &d) != 0 || api.finish(handle) != 0) {
        printf("RESULT rot blit fail %s\n", bgal::last_error());
        return;
    }
    int a = compare("rot cw", (uint32_t*)db->vaddr, cw, 0xFFFFFF);
    int b = compare("rot ccw", (uint32_t*)db->vaddr, ccw, 0xFFFFFF);
    printf("RESULT rot %s\n", a == 0 ? "cw" : b == 0 ? "ccw" : "mismatch");
    timed("rot", api, handle, s, d);
}

}

int main(int argc, char** argv)
{
    const char* gal = argc > 1 ? argv[1] : "/vendor/lib64/libGAL.so";
    const char* g2d = argc > 2 ? argv[2] : "/vendor/lib64/libg2d.so";

    bgal::G2dApi api{};
    if (!bgal::load(gal, g2d, &api)) {
        printf("RESULT load fail %s\n", bgal::last_error());
        return 1;
    }
    bgal::thread_init();
    printf("RESULT load ok open=%p clear=%p alloc=%p finish=%p\n", (void*)api.open, (void*)api.clear,
           bgal::sym("g2d_alloc"), (void*)api.finish);

    void* handle = nullptr;
    if (api.open(&handle) != 0 || !handle) {
        printf("RESULT open fail %s\n", bgal::last_error());
        return 1;
    }
    printf("RESULT open ok handle=%p\n", handle);

    auto g2d_alloc = (g2d_buf * (*)(int, int)) bgal::sym("g2d_alloc");
    auto g2d_free = (int (*)(g2d_buf*))bgal::sym("g2d_free");
    if (!g2d_alloc || !g2d_free) {
        printf("RESULT alloc missing\n");
        return 1;
    }

    const int w = 64, h = 64;
    g2d_buf* buf = g2d_alloc(w * h * 4, 0);
    if (!buf || !buf->vaddr) {
        printf("RESULT g2d_alloc fail\n");
        return 1;
    }
    printf("RESULT alloc ok vaddr=%p paddr=0x%x size=%d\n", buf->vaddr, (unsigned)buf->paddr, buf->size);

    const uint32_t color = 0xFF203040;
    memset(buf->vaddr, 0, buf->size);
    g2d_surface s{};
    s.format = G2D_BGRX8888;
    s.planes[0] = buf->paddr;
    s.left = 0;
    s.top = 0;
    s.right = w;
    s.bottom = h;
    s.stride = w;
    s.width = w;
    s.height = h;
    s.clrcolor = (int)color;

    if (api.clear(handle, &s) != 0) {
        printf("RESULT clear call fail %s\n", bgal::last_error());
        return 1;
    }
    if (api.finish(handle) != 0) {
        printf("RESULT finish fail %s\n", bgal::last_error());
        return 1;
    }

    uint32_t* px = (uint32_t*)buf->vaddr;
    int bad = 0;
    uint32_t first = px[0];
    for (int i = 0; i < w * h; i++)
        if (px[i] != first)
            bad++;
    printf("RESULT clear done first=0x%08x set_color=0x%08x nonuniform_px=%d\n", first, color, bad);

    g2d_free(buf);

    g2d_buf* big = g2d_alloc(720 * 1280 * 4, 0);
    if (big && big->vaddr) {
        g2d_surface b{};
        b.format = G2D_BGRX8888;
        b.planes[0] = big->paddr;
        b.right = 720;
        b.bottom = 1280;
        b.stride = 720;
        b.width = 720;
        b.height = 1280;
        b.clrcolor = (int)color;
        std::vector<int64_t> t;
        for (int i = 0; i < 50; i++) {
            int64_t a = now_ns();
            api.clear(handle, &b);
            api.finish(handle);
            t.push_back(now_ns() - a);
        }
        std::sort(t.begin(), t.end());
        printf("RESULT clear720 p50 %.3f ms p95 %.3f ms\n", t[25] / 1e6, t[47] / 1e6);
        g2d_buf* src = g2d_alloc(kPx * 4, 0);
        if (src && src->vaddr && api.blit) {
            over720(api, handle, src, big);
            rot720(api, handle, src, big);
            g2d_free(src);
        } else {
            printf("RESULT src alloc or blit missing\n");
        }
        g2d_free(big);
    }

    if (api.close)
        api.close(handle);
    return 0;
}
