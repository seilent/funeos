#pragma once
#include <string>
#include "sink.h"

struct pcm;
struct mixer;
struct mixer_ctl;

namespace fa {

class AlsaSink : public Sink {
public:
    AlsaSink(unsigned card, unsigned device) : card_(card), device_(device) {}
    ~AlsaSink() override { close(); }
    bool open(const PcmFormat& in, SinkInfo& info, const SinkRequest& req = SinkRequest{}) override;
    bool prepare() override;
    int write(const void* data, uint32_t frames) override;
    bool position(uint32_t& delay, timespec& ts) override;
    void flush() override;
    void drain() override;
    void close() override;
    uint32_t xruns() const override { return xruns_; }
    const char* error() const { return error_; }
    std::string params() const;

private:
    unsigned card_, device_;
    struct pcm* pcm_ = nullptr;
    SinkInfo info_;
    uint32_t rate_ = 0;
    uint32_t xruns_ = 0;
    char error_[160] = {};
    void set_error(const char* e);
};

class AlsaMixer : public Mixer {
public:
    explicit AlsaMixer(unsigned card);
    ~AlsaMixer() override;
    bool ok() const { return mixer_ != nullptr; }
    bool get_volume(int& left, int& right) override;
    bool set_volume(int value) override;
    bool get_mute(bool& on) override;
    bool set_mute(bool on) override;
    bool set_port(int value) override;
    bool set_filter(int value) override;
    bool set_dop(bool on) override;
    bool set_dre(bool on) override;
    bool set_nos(bool on) override;
    bool has_full_scale() const override { return mixer_ && fs_; }
    bool set_full_scale(int value) override;
    void set_balance(int half_db) override { balance_ = half_db; }

private:
    bool write_volume(int value);

    struct mixer* mixer_ = nullptr;
    struct mixer_ctl* left_ = nullptr;
    struct mixer_ctl* right_ = nullptr;
    struct mixer_ctl* mute_ = nullptr;
    struct mixer_ctl* port_ = nullptr;
    struct mixer_ctl* filter_ = nullptr;
    struct mixer_ctl* dop_ = nullptr;
    struct mixer_ctl* dre_ = nullptr;
    struct mixer_ctl* nos_ = nullptr;
    struct mixer_ctl* fs_ = nullptr;
    int balance_ = 0;
    int volume_ = 0;
    bool muted_ = false;
};

}
