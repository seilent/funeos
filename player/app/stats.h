#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <new>
#include <sched.h>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../core/log.h"
#include "../core/prof.h"
#include "../gfx/pagealloc.h"
#include "../gfx/present.h"
#include "../ui/frame.h"
#ifdef FD_GL
#include "../ui/glroles.h"
#endif

namespace fd {

enum : uint8_t {
    kRecShown = 1,
    kRecHeld = 2,
    kRecGpu = 4,
    kRecCpu = 8,
    kRecStale = 16,
    kRecMixed = 32,
    kRecShift = 64,
    kRecFault = 128,
};

enum : uint8_t {
    kWhyNone,
    kWhyCap,
    kWhyPaint,
    kWhySlot,
    kWhyLost,
    kWhyPath,
    kWhyDirect,
    kWhyPool,
    kWhyPage,
    kWhys,
    kWhyBegin50 = 128
};

constexpr uint8_t kWhyMask = 15;

enum : uint8_t {
    kMoveNone,
    kMoveT10,
    kMoveSlide,
    kMovePress,
    kMoveF4,
    kMoveF5,
    kMoveArt,
    kMoveLyr,
    kMoveDim,
    kMoveOther,
    kMoves
};

inline constexpr const char* kMoveName[kMoves] = {"",   "t10", "slide", "press", "f4",
                                                  "f5", "art", "lyr",   "dim",   "other"};

static_assert(kWhys <= kWhyMask + 1, "the reasons fit bits 0 to 3 of why");

#ifdef FD_GL
struct GpuTick {
    uint32_t noform, moved, down, failed, parts, stand, painted_frames, fails[kGpuFails];
    uint64_t part_px, painted_px, upload, win, before_px, before_up, before_win;
};
#endif

struct FrameRec {
    uint32_t work_us, iv_us, post_us;
    uint8_t label, run, flags, why;
};

static_assert(sizeof(FrameRec) == 16, "a frame record is 16 bytes");

struct FrameShown {
    uint16_t dt, w, p;
};

struct WinTally {
    uint32_t held, moved, gained, repainted, dropped;
};

struct MipTally {
    uint32_t inplace, builds, redraws, hits;
};

struct FrameRun {
    static constexpr int kBins = 501, kShown = 192;
    uint8_t label, state, path, base, motion, shown_src;
    uint32_t gen, num, n, ivn, wn, pending, period_us, first_tick, last_tick;
    int64_t last_add, last_end, begin_us;
    uint32_t work_max, iv_max, w_max, late, late20, late_run, late_now, idle, idle_max, last_idle;
    uint32_t all_n, all_late, all_max;
    uint32_t held, hold_run, hold_now, gpuf, cpuf, to_cpu, to_gpu, stale, mixed, shift, fault, begin50, arrivemiss;
    uint32_t leave_max, warmmiss, none, last_none, spans, gaps, inked, inked_of, inplace, cpu_hold;
    WinTally win;
    MipTally mip;
    uint32_t why[kWhys];
#ifdef FD_GL
    GpuTick cls;
#endif
    uint32_t bins[3][kBins];
    uint32_t shown_n, shown_drop, shown_last;
    int64_t shown_base, shown_off;
    FrameShown shown[kShown];
    uint32_t shown_none[kShown / 32];
};

struct FrameRing {
    static constexpr uint32_t kRecs = 8192, kBinUs = 100, kLate20Us = 20833, kDefaultPeriodUs = 16667;
    static constexpr int kRuns = 16, kLabels = 256, kName = 32, kMap = 8;
    static constexpr int kRefused = 32;
    static_assert(kLabels <= std::numeric_limits<decltype(FrameRec::label)>::max() + 1 &&
                      kLabels <= std::numeric_limits<decltype(FrameRun::label)>::max() + 1 &&
                      kLabels <= std::numeric_limits<decltype(FrameRun::base)>::max() + 1,
                  "a label id fits FrameRec::label, FrameRun::label and FrameRun::base");
    static constexpr int64_t kGapNs = 100000000;
    enum : uint8_t { kFree, kOpen, kEnded };
    struct Seq {
        uint32_t seq, tick, gen, mgen;
        uint8_t run, mrun;
        uint32_t idle, none;
        int64_t input = -1;
    };

    static void* heap(size_t n) { return ::operator new(n); }
    static int64_t boottime_off() { return prof::clock_ns(CLOCK_BOOTTIME) - prof::clock_ns(CLOCK_MONOTONIC); }
    void* (*mem)(size_t) = heap;
    int64_t (*boot_off)() = boottime_off;
    void (*sink)(const char*) = nullptr;
    void (*times_sink)(const char*) = nullptr;
    void (*win)(void* ctx, int slot, int edge) = nullptr;
    void* win_ctx = nullptr;
    FrameRec* recs = nullptr;
    FrameRun* runs = nullptr;
    char names[kLabels][kName] = {};
    uint32_t label_runs[kLabels] = {};
    uint32_t refused[kRefused] = {};
    int refused_n = 0;
    int labels = 0, last_id = -1, cur = -1, mcur = -1, wait_run = -1;
    uint32_t tick = 0, map_at = 0, dropped = 0, wait_gen = 0, idle_gen = 0, none_gen = 0, held_gen = 0;
    bool was_held = false;
    uint32_t budget_us = board::kFrameBudgetUs;
    Seq map[kMap] = {};
    char begin_label[kName] = {};
    int64_t begin_ms = -1, begin_seen = -1;
#ifdef FD_GL
    GpuTick cls{};

    static void add_cls(FrameRun& r, const GpuTick& c)
    {
        r.cls.noform += c.noform;
        r.cls.moved += c.moved;
        r.cls.down += c.down;
        r.cls.failed += c.failed;
        r.cls.parts += c.parts;
        r.cls.stand += c.stand;
        r.cls.part_px += c.part_px;
        bool carry = r.n > 1;
        uint64_t px = c.painted_px + (carry ? c.before_px : 0);
        r.cls.painted_px += px;
        r.cls.painted_frames += px != 0;
        r.cls.upload += c.upload + (carry ? c.before_up : 0);
        r.cls.win += c.win + (carry ? c.before_win : 0);
        for (int k = 0; k < kGpuFails; k++)
            r.cls.fails[k] += c.fails[k];
    }
#endif

    FrameRing() = default;
    FrameRing(const FrameRing&) = delete;
    FrameRing& operator=(const FrameRing&) = delete;
    ~FrameRing() { stop(); }

    bool live() const { return recs != nullptr; }

    void start()
    {
        if (recs)
            return;
        recs = static_cast<FrameRec*>(mem(sizeof(FrameRec) * kRecs));
        runs = static_cast<FrameRun*>(mem(sizeof(FrameRun) * kRuns));
        memset(recs, 0, sizeof(FrameRec) * kRecs);
        memset(runs, 0, sizeof(FrameRun) * kRuns);
        for (Seq& m : map)
            m = Seq{};
        cur = mcur = wait_run = -1;
        was_held = false;
    }

    void stop()
    {
        ::operator delete(recs);
        ::operator delete(runs);
        recs = nullptr;
        runs = nullptr;
        cur = mcur = -1;
    }

    static uint32_t us_of(int64_t ns)
    {
        return ns <= 0 ? 0 : ns / 1000 >= (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)(ns / 1000);
    }

    static uint32_t bin(uint32_t us) { return std::min(us / kBinUs, (uint32_t)(FrameRun::kBins - 1)); }

    static uint32_t p99(const uint32_t* bins, uint32_t count, uint32_t max)
    {
        if (!count)
            return 0;
        uint32_t want = count - count / 100, sum = 0;
        for (uint32_t b = 0; b < (uint32_t)FrameRun::kBins; b++) {
            sum += bins[b];
            if (sum >= want)
                return b + 1 < (uint32_t)FrameRun::kBins ? std::min((b + 1) * kBinUs, max) : max;
        }
        return max;
    }

    void refuse(const char* k, const char* move, bool full)
    {
        if (refused_n > kRefused)
            return;
        uint32_t h = 2166136261u;
        for (const char* s : {k, move})
            for (const char* c = s; *c; c++)
                h = (h ^ (uint8_t)*c) * 16777619u;
        for (int i = 0; i < std::min(refused_n, kRefused); i++)
            if (refused[i] == h)
                return;
        char b[192];
        if (refused_n == kRefused) {
            refused_n++;
            snprintf(b, sizeof b, "funeos: frame labels: %d refusals said, the rest unsaid", kRefused);
            if (sink)
                sink(b);
            else
                log_info("%s\n", b);
            return;
        }
        refused[refused_n++] = h;
        snprintf(b, sizeof b, "funeos: frame labels: %.63s%s%.15s not kept, %s %d %s", k, *move ? "-" : "", move,
                 full ? "the table holds" : "longer than", full ? kLabels : kName - 1, full ? "names" : "bytes");
        if (sink)
            sink(b);
        else
            log_info("%s\n", b);
    }

    int intern(const char* k)
    {
        if (last_id >= 0 && !strcmp(names[last_id], k))
            return last_id;
        for (int i = 0; i < labels; i++)
            if (!strcmp(names[i], k))
                return last_id = i;
        if (labels == kLabels || strlen(k) >= (size_t)kName) {
            refuse(k, "", labels == kLabels);
            return -1;
        }
        memcpy(names[labels], k, strlen(k) + 1);
        return last_id = labels++;
    }

    int slot(int id, int64_t at)
    {
        for (int s = 0; s < kRuns; s++) {
            FrameRun& r = runs[s];
            if (r.state != kFree)
                continue;
            uint32_t gen = r.gen + 1;
            memset(&r, 0, sizeof r);
            r.gen = gen;
            r.label = (uint8_t)id;
            r.state = kOpen;
            r.num = ++label_runs[id];
            r.first_tick = r.last_tick = tick;
            r.last_add = at;
            r.last_end = -1;
            r.begin_us = -1;
            return s;
        }
        return -1;
    }

    int open(int id, int64_t at)
    {
        cur = slot(id, at);
        if (cur >= 0 && win)
            win(win_ctx, cur, 0);
        return cur;
    }

    int motion_id(const char* k, uint8_t motion)
    {
        char b[kName];
        if (!motion || motion >= kMoves)
            return -1;
        if (snprintf(b, sizeof b, "%s-%s", k, kMoveName[motion]) >= (int)sizeof b) {
            refuse(k, kMoveName[motion], false);
            return -1;
        }
        return intern(b);
    }

    bool interval(FrameRun& r, FrameRec* f, int64_t at, uint32_t gen, uint32_t ngen, int64_t input)
    {
        bool none = false;
        uint32_t iv = r.last_end >= 0 ? us_of(at - r.last_end) : 0;
        if (r.last_end >= 0) {
            r.all_n++;
            r.all_late += is_late(r, iv);
            r.all_max = std::max(r.all_max, iv);
        }
        if (r.last_end >= 0 && at - r.last_end < kGapNs) {
            if (input >= 0 ? input > r.last_end : gen != r.last_idle) {
                r.idle++;
                r.idle_max = std::max(r.idle_max, iv);
                r.late_now = 0;
            } else if (ngen != r.last_none) {
                r.none++;
                r.late_now = 0;
                none = true;
            } else {
                if (f)
                    f->iv_us = iv;
                late_of(r, iv);
            }
        }
        r.last_end = at;
        r.last_idle = gen;
        r.last_none = ngen;
        return none;
    }

    static bool is_late(const FrameRun& r, uint32_t iv)
    {
        return (uint64_t)iv * 2 > (uint64_t)(r.period_us ? r.period_us : kDefaultPeriodUs) * 3;
    }

    void late_of(FrameRun& r, uint32_t iv)
    {
        r.ivn++;
        r.bins[1][bin(iv)]++;
        r.iv_max = std::max(r.iv_max, iv);
        bool late = is_late(r, iv);
        r.late += late;
        r.late_now = late ? r.late_now + 1 : 0;
        r.late_run = std::max(r.late_run, r.late_now);
        r.late20 += iv > kLate20Us;
    }

    void w(FrameRun& r, uint64_t us)
    {
        uint32_t v = us >= UINT32_MAX ? UINT32_MAX : (uint32_t)us;
        r.wn++;
        r.bins[2][bin(v)]++;
        r.w_max = std::max(r.w_max, v);
    }

    bool stamp(FrameRun& r, int64_t at, uint64_t w_us, uint64_t p_us, bool rec)
    {
        if (r.shown_n == (uint32_t)FrameRun::kShown) {
            r.shown_drop++;
            return false;
        }
        if (!r.shown_n) {
            r.shown_off = boot_off();
            r.shown_base = (at + r.shown_off) / 100000;
            r.shown_src = rec ? 2 : 1;
        }
        int64_t a = std::clamp<int64_t>((at + r.shown_off) / 100000 - r.shown_base, r.shown_last, UINT32_MAX);
        FrameShown& s = r.shown[r.shown_n++];
        s.dt = (uint16_t)std::min<int64_t>(a - r.shown_last, UINT16_MAX);
        s.w = (uint16_t)std::min<uint64_t>(w_us / 100, UINT16_MAX);
        s.p = (uint16_t)std::min<uint64_t>(p_us / 100, UINT16_MAX);
        r.shown_last += s.dt;
        return true;
    }

    static void none_at(FrameRun& r, bool stamped, bool none)
    {
        if (stamped && none)
            r.shown_none[(r.shown_n - 1) / 32] |= 1u << ((r.shown_n - 1) % 32);
    }

    void take(FrameRun& r, const FrameRec& f, uint32_t t, uint32_t period_us, uint8_t flags, bool held,
              uint32_t misses, uint32_t leave_us, uint32_t warmmiss, uint32_t spans, uint32_t gaps, uint32_t inked,
              uint32_t inked_of, uint32_t inplace, uint32_t cpu_hold, const WinTally& tally, const MipTally& mip)
    {
        r.n++;
        r.last_tick = t;
        r.period_us = period_us;
        r.bins[0][bin(f.work_us)]++;
        r.work_max = std::max(r.work_max, f.work_us);
        r.hold_now = held ? r.hold_now + 1 : 0;
        r.held += held;
        r.hold_run = std::max(r.hold_run, r.hold_now);
        uint8_t path = held ? 0 : (flags & kRecGpu) ? 1 : (flags & kRecCpu) ? 2 : 0;
        if (path && r.path && path != r.path)
            (path == 2 ? r.to_cpu : r.to_gpu)++;
        if (path)
            r.path = path;
        if (flags & kRecCpu) {
            r.cpuf++;
            r.why[f.why & kWhyMask]++;
        }
        r.stale += (flags & kRecStale) != 0;
        r.mixed += (flags & kRecMixed) != 0;
        r.shift += (flags & kRecShift) != 0;
        r.fault += (flags & kRecFault) != 0;
        r.arrivemiss += misses;
        r.leave_max = std::max(r.leave_max, leave_us);
        r.warmmiss += warmmiss;
        r.spans += spans;
        r.gaps += gaps;
        r.inked += inked;
        r.inked_of += inked_of;
        r.inplace += inplace;
        r.cpu_hold = std::max(r.cpu_hold, cpu_hold);
        r.win.held += tally.held;
        r.win.moved += tally.moved;
        r.win.gained += tally.gained;
        r.win.repainted += tally.repainted;
        r.win.dropped += tally.dropped;
        r.mip.inplace += mip.inplace;
        r.mip.builds += mip.builds;
        r.mip.redraws += mip.redraws;
        r.mip.hits += mip.hits;
    }

    FrameRun* motion_of(const Seq& e)
    {
        if (!e.mrun)
            return nullptr;
        FrameRun& m = runs[e.mrun - 1];
        return m.state != kFree && m.gen == e.mgen ? &m : nullptr;
    }

    void frame(const char* k, int64_t work, int64_t t1, uint32_t from, uint32_t to, bool later, uint32_t period_us,
               uint8_t flags, uint8_t why, uint32_t misses = 0, uint32_t leave_us = 0, uint8_t motion = kMoveNone,
               uint32_t warmmiss = 0, uint32_t spans = 0, uint32_t gaps = 0, uint32_t inked = 0, uint32_t inked_of = 0,
               uint32_t inplace = 0, uint32_t cpu_hold = 0, const WinTally& tally = {}, const MipTally& mip = {},
               bool none = false, int64_t input = -1)
    {
        start();
        int id = intern(k);
        if (id < 0) {
            dropped++;
            return;
        }
        int mid = motion_id(k, motion);
        if (cur >= 0 && (runs[cur].label != id || t1 - runs[cur].last_add >= kGapNs)) {
            runs[cur].state = kEnded;
            if (win)
                win(win_ctx, cur, 1);
            cur = -1;
        }
        if (mcur >= 0 && (runs[mcur].label != mid || t1 - runs[mcur].last_add >= kGapNs)) {
            runs[mcur].state = kEnded;
            mcur = -1;
        }
        if (cur < 0 && open(id, t1) < 0) {
            dropped++;
            return;
        }
        if (mid >= 0 && mcur < 0 && (mcur = slot(mid, t1)) >= 0) {
            runs[mcur].base = (uint8_t)id;
            runs[mcur].motion = motion;
        }
        FrameRun& r = runs[cur];
        FrameRun* mv = mcur >= 0 ? &runs[mcur] : nullptr;
        uint32_t t = tick++;
        FrameRec& f = recs[t & (kRecs - 1)];
        bool held = later && to == from && !none;
        uint8_t reason = (uint8_t)(why & ~kWhyBegin50);
        f.work_us = us_of(work);
        f.iv_us = f.post_us = 0;
        f.label = (uint8_t)id;
        f.run = (uint8_t)cur;
        f.flags = (uint8_t)(flags | (held ? (int)kRecHeld : 0));
        f.why = (uint8_t)((reason < kWhys ? reason : 0) | (why & kWhyBegin50));
        take(r, f, t, period_us, flags, held, misses, leave_us, warmmiss, spans, gaps, inked, inked_of, inplace,
             cpu_hold, tally, mip);
        if (mv)
            take(*mv, f, t, period_us, flags, held, misses, leave_us, warmmiss, spans, gaps, inked, inked_of, inplace,
                 cpu_hold, tally, mip);
#ifdef FD_GL
        add_cls(r, cls);
        if (mv)
            add_cls(*mv, cls);
        cls = GpuTick{};
#endif
        if (held && !was_held) {
            wait_run = cur;
            wait_gen = r.gen;
        }
        was_held = held;
        held_gen += held;
        if (f.why & kWhyBegin50) {
            bool kept = wait_run >= 0 && runs[wait_run].state != kFree && runs[wait_run].gen == wait_gen;
            (kept ? runs[wait_run] : r).begin50++;
            if (mv)
                mv->begin50++;
        }
        if (none) {
            none_gen++;
        } else if (!later) {
            f.flags |= kRecShown;
            w(r, f.work_us);
            bool st = stamp(r, t1, f.work_us, 0, false);
            none_at(r, st, interval(r, &f, t1, idle_gen, none_gen, input));
            if (mv) {
                w(*mv, f.work_us);
                st = stamp(*mv, t1, f.work_us, 0, false);
                none_at(*mv, st, interval(*mv, nullptr, t1, idle_gen, none_gen, input));
            }
        } else if (!held) {
            Seq& m = map[map_at++ % kMap];
            if (m.seq && runs[m.run].state != kFree && runs[m.run].gen == m.gen && runs[m.run].pending)
                runs[m.run].pending--;
            if (FrameRun* o = m.seq ? motion_of(m) : nullptr; o && o->pending)
                o->pending--;
            m = Seq{to, t, r.gen, mv ? mv->gen : 0, (uint8_t)cur, (uint8_t)(mv ? mcur + 1 : 0), idle_gen,
                    none_gen, input};
            r.pending++;
            if (mv)
                mv->pending++;
        }
        r.last_add = t1;
        if (mv)
            mv->last_add = t1;
    }

    void done(const PanDone& d)
    {
        if (!recs || d.seq == 0)
            return;
        for (Seq& m : map) {
            if (m.seq != d.seq)
                continue;
            Seq e = m;
            m = Seq{};
            FrameRun* mv = motion_of(e);
            if (mv && mv->pending)
                mv->pending--;
            FrameRun& r = runs[e.run];
            if (r.state == kFree || r.gen != e.gen)
                return;
            if (r.pending)
                r.pending--;
            if (tick - e.tick >= kRecs)
                return;
            FrameRec& f = recs[e.tick & (kRecs - 1)];
            int64_t post = d.write_ns >= 0 ? d.write_ns : 0;
#if defined(FD_GL) || defined(FD_BOARD_PB)
            if (d.gpu_ns >= 0) {
                post = d.gpu_ns + (d.ready_ns >= 0 ? d.ready_ns : 0);
                r.gpuf += !d.win;
                if (mv)
                    mv->gpuf += !d.win;
            }
#endif
            f.post_us = us_of(post);
            f.flags |= kRecShown;
            w(r, (uint64_t)f.work_us + f.post_us);
            bool st = stamp(r, d.end_ns, (uint64_t)f.work_us + f.post_us, f.post_us, true);
            if (mv) {
                w(*mv, (uint64_t)f.work_us + f.post_us);
                bool mst = stamp(*mv, d.end_ns, (uint64_t)f.work_us + f.post_us, f.post_us, true);
                none_at(*mv, mst, interval(*mv, nullptr, d.end_ns, e.idle, e.none, e.input));
            }
            if (r.last_end < 0 && begin_ms >= 0 && begin_ms != begin_seen && !strcmp(names[r.label], begin_label)) {
                r.begin_us = d.end_ns / 1000 - begin_ms * 1000;
                begin_seen = begin_ms;
            }
            none_at(r, st, interval(r, &f, d.end_ns, e.idle, e.none, e.input));
            return;
        }
    }

    static void ms(char* b, size_t n, uint32_t us) { snprintf(b, n, "%u.%02u", us / 1000, us % 1000 / 10); }

    static uint32_t value(const FrameRec& f, int m)
    {
        uint64_t w = (uint64_t)f.work_us + f.post_us;
        return m == 0 ? f.work_us : m == 1 ? f.iv_us : w >= UINT32_MAX ? UINT32_MAX : (uint32_t)w;
    }

    uint32_t p99_of(const FrameRun& r, int m, bool& exact) const
    {
        uint32_t count = m == 0 ? r.n : m == 1 ? r.ivn : r.wn, max = m == 0 ? r.work_max : m == 1 ? r.iv_max : r.w_max;
        exact = count == 0;
        if (!count)
            return 0;
        uint32_t want = count - count / 100, sum = 0, b = 0;
        while (b + 1 < (uint32_t)FrameRun::kBins && sum + r.bins[m][b] < want)
            sum += r.bins[m][b++];
        if (b + 1 >= (uint32_t)FrameRun::kBins || tick - r.first_tick > kRecs)
            return p99(r.bins[m], count, max);
        uint32_t c[kBinUs] = {};
        bool move = r.motion != kMoveNone;
        int slot = move ? -1 : (int)(&r - runs);
        for (uint32_t t = r.first_tick; t - r.first_tick <= r.last_tick - r.first_tick; t++) {
            const FrameRec& f = recs[t & (kRecs - 1)];
            bool in = m == 0 || (m == 1 ? f.iv_us > 0 && !(move && t == r.first_tick) : (f.flags & kRecShown) != 0);
            uint32_t v = value(f, m);
            if ((move || f.run == slot) && in && v / kBinUs == b)
                c[v % kBinUs]++;
        }
        for (uint32_t i = 0; i < kBinUs; i++) {
            sum += c[i];
            if (sum >= want) {
                exact = true;
                return b * kBinUs + i;
            }
        }
        return p99(r.bins[m], count, max);
    }

    bool pass(const FrameRun& r) const
    {
        bool exact;
        return r.late * 100 <= r.n && r.late_run <= 1 && p99_of(r, 0, exact) <= budget_us;
    }

    int line(const FrameRun& r, char* b, size_t n) const
    {
        char pw[16], pi[16], pt[16], mw[16], mi[16], bg[16], lm[16], im[16];
        bool ew, ei, et;
        ms(pw, sizeof pw, p99_of(r, 0, ew));
        ms(pi, sizeof pi, p99_of(r, 1, ei));
        ms(pt, sizeof pt, p99_of(r, 2, et));
        ms(mw, sizeof mw, r.work_max);
        ms(mi, sizeof mi, r.iv_max);
        ms(lm, sizeof lm, r.leave_max);
        ms(im, sizeof im, r.idle_max);
        const char* edge = " (bin upper edge)";
        int k = snprintf(b, n,
                         "funeos: frames %s run %u: %u frames, p99 work %s ms%s, p99 interval %s ms%s, p99 w %s ms%s, "
                         "max work %s ms, max interval %s ms, late %u, late run %u, late20 %u, npshift %u, dropped %u, "
                         "leave max %s ms, idle %u, idle max %s ms",
                         names[r.label], r.num, r.n, pw, ew ? "" : edge, pi, ei ? "" : edge, pt, et ? "" : edge, mw,
                         mi, r.late, r.late_run, r.late20, r.shift, dropped, lm, r.idle, im);
        k = k < 0 ? 0 : (size_t)k >= n ? (int)n - 1 : k;
#ifdef FD_GL
        if (r.begin_us >= 0)
            ms(bg, sizeof bg, us_of(r.begin_us * 1000));
        else
            snprintf(bg, sizeof bg, "-");
        int a = snprintf(b + k, n - (size_t)k,
                         ", gpuf %u, cpuf %u (cap %u, paint %u, slot %u, lost %u, path %u), held %u, hold run %u, to "
                         "cpu %u, to gpu %u, stale %u, mixed %u, fault %u, begin %s ms, begin50 %u, arrivemiss %u, "
                         "direct %u, pool %u, page %u, warmmiss %u, parts %u, part px %llu, stand-in %u",
                         r.gpuf, r.cpuf, r.why[kWhyCap], r.why[kWhyPaint], r.why[kWhySlot], r.why[kWhyLost],
                         r.why[kWhyPath], r.held, r.hold_run, r.to_cpu, r.to_gpu, r.stale, r.mixed, r.fault, bg,
                         r.begin50, r.arrivemiss, r.why[kWhyDirect], r.why[kWhyPool], r.why[kWhyPage], r.warmmiss,
                         r.cls.parts, (unsigned long long)r.cls.part_px, r.cls.stand);
        k += a < 0 ? 0 : (size_t)a >= n - (size_t)k ? (int)(n - (size_t)k) - 1 : a;
        a = snprintf(b + k, n - (size_t)k, ", noform %u, moved %u, down %u, failed %u", r.cls.noform, r.cls.moved,
                     r.cls.down, r.cls.failed);
        k += a < 0 ? 0 : (size_t)a >= n - (size_t)k ? (int)(n - (size_t)k) - 1 : a;
        const char* sep = " (";
        for (int c = 0; c < kGpuFails; c++) {
            if (!r.cls.fails[c])
                continue;
            a = snprintf(b + k, n - (size_t)k, "%s%s %u", sep, kGpuFailName[c], r.cls.fails[c]);
            k += a < 0 ? 0 : (size_t)a >= n - (size_t)k ? (int)(n - (size_t)k) - 1 : a;
            sep = ", ";
        }
        if (*sep == ',') {
            a = snprintf(b + k, n - (size_t)k, ")");
            k += a < 0 ? 0 : (size_t)a >= n - (size_t)k ? (int)(n - (size_t)k) - 1 : a;
        }
        a = snprintf(b + k, n - (size_t)k, ", painted px %llu (%u frames), upload B %llu, win copy B %llu",
                     (unsigned long long)r.cls.painted_px, r.cls.painted_frames, (unsigned long long)r.cls.upload,
                     (unsigned long long)r.cls.win);
        k += a < 0 ? 0 : (size_t)a >= n - (size_t)k ? (int)(n - (size_t)k) - 1 : a;
#else
        (void)bg;
#endif
        int sn = snprintf(b + k, n - (size_t)k, ", scrim spans %u, scrim gaps %u, none %u", r.spans, r.gaps, r.none);
        k += sn < 0 ? 0 : (size_t)sn >= n - (size_t)k ? (int)(n - (size_t)k) - 1 : sn;
        if (r.inked_of) {
            int gn = snprintf(b + k, n - (size_t)k, ", ground inked %u of %u px", r.inked, r.inked_of);
            k += gn < 0 ? 0 : (size_t)gn >= n - (size_t)k ? (int)(n - (size_t)k) - 1 : gn;
        }
        if (r.inplace || r.cpu_hold) {
            int hn = snprintf(b + k, n - (size_t)k, ", inplace %u, cpu hold %u B", r.inplace, r.cpu_hold);
            k += hn < 0 ? 0 : (size_t)hn >= n - (size_t)k ? (int)(n - (size_t)k) - 1 : hn;
        }
        if (r.mip.inplace || r.mip.builds || r.mip.redraws || r.mip.hits) {
            int mn = snprintf(b + k, n - (size_t)k, ", mip inplace %u, copy builds %u, redraws %u, hits %u",
                              r.mip.inplace, r.mip.builds, r.mip.redraws, r.mip.hits);
            k += mn < 0 ? 0 : (size_t)mn >= n - (size_t)k ? (int)(n - (size_t)k) - 1 : mn;
        }
        if (r.win.held || r.win.moved || r.win.gained || r.win.repainted || r.win.dropped) {
            int wn = snprintf(b + k, n - (size_t)k, ", window held %u, moved %u, gained %u, repainted %u, dropped %u",
                              r.win.held, r.win.moved, r.win.gained, r.win.repainted, r.win.dropped);
            k += wn < 0 ? 0 : (size_t)wn >= n - (size_t)k ? (int)(n - (size_t)k) - 1 : wn;
        }
        ms(im, sizeof im, r.all_max);
        int an = snprintf(b + k, n - (size_t)k, ", all intervals %u, all late %u, all max %s ms", r.all_n, r.all_late,
                          im);
        k += an < 0 ? 0 : (size_t)an >= n - (size_t)k ? (int)(n - (size_t)k) - 1 : an;
        if (budget_us) {
            int v = snprintf(b + k, n - (size_t)k, ", %s", pass(r) ? "pass" : "fail");
            k += v < 0 ? 0 : (size_t)v >= n - (size_t)k ? (int)(n - (size_t)k) - 1 : v;
        }
        return k;
    }

    int times_line(const FrameRun& r, char* b, size_t n) const
    {
#ifdef FD_DRM
        const char* rec = "flip";
#else
        const char* rec = "pan";
#endif
        int k = snprintf(b, n, "funeos: frame times %s run %u: %u shown at %s, dropped %u, base %lld.%04lld:",
                         names[r.label], r.num, r.shown_n + r.shown_drop, r.shown_src == 2 ? rec : "submit",
                         r.shown_drop, (long long)(r.shown_base / 10000), (long long)(r.shown_base % 10000));
        k = k < 0 ? 0 : (size_t)k >= n ? (int)n - 1 : k;
        uint32_t at = 0;
        for (uint32_t i = 0; i < r.shown_n; i++) {
            uint32_t wt = r.shown[i].w, pt = r.shown[i].p;
            at += r.shown[i].dt;
            bool none = r.shown_none[i / 32] >> (i % 32) & 1;
            int v = snprintf(b + k, n - (size_t)k, " +%u.%u w%u.%u p%u.%u%s", at / 10, at % 10, wt / 10, wt % 10,
                             pt / 10, pt % 10, none ? " none" : "");
            k += v < 0 ? 0 : (size_t)v >= n - (size_t)k ? (int)(n - (size_t)k) - 1 : v;
        }
        return k;
    }

    void loop_end(int64_t now, bool on)
    {
        if (!recs)
            return;
        if (!on) {
            stop();
            return;
        }
        if (cur >= 0 && now - runs[cur].last_add >= kGapNs) {
            runs[cur].state = kEnded;
            if (win)
                win(win_ctx, cur, 1);
            cur = -1;
        }
        if (mcur >= 0 && now - runs[mcur].last_add >= kGapNs) {
            runs[mcur].state = kEnded;
            mcur = -1;
        }
        for (int i = 0; i < kRuns; i++) {
            FrameRun& r = runs[i];
            bool move = r.motion != kMoveNone;
            if (r.state != kEnded || (r.pending && now - r.last_add < kGapNs))
                continue;
            char b[1280];
            line(r, b, sizeof b);
            if (sink)
                sink(b);
            else
                log_info("%s\n", b);
            if (r.shown_n) {
                char t[FrameRun::kShown * 32 + 160];
                times_line(r, t, sizeof t);
                if (times_sink)
                    times_sink(t);
                else
                    log_info("%s\n", t);
            }
            if (win && !move)
                win(win_ctx, i, 2);
            for (Seq& m : map) {
                if (m.seq && !move && m.run == i && m.gen == r.gen) {
                    if (FrameRun* o = motion_of(m); o && o->pending)
                        o->pending--;
                    m = Seq{};
                } else if (m.seq && move && m.mrun == i + 1 && m.mgen == r.gen) {
                    m.mrun = 0;
                }
            }
            r.state = kFree;
        }
    }
};

struct ProfStats {
    std::vector<int> sec_us[2][prof::kSecs];
    uint32_t calls[2][prof::kSecs] = {};
    std::vector<int> src_us[prof::kSrcs + 1];
    std::vector<int> ev_us, cpu_us, csw;

    template <class F> void samples(ProfStats& o, F&& f)
    {
        for (int ph = 0; ph < 2; ph++)
            for (int s = 0; s < prof::kSecs; s++)
                f(sec_us[ph][s], o.sec_us[ph][s]);
        for (int s = 0; s <= prof::kSrcs; s++)
            f(src_us[s], o.src_us[s]);
        f(ev_us, o.ev_us);
        f(cpu_us, o.cpu_us);
        f(csw, o.csw);
    }
};

struct PhaseStats {
    std::vector<int> work_us;
    std::vector<int> gap_us;
    std::vector<int> wait_us;
    std::vector<int> write_us;
    std::vector<int> pan_us;
#ifdef FD_GL
    std::vector<int> gpu_us, ready_us, begin_us, flip_us;
    int skips = 0, tskips = 0, gpuf = 0, cpuf = 0, cap = 0, paint = 0, slot = 0, lostf = 0, path = 0, hold = 0;
    int stale = 0, mixed = 0;
    int npstale = 0, npwarm = 0, npstale_lyr = 0, npstale_var = 0, direct = 0, pool = 0, page = 0, warmmiss = 0;
    int noform = 0, moved = 0, down = 0, failed[kGpuFails] = {};
    int64_t upload = 0, npdelta = 0;
    bool lost = false;
#endif
    int64_t span_ns = 0;
    int idle = 0, idle_max = 0;
    int64_t panel_ns = 0, scan_ns = 0;
    long panel_pans = 0, panel_lcdc = 0, scan_pans = 0;
    std::vector<int> sync_us, wake_us;
    long paced = 0, late = 0, unlocked = 0, missed = 0, heavy = 0, risky = 0, gates = 0, dropped = 0;
    long late_path = 0, path_waited = 0, path_started = 0, path_quick = 0, path_none = 0, path_ontime = 0;
    long path_early = 0;
    int64_t gate_ns = 0, late_path_ns = 0;
    ProfStats pr;

    void reset()
    {
        PhaseStats n;
        auto keep = [](std::vector<int>& v, std::vector<int>& to) {
            v.clear();
            v.swap(to);
        };
        for (std::vector<int> PhaseStats::*m : {&PhaseStats::work_us, &PhaseStats::gap_us, &PhaseStats::wait_us,
                                                 &PhaseStats::write_us, &PhaseStats::pan_us, &PhaseStats::sync_us,
                                                 &PhaseStats::wake_us})
            keep(this->*m, n.*m);
#ifdef FD_GL
        for (std::vector<int> PhaseStats::*m :
             {&PhaseStats::gpu_us, &PhaseStats::ready_us, &PhaseStats::begin_us, &PhaseStats::flip_us})
            keep(this->*m, n.*m);
#endif
        pr.samples(n.pr, keep);
        *this = std::move(n);
    }
};

struct Stats {
    static constexpr int64_t kGapNs = 100000000, kLateNs = 20833000, kLogNs = 1000000000,
                             kGpuSlowNs = 30000000;
    static constexpr size_t kLogSamples = (size_t)((kLogNs + kFrameNs - 1) / kFrameNs + 1);
    static constexpr uint32_t kSeqLabels = 32;

    bool on = false;
    std::vector<std::pair<std::string, PhaseStats>> ph;
    int64_t last_end = -1, log_from = -1, pan_end = -1;
    std::string last, pan_last;
    std::pair<uint32_t, std::string> labels[kSeqLabels];
    uint32_t label_gens[kSeqLabels] = {}, last_gen = 0, pan_gen = 0;
    struct Passed {
        uint32_t idle = 0, none = 0, held = 0;
    };
    Passed label_passed[kSeqLabels], pan_passed;
    int64_t label_inputs[kSeqLabels] = {};
    int label_mhz[kSeqLabels] = {};
    size_t label_at = 0;
    bool idled = false;
    int irq_fd = -1;
    std::string seg;
    int64_t seg_t0 = 0, seg_last = 0;
    int seg_frames = 0;
    long seg_lcdc = 0;
    uint32_t seg_pans = 0;
    std::string scan_seg;
    int64_t scan_seg_t0 = 0, scan_seg_last = 0, scan_seg_end = 0;
    int scan_seg_frames = 0;
    uint32_t scan_seg_pans = 0, scan_seg_gen = 0, scan_p0 = 0;
    bool scan_cut = false;
    long rest_lcdc = -1, scan_chains = 0, scan_chain_lcdc = 0, scan_chain_pans = 0;
    uint32_t rest_pans = 0;
    FrameRing ring;
    uint32_t shifts_seen = 0, misses_seen = 0;
    uint8_t tick_flags = 0, tick_why = 0;
    uint32_t tick_warmmiss = 0, tick_spans = 0, tick_gaps = 0, spans_seen = 0, gaps_seen = 0;
    uint32_t tick_inked = 0, tick_inked_of = 0, tick_inplace = 0, inplace_seen = 0, tick_cpu_hold = 0;
    WinTally tick_win = {}, win_seen = {};
    MipTally tick_mip = {}, mip_seen = {};
    uint64_t inked_seen = 0, inked_of_seen = 0;

    ~Stats()
    {
        if (irq_fd >= 0)
            close(irq_fd);
    }

    bool active() const { return on || log_info_on(); }

    PhaseStats& at(const std::string& k)
    {
        for (auto& e : ph)
            if (e.first == k)
                return e.second;
        ph.push_back({k, PhaseStats{}});
        PhaseStats& s = ph.back().second;
        for (std::vector<int>* v : {&s.work_us, &s.wait_us, &s.gap_us, &s.write_us, &s.pan_us, &s.pr.ev_us,
                                    &s.pr.cpu_us, &s.pr.csw})
            v->reserve(kLogSamples);
#ifdef FD_GL
        for (std::vector<int>* v : {&s.gpu_us, &s.ready_us, &s.begin_us, &s.flip_us})
            v->reserve(kLogSamples);
#endif
        return s;
    }

    void gap(PhaseStats& s, const std::string& k, int64_t end, uint32_t gen, int64_t input, int64_t& prev_end,
             std::string& prev, uint32_t& prev_gen)
    {
        if (prev_end >= 0 && prev == k && end - prev_end < kGapNs) {
            int us = (int)((end - prev_end) / 1000);
            if (input >= 0 ? input > prev_end : gen != prev_gen) {
                s.idle++;
                s.idle_max = std::max(s.idle_max, us);
            } else {
                s.gap_us.push_back(us);
                s.span_ns += end - prev_end;
            }
        }
        prev_end = end;
        prev = k;
        prev_gen = gen;
    }

    bool lcdc(long& n)
    {
        n = irq_read(irq_fd, board::kernel().panel_irq);
        return n >= 0;
    }

    bool rest_count_owed(uint32_t pans) const { return on && !(rest_lcdc >= 0 && rest_pans == pans); }

    void rest_count(uint32_t pans)
    {
        long l;
        if (!rest_count_owed(pans) || !lcdc(l))
            return;
        if (rest_lcdc >= 0) {
            scan_chains++;
            scan_chain_lcdc += l - rest_lcdc;
            scan_chain_pans += (long)(pans - rest_pans);
        }
        rest_lcdc = l;
        rest_pans = pans;
    }

    void close_seg(long l, uint32_t pans)
    {
        if (!seg.empty() && seg_frames > 1 && l >= 0 && seg_lcdc >= 0) {
            PhaseStats& s = at(seg);
            s.panel_ns += (seg_last - seg_t0) * seg_frames / (seg_frames - 1);
            s.panel_pans += (long)(pans - seg_pans);
            s.panel_lcdc += l - seg_lcdc;
        }
        seg.clear();
    }

    void panel(const std::string& k, int64_t t, uint32_t pans)
    {
        if (!on)
            return;
        if (!seg.empty() && k == seg && t - seg_last < kGapNs) {
            seg_last = t;
            seg_frames++;
            return;
        }
        long l = rest_lcdc >= 0 && rest_pans == pans ? rest_lcdc : -1;
        close_seg(l, pans);
        seg = k;
        seg_t0 = seg_last = t;
        seg_frames = 1;
        seg_lcdc = l;
        seg_pans = pans;
    }

    void scan_close(uint32_t pans)
    {
        if (!scan_seg.empty() && scan_seg_frames > 1) {
            PhaseStats& s = at(scan_seg);
            s.scan_ns += (scan_seg_last - scan_seg_t0) * scan_seg_frames / (scan_seg_frames - 1);
            s.scan_pans += (long)(pans - scan_seg_pans);
        }
        scan_seg.clear();
    }

    void scan_start(const std::string& k, int64_t t, uint32_t pans, int64_t input)
    {
        scan_p0 = pans;
        if (!on)
            return;
        if (!scan_cut && !scan_seg.empty() && k == scan_seg && t - scan_seg_end < kGapNs &&
            !(input >= 0 ? input > scan_seg_end : ring.idle_gen != scan_seg_gen))
            return;
        scan_cut = true;
        scan_close(pans);
    }

    void scan(const std::string& k, int64_t due, uint32_t pans, int64_t end)
    {
        if (!on || pans == scan_p0)
            return;
        if (due < 0) {
            if (!scan_cut) {
                scan_close(scan_p0);
                scan_cut = true;
            }
            return;
        }
        if (!scan_cut) {
            if (due > scan_seg_last) {
                scan_seg_last = due;
                scan_seg_frames++;
            }
        } else {
            scan_seg = k;
            scan_seg_t0 = scan_seg_last = due;
            scan_seg_frames = 1;
            scan_seg_pans = scan_p0;
            scan_cut = false;
        }
        scan_seg_end = end;
        scan_seg_gen = ring.idle_gen;
    }

    void pace(const std::string& k, const PaceFrame& f)
    {
        if (!on)
            return;
        PhaseStats& s = at(k);
        if (f.spin_ns >= 0)
            s.sync_us.push_back((int)(f.spin_ns / 1000));
        if (f.wake_ns >= 0)
            s.wake_us.push_back((int)(f.wake_ns / 1000));
        s.paced++;
        s.late += f.late;
        s.unlocked += f.unlocked;
        s.missed += f.missed;
        s.late_path += f.late_path;
        s.late_path_ns += f.late_path_ns;
        s.path_waited += f.path_waited;
        s.path_started += f.path_started;
        s.path_quick += f.path_quick;
        s.path_none += f.path_none;
        s.path_ontime += f.path_ontime;
        s.path_early += f.path_early;
        s.heavy += f.heavy;
        s.risky += f.risky;
        s.dropped += f.dropped;
        s.gates += f.gates;
        s.gate_ns += f.gate_ns;
    }

    void panel_end(uint32_t pans)
    {
        if (!on)
            return;
        close_seg(rest_lcdc >= 0 && rest_pans == pans ? rest_lcdc : -1, pans);
        scan_close(pans);
    }

    static std::string scan_rate_line(long posts, int64_t ns)
    {
        long r100 = posts * 100000000000LL / ns;
        return std::to_string(r100 / 100) + "." + std::to_string(r100 / 10 % 10) + std::to_string(r100 % 10) +
               "/s, pans " + std::to_string(posts);
    }

    static std::string panel_line(long irqs, long posts, int64_t ns)
    {
        long lost = std::max(0L, posts - irqs);
        long r100 = irqs * 100000000000LL / ns;
        long p10 = posts ? lost * 1000 / posts : 0;
        return std::to_string(r100 / 100) + "." + std::to_string(r100 / 10 % 10) + std::to_string(r100 % 10) +
               "/s, lcdc " + std::to_string(irqs) + " of pans " + std::to_string(posts) + ", lost " +
               std::to_string(lost) + " (" + std::to_string(p10 / 10) + "." + std::to_string(p10 % 10) + " %)";
    }

    void add(const std::string& k, int64_t t0, int64_t t1, int64_t wait_ns, int64_t input)
    {
        if (!active())
            return;
        if (log_from < 0)
            log_from = t0;
        PhaseStats& s = at(k);
        s.work_us.push_back((int)((t1 - t0) / 1000));
        if (wait_ns >= 0)
            s.wait_us.push_back((int)(wait_ns / 1000));
        else
            gap(s, k, t1, ring.idle_gen, input, last_end, last, last_gen);
    }

    void scrim(uint32_t spans, uint32_t gaps)
    {
        tick_spans += spans >= spans_seen ? spans - spans_seen : spans;
        tick_gaps += gaps >= gaps_seen ? gaps - gaps_seen : gaps;
        spans_seen = spans;
        gaps_seen = gaps;
    }

    void ground(uint64_t inked, uint64_t of)
    {
        tick_inked += (uint32_t)(inked >= inked_seen ? inked - inked_seen : inked);
        tick_inked_of += (uint32_t)(of >= inked_of_seen ? of - inked_of_seen : of);
        inked_seen = inked;
        inked_of_seen = of;
    }

    void kept(uint32_t inplace, size_t bytes, const WinTally& win, const MipTally& mip)
    {
        tick_inplace += inplace >= inplace_seen ? inplace - inplace_seen : inplace;
        inplace_seen = inplace;
        tick_cpu_hold = (uint32_t)std::min<size_t>(bytes, UINT32_MAX);
        auto add = [](uint32_t& tick, uint32_t& seen, uint32_t now) {
            tick += now >= seen ? now - seen : now;
            seen = now;
        };
        add(tick_win.held, win_seen.held, win.held);
        add(tick_win.moved, win_seen.moved, win.moved);
        add(tick_win.gained, win_seen.gained, win.gained);
        add(tick_win.repainted, win_seen.repainted, win.repainted);
        add(tick_win.dropped, win_seen.dropped, win.dropped);
        add(tick_mip.inplace, mip_seen.inplace, mip.inplace);
        add(tick_mip.builds, mip_seen.builds, mip.builds);
        add(tick_mip.redraws, mip_seen.redraws, mip.redraws);
        add(tick_mip.hits, mip_seen.hits, mip.hits);
    }

    void frame(const std::string& k, int64_t work, int64_t t1, uint32_t from, uint32_t to, bool later,
               uint32_t period_us, uint32_t shifts, uint32_t misses = 0, uint32_t leave_us = 0,
               uint8_t motion = kMoveNone, bool none = false, int64_t input = -1)
    {
        uint8_t flags = (uint8_t)((shifts != shifts_seen ? (int)kRecShift : 0) | tick_flags), why = tick_why;
        uint32_t missed = misses - misses_seen;
        shifts_seen = shifts;
        misses_seen = misses;
        uint32_t warm = tick_warmmiss, spans = tick_spans, gaps = tick_gaps;
        uint32_t inked = tick_inked, inked_of = tick_inked_of, inplace = tick_inplace, cpu_hold = tick_cpu_hold;
        WinTally win = std::exchange(tick_win, WinTally{});
        MipTally mip = std::exchange(tick_mip, MipTally{});
        tick_flags = tick_why = 0;
        tick_warmmiss = tick_spans = tick_gaps = tick_inked = tick_inked_of = tick_inplace = tick_cpu_hold = 0;
#ifdef FD_GL
        ring.cls = tick_cls;
        tick_cls = GpuTick{};
#endif
        idled = false;
        if (log_info_on())
            ring.frame(k.c_str(), work, t1, from, to, later, period_us, flags, why, missed, leave_us, motion, warm, spans,
                       gaps, inked, inked_of, inplace, cpu_hold, win, mip, none, input);
    }

    bool owed() const { return !idled && active(); }

    void idle(const std::string& k, uint8_t live, int64_t ms, bool held)
    {
        idled = true;
        if (live != kMoveNone && live < kMoves) {
            char b[96];
            snprintf(b, sizeof b, "funeos: frames %s-%s idle in motion at %lld", k.c_str(), kMoveName[live],
                     (long long)ms);
            if (ring.sink)
                ring.sink(b);
            else
                log_info("%s\n", b);
        }
        if (!held && (live == kMoveNone || live == kMoveOther))
            ring.idle_gen++;
    }

    void loop_end(int64_t now) { ring.loop_end(now, log_info_on()); }

#ifdef FD_GL
    int run_n = 0;
    int64_t begin_ms = -1, begin_seen = -1;
    std::string begin_label;

    void skip(const std::string& k)
    {
        if (active())
            at(k).skips++;
    }
    void tskip(const std::string& k, int n)
    {
        if (active())
            at(k).tskips += n;
    }
    static std::string skip_text(int skips, int tskips)
    {
        std::string s = skips ? "skips " + std::to_string(skips) : "";
        if (tskips)
            s += (s.empty() ? "tskips " : " tskips ") + std::to_string(tskips);
        return s;
    }
    void motion_begun(const char* label, int64_t ms)
    {
        begin_label = label;
        begin_ms = ms;
        if (strlen(label) < sizeof ring.begin_label) {
            memcpy(ring.begin_label, label, strlen(label) + 1);
            ring.begin_ms = ms;
        }
    }

    GpuStats gl_last;
    GpuPaths paths_last;
    GpuTick tick_cls{};
    int fails_last = -1;

    void gpu(const std::string& k, const GpuStats& g, int fails, bool cpu, const GpuPaths& a, const GpuStats& g0,
             const GpuPaths& a0)
    {
        bool fault = fails_last >= 0 && ((g.gone && !gl_last.gone) || g.exits != gl_last.exits ||
                                         g.hung != gl_last.hung || fails != fails_last);
        if (active()) {
            PhaseStats& s = at(k);
            if (fails_last >= 0) {
                s.cap += (int)(g.caps - gl_last.caps) + (int)(a.cap - paths_last.cap);
                s.paint += (int)(a.paint - paths_last.paint);
                s.slot += (int)(a.slot - paths_last.slot);
                s.lostf += (int)(a.lost - paths_last.lost);
                s.path += (int)(a.path - paths_last.path);
                s.hold += (int)(a.hold - paths_last.hold);
                s.stale += (int)(a.stale - paths_last.stale);
                s.mixed += (int)(g.mixed - gl_last.mixed);
                s.upload += (int64_t)(g.upload - gl_last.upload);
                s.npdelta += (int64_t)(uint32_t)(a.npdelta - paths_last.npdelta);
                s.npstale += (int)(a.npstale - paths_last.npstale);
                s.npstale_lyr += (int)(a.npstale_lyr - paths_last.npstale_lyr);
                s.npstale_var += (int)(a.npstale_var - paths_last.npstale_var);
                s.npwarm += (int)(a.npwarm - paths_last.npwarm);
                s.direct += (int)(a.direct - paths_last.direct);
                s.pool += (int)(a.pool - paths_last.pool);
                s.page += (int)(a.page - paths_last.page);
                s.warmmiss += (int)(a.warmmiss - paths_last.warmmiss);
                s.noform += (int)(a.noform - paths_last.noform);
                s.moved += (int)(a.moved - paths_last.moved);
                s.down += (int)(a.down - paths_last.down);
                for (int c = 0; c < kGpuFails; c++)
                    s.failed[c] += (int)(a.failed[c] - paths_last.failed[c]);
                s.lost = s.lost || fault;
            }
            s.cpuf += cpu;
        }
        if (fails_last >= 0) {
            uint32_t caps = (g.caps - gl_last.caps) + (a.cap - paths_last.cap);
            tick_why = caps                           ? kWhyCap
                       : a.paint != paths_last.paint   ? kWhyPaint
                       : a.direct != paths_last.direct ? kWhyDirect
                       : a.pool != paths_last.pool     ? kWhyPool
                       : a.slot != paths_last.slot     ? kWhySlot
                       : a.lost != paths_last.lost     ? kWhyLost
                       : a.path != paths_last.path     ? kWhyPath
                       : a.page != paths_last.page     ? kWhyPage
                                                       : kWhyNone;
            tick_warmmiss += a.warmmiss - paths_last.warmmiss;
            tick_cls = GpuTick{};
            tick_cls.noform = a.noform != paths_last.noform;
            tick_cls.moved = a.moved != paths_last.moved;
            tick_cls.down = a.down != paths_last.down;
            tick_cls.parts = a.parts - paths_last.parts;
            tick_cls.stand = a.stand - paths_last.stand;
            tick_cls.part_px = a.part_px - paths_last.part_px;
            tick_cls.painted_px = (uint32_t)(a.painted_px - a0.painted_px);
            tick_cls.upload = g.upload - g0.upload;
            tick_cls.win = g.win_bytes - g0.win_bytes;
            tick_cls.before_px = (uint32_t)(a0.painted_px - paths_last.painted_px);
            tick_cls.before_up = g0.upload - gl_last.upload;
            tick_cls.before_win = g0.win_bytes - gl_last.win_bytes;
            for (int c = 0; c < kGpuFails; c++) {
                tick_cls.fails[c] = a.failed[c] != paths_last.failed[c];
                tick_cls.failed |= tick_cls.fails[c];
            }
            if (a.begin50 != paths_last.begin50)
                tick_why = (uint8_t)(tick_why | kWhyBegin50);
            tick_flags = (uint8_t)((g.frames != gl_last.frames ? (int)kRecGpu : 0) | (cpu ? (int)kRecCpu : 0) |
                                   (a.stale != paths_last.stale ? (int)kRecStale : 0) |
                                   (g.mixed != gl_last.mixed ? (int)kRecMixed : 0) | (fault ? (int)kRecFault : 0));
        } else {
            tick_flags = (uint8_t)(cpu ? (int)kRecCpu : 0);
            tick_why = kWhyNone;
        }
        gl_last = g;
        paths_last = a;
        fails_last = fails;
    }

    void flip(const std::string& k, int64_t ns)
    {
        if (active())
            at(k).flip_us.push_back((int)(ns / 1000));
    }

    static std::string gpu_counts(const PhaseStats& s)
    {
        return "gpuf " + std::to_string(s.gpuf) + ", cpuf " + std::to_string(s.cpuf) + " (cap " + std::to_string(s.cap) +
               ", paint " + std::to_string(s.paint) + ", slot " + std::to_string(s.slot) + ", lost " +
               std::to_string(s.lostf) + ", path " + std::to_string(s.path) + "), hold " + std::to_string(s.hold) +
               ", stale " + std::to_string(s.stale) + ", mixed " + std::to_string(s.mixed) + ", upload " +
               std::to_string((s.upload + 512) / 1024) + " kB, npdelta " + std::to_string((s.npdelta + 512) / 1024) +
               " kB, npstale " + std::to_string(s.npstale) + " (lyrics " + std::to_string(s.npstale_lyr) + ", variant " +
               std::to_string(s.npstale_var) + "), npwarm " + std::to_string(s.npwarm) +
               (s.lost ? ", lost" : "") + ", direct " + std::to_string(s.direct) + ", pool " + std::to_string(s.pool) +
               ", page " + std::to_string(s.page) + ", warmmiss " + std::to_string(s.warmmiss) + classes(s);
    }

    static std::string classes(const PhaseStats& s)
    {
        int n = 0;
        std::string why;
        for (int c = 0; c < kGpuFails; c++)
            if (s.failed[c]) {
                n += s.failed[c];
                why += std::string(why.empty() ? " (" : ", ") + kGpuFailName[c] + " " + std::to_string(s.failed[c]);
            }
        return ", noform " + std::to_string(s.noform) + ", moved " + std::to_string(s.moved) + ", down " +
               std::to_string(s.down) + ", failed " + std::to_string(n) + (why.empty() ? "" : why + ")");
    }
#endif

    void prof(const std::string& k, const prof::Frame& f)
    {
        if (!active())
            return;
        ProfStats& p = at(k).pr;
        const prof::Acc* a[2] = {&f.work, &f.ev};
        for (int ph = 0; ph < 2; ph++)
            for (int s = 0; s < prof::kSecs; s++)
                if (a[ph]->n[s]) {
                    p.sec_us[ph][s].push_back((int)(a[ph]->ns[s] / 1000));
                    p.calls[ph][s] += a[ph]->n[s];
                }
        int64_t other = f.ev_ns;
        for (int s = 0; s < prof::kSrcs; s++) {
            other -= f.ev.src[s];
            if (f.ev.src[s])
                p.src_us[s].push_back((int)(f.ev.src[s] / 1000));
        }
        if (other > 0)
            p.src_us[prof::kSrcs].push_back((int)(other / 1000));
        p.ev_us.push_back((int)(f.ev_ns / 1000));
        if (f.cpu_ns >= 0)
            p.cpu_us.push_back((int)(f.cpu_ns / 1000));
        if (f.nivcsw >= 0)
            p.csw.push_back((int)f.nivcsw);
    }

    static std::string ms2(long long us)
    {
        char b[32];
        snprintf(b, sizeof b, "%lld.%02lld", us / 1000, us % 1000 / 10);
        return b;
    }

    static std::string spread(std::vector<int> v)
    {
        std::sort(v.begin(), v.end());
        return ms2(v[v.size() / 2]) + "/" + ms2(v[v.size() * 95 / 100]) + "/" + ms2(v.back());
    }

    static std::string prof_line(const ProfStats& p, bool csw)
    {
        std::string l = "events " + (p.ev_us.empty() ? std::string("-") : spread(p.ev_us));
        for (int s = 0; s <= prof::kSrcs; s++)
            if (!p.src_us[s].empty())
                l += std::string(" ") + (s < prof::kSrcs ? prof::kSrcName[s] : "other") + " " +
                     std::to_string(p.src_us[s].size()) + "x " + spread(p.src_us[s]);
        if (!p.cpu_us.empty())
            l += ", cpu " + spread(p.cpu_us);
        if (csw && !p.csw.empty()) {
            long sum = 0;
            for (int x : p.csw)
                sum += x;
            l += ", nivcsw " + std::to_string(sum) + " max " +
                 std::to_string(*std::max_element(p.csw.begin(), p.csw.end()));
        }
        for (int ph = 0; ph < 2; ph++)
            for (int s = 0; s < prof::kSecs; s++)
                if (!p.sec_us[ph][s].empty())
                    l += std::string(", ") + (ph ? "ev." : "") + prof::kSecName[s] + " " +
                         std::to_string(p.sec_us[ph][s].size()) + "x" + std::to_string(p.calls[ph][s]) + " " +
                         spread(p.sec_us[ph][s]);
        return l;
    }

    struct ProfAll {
        static constexpr size_t kCap = 512, kLabelCap = 64;
        struct Entry {
            char k[32];
            uint32_t seq;
            prof::Frame f;
        };
        std::vector<Entry, PageAlloc<Entry>> v;
        std::vector<std::string> labels;
        bool on = false;
        uint32_t dropped = 0;
        std::atomic<uint32_t> filled{0};
        bool active() const { return on || !labels.empty(); }
        void fit()
        {
            size_t c = on ? kCap : labels.empty() ? 0 : kLabelCap;
            if (v.capacity() == c)
                return;
            filled = 0;
            std::vector<Entry, PageAlloc<Entry>>().swap(v);
            if (c)
                v.reserve(c);
        }
        void set(bool o)
        {
            on = o;
            fit();
        }
        bool set_labels(const std::string& text)
        {
            std::vector<std::string> l;
            for (size_t i = 0; i < text.size();) {
                size_t e = i;
                while (e < text.size() && !isspace((unsigned char)text[e]))
                    e++;
                if (e > i)
                    l.push_back(text.substr(i, e - i));
                i = e + 1;
            }
            if (l == labels)
                return false;
            labels = std::move(l);
            fit();
            return true;
        }
        bool want(const std::string& k, bool moving) const
        {
            return (on && moving) || std::find(labels.begin(), labels.end(), k) != labels.end();
        }
        void push(const std::string& k, uint32_t seq, const prof::Frame& f)
        {
            if (!active())
                return;
            if (v.size() >= v.capacity()) {
                dropped++;
                return;
            }
            v.emplace_back();
            Entry& e = v.back();
            snprintf(e.k, sizeof e.k, "%s", k.c_str());
            e.seq = seq;
            e.f = f;
            filled.store((uint32_t)v.size(), std::memory_order_relaxed);
        }
        long held_kb() const
        {
            return (long)(page_round(filled.load(std::memory_order_relaxed) * sizeof(Entry)) / 1024);
        }
        template <class Out> void flush(Out&& out)
        {
            for (const Entry& e : v)
                out(e);
            if (v.empty())
                return;
            filled = 0;
            std::vector<Entry, PageAlloc<Entry>>().swap(v);
            fit();
        }
        template <class Line> void drain(Line&& line)
        {
            size_t n = v.size();
            if (n)
                line("prof-all " + std::to_string(n) + " frames of " + std::to_string(sizeof(Entry)) +
                     " bytes an entry");
            flush([&](const Entry& e) {
                line(std::string("prof-all ") + e.k + " " + std::to_string(e.seq) + ": " + prof_frame(e.f));
            });
            if (dropped)
                line("prof-all dropped " + std::to_string(dropped));
            dropped = 0;
            line("prof-all flushed " + std::to_string(n));
        }
        template <class Relog> bool hup(Relog&& relog)
        {
            bool said = active() && log_info_on();
            if (active())
                drain([](const std::string& l) { log_info("funeos: %s\n", l.c_str()); });
            relog();
            return said;
        }
    };
    ProfAll all;

    static std::string prof_frame(const prof::Frame& f)
    {
        std::string l = "work " + ms2(f.work_ns / 1000) + " events " + ms2(f.ev_ns / 1000);
        if (f.cpu_ns >= 0)
            l += " cpu " + ms2(f.cpu_ns / 1000);
        if (f.nivcsw >= 0)
            l += " majflt " + std::to_string(f.majflt) + " minflt " + std::to_string(f.minflt) + " nvcsw " +
                 std::to_string(f.nvcsw) + " nivcsw " + std::to_string(f.nivcsw);
        if (f.ev_cpu_ns >= 0)
            l += " ev.cpu " + ms2(f.ev_cpu_ns / 1000);
        if (f.ev_nivcsw >= 0)
            l += " ev.majflt " + std::to_string(f.ev_majflt) + " ev.minflt " + std::to_string(f.ev_minflt) +
                 " ev.nvcsw " + std::to_string(f.ev_nvcsw) + " ev.nivcsw " + std::to_string(f.ev_nivcsw);
        if (f.fontbusy >= 0)
            l += " fontbusy " + ms2(f.fontbusy) + " pgmajfault " + std::to_string(f.pgmajfault) + " pswpin " +
                 std::to_string(f.pswpin) + " fontboost " + std::to_string(f.fontboost) + " fontnice " +
                 std::to_string(f.fontnice);
        if (f.vmread_ns >= 0)
            l += " nr_vmscan_write " + std::to_string(f.nr_vmscan_write) + " nr_free_pages " +
                 std::to_string(f.nr_free_pages);
        if (f.cpu >= 0)
            l += " cpu " + std::to_string(f.cpu);
        if (f.mhz >= 0)
            l += " mhz " + std::to_string(f.mhz);
        if (f.stime_ns >= 0)
            l += " stime " + ms2(f.stime_ns / 1000);
        if (f.ev_stime_ns >= 0)
            l += " ev.stime " + ms2(f.ev_stime_ns / 1000);
        if (f.vmread_ns >= 0)
            l += " vmread " + ms2(f.vmread_ns / 1000);
        if (f.pan_t >= 0)
            l += " pan_t " + std::to_string(f.pan_t);
        const int64_t thr_ns[] = {f.dec_ns, f.out_ns, f.mix_ns, f.font_ns, f.art_ns, f.queue_ns, f.persist_ns,
                                  f.kswapd_ns, f.library_ns};
        const char* const thr[] = {" thr.dec", " thr.out", " thr.mix", " thr.font", " thr.art", " thr.queue",
                                   " thr.persist", " thr.kswapd", " thr.library"};
        static_assert(std::size(thr_ns) == prof::kThreads && std::size(thr) == prof::kThreads);
        for (int k = 0; k < prof::kThreads; k++) {
            std::string n = thr[k];
            if (thr_ns[k] >= 0)
                l += n + " " + ms2(thr_ns[k] / 1000);
            if (f.thr_ut[k] >= 0 && f.clk_tck > 0)
                l += n + ".u " + ms2(f.thr_ut[k] * 1000000LL / f.clk_tck) + n + ".s " +
                     ms2(f.thr_st[k] * 1000000LL / f.clk_tck) + n + ".ut " + std::to_string(f.thr_ut[k]) + n + ".st " +
                     std::to_string(f.thr_st[k]);
        }
        if (f.thr_span_ns >= 0)
            l += " thr.span " + ms2(f.thr_span_ns / 1000);
        if (f.thr_read_ns >= 0)
            l += " thr.read " + ms2(f.thr_read_ns / 1000);
        if (f.dec_nice != INT32_MIN)
            l += " dec.nice " + std::to_string(f.dec_nice);
        auto flt = [](const std::string& k, long maj, long min) {
            return maj || min ? " " + k + ".flt " + std::to_string(maj) + "/" + std::to_string(min) : std::string();
        };
        int64_t other = f.ev_ns;
        long omaj = f.ev_majflt, omin = f.ev_minflt;
        for (int s = 0; s < prof::kSrcs; s++) {
            other -= f.ev.src[s];
            omaj -= f.ev.src_flt[s].maj;
            omin -= f.ev.src_flt[s].min;
            if (f.ev.src[s])
                l += std::string(" ") + prof::kSrcName[s] + " " + ms2(f.ev.src[s] / 1000) +
                     flt(prof::kSrcName[s], f.ev.src_flt[s].maj, f.ev.src_flt[s].min);
        }
        if (other > 0)
            l += " other " + ms2(other / 1000) + (f.ev_nivcsw >= 0 ? flt("other", omaj, omin) : std::string());
        const prof::Acc* a[2] = {&f.work, &f.ev};
        for (int ph = 0; ph < 2; ph++)
            for (int s = 0; s < prof::kSecs; s++)
                if (a[ph]->n[s]) {
                    std::string k = std::string(ph ? "ev." : "") + prof::kSecName[s];
                    l += " " + k + " " + ms2(a[ph]->ns[s] / 1000) + flt(k, a[ph]->flt[s].maj, a[ph]->flt[s].min);
                }
        if (f.ui_rt >= 0)
            l += " ui.rt.fifo " + std::to_string(f.ui_rt) + " ui.rt.sum " + std::to_string(f.ui_rt_sum);
        return l;
    }

    struct Waits {
        int fd = -1;
        bool seen = false;
        uint32_t busy = 0, boost = 0;
        long majflt = -1, swpin = -1, vmscan = -1;
        static constexpr int kThreads = prof::kThreads;
        clockid_t thr_id[kThreads] = {};
        std::array<int64_t, kThreads> thr_cpu = prof::filled<int64_t, kThreads>(-1);
        int64_t thr_at = -1;
        std::array<int, kThreads> stat_fd = prof::filled<int, kThreads>(-1);
        int stat_tid[kThreads] = {};
        std::array<long, kThreads> stat_u = prof::filled<long, kThreads>(-1), stat_s = prof::filled<long, kThreads>(-1);
        long tck = sysconf(_SC_CLK_TCK);
        int kswapd = 0;
        clockid_t kswapd_id{};
        const char* vm_path = "/proc/vmstat";
        static constexpr int kCpus = 16;
        std::array<int, kCpus> freq_fd = prof::filled<int, kCpus>(-1);
        std::array<bool, kCpus> freq_absent{};

        ~Waits()
        {
            if (fd >= 0)
                close(fd);
            close_freq();
            for (int k = 0; k < kThreads; k++)
                close_stat(k);
        }
        void close_stat(int k)
        {
            if (stat_fd[k] >= 0)
                close(stat_fd[k]);
            stat_fd[k] = -1;
            stat_tid[k] = 0;
            stat_u[k] = stat_s[k] = -1;
        }
        static bool stat_ticks(int fd, long& u, long& s)
        {
            char b[512];
            ssize_t n = pread(fd, b, sizeof b - 1, 0);
            if (n <= 0)
                return false;
            b[n] = 0;
            const char* p = strrchr(b, ')');
            for (int i = 0; p && i < 12; i++)
                p = strchr(p + 1, ' ');
            char* e = nullptr;
            u = p ? strtol(p + 1, &e, 10) : -1;
            s = e && *e == ' ' ? strtol(e + 1, nullptr, 10) : -1;
            return u >= 0 && s >= 0;
        }
        void close_freq()
        {
            for (int c = 0; c < kCpus; c++) {
                if (freq_fd[c] >= 0)
                    close(freq_fd[c]);
                freq_fd[c] = -1;
                freq_absent[c] = false;
            }
        }
        long khz(int cpu)
        {
            if (cpu < 0 || cpu >= kCpus)
                return -1;
            if (freq_fd[cpu] < 0 && !freq_absent[cpu]) {
                char path[64];
                snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", cpu);
                freq_fd[cpu] = open(path, O_RDONLY | O_CLOEXEC);
                freq_absent[cpu] = freq_fd[cpu] < 0;
            }
            char b[24];
            ssize_t n = freq_fd[cpu] < 0 ? -1 : pread(freq_fd[cpu], b, sizeof b - 1, 0);
            if (n <= 0)
                return -1;
            b[n] = 0;
            return strtol(b, nullptr, 10);
        }
        static long count(const char* buf, const char* key)
        {
            const char* p = strstr(buf, key);
            return p ? strtol(p + strlen(key), nullptr, 10) : -1;
        }
        static void zone(const char* text, long& min, long& low)
        {
            const char* z = strstr(text, "zone   Normal");
            const char* end = z ? strstr(z, "\nNode ") : nullptr;
            auto field = [&](const char* key) {
                const char* p = z ? strstr(z, key) : nullptr;
                return p && (!end || p < end) ? strtol(p + strlen(key), nullptr, 10) : -1;
            };
            min = field("\n        min ");
            low = field("\n        low ");
        }
        static bool comm_is(int pid, const char* name)
        {
            char path[32], b[32] = {};
            snprintf(path, sizeof path, "/proc/%d/comm", pid);
            int f = open(path, O_RDONLY | O_CLOEXEC);
            if (f < 0)
                return false;
            ssize_t n = ::read(f, b, sizeof b - 1);
            close(f);
            size_t len = strlen(name);
            return n == (ssize_t)len + 1 && !memcmp(b, name, len) && b[len] == '\n';
        }
        void find_kswapd()
        {
            if (kswapd > 0 && !comm_is(kswapd, "kswapd0"))
                kswapd = -1;
            if (kswapd)
                return;
            int pid = -1;
            if (DIR* d = opendir("/proc")) {
                while (dirent* e = readdir(d))
                    if (e->d_name[0] >= '1' && e->d_name[0] <= '9' && comm_is(atoi(e->d_name), "kswapd0")) {
                        pid = atoi(e->d_name);
                        break;
                    }
                closedir(d);
            }
            kswapd = pid > 0 && clock_getcpuclockid(pid, &kswapd_id) == 0 ? pid : -1;
        }
        bool kswapd_clock(clockid_t& id) const
        {
            id = kswapd_id;
            return kswapd > 0;
        }
        void read(prof::Frame& f, uint32_t busy_us, uint32_t boosts, int nice)
        {
            int64_t t0 = prof::mono_ns();
            if (fd < 0)
                fd = open(vm_path, O_RDONLY | O_CLOEXEC);
            char buf[8192];
            ssize_t r = fd < 0 ? -1 : pread(fd, buf, sizeof buf - 1, 0);
            buf[r > 0 ? r : 0] = 0;
            long maj = count(buf, "\npgmajfault "), sw = count(buf, "\npswpin "), vw = count(buf, "\nnr_vmscan_write ");
            if (seen) {
                f.fontbusy = (long)(uint32_t)(busy_us - busy);
                f.pgmajfault = maj >= 0 && majflt >= 0 ? maj - majflt : -1;
                f.pswpin = sw >= 0 && swpin >= 0 ? sw - swpin : -1;
                f.nr_vmscan_write = vw >= 0 && vmscan >= 0 ? vw - vmscan : -1;
                f.fontboost = (long)(uint32_t)(boosts - boost);
                f.fontnice = nice;
            }
            f.nr_free_pages = count(buf, "nr_free_pages ");
            f.cpu = sched_getcpu();
            long khz_now = khz(f.cpu);
            f.mhz = khz_now >= 0 ? khz_now / 1000 : -1;
            seen = true;
            busy = busy_us;
            boost = boosts;
            majflt = maj;
            swpin = sw;
            vmscan = vw;
            f.vmread_ns = prof::mono_ns() - t0;
        }
        void threads(prof::Frame& f, const clockid_t (&ids)[kThreads], const bool (&up)[kThreads],
                     const int (&tids)[kThreads], int64_t now)
        {
            int64_t t0 = prof::mono_ns();
            int64_t* out[] = {&f.dec_ns, &f.out_ns, &f.mix_ns, &f.font_ns, &f.art_ns, &f.queue_ns, &f.persist_ns,
                              &f.kswapd_ns, &f.library_ns};
            static_assert(std::size(out) == kThreads);
            bool any = false;
            for (int k = 0; k < kThreads; k++) {
                timespec ts;
                int64_t ns =
                    up[k] && clock_gettime(ids[k], &ts) == 0 ? (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec : -1;
                *out[k] = ns >= 0 && thr_cpu[k] >= 0 && ns >= thr_cpu[k] && ids[k] == thr_id[k] ? ns - thr_cpu[k] : -1;
                any = any || *out[k] >= 0;
                thr_id[k] = ids[k];
                thr_cpu[k] = ns;
                long u = -1, s = -1;
                if (!up[k] || tids[k] <= 0) {
                    close_stat(k);
                } else {
                    if (stat_tid[k] != tids[k]) {
                        close_stat(k);
                        char path[48];
                        snprintf(path, sizeof path, "/proc/self/task/%d/stat", tids[k]);
                        stat_fd[k] = open(path, O_RDONLY | O_CLOEXEC);
                        stat_tid[k] = tids[k];
                    }
                    if (stat_fd[k] >= 0 && !stat_ticks(stat_fd[k], u, s))
                        close_stat(k);
                }
                bool known = u >= 0 && stat_u[k] >= 0 && u >= stat_u[k] && s >= stat_s[k];
                f.thr_ut[k] = known ? u - stat_u[k] : -1;
                f.thr_st[k] = known ? s - stat_s[k] : -1;
                stat_u[k] = u;
                stat_s[k] = s;
            }
            f.clk_tck = tck;
            f.thr_read_ns = prof::mono_ns() - t0;
            f.thr_span_ns = any ? now - thr_at : -1;
            thr_at = now;
        }
    };
    Waits vm;

    void label(uint32_t from, uint32_t to, const std::string& k, int64_t input, int mhz = -1)
    {
        if (!active())
            return;
        if (to - from > kSeqLabels)
            from = to - kSeqLabels;
        for (uint32_t q = from + 1; q - 1 != to; q++) {
            label_gens[label_at % kSeqLabels] = ring.idle_gen + ring.none_gen;
            label_passed[label_at % kSeqLabels] = {ring.idle_gen, ring.none_gen, ring.held_gen};
            label_inputs[label_at % kSeqLabels] = input;
            label_mhz[label_at % kSeqLabels] = mhz;
            labels[label_at++ % kSeqLabels] = {q, k};
        }
    }

    void done(const PanDone& d)
    {
        if (!active() || d.seq == 0)
            return;
        ring.done(d);
        std::string k;
        bool found = false;
        uint32_t gen = 0;
        int64_t input = -1;
        [[maybe_unused]] int mhz = -1;
        Passed passed;
        for (size_t i = 0; i < kSeqLabels; i++)
            if (labels[i].first == d.seq && !labels[i].second.empty()) {
                k = labels[i].second;
                gen = label_gens[i];
                passed = label_passed[i];
                input = label_inputs[i];
                mhz = label_mhz[i];
                found = true;
            }
        if (!found)
            return;
#ifdef FD_GL
        if (log_info_on() && d.gpu_ns >= 0 && d.post_ns >= 0)
            gpu_run_add(k, d);
        if (log_frames_on() && d.gpu_ns > kGpuSlowNs)
            log_info("funeos: %s gpu slow: seq %u took %.1f ms, clock %d MHz at the post\n", k.c_str(), d.seq,
                     d.gpu_ns / 1e6, mhz);
#endif
        auto e = std::find_if(ph.begin(), ph.end(), [&](const auto& x) { return x.first == k; });
        if (e == ph.end() || e->second.work_us.empty()) {
            pan_end = d.end_ns;
            pan_last = k;
            pan_gen = gen;
            pan_passed = passed;
            return;
        }
        PhaseStats& s = e->second;
        if (d.write_ns >= 0)
            s.write_us.push_back((int)(d.write_ns / 1000));
        s.pan_us.push_back((int)(d.pan_ns / 1000));
#ifdef FD_GL
        bool cont = pan_end >= 0 && pan_last == k && d.end_ns - pan_end < kGapNs;
        run_n = cont ? run_n + 1 : 0;
        if (!cont && k == begin_label && begin_ms >= 0 && begin_ms != begin_seen) {
            s.begin_us.push_back((int)(d.end_ns / 1000 - begin_ms * 1000));
            begin_seen = begin_ms;
        }
        if (d.gpu_ns >= 0) {
            s.gpuf += !d.win;
            s.gpu_us.push_back((int)(d.gpu_ns / 1000));
            s.ready_us.push_back((int)(d.ready_ns / 1000));
            if (log_frames_on() && (run_n < 4 || (cont && d.end_ns - pan_end > kLateNs))) {
                GpuUps u = ups.seq == d.seq ? ups : GpuUps{};
                Passed was = cont ? pan_passed : passed;
                log_info("funeos: %s frame %d: interval %.1f ms, vblank to post %.1f, gpu %.1f, ready %.1f, flip %.1f, "
                         "seq %u, post at %lld us, sent %.1f, done %.1f, lower %.1f, warm %lld, room %lld, room used "
                         "%lld, window %lld in %.1f ms, passed idle %u none %u held %u\n",
                         k.c_str(), run_n, cont ? (d.end_ns - pan_end) / 1e6 : -1.0,
                         cont ? (d.post_ns - pan_end) / 1e6 : -1.0, d.gpu_ns / 1e6, d.ready_ns / 1e6, d.pan_ns / 1e6,
                         d.seq, (long long)(d.post_ns / 1000), d.sent_ns >= 0 ? d.sent_ns / 1e6 : -1.0,
                         d.done_ns >= 0 ? d.done_ns / 1e6 : -1.0, u.lower >= 0 ? u.lower / 1e6 : -1.0,
                         (long long)u.warm, (long long)u.room, (long long)u.room_used, (long long)u.post,
                         u.post_ns / 1e6, passed.idle - was.idle, passed.none - was.none, passed.held - was.held);
            }
        }
#endif
        gap(s, k, d.end_ns, gen, input, pan_end, pan_last, pan_gen);
        pan_passed = passed;
    }

#ifdef FD_GL
    struct GpuRun {
        std::string label;
        int64_t end = -1, ready = -1, warm = 0, warm_max = 0, post = 0, post_ns = 0;
        std::vector<int> r2r, own, done, fence;
    } grun;
    GpuUps ups;

    void gpu_ups(const GpuUps& u) { ups = u; }

    void gpu_run_add(const std::string& k, const PanDone& d)
    {
        if (grun.label != k || grun.end < 0 || d.end_ns - grun.end >= kGapNs)
            gpu_run_say();
        grun.label = k;
        if (ups.seq == d.seq) {
            grun.warm += ups.warm;
            grun.warm_max = std::max(grun.warm_max, ups.warm);
            grun.post += ups.post;
            grun.post_ns += ups.post_ns;
        }
        int64_t ready = d.post_ns + d.gpu_ns;
        if (grun.ready >= 0)
            grun.r2r.push_back((int)((ready - grun.ready) / 1000));
        grun.own.push_back((int)((ready - std::max(d.post_ns, grun.ready)) / 1000));
        if (d.done_ns >= 0 && d.done_ns <= d.gpu_ns) {
            grun.done.push_back((int)(d.done_ns / 1000));
            grun.fence.push_back((int)((d.gpu_ns - d.done_ns) / 1000));
        }
        grun.ready = ready;
        grun.end = d.end_ns;
    }

    void gpu_run_say()
    {
        if (!grun.own.empty()) {
            std::string l = "funeos: gl gpu " + grun.label + " run: " + std::to_string(grun.own.size()) + " frames";
            auto part = [&](const char* what, const std::vector<int>& v) {
                if (!v.empty())
                    l += std::string(", ") + what + " " + summary(v) + " ms";
            };
            part("ready to ready", grun.r2r);
            part("own", grun.own);
            part("post to done", grun.done);
            part("done to ready", grun.fence);
            l += ", warm " + std::to_string(grun.warm) + ", largest frame warm " + std::to_string(grun.warm_max) +
                 ", window " + std::to_string(grun.post) + " in " + std::to_string(grun.post_ns / 1000000) + " ms";
            log_info("%s\n", l.c_str());
        }
        grun = GpuRun{};
    }
#endif

    static std::string summary(std::vector<int> v)
    {
        std::sort(v.begin(), v.end());
        long long sum = 0;
        for (int x : v)
            sum += x;
        auto ms = [](long long us) { return std::to_string(us / 1000) + "." + std::to_string(us % 1000 / 100); };
        return "avg " + ms(sum / (long long)v.size()) + " p50 " + ms(v[v.size() / 2]) + " p95 " +
               ms(v[v.size() * 95 / 100]) + " max " + ms(v.back());
    }

    static std::string pan_extra(const std::vector<int>& v)
    {
        int over = 0, busy[4] = {};
        for (int x : v) {
            over += x > 25000;
            int d = x - 16700;
            busy[d < 1000 ? 0 : d < 3000 ? 1 : d < 10000 ? 2 : 3]++;
        }
        return "pan>25 " + std::to_string(over) + ", busy 0-1 " + std::to_string(busy[0]) + " 1-3 " +
               std::to_string(busy[1]) + " 3-10 " + std::to_string(busy[2]) + " over 10 " + std::to_string(busy[3]);
    }

    static std::string waits(const std::vector<int>& v)
    {
        return "waits " + std::to_string(std::count_if(v.begin(), v.end(), [](int x) { return x > 0; }));
    }

    static void line(const char* what, const std::vector<int>& v, const std::string& extra = "")
    {
        if (!v.empty())
            printf("  %-6s %s ms%s\n", what, summary(v).c_str(), extra.empty() ? "" : (", " + extra).c_str());
    }

    static std::string head(const PhaseStats& s)
    {
        long long fps10 = s.span_ns > 0 ? (long long)s.gap_us.size() * 10000000000LL / s.span_ns : 0;
        int late = 0;
        for (int g : s.gap_us)
            if (g > kLateNs / 1000)
                late++;
        return std::to_string(s.work_us.size()) + " frames, " + std::to_string(fps10 / 10) + "." +
               std::to_string(fps10 % 10) + " fps, " + std::to_string(late) + " late";
    }

    static std::string idles(const PhaseStats& s)
    {
        return "idle " + std::to_string(s.idle) + ", idle max " + ms2(s.idle_max) + " ms";
    }

    void log(int64_t now)
    {
#ifdef FD_GL
        if (grun.end >= 0 && now - grun.end >= kGapNs)
            gpu_run_say();
#endif
        if (on || log_from < 0 || now - log_from < kLogNs)
            return;
        for (auto& e : ph) {
            if (e.second.work_us.empty()) {
                e.second.reset();
                continue;
            }
            std::string l = "funeos: frames " + e.first + ": " + head(e.second);
            auto part = [&](const char* what, const std::vector<int>& v, const std::string& extra) {
                if (!v.empty())
                    l += std::string(", ") + what + " " + summary(v) + " ms" + (extra.empty() ? "" : ", " + extra);
            };
            part("work", e.second.work_us, "");
            part("wait", e.second.wait_us, waits(e.second.wait_us));
            part("write", e.second.write_us, "");
            part("pan", e.second.pan_us, e.second.pan_us.empty() ? "" : pan_extra(e.second.pan_us));
#ifdef FD_GL
            part("begin", e.second.begin_us, "");
            part("gpu", e.second.gpu_us, "");
            part("ready", e.second.ready_us, skip_text(e.second.skips, e.second.tskips));
            part("flip", e.second.flip_us, "");
#endif
            part("frame", e.second.gap_us, "");
#ifdef FD_GL
            l += ", " + gpu_counts(e.second);
#endif
            l += ", " + idles(e.second);
            log_info("%s\n", l.c_str());
            if (!e.second.pr.ev_us.empty())
                log_info("funeos: prof %s: %s\n", e.first.c_str(), prof_line(e.second.pr, prof::coarse()).c_str());
            e.second.reset();
        }
        log_from = -1;
    }

    void print(const Presenter& p, long rss, long anon)
    {
        if (!on)
            return;
        printf("RESULT present %s rss %ld kB anon %ld kB", p.describe().c_str(), rss, anon);
        if (!board::kFbRotated)
            printf(" pans %u", p.pans());
        printf("\n");
        for (auto& e : ph) {
            PhaseStats& s = e.second;
            printf("RESULT %s: %s, %s\n", e.first.c_str(), head(s).c_str(), idles(s).c_str());
            line("work", s.work_us);
            line("wait", s.wait_us, waits(s.wait_us));
            line("write", s.write_us);
            line("pan", s.pan_us, s.pan_us.empty() ? "" : pan_extra(s.pan_us));
#ifdef FD_GL
            line("begin", s.begin_us);
            line("gpu", s.gpu_us);
            line("ready", s.ready_us, skip_text(s.skips, s.tskips));
            line("flip", s.flip_us);
            printf("  gl     %s\n", gpu_counts(s).c_str());
#endif
            line("frame", s.gap_us);
            line("sync", s.sync_us);
            line("wake", s.wake_us);
            if (s.paced)
                printf("  pace   %ld frames, late %ld, unlocked %ld, no sample %ld, late path %ld %lld us waited %ld "
                       "started %ld quick %ld none %ld ontime %ld early %ld slow %ld, heavy %ld, "
                       "risky %ld, gate waits %ld %lld us, dropped samples %ld\n",
                       s.paced, s.late, s.unlocked, s.missed, s.late_path, (long long)(s.late_path_ns / 1000),
                       s.path_waited, s.path_started, s.path_quick, s.path_none, s.path_ontime, s.path_early,
                       s.late_path - s.path_early, s.heavy, s.risky, s.gates,
                       (long long)(s.gate_ns / 1000), s.dropped);
            if (s.panel_ns > 0)
                printf("  panel  %s\n", panel_line(s.panel_lcdc, s.panel_pans, s.panel_ns).c_str());
            if (s.scan_ns > 0)
                printf("  scan   %s\n", scan_rate_line(s.scan_pans, s.scan_ns).c_str());
            if (!s.pr.ev_us.empty())
                printf("RESULT prof %s: %s\n", e.first.c_str(), prof_line(s.pr, prof::coarse()).c_str());
        }
        if (scan_chains > 0) {
            long lost = std::max(0L, scan_chain_pans - scan_chain_lcdc);
            long p10 = scan_chain_pans ? lost * 1000 / scan_chain_pans : 0;
            printf("RESULT scan chains %ld: lcdc %ld of pans %ld, lost %ld (%ld.%ld %%)\n", scan_chains,
                   scan_chain_lcdc, scan_chain_pans, lost, p10 / 10, p10 % 10);
        }
    }
};

}
