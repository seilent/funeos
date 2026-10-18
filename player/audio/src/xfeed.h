#pragma once
#include <cstdint>

namespace fa {

constexpr int kXfeedPresets = 3;
constexpr int kXfeedFrac = 30;
constexpr int32_t kXfeedUnity = 1 << kXfeedFrac;
constexpr int kXfeedRampMs = 50;

struct XfeedPreset {
    double fc;
    double level;
};

extern const XfeedPreset kXfeedPreset[kXfeedPresets];

struct XfeedParams {
    double g_lo, g_hi, fc_lo, fc_hi, gain;
};

XfeedParams xfeed_params(const XfeedPreset& p);

struct XfeedCoef {
    uint32_t rate;
    int32_t lo_a0, lo_b1, hi_a0, hi_a1, hi_b1;
};

bool xfeed_design(const XfeedPreset& p, uint32_t rate, XfeedCoef& out);

struct XfeedState {
    int32_t lo[2], hi[2], in[2];
    uint32_t lo_err[2], hi_err[2];
};

void xfeed_reset(XfeedState& st);
int32_t xfeed_run(const XfeedCoef& c, XfeedState& st, int32_t* buf, uint32_t frames, int32_t mix_q, int32_t mix_step_q);
int32_t xfeed_step(uint32_t rate);

}
