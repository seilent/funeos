#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>

#include "../board/board.h"
#include "../lib/util.h"
#include "log.h"

namespace fd::mem {

enum class Class : int { None, Decode, Tiles, Glyphs, Search, Style };
enum class Count : int { TileHits, TileMisses, PendingFrames, Bursts, BurstBytes, Kinds };
enum class Copy : int { Twins, Pages, Scratch, Kinds };

constexpr int kSlots = 32;
constexpr bool kCountCopies = board::kBackend == board::BackendKind::Gl;
constexpr bool kChargeCopies = board::kMem.ledger && kCountCopies;
static_assert(kChargeCopies || board::kMem.copies == 0, "a copies reserve needs the copies charge");

struct Slot {
    std::atomic<const void*> owner{nullptr};
    std::atomic<int> cls{0};
    std::atomic<size_t> cap{0}, bytes{0};
};

inline Slot g_slots[kSlots] = {};
inline std::atomic<size_t> g_counts[(int)Count::Kinds] = {};
inline std::atomic<bool> g_pending{false};
inline std::atomic<size_t> g_copies[(int)Copy::Kinds] = {};
inline std::atomic<size_t> g_rings{0};
inline std::atomic<int> g_cover_kb{0};
inline std::atomic<size_t> g_tile_room{board::kMem.tiles};

constexpr size_t pages(size_t n) { return (n + 4095) & ~(size_t)4095; }

constexpr size_t kMallocMapBytes = 131052;

constexpr size_t block(size_t n) { return n >= kMallocMapBytes ? pages(n + 20) : n; }

inline Slot* find(const void* owner)
{
    for (Slot& s : g_slots)
        if (s.owner.load(std::memory_order_acquire) == owner)
            return &s;
    return nullptr;
}

inline void set(const void* owner, Class c, size_t cap, size_t bytes)
{
    Slot* s = find(owner);
    for (int i = 0; !s && i < kSlots; i++) {
        const void* none = nullptr;
        if (g_slots[i].owner.compare_exchange_strong(none, owner, std::memory_order_acq_rel))
            s = &g_slots[i];
    }
    if (!s)
        return;
    s->cap.store(cap, std::memory_order_relaxed);
    s->bytes.store(bytes, std::memory_order_relaxed);
    s->cls.store((int)c, std::memory_order_release);
}

inline void shift(const void* owner, size_t was, size_t now)
{
    Slot* s = find(owner);
    if (!s)
        return;
    if (now > was)
        s->bytes.fetch_add(now - was, std::memory_order_relaxed);
    else
        s->bytes.fetch_sub(was - now, std::memory_order_relaxed);
}

inline void drop(const void* owner)
{
    Slot* s = find(owner);
    if (!s)
        return;
    s->cls.store(0, std::memory_order_relaxed);
    s->bytes.store(0, std::memory_order_relaxed);
    s->cap.store(0, std::memory_order_relaxed);
    s->owner.store(nullptr, std::memory_order_release);
}

inline size_t live(Class c)
{
    size_t sum = 0;
    for (const Slot& s : g_slots)
        if (s.cls.load(std::memory_order_acquire) == (int)c) {
            size_t b = s.bytes.load(std::memory_order_relaxed), cap = s.cap.load(std::memory_order_relaxed);
            sum += b < cap ? b : cap;
        }
    return sum;
}

inline bool over_cap()
{
    for (const Slot& s : g_slots)
        if (s.cls.load(std::memory_order_acquire) != 0 &&
            s.bytes.load(std::memory_order_relaxed) > pages(s.cap.load(std::memory_order_relaxed)))
            return true;
    return false;
}

inline size_t statics() { return live(Class::Glyphs) + live(Class::Search) + live(Class::Style); }

inline void copies_set(size_t twins, size_t held, size_t scratch)
{
    g_copies[(int)Copy::Twins].store(twins, std::memory_order_relaxed);
    g_copies[(int)Copy::Pages].store(held, std::memory_order_relaxed);
    g_copies[(int)Copy::Scratch].store(scratch, std::memory_order_relaxed);
}

inline size_t copied(Copy k)
{
    if constexpr (kChargeCopies)
        return g_copies[(int)k].load(std::memory_order_relaxed);
    else
        return 0;
}

inline size_t copies() { return copied(Copy::Twins) + copied(Copy::Pages) + copied(Copy::Scratch); }

inline size_t rings() { return g_rings.load(std::memory_order_relaxed); }

inline size_t tile_room()
{
    if constexpr (kChargeCopies)
        return g_tile_room.load(std::memory_order_relaxed);
    else
        return board::kMem.tiles;
}

inline size_t charge() { return live(Class::Decode) + live(Class::Tiles) + rings() + statics() + copies(); }

inline void count(Count k, size_t n = 1) { g_counts[(int)k].fetch_add(n, std::memory_order_relaxed); }

inline size_t take(Count k) { return g_counts[(int)k].exchange(0, std::memory_order_relaxed); }

inline void pending() { g_pending.store(true, std::memory_order_relaxed); }

inline void frame()
{
    if (g_pending.exchange(false, std::memory_order_relaxed))
        count(Count::PendingFrames);
}

inline std::atomic<long> g_anon{-1}, g_swap{0};
inline int g_beats = 0, g_shadow_over = 0;
inline bool g_shadow_said = false, g_safe_said = false;
#if FD_DEVCTL
inline bool g_fill = false, g_filling = false;
inline int64_t g_fill_at = 0;
#endif
inline std::atomic<size_t> g_decode_peak{0}, g_decode_cap{0};

inline void decode_peak(size_t bytes, size_t cap)
{
    size_t p = g_decode_peak.load(std::memory_order_relaxed);
    while (bytes > p)
        if (g_decode_peak.compare_exchange_weak(p, bytes, std::memory_order_relaxed)) {
            g_decode_cap.store(cap, std::memory_order_relaxed);
            break;
        }
}

inline long net_kb(long anon_kb, long swap_kb) { return anon_kb + swap_kb - (long)(charge() / 1024); }

inline int meminfo_kbs(const char* path, const char* const* keys, long* kb, int n)
{
    for (int i = 0; i < n; i++)
        kb[i] = -1;
    int found = 0;
    each_line(path, [&](const char* line, size_t) {
        for (int i = 0; i < n; i++) {
            size_t k = strlen(keys[i]);
            if (kb[i] < 0 && strncmp(line, keys[i], k) == 0 && sscanf(line + k, "%ld", &kb[i]) == 1) {
                found++;
                break;
            }
        }
        return found < n;
    });
    return found;
}

inline long meminfo_kb(const char* path, const char* key)
{
    long v = -1;
    meminfo_kbs(path, &key, &v, 1);
    return v;
}

inline long available_kb(const char* meminfo, bool* estimate = nullptr)
{
    const char* const keys[5] = {"MemAvailable:", "MemFree:", "Active(file):", "Inactive(file):", "SReclaimable:"};
    long kb[5];
    meminfo_kbs(meminfo, keys, kb, 5);
    if (kb[0] >= 0 || kb[1] < 0 || kb[2] < 0 || kb[3] < 0 || kb[4] < 0)
        return kb[0];
    const char* s = strrchr(meminfo, '/');
    char zone[256];
    snprintf(zone, sizeof zone, "%.*szoneinfo", s ? (int)(s - meminfo + 1) : 0, meminfo);
    long low = 0, pages = 0;
    bool any = false;
    each_line(zone, [&](const char* line, size_t) {
        if (sscanf(line, " low %ld", &pages) == 1) {
            low += pages;
            any = true;
        }
        return true;
    });
    if (!any)
        return -1;
    low *= sysconf(_SC_PAGESIZE) / 1024;
    if (estimate)
        *estimate = true;
    auto keep = [low](long v) { return v - (v / 2 < low ? v / 2 : low); };
    long avail = kb[1] - low + keep(kb[2] + kb[3]) + keep(kb[4]);
    return avail > 0 ? avail : 0;
}

inline bool anon_swap_kb(const std::string& proc, long* anon, long* swap)
{
    char path[256];
    long size = 0, resident = 0, shared = 0;
    int n = 0;
    snprintf(path, sizeof path, "%s/statm", proc.c_str());
    each_line(path, [&](const char* line, size_t) {
        n = sscanf(line, "%ld %ld %ld", &size, &resident, &shared);
        return false;
    });
    if (n != 3 || resident < shared)
        return false;
    *anon = (resident - shared) * (sysconf(_SC_PAGESIZE) / 1024);
    *swap = 0;
    snprintf(path, sizeof path, "%s/status", proc.c_str());
    return each_line(path, [&](const char* line, size_t) { return sscanf(line, "VmSwap: %ld", swap) != 1; });
}

inline void start_line(const char* meminfo)
{
    const board::MemBudget& m = board::kMem;
    const char* const keys[] = {"MemTotal:", "CmaTotal:"};
    long kb[2] = {-1, -1}, u = m.ram_kb - board::kCmaKb;
    meminfo_kbs(meminfo, keys, kb, board::kCmaKb > 0 ? 2 : 1);
    log_info("funeos: mem budget gate %s, total %ld kB, net %ld kB, tiles %zu, glyphs %zu and %zu, search %zu of %zu "
             "bytes, prefetch %zu, ram %ld kB, MemTotal %ld kB, copies reserve %zu bytes\n",
             m.gate == board::GateMode::Net ? "net" : "total", m.gate_total_kb, m.gate_net_kb, m.tiles, m.glyphs,
             m.glyphs_scaled, m.search, m.search_bytes, m.prefetch, m.ram_kb, kb[0], m.copies);
    if (board::kCmaKb <= 0) {
        if (kb[0] >= 0 && kb[0] < m.ram_kb)
            fprintf(stderr, "funeos: mem MemTotal %ld kB under the %ld kB this board is sized for\n", kb[0], m.ram_kb);
    } else if (kb[0] < 0 || kb[1] < 0) {
        fprintf(stderr, "funeos: mem no %s in %s, this build is sized for %ld kB of MemTotal less CmaTotal\n",
                kb[0] < 0 ? "MemTotal" : "CmaTotal", meminfo, u);
    } else if (kb[0] - kb[1] < board::budget_floor_kb(u)) {
        fprintf(stderr,
                "funeos: mem MemTotal %ld kB less CmaTotal %ld kB is under the %ld kB this build's budgets need, "
                "sized for %ld kB\n",
                kb[0], kb[1], board::budget_floor_kb(u), u);
    }
}

inline bool ten_s_beat() { return ++g_beats % 5 == 0; }

inline bool copies_due() { return ++g_beats % 30 == 0 && log_info_on(); }

inline void copies_line()
{
    auto kb = [](Copy k) { return g_copies[(int)k].load(std::memory_order_relaxed) / 1024; };
    log_info("funeos: mem copies: twins %zu kB, pages %zu kB, scratch %zu kB\n", kb(Copy::Twins), kb(Copy::Pages),
             kb(Copy::Scratch));
}

inline void line(uint32_t reads)
{
    long anon = g_anon.load(std::memory_order_relaxed), swap = g_swap.load(std::memory_order_relaxed);
    unsigned long long hits = take(Count::TileHits), misses = take(Count::TileMisses),
                       frames = take(Count::PendingFrames), bursts = take(Count::Bursts),
                       burst_kb = take(Count::BurstBytes) / 1024;
    if (anon < 0)
        return;
    log_info("funeos: mem anon %ld kB, swap %ld kB, net %ld kB, decode %zu kB, tiles %zu kB, rings %zu kB, static %zu "
             "kB, tiles %llu hits %llu misses, pending frames %llu, prefetch %llu bursts %llu kB, reads %u, twins %zu "
             "kB, pages %zu kB, scratch %zu kB, tile room %zu kB\n",
             anon, swap, net_kb(anon, swap), live(Class::Decode) / 1024, live(Class::Tiles) / 1024, rings() / 1024,
             statics() / 1024, hits, misses, frames, bursts, burst_kb, reads, copied(Copy::Twins) / 1024,
             copied(Copy::Pages) / 1024, copied(Copy::Scratch) / 1024, tile_room() / 1024);
}

inline long gate_use(long anon_kb, long swap_kb, board::GateMode mode, long total_kb, long net_gate_kb, long* limit)
{
    if (mode == board::GateMode::Net && net_gate_kb > 0) {
        long held = (long)(charge() / 1024);
        if (held <= anon_kb + swap_kb && !over_cap()) {
            *limit = net_gate_kb;
            return anon_kb + swap_kb - held;
        }
        if (!g_safe_said) {
            fprintf(stderr,
                    "funeos: mem charge %ld kB against anon %ld kB, a slot over its cap: %d, the total gate decides\n",
                    held, anon_kb + swap_kb, over_cap() ? 1 : 0);
            g_safe_said = true;
        }
    }
    *limit = total_kb;
    return anon_kb + swap_kb;
}

inline void shadow(long net, long gate_kb)
{
    if (gate_kb <= 0 || net <= gate_kb) {
        g_shadow_over = 0;
        return;
    }
    if (++g_shadow_over >= 2 && !g_shadow_said) {
        fprintf(stderr, "funeos: mem net %ld kB over %ld kB, a net gate would exit\n", net, gate_kb);
        g_shadow_said = true;
    }
}

}
