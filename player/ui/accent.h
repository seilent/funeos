#pragma once
#include <cstdint>
#include <string>

#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "palette.h"

namespace fd {

void accent_read(const std::string& text, int& hue, bool& off);
int hue_on_grid(int hue);
uint32_t accent_for(int hue, Scheme s);
uint32_t accent(Scheme s);
int accent_hue();
void set_accent_hue(int hue);
bool accent_off();
void set_accent_off(bool off);
void page_ground(Canvas& c, Rect r, Scheme s, int oy = 0);
uint32_t page_row(Scheme s, int y);
Pix page_ground_row(const Canvas& c, Scheme s, int y);
uint32_t flat_ground(const Canvas& c, Scheme s);
void page_fill(Canvas& c, Rect r);
bool accent_bold(TextStyle& s);

}
