#pragma once
#include <cstdint>
#include <vector>

#include "../core/fx.h"

struct stbtt_fontinfo;

namespace fd {

void cover_table(fx gamma, uint8_t* out);
const uint8_t* cover_curve();

bool turn_glyph(const stbtt_fontinfo* info, int px, int gid, int angle, int& w, int& h, int& xoff, int& yoff,
                std::vector<uint8_t>& rows, float sx = 0, float sy = 0);

}
