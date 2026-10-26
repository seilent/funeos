#pragma once
#include <cstdint>
#include <functional>
#include <string>

#include "abdata.h"

namespace fd {

constexpr uint8_t kArmTriesMin = 5;
constexpr const char* kUpdDataDir = "/data/funeos/update";
constexpr const char* kUpdDataRel = "/funeos/update";

struct UpdEnv {
    std::string misc, sys_block = "/sys/class/block", dev_dir = "/dev";
    std::string ab_conf, cmdline;
    std::string data_dir = kUpdDataDir, card_root;
    uint32_t own_seq = 0;
    MiscIo io;
};

enum class Early { Nothing, Cleared, Rearm };

UpdEnv upd_env();
std::string slot_part(const UpdEnv& env, const char* name, int slot);
uint64_t part_bytes(const UpdEnv& env, const std::string& dev);
bool part_sha(const std::string& dev, uint64_t n, uint8_t* sha, const std::function<void()>& tick = {},
              const MiscIo& io = {});
bool rec_stale(const UpdRecord& r, const uint8_t* boot_sha);
std::string upd_arm(const UpdEnv& env, RecKind kind, const std::string& file);
Early upd_early(const UpdEnv& env, std::string& word, std::string& why);

}
