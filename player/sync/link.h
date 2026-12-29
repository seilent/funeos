#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "../link/frame.h"
#include "clocks.h"
#include "plan.h"
#include "table.h"

namespace fd {

constexpr uint8_t kSyncVersion = 1;
constexpr size_t kSyncListBytes = 15360, kSyncWaitsMax = 200, kSyncConfirmMax = 64;

struct SyncSay {
    uint8_t version = kSyncVersion;
    SyncTime time;
    uint64_t unit = 0;
    uint32_t crc = 0, songs = 0, run = 0;
    uint16_t kinds = 0, can = 0;
    bool whole = false, full = false, summed = false, takes = false;
    std::string waits;
    SyncSums sums{};
};

struct SyncCursor {
    uint8_t source = 0, kind = 0;
    uint64_t key = 0;
    bool begun = false;
};

struct SyncWant {
    uint32_t run = 0;
    std::vector<bool> groups;
    SyncCursor from;
};

using SyncNames = std::vector<std::pair<LogKind, std::string>>;

struct SyncGot1 {
    uint32_t run = 0;
    std::vector<SyncEntry> entries;
    SyncCursor next;
    bool more = false, stale = false;
};

std::vector<uint8_t> sync_say_frame(const SyncSay& s, uint16_t seq);
[[nodiscard]] bool sync_say_parse(const LinkFrame& f, SyncSay& out);
std::vector<uint8_t> sync_group_frame(const std::string& record, uint16_t seq);
[[nodiscard]] bool sync_group_body(const LinkFrame& f, std::string& record);
std::vector<uint8_t> sync_want_frame(const SyncWant& w, uint16_t seq);
[[nodiscard]] bool sync_want_parse(const LinkFrame& f, SyncWant& out);
std::vector<uint8_t> sync_list_frame(uint32_t run, const std::string& entries, const SyncCursor* next, uint16_t seq);
std::vector<uint8_t> sync_names_frame(uint32_t run, const SyncNames& names, uint16_t seq);
[[nodiscard]] bool sync_names_parse(const LinkFrame& f, uint32_t& run, SyncNames& names);
std::vector<uint8_t> sync_absent_frame(uint32_t run, const std::vector<bool>& absent, uint16_t seq);
[[nodiscard]] bool sync_absent_parse(const LinkFrame& f, size_t asked, uint32_t& run, std::vector<bool>& absent);
std::vector<uint8_t> sync_list_stale(uint32_t run, uint16_t seq);
[[nodiscard]] bool sync_list_parse(const LinkFrame& f, SyncGot1& out);
std::vector<uint8_t> sync_done_frame(const SyncCounts& n, uint32_t run, uint16_t seq);
[[nodiscard]] bool sync_done_parse(const LinkFrame& f, SyncCounts& out, uint32_t& run);

bool sync_entry_pack(const SyncEntry& e, std::string& out);
int sync_list_walk(const std::vector<SyncSource>& from, const SyncTable& mine, const std::vector<bool>& groups,
                   uint16_t kinds, SyncCursor& at, std::string& out);

}
