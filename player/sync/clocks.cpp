#include "clocks.h"

#include <algorithm>

#include "../lib/ident.h"
#include "../net/clock.h"

namespace fd {

namespace {

bool ahead(uint64_t highest, int64_t wall) { return wall >= 0 && (highest >> 16) > (uint64_t)wall + kAheadDayMs; }

}

bool sync_time_ok(const SyncTime& t)
{
    return t.wall >= -1 && t.wall <= (int64_t)(kHlcMaxMs - kAheadDayMs) && t.highest <= kHlcMax;
}

bool sync_time_ahead(const SyncTime& t) { return ahead(t.highest, t.wall); }

SyncClash sync_clash(const SyncTime& mine, const SyncTime& theirs)
{
    if (mine.wall >= 0 && theirs.wall >= 0 &&
        std::max(mine.wall, theirs.wall) - std::min(mine.wall, theirs.wall) > (int64_t)kAheadDayMs)
        return SyncClash::Apart;
    if (ahead(mine.highest, mine.wall) || ahead(mine.highest, theirs.wall))
        return SyncClash::Mine;
    if (ahead(theirs.highest, mine.wall) || ahead(theirs.highest, theirs.wall))
        return SyncClash::Theirs;
    return SyncClash::None;
}

uint64_t sync_stamp_limit(const SyncTime& mine, const SyncTime& theirs)
{
    int64_t wall = mine.wall >= 0 ? mine.wall : theirs.wall;
    if (wall >= 0)
        return ((uint64_t)wall + kAheadDayMs) << 16 | 0xffff;
    uint64_t from = std::max(mine.highest >> 16, (uint64_t)build_utc() * 1000);
    return std::min(from + 365 * kAheadDayMs, kHlcMaxMs - 1) << 16 | 0xffff;
}

}
