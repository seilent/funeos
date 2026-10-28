#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fd {

class Markers {
public:
    void start(const std::string& run_dir, const std::string& healthy_file, const std::string& clean_file);
    void stamp(const char* name, int64_t boot_ms);
    void first_frame(int64_t now_ms);
    void heartbeat(int64_t now_ms);
    void stop();
    void poweroff();
    void recovery();
    void restart();
    static bool early_crash(const std::string& runs_file);
    int healthy_s() const { return healthy_s_; }
    bool healthy() const { return healthy_; }
    uint32_t seq() const { return seq_; }

private:
    std::string dir_;
    std::string clean_;
    int healthy_s_ = 600;
    std::vector<std::pair<std::string, int64_t>> stamps_;
    int64_t first_ = -1;
    bool healthy_ = false;
    uint32_t seq_ = 0;
};

}
