#include "randfill.h"

#include "../core/rand.h"

extern "C" ssize_t fd_rand_fill(void* b, size_t n) { return fd::rand_fill(b, n); }
