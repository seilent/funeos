#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "../ui/tokens.h"

namespace fd {

enum class UptCheck { Ok, Missing, Bad, Cancelled, Other };
enum class UptSign { Unsigned, Signed, TestSigned, Older };

struct UptStamp {
    int64_t size = -1, mtime = -1;
    uint64_t ino = 0;
    bool operator==(const UptStamp& o) const { return size == o.size && mtime == o.mtime && ino == o.ino; }
};

struct UptInfo {
    UptSign sign = UptSign::Unsigned;
    std::string name, version, other, why, title;
};

inline int update_battery_min() { return tok::update_batteryMin >> 16; }
std::string md5_hex(const void* data, size_t n);
bool upt_stamp(const std::string& path, UptStamp& out);
std::vector<std::string> recovery_pick(const std::string& card_root);
const char* upt_sign_name(UptSign s);
UptCheck check_upt(const std::string& path, const std::atomic<bool>* cancel = nullptr, UptStamp* stamp = nullptr,
                   UptInfo* info = nullptr, uint32_t floor = 0);

class UptChecker {
public:
    ~UptChecker();
    bool start(const std::string& card_root, uint32_t floor);
    void cancel() { cancel_ = true; }
    void stop();
    bool running() const { return th_.joinable() && !done_.load(); }
    bool busy() const { return th_.joinable(); }
    bool take(UptCheck& out, UptStamp& stamp, UptInfo& info);

private:
    std::thread th_;
    std::atomic<bool> done_{false}, cancel_{false};
    UptCheck result_ = UptCheck::Missing;
    UptStamp stamp_;
    UptInfo info_;
};

}
