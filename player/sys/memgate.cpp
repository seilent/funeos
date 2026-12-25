#include "memgate.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <sys/mman.h>
#include <unistd.h>

#include "../core/crash.h"
#include "../core/memledger.h"
#include "../lib/util.h"
#include "sd.h"

namespace fd {

namespace {

constexpr int kEvery = 3;
constexpr int kOverReads = 2;
constexpr int64_t kGapMs = 15000;

void ledger_read(const std::string& run, long anon, long swap)
{
    if constexpr (board::kMem.ledger) {
        mem::g_anon = anon;
        mem::g_swap = swap;
        long net = mem::net_kb(anon, swap);
        char b[384];
        int n = snprintf(b, sizeof b,
                         "anon %ld swap %ld charge %zu net %ld decode %zu tiles %zu rings %zu static %zu twins %zu "
                         "pages %zu scratch %zu tileroom %zu\n",
                         anon, swap, mem::charge() / 1024, net, mem::live(mem::Class::Decode) / 1024,
                         mem::live(mem::Class::Tiles) / 1024, mem::rings() / 1024, mem::statics() / 1024,
                         mem::copied(mem::Copy::Twins) / 1024, mem::copied(mem::Copy::Pages) / 1024,
                         mem::copied(mem::Copy::Scratch) / 1024, mem::tile_room() / 1024);
        write_atomic(run + "/funeos.mem", b, n > 0 ? (size_t)std::min(n, (int)sizeof b - 1) : 0);
        if (board::kMem.gate == board::GateMode::Total)
            mem::shadow(net, board::kMem.gate_net_kb);
    }
}

std::string exit_line(long anon, long swap, long use, long limit, bool net)
{
    if constexpr (!board::kMem.ledger)
        return "";
    else
        return "; mem net " + std::to_string(mem::net_kb(anon, swap)) + " kB, charge " +
               std::to_string(mem::charge() / 1024) + " kB at the exit, the " + (net ? "net" : "total") + " gate " +
               std::to_string(use) + " kB over " + std::to_string(limit) + " kB";
}

}

void MemGate::start(const MemGatePaths& p, long gate_kb)
{
    p_ = p;
    gate_kb_ = gate_kb;
    std::string adj = trim(read_small(p_.proc + "/oom_score_adj"));
    if (!adj.empty() && adj != "0")
        fprintf(stderr, "funeos: oom_score_adj %s, not 0\n", adj.c_str());
#if FD_DEVCTL
    if constexpr (board::kMemFloorKb > 0)
        floor_kb_ = std::max(floor_kb_, atol(trim(read_small(p_.dev_dir + "/memfloor")).c_str()));
    long dev = board::kMemFloorKb > 0 ? 0 : atol(trim(read_small(p_.dev_dir + "/anongate")).c_str());
    if (dev > 0) {
        gate_kb_ = dev;
        dev_ = true;
    }
#endif
}

int PageIn::run(int cap)
{
    static const uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
    const uint8_t* b = (const uint8_t*)p;
    unsigned char res[64];
    int got = 0;
    while (at < bytes && got < cap) {
        uintptr_t a0 = (uintptr_t)(b + at) & ~(page - 1);
        size_t n = std::min<size_t>(sizeof res, ((uintptr_t)(b + bytes) - a0 + page - 1) / page), i = 0;
        if (mincore((void*)a0, n * page, res) != 0) {
            at = bytes;
            break;
        }
        for (; i < n && got < cap; i++)
            if (!(res[i] & 1)) {
                (void)*(const volatile uint8_t*)std::max(b + at, (const uint8_t*)(a0 + i * page));
                got++;
            }
        at = std::min(bytes, (size_t)(a0 + i * page - (uintptr_t)b));
    }
    return got;
}

void MemGate::end()
{
    write_atomic(p_.run_dir + "/funeos.memgate.exit", "", 0);
    off_ = true;
}

GateStep MemGate::floor_step(long anon, long swap)
{
    if (avail_kb_ < 0 || avail_kb_ >= floor_kb_) {
        over_ = 0;
        return GateStep::Ok;
    }
    if (++over_ < kOverReads)
        return GateStep::Low;
    crash::note("available " + std::to_string(avail_kb_) + " kB under " + std::to_string(floor_kb_) + " kB, anon " +
                std::to_string(anon) + " kB swap " + std::to_string(swap) + " kB, exit");
    end();
    return GateStep::Exit;
}

GateStep MemGate::tick(int64_t ms, bool healthy)
{
    fresh_ = false;
    if (off_ || ++beats_ % kEvery != 0)
        return GateStep::Ok;
    if constexpr (board::kMemFloorKb > 0) {
        avail_kb_ = mem::available_kb(p_.meminfo.c_str());
        fresh_ = avail_kb_ >= 0;
    }
    if (!healthy)
        return GateStep::Ok;
    if (last_ >= 0 && ms - last_ > kGapMs)
        over_ = 0;
    last_ = ms;
    long anon = 0, swap = 0;
    if (!mem::anon_swap_kb(p_.proc, &anon, &swap)) {
        over_ = 0;
        return GateStep::Ok;
    }
    ledger_read(p_.run_dir, anon, swap);
    if constexpr (board::kMemFloorKb > 0)
        return floor_step(anon, swap);
    long use = anon + swap, limit = gate_kb_;
    if constexpr (board::kMem.ledger)
        if (!dev_)
            use = mem::gate_use(anon, swap, mode, gate_kb_, net_kb, &limit);
    if (use <= limit) {
        over_ = 0;
        return GateStep::Ok;
    }
    if (++over_ < kOverReads)
        return GateStep::Ok;
    crash::note("anon " + std::to_string(anon) + " kB swap " + std::to_string(swap) + " kB over " +
                std::to_string(board::kMem.ledger ? limit : gate_kb_) + " kB, exit" +
                exit_line(anon, swap, use, limit, limit != gate_kb_));
#if FD_DEVCTL
    if (dev_)
        unlink((p_.dev_dir + "/anongate").c_str());
#endif
    end();
    return GateStep::Exit;
}

}
