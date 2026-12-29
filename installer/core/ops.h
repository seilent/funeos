#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "adb.h"
#include "fastboot.h"

namespace fd {
struct Ext4;
}

namespace fd::inst {

constexpr const char* kRunDir = "/tmp/funeos";
constexpr const char* kDumpMd5 = "/tmp/funeos/funeos.dump.md5";
constexpr const char* kSetupDir = "/data/funeos/setup";
constexpr const char* kStorage = "/storage";
constexpr const char* kFuneosCard = "/mnt/sd_0";
constexpr const char* kCardHost = "30b50000.mmc";
constexpr uint64_t kVbmetaZero = 1048576, kUserdataHead = 4194304;

std::string run_file(const std::string& name);
std::string trimmed(std::string s);
std::string upper_first(std::string s);
std::string head_word(const std::string& s);
std::vector<std::string> lines_of(const std::string& text);
bool ext_path(Ext4& x, const std::string& path, uint64_t max, std::string& out);
std::string quoted(const std::string& s);
int battery_level(const std::string& v);
bool dx160_props(Adb& a, std::vector<std::string>& props);
bool dx160_model(const std::vector<std::string>& props);
std::string dx160_board(Adb& a);

bool sh(Adb& a, const std::string& cmd, std::string& out, int& rc, uint64_t idle_ms = kAdbMsgMs);
bool sh_ok(Adb& a, const std::string& cmd, uint64_t idle_ms = kAdbMsgMs);
std::string sh_text(Adb& a, const std::string& cmd, uint64_t idle_ms = kAdbMsgMs);
bool sh_cat(Adb& a, const std::string& path, std::string& out);
bool put_text(Adb& a, const std::string& path, const std::vector<std::string>& lines, std::string* why = nullptr);
std::string loader_word(Adb& a);

struct SlotVars {
    bool ok = false;
    std::string successful, unbootable, why;
    int tries = -1;
};

std::string fb_var(Fastboot& fb, const std::string& name, bool& ok);
SlotVars slot_vars(Fastboot& fb, int index);
bool part_bytes(Fastboot& fb, const std::string& name, uint64_t& bytes);

std::string md5_cmd(const std::string& name, uint64_t bytes);
std::string dump_cmd(const std::string& name);
std::string dump_disk_cmd(uint64_t offset, uint64_t bytes);
bool unit_md5(Adb& a, const std::string& name, uint64_t bytes, std::string& md5, uint64_t idle_ms, const Stop& stop,
             std::string* why = nullptr);
bool parse_sum(const std::string& line, std::string& md5, uint64_t& bytes);

}
