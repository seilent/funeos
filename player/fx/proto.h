#pragma once
#include <cstddef>
#include <cstdint>

namespace fd {

constexpr const char* kFxName = "funeos-fx";
constexpr uint32_t kFxMagic = 0x31786675;
constexpr uint32_t kFxBlock = 512;
constexpr uint32_t kFxBlocks = 32;
constexpr uint32_t kFxFrames = kFxBlock * kFxBlocks;
constexpr size_t kFxTable = 60000;
constexpr size_t kFxWords = 5;
constexpr size_t kFxVinylWords = 1042;
constexpr uint32_t kFxDcTypes = 6;
constexpr uint32_t kFxVinylTypes = 4;
constexpr int kFxCtlFd = 3, kFxLibFd = 4, kFxAreaFd = 5;

enum class FxOp : uint32_t { Ready = 1, Set = 2, Run = 3 };

struct FxAsk {
    uint32_t magic = kFxMagic;
    uint32_t seq = 0;
    FxOp op = FxOp::Set;
    uint32_t rate = 0;
    uint32_t frames = 0;
    int32_t codec = -1;
    int32_t kbps = -1;
    uint32_t dsee = 0;
    uint32_t dc = 0;
    uint32_t vinyl = 0;
};

struct FxReply {
    uint32_t magic = kFxMagic;
    uint32_t seq = 0;
    FxOp op = FxOp::Ready;
    int32_t status = 0;
    uint32_t frames = 0;
    uint32_t delay = 0;
};

struct FxArea {
    uint8_t table[kFxTable];
    uint32_t words[kFxWords];
    uint32_t vinyl[kFxVinylWords];
    uint32_t cut;
    alignas(64) float in[kFxFrames * 2];
    alignas(64) float out[kFxFrames * 2];
};

static_assert(sizeof(FxAsk) == 40 && sizeof(FxReply) == 24, "the two ends of the socket hold one form");
static_assert(offsetof(FxArea, cut) == 64188 && offsetof(FxArea, in) == 64192 &&
                  sizeof(FxArea) == 64192 + kFxFrames * 16,
              "the area holds one form");

}
