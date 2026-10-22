#include "decoder.h"
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace fa {

namespace {

class FileSource : public Source {
public:
    explicit FileSource(const std::string& path) : fd_(::open(path.c_str(), O_RDONLY | O_CLOEXEC))
    {
        if (fd_ >= 0)
            size_ = ::lseek(fd_, 0, SEEK_END);
    }
    ~FileSource() override
    {
        if (fd_ >= 0)
            ::close(fd_);
    }
    bool ok() const { return fd_ >= 0 && size_ >= 0; }
    int64_t read(void* dst, int64_t n) override
    {
        int64_t got = pread(dst, n, pos_);
        if (got > 0)
            pos_ += got;
        return got;
    }
    bool seek(int64_t pos) override
    {
        pos_ = pos;
        return pos >= 0 && pos <= size_;
    }
    int64_t tell() const override { return pos_; }
    int64_t size() const override { return size_; }
    int64_t pread(void* dst, int64_t n, int64_t off) override { return ::pread(fd_, dst, size_t(n), off); }

private:
    int fd_;
    int64_t size_ = -1, pos_ = 0;
};

}

static bool is_mp3_sync(const uint8_t* b)
{
    return b[0] == 0xff && (b[1] & 0xe0) == 0xe0 && (b[1] & 0x06) == 0x02;
}

static bool is_dsd(const uint8_t* h)
{
    return !memcmp(h, "DSD ", 4) || (!memcmp(h, "FRM8", 4) && !memcmp(h + 12, "DSD ", 4));
}

static std::unique_ptr<Decoder> open_dsd(FileSource& src, bool dop)
{
    uint8_t h[16] = {};
    if (!src.ok() || src.pread(h, sizeof h, 0) != int64_t(sizeof h) || !is_dsd(h))
        return nullptr;
    std::string err;
    std::unique_ptr<Decoder> d = make_dsd(dop);
    return d->open(&src, err) ? std::move(d) : nullptr;
}

bool dop_file(const std::string& path)
{
    if (stream_claimed(path))
        return false;
    FileSource src(path);
    std::unique_ptr<Decoder> d = open_dsd(src, true);
    return d && (d->format().pad & kDopFlag);
}

uint32_t dsd_pcm_file_rate(const std::string& path)
{
    if (stream_claimed(path))
        return 0;
    FileSource src(path);
    std::unique_ptr<Decoder> d = open_dsd(src, false);
    return d ? d->format().rate : 0;
}

std::unique_ptr<Decoder> make_decoder(Source* src, std::string& err, bool dop)
{
    uint8_t h[64] = {};
    if (src->pread(h, sizeof h, 0) < 4) {
        err = "short file";
        return nullptr;
    }
    std::unique_ptr<Decoder> d;
    uint8_t after[10] = {};
    memcpy(after, h, sizeof after);
    int64_t at = 0;
    for (int k = 0; k < 8 && !memcmp(after, "ID3", 3); k++) {
        at += int64_t(after[6] & 0x7f) << 21 | int64_t(after[7] & 0x7f) << 14 | int64_t(after[8] & 0x7f) << 7 |
              (after[9] & 0x7f);
        at += 10 + ((after[5] & 0x10) ? 10 : 0);
        if (src->pread(after, sizeof after, at) != int64_t(sizeof after))
            break;
    }
    if (!memcmp(h, "MAC ", 4) || !memcmp(after, "MAC ", 4))
        d = make_ape();
    else if (is_dsd(h))
        d = make_dsd(dop);
    else if (!memcmp(h, "fLaC", 4))
        d = make_flac();
    else if ((!memcmp(h, "RIFF", 4) || !memcmp(h, "RF64", 4)) && !memcmp(h + 8, "WAVE", 4))
        d = make_wav();
    else if (!memcmp(h, "FORM", 4) && (!memcmp(h + 8, "AIFF", 4) || !memcmp(h + 8, "AIFC", 4)))
        d = make_wav();
    else if (!memcmp(h + 4, "ftyp", 4))
        d = make_mp4();
    else if (!memcmp(h, "caff", 4))
        d = make_caf();
    else if (!memcmp(h, "OggS", 4) && 27u + h[26] + 8 <= sizeof h) {
        const uint8_t* p = h + 27 + h[26];
        if (!memcmp(p, "\x01vorbis", 7))
            d = make_vorbis();
        else if (!memcmp(p, "OpusHead", 8))
            d = make_opus();
    }
    else if (!memcmp(h, "ID3", 3) || is_mp3_sync(h))
        d = make_mp3();
    if (!d) {
        err = "unknown format";
        return nullptr;
    }
    src->seek(0);
    if (!d->open(src, err))
        return nullptr;
    if (d->format().channels < 1 || d->format().channels > 2) {
        err = "unsupported channel count";
        return nullptr;
    }
    return d;
}

}
