#pragma once
#include <cstdint>
#include <functional>
#include <string>

#include "abdata.h"

namespace fd {

enum class BootTarget : uint8_t { Funeos, Android, Fastboot, Recovery, Reboot };

inline constexpr const char* kBootSlotReset = "the slot data was reset";

const char* boot_target_name(BootTarget t);
std::string boot_target_failed(BootTarget t);
bool boot_switches(BootTarget t, const std::string& ab_conf, const std::string& cmdline);
bool boot_switches(BootTarget t);
std::string boot_target(BootTarget t, const std::string& misc, const std::string& ab_conf, const std::string& cmdline,
                        const MiscIo& io = {});
std::string boot_target(BootTarget t);
std::string boot_slot_line(const std::string& ab_conf, const std::string& cmdline, const uint8_t* ab);
std::string boot_slot_line();

class BootRequest {
public:
    explicit BootRequest(std::function<std::string(BootTarget)> write) : write_(std::move(write)) {}
    std::string operator()(BootTarget t);
    bool pending() const { return pending_; }
    bool take(const std::string& run_dir);

private:
    std::function<std::string(BootTarget)> write_;
    bool pending_ = false;
    BootTarget target_ = BootTarget::Fastboot;
};

}
