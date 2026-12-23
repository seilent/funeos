#include "bgal.h"

namespace bgal {

void* board_shim_lookup(const char* name) { return bionic_shim_lookup(name); }

}
