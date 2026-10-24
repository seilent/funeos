#pragma once

#ifdef FD_BOARD_R1
#include "r1.h"
#define FD_PIX16 1
#elif defined(FD_BOARD_V1)
#include "v1.h"
#define FD_PIX16 1
#else
#include "ap80.h"
#endif
