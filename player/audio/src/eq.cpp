#include "eq.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#include "../../board/board.h"
#include "dsdrate.h"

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
                if (nfilters >= kEqStageBands) {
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
        snprintf(b, sizeof b, "%d filters past %d dropped", dropped, kEqStageBands);
        log->push_back(b);
    }
    if (nfilters == 0) {
        if (log)
            log->push_back("no valid filters");
        return false;
    }
    out.count = nfilters;
    out.auto_preamp = !have_preamp;
    if (have_preamp) {
        out.preamp = clampv(preamp, -24, 0, "preamp", lg_pre, log);
    } else {
        double sum = 0;
        for (int i = 0; i < nfilters; i++)
            if (out.bands[i].type != BandType::Off && out.bands[i].gain > 0)
                sum += out.bands[i].gain;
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
    if (band.type == BandType::MatchedPeak) {
        double g = A * A, z = 1 / (2 * band.q * A);
        double r = z <= 1 ? cos(sqrt(1 - z * z) * w0) : cosh(sqrt(z * z - 1) * w0);
        a1 = -2 * exp(-z * w0) * r;
        a2 = exp(-2 * z * w0);
        double A0 = (1 + a1 + a2) * (1 + a1 + a2), A1 = (1 - a1 + a2) * (1 - a1 + a2), A2 = -4 * a2;
        double p1 = sin(w0 / 2) * sin(w0 / 2), p0 = 1 - p1, p2 = 4 * p0 * p1;
        double R1 = (A0 * p0 + A1 * p1 + A2 * p2) * g * g, R2 = (-A0 + A1 + 4 * (p0 - p1) * A2) * g * g;
        double B0 = A0, B2 = (R1 - R2 * p1 - B0) / (4 * p1 * p1), B1 = R2 + B0 + 4 * (p1 - p0) * B2;
        double W = (sqrt(B0) + sqrt(std::max(B1, 0.0))) / 2;
        if (B1 < 0 || W * W + B2 < 0)
            return false;
        b0 = (W + sqrt(W * W + B2)) / 2;
        b1 = (sqrt(B0) - sqrt(B1)) / 2;
        b2 = -B2 / (4 * b0);
        c = BiquadCoef{b0, b1, b2, a1, a2};
        return true;
    }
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

static double mag2(const BiquadCoef& c, double cr, double ci, double c2r, double c2i)
{
    double nr = c.b0 + c.b1 * cr + c.b2 * c2r, ni = c.b1 * ci + c.b2 * c2i;
    double dr = 1 + c.a1 * cr + c.a2 * c2r, di = c.a1 * ci + c.a2 * c2i;
    return (nr * nr + ni * ni) / (dr * dr + di * di);
}

double curve_mag2(const BiquadCoef* c, int n, double w)
{
    double cr = cos(w), sn = sin(w), m = 1;
    for (int k = 0; k < n; k++)
        m *= mag2(c[k], cr, -sn, 2 * cr * cr - 1, -2 * sn * cr);
    return m;
}

struct PowerCoef {
    double n0, n1, n2, d0, d1, d2;
};

static PowerCoef power_coef(const BiquadCoef& c)
{
    double n = c.b0 + c.b1 + c.b2, nd = c.b0 - c.b2, d = 1 + c.a1 + c.a2, dd = 1 - c.a2;
    return {n * n, 4 * (nd * nd - n * (c.b0 + c.b2)), 16 * c.b0 * c.b2,
            d * d, 4 * (dd * dd - d * (1 + c.a2)),    16 * c.a2};
}

static double power_at(double w)
{
    double s = sin(w / 2);
    return s * s;
}

static double power(const PowerCoef* c, int n, double x)
{
    double m = 1;
    for (int k = 0; k < n;) {
        double num = 1, den = 1;
        for (int e = std::min(n, k + 4); k < e; k++) {
            num *= c[k].n0 + x * (c[k].n1 + x * c[k].n2);
            den *= c[k].d0 + x * (c[k].d1 + x * c[k].d2);
        }
        m *= num / den;
    }
    return m;
}

constexpr int kLoudPoints = 240;
constexpr uint32_t kLoudRate = 352800;

struct LoudTable {
    double w[kLoudPoints], x[kLoudPoints];
    double sum = 0;
};

static LoudTable make_loud_table()
{
    const double pi = 3.14159265358979323846;
    const BiquadCoef k[2] = {
        {1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, 0.73248077421585},
        {1, -2, 1, -1.99004745483398, 0.99007225036621}};
    LoudTable t;
    for (int i = 0; i < kLoudPoints; i++) {
        double f = 20 * pow(1000.0, (i + 0.5) / kLoudPoints), w = 2 * pi * f / kLoudRate;
        t.w[i] = curve_mag2(k, 2, 2 * pi * f / 48000);
        t.x[i] = power_at(w);
        t.sum += t.w[i];
    }
    return t;
}

static std::atomic<uint32_t> g_scans{0};

struct PeakScan {
    const PowerCoef* c;
    int n;
    double best, at = 0;

    void grid(double m, double w)
    {
        if (m > best) {
            best = m;
            at = w;
        }
    }
    double refine(const double* centre, double ratio) const
    {
        const double pi = 3.14159265358979323846, cut = 0.61803398874989485;
        double top = best;
        for (int k = 0; k < n; k++)
            top = std::max(top, power(c, n, power_at(centre[k])));
        if (at <= 0)
            return top;
        double a = at / ratio, b = std::min(at * ratio, pi);
        double w1 = b - (b - a) * cut, w2 = a + (b - a) * cut;
        double m1 = power(c, n, power_at(w1)), m2 = power(c, n, power_at(w2));
        for (int i = 0; i < 22; i++) {
            top = std::max({top, m1, m2});
            if (m1 < m2) {
                a = w1;
                w1 = w2;
                m1 = m2;
                w2 = a + (b - a) * cut;
                m2 = power(c, n, power_at(w2));
            } else {
                b = w2;
                w2 = w1;
                m2 = m1;
                w1 = b - (b - a) * cut;
                m1 = power(c, n, power_at(w1));
            }
        }
        return std::max({top, m1, m2});
    }
};

static void peaks_db(const EqProfile& p, double* tp, double* pp)
{
    const double pi = 3.14159265358979323846;
    g_scans++;
    double all_top = 0, up_top = 1;
    for (uint32_t rate : kEqRateList) {
        PowerCoef c[kEqSetBands];
        double centre[kEqSetBands];
        int n = 0, up = 0;
        for (bool boost : {true, false}) {
            for (const EqBand& b : p.bands) {
                BiquadCoef q;
                if ((boost ? b.gain > 0 : tp && b.gain < 0) && design_biquad(b, rate, q)) {
                    c[n] = power_coef(q);
                    centre[n++] = 2 * pi * b.freq / rate;
                }
            }
            if (boost)
                up = n;
        }
        if (!n)
            continue;
        double lo = 2 * pi * 10 / rate;
        int steps = int(ceil(24 * log2(pi / lo)));
        double ratio = pow(pi / lo, 1.0 / steps), w = lo;
        PeakScan all{c, n, 0}, ups{c, up, 1};
        for (int i = 0; i <= steps; i++, w *= ratio) {
            double x = power_at(std::min(w, pi)), m = power(c, up, x);
            ups.grid(m, w);
            if (tp)
                all.grid(m * power(c + up, n - up, x), w);
        }
        if (tp)
            all_top = std::max(all_top, all.refine(centre, ratio));
        if (pp && up)
            up_top = std::max(up_top, ups.refine(centre, ratio));
    }
    if (tp)
        *tp = all_top > 0 ? 10 * log10(all_top) : 0;
    if (pp)
        *pp = 10 * log10(up_top);
}

double eq_boost_peak(const EqProfile& p)
{
    double pp = 0;
    peaks_db(p, nullptr, &pp);
    return pp;
}

double eq_true_peak(const EqProfile& p)
{
    double tp = 0;
    peaks_db(p, &tp, nullptr);
    return tp;
}

uint32_t eq_scans() { return g_scans.load(); }

static bool same_band(const EqBand& a, const EqBand& b)
{
    return a.type == b.type && (a.type == BandType::Off || (a.freq == b.freq && a.gain == b.gain && a.q == b.q));
}

bool EqPeaks::fits(const EqProfile& set, bool two) const
{
    if (!has_tp || (two && !has_pp))
        return false;
    for (int i = 0; i < kEqSetBands; i++)
        if (!same_band(bands[i], set.bands[i]))
            return false;
    return true;
}

bool EqPeaks::operator==(const EqPeaks& o) const
{
    if (has_tp != o.has_tp || has_pp != o.has_pp || tp != o.tp || pp != o.pp)
        return false;
    for (int i = 0; i < kEqSetBands; i++)
        if (!same_band(bands[i], o.bands[i]))
            return false;
    return true;
}

void eq_scan_peaks(const EqProfile& set, bool two, EqPeaks& out)
{
    std::copy(set.bands, set.bands + kEqSetBands, out.bands);
    out.pp = 0;
    peaks_db(set, &out.tp, two ? &out.pp : nullptr);
    out.has_tp = true;
    out.has_pp = two;
}

static double cut_tenth(double db) { return -ceil(std::max(0.0, db) * 10 - 1e-6) / 10; }

static bool eq_idle(const EqProfile* p)
{
    if (!p || (!p->auto_preamp && p->preamp != 0))
        return false;
    for (int i = 0; i < p->count && i < kEqStageBands; i++)
        if (p->bands[i].type != BandType::Off && p->bands[i].gain != 0 && p->bands[i].q > 0)
            return false;
    return true;
}

EqStages eq_merge(const EqProfile* correction, const EqProfile* user, EqProfile& out)
{
    EqStages s{eq_idle(correction) ? nullptr : correction, eq_idle(user) ? nullptr : user};
    out = EqProfile();
    out.count = kEqSetBands;
    for (int i = 0; s.correction && i < s.correction->count && i < kEqStageBands; i++)
        out.bands[i] = s.correction->bands[i];
    for (int i = 0; s.user && i < s.user->count && i < kEqStageBands; i++)
        out.bands[kEqStageBands + i] = s.user->bands[i];
    return s;
}

EqLevel eq_level(const EqStages& s, double tp, double pp)
{
    EqLevel v;
    if (!s.two()) {
        const EqProfile* one = s.correction ? s.correction : s.user;
        v.preamp = one ? one->preamp : 0;
        v.auto_preamp = one && one->auto_preamp;
    } else if (s.correction->auto_preamp && s.user->auto_preamp) {
        v.preamp = pp > 0 ? cut_tenth(std::max(tp, pp - 6.02) + 0.1) : 0;
        v.auto_preamp = true;
    } else {
        double pre = s.correction->preamp + s.user->preamp;
        v.preamp = pre + cut_tenth(std::max({0.0, tp + pre, pp + pre - 6.02}));
    }
    v.peak = v.preamp + tp;
    return v;
}

EqStages combine_eq(const EqProfile* correction, const EqProfile* user, EqProfile& out, EqPeaks* cache)
{
    EqStages s = eq_merge(correction, user, out);
    EqPeaks scan;
    EqPeaks& pk = cache ? *cache : scan;
    if (s.two() && !pk.fits(out, true))
        eq_scan_peaks(out, true, pk);
    EqLevel v = eq_level(s, s.two() ? pk.tp : 0, s.two() ? pk.pp : 0);
    out.preamp = v.preamp;
    out.auto_preamp = v.auto_preamp;
    return s;
}

int eq_tenths_up(double db) { return int(ceil(db * 10 - 1e-6)); }

static double response_db(const EqProfile* p, uint32_t rate, double w)
{
    if (!p)
        return 0;
    BiquadCoef c[kEqSetBands];
    int n = 0;
    for (int i = 0; i < p->count && i < kEqSetBands; i++)
        if (p->bands[i].type != BandType::Off && design_biquad(p->bands[i], rate, c[n]))
            n++;
    return p->preamp + 10 * log10(curve_mag2(c, n, w));
}

bool eq_louder(const EqProfile* a, const EqProfile* b, double margin_db)
{
    const double pi = 3.14159265358979323846;
    for (uint32_t rate : kEqRateList) {
        std::vector<double> ws;
        double lo = 2 * pi * 10 / rate;
        int steps = int(ceil(24 * log2(pi / lo)));
        double ratio = pow(pi / lo, 1.0 / steps), w = lo;
        for (int i = 0; i <= steps; i++, w *= ratio)
            ws.push_back(std::min(w, pi));
        for (const EqProfile* p : {a, b})
            for (int i = 0; p && i < p->count && i < kEqSetBands; i++)
                if (p->bands[i].type != BandType::Off && p->bands[i].freq < rate / 2.0)
                    ws.push_back(2 * pi * p->bands[i].freq / rate);
        for (double x : ws)
            if (response_db(a, rate, x) > response_db(b, rate, x) + margin_db)
                return true;
    }
    return false;
}

static bool direct_ok(const BiquadCoef& c, const BiquadCoef& d, double w0, double near_db)
{
    const double ws[] = {w0, w0 / 2, w0 * 2, w0 / 8, 1e-3, 1.0, 2.0};
    const double tight = 1.0002302850208247, lim = 1 - pow(10.0, -near_db / 20);
    bool same = true, near = true;
    for (double w : ws) {
        if (w <= 0 || w >= 3.1)
            continue;
        double cr = cos(w), ci = -sin(w), c2r = 2 * cr * cr - 1, c2i = 2 * cr * ci;
        double cnr = c.b0 + c.b1 * cr + c.b2 * c2r, cni = c.b1 * ci + c.b2 * c2i;
        double cdr = 1 + c.a1 * cr + c.a2 * c2r, cdi = c.a1 * ci + c.a2 * c2i;
        double dnr = d.b0 + d.b1 * cr + d.b2 * c2r, dni = d.b1 * ci + d.b2 * c2i;
        double ddr = 1 + d.a1 * cr + d.a2 * c2r, ddi = d.a1 * ci + d.a2 * c2i;
        double nr = dnr * cdr - dni * cdi, ni = dnr * cdi + dni * cdr;
        double mr = cnr * ddr - cni * ddi, mi = cnr * ddi + cni * ddr;
        double n2 = nr * nr + ni * ni, m2 = mr * mr + mi * mi, er = nr - mr, ei = ni - mi;
        same = same && n2 <= tight * m2 && n2 * tight >= m2;
        near = near && er * er + ei * ei <= lim * lim * m2;
    }
    return same || near;
}

bool quantize_biquad(const BiquadCoef& c, BiquadQ& q, double w0, double direct_db)
{
    double md = std::max({fabs(c.b0), fabs(c.b1), fabs(c.b2), fabs(c.a1), fabs(c.a2)});
    for (int f = kCoefFrac; f >= kCoefFrac - 1; f--) {
        if (md >= ldexp(1.0, 31 - f) * (1 - 1e-9))
            continue;
        BiquadQ t{{qv(c.b0, f), qv(c.b1, f), qv(c.b2, f), qv(c.a1, f), qv(c.a2, f)}, 0, int16_t(f), 0};
        BiquadCoef d = dequantize_biquad(t);
        if (direct_ok(c, d, w0, direct_db)) {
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
            q = BiquadQ{{qv(c.b0, kCoefFrac), qv(c1, fs), qv(c0, fs), qv(d1, fs), qv(d0, fs)}, 1, int16_t(sh), 0};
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

double eq_loudness(const EqRateRow& row, double preamp_db)
{
    if (row.rate != kLoudRate)
        return preamp_db;
    static const LoudTable kLoud = make_loud_table();
    PowerCoef c[kEqSetBands];
    for (uint32_t i = 0; i < row.count; i++)
        c[i] = power_coef(dequantize_biquad(row.bq[i]));
    double s = 0;
    for (int k = 0; k < kLoudPoints; k++)
        s += kLoud.w[k] * power(c, int(row.count), kLoud.x[k]);
    double l = preamp_db + 10 * log10(s / kLoud.sum);
    return std::isfinite(l) ? l : preamp_db;
}

static bool cancels(const EqBand& a, const EqBand& b)
{
    bool rbj = a.type == BandType::Peak || a.type == BandType::LowShelf || a.type == BandType::HighShelf;
    return rbj && a.type == b.type && a.gain != 0 && a.gain == -b.gain && a.freq == b.freq && a.q == b.q && a.q > 0;
}

static uint32_t identity_pairs(const EqProfile& p, uint32_t ok)
{
    uint32_t drop = 0;
    for (int i = 0; i < kEqSetBands; i++)
        for (int j = i + 1; (ok >> i & 1) && !(drop >> i & 1) && j < kEqSetBands; j++)
            if ((ok >> j & 1) && !(drop >> j & 1) && cancels(p.bands[i], p.bands[j]))
                drop |= 1u << i | 1u << j;
    return drop;
}

static void build_row(const EqProfile* p, uint32_t rate, EqRateRow& row, EqRateRow* loud)
{
    row.rate = rate;
    row.count = 0;
    row.preamp_q = p && p->preamp != 0 ? db_to_q(p->preamp) : 1 << kCoefFrac;
    if (loud)
        *loud = row;
    if (!p)
        return;
    BiquadQ qs[kEqSetBands], ls[kEqSetBands];
    uint32_t ok = 0, lok = 0;
    for (int i = 0; i < kEqSetBands; i++) {
        const EqBand& b = p->bands[i];
        BiquadCoef c;
        double w0 = 2 * 3.14159265358979323846 * b.freq / rate;
        if (design_biquad(b, rate, c) && quantize_biquad(c, qs[i], w0)) {
            qs[i].slot = uint8_t(i);
            ok |= 1u << i;
            if (loud && quantize_biquad(c, ls[i], w0, kLoudDirectDb)) {
                ls[i].slot = uint8_t(i);
                lok |= 1u << i;
            }
        }
    }
    uint32_t keep = ok & ~identity_pairs(*p, ok);
    for (int i = 0; i < kEqSetBands; i++) {
        if (loud && (lok >> i & 1))
            loud->bq[loud->count++] = ls[i];
        if (keep >> i & 1)
            row.bq[row.count++] = qs[i];
    }
}

static bool build_rows(const EqProfile* p, EqRateRow* rows, int16_t& loud_n)
{
    bool active = false;
    int32_t pre = p && p->preamp != 0 ? db_to_q(p->preamp) : 1 << kCoefFrac;
    EqRateRow loud{};
    for (int r = 0; r < kEqRates; r++) {
        build_row(p, kEqRateList[r], rows[r], kEqRateList[r] == kLoudRate ? &loud : nullptr);
        active = active || rows[r].count;
    }
    loud_n = p ? int16_t(lround(std::clamp(-2 * eq_loudness(loud, p->preamp), -510.0, 510.0))) : 0;
    return active || pre != (1 << kCoefFrac);
}

constexpr uint32_t kSplitMinLow = 5;
constexpr double kSplitEdge = 40000;
constexpr double kSplitTol = 0.003;
constexpr int kSplitGrid = 512;

static void split_design(int32_t* h)
{
    const int c = int(kSplitHalf);
    auto i0 = [](double x) {
        double s = 1, v = 1;
        for (int j = 1; j < 60; j++) {
            v *= x / (2 * j);
            s += v * v;
        }
        return s;
    };
    double beta = 0.1102 * (130 - 8.7), sum = 0, w[kSplitK + 1];
    for (int j = 0; j <= kSplitK; j++) {
        int d = 2 * j + 1;
        double r = double(d) / c;
        w[j] = (d % 4 == 1 ? 1 : -1) / (3.14159265358979323846 * d) * i0(beta * sqrt(1 - r * r)) / i0(beta);
        sum += w[j];
    }
    for (int j = 0; j <= kSplitK; j++)
        h[j] = int32_t(std::nearbyint(w[j] * 0.25 / sum * 2147483648.0));
}

using Cplx = std::complex<double>;

struct SplitGrid {
    std::vector<Cplx> z[4];
    SplitGrid(double rate, double lrate, double edge)
    {
        const double pi = 3.14159265358979323846;
        for (std::vector<Cplx>& v : z)
            v.reserve(kSplitGrid);
        for (int j = 0; j < kSplitGrid; j++) {
            double fa = 10 * pow(edge / 10, double(j) / (kSplitGrid - 1));
            double fh = edge + (0.49 * rate - edge) * j / (kSplitGrid - 1);
            double fl = edge + (0.49 * lrate - edge) * j / (kSplitGrid - 1);
            z[0].push_back(std::polar(1.0, -2 * pi * fa / lrate));
            z[1].push_back(std::polar(1.0, -2 * pi * fa / rate));
            z[2].push_back(std::polar(1.0, -2 * pi * fh / rate));
            z[3].push_back(std::polar(1.0, -2 * pi * fl / lrate));
        }
    }
};

struct SplitBand {
    double score;
    uint32_t s;
    double g;
    std::vector<Cplx> r[3];
};

static Cplx times(Cplx a, Cplx b)
{
    return {a.real() * b.real() - a.imag() * b.imag(), a.real() * b.imag() + a.imag() * b.real()};
}

static Cplx over(Cplx a, Cplx b)
{
    double m = 1 / (b.real() * b.real() + b.imag() * b.imag());
    return {(a.real() * b.real() + a.imag() * b.imag()) * m, (a.imag() * b.real() - a.real() * b.imag()) * m};
}

static void split_h(const BiquadCoef& k, Cplx z, Cplx& n, Cplx& d)
{
    double zr = z.real(), zi = z.imag(), z2r = zr * zr - zi * zi, z2i = 2 * zr * zi;
    n = {k.b0 + k.b1 * zr + k.b2 * z2r, k.b1 * zi + k.b2 * z2i};
    d = {1 + k.a1 * zr + k.a2 * z2r, k.a1 * zi + k.a2 * z2i};
}

static double off_one(Cplx z)
{
    double r = z.real() - 1, i = z.imag();
    return r * r + i * i;
}

static bool split_band(const EqBand& b, double rate, double lrate, const SplitGrid& grid, SplitBand& out)
{
    BiquadCoef f, l;
    if (!design_biquad(b, rate, f) || !design_biquad(b, lrate, l))
        return false;
    constexpr double kFar = 2.05 * kSplitTol;
    Cplx n, d, ln, ld, pi = std::polar(1.0, -3.14159265358979323846);
    out.g = std::abs((f.b0 + f.b1 * pi + f.b2 * pi * pi) / (1.0 + f.a1 * pi + f.a2 * pi * pi));
    double most = 0;
    for (std::vector<Cplx>& r : out.r)
        r.resize(kSplitGrid);
    for (size_t j = kSplitGrid; j-- > 0;) {
        split_h(l, grid.z[0][j], ln, ld);
        split_h(f, grid.z[1][j], n, d);
        out.r[0][j] = over(times(ln, d), times(ld, n));
        split_h(f, grid.z[2][j], n, d);
        out.r[1][j] = over(n, d * out.g);
        split_h(l, grid.z[3][j], n, d);
        out.r[2][j] = over(n, d * out.g);
        for (const std::vector<Cplx>& r : out.r) {
            double e = off_one(r[j]);
            if (!(e <= kFar * kFar))
                return false;
            most = std::max(most, e);
        }
    }
    most *= (1 - 2 * kFar) * (1 - 2 * kFar);
    double top = 0;
    for (const std::vector<Cplx>& r : out.r)
        for (Cplx z : r)
            if (off_one(z) >= most)
                top = std::max(top, std::abs(std::log(z)));
    out.score = top;
    return true;
}

static bool split_fits(const std::vector<Cplx>& acc, const std::vector<Cplx>& add)
{
    constexpr double near = kSplitTol * kSplitTol * 0.98, far = kSplitTol * kSplitTol * 1.02;
    for (size_t j = 0; j < acc.size(); j++) {
        Cplx z = times(acc[j], add[j]);
        double e = off_one(z);
        if (!(e <= near) && (!(e <= far) || std::abs(std::log(z)) > kSplitTol))
            return false;
    }
    return true;
}

static uint32_t split_choose(const EqProfile& p, const EqRateRow& row, const EqRateRow& low, BiquadQ* use, bool* in,
                             double& gain)
{
    const SplitGrid grid(row.rate, low.rate, row.rate * kSplitEdge / 384000);
    std::vector<SplitBand> cand;
    for (uint32_t s = 0; s < row.count; s++) {
        SplitBand sb;
        sb.s = s;
        if (split_band(p.bands[row.bq[s].slot], row.rate, low.rate, grid, sb))
            cand.push_back(std::move(sb));
    }
    std::sort(cand.begin(), cand.end(), [](const SplitBand& a, const SplitBand& b) { return a.score < b.score; });
    std::vector<Cplx> acc[3];
    for (std::vector<Cplx>& a : acc)
        a.assign(kSplitGrid, 1);
    uint32_t n = 0;
    gain = 1;
    for (const SplitBand& sb : cand) {
        const BiquadQ& fq = row.bq[sb.s];
        const BiquadQ* lq = nullptr;
        for (uint32_t t = 0; t < low.count; t++)
            if (low.bq[t].slot == fq.slot)
                lq = &low.bq[t];
        BiquadQ q;
        bool ok = lq && split_fits(acc[0], sb.r[0]) && split_fits(acc[1], sb.r[1]) && split_fits(acc[2], sb.r[2]);
        if (ok && fabs(log(sb.g)) < 1e-9) {
            q = *lq;
        } else if (ok) {
            BiquadCoef c;
            design_biquad(p.bands[fq.slot], low.rate, c);
            c.b0 /= sb.g;
            c.b1 /= sb.g;
            c.b2 /= sb.g;
            ok = quantize_biquad(c, q, 2 * 3.14159265358979323846 * p.bands[fq.slot].freq / low.rate);
            q.slot = fq.slot;
        }
        if (!ok)
            continue;
        for (int i = 0; i < 3; i++)
            for (size_t j = 0; j < kSplitGrid; j++)
                acc[i][j] = times(acc[i][j], sb.r[i][j]);
        gain *= sb.g;
        use[sb.s] = q;
        in[sb.s] = true;
        n++;
    }
    return n;
}

static EqSplit* split_row(const EqProfile& p, const EqRateRow& row, const EqRateRow& low)
{
    BiquadQ use[kEqSetBands];
    bool in[kEqSetBands] = {};
    double gain = 1;
    if (split_choose(p, row, low, use, in, gain) < kSplitMinLow)
        return nullptr;
    EqSplit* sp = new EqSplit();
    sp->low.rate = low.rate;
    sp->low.preamp_q = kUnityGain;
    sp->high.rate = row.rate;
    sp->high.preamp_q = kUnityGain;
    for (uint32_t s = 0; s < row.count; s++) {
        if (in[s])
            sp->low.bq[sp->low.count++] = use[s];
        else
            sp->high.bq[sp->high.count++] = row.bq[s];
    }
    sp->preamp_q = int32_t(std::min(2147483647.0, std::nearbyint(double(row.preamp_q) * gain)));
    split_design(sp->h);
    return sp;
}

int eq_split_low(const EqSet* set, const EqProfile& p, uint32_t rate)
{
    const EqRateRow* row = eq_split_rate(rate) ? eq_row(set, rate) : nullptr;
    const EqRateRow* low = row && row->count ? eq_row(set, rate / 2) : nullptr;
    if (!low || low->count != row->count)
        return 0;
    BiquadQ use[kEqSetBands];
    bool in[kEqSetBands] = {};
    double gain = 1;
    return int(split_choose(p, *row, *low, use, in, gain));
}

constexpr double kPipeTolDb = 0.035, kPipeGainMax = 3.9, kPipeRoom = 1.02;
constexpr int kPipeGrid = 160, kPipePeakGrid = 1200;

static EqPipe* pipe_row(const EqProfile& p, const EqRateRow& row, const EqRateRow& far)
{
    const double pi = 3.14159265358979323846, hi = pow(10.0, kPipeTolDb / 10), lo = 1 / hi;
    const double top = std::min(20000.0, 0.45 * far.rate);
    struct Band {
        double off = 0;
        BiquadCoef near;
        const BiquadQ* q = nullptr;
        std::vector<double> r;
    };
    std::vector<double> at, acc;
    for (int j = 0; j < kPipeGrid; j++)
        at.push_back(10 * pow(top / 10, double(j) / (kPipeGrid - 1)));
    for (uint32_t s = 0; s < row.count; s++)
        at.push_back(std::min(top, p.bands[row.bq[s].slot].freq));
    acc.assign(at.size(), 1);
    std::vector<Band> band(row.count);
    std::vector<uint32_t> order;
    for (uint32_t s = 0; s < row.count; s++) {
        Band& b = band[s];
        b.near = dequantize_biquad(row.bq[s]);
        for (uint32_t t = 0; t < far.count; t++)
            if (far.bq[t].slot == row.bq[s].slot)
                b.q = &far.bq[t];
        if (!b.q)
            continue;
        BiquadCoef f = dequantize_biquad(*b.q);
        for (double x : at) {
            b.r.push_back(curve_mag2(&f, 1, 2 * pi * x / far.rate) / curve_mag2(&b.near, 1, 2 * pi * x / row.rate));
            b.off = std::max(b.off, fabs(b.r.back() - 1));
        }
        order.push_back(s);
    }
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return band[a].off < band[b].off; });
    uint32_t moved = 0;
    for (uint32_t s : order) {
        bool ok = true;
        for (size_t j = 0; ok && j < at.size(); j++)
            ok = acc[j] * band[s].r[j] > lo && acc[j] * band[s].r[j] < hi;
        for (size_t j = 0; ok && j < at.size(); j++)
            acc[j] *= band[s].r[j];
        moved |= uint32_t(ok) << s;
    }
    if (!moved)
        return nullptr;
    EqPipe e{};
    e.pre.rate = row.rate;
    e.post.rate = far.rate;
    BiquadCoef stay[kEqSetBands];
    for (uint32_t s = 0; s < row.count; s++) {
        if (moved >> s & 1) {
            e.post.bq[e.post.count++] = *band[s].q;
        } else {
            stay[e.pre.count] = band[s].near;
            e.pre.bq[e.pre.count++] = row.bq[s];
        }
    }
    for (int j = 0; j < kPipePeakGrid; j++)
        at.push_back(10 * pow(row.rate / 20.0, double(j) / (kPipePeakGrid - 1)));
    double first = 1, gain = double(row.preamp_q) / kUnityGain;
    for (double x : at)
        first = std::max(first, sqrt(curve_mag2(stay, int(e.pre.count), 2 * pi * x / row.rate)));
    double pre = first > 1 ? 1 / (first * kPipeRoom) : 1;
    if (gain / pre > kPipeGainMax)
        return nullptr;
    e.pre.preamp_q = db_to_q(20 * log10(pre));
    e.post.preamp_q = db_to_q(20 * log10(gain / pre));
    return new EqPipe(e);
}

void eq_add_splits(EqSet& s, uint32_t splits)
{
    for (EqRateRow& r : s.rows) {
        if (!r.count || !(eq_split_bit(r.rate) & splits & ~s.splits))
            continue;
        const EqRateRow* low = eq_row(&s, r.rate / 2);
        if (low && low->count == r.count)
            r.split = split_row(s.profile, r, *low);
    }
    s.splits |= splits;
}

EqSet::~EqSet()
{
    for (EqRateRow& r : rows) {
        delete r.split;
        delete r.pipe;
    }
    for (EqRateRow& r : correction)
        delete r.pipe;
}

EqSet* build_eq_set(const EqProfile* p, const EqProfile* correction, uint32_t link, uint32_t splits)
{
    static std::atomic<uint32_t> made{0};
    EqSet* s = new EqSet();
    do
        s->id = made.fetch_add(1, std::memory_order_relaxed) + 1;
    while (!s->id);
    if (p)
        s->profile = *p;
    if (correction)
        s->correction_profile = *correction;
    s->active = build_rows(p, s->rows, s->loud_n);
    s->has_correction = correction != nullptr;
    build_rows(correction, s->correction, s->correction_loud_n);
    eq_add_splits(*s, splits);
    for (const EqProfile* c : {p, correction}) {
        if (!link || !c)
            continue;
        EqProfile matched = *c;
        for (EqBand& b : matched.bands)
            if (b.type == BandType::Peak)
                b.type = BandType::MatchedPeak;
        EqRateRow far;
        build_row(&matched, link, far, nullptr);
        for (EqRateRow& r : c == p ? s->rows : s->correction)
            if (r.rate > link && r.count)
                r.pipe = pipe_row(*c, r, far);
    }
    return s;
}

EqSet* build_bass_set(int mode)
{
    EqProfile p;
    p.count = kBassBands;
    p.preamp = -0.5 * kBassStep * mode;
    p.bands[0] = EqBand{BandType::HighShelf, 150, -5, 0.7};
    p.bands[1] = EqBand{BandType::Peak, 70, 5.0 * mode, 1};
    EqSet* s = new EqSet();
    s->profile = p;
    s->active = build_rows(&p, s->rows, s->loud_n);
    return s;
}

const EqRateRow* eq_row(const EqSet* set, uint32_t rate, bool correction)
{
    if (!set || (correction && !set->has_correction))
        return nullptr;
    for (const EqRateRow& r : correction ? set->correction : set->rows)
        if (r.rate == rate)
            return &r;
    return nullptr;
}

bool eq_listed(uint32_t rate)
{
    return std::find(kEqRateList, kEqRateList + kEqRates, rate) != kEqRateList + kEqRates;
}

void eq_design(const EqSet& set, uint32_t rate, bool correction, EqRateRow& out)
{
    build_row(correction ? &set.correction_profile : &set.profile, rate, out, nullptr);
}

static_assert(sizeof fd::board::kEqCost.codec == kPipeCodecs * sizeof(double));
static_assert(fd::board::kEqCost.budget > 0);

double eq_fixed(bool pipe, PipeCodec codec, uint32_t rate, int dsd)
{
    const fd::board::EqCost& c = fd::board::kEqCost;
    const double at[5] = {44100, 96000, 192000, 352800, 384000};
    auto curve = [&](const double* v) {
        if (rate <= at[0])
            return v[0];
        for (int i = 1; i < 5; i++)
            if (rate <= at[i])
                return v[i - 1] + (v[i] - v[i - 1]) * (rate - at[i - 1]) / (at[i] - at[i - 1]);
        return v[4] * rate / at[4];
    };
    double dec = c.pcm * rate / 1000;
    if (dsd) {
        int cls = std::min(dsd, 4);
        uint32_t k = 1u << (cls - 1), top = rate % 11025 == 0 ? 352800 : 384000;
        uint32_t d = rate && top % rate == 0 ? top / rate : 0, own = 352800 / kDsdOut441;
        double taps = d && d != own ? double(table_bytes(k, d)) / table_bytes(k, own) : 1.0;
        dec = c.dsd[cls - 1] * rate / kDsdOut441 * taps;
    }
    return dec + curve(c.out) + (pipe ? curve(c.pipe) + c.codec[int(codec)] : 0);
}

int eq_budget(bool pipe, PipeCodec codec, uint32_t rate, int dsd, double load)
{
    const fd::board::EqCost& c = fd::board::kEqCost;
    double top = pipe && c.pipe_budget > 0 ? c.pipe_budget : dsd && c.dsd_budget > 0 ? c.dsd_budget : c.budget;
    double room = top - eq_fixed(pipe, codec, rate, dsd) - load;
    if (room <= 0)
        return 0;
    return std::min((kEqSetBands + kBassBands) * kEqParts, int(kEqParts * room / (c.band * rate / 1000)));
}

__attribute__((section(".text.fa_eqs"))) const EqPipe* eq_pipe(const EqRateRow& row, uint32_t link)
{
    return row.pipe && row.pipe->post.rate == link ? row.pipe : nullptr;
}

__attribute__((section(".text.fa_eqs"))) int eq_parts(const EqRateRow& row, uint32_t link)
{
    const EqPipe* e = eq_pipe(row, link);
    if (!e)
        return int(row.count) * kEqParts;
    return int(e->pre.count * kEqParts + (e->post.count * kEqParts * link + row.rate - 1) / row.rate);
}

constexpr double kNeedCostly = 7, kNeedPipeRoom = 0.9;
constexpr uint32_t kNeedCostlyRate = 96000;

int eq_need(bool pipe, PipeCodec codec, uint32_t rate, int dsd, bool eq, bool costly, int more)
{
    const fd::board::EqCost& c = fd::board::kEqCost;
    double v = eq_fixed(pipe, codec, rate, dsd);
    int parts = more * kEqParts;
    if (eq)
        parts = std::max(parts, std::min(kEqSetBands * kEqParts + parts, eq_budget(pipe, codec, rate, dsd, 0)));
    v += (pipe ? double(parts) / kEqParts : parts / kEqParts) * c.band * rate / 1000;
    if (costly)
        v += kNeedCostly * c.pcm * std::min(rate, kNeedCostlyRate) / 1000;
    if (pipe && codec != PipeCodec::Sbc && codec != PipeCodec::Ldac)
        v += kNeedPipeRoom * c.codec[int(codec)];
    return std::clamp(int(std::ceil(v)), 1, 100);
}

void eq_reset(EqState& st)
{
    memset(&st, 0, sizeof st);
}

enum class EqAcc : uint8_t { One, Two };

#if defined(__mips__)
constexpr EqAcc kEqAcc = EqAcc::One;
#else
constexpr EqAcc kEqAcc = EqAcc::Two;
#endif

template <int F>
__attribute__((always_inline)) static inline int32_t hi_clamp(int64_t t)
{
    int32_t hi = int32_t(t >> 32);
    int32_t v = std::max(int32_t((uint32_t(hi) << (32 - F)) | (uint32_t(t) >> F)), -kSigMax);
    int32_t sg = hi >> 31;
    int32_t s = (sg ^ kSigMax) - sg;
    int32_t m = -int32_t(((hi >> (F - 4)) ^ sg) != 0);
    return v ^ ((v ^ s) & m);
}

struct Coef {
    int32_t k0, k1, k2, k3, k4;
};

__attribute__((always_inline)) static inline int64_t feed(uint32_t& err, uint32_t& old)
{
    int64_t f = 2 * int64_t(err) - int64_t(old);
    old = err;
    return f;
}

template <bool Same, EqAcc A>
__attribute__((always_inline)) static inline int64_t direct_sum(const Coef& k, int32_t x, int32_t x1, int32_t x2,
                                                                int32_t y1, int32_t y2, int64_t fb)
{
    if constexpr (A == EqAcc::Two) {
        int64_t f = fb + int64_t(k.k0) * x + int64_t(k.k2) * x2;
        int64_t g = int64_t(k.k4) * y2;
        if constexpr (Same)
            f += int64_t(k.k1) * (x1 - y1);
        else {
            f += int64_t(k.k1) * x1;
            g += int64_t(k.k3) * y1;
        }
        return f - g;
    } else {
        int64_t t = int64_t(k.k0) * x;
        t += int64_t(k.k2) * x2;
        t -= int64_t(k.k4) * y2;
        if constexpr (Same)
            t += int64_t(k.k1) * (x1 - y1);
        else {
            t += int64_t(k.k1) * x1;
            t -= int64_t(k.k3) * y1;
        }
        return t + fb;
    }
}

template <int S, EqAcc A>
__attribute__((always_inline)) static inline int64_t delta_sum(const Coef& k, int32_t x, int32_t x1, int32_t x2,
                                                               int32_t y1, int32_t y2, int64_t fb)
{
    constexpr int F = S < 0 ? kCoefFrac + S : kCoefFrac;
    int64_t seed = fb + int64_t(2 * y1 - y2) * (int64_t(1) << F);
    int64_t m = int64_t(k.k0) * (x - 2 * x1 + x2);
    if constexpr (S < 0) {
        int64_t t = (m >> -S) + seed;
        t += int64_t(k.k1) * (x1 - x2);
        t += int64_t(k.k2) * x2;
        t -= int64_t(k.k4) * y2;
        t -= int64_t(k.k3) * (y1 - y2);
        return t;
    } else if constexpr (S == 0) {
        if constexpr (A == EqAcc::Two) {
            int64_t f = seed + m + int64_t(k.k1) * (x1 - x2) + int64_t(k.k2) * x2;
            int64_t g = int64_t(k.k4) * y2 + int64_t(k.k3) * (y1 - y2);
            return f - g;
        } else {
            int64_t t = seed;
            t += m;
            t += int64_t(k.k1) * (x1 - x2);
            t += int64_t(k.k2) * x2;
            t -= int64_t(k.k4) * y2;
            t -= int64_t(k.k3) * (y1 - y2);
            return t;
        }
    } else {
        int64_t a = int64_t(k.k1) * (x1 - x2);
        a += int64_t(k.k2) * x2;
        a -= int64_t(k.k4) * y2;
        a -= int64_t(k.k3) * (y1 - y2);
        return (a >> S) + seed + m;
    }
}

template <int F, EqAcc A>
__attribute__((always_inline)) static inline int32_t step_out(int64_t t, uint32_t& err)
{
    err = uint32_t(t) & ((uint32_t(1) << F) - 1);
    if constexpr (A == EqAcc::Two)
        return clamp_sig(t >> F);
    else
        return hi_clamp<F>(t);
}

template <int F, bool Same, EqAcc A>
__attribute__((noinline)) static void direct_run(const BiquadQ& q, int32_t* st, int32_t* p, uint32_t frames,
                                                 uint32_t stride)
{
    const Coef k{q.k[0], q.k[1], q.k[2], q.k[3], q.k[4]};
    int32_t x1 = st[0], x2 = st[1], y1 = st[2], y2 = st[3];
    uint32_t err = uint32_t(st[4]), old = uint32_t(st[5]);
    uint32_t i = 0;
    for (; i + 2 <= frames; i += 2, p += 2 * stride) {
        int32_t u = p[0], w = p[stride];
        int32_t a = step_out<F, A>(direct_sum<Same, A>(k, u, x1, x2, y1, y2, feed(err, old)), err);
        int32_t b = step_out<F, A>(direct_sum<Same, A>(k, w, u, x1, a, y1, feed(err, old)), err);
        p[0] = a;
        p[stride] = b;
        x2 = u;
        x1 = w;
        y2 = a;
        y1 = b;
    }
    if (i < frames) {
        int32_t x = *p;
        int32_t y = step_out<F, A>(direct_sum<Same, A>(k, x, x1, x2, y1, y2, feed(err, old)), err);
        *p = y;
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
    }
    st[0] = x1;
    st[1] = x2;
    st[2] = y1;
    st[3] = y2;
    st[4] = int32_t(err);
    st[5] = int32_t(old);
}

template <int S, EqAcc A>
__attribute__((noinline)) static void delta_run(const BiquadQ& q, int32_t* st, int32_t* p, uint32_t frames,
                                                uint32_t stride)
{
    constexpr int F = S < 0 ? kCoefFrac + S : kCoefFrac;
    const Coef k{q.k[0], q.k[1], q.k[2], q.k[3], q.k[4]};
    int32_t x1 = st[0], x2 = st[1], y1 = st[2], y2 = st[3];
    uint32_t err = uint32_t(st[4]), old = uint32_t(st[5]);
    for (uint32_t i = 0; i < frames; i++, p += stride) {
        int32_t x = *p;
        int32_t y;
        if constexpr (A == EqAcc::One && S <= 0) {
            int64_t a = int64_t(k.k1) * (x1 - x2);
            a += int64_t(k.k2) * x2;
            a -= int64_t(k.k3) * (y1 - y2);
            a -= int64_t(k.k4) * y2;
            int64_t t = (int64_t(k.k0) * (x - 2 * x1 + x2) >> -S) + a + feed(err, old);
            err = uint32_t(t) & ((uint32_t(1) << F) - 1);
            y = clamp_sig((t >> F) + (2 * y1 - y2));
        } else {
            y = step_out<F, A>(delta_sum<S, A>(k, x, x1, x2, y1, y2, feed(err, old)), err);
        }
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
        *p = y;
    }
    st[0] = x1;
    st[1] = x2;
    st[2] = y1;
    st[3] = y2;
    st[4] = int32_t(err);
    st[5] = int32_t(old);
}

#if defined(__ARM_NEON)
struct PairState {
    int32x2_t x1, x2, y1, y2, err, old;

    __attribute__((always_inline)) PairState(const int32_t* l, const int32_t* r)
        : x1(pair(l, r, 0)), x2(pair(l, r, 1)), y1(pair(l, r, 2)), y2(pair(l, r, 3)), err(pair(l, r, 4)),
          old(pair(l, r, 5))
    {
    }

    __attribute__((always_inline)) static int32x2_t pair(const int32_t* l, const int32_t* r, int i)
    {
        return vld1_lane_s32(r + i, vld1_dup_s32(l + i), 1);
    }

    __attribute__((always_inline)) void save(int32_t* l, int32_t* r) const
    {
        const int32x2_t v[6] = {x1, x2, y1, y2, err, old};
        for (int i = 0; i < 6; i++) {
            vst1_lane_s32(l + i, v[i], 0);
            vst1_lane_s32(r + i, v[i], 1);
        }
    }

    __attribute__((always_inline)) int32x2_t feed()
    {
        int32x2_t f = vsub_s32(vshl_n_s32(err, 1), old);
        old = err;
        return f;
    }

    template <int F>
    __attribute__((always_inline)) int32x2_t narrow(int64x2_t t)
    {
        err = vand_s32(vmovn_s64(t), vdup_n_s32((1 << F) - 1));
        return vqshrn_n_s64(t, F);
    }

    __attribute__((always_inline)) void step(int32x2_t x, int32x2_t y)
    {
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
    }

    __attribute__((always_inline)) static int32x2_t clamp(int32x2_t v)
    {
        return vmax_s32(vmin_s32(v, vdup_n_s32(kSigMax)), vdup_n_s32(-kSigMax));
    }

    template <bool P>
    __attribute__((always_inline)) static int32x2_t in(const int32_t* p, int32x2_t pre)
    {
        int32x2_t x = vld1_s32(p);
        return P ? clamp(vqshrn_n_s64(vmull_s32(x, pre), kCoefFrac)) : x;
    }
};

constexpr bool kEqPair = true;

template <int F, bool Same, bool P>
__attribute__((noinline)) static void direct_run(const BiquadQ& q, int32_t* sl, int32_t* sr, int32_t* p, uint32_t frames,
                                                 int32_t pre)
{
    const int32x2_t k0 = vdup_n_s32(q.k[0]), k1 = vdup_n_s32(q.k[1]), k2 = vdup_n_s32(q.k[2]), k3 = vdup_n_s32(q.k[3]),
                    k4 = vdup_n_s32(q.k[4]), g = vdup_n_s32(pre);
    PairState s(sl, sr);
    int64x2_t part = vmlsl_s32(vmlal_s32(vmull_s32(k1, s.x1), k2, s.x2), k4, s.y2);
    for (uint32_t i = 0; i < frames; i++, p += 2) {
        int32x2_t x = PairState::in<P>(p, g);
        int64x2_t t = vaddw_s32(vmlsl_s32(vmlal_s32(part, k0, x), k3, s.y1), s.feed());
        part = vmlsl_s32(vmlal_s32(vmull_s32(k1, x), k2, s.x1), k4, s.y1);
        int32x2_t y = PairState::clamp(s.narrow<F>(t));
        vst1_s32(p, y);
        s.step(x, y);
    }
    s.save(sl, sr);
}

template <int S, bool P>
__attribute__((noinline)) static void delta_run(const BiquadQ& q, int32_t* sl, int32_t* sr, int32_t* p, uint32_t frames,
                                                int32_t pre)
{
    int64_t dx = int64_t(q.k[2]) - q.k[1], dy = int64_t(q.k[3]) - q.k[4];
    if (S <= 0 || dx != int32_t(dx) || dy != int32_t(dy)) {
        if (P)
            gain_run(pre, p, frames * 2);
        delta_run<S, EqAcc::Two>(q, sl, p, frames, 2);
        delta_run<S, EqAcc::Two>(q, sr, p + 1, frames, 2);
        return;
    }
    const int32x2_t k0 = vdup_n_s32(q.k[0]), k1 = vdup_n_s32(q.k[1]), k3 = vdup_n_s32(q.k[3]),
                    kx = vdup_n_s32(int32_t(dx)), ky = vdup_n_s32(int32_t(dy)), g = vdup_n_s32(pre);
    PairState s(sl, sr);
    int64x2_t part = vmlal_s32(vmlal_s32(vmull_s32(k1, s.x1), kx, s.x2), ky, s.y2);
    for (uint32_t i = 0; i < frames; i++, p += 2) {
        int32x2_t x = PairState::in<P>(p, g);
        int64x2_t a = vmlsl_s32(part, k3, s.y1);
        int64x2_t m = vmull_s32(k0, vadd_s32(vsub_s32(x, vshl_n_s32(s.x1, 1)), s.x2));
        int32x2_t base = vsub_s32(vshl_n_s32(s.y1, 1), s.y2);
        part = vmlal_s32(vmlal_s32(vmull_s32(k1, x), kx, s.x1), ky, s.y1);
        int64x2_t t = vaddw_s32(vsraq_n_s64(m, a, S > 0 ? S : 1), s.feed());
        int32x2_t y = PairState::clamp(vqadd_s32(s.narrow<kCoefFrac>(t), base));
        vst1_s32(p, y);
        s.step(x, y);
    }
    s.save(sl, sr);
}
#else
constexpr bool kEqPair = false;

template <int F, bool Same, bool P>
__attribute__((noinline)) static void direct_run(const BiquadQ& q, int32_t* sl, int32_t* sr, int32_t* p, uint32_t frames,
                                                 int32_t pre)
{
    const Coef k{q.k[0], q.k[1], q.k[2], q.k[3], q.k[4]};
    int32_t lx1 = sl[0], lx2 = sl[1], ly1 = sl[2], ly2 = sl[3];
    int32_t rx1 = sr[0], rx2 = sr[1], ry1 = sr[2], ry2 = sr[3];
    uint32_t le = uint32_t(sl[4]), lo = uint32_t(sl[5]), re = uint32_t(sr[4]), ro = uint32_t(sr[5]);
    for (uint32_t i = 0; i < frames; i++, p += 2) {
        int32_t l = p[0], r = p[1];
        if (P) {
            l = clamp_sig((int64_t(l) * pre) >> kCoefFrac);
            r = clamp_sig((int64_t(r) * pre) >> kCoefFrac);
        }
        int32_t ly =
            step_out<F, EqAcc::Two>(direct_sum<Same, EqAcc::Two>(k, l, lx1, lx2, ly1, ly2, feed(le, lo)), le);
        int32_t ry =
            step_out<F, EqAcc::Two>(direct_sum<Same, EqAcc::Two>(k, r, rx1, rx2, ry1, ry2, feed(re, ro)), re);
        p[0] = ly;
        p[1] = ry;
        lx2 = lx1;
        lx1 = l;
        ly2 = ly1;
        ly1 = ly;
        rx2 = rx1;
        rx1 = r;
        ry2 = ry1;
        ry1 = ry;
    }
    sl[0] = lx1;
    sl[1] = lx2;
    sl[2] = ly1;
    sl[3] = ly2;
    sl[4] = int32_t(le);
    sl[5] = int32_t(lo);
    sr[0] = rx1;
    sr[1] = rx2;
    sr[2] = ry1;
    sr[3] = ry2;
    sr[4] = int32_t(re);
    sr[5] = int32_t(ro);
}

template <int S, bool P>
__attribute__((noinline)) static void delta_run(const BiquadQ& q, int32_t* sl, int32_t* sr, int32_t* p, uint32_t frames,
                                                int32_t pre)
{
    constexpr int F = S < 0 ? kCoefFrac + S : kCoefFrac;
    const Coef k{q.k[0], q.k[1], q.k[2], q.k[3], q.k[4]};
    int32_t lx1 = sl[0], lx2 = sl[1], ly1 = sl[2], ly2 = sl[3];
    int32_t rx1 = sr[0], rx2 = sr[1], ry1 = sr[2], ry2 = sr[3];
    uint32_t le = uint32_t(sl[4]), lo = uint32_t(sl[5]), re = uint32_t(sr[4]), ro = uint32_t(sr[5]);
    for (uint32_t i = 0; i < frames; i++, p += 2) {
        int32_t l = p[0], r = p[1];
        if (P) {
            l = clamp_sig((int64_t(l) * pre) >> kCoefFrac);
            r = clamp_sig((int64_t(r) * pre) >> kCoefFrac);
        }
        int32_t ly = step_out<F, EqAcc::Two>(delta_sum<S, EqAcc::Two>(k, l, lx1, lx2, ly1, ly2, feed(le, lo)), le);
        int32_t ry = step_out<F, EqAcc::Two>(delta_sum<S, EqAcc::Two>(k, r, rx1, rx2, ry1, ry2, feed(re, ro)), re);
        p[0] = ly;
        p[1] = ry;
        lx2 = lx1;
        lx1 = l;
        ly2 = ly1;
        ly1 = ly;
        rx2 = rx1;
        rx1 = r;
        ry2 = ry1;
        ry1 = ry;
    }
    sl[0] = lx1;
    sl[1] = lx2;
    sl[2] = ly1;
    sl[3] = ly2;
    sl[4] = int32_t(le);
    sl[5] = int32_t(lo);
    sr[0] = rx1;
    sr[1] = rx2;
    sr[2] = ry1;
    sr[3] = ry2;
    sr[4] = int32_t(re);
    sr[5] = int32_t(ro);
}
#endif

#if defined(__mips__)
asm(R"eqs(
	.pushsection .text.fa_eqs, "ax", @progbits
	.align 2
	.set push
	.set noreorder
	.set nomacro
	.set noat

	.macro EQS_D3STEP xs, x1, x2, yc, yo, er, eo, fr, so, ld
	mflo $v1
	mfhi $a0
	mult $t0, \xs
	ext \er, $v1, 0, \fr
	srl \yc, $v1, \fr
	madd $t1, \x1
	ins \yc, $a0, 32-\fr, \fr
	sra $a0, $a0, \fr-4
	madd $t2, \x2
	slt $s1, \yc, $s2
	movn \yc, $s2, $s1
	msub $t4, \yo
	slti $s1, $a0, -1
	movn \yc, $s2, $s1
	madd \er, $s6
	msub \eo, $s4
	slti $s1, $a0, 1
	movz \yc, $s3, $s1
	msub $t3, \yc
	sw \yc, \so($a2)
	.ifnb \ld
	lw \x2, \ld($a2)
	.endif
	.endm

	.macro EQS_DIRECT3 name, lg, fr
	.globl \name
	.type \name, @function
	.ent \name
\name:
	addiu $sp, $sp, -32
	sw $s0, 0($sp)
	sw $s1, 4($sp)
	sw $s2, 8($sp)
	sw $s3, 12($sp)
	sw $s4, 16($sp)
	sw $s5, 20($sp)
	sw $s6, 24($sp)
	lw $t0, 0($a0)
	lw $t1, 4($a0)
	lw $t2, 8($a0)
	lw $t3, 12($a0)
	lw $t4, 16($a0)
	lw $t8, 0($a1)
	lw $t7, 4($a1)
	lw $v0, 8($a1)
	lw $t9, 12($a1)
	lw $s5, 16($a1)
	lw $s0, 20($a1)
	lw $t5, 0($a2)
	lw $t6, (1<<\lg)($a2)
	sll $a3, $a3, \lg
	addu $a3, $a3, $a2
	addiu $a2, $a2, (1<<\lg)
	addiu $a3, $a3, (1<<\lg)
	lui $s2, 0xf000
	ori $s2, $s2, 1
	lui $s3, 0x0fff
	ori $s3, $s3, 0xffff
	addiu $s4, $zero, 1
	addiu $s6, $zero, 2
	mtlo $s5
	mthi $zero
	madd $t0, $t5
	madd $t1, $t8
	madd $t2, $t7
	lw $t7, (1<<\lg)($a2)
	msub $t4, $t9
	msub $t3, $v0
	madd $s5, $s4
	msub $s0, $s4
	addiu $a3, $a3, -(4<<\lg)
	beq $a2, $a3, 2f
	nop
1:
	EQS_D3STEP $t6, $t5, $t8, $t9, $v0, $s0, $s5, \fr, -(1<<\lg), (2<<\lg)
	EQS_D3STEP $t7, $t6, $t5, $v0, $t9, $s5, $s0, \fr, 0, (3<<\lg)
	EQS_D3STEP $t8, $t7, $t6, $t9, $v0, $s0, $s5, \fr, (1<<\lg), (4<<\lg)
	EQS_D3STEP $t5, $t8, $t7, $v0, $t9, $s5, $s0, \fr, (2<<\lg)
	addiu $a2, $a2, (4<<\lg)
	bnel $a2, $a3, 1b
	lw $t7, (1<<\lg)($a2)
2:
	lw $t7, (1<<\lg)($a2)
	EQS_D3STEP $t6, $t5, $t8, $t9, $v0, $s0, $s5, \fr, -(1<<\lg), (2<<\lg)
	EQS_D3STEP $t7, $t6, $t5, $v0, $t9, $s5, $s0, \fr, 0
	EQS_D3STEP $t8, $t7, $t6, $t9, $v0, $s0, $s5, \fr, (1<<\lg)
	EQS_D3STEP $t5, $t8, $t7, $v0, $t9, $s5, $s0, \fr, (2<<\lg)
	sw $t8, 0($a1)
	sw $t7, 4($a1)
	sw $v0, 8($a1)
	sw $t9, 12($a1)
	sw $s5, 16($a1)
	sw $s0, 20($a1)
	lw $s0, 0($sp)
	lw $s1, 4($sp)
	lw $s2, 8($sp)
	lw $s3, 12($sp)
	lw $s4, 16($sp)
	lw $s5, 20($sp)
	lw $s6, 24($sp)
	jr $ra
	addiu $sp, $sp, 32
	.end \name
	.size \name, .-\name
	.endm

	.macro EQS_PH xs, x1, x2, y2, y1, yc, eo, ep, en, fr, so, ld, lo
	sll $at, \eo, 1
	subu $at, $at, \ep
	sra $a0, $at, 31
	mflo $v0
	mfhi $v1
	mtlo $at
	mthi $a0
	madd $t0, \xs
	ext \en, $v0, 0, \fr
	srl \yc, $v0, \fr
	madd $t1, \x1
	ins \yc, $v1, 32-\fr, \fr
	sra $a0, $v1, \fr-5
	madd $t2, \x2
	addiu $a0, $a0, 1
	sltiu $a0, $a0, 2
	msub $t4, \y2
	beq $a0, $zero, 90\@f
	nop
91\@:
	msub $t3, \y1
	sw \yc, \so($a3)
	.ifnb \lo
	lw \ld, \lo($a3)
	.endif
	.pushsection .text.fa_eqs, 1
90\@:
	sra $v1, $v1, \fr-4
	lui $v0, 0xf000
	ori $v0, $v0, 1
	slt $a0, \yc, $v0
	movn \yc, $v0, $a0
	slti $a0, $v1, -1
	movn \yc, $v0, $a0
	lui $v0, 0x0fff
	ori $v0, $v0, 0xffff
	slti $a0, $v1, 1
	b 91\@b
	movz \yc, $v0, $a0
	.popsection
	.endm

	.macro EQS_LR name, fr
	.globl \name
	.type \name, @function
	.ent \name
\name:
	addiu $sp, $sp, -48
	sw $s0, 0($sp)
	sw $s1, 4($sp)
	sw $s2, 8($sp)
	sw $s3, 12($sp)
	sw $s4, 16($sp)
	sw $s5, 20($sp)
	sw $s6, 24($sp)
	sw $s7, 28($sp)
	sw $fp, 32($sp)
	sw $ra, 36($sp)
	sw $a1, 40($sp)
	sw $a2, 44($sp)
	lw $ra, 64($sp)
	lw $t0, 0($a0)
	lw $t1, 4($a0)
	lw $t2, 8($a0)
	lw $t3, 12($a0)
	lw $t4, 16($a0)
	lw $t8, 0($a1)
	lw $t7, 4($a1)
	lw $s4, 8($a1)
	lw $s3, 12($a1)
	lw $s7, 20($a1)
	lw $a1, 16($a1)
	lw $s2, 0($a2)
	lw $s1, 4($a2)
	lw $s6, 8($a2)
	lw $s5, 12($a2)
	lw $fp, 16($a2)
	lw $a2, 20($a2)
	lw $t5, 0($a3)
	lw $t9, 4($a3)
	lw $t6, 8($a3)
	lw $s0, 12($a3)
	sll $ra, $ra, 3
	addu $ra, $ra, $a3
	sll $at, $a1, 1
	subu $at, $at, $s7
	sra $a0, $at, 31
	mtlo $at
	mthi $a0
	madd $t0, $t5
	madd $t1, $t8
	madd $t2, $t7
	lw $t7, 16($a3)
	msub $t4, $s3
	msub $t3, $s4
	addiu $ra, $ra, -32
	beq $a3, $ra, 2f
	nop
1:
	EQS_PH $t9, $s2, $s1, $s5, $s6, $s3, $fp, $a2, $s7, \fr, 0, $s1, 20
	EQS_PH $t6, $t5, $t8, $s4, $s3, $s5, $s7, $a1, $a2, \fr, 4, $t8, 24
	EQS_PH $s0, $t9, $s2, $s6, $s5, $s4, $a2, $fp, $a1, \fr, 8, $s2, 28
	EQS_PH $t7, $t6, $t5, $s3, $s4, $s6, $a1, $s7, $fp, \fr, 12, $t5, 32
	EQS_PH $s1, $s0, $t9, $s5, $s6, $s3, $fp, $a2, $s7, \fr, 16, $t9, 36
	EQS_PH $t8, $t7, $t6, $s4, $s3, $s5, $s7, $a1, $a2, \fr, 20, $t6, 40
	EQS_PH $s2, $s1, $s0, $s6, $s5, $s4, $a2, $fp, $a1, \fr, 24, $s0, 44
	EQS_PH $t5, $t8, $t7, $s3, $s4, $s6, $a1, $s7, $fp, \fr, 28
	addiu $a3, $a3, 32
	bnel $a3, $ra, 1b
	lw $t7, 16($a3)
2:
	lw $t7, 16($a3)
	EQS_PH $t9, $s2, $s1, $s5, $s6, $s3, $fp, $a2, $s7, \fr, 0, $s1, 20
	EQS_PH $t6, $t5, $t8, $s4, $s3, $s5, $s7, $a1, $a2, \fr, 4, $t8, 24
	EQS_PH $s0, $t9, $s2, $s6, $s5, $s4, $a2, $fp, $a1, \fr, 8, $s2, 28
	EQS_PH $t7, $t6, $t5, $s3, $s4, $s6, $a1, $s7, $fp, \fr, 12
	EQS_PH $s1, $s0, $t9, $s5, $s6, $s3, $fp, $a2, $s7, \fr, 16
	EQS_PH $t8, $t7, $t6, $s4, $s3, $s5, $s7, $a1, $a2, \fr, 20
	EQS_PH $s2, $s1, $s0, $s6, $s5, $s4, $a2, $fp, $a1, \fr, 24
	EQS_PH $t5, $t8, $t7, $s3, $s4, $s6, $a1, $s7, $fp, \fr, 28
	lw $v0, 40($sp)
	sw $t8, 0($v0)
	sw $t7, 4($v0)
	sw $s4, 8($v0)
	sw $s3, 12($v0)
	sw $a1, 16($v0)
	sw $s7, 20($v0)
	lw $v1, 44($sp)
	sw $s2, 0($v1)
	sw $s1, 4($v1)
	sw $s6, 8($v1)
	sw $s5, 12($v1)
	sw $fp, 16($v1)
	sw $a2, 20($v1)
	lw $s0, 0($sp)
	lw $s1, 4($sp)
	lw $s2, 8($sp)
	lw $s3, 12($sp)
	lw $s4, 16($sp)
	lw $s5, 20($sp)
	lw $s6, 24($sp)
	lw $s7, 28($sp)
	lw $fp, 32($sp)
	lw $ra, 36($sp)
	jr $ra
	addiu $sp, $sp, 48
	.end \name
	.size \name, .-\name
	.endm

	.macro EQS_O3STEP xs, xn, x2, dm, dc, yc, yo, er, eo, sv, so, ld
	mflo $s2
	mfhi $a0
	mult $t1, \dm
	ext \er, $s2, 0, 29
	srl \yc, $s2, 29
	madd $t2, \x2
	ins \yc, $a0, 3, 29
	sra $s4, $a0, 24
	msub $t4, \yo
	addiu $s4, $s4, 1
	sltiu $s4, $s4, 2
	madd \er, $s7
	msub \eo, $fp
	beq $s4, $zero, 90\@f
	nop
91\@:
	subu $s4, \yc, \yo
	msub $t3, $s4
	sll $s5, \yc, 1
	subu $s5, $s5, \yo
	mflo $s2
	mfhi $a0
	sw \yc, \so($a2)
	subu \dm, \xn, \xs
	.ifnb \ld
	lw \x2, \ld($a2)
	.endif
	srl $s2, $s2, \sv
	ins $s2, $a0, 32-\sv, \sv
	sra $a0, $a0, \sv
	mtlo $s2
	mthi $a0
	madd $t0, $v1
	subu $v1, \dm, \dc
	madd $s5, $a1
	.pushsection .text.fa_eqs, 1
90\@:
	sra $a0, $a0, 25
	lui $s2, 0xf000
	ori $s2, $s2, 1
	slt $s4, \yc, $s2
	movn \yc, $s2, $s4
	slti $s4, $a0, -1
	movn \yc, $s2, $s4
	lui $s2, 0x0fff
	ori $s2, $s2, 0xffff
	slti $s4, $a0, 1
	b 91\@b
	movz \yc, $s2, $s4
	.popsection
	.endm

	.macro EQS_OFFSET3 name, lg, sv
	.globl \name
	.type \name, @function
	.ent \name
\name:
	addiu $sp, $sp, -48
	sw $s0, 0($sp)
	sw $s1, 4($sp)
	sw $s2, 8($sp)
	sw $s3, 12($sp)
	sw $s4, 16($sp)
	sw $s5, 20($sp)
	sw $s6, 24($sp)
	sw $s7, 28($sp)
	sw $fp, 32($sp)
	sw $a1, 36($sp)
	lw $t0, 0($a0)
	lw $t1, 4($a0)
	lw $t2, 8($a0)
	lw $t3, 12($a0)
	lw $t4, 16($a0)
	lw $t8, 0($a1)
	lw $t7, 4($a1)
	lw $s1, 8($a1)
	lw $s0, 12($a1)
	lw $s6, 16($a1)
	lw $s3, 20($a1)
	lw $t5, 0($a2)
	lw $t6, (1<<\lg)($a2)
	sll $a3, $a3, \lg
	addu $a3, $a3, $a2
	addiu $a2, $a2, (1<<\lg)
	addiu $a3, $a3, (1<<\lg)
	addiu $fp, $zero, 1
	sll $fp, $fp, \sv
	sll $s7, $fp, 1
	lui $a1, 0x2000
	subu $v0, $t8, $t7
	subu $t9, $t5, $t8
	subu $v1, $t9, $v0
	mult $s6, $s7
	msub $s3, $fp
	madd $t1, $v0
	madd $t2, $t7
	msub $t4, $s0
	subu $s4, $s1, $s0
	msub $t3, $s4
	sll $s5, $s1, 1
	mflo $s2
	mfhi $a0
	srl $s2, $s2, \sv
	ins $s2, $a0, 32-\sv, \sv
	sra $a0, $a0, \sv
	mtlo $s2
	mthi $a0
	madd $t0, $v1
	subu $s5, $s5, $s0
	subu $v0, $t6, $t5
	madd $s5, $a1
	subu $v1, $v0, $t9
	lw $t7, (1<<\lg)($a2)
	addiu $a3, $a3, -(4<<\lg)
	beq $a2, $a3, 2f
	nop
1:
	EQS_O3STEP $t6, $t7, $t8, $t9, $v0, $s0, $s1, $s3, $s6, \sv, -(1<<\lg), (2<<\lg)
	EQS_O3STEP $t7, $t8, $t5, $v0, $t9, $s1, $s0, $s6, $s3, \sv, 0, (3<<\lg)
	EQS_O3STEP $t8, $t5, $t6, $t9, $v0, $s0, $s1, $s3, $s6, \sv, (1<<\lg), (4<<\lg)
	EQS_O3STEP $t5, $t6, $t7, $v0, $t9, $s1, $s0, $s6, $s3, \sv, (2<<\lg)
	addiu $a2, $a2, (4<<\lg)
	bnel $a2, $a3, 1b
	lw $t7, (1<<\lg)($a2)
2:
	lw $t7, (1<<\lg)($a2)
	EQS_O3STEP $t6, $t7, $t8, $t9, $v0, $s0, $s1, $s3, $s6, \sv, -(1<<\lg), (2<<\lg)
	EQS_O3STEP $t7, $t8, $t5, $v0, $t9, $s1, $s0, $s6, $s3, \sv, 0
	EQS_O3STEP $t8, $t5, $t6, $t9, $v0, $s0, $s1, $s3, $s6, \sv, (1<<\lg)
	EQS_O3STEP $t5, $t6, $t7, $v0, $t9, $s1, $s0, $s6, $s3, \sv, (2<<\lg)
	lw $a1, 36($sp)
	sw $t8, 0($a1)
	sw $t7, 4($a1)
	sw $s1, 8($a1)
	sw $s0, 12($a1)
	sw $s6, 16($a1)
	sw $s3, 20($a1)
	lw $s0, 0($sp)
	lw $s1, 4($sp)
	lw $s2, 8($sp)
	lw $s3, 12($sp)
	lw $s4, 16($sp)
	lw $s5, 20($sp)
	lw $s6, 24($sp)
	lw $s7, 28($sp)
	lw $fp, 32($sp)
	jr $ra
	addiu $sp, $sp, 48
	.end \name
	.size \name, .-\name
	.endm

	EQS_DIRECT3 fa_eq_direct29_s4, 2, 29
	EQS_DIRECT3 fa_eq_direct28_s4, 2, 28
	EQS_LR fa_eq_direct29_lr, 29
	EQS_LR fa_eq_direct28_lr, 28
	EQS_OFFSET3 fa_eq_offset16_s4, 2, 16
	EQS_OFFSET3 fa_eq_offset16_s8, 3, 16
	EQS_OFFSET3 fa_eq_offset12_s4, 2, 12
	EQS_OFFSET3 fa_eq_offset12_s8, 3, 12
	EQS_OFFSET3 fa_eq_offset8_s4, 2, 8
	EQS_OFFSET3 fa_eq_offset8_s8, 3, 8
	EQS_OFFSET3 fa_eq_offset4_s4, 2, 4
	EQS_OFFSET3 fa_eq_offset4_s8, 3, 4

	.set pop
	.popsection
)eqs");

extern "C" {
void fa_eq_direct29_s4(const int32_t* k, int32_t* st, int32_t* p, uint32_t frames);
void fa_eq_direct28_s4(const int32_t* k, int32_t* st, int32_t* p, uint32_t frames);
void fa_eq_direct29_lr(const int32_t* k, int32_t* sl, int32_t* sr, int32_t* p, uint32_t frames);
void fa_eq_direct28_lr(const int32_t* k, int32_t* sl, int32_t* sr, int32_t* p, uint32_t frames);
void fa_eq_offset16_s4(const int32_t* k, int32_t* st, int32_t* p, uint32_t frames);
void fa_eq_offset16_s8(const int32_t* k, int32_t* st, int32_t* p, uint32_t frames);
void fa_eq_offset12_s4(const int32_t* k, int32_t* st, int32_t* p, uint32_t frames);
void fa_eq_offset12_s8(const int32_t* k, int32_t* st, int32_t* p, uint32_t frames);
void fa_eq_offset8_s4(const int32_t* k, int32_t* st, int32_t* p, uint32_t frames);
void fa_eq_offset8_s8(const int32_t* k, int32_t* st, int32_t* p, uint32_t frames);
void fa_eq_offset4_s4(const int32_t* k, int32_t* st, int32_t* p, uint32_t frames);
void fa_eq_offset4_s8(const int32_t* k, int32_t* st, int32_t* p, uint32_t frames);
}
#endif

template <int F, bool Same, EqAcc A>
__attribute__((always_inline)) static inline void direct_band(const BiquadQ& q, EqState& st, int32_t* p,
                                                              uint32_t frames, uint32_t channels, int32_t pre)
{
    if constexpr (A == EqAcc::Two) {
        if (channels == 2) {
            int32_t* l = st.s[q.slot][0];
            int32_t* r = st.s[q.slot][1];
            if (pre != kUnityGain)
                direct_run<F, Same && !kEqPair, true>(q, l, r, p, frames, pre);
            else
                direct_run<F, Same && !kEqPair, false>(q, l, r, p, frames, pre);
            return;
        }
    }
#if defined(__mips__)
    if constexpr (A == EqAcc::One) {
        uint32_t n = frames & ~3u;
        if (n) {
            if (channels == 2)
                (F == kCoefFrac ? fa_eq_direct29_lr : fa_eq_direct28_lr)(q.k, st.s[q.slot][0], st.s[q.slot][1], p, n);
            else
                (F == kCoefFrac ? fa_eq_direct29_s4 : fa_eq_direct28_s4)(q.k, st.s[q.slot][0], p, n);
            p += n * channels;
            frames -= n;
        }
    }
#endif
    for (uint32_t ch = 0; ch < channels; ch++)
        direct_run<F, Same, A>(q, st.s[q.slot][ch], p + ch, frames, channels);
}

#if defined(__mips__)
template <int S>
__attribute__((always_inline)) static inline void offset_asm(const int32_t* k, int32_t* st, int32_t* p, uint32_t frames,
                                                             bool two)
{
    if constexpr (S == 16) {
        if (two)
            fa_eq_offset16_s8(k, st, p, frames);
        else
            fa_eq_offset16_s4(k, st, p, frames);
    } else if constexpr (S == 12) {
        if (two)
            fa_eq_offset12_s8(k, st, p, frames);
        else
            fa_eq_offset12_s4(k, st, p, frames);
    } else if constexpr (S == 8) {
        if (two)
            fa_eq_offset8_s8(k, st, p, frames);
        else
            fa_eq_offset8_s4(k, st, p, frames);
    } else {
        if (two)
            fa_eq_offset4_s8(k, st, p, frames);
        else
            fa_eq_offset4_s4(k, st, p, frames);
    }
}
#endif

template <int S, EqAcc A>
__attribute__((always_inline)) static inline void delta_band(const BiquadQ& q, EqState& st, int32_t* p, uint32_t frames,
                                                             uint32_t channels, int32_t pre)
{
    if constexpr (A == EqAcc::Two) {
        if (channels == 2) {
            int32_t* l = st.s[q.slot][0];
            int32_t* r = st.s[q.slot][1];
            if (pre != kUnityGain)
                delta_run<S, true>(q, l, r, p, frames, pre);
            else
                delta_run<S, false>(q, l, r, p, frames, pre);
            return;
        }
    }
#if defined(__mips__)
    if constexpr (A == EqAcc::One && S > 0) {
        uint32_t n = frames & ~3u;
        if (n) {
            for (uint32_t ch = 0; ch < channels; ch++)
                offset_asm<S>(q.k, st.s[q.slot][ch], p + ch, n, channels == 2);
            p += n * channels;
            frames -= n;
        }
    }
#endif
    for (uint32_t ch = 0; ch < channels; ch++)
        delta_run<S, A>(q, st.s[q.slot][ch], p + ch, frames, channels);
}

template <EqAcc A>
__attribute__((always_inline)) static inline void run_row(const EqRateRow& row, EqState& st, int32_t* buf,
                                                          uint32_t frames, uint32_t channels,
                                                          int32_t pre = kUnityGain)
{
    constexpr uint32_t kSub = 256;
    for (uint32_t off = 0; off < frames; off += kSub) {
        uint32_t n = std::min(kSub, frames - off);
        int32_t* p = buf + off * channels;
        for (uint32_t b = 0; b < row.count; b++) {
            const BiquadQ& q = row.bq[b];
            int32_t g = b ? kUnityGain : pre;
            if (!q.delta) {
                bool same = q.k[1] == q.k[3];
                if (q.shift == kCoefFrac && same)
                    direct_band<kCoefFrac, true, A>(q, st, p, n, channels, g);
                else if (q.shift == kCoefFrac)
                    direct_band<kCoefFrac, false, A>(q, st, p, n, channels, g);
                else if (same)
                    direct_band<kCoefFrac - 1, true, A>(q, st, p, n, channels, g);
                else
                    direct_band<kCoefFrac - 1, false, A>(q, st, p, n, channels, g);
                continue;
            }
            switch (q.shift) {
            case 16:
                delta_band<16, A>(q, st, p, n, channels, g);
                break;
            case 12:
                delta_band<12, A>(q, st, p, n, channels, g);
                break;
            case 8:
                delta_band<8, A>(q, st, p, n, channels, g);
                break;
            case 4:
                delta_band<4, A>(q, st, p, n, channels, g);
                break;
            case 0:
                delta_band<0, A>(q, st, p, n, channels, g);
                break;
            case -1:
                delta_band<-1, A>(q, st, p, n, channels, g);
                break;
            default:
                delta_band<-2, A>(q, st, p, n, channels, g);
                break;
            }
        }
    }
}

#if defined(__mips__)
asm(R"hbs(
	.pushsection .text.fa_eqs, "ax", @progbits
	.align 2
	.set push
	.set noreorder
	.set nomacro
	.set noat

	.macro HBS_SAVE
	addiu $sp, $sp, -40
	sw $s0, 0($sp)
	sw $s1, 4($sp)
	sw $s2, 8($sp)
	sw $s3, 12($sp)
	sw $s4, 16($sp)
	sw $s5, 20($sp)
	sw $s6, 24($sp)
	sw $s7, 28($sp)
	sw $fp, 32($sp)
	sw $ra, 36($sp)
	.endm

	.macro HBS_REST
	lw $s0, 0($sp)
	lw $s1, 4($sp)
	lw $s2, 8($sp)
	lw $s3, 12($sp)
	lw $s4, 16($sp)
	lw $s5, 20($sp)
	lw $s6, 24($sp)
	lw $s7, 28($sp)
	lw $fp, 32($sp)
	lw $ra, 36($sp)
	addiu $sp, $sp, 40
	.endm

	.macro HBS_COEF
	lw $t2, 0($a0)
	lw $t3, 4($a0)
	lw $t4, 8($a0)
	lw $t5, 12($a0)
	lw $t6, 16($a0)
	lw $t7, 20($a0)
	lw $s0, 24($a0)
	lw $s1, 28($a0)
	.endm

	.macro HBS_P an, bn, ao, bo, h, oa, ob
	lw \an, \oa($a1)
	addu \ao, \ao, \bo
	lw \bn, \ob($a1)
	madd \h, \ao
	.endm

	.globl fa_hbs_down7
	.type fa_hbs_down7, @function
	.ent fa_hbs_down7
fa_hbs_down7:
	beq $a3, $zero, 9f
	sll $a3, $a3, 3
	HBS_SAVE
	addu $a3, $a3, $a2
	HBS_COEF
	lui $t8, 0x4000
	lw $t0, 120($a1)
1:
	addiu $t0, $t0, 1
	mult $t0, $t8
	lw $t0, 112($a1)
	lw $t1, 128($a1)
	HBS_P $v0, $v1, $t0, $t1, $t2, 96, 144
	HBS_P $t0, $t1, $v0, $v1, $t3, 80, 160
	HBS_P $v0, $v1, $t0, $t1, $t4, 64, 176
	HBS_P $t0, $t1, $v0, $v1, $t5, 48, 192
	HBS_P $v0, $v1, $t0, $t1, $t6, 32, 208
	HBS_P $t0, $t1, $v0, $v1, $t7, 16, 224
	HBS_P $v0, $v1, $t0, $t1, $s0, 0, 240
	addu $v0, $v0, $v1
	madd $s1, $v0
	mflo $t0
	mfhi $t1
	srl $t0, $t0, 31
	ins $t0, $t1, 1, 31
	sw $t0, 0($a2)
	addiu $a2, $a2, 8
	addiu $a1, $a1, 16
	bnel $a2, $a3, 1b
	lw $t0, 120($a1)
	HBS_REST
9:
	jr $ra
	nop
	.end fa_hbs_down7
	.size fa_hbs_down7, .-fa_hbs_down7

	.globl fa_hbs_up7
	.type fa_hbs_up7, @function
	.ent fa_hbs_up7
fa_hbs_up7:
	beq $a3, $zero, 9f
	sll $a3, $a3, 4
	HBS_SAVE
	addu $a3, $a3, $a2
	HBS_COEF
	lui $t8, 0x2000
1:
	mtlo $t8
	mthi $zero
	lw $t0, 64($a1)
	lw $t1, 56($a1)
	HBS_P $v0, $v1, $t0, $t1, $t2, 72, 48
	HBS_P $t0, $t1, $v0, $v1, $t3, 80, 40
	HBS_P $v0, $v1, $t0, $t1, $t4, 88, 32
	HBS_P $t0, $t1, $v0, $v1, $t5, 96, 24
	HBS_P $v0, $v1, $t0, $t1, $t6, 104, 16
	HBS_P $t0, $t1, $v0, $v1, $t7, 112, 8
	HBS_P $v0, $v1, $t0, $t1, $s0, 120, 0
	addu $v0, $v0, $v1
	madd $s1, $v0
	mflo $t0
	mfhi $t1
	srl $t0, $t0, 30
	ins $t0, $t1, 2, 30
	sw $t0, 0($a2)
	lw $t1, 64($a1)
	addiu $a1, $a1, 8
	sw $t1, 8($a2)
	addiu $a2, $a2, 16
	bne $a2, $a3, 1b
	nop
	HBS_REST
9:
	jr $ra
	nop
	.end fa_hbs_up7
	.size fa_hbs_up7, .-fa_hbs_up7

	.set pop
	.popsection
)hbs");

extern "C" {
void fa_hbs_down7(const int32_t* h, const int32_t* x, int32_t* y, uint32_t outs);
void fa_hbs_up7(const int32_t* h, const int32_t* q, int32_t* out, uint32_t ins);
}
#endif

__attribute__((section(".text.fa_eqs"))) static void split_down(const int32_t* h, const int32_t* x, int32_t* y,
                                                                 uint32_t outs)
{
#if defined(__mips__)
    fa_hbs_down7(h, x, y, outs);
#else
    const int c = int(kSplitHalf);
    for (uint32_t o = 0; o < outs; o++, x += 4, y += 2) {
        int64_t acc = int64_t(x[2 * c]) * (int64_t(1) << 30);
        for (int j = 0; j <= kSplitK; j++)
            acc += int64_t(h[j]) * (x[2 * (c - 1 - 2 * j)] + x[2 * (c + 1 + 2 * j)]);
        *y = int32_t((acc + (int64_t(1) << 30)) >> 31);
    }
#endif
}

__attribute__((section(".text.fa_eqs"))) static void split_up(const int32_t* h, const int32_t* q, int32_t* out,
                                                               uint32_t ins)
{
#if defined(__mips__)
    fa_hbs_up7(h, q, out, ins);
#else
    for (uint32_t i = 0; i < ins; i++, q += 2, out += 4) {
        int64_t acc = 0;
        for (int j = 0; j <= kSplitK; j++)
            acc += int64_t(h[j]) * (q[2 * (kSplitK + 1 + j)] + q[2 * (kSplitK - j)]);
        out[0] = int32_t((acc + (int64_t(1) << 29)) >> 30);
        out[2] = q[2 * (kSplitK + 1)];
    }
#endif
}

__attribute__((section(".text.fa_eqs"))) static void split_run(const EqSplit& sp, EqState& st, EqSplitState& ss,
                                                                int32_t* buf, uint32_t frames)
{
    while (frames) {
        uint32_t L = std::min(frames, kSplitChunk);
        int32_t* d = ss.din;
        memcpy(d, ss.hd, sizeof ss.hd);
        memcpy(d + 4 * kSplitHalf, buf, sizeof(int32_t) * 2 * L);
        uint32_t off = ss.t & 1, outs = (L + 1 - off) / 2;
        int32_t* v = ss.lv;
        split_down(sp.h, d + 2 * off, v, outs);
        split_down(sp.h, d + 2 * off + 1, v + 1, outs);
        memcpy(ss.hd, d + 2 * L, sizeof ss.hd);
        ss.t = (off + L) & 1;
        int32_t* e = ss.e;
        memcpy(e, v, sizeof(int32_t) * 2 * outs);
        if (outs)
            run_row<kEqAcc>(sp.low, ss.low, e, outs, 2);
        int32_t* q = ss.uin;
        memcpy(q, ss.hu, sizeof ss.hu);
        for (uint32_t i = 0; i < 2 * outs; i++)
            q[2 * kSplitHalf + i] = e[i] - v[i];
        memcpy(ss.uo, ss.uc, sizeof(int32_t) * 2 * ss.carry);
        int32_t* out = ss.uo + 2 * ss.carry;
        split_up(sp.h, q, out, outs);
        split_up(sp.h, q + 1, out + 1, outs);
        memcpy(ss.hu, q + 2 * outs, sizeof ss.hu);
        uint32_t made = ss.carry + 2 * outs;
        int32_t* tmp = ss.tmp;
        memcpy(tmp, ss.line, sizeof ss.line);
        memcpy(tmp + 2 * kSplitDelay, buf, sizeof(int32_t) * 2 * L);
        const int32_t* u = ss.uo;
        for (uint32_t i = 0; i < 2 * L; i++)
            buf[i] = clamp_sig(int64_t(tmp[i]) + u[i]);
        memcpy(ss.line, tmp + 2 * L, sizeof ss.line);
        ss.carry = made - L;
        memcpy(ss.uc, u + 2 * L, sizeof(int32_t) * 2 * ss.carry);
        if (sp.high.count)
            run_row<kEqAcc>(sp.high, st, buf, L, 2);
        buf += 2 * L;
        frames -= L;
    }
}

void eq_reset(EqSplitState& st)
{
    eq_reset(st.low);
    memset(st.line, 0, sizeof st.line);
    memset(st.bytes, 0, sizeof st.bytes);
    eq_split_start(st);
}

__attribute__((section(".text.fa_eqs"))) void eq_split_start(EqSplitState& st)
{
    memset(st.hd, 0, sizeof st.hd);
    memset(st.hu, 0, sizeof st.hu);
    memset(st.uc, 0, sizeof st.uc);
    st.t = 0;
    st.carry = 0;
}

__attribute__((section(".text.fa_eqs"))) bool eq_split_rate(uint32_t rate)
{
    return fd::board::kPcmRateMax >= 352800 && (rate == 352800 || rate == 384000);
}

__attribute__((section(".text.fa_eqs"))) uint32_t eq_split_bit(uint32_t rate)
{
    return !eq_split_rate(rate) ? 0 : rate == 352800 ? 1 : 2;
}

__attribute__((section(".text.fa_eqs"))) const EqSplit* eq_split(const EqRateRow& row, uint32_t channels)
{
    return channels == 2 ? row.split : nullptr;
}

__attribute__((section(".text.fa_eqs"))) int32_t eq_preamp(const EqRateRow& row, uint32_t channels)
{
    const EqSplit* sp = eq_split(row, channels);
    return sp ? sp->preamp_q : row.preamp_q;
}

void eq_run(const EqRateRow& row, EqState& st, EqSplitState* ss, int32_t* buf, uint32_t frames, uint32_t channels,
            int32_t pre)
{
    const EqSplit* sp = eq_split(row, channels);
    if (pre != kUnityGain && (sp || kEqAcc == EqAcc::One || channels != 2 || !row.count)) {
        gain_run(pre, buf, frames * channels);
        pre = kUnityGain;
    }
    if (sp) {
        split_run(*sp, st, *ss, buf, frames);
        return;
    }
    run_row<kEqAcc>(row, st, buf, frames, channels, pre);
}

void gain_run(int32_t gain_q, int32_t* buf, uint32_t samples)
{
    for (uint32_t i = 0; i < samples; i++)
        buf[i] = clamp_sig((int64_t(buf[i]) * gain_q) >> kCoefFrac);
}

void gain_ramp(int32_t from_q, int32_t to_q, int32_t* buf, uint32_t frames, uint32_t channels)
{
    if (!frames)
        return;
    int64_t step = ((int64_t(to_q) - from_q) * 65536) / int64_t(frames), acc = int64_t(from_q) * 65536;
    for (uint32_t f = 0; f < frames; f++) {
        acc += step;
        int64_t g = f + 1 == frames ? to_q : acc >> 16;
        for (uint32_t ch = 0; ch < channels; ch++, buf++)
            *buf = clamp_sig((int64_t(*buf) * g) >> kCoefFrac);
    }
}

void gain_ramp(const int32_t (&from_q)[2], const int32_t (&to_q)[2], int32_t* buf, uint32_t frames)
{
    if (!frames)
        return;
    int64_t step[2], acc[2];
    for (int c = 0; c < 2; c++) {
        step[c] = ((int64_t(to_q[c]) - from_q[c]) * 65536) / int64_t(frames);
        acc[c] = int64_t(from_q[c]) * 65536;
    }
    for (uint32_t f = 0; f < frames; f++)
        for (int c = 0; c < 2; c++, buf++) {
            acc[c] += step[c];
            int64_t g = f + 1 == frames ? to_q[c] : acc[c] >> 16;
            *buf = clamp_sig((int64_t(*buf) * g) >> kCoefFrac);
        }
}

}
