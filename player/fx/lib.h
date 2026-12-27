#pragma once
#include <cstdint>

#include "proto.h"

namespace fd {

bool fx_lib_open(int fd);
int fx_set(const FxArea& a, uint32_t rate, int32_t codec, int32_t kbps, uint32_t& delay);
int fx_run(const float* in, float* out, uint32_t rate);

}
