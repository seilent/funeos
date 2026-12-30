#pragma once
#include <cstdint>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../audio/src/engine.h"
#include "../audio/src/pipesink.h"
#include "core.h"

namespace fd {

class BtSend;
class Input;
class Player;

constexpr int64_t kBtReattachMs = 2000;
constexpr int64_t kBtSwitchHoldMs = 8000;
constexpr int64_t kBtStallSayMs = 30000;
constexpr uint32_t kBtDelayStep = 50;
constexpr fa::LivePRow kReceiverRows[] = {{5805, 200}, {11610, 200}};
constexpr bool rows_ascend(const fa::LivePRow* r, size_t n)
{
    for (size_t i = 1; i < n; i++)
        if (r[i].period_us <= r[i - 1].period_us || r[i].prebuffer_ms < r[i - 1].prebuffer_ms)
            return false;
    return true;
}
static_assert(rows_ascend(kReceiverRows, std::size(kReceiverRows)), "kReceiverRows must ascend");
constexpr fa::LiveParams kReceiverLive =
    fa::live_at(fa::LiveParams{200, 60, false, 120, board::kReceiverPeriod, board::kReceiverPeriods, kReceiverRows,
                               uint32_t(std::size(kReceiverRows)), board::kReceiverStart},
                44100, board::kReceiverPeriod);
constexpr int64_t kBtAbsHoldMs = 1000;
constexpr int kBtAbsHoldSteps = 24;
constexpr int64_t kBtAbsPollMs = 250;
constexpr int kBtReopens = 3;
constexpr int64_t kBtReopenWindowMs = 30000;
constexpr int64_t kBtJackParkMs = 30000;
constexpr int64_t kBtBusyRetryMs[] = {100, 300, 1000};
constexpr int64_t kBtGapWindowMs = 10000;
constexpr int64_t kBtSeekCheckMs = 500;
constexpr int64_t kBtRecheckMs = 1000;

class BtLink {
public:
    BtLink(BtSend* bt, fa::Engine* engine, Player* player, fa::RouteSink* route, fa::PipeSink* pipe, Input* in)
        : bt_(bt), engine_(engine), player_(player), route_(route), pipe_(pipe), in_(in)
    {
        if (engine_)
            pipe_word_ = engine_->loss_word();
    }

    void on_model(const BtModel& m, int64_t);
    void on_event(BtEvent& e, int64_t now);
    void poll(int64_t now);
    int64_t next_at(int64_t now) const;
    int tick();
    void dropped(int fd);
    void set_wired(bool wired, int64_t now);
    void set_transport_blocked(bool on) { blocked_ = on; }
    void set_own_first(bool on) { own_first_ = on; }
    bool phone_active() const;

    bool receiving() const { return !live_path_.empty(); }
    bool held(const std::string& phone) const { return !hold_.phone.empty() && hold_.phone == phone; }
    bool sending() const { return !src_path_.empty(); }
    std::string sink() const { return sending() ? pcm_address(src_path_) : std::string(); }
    void set_cover(const std::string& handle) { cover_ = handle; }
    bool holding() const { return held_; }
    std::string headset_device() const { return src_path_.empty() && reattach_path_.empty() ? "" : src_device_; }
    bool bt_audio() const;
    int64_t paused_at() const { return paused_at_; }

    static fa::PcmFormat pcm_format(uint32_t code, uint32_t rate, uint32_t channels);
    static bool pipe_format(uint32_t code, fa::PipeFormat& out);
    static int32_t gain_q29(int n);

private:
    void hold_output(int64_t now, const char* why);
    void route(bool alt, int64_t now, const char* why);
    void route_back(int64_t now, const char* why, bool quiet = false);
    void attach_route(int64_t now, const char* why);
    void drop_kept();
    void output_back();
    void drop_wait();
    std::string pcm_address(const std::string& path) const;
    void end_live(bool pause_phone, const char* why, int64_t now, bool reopen = false, bool loud = false);
    int reopens_in(const std::string& path, int64_t now);
    void engine_ended(int64_t now, const char* trigger);
    void stream_stopped(int64_t now, bool played);
    std::string phone_of(const std::string& path) const;
    std::string status_of(const std::string& phone) const;
    bool pcm_running(const std::string& path) const;
    bool own_keeps(const std::string& phone) const;
    void refused_check(int64_t now);
    bool src_pcm(const std::string& path) const;
    bool headset_absolute() const;
    int32_t gain(int64_t now) const;
    void update_audio(int64_t now);
    std::string clamp_key(const std::string& path) const;
    void first_audio(const std::string& path, int64_t now);
    void send_volume();
    void send_delay(uint32_t frames);
    void shut_live(int64_t now);
    void full_range();
    bool two_levels() const;
    int level() const;
    int level_number() const;
    int bt_level() const;
    std::string pair() const;
    void pair_check(int64_t now);
    int peer_volume() const;
    int peer_number() const;
    void track_state(int64_t now);
    bool unresolved() const;

    BtSend* bt_;
    fa::Engine* engine_;
    Player* player_;
    fa::RouteSink* route_;
    fa::PipeSink* pipe_;
    Input* in_;
    BtModel m_;
    std::set<std::string> connected_;
    std::string live_path_, src_path_, reattach_path_, skipped_path_, reopen_path_, src_device_, stopped_path_;
    struct PhoneNote {
        std::string phone, status;
        bool played = false;
    };
    PhoneNote lost_, hold_;
    std::string refused_;
    std::map<std::string, std::pair<std::string, int64_t>> said_;
    int64_t own_at_ = -1;
    bool own_first_ = false, own_was_ = false, own_kept_ = false;
    fa::PipeTarget kept_;
    int64_t hold_at_ = -1;
    int64_t reattach_until_ = -1, abs_hold_until_ = -1, paused_at_ = -1, retry_at_ = -1, route_wait_ = -1, gap_at_ = -1;
    int64_t jack_park_ = -1;
    uint32_t jack_word_ = 0;
    int retries_ = 0;
    std::vector<std::pair<std::string, int64_t>> reopens_;
    bool abs_pending_ = false, held_ = false, stale_loss_ = false;
    uint32_t abs_frames_ = 0, pipe_word_ = 0, stalls_seen_ = 0, stalls_logged_ = 0;
    int64_t stall_said_ = -1, stall_at_ = -1;
    uint32_t stall_frames_ = 0, stall_count_ = 0;
    uint32_t live_rate_ = 0, sent_delay_ = UINT32_MAX, pcm_delay_ = 0, live_format_ = 0;
    uint32_t gaps_ = 0, gap_ms_ = 0, gap_max_ = 0;
    int live_ctl_ = -1;
    int avrcp_fd_ = -1;
    int last_volume_ = -1, last_sent_ = -1, sent_cap_ = -1, last_num_ = -1;
    std::string clamped_;
    int bt_n_ = -1;
    int back_n_ = -1;
    std::string pair_;
    int jack_n_ = -1, jack_fs_ = fa::kFullScaleHigh;
    bool bt_prev_ = false;
    bool last_absolute_ = false, live_seen_ = false, live_shut_ = false, live_lane_ = false,
         wired_ = false, blocked_ = false;
    uint32_t live_token_ = 0;
    uint32_t last_track_ = UINT32_MAX;
    BtTrack sent_;
    std::string cover_;
    uint32_t play_ = 0, seek_ = 0, last_starts_ = 0;
    bool absorb_ = false, pos_playing_ = false, pos_held_ = false, last_look_ = false;
    int64_t pos_ms_ = 0, pos_at_ = -1, check_at_ = -1, recheck_at_ = -1;
};

}
