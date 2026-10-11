#include "eq.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace fa {

const uint32_t kEqRateList[kEqRates] = {8000,  11025, 12000,  16000,  22050,  24000,  32000,  44100,  48000,
                                        64000, 88200, 96000,  176400, 192000, 352800, 384000, 705600, 768000};

static std::string lower(std::string s)
{
    for (char& c : s)
        c = char(tolower((unsigned char)c));
    return s;
}

static std::vector<std::string> tokens(const std::string& line)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c : line) {
        if (isspace((unsigned char)c) || c == ':') {
            if (!cur.empty())
                out.push_back(lower(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty())
        out.push_back(lower(cur));
    return out;
}

static bool number(const std::string& s, double& v)
{
    if (s.empty())
        return false;
    char* end = nullptr;
    v = strtod(s.c_str(), &end);
    return end && *end == 0 && std::isfinite(v);
}

static double clampv(double v, double lo, double hi, const char* what, bool& logged, std::vector<std::string>* log)
{
    double c = std::min(hi, std::max(lo, v));
    if (c != v && !logged) {
        logged = true;
        if (log) {
            char b[96];
            snprintf(b, sizeof b, "%s %g clamped to %g", what, v, c);
            log->push_back(b);
        }
    }
    return c;
}

static bool parse_filter(const std::vector<std::string>& t, EqBand& b)
{
    if (t.size() < 3 || t[0] != "filter")
        return false;
    double n;
    if (!number(t[1], n))
        return false;
    if (t[2] == "off") {
        b = EqBand{};
        return true;
    }
    if (t[2] != "on" || t.size() != 12)
        return false;
    const std::string& ty = t[3];
    if (ty == "pk")
        b.type = BandType::Peak;
    else if (ty == "lsc" || ty == "ls")
        b.type = BandType::LowShelf;
    else if (ty == "hsc" || ty == "hs")
        b.type = BandType::HighShelf;
    else
        return false;
    if (t[4] != "fc" || t[6] != "hz" || t[7] != "gain" || t[9] != "db" || t[10] != "q")
        return false;
    return number(t[5], b.freq) && number(t[8], b.gain) && number(t[11], b.q);
}

bool parse_autoeq(const std::string& text, EqProfile& out, std::vector<std::string>* log)
{
    out = EqProfile{};
    bool have_preamp = false;
    double preamp = 0;
    int nfilters = 0;
    int dropped = 0;
    bool lg_gain = false, lg_freq = false, lg_q = false, lg_pre = false;
    size_t pos = 0;
    int lineno = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos)
            nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        lineno++;
        std::vector<std::string> t = tokens(line);
        if (t.empty())
            continue;
        if (t[0] == "preamp") {
            double v;
            if (t.size() == 3 && number(t[1], v) && t[2] == "db") {
                preamp = v;
                have_preamp = true;
                continue;
            }
        } else if (t[0] == "filter") {
            EqBand b;
            if (parse_filter(t, b)) {
                if (nfilters >= kEqBands) {
                    dropped++;
                    continue;
                }
                if (b.type != BandType::Off) {
                    b.gain = clampv(b.gain, -24, 12, "gain", lg_gain, log);
                    b.freq = clampv(b.freq, 20, 20000, "freq", lg_freq, log);
                    b.q = clampv(b.q, 0.1, 10, "q", lg_q, log);
                }
                out.bands[nfilters++] = b;
                continue;
            }
        }
        if (log) {
            char b[64];
            snprintf(b, sizeof b, "line %d skipped", lineno);
            log->push_back(b);
        }
    }
    if (dropped && log) {
        char b[64];
        snprintf(b, sizeof b, "%d filters past %d dropped", dropped, kEqBands);
        log->push_back(b);
    }
    if (nfilters == 0) {
        if (log)
            log->push_back("no valid filters");
        return false;
    }
    if (have_preamp) {
        out.preamp = clampv(preamp, -24, 0, "preamp", lg_pre, log);
    } else {
        double sum = 0;
        for (const EqBand& b : out.bands)
            if (b.type != BandType::Off && b.gain > 0)
                sum += b.gain;
        out.preamp = sum > 0 ? std::max(-24.0, -sum) : 0;
    }
    return true;
}

bool load_autoeq(const char* path, EqProfile& out, std::vector<std::string>* log)
{
    FILE* f = fopen(path, "rb");
    if (!f) {
        if (log)
            log->push_back(std::string("cannot open ") + path);
        return false;
    }
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0 && text.size() < (1u << 20))
        text.append(buf, n);
    fclose(f);
    return parse_autoeq(text, out, log);
}

bool design_biquad(const EqBand& band, double rate, BiquadCoef& c)
{
    if (band.type == BandType::Off || band.gain == 0 || band.freq >= 0.49 * rate || band.q <= 0)
        return false;
    const double pi = 3.14159265358979323846;
    double A = pow(10.0, band.gain / 40.0);
    double w0 = 2 * pi * band.freq / rate;
    double cw = cos(w0), sw = sin(w0);
    double alpha = sw / (2 * band.q);
    double b0, b1, b2, a0, a1, a2;
    if (band.type == BandType::Peak) {
        b0 = 1 + alpha * A;
        b1 = -2 * cw;
        b2 = 1 - alpha * A;
        a0 = 1 + alpha / A;
        a1 = -2 * cw;
        a2 = 1 - alpha / A;
    } else {
        double sa = 2 * sqrt(A) * alpha;
        if (band.type == BandType::LowShelf) {
            b0 = A * ((A + 1) - (A - 1) * cw + sa);
            b1 = 2 * A * ((A - 1) - (A + 1) * cw);
            b2 = A * ((A + 1) - (A - 1) * cw - sa);
            a0 = (A + 1) + (A - 1) * cw + sa;
            a1 = -2 * ((A - 1) + (A + 1) * cw);
            a2 = (A + 1) + (A - 1) * cw - sa;
        } else {
            b0 = A * ((A + 1) + (A - 1) * cw + sa);
            b1 = -2 * A * ((A - 1) + (A + 1) * cw);
            b2 = A * ((A + 1) + (A - 1) * cw - sa);
            a0 = (A + 1) - (A - 1) * cw + sa;
            a1 = 2 * ((A - 1) - (A + 1) * cw);
            a2 = (A + 1) - (A - 1) * cw - sa;
        }
    }
    c.b0 = b0 / a0;
    c.b1 = b1 / a0;
    c.b2 = b2 / a0;
    c.a1 = a1 / a0;
    c.a2 = a2 / a0;
    return true;
}

static int32_t qv(double v, int frac)
{
    double r = std::nearbyint(ldexp(v, frac));
    if (r >= 2147483647.0)
        return INT32_MAX;
    if (r <= -2147483648.0)
        return INT32_MIN;
    return int32_t(r);
}

static const int kShifts[] = {16, 12, 8, 4, 0, -1, -2};

static double mag(const BiquadCoef& c, double w)
{
    double cr = cos(w), ci = -sin(w), c2r = cos(2 * w), c2i = -sin(2 * w);
    double nr = c.b0 + c.b1 * cr + c.b2 * c2r, ni = c.b1 * ci + c.b2 * c2i;
    double dr = 1 + c.a1 * cr + c.a2 * c2r, di = c.a1 * ci + c.a2 * c2i;
    return sqrt((nr * nr + ni * ni) / (dr * dr + di * di));
}

static bool direct_ok(const BiquadCoef& c, const BiquadCoef& d, double w0)
{
    const double ws[] = {w0, w0 / 2, w0 * 2, w0 / 8, 1e-3, 1.0, 2.0};
    for (double w : ws) {
        if (w <= 0 || w >= 3.1)
            continue;
        if (fabs(20 * log10(mag(d, w) / mag(c, w))) > 0.001)
            return false;
    }
    return true;
}

bool quantize_biquad(const BiquadCoef& c, BiquadQ& q, double w0)
{
    double md = std::max({fabs(c.b0), fabs(c.b1), fabs(c.b2), fabs(c.a1), fabs(c.a2)});
    for (int f = kCoefFrac; f >= kCoefFrac - 1; f--) {
        if (md >= ldexp(1.0, 31 - f) * (1 - 1e-9))
            continue;
        BiquadQ t{{qv(c.b0, f), qv(c.b1, f), qv(c.b2, f), qv(c.a1, f), qv(c.a2, f)}, 0, int16_t(f)};
        if (direct_ok(c, dequantize_biquad(t), w0)) {
            q = t;
            return true;
        }
        break;
    }
    double c1 = c.b1 + 2 * c.b0;
    double c0 = c.b0 + c.b1 + c.b2;
    double d1 = c.a1 + 2;
    double d0 = 1 + c.a1 + c.a2;
    double m = std::max({fabs(c1), fabs(c0), fabs(d1), fabs(d0)});
    if (fabs(c.b0) > 4)
        return false;
    for (int sh : kShifts) {
        if (m < ldexp(1.0, 2 - sh) * (1 - 1e-9)) {
            int fs = kCoefFrac + sh;
            q = BiquadQ{{qv(c.b0, kCoefFrac), qv(c1, fs), qv(c0, fs), qv(d1, fs), qv(d0, fs)}, 1, int16_t(sh)};
            return true;
        }
    }
    return false;
}

BiquadCoef dequantize_biquad(const BiquadQ& q)
{
    if (!q.delta) {
        int f = q.shift;
        return BiquadCoef{ldexp(q.k[0], -f), ldexp(q.k[1], -f), ldexp(q.k[2], -f), ldexp(q.k[3], -f),
                          ldexp(q.k[4], -f)};
    }
    int fs = kCoefFrac + q.shift;
    double b0 = ldexp(q.k[0], -kCoefFrac);
    double c1 = ldexp(q.k[1], -fs);
    double c0 = ldexp(q.k[2], -fs);
    double d1 = ldexp(q.k[3], -fs);
    double d0 = ldexp(q.k[4], -fs);
    double b1 = c1 - 2 * b0;
    double a1 = d1 - 2;
    return BiquadCoef{b0, b1, c0 - c1 + b0, a1, d0 - d1 + 1};
}

int32_t db_to_q(double db)
{
    double g = pow(10.0, db / 20.0) * double(1u << kCoefFrac);
    if (g >= 2147483647.0)
        return 2147483647;
    return int32_t(lrint(g));
}

EqSet* build_eq_set(const EqProfile* p)
{
    EqSet* s = new EqSet();
    s->active = false;
    s->preamp_q = 1 << kCoefFrac;
    for (int r = 0; r < kEqRates; r++) {
        EqRateRow& row = s->rows[r];
        row.rate = kEqRateList[r];
        row.count = 0;
        if (!p)
            continue;
        for (const EqBand& b : p->bands) {
            BiquadCoef c;
            BiquadQ q;
            if (design_biquad(b, row.rate, c) && quantize_biquad(c, q, 2 * 3.14159265358979323846 * b.freq / row.rate))
                row.bq[row.count++] = q;
        }
        if (row.count)
            s->active = true;
    }
    if (p && p->preamp != 0) {
        s->preamp_q = db_to_q(p->preamp);
        s->active = true;
    }
    return s;
}

const EqRateRow* eq_row(const EqSet* set, uint32_t rate)
{
    if (!set)
        return nullptr;
    for (const EqRateRow& r : set->rows)
        if (r.rate == rate)
            return &r;
    return nullptr;
}

void eq_reset(EqState& st)
{
    memset(&st, 0, sizeof st);
}

static inline int32_t sat32(int64_t v)
{
    if (v > INT32_MAX)
        return INT32_MAX;
    if (v < INT32_MIN)
        return INT32_MIN;
    return int32_t(v);
}

static inline int32_t clamp_sig(int64_t v)
{
    if (uint64_t(v + kSigMax) > uint64_t(2 * kSigMax))
        return v < 0 ? -kSigMax : kSigMax;
    return int32_t(v);
}

template <int F>
__attribute__((noinline)) static void direct_run(const BiquadQ& q, int32_t* st, int32_t* p, uint32_t frames, uint32_t stride)
{
    constexpr uint32_t mask = (uint32_t(1) << F) - 1;
    const int32_t b0 = q.k[0], b1 = q.k[1], b2 = q.k[2], a1 = q.k[3], a2 = q.k[4];
    int32_t x1 = st[0], x2 = st[1], y1 = st[2], y2 = st[3];
    uint32_t err = uint32_t(st[4]);
    for (uint32_t i = 0; i < frames; i++, p += stride) {
        int32_t x = *p;
        int64_t t = err;
        t += int64_t(b0) * x;
        t += int64_t(b1) * x1;
        t += int64_t(b2) * x2;
        t -= int64_t(a1) * y1;
        t -= int64_t(a2) * y2;
        err = uint32_t(t) & mask;
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = clamp_sig(t >> F);
        *p = y1;
    }
    st[0] = x1;
    st[1] = x2;
    st[2] = y1;
    st[3] = y2;
    st[4] = int32_t(err);
}

template <int S>
__attribute__((noinline)) static void delta_run(const BiquadQ& q, int32_t* st, int32_t* p, uint32_t frames, uint32_t stride)
{
    constexpr int F = S < 0 ? kCoefFrac + S : kCoefFrac;
    constexpr int R = S < 0 ? 0 : S;
    constexpr int L = S < 0 ? -S : 0;
    constexpr uint32_t mask = (uint32_t(1) << F) - 1;
    const int32_t b0 = q.k[0], c1 = q.k[1], c0 = q.k[2], d1 = q.k[3], d0 = q.k[4];
    int32_t x1 = st[0], x2 = st[1], y1 = st[2], y2 = st[3];
    uint32_t err = uint32_t(st[4]);
    for (uint32_t i = 0; i < frames; i++, p += stride) {
        int32_t x = *p;
        int64_t a = int64_t(c1) * (x1 - x2);
        a += int64_t(c0) * x2;
        a -= int64_t(d1) * (y1 - y2);
        a -= int64_t(d0) * y2;
        int64_t m = int64_t(b0) * (x - 2 * x1 + x2);
        int64_t t = (S < 0 ? (m >> L) + a : m + (a >> R)) + err;
        err = uint32_t(t) & mask;
        int32_t base = 2 * y1 - y2;
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = clamp_sig((t >> F) + base);
        *p = y1;
    }
    st[0] = x1;
    st[1] = x2;
    st[2] = y1;
    st[3] = y2;
    st[4] = int32_t(err);
}

void eq_run(const EqRateRow& row, EqState& st, int32_t* buf, uint32_t frames, uint32_t channels)
{
    for (uint32_t b = 0; b < row.count; b++) {
        const BiquadQ& q = row.bq[b];
        for (uint32_t ch = 0; ch < channels; ch++) {
            int32_t* s = st.s[b][ch];
            int32_t* p = buf + ch;
            if (!q.delta) {
                if (q.shift == kCoefFrac)
                    direct_run<kCoefFrac>(q, s, p, frames, channels);
                else
                    direct_run<kCoefFrac - 1>(q, s, p, frames, channels);
                continue;
            }
            switch (q.shift) {
            case 16:
                delta_run<16>(q, s, p, frames, channels);
                break;
            case 12:
                delta_run<12>(q, s, p, frames, channels);
                break;
            case 8:
                delta_run<8>(q, s, p, frames, channels);
                break;
            case 4:
                delta_run<4>(q, s, p, frames, channels);
                break;
            case 0:
                delta_run<0>(q, s, p, frames, channels);
                break;
            case -1:
                delta_run<-1>(q, s, p, frames, channels);
                break;
            default:
                delta_run<-2>(q, s, p, frames, channels);
                break;
            }
        }
    }
}

void gain_run(int32_t gain_q, int32_t* buf, uint32_t samples)
{
    for (uint32_t i = 0; i < samples; i++)
        buf[i] = sat32((int64_t(buf[i]) * gain_q) >> kCoefFrac);
}

}
