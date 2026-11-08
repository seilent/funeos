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
#include "../gfx/wayland.h"
#include "log.h"

namespace fd {

namespace {

int slot_value(int fd, unsigned code, int slot, int fallback)
{
    struct {
        uint32_t code;
        int32_t v[16];
    } r{};
    r.code = code;
    if (slot < 0 || slot >= 16 || ioctl(fd, EVIOCGMTSLOTS(sizeof r), &r) < 0)
        return fallback;
    return r.v[slot];
}

constexpr int kDoubleMs = (int)(tok::input_knobDoubleMs >> kFxBits);
constexpr int kHoldMs = (int)(tok::input_knobHoldMs >> kFxBits);
constexpr int kHoldLongMs = (int)(tok::input_knobHoldLongMs >> kFxBits);
constexpr int kKeyHoldMs = (int)(tok::input_keyHoldMs >> kFxBits);
constexpr int kModeExitMs = (int)(tok::input_modeExitHoldMs >> kFxBits);
constexpr int kVolumeHoldMs = (int)(tok::input_volumeHoldMs >> kFxBits);
constexpr int kVolumeRepeatMs = (int)(tok::input_volumeRepeatMs >> kFxBits);
constexpr int kVolumeRepeatMax = 50;
constexpr bool kPowerDouble = board::kHasNav || board::kKeyMap == board::KeyMap::Icons;

enum { DevOther, DevTouch, DevKeys, DevRing, DevRemote };

bool avrcp_name(const char* name)
{
    size_t n = strlen(name);
    return n > 8 && !strcmp(name + n - 8, " (AVRCP)");
}

bool board_key(int code)
{
    for (int k : {board::kKeyPrev, board::kKeyPlay, board::kKeyNext, board::kKeyPower, board::kKeyVolUp,
                  board::kKeyVolDown, board::kKeyRingCw, board::kKeyRingCcw})
        if (k >= 0 && code == k)
            return true;
    return false;
}

static_assert(sizeof(input_event) == 2 * sizeof(long) + 8, "input_event must match the kernel layout");

}

bool key_device(const char* name)
{
    for (const char* k : board::kInputKeyDevs)
        if (!strcmp(name, k))
            return true;
    return *board::kInputAdcKeys && !strcmp(name, board::kInputAdcKeys);
}

TouchCal touch_cal(int x0, int x1, int y0, int y1)
{
    if (!board::kTouchAbsinfo || x1 <= x0 || y1 <= y0)
        return {};
    return {x0, x1, y0, y1, false};
}

void touch_to_px(const TouchCal& c, int rx, int ry, fx& x, fx& y)
{
    int a = c.swap ? ry : rx, b = c.swap ? rx : ry;
    x = (fx)((int64_t)(a - c.rx0) * (board::kOutputW - 1) * kOne / (c.rx1 == c.rx0 ? 1 : c.rx1 - c.rx0)) -
        fx_int((board::kOutputW - kPortraitW) / 2);
    y = (fx)((int64_t)(b - c.ry0) * (board::kOutputH - 1) * kOne / (c.ry1 == c.ry0 ? 1 : c.ry1 - c.ry0));
}

void touch_to_u(const TouchCal& c, int rx, int ry, fx& x, fx& y)
{
    touch_to_px(c, rx, ry, x, y);
    x = fx_div(x, tok::u);
    y = fx_div(y, tok::u);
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
        if (*board::kInputTouch && strstr(name, board::kInputTouch) && !host_touch_on_)
            kind = DevTouch;
        else if (key_device(name))
            kind = DevKeys;
        else if (*board::kInputRing && !strcmp(name, board::kInputRing))
            kind = DevRing;
        else if (*board::kInputRemote && !strcmp(name, board::kInputRemote))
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
            input_absinfo as{};
            raw_x_ = mt ? slot_value(fd, ABS_MT_POSITION_X, 0, ax.value) : ax.value;
            raw_y_ = mt ? slot_value(fd, ABS_MT_POSITION_Y, 0, ay.value) : ay.value;
            slot_ = mt && ioctl(fd, EVIOCGABS(ABS_MT_SLOT), &as) == 0 ? as.value : 0;
            log_info("funeos: touch seed slot %d x %d y %d\n", slot_, raw_x_, raw_y_);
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

void Input::add_touch(int fd, const TouchCal& cal, int rx, int ry)
{
    devs_.push_back({fd, DevTouch, true, false, false, "touch", ""});
    fds_.push_back(fd);
    cal_ = cal;
    raw_x_ = rx;
    raw_y_ = ry;
}

bool Input::set_hold(bool on, HoldLock lock, int64_t ms, std::vector<Event>& out)
{
    bool keys = on && lock != HoldLock::Screen, touch = on && lock != HoldLock::Keys;
    if (keys && !lock_keys_)
        for (const Dev& d : devs_)
            if ((d.kind == DevKeys && !d.avrcp) || d.kind == DevRing)
                forget(d.fd, ms, &out);
    bool cut = touch && !lock_touch_ && was_touching_;
    if (cut) {
        was_touching_ = false;
        held_touch_ = true;
    }
    lock_keys_ = keys;
    lock_touch_ = touch;
    return cut;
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
    for (int s = 0; s < 6; s++)
        if (key_down_[s] >= 0 && key_fd_[s] == fd) {
            int k = s % 3, p = s / 3;
            int64_t down = key_down_[s];
            if (out && key_held_[s] && k != 1)
                out->push_back({end[k], ms, 0, 0, p ? Src::Avrcp : Src::Board, false, -1, false, down});
            key_down_[s] = -1;
            key_held_[s] = false;
            if (out && k == 1 && !p && board::kHasNav)
                out->push_back({Ev::SelectUp, ms, 0, 0, Src::Board, false, -1, false, down});
            if (k == 1) {
                play_long_[p] = false;
                play_pending_[p] = play_first_[p];
                play_press_[p] = play_first_press_[p];
                play_first_[p] = -1;
            }
        }
    for (int v : {0, 1})
        if (vol_next_[v] >= 0 && vol_fd_[v] == fd) {
            if (out && board::kHasNav) {
                if (!vol_held_[v])
                    out->push_back({v ? Ev::VolDownHold : Ev::VolUpHold, ms, 0, 0, Src::Board, false, -1, false,
                                    vol_down_[v]});
                out->push_back(
                    {v ? Ev::VolDownRelease : Ev::VolUpRelease, ms, 0, 0, Src::Board, false, -1, false, vol_down_[v]});
            }
            vol_next_[v] = -1;
        }
    if (power_down_ >= 0 && power_fd_ == fd) {
        power_down_ = -1;
        power_tier_ = power_short_ = false;
    }
    wake_down_.clear();
}

void Input::power_key(int value, int64_t ms, std::vector<Event>& out)
{
    if (value && power_down_ < 0) {
        if (power_drop_ >= 0 && ms < power_drop_)
            return;
        power_drop_ = -1;
        power_second_ = false;
        flush_play(ms, out);
        if (power_pending_ >= 0) {
            if (kPowerDouble && ms - power_pending_ <= kDoubleMs)
                power_second_ = true;
            else
                out.push_back({Ev::PowerTap, std::min(ms, power_pending_ + kDoubleMs), 0, 0, Src::Board, false,
                               power_pending_, false, power_press_});
            power_pending_ = -1;
        }
        power_down_ = ms;
        power_fd_ = read_fd_;
        power_held_ = false;
        power_short_ = false;
        power_tier_ = power_short_on_ && !power_second_ && !power_immediate_;
    } else if (!value && power_down_ >= 0) {
        if (power_held_ || ms - power_down_ >= kHoldLongMs) {
            if (!power_held_)
                out.push_back(
                    {Ev::PowerHold, power_down_ + kHoldLongMs, 0, 0, Src::Board, false, -1, false, power_down_});
        } else if (power_short_ || (power_tier_ && power_short_on_ && ms - power_down_ >= kHoldMs)) {
            if (!power_short_)
                out.push_back(
                    {Ev::PowerHoldShort, power_down_ + kHoldMs, 0, 0, Src::Board, false, -1, false, power_down_});
            out.push_back({Ev::PowerHoldShortEnd, ms, 0, 0, Src::Board, false, -1, false, power_down_});
        } else if (!kPowerDouble) {
            out.push_back({Ev::PowerTap, ms, 0, 0, Src::Board, false, -1, false, power_down_});
        } else if (power_immediate_ && board::kHasNav) {
            out.push_back({Ev::PowerTap, ms, 0, 0, Src::Board, false, -1, false, power_down_});
            power_drop_ = ms + kDoubleMs;
        } else if (power_second_) {
            out.push_back({Ev::PowerDouble, ms, 0, 0, Src::Board, false, -1, false, power_press_});
        } else {
            power_pending_ = ms;
            power_press_ = power_down_;
        }
        power_down_ = -1;
        power_second_ = false;
        power_tier_ = power_short_ = false;
    }
}

void Input::after_wake(int64_t now)
{
    for (int s = 0; s < 6; s++) {
        key_down_[s] = -1;
        key_held_[s] = false;
    }
    for (int p : {0, 1}) {
        play_pending_[p] = play_first_[p] = -1;
        play_long_[p] = false;
    }
    for (int v : {0, 1}) {
        vol_next_[v] = vol_hold_at_[v] = -1;
        vol_held_[v] = false;
        vol_steps_[v] = 0;
    }
    power_down_ = power_pending_ = power_drop_ = -1;
    power_held_ = power_second_ = false;
    power_tier_ = power_short_ = false;
    rew_down_ = ff_down_ = rew_end_ = ff_end_ = false;
    touching_ = was_touching_ = moved_ = held_touch_ = false;
    wake_down_.clear();
    waking_ = true;
    wake_until_ = now + kWakeDropMs;
    std::vector<Event> none;
    std::vector<int> fds = fds_;
    for (int fd : fds)
        read(fd, none);
}

bool Input::all_up() const
{
    if (power_down_ >= 0 || touching_ || rew_down_ || ff_down_ || !wake_down_.empty())
        return false;
    for (int s = 0; s < 6; s++)
        if (key_down_[s] >= 0)
            return false;
    for (int v : {0, 1})
        if (vol_next_[v] >= 0)
            return false;
    return true;
}

bool Input::wake_done(int64_t ms)
{
    if (waking_ && ms >= wake_until_ && wake_down_.empty() && !touching_)
        waking_ = false;
    return !waking_;
}

void Input::wake_track(int code, int value)
{
    if (code == board::kKeyRingCw || code == board::kKeyRingCcw)
        return;
    auto it = std::find(wake_down_.begin(), wake_down_.end(), code);
    if (value && it == wake_down_.end())
        wake_down_.push_back(code);
    else if (!value && it != wake_down_.end())
        wake_down_.erase(it);
}

void Input::key(int code, int value, int64_t ms, std::vector<Event>& out, bool adc, bool avrcp)
{
    if (value == 2)
        return;
    if (!wake_done(ms)) {
        wake_track(code, value);
        return;
    }
    if (code == board::kKeyRingCw || code == board::kKeyRingCcw) {
        if (value) {
            flush_play(ms, out);
            out.push_back({code == board::kKeyRingCw ? Ev::KnobCw : Ev::KnobCcw, ms});
        }
        return;
    }
    if (!avrcp && code == board::kKeyPower) {
        power_key(value, ms, out);
        return;
    }
    if (!avrcp && (code == board::kKeyVolUp || code == board::kKeyVolDown)) {
        int v = code == board::kKeyVolDown;
        Ev kind = v ? Ev::VolDown : Ev::VolUp;
        if (value && vol_next_[v] < 0) {
            flush_play(ms, out);
            vol_next_[v] = vol_hold_at_[v] = ms + (adc ? board::kAdcHoldMs : kVolumeHoldMs);
            vol_down_[v] = ms;
            vol_fd_[v] = read_fd_;
            vol_steps_[v] = 0;
            vol_held_[v] = false;
            out.push_back({kind, ms, 0, 0, Src::Board, board::kHasNav});
        } else if (!value && vol_next_[v] >= 0) {
            if (board::kHasNav && !vol_held_[v] && ms >= vol_hold_at_[v]) {
                vol_held_[v] = true;
                out.push_back({v ? Ev::VolDownHold : Ev::VolUpHold, vol_hold_at_[v], 0, 0, Src::Board, false, -1, false,
                               vol_down_[v]});
            }
            for (; vol_next_[v] < ms && vol_steps_[v] < kVolumeRepeatMax;
                 vol_next_[v] += kVolumeRepeatMs, vol_steps_[v]++)
                out.push_back({kind, vol_next_[v], 0, 0, Src::Board, false, -1, false, vol_down_[v]});
            if (board::kHasNav)
                out.push_back(
                    {v ? Ev::VolDownRelease : Ev::VolUpRelease, ms, 0, 0, Src::Board, false, -1, false, vol_down_[v]});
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
    if (code == (avrcp ? KEY_PREVIOUSSONG : board::kKeyPrev))
        k = 0;
    else if (code == (avrcp ? KEY_PLAYPAUSE : board::kKeyPlay))
        k = 1;
    else if (code == (avrcp ? KEY_NEXTSONG : board::kKeyNext))
        k = 2;
    if (k < 0)
        return;
    if (k != 1 && !avrcp && swap_)
        k = 2 - k;
    static const Ev tap[3] = {Ev::Prev, Ev::Play, Ev::Next};
    static const Ev held[3] = {Ev::PrevHold, Ev::PlayHold, Ev::NextHold};
    static const Ev end[3] = {Ev::PrevHoldEnd, Ev::PlayHold, Ev::NextHoldEnd};
    int p = avrcp ? 1 : 0, s = k + 3 * p;
    Src src = avrcp ? Src::Avrcp : Src::Board;
    if (value) {
        if (key_down_[s] < 0) {
            if (k != 1 && !avrcp)
                flush_play(ms, out);
            if (k == 1 && !(avrcp && board::kHasNav)) {
                if (play_pending_[p] >= 0 && ms - play_pending_[p] > kDoubleMs) {
                    out.push_back({Ev::Play, play_pending_[p] + kDoubleMs, 0, 0, src, false, play_pending_[p], false,
                                   play_press_[p]});
                    play_pending_[p] = -1;
                }
                play_first_[p] = play_pending_[p];
                play_first_press_[p] = play_press_[p];
                play_pending_[p] = -1;
            }
            key_down_[s] = ms;
            key_held_[s] = false;
            key_hold_ms_[s] = adc ? board::kAdcHoldMs : kKeyHoldMs;
            key_fd_[s] = read_fd_;
            key_code_[s] = code;
            if (k == 1 && !avrcp && board::kHasNav)
                out.push_back({Ev::SelectDown, ms});
        }
        return;
    }
    s = 3 * p;
    while (s < 3 * p + 3 && !(key_down_[s] >= 0 && key_code_[s] == code))
        s++;
    if (s == 3 * p + 3)
        return;
    k = s - 3 * p;
    bool hold = ms - key_down_[s] >= key_hold_ms_[s];
    int64_t at = key_down_[s] + key_hold_ms_[s], down = key_down_[s];
    if (k == 1 && !avrcp && board::kHasNav)
        out.push_back({Ev::SelectUp, ms, 0, 0, Src::Board, false, -1, false, down});
    key_down_[s] = -1;
    if (k == 1) {
        if (!key_held_[s] && hold)
            play_hold(p, down, at, out);
        else if (!key_held_[s] && avrcp && board::kHasNav)
            out.push_back({Ev::Play, ms, 0, 0, src, false, -1, false, down});
        else if (!key_held_[s] && play_first_[p] >= 0)
            out.push_back({Ev::PlayDouble, ms, 0, 0, src, false, -1, false, play_first_press_[p]});
        else if (!key_held_[s]) {
            play_pending_[p] = ms;
            play_press_[p] = down;
        }
        if (!play_long_[p] && ms - down >= kModeExitMs)
            out.push_back({Ev::PlayHoldLong, down + kModeExitMs, 0, 0, src, false, -1, false, down});
        play_long_[p] = false;
        play_first_[p] = -1;
        key_held_[s] = false;
        return;
    }
    if (!key_held_[s] && hold)
        out.push_back({held[k], at, 0, 0, src, false, -1, false, down});
    out.push_back({key_held_[s] || hold ? end[k] : tap[k], ms, 0, 0, src, false, -1, false, down});
    key_held_[s] = false;
}

void Input::remote_key(int code, int value, int64_t ms, std::vector<Event>& out)
{
    if (value == 2)
        return;
    if (!wake_done(ms)) {
        wake_track(code, value);
        return;
    }
    if (code == KEY_REWIND || code == KEY_FASTFORWARD) {
        bool ff = code == KEY_FASTFORWARD;
        bool& down = ff ? ff_down_ : rew_down_;
        int64_t& at = ff ? ff_at_ : rew_at_;
        if (value && !down && remote_on_) {
            out.push_back({ff ? Ev::RemoteFf : Ev::RemoteRew, ms, 0, 0, Src::Remote});
            at = ms;
        } else if (!value && down) {
            out.push_back({ff ? Ev::RemoteFfEnd : Ev::RemoteRewEnd, ms, 0, 0, Src::Remote, false, -1, false, at});
        }
        down = value && (down || remote_on_);
        return;
    }
    if (!value || !remote_on_)
        return;
    if (code == KEY_PREVIOUSSONG)
        out.push_back({Ev::Prev, ms, 0, 0, Src::Remote});
    else if (code == KEY_PLAYPAUSE)
        out.push_back({Ev::Play, ms, 0, 0, Src::Remote});
    else if (code == KEY_NEXTSONG)
        out.push_back({Ev::Next, ms, 0, 0, Src::Remote});
}

void Input::flush_play(int64_t ms, std::vector<Event>& out)
{
    if (!board::kHasNav || play_pending_[0] < 0)
        return;
    out.push_back({Ev::Play, ms, 0, 0, Src::Board, false, play_pending_[0], false, play_press_[0]});
    play_pending_[0] = -1;
}

void Input::play_hold(int p, int64_t down, int64_t at, std::vector<Event>& out)
{
    Src src = p ? Src::Avrcp : Src::Board;
    if (play_first_[p] >= 0)
        out.push_back(
            {Ev::Play, play_first_[p] + kDoubleMs, 0, 0, src, false, play_first_[p], false, play_first_press_[p]});
    play_first_[p] = -1;
    out.push_back({Ev::PlayHold, at, 0, 0, src, false, -1, false, down});
}

void Input::tick(int64_t now, std::vector<Event>& out)
{
    wake_done(now);
    if (rew_end_)
        out.push_back({Ev::RemoteRewEnd, now, 0, 0, Src::Remote, false, -1, false, rew_at_});
    if (ff_end_)
        out.push_back({Ev::RemoteFfEnd, now, 0, 0, Src::Remote, false, -1, false, ff_at_});
    rew_end_ = ff_end_ = false;
    static const Ev held[3] = {Ev::PrevHold, Ev::PlayHold, Ev::NextHold};
    for (int s = 0; s < 6; s++)
        if (key_down_[s] >= 0 && !key_held_[s] && now - key_down_[s] >= key_hold_ms_[s]) {
            key_held_[s] = true;
            if (s % 3 == 1)
                play_hold(s / 3, key_down_[s], key_down_[s] + key_hold_ms_[s], out);
            else
                out.push_back({held[s % 3], key_down_[s] + key_hold_ms_[s], 0, 0, s < 3 ? Src::Board : Src::Avrcp,
                               false, -1, false, key_down_[s]});
        }
    for (int p : {0, 1})
        if (key_down_[1 + 3 * p] >= 0 && key_held_[1 + 3 * p] && !play_long_[p] &&
            now - key_down_[1 + 3 * p] >= kModeExitMs) {
            play_long_[p] = true;
            out.push_back({Ev::PlayHoldLong, key_down_[1 + 3 * p] + kModeExitMs, 0, 0, p ? Src::Avrcp : Src::Board,
                           false, -1, false, key_down_[1 + 3 * p]});
        }
    for (int v : {0, 1}) {
        if (vol_next_[v] >= 0 && board::kHasNav && !vol_held_[v] && now >= vol_hold_at_[v]) {
            vol_held_[v] = true;
            out.push_back({v ? Ev::VolDownHold : Ev::VolUpHold, vol_hold_at_[v], 0, 0, Src::Board, false, -1, false,
                           vol_down_[v]});
        }
        for (; vol_next_[v] >= 0 && vol_next_[v] <= now && vol_steps_[v] < kVolumeRepeatMax;
             vol_next_[v] += kVolumeRepeatMs, vol_steps_[v]++)
            out.push_back(
                {v ? Ev::VolDown : Ev::VolUp, vol_next_[v], 0, 0, Src::Board, false, -1, false, vol_down_[v]});
    }
    if (power_down_ >= 0 && power_tier_ && !power_short_ && now - power_down_ >= kHoldMs) {
        if (power_short_on_) {
            power_short_ = true;
            out.push_back({Ev::PowerHoldShort, power_down_ + kHoldMs, 0, 0, Src::Board, false, -1, false, power_down_});
        } else {
            power_tier_ = false;
        }
    }
    if (power_down_ >= 0 && !power_held_ && now - power_down_ >= kHoldLongMs) {
        power_held_ = true;
        out.push_back({Ev::PowerHold, power_down_ + kHoldLongMs, 0, 0, Src::Board, false, -1, false, power_down_});
    }
    if (power_pending_ >= 0 && now - power_pending_ > kDoubleMs) {
        out.push_back(
            {Ev::PowerTap, power_pending_ + kDoubleMs, 0, 0, Src::Board, false, power_pending_, false, power_press_});
        power_pending_ = -1;
    }
    if (power_drop_ >= 0 && now >= power_drop_)
        power_drop_ = -1;
    for (int p : {0, 1})
        if (play_pending_[p] >= 0 && now - play_pending_[p] > kDoubleMs) {
            out.push_back({Ev::Play, play_pending_[p] + kDoubleMs, 0, 0, p ? Src::Avrcp : Src::Board, false,
                           play_pending_[p], false, play_press_[p]});
            play_pending_[p] = -1;
        }
}

int64_t Input::deadline() const
{
    if (rew_end_ || ff_end_)
        return 0;
    int64_t d = -1;
    auto take = [&](int64_t t) {
        if (d < 0 || t < d)
            d = t;
    };
    for (int p : {0, 1})
        if (play_pending_[p] >= 0)
            take(play_pending_[p] + kDoubleMs + 1);
    for (int s = 0; s < 6; s++)
        if (key_down_[s] >= 0 && !key_held_[s])
            take(key_down_[s] + key_hold_ms_[s]);
    for (int p : {0, 1})
        if (key_down_[1 + 3 * p] >= 0 && !play_long_[p])
            take(key_down_[1 + 3 * p] + kModeExitMs);
    for (int v : {0, 1})
        if (vol_next_[v] >= 0 && vol_steps_[v] < kVolumeRepeatMax)
            take(vol_next_[v]);
    if (power_down_ >= 0 && power_tier_ && !power_short_)
        take(power_down_ + kHoldMs);
    if (power_down_ >= 0 && !power_held_)
        take(power_down_ + kHoldLongMs);
    if (power_pending_ >= 0)
        take(power_pending_ + kDoubleMs + 1);
    if (power_drop_ >= 0)
        take(power_drop_);
    return d;
}

void Input::touch_sync(int64_t ms, std::vector<Event>& out)
{
    bool on = touching_ && !lock_touch_;
    if (touching_ && lock_touch_ && !held_touch_) {
        out.push_back({Ev::HoldLocked, ms});
        held_touch_ = true;
    } else if (!touching_) {
        held_touch_ = false;
    }
    if (on || was_touching_) {
        Event e{on ? (was_touching_ ? Ev::TouchMove : Ev::TouchDown) : Ev::TouchUp, ms};
        touch_to_px(cal_, raw_x_, raw_y_, e.px_x, e.px_y);
        if constexpr (board::kOutputW != kPortraitW) {
            if (e.kind == Ev::TouchDown)
                outside_ = e.px_x < 0 || e.px_x > fx_int(kPortraitW - 1);
            if (outside_) {
                if (e.kind == Ev::TouchUp)
                    outside_ = false;
                was_touching_ = on;
                moved_ = false;
                return;
            }
            e.px_x = fx_clamp(e.px_x, 0, fx_int(kPortraitW - 1));
        }
        e.ppu = tok::u;
        e.x = fx_div(e.px_x, tok::u);
        e.y = fx_div(e.px_y, tok::u);
        e.bare_lift = e.kind == Ev::TouchUp && !moved_;
        if (e.kind != Ev::TouchMove || moved_)
            out.push_back(e);
        if (log_touch_ && e.kind != Ev::TouchMove)
            log_info("funeos: touch %s raw %d %d u %d %d\n", e.kind == Ev::TouchDown ? "down" : "up", raw_x_,
                    raw_y_, fx_round(e.x), fx_round(e.y));
    }
    was_touching_ = on;
    moved_ = false;
}

bool Input::host_touch(const WlTouch& t, std::vector<Event>& out)
{
    switch (t.kind) {
    case WlTouchKind::Down:
        if (host_id_ < 0) {
            host_id_ = t.id;
            raw_x_ = t.x;
            raw_y_ = t.y;
            touching_ = moved_ = true;
        }
        return false;
    case WlTouchKind::Motion:
        if (t.id == host_id_) {
            raw_x_ = t.x;
            raw_y_ = t.y;
            moved_ = true;
        }
        return false;
    case WlTouchKind::Up:
        if (t.id == host_id_) {
            touching_ = false;
            host_id_ = -1;
        }
        return false;
    case WlTouchKind::Frame:
        touch_sync(t.ms, out);
        return false;
    case WlTouchKind::Cancel:
        break;
    }
    bool held = touching_ || was_touching_;
    touching_ = was_touching_ = moved_ = outside_ = false;
    host_id_ = -1;
    return held;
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
                } else if (e.type == EV_KEY && !(lock_keys_ && !dev->avrcp)) {
                    read_fd_ = fd;
                    key(e.code, e.value, ms, out, dev->adc, dev->avrcp);
                    read_fd_ = -1;
                } else if (e.type == EV_KEY) {
                    if (e.value == 1 && board_key(e.code) && wake_done(ms))
                        out.push_back({Ev::HoldLocked, ms});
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
            } else if (e.type == EV_SYN && e.code == SYN_REPORT && waking_) {
                wake_done(ms);
                was_touching_ = touching_ && !lock_touch_;
                moved_ = false;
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
