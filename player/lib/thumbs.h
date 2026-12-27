#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "../core/fx.h"

namespace fd {

constexpr fx kQpTile = landscape() ? tok::qpTileLand : tok::qpTile;
constexpr fx kNpArt = landscape() ? tok::npArtLand : tok::npArt;
constexpr fx kGridTile = landscape() ? tok::gridTileLand : tok::gridTile;
constexpr bool kNpForms = tok::npRingColumn != 0;
constexpr int kThumbBase = 6;
constexpr bool kNpThumbs = kNpForms && tok::npArtRow != tok::npArt;
constexpr int kThumbCount = kThumbBase + (kNpThumbs ? 1 : 0);
constexpr std::array<int, kThumbCount> thumb_sizes()
{
    std::array<int, kThumbCount> s{std_px(tok::tileL),    std_px(kQpTile),       std_px(kNpArt),
                                   std_px(tok::saverArt), std_px(tok::rowThumb), std_px(kGridTile)};
    if constexpr (kNpThumbs)
        s[kThumbBase] = std_px(tok::npArtRow);
    return s;
}
constexpr std::array<int, kThumbCount> kThumbSizes = thumb_sizes();

inline std::atomic<bool> g_np_bottom{kNpForms && !kNpThumbs};

inline bool np_bottom()
{
    if constexpr (kNpForms)
        return g_np_bottom.load(std::memory_order_relaxed);
    else
        return false;
}

inline int np_art_px() { return std_px(kNpThumbs && np_bottom() ? tok::npArtRow : kNpArt); }

inline uint32_t thumbs_unused()
{
    if constexpr (kNpThumbs)
        return 1u << (np_bottom() ? 2 : kThumbBase);
    else
        return 0;
}

}
