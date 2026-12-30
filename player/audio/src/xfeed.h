#pragma once

#include <cstdint>

namespace fa {

constexpr int kXfeedPresets = 3;
constexpr int kXfeedFrac = 30;
constexpr int32_t kXfeedUnity = 1 << kXfeedFrac;
constexpr int kXfeedRampMs = 50;

struct XfeedCoef {
    uint32_t rate;
    int32_t in_q31;
    int32_t back_q31;
    int32_t loop_q31;
    int32_t mid_q32;
    int32_t side_q32;
    int32_t low_q32;
};

struct XfeedState {
    int32_t band;
    int32_t low;
    uint32_t band_rem;
    uint32_t low_rem;
};

bool xfeed_design(int strength, uint32_t rate, XfeedCoef& out);
void xfeed_reset(XfeedState& st);
int32_t xfeed_step(uint32_t rate);
int32_t xfeed_run(const XfeedCoef& c, XfeedState& st, int32_t* buf, uint32_t frames, int32_t mix_q,
                  int32_t mix_step_q);

}
