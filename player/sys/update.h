#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace fd {

enum class UptCheck { Ok, Missing, Bad, Cancelled };

struct UptStamp {
    int64_t size = -1, mtime = -1;
    bool operator==(const UptStamp& o) const { return size == o.size && mtime == o.mtime; }
};

int update_battery_min();
std::string md5_hex(const void* data, size_t n);
bool upt_stamp(const std::string& path, UptStamp& out);
std::vector<std::string> recovery_pick(const std::string& card_root);
UptCheck check_upt(const std::string& path, const std::atomic<bool>* cancel = nullptr, UptStamp* stamp = nullptr);

class UptChecker {
public:
    ~UptChecker();
    bool start(const std::string& path);
    void cancel() { cancel_ = true; }
    void stop();
    bool running() const { return th_.joinable() && !done_.load(); }
    bool take(UptCheck& out, UptStamp& stamp);

private:
    std::thread th_;
    std::atomic<bool> done_{false}, cancel_{false};
    UptCheck result_ = UptCheck::Missing;
    UptStamp stamp_;
};

}
