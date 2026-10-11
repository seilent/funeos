#include "alac.h"
#include "ALACBitUtilities.h"
#include "ALACDecoder.h"

namespace fa {

struct AlacCtx {
    ALACDecoder dec;
};

AlacCtx* alac_new(const uint8_t* cookie, uint32_t size, AlacConfig& cfg)
{
    AlacCtx* c = new AlacCtx();
    if (c->dec.Init(const_cast<uint8_t*>(cookie), size) != 0) {
        delete c;
        return nullptr;
    }
    const ALACSpecificConfig& m = c->dec.mConfig;
    cfg.frame_length = m.frameLength;
    cfg.bit_depth = m.bitDepth;
    cfg.channels = m.numChannels;
    cfg.sample_rate = m.sampleRate;
    return c;
}

bool alac_decode(AlacCtx* ctx, uint8_t* packet, uint32_t size, uint8_t* out, uint32_t& frames)
{
    BitBuffer bb;
    BitBufferInit(&bb, packet, size);
    const ALACSpecificConfig& m = ctx->dec.mConfig;
    uint32_t n = 0;
    if (ctx->dec.Decode(&bb, out, m.frameLength, m.numChannels, &n) != 0)
        return false;
    frames = n;
    return true;
}

void alac_free(AlacCtx* ctx)
{
    delete ctx;
}

}
