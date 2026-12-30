#pragma once
#include <cstdint>

#include "../board/board.h"
#include "../sync/view.h"

#ifndef FD_SYNC
#define FD_SYNC 0
#endif

namespace fd {

constexpr bool kSyncUi = FD_SYNC && board::kHasWifi && board::kWebPeers > 0;
constexpr bool kSyncShown = false;
constexpr int64_t kSyncWindowMs = 600000, kSyncCalmMs = 10000, kSyncOpenMs = 60000;

enum class SyncSheet : uint8_t { None, Info, Remake, Near, Players, Member, Mode, Removes, Card, What, Changes, Differ };
enum class SyncDialog : uint8_t { Pair, Forget, Leave, Copy, Date, Remake };
enum class SyncStat : uint8_t {
    Starting,
    Unread,
    Newer,
    NoNetwork,
    Alone,
    Clash,
    Waits,
    Runs,
    Copies,
    Sends,
    Failed,
    Away,
    Counts
};

}
