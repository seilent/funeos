#pragma once
#include <cstdint>

namespace fd {

int hue_on_grid(int hue);
int step_hue(int hue, int delta);
uint32_t accent_for(int hue);
uint32_t accent();
int accent_hue();
void set_accent_hue(int hue);

}
