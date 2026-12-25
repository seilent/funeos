#include "uni.h"

#include <iterator>

#include "unitab.h"
#include "util.h"

namespace fd {

namespace {

using U = std::u32string;

constexpr char32_t kSBase = 0xAC00, kLBase = 0x1100, kVBase = 0x1161, kTBase = 0x11A7;
constexpr uint32_t kLCount = 19, kVCount = 21, kTCount = 28, kNCount = kVCount * kTCount, kSCount = kLCount * kNCount;

uint8_t ccc(char32_t c) { return c < 0x300 ? 0 : kUniCccVal[uni_run(kUniCccAt, c)]; }

void decompose(char32_t c, bool compat, U& out)
{
    if (!compat && c < 0xC0) {
        out += c;
        return;
    }
    if (c >= kSBase && c < kSBase + kSCount) {
        uint32_t s = c - kSBase;
        out += (char32_t)(kLBase + s / kNCount);
        out += (char32_t)(kVBase + s % kNCount / kTCount);
        if (s % kTCount)
            out += (char32_t)(kTBase + s % kTCount);
        return;
    }
    const uint32_t* cps = compat ? kUniKdCp : kUniCdCp;
    size_t n = compat ? std::size(kUniKdCp) : std::size(kUniCdCp);
    const uint32_t* f = std::lower_bound(cps, cps + n, (uint32_t)c);
    if (f == cps + n || *f != c) {
        out += c;
        return;
    }
    size_t i = (size_t)(f - cps);
    uint32_t at = compat ? (uint32_t)kUniKdAt[i] : (uint32_t)kUniCdAt[i];
    uint32_t len = compat ? kUniKdLen[i] : kUniCdLen[i];
    const char* p = (const char*)kUniPool + at;
    const char* end = p + len;
    while (p < end)
        out += (char32_t)utf8_next(p, end);
}

char32_t composite(char32_t a, char32_t b)
{
    if (b < 0x300)
        return 0;
    if (a >= kLBase && a < kLBase + kLCount && b >= kVBase && b < kVBase + kVCount)
        return kSBase + ((a - kLBase) * kVCount + (b - kVBase)) * kTCount;
    if (a >= kSBase && a < kSBase + kSCount && (a - kSBase) % kTCount == 0 && b > kTBase && b < kTBase + kTCount)
        return a + (b - kTBase);
    size_t lo = 0, hi = std::size(kUniCompA);
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (kUniCompA[mid] < a || (kUniCompA[mid] == a && kUniCompB[mid] < b))
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < std::size(kUniCompA) && kUniCompA[lo] == a && kUniCompB[lo] == b ? (char32_t)kUniCompC[lo] : 0;
}

U normalize(const U& s, bool compat)
{
    U d;
    d.reserve(s.size());
    for (char32_t c : s)
        decompose(c, compat, d);
    for (size_t i = 0; i < d.size();) {
        if (!ccc(d[i])) {
            i++;
            continue;
        }
        size_t j = i;
        while (j < d.size() && ccc(d[j]))
            j++;
        std::stable_sort(d.begin() + (std::ptrdiff_t)i, d.begin() + (std::ptrdiff_t)j,
                         [](char32_t a, char32_t b) { return ccc(a) < ccc(b); });
        i = j;
    }
    if (d.empty())
        return d;
    size_t st = 0, at = 1;
    char32_t sc = d[0];
    int last = ccc(sc) ? 256 : 0;
    for (size_t i = 1; i < d.size(); i++) {
        char32_t c = d[i];
        int k = ccc(c);
        char32_t m = composite(sc, c);
        if (m && (last < k || last == 0)) {
            d[st] = sc = m;
        } else {
            if (!k) {
                st = at;
                sc = c;
            }
            last = k;
            d[at++] = c;
        }
    }
    d.resize(at);
    return d;
}

bool settled(char32_t c)
{
    if (c < 0x80)
        return c < 'A' || c > 'Z';
    if ((c >= 0x302A && c <= 0x302F) || c == 0x3099 || c == 0x309A)
        return false;
    return (c >= 0xDF && c <= 0xFF) || (c >= 0x430 && c <= 0x45F) || (c >= 0x3001 && c <= 0x9FFF) ||
           (c >= kSBase && c < kSBase + kSCount);
}

}

std::u32string uni_cps(const std::string& s)
{
    U out;
    const char* p = s.data();
    const char* end = p + s.size();
    while (p < end)
        out += (char32_t)utf8_next(p, end);
    return out;
}

std::string uni_utf8(const std::u32string& s)
{
    std::string out;
    for (char32_t c : s)
        utf8_put(out, c);
    return out;
}

std::u32string uni_nfkc(const std::u32string& s) { return normalize(s, true); }

std::u32string uni_nfc(const std::u32string& s) { return normalize(s, false); }

char32_t uni_low(char32_t c)
{
    const uint32_t* f = std::upper_bound(std::begin(kUniLowFirst), std::end(kUniLowFirst), (uint32_t)c);
    if (f == std::begin(kUniLowFirst))
        return c;
    size_t i = (size_t)(f - std::begin(kUniLowFirst)) - 1;
    if (c > kUniLowLast[i] || (c - kUniLowFirst[i]) % kUniLowStep[i])
        return c;
    return (char32_t)((int64_t)c + kUniLowDelta[i]);
}

std::string uni_name(const std::string& s)
{
    U u = uni_cps(s);
    if (std::all_of(u.begin(), u.end(), settled))
        return s;
    std::string out;
    for (char32_t c : uni_nfc(u)) {
        if (c == kUniLowSpecial)
            for (uint32_t x : kUniLowSpecialTo)
                utf8_put(out, x);
        else
            utf8_put(out, c == 0x3A3 || c == 0x3C2 ? 0x3C3 : (uint32_t)uni_low(c));
    }
    return out;
}

}
