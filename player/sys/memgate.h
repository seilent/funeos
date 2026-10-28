#pragma once
#include <cstdint>
#include <string>

namespace fd {

struct MemGatePaths {
    std::string proc, run_dir, dev_dir;
};

bool anon_swap_kb(const std::string& proc, long* anon, long* swap);
long mem_available_kb(const std::string& meminfo);

class MemGate {
public:
    void start(const MemGatePaths& p, long gate_kb);
    bool tick(int64_t boot_ms, bool healthy);
    long gate_kb() const { return gate_kb_; }
    bool off() const { return off_; }

private:
    MemGatePaths p_;
    long gate_kb_ = 0;
    bool off_ = false, dev_ = false;
    int beats_ = 0, over_ = 0;
    int64_t last_ = -1;
};

}
