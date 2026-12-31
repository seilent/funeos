#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include "dither.h"
#include "eq.h"
#include "resample.h"
#include "sink.h"

namespace fa {

enum class PipeFormat : uint8_t { S16, S24_4, S32_4 };

struct PipeTarget {
    int pcm = -1;
    int ctl = -1;
    uint32_t rate = 0;
    PipeFormat format = PipeFormat::S16;
};

class PipeSink : public Sink {
public:
    ~PipeSink() override;
    size_t reserve();
    bool ready() const { return ready_.load(std::memory_order_acquire); }
    void require(bool on) { required_ = on; }
    void attach(const PipeTarget& t);
    void detach();
    void set_gain(int32_t q29) { gain_ = q29; }
    int32_t gain() const { return gain_.load(); }
    void set_makeup(int half_db) override;
    bool makeup_gain(int32_t& now, int32_t& top) const override;
    void set_delay(uint32_t tenth_ms) { pcm_delay_ = tenth_ms; }
    uint32_t delay() const { return pcm_delay_.load(); }
    uint32_t frames() const { return frames_.load(); }
    bool lost() const { return lost_.load(); }
    bool stalled() const override { return lost_.load() || gone_; }
    bool dac() const override { return false; }
    bool retune(const PcmFormat& in, SinkInfo& info) override;
    bool open_refused() const override { return open_refused_; }
    int lock(bool required, const char*& what, size_t& size) override;
    bool attached() const { return attached_.load(); }
    uint64_t sent() const { return sent_; }
    uint32_t link() const;
    void set_eq(const EqRateRow* row, bool fade);
    void prime_eq(const void* data, uint32_t frames);
    bool fading() const;

    bool open(const PcmFormat& in, SinkInfo& info, const SinkRequest& req = SinkRequest{}) override;
    bool prepare() override { return true; }
    int write(const void* data, uint32_t frames) override;
    bool position(uint32_t& delay, timespec& ts) override;
    bool flush() override;
    void drain() override;
    void close() override;
    uint32_t xruns() const override { return xruns_.load(std::memory_order_relaxed); }
    uint32_t dropped() const override { return dropped_; }

    static uint32_t convert(const int32_t* q27, uint32_t frames, PipeFormat f, int32_t gain, uint8_t* out,
                            Tpdf* dither);
    static uint32_t frame_bytes(PipeFormat f) { return f == PipeFormat::S16 ? 4 : 8; }

private:
    void take();
    void use(bool on);
    void apply();
    bool start(const PcmFormat& in, SinkInfo& info);
    uint32_t pipe_delay();
    bool pipe_queued(int& n);
    void command(const char* c);
    bool push(const uint8_t* p, size_t n);
    Tpdf* dither(int32_t gain, uint32_t frames);
    void run_eq(uint32_t frames);
    int32_t gain_target() const;
    void reset_eq();
    int lock_parts(const char*& what, size_t& size, size_t& bytes);

    std::mutex mu_;
    std::atomic<uint32_t> seq_{0};
    PipeTarget next_;
    bool used_ = false;
    uint32_t applied_ = 0;
    PipeTarget cur_;
    Resampler rs_{kRsCoefCap, false, true, true, RsForm::Link};
    int32_t* q27_ = nullptr;
    int32_t* res_ = nullptr;
    uint8_t* bytes_ = nullptr;
    static constexpr uint32_t kFadeMax = 960;
    struct Eq {
        EqRateRow row{}, past{};
        EqState st, past_st;
        int32_t buf[kFadeMax * 2];
        uint32_t left, len;
        bool ran;
    };
    Eq* eq_ = nullptr;
    PcmFormat in_{};
    std::atomic<int32_t> gain_{0};
    int32_t gain_now_ = 0;
    int64_t makeup_ = 1 << 16;
    Tpdf tpdf_{kPipeSeed};
    std::atomic<uint32_t> pcm_delay_{0}, frames_{0};
    std::atomic<bool> lost_{false};
    std::atomic<bool> attached_{false};
    std::atomic<bool> ready_{false};
    bool required_ = false;
    bool open_ = false, drained_ = false, holding_ = false, gone_ = false, open_refused_ = false, lost_said_ = false;
    uint32_t held_ = 0, unsent_ = 0, dropped_ = 0;
    uint64_t sent_ = 0, bound_at_ = 0;
    uint32_t bound_in_ = 0;
    bool bound_ = false;
    size_t left_ = 0;
    std::atomic<uint32_t> xruns_{0};
};

class NullSink : public Sink {
public:
    bool open(const PcmFormat& in, SinkInfo& info, const SinkRequest& req = SinkRequest{}) override;
    bool prepare() override { return true; }
    int write(const void* data, uint32_t frames) override;
    bool position(uint32_t& delay, timespec& ts) override;
    bool flush() override;
    void drain() override;
    void close() override {}
    uint32_t xruns() const override { return 0; }
    uint32_t frames() const { return frames_.load(); }
    uint32_t rate() const { return rate_.load(); }
    uint32_t sleeps() const { return sleeps_.load(); }
    int32_t take_peak() { return peak_.exchange(0); }

private:
    uint64_t played(int64_t now) const;
    void nap(uint64_t frames);

    std::atomic<uint32_t> frames_{0};
    std::atomic<uint32_t> sleeps_{0};
    std::atomic<uint32_t> rate_{0};
    std::atomic<int32_t> peak_{0};
    int64_t t0_ = 0;
    uint64_t written_ = 0, base_ = 0;
    uint32_t buffer_ = 0;
};

class RouteSink : public Sink {
public:
    RouteSink(Sink* primary, Sink* alt) : a_(primary), b_(alt) {}
    void use_alt(bool on) { want_alt_ = on; }
    bool alt() const { return want_alt_.load(); }

    bool open(const PcmFormat& in, SinkInfo& info, const SinkRequest& req = SinkRequest{}) override;
    bool prepare() override;
    int write(const void* data, uint32_t frames) override;
    bool position(uint32_t& delay, timespec& ts) override;
    bool flush() override;
    void stop() override;
    void drain() override;
    void close() override;
    uint32_t xruns() const override;
    bool stalled() const override;
    void waiting(Wait kind) override { cur_->waiting(kind); }
    bool retune(const PcmFormat& in, SinkInfo& info) override;
    bool open_refused() const override { return cur_->open_refused(); }
    bool open_waits() const override { return cur_->open_waits(); }
    bool node_free() const override { return (want_alt_.load() ? b_ : a_)->node_free(); }
    int lock(bool required, const char*& what, size_t& size) override
    {
        const char* w = nullptr;
        size_t n = 0;
        int e = a_->lock(required, what, size);
        int f = b_->lock(required, w, n);
        if (!e && f) {
            what = w;
            size = n;
        }
        return e ? e : f;
    }
    bool dac() const override { return cur_->dac(); }
    bool eq_dac() const override { return cur_->eq_dac(); }
    void set_makeup(int half_db) override { cur_->set_makeup(half_db); }
    bool makeup_gain(int32_t& now, int32_t& top) const override { return cur_->makeup_gain(now, top); }
    uint32_t dropped() const override { return cur_->dropped(); }
    bool codec_paths() const override { return cur_->codec_paths(); }
    void bind_recover(void (*fn)(void*, uint32_t), void* ctx) override
    {
        a_->bind_recover(fn, ctx);
        b_->bind_recover(fn, ctx);
    }
    void bind_quit(const std::atomic<bool>* q) override
    {
        a_->bind_quit(q);
        b_->bind_quit(q);
    }
    bool next_dac() const override { return (want_alt_.load() ? b_ : a_)->dac(); }
    bool own_dac() const override { return (want_alt_.load() ? b_ : a_)->own_dac(); }
    bool lpa() const override { return (want_alt_.load() ? b_ : a_)->lpa(); }
    bool native_rate(const PcmFormat& f) const override { return (want_alt_.load() ? b_ : a_)->native_rate(f); }
    uint32_t out_rate(const PcmFormat& f) const override { return (want_alt_.load() ? b_ : a_)->out_rate(f); }
    uint32_t down_ratio(const PcmFormat& f, uint32_t top) override
    {
        return (want_alt_.load() ? b_ : a_)->down_ratio(f, top);
    }
    void set_filter(const FilterRow* row) override
    {
        a_->set_filter(row);
        b_->set_filter(row);
    }
    int poll_fd() const override { return cur_->poll_fd(); }
    int64_t deep_wait_ns(int64_t period_ns) override { return cur_->deep_wait_ns(period_ns); }
    uint32_t tail() const override { return cur_->tail(); }
    void push_tail() override { cur_->push_tail(); }
    bool started() const override { return cur_->started(); }
    bool broken() const override { return cur_->broken(); }
    int stream_state() const override { return cur_->stream_state(); }
    int last_errno() const override { return cur_->last_errno(); }
    bool card_gone() const override { return cur_->card_gone(); }
    void time_start(StartCost* c) override
    {
        a_->time_start(c);
        b_->time_start(c);
    }

private:
    Sink* a_;
    Sink* b_;
    Sink* cur_ = a_;
    std::atomic<bool> want_alt_{false};
};
}
