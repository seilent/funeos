#pragma once
#include <cstdint>

#include "proto.h"

namespace fd {

struct SvcFloors {
    uint8_t board;
    uint32_t start_kb, stop_kb, hard_kb;
    uint32_t frame_bytes;
    uint16_t width, height;
    uint8_t format;
    bool ashmem;
};

constexpr SvcFloors kSvcFloors[] = {
    {svcproto::val::BOARD::v1, 5360, 3072, 2560, 240 * 320 * 2, 240, 320, svcproto::val::PIXEL::rgb565, false},
    {svcproto::val::BOARD::r1, 4724, 3072, 2560, 480 * 800 * 2, 480, 800, svcproto::val::PIXEL::rgb565, false},
    {svcproto::val::BOARD::a105, 73728, 69632, 67584, 720 * 1280 * 4, 720, 1280, svcproto::val::PIXEL::xrgb8888, false},
    {svcproto::val::BOARD::a30, 12288, 10240, 9216, 480 * 800 * 4, 480, 800, svcproto::val::PIXEL::xrgb8888, true},
};

constexpr uint32_t kSvcLuaHostKb = 1024;

constexpr const SvcFloors* svc_floors(uint8_t board)
{
    for (const SvcFloors& f : kSvcFloors)
        if (f.board == board)
            return &f;
    return nullptr;
}

constexpr uint64_t svc_frames_kb(const SvcFloors& f) { return (2ull * f.frame_bytes + 1023) / 1024; }

}
