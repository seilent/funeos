#include "alac.h"
#include <cstring>
#include <vector>
#include "ALACBitUtilities.h"
#include "ALACDecoder.h"

namespace fa {

struct AlacCtx {
    ALACDecoder dec;
    AlacConfig cfg;
    std::vector<uint8_t> in;
    std::vector<uint8_t> raw;
    std::vector<int32_t> wide;
};

namespace {

uint32_t be32(const uint8_t* p)
{
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

uint32_t overread(const AlacConfig& c)
{
    return c.frame_length * c.channels * 4 + 1024;
}

}

uint32_t alac_max_packet(const AlacConfig& c)
{
    return c.frame_length * c.channels * 4 + 4096;
}

AlacCtx* alac_new(const uint8_t* cookie, uint32_t size, AlacConfig& cfg)
{
    const uint8_t* p = cookie;
    uint32_t n = size;
    for (const char* atom : {"frma", "alac"}) {
        if (n >= 8 && !memcmp(p + 4, atom, 4)) {
            if (n < 12)
                return nullptr;
            p += 12;
            n -= 12;
        }
    }
    if (n < 24)
        return nullptr;
    uint32_t frames = be32(p), depth = p[5], channels = p[9];
    if (frames < 32 || frames > 65536 || channels < 1 || channels > 2 ||
        (depth != 16 && depth != 20 && depth != 24 && depth != 32))
        return nullptr;
    AlacCtx* c = new AlacCtx();
    if (c->dec.Init(const_cast<uint8_t*>(p), n) != 0 || c->dec.mConfig.frameLength != frames ||
        c->dec.mConfig.bitDepth != depth || c->dec.mConfig.numChannels != channels) {
        delete c;
        return nullptr;
    }
    cfg.frame_length = frames;
    cfg.bit_depth = depth;
    cfg.channels = channels;
    cfg.sample_rate = c->dec.mConfig.sampleRate;
    c->cfg = cfg;
    c->in.resize(size_t(alac_max_packet(cfg)) * 2 + overread(cfg));
    c->raw.resize(size_t(frames) * channels * 4);
    if (depth == 20 || depth == 24)
        c->wide.resize(size_t(frames) * channels);
    return c;
}

bool alac_decode(AlacCtx* ctx, const uint8_t* packet, uint32_t size, const uint8_t*& pcm, uint32_t& frames)
{
    const AlacConfig& c = ctx->cfg;
    if (size == 0 || size > alac_max_packet(c))
        return false;
    memcpy(ctx->in.data(), packet, size);
    memset(ctx->in.data() + size, 0, size_t(size) + overread(c));
    BitBuffer bb;
    BitBufferInit(&bb, ctx->in.data(), size);
    uint32_t n = 0;
    if (ctx->dec.Decode(&bb, ctx->raw.data(), c.frame_length, c.channels, &n) != 0 || n > c.frame_length)
        return false;
    if (c.bit_depth == 16 || c.bit_depth == 32) {
        pcm = ctx->raw.data();
    } else {
        uint32_t shift = c.bit_depth == 20 ? 12 : 8;
        const uint8_t* s = ctx->raw.data();
        int32_t* d = ctx->wide.data();
        for (uint32_t i = 0; i < n * c.channels; i++, s += 3) {
            uint32_t v = uint32_t(s[0]) | uint32_t(s[1]) << 8 | uint32_t(s[2]) << 16;
            d[i] = int32_t(v << shift);
        }
        pcm = reinterpret_cast<const uint8_t*>(ctx->wide.data());
    }
    frames = n;
    return true;
}

void alac_free(AlacCtx* ctx)
{
    delete ctx;
}

}
