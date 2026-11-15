#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "shared/rt.h"

enum { kRate = 44100, kBlock = 128 };

static const int64_t kNs = 1000000000;
static const int64_t kMs = 1000000;

static int64_t now_ns, slept_ns;
static int failed;

int asrsrt_clock_gettime(clockid_t id, struct timespec *ts) {
    (void)id;
    ts->tv_sec = now_ns / kNs;
    ts->tv_nsec = now_ns % kNs;
    return 0;
}

int asrsrt_nanosleep(const struct timespec *req, struct timespec *rem) {
    (void)rem;
    int64_t d = req->tv_sec * kNs + req->tv_nsec;
    slept_ns += d;
    now_ns += d;
    return 0;
}

static int64_t ns(const struct timespec *ts) {
    return ts->tv_sec * kNs + ts->tv_nsec;
}

static int64_t rate_ns(uint32_t frames) {
    return (int64_t)(frames / kRate) * kNs + kNs / kRate * (frames % kRate);
}

static int64_t debt_ns(const struct asrsync *a) {
    return now_ns - ns(&a->ts0) - rate_ns(a->frames);
}

static void expect(int c, const char *what, int64_t got, int64_t want, const char *unit) {
    if (got == want)
        return;
    printf("asrsrt: case %d: %s %lld%s, want %lld%s\n", c, what, (long long)got, unit, (long long)want, unit);
    failed++;
}

static int64_t sync_frames(struct asrsync *a, uint32_t frames) {
    slept_ns = 0;
    asrsync_sync(a, frames);
    return slept_ns;
}

static void start(struct asrsync *a) {
    now_ns = 1000 * kNs;
    asrsync_init(a, kRate);
}

static int64_t play(struct asrsync *a, uint32_t to) {
    int64_t unpaced = 0;
    while (a->frames < to)
        if (sync_frames(a, to - a->frames < kBlock ? to - a->frames : kBlock) == 0)
            unpaced++;
    return unpaced;
}

static void stall(int c, struct asrsync *a, int64_t ms) {
    uint32_t f = a->frames;
    now_ns = ns(&a->ts0) + rate_ns(f + kBlock) + ms * kMs;
    expect(c, "sleep at the stall", sync_frames(a, kBlock), 0, " ns");
    expect(c, "frames after the stall", a->frames, f + kBlock, "");
}

static void repay(int c, struct asrsync *a, int64_t debt) {
    uint32_t f1 = a->frames;
    int64_t want = 0, got = 0, off = 0;
    while (rate_ns(f1 + kBlock * (uint32_t)(want + 1)) - rate_ns(f1) <= debt)
        want++;
    while (sync_frames(a, kBlock) == 0)
        got++;
    expect(c, "unpaced syncs after the stall", got, want, "");
    expect(c, "debt after the first sleep", debt_ns(a), 0, " ns");
    for (int i = 0; i < 1000; i++) {
        uint32_t f = a->frames;
        if (sync_frames(a, kBlock) != rate_ns(f + kBlock) - rate_ns(f))
            off++;
    }
    expect(c, "syncs off 1x after the repay", off, 0, "");
}

static void steady(void) {
    struct asrsync a;
    start(&a);
    int64_t t0 = ns(&a.ts0), moved = 0, unpaced = 0;
    while (a.frames < 2 * kRate) {
        unpaced += play(&a, a.frames + kBlock < 2 * kRate ? a.frames + kBlock : 2 * kRate);
        if (ns(&a.ts0) != t0)
            moved++;
    }
    expect(1, "syncs with ts0 moved", moved, 0, "");
    expect(1, "unpaced syncs", unpaced, 0, "");
    expect(1, "clock after 2 s of frames", now_ns - t0, 2 * kNs, " ns");
}

static void long_stall(void) {
    struct asrsync a;
    start(&a);
    expect(2, "unpaced syncs before the stall", play(&a, kRate), 0, "");
    stall(2, &a, 3000);
    expect(2, "debt after the stall", debt_ns(&a), 500 * kMs, " ns");
    repay(2, &a, 500 * kMs);
}

static void short_stall(void) {
    struct asrsync a;
    start(&a);
    expect(3, "unpaced syncs before the stall", play(&a, kRate), 0, "");
    int64_t t0 = ns(&a.ts0);
    stall(3, &a, 300);
    expect(3, "ts0 move at the stall", ns(&a.ts0) - t0, 0, " ns");
    expect(3, "debt after the stall", debt_ns(&a), 300 * kMs, " ns");
    repay(3, &a, 300 * kMs);
    expect(3, "ts0 move after the repay", ns(&a.ts0) - t0, 0, " ns");
}

static void reset(void) {
    struct asrsync a;
    start(&a);
    play(&a, kRate);
    stall(4, &a, 3000);
    a.frames = 0;
    asrsync_init(&a, kRate);
    expect(4, "ts0 after the reset", ns(&a.ts0), now_ns, " ns");
    expect(4, "sleep at the first sync", sync_frames(&a, kBlock), rate_ns(kBlock), " ns");
    expect(4, "debt at the first sync", debt_ns(&a), 0, " ns");
}

int main(void) {
    steady();
    long_stall();
    short_stall();
    reset();
    return failed ? 1 : 0;
}
