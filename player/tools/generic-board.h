#pragma once

#include "../board/kinds.h"

namespace fd::board {

constexpr int kScreenW = 1280;
constexpr int kScreenH = 720;
constexpr int kFbBpp = 32;
constexpr bool kFbRotated = false;
constexpr bool kMipPan = false;
constexpr bool kWarpPrefetch = false;
constexpr bool kWarpRowWalk = false;
constexpr bool kFlatRuns = false;
constexpr bool kMoveGroundCut = false;
constexpr bool kGroundInked = false;
constexpr bool kFuseRows = true;
constexpr int kFrameOps = 96;
constexpr bool kKeyPressWords = false;
constexpr bool kHomeWordsRest = false;
constexpr bool kMoveHeadRow = false;
constexpr int kNpStartMs = 120;
constexpr int kFlingTailPx = 0;
constexpr int kTouchReportMs = 0;
constexpr int kMvMixRows = 0;
constexpr int kMvGroundMax = kScreenH;
constexpr bool kGlyphsAhead = false;
constexpr bool kFontCopyLock = false;
constexpr bool kFontDataCopy = true;
constexpr size_t kRasterRange = 749568;
constexpr size_t kRasterTouch = 204800;
constexpr bool kHasWifi = false;
constexpr long kCmaKb = 0;
constexpr BackendKind kBackend = BackendKind::Cpu;
constexpr MemBudget kMem{GateMode::Total, 268288, 96256, true, 100663296, 9437184, 2359296, 32, 4194304, 1048576, 262144,
                         268435456, 3937428, 791700, 3979560};

}
