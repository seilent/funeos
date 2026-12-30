#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>
#include "decoder.h"
#include "seekidx.h"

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
constexpr int64_t kEndlessIn = 2 * 1024;
constexpr uint32_t kTocSlack = 8;
constexpr uint32_t kTocSteps = 256;

uint32_t be32(const uint8_t* p)
{
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

constexpr uint32_t kTocFloor = 32u << 20;
constexpr double kLineSlack = 4;
constexpr uint64_t kLineRun = 64;
constexpr uint64_t kCbrBack = 4;
constexpr int kSyncTries = 8;

std::atomic<uint32_t> g_toc_floor{kTocFloor};

uint32_t be16(const uint8_t* p)
{
    return uint32_t(p[0]) << 8 | p[1];
}

class Mp3Decoder : public Decoder {
public:
    explicit Mp3Decoder(int64_t start) : in_(kInBuf + MAD_BUFFER_GUARD), data_start_(start) {}
    ~Mp3Decoder() override { finish(); }

    bool open(Source* src, std::string& err) override
    {
        src_ = src;
        StreamSource* ss = dynamic_cast<StreamSource*>(src);
        small_ = ss && !ss->timed();
        endless_ = ss && ss->endless();
        place_ = small_ && !endless_;
        local_ = !ss;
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
        fmt_.bytes = kMp3Bytes;
        spf_ = (hd.flags & MAD_FLAG_LSF_EXT) ? 576 : 1152;
        xing_ = parse_xing();
        if (!xing_ && parse_vbri())
            xing_ = vbri_ = xvbr_ = true;
        if (xing_)
            xing_len_ = stream_.next_frame - stream_.this_frame;
        br_ = xing_ ? peek_bitrate() : hd.bitrate;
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
        if (xing_ && frames_ && !endless_) {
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
        out_left_ = length_ ? length_ + (vbri_ ? spf_ : 0) : UINT64_MAX;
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

    uint64_t end_slack() const override { return std::max<uint64_t>(slack_, vbri_ ? spf_ : 0); }
    Lossy lossy() const override
    {
        uint64_t n = uint64_t(frames_) * spf_;
        return {LossyKind::Mp3, bytes_ && n ? uint32_t(uint64_t(bytes_) * 8 * fmt_.rate / n / 1000) : uint32_t(br_ / 1000)};
    }

    bool seek(uint64_t frame) override
    {
        if (endless_ || (length_ && frame > length_))
            return false;
        uint64_t t = frame + skip_total_;
        uint64_t k = t / spf_;
        uint64_t start = k > 3 ? k - 3 : 0;
        slack_ = 0;
        Mp3Index* x = index();
        uint64_t idx = 0;
        int64_t from = audio_at();
        bool vbri_near = place_ && start > 0 && vbri_ && vbri_point(start, idx, from, walk_frames());
        if (place_ && start > 0 && !vbri_near && place(start, t, frame))
            return true;
        if (!place_ && start > 0 && !point(x, k, start, idx, from)) {
            if (!exact_ && xvbr_ && toc_seek(start, t))
                return true;
            if (x && !x->at.empty()) {
                uint64_t f = x->frames;
                uint64_t lim = k < f ? start : std::min<uint64_t>(start, f >= 4 ? f - 4 : 0);
                uint64_t p = std::min<uint64_t>(lim / kMp3IndexEvery, x->at.size() - 1);
                int64_t at = int64_t(x->at[p]);
                if (landed(at) && frame_at() == at) {
                    idx = p * kMp3IndexEvery;
                    from = at;
                } else {
                    x->at.clear();
                    x->frames = 0;
                    x->whole = false;
                    x->rebuilt = true;
                    seek_->mp3_posted = 0;
                }
            }
        }
        if (walk_to(x, idx, from, k, t, frame))
            return true;
        return idx && !read_err_ && walk_to(x, 0, audio_at(), k, t, frame);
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

    uint64_t walk_frames() const { return std::max<uint64_t>(1, 3ull * fmt_.rate / spf_); }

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
        uint64_t walk = walk_frames();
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
        size_t cap = small_ ? kStreamIn : kInBuf;
        int64_t want = int64_t(cap > keep ? cap - keep : 0);
        int64_t r = src_->read(in_.data() + keep, endless_ ? std::min(want, kEndlessIn) : want);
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

    Mp3Index* index()
    {
        if (!seek_ || !local_)
            return nullptr;
        Mp3Index& x = seek_->mp3;
        if (!x.at.empty() && x.at[0] != uint64_t(audio_at())) {
            x.at.clear();
            x.frames = 0;
            x.whole = false;
            seek_->mp3_posted = 0;
        }
        return &x;
    }

    void note(Mp3Index* x, uint64_t idx, int64_t at)
    {
        if (!x || x->whole || idx != x->frames)
            return;
        if (idx % kMp3IndexEvery == 0) {
            if (x->at.size() != idx / kMp3IndexEvery)
                return;
            x->at.push_back(uint64_t(at));
        }
        x->frames = idx + 1;
    }

    bool same_kind() const
    {
        const mad_header& h = frame_.header;
        return h.layer == MAD_LAYER_III && h.samplerate == fmt_.rate && MAD_NCHANNELS(&h) == fmt_.channels;
    }

    unsigned long peek_bitrate() const
    {
        mad_stream s = stream_;
        mad_header h;
        mad_header_init(&h);
        return mad_header_decode(&h, &s) == 0 ? h.bitrate : 0;
    }

    void seat(int64_t at)
    {
        if (!stream_.buffer || at < in_base_ || at >= in_base_ + (stream_.bufend - in_.data())) {
            restart(at);
            return;
        }
        size_t off = size_t(at - in_base_);
        size_t len = size_t(stream_.bufend - in_.data());
        memmove(in_.data(), in_.data() + off, len - off);
        finish();
        mad_stream_init(&stream_);
        mad_frame_init(&frame_);
        mad_synth_init(&synth_);
        inited_ = true;
        in_base_ = at;
        mad_stream_buffer(&stream_, in_.data(), len - off);
        stream_.error = MAD_ERROR_NONE;
        clamped_ = false;
        have_synth_ = false;
        synth_pos_ = 0;
    }

    bool landed(int64_t at)
    {
        restart(at);
        for (int i = 0; i < kSyncTries; i++) {
            if (!next_frame(false, true))
                return false;
            if (same_kind())
                return true;
        }
        return false;
    }

    bool point(Mp3Index* x, uint64_t k, uint64_t start, uint64_t& idx, int64_t& from)
    {
        if (x && k < x->frames) {
            uint64_t p = start / kMp3IndexEvery;
            int64_t at = p < x->at.size() ? int64_t(x->at[p]) : -1;
            if (at >= 0 && landed(at) && frame_at() == at) {
                idx = p * kMp3IndexEvery;
                from = at;
                return true;
            }
            x->at.clear();
            x->frames = 0;
            x->whole = false;
            return false;
        }
        if (exact_)
            return false;
        if (vbri_)
            return vbri_point(start, idx, from);
        return !xvbr_ && cbr_point(start, idx, from);
    }

    bool vbri_point(uint64_t start, uint64_t& idx, int64_t& from, uint64_t walk = UINT64_MAX)
    {
        if (vbri_toc_.size() < 2 || !vbri_every_)
            return false;
        uint64_t j = std::min<uint64_t>(start / vbri_every_, vbri_toc_.size() - 1);
        int64_t at = audio_at() + int64_t(vbri_toc_[j]);
        if (start - j * vbri_every_ > walk || !landed(at) || frame_at() != at)
            return false;
        idx = j * vbri_every_;
        from = at;
        return true;
    }

    bool on_line(uint64_t frame, double mean, uint64_t& n, int64_t& at)
    {
        int64_t a = audio_at();
        if (!landed(a + int64_t(double(frame) * mean)) || frame_.header.bitrate != br_)
            return false;
        at = frame_at();
        n = uint64_t(double(at - a) / mean + 0.5);
        return std::fabs(double(at - a) - double(n) * mean) <= kLineSlack;
    }

    bool cbr_point(uint64_t start, uint64_t& idx, int64_t& from)
    {
        if (!br_ || !fmt_.rate || start < kCbrBack)
            return false;
        double mean = double(spf_) / 8 * double(br_) / fmt_.rate;
        uint64_t n;
        int64_t at;
        if (!on_line((start - kCbrBack) * 3 / 7, mean, n, at) || !on_line(start - kCbrBack, mean, n, at) || n > start)
            return false;
        int64_t a = audio_at();
        uint64_t j = n + 1;
        for (; j <= n + kLineRun && next_frame(false, true); j++)
            if (std::fabs(double(frame_at() - a) - double(j) * mean) > kLineSlack)
                return false;
        if (j <= n + kLineRun && (!eof_ || read_err_))
            return false;
        idx = n;
        from = at;
        return true;
    }

    bool toc_seek(uint64_t start, uint64_t t)
    {
        if (!toc_ok_)
            return false;
        int64_t at = byte_of(start);
        if (at - audio_at() <= int64_t(g_toc_floor.load(std::memory_order_relaxed)) || !landed(at))
            return false;
        seat(frame_at());
        slack_ = UINT64_MAX;
        skip_left_ = t - start * spf_;
        out_left_ = UINT64_MAX;
        return true;
    }

    bool walk_to(Mp3Index* x, uint64_t idx, int64_t from, uint64_t k, uint64_t t, uint64_t frame)
    {
        uint64_t first = idx;
        seat(from);
        if (!length_) {
            int64_t at[4] = {};
            bool past = false;
            while (idx <= k) {
                if (!next_frame(false, true)) {
                    if (!eof_ || read_err_ || !idx)
                        return false;
                    if (x && idx == x->frames)
                        x->whole = true;
                    t = idx * spf_ - 1;
                    k = idx - 1;
                    past = true;
                    break;
                }
                at[idx % 4] = frame_at();
                note(x, idx, frame_at());
                idx++;
            }
            uint64_t start = k > 3 ? k - 3 : 0;
            if (start < first)
                return false;
            seat(at[start % 4]);
            clamped_ = past;
            skip_left_ = t - start * spf_;
            out_left_ = UINT64_MAX;
            return true;
        }
        uint64_t start = k > 3 ? k - 3 : 0;
        while (idx < start) {
            if (!next_frame(false, true))
                return false;
            note(x, idx, frame_at());
            idx++;
        }
        skip_left_ = t - start * spf_;
        out_left_ = length_ - frame + (vbri_ ? spf_ : 0);
        return true;
    }

    bool parse_vbri()
    {
        const uint8_t* end = stream_.next_frame;
        const uint8_t* p = stream_.this_frame + 36;
        if (p + 26 > end || memcmp(p, "VBRI", 4) || be16(p + 4) != 1)
            return false;
        bytes_ = be32(p + 10);
        frames_ = be32(p + 14);
        uint32_t n = be16(p + 18), scale = be16(p + 20), esz = be16(p + 22), every = be16(p + 24);
        const uint8_t* q = p + 26;
        if (!n || !scale || !every || esz < 1 || esz > 4 || q + size_t(n) * esz > end)
            return true;
        uint64_t sum = 0;
        vbri_toc_.assign(1, 0);
        for (uint32_t i = 0; i < n; i++, q += esz) {
            uint32_t v = 0;
            for (uint32_t b = 0; b < esz; b++)
                v = v << 8 | q[b];
            sum += uint64_t(v) * scale;
            vbri_toc_.push_back(sum);
        }
        vbri_every_ = every;
        return true;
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
    int64_t data_start_;
    uint32_t spf_ = 1152;
    bool xing_ = false;
    uint32_t frames_ = 0;
    bool have_lame_ = false;
    uint32_t enc_delay_ = 0;
    uint32_t enc_padding_ = 0;
    uint64_t skip_total_ = 0;
    uint64_t skip_left_ = 0;
    uint64_t out_left_ = UINT64_MAX;
    bool place_ = false, small_ = false, endless_ = false, toc_ok_ = false, avg_exact_ = false, xvbr_ = false;
    uint64_t slack_ = 0;
    int measured_ = 0;
    int64_t first_at_ = 0, xing_len_ = 0;
    uint32_t bytes_ = 0;
    uint8_t toc_[100] = {};
    double avg_ = 0;
    bool local_ = false, vbri_ = false;
    unsigned long br_ = 0;
    uint32_t vbri_every_ = 0;
    std::vector<uint64_t> vbri_toc_;
};

}

std::unique_ptr<Decoder> make_mp3(int64_t start)
{
    return std::unique_ptr<Decoder>(new Mp3Decoder(start));
}

void set_mp3_toc_floor(uint32_t bytes)
{
    g_toc_floor.store(bytes, std::memory_order_relaxed);
}

}
