#pragma once
#include <atomic>
#include <cstdint>
#include <ctime>

#include "sink.h"

namespace fa {

struct PcmOps {
    int (*open)(void** pcm, const char* name);
    void (*close)(void* pcm);
    bool (*ioplug)(void* pcm);
    int (*setup)(void* pcm, bool s32, uint32_t channels, uint32_t* rate, uint32_t* period, uint32_t* periods);
    long (*writei)(void* pcm, const void* data, uint32_t frames);
    int (*wait)(void* pcm, int ms);
    int (*delay)(void* pcm, long* frames);
    int (*stamp)(void* pcm, timespec* ts);
    int (*recover)(void* pcm, int err);
    int (*prepare)(void* pcm);
    int (*drop)(void* pcm);
    int (*start)(void* pcm);
};

constexpr int kReopens = 3;
constexpr int kReopenMs = 2000;
constexpr int kStallMs = 2000;
constexpr uint32_t kNamedPeriod = 1024, kNamedPeriods = 4;

class NamedSink : public Sink {
public:
    NamedSink(const char* name, const PcmOps* ops) : name_(name), ops_(ops) {}
    ~NamedSink() override { close(); }
    bool open(const PcmFormat& in, SinkInfo& info, const SinkRequest& req = SinkRequest{}) override;
    bool open_refused() const override { return open_refused_; }
    bool prepare() override;
    int write(const void* data, uint32_t frames) override;
    bool position(uint32_t& delay, timespec& ts) override;
    void flush() override;
    void drain() override;
    void close() override;
    uint32_t xruns() const override { return xruns_; }
    bool stalled() const override { return broken_.load(); }
    bool broken() const override { return broken_.load(); }
    void bind_quit(const std::atomic<bool>* quit) override { quit_ = quit; }
    const char* error() const { return error_; }
    int reopens() const { return reopens_; }
    void set_reopen_ms(int ms) { reopen_ms_ = ms; }
    void set_stall_ms(int ms) { stall_ms_ = ms; }

private:
    bool setup();
    bool reopen();
    bool quitting() const { return quit_ && quit_->load(); }
    void set_error(const char* e);

    const char* name_;
    const PcmOps* ops_;
    void* pcm_ = nullptr;
    const std::atomic<bool>* quit_ = nullptr;
    PcmFormat in_{};
    SinkInfo info_;
    uint32_t rate_ = 0, xruns_ = 0;
    int reopens_ = 0, reopen_ms_ = kReopenMs, stall_ms_ = kStallMs;
    std::atomic<bool> broken_{false};
    bool open_refused_ = false;
    char error_[160] = {};
};

}
