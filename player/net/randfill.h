#pragma once
#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

ssize_t fd_rand_fill(void* b, size_t n);

#ifdef __cplusplus
}
#endif
