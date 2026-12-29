#pragma once
#include <climits>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "shape.h"

namespace fd {

enum class Break : uint8_t { Greedy, Even };

struct WrapSpec {
    size_t min_lines = 1, max_lines = SIZE_MAX;
    Break mode = Break::Greedy;
    int comma64 = 0;
    bool path = false, gt = false, whole = false, alone = false, dots = true, pack = false, units = false;
};

struct TextBlock {
    std::vector<std::pair<size_t, size_t>> lines;
    std::vector<int> width64;
    std::vector<GlyphRun> runs;
    bool complete = true;
};

struct LetterSpan {
    uint32_t byte = 0;
    int x0 = 0, x1 = 0, left = 0, right = 0;
};

std::vector<std::pair<size_t, size_t>> wrap_ranges(std::string_view s, int width64, size_t max_rows,
                                                   const std::function<int(size_t, size_t)>& width,
                                                   const std::function<size_t(size_t, size_t)>& step,
                                                   bool path = false, bool gt = false,
                                                   const std::function<bool(size_t)>& breaks = nullptr);
void wrap_ranges(std::vector<std::pair<size_t, size_t>>& out, std::string_view s, int width64, size_t max_rows,
                 const std::function<int(size_t, size_t)>& width, const std::function<size_t(size_t, size_t)>& step,
                 bool path = false, bool gt = false, const std::function<bool(size_t)>& breaks = nullptr);
size_t fit_end(std::string_view s, size_t b, size_t e, int width64, const std::function<int(size_t, size_t)>& width,
               const std::function<size_t(size_t, size_t)>& step, bool right = false);
size_t cluster_next(const TextLayout& l, size_t p, size_t end);
size_t letter_next(std::string_view s, size_t p, size_t end);
std::string ellipsis_cut(Fonts& f, const TextStyle& st, const TextLayout& l, std::string_view s, size_t from,
                         int width64);
bool unit_gap(std::string_view s, size_t space);
std::vector<std::string> wrap_lines(Fonts& f, const TextStyle& st, const std::string& s, int width64, size_t max_lines);
size_t wrap_lines(std::vector<std::string>& out, Fonts& f, const TextStyle& st, std::string_view s, int width64,
                  size_t max_lines);
std::vector<GlyphRun> wrap_runs(Fonts& f, const TextStyle& st, const std::string& s, Dir d, int width64, size_t max_rows,
                                int max_turns = INT_MAX);
void wrap_block(Fonts& f, const TextStyle& st, std::string_view s, int width64, const WrapSpec& w, TextBlock& out,
                int keep = 1);
size_t wrap_text(std::vector<std::string>& out, Fonts& f, const TextStyle& st, std::string_view s, int width64,
                 size_t max_lines);
const std::vector<std::pair<size_t, size_t>>& kept_lines(Fonts& f, const TextStyle& st, std::string_view s, int width64,
                                                         size_t max_lines);
std::string one_line(Fonts& f, const TextStyle& st, const std::string& s, int width64);
void line_run(GlyphRun& out, Fonts& f, const TextStyle& st, std::string_view s, size_t b, size_t e);
void row_letters(Fonts& f, const GlyphRun& r, std::vector<LetterBox>& boxes, std::vector<LetterSpan>& out);
void block_room(TextBlock& b, size_t n);
bool draw_block(Canvas& c, Fonts& f, const TextStyle& st, std::string_view s, const TextBlock& b, int x64,
                int first_base, int gap, Rect clip, bool right, uint32_t rgb, int a256);

}
