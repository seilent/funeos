#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

#include "rscratch.h"

namespace fd {

enum class Dir : uint8_t { Auto, Ltr, Rtl };

constexpr size_t kBidiParaMax = 1024;
inline constexpr std::pair<uint32_t, uint32_t> kDevaRange{0x0900, 0x097F}, kThaiRange{0x0E00, 0x0E7F},
    kLaoRange{0x0E80, 0x0EFF};
constexpr size_t kBidiRun = (4 * sizeof(void*) + 20 + sizeof(void*) - 1) & ~(sizeof(void*) - 1);
constexpr size_t kBidiStack = raster_block(4 * kBidiParaMax) + (2 * kBidiParaMax + 5) * raster_block(kBidiRun);

template <class T> struct Items {
    T* p = nullptr;
    size_t n = 0;
    T* begin() const { return p; }
    T* end() const { return p + n; }
    T* data() const { return p; }
    size_t size() const { return n; }
    bool empty() const { return n == 0; }
    T& operator[](size_t i) const { return p[i]; }
};

struct BidiPara {
    Items<const uint32_t> cp, at, type;
    Items<const int8_t> level;
    uint8_t base = 0;
};

struct BidiRun {
    uint32_t b = 0, e = 0;
    uint8_t level = 0;
};

constexpr bool in_range(uint32_t c, const std::pair<uint32_t, uint32_t>& r) { return c >= r.first && c <= r.second; }

constexpr bool shaped_cp(uint32_t c)
{
    return c >= kDevaRange.first && c <= kLaoRange.second && (c <= kDevaRange.second || c >= kThaiRange.first);
}

constexpr uint32_t thai_of(uint32_t c) { return in_range(c, kLaoRange) ? c - 0x80 : c; }

constexpr bool thai_lead(uint32_t c) { return thai_of(c) >= 0x0E40 && thai_of(c) <= 0x0E44; }

constexpr bool thai_tail(uint32_t c)
{
    c = thai_of(c);
    return c == 0x0E30 || c == 0x0E32 || c == 0x0E33 || c == 0x0E3D || c == 0x0E45;
}

constexpr bool deva_sign(uint32_t c)
{
    return (c >= 0x0900 && c <= 0x0903) || (c >= 0x093A && c <= 0x094F && c != 0x093D) ||
           (c >= 0x0951 && c <= 0x0957) || c == 0x0962 || c == 0x0963;
}

constexpr bool deva_letter(uint32_t c)
{
    return (c >= 0x0904 && c <= 0x0939) || (c >= 0x0958 && c <= 0x0961) || (c >= 0x0972 && c <= 0x097F);
}

constexpr bool deva_tied(uint32_t prev, uint32_t c)
{
    if (c == 0x200C || c == 0x200D)
        return in_range(prev, kDevaRange);
    return deva_sign(c) || ((prev == 0x094D || prev == 0x200D) && deva_letter(c));
}

uint32_t cp_before(std::string_view s, size_t b);
bool thai_held(std::string_view s, size_t p, uint32_t c);
bool thai_tied(std::string_view s, size_t p, uint32_t c);
uint32_t bidi_first_strong(std::string_view s, Dir& d);
uint32_t bidi_first_rtl(std::string_view s);
bool bidi_ignorable(uint32_t cp);
bool bidi_mark(uint32_t cp);
bool bidi_plain(std::string_view s, Dir base);
size_t bidi_count(std::string_view s);
std::string_view bidi_head(std::string_view s);
std::vector<std::string_view> bidi_pieces(std::string_view s);
bool bidi_para(std::string_view s, Dir base, uint32_t* cp, uint32_t* at, uint32_t* type, int8_t* level, uint8_t& par);
void bidi_runs(const BidiPara& p, size_t b, size_t e, std::vector<BidiRun>& out, std::vector<int8_t>& lv,
               std::vector<int>& map);

}
