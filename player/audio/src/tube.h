#pragma once
#include <cstdint>

namespace fa {

constexpr int kTubeDrives = 3;
constexpr int kTubeLevels = 5;
constexpr int kTubeUntagged = -2;
constexpr int kTubeFrac = 30;
constexpr int32_t kTubeUnity = 1 << kTubeFrac;
constexpr int kTubeRampMs = 50;

enum class TubeKernel : uint8_t { TwoStages, OneStage };

struct TubeCoef {
    uint32_t rate;
    uint8_t kc, kd, shift;
    TubeKernel kernel;
};

TubeKernel tube_kernel(uint32_t rate);
int tube_rung(int drive, int k);
bool tube_coef(int level, uint32_t rate, TubeCoef& out);
bool tube_coef_as(int level, uint32_t rate, TubeKernel kernel, TubeCoef& out);

struct TubeChannel {
    int32_t vk1, x1, y1, vk2, x2, y2;
    int32_t ek1, ed1, ek2, ed2;
};

struct TubeState {
    TubeChannel ch[2];
};

void tube_reset(TubeState& st);
int32_t tube_run(const TubeCoef& c, TubeState& st, int32_t* buf, uint32_t frames, int32_t mix_q, int32_t mix_step_q);
int32_t tube_step(uint32_t rate);
uint64_t tube_table_hash();

}
