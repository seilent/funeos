#include <algorithm>
#include <cstring>
#include <vector>
#include "alac.h"
#include "caf.h"
#include "decoder.h"
#include "mp4.h"

namespace fa {

namespace {

class CafDecoder : public Decoder {
public:
    ~CafDecoder() override
    {
        if (alac_)
            alac_free(alac_);
    }

    bool open(Source* src, std::string& err) override
    {
        src_ = src;
        if (!caf_parse(src, info_, err))
            return false;
        fmt_.rate = info_.rate;
        fmt_.channels = uint8_t(info_.channels);
        if (info_.format == fourcc("lpcm")) {
            container_ = info_.bytes_per_packet / info_.channels;
            fmt_.bits = uint8_t(std::min(info_.bits, 32u));
            fmt_.bytes = container_ == 2 ? 2 : 4;
            length_ = info_.data_size / info_.bytes_per_packet;
            return seek(0);
        }
        alac_ = alac_new(info_.cookie.data(), uint32_t(info_.cookie.size()), cfg_);
        if (!alac_) {
            err = "alac config rejected";
            return false;
        }
        if (cfg_.frame_length != info_.frames_per_packet || cfg_.channels != info_.channels) {
            err = "alac config differs from caf desc";
            return false;
        }
        uint32_t maxsz = *std::max_element(info_.sizes.begin(), info_.sizes.end());
        if (maxsz > alac_max_packet(cfg_)) {
            err = "sample too large";
            return false;
        }
        packet_.resize(maxsz);
        fmt_.bits = uint8_t(cfg_.bit_depth);
        fmt_.bytes = pcm_bytes(cfg_.bit_depth);
        length_ = info_.valid_frames;
        if (!seek(0) || !decode_packet()) {
            err = "alac first frame failed";
            return false;
        }
        return true;
    }

    int64_t read(void* dst, uint32_t frames) override
    {
        if (!alac_)
            return read_pcm(static_cast<uint8_t*>(dst), frames);
        uint8_t* out = static_cast<uint8_t*>(dst);
        uint32_t fb = frame_bytes(fmt_);
        uint32_t done = 0;
        while (done < frames && out_left_ > 0) {
            if (pend_pos_ >= pend_frames_) {
                if (!decode_packet())
                    break;
                continue;
            }
            uint32_t avail = pend_frames_ - pend_pos_;
            if (skip_left_) {
                uint32_t s = uint32_t(std::min<uint64_t>(avail, skip_left_));
                skip_left_ -= s;
                pend_pos_ += s;
                continue;
            }
            uint32_t n = uint32_t(std::min<uint64_t>(std::min(avail, frames - done), out_left_));
            memcpy(out + size_t(done) * fb, pend_ + size_t(pend_pos_) * fb, size_t(n) * fb);
            pend_pos_ += n;
            done += n;
            out_left_ -= n;
        }
        return done;
    }

    bool seek(uint64_t frame) override
    {
        if (frame > length_)
            return false;
        if (!alac_) {
            if (!src_->seek(int64_t(info_.data_offset + frame * info_.bytes_per_packet)))
                return false;
            out_left_ = length_ - frame;
            return true;
        }
        uint64_t t = frame + info_.priming;
        uint64_t packet = t / info_.frames_per_packet;
        if (packet >= info_.sizes.size())
            return false;
        out_left_ = length_ - frame;
        next_ = uint32_t(packet);
        next_off_ = caf_packet_offset(info_, next_);
        skip_left_ = t - packet * info_.frames_per_packet;
        pend_frames_ = pend_pos_ = 0;
        return true;
    }

private:
    static int32_t sample(const uint8_t* s, uint32_t n, bool le, bool real)
    {
        uint64_t v = 0;
        for (uint32_t k = 0; k < n; k++)
            v |= uint64_t(s[le ? k : n - 1 - k]) << (8 * k);
        if (!real)
            return int32_t(uint32_t(v) << (32 - 8 * n));
        return n == 8 ? f64_s32(v) : f32_s32(uint32_t(v));
    }
    int64_t read_pcm(uint8_t* out, uint32_t frames)
    {
        uint32_t bpp = info_.bytes_per_packet, done = 0;
        bool le = info_.flags & 2, real = info_.flags & 1;
        while (done < frames && out_left_ > 0) {
            uint32_t n = uint32_t(std::min<uint64_t>(std::min(frames - done, 4096u), out_left_));
            raw_.resize(size_t(n) * bpp);
            int64_t got = src_->read(raw_.data(), int64_t(raw_.size())) / bpp;
            if (got <= 0)
                break;
            uint32_t samples = uint32_t(got) * info_.channels;
            const uint8_t* s = raw_.data();
            if (container_ == 2) {
                int16_t* d = reinterpret_cast<int16_t*>(out) + size_t(done) * info_.channels;
                for (uint32_t i = 0; i < samples; i++, s += 2)
                    d[i] = int16_t(le ? s[0] | s[1] << 8 : s[0] << 8 | s[1]);
            } else {
                int32_t* d = reinterpret_cast<int32_t*>(out) + size_t(done) * info_.channels;
                for (uint32_t i = 0; i < samples; i++, s += container_)
                    d[i] = sample(s, container_, le, real);
            }
            done += uint32_t(got);
            out_left_ -= uint64_t(got);
            if (uint32_t(got) < n)
                break;
        }
        return done;
    }

    bool decode_packet()
    {
        if (next_ >= info_.sizes.size())
            return false;
        uint32_t size = info_.sizes[next_];
        if (!src_->seek(int64_t(next_off_)) || src_->read(packet_.data(), size) != int64_t(size))
            return false;
        next_++;
        next_off_ += size;
        uint32_t n = 0;
        if (!alac_decode(alac_, packet_.data(), size, pend_, n))
            return false;
        pend_frames_ = n;
        pend_pos_ = 0;
        return true;
    }

    Source* src_ = nullptr;
    CafInfo info_;
    AlacCtx* alac_ = nullptr;
    AlacConfig cfg_{};
    uint32_t container_ = 0;
    std::vector<uint8_t> packet_;
    std::vector<uint8_t> raw_;
    const uint8_t* pend_ = nullptr;
    uint32_t pend_frames_ = 0;
    uint32_t pend_pos_ = 0;
    uint32_t next_ = 0;
    uint64_t next_off_ = 0;
    uint64_t skip_left_ = 0;
    uint64_t out_left_ = 0;
};

}

std::unique_ptr<Decoder> make_caf()
{
    return std::unique_ptr<Decoder>(new CafDecoder());
}

}
