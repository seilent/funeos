#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <vector>
#include "resample.h"

namespace fa {

enum FilterValue : int { FilterDefault, FilterFast, FilterFastPhase, FilterSlow, FilterSlowPhase, FilterNos };

constexpr int kFilterRows = FilterNos;
constexpr double kFilterPi = 3.14159265358979323846;

inline double filter_i0(double x)
{
    double sum = 1, t = 1;
    for (int k = 1; k < 64; k++) {
        double q = x / (2 * k);
        t *= q * q;
        sum += t;
    }
    return sum;
}

inline void filter_fft(std::vector<double>& re, std::vector<double>& im)
{
    const size_t n = re.size();
    for (size_t i = 1, j = 0; i < n; i++) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (size_t len = 2; len <= n; len *= 2) {
        for (size_t k = 0; k < len / 2; k++) {
            const double a = -2 * kFilterPi * double(k) / double(len), c = std::cos(a), s = std::sin(a);
            for (size_t i = k; i < n; i += len) {
                const size_t j = i + len / 2;
                const double xr = re[j] * c - im[j] * s, xi = re[j] * s + im[j] * c;
                re[j] = re[i] - xr;
                im[j] = im[i] - xi;
                re[i] += xr;
                im[i] += xi;
            }
        }
    }
}

inline void filter_least_phase(std::vector<double>& h)
{
    constexpr size_t kPoints = 4096;
    constexpr double kFloor = 1e-6;
    std::vector<double> re(kPoints, 0.0), im(kPoints, 0.0);
    double sum = 0;
    for (double v : h)
        sum += v;
    for (size_t i = 0; i < h.size(); i++)
        re[i] = h[i] / sum;
    filter_fft(re, im);
    for (size_t i = 0; i < kPoints; i++) {
        re[i] = std::log(std::max(kFloor, std::sqrt(re[i] * re[i] + im[i] * im[i])));
        im[i] = 0;
    }
    filter_fft(re, im);
    for (size_t i = 0; i < kPoints; i++) {
        const double w = i == 0 || i == kPoints / 2 ? 1 : i < kPoints / 2 ? 2 : 0;
        re[i] = re[i] * w / double(kPoints);
        im[i] = 0;
    }
    filter_fft(re, im);
    for (size_t i = 0; i < kPoints; i++) {
        const double g = std::exp(re[i]), a = im[i];
        re[i] = g * std::cos(a);
        im[i] = -g * std::sin(a);
    }
    filter_fft(re, im);
    for (size_t i = 0; i < h.size(); i++)
        h[i] = re[i] / double(kPoints);
}

constexpr int filter_taps(int value)
{
    if (value == FilterNos)
        return 1;
    return value == FilterSlow || value == FilterSlowPhase ? int(kFilterTaps) / 4 : int(kFilterTaps);
}

inline void design_filter(int value, FilterRow& r)
{
    if (value == FilterNos) {
        r.ahead = 0;
        r.taps = 1;
        return;
    }
    const bool slow = value == FilterSlow || value == FilterSlowPhase;
    const bool least = value == FilterFastPhase || value == FilterSlowPhase;
    const int t = filter_taps(value), mid = t / 2 - 1;
    const double fc = ((slow ? 15000.0 : 20000.0) + 22050.0) / 88200.0, beta = 0.1102 * ((slow ? 80.0 : 92.0) - 8.7);
    std::vector<double> h(size_t(2 * t), 0.0), row(size_t(t), 0.0);
    for (int i = 0; i < 2 * t - 1; i++) {
        const double u = double(i - (t - 1)), w = u / t, x = kFilterPi * fc * u;
        h[size_t(i)] = (i == t - 1 ? 1.0 : std::sin(x) / x) * filter_i0(beta * std::sqrt(1 - w * w));
    }
    if (least)
        filter_least_phase(h);
    for (int p = 0; p < 2; p++) {
        double sum = 0;
        for (int k = 0; k < t; k++) {
            const int i = least ? 2 * (t - 1 - k) + p : 2 * (mid - k) + p + t - 1;
            row[size_t(k)] = i >= 0 ? h[size_t(i)] : 0;
            sum += row[size_t(k)];
        }
        int32_t* c = r.coef + p * t;
        int64_t rest = int64_t(1) << 30;
        int peak = 0;
        for (int k = 0; k < t; k++) {
            c[k] = int32_t(std::lround(row[size_t(k)] / sum * double(1 << 30)));
            rest -= c[k];
            if (std::abs(c[k]) > std::abs(c[peak]))
                peak = k;
        }
        if (least) {
            c[peak] += int32_t(rest);
        } else if (p) {
            c[mid] += int32_t(rest / 2);
            c[mid + 1] += int32_t(rest / 2);
        } else {
            c[mid] += int32_t(rest);
        }
    }
    r.ahead = least ? 0 : uint32_t(t / 2);
    r.taps = uint32_t(t);
}

}
