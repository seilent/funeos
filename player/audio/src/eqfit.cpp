#include "eq.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace fa {

const double kGraphicFreqs[kGraphicPoints] = {
    20,    21,    22,    23,    24,    26,    27,    29,    30,    32,    34,    36,    38,    40,    43,    45,
    48,    50,    53,    56,    59,    63,    66,    70,    74,    78,    83,    87,    92,    97,    103,   109,
    115,   121,   128,   136,   143,   151,   160,   169,   178,   188,   199,   210,   222,   235,   248,   262,
    277,   292,   309,   326,   345,   364,   385,   406,   429,   453,   479,   506,   534,   565,   596,   630,
    665,   703,   743,   784,   829,   875,   924,   977,   1032,  1090,  1151,  1216,  1284,  1357,  1433,  1514,
    1599,  1689,  1784,  1885,  1991,  2103,  2221,  2347,  2479,  2618,  2766,  2921,  3086,  3260,  3443,  3637,
    3842,  4058,  4287,  4528,  4783,  5052,  5337,  5637,  5955,  6290,  6644,  7018,  7414,  7831,  8272,  8738,
    9230,  9749,  10298, 10878, 11490, 12137, 12821, 13543, 14305, 15110, 15961, 16860, 17809, 18812, 19871};

namespace {

constexpr int kFitBands = 10, kParams = 3 * kFitBands, kPts = 2 * kGraphicPoints, kTrials = 4;
constexpr double kFitRates[2] = {44100.0, 96000.0};

bool num(const char*& p, double& v)
{
    while (*p == ' ' || *p == '\t')
        p++;
    char* e = nullptr;
    v = strtod(p, &e);
    if (e == p || !std::isfinite(v))
        return false;
    p = e;
    return true;
}

bool starts(const std::string& s, const char* word)
{
    size_t n = strlen(word);
    if (s.size() < n)
        return false;
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)s[i]) != tolower((unsigned char)word[i]))
            return false;
    return true;
}

bool parse_points(const char* p, std::vector<double>& freqs, std::vector<double>& gains, std::vector<std::string>* log)
{
    bool clamped = false;
    int dropped = 0;
    double last = -1;
    for (;;) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        double f, g;
        if (!num(p, f) || !num(p, g))
            return false;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == ';')
            p++;
        else if (*p)
            return false;
        if (f <= last)
            return false;
        last = f;
        if (f < 20 || f > 20000) {
            dropped++;
            continue;
        }
        double c = std::min(12.0, std::max(-24.0, g));
        if (c != g && !clamped) {
            clamped = true;
            if (log) {
                char b[96];
                snprintf(b, sizeof b, "gain %g clamped to %g", g, c);
                log->push_back(b);
            }
        }
        freqs.push_back(f);
        gains.push_back(c);
    }
    if (dropped && log) {
        char b[64];
        snprintf(b, sizeof b, "%d points outside 20 to 20000 Hz dropped", dropped);
        log->push_back(b);
    }
    return true;
}

double mono_s()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

struct Fit {
    double cr[kPts], ci[kPts], c2r[kPts], c2i[kPts], tgt[kPts];
    BandType types[kFitBands];
    double x[kParams];
    double pw[kFitBands][kPts];
    double J[kParams][kPts];
    double A[kParams][kParams], M[kParams][kParams + 1], trial[kFitBands][kPts];
    double lam = 1e-2, cost = 0;
    long evals = 0;

    EqBand unpack(const double* v, int b) const
    {
        EqBand e;
        e.type = types[b];
        e.freq = clampd(exp(clampd(v[3 * b], 2.9, 10.0)), 20, 20000);
        e.gain = clampd(v[3 * b + 1], -24, 12);
        e.q = clampd(exp(clampd(v[3 * b + 2], -2.4, 2.4)), 0.1, 10);
        return e;
    }

    void band_power(const double* v, int b, double* out)
    {
        evals++;
        EqBand e = unpack(v, b);
        for (int h = 0; h < 2; h++) {
            BiquadCoef c;
            double* o = out + h * kGraphicPoints;
            if (!design_biquad(e, kFitRates[h], c)) {
                for (int p = 0; p < kGraphicPoints; p++)
                    o[p] = 1;
                continue;
            }
            for (int p = 0; p < kGraphicPoints; p++) {
                int k = h * kGraphicPoints + p;
                double nr = c.b0 + c.b1 * cr[k] + c.b2 * c2r[k], ni = c.b1 * ci[k] + c.b2 * c2i[k];
                double dr = 1 + c.a1 * cr[k] + c.a2 * c2r[k], di = c.a1 * ci[k] + c.a2 * c2i[k];
                o[p] = (nr * nr + ni * ni) / (dr * dr + di * di);
            }
        }
    }

    void response(const double (*bp)[kPts], int moved, const double* mp, double* db) const
    {
        for (int p = 0; p < kPts; p++) {
            double m = 1;
            for (int b = 0; b < kFitBands; b++)
                m *= b == moved ? mp[p] : bp[b][p];
            db[p] = 10 * log10(m);
        }
    }

    static void centre(double* v)
    {
        double m = 0;
        for (int p = 0; p < kPts; p++)
            m += v[p];
        m /= kPts;
        for (int p = 0; p < kPts; p++)
            v[p] -= m;
    }

    double cost_of(const double* resp) const
    {
        double r[kPts];
        for (int p = 0; p < kPts; p++)
            r[p] = resp[p] - tgt[p];
        centre(r);
        double c = 0;
        for (int p = 0; p < kPts; p++)
            c += r[p] * r[p];
        return c;
    }

    void cascade(const double* v, double (*bp)[kPts], double* resp)
    {
        for (int b = 0; b < kFitBands; b++)
            band_power(v, b, bp[b]);
        response(bp, -1, nullptr, resp);
    }

    static bool solve(double (*m)[kParams + 1], double* out)
    {
        for (int k = 0; k < kParams; k++) {
            int piv = k;
            for (int i = k + 1; i < kParams; i++)
                if (fabs(m[i][k]) > fabs(m[piv][k]))
                    piv = i;
            if (m[piv][k] == 0)
                return false;
            if (piv != k)
                for (int j = 0; j <= kParams; j++)
                    std::swap(m[k][j], m[piv][j]);
            for (int i = k + 1; i < kParams; i++) {
                double f = m[i][k] / m[k][k];
                for (int j = k; j <= kParams; j++)
                    m[i][j] -= f * m[k][j];
            }
        }
        for (int i = kParams - 1; i >= 0; i--) {
            double s = m[i][kParams];
            for (int j = i + 1; j < kParams; j++)
                s -= m[i][j] * out[j];
            out[i] = s / m[i][i];
        }
        return true;
    }

    void seed(const double* half)
    {
        double sorted[kGraphicPoints];
        std::copy(half, half + kGraphicPoints, sorted);
        std::sort(sorted, sorted + kGraphicPoints);
        double med = sorted[kGraphicPoints / 2];
        for (int p = 0; p < kPts; p++)
            tgt[p] = half[p % kGraphicPoints] - med;
        auto at = [&](double f0) {
            double lf = log(f0);
            for (int k = 1; k < kGraphicPoints; k++)
                if (lf <= log(kGraphicFreqs[k])) {
                    double a = log(kGraphicFreqs[k - 1]), b = log(kGraphicFreqs[k]);
                    return tgt[k - 1] + (tgt[k] - tgt[k - 1]) * (lf - a) / (b - a);
                }
            return tgt[kGraphicPoints - 1];
        };
        types[0] = BandType::LowShelf;
        x[0] = log(105.0), x[1] = at(60), x[2] = log(0.7);
        types[1] = BandType::HighShelf;
        x[3] = log(10000.0), x[4] = at(14000), x[5] = log(0.7);
        for (int b = 2; b < kFitBands; b++) {
            types[b] = BandType::Off;
            x[3 * b] = log(1000.0), x[3 * b + 1] = 0, x[3 * b + 2] = log(1.4);
        }
        double resp[kPts];
        for (int b = 2; b < kFitBands; b++) {
            cascade(x, pw, resp);
            int best = 0;
            double bv = -1;
            for (int k = 0; k < kGraphicPoints; k++)
                if (fabs(tgt[k] - resp[k]) > bv)
                    bv = fabs(tgt[k] - resp[k]), best = k;
            types[b] = BandType::Peak;
            x[3 * b] = log(kGraphicFreqs[best]), x[3 * b + 1] = tgt[best] - resp[best];
        }
        cascade(x, pw, resp);
        cost = cost_of(resp);
    }

    bool iterate(int& trials)
    {
        double base[kPts], tmp[kPts], resp[kPts], r[kPts];
        response(pw, -1, nullptr, base);
        for (int p = 0; p < kPts; p++)
            r[p] = base[p] - tgt[p];
        centre(r);
        for (int i = 0; i < kParams; i++) {
            double d[kParams];
            std::copy(x, x + kParams, d);
            d[i] += 1e-4;
            int b = i / 3;
            band_power(d, b, tmp);
            response(pw, b, tmp, resp);
            for (int p = 0; p < kPts; p++)
                J[i][p] = (resp[p] - base[p]) / 1e-4;
            centre(J[i]);
        }
        double g[kParams];
        for (int i = 0; i < kParams; i++) {
            for (int j = i; j < kParams; j++) {
                double s = 0;
                for (int p = 0; p < kPts; p++)
                    s += J[i][p] * J[j][p];
                A[i][j] = A[j][i] = s;
            }
            double s = 0;
            for (int p = 0; p < kPts; p++)
                s += J[i][p] * r[p];
            g[i] = -s;
        }
        trials = 0;
        double step[kParams] = {};
        for (int k = 0; k < kTrials; k++) {
            double xn[kParams];
            for (int i = 0; i < kParams; i++) {
                std::copy(A[i], A[i] + kParams, M[i]);
                M[i][i] += lam * (A[i][i] + 1e-9);
                M[i][kParams] = g[i];
            }
            trials++;
            if (!solve(M, step))
                return false;
            for (int i = 0; i < kParams; i++)
                xn[i] = x[i] + step[i];
            for (int b = 0; b < kFitBands; b++) {
                EqBand e = unpack(xn, b);
                xn[3 * b] = log(e.freq);
                xn[3 * b + 1] = e.gain;
                xn[3 * b + 2] = log(e.q);
            }
            cascade(xn, trial, resp);
            double cn = cost_of(resp);
            if (cn < cost) {
                std::copy(xn, xn + kParams, x);
                std::copy(&trial[0][0], &trial[0][0] + kFitBands * kPts, &pw[0][0]);
                cost = cn;
                lam = std::max(lam / 3, 1e-7);
                break;
            }
            lam *= 4;
        }
        double big = 0;
        for (double s : step)
            big = std::max(big, fabs(s));
        return lam <= 1e8 && big >= 1e-6;
    }
};

}

bool parse_graphiceq(const std::string& text, std::vector<double>& freqs, std::vector<double>& gains,
                     std::vector<std::string>* log)
{
    freqs.clear();
    gains.clear();
    size_t pos = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    bool seen = false, preamp = false;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos)
            nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        while (!line.empty() && isspace((unsigned char)line.back()))
            line.pop_back();
        size_t lead = 0;
        while (lead < line.size() && isspace((unsigned char)line[lead]))
            lead++;
        line.erase(0, lead);
        if (line.empty())
            continue;
        if (!seen && !preamp && starts(line, "preamp:")) {
            preamp = true;
            continue;
        }
        if (seen || !starts(line, "graphiceq:"))
            return false;
        seen = true;
        if (!parse_points(line.c_str() + 10, freqs, gains, log))
            return false;
    }
    if (!seen || freqs.size() < kGraphicMinPoints || freqs.size() > kGraphicMaxPoints) {
        if (log && seen)
            log->push_back(std::to_string(freqs.size()) + " points, 31 to 1024 needed");
        return false;
    }
    return true;
}

void eq_response(const EqProfile& p, double rate, const double* freqs, int n, double* db)
{
    const double pi = 3.14159265358979323846;
    for (int i = 0; i < n; i++)
        db[i] = 0;
    for (const EqBand& b : p.bands) {
        BiquadCoef c;
        if (!design_biquad(b, rate, c))
            continue;
        for (int i = 0; i < n; i++) {
            double w = 2 * pi * freqs[i] / rate;
            double cr = cos(w), ci = -sin(w), c2r = cos(2 * w), c2i = -sin(2 * w);
            double nr = c.b0 + c.b1 * cr + c.b2 * c2r, ni = c.b1 * ci + c.b2 * c2i;
            double dr = 1 + c.a1 * cr + c.a2 * c2r, di = c.a1 * ci + c.a2 * c2i;
            db[i] += 10 * log10((nr * nr + ni * ni) / (dr * dr + di * di));
        }
    }
}

EqFitEnd fit_graphiceq(const std::vector<double>& freqs, const std::vector<double>& gains, EqProfile& out,
                       const EqFitOptions& opt, EqFitStats* stats)
{
    const double pi = 3.14159265358979323846;
    double t0 = mono_s();
    std::vector<Fit> heap(1);
    Fit& f = heap[0];
    double half[kGraphicPoints];
    size_t n = std::min(freqs.size(), gains.size());
    for (int k = 0; k < kGraphicPoints; k++) {
        double f0 = kGraphicFreqs[k];
        size_t j = 0;
        while (j < n && freqs[j] < f0)
            j++;
        if (n == 0)
            half[k] = 0;
        else if (j < n && freqs[j] == f0)
            half[k] = gains[j];
        else if (j == 0)
            half[k] = gains[0];
        else if (j == n)
            half[k] = gains[n - 1];
        else {
            double a = log(freqs[j - 1]), b = log(freqs[j]);
            half[k] = gains[j - 1] + (gains[j] - gains[j - 1]) * (log(f0) - a) / (b - a);
        }
    }
    for (int h = 0; h < 2; h++)
        for (int p = 0; p < kGraphicPoints; p++) {
            int k = h * kGraphicPoints + p;
            double w = 2 * pi * kGraphicFreqs[p] / kFitRates[h];
            f.cr[k] = cos(w), f.ci[k] = -sin(w), f.c2r[k] = cos(2 * w), f.c2i[k] = -sin(2 * w);
        }
    f.seed(half);
    EqFitStats st;
    st.points = kPts;
    for (;;) {
        if (opt.cancel && opt.cancel->load()) {
            if (stats)
                *stats = st;
            return EqFitEnd::Cancelled;
        }
        if (st.iterations >= opt.max_iters)
            break;
        int trials = 0;
        bool more = f.iterate(trials);
        st.iterations++;
        st.trials += trials;
        st.max_trials = std::max(st.max_trials, trials);
        if (opt.on_iteration)
            opt.on_iteration(st.iterations);
        if (!more || (mono_s() - t0) * 1000 >= opt.budget_ms)
            break;
    }
    if (opt.cancel && opt.cancel->load()) {
        if (stats)
            *stats = st;
        return EqFitEnd::Cancelled;
    }
    out = EqProfile{};
    for (int b = 0; b < kFitBands; b++) {
        EqBand e = f.unpack(f.x, b);
        e.freq = clampd(std::round(e.freq), 20, 20000);
        e.gain = clampd(std::round(e.gain * 10) / 10, -24, 12);
        e.q = clampd(std::round(e.q * 100) / 100, 0.1, 10);
        out.bands[b] = e;
    }
    std::stable_sort(out.bands, out.bands + kFitBands, [](const EqBand& a, const EqBand& b) { return a.freq < b.freq; });
    out.count = kFitBands;
    st.evals = f.evals;
    st.rms = sqrt(f.cost / kPts);
    double peak = eq_boost_peak(out);
    double pre = peak > 0 ? -std::ceil((peak + 0.05) * 10) / 10 : 0;
    st.boost = peak;
    if (stats)
        *stats = st;
    if (pre < -24)
        return EqFitEnd::Boost;
    out.preamp = pre;
    return EqFitEnd::Done;
}

}
