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

bool glyph_coverage(const char* name, int px, Coverage& out, fx scale = kOne);
bool path_coverage(const char* d, bool fill, int px, Coverage& out, fx scale = kOne);
void ring_coverage(int px, int stroke_px, Coverage& out, fx scale = kOne);
void arc_coverage(int px, int stroke_px, int start_deg, int sweep_deg, Coverage& out, fx scale = kOne);
void scale_coverage(const Coverage& src, int px, Coverage& out);

class GlyphCache {
public:
    const Coverage& glyph(const char* name, int px, fx scale = kOne);
    const Coverage& ring(int px, int stroke_px, fx scale = kOne);
    const Coverage& arc(int px, int stroke_px, int start_deg, int sweep_deg);
    size_t size() const { return map_.size(); }

private:
    std::unordered_map<std::string, Coverage> map_;
};

void draw_centered(Canvas& c, const Coverage& cv, int cx, int cy, uint32_t rgb, int a256);

}
