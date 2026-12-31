#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fa {

constexpr int kEqStageBands = 10;
constexpr int kEqSetBands = 2 * kEqStageBands;
constexpr int kBassModes = 2, kBassBands = 2, kBassStep = 10;
constexpr int kEqMaxChannels = 2;
constexpr int kSigFrac = 27;
constexpr int kCoefFrac = 29;
constexpr int32_t kSigMax = (1 << 28) - 1;
constexpr int32_t kUnityGain = 1 << kCoefFrac;

enum class BandType : uint8_t { Off, Peak, LowShelf, HighShelf, MatchedPeak };

enum class EqOut : uint8_t { Dac, Pipe };
constexpr int kEqOuts = 2;
enum class PipeCodec : uint8_t { Sbc, Aac, Aptx, AptxHd, Ldac };
constexpr int kPipeCodecs = 5;
static_assert(int(PipeCodec::Ldac) + 1 == kPipeCodecs);
enum class DecLoad : uint8_t { Light, Usual, Heavy };

struct EqBand {
    BandType type = BandType::Off;
    double freq = 1000;
    double gain = 0;
    double q = 1.41;
};

struct EqProfile {
    double preamp = 0;
    EqBand bands[kEqSetBands];
    int count = kEqStageBands;
    bool auto_preamp = false;
};

bool parse_autoeq(const std::string& text, EqProfile& out, std::vector<std::string>* log);
bool load_autoeq(const char* path, EqProfile& out, std::vector<std::string>* log);

struct BiquadCoef {
    double b0, b1, b2, a1, a2;
};

struct EqPeaks {
    EqBand bands[kEqSetBands];
    double tp = 0, pp = 0;
    bool has_tp = false, has_pp = false;
    bool fits(const EqProfile& set, bool two) const;
    bool operator==(const EqPeaks& o) const;
};

struct EqStages {
    const EqProfile* correction = nullptr;
    const EqProfile* user = nullptr;
    bool two() const { return correction && user; }
};

struct EqLevel {
    double preamp = 0, peak = 0;
    bool auto_preamp = false;
};

bool design_biquad(const EqBand& band, double rate, BiquadCoef& out);
double curve_mag2(const BiquadCoef* c, int n, double w);
double eq_boost_peak(const EqProfile& p);
double eq_true_peak(const EqProfile& p);
uint32_t eq_scans();
void eq_scan_peaks(const EqProfile& set, bool two, EqPeaks& out);
EqStages eq_merge(const EqProfile* correction, const EqProfile* user, EqProfile& out);
EqLevel eq_level(const EqStages& s, double tp, double pp);
EqStages combine_eq(const EqProfile* correction, const EqProfile* user, EqProfile& out, EqPeaks* cache = nullptr);
int eq_tenths_up(double db);
bool eq_louder(const EqProfile* a, const EqProfile* b, double margin_db);

constexpr int kGraphicPoints = 121;
constexpr size_t kGraphicMinPoints = 31;
constexpr size_t kGraphicMaxPoints = 1024;
extern const std::array<double, kGraphicPoints> kGraphicFreqs;

enum class EqFitEnd { Done, Cancelled, Boost };

struct EqFitStats {
    int iterations = 0, trials = 0, max_trials = 0, points = 0;
    long evals = 0;
    double rms = 0, boost = 0;
};

bool parse_graphiceq(const std::string& text, std::vector<double>& freqs, std::vector<double>& gains,
                     std::vector<std::string>* log);
void eq_response(const EqProfile& p, double rate, const double* freqs, int n, double* db);
struct EqFitOptions {
    const std::atomic<bool>* cancel = nullptr;
    int budget_ms = 2500;
    int max_iters = 200;
    std::function<void(int)> on_iteration;
};

EqFitEnd fit_graphiceq(const std::vector<double>& freqs, const std::vector<double>& gains, EqProfile& out,
                       const EqFitOptions& opt, EqFitStats* stats);

struct BiquadQ {
    int32_t k[5];
    int16_t delta;
    int16_t shift;
    uint8_t slot;
};

#if defined(__mips__)
constexpr double kEqDirectDb = 0.0025;
#else
constexpr double kEqDirectDb = 0.001;
#endif
constexpr double kLoudDirectDb = 0.001;

bool quantize_biquad(const BiquadCoef& c, BiquadQ& out, double w0, double direct_db = kEqDirectDb);
BiquadCoef dequantize_biquad(const BiquadQ& q);

struct EqSplit;
struct EqPipe;

struct EqRateRow {
    uint32_t rate;
    uint32_t count;
    int32_t preamp_q;
    BiquadQ bq[kEqSetBands];
    EqSplit* split = nullptr;
    EqPipe* pipe = nullptr;
};

struct EqPipe {
    EqRateRow pre, post;
};

constexpr int kSplitK = 7;
constexpr uint32_t kSplitHalf = 2 * kSplitK + 1;
constexpr uint32_t kSplitDelay = 2 * kSplitHalf;
constexpr uint32_t kSplitChunk = 1024;

struct EqSplit {
    EqRateRow low, high;
    int32_t preamp_q;
    int32_t h[kSplitK + 1];
};

double eq_loudness(const EqRateRow& row, double preamp_db);

constexpr int kEqRates = 18;
extern const uint32_t kEqRateList[kEqRates];

struct EqSet {
    bool active;
    bool has_correction;
    int16_t loud_n;
    int16_t correction_loud_n;
    int16_t correction_cut_n;
    EqRateRow rows[kEqRates];
    EqRateRow correction[kEqRates];
    EqRateRow flat{};
    uint32_t id;
    EqProfile profile, correction_profile;
    uint32_t splits;
    ~EqSet();
};

constexpr uint32_t kEqSplitAll = 3;

EqSet* build_eq_set(const EqProfile* profile, const EqProfile* correction = nullptr, uint32_t link = 0,
                    uint32_t splits = kEqSplitAll);
void eq_add_splits(EqSet& set, uint32_t splits);
EqSet* build_bass_set(int mode);
const EqRateRow* eq_row(const EqSet* set, uint32_t rate, bool correction = false);
bool eq_listed(uint32_t rate);
void eq_design(const EqSet& set, uint32_t rate, bool correction, EqRateRow& out);
double eq_fixed(bool pipe, PipeCodec codec, uint32_t rate, int dsd);
constexpr int kEqParts = 5;
static_assert((kEqSetBands + kBassBands) * kEqParts <= INT8_MAX);
int eq_budget(bool pipe, PipeCodec codec, uint32_t rate, int dsd, double load);
const EqPipe* eq_pipe(const EqRateRow& row, uint32_t link);
int eq_parts(const EqRateRow& row, uint32_t link);
int eq_need(bool pipe, PipeCodec codec, uint32_t rate, int dsd, bool eq, bool costly, int more = 0);
int32_t db_to_q(double db);

constexpr int kEqCapDsdShift = 28;
inline uint32_t eq_cap(int level, uint32_t rate, int dsd)
{
    return uint32_t(level) | rate << 2 | uint32_t(dsd) << kEqCapDsdShift;
}
inline uint32_t eq_cap_rate(uint32_t cap) { return (cap >> 2) & ((1u << (kEqCapDsdShift - 2)) - 1); }
inline int eq_cap_dsd(uint32_t cap) { return int(cap >> kEqCapDsdShift); }

struct EqState {
    int32_t s[kEqSetBands][kEqMaxChannels][6];
};

inline int32_t clamp_sig(int64_t v)
{
    if (uint64_t(v + kSigMax) > uint64_t(2 * kSigMax))
        return v < 0 ? -kSigMax : kSigMax;
    return int32_t(v);
}

struct EqSplitState {
    EqState low;
    int32_t line[2 * kSplitDelay];
    alignas(int32_t) uint8_t bytes[2 * kSplitDelay * sizeof(int32_t)];
    int32_t hd[4 * kSplitHalf], hu[2 * kSplitHalf], uc[2];
    uint32_t t, carry;
    int32_t din[4 * kSplitHalf + 2 * kSplitChunk], lv[kSplitChunk], e[kSplitChunk], uin[2 * kSplitHalf + kSplitChunk],
        uo[2 * kSplitChunk + 2], tmp[2 * (kSplitDelay + kSplitChunk)];
};

void eq_reset(EqState& st);
void eq_reset(EqSplitState& st);
void eq_split_start(EqSplitState& st);
bool eq_split_rate(uint32_t rate);
uint32_t eq_split_bit(uint32_t rate);
int eq_split_low(const EqSet* set, const EqProfile& profile, uint32_t rate);
const EqSplit* eq_split(const EqRateRow& row, uint32_t channels);
int32_t eq_preamp(const EqRateRow& row, uint32_t channels);
void eq_run(const EqRateRow& row, EqState& st, EqSplitState* ss, int32_t* buf, uint32_t frames, uint32_t channels,
            int32_t pre = kUnityGain);
void gain_run(int32_t gain_q, int32_t* buf, uint32_t samples);
void gain_ramp(int32_t from_q, int32_t to_q, int32_t* buf, uint32_t frames, uint32_t channels);
void gain_ramp(const int32_t (&from_q)[2], const int32_t (&to_q)[2], int32_t* buf, uint32_t frames);

}
