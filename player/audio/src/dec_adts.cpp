#include <algorithm>
#include <cstring>
#include <vector>
#include "aac.h"
#include "decoder.h"

namespace fa {

namespace {

constexpr uint32_t kAdtsHeader = 7;
constexpr uint32_t kAdtsMax = 8191;
constexpr uint32_t kAdtsUnit = 1024;
constexpr int64_t kLookBytes = 60 * 1024;
constexpr uint32_t kAacOpenUnits = 4;

uint32_t frame_len(const uint8_t* h) { return uint32_t(h[3] & 3) << 11 | uint32_t(h[4]) << 3 | h[5] >> 5; }

class AdtsDecoder : public Decoder {
public:
    bool open(Source* src, std::string& err) override
    {
        src_ = src;
        StreamSource* ss = dynamic_cast<StreamSource*>(src);
        endless_ = ss && ss->endless();
        if (!ss || (!endless_ && (!ss->timed() || !ss->length_frames()))) {
            err = "format not declared";
            return false;
        }
        uint64_t start = endless_ ? 0 : ss->start_frame(), delay = endless_ ? 0 : ss->delay_frames();
        length_ = endless_ ? 0 : ss->length_frames();
        aac_ = make_aac_core();
        if (aac_->open_adts() != AacStep::Ok) {
            err = "aac open failed";
            return false;
        }
        frame_.resize(kAdtsMax);
        pcm_.resize(2048 * 8);
        if (!decode_frame(kAacOpenUnits)) {
            err = err_;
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
        fmt_.bytes = kLossyBytes;
        if ((!endless_ && delay >= length_) || delay > uint64_t(kTimedSlackMs) * fmt_.rate / 1000) {
            err = "adts delay out of range";
            return false;
        }
        skip_left_ = start ? 0 : delay;
        out_left_ = endless_ ? UINT64_MAX : length_ > start ? length_ - start : 0;
        return true;
    }

    int64_t read(void* dst, uint32_t frames) override
    {
        uint8_t* out = static_cast<uint8_t*>(dst);
        uint32_t fb = frame_bytes(fmt_);
        uint32_t done = 0;
        while (done < frames && out_left_ > 0 && !failed_) {
            if (pend_pos_ >= pend_frames_) {
                failed_ = !decode_frame(UINT32_MAX);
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
            memcpy(out + size_t(done) * fb, pcm_.data() + size_t(pend_pos_) * fb, size_t(n) * fb);
            pend_pos_ += n;
            done += n;
            out_left_ -= n;
        }
        return done || !failed_ ? int64_t(done) : -1;
    }

    bool seek(uint64_t) override { return false; }
    Lossy lossy() const override
    {
        if (!kbps_)
            kbps_ = look();
        return {LossyKind::Aac, kbps_};
    }

private:
    uint32_t look() const
    {
        StreamSource* ss = dynamic_cast<StreamSource*>(src_);
        int64_t from = src_->tell(), off = from;
        uint64_t sum = 0, squares = 0;
        uint8_t h[kAdtsHeader];
        while (off + int64_t(kAdtsHeader) <= from + kLookBytes) {
            if (ss->copy_at(h, kAdtsHeader, off) != int64_t(kAdtsHeader)) {
                if (ss->ready(kLookBytes) == Ready::Wait)
                    return 0;
                break;
            }
            uint32_t len = frame_len(h);
            if (h[0] != 0xff || (h[1] & 0xf6) != 0xf0 || len <= kAdtsHeader)
                return 0;
            uint64_t n = len - kAdtsHeader;
            sum += n;
            squares += n * n;
            off += len;
        }
        return sum ? uint32_t(squares * 8 * fmt_.rate / (sum * kAdtsUnit) / 1000) : 0;
    }

    bool decode_frame(uint32_t units)
    {
        int16_t* pcm = reinterpret_cast<int16_t*>(pcm_.data());
        uint32_t cap = uint32_t(pcm_.size() / sizeof(int16_t)), fed = 0;
        for (;;) {
            uint32_t frames = 0;
            if (ended_) {
                if (aac_->drain(pcm, cap, frames) != AacStep::Ok) {
                    err_ = "aac frame failed";
                    return false;
                }
                if (!frames && endless_ && pend_frames_) {
                    pend_frames_ = pend_pos_ = 0;
                    out_left_ = 0;
                    return true;
                }
                if (!frames) {
                    err_ = "adts stream ends early";
                    return false;
                }
            } else {
                uint8_t* h = frame_.data();
                int64_t got = src_->read(h, kAdtsHeader);
                if (got == 0) {
                    ended_ = true;
                    continue;
                }
                if (got != int64_t(kAdtsHeader)) {
                    err_ = "adts frame cut";
                    return false;
                }
                if (fed == units) {
                    err_ = "aac frame failed";
                    return false;
                }
                if (h[0] != 0xff || (h[1] & 0xf6) != 0xf0) {
                    err_ = "adts sync lost";
                    return false;
                }
                if (!(h[1] & 1)) {
                    err_ = "adts crc frame";
                    return false;
                }
                uint32_t asc = uint32_t(h[2] & 0xfd) << 2 | h[3] >> 6;
                uint32_t len = frame_len(h);
                if ((h[6] & 3) || len <= kAdtsHeader) {
                    err_ = "adts frame header bad";
                    return false;
                }
                if (asc_ != UINT32_MAX && asc != asc_) {
                    err_ = "adts config changed";
                    return false;
                }
                asc_ = asc;
                if (src_->read(h + kAdtsHeader, len - kAdtsHeader) != int64_t(len - kAdtsHeader)) {
                    err_ = "adts frame cut";
                    return false;
                }
                fed++;
                AacStep s = aac_->decode(h, len, pcm, cap, frames);
                if (s != AacStep::Ok) {
                    err_ = s == AacStep::Fill ? "aac fill failed" : "aac frame failed";
                    return false;
                }
                if (!frames)
                    continue;
            }
            AacInfo ai = aac_->info();
            if (fmt_.channels && (ai.channels != fmt_.channels || ai.rate != fmt_.rate)) {
                err_ = "adts config changed";
                return false;
            }
            pend_frames_ = frames;
            pend_pos_ = 0;
            return true;
        }
    }

    Source* src_ = nullptr;
    std::unique_ptr<AacCore> aac_;
    std::vector<uint8_t> frame_;
    std::vector<uint8_t> pcm_;
    uint32_t asc_ = UINT32_MAX;
    mutable uint32_t kbps_ = 0;
    uint32_t pend_frames_ = 0;
    uint32_t pend_pos_ = 0;
    uint64_t skip_left_ = 0;
    uint64_t out_left_ = 0;
    bool failed_ = false;
    bool ended_ = false;
    bool endless_ = false;
};

}

bool adts_asc(const uint8_t* h, uint32_t n, uint8_t asc[2])
{
    if (n < kAdtsHeader || h[0] != 0xff || (h[1] & 0xf6) != 0xf0 || !(h[1] & 1))
        return false;
    uint32_t len = frame_len(h);
    if ((h[6] & 3) || len <= kAdtsHeader)
        return false;
    uint32_t aot = (h[2] >> 6) + 1, sfi = (h[2] >> 2) & 15, chan = uint32_t(h[2] & 1) << 2 | h[3] >> 6;
    if (sfi >= 13 || !chan)
        return false;
    asc[0] = uint8_t(aot << 3 | sfi >> 1);
    asc[1] = uint8_t((sfi & 1) << 7 | chan << 3);
    return true;
}

std::unique_ptr<Decoder> make_adts()
{
    return std::unique_ptr<Decoder>(new AdtsDecoder());
}

}
