#pragma once
#include <cstdint>
#include <linux/input.h>
#include <string>
#include <utility>
#include <vector>

#include "../board/board.h"
#include "event.h"
#include "fx.h"

namespace fd {

constexpr uint8_t kLockTouch = 1, kLockVolume = 2, kLockSkip = 4, kLockPower = 8, kLockOther = 16, kLockPlay = 32;
constexpr uint8_t kLockKeys = kLockVolume | kLockSkip | kLockPower | kLockOther | kLockPlay;
constexpr uint8_t kLockAll = kLockTouch | kLockKeys;

struct WlTouch;

enum class PadGate : uint8_t { Closed, Full, Overlay, Keyboard };

using PadIoctl = int (*)(int fd, unsigned long req, void* arg);

constexpr int64_t kPadGrabMs = 2000;
constexpr int64_t kPadGrabRetryMs = 250;
enum class KeyUse : uint8_t { Track, Menu };

constexpr int64_t kWakeDropMs = 500;
constexpr int kTouchSlots = 16;

struct TouchCal {
    int rx0 = 0, rx1 = board::kTouchRawW - 1, ry0 = 0, ry1 = board::kTouchRawH - 1;
    bool swap = false;
};

class Input {
public:
    explicit Input(KeyUse use = KeyUse::Track) : use_(use), pos_swap_(use == KeyUse::Menu && board::kNextKeyAbove) {}
    ~Input();
    void open_all(bool log_touch);
    void adc_check() const;
    int open_avrcp();
    bool drop(int fd);
    const std::vector<int>& fds() const { return fds_; }
    bool read(int fd, std::vector<Event>& out);
    bool keyed();
    void tick(int64_t now, std::vector<Event>& out);
    int64_t deadline() const;
    void key(int code, int value, int64_t ms, std::vector<Event>& out, bool adc = false, bool avrcp = false);
    void add_keys(int fd, const std::string& name);
    void add_touch(int fd, const TouchCal& cal, int rx = 0, int ry = 0, int slot = 0, int slots = kTouchSlots);
    bool set_hold(bool on, uint8_t held_lock, uint8_t free_lock, int64_t ms, std::vector<Event>& out);
    void remote_key(int code, int value, int64_t ms, std::vector<Event>& out);
    void set_remote(bool on) { remote_on_ = on; }
    void want_key_down(bool on) { want_down_ = on; }
    void set_swap(bool on) { swap_ = on && use_ == KeyUse::Track && board::kSwapKeys; }
    void set_fourth(bool prev) { fourth_prev_ = prev && use_ == KeyUse::Track && board::kFourthKey; }
    void set_power_immediate(bool on) { power_immediate_ = on; }
    void set_power_short(bool on) { power_short_on_ = on; }
    void set_power_wake(bool on) { power_wake_ = on; }
    void set_touch_quiet(bool on) { touch_quiet_ = on; }
    void after_wake(int64_t now, bool open = false);
    void wait_key(int64_t until) { key_wait_ = until; }
    void resume_key(int code, int64_t at);
    bool all_up() const;
    uint32_t key_edges() const { return key_edges_; }
    int own_down() const;
#if FD_DEVCTL
    bool release_all(int64_t ms, std::vector<Event>& out);
    const TouchCal& touch_cal_now() const { return cal_; }
    bool touch_mt_b() const { return slots_ > 1; }
    int touch_slots() const { return slots_; }
    int touch_node(const std::string*& path) const;
    int key_node(int code, const std::string*& path) const;
    Ev tap_of(int code) const;
    void lease_keys(int fd, int code, int64_t since, bool& down, bool& pending) const;
    void lease_cut(int fd, int64_t ms, std::vector<Event>* out);
    static void timing_ms(int& hold, int& hold_long, int& dbl, int& key_hold, int& vol_hold, int& vol_repeat);
#endif
    bool hold_pos() const { return hold_key(); }
    bool waking() const { return waking_; }
    bool power_key_down() const { return power_down_ >= 0; }
    int64_t power_key_since() const { return power_down_; }
    bool power_lost() const { return power_lost_; }
    void set_host_touch(bool on) { host_touch_on_ = on; }
    bool host_touch(const WlTouch& t, std::vector<Event>& out);
    void set_input_dir(const std::string& dir, const std::string& pad_link);
    void set_pad_ioctl(PadIoctl f) { pad_io_ = f; }
    void set_touch_ioctl(PadIoctl f) { touch_io_ = f; }
    void add_pad(int fd);
    int pad_fd() const { return pad_fd_; }
    int pad_watch() const { return pad_ino_; }
    int pad_rescan(int64_t now);
    void set_gate(bool full, bool overlay, int64_t now);
    void set_pad_keys(bool on, int64_t now);
    void pad_blank(bool on, int64_t now);
    void pad_frame_done(int64_t now);
    void pad_hide();
    PadGate gate() const { return gate_; }
    bool pad_grabbed() const { return grabbed_; }
    bool pad_blanked() const { return blanked_; }

private:
    struct Dev {
        int fd;
        int kind;
        bool mono, adc, avrcp;
        std::string name, path;
        bool dropping = false;
        bool hold = false, held = false;
    };
    void touch_open(int slot, int slots);
    int touch_state(int fd, int* ids);
    const char* touch_resync(int fd, const char*& what);
    void touch_frame(int64_t ms, std::vector<Event>& out);
    void touch_sync(int64_t ms, std::vector<Event>& out);
    bool pad_match(int fd, const std::string& path, const char* name);
    int pad_open(const std::string& path, int fd, const char* name);
    void pad_input(int type, int code, int value, int64_t ms, std::vector<Event>& out);
    void pad_button(int code, int64_t ms, std::vector<Event>& out);
    void pad_dir(bool y, int v, int64_t ms, std::vector<Event>& out);
    void pad_tick(int64_t now, std::vector<Event>& out);
    void pad_keys_tick(int64_t now, std::vector<Event>& out);
    void pad_sync();
    void pad_regate(int64_t now);
    void pad_try_grab(int64_t now);
    bool pad_idle() const;
    int pad_ioctl(unsigned long req, void* arg);
    void play_hold(int p, int64_t down, int64_t at, std::vector<Event>& out);
    void flush_play(int64_t ms, std::vector<Event>& out);
    void power_key(int value, int64_t ms, std::vector<Event>& out);
    void forget(int fd, int64_t ms, std::vector<Event>* out, uint8_t classes = kLockKeys);
    bool wake_done(int64_t ms);
    bool any_down() const;
    bool hold_key() const;
    bool lock_hold(int64_t ms, std::vector<Event>& out);
    bool wake_held(int fd, int code) const;
    void wake_track(int fd, int code, int value);
    bool open_drop(int fd, int code, int value);
    const Dev* key_dev(int code) const;

    std::vector<Dev> devs_;
    std::vector<int> fds_;
    std::vector<std::pair<int, input_event>> ahead_;
    TouchCal cal_;
    bool log_touch_ = false, touch_quiet_ = false;
    int raw_x_ = 0, raw_y_ = 0, slot_ = 0, track_ = -1, track_id_ = -1, lift_ = 0;
    int slots_ = 1, slot_x_[kTouchSlots] = {}, slot_y_[kTouchSlots] = {};
    bool touching_ = false, was_touching_ = false, moved_ = false, held_touch_ = false, touch_wake_ = false;
    int64_t key_down_[6] = {-1, -1, -1, -1, -1, -1};
    int key_fd_[6] = {-1, -1, -1, -1, -1, -1};
    int key_code_[6] = {};
    int read_fd_ = -1;
    KeyUse use_;
    bool swap_ = false;
    const bool pos_swap_;
    bool fourth_prev_ = false;
    bool want_down_ = false;
    bool key_held_[6] = {};
    int key_hold_ms_[6] = {};
    int64_t vol_next_[2] = {-1, -1};
    int vol_fd_[2] = {-1, -1}, vol_steps_[2] = {};
    int64_t vol_hold_at_[2] = {-1, -1}, vol_down_[2] = {-1, -1};
    bool vol_held_[2] = {};
    int64_t power_down_ = -1;
    int power_fd_ = -1;
    bool power_held_ = false, power_second_ = false, power_lost_ = false;
    bool power_short_on_ = false, power_tier_ = false, power_short_ = false;
    int64_t power_pending_ = -1, power_drop_ = -1, power_press_ = -1;
    int64_t play_pending_[2] = {-1, -1}, play_press_[2] = {-1, -1};
    int64_t play_first_[2] = {-1, -1}, play_first_press_[2] = {-1, -1};
    bool play_long_[2] = {};
    bool power_immediate_ = false, power_wake_ = false;
    bool remote_on_ = true, rew_down_ = false, ff_down_ = false, rew_end_ = false, ff_end_ = false;
    std::vector<Event> lost_;
    int64_t rew_at_ = -1, ff_at_ = -1;
    bool waking_ = false, wake_power_ = false;
    bool lock_touch_ = false, hold_on_ = false, hold_cut_ = false;
    uint8_t lock_keys_ = 0;
    uint8_t hold_lock_ = kLockTouch, free_lock_ = 0;
    bool key_locked(int code) const;
    bool host_touch_on_ = false;
    int host_id_ = -1;
    std::string input_dir_ = "/dev/input", pad_link_ = board::kPadLink;
    PadIoctl pad_io_ = nullptr, touch_io_ = nullptr;
    int pad_fd_ = -1, pad_ino_ = -1;
    PadGate gate_ = PadGate::Closed;
    bool gate_full_ = false, gate_overlay_ = false, gate_keys_ = false, blanked_ = false, grabbed_ = false;
    int64_t grab_by_ = -1, grab_end_ = -1, pad_next_ = -1;
    uint32_t pad_held_ = 0;
    int hat_x_ = 0, hat_y_ = 0, pad_rep_ = 0, pad_steps_ = 0;
    PadKey pad_rep_key_ = PadKey::None;
    bool gas_ = false, brake_ = false;
    int gas_flat_ = 0, brake_flat_ = 0;
    int64_t wake_until_ = -1, key_wait_ = -1, resume_at_ = -1;
    int resume_code_ = -1;
    uint32_t key_edges_ = 0;
    std::vector<std::pair<int, int>> wake_down_, open_down_;
    int ring_code_ = -1;
    int64_t ring_at_ = -1;
    bool ring_open_ = false;
};

Event pad_event(PadKey k, bool rep, int64_t ms);
bool key_device(const char* name);
bool pad_ids(const char* name, unsigned bus, unsigned vendor, unsigned product, const char* phys);
bool touch_name_match(const char* name);
TouchCal touch_cal(int x0, int x1, int y0, int y1);
const char* touch_absinfo(PadIoctl io, int fd, input_absinfo& ax, input_absinfo& ay);
const char* touch_seed(PadIoctl io, int fd, int& x, int& y);
bool key_bits(PadIoctl io, int fd, std::vector<int>& codes);
void touch_to_px(const TouchCal& cal, int rx, int ry, fx& x, fx& y);
void touch_to_u(const TouchCal& cal, int rx, int ry, fx& x, fx& y);
#if FD_DEVCTL
void touch_from_px(const TouchCal& cal, fx x, fx y, int& rx, int& ry);
#endif

}
