#pragma once
#include <cstdint>

namespace fd::board {

enum class GlKey { NotUp, Lost, Holds, Lead, Post, Cap, Part, Stale };
enum class GlRoute { CpuFrame, CpuRun, CpuSession, LastWhole, Held, End, Layer };
enum class GlLoss { Cpu, End };
enum class GlLoader { Bgal, Dl };
enum GlBoard : uint32_t {
    kGlBoardA105 = 1,
    kGlBoardA30 = 2,
    kGlBoardA50 = 3,
    kGlBoardDx160 = 4,
    kGlBoardM500 = 5,
};

}
