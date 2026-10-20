#pragma once
#include <cstdint>

namespace fa {

constexpr int kWidthFrac = 30;
constexpr int32_t kWidthUnity = 1 << kWidthFrac;
constexpr int kWidthRampMs = 50;
constexpr int kWidthOff = 100;
constexpr int kWidthMax = 200;

struct WidthCoef {
    int32_t a, b;
};

WidthCoef width_coef(int percent);
WidthCoef width_between(WidthCoef from, WidthCoef to, int32_t mix_q);
int32_t width_run(WidthCoef from, WidthCoef to, int32_t* buf, uint32_t frames, int32_t mix_q, int32_t mix_step_q);
int32_t width_step(uint32_t rate);

}
