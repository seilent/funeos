#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <tuple>
#include <unordered_set>
#include <vector>

#include "judge.h"
#include "table.h"

namespace fd {

constexpr size_t kSyncWorkMax = 16384;

enum class SyncStep : uint8_t { Stamp, Note, Add, Replace, Rename, Remove };

struct SyncWork {
    uint64_t key = 0, stamp = 0, origin = 0, from = 0;
    LogKind kind = LogKind::File;
    SyncStep step = SyncStep::Stamp;
    SyncAt at = SyncAt::Own;
    bool own = false;
};
static_assert(sizeof(SyncWork) == 40);

struct SyncRename {
    std::string from, to;
    bool dir = false;
};

struct SyncCounts {
    uint32_t add = 0, replace = 0, remove = 0, rename = 0;
    uint32_t lists_remove = 0, marks_remove = 0, marks_replace = 0, fetched_remove = 0, chosen = 0, eq = 0, settings = 0;
    uint32_t differ = 0, ask = 0, confirm = 0, clash = 0, held = 0, no_room = 0;
    uint64_t bytes = 0;

    uint32_t songs_lost() const { return replace + ask + remove + lists_remove; }
};

struct SyncAsk {
    uint64_t key = 0, mine = 0, theirs = 0;
    SyncAt at = SyncAt::Card;

    bool operator<(const SyncAsk& o) const
    {
        return std::tie(key, mine, theirs, at) < std::tie(o.key, o.mine, o.theirs, o.at);
    }
};

struct SyncAnswers {
    std::map<SyncAsk, bool> same;
    std::unordered_set<uint64_t> gone, no_room;

    static uint64_t id(LogKind kind, uint64_t key) { return key ^ ((uint64_t)kind + 1) * 0x9e3779b97f4a7c15ull; }
};

struct SyncPlan {
    std::vector<SyncWork> work;
    std::vector<SyncAsk> ask;
    std::vector<uint64_t> differ, clash;
    std::vector<std::pair<LogKind, uint64_t>> confirm;
    SyncCounts n;
    bool more = false;
};

using SyncNameOf = std::function<std::string(uint64_t)>;

std::vector<bool> sync_differ(const SyncSums& a, const SyncSums& b);
std::vector<SyncRename> sync_names(SyncTake take, SyncTable& mine, const SyncTable& theirs,
                                   const std::vector<bool>& differ, const SyncNameOf& mine_name);
SyncPlan sync_plan(const SyncRule& r, const SyncTable& mine, const SyncTable& theirs, const std::vector<bool>& differ,
                   const SyncAnswers& answers);
bool sync_needs_take(const SyncCounts& n, const SyncCounts& done, uint32_t songs, bool first);
std::vector<uint64_t> sync_list_order(const std::vector<SyncEntry>& rows, const std::vector<uint64_t>& now);

}
