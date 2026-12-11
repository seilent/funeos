#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <sys/types.h>
#include <vector>

#include "../core/input.h"
#include "../core/prof.h"
#include "../gfx/font.h"
#include "../gfx/present.h"
#include "engine.h"
#include "exec.h"
#include "files.h"
#include "hub.h"
#include "run.h"
#include "scan.h"
#include "state.h"

namespace fd::rec {

constexpr int64_t kBeatMs = 2000, kInputWaitMs = 10000, kShownMs = 2000, kLightMs = 200, kPollMs = 20;
constexpr int64_t kCountsFirstMs = 10000, kCountsMs = 300000, kStateMs = 30000;
constexpr size_t kLineMax = 64, kLinesMax = 64;

class Flow {
public:
    Flow(Fonts& fonts, Presenter& p, const Env& env, const Probe& probe, Runner& runner,
         std::function<int64_t()> now);
    ~Flow();
    Flow(const Flow&) = delete;
    Flow& operator=(const Flow&) = delete;
    void start();
    int no_presenter(const std::string& why);
    void begin();
    int step(int wait_ms);
    int next_wait(int64_t now);
    void signal(int sig);
    void set_signal_fd(int fd) { sfd_ = fd; }

    const std::string& state() const { return state_; }
    const std::string& line() const { return line_; }
    bool gate() const { return gate_; }
    bool shown() const { return shown_; }
    bool writing() const { return writing_; }
    bool misc_stuck() const { return misc_stuck_; }
    bool held() const { return held_; }
    bool progress() const { return progress_; }
    bool dark() const { return off_; }
    uint64_t beats() const { return beat_.count(); }
    const Rows& rows() const { return rows_; }
    const View& view() const { return view_; }
    const EngineState& engine() const { return es_; }
    HubPage& page() { return page_; }
    Scanner& scanner() { return scan_; }

private:
    int timeout(int64_t now) const;
    int tick(int64_t now);
    int finish(int64_t now);
    void quit(int code);
    void beat(int64_t now);
    void present(int64_t now);
    void light(int64_t now);
    void open_gate(int64_t now);
    void events(const std::vector<Event>& evs, int64_t now);
    void home(int64_t pressed, int64_t now);
    void act(int item, int64_t now);
    void pick(Row r, int64_t now);
    void leave(Row r, int64_t now);
    void leave_writes(int64_t now);
    void mount_pick(const std::string& node, const std::string& word, int64_t now);
    void held_picks(int64_t now);
    void valid_input(int64_t now);
    void fifo_open();
    void fifo_read();
    void fifo_pump(int64_t now);
    void fifo_line(const std::string& l, int64_t now);
    void read_misc(int64_t now);
    void misc_poll(int64_t now);
    void show();
    void counts(int64_t now);
    void ended(const Ended& e, int64_t now);
    void row_ended(const Ended& e, int64_t now);
    void state_ended(const Ended& e, int64_t now);
    void tool_ended(const Ended& e, int64_t now);
    void fail_row(Row r, const std::string& rc, const std::string& why, int64_t now, const char* sub = nullptr);
    void fail_engine(const std::string& row, const std::string& why, int64_t now, const char* sub = nullptr);
    void rebuild(const Row* want = nullptr);
    bool stuck() const;
    void set_state(const std::string& s);
    void confirm_state();
    void shut_excl();
    void lock_test(int64_t now);
    void read_es(int64_t now);
    bool es_fresh(const EngineState& e) const;
    void attach(int64_t now);
    void freed(int64_t now);
    void engine_end(EngineState e, std::string row, bool own, int rc, int64_t now);
    bool shown_before(const EngineState& e) const;
    void show_end_at_start(int64_t now);
    void show_progress(int64_t now);
    void to_hub(const std::string& row);
    void engine_pick(const std::string& row, std::vector<std::string> argv, int64_t now);
    void engine_try(int64_t now);
    void engine_reap(int64_t now);
    void usb_start(const char* mode, int64_t now);
    void usb_tick(int64_t now);
    bool usb_out() const { return usb_at_ >= 0 || more_at_ >= 0; }
    void want_state() { rs_want_ = true; }
    bool state_free() const;
    void state_tick(int64_t now);
    void uevents();
    void inotify_read(int64_t now);
    void screen_tick(int64_t now);
    void wake(int64_t now);
    void motion_tick(int64_t now);
    std::string tool(const char* name) const { return bin_ + "/" + name; }
    std::vector<std::string> engine_env() const;

    Presenter& p_;
    Env env_;
    Probe probe_;
    Runner& runner_;
    std::function<int64_t()> now_;
    Run run_;
    HubPage page_;
    Input in_;
    Scanner scan_;
    Beat beat_;
    Light light_;
    MiscRead misc_;
    View view_;
    Rows rows_;
    std::string state_, line_, fifo_buf_, bin_, lock_path_, cut_;
    std::deque<std::string> fifo_q_;
    size_t fifo_held_ = 0;
    int sfd_ = -1, fifo_ = -1, excl_ = -1, exit_ = -1, ino_ = -1, uev_ = -1;
    int64_t t0_ = 0, next_beat_ = 0, next_scan_ = 0, first_ms_ = -1, light_at_ = -1, misc_at_ = -1, quiet_ = -1;
    int64_t next_counts_ = 0;
    bool shown_ = false, light_done_ = false, light_ok_ = false, gate_ = false, table_done_ = false;
    bool misc_done_ = false, misc_stuck_ = false, rebuild_wanted_ = false;
    bool input_seen_ = false, writing_ = false, confirm_ = false, fifo_long_ = false, presented_ = false;
    bool sticky_ = false, touch_down_ = false, on_page_ = false;
    fx down_x_ = 0, down_y_ = 0;

    int64_t own_cs_ = -1, fork_cs_ = -1, attached_ = -1, lock_until_ = -1, progress_at_ = -1;
    bool held_ = false, own_mark_ = false, progress_ = false, started_ = false, own_ = false, eng_reaped_ = false;
    bool pending_ = false, pick_held_ = false, mark_tried_ = false;
    int lock_fd_ = -1, eng_rc_ = 0;
    pid_t eng_pid_ = -1;
    std::string eng_row_;
    std::vector<std::string> eng_argv_;
    Row held_row_ = Row::PowerOff;
    EngineState es_;

    bool rs_want_ = false;
    int rs_tries_ = 0;
    int64_t rs_at_ = -1;

    pid_t usb_pid_ = -1, usb_more_ = -1;
    std::vector<pid_t> usb_strays_;
    std::string pick_cid_, held_cid_, mount_held_, mount_word_;
    bool row_refused_ = false;
    int64_t usb_at_ = -1, more_at_ = -1;
    ino_t usb_ino_ = 0;
    bool usb_row_ = false, leaving_ = false;
    int leave_usb_ = 0;
    Row leave_row_ = Row::PowerOff;
    std::vector<std::string> own_mounts_;

    int64_t last_input_ = -1;
    bool off_ = false, off_drawn_ = false;
    int lit_ = 0;
    int64_t frame_due_ = -1, drawn_at_ = -1;

    std::string mot_;
    int64_t mot_at_ = -1, mot_worst_ = 0, mot_flip_ = 0;
    int mot_frames_ = 0, mot_late_ = 0;
    uint32_t mot_pans_ = 0;

    void prof_line();
    prof::Acc prof_{};
    int64_t prof_work_ = 0, prof_worst_ = 0;
    int prof_frames_ = 0;
    uint64_t prof_scopes_ = 0, prof_cpus_ = 0;
};

}
