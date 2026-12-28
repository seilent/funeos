#include "userarea.h"

#include <algorithm>
#include <sys/statvfs.h>

#include "../board/board.h"
#include "../lib/cards.h"
#include "../lib/lrcstore.h"
#include "a105upt.h"

namespace fd {

namespace {

constexpr uint64_t kAreaThumbRoom = 256u << 20, kAreaIndexRoom = 32u << 20;

constexpr uint64_t image_room()
{
    uint64_t n = 0;
    if constexpr (board::staged_image(board::kUpdateKind))
        for (size_t i = 0; i < kUptBoard.entries; i++)
            n += kUptBoard.caps[i];
    return std::max(std::min(n, kUptBoard.total), kUpdReserve);
}

}

uint64_t area_floor(const std::string& data_dir)
{
    struct statvfs v;
    uint32_t mib = statvfs(data_dir.c_str(), &v) == 0 ? (uint32_t)((uint64_t)v.f_blocks * v.f_frsize >> 20) : 0;
    return stage_reserve(data_dir, board::kPlayerPkg) + image_room() + cover_store_cap(mib) + lrc_store_cap(mib) +
           kAreaThumbRoom + kAreaIndexRoom;
}

}
