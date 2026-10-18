#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fa {

constexpr int kEqBands = 10;
constexpr int kEqMaxChannels = 2;
constexpr int kSigFrac = 27;
constexpr int kCoefFrac = 29;
constexpr int32_t kSigMax = (1 << 28) - 1;
constexpr int32_t kUnityGain = 1 << kCoefFrac;

enum class BandType : uint8_t { Off, Peak, LowShelf, HighShelf, MatchedPeak };

struct EqBand {
    BandType type = BandType::Off;
    double freq = 1000;
    double gain = 0;
    double q = 1.41;
};

struct EqProfile {
    double preamp = 0;
    EqBand bands[kEqBands];
    int count = kEqBands;
};

bool parse_autoeq(const std::string& text, EqProfile& out, std::vector<std::string>* log);
bool load_autoeq(const char* path, EqProfile& out, std::vector<std::string>* log);

struct BiquadCoef {
    double b0, b1, b2, a1, a2;
};

bool design_biquad(const EqBand& band, double rate, BiquadCoef& out);
double eq_boost_peak(const EqProfile& p);

struct BiquadQ {
    int32_t k[5];
    int16_t delta;
    int16_t shift;
};

bool quantize_biquad(const BiquadCoef& c, BiquadQ& out, double w0);
BiquadCoef dequantize_biquad(const BiquadQ& q);

struct EqRateRow {
    uint32_t rate;
    uint32_t count;
    BiquadQ bq[kEqBands];
};

constexpr int kEqRates = 18;
extern const uint32_t kEqRateList[kEqRates];

struct EqSet {
    bool active;
    int32_t preamp_q;
    EqRateRow rows[kEqRates];
};

EqSet* build_eq_set(const EqProfile* profile);
const EqRateRow* eq_row(const EqSet* set, uint32_t rate);
int32_t db_to_q(double db);

struct EqState {
    int32_t s[kEqBands][kEqMaxChannels][5];
};

inline int32_t clamp_sig(int64_t v)
{
    if (uint64_t(v + kSigMax) > uint64_t(2 * kSigMax))
        return v < 0 ? -kSigMax : kSigMax;
    return int32_t(v);
}

void eq_reset(EqState& st);
void eq_run(const EqRateRow& row, EqState& st, int32_t* buf, uint32_t frames, uint32_t channels);
void gain_run(int32_t gain_q, int32_t* buf, uint32_t samples);

}
