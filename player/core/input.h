#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../board/board.h"
#include "fx.h"

namespace fd {

enum class Ev {
    KnobCw,
    KnobCcw,
    KnobSelect,
    KnobDouble,
    KnobHold,
    KnobHoldLong,
    KnobHoldEnd,
    Prev,
    PrevHold,
    Play,
    PlayHold,
    PlayHoldLong,
    PlayDouble,
    PlayPrev,
    Next,
    NextHold,
    PrevHoldEnd,
    NextHoldEnd,
    TouchDown,
    TouchMove,
    TouchUp,
    MediaPlay,
    MediaPause,
    RemoteRew,
    RemoteFf,
    RemoteRewEnd,
    RemoteFfEnd,
    VolUp,
    VolDown,
    PowerTap,
    PowerHold,
    PowerDouble,
    PowerHoldShort,
    PowerHoldShortEnd,
    VolUpHold,
    VolDownHold,
    VolUpRelease,
    VolDownRelease,
    SelectDown,
    SelectUp,
};

enum class PlayKey : uint8_t { NowPlaying, Previous, DoublePrevious };
enum class Src : uint8_t { Board, Remote, Avrcp };

struct Event {
    Ev kind;
    int64_t ms = 0;
    fx x = 0, y = 0;
    Src src = Src::Board;
    bool nav = false;
    int64_t tap_at = -1;
};

constexpr int64_t kWakeDropMs = 500;

struct TouchCal {
    int rx0 = 0, rx1 = board::kTouchRawW - 1, ry0 = 0, ry1 = board::kTouchRawH - 1;
    bool swap = false;
};

class Knob {
public:
    void press(int64_t ms, std::vector<Event>& out);
    void release(int64_t ms, std::vector<Event>& out);
    void tick(int64_t now, std::vector<Event>& out);
    int64_t deadline() const;
    bool down() const { return down_; }

private:
    bool down_ = false;
    int64_t down_at_ = 0;
    int held_fired_ = 0;
    bool second_ = false;
    int64_t pending_ = -1;
};

class Input {
public:
    ~Input();
    void open_all(bool log_touch);
    int open_avrcp();
    void drop(int fd);
    const std::vector<int>& fds() const { return fds_; }
    bool read(int fd, std::vector<Event>& out);
    void tick(int64_t now, std::vector<Event>& out);
    int64_t deadline() const;
    void key(int code, int value, int64_t ms, std::vector<Event>& out, bool adc = false, bool avrcp = false);
    void add_keys(int fd, const std::string& name);
    void remote_key(int code, int value, int64_t ms, std::vector<Event>& out);
    void set_remote(bool on) { remote_on_ = on; }
    void set_play_key(PlayKey k) { play_key_ = k; }
    void set_power_immediate(bool on) { power_immediate_ = on; }
    void set_power_short(bool on) { power_short_on_ = on; }
    Knob& knob() { return knob_; }
    void after_wake(int64_t now);
    bool all_up() const;
    bool waking() const { return waking_; }

private:
    struct Dev {
        int fd;
        int kind;
        bool mono, adc, avrcp;
        std::string name, path;
        bool dropping = false;
    };
    void touch_sync(int64_t ms, std::vector<Event>& out);
    void play_hold(int p, int64_t at, std::vector<Event>& out);
    void flush_play(int64_t ms, std::vector<Event>& out);
    void power_key(int value, int64_t ms, std::vector<Event>& out);
    void forget(int fd, int64_t ms, std::vector<Event>* out);
    bool wake_done(int64_t ms);
    void wake_track(int code, int value);

    std::vector<Dev> devs_;
    std::vector<int> fds_;
    Knob knob_;
    TouchCal cal_;
    bool log_touch_ = false;
    int raw_x_ = 0, raw_y_ = 0, slot_ = 0;
    bool touching_ = false, was_touching_ = false, moved_ = false;
    int64_t key_down_[6] = {-1, -1, -1, -1, -1, -1};
    int key_fd_[6] = {-1, -1, -1, -1, -1, -1};
    int knob_fd_ = -1;
    int read_fd_ = -1;
    bool key_held_[6] = {};
    int key_hold_ms_[6] = {};
    int64_t vol_next_[2] = {-1, -1};
    int vol_fd_[2] = {-1, -1}, vol_steps_[2] = {};
    int64_t vol_hold_at_[2] = {-1, -1};
    bool vol_held_[2] = {};
    int64_t power_down_ = -1;
    int power_fd_ = -1;
    bool power_held_ = false, power_second_ = false;
    bool power_short_on_ = false, power_tier_ = false, power_short_ = false;
    int64_t power_pending_ = -1, power_drop_ = -1;
    int64_t play_pending_[2] = {-1, -1};
    int64_t play_first_[2] = {-1, -1};
    bool play_long_[2] = {};
    PlayKey play_key_ = PlayKey::NowPlaying;
    bool power_immediate_ = false;
    bool remote_on_ = true, rew_down_ = false, ff_down_ = false, rew_end_ = false, ff_end_ = false;
    bool waking_ = false;
    int64_t wake_until_ = -1;
    std::vector<int> wake_down_;
};

TouchCal touch_cal(int x0, int x1, int y0, int y1);
void touch_to_u(const TouchCal& cal, int rx, int ry, fx& x, fx& y);

}
