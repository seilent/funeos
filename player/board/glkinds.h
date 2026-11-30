#pragma once
#include <cstdint>

namespace fd::board {

enum class GlKey { NotUp, Lost, Holds, Lead, Post, Cap, Part, Stale };
enum class GlRoute { CpuFrame, CpuRun, CpuSession, LastWhole };
enum GlBoard : uint32_t { kGlBoardA105 = 1 };

}
