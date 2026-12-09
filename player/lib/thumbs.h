#pragma once

#include "../core/fx.h"

namespace fd {

constexpr fx kQpTile = landscape() ? tok::qpTileLand : tok::qpTile;
constexpr fx kNpArt = landscape() ? tok::npArtLand : tok::npArt;
constexpr fx kGridTile = landscape() ? tok::gridTileLand : tok::gridTile;
constexpr int kThumbSizes[] = {std_px(tok::tileL),    std_px(kQpTile),       std_px(kNpArt),
                               std_px(tok::saverArt), std_px(tok::rowThumb), std_px(kGridTile)};
constexpr int kThumbCount = (int)(sizeof kThumbSizes / sizeof kThumbSizes[0]);

}
