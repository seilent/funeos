#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_STDIO
#include "dr_flac.h"
#include "dr_wav.h"
#include "decoder.h"

namespace fa {

namespace {

size_t src_read(void* u, void* out, size_t n)
{
    int64_t r = static_cast<Source*>(u)->read(out, int64_t(n));
    return r > 0 ? size_t(r) : 0;
}

bool src_seek(Source* s, int offset, int origin)
{
    int64_t base = origin == 0 ? 0 : origin == 1 ? s->tell() : s->size();
    return s->seek(base + offset);
}

drflac_bool32 flac_seek(void* u, int offset, drflac_seek_origin o)
{
    return src_seek(static_cast<Source*>(u), offset, o == DRFLAC_SEEK_SET ? 0 : o == DRFLAC_SEEK_CUR ? 1 : 2);
}

drflac_bool32 flac_tell(void* u, drflac_int64* c)
{
    *c = static_cast<Source*>(u)->tell();
    return DRFLAC_TRUE;
}

drwav_bool32 wav_seek(void* u, int offset, drwav_seek_origin o)
{
    return src_seek(static_cast<Source*>(u), offset, o == DRWAV_SEEK_SET ? 0 : o == DRWAV_SEEK_CUR ? 1 : 2);
}

drwav_bool32 wav_tell(void* u, drwav_int64* c)
{
    *c = static_cast<Source*>(u)->tell();
    return DRWAV_TRUE;
}

class FlacDecoder : public Decoder {
public:
    ~FlacDecoder() override
    {
        if (f_)
            drflac_close(f_);
    }
    bool open(Source* src, std::string& err) override
    {
        f_ = drflac_open(src_read, flac_seek, flac_tell, src, nullptr);
        if (!f_) {
            err = "flac open failed";
            return false;
        }
        fmt_.rate = f_->sampleRate;
        fmt_.channels = uint8_t(f_->channels);
        fmt_.bits = f_->bitsPerSample;
        fmt_.bytes = f_->bitsPerSample <= 16 ? 2 : 4;
        length_ = f_->totalPCMFrameCount;
        return true;
    }
    int64_t read(void* dst, uint32_t frames) override
    {
        if (fmt_.bytes == 2)
            return int64_t(drflac_read_pcm_frames_s16(f_, frames, static_cast<drflac_int16*>(dst)));
        return int64_t(drflac_read_pcm_frames_s32(f_, frames, static_cast<drflac_int32*>(dst)));
    }
    bool seek(uint64_t frame) override { return drflac_seek_to_pcm_frame(f_, frame); }

private:
    drflac* f_ = nullptr;
};

class WavDecoder : public Decoder {
public:
    ~WavDecoder() override
    {
        if (open_)
            drwav_uninit(&w_);
    }
    bool open(Source* src, std::string& err) override
    {
        bool ok = drwav_init(&w_, src_read, wav_seek, wav_tell, src, nullptr);
        std::string name = w_.container == drwav_container_aiff ? "aiff" : "wav";
        if (!ok) {
            err = name + " open failed";
            return false;
        }
        open_ = true;
        if (w_.translatedFormatTag == DR_WAVE_FORMAT_IEEE_FLOAT) {
            err = name + " is float pcm";
            return false;
        }
        if (w_.translatedFormatTag != DR_WAVE_FORMAT_PCM) {
            err = name + " is not integer pcm";
            return false;
        }
        fmt_.rate = w_.sampleRate;
        fmt_.channels = uint8_t(w_.channels);
        fmt_.bits = uint8_t(w_.bitsPerSample);
        fmt_.bytes = w_.bitsPerSample <= 16 ? 2 : 4;
        length_ = w_.totalPCMFrameCount;
        return true;
    }
    int64_t read(void* dst, uint32_t frames) override
    {
        if (fmt_.bytes == 2)
            return int64_t(drwav_read_pcm_frames_s16(&w_, frames, static_cast<drwav_int16*>(dst)));
        return int64_t(drwav_read_pcm_frames_s32(&w_, frames, static_cast<drwav_int32*>(dst)));
    }
    bool seek(uint64_t frame) override { return drwav_seek_to_pcm_frame(&w_, frame); }

private:
    drwav w_{};
    bool open_ = false;
};

}

std::unique_ptr<Decoder> make_flac()
{
    return std::unique_ptr<Decoder>(new FlacDecoder());
}

std::unique_ptr<Decoder> make_wav()
{
    return std::unique_ptr<Decoder>(new WavDecoder());
}

}
