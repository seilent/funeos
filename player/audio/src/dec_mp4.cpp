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
constexpr uint32_t kMaxSample = 1u << 20;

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
        if (!mp4_parse(src, info_, err) || !samples_.open(src, info_, seek_ ? &seek_->mp4 : &own_, err))
            return false;
        if (!samples_.count()) {
            err = "no samples";
            return false;
        }
        if (!samples_.seek(0)) {
            err = "bad sample table";
            return false;
        }
        info_.total = samples_.total();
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
            packet_frames_ = ai.frame_length;
            fmt_.rate = ai.rate;
            fmt_.channels = uint8_t(ai.channels);
            fmt_.bits = 16;
            fmt_.bytes = kLossyBytes;
        } else if (info_.codec == fourcc("alac")) {
            alac_ = alac_new(info_.config.data(), uint32_t(info_.config.size()), alac_cfg_);
            if (!alac_) {
                err = "alac config rejected";
                return false;
            }
            const AlacConfig& c = alac_cfg_;
            packet_frames_ = c.frame_length;
            fmt_.rate = c.sample_rate;
            fmt_.channels = uint8_t(c.channels);
            fmt_.bits = uint8_t(c.bit_depth);
            fmt_.bytes = pcm_bytes(c.bit_depth);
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

    Lossy lossy() const override
    {
        if (alac_)
            return {};
        uint64_t sum = uint64_t(info_.stsz.fixed) * info_.stsz.count;
        for (uint16_t n : info_.sizes16)
            sum += n;
        for (uint32_t n : info_.sizes32)
            sum += n;
        return {LossyKind::Aac, length_ ? uint32_t(sum * 8 * fmt_.rate / length_ / 1000) : 0};
    }
    uint64_t end_slack() const override { return samples_.pos() < samples_.count() ? 0 : packet_frames_; }

    bool seek(uint64_t frame) override
    {
        if (frame > length_)
            return false;
        uint64_t t = frame + skip_total_;
        if (info_.timescale && info_.timescale != fmt_.rate)
            t = t * info_.timescale / fmt_.rate;
        uint64_t start_time = 0;
        uint32_t idx = 0;
        if (!samples_.sample_at(t, idx, start_time))
            return false;
        if (aac_ && idx > 0) {
            idx--;
            start_time -= samples_.delta_of(idx);
        }
        if (idx >= samples_.count() || !samples_.seek(idx))
            return false;
        pend_frames_ = pend_pos_ = 0;
        if (aac_ && idx == 0) {
            std::unique_ptr<AacCore> fresh = make_aac_core();
            if (fresh->open_asc(info_.config.data(), uint32_t(info_.config.size())) != AacStep::Ok)
                return false;
            aac_ = std::move(fresh);
        } else if (aac_) {
            aac_->flush();
        }
        uint64_t skip = (frame + skip_total_);
        uint64_t start_frames = start_time;
        if (info_.timescale && info_.timescale != fmt_.rate)
            start_frames = start_time * fmt_.rate / info_.timescale;
        skip_left_ = skip - start_frames;
        out_left_ = length_ - frame;
        return true;
    }

private:
    bool read_packet(uint32_t& size)
    {
        uint64_t off;
        if (!samples_.next(off, size))
            return false;
        if (size > kMaxSample) {
            err_ = "sample too large";
            return false;
        }
        if (packet_.size() < size_t(size) + 8)
            packet_.resize(size_t(size) + 8);
        if (!src_->seek(int64_t(off)))
            return false;
        return src_->read(packet_.data(), size) == int64_t(size);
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
            if (samples_.pos() < samples_.count()) {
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
            if (fmt_.rate && aac_->info().rate != fmt_.rate) {
                err_ = "aac rate changed";
                return false;
            }
            pend_ = pcm_.data();
            pend_frames_ = frames;
            pend_pos_ = 0;
            return true;
        }
    }

    Source* src_ = nullptr;
    Mp4Info info_;
    Mp4Points own_;
    Mp4Samples samples_;
    std::unique_ptr<AacCore> aac_;
    AlacCtx* alac_ = nullptr;
    AlacConfig alac_cfg_{};
    std::vector<uint8_t> packet_;
    std::vector<uint8_t> pcm_;
    const uint8_t* pend_ = nullptr;
    uint32_t pend_frames_ = 0;
    uint32_t pend_pos_ = 0;
    uint32_t packet_frames_ = 0;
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
