#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <cstdio>
#include <string>
#include <unistd.h>

#include "../lib/upt.h"
#include "../lib/util.h"
#include "update.h"
#include "upttext.h"

namespace fd {

#if defined(FD_BOARD_A50)
inline constexpr const UptBoard& kUptBoard = kA50Board;
#elif defined(FD_BOARD_A40)
inline constexpr const UptBoard& kUptBoard = kA40Board;
#elif defined(FD_BOARD_A30)
inline constexpr const UptBoard& kUptBoard = kA30Board;
#elif defined(FD_BOARD_M500)
inline constexpr const UptBoard& kUptBoard = kM500Board;
#elif defined(FD_BOARD_DX160)
inline constexpr const UptBoard& kUptBoard = kDX160Board;
#else
inline constexpr const UptBoard& kUptBoard = kA105Board;
#endif

constexpr size_t kUptDtbo = 1, kUptDtbo004 = 2;

constexpr size_t upt_entry(size_t part, size_t dtbo) { return part == 0 ? 0 : part == 1 ? dtbo : part + 1; }

enum class UptError { Ok, Io, Magic, Version, Crc, Layout, Size, Hash, Seq, Cancelled };

struct UptSig {
    UptSign sign = UptSign::Unsigned;
    std::string why = "no statement";
    uint32_t seq = 0;
    std::string version;
};

const char* upt_error_name(UptError e);
bool upt_read(int fd, uint8_t* p, size_t n, uint64_t at);
UptError upt_whole(const uint8_t* raw, uint64_t file_size, UptHeader& out);
void upt_pick_own(const uint8_t* raw, UptHeader& h);
UptError upt_head(const uint8_t* raw, uint64_t file_size, UptHeader& out);
UptError upt_scan(int fd, uint64_t file_size, UptHeader& out, uint8_t* sha, const std::atomic<bool>* cancel = nullptr,
                  const std::function<void()>& tick = {});
UptError upt_open(int fd, uint64_t file_size, UptHeader& out);
bool upt_marked(const std::string& path, UptHeader& h);
bool upt_statement(const std::string& path, sig::FwStatement& s);
UptError upt_sig(const std::string& sig_path, const UptHeader& head, const uint8_t* sha, uint64_t size, uint32_t floor,
                 UptSig& out);
int upt_pick(const UptHeader& h, const std::function<bool(uint64_t n, uint8_t* sha)>& table, const std::string& model);
UptCheck a105_check_upt(const std::string& path, const std::atomic<bool>* cancel, UptStamp* stamp, UptInfo* info,
                        uint32_t floor, const UpdEnv* env = nullptr);

int dir_space(const std::string& dir, uint64_t& avail, uint64_t& total);

struct UptKeepIo {
    int (*space)(const std::string& dir, uint64_t& avail, uint64_t& total) = dir_space;
    int (*sync)(int fd) = ::fsync;
    int (*rename)(const char* from, const char* to) = rename_sync;
    const std::atomic<bool>* cancel = nullptr;
};

bool upt_computer_only(uint64_t seq);
std::string upt_confirm(const UptInfo& info);
std::string upt_keep(const std::string& path, const std::string& dir, const UptKeepIo& io = {});
std::string upt_result_title(const std::string& word);
std::string upt_keep_text(const std::string& why);
std::string upt_confirm_text(const UptInfo& info);
std::string upt_same_title(const UptInfo& info);
std::string upt_same_text(const UptInfo& info);
bool upt_drop_on_ok(const std::string& word, const std::string& dir);

}
