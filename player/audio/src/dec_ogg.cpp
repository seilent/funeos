#include <cerrno>
#include <cstdio>
#include <ivorbisfile.h>
#include <opusfile.h>
#include "decoder.h"

namespace fa {

namespace {

int64_t src_base(Source* s, int whence)
{
    return whence == SEEK_SET ? 0 : whence == SEEK_CUR ? s->tell() : s->size();
}

size_t ov_src_read(void* ptr, size_t size, size_t nmemb, void* u)
{
    int64_t r = static_cast<Source*>(u)->read(ptr, int64_t(size * nmemb));
    if (r > 0)
        return size_t(r) / (size ? size : 1);
    errno = r < 0 ? EIO : 0;
    return 0;
}

int ov_src_seek(void* u, ogg_int64_t off, int whence)
{
    Source* s = static_cast<Source*>(u);
    return s->seek(src_base(s, whence) + off) ? 0 : -1;
}

long ov_src_tell(void* u)
{
    return long(static_cast<Source*>(u)->tell());
}

int op_src_read(void* u, unsigned char* ptr, int n)
{
    int64_t r = static_cast<Source*>(u)->read(ptr, n);
    return r < 0 ? -1 : int(r);
}

int op_src_seek(void* u, opus_int64 off, int whence)
{
    Source* s = static_cast<Source*>(u);
    return s->seek(src_base(s, whence) + off) ? 0 : -1;
}

opus_int64 op_src_tell(void* u)
{
    return static_cast<Source*>(u)->tell();
}

class VorbisDecoder : public Decoder {
public:
    ~VorbisDecoder() override
    {
        if (open_)
            ov_clear(&vf_);
    }
    bool open(Source* src, std::string& err) override
    {
        ov_callbacks cb{ov_src_read, ov_src_seek, nullptr, ov_src_tell};
        if (ov_open_callbacks(src, &vf_, nullptr, 0, cb) != 0) {
            err = "vorbis open failed";
            return false;
        }
        open_ = true;
        vorbis_info* vi = ov_info(&vf_, -1);
        if (!vi) {
            err = "vorbis info missing";
            return false;
        }
        fmt_.rate = uint32_t(vi->rate);
        fmt_.channels = uint8_t(vi->channels);
        fmt_.bits = 16;
        fmt_.bytes = kLossyBytes;
        ogg_int64_t total = ov_pcm_total(&vf_, -1);
        length_ = total > 0 ? uint64_t(total) : 0;
        return true;
    }
    int64_t read(void* dst, uint32_t frames) override
    {
        uint32_t fb = frame_bytes(fmt_);
        char* out = static_cast<char*>(dst);
        uint32_t got = 0;
        while (got < frames) {
            int link = 0;
            long n = ov_read(&vf_, out + size_t(got) * fb, int((frames - got) * fb), &link);
            if (n == OV_HOLE)
                continue;
            if (n < 0)
                return got ? int64_t(got) : -1;
            if (n == 0)
                break;
            vorbis_info* vi = ov_info(&vf_, link);
            if (!vi || uint32_t(vi->rate) != fmt_.rate || vi->channels != fmt_.channels)
                return got ? int64_t(got) : -1;
            got += uint32_t(n) / fb;
        }
        return got;
    }
    bool seek(uint64_t frame) override { return ov_pcm_seek(&vf_, ogg_int64_t(frame)) == 0; }
    Lossy lossy() const override
    {
        long n = ov_bitrate(const_cast<OggVorbis_File*>(&vf_), -1);
        return {LossyKind::Vorbis, n > 0 ? uint32_t(n / 1000) : 0};
    }

private:
    OggVorbis_File vf_{};
    bool open_ = false;
};

class OpusFileDecoder : public Decoder {
public:
    ~OpusFileDecoder() override
    {
        if (of_)
            op_free(of_);
    }
    bool open(Source* src, std::string& err) override
    {
        OpusFileCallbacks cb{op_src_read, op_src_seek, op_src_tell, nullptr};
        int e = 0;
        of_ = op_open_callbacks(src, &cb, nullptr, 0, &e);
        if (!of_) {
            err = "opus open failed";
            return false;
        }
        const OpusHead* h = op_head(of_, -1);
        if (!h || h->channel_count > 2) {
            err = "unsupported channel count";
            return false;
        }
        fmt_.rate = 48000;
        fmt_.channels = 2;
        fmt_.bits = 16;
        fmt_.bytes = kLossyBytes;
        ogg_int64_t total = op_pcm_total(of_, -1);
        length_ = total > 0 ? uint64_t(total) : 0;
        return true;
    }
    int64_t read(void* dst, uint32_t frames) override
    {
        opus_int16* out = static_cast<opus_int16*>(dst);
        uint32_t got = 0;
        while (got < frames) {
            int n = op_read_stereo(of_, out + size_t(got) * 2, int((frames - got) * 2));
            if (n == OP_HOLE)
                continue;
            if (n < 0)
                return got ? int64_t(got) : -1;
            if (n == 0)
                break;
            got += uint32_t(n);
        }
        return got;
    }
    bool seek(uint64_t frame) override { return op_pcm_seek(of_, ogg_int64_t(frame)) == 0; }
    Lossy lossy() const override
    {
        opus_int32 n = op_bitrate(of_, -1);
        return {LossyKind::Vorbis, n > 0 ? uint32_t(n / 1000) : 0};
    }

private:
    OggOpusFile* of_ = nullptr;
};

}

std::unique_ptr<Decoder> make_vorbis()
{
    return std::unique_ptr<Decoder>(new VorbisDecoder());
}

std::unique_ptr<Decoder> make_opus()
{
    return std::unique_ptr<Decoder>(new OpusFileDecoder());
}

}
