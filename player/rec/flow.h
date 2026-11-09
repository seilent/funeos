#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "../core/input.h"
#include "../gfx/font.h"
#include "../gfx/present.h"
#include "../ui/recoverypage.h"
#include "exec.h"
#include "files.h"
#include "run.h"
#include "scan.h"
#include "state.h"

namespace fd::rec {

constexpr int64_t kBeatMs = 2000, kInputWaitMs = 10000, kShownMs = 2000, kLightMs = 200, kPollMs = 20;
constexpr int64_t kCountsFirstMs = 10000, kCountsMs = 300000;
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
    void signal(int sig);
    void set_signal_fd(int fd) { sfd_ = fd; }

    const std::string& state() const { return state_; }
    const std::string& line() const { return line_; }
    bool gate() const { return gate_; }
    bool shown() const { return shown_; }
    bool writing() const { return writing_; }
    bool misc_stuck() const { return misc_stuck_; }
    uint64_t beats() const { return beat_.count(); }
    const Rows& rows() const { return rows_; }
    RecoveryPage& page() { return page_; }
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
    void act(RecoveryPage::Act a, int64_t now);
    void pick(Row r, int64_t now);
    void valid_input();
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
    void fail_row(Row r, const std::string& rc, const std::string& why, int64_t now);
    void rebuild();
    bool stuck() const;
    void set_state(const std::string& s);
    void confirm_state();
    void shut_excl();

    Presenter& p_;
    Env env_;
    Probe probe_;
    Runner& runner_;
    std::function<int64_t()> now_;
    Run run_;
    RecoveryPage page_;
    Input in_;
    Scanner scan_;
    Beat beat_;
    Light light_;
    MiscRead misc_;
    View view_;
    Rows rows_;
    std::string state_, line_, fifo_buf_;
    std::deque<std::string> fifo_q_;
    size_t fifo_held_ = 0;
    int sfd_ = -1, fifo_ = -1, excl_ = -1, exit_ = -1;
    int64_t t0_ = 0, next_beat_ = 0, next_scan_ = 0, first_ms_ = -1, light_at_ = -1, misc_at_ = -1, quiet_ = -1;
    int64_t next_counts_ = 0;
    bool shown_ = false, light_done_ = false, light_ok_ = false, gate_ = false, table_done_ = false;
    bool misc_done_ = false, misc_stuck_ = false, rebuild_wanted_ = false;
    bool input_seen_ = false, writing_ = false, confirm_ = false, fifo_long_ = false, presented_ = false;
    bool want_focus_ = false, touch_down_ = false;
    Row focus_row_ = Row::PowerOff;
    fx down_x_ = 0, down_y_ = 0;
};

}
