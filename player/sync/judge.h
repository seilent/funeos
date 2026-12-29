#pragma once
#include <cstdint>

#include "../lib/logseam.h"
#include "group.h"

namespace fd {

enum class SyncState : uint8_t { None, Live, Gone, Off };
enum class SyncAt : uint8_t { Own, Card, Area };
enum class SyncTake : uint8_t { Fill, Sync, Primary };
enum class SyncSum : uint8_t { Unknown, Same, Other };
enum class SyncDo : uint8_t { Nothing, Stamp, Add, Replace, Remove, Ask, Confirm, Differ, Note };

constexpr uint8_t kSyncActs = 1, kSyncService = 2, kSyncHand = 4, kSyncWhole = 8, kSyncSecond = 16, kSyncMoved = 32,
                  kSyncSide = 64, kSyncBare = 128;

struct SyncItem {
    uint64_t key = 0, stamp = 0, origin = 0, size = 0;
    int64_t time = 0;
    uint32_t crc = 0;
    LogKind kind = LogKind::File;
    SyncState state = SyncState::None;
    SyncAt at = SyncAt::Own;
    uint8_t flags = 0;

    bool acts() const { return flags & kSyncActs; }
    bool fetched() const { return (flags & (kSyncService | kSyncHand)) == kSyncService; }
    bool live() const { return state == SyncState::Live; }
    bool bare() const { return flags & kSyncBare; }
};
static_assert(sizeof(SyncItem) == 48);

struct SyncRule {
    SyncTake take = SyncTake::Fill;
    bool full = false, removes = true, area = false;
};

struct SyncVerdict {
    SyncDo what = SyncDo::Nothing;
    bool own = false;

    bool operator==(const SyncVerdict& o) const { return what == o.what && own == o.own; }
};

struct SyncPair {
    const SyncGroup& group;
    const SyncMember& me;
    const SyncMember& peer;
};

constexpr bool sync_file_kind(LogKind k) { return k == LogKind::File; }
constexpr bool sync_fetched_kind(LogKind k)
{
    return k == LogKind::Lyric || k == LogKind::Artist || k == LogKind::Source || k == LogKind::Cover;
}
constexpr bool sync_valued_kind(LogKind k) { return k == LogKind::Setting || k == LogKind::EqFile; }

bool sync_acts(const SyncGroup& g, const SyncMember& holder, const SyncMember& other, const SyncItem& i,
               SyncAt other_at, bool other_has, bool both, uint64_t lifted);
bool sync_later(const SyncItem& a, const SyncItem& b);
bool sync_same(const SyncItem& a, const SyncItem& b, bool& sure);
SyncVerdict sync_judge(const SyncRule& r, const SyncItem& mine, const SyncItem& theirs,
                       SyncSum sum = SyncSum::Unknown);

}
