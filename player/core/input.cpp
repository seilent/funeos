#include "input.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <climits>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "../gfx/canvas.h"
#include "../gfx/wayland.h"
#include "keybits.h"
#include "log.h"
#include "logevent.h"

namespace fd {

namespace {

constexpr int kDoubleMs = (int)(tok::input_knobDoubleMs >> kFxBits);
constexpr int kHoldMs = (int)(tok::input_knobHoldMs >> kFxBits);
constexpr int kHoldLongMs = (int)(tok::input_knobHoldLongMs >> kFxBits);
constexpr int kKeyHoldMs = (int)(tok::input_keyHoldMs >> kFxBits);
constexpr int kModeExitMs = (int)(tok::input_modeExitHoldMs >> kFxBits);
constexpr int kVolumeHoldMs = (int)(tok::input_volumeHoldMs >> kFxBits);
constexpr int kVolumeRepeatMs = (int)(tok::input_volumeRepeatMs >> kFxBits);
constexpr int kVolumeRepeatMax = 50;
constexpr int kPadHoldMs = (int)(tok::input_padHoldMs >> kFxBits);
constexpr int kPadRepeatMs = (int)(tok::input_padRepeatMs >> kFxBits);
constexpr int kSeekTickMs = (int)(tok::seekTickMs >> kFxBits);
constexpr bool kPowerDouble = board::kHasNav || board::kKeyMap == board::KeyMap::Icons;

enum { DevOther, DevTouch, DevKeys, DevRing, DevRemote, DevPad };

constexpr int kPadButtons[] = {BTN_SOUTH, BTN_EAST, BTN_C, BTN_NORTH, BTN_WEST, BTN_Z, BTN_TL, BTN_TR,
                               BTN_TL2, BTN_TR2, BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR};

int pad_bit(int code)
{
    for (int i = 0; i < (int)(sizeof kPadButtons / sizeof kPadButtons[0]); i++)
        if (kPadButtons[i] == code)
            return i;
    return -1;
}

PadKey full_key(int code)
{
    switch (code) {
    case BTN_EAST:
        return PadKey::Accept;
    case BTN_SOUTH:
        return PadKey::Back;
    case BTN_WEST:
        return PadKey::Context;
    case BTN_NORTH:
        return PadKey::Y;
    case BTN_TL:
        return PadKey::L1;
    case BTN_TR:
        return PadKey::R1;
    case BTN_TL2:
        return PadKey::L2;
    case BTN_TR2:
        return PadKey::R2;
    case BTN_START:
        return PadKey::Start;
    case BTN_SELECT:
        return PadKey::Select;
    default:
        return PadKey::None;
    }
}

int pad_code(PadKey k)
{
    return k == PadKey::Context ? BTN_WEST : k == PadKey::L2 ? BTN_TL2 : k == PadKey::R2 ? BTN_TR2 : -1;
}

int pad_axis(PadKey k)
{
    return k == PadKey::Up || k == PadKey::Down ? ABS_HAT0Y : k == PadKey::Left || k == PadKey::Right ? ABS_HAT0X : -1;
}

int sys_ioctl(int fd, unsigned long req, void* arg) { return ::ioctl(fd, req, arg); }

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

uint8_t key_class(int code)
{
    if (code == board::kKeyVolUp || code == board::kKeyVolDown || code == board::kKeyRingCw ||
        code == board::kKeyRingCcw)
        return kLockVolume;
    if (code == board::kKeyPower)
        return kLockPower;
    if (code == board::kKeyPlay || code == KEY_PLAYCD || code == KEY_PAUSECD)
        return kLockPlay;
    if (code == board::kKeyPrev || code == board::kKeyNext)
        return kLockSkip;
    return kLockOther;
}

static_assert(board::kHoldKey <= KEY_MAX, "the hold key fits the key bitmap");
static_assert(board::kHoldSwCode <= SW_MAX, "the hold switch fits the switch bitmap");

int hold_bit(int fd, bool state)
{
    if constexpr (board::kHoldSwCode >= 0) {
        uint8_t sw[SW_MAX / 8 + 1] = {};
        int c = board::kHoldSwCode;
        if (ioctl(fd, state ? EVIOCGSW(sizeof sw) : EVIOCGBIT(EV_SW, sizeof sw), sw) < 0)
            return -1;
        int b = (sw[c / 8] >> (c % 8)) & 1;
        return state ? b == board::kHoldSwOn : b;
    }
    uint8_t bits[KEY_MAX / 8 + 1] = {};
    int k = board::kHoldKey;
    unsigned long req = state ? EVIOCGKEY(sizeof bits) : EVIOCGBIT(EV_KEY, sizeof bits);
    if (k < 0 || ioctl(fd, req, bits) < 0)
        return -1;
    return (bits[k / 8] >> (k % 8)) & 1;
}

static_assert(sizeof(input_event) == 2 * sizeof(long) + 8, "input_event must match the kernel layout");

}

Event pad_event(PadKey k, bool rep, int64_t ms)
{
    Event e{k == PadKey::Up       ? Ev::KnobCcw
            : k == PadKey::Down   ? Ev::KnobCw
            : k == PadKey::L1     ? Ev::PivotPrev
            : k == PadKey::R1     ? Ev::PivotNext
            : k == PadKey::Back   ? Ev::KnobDouble
            : k == PadKey::Accept ? Ev::KnobSelect
                                  : Ev::Pad,
            ms};
    e.pad = k;
    e.pad_rep = rep;
    return e;
}

bool key_device(const char* name)
{
    for (const char* k : board::kInputKeyDevs)
        if (!strcmp(name, k))
            return true;
    return *board::kInputAdcKeys && !strcmp(name, board::kInputAdcKeys);
}

bool touch_name_match(const char* name)
{
    for (const char* const* p = board::kInputTouch; *p; p++)
        if (strstr(name, *p))
            return true;
    return false;
}

static bool sysfs_name(const char* event, char (&name)[128])
{
    int fd = ::open((std::string("/sys/class/input/") + event + "/device/name").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    ssize_t n = ::read(fd, name, sizeof name - 1);
    ::close(fd);
    if (n <= 0)
        return false;
    name[name[n - 1] == '\n' ? n - 1 : n] = 0;
    return true;
}

static bool foreign_device(const char* event)
{
    char name[128];
    return sysfs_name(event, name) && !(*board::kInputTouch[0] && touch_name_match(name)) && !key_device(name) &&
           !(*board::kInputRing && !strcmp(name, board::kInputRing)) &&
           !(board::inline_remote() && !strcmp(name, board::kInputRemote));
}

TouchCal touch_cal(int x0, int x1, int y0, int y1)
{
    return {x0, x1, y0, y1, false};
}

const char* touch_absinfo(PadIoctl io, int fd, input_absinfo& ax, input_absinfo& ay)
{
    if (!io)
        io = sys_ioctl;
    if (io(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) != 0 || io(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) != 0)
        return strerror(errno);
    if (ax.maximum <= ax.minimum || ay.maximum <= ay.minimum)
        return "empty range";
    return nullptr;
}

const char* touch_seed(PadIoctl io, int fd, int& x, int& y)
{
    if (!io)
        io = sys_ioctl;
    x = y = 0;
    input_absinfo as{};
    bool slots = io(fd, EVIOCGABS(ABS_MT_SLOT), &as) == 0 && as.maximum > 0;
    for (int* v : {&x, &y}) {
        struct {
            uint32_t code;
            int32_t v[kTouchSlots];
        } r{};
        r.code = v == &x ? ABS_MT_POSITION_X : ABS_MT_POSITION_Y;
        if (io(fd, EVIOCGMTSLOTS(sizeof r), &r) == 0)
            *v = r.v[0];
        else if (errno != EINVAL || slots)
            return strerror(errno);
    }
    return nullptr;
}

void touch_to_px(const TouchCal& c, int rx, int ry, fx& x, fx& y)
{
    int a = c.swap ? ry : rx, b = c.swap ? rx : ry;
    x = (fx)((int64_t)(a - c.rx0) * (board::kOutputW - 1) * kOne / (c.rx1 == c.rx0 ? 1 : c.rx1 - c.rx0));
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
    if (pad_ino_ >= 0)
        ::close(pad_ino_);
}

void Input::open_all(bool log_touch)
{
    log_touch_ = log_touch;
    DIR* dir = opendir(input_dir_.c_str());
    if (!dir)
        return;
    while (dirent* e = readdir(dir)) {
        if (strncmp(e->d_name, "event", 5))
            continue;
        if (!*board::kInputPad && !pad_io_ && foreign_device(e->d_name))
            continue;
        std::string p = input_dir_ + "/" + e->d_name;
        int fd = ::open(p.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        char name[128] = "";
        (pad_io_ ? pad_io_ : sys_ioctl)(fd, EVIOCGNAME(sizeof name - 1), name);
        int kind = DevOther;
        if (*board::kInputPad && pad_fd_ < 0 && pad_match(fd, p, name))
            kind = DevPad;
        else if (*board::kInputTouch[0] && touch_name_match(name) && !host_touch_on_)
            kind = DevTouch;
        else if (key_device(name))
            kind = DevKeys;
        else if (*board::kInputRing && !strcmp(name, board::kInputRing))
            kind = DevRing;
        else if (board::inline_remote() && !strcmp(name, board::kInputRemote))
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
            if (const char* why = touch_absinfo(touch_io_, fd, ax, ay)) {
                fprintf(stderr, "funeos: touch %s '%s' refused: mt absinfo x %d..%d y %d..%d, %s\n", p.c_str(), name,
                        ax.minimum, ax.maximum, ay.minimum, ay.maximum, why);
                ::close(fd);
                continue;
            }
            int sx, sy;
            if (const char* why = touch_seed(touch_io_, fd, sx, sy)) {
                fprintf(stderr, "funeos: touch %s '%s' refused: mt slots, %s\n", p.c_str(), name, why);
                ::close(fd);
                continue;
            }
            log_info("funeos: touch raw mt x %d..%d y %d..%d\n", ax.minimum, ax.maximum, ay.minimum, ay.maximum);
            cal_ = touch_cal(ax.minimum, ax.maximum, ay.minimum, ay.maximum);
#if FD_DEVCTL
            if (const char* c = getenv("FUNEOS_TOUCHCAL")) {
                int s = 0;
                if (sscanf(c, "%d,%d,%d,%d,%d", &cal_.rx0, &cal_.rx1, &cal_.ry0, &cal_.ry1, &s) >= 4)
                    cal_.swap = s != 0;
            }
#endif
            log_info("funeos: touch cal x %d..%d y %d..%d swap %d\n", cal_.rx0, cal_.rx1, cal_.ry0, cal_.ry1,
                    cal_.swap);
            raw_x_ = sx;
            raw_y_ = sy;
            touch_open(0, 1);
            int e = touch_state(fd, nullptr);
            if (e && (e != EINVAL || slots_ > 1)) {
                fprintf(stderr, "funeos: touch %s '%s' refused: mt slots, %s\n", p.c_str(), name, strerror(e));
                ::close(fd);
                continue;
            }
            log_info("funeos: touch seed slot %d x %d y %d\n", slot_, raw_x_, raw_y_);
        }
        bool adc = *board::kInputAdcKeys && !strcmp(name, board::kInputAdcKeys);
        bool hold = kind == DevKeys && (!*board::kHoldSwDev || !strcmp(name, board::kHoldSwDev)) &&
            hold_bit(fd, false) == 1;
        bool held = hold && hold_bit(fd, true) == 1;
        if (kind == DevPad)
            pad_fd_ = fd;
        devs_.push_back({fd, kind, mono, adc, false, name, p, false, hold, held});
        fds_.push_back(fd);
    }
    closedir(dir);
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    after_wake((int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000, true);
    if (*board::kInputPad && pad_ino_ < 0) {
        pad_ino_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (pad_ino_ >= 0 && inotify_add_watch(pad_ino_, input_dir_.c_str(), IN_CREATE | IN_ATTRIB) < 0) {
            ::close(pad_ino_);
            pad_ino_ = -1;
        }
    }
    if (pad_fd_ >= 0)
        pad_sync();
}

void Input::adc_check() const
{
    if (!*board::kInputAdcKeys)
        return;
    for (const Dev& d : devs_)
        if (d.adc)
            return;
    fprintf(stderr, "funeos: adc keys '%s' not found after the boot rows\n", board::kInputAdcKeys);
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
        char name[128] = "";
        if (known || (sysfs_name(e->d_name, name) && !avrcp_name(name)))
            continue;
        int fd = ::open(p.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        name[0] = 0;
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

void Input::add_touch(int fd, const TouchCal& cal, int rx, int ry, int slot, int slots)
{
    devs_.push_back({fd, DevTouch, true, false, false, "touch", ""});
    fds_.push_back(fd);
    cal_ = cal;
    raw_x_ = rx;
    raw_y_ = ry;
    touch_open(slot, slots);
    touch_state(fd, nullptr);
}

void Input::touch_open(int slot, int slots)
{
    slot_ = slot;
    track_ = -1;
    slots_ = std::clamp(slots, 1, kTouchSlots);
    std::fill(slot_x_, slot_x_ + kTouchSlots, raw_x_);
    std::fill(slot_y_, slot_y_ + kTouchSlots, raw_y_);
}

int Input::touch_state(int fd, int* ids)
{
    PadIoctl io = touch_io_ ? touch_io_ : sys_ioctl;
    input_absinfo as{};
    if (io(fd, EVIOCGABS(ABS_MT_SLOT), &as) != 0)
        return errno;
    slot_ = as.value;
    slots_ = std::clamp(as.maximum + 1, 1, kTouchSlots);
    struct {
        uint32_t code;
        int32_t v[kTouchSlots];
    } r{};
    for (int* dst : {slot_x_, slot_y_, ids}) {
        if (!dst)
            break;
        r.code = dst == slot_x_ ? ABS_MT_POSITION_X : dst == slot_y_ ? ABS_MT_POSITION_Y : ABS_MT_TRACKING_ID;
        if (io(fd, EVIOCGMTSLOTS(sizeof r), &r) != 0)
            return errno;
        std::copy(r.v, r.v + slots_, dst);
    }
    return 0;
}

const char* Input::touch_resync(int fd, const char*& what)
{
    int k = track_, ids[kTouchSlots];
    what = "mt slots";
    if (int e = touch_state(fd, ids)) {
        if (e != EINVAL || slots_ > 1)
            return strerror(e);
        uint8_t bits[KEY_MAX / 8 + 1] = {};
        if ((touch_io_ ? touch_io_ : sys_ioctl)(fd, EVIOCGKEY(sizeof bits), bits) < 0) {
            what = "touch keys";
            return strerror(errno);
        }
        if (!(bits[BTN_TOUCH / 8] & (1 << (BTN_TOUCH % 8)))) {
            touching_ = false;
            track_ = -1;
        }
        return nullptr;
    }
    if (k < 0) {
        touching_ = false;
        return nullptr;
    }
    bool in = k < slots_;
    if (in && ids[k] == track_id_) {
        moved_ = moved_ || raw_x_ != slot_x_[k] || raw_y_ != slot_y_[k];
        raw_x_ = slot_x_[k];
        raw_y_ = slot_y_[k];
        return nullptr;
    }
    if (in && ids[k] < 0) {
        raw_x_ = slot_x_[k];
        raw_y_ = slot_y_[k];
    }
    touching_ = false;
    track_ = -1;
    return nullptr;
}

bool Input::set_hold(bool on, uint8_t held_lock, uint8_t free_lock, int64_t ms, std::vector<Event>& out)
{
    hold_on_ = on;
    hold_lock_ = held_lock;
    free_lock_ = free_lock;
    bool cut = lock_hold(ms, out) || hold_cut_;
    hold_cut_ = false;
    return cut;
}

bool Input::key_locked(int code) const { return lock_keys_ & key_class(code); }

bool Input::hold_key() const
{
    for (const Dev& d : devs_)
        if (d.hold && d.held)
            return true;
    return false;
}

bool Input::lock_hold(int64_t ms, std::vector<Event>& out)
{
    uint8_t lock = hold_on_ || hold_key() ? hold_lock_ : free_lock_;
    uint8_t keys = uint8_t(lock & kLockKeys);
    bool touch = (lock & kLockTouch) != 0;
    if (uint8_t fresh = uint8_t(keys & ~lock_keys_))
        for (const Dev& d : devs_)
            if ((d.kind == DevKeys && !d.avrcp) || d.kind == DevRing)
                forget(d.fd, ms, &out, fresh);
    bool cut = touch && !lock_touch_ && was_touching_;
    if (cut) {
        was_touching_ = false;
        held_touch_ = true;
    }
    if (keys != lock_keys_)
        power_lost_ = false;
    lock_keys_ = keys;
    lock_touch_ = touch;
    return cut;
}

bool Input::drop(int fd)
{
    bool cut = false;
    for (size_t i = 0; i < devs_.size(); i++)
        if (devs_[i].fd == fd) {
            if (devs_[i].kind == DevRemote) {
                rew_end_ = rew_down_;
                ff_end_ = ff_down_;
                rew_down_ = ff_down_ = false;
            }
            if (devs_[i].kind == DevTouch) {
                cut = touching_ || was_touching_;
                touching_ = was_touching_ = touch_wake_ = false;
                track_ = -1;
            }
            ::close(fd);
            devs_.erase(devs_.begin() + long(i));
            break;
        }
    if (fd == pad_fd_) {
        pad_fd_ = -1;
        grabbed_ = false;
        grab_by_ = pad_next_ = -1;
        pad_rep_ = 0;
        pad_rep_key_ = PadKey::None;
        pad_held_ = 0;
        hat_x_ = hat_y_ = 0;
        gas_ = brake_ = false;
    }
    fds_.erase(std::remove(fds_.begin(), fds_.end(), fd), fds_.end());
    ahead_.erase(std::remove_if(ahead_.begin(), ahead_.end(), [fd](const auto& e) { return e.first == fd; }), ahead_.end());
    forget(fd, 0, &lost_);
    lost_.erase(std::remove_if(lost_.begin(), lost_.end(),
                               [](const Event& e) { return e.kind != Ev::PrevHoldEnd && e.kind != Ev::NextHoldEnd; }),
                lost_.end());
    return cut;
}

void Input::forget(int fd, int64_t ms, std::vector<Event>* out, uint8_t classes)
{
    static const Ev end[3] = {Ev::PrevHoldEnd, Ev::PlayHold, Ev::NextHoldEnd};
    for (int s = 0; s < 6; s++)
        if (key_down_[s] >= 0 && key_fd_[s] == fd && (key_class(key_code_[s]) & classes)) {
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
        if ((classes & kLockVolume) && vol_next_[v] >= 0 && vol_fd_[v] == fd) {
            if (out && board::kHasNav) {
                if (!vol_held_[v])
                    out->push_back({v ? Ev::VolDownHold : Ev::VolUpHold, ms, 0, 0, Src::Board, false, -1, false,
                                    vol_down_[v]});
                out->push_back(
                    {v ? Ev::VolDownRelease : Ev::VolUpRelease, ms, 0, 0, Src::Board, false, -1, false, vol_down_[v]});
            }
            vol_next_[v] = -1;
        }
    if ((classes & kLockPower) && power_down_ >= 0 && power_fd_ == fd) {
        power_down_ = -1;
        power_tier_ = power_short_ = false;
        power_lost_ = true;
    }
    auto gone = [fd, classes](const std::pair<int, int>& w) {
        return w.first == fd && (key_class(w.second) & classes) != 0;
    };
    wake_down_.erase(std::remove_if(wake_down_.begin(), wake_down_.end(), gone), wake_down_.end());
    open_down_.erase(std::remove_if(open_down_.begin(), open_down_.end(), gone), open_down_.end());
}

void Input::power_key(int value, int64_t ms, std::vector<Event>& out)
{
    power_lost_ = false;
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

void Input::after_wake(int64_t now, bool open)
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
    lost_.clear();
    pad_rep_ = 0;
    pad_rep_key_ = PadKey::None;
    pad_next_ = -1;
    touching_ = was_touching_ = moved_ = held_touch_ = touch_wake_ = false;
    track_ = -1;
    ring_open_ = false;
    wake_down_.clear();
    open_down_.clear();
    waking_ = true;
    resume_code_ = -1;
    wake_power_ = !open;
    wake_until_ = now + kWakeDropMs;
    if (open)
        for (const Dev& d : devs_) {
            std::vector<int> codes;
            if (d.kind == DevTouch || d.kind == DevPad || !key_bits(nullptr, d.fd, codes))
                continue;
            for (int c : codes)
                if ((!d.hold || c != board::kHoldKey) && c != board::kKeyRingCw && c != board::kKeyRingCcw) {
                    log_info("funeos: input %s '%s' key %d held at open\n", d.path.c_str(), d.name.c_str(), c);
                    open_down_.push_back({d.fd, c});
                }
        }
    std::vector<Event> none;
    std::vector<int> fds = fds_;
    for (int fd : fds)
        read(fd, none);
}

#if FD_DEVCTL
bool Input::release_all(int64_t ms, std::vector<Event>& out)
{
    if (power_down_ >= 0 && power_short_)
        out.push_back({Ev::PowerHoldShortEnd, ms, 0, 0, Src::Board, false, -1, false, power_down_});
    if (rew_down_)
        out.push_back({Ev::RemoteRewEnd, ms, 0, 0, Src::Remote, false, -1, false, rew_at_});
    if (ff_down_)
        out.push_back({Ev::RemoteFfEnd, ms, 0, 0, Src::Remote, false, -1, false, ff_at_});
    rew_down_ = ff_down_ = false;
    if (pad_rep_key_ != PadKey::None && pad_rep_key_ != PadKey::Context) {
        Event u = pad_event(pad_rep_key_, pad_steps_ > 0, ms);
        u.kind = Ev::PadUp;
        out.push_back(u);
    }
    pad_rep_ = 0;
    pad_rep_key_ = PadKey::None;
    pad_next_ = -1;
    for (int fd : fds_)
        forget(fd, ms, &out);
    bool cut = was_touching_ && !waking_;
    if (waking_) {
        was_touching_ = false;
    } else {
        bool down = touching_;
        touching_ = false;
        touch_sync(ms, out);
        touching_ = down;
    }
    return cut;
}
#endif

int Input::own_down() const
{
    return (key_down_[0] >= 0 ? kDownPrev : 0) | (key_down_[1] >= 0 && !key_held_[1] ? kDownPlay : 0) |
           (key_down_[2] >= 0 ? kDownNext : 0);
}

bool Input::any_down() const
{
    if (power_down_ >= 0 || rew_down_ || ff_down_)
        return true;
    for (int s = 0; s < 6; s++)
        if (key_down_[s] >= 0)
            return true;
    for (int v : {0, 1})
        if (vol_next_[v] >= 0)
            return true;
    return false;
}

bool Input::all_up() const { return !touching_ && wake_down_.empty() && !any_down(); }

bool Input::wake_done(int64_t ms)
{
    if (ms < wake_until_) {
        if (!was_touching_ && !any_down())
            waking_ = true;
        return false;
    }
    if (waking_ && wake_down_.empty() && !touching_)
        waking_ = false;
    return !waking_;
}

bool Input::wake_held(int fd, int code) const
{
    return std::find(wake_down_.begin(), wake_down_.end(), std::make_pair(fd, code)) != wake_down_.end();
}

void Input::wake_track(int fd, int code, int value)
{
    if (code == board::kKeyRingCw || code == board::kKeyRingCcw)
        return;
    auto it = std::find(wake_down_.begin(), wake_down_.end(), std::make_pair(fd, code));
    if (value && it == wake_down_.end())
        wake_down_.push_back({fd, code});
    else if (!value && it != wake_down_.end())
        wake_down_.erase(it);
}

bool Input::open_drop(int fd, int code, int value)
{
    auto it = std::find(open_down_.begin(), open_down_.end(), std::make_pair(fd, code));
    if (it == open_down_.end())
        return false;
    if (!value)
        open_down_.erase(it);
    return true;
}

void Input::key(int code, int value, int64_t ms, std::vector<Event>& out, bool adc, bool avrcp)
{
    if (value == 2 || open_drop(read_fd_, code, value))
        return;
    key_edges_ += value == 1;
    if (!wake_done(ms) || (!value && wake_held(read_fd_, code))) {
        if (power_wake_ && wake_power_ && !avrcp && code == board::kKeyPower) {
            power_down_ = value ? ms : -1;
            power_fd_ = read_fd_;
            power_held_ = false;
            power_lost_ = false;
        }
        wake_track(read_fd_, code, value);
        return;
    }
    if (code == board::kKeyRingCw || code == board::kKeyRingCcw) {
        if (value) {
            bool edge = board::kRingPairMs > 0 && ring_open_ && code == ring_code_ &&
                ms - ring_at_ <= board::kRingPairMs;
            ring_open_ = !edge;
            ring_code_ = code;
            ring_at_ = ms;
            if (edge)
                return;
            flush_play(ms, out);
            bool cw = code == board::kKeyRingCw;
            if (board::kHasNav)
                out.push_back({cw ? Ev::KnobCw : Ev::KnobCcw, ms});
            else
                out.push_back({cw == board::kCwLouder ? Ev::VolUp : Ev::VolDown, ms});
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
        k = fourth_prev_ && !avrcp ? 0 : 1;
    else if (code == (avrcp ? KEY_NEXTSONG : board::kKeyNext))
        k = 2;
    if (k < 0)
        return;
    if (k != 1 && !avrcp && (swap_ || pos_swap_))
        k = 2 - k;
    static const Ev tap[3] = {Ev::Prev, Ev::Play, Ev::Next};
    static const Ev held[3] = {Ev::PrevHold, Ev::PlayHold, Ev::NextHold};
    static const Ev end[3] = {Ev::PrevHoldEnd, Ev::PlayHold, Ev::NextHoldEnd};
    static const Ev press[3] = {Ev::PrevDown, Ev::PlayDown, Ev::NextDown};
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
            if (want_down_ && !avrcp)
                out.push_back({press[k], ms, 0, 0, src, false, -1, false, ms});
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
        bool up = want_down_ && !avrcp && !key_held_[s] && !hold;
        bool single = want_down_ && !avrcp;
        if (!key_held_[s] && hold)
            play_hold(p, down, at, out);
        else if (!key_held_[s] && avrcp && board::kHasNav)
            out.push_back({Ev::Play, ms, 0, 0, src, false, -1, false, down});
        else if (!key_held_[s] && play_first_[p] >= 0 && !single)
            out.push_back({Ev::PlayDouble, ms, 0, 0, src, false, -1, false, play_first_press_[p]});
        else if (!key_held_[s] && !single) {
            play_pending_[p] = ms;
            play_press_[p] = down;
        }
        if (!play_long_[p] && ms - down >= kModeExitMs)
            out.push_back({Ev::PlayHoldLong, down + kModeExitMs, 0, 0, src, false, -1, false, down});
        play_long_[p] = false;
        play_first_[p] = -1;
        key_held_[s] = false;
        if (up) {
            out.push_back({Ev::PlayUp, ms, 0, 0, src, false, down, false, down});
            out.push_back({Ev::Play, ms, 0, 0, src, false, -1, false, down});
        }
        return;
    }
    if (!key_held_[s] && hold)
        out.push_back({held[k], at, 0, 0, src, false, -1, false, down});
    out.push_back({key_held_[s] || hold ? end[k] : tap[k], ms, 0, 0, src, false, -1, false, down});
    key_held_[s] = false;
}

void Input::remote_key(int code, int value, int64_t ms, std::vector<Event>& out)
{
    if (value == 2 || open_drop(read_fd_, code, value))
        return;
    if (!wake_done(ms) || (!value && wake_held(read_fd_, code))) {
        wake_track(read_fd_, code, value);
        return;
    }
    key_edges_ += value == 1;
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

const Input::Dev* Input::key_dev(int code) const
{
    if (code < 0 || code > KEY_MAX)
        return nullptr;
    for (const Dev& d : devs_) {
        if ((d.kind != DevKeys && d.kind != DevRing) || d.path.empty())
            continue;
        uint8_t bits[KEY_MAX / 8 + 1] = {};
        if (ioctl(d.fd, EVIOCGBIT(EV_KEY, sizeof bits), bits) >= 0 && ((bits[code / 8] >> (code % 8)) & 1))
            return &d;
    }
    return nullptr;
}

void Input::resume_key(int code, int64_t at)
{
    resume_code_ = code;
    resume_at_ = at;
}

void Input::tick(int64_t now, std::vector<Event>& out)
{
    if (!ahead_.empty()) {
        std::vector<int> fds = fds_;
        for (int fd : fds)
            if (std::any_of(ahead_.begin(), ahead_.end(), [fd](const auto& e) { return e.first == fd; }))
                read(fd, out);
    }
    if (resume_code_ >= 0 && now >= resume_at_) {
        int code = resume_code_;
        resume_code_ = -1;
        const Dev* d = key_dev(code);
        if (d && key_locked(code)) {
            if (board_key(code))
                out.push_back({Ev::HoldLocked, now});
        } else if (d) {
            read_fd_ = d->fd;
            key(code, 1, now, out, d->adc);
            key(code, 0, now, out, d->adc);
            read_fd_ = -1;
        }
    }
    wake_done(now);
    pad_tick(now, out);
    if (rew_end_)
        out.push_back({Ev::RemoteRewEnd, now, 0, 0, Src::Remote, false, -1, false, rew_at_});
    if (ff_end_)
        out.push_back({Ev::RemoteFfEnd, now, 0, 0, Src::Remote, false, -1, false, ff_at_});
    rew_end_ = ff_end_ = false;
    for (Event& e : lost_) {
        e.ms = now;
        out.push_back(e);
    }
    lost_.clear();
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
    if (key_wait_ >= 0 && now >= key_wait_)
        key_wait_ = -1;
    for (int p : {0, 1})
        if (play_pending_[p] >= 0 && now - play_pending_[p] > kDoubleMs) {
            out.push_back({Ev::Play, play_pending_[p] + kDoubleMs, 0, 0, p ? Src::Avrcp : Src::Board, false,
                           play_pending_[p], false, play_press_[p]});
            play_pending_[p] = -1;
        }
}

int64_t Input::deadline() const
{
    if (rew_end_ || ff_end_ || !lost_.empty())
        return 0;
    int64_t d = -1;
    auto take = [&](int64_t t) {
        if (d < 0 || t < d)
            d = t;
    };
    if (pad_next_ >= 0)
        take(pad_next_);
    if (grab_by_ >= 0)
        take(grab_by_);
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
    if (key_wait_ >= 0)
        take(key_wait_);
    if (resume_code_ >= 0)
        take(resume_at_);
    return d;
}

void Input::touch_frame(int64_t ms, std::vector<Event>& out)
{
    bool drop = waking_ || touch_wake_;
    if (!wake_done(ms) || drop) {
        touch_wake_ = touching_ && !waking_;
        was_touching_ = touching_ && !lock_touch_ && waking_;
        moved_ = false;
    } else {
        touch_sync(ms, out);
    }
    if (track_ == -2)
        track_ = -1;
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
        e.ppu = tok::u;
        e.x = fx_div(e.px_x, tok::u);
        e.y = fx_div(e.px_y, tok::u);
        e.bare_lift = e.kind == Ev::TouchUp && !moved_;
        if (e.kind != Ev::TouchMove || moved_)
            out.push_back(e);
        if (log_touch_ && !touch_quiet_ && e.kind != Ev::TouchMove)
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
    touching_ = was_touching_ = moved_ = false;
    host_id_ = -1;
    return held;
}

bool pad_ids(const char* name, unsigned bus, unsigned vendor, unsigned product, const char* phys)
{
    return *board::kInputPad && !strcmp(name, board::kInputPad) && bus == board::kPadBus &&
           vendor == board::kPadVendor && product == board::kPadProduct && !strcmp(phys, board::kPadPhys);
}

void Input::set_input_dir(const std::string& dir, const std::string& pad_link)
{
    input_dir_ = dir;
    pad_link_ = pad_link;
}

int Input::pad_ioctl(unsigned long req, void* arg)
{
    return pad_fd_ < 0 ? -1 : (pad_io_ ? pad_io_ : sys_ioctl)(pad_fd_, req, arg);
}

bool Input::pad_match(int fd, const std::string& path, const char* name)
{
    char target[PATH_MAX], self[PATH_MAX];
    if (!pad_link_.empty() && realpath(pad_link_.c_str(), target))
        return realpath(path.c_str(), self) && !strcmp(self, target);
    input_id id{};
    char phys[64] = "";
    PadIoctl io = pad_io_ ? pad_io_ : sys_ioctl;
    if (io(fd, EVIOCGID, &id) < 0)
        return false;
    io(fd, EVIOCGPHYS(sizeof phys - 1), phys);
    return pad_ids(name, id.bustype, id.vendor, id.product, phys);
}

void Input::add_pad(int fd)
{
    pad_fd_ = fd;
    devs_.push_back({fd, DevPad, true, false, false, board::kInputPad, ""});
    fds_.push_back(fd);
    pad_sync();
}

int Input::pad_rescan(int64_t now)
{
    if (pad_ino_ >= 0) {
        char buf[4096];
        while (::read(pad_ino_, buf, sizeof buf) > 0) {
        }
    }
    if (pad_fd_ >= 0 || !*board::kInputPad)
        return -1;
    DIR* dir = opendir(input_dir_.c_str());
    if (!dir)
        return -1;
    int got = -1;
    while (dirent* e = readdir(dir)) {
        if (strncmp(e->d_name, "event", 5))
            continue;
        std::string p = input_dir_ + "/" + e->d_name;
        int fd = ::open(p.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        char name[128] = "";
        (pad_io_ ? pad_io_ : sys_ioctl)(fd, EVIOCGNAME(sizeof name - 1), name);
        if (!pad_match(fd, p, name)) {
            ::close(fd);
            continue;
        }
        int clk = CLOCK_MONOTONIC;
        bool mono = ioctl(fd, EVIOCSCLOCKID, &clk) == 0;
        log_event("funeos: pad %s '%s' back\n", p.c_str(), name);
        pad_fd_ = fd;
        devs_.push_back({fd, DevPad, mono, false, false, name, p});
        fds_.push_back(fd);
        got = fd;
        break;
    }
    closedir(dir);
    if (got >= 0) {
        gate_ = PadGate::Closed;
        pad_regate(now);
        pad_sync();
    }
    return got;
}

void Input::pad_sync()
{
    uint8_t bits[KEY_MAX / 8 + 1] = {};
    if (pad_ioctl(EVIOCGKEY(sizeof bits), bits) >= 0) {
        pad_held_ = 0;
        for (int i = 0; i < (int)(sizeof kPadButtons / sizeof kPadButtons[0]); i++)
            if (bits[kPadButtons[i] / 8] & (1 << (kPadButtons[i] % 8)))
                pad_held_ |= 1u << i;
    }
    input_absinfo a{};
    if (pad_ioctl(EVIOCGABS(ABS_HAT0X), &a) >= 0)
        hat_x_ = (a.value > 0) - (a.value < 0);
    a = {};
    if (pad_ioctl(EVIOCGABS(ABS_HAT0Y), &a) >= 0)
        hat_y_ = (a.value > 0) - (a.value < 0);
    a = {};
    if (pad_ioctl(EVIOCGABS(ABS_GAS), &a) >= 0) {
        gas_flat_ = a.flat;
        gas_ = a.value > a.flat;
    }
    a = {};
    if (pad_ioctl(EVIOCGABS(ABS_BRAKE), &a) >= 0) {
        brake_flat_ = a.flat;
        brake_ = a.value > a.flat;
    }
}

bool Input::pad_idle() const { return !pad_held_ && !hat_x_ && !hat_y_ && !gas_ && !brake_; }

void Input::set_gate(bool full, bool overlay, int64_t now)
{
    gate_full_ = full;
    gate_overlay_ = overlay;
    pad_regate(now);
}

void Input::set_pad_keys(bool on, int64_t now)
{
    gate_keys_ = on;
    pad_regate(now);
}

void Input::pad_blank(bool on, int64_t now)
{
    blanked_ = on;
    pad_regate(now);
}

void Input::pad_frame_done(int64_t now)
{
    if (!blanked_)
        return;
    blanked_ = false;
    pad_regate(now);
}

void Input::pad_hide()
{
    pad_rep_ = 0;
    pad_rep_key_ = PadKey::None;
    pad_next_ = -1;
    pad_steps_ = 0;
    pad_held_ = 0;
    hat_x_ = hat_y_ = 0;
}

void Input::pad_regate(int64_t now)
{
    PadGate g = blanked_                   ? PadGate::Closed
                : gate_overlay_            ? PadGate::Overlay
                : gate_full_ && gate_keys_ ? PadGate::Keyboard
                : gate_full_               ? PadGate::Full
                                           : PadGate::Closed;
    if (g == gate_)
        return;
    gate_ = g;
    pad_rep_ = 0;
    pad_rep_key_ = PadKey::None;
    pad_next_ = grab_by_ = grab_end_ = -1;
    if (grabbed_)
        pad_ioctl(EVIOCGRAB, nullptr);
    grabbed_ = false;
    pad_sync();
    if (g == PadGate::Overlay) {
        grab_by_ = now + kPadGrabMs;
        pad_try_grab(now);
    }
}

void Input::pad_try_grab(int64_t now)
{
    if (gate_ != PadGate::Overlay || grabbed_ || grab_by_ < 0 || pad_fd_ < 0)
        return;
    pad_sync();
    if (!pad_idle() && now < grab_by_)
        return;
    grab_by_ = -1;
    if (grab_end_ < 0)
        grab_end_ = now + kPadGrabMs;
    if (pad_ioctl(EVIOCGRAB, reinterpret_cast<void*>(1)) == 0) {
        grabbed_ = true;
        pad_sync();
        return;
    }
    int e = errno;
    if (e == EBUSY && now + kPadGrabRetryMs <= grab_end_)
        grab_by_ = now + kPadGrabRetryMs;
    else if (e == EBUSY)
        fprintf(stderr, "funeos: pad grab: busy, gave up\n");
    else
        fprintf(stderr, "funeos: pad grab: %s\n", strerror(e));
}

void Input::pad_input(int type, int code, int value, int64_t ms, std::vector<Event>& out)
{
    if (type == EV_SYN && code == SYN_DROPPED) {
        pad_sync();
        pad_rep_ = 0;
        pad_rep_key_ = PadKey::None;
        pad_next_ = -1;
    } else if (type == EV_KEY) {
        int i = pad_bit(code);
        if (i < 0 || value == 2)
            return;
        bool was = pad_held_ & (1u << i);
        if (value)
            pad_held_ |= 1u << i;
        else
            pad_held_ &= ~(1u << i);
        if (!value && pad_rep_key_ != PadKey::None && pad_code(pad_rep_key_) == code) {
            if (pad_rep_key_ != PadKey::Context) {
                Event u = pad_event(pad_rep_key_, pad_steps_ > 0, ms);
                u.kind = Ev::PadUp;
                out.push_back(u);
            }
            pad_rep_key_ = PadKey::None;
            pad_next_ = -1;
        }
        if (value && !was)
            pad_button(code, ms, out);
    } else if (type == EV_ABS && (code == ABS_HAT0X || code == ABS_HAT0Y)) {
        int v = (value > 0) - (value < 0);
        int& h = code == ABS_HAT0Y ? hat_y_ : hat_x_;
        if (v == h)
            return;
        h = v;
        if ((code == ABS_HAT0Y && pad_rep_ && v != pad_rep_) || pad_axis(pad_rep_key_) == code) {
            pad_rep_ = 0;
            pad_rep_key_ = PadKey::None;
            pad_next_ = -1;
        }
        if (v)
            pad_dir(code == ABS_HAT0Y, v, ms, out);
    } else if (type == EV_ABS && code == ABS_GAS) {
        gas_ = value > gas_flat_;
    } else if (type == EV_ABS && code == ABS_BRAKE) {
        brake_ = value > brake_flat_;
    }
    if (gate_ == PadGate::Overlay && !grabbed_ && grab_by_ >= 0 && pad_idle())
        pad_try_grab(ms);
}

void Input::pad_button(int code, int64_t ms, std::vector<Event>& out)
{
    bool over = gate_ == PadGate::Overlay && grabbed_;
    if (gate_ != PadGate::Full && gate_ != PadGate::Keyboard && !over)
        return;
    if (gate_ == PadGate::Keyboard) {
        if (code != BTN_EAST && code != BTN_SOUTH && code != BTN_WEST && code != BTN_START)
            return;
        PadKey k = full_key(code);
        Event e = pad_event(k, false, ms);
        e.pad_kb = true;
        out.push_back(e);
        if (k == PadKey::Context) {
            pad_rep_key_ = k;
            pad_next_ = ms + kVolumeHoldMs;
            pad_steps_ = 0;
        } else if (pad_rep_key_ == PadKey::Context) {
            pad_rep_key_ = PadKey::None;
            pad_next_ = -1;
        }
        return;
    }
    if (over) {
        if (code == BTN_EAST || code == BTN_NORTH)
            out.push_back({Ev::Play, ms, 0, 0, Src::Remote});
        else if (code == BTN_SOUTH)
            out.push_back({Ev::KnobDouble, ms});
        else if (code == BTN_TL || code == BTN_TR)
            out.push_back({code == BTN_TL ? Ev::Prev : Ev::Next, ms, 0, 0, Src::Remote});
        return;
    }
    PadKey k = full_key(code);
    if (k == PadKey::None)
        return;
    out.push_back(pad_event(k, false, ms));
    if (k == PadKey::L2 || k == PadKey::R2) {
        pad_rep_key_ = k;
        pad_next_ = ms + kKeyHoldMs;
        pad_steps_ = 0;
    }
}

void Input::pad_dir(bool y, int v, int64_t ms, std::vector<Event>& out)
{
    if (gate_ == PadGate::Keyboard || gate_ == PadGate::Full) {
        PadKey k = y ? (v < 0 ? PadKey::Up : PadKey::Down) : (v < 0 ? PadKey::Left : PadKey::Right);
        Event e = pad_event(k, false, ms);
        e.pad_kb = gate_ == PadGate::Keyboard;
        out.push_back(e);
        pad_rep_key_ = k;
        pad_next_ = ms + kPadHoldMs;
        pad_steps_ = 0;
        return;
    }
    if (!(gate_ == PadGate::Overlay && grabbed_))
        return;
    if (!y) {
        out.push_back({v < 0 ? Ev::Prev : Ev::Next, ms, 0, 0, Src::Remote});
        return;
    }
    out.push_back({v < 0 ? Ev::VolUp : Ev::VolDown, ms});
    pad_rep_ = v;
    pad_next_ = ms + kVolumeHoldMs;
    pad_steps_ = 0;
}

void Input::pad_tick(int64_t now, std::vector<Event>& out)
{
    if (grab_by_ >= 0 && now >= grab_by_)
        pad_try_grab(now);
    if (pad_rep_key_ != PadKey::None) {
        pad_keys_tick(now, out);
        return;
    }
    if (!pad_rep_ || pad_next_ < 0 || now < pad_next_)
        return;
    int hy = hat_y_;
    input_absinfo a{};
    if (pad_ioctl(EVIOCGABS(ABS_HAT0Y), &a) >= 0)
        hy = (a.value > 0) - (a.value < 0);
    if (gate_ != PadGate::Overlay || !grabbed_ || hy != pad_rep_) {
        pad_rep_ = 0;
        pad_next_ = -1;
        return;
    }
    Ev k = pad_rep_ < 0 ? Ev::VolUp : Ev::VolDown;
    for (; pad_next_ <= now && pad_steps_ < kVolumeRepeatMax; pad_next_ += kVolumeRepeatMs, pad_steps_++)
        out.push_back({k, pad_next_});
    if (pad_steps_ >= kVolumeRepeatMax) {
        pad_rep_ = 0;
        pad_next_ = -1;
    }
}

void Input::pad_keys_tick(int64_t now, std::vector<Event>& out)
{
    if (pad_next_ < 0 || now < pad_next_)
        return;
    bool held = false;
    int axis = pad_axis(pad_rep_key_), code = pad_code(pad_rep_key_);
    if (axis < 0) {
        uint8_t bits[KEY_MAX / 8 + 1] = {};
        if (pad_ioctl(EVIOCGKEY(sizeof bits), bits) >= 0)
            held = bits[code / 8] & (1 << (code % 8));
        else
            held = pad_held_ & (1u << pad_bit(code));
    } else {
        int h = axis == ABS_HAT0Y ? hat_y_ : hat_x_;
        input_absinfo a{};
        if (pad_ioctl(EVIOCGABS(axis), &a) >= 0)
            h = (a.value > 0) - (a.value < 0);
        held = h == (pad_rep_key_ == PadKey::Up || pad_rep_key_ == PadKey::Left ? -1 : 1);
    }
    bool full = gate_ == PadGate::Full;
    if ((gate_ != PadGate::Keyboard && !full) || !held) {
        pad_rep_key_ = PadKey::None;
        pad_next_ = -1;
        return;
    }
    bool burst = full && axis >= 0;
    int every = axis >= 0 ? kPadRepeatMs : pad_rep_key_ == PadKey::Context ? kVolumeRepeatMs : kSeekTickMs;
    do {
        int64_t at = burst ? pad_next_ : now;
        bool trig = pad_rep_key_ == PadKey::L2 || pad_rep_key_ == PadKey::R2;
        Event e = pad_event(pad_rep_key_, !trig || pad_steps_ > 0, at);
        if (trig)
            e.kind = Ev::PadHold;
        e.pad_kb = !full;
        out.push_back(e);
        pad_next_ = at + every;
        if (++pad_steps_ >= kVolumeRepeatMax && axis >= 0) {
            pad_rep_key_ = PadKey::None;
            pad_next_ = -1;
            return;
        }
    } while (burst && pad_next_ <= now);
}

bool Input::keyed()
{
    bool any = false;
    for (int fd : fds_) {
        input_event ev[32];
        ssize_t n;
        while ((n = ::read(fd, ev, sizeof ev)) > 0)
            for (int i = 0; i < (int)(n / (ssize_t)sizeof *ev); i++) {
                ahead_.push_back({fd, ev[i]});
                any = any || ev[i].type != EV_SYN || ev[i].code == SYN_DROPPED;
            }
    }
    if (!any)
        ahead_.clear();
    return any;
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
    size_t at = out.size();
    int64_t at_ns = -1;
    auto stamp = [&] {
        for (; at < out.size(); at++)
            if (out[at].ms == at_ns / 1000000)
                out[at].ns = at_ns;
    };
    auto next = [&]() -> ssize_t {
        size_t k = 0;
        for (auto it = ahead_.begin(); it != ahead_.end() && k < 32;) {
            if (it->first != fd) {
                ++it;
                continue;
            }
            ev[k++] = it->second;
            it = ahead_.erase(it);
        }
        return k ? (ssize_t)(k * sizeof *ev) : ::read(fd, ev, sizeof ev);
    };
    while ((n = next()) > 0) {
        timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t read_ns = (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
        for (int i = 0; i < (int)(n / (ssize_t)sizeof *ev); i++) {
            const input_event& e = ev[i];
            stamp();
            at_ns = dev->mono ? (int64_t)e.input_event_sec * 1000000000 + (int64_t)e.input_event_usec * 1000 : read_ns;
            at_ns = std::min(at_ns, read_ns);
            int64_t ms = at_ns / 1000000;
            if (dev->kind == DevRemote) {
                if (e.type == EV_KEY) {
                    read_fd_ = fd;
                    remote_key(e.code, e.value, ms, out);
                    read_fd_ = -1;
                }
                continue;
            }
            if (dev->kind == DevPad) {
                pad_input(e.type, e.code, e.value, ms, out);
                continue;
            }
            if (dev->kind != DevTouch) {
                if (e.type == EV_KEY)
                    key_wait_ = resume_code_ = -1;
                if (dev->dropping) {
                    dev->dropping = !(e.type == EV_SYN && e.code == SYN_REPORT);
                    if (!dev->dropping && dev->hold) {
                        if (int h = hold_bit(fd, true); h >= 0)
                            dev->held = h;
                        hold_cut_ = lock_hold(ms, out) || hold_cut_;
                    }
                } else if (dev->hold && ((e.type == EV_KEY && e.code == board::kHoldKey) ||
                                         (e.type == EV_SW && e.code == board::kHoldSwCode))) {
                    dev->held = e.type == EV_SW ? e.value == board::kHoldSwOn : e.value != 0;
                    hold_cut_ = lock_hold(ms, out) || hold_cut_;
                } else if (e.type == EV_KEY && !(!dev->avrcp && key_locked(e.code))) {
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
            if (log_touch_ && !touch_quiet_ && e.type != EV_SYN)
                log_info("funeos: touch ev type %d code %d value %d\n", e.type, e.code, e.value);
            if (dev->dropping) {
                if (e.type == EV_SYN && e.code == SYN_REPORT) {
                    dev->dropping = false;
                    const char* what;
                    if (const char* why = touch_resync(fd, what)) {
                        fprintf(stderr, "funeos: input %s: %s, %s, dropped\n", dev->name.c_str(), what, why);
                        return false;
                    }
                    touch_frame(ms, out);
                }
                continue;
            }
            if (e.type == EV_ABS) {
                bool cached = slot_ >= 0 && slot_ < slots_;
                if (e.code == ABS_MT_TRACKING_ID && e.value >= 0 && track_ == -1) {
                    track_ = slot_;
                    if (cached) {
                        raw_x_ = slot_x_[slot_];
                        raw_y_ = slot_y_[slot_];
                    }
                } else if (e.code == ABS_MT_POSITION_X && cached) {
                    slot_x_[slot_] = e.value;
                } else if (e.code == ABS_MT_POSITION_Y && cached) {
                    slot_y_[slot_] = e.value;
                }
                if (e.code == ABS_MT_SLOT)
                    slot_ = e.value;
                else if (slot_ != (track_ >= 0 ? track_ : track_ == -2 ? lift_ : 0))
                    continue;
                else if (e.code == ABS_MT_POSITION_X) {
                    raw_x_ = e.value;
                    moved_ = true;
                } else if (e.code == ABS_MT_POSITION_Y) {
                    raw_y_ = e.value;
                    moved_ = true;
                } else if (e.code == ABS_MT_TRACKING_ID) {
                    touching_ = e.value >= 0;
                    if (touching_) {
                        track_id_ = e.value;
                        if (track_ == -2)
                            track_ = lift_;
                    } else {
                        track_ = -2;
                        lift_ = slot_;
                    }
                }
            } else if (e.type == EV_KEY && e.code == BTN_TOUCH) {
                touching_ = e.value != 0;
                if (!touching_ && track_ >= 0)
                    track_ = -1;
            } else if (e.type == EV_SYN && e.code == SYN_DROPPED) {
                dev->dropping = true;
            } else if (e.type == EV_SYN && e.code == SYN_REPORT) {
                touch_frame(ms, out);
            }
        }
    }
    stamp();
    if (n < 0 && errno != EAGAIN && errno != EINTR) {
        fprintf(stderr, "funeos: input %s: %s, dropped\n", dev->name.c_str(), strerror(errno));
        return false;
    }
    return true;
}

#if FD_DEVCTL
void touch_from_px(const TouchCal& c, fx x, fx y, int& rx, int& ry)
{
    int64_t wx = (int64_t)(board::kOutputW - 1) * kOne, wy = (int64_t)(board::kOutputH - 1) * kOne;
    int64_t sx = c.rx1 == c.rx0 ? 1 : c.rx1 - c.rx0, sy = c.ry1 == c.ry0 ? 1 : c.ry1 - c.ry0;
    int a = c.rx0 + (int)(((int64_t)x * sx + (sx < 0 ? -wx : wx) / 2) / wx);
    int b = c.ry0 + (int)(((int64_t)y * sy + (sy < 0 ? -wy : wy) / 2) / wy);
    a = std::clamp(a, std::min(c.rx0, c.rx1), std::max(c.rx0, c.rx1));
    b = std::clamp(b, std::min(c.ry0, c.ry1), std::max(c.ry0, c.ry1));
    rx = c.swap ? b : a;
    ry = c.swap ? a : b;
}

int Input::touch_node(const std::string*& path) const
{
    for (const Dev& d : devs_)
        if (d.kind == DevTouch && !d.path.empty()) {
            path = &d.path;
            return d.fd;
        }
    path = nullptr;
    return -1;
}

int Input::key_node(int code, const std::string*& path) const
{
    const Dev* d = key_dev(code);
    path = d ? &d->path : nullptr;
    return d ? d->fd : -1;
}

Ev Input::tap_of(int code) const
{
    if (code == board::kKeyRingCw || code == board::kKeyRingCcw) {
        bool cw = code == board::kKeyRingCw;
        if (board::kHasNav)
            return cw ? Ev::KnobCw : Ev::KnobCcw;
        return cw == board::kCwLouder ? Ev::VolUp : Ev::VolDown;
    }
    if (code == board::kKeyPower)
        return Ev::PowerTap;
    if (code == board::kKeyVolUp)
        return Ev::VolUp;
    if (code == board::kKeyVolDown)
        return Ev::VolDown;
    if (code == board::kHoldKey)
        return Ev::HoldLocked;
    int k = code == board::kKeyPrev ? 0 : code == board::kKeyPlay ? (fourth_prev_ ? 0 : 1) : 2;
    if (k != 1 && (swap_ || pos_swap_))
        k = 2 - k;
    static const Ev tap[3] = {Ev::Prev, Ev::Play, Ev::Next};
    return tap[k];
}

void Input::lease_keys(int fd, int code, int64_t since, bool& down, bool& pending) const
{
    down = power_down_ >= 0 && power_fd_ == fd && code == board::kKeyPower;
    for (int s = 0; s < 3; s++)
        down = down || (key_down_[s] >= 0 && key_fd_[s] == fd && key_code_[s] == code);
    for (int v : {0, 1})
        down = down || (vol_next_[v] >= 0 && vol_fd_[v] == fd && code == (v ? board::kKeyVolDown : board::kKeyVolUp));
    for (const Dev& d : devs_)
        down = down || (d.fd == fd && d.hold && d.held && code == board::kHoldKey);
    down = down || wake_held(fd, code) ||
           std::find(open_down_.begin(), open_down_.end(), std::make_pair(fd, code)) != open_down_.end();
    pending = (play_pending_[0] >= 0 && key_fd_[1] == fd && key_code_[1] == code && play_press_[0] >= since) ||
              (power_pending_ >= 0 && power_fd_ == fd && code == board::kKeyPower && power_press_ >= since);
}

void Input::lease_cut(int fd, int64_t ms, std::vector<Event>* out)
{
    forget(fd, ms, out);
    if (key_fd_[1] == fd)
        play_pending_[0] = play_first_[0] = -1;
    if (power_fd_ == fd)
        power_pending_ = -1;
    for (const Dev& d : devs_)
        if (d.fd == fd && d.kind == DevTouch) {
            touching_ = was_touching_ = false;
            track_ = -1;
        }
}

void Input::timing_ms(int& hold, int& hold_long, int& dbl, int& key_hold, int& vol_hold, int& vol_repeat)
{
    hold = kHoldMs;
    hold_long = kHoldLongMs;
    dbl = kDoubleMs;
    key_hold = kKeyHoldMs;
    vol_hold = kVolumeHoldMs;
    vol_repeat = kVolumeRepeatMs;
}
#endif

}
