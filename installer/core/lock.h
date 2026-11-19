#pragma once
#include <string>

#include "adb.h"

namespace fd::inst {

constexpr const char* kUnitLock = "/tmp/funeos-devlock";
constexpr const char* kLockOwner = "funeos-install";

class InstanceLock {
public:
    InstanceLock() = default;
    ~InstanceLock();
    InstanceLock(const InstanceLock&) = delete;
    InstanceLock& operator=(const InstanceLock&) = delete;
    bool take(const std::string& data, std::string& why);
    void release();
    bool held() const;

private:
#ifdef _WIN32
    void* h_ = nullptr;
#else
    int fd_ = -1;
#endif
};

enum class UnitLock { Ours, Other, Error };

std::string unit_lock_owner(const std::string& run, const std::string& boot);
UnitLock unit_lock_take(Adb& adb, const std::string& owner, std::string& holder, std::string* why = nullptr);
bool unit_lock_release(Adb& adb, const std::string& owner);
std::string unit_lock_holder(Adb& adb);

}
