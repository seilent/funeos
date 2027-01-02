#pragma once
#include <atomic>
#include <string>
#include <type_traits>
#include "../../board/board.h"
#include "ratestage.h"
#include "sink.h"

struct pcm;
struct pcm_params;
struct mixer;
struct mixer_ctl;

namespace fa {

constexpr const char* kSoundDir = "/sys/class/sound";
constexpr const char* kSoundDev = "/dev/snd";
constexpr unsigned kUsbCard = ~0u;

int find_card(const char* sound_dir, const char* id);

class AlsaSink : public Sink {
public:
    AlsaSink(unsigned card, unsigned device)
        : card_(card), device_(device), slot_(card == fd::board::kPcmCard && device == fd::board::kPcmDevice),
          usb_(card == kUsbCard),
          coax_(!slot_ && *fd::board::kCoaxCardId && card == fd::board::kCoaxCard && device == fd::board::kCoaxDevice),
          internal_(slot_ ? -1 : 0)
    {
    }
    ~AlsaSink() override { close(); }
    bool open(const PcmFormat& in, SinkInfo& info, const SinkRequest& req = SinkRequest{}) override;
    bool open_refused() const override { return open_refused_; }
    bool open_waits() const override { return open_waits_; }
    bool node_free() const override { return !holder(); }
    int lock(bool required, const char*&, size_t&) override
    {
        stage_.require(required);
        return 0;
    }
    bool prepare() override;
    int write(const void* data, uint32_t frames) override;
    bool position(uint32_t& delay, timespec& ts) override;
    uint32_t tail() const override { return stage_.delay(); }
    void push_tail() override;
    bool flush() override;
    void stop() override;
    void time_start(StartCost* c) override
    {
        cost_ = c;
        cost_write_ = c != nullptr;
    }
    void drain() override;
    void close() override;
    uint32_t xruns() const override { return xruns_; }
    bool lpa() const override
    {
        return fd::board::kLpaLong && internal_ != 0 && device_ == fd::board::kPcmDevice;
    }
    bool codec_paths() const override { return pcm_ && internal_ > 0; }
    bool own_dac() const override { return true; }
    void bind_recover(void (*fn)(void*, uint32_t), void* ctx) override
    {
        recover_ = fn;
        recover_ctx_ = ctx;
    }
    bool native_rate(const PcmFormat& f) const override
    {
        if (!coax_ && (!*fd::board::kInternalCardId || internal_ == 0))
            return true;
        return f.rate >= rate_min() && (!fd::board::kPcmRateMax || f.rate <= fd::board::kPcmRateMax) &&
               !gap_rate(f.rate);
    }
    uint32_t out_rate(const PcmFormat& f) const override;
    uint32_t down_ratio(const PcmFormat& f, uint32_t top) override;
    void set_filter(const FilterRow* row) override { filter_ = row; }
    int poll_fd() const override;
    bool broken() const override;
    int stream_state() const override;
    int last_errno() const override;
    bool card_gone() const override;
    const char* error() const { return error_; }
    static void set_test_cleared(bool on) { test_cleared_ = on; }
    std::string params() const;
    static bool codec_loader_found();

    bool retune(const PcmFormat& in, SinkInfo& info) override;
    uint32_t pcm_rate() const { return pcm_rate_; }
    void set_sound_dir(const std::string& dir, const std::string& dev = kSoundDev)
    {
        sound_dir_ = dir;
        dev_dir_ = dev;
        internal_ = slot_ ? -1 : 0;
    }

private:
    bool internal_card();
    bool usb_card();
    bool coax_card();
    bool bounded_card();
    uint32_t rate_min() const { return coax_ ? fd::board::kCoaxRateMin : fd::board::kPcmRateMin; }
    bool holder() const;
    bool held();
    uint32_t up_rates(const PcmFormat& in, uint32_t channels, uint32_t* out) const;
    uint32_t twice(const PcmFormat& f) const;
    bool refused(uint32_t rate) const;
    static bool gap_rate(uint32_t rate);
    uint32_t target(const PcmFormat& in, uint32_t channels) const;
    bool open_at(const PcmFormat& in, uint32_t channels, uint32_t rate, const SinkRequest& req, struct pcm_params* pp,
                 bool& refined);
    void track_info();
    int write_pcm(const void* data, uint32_t frames);
    uint32_t queue() const;
    static bool put(void* ctx, const uint8_t* bytes, uint32_t frames);
    bool queued(uint64_t& q, timespec& ts);

    unsigned card_, device_;
    bool slot_, usb_, coax_;
    struct pcm* pcm_ = nullptr;
    SinkInfo info_, pcm_info_;
    PcmFormat in_{};
    RateStage stage_;
    const FilterRow* filter_ = nullptr;
    std::string sound_dir_ = kSoundDir, dev_dir_ = kSoundDev;
    uint32_t rate_ = 0, pcm_rate_ = 0, lo_ = 0, hi_ = 0, ceil_ = 0;
    int internal_ = -1;
    void (*recover_)(void*, uint32_t) = nullptr;
    void* recover_ctx_ = nullptr;
    uint64_t pcm_written_ = 0, bound_at_ = 0;
    uint32_t bound_in_ = 0;
    bool bound_ = false, exact_ = false, open_refused_ = false, open_waits_ = false, gaps_ = false;
    StartCost* cost_ = nullptr;
    bool cost_write_ = false;
    bool stopped_ = false;
    uint32_t refused_[kStdRateCount] = {};
    uint32_t nrefused_ = 0;
    bool loader_ = codec_loader_found();
    uint32_t xruns_ = 0;
    uint32_t put_left_ = 0;
    int put_err_ = 0, open_err_ = 0, last_err_ = 0;
    char error_[160] = {};
    inline static std::atomic<bool> test_cleared_{false};
    void set_error(const char* e);
};

class AlsaMixer : public Mixer {
public:
    explicit AlsaMixer(unsigned card, const std::string& table_root = "");
    ~AlsaMixer() override;
    bool open();
    bool ok() const { return mixer_ != nullptr; }
    bool absent() const;
    bool get_volume(int& left, int& right) override;
    bool set_volume(int value) override;
    bool get_mute(bool& on) override;
    bool set_mute(bool on) override;
    bool set_port(int value) override;
    bool rest() override;
    bool set_filter(int value) override;
    bool set_dop(bool on) override;
    bool set_dre(bool on) override;
    bool has_dre() const override { return mixer_ && dre_; }
    bool set_nos(bool on) override;
    bool has_nos() const override { return mixer_ && nos_; }
    bool has_full_scale() const override { return mixer_ && fs_; }
    bool set_full_scale(int value) override;
    void set_balance(int half_db) override { balance_ = half_db; }
    bool hard_mute() const override { return mixer_ && hard_mute_; }
    bool route_kept() const override { return mixer_ && route_kept_; }
    bool paths_settled(uint32_t& v) override;
    void bind_fine(Sink* s) override { fine_ = s; }
    bool hand_back() override;
    bool refused() const override { return refused_; }
    static void hold_room(const std::string& root = "");
    static void fall();

private:
    bool load_tables();
    bool write_half(int steps);
    bool write_volume(int value);
    bool write_index(int i);
    bool write_fine(int db2);

    unsigned card_ = 0;
    std::string table_root_;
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
    struct mixer_ctl* settled_ = nullptr;
    struct mixer_ctl* half_l_ = nullptr;
    struct mixer_ctl* half_r_ = nullptr;
    int half_set_[2] = {-1, -1};
    int index_set_[2] = {-1, -1};
    Sink* fine_ = nullptr;
    int fine_set_ = 0;
    int balance_ = 0;
    int volume_ = 0;
    bool muted_ = false;
    bool hard_mute_ = false;
    bool route_kept_ = false;
    bool closed_ = false, refused_ = false;
};

class SysMixer : public Mixer {
public:
    explicit SysMixer(unsigned);
    ~SysMixer() override;
    bool open();
    bool ok() const { return ok_; }
    bool absent() const { return false; }
    bool get_volume(int& left, int& right) override;
    bool set_volume(int value) override;
    bool get_mute(bool& on) override;
    bool set_mute(bool on) override;
    bool set_port(int value) override;
    bool rest() override;
    bool bridge(bool on) override;
    bool set_filter(int value) override;
    bool set_dop(bool) override { return false; }
    bool set_dre(bool) override { return false; }
    bool has_dre() const override { return false; }
    bool set_nos(bool on) override;
    bool has_nos() const override { return fd_[AttrFilter] >= 0 && fd::board::kNosFilter >= 0; }
    bool has_full_scale() const override { return false; }
    bool set_full_scale(int) override { return false; }
    void set_balance(int half_db) override;
    bool hard_mute() const override { return fd_[AttrHardMute] >= 0; }
    bool has_power() const override { return fd_[AttrPower] >= 0; }
    bool power_on() override;
    int port_found() const override { return port_found_; }

private:
    enum Attr : int {
        AttrVolume,
        AttrBalance,
        AttrMute,
        AttrHardMute,
        AttrPort,
        AttrFilter,
        AttrPower,
        AttrGain,
        AttrCount
    };
    static constexpr const char* kAttrNames[AttrCount] = {fd::board::kCtlLeft, fd::board::kCtlBalanceL,
                                                          fd::board::kCtlMute, fd::board::kCodecHardMute,
                                                          fd::board::kCtlPort, fd::board::kCtlFilter,
                                                          fd::board::kCodecPower, fd::board::kCodecGain};
    bool put(Attr a, int value);
    bool send(Attr a, int value);
    bool powered();

    int fd_[AttrCount] = {-1, -1, -1, -1, -1, -1, -1, -1};
    int set_[AttrCount] = {-1, -1, -1, -1, -1, -1, -1, -1};
    int want_[AttrCount] = {0, -1, -1, -1, -1, -1, -1, -1};
    int err_[AttrCount] = {};
    int filter_ = -1;
    int port_found_ = -1;
    bool nos_ = false;
    bool on_ = false;
    bool ok_ = false;
    bool bridged_ = false;
};

using BoardMixer = std::conditional_t<*fd::board::kCodecSys != '\0', SysMixer, AlsaMixer>;

}
