#pragma once
#include <cstdint>

#include "canvas.h"

namespace fd {

void shade_backdrop(const ImageT<X888, Rot>& img, const SurfaceT<X888, Rot>& dst, uint8_t* mask, Rect clip,
                    const int* shade, uint32_t bg);
void shade_backdrop(const ImageT<X888, Rows>& img, const SurfaceT<R565, Rows>& dst, uint8_t* mask, Rect clip,
                    const int* shade, uint32_t bg);

}
