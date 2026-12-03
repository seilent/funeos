#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <cstdio>
#include <string>
#include <unistd.h>

#include "update.h"

namespace fd {

constexpr size_t kUptHead = 4096, kUptEntries = 5, kUptName = 16, kUptEntrySize = 64, kUptRelease = 64;
constexpr size_t kUptDtbo = 1, kUptDtbo004 = 2;
constexpr uint32_t kUptVersion = 2;
constexpr uint64_t kUptTotalMax = 256ull << 20;
constexpr const char* kUptNames[kUptEntries] = {"system", "dtbo", "dtbo-004", "vbmeta", "boot"};
constexpr uint64_t kUptCaps[kUptEntries] = {3145728000ull, 4194304, 4194304, 1048576, 50331648};

constexpr size_t upt_entry(size_t part, size_t dtbo) { return part == 0 ? 0 : part == 1 ? dtbo : part + 1; }

struct UptEntry {
    std::string name;
    uint64_t off = 0, size = 0;
    uint8_t sha[32] = {};
};

struct UptHead {
    uint32_t version = 0;
    uint64_t seq = 0;
    std::string release, changes;
    UptEntry e[kUptEntries];
};

enum class UptError { Ok, Io, Magic, Version, Crc, Layout, Size, Hash, Seq, Cancelled };

struct UptSig {
    UptSign sign = UptSign::Unsigned;
    std::string why = "no statement";
    uint32_t seq = 0;
    std::string version;
};

const char* upt_error_name(UptError e);
UptError upt_head(const uint8_t* raw, uint64_t file_size, UptHead& out);
UptError upt_scan(int fd, uint64_t file_size, UptHead& out, uint8_t* sha, const std::atomic<bool>* cancel = nullptr,
                  const std::function<void()>& tick = {});
UptError upt_sig(const std::string& sig_path, const uint8_t* sha, uint64_t size, uint64_t head_seq, uint32_t floor,
                 UptSig& out);
int upt_pick(const UptHead& h, const std::function<bool(uint64_t n, uint8_t* sha)>& table, const std::string& model);
UptCheck a105_check_upt(const std::string& path, const std::atomic<bool>* cancel, UptStamp* stamp, UptInfo* info,
                        uint32_t floor, const UpdEnv* env = nullptr);

int dir_space(const std::string& dir, uint64_t& avail, uint64_t& total);

struct UptKeepIo {
    int (*space)(const std::string& dir, uint64_t& avail, uint64_t& total) = dir_space;
    int (*sync)(int fd) = ::fsync;
    int (*rename)(const char* from, const char* to) = ::rename;
};

std::string upt_confirm(const UptInfo& info);
std::string upt_keep(const std::string& path, const std::string& dir, const UptKeepIo& io = {});
std::string upt_result_text(const std::string& word);
std::string upt_result_title(const std::string& word);
std::string upt_arm_text(const std::string& why);
std::string upt_keep_text(const std::string& why);
std::string upt_confirm_text(const UptInfo& info);
std::string upt_same_title(const UptInfo& info);
std::string upt_same_text(const UptInfo& info);
void upt_drop_on_ok(const std::string& word, const std::string& dir);

}
