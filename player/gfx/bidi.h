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
inline constexpr std::pair<uint32_t, uint32_t> kThaiRange{0x0E00, 0x0E7F};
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
