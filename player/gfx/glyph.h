#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "canvas.h"

namespace fd {

struct Coverage {
    int w = 0, h = 0;
    std::vector<uint8_t> rot;
};

bool glyph_coverage(const char* name, int px, Coverage& out);
void ring_coverage(int px, int stroke_px, Coverage& out);
void arc_coverage(int px, int stroke_px, int start_deg, int sweep_deg, Coverage& out);
void scale_coverage(const Coverage& src, int px, Coverage& out);

class GlyphCache {
public:
    const Coverage& glyph(const char* name, int px);
    const Coverage& ring(int px, int stroke_px);
    const Coverage& arc(int px, int stroke_px, int start_deg, int sweep_deg);

private:
    std::unordered_map<std::string, Coverage> map_;
};

void draw_centered(Canvas& c, const Coverage& cv, int cx, int cy, uint32_t rgb, int a256);

}
