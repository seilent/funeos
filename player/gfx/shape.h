#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "bidi.h"
#include "font.h"
#include "pagealloc.h"

namespace fd {

constexpr size_t kLayoutBytes = 96 << 10;
constexpr double kRubyAxis = 0.63;

inline int ruby_off(int p, int r) { return std::max((int)std::lround(kRubyAxis * p), (p + r + 1) / 2); }

struct TextLayout {
    struct G {
        uint16_t face = 0;
        uint8_t level = 0;
        uint32_t gid = 0, byte = 0;
        int32_t adv = 0, dx = 0, dy = 0;
    };
    std::string_view text;
    BidiPara para;
    Items<const G> g;
    bool complete = true;

    explicit TextLayout(FitPool* pool) : pool_(pool) {}
    ~TextLayout();
    TextLayout(const TextLayout&) = delete;
    TextLayout& operator=(const TextLayout&) = delete;
    size_t bytes() const;

private:
    friend class Fonts;
    FitPool* pool_ = nullptr;
    void* block_ = nullptr;
    size_t bytes_ = 0;
};

struct LayoutCut {
    size_t at, type, level, text, g;
};

constexpr LayoutCut layout_cut(size_t n, size_t b)
{
    size_t at = 4 * n, type = at + 4 * (n + 1), level = type + 4 * n, text = level + n;
    return {at, type, level, text, (text + b + 4) & ~(size_t)3};
}

constexpr size_t kLayoutHolds = 1;
constexpr size_t kLayoutHeads = kLayoutEntries + kLayoutHolds + 2;
constexpr size_t kHeadSlot = (sizeof(TextLayout) + 4 * sizeof(void*) + 7) & ~(size_t)7;
constexpr size_t kLayoutCut =
    FitPool::need(layout_cut(kBidiParaMax, kBidiParaMax).g + kBidiParaMax * sizeof(TextLayout::G));
constexpr size_t kLayoutArrays =
    page_round(std::max(kLayoutBytes + (kLayoutHolds + 1) * kLayoutCut, (2 * kLayoutHolds + 1) * kLayoutCut));
constexpr size_t kLayoutPool = page_round(kLayoutHeads * kHeadSlot) + kLayoutArrays;
constexpr size_t kLayoutStack = raster_block(layout_cut(kBidiParaMax, kBidiParaMax).g) +
                                std::max(kBidiStack, 2 * raster_block(kBidiParaMax * sizeof(TextLayout::G)));

template <class T> struct FitAlloc {
    using value_type = T;
    FitPool* pool;
    explicit FitAlloc(FitPool* p) : pool(p) {}
    template <class U> FitAlloc(const FitAlloc<U>& o) : pool(o.pool) {}
    T* allocate(size_t)
    {
        static_assert(sizeof(T) <= kHeadSlot, "a layout's control block fits its slot");
        return static_cast<T*>(pool->head());
    }
    void deallocate(T* p, size_t) { pool->give_head(p); }
};

template <class T, class U> bool operator==(const FitAlloc<T>& a, const FitAlloc<U>& b) { return a.pool == b.pool; }
template <class T, class U> bool operator!=(const FitAlloc<T>& a, const FitAlloc<U>& b) { return a.pool != b.pool; }

struct GlyphRun {
    struct G {
        uint16_t face = 0;
        uint32_t gid = 0;
        int32_t x64 = 0, dx64 = 0, dy64 = 0;
        uint32_t byte = 0;
    };
    TextStyle st;
    std::string plain;
    bool is_plain = false;
    std::vector<G> g;
    int width64 = 0, up = 0, down = 0, ink_top64 = 0, ink_bottom64 = 0, ink_right64 = 0;
    uint32_t at = 0;
    bool ranged = false, complete = true;
};

struct TextPrefix {
    struct G {
        int x = 0, end = 0, pen = 0, track = 0;
        bool ranged = false;
    };
    std::vector<G> g;
    bool rtl = false;

    bool span64(const TextLayout& l, size_t b, size_t e, int& w) const;
};

struct VerticalLine {
    struct G {
        uint16_t face = 0;
        int16_t angle = 0;
        uint8_t col = 0;
        uint32_t gid = 0, byte = 0;
        int32_t x64 = 0, y64 = 0;
        Rect box;
    };
    struct Col {
        uint32_t b = 0, e = 0;
        int32_t x64 = 0, len64 = 0;
    };
    TextStyle st;
    std::vector<G> g;
    std::vector<Col> cols;
    int width64 = 0, height64 = 0;
    bool complete = true, fits = true, torn = false;
};

bool vertical_text(std::string_view s);
bool opens(uint32_t c);
bool sticks(uint32_t c);
bool particle_cp(uint32_t c);
bool stem_kana(uint32_t c);
bool adjective_cp(uint32_t c);
bool ga_stem_cp(uint32_t c);
bool helper_cp(uint32_t back, uint32_t prev, uint32_t c, uint32_t next);
bool noun_cp(uint32_t back, uint32_t prev, uint32_t c, uint32_t next, uint32_t then);
bool polite_cp(uint32_t c);
bool prefix_cp(uint32_t before, uint32_t c);
uint32_t same_shape(uint32_t c);
bool word_cp(uint32_t c);

enum class Script : uint8_t { Other, Han, Hira, Kata, Latin };

Script script_of(uint32_t c);

struct VerticalUnit {
    size_t g0 = 0, g1 = 0;
    uint32_t b = 0, e = 0, c0 = 0, c1 = 0;
    int len = 0;
    Script s0 = Script::Other, s1 = Script::Other;
    bool blank = false;
};

std::vector<RangedFace> ranged_faces(const std::string& dir);

}
