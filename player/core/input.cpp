#include "input.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "../gfx/canvas.h"
#include "log.h"

namespace fd {

namespace {

constexpr int kDoubleMs = (int)(tok::input_knobDoubleMs >> kFxBits);
constexpr int kHoldMs = (int)(tok::input_knobHoldMs >> kFxBits);
constexpr int kHoldLongMs = (int)(tok::input_knobHoldLongMs >> kFxBits);
constexpr int kKeyHoldMs = (int)(tok::input_keyHoldMs >> kFxBits);
constexpr int kVolumeHoldMs = (int)(tok::input_volumeHoldMs >> kFxBits);
constexpr int kVolumeRepeatMs = (int)(tok::input_volumeRepeatMs >> kFxBits);
constexpr int kVolumeRepeatMax = 50;

enum { DevOther, DevTouch, DevKeys, DevRing, DevRemote };

bool avrcp_name(const char* name)
{
    size_t n = strlen(name);
    return n > 8 && !strcmp(name + n - 8, " (AVRCP)");
}

static_assert(sizeof(input_event) == 2 * sizeof(long) + 8, "input_event must match the kernel layout");

}

TouchCal touch_cal(int x0, int x1, int y0, int y1)
{
    if (!board::kTouchAbsinfo || x1 <= x0 || y1 <= y0)
        return {};
    return {x0, x1, y0, y1, false};
}

void touch_to_u(const TouchCal& c, int rx, int ry, fx& x, fx& y)
{
    int a = c.swap ? ry : rx, b = c.swap ? rx : ry;
    int64_t px = (int64_t)(a - c.rx0) * (kPortraitW - 1) * kOne / (c.rx1 == c.rx0 ? 1 : c.rx1 - c.rx0);
    int64_t py = (int64_t)(b - c.ry0) * (kPortraitH - 1) * kOne / (c.ry1 == c.ry0 ? 1 : c.ry1 - c.ry0);
    x = fx_div((fx)px, tok::u);
    y = fx_div((fx)py, tok::u);
}

void Knob::press(int64_t ms, std::vector<Event>& out)
{
    if (pending_ >= 0 && ms - pending_ > kDoubleMs) {
        out.push_back({Ev::KnobSelect, pending_ + kDoubleMs});
        pending_ = -1;
    }
    down_ = true;
    down_at_ = ms;
    held_fired_ = 0;
    second_ = pending_ >= 0 && ms - pending_ <= kDoubleMs;
    if (second_)
        pending_ = -1;
}

void Knob::release(int64_t ms, std::vector<Event>& out)
{
    if (!down_)
        return;
    down_ = false;
    if (!held_fired_ && ms - down_at_ >= kHoldMs) {
        out.push_back({Ev::KnobHold, down_at_ + kHoldMs});
        held_fired_ = 1;
    }
    if (held_fired_ == 1 && ms - down_at_ >= kHoldLongMs) {
        out.push_back({Ev::KnobHoldLong, down_at_ + kHoldLongMs});
        held_fired_ = 2;
    }
    if (held_fired_ == 1)
        out.push_back({Ev::KnobHoldEnd, ms});
    if (held_fired_)
        pending_ = -1;
    else if (second_)
        out.push_back({Ev::KnobDouble, ms});
    else
        pending_ = ms;
    second_ = false;
}

void Knob::tick(int64_t now, std::vector<Event>& out)
{
    if (down_ && held_fired_ == 0 && now - down_at_ >= kHoldMs) {
        out.push_back({Ev::KnobHold, down_at_ + kHoldMs});
        held_fired_ = 1;
    }
    if (down_ && held_fired_ == 1 && now - down_at_ >= kHoldLongMs) {
        out.push_back({Ev::KnobHoldLong, down_at_ + kHoldLongMs});
        held_fired_ = 2;
    }
    if (pending_ >= 0 && now - pending_ > kDoubleMs) {
        out.push_back({Ev::KnobSelect, pending_ + kDoubleMs});
        pending_ = -1;
    }
}

int64_t Knob::deadline() const
{
    int64_t d = -1;
    auto take = [&](int64_t t) {
        if (d < 0 || t < d)
            d = t;
    };
    if (pending_ >= 0)
        take(pending_ + kDoubleMs + 1);
    if (down_ && held_fired_ == 0)
        take(down_at_ + kHoldMs);
    if (down_ && held_fired_ == 1)
        take(down_at_ + kHoldLongMs);
    return d;
}

Input::~Input()
{
    for (const Dev& d : devs_)
        ::close(d.fd);
}

void Input::open_all(bool log_touch)
{
    log_touch_ = log_touch;
    DIR* dir = opendir("/dev/input");
    if (!dir)
        return;
    while (dirent* e = readdir(dir)) {
        if (strncmp(e->d_name, "event", 5))
            continue;
        std::string p = std::string("/dev/input/") + e->d_name;
        int fd = ::open(p.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        char name[128] = "";
        ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
        int kind = DevOther;
        if (strstr(name, board::kInputTouch))
            kind = DevTouch;
        else if (!strcmp(name, board::kInputKeys) || (*board::kInputAdcKeys && !strcmp(name, board::kInputAdcKeys)))
            kind = DevKeys;
        else if (*board::kInputRing && !strcmp(name, board::kInputRing))
            kind = DevRing;
        else if (!strcmp(name, board::kInputRemote))
            kind = DevRemote;
        if (kind == DevOther) {
            ::close(fd);
            continue;
        }
        int clk = CLOCK_MONOTONIC;
        bool mono = ioctl(fd, EVIOCSCLOCKID, &clk) == 0;
        log_info("funeos: input %s '%s' monotonic %s\n", p.c_str(), name, mono ? "yes" : "no");
        if (kind == DevTouch) {
            input_absinfo ax{}, ay{};
            bool mt = ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) == 0 && ax.maximum > 0;
            if (mt)
                ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay);
            else {
                ioctl(fd, EVIOCGABS(ABS_X), &ax);
                ioctl(fd, EVIOCGABS(ABS_Y), &ay);
            }
            log_info("funeos: touch raw %s x %d..%d y %d..%d\n", mt ? "mt" : "st", ax.minimum, ax.maximum,
                    ay.minimum, ay.maximum);
            cal_ = touch_cal(ax.minimum, ax.maximum, ay.minimum, ay.maximum);
            if (const char* c = getenv("FUNEOS_TOUCHCAL")) {
                int s = 0;
                if (sscanf(c, "%d,%d,%d,%d,%d", &cal_.rx0, &cal_.rx1, &cal_.ry0, &cal_.ry1, &s) >= 4)
                    cal_.swap = s != 0;
            }
            log_info("funeos: touch cal x %d..%d y %d..%d swap %d\n", cal_.rx0, cal_.rx1, cal_.ry0, cal_.ry1,
                    cal_.swap);
        }
        bool adc = *board::kInputAdcKeys && !strcmp(name, board::kInputAdcKeys);
        devs_.push_back({fd, kind, mono, adc, false, name, p});
        fds_.push_back(fd);
    }
    closedir(dir);
}

int Input::open_avrcp()
{
    DIR* dir = opendir("/dev/input");
    if (!dir)
        return -1;
    int got = -1;
    while (dirent* e = readdir(dir)) {
        if (strncmp(e->d_name, "event", 5))
            continue;
        std::string p = std::string("/dev/input/") + e->d_name;
        bool known = false;
        for (const Dev& d : devs_)
            known = known || d.path == p;
        if (known)
            continue;
        int fd = ::open(p.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        char name[128] = "";
        ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
        if (!avrcp_name(name)) {
            ::close(fd);
            continue;
        }
        int clk = CLOCK_MONOTONIC;
        bool mono = ioctl(fd, EVIOCSCLOCKID, &clk) == 0;
        log_info("funeos: input %s '%s' monotonic %s\n", p.c_str(), name, mono ? "yes" : "no");
        devs_.push_back({fd, DevKeys, mono, false, true, name, p});
        fds_.push_back(fd);
        got = fd;
        break;
    }
    closedir(dir);
    return got;
}

void Input::add_keys(int fd, const std::string& name)
{
    bool adc = *board::kInputAdcKeys && name == board::kInputAdcKeys;
    devs_.push_back({fd, DevKeys, true, adc, avrcp_name(name.c_str()), name, ""});
    fds_.push_back(fd);
}

void Input::drop(int fd)
{
    for (size_t i = 0; i < devs_.size(); i++)
        if (devs_[i].fd == fd) {
            if (devs_[i].kind == DevRemote) {
                rew_end_ = rew_down_;
                ff_end_ = ff_down_;
                rew_down_ = ff_down_ = false;
            }
            ::close(fd);
            devs_.erase(devs_.begin() + long(i));
            break;
        }
    fds_.erase(std::remove(fds_.begin(), fds_.end(), fd), fds_.end());
    forget(fd, 0, nullptr);
}

void Input::forget(int fd, int64_t ms, std::vector<Event>* out)
{
    static const Ev end[3] = {Ev::PrevHoldEnd, Ev::PlayHold, Ev::NextHoldEnd};
    if (knob_fd_ == fd) {
        knob_ = Knob();
        knob_fd_ = -1;
    }
    for (int k = 0; k < 3; k++)
        if (key_down_[k] >= 0 && key_fd_[k] == fd) {
            if (out && key_held_[k] && k != 1)
                out->push_back({end[k], ms});
            key_down_[k] = -1;
            key_held_[k] = false;
            if (k == 1) {
                play_pending_ = play_first_;
                play_first_ = -1;
            }
        }
    for (int v : {0, 1})
        if (vol_next_[v] >= 0 && vol_fd_[v] == fd)
            vol_next_[v] = -1;
    if (power_down_ >= 0 && power_fd_ == fd)
        power_down_ = -1;
}

void Input::key(int code, int value, int64_t ms, std::vector<Event>& out, bool adc, bool avrcp)
{
    if (value == 2)
        return;
    if (code == board::kKeyRingCw || code == board::kKeyRingCcw) {
        if (value)
            out.push_back({code == board::kKeyRingCw ? Ev::KnobCw : Ev::KnobCcw, ms});
        return;
    }
    if (code == board::kKeyKnob) {
        knob_fd_ = read_fd_;
        if (value)
            knob_.press(ms, out);
        else
            knob_.release(ms, out);
        return;
    }
    if (!avrcp && code == board::kKeyPower) {
        if (value && power_down_ < 0) {
            power_down_ = ms;
            power_fd_ = read_fd_;
            power_held_ = false;
        } else if (!value && power_down_ >= 0) {
            if (!power_held_)
                out.push_back(ms - power_down_ >= kHoldLongMs ? Event{Ev::PowerHold, power_down_ + kHoldLongMs}
                                                              : Event{Ev::PowerTap, ms});
            power_down_ = -1;
        }
        return;
    }
    if (!avrcp && (code == board::kKeyVolUp || code == board::kKeyVolDown)) {
        int v = code == board::kKeyVolDown;
        Ev kind = v ? Ev::VolDown : Ev::VolUp;
        if (value && vol_next_[v] < 0) {
            vol_next_[v] = ms + (adc ? board::kAdcHoldMs : kVolumeHoldMs);
            vol_fd_[v] = read_fd_;
            vol_steps_[v] = 0;
            out.push_back({kind, ms});
        } else if (!value && vol_next_[v] >= 0) {
            for (; vol_next_[v] < ms && vol_steps_[v] < kVolumeRepeatMax;
                 vol_next_[v] += kVolumeRepeatMs, vol_steps_[v]++)
                out.push_back({kind, vol_next_[v]});
            vol_next_[v] = -1;
        }
        return;
    }
    if (code == KEY_PLAYCD || code == KEY_PAUSECD) {
        if (value)
            out.push_back({code == KEY_PLAYCD ? Ev::MediaPlay : Ev::MediaPause, ms});
        return;
    }
    int k = -1;
    if (code == board::kKeyPrev)
        k = 0;
    else if (code == board::kKeyPlay)
        k = 1;
    else if (code == board::kKeyNext)
        k = 2;
    if (k < 0)
        return;
    static const Ev tap[3] = {Ev::Prev, Ev::Play, Ev::Next};
    static const Ev held[3] = {Ev::PrevHold, Ev::PlayHold, Ev::NextHold};
    static const Ev end[3] = {Ev::PrevHoldEnd, Ev::PlayHold, Ev::NextHoldEnd};
    if (value) {
        if (key_down_[k] < 0) {
            if (k == 1) {
                if (play_pending_ >= 0 && ms - play_pending_ > kDoubleMs) {
                    out.push_back({Ev::Play, play_pending_ + kDoubleMs});
                    play_pending_ = -1;
                }
                play_first_ = play_pending_;
                play_pending_ = -1;
            }
            key_down_[k] = ms;
            key_held_[k] = false;
            key_hold_ms_[k] = adc ? board::kAdcHoldMs : kKeyHoldMs;
            key_fd_[k] = read_fd_;
        }
        return;
    }
    if (key_down_[k] < 0)
        return;
    bool hold = ms - key_down_[k] >= key_hold_ms_[k];
    int64_t at = key_down_[k] + key_hold_ms_[k];
    key_down_[k] = -1;
    if (k == 1) {
        if (!key_held_[k] && hold)
            play_hold(at, out);
        else if (!key_held_[k] && play_key_ == PlayKey::Previous)
            out.push_back({Ev::PlayPrev, ms});
        else if (!key_held_[k] && play_first_ >= 0)
            out.push_back({play_key_ == PlayKey::DoublePrevious ? Ev::PlayPrev : Ev::PlayDouble, ms});
        else if (!key_held_[k])
            play_pending_ = ms;
        play_first_ = -1;
        key_held_[k] = false;
        return;
    }
    if (!key_held_[k] && hold)
        out.push_back({held[k], at});
    out.push_back({key_held_[k] || hold ? end[k] : tap[k], ms});
    key_held_[k] = false;
}

void Input::remote_key(int code, int value, int64_t ms, std::vector<Event>& out)
{
    if (value == 2)
        return;
    if (code == KEY_REWIND || code == KEY_FASTFORWARD) {
        bool ff = code == KEY_FASTFORWARD;
        bool& down = ff ? ff_down_ : rew_down_;
        if (value && !down && remote_on_)
            out.push_back({ff ? Ev::RemoteFf : Ev::RemoteRew, ms});
        else if (!value && down)
            out.push_back({ff ? Ev::RemoteFfEnd : Ev::RemoteRewEnd, ms});
        down = value && (down || remote_on_);
        return;
    }
    if (!value || !remote_on_)
        return;
    if (code == KEY_PREVIOUSSONG)
        out.push_back({Ev::Prev, ms});
    else if (code == KEY_PLAYPAUSE)
        out.push_back({Ev::Play, ms});
    else if (code == KEY_NEXTSONG)
        out.push_back({Ev::Next, ms});
}

void Input::play_hold(int64_t at, std::vector<Event>& out)
{
    if (play_first_ >= 0)
        out.push_back({Ev::Play, play_first_ + kDoubleMs});
    play_first_ = -1;
    out.push_back({Ev::PlayHold, at});
}

void Input::tick(int64_t now, std::vector<Event>& out)
{
    knob_.tick(now, out);
    if (rew_end_)
        out.push_back({Ev::RemoteRewEnd, now});
    if (ff_end_)
        out.push_back({Ev::RemoteFfEnd, now});
    rew_end_ = ff_end_ = false;
    static const Ev held[3] = {Ev::PrevHold, Ev::PlayHold, Ev::NextHold};
    for (int k : {0, 1, 2})
        if (key_down_[k] >= 0 && !key_held_[k] && now - key_down_[k] >= key_hold_ms_[k]) {
            key_held_[k] = true;
            if (k == 1)
                play_hold(key_down_[k] + key_hold_ms_[k], out);
            else
                out.push_back({held[k], key_down_[k] + key_hold_ms_[k]});
        }
    for (int v : {0, 1})
        for (; vol_next_[v] >= 0 && vol_next_[v] <= now && vol_steps_[v] < kVolumeRepeatMax;
             vol_next_[v] += kVolumeRepeatMs, vol_steps_[v]++)
            out.push_back({v ? Ev::VolDown : Ev::VolUp, vol_next_[v]});
    if (power_down_ >= 0 && !power_held_ && now - power_down_ >= kHoldLongMs) {
        power_held_ = true;
        out.push_back({Ev::PowerHold, power_down_ + kHoldLongMs});
    }
    if (play_pending_ >= 0 && now - play_pending_ > kDoubleMs) {
        out.push_back({Ev::Play, play_pending_ + kDoubleMs});
        play_pending_ = -1;
    }
}

int64_t Input::deadline() const
{
    if (rew_end_ || ff_end_)
        return 0;
    int64_t d = knob_.deadline();
    if (play_pending_ >= 0 && (d < 0 || play_pending_ + kDoubleMs + 1 < d))
        d = play_pending_ + kDoubleMs + 1;
    for (int k : {0, 1, 2})
        if (key_down_[k] >= 0 && !key_held_[k] && (d < 0 || key_down_[k] + key_hold_ms_[k] < d))
            d = key_down_[k] + key_hold_ms_[k];
    for (int v : {0, 1})
        if (vol_next_[v] >= 0 && vol_steps_[v] < kVolumeRepeatMax && (d < 0 || vol_next_[v] < d))
            d = vol_next_[v];
    if (power_down_ >= 0 && !power_held_ && (d < 0 || power_down_ + kHoldLongMs < d))
        d = power_down_ + kHoldLongMs;
    return d;
}

void Input::touch_sync(int64_t ms, std::vector<Event>& out)
{
    if (touching_ || was_touching_) {
        Event e{touching_ ? (was_touching_ ? Ev::TouchMove : Ev::TouchDown) : Ev::TouchUp, ms};
        touch_to_u(cal_, raw_x_, raw_y_, e.x, e.y);
        if (e.kind != Ev::TouchMove || moved_)
            out.push_back(e);
        if (log_touch_ && e.kind != Ev::TouchMove)
            log_info("funeos: touch %s raw %d %d u %d %d\n", e.kind == Ev::TouchDown ? "down" : "up", raw_x_,
                    raw_y_, fx_round(e.x), fx_round(e.y));
    }
    was_touching_ = touching_;
    moved_ = false;
}

bool Input::read(int fd, std::vector<Event>& out)
{
    Dev* dev = nullptr;
    for (Dev& d : devs_)
        if (d.fd == fd)
            dev = &d;
    if (!dev)
        return false;
    input_event ev[32];
    ssize_t n;
    while ((n = ::read(fd, ev, sizeof ev)) > 0) {
        timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t read_ms = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
        for (int i = 0; i < (int)(n / (ssize_t)sizeof *ev); i++) {
            const input_event& e = ev[i];
            int64_t ms = dev->mono ? (int64_t)e.input_event_sec * 1000 + e.input_event_usec / 1000 : read_ms;
            if (dev->kind == DevRemote) {
                if (e.type == EV_KEY)
                    remote_key(e.code, e.value, ms, out);
                continue;
            }
            if (dev->kind != DevTouch) {
                if (dev->dropping) {
                    dev->dropping = !(e.type == EV_SYN && e.code == SYN_REPORT);
                } else if (e.type == EV_KEY) {
                    read_fd_ = fd;
                    key(e.code, e.value, ms, out, dev->adc, dev->avrcp);
                    read_fd_ = -1;
                } else if (e.type == EV_SYN && e.code == SYN_DROPPED) {
                    forget(fd, ms, &out);
                    dev->dropping = true;
                }
                continue;
            }
            if (log_touch_ && e.type != EV_SYN)
                log_info("funeos: touch ev type %d code %d value %d\n", e.type, e.code, e.value);
            if (e.type == EV_ABS) {
                if (e.code == ABS_MT_SLOT)
                    slot_ = e.value;
                else if (slot_ != 0)
                    continue;
                else if (e.code == ABS_MT_POSITION_X || e.code == ABS_X) {
                    raw_x_ = e.value;
                    moved_ = true;
                } else if (e.code == ABS_MT_POSITION_Y || e.code == ABS_Y) {
                    raw_y_ = e.value;
                    moved_ = true;
                } else if (e.code == ABS_MT_TRACKING_ID)
                    touching_ = e.value >= 0;
            } else if (e.type == EV_KEY && e.code == BTN_TOUCH) {
                touching_ = e.value != 0;
            } else if (e.type == EV_SYN && e.code == SYN_REPORT) {
                touch_sync(ms, out);
            }
        }
    }
    if (n < 0 && errno != EAGAIN && errno != EINTR) {
        fprintf(stderr, "funeos: input %s: %s, dropped\n", dev->name.c_str(), strerror(errno));
        return false;
    }
    return true;
}

}
