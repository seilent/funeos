#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>
#include "eq.h"

namespace {

const double kMu = 21.5, kEx = 1.3, kKg1 = 1180, kKp = 84, kKvb = 300;
const double kUb = 250, kRa = 100e3, kRs = 33e3, kKgc = 2000, kRk = 1500;
const double kInter = 0.08, kPi = 3.14159265358979323846;
const double kH1 = 1.0 / 64, kH2 = 0.25;
const int kN1 = 36 * 64 + 1, kN2 = 1601;

double ip(double vg, double vp)
{
    double e1 = vp / kKp * log1p(exp(kKp * (1 / kMu + vg / sqrt(kKvb + vp * vp))));
    return e1 > 0 ? pow(e1, kEx) / kKg1 : 0;
}

double plate(double vg)
{
    double a = 0, b = kUb;
    for (int i = 0; i < 60; i++) {
        double m = (a + b) / 2;
        if (kUb - kRa * ip(vg, m) > m)
            a = m;
        else
            b = m;
    }
    return (a + b) / 2;
}

double grid(double vin)
{
    if (vin <= 0)
        return vin;
    double a = 0, b = vin;
    for (int i = 0; i < 60; i++) {
        double m = (a + b) / 2;
        if (m + kRs * pow(m, 1.5) / kKgc / 1e3 < vin)
            a = m;
        else
            b = m;
    }
    return (a + b) / 2;
}

double vp_of(double u)
{
    return plate(grid(u));
}

double vk_solve()
{
    double lo = 0, hi = 10;
    for (int i = 0; i < 80; i++) {
        double m = (lo + hi) / 2;
        if (kRk / kRa * (kUb - vp_of(-m)) > m)
            lo = m;
        else
            hi = m;
    }
    return (lo + hi) / 2;
}

bool fits(long long v)
{
    return v > -2147483648ll && v < 2147483648ll;
}

bool pairs(const char* name, const std::vector<double>& p, int i0, double scale, std::vector<int32_t>& t)
{
    long long lo = 0, hi = 0;
    for (size_t i = 0; i + 1 < p.size(); i++) {
        long long a = llround((p[i] - p[i0]) * scale), b = llround((p[i + 1] - p[i0]) * scale);
        if (!fits(a) || !fits(b) || !fits(2 * (b - a))) {
            fprintf(stderr, "tubegen: %s node %zu does not fit int32: %lld, step %lld\n", name, i, a, 2 * (b - a));
            return false;
        }
        lo = std::min(lo, std::min(a, b));
        hi = std::max(hi, std::max(a, b));
        t.push_back(int32_t(a));
        t.push_back(int32_t(2 * (b - a)));
    }
    if (!fits(hi - lo)) {
        fprintf(stderr, "tubegen: %s span %lld does not fit int32\n", name, hi - lo);
        return false;
    }
    return true;
}

void fnv(uint64_t& h, const std::vector<int32_t>& t)
{
    for (int32_t v : t)
        for (int b = 0; b < 4; b++) {
            h ^= (uint32_t(v) >> (8 * b)) & 0xff;
            h *= 0x100000001b3ull;
        }
}

void table(const char* name, const char* size, const std::vector<int32_t>& t)
{
    printf("constexpr int32_t %s[%s] = {", name, size);
    for (size_t i = 0; i < t.size(); i++)
        printf("%s%" PRId32 ",", i % 8 ? " " : "\n    ", t[i]);
    printf("\n};\n");
}

template <typename T>
void rates(const char* type, const char* name, T (*f)(uint32_t))
{
    printf("constexpr %s %s[kEqRates] = {", type, name);
    for (int r = 0; r < fa::kEqRates; r++)
        printf("%s%lld", r ? ", " : "", (long long)f(fa::kEqRateList[r]));
    printf("};\n");
}

}

int main()
{
    double vk0 = vk_solve(), vp0 = vp_of(-vk0);
    int i0 = int(lround((30 - vk0) / kH1));
    double lo1 = -vk0 - i0 * kH1;
    std::vector<double> p1(kN1 + 1);
    for (int i = 0; i <= kN1; i++)
        p1[i] = vp_of(lo1 + kH1 * i);
    double s1 = (p1[i0 + 1] - p1[i0 - 1]) / (2 * kH1);
    int j0 = int(lround((14 + vk0) / kInter / kH2));
    std::vector<double> u2(kN2 + 1), p2(kN2 + 1);
    for (int j = 0; j <= kN2; j++) {
        u2[j] = -kInter * (j - j0) * kH2 - vk0;
        p2[j] = vp_of(u2[j]);
    }
    double s2 = (p2[j0 + 1] - p2[j0 - 1]) / (u2[j0 + 1] - u2[j0 - 1]);
    double makeup = -1 / (kInter * s1 * s2);
    std::vector<int32_t> t1, t2;
    if (!pairs("table 1", p1, i0, 1 << 22, t1) || !pairs("table 2", p2, j0, makeup * (1 << 27), t2))
        return 1;
    double c1 = -(kRk / kRa) * 4 * 4294967296.0;
    double c2 = -(kRk / kRa) / kInter / (makeup * (1 << 27)) * (1 << 22) * 4294967296.0;
    double k1 = 17179869184.0 / s1;
    if (std::fabs(c1) >= 2147483647.0 || std::fabs(c2) >= 2147483647.0 || std::fabs(k1) >= 2147483647.0) {
        fprintf(stderr, "tubegen: a constant does not fit int32: %.0f %.0f %.0f\n", c1, c2, k1);
        return 1;
    }
    uint64_t hash = 0xcbf29ce484222325ull;
    fnv(hash, t1);
    fnv(hash, t2);

    printf("#pragma once\n#include <cstdint>\n#include \"eq.h\"\n\nnamespace fa {\n\n");
    printf("constexpr double kTubeVk0 = %.17g;\n", vk0);
    printf("constexpr double kTubeVp0 = %.17g;\n", vp0);
    printf("constexpr double kTubeS1 = %.17g;\n", s1);
    printf("constexpr double kTubeS2 = %.17g;\n", s2);
    printf("constexpr double kTubeMakeup = %.17g;\n", makeup);
    printf("constexpr int kTubeN1 = %d;\nconstexpr int kTubeI0 = %d;\n", kN1, i0);
    printf("constexpr int kTubeN2 = %d;\nconstexpr int kTubeJ0 = %d;\n", kN2, j0);
    printf("constexpr int32_t kTubeC1 = %lld;\n", llround(c1));
    printf("constexpr int32_t kTubeC2 = %lld;\n", llround(c2));
    printf("constexpr int32_t kTubeK1 = %lld;\n", llround(k1));
    printf("constexpr uint64_t kTubeTableHash = 0x%016" PRIx64 "ull;\n", hash);
    rates<uint32_t>("uint32_t", "kTubeRates", [](uint32_t r) { return r; });
    rates<int>("uint8_t", "kTubeKc", [](uint32_t r) { return int(lround(log2(r * 0.022))); });
    rates<int>("uint8_t", "kTubeKd", [](uint32_t r) { return int(lround(log2(r / (2 * kPi * 3.5)))); });
    table("kTubeT1", "2 * kTubeN1", t1);
    table("kTubeT2", "2 * kTubeN2", t2);
    printf("\n}\n");
    return 0;
}
