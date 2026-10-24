#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <pixman.h>
#include <pthread.h>
#include <thread>
#include <time.h>
#include <vector>

namespace {

constexpr int kW = 720, kH = 1280, kPx = kW * kH, kRuns = 50, kThreads = 4;
constexpr uint32_t kClear = 0xFF203040;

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

struct Bufs {
    std::vector<uint32_t> src, argb, big, dst;
};

void c_clear(uint32_t* d, int y0, int y1)
{
    for (int i = y0 * kW; i < y1 * kW; i++)
        d[i] = kClear;
}

void c_copy(uint32_t* d, const uint32_t* s, int y0, int y1)
{
    for (int i = y0 * kW; i < y1 * kW; i++)
        d[i] = s[i];
}

void c_over(uint32_t* d, const uint32_t* s, int y0, int y1)
{
    for (int i = y0 * kW; i < y1 * kW; i++) {
        uint32_t sp = s[i], dp = d[i], ia = 255 - (sp >> 24), o = 0;
        for (int k = 0; k < 32; k += 8) {
            uint32_t v = mul_un8(dp >> k & 0xFF, ia) + (sp >> k & 0xFF);
            o |= std::min(v, 255u) << k;
        }
        d[i] = o;
    }
}

void c_down(uint32_t* d, const uint32_t* s, int y0, int y1)
{
    for (int y = y0; y < y1; y++) {
        const uint32_t* a = s + (size_t)y * 2 * kW * 2;
        const uint32_t* b = a + kW * 2;
        uint32_t* o = d + (size_t)y * kW;
        for (int x = 0; x < kW; x++) {
            uint32_t p = a[2 * x], q = a[2 * x + 1], r = b[2 * x], t = b[2 * x + 1], v = 0;
            for (int k = 0; k < 32; k += 8)
                v |= (((p >> k & 0xFF) + (q >> k & 0xFF) + (r >> k & 0xFF) + (t >> k & 0xFF)) >> 2) << k;
            o[x] = v;
        }
    }
}

struct Imgs {
    pixman_image_t *src, *argb, *big, *dst;
};

Imgs images(Bufs& b)
{
    Imgs m;
    m.src = pixman_image_create_bits(PIXMAN_x8r8g8b8, kW, kH, b.src.data(), kW * 4);
    m.argb = pixman_image_create_bits(PIXMAN_a8r8g8b8, kW, kH, b.argb.data(), kW * 4);
    m.big = pixman_image_create_bits(PIXMAN_a8r8g8b8, kW * 2, kH * 2, b.big.data(), kW * 8);
    m.dst = pixman_image_create_bits(PIXMAN_x8r8g8b8, kW, kH, b.dst.data(), kW * 4);
    pixman_transform_t t;
    pixman_transform_init_scale(&t, pixman_int_to_fixed(2), pixman_int_to_fixed(2));
    pixman_image_set_transform(m.big, &t);
    pixman_image_set_filter(m.big, PIXMAN_FILTER_BILINEAR, nullptr, 0);
    return m;
}

void unref(Imgs& m)
{
    pixman_image_unref(m.src);
    pixman_image_unref(m.argb);
    pixman_image_unref(m.big);
    pixman_image_unref(m.dst);
}

enum Op { kOpClear, kOpCopy, kOpOver, kOpDown, kOps };
const char* const kOpName[kOps] = {"clear", "copy", "over", "down2x"};

void run_c(Op op, Bufs& b, int y0, int y1)
{
    switch (op) {
    case kOpClear: c_clear(b.dst.data(), y0, y1); break;
    case kOpCopy: c_copy(b.dst.data(), b.src.data(), y0, y1); break;
    case kOpOver: c_over(b.dst.data(), b.argb.data(), y0, y1); break;
    default: c_down(b.dst.data(), b.big.data(), y0, y1); break;
    }
}

void run_px(Op op, Bufs& b, const Imgs& m, int y0, int y1)
{
    int h = y1 - y0;
    switch (op) {
    case kOpClear: pixman_fill(b.dst.data(), kW, 32, 0, y0, kW, h, kClear); break;
    case kOpCopy: pixman_image_composite32(PIXMAN_OP_SRC, m.src, nullptr, m.dst, 0, y0, 0, 0, 0, y0, kW, h); break;
    case kOpOver: pixman_image_composite32(PIXMAN_OP_OVER, m.argb, nullptr, m.dst, 0, y0, 0, 0, 0, y0, kW, h); break;
    default: pixman_image_composite32(PIXMAN_OP_SRC, m.big, nullptr, m.dst, 0, y0, 0, 0, 0, y0, kW, h); break;
    }
}

struct Pool {
    pthread_barrier_t start, done;
    std::function<void(int)> job;
    bool quit = false;
    std::vector<std::thread> threads;

    Pool()
    {
        pthread_barrier_init(&start, nullptr, kThreads);
        pthread_barrier_init(&done, nullptr, kThreads);
        for (int i = 1; i < kThreads; i++)
            threads.emplace_back([this, i] {
                for (;;) {
                    pthread_barrier_wait(&start);
                    if (quit)
                        return;
                    job(i);
                    pthread_barrier_wait(&done);
                }
            });
    }

    void run(const std::function<void(int)>& f)
    {
        job = f;
        pthread_barrier_wait(&start);
        job(0);
        pthread_barrier_wait(&done);
    }

    ~Pool()
    {
        quit = true;
        pthread_barrier_wait(&start);
        for (auto& t : threads)
            t.join();
        pthread_barrier_destroy(&start);
        pthread_barrier_destroy(&done);
    }
};

int band(int i) { return kH * i / kThreads; }

void reset(Bufs& b, const std::vector<uint32_t>& base) { std::copy(base.begin(), base.end(), b.dst.begin()); }

void time_it(const char* op, const char* impl, const std::function<void()>& f)
{
    std::vector<int64_t> t;
    f();
    for (int i = 0; i < kRuns; i++) {
        int64_t a = now_ns();
        f();
        t.push_back(now_ns() - a);
    }
    std::sort(t.begin(), t.end());
    printf("RESULT time %-6s %-8s p50 %7.3f ms  p95 %7.3f ms  min %7.3f ms  max %7.3f ms\n", op, impl,
           t[t.size() / 2] / 1e6, t[t.size() * 95 / 100] / 1e6, t.front() / 1e6, t.back() / 1e6);
    fflush(stdout);
}

void compare(const char* op, const char* what, const std::vector<uint32_t>& a, const std::vector<uint32_t>& b)
{
    int diff = 0, worst = 0;
    for (int i = 0; i < kPx; i++) {
        uint32_t x = a[i] & 0xFFFFFF, y = b[i] & 0xFFFFFF;
        if (x == y)
            continue;
        diff++;
        for (int k = 0; k < 24; k += 8)
            worst = std::max(worst, std::abs((int)(x >> k & 0xFF) - (int)(y >> k & 0xFF)));
    }
    printf("RESULT match %-6s %-14s diff_px %d max_channel_diff %d\n", op, what, diff, worst);
}

}

int main()
{
    printf("blitbench %dx%d XRGB8888, %d runs, pixman %s, %d threads\n", kW, kH, kRuns, pixman_version_string(),
           kThreads);
    std::vector<uint32_t> base(kPx);
    for (auto& p : base)
        p = rnd();
    Bufs bufs[2];
    bufs[0].src.resize(kPx);
    bufs[0].argb.resize(kPx);
    bufs[0].big.resize((size_t)kPx * 4);
    for (auto& p : bufs[0].src)
        p = rnd() | 0xFF000000;
    for (auto& p : bufs[0].argb) {
        uint32_t v = rnd(), a = v >> 24;
        p = a << 24 | mul_un8(v >> 16 & 0xFF, a) << 16 | mul_un8(v >> 8 & 0xFF, a) << 8 | mul_un8(v & 0xFF, a);
    }
    for (auto& p : bufs[0].big)
        p = rnd() | 0xFF000000;
    bufs[0].dst = base;
    bufs[1] = bufs[0];
    Imgs one = images(bufs[0]);
    Imgs per[kThreads];
    for (int i = 0; i < kThreads; i++)
        per[i] = images(bufs[1]);
    Pool pool;
    for (int o = 0; o < kOps; o++) {
        Op op = (Op)o;
        const char* n = kOpName[o];
        time_it(n, "c1", [&] { run_c(op, bufs[0], 0, kH); });
        time_it(n, "pixman1", [&] { run_px(op, bufs[0], one, 0, kH); });
        time_it(n, "c4", [&] { pool.run([&](int i) { run_c(op, bufs[1], band(i), band(i + 1)); }); });
        time_it(n, "pixman4", [&] { pool.run([&](int i) { run_px(op, bufs[1], per[i], band(i), band(i + 1)); }); });
        reset(bufs[0], base);
        run_c(op, bufs[0], 0, kH);
        std::vector<uint32_t> c1 = bufs[0].dst;
        reset(bufs[0], base);
        run_px(op, bufs[0], one, 0, kH);
        std::vector<uint32_t> p1 = bufs[0].dst;
        reset(bufs[1], base);
        pool.run([&](int i) { run_c(op, bufs[1], band(i), band(i + 1)); });
        std::vector<uint32_t> c4 = bufs[1].dst;
        reset(bufs[1], base);
        pool.run([&](int i) { run_px(op, bufs[1], per[i], band(i), band(i + 1)); });
        compare(n, "c1-pixman1", c1, p1);
        compare(n, "c1-c4", c1, c4);
        compare(n, "pixman1-pixman4", p1, bufs[1].dst);
        reset(bufs[0], base);
        reset(bufs[1], base);
    }
    unref(one);
    for (auto& m : per)
        unref(m);
    return 0;
}
