#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "../core/fx.h"
#include "canvas.h"

namespace fd {

struct Coverage {
    int w = 0, h = 0;
    std::vector<uint8_t> rot;

    size_t index(int x, int y) const { return LiveL::index(w, h, x, y); }
};

struct GlyphPath {
    const char* name;
    bool fill;
    const char* d;
};

const GlyphPath* glyph_path(size_t i);
bool glyph_coverage(const char* name, int px, Coverage& out, fx scale = kOne);
bool path_coverage(const char* d, bool fill, int px, Coverage& out, fx scale = kOne);
void ring_coverage(int px, int stroke_px, Coverage& out, fx scale = kOne);
void arc_coverage(int px, int stroke_px, int start_deg, int sweep_deg, Coverage& out, fx scale = kOne);
void glow_coverage(const Coverage& src, int grow, Coverage& out, int hole = 0, int reach = 0);
void dilate_coverage(const Coverage& src, int r, Coverage& out);
void reserve_cover_scratch(size_t n, size_t line);
void scale_coverage(const Coverage& src, int px, Coverage& out);
void expand_coverage(const Coverage& src, int w, int h, Coverage& out);

struct BoxDiv {
    uint32_t m = 0;
    int s = 0;
};
BoxDiv box_div(int n);
uint32_t box_div_passes();

class DilateBands {
public:
    DilateBands(std::vector<uint8_t>& a, std::vector<uint8_t>& b, std::vector<uint8_t>& line)
        : a_(a), b_(b), line_(line)
    {
    }
    void begin(const Coverage& src, int r, Coverage& out);
    bool step();

private:
    std::vector<uint8_t> &a_, &b_, &line_;
    const Coverage* src_ = nullptr;
    Coverage* out_ = nullptr;
    int r_ = 0, w_ = 0, h_ = 0, k_ = 0, lw_ = 0, lh_ = 0, stage_ = 4, at_ = 0;
};

class GlowBands {
public:
    GlowBands(std::vector<uint8_t>& a, std::vector<uint8_t>& b, std::vector<uint8_t>& line) : a_(a), b_(b), line_(line)
    {
    }
    void begin(const Coverage& src, int grow, Coverage& out, int hole, int reach);
    bool step();

private:
    void enter(int stage);
    std::vector<uint8_t> &a_, &b_, &line_;
    const Coverage* src_ = nullptr;
    Coverage* out_ = nullptr;
    BoxDiv q_;
    int grow_ = 0, hole_ = 0, reach_ = 0, w_ = 0, h_ = 0, n_ = 0, r_ = 0, stage_ = 8, at_ = 0;
};

void expand_coverage_rows(const Coverage& src, int w, int h, Coverage& out, int y0, int y1);

struct Icon {
    const char* glyph = nullptr;
    int px = 0, stroke = 0;
    fx scale = kOne;
    int halo = 0, spread = 0;
};

class GlyphCache {
public:
    const Coverage& glyph(const char* name, int px, fx scale = kOne);
    const Coverage& ring(int px, int stroke_px, fx scale = kOne);
    const Coverage& arc(int px, int stroke_px, int start_deg, int sweep_deg, fx scale = kOne);
    const Coverage& halo(int px, int stroke_px, int grow, int spread = 0);
    const Coverage& glow(const char* name, int px, int dilate, int grow);
    bool warm(const Icon& i);
    size_t size() const { return map_.size(); }
    size_t misses() const { return misses_; }
    size_t bytes() const { return bytes_; }

private:
    std::unordered_map<std::string, Coverage> map_;
    size_t misses_ = 0, bytes_ = 0;
};

void draw_centered(Canvas& c, const Coverage& cv, int cx, int cy, uint32_t rgb, int a256);

}
