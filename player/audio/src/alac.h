#pragma once
#include <cstdint>

namespace fa {

struct AlacConfig {
    uint32_t frame_length;
    uint32_t bit_depth;
    uint32_t channels;
    uint32_t sample_rate;
};

struct AlacCtx;

AlacCtx* alac_new(const uint8_t* cookie, uint32_t size, AlacConfig& cfg);
uint32_t alac_max_packet(const AlacConfig& cfg);
bool alac_decode(AlacCtx* ctx, const uint8_t* packet, uint32_t size, const uint8_t*& pcm, uint32_t& frames);
void alac_free(AlacCtx* ctx);

}
