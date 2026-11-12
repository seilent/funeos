#include "memgate.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <sys/mman.h>
#include <unistd.h>

#include "../core/memledger.h"
#include "../lib/util.h"
#include "sd.h"

namespace fd {

namespace {

constexpr int kEvery = 3;
constexpr int kOverReads = 2;
constexpr int64_t kGapMs = 15000;
constexpr int kMaxExits = 3;

void ledger_read(const std::string& run, long anon, long swap)
{
    if constexpr (board::kMem.ledger) {
        mem::g_anon = anon;
        mem::g_swap = swap;
        long net = mem::net_kb(anon, swap);
        char b[256];
        int n = snprintf(b, sizeof b,
                         "anon %ld swap %ld charge %zu net %ld decode %zu tiles %zu rings %zu static %zu\n", anon, swap,
                         mem::charge() / 1024, net, mem::live(mem::Class::Decode) / 1024,
                         mem::live(mem::Class::Tiles) / 1024, mem::live(mem::Class::Rings) / 1024,
                         mem::statics() / 1024);
        write_atomic(run + "/funeos.mem", b, (size_t)n);
        if (board::kMem.gate == board::GateMode::Total)
            mem::shadow(net, board::kMem.gate_net_kb);
    }
}

void exit_line(long anon, long swap, long use, long limit, bool net)
{
    if constexpr (board::kMem.ledger)
        fprintf(stderr, "funeos: mem net %ld kB, charge %zu kB at the exit, the %s gate %ld kB over %ld kB\n",
                mem::net_kb(anon, swap), mem::charge() / 1024, net ? "net" : "total", use, limit);
}

}

void MemGate::start(const MemGatePaths& p, long gate_kb)
{
    p_ = p;
    gate_kb_ = gate_kb;
    std::string adj = trim(read_small(p_.proc + "/oom_score_adj"));
    if (!adj.empty() && adj != "0")
        fprintf(stderr, "funeos: oom_score_adj %s, not 0\n", adj.c_str());
    int exits = atoi(trim(read_small(p_.run_dir + "/funeos.memgate")).c_str());
    if (exits >= kMaxExits) {
        off_ = true;
        fprintf(stderr, "funeos: memory gate off, %d exits this boot\n", exits);
    }
    long dev = atol(trim(read_small(p_.dev_dir + "/anongate")).c_str());
    if (dev > 0) {
        gate_kb_ = dev;
        dev_ = true;
    }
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

bool anon_swap_kb(const std::string& proc, long* anon, long* swap)
{
    long size, resident, shared;
    FILE* f = fopen((proc + "/statm").c_str(), "r");
    if (!f)
        return false;
    int n = fscanf(f, "%ld %ld %ld", &size, &resident, &shared);
    fclose(f);
    if (n != 3 || resident < shared)
        return false;
    *anon = (resident - shared) * (sysconf(_SC_PAGESIZE) / 1024);
    *swap = 0;
    f = fopen((proc + "/status").c_str(), "r");
    if (!f)
        return false;
    char line[256];
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "VmSwap: %ld", swap) == 1)
            break;
    fclose(f);
    return true;
}

long mem_available_kb(const std::string& meminfo)
{
    std::string t = read_small(meminfo);
    size_t at = t.find("MemAvailable:");
    return at == std::string::npos ? -1 : strtol(t.c_str() + at + 13, nullptr, 10);
}

bool MemGate::tick(int64_t ms, bool healthy)
{
    if (off_ || !healthy || ++beats_ % kEvery != 0)
        return false;
    if (last_ >= 0 && ms - last_ > kGapMs)
        over_ = 0;
    last_ = ms;
    long anon = 0, swap = 0;
    if (!anon_swap_kb(p_.proc, &anon, &swap)) {
        over_ = 0;
        return false;
    }
    ledger_read(p_.run_dir, anon, swap);
    long use = anon + swap, limit = gate_kb_;
    if constexpr (board::kMem.ledger)
        if (!dev_)
            use = mem::gate_use(anon, swap, mode, gate_kb_, net_kb, &limit);
    if (use <= limit) {
        over_ = 0;
        return false;
    }
    if (++over_ < kOverReads)
        return false;
    fprintf(stderr, "funeos: anon %ld kB swap %ld kB over %ld kB, exit\n", anon, swap,
            board::kMem.ledger ? limit : gate_kb_);
    exit_line(anon, swap, use, limit, limit != gate_kb_);
    int exits = atoi(trim(read_small(p_.run_dir + "/funeos.memgate")).c_str()) + 1;
    std::string text = std::to_string(exits) + "\n";
    write_atomic(p_.run_dir + "/funeos.memgate", text.data(), text.size());
    write_atomic(p_.run_dir + "/funeos.memgate.exit", "", 0);
    if (dev_)
        unlink((p_.dev_dir + "/anongate").c_str());
    off_ = true;
    return true;
}

}
