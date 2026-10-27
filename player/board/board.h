#pragma once

#ifdef FD_BOARD_R1
#include "r1.h"
#define FD_PIX16 1
#elif defined(FD_BOARD_V1)
#include "v1.h"
#define FD_PIX16 1
#elif defined(FD_BOARD_A105)
#include "a105.h"
#else
#include "ap80.h"
#define FD_ROT 1
#endif

static_assert((fd::board::kJackKind == fd::board::JackKind::Switch) == (*fd::board::kJackSwitch != '\0'),
              "a switch jack names its path");
static_assert((fd::board::kJackKind == fd::board::JackKind::Extcon) == (*fd::board::kJackExtcon != '\0'),
              "an extcon jack names its class dir and device");
static_assert(!fd::board::kJackDetectMs || (fd::board::kPcmNeedsJack && fd::board::kOutputPortOff >= 0),
              "a codec jack detect wait needs the jack gate and a route off value");
