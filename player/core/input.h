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
};

struct Event {
    Ev kind;
    int64_t ms = 0;
    fx x = 0, y = 0;
};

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
    void key(int code, int value, int64_t ms, std::vector<Event>& out);
    void remote_key(int code, int value, int64_t ms, std::vector<Event>& out);
    void set_remote(bool on) { remote_on_ = on; }
    Knob& knob() { return knob_; }

private:
    struct Dev {
        int fd;
        int kind;
        bool mono;
        std::string name, path;
    };
    void touch_sync(int64_t ms, std::vector<Event>& out);
    void play_hold(int64_t at, std::vector<Event>& out);

    std::vector<Dev> devs_;
    std::vector<int> fds_;
    Knob knob_;
    TouchCal cal_;
    bool log_touch_ = false;
    int raw_x_ = 0, raw_y_ = 0, slot_ = 0;
    bool touching_ = false, was_touching_ = false, moved_ = false;
    int64_t key_down_[3] = {-1, -1, -1};
    int key_fd_[3] = {-1, -1, -1};
    int read_fd_ = -1;
    bool key_held_[3] = {};
    int64_t play_pending_ = -1;
    int64_t play_first_ = -1;
    bool remote_on_ = true, rew_down_ = false, ff_down_ = false, rew_end_ = false, ff_end_ = false;
};

void touch_to_u(const TouchCal& cal, int rx, int ry, fx& x, fx& y);

}
