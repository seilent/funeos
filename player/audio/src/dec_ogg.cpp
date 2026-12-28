#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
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

uint32_t le32(const uint8_t* p)
{
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

class UntaggedOpus : public Source {
public:
    bool wrap(Source* src)
    {
        Page head, tags, p;
        if (!page_at(src, 0, head) || head.size > kHeadMax || src->pread(pre_, head.size, 0) != head.size)
            return false;
        int64_t at = head.size;
        uint32_t no = head.no;
        do {
            if (!page_at(src, at, p) || p.serial != head.serial || p.no != ++no || p.ends > 1 || (p.ends && p.open))
                return false;
            if (at == head.size)
                tags = p;
            at += p.size;
        } while (p.open);
        Page audio;
        if (memcmp(tags.start, "OpusTags", 8) || !page_at(src, at, audio) || audio.serial != head.serial ||
            audio.no != no + 1 || !src->seek(at))
            return false;
        uint8_t* t = pre_ + head.size;
        memcpy(t, pre_, kPageHead);
        t[5] = 0;
        memset(t + 6, 0, 8);
        t[26] = 1;
        t[27] = kNoTags;
        memcpy(t + 28, "OpusTags", 8);
        memset(t + 36, 0, 8);
        number(pre_, no - 1, head.size);
        number(t, no, 28 + kNoTags);
        src_ = src;
        pre_len_ = head.size + 28 + kNoTags;
        skip_ = at - pre_len_;
        return true;
    }
    void opened() { opening_ = false; }
    int64_t read(void* dst, int64_t n) override
    {
        int64_t r;
        if (pos_ < pre_len_) {
            r = std::min(n, pre_len_ - pos_);
            memcpy(dst, pre_ + pos_, size_t(r));
        } else if (opening_ && src_->tell() != pos_ + skip_) {
            r = src_->pread(dst, n, pos_ + skip_);
        } else {
            r = src_->tell() == pos_ + skip_ || src_->seek(pos_ + skip_) ? src_->read(dst, n) : -1;
        }
        if (r > 0)
            pos_ += r;
        return r;
    }
    bool seek(int64_t pos) override
    {
        if (pos < 0 || pos > size())
            return false;
        pos_ = pos;
        return true;
    }
    int64_t tell() const override { return pos_; }
    int64_t size() const override { return src_->size() - skip_; }
    int64_t pread(void*, int64_t, int64_t) override { return -1; }

private:
    static constexpr int kPageHead = 27, kNoTags = 16;
    static constexpr int64_t kHeadMax = 27 + 255 + 512;
    struct Page {
        int64_t size = 0;
        uint32_t serial = 0, no = 0;
        int ends = 0;
        bool open = false;
        uint8_t start[8] = {};
    };
    static bool page_at(Source* src, int64_t at, Page& p)
    {
        uint8_t h[kPageHead + 255 + 8];
        int64_t n = src->pread(h, sizeof h, at);
        if (n < kPageHead || memcmp(h, "OggS", 5) || !h[26] || n < kPageHead + h[26] + 8)
            return false;
        p.size = kPageHead + h[26];
        p.ends = 0;
        for (int i = 0; i < h[26]; i++) {
            p.size += h[kPageHead + i];
            p.ends += h[kPageHead + i] < 255;
        }
        p.serial = le32(h + 14);
        p.no = le32(h + 18);
        p.open = h[kPageHead + h[26] - 1] == 255;
        memcpy(p.start, h + kPageHead + h[26], 8);
        return true;
    }
    static void number(uint8_t* page, uint32_t no, int64_t size)
    {
        for (int i = 0; i < 4; i++)
            page[18 + i] = uint8_t(no >> 8 * i);
        ogg_page og{page, kPageHead + page[26], page + kPageHead + page[26], long(size) - kPageHead - page[26]};
        ogg_page_checksum_set(&og);
    }

    Source* src_ = nullptr;
    uint8_t pre_[kHeadMax + 28 + kNoTags];
    int64_t pre_len_ = 0, skip_ = 0, pos_ = 0;
    bool opening_ = true;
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
        if (!dynamic_cast<StreamSource*>(src) && untagged_.wrap(src))
            src = &untagged_;
        of_ = op_open_callbacks(src, &cb, nullptr, 0, &e);
        untagged_.opened();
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
    UntaggedOpus untagged_;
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
