#include "bgal.h"

namespace bgal {

void* board_shim_lookup(const char*) { return nullptr; }
const BoardLib* board_lib() { return nullptr; }

}
