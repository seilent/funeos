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
#include "view.h"

namespace fd {

constexpr size_t kSyncWorkMax = 16384;

enum class SyncStep : uint8_t { Stamp, Note, Add, Replace, Rename, Remove };
enum class SyncWith : uint8_t { None, Song, Folder };

struct SyncWork {
    uint64_t key = 0, stamp = 0, origin = 0, from = 0;
    LogKind kind = LogKind::File;
    SyncStep step = SyncStep::Stamp;
    SyncAt at = SyncAt::Own;
    bool own = false;
    SyncWith with = SyncWith::None;
    bool tie = false, asked = false;
};
static_assert(sizeof(SyncWork) == 40);

struct SyncLoss {
    LogKind kind = LogKind::File;
    SyncStep step = SyncStep::Replace;
    uint64_t key = 0, theirs = 0, their_maker = 0, mine = 0, my_maker = 0;

    bool operator<(const SyncLoss& o) const
    {
        return std::tie(kind, step, key, theirs, their_maker, mine, my_maker) <
               std::tie(o.kind, o.step, o.key, o.theirs, o.their_maker, o.mine, o.my_maker);
    }
    bool operator==(const SyncLoss& o) const { return !(*this < o) && !(o < *this); }
};

struct SyncRename {
    std::string from, to;
    bool dir = false;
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
    std::vector<SyncLoss> use;

    static uint64_t id(LogKind kind, uint64_t key) { return key ^ ((uint64_t)kind + 1) * 0x9e3779b97f4a7c15ull; }
};

struct SyncPlan {
    std::vector<SyncWork> work;
    std::vector<SyncAsk> ask;
    std::vector<uint64_t> differ, clash;
    std::vector<std::pair<LogKind, uint64_t>> confirm;
    std::vector<std::pair<uint64_t, uint64_t>> sides;
    SyncCounts n;
    uint64_t need[2] = {};
    uint32_t files[2] = {};
    bool more = false, cut = false;
};

bool sync_fixed_list(uint64_t list);

using SyncNameOf = std::function<std::string(uint64_t)>;

std::vector<bool> sync_differ(const SyncSums& a, const SyncSums& b);
std::vector<SyncRename> sync_names(SyncTake take, SyncTable& mine, const SyncTable& theirs,
                                   const std::vector<bool>& differ, const SyncNameOf& mine_name);
SyncPlan sync_plan(const SyncRule& r, const SyncTable& mine, const SyncTable& theirs, const std::vector<bool>& differ,
                   const SyncAnswers& answers);
bool sync_needs_take(const SyncCounts& n, const SyncCounts& done, uint32_t songs, bool first);
std::vector<uint64_t> sync_list_order(const std::vector<SyncEntry>& rows, const std::vector<uint64_t>& now);

}
