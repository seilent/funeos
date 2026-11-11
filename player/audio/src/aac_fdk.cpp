#include <vector>
#include "aac.h"
#include "aacdecoder_lib.h"

namespace fa {

namespace {

static_assert(sizeof(INT_PCM) == 2, "fdk-aac writes 16 bit PCM");

class FdkCore : public AacCore {
public:
    ~FdkCore() override
    {
        if (aac_)
            aacDecoder_Close(aac_);
    }

    AacStep open_asc(const uint8_t* asc, uint32_t n) override
    {
        aac_ = aacDecoder_Open(TT_MP4_RAW, 1);
        if (!aac_)
            return AacStep::Open;
        std::vector<UCHAR> c(asc, asc + n);
        UCHAR* conf = c.data();
        UINT clen = n;
        if (aacDecoder_ConfigRaw(aac_, &conf, &clen) != AAC_DEC_OK)
            return AacStep::Config;
        params();
        return AacStep::Ok;
    }

    AacStep open_adts() override
    {
        aac_ = aacDecoder_Open(TT_MP4_ADTS, 1);
        if (!aac_)
            return AacStep::Open;
        adts_ = true;
        params();
        return AacStep::Ok;
    }

    AacStep decode(const uint8_t* unit, uint32_t n, int16_t* pcm, uint32_t cap, uint32_t& frames) override
    {
        frames = 0;
        UCHAR* buf = const_cast<UCHAR*>(unit);
        UINT size = n, valid = n;
        if (aacDecoder_Fill(aac_, &buf, &size, &valid) != AAC_DEC_OK || (adts_ && valid))
            return AacStep::Fill;
        if (aacDecoder_DecodeFrame(aac_, reinterpret_cast<INT_PCM*>(pcm), INT(cap), 0) != AAC_DEC_OK)
            return AacStep::Frame;
        frames = uint32_t(aacDecoder_GetStreamInfo(aac_)->frameSize);
        return AacStep::Ok;
    }

    AacStep drain(int16_t*, uint32_t, uint32_t& frames) override
    {
        frames = 0;
        return AacStep::Ok;
    }

    AacInfo info() const override
    {
        const CStreamInfo* si = aacDecoder_GetStreamInfo(aac_);
        AacInfo i;
        i.rate = uint32_t(si->sampleRate);
        i.channels = uint32_t(si->numChannels);
        i.aot = uint32_t(si->aot);
        i.frame_length = uint32_t(si->frameSize);
        return i;
    }

    void flush() override { aacDecoder_SetParam(aac_, AAC_TPDEC_CLEAR_BUFFER, 1); }

private:
    void params()
    {
        aacDecoder_SetParam(aac_, AAC_PCM_MAX_OUTPUT_CHANNELS, 2);
        aacDecoder_SetParam(aac_, AAC_PCM_LIMITER_ENABLE, 0);
        aacDecoder_SetParam(aac_, AAC_CONCEAL_METHOD, 1);
    }

    HANDLE_AACDECODER aac_ = nullptr;
    bool adts_ = false;
};

}

std::unique_ptr<AacCore> make_aac_fdk()
{
    return std::unique_ptr<AacCore>(new FdkCore());
}

}
