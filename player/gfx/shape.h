#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "bidi.h"
#include "font.h"

namespace fd {

constexpr size_t kLayoutEntries = 128;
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
    std::string text;
    BidiPara para;
    std::vector<G> g;
    bool complete = true;

    size_t bytes() const;
};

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
    bool complete = true, fits = true;
};

bool vertical_text(std::string_view s);
bool opens(uint32_t c);
bool sticks(uint32_t c);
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
