#include <algorithm>
#include <atomic>
#include <climits>
#include <cstring>
#include <memory>
#include <new>
#include <vector>
#include "../../board/board.h"
#include "../../lib/flacseek.h"
#include "ape_core.h"
#include "decoder.h"
#include "waker.h"

namespace fa {

namespace {

constexpr uint32_t kApeIn = 32 * 1024;
constexpr uint32_t kApeMaxFrames = 1u << 20;
constexpr uint32_t kApeChunksPerRead = 16;
constexpr uint32_t kApeHoldBlocks = 73728 * 4;
constexpr uint32_t kApeSlack = 16;
constexpr double kApeSpareNs = 250e6;
constexpr uint32_t kApeWhole = 1000;
constexpr uint32_t kApeLightPart = 3;
constexpr uint32_t kApeSplitVersion = 3990, kApeRuleProgram = 13170, kApeLastProgram = 19990;

std::atomic<uint32_t> g_ape_share{0};

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

bool known_rule(const uint8_t* h, uint32_t version)
{
    uint32_t program = uint32_t(h[6]) | uint32_t(h[7]) << 8;
    return version == kApeSplitVersion && program >= kApeRuleProgram && program <= kApeLastProgram && program % 10 == 0;
}

uint32_t id3_size(const uint8_t* h)
{
    if (memcmp(h, "ID3", 3) != 0)
        return 0;
    uint32_t n = uint32_t(h[6] & 0x7f) << 21 | uint32_t(h[7] & 0x7f) << 14 | uint32_t(h[8] & 0x7f) << 7 | (h[9] & 0x7f);
    return n + 10 + ((h[5] & 0x10) ? 10 : 0);
}

class ApeDecoder : public Decoder {
public:
    explicit ApeDecoder(bool any_level) : any_level_(any_level) {}
    ~ApeDecoder() override { g_ape_share -= share_; }
    bool open(Source* src, std::string& err) override
    {
        src_ = src;
        size_ = uint64_t(std::max<int64_t>(0, src->size()));
        uint8_t h[10] = {};
        uint32_t junk = 0;
        for (int k = 0; k < fd::kFlacId3Tags && src->pread(h, sizeof h, junk) == int64_t(sizeof h); k++) {
            uint32_t n = id3_size(h);
            if (!n || uint64_t(junk) + n >= size_ || uint64_t(junk) + n > uint64_t(INT_MAX))
                break;
            junk += n;
        }
        uint8_t buf[512] = {};
        int64_t got = src->pread(buf, sizeof buf, junk);
        const char* why = "";
        if (got <= 0 || !ape_info(buf, size_t(got), info_, why)) {
            err = got <= 0 ? "ape header" : std::string("ape ") + why + ", version " + std::to_string(info_.version);
            if (info_.level)
                err += ", level " + std::to_string(info_.level);
            return false;
        }
        if ((info_.bits != 16 && info_.bits != 24) || info_.channels > 2 || info_.rate > 384000 || !info_.frames ||
            info_.blocks_per_frame > 73728 * 64) {
            err = "ape format";
            return false;
        }
        uint32_t level = info_.level;
        uint64_t load = uint64_t(info_.rate) * info_.channels;
        uint64_t most = level >= 5000   ? fd::board::kApeInsaneMax
                        : level >= 4000 ? fd::board::kApeExtraMax
                                        : UINT64_MAX;
        if (!any_level_ && load > most) {
            err = "ape level " + std::to_string(level) + " at " + std::to_string(info_.rate) +
                  " Hz is outside the decode budget";
            return false;
        }
        if (!any_level_) {
            share_ = uint32_t(load * kApeWhole / (level >= 4000 ? most : uint64_t(fd::board::kApeExtraMax) * kApeLightPart));
            uint32_t was = g_ape_share.fetch_add(share_);
            if (was && was + share_ > kApeWhole) {
                err = "ape decoder busy";
                return false;
            }
        }
        long_ = info_.blocks_per_frame > kApeHoldBlocks;
        if (!any_level_ && long_ && (level < 5000 || !fd::board::kApeInsaneMax)) {
            err = "ape frame of " + std::to_string(info_.blocks_per_frame) + " blocks is over the hold";
            return false;
        }
        uint64_t table = info_.seek_at + junk;
        if (info_.frames > kApeMaxFrames || table + uint64_t(info_.frames) * 4 > size_) {
            err = "ape seek table";
            return false;
        }
        junk_ = junk;
        settled_ = known_rule(buf, info_.version);
        seek_.resize(info_.frames);
        bool good = src->pread(seek_.data(), int64_t(info_.frames) * 4, int64_t(table)) == int64_t(info_.frames) * 4;
        for (uint32_t i = 0; good && i < info_.frames; i++) {
            seek_[i] = le32(reinterpret_cast<const uint8_t*>(&seek_[i]));
            if (!i || seek_[i] >= seek_[i - 1])
                continue;
            turns_.push_back(i);
            good = turns_.size() <= size_ >> 32;
        }
        first_ = at(0);
        if (!good || first_ < table + uint64_t(info_.frames) * 4 || first_ > size_) {
            err = "ape seek table";
            return false;
        }
        audio_end_ = info_.audio_bytes ? first_ + info_.audio_bytes : size_;
        fmt_.rate = info_.rate;
        fmt_.channels = uint8_t(info_.channels);
        fmt_.bits = uint8_t(info_.bits);
        fmt_.bytes = info_.bits == 16 ? 2 : 4;
        length_ = uint64_t(info_.frames - 1) * info_.blocks_per_frame + info_.final_blocks;
        if (!core_.setup(info_)) {
            err = "ape memory";
            return false;
        }
        in_.resize(kApeIn + kApePad);
        d0_.resize(kApeBlocks);
        d1_.resize(kApeBlocks);
        hold_.resize(hold_size());
        if (!start(0, 0)) {
            err = "ape first frame";
            return false;
        }
        return true;
    }
    int64_t read(void* dst, uint32_t frames) override
    {
        uint32_t done = 0;
        chunks_ = 0;
        while (done < frames) {
            if (!ok_) {
                if (done && !long_)
                    break;
                if (!decode())
                    return done ? int64_t(done) : failed_ ? -1 : again_ ? kReadAgain : 0;
                continue;
            }
            uint32_t n = std::min(frames - done, ok_);
            size_t fb = size_t(fmt_.channels) * fmt_.bytes;
            memcpy(static_cast<uint8_t*>(dst) + done * fb, hold_.data() + head_ * fb, n * fb);
            head_ += n;
            ok_ -= n;
            done += n;
        }
        return int64_t(done);
    }
    bool seek(uint64_t frame) override
    {
        if (frame >= length_)
            return false;
        uint32_t f = uint32_t(frame / info_.blocks_per_frame);
        return start(f, uint32_t(frame - uint64_t(f) * info_.blocks_per_frame));
    }

    int64_t next_ns() const override
    {
        double n = left_ ? left_ : info_.blocks_per_frame;
        return long_ ? 0 : int64_t(n * (block_ns_ > 0 ? block_ns_ : 1e9 / fmt_.rate));
    }
    uint32_t held() const override { return ok_; }
    DecLoad dec_load() const override { return DecLoad::Heavy; }

private:
    bool fail(const char* why)
    {
        err_ = why;
        failed_ = true;
        return false;
    }
    uint64_t at(uint32_t f) const
    {
        uint64_t turn = uint64_t(std::upper_bound(turns_.begin(), turns_.end(), f) - turns_.begin());
        return (turn << 32) + seek_[f] + junk_;
    }
    uint64_t frame_end(uint32_t f) const { return f + 1 < info_.frames ? at(f + 1) : audio_end_; }
    bool start(uint32_t f, uint32_t skip)
    {
        base_ = fill_ = 0;
        if (!place(f))
            return false;
        frame_ = f;
        left_ = 0;
        head_ = cnt_ = ok_ = part_ = 0;
        skip_ = skip;
        seeked_ = true;
        failed_ = whole_ = false;
        second_ = second_ && settled_;
        err_.clear();
        return true;
    }
    bool place(uint32_t f)
    {
        uint64_t to = at(f) - ((at(f) - first_) & 3);
        if (fill_ && to >= base_ && to - base_ <= fill_) {
            consume(uint32_t(to - base_));
            return true;
        }
        if (!src_->seek(int64_t(to)))
            return false;
        base_ = to;
        fill_ = 0;
        refill();
        return true;
    }
    void refill()
    {
        while (fill_ < kApeIn) {
            int64_t n = src_->read(in_.data() + fill_, int64_t(kApeIn - fill_));
            if (n <= 0)
                break;
            fill_ += uint32_t(n);
        }
        memset(in_.data() + fill_, 0, in_.size() - fill_);
    }
    void consume(uint32_t n)
    {
        if (!n)
            return;
        n = std::min(n, fill_);
        memmove(in_.data(), in_.data() + n, fill_ - n);
        fill_ -= n;
        base_ += n;
        refill();
    }
    size_t hold_size() const
    {
        return size_t(long_ ? kApeBlocks : info_.blocks_per_frame) * info_.channels * fmt_.bytes;
    }
    uint32_t frame_blocks(uint32_t f) const
    {
        return f == info_.frames - 1 ? info_.final_blocks : info_.blocks_per_frame;
    }
    bool decode()
    {
        again_ = false;
        if (long_ && !whole_)
            head_ = cnt_ = 0;
        from_ns_ = mono_ns();
        bool ok = run();
        spent_ns_ += mono_ns() - from_ns_;
        return ok;
    }
    bool run()
    {
        while (!failed_) {
            if (!left_) {
                if (frame_ >= info_.frames)
                    return false;
                if (frame_end(frame_) > size_)
                    return drop("ape truncated");
                spent_ns_ = 0;
                from_ns_ = mono_ns();
                if (!part_) {
                    head_ = cnt_ = 0;
                    if (hold_.size() > hold_size()) {
                        std::vector<uint8_t>().swap(hold_);
                        hold_.resize(hold_size());
                    }
                }
                whole_ = false;
                was_cnt_ = cnt_;
                was_skip_ = skip_;
                if (!begin(frame_))
                    return drop("ape frame start");
                frame_++;
            }
            if (chunks_ >= kApeChunksPerRead) {
                again_ = true;
                return false;
            }
            chunks_++;
            uint32_t used = 0;
            int32_t* out[2] = {d0_.data(), d1_.data()};
            int got = core_.decode(in_.data(), fill_, used, out, std::min(left_, kApeBlocks));
            uint32_t n = uint32_t(std::max(got, 0));
            consume(used);
            if (long_ && !whole_ && unsure() && !hold_whole())
                return drop("ape memory");
            left_ -= n;
            if (!n || base_ > cur_end_ + kApeSlack) {
                if (again_wide())
                    continue;
                return drop("ape corrupt frame");
            }
            uint32_t from = std::min(skip_, n);
            skip_ -= from;
            store(from, n);
            if (!left_ && !core_.sound()) {
                if (again_wide())
                    continue;
                return drop("ape frame crc");
            }
            if (!left_) {
                block_ns_ = double(spent_ns_ + mono_ns() - from_ns_) / blocks_;
                settled_ = settled_ || second_ || core_.split();
            }
            if ((long_ && !whole_) || !left_) {
                if (!long_ && short_of_next())
                    continue;
                part_ = 0;
                ok_ = cnt_ - head_;
                if (ok_)
                    return true;
            } else if (part_ && covers(part_, block_ns_ * left_)) {
                ok_ = part_ - head_;
                part_ = 0;
                return true;
            }
        }
        return false;
    }
    bool begin(uint32_t f)
    {
        left_ = blocks_ = frame_blocks(f);
        cur_end_ = frame_end(f);
        return place(f) && core_.frame(left_, uint32_t(at(f) - first_) & 3, second_);
    }
    bool unsure() const { return !settled_ && !second_ && core_.split(); }
    bool hold_whole()
    {
        size_t bytes = std::max(size_t(left_) * info_.channels * fmt_.bytes, hold_size());
        std::unique_ptr<uint8_t[]> room(new (std::nothrow) uint8_t[bytes]);
        if (!room)
            return false;
        room.reset();
        hold_.resize(bytes);
        whole_ = true;
        whole_at_ = blocks_ - left_;
        return true;
    }
    bool again_wide()
    {
        if (!unsure())
            return false;
        second_ = true;
        cnt_ = was_cnt_;
        skip_ = whole_ ? std::max(was_skip_, whole_at_) : was_skip_;
        spent_ns_ = 0;
        from_ns_ = mono_ns();
        return begin(frame_ - 1);
    }
    bool covers(uint32_t frames, double cost_ns) const
    {
        return double(frames) * 1e9 / fmt_.rate >= cost_ns * kDecodeAhead + kApeSpareNs;
    }
    bool short_of_next()
    {
        bool first = seeked_;
        seeked_ = false;
        if (!first || frame_ >= info_.frames)
            return false;
        uint32_t next = frame_blocks(frame_);
        if (covers(cnt_, block_ns_ * next))
            return false;
        part_ = cnt_;
        hold_.resize(std::max(hold_.size(), size_t(cnt_ + next) * info_.channels * fmt_.bytes));
        return true;
    }
    void store(uint32_t from, uint32_t n)
    {
        uint32_t ch = info_.channels;
        if (fmt_.bytes == 2) {
            int16_t* o = reinterpret_cast<int16_t*>(hold_.data()) + size_t(cnt_) * ch;
            for (uint32_t i = from; i < n; i++) {
                *o++ = int16_t(d0_[i]);
                if (ch == 2)
                    *o++ = int16_t(d1_[i]);
            }
        } else {
            int32_t* o = reinterpret_cast<int32_t*>(hold_.data()) + size_t(cnt_) * ch;
            for (uint32_t i = from; i < n; i++) {
                *o++ = int32_t(uint32_t(d0_[i]) << 8);
                if (ch == 2)
                    *o++ = int32_t(uint32_t(d1_[i]) << 8);
            }
        }
        cnt_ += n - from;
    }
    bool drop(const char* why)
    {
        fail(why);
        second_ = second_ && settled_;
        ok_ = part_;
        part_ = 0;
        return ok_ > 0;
    }

    Source* src_ = nullptr;
    ApeInfo info_{};
    ApeCore core_;
    std::vector<uint32_t> seek_, turns_;
    std::vector<uint8_t> in_, hold_;
    std::vector<int32_t> d0_, d1_;
    uint64_t size_ = 0, audio_end_ = 0, base_ = 0, cur_end_ = 0, first_ = 0, junk_ = 0;
    uint32_t fill_ = 0, frame_ = 0, left_ = 0, head_ = 0, cnt_ = 0, ok_ = 0, skip_ = 0, chunks_ = 0;
    uint32_t part_ = 0, blocks_ = 0, was_cnt_ = 0, was_skip_ = 0, whole_at_ = 0, share_ = 0;
    int64_t from_ns_ = 0, spent_ns_ = 0;
    double block_ns_ = 0;
    bool any_level_ = false, long_ = false, seeked_ = false, failed_ = false, again_ = false;
    bool second_ = false, settled_ = false, whole_ = false;
};

}

std::unique_ptr<Decoder> make_ape(bool any_level)
{
    return std::unique_ptr<Decoder>(new ApeDecoder(any_level));
}

}
