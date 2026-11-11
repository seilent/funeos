#include <algorithm>
#include <cstring>
#include <vector>
#include "aac.h"
#include "alac.h"
#include "decoder.h"
#include "mp4.h"

namespace fa {

namespace {

constexpr uint32_t kAacOpenUnits = 4;

class Mp4Decoder : public Decoder {
public:
    ~Mp4Decoder() override
    {
        if (alac_)
            alac_free(alac_);
    }

    bool open(Source* src, std::string& err) override
    {
        src_ = src;
        if (!mp4_parse(src, info_, err))
            return false;
        if (info_.sizes.empty()) {
            err = "no samples";
            return false;
        }
        uint32_t maxsz = *std::max_element(info_.sizes.begin(), info_.sizes.end());
        if (maxsz > (8u << 20)) {
            err = "sample too large";
            return false;
        }
        packet_.resize(maxsz + 8);
        mp4_trim(info_, skip_total_, length_);
        if (info_.codec == fourcc("mp4a")) {
            aac_ = make_aac_core();
            AacStep s = aac_->open_asc(info_.config.data(), uint32_t(info_.config.size()));
            if (s != AacStep::Ok) {
                err = s == AacStep::Open ? "aac open failed" : "aac config rejected";
                return false;
            }
            pcm_.resize(2048 * 8);
            if (!decode_aac(kAacOpenUnits)) {
                err = "aac first frame failed";
                return false;
            }
            AacInfo ai = aac_->info();
            if (ai.aot != kAacLc) {
                err = "aac profile is not lc";
                return false;
            }
            fmt_.rate = ai.rate;
            fmt_.channels = uint8_t(ai.channels);
            fmt_.bits = 16;
            fmt_.bytes = 2;
        } else if (info_.codec == fourcc("alac")) {
            alac_ = alac_new(info_.config.data(), uint32_t(info_.config.size()), alac_cfg_);
            if (!alac_) {
                err = "alac config rejected";
                return false;
            }
            const AlacConfig& c = alac_cfg_;
            fmt_.rate = c.sample_rate;
            fmt_.channels = uint8_t(c.channels);
            fmt_.bits = uint8_t(c.bit_depth);
            fmt_.bytes = c.bit_depth <= 16 ? 2 : 4;
            if (!decode_packet()) {
                err = "alac first frame failed";
                return false;
            }
        } else {
            err = "unsupported mp4 codec";
            return false;
        }
        if (info_.timescale && info_.timescale != fmt_.rate) {
            skip_total_ = skip_total_ * fmt_.rate / info_.timescale;
            length_ = length_ * fmt_.rate / info_.timescale;
        }
        skip_left_ = skip_total_;
        out_left_ = length_;
        return true;
    }

    int64_t read(void* dst, uint32_t frames) override
    {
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
            uint32_t n = std::min(avail, frames - done);
            n = uint32_t(std::min<uint64_t>(n, out_left_));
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
        uint64_t t = frame + skip_total_;
        if (info_.timescale && info_.timescale != fmt_.rate)
            t = t * info_.timescale / fmt_.rate;
        uint64_t start_time = 0;
        uint32_t idx = 0;
        for (const auto& e : info_.stts) {
            uint64_t span = uint64_t(e.first) * e.second;
            if (e.second && t < start_time + span) {
                uint32_t k = uint32_t((t - start_time) / e.second);
                idx += k;
                start_time += uint64_t(k) * e.second;
                break;
            }
            idx += e.first;
            start_time += span;
        }
        if (aac_ && idx > 0) {
            idx--;
            start_time -= packet_duration(idx);
        }
        if (idx >= info_.sizes.size())
            return false;
        next_ = idx;
        pend_frames_ = pend_pos_ = 0;
        if (aac_)
            aac_->flush();
        uint64_t skip = (frame + skip_total_);
        uint64_t start_frames = start_time;
        if (info_.timescale && info_.timescale != fmt_.rate)
            start_frames = start_time * fmt_.rate / info_.timescale;
        skip_left_ = skip - start_frames;
        out_left_ = length_ - frame;
        return true;
    }

private:
    uint64_t packet_duration(uint32_t idx) const
    {
        uint32_t i = 0;
        for (const auto& e : info_.stts) {
            if (idx < i + e.first)
                return e.second;
            i += e.first;
        }
        return 0;
    }

    bool read_packet(uint32_t& size)
    {
        if (next_ >= info_.sizes.size())
            return false;
        size = info_.sizes[next_];
        if (!src_->seek(int64_t(info_.offsets[next_])))
            return false;
        if (src_->read(packet_.data(), size) != int64_t(size))
            return false;
        next_++;
        return true;
    }

    bool decode_packet()
    {
        if (aac_)
            return decode_aac(UINT32_MAX);
        uint32_t size;
        if (!read_packet(size))
            return false;
        uint32_t n = 0;
        if (!alac_decode(alac_, packet_.data(), size, pend_, n))
            return false;
        pend_frames_ = n;
        pend_pos_ = 0;
        return true;
    }

    bool decode_aac(uint32_t units)
    {
        int16_t* pcm = reinterpret_cast<int16_t*>(pcm_.data());
        uint32_t cap = uint32_t(pcm_.size() / sizeof(int16_t)), fed = 0;
        for (;;) {
            uint32_t frames = 0, size;
            AacStep s;
            if (next_ < info_.sizes.size()) {
                if (fed == units || !read_packet(size))
                    return false;
                fed++;
                s = aac_->decode(packet_.data(), size, pcm, cap, frames);
            } else {
                s = aac_->drain(pcm, cap, frames);
                if (s == AacStep::Ok && !frames)
                    return false;
            }
            if (s != AacStep::Ok)
                return false;
            if (!frames)
                continue;
            if (fmt_.channels && aac_->info().channels != fmt_.channels)
                return false;
            pend_ = pcm_.data();
            pend_frames_ = frames;
            pend_pos_ = 0;
            return true;
        }
    }

    Source* src_ = nullptr;
    Mp4Info info_;
    std::unique_ptr<AacCore> aac_;
    AlacCtx* alac_ = nullptr;
    AlacConfig alac_cfg_{};
    std::vector<uint8_t> packet_;
    std::vector<uint8_t> pcm_;
    const uint8_t* pend_ = nullptr;
    uint32_t pend_frames_ = 0;
    uint32_t pend_pos_ = 0;
    uint32_t next_ = 0;
    uint64_t skip_total_ = 0;
    uint64_t skip_left_ = 0;
    uint64_t out_left_ = 0;
};

}

std::unique_ptr<Decoder> make_mp4()
{
    return std::unique_ptr<Decoder>(new Mp4Decoder());
}

}
