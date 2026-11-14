#include <algorithm>
#include <cstring>
#include <vector>
#include "decoder.h"

extern "C" {
#include "global.h"
#include "fixed.h"
#include "stream.h"
#include "frame.h"
#include "synth.h"
}

namespace fa {

namespace {

constexpr uint32_t kDecoderDelay = 529;
constexpr size_t kInBuf = 64 * 1024;
constexpr size_t kStreamIn = 8 * 1024;
constexpr uint32_t kTocSlack = 8;
constexpr uint32_t kTocSteps = 256;

uint32_t be32(const uint8_t* p)
{
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

class Mp3Decoder : public Decoder {
public:
    Mp3Decoder() : in_(kInBuf + MAD_BUFFER_GUARD) {}
    ~Mp3Decoder() override { finish(); }

    bool open(Source* src, std::string& err) override
    {
        src_ = src;
        uint8_t h[10];
        if (src_->pread(h, 10, 0) == 10 && !memcmp(h, "ID3", 3)) {
            uint32_t sz = (h[6] & 0x7f) << 21 | (h[7] & 0x7f) << 14 | (h[8] & 0x7f) << 7 | (h[9] & 0x7f);
            data_start_ = 10 + int64_t(sz) + ((h[5] & 0x10) ? 10 : 0);
        }
        StreamSource* ss = dynamic_cast<StreamSource*>(src);
        place_ = ss && !ss->timed();
        restart(data_start_);
        if (!next_frame(true)) {
            err = "no mp3 frame";
            return false;
        }
        first_at_ = frame_at();
        const mad_header& hd = frame_.header;
        if (hd.layer != MAD_LAYER_III) {
            err = "not layer 3";
            return false;
        }
        fmt_.rate = hd.samplerate;
        fmt_.channels = uint8_t(MAD_NCHANNELS(&hd));
        fmt_.bits = 24;
        fmt_.bytes = 4;
        spf_ = (hd.flags & MAD_FLAG_LSF_EXT) ? 576 : 1152;
        xing_ = parse_xing();
        if (xing_)
            xing_len_ = stream_.next_frame - stream_.this_frame;
        if (place_ && !toc_ok_) {
            measure();
            restart(first_at_);
            if (!next_frame(true)) {
                err = "no mp3 frame";
                return false;
            }
        }
        if (xing_) {
            have_synth_ = false;
        } else {
            mad_synth_frame(&synth_, &frame_);
            have_synth_ = true;
            synth_pos_ = 0;
        }
        if (xing_ && frames_) {
            uint64_t decoded = uint64_t(frames_) * spf_;
            if (have_lame_) {
                skip_total_ = enc_delay_ + kDecoderDelay;
                uint64_t trim = uint64_t(enc_delay_) + std::max<uint32_t>(enc_padding_, kDecoderDelay);
                length_ = decoded > trim ? decoded - trim : 0;
            } else {
                length_ = decoded;
            }
        }
        skip_left_ = skip_total_;
        out_left_ = length_ ? length_ : UINT64_MAX;
        return true;
    }

    int64_t read(void* dst, uint32_t frames) override
    {
        int32_t* out = static_cast<int32_t*>(dst);
        uint32_t done = 0;
        while (done < frames && out_left_ > 0) {
            if (!have_synth_ || synth_pos_ >= synth_.pcm.length) {
                if (!next_frame(false))
                    break;
                mad_synth_frame(&synth_, &frame_);
                have_synth_ = true;
                synth_pos_ = 0;
                continue;
            }
            uint32_t avail = synth_.pcm.length - synth_pos_;
            if (skip_left_) {
                uint32_t s = uint32_t(std::min<uint64_t>(avail, skip_left_));
                skip_left_ -= s;
                synth_pos_ += s;
                continue;
            }
            uint32_t n = std::min<uint32_t>(avail, frames - done);
            n = uint32_t(std::min<uint64_t>(n, out_left_));
            const mad_fixed_t* l = synth_.pcm.samples[0] + synth_pos_;
            const mad_fixed_t* r = synth_.pcm.samples[fmt_.channels > 1 ? 1 : 0] + synth_pos_;
            int32_t* o = out + size_t(done) * fmt_.channels;
            for (uint32_t i = 0; i < n; i++) {
                *o++ = conv(l[i]);
                if (fmt_.channels > 1)
                    *o++ = conv(r[i]);
            }
            synth_pos_ += n;
            done += n;
            out_left_ -= n;
        }
        if (clamped_) {
            clamped_ = false;
            if (!done) {
                err_ = "no frame at the end";
                return -1;
            }
        }
        return !done && read_err_ ? -1 : int64_t(done);
    }

    uint64_t end_slack() const override { return slack_; }

    bool seek(uint64_t frame) override
    {
        if (length_ && frame > length_)
            return false;
        uint64_t t = frame + skip_total_;
        uint64_t k = t / spf_;
        uint64_t start = k > 3 ? k - 3 : 0;
        slack_ = 0;
        if (place_ && start > 0 && place(start, t, frame))
            return true;
        restart(data_start_);
        if (!next_frame(true))
            return false;
        uint64_t idx = 0;
        if (!xing_) {
            if (start == 0) {
                mad_synth_frame(&synth_, &frame_);
                have_synth_ = true;
                synth_pos_ = 0;
            }
            idx = 1;
        }
        if (!length_) {
            int64_t at[4] = {frame_at(), 0, 0, 0};
            bool past = false;
            while (idx <= k) {
                if (!next_frame(false, true)) {
                    if (!eof_ || read_err_ || !idx)
                        return false;
                    t = idx * spf_ - 1;
                    k = idx - 1;
                    past = true;
                    break;
                }
                at[idx % 4] = frame_at();
                idx++;
            }
            start = k > 3 ? k - 3 : 0;
            restart(at[start % 4]);
            clamped_ = past;
            skip_left_ = t - start * spf_;
            out_left_ = UINT64_MAX;
            return true;
        }
        while (idx < start) {
            if (!next_frame(false, true))
                return false;
            idx++;
        }
        skip_left_ = t - start * spf_;
        out_left_ = length_ ? length_ - frame : UINT64_MAX;
        return true;
    }

private:
    static int32_t conv(mad_fixed_t v)
    {
        if (v >= MAD_F_ONE)
            v = MAD_F_ONE - 1;
        if (v < -MAD_F_ONE)
            v = -MAD_F_ONE;
        return int32_t(uint32_t(v) << (31 - MAD_F_FRACBITS));
    }

    void finish()
    {
        if (inited_) {
            mad_synth_finish(&synth_);
            mad_frame_finish(&frame_);
            mad_stream_finish(&stream_);
            inited_ = false;
        }
    }

    int64_t frame_at() const { return in_base_ + (stream_.this_frame - in_.data()); }

    int64_t audio_at() const { return xing_ ? first_at_ + xing_len_ : first_at_; }

    uint32_t toc_slack() const { return std::max<uint32_t>(kTocSlack, frames_ / kTocSteps + 2); }

    bool measure()
    {
        if (avg_ > 0)
            return true;
        if (xing_ && frames_ && bytes_ > xing_len_) {
            avg_ = double(bytes_ - xing_len_) / frames_;
            avg_exact_ = !xvbr_;
            return true;
        }
        restart(audio_at());
        if (!next_frame(false, true))
            return false;
        int64_t a = frame_at(), b = a;
        int n = 0;
        while (n < 16 && next_frame(false, true)) {
            b = frame_at();
            n++;
        }
        if (!n)
            return false;
        measured_ = n;
        avg_ = double(b - a) / n;
        return avg_ > 0;
    }

    int64_t byte_of(uint64_t idx) const
    {
        if (toc_ok_ && frames_) {
            double pct = std::min(99.999, double(idx) * 100.0 / frames_);
            int i = int(pct);
            double fa = toc_[i], fb = i < 99 ? toc_[i + 1] : 256;
            double rel = (fa + (fb - fa) * (pct - i)) / 256.0 * double(bytes_);
            return first_at_ + int64_t(rel);
        }
        return audio_at() + int64_t(double(idx) * avg_);
    }

    uint64_t index_of(int64_t at) const
    {
        if (toc_ok_ && frames_ && bytes_) {
            double rel = double(at - first_at_) * 256.0 / double(bytes_);
            int i = 0;
            while (i < 99 && toc_[i + 1] <= rel)
                i++;
            double fa = toc_[i], fb = i < 99 ? toc_[i + 1] : 256;
            double pct = i + (fb > fa ? std::min(1.0, std::max(0.0, (rel - fa) / (fb - fa))) : 0.0);
            return uint64_t(pct * frames_ / 100.0 + 0.5);
        }
        return at > audio_at() ? uint64_t(double(at - audio_at()) / avg_ + 0.5) : 0;
    }

    bool place(uint64_t start, uint64_t t, uint64_t frame)
    {
        if (!toc_ok_ && !measure())
            return false;
        uint64_t walk = std::max<uint64_t>(1, 3ull * fmt_.rate / spf_);
        uint64_t from = !toc_ok_ ? start : start > walk / 2 ? start - walk / 2 : 0;
        int64_t pos = 0;
        uint64_t idx = 0;
        for (int tries = 0;; tries++) {
            int64_t at = byte_of(from) - (toc_ok_ ? 0 : int64_t(avg_ / 2));
            if (at <= audio_at())
                return false;
            restart(at);
            if (!next_frame(false, true))
                return false;
            pos = frame_at();
            idx = index_of(pos);
            if (idx <= start)
                break;
            if (tries || from == 0)
                return false;
            from = from > walk ? from - walk : 0;
        }
        for (uint64_t n = 0; idx < start && n < walk; n++) {
            if (!next_frame(false, true))
                return false;
            pos = frame_at();
            idx++;
        }
        if (idx < start)
            return false;
        restart(pos);
        uint64_t drift = toc_ok_ || xvbr_ || avg_exact_ ? 0 : uint64_t(2.0 * start / (measured_ * avg_)) + 2;
        uint64_t spread = toc_ok_ ? toc_slack() : avg_exact_ ? 1 : std::max<uint64_t>(kTocSlack, drift);
        slack_ = toc_ok_      ? spread * spf_
                 : xvbr_      ? UINT64_MAX
                 : avg_exact_ ? 0
                              : spread * spf_;
        skip_left_ = t - start * spf_;
        out_left_ = length_ && (toc_ok_ || !xvbr_) ? length_ - frame + spread * spf_ : UINT64_MAX;
        return true;
    }

    void restart(int64_t at)
    {
        finish();
        mad_stream_init(&stream_);
        mad_frame_init(&frame_);
        mad_synth_init(&synth_);
        inited_ = true;
        src_->seek(at);
        in_base_ = at;
        eof_ = false;
        read_err_ = false;
        clamped_ = false;
        have_synth_ = false;
        synth_pos_ = 0;
    }

    bool refill()
    {
        if (eof_)
            return false;
        size_t keep = 0;
        if (stream_.next_frame) {
            keep = size_t(stream_.bufend - stream_.next_frame);
            in_base_ += stream_.next_frame - in_.data();
            memmove(in_.data(), stream_.next_frame, keep);
        }
        size_t cap = place_ ? kStreamIn : kInBuf;
        int64_t r = src_->read(in_.data() + keep, int64_t(cap > keep ? cap - keep : 0));
        if (r <= 0) {
            eof_ = true;
            read_err_ = r < 0;
            memset(in_.data() + keep, 0, MAD_BUFFER_GUARD);
            r = MAD_BUFFER_GUARD;
        }
        mad_stream_buffer(&stream_, in_.data(), keep + size_t(r));
        stream_.error = MAD_ERROR_NONE;
        return true;
    }

    bool next_frame(bool first, bool header_only = false)
    {
        for (;;) {
            if (!stream_.buffer || stream_.error == MAD_ERROR_BUFLEN) {
                if (!refill())
                    return false;
            }
            int rc = header_only ? mad_header_decode(&frame_.header, &stream_) : mad_frame_decode(&frame_, &stream_);
            if (rc == 0) {
                if (header_only)
                    frame_.header.flags &= ~MAD_FLAG_INCOMPLETE;
                if (first && frame_.header.layer != MAD_LAYER_III)
                    continue;
                return true;
            }
            if (stream_.error == MAD_ERROR_BUFLEN)
                continue;
            if (!MAD_RECOVERABLE(stream_.error))
                return false;
            if (stream_.error == MAD_ERROR_BADDATAPTR && !first) {
                mad_frame_mute(&frame_);
                return true;
            }
        }
    }

    bool parse_xing()
    {
        const mad_header& hd = frame_.header;
        const uint8_t* f = stream_.this_frame;
        const uint8_t* end = stream_.next_frame;
        bool lsf = hd.flags & MAD_FLAG_LSF_EXT;
        bool mono = MAD_NCHANNELS(&hd) == 1;
        size_t side = lsf ? (mono ? 9 : 17) : (mono ? 17 : 32);
        const uint8_t* p = f + 4 + side;
        if (p + 8 > end || (memcmp(p, "Xing", 4) && memcmp(p, "Info", 4)))
            return false;
        xvbr_ = !memcmp(p, "Xing", 4);
        uint32_t flags = be32(p + 4);
        const uint8_t* q = p + 8;
        if (flags & 1) {
            if (q + 4 > end)
                return true;
            frames_ = be32(q);
            q += 4;
        }
        if (flags & 2) {
            if (q + 4 <= end)
                bytes_ = be32(q);
            q += 4;
        }
        if (flags & 4) {
            if (q + 100 <= end) {
                memcpy(toc_, q, 100);
                toc_ok_ = xvbr_ && bytes_ > 0;
            }
            q += 100;
        }
        if (flags & 8)
            q += 4;
        if (q + 24 <= end && q[0] != 0) {
            have_lame_ = true;
            enc_delay_ = uint32_t(q[21]) << 4 | q[22] >> 4;
            enc_padding_ = uint32_t(q[22] & 0x0f) << 8 | q[23];
        }
        return true;
    }

    Source* src_ = nullptr;
    std::vector<uint8_t> in_;
    mad_stream stream_{};
    mad_frame frame_{};
    mad_synth synth_{};
    bool inited_ = false;
    bool eof_ = false;
    bool read_err_ = false;
    bool clamped_ = false;
    int64_t in_base_ = 0;
    bool have_synth_ = false;
    uint32_t synth_pos_ = 0;
    int64_t data_start_ = 0;
    uint32_t spf_ = 1152;
    bool xing_ = false;
    uint32_t frames_ = 0;
    bool have_lame_ = false;
    uint32_t enc_delay_ = 0;
    uint32_t enc_padding_ = 0;
    uint64_t skip_total_ = 0;
    uint64_t skip_left_ = 0;
    uint64_t out_left_ = UINT64_MAX;
    bool place_ = false, toc_ok_ = false, avg_exact_ = false, xvbr_ = false;
    uint64_t slack_ = 0;
    int measured_ = 0;
    int64_t first_at_ = 0, xing_len_ = 0;
    uint32_t bytes_ = 0;
    uint8_t toc_[100] = {};
    double avg_ = 0;
};

}

std::unique_ptr<Decoder> make_mp3()
{
    return std::unique_ptr<Decoder>(new Mp3Decoder());
}

}
