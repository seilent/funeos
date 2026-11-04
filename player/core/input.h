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
    Prev,
    PrevHold,
    Play,
    PlayHold,
    PlayHoldLong,
    PlayDouble,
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

enum class HoldLock : uint8_t { Screen, Keys, Both };
enum class KeyUse : uint8_t { Track, Menu };
enum class Src : uint8_t { Board, Remote, Avrcp };

constexpr fx kNoPx = INT32_MIN;

struct Event {
    Ev kind;
    int64_t ms = 0;
    fx x = 0, y = 0;
    Src src = Src::Board;
    bool nav = false;
    int64_t tap_at = -1;
    bool bare_lift = false;
    int64_t press_at = -1;
    fx px_x = kNoPx, px_y = kNoPx, ppu = 0;
    int64_t pressed() const { return press_at < 0 ? ms : press_at; }
};

inline Event std_event(Event e)
{
    e.ppu = tok::u;
    e.px_x = fx_mul(e.x, tok::u);
    e.px_y = fx_mul(e.y, tok::u);
    return e;
}

inline Event scoped(Event e)
{
    if (e.px_x == kNoPx) {
        e.ppu = fd::ppu();
        e.px_x = fx_mul(e.x, e.ppu);
        e.px_y = fx_mul(e.y, e.ppu);
    } else if (e.ppu != fd::ppu()) {
        e.ppu = fd::ppu();
        e.x = fx_div(e.px_x, e.ppu);
        e.y = fx_div(e.px_y, e.ppu);
    }
    return e;
}

constexpr int64_t kWakeDropMs = 500;

struct TouchCal {
    int rx0 = 0, rx1 = board::kTouchRawW - 1, ry0 = 0, ry1 = board::kTouchRawH - 1;
    bool swap = false;
};

class Input {
public:
    explicit Input(KeyUse use = KeyUse::Track) : use_(use) {}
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
    void add_touch(int fd, const TouchCal& cal, int rx = 0, int ry = 0);
    bool set_hold(bool on, HoldLock lock, int64_t ms, std::vector<Event>& out);
    void remote_key(int code, int value, int64_t ms, std::vector<Event>& out);
    void set_remote(bool on) { remote_on_ = on; }
    void set_swap(bool on) { swap_ = on && use_ == KeyUse::Track && board::kSwapKeys; }
    void set_power_immediate(bool on) { power_immediate_ = on; }
    void set_power_short(bool on) { power_short_on_ = on; }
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
    void play_hold(int p, int64_t down, int64_t at, std::vector<Event>& out);
    void flush_play(int64_t ms, std::vector<Event>& out);
    void power_key(int value, int64_t ms, std::vector<Event>& out);
    void forget(int fd, int64_t ms, std::vector<Event>* out);
    bool wake_done(int64_t ms);
    void wake_track(int code, int value);

    std::vector<Dev> devs_;
    std::vector<int> fds_;
    TouchCal cal_;
    bool log_touch_ = false;
    int raw_x_ = 0, raw_y_ = 0, slot_ = 0;
    bool touching_ = false, was_touching_ = false, moved_ = false;
    int64_t key_down_[6] = {-1, -1, -1, -1, -1, -1};
    int key_fd_[6] = {-1, -1, -1, -1, -1, -1};
    int key_code_[6] = {};
    int read_fd_ = -1;
    KeyUse use_;
    bool swap_ = false;
    bool key_held_[6] = {};
    int key_hold_ms_[6] = {};
    int64_t vol_next_[2] = {-1, -1};
    int vol_fd_[2] = {-1, -1}, vol_steps_[2] = {};
    int64_t vol_hold_at_[2] = {-1, -1}, vol_down_[2] = {-1, -1};
    bool vol_held_[2] = {};
    int64_t power_down_ = -1;
    int power_fd_ = -1;
    bool power_held_ = false, power_second_ = false;
    bool power_short_on_ = false, power_tier_ = false, power_short_ = false;
    int64_t power_pending_ = -1, power_drop_ = -1, power_press_ = -1;
    int64_t play_pending_[2] = {-1, -1}, play_press_[2] = {-1, -1};
    int64_t play_first_[2] = {-1, -1}, play_first_press_[2] = {-1, -1};
    bool play_long_[2] = {};
    bool power_immediate_ = false;
    bool remote_on_ = true, rew_down_ = false, ff_down_ = false, rew_end_ = false, ff_end_ = false;
    int64_t rew_at_ = -1, ff_at_ = -1;
    bool waking_ = false;
    bool lock_touch_ = false, lock_keys_ = false;
    int64_t wake_until_ = -1;
    std::vector<int> wake_down_;
};

bool key_device(const char* name);
TouchCal touch_cal(int x0, int x1, int y0, int y1);
void touch_to_px(const TouchCal& cal, int rx, int ry, fx& x, fx& y);
void touch_to_u(const TouchCal& cal, int rx, int ry, fx& x, fx& y);

}
