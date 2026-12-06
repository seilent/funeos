#pragma once
#include <cstdint>
#include <vector>

#include "../core/fx.h"

struct stbtt_fontinfo;

namespace fd {

void cover_table(fx gamma, uint8_t* out);
const uint8_t* cover_curve();

inline int han_upem(int raw, fx em) { return (int)(((int64_t)raw * kOne * 2 + em) / ((int64_t)em * 2)); }
inline int han_rise(int raw, fx rise) { return (int)(((int64_t)raw * rise * 2 + kOne) / ((int64_t)kOne * 2)); }

bool turn_glyph(const stbtt_fontinfo* info, float scale, int gid, int angle, int& w, int& h, int& xoff, int& yoff,
                std::vector<uint8_t>& rows, float sx = 0, float sy = 0, float lift = 0);
int glyph_contours(const stbtt_fontinfo* info, int gid);
bool glyph_matched(const stbtt_fontinfo* info, int gid);
bool glyph_parts_box(const stbtt_fontinfo* info, int gid, int& x0, int& y0, int& x1, int& y1);
int glyph_outline_box(const stbtt_fontinfo* info, int gid, int& x0, int& y0, int& x1, int& y1);
using RowSink = void (*)(void* user, int y, int n);
void glyph_rows(const stbtt_fontinfo* info, uint8_t* block, int w, int h, int rows, float sx, float sy, float dx,
                float dy, int ix0, int iy0, int gid, RowSink sink, void* user);

}
