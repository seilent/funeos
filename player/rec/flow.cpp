#include "flow.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sched.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../core/gesture.h"
#include "../core/log.h"
#include "../lib/util.h"
#include "../ui/busydots.h"
#include "../ui/tokens.h"

namespace fd::rec {

namespace {

const char* kind_name(BcbKind k)
{
    switch (k) {
    case BcbKind::Zero:
        return "zero";
    case BcbKind::Ours:
        return "ours";
    case BcbKind::Foreign:
        return "foreign";
    case BcbKind::Unread:
        return "unread";
    }
    return "";
}

void drain(int fd)
{
    char b[512];
    while (::read(fd, b, sizeof b) > 0) {
    }
}

std::string summary(const std::vector<std::string>& argv)
{
    std::string s;
    for (const std::string& a : argv)
        s += (s.empty() ? "" : " ") + a;
    return printable(s, 200);
}

bool mounts_disk(const std::string& engine)
{
    std::string b = engine.substr(engine.rfind('/') + 1);
    return b == "rec-install" || b == "rec-backup" || b == "rec-restore" || b == "rec-flash" || b == "rec-update";
}

std::string tool_result(const std::string& out)
{
    std::string last;
    size_t a = 0;
    while (a < out.size()) {
        size_t b = out.find('\n', a);
        std::string l = out.substr(a, b == std::string::npos ? std::string::npos : b - a);
        if (!l.empty())
            last = l;
        if (b == std::string::npos)
            break;
        a = b + 1;
    }
    return printable(last, 96);
}

enum Tag { kSig, kPresent, kInput, kFifo, kChild, kSpy, kMisc, kHome, kNotify, kUevent };

std::string cpu_list(uint64_t m)
{
    std::string l;
    for (int c = 0; c < 64; c++)
        if (m >> c & 1)
            l += (l.empty() ? "" : ",") + std::to_string(c);
    return l.empty() ? "-" : l;
}

std::string sys_word(const std::string& path)
{
    std::string s = slurp(path, 64);
    s = s.substr(0, s.find('\n'));
    return s.empty() ? "-" : printable(s, 32);
}

}

Flow::Flow(Fonts& fonts, Presenter& p, const Env& env, const Probe& probe, Runner& runner,
           std::function<int64_t()> now)
    : p_(p), env_(env), probe_(probe), runner_(runner), now_(std::move(now)), run_(runner, now_), page_(fonts),
      in_(KeyUse::Menu), scan_(in_, probe, !env.pick.empty()), beat_(env.dir), light_(probe.backlight)
{
    bin_ = dir_of(probe_.bb);
    lock_path_ = env_.dir + "/engine.lock";
    run_.set_build([this](Row r) {
        if (r != Row::PowerOff && lock_held(probe_.locks, lock_path_)) {
            printf("pbrec: engine lock taken before the %s writes, refused\n", row_id(r));
            row_refused_ = true;
            return std::vector<Step>{};
        }
        const Table& t = view_.table;
        return row_steps(r, env_.abctl, env_.misc, probe_.bb, env_.userdata, hold_b(t), t.bproof && !t.b.successful);
    });
    run_.set_hold([this](const Job& j) { return j.kind == JobKind::State && (held_ || pending_); });
}

Flow::~Flow()
{
    shut_excl();
    for (int fd : {fifo_, ino_, uev_, lock_fd_})
        if (fd >= 0)
            ::close(fd);
}

void Flow::start()
{
    prof::set_main();
    prof::set(log_info_on());
    t0_ = now_();
    for (const std::string& l : env_.log)
        printf("pbrec: %s\n", l.c_str());
    beat(t0_);
    own_cs_ = uptime_cs(probe_.uptime);
    view_.park = env_.park;
    view_.park_line = env_.line;
    view_.slot = boot_slot(slurp(probe_.bootconfig));
    view_.abctl = env_.abctl_ok;
    view_.misc = env_.misc_ok;
    view_.keys_return = env_.ret == "keys";
    if (!env_.park && env_.userdata_ok && env_.bb_ok) {
        std::string why;
        view_.wipe = wipe_disk_ok(env_.userdata, probe_, why);
        if (!view_.wipe)
            printf("pbrec: no wipe row, %s\n", why.c_str());
    }
    if (!env_.park) {
        bool* flags[] = {&view_.tools.state, &view_.tools.mount, &view_.tools.usb, &view_.tools.install,
                         &view_.tools.mark};
        const char* names[] = {"rec-state", "rec-mount", "blk-usb", "rec-install", "rec-mark"};
        for (int i = 0; i < 5; i++) {
            std::string why;
            *flags[i] = exec_ok(tool(names[i]), probe_.owner, why);
            if (!*flags[i])
                printf("pbrec: %s %s, not used\n", tool(names[i]).c_str(), why.c_str());
        }
    }
    printf("pbrec: slot %s, mode %s\n", view_.slot ? std::string(1, view_.slot).c_str() : "none",
           env_.park ? "park" : "menu");
    set_state(env_.park ? "park" : "menu");
}

int Flow::no_presenter(const std::string& why)
{
    printf("pbrec: no presenter: %s\n", why.c_str());
    return kExitNoPresenter;
}

void Flow::begin()
{
    int64_t now = now_();
    ShowState st = p_.show_state();
    printf("pbrec: drm open connector %u crtc %u\n", st.conn, st.crtc_id);
    rebuild();
    page_.frame(now, p_);
    first_ms_ = now;
    presented_ = true;
    next_counts_ = t0_ + kCountsFirstMs;
    if (!env_.park) {
        if (env_.abctl_ok && env_.misc_ok) {
            read_misc(now);
            show();
        } else {
            table_done_ = misc_done_ = true;
        }
        fifo_open();
        ino_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (ino_ >= 0 && inotify_add_watch(ino_, env_.dir.c_str(), IN_MOVED_TO) < 0) {
            ::close(ino_);
            ino_ = -1;
        }
        uev_ = probe_.uevent_open ? probe_.uevent_open() : uevent_open();
        if (uev_ < 0)
            printf("pbrec: no uevent socket, card changes wait for the 30 s rerun\n");
    }
    scan_.scan();
    next_scan_ = t0_ + 1000;
}

void Flow::read_misc(int64_t now)
{
    if (misc_.busy()) {
        printf("pbrec: misc read still out, none started\n");
        return;
    }
    if (!misc_.start(env_.misc, probe_.misc_flags)) {
        printf("pbrec: misc read thread not started, bcb unread\n");
        view_.bcb = Bcb{};
        misc_done_ = true;
        rebuild_wanted_ = true;
        return;
    }
    misc_at_ = now;
}

void Flow::misc_poll(int64_t now)
{
    std::vector<uint8_t> blk;
    ssize_t n = -1;
    int e = 0;
    if (misc_.take(blk, n, e)) {
        view_.bcb = parse_bcb(blk.data(), n == (ssize_t)kMiscRead ? kMiscRead : 0);
        printf("pbrec: misc read %zd bytes after %lld ms%s%s, bcb %s%s%s\n", n, (long long)(now - misc_at_),
               n < 0 ? ": " : "", n < 0 ? strerror(e) : "", kind_name(view_.bcb.kind),
               view_.bcb.reason.empty() ? "" : " reason ", view_.bcb.reason.c_str());
        misc_done_ = true;
        misc_stuck_ = false;
        rebuild_wanted_ = true;
        return;
    }
    if (!misc_stuck_ && misc_.busy() && now - misc_at_ >= kChildMs) {
        printf("pbrec: misc read out for %lld ms, picks busy until it returns\n", (long long)(now - misc_at_));
        view_.bcb = Bcb{};
        misc_done_ = misc_stuck_ = true;
        rebuild_wanted_ = true;
    }
}

void Flow::show()
{
    run_.push(Job{JobKind::Show, Row::PowerOff, {{Tool::Abctl, abctl_argv(env_.abctl, env_.misc, "show")}}, 0});
}

void Flow::rebuild(const Row* want)
{
    rebuild_wanted_ = false;
    int f = page_.focus();
    bool have = f >= 0 && f < (int)rows_.ids.size();
    Row cur = have ? rows_.ids[(size_t)f] : Row::PowerOff;
    rows_ = make_rows(view_);
    line_ = slot_line(view_);
    auto find = [&](Row x) {
        auto it = std::find(rows_.ids.begin(), rows_.ids.end(), x);
        return it == rows_.ids.end() ? -1 : (int)(it - rows_.ids.begin());
    };
    int focus = rows_.focus;
    if (want && find(*want) >= 0)
        focus = find(*want);
    else if ((input_seen_ || page_.moved() || sticky_) && have && find(cur) >= 0)
        focus = find(cur);
    confirm_ = false;
    if (view_.park)
        page_.park(line_);
    else if (!progress_)
        page_.hub(line_, rows_.page, focus);
    on_page_ = page_.form() == HubPage::Form::Page;
    if (on_page_)
        page_.page_rows(mount_items(view_.rs));
    std::string ids;
    for (Row r : rows_.ids)
        ids += std::string(" ") + row_id(r);
    printf("pbrec: line '%s', rows%s\n", line_.c_str(), ids.empty() ? " none" : ids.c_str());
}

bool Flow::stuck() const { return run_.stuck() || misc_stuck_; }

void Flow::set_state(const std::string& s)
{
    if (s == state_)
        return;
    state_ = s;
    if (!write_state(env_.dir, s))
        printf("pbrec: %s/state not written\n", env_.dir.c_str());
}

void Flow::beat(int64_t now)
{
    if (!beat_.beat())
        printf("pbrec: %s/beat not written\n", env_.dir.c_str());
    next_beat_ = now + kBeatMs;
}

void Flow::counts(int64_t now)
{
    if (!presented_ || now < next_counts_)
        return;
    ShowState st = p_.show_state();
    printf("pbrec: present after %lld ms: shown %u, flips %u, events %u, busy %u, setcrtc %u, after switch %u, by %s\n",
           (long long)(now - t0_), st.shown, p_.pans(), st.events, p_.busy(), st.crtcs, st.late,
           st.crtc ? "setcrtc" : "flip");
    next_counts_ += next_counts_ == t0_ + kCountsFirstMs ? kCountsMs - kCountsFirstMs : kCountsMs;
}

void Flow::shut_excl()
{
    if (excl_ >= 0)
        ::close(excl_);
    excl_ = -1;
}

void Flow::quit(int code)
{
    bool waiting = exit_ == kExitReboot || exit_ == kExitOff;
    if (exit_ >= 0 && !(waiting && code != kExitReboot && code != kExitOff))
        return;
    exit_ = code;
    if (code != kExitReboot && code != kExitOff)
        run_.stop();
    else
        run_.drop(JobKind::State);
}

int Flow::finish(int64_t now)
{
    if (!run_.idle())
        return -1;
    if (exit_ == kExitReboot || exit_ == kExitOff) {
        if (page_.animating(now, false))
            return -1;
        if (!held_)
            held_ = lock_held(probe_.locks, lock_path_) || (own_ && !eng_reaped_);
        if (held_)
            return -1;
    }
    printf("pbrec: exit %d\n", exit_);
    fflush(stdout);
    return exit_;
}

void Flow::signal(int sig)
{
    if (sig == SIGTERM || sig == SIGINT) {
        printf("pbrec: signal %d, exit after the reaps\n", sig);
        quit(kExitFail);
    } else if (sig == SIGHUP) {
        log_info_set(!log_info_on());
        prof::set(log_info_on());
        printf("pbrec: info log %s\n", log_info_on() ? "on" : "off");
    } else if (sig == SIGUSR1) {
        dump_frame(p_, env_.dir, probe_.avail ? probe_.avail(env_.dir) : dir_avail(env_.dir));
    } else if (sig == SIGCHLD) {
        runner_.reap();
    }
}

void Flow::fifo_open()
{
    if (env_.pick.empty())
        return;
    int fd = ::open(env_.pick.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || !S_ISFIFO(st.st_mode)) {
        printf("pbrec: pick %s is not a fifo, ignored\n", env_.pick.c_str());
        if (fd >= 0)
            ::close(fd);
        return;
    }
    fifo_ = fd;
}

void Flow::fifo_read()
{
    char b[256];
    ssize_t n;
    while ((n = ::read(fifo_, b, sizeof b)) > 0)
        for (ssize_t i = 0; i < n; i++) {
            if (b[i] == '\n') {
                if (fifo_long_)
                    printf("pbrec: pick line over %zu bytes dropped\n", kLineMax);
                else if (fifo_q_.size() >= kLinesMax)
                    printf("pbrec: pick line '%s' dropped, %zu lines wait\n", printable(fifo_buf_, kLineMax).c_str(),
                           fifo_q_.size());
                else
                    fifo_q_.push_back(fifo_buf_);
                fifo_buf_.clear();
                fifo_long_ = false;
            } else if (fifo_buf_.size() >= kLineMax) {
                fifo_long_ = true;
            } else {
                fifo_buf_ += b[i];
            }
        }
}

void Flow::fifo_pump(int64_t now)
{
    while (!fifo_q_.empty()) {
        const std::string l = fifo_q_.front();
        Row r;
        bool hidden = row_named(l, r) && std::find(rows_.ids.begin(), rows_.ids.end(), r) == rows_.ids.end();
        if (writing_ || exit_ >= 0 || progress_ || hidden) {
            if (hidden && !writing_ && exit_ < 0)
                printf("pbrec: pick line '%s' names no shown row, ignored\n", row_id(r));
            else if (progress_ && !hidden)
                valid_input(now);
            if (!hidden || writing_ || exit_ >= 0)
                printf("pbrec: pick line '%s' dropped%s\n", printable(l, kLineMax).c_str(),
                       progress_ ? ", the progress page shows" : "");
            fifo_q_.pop_front();
            fifo_held_ = fifo_held_ ? fifo_held_ - 1 : 0;
            continue;
        }
        if (!page_.settled(now) || own_mark_ || pending_) {
            for (; fifo_held_ < fifo_q_.size(); fifo_held_++)
                printf("pbrec: pick line '%s' held until the page settles\n",
                       printable(fifo_q_[fifo_held_], kLineMax).c_str());
            return;
        }
        if (row_named(l, r) && page_.confirm_open()) {
            valid_input(now);
            printf("pbrec: pick line '%s' closes the open confirm first\n", row_id(r));
            page_.answer(false, now);
            confirm_state();
            return;
        }
        if (row_named(l, r) && page_.form() == HubPage::Form::Hub &&
            std::find(rows_.ids.begin(), rows_.ids.end(), r) != rows_.ids.end() && row_pivot(r) != page_.pivot()) {
            valid_input(now);
            printf("pbrec: pick line '%s' switches to the %s pivot first\n", row_id(r), pivot_name(row_pivot(r)));
            page_.switch_pivot(row_pivot(r), now);
            return;
        }
        fifo_q_.pop_front();
        fifo_held_ = fifo_held_ ? fifo_held_ - 1 : 0;
        fifo_line(l, now);
    }
}

void Flow::fifo_line(const std::string& l, int64_t now)
{
    valid_input(now);
    printf("pbrec: pick line '%s'\n", printable(l, kLineMax).c_str());
    Row r;
    Pivot pv;
    int item = -1;
    if (row_named(l, r) && page_.form() != HubPage::Form::Hub) {
        printf("pbrec: pick line '%s' while the %s page shows, dropped\n", row_id(r), page_.header().c_str());
    } else if (row_named(l, r)) {
        auto it = std::find(rows_.ids.begin(), rows_.ids.end(), r);
        if (it != rows_.ids.end())
            item = page_.tap_row((int)(it - rows_.ids.begin()), now);
    } else if (l == "confirm" || l == "cancel") {
        item = page_.answer(l == "confirm", now);
    } else if (l == "up" || l == "down" || l == "select") {
        Ev k = l == "up" ? Ev::VolUp : l == "down" ? Ev::VolDown : Ev::PowerTap;
        item = page_.event({k, now}, now);
    } else if (!l.compare(0, 5, "item ") && l.size() > 5 && l.size() <= 8 &&
               std::all_of(l.begin() + 5, l.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        item = page_.item(atoi(l.c_str() + 5), now);
    } else if (!l.compare(0, 6, "pivot ") && pivot_named(l.substr(6), pv)) {
        if (page_.form() == HubPage::Form::Page)
            printf("pbrec: pick line '%s' while the %s page shows, dropped\n", printable(l, kLineMax).c_str(),
                   page_.header().c_str());
        else if (!page_.switch_pivot(pv, now))
            printf("pbrec: pick line '%s' names no shown pivot\n", printable(l, kLineMax).c_str());
    } else if (l == "back") {
        page_.home(now);
    } else if (!l.compare(0, 4, "cut ") && l.size() > 4) {
        cut_ = printable(l.substr(4), kLineMax);
        printf("pbrec: cut %s kept for the next engine\n", cut_.c_str());
    }
    act(item, now);
}

void Flow::valid_input(int64_t now)
{
    last_input_ = now;
    if (input_seen_ || view_.park)
        return;
    input_seen_ = true;
    printf("pbrec: first input\n");
    if (!env_.abctl_ok || !env_.misc_ok)
        return;
    bool refresh = tries_refresh(view_);
    run_.push(Job{JobKind::Input, Row::PowerOff, input_steps(env_.abctl, env_.misc, refresh), 0});
    if (refresh)
        show();
}

void Flow::events(const std::vector<Event>& evs, int64_t now)
{
    for (const Event& e : evs) {
        bool touch = e.kind == Ev::TouchDown || e.kind == Ev::TouchMove || e.kind == Ev::TouchUp;
        if (off_) {
            if (!touch && gate_ && e.pressed() >= quiet_) {
                valid_input(now);
                wake(now);
            }
            continue;
        }
        if (!gate_ || view_.park || exit_ >= 0 || writing_)
            continue;
        if (e.pressed() < quiet_) {
            printf("pbrec: input pressed before the menu was back, dropped\n");
            continue;
        }
        bool valid = !touch;
        if (e.kind == Ev::TouchDown) {
            down_x_ = e.x;
            down_y_ = e.y;
            touch_down_ = true;
        } else if (e.kind == Ev::TouchUp) {
            valid = touch_down_ && touch_tap(down_x_, down_y_, e.x, e.y) && page_.hits(down_x_, down_y_);
            touch_down_ = false;
        }
        if ((e.kind == Ev::TouchDown || e.kind == Ev::TouchUp) && !env_.pick.empty())
            printf("pbrec: touch %s px %d %d u %d %d hit %d out 0\n", e.kind == Ev::TouchDown ? "down" : "up",
                   fx_round(e.px_x), fx_round(e.px_y), fx_round(e.x), fx_round(e.y),
                   e.kind == Ev::TouchDown ? page_.hits(e.x, e.y) : valid);
        if (valid)
            valid_input(now);
        if (progress_) {
            if (touch)
                last_input_ = now;
            continue;
        }
        act(page_.event(e, now), now);
    }
}

void Flow::home(int64_t pressed, int64_t now)
{
    if (off_) {
        if (gate_ && pressed >= quiet_) {
            valid_input(now);
            wake(now);
        }
        return;
    }
    if (!gate_ || view_.park || exit_ >= 0 || writing_)
        return;
    if (pressed < quiet_) {
        printf("pbrec: input pressed before the menu was back, dropped\n");
        return;
    }
    valid_input(now);
    if (!progress_)
        page_.home(now);
    confirm_state();
}

void Flow::act(int item, int64_t now)
{
    if (item >= 0 && item < (int)rows_.ids.size()) {
        pick_cid_ = rows_.page[(size_t)item].key;
        pick(rows_.ids[(size_t)item], now);
    }
    std::string node, word;
    if (page_.take_sub(node, word))
        mount_pick(node, word, now);
    confirm_state();
}

void Flow::mount_pick(const std::string& node, const std::string& word, int64_t now)
{
    std::vector<Item> rows = mount_items(view_.rs);
    auto it = std::find_if(rows.begin(), rows.end(), [&](const Item& i) { return i.key == node; });
    if (it == rows.end() || std::find(it->choices.begin(), it->choices.end(), word) == it->choices.end()) {
        printf("pbrec: mount %s %s is not on the newest rec-state, refused\n", node.c_str(), word.c_str());
        fail_row(Row::Mount, "busy", "busy, try again", now);
        return;
    }
    const char* mode = word == "read only" ? "ro" : word == "read write" ? "rw" : "off";
    lock_test(now);
    if (held_ && !own_mark_) {
        fail_row(Row::Mount, "busy", "busy, try again", now);
        if (!progress_)
            attach(now);
        return;
    }
    if ((own_mark_ || (pending_ && eng_row_ == "-")) && !pick_held_ && mount_held_.empty()) {
        printf("pbrec: mount %s %s waits for rec-mark\n", node.c_str(), mode);
        mount_held_ = node;
        mount_word_ = word;
        return;
    }
    if (own_mark_ || pending_ || stuck() || writing_ || leaving_ || exit_ >= 0) {
        fail_row(Row::Mount, "busy", "busy, try again", now);
        return;
    }
    printf("pbrec: mount %s %s\n", node.c_str(), mode);
    run_.push(Job{JobKind::Tool, Row::Mount, {{Tool::Abctl, {tool("rec-mount"), node, mode}}}, 0});
    set_state("running mount");
    confirm_ = false;
    on_page_ = true;
}

void Flow::held_picks(int64_t now)
{
    if (pick_held_) {
        pick_held_ = false;
        pick_cid_ = held_cid_;
        pick(held_row_, now);
    }
    if (!mount_held_.empty()) {
        std::string node = mount_held_, word = mount_word_;
        mount_held_.clear();
        mount_pick(node, word, now);
    }
}

void Flow::pick(Row r, int64_t now)
{
    if (writing_ || exit_ >= 0 || leaving_)
        return;
    lock_test(now);
    if (writing_ || exit_ >= 0 || leaving_)
        return;
    if (held_ && !own_mark_) {
        fail_row(r, "busy", "busy, try again", now);
        if (!progress_)
            attach(now);
        return;
    }
    std::vector<Row> ids = make_rows(view_).ids;
    if (std::find(ids.begin(), ids.end(), r) == ids.end()) {
        printf("pbrec: %s is not a row of the newest table, refused\n", row_id(r));
        fail_row(r, "busy", "busy, try again", now);
        return;
    }
    if (own_mark_ || pending_) {
        if (pick_held_ || !mount_held_.empty()) {
            fail_row(r, "busy", "busy, try again", now);
            return;
        }
        printf("pbrec: pick %s waits for rec-mark\n", row_id(r));
        pick_held_ = true;
        held_row_ = r;
        held_cid_ = pick_cid_;
        return;
    }
    if (stuck() || ((r == Row::Android || r == Row::Wipe) && run_.queued(JobKind::Show))) {
        fail_row(r, "busy", "busy, try again", now);
        return;
    }
    if (rebuild_wanted_)
        rebuild();
    if (r == Row::Mount) {
        auto it = std::find(rows_.ids.begin(), rows_.ids.end(), r);
        page_.open_page(row_title(r), mount_items(view_.rs), (int)(it - rows_.ids.begin()), now);
        return;
    }
    if (r == Row::UsbStorage || r == Row::EraseCard) {
        if (usb_out()) {
            fail_row(r, "busy", "busy, try again", now);
            return;
        }
        if (r == Row::UsbStorage) {
            usb_row_ = true;
            set_state(std::string("running ") + row_id(r));
            usb_start(view_.rs.mtp == "on" ? "off" : "on", now);
        } else if (pick_cid_.empty() || pick_cid_ != view_.rs.card_cid) {
            printf("pbrec: erase card confirmed for card %s, rec-state now reads %s, refused\n", pick_cid_.c_str(),
                   view_.rs.card_cid.empty() ? "none" : view_.rs.card_cid.c_str());
            fail_row(r, "busy", "busy, try again", now);
        } else {
            engine_pick(row_id(r), {tool("rec-install"), "erase", pick_cid_}, now);
        }
        return;
    }
    if (r == Row::Wipe) {
        int fd = -1;
        if (holders_empty(env_.userdata, probe_))
            fd = probe_.open_excl ? probe_.open_excl(env_.userdata.c_str())
                                  : ::open(env_.userdata.c_str(), O_RDONLY | O_EXCL | O_CLOEXEC);
        if (fd < 0) {
            fail_row(r, "busy", "android data in use", now);
            return;
        }
        excl_ = fd;
    }
    writing_ = true;
    touch_down_ = false;
    if (r == Row::PowerOff) {
        set_state("powering off");
    } else {
        page_.working(r == Row::Blockie   ? "switching to blockie"
                      : r == Row::Android ? "switching to android"
                      : r == Row::Wipe    ? "erasing android data"
                                          : row_title(r));
        set_state(std::string("writing ") + row_id(r));
    }
    printf("pbrec: pick %s\n", row_id(r));
    leave(r, now);
}

void Flow::leave(Row r, int64_t now)
{
    leaving_ = true;
    leave_row_ = r;
    if (!view_.tools.usb) {
        printf("pbrec: no blk-usb, mtp off skipped\n");
        leave_usb_ = 0;
        leave_writes(now);
        return;
    }
    leave_usb_ = usb_out() ? 1 : 2;
    if (leave_usb_ == 2)
        usb_start("off", now);
}

void Flow::leave_writes(int64_t now)
{
    if (leave_row_ != Row::PowerOff && lock_held(probe_.locks, lock_path_)) {
        printf("pbrec: engine lock taken before the %s writes, refused\n", row_id(leave_row_));
        lock_test(now);
        shut_excl();
        fail_row(leave_row_, "busy", "busy, try again", now);
        return;
    }
    for (const std::string& node : own_mounts_)
        run_.push(Job{JobKind::Unmount, leave_row_, {{Tool::Abctl, {tool("rec-mount"), node, "off"}}}, 0});
    run_.push(Job{JobKind::Row, leave_row_, {}, 0});
    leaving_ = false;
}

void Flow::confirm_state()
{
    if (writing_ || view_.park || exit_ >= 0 || progress_)
        return;
    bool open = page_.confirming(), page = page_.form() == HubPage::Form::Page;
    if (open == confirm_ && page == on_page_)
        return;
    confirm_ = open;
    on_page_ = page;
    int f = page_.focus();
    if (open && f >= 0 && f < (int)rows_.ids.size())
        set_state(std::string("confirm ") + row_id(rows_.ids[(size_t)f]));
    else if (page)
        set_state("page " + page_.header());
    else
        set_state("menu");
}

void Flow::fail_row(Row r, const std::string& rc, const std::string& why, int64_t now, const char* sub)
{
    writing_ = leaving_ = false;
    leave_usb_ = 0;
    quiet_ = now;
    sticky_ = true;
    rebuild(&r);
    page_.toast(r == Row::Mount ? std::string("drive not changed") : std::string(row_title(r)) + " failed",
                sub ? sub : why, now);
    set_state(std::string("failed ") + row_id(r) + " " + rc);
    printf("pbrec: %s failed rc=%s %s\n", row_id(r), rc.c_str(), why.c_str());
}

void Flow::fail_engine(const std::string& row, const std::string& why, int64_t now, const char* sub)
{
    pending_ = false;
    printf("pbrec: %s failed %s\n", row.c_str(), why.c_str());
    if (row == "-") {
        want_state();
        held_picks(now);
        return;
    }
    if (off_)
        wake(now);
    to_hub(row);
    page_.toast(engine_title(row) + " failed", sub ? sub : why, now);
    set_state("failed " + row + " " + why);
}

void Flow::ended(const Ended& e, int64_t now)
{
    if (exit_ >= 0 && e.job.kind != JobKind::Unmount)
        return;
    switch (e.job.kind) {
    case JobKind::Show: {
        const Table& t = view_.table = parse_show(e.out, e.rc, e.timeout || e.unstarted);
        for (const std::string& l : t.log)
            printf("pbrec: %s\n", l.c_str());
        view_.table.log.clear();
        view_.table_known = true;
        table_done_ = true;
        printf("pbrec: table %s, a %d/%d/%d %s, b %d/%d/%d %s, merge %d, bproof %s, refresh %s\n",
               t.valid ? t.cls.c_str() : "invalid", t.a.priority, t.a.tries, t.a.successful,
               t.a.bootable ? "bootable" : "unbootable", t.b.priority, t.b.tries, t.b.successful,
               t.b.bootable ? "bootable" : "unbootable", t.merge, t.bproof ? "1" : "none",
               t.refresh < 0 ? "none" : std::to_string(t.refresh).c_str());
        rebuild_wanted_ = true;
        break;
    }
    case JobKind::Input:
        if (!e.ok)
            printf("pbrec: first input %s failed rc=%d %s\n", e.job.steps[e.job.at].argv[3].c_str(), e.rc,
                   fail_reason(Tool::Abctl, e.err).c_str());
        if (e.job.steps.size() > 1)
            read_misc(now);
        break;
    case JobKind::Row:
        row_ended(e, now);
        break;
    case JobKind::State:
        state_ended(e, now);
        break;
    case JobKind::Tool:
        tool_ended(e, now);
        break;
    case JobKind::Unmount: {
        const std::string& node = e.job.steps[0].argv[1];
        if (e.ok && tool_result(e.out) == "ok")
            own_mounts_.erase(std::remove(own_mounts_.begin(), own_mounts_.end(), node), own_mounts_.end());
        else
            printf("pbrec: rec-mount %s off failed rc=%d %s, going on\n", node.c_str(), e.rc,
                   e.timeout ? "timed out" : tool_result(e.out).c_str());
        break;
    }
    }
}

void Flow::row_ended(const Ended& e, int64_t now)
{
    shut_excl();
    Row r = e.job.row;
    if (row_refused_) {
        row_refused_ = false;
        lock_test(now);
        fail_row(r, "busy", "busy, try again", now);
        return;
    }
    if (e.ok) {
        if (r == Row::PowerOff) {
            set_state("powering off");
            quit(kExitOff);
        } else {
            page_.working("restarting");
            set_state("restarting");
            quit(kExitReboot);
        }
        return;
    }
    std::string why = e.timeout     ? "took too long"
                      : e.unstarted ? printable(e.err, 96)
                                    : fail_reason(e.job.steps[e.job.at].tool, e.err);
    std::string rc = e.timeout ? "timeout" : e.unstarted || why == "misc busy" ? "busy" : std::to_string(e.rc);
    fail_row(r, rc, why, now, why == "zero failed" ? "" : why == "zero differs" ? "erase not confirmed" : nullptr);
    read_misc(now);
    show();
    if (view_.tools.usb)
        want_state();
}

void Flow::state_ended(const Ended& e, int64_t now)
{
    std::vector<std::string> log;
    RecState s = parse_rec_state(e.out, e.rc, e.timeout || e.unstarted, log);
    for (const std::string& l : log)
        printf("pbrec: %s\n", l.c_str());
    rs_at_ = now;
    if (!s.known) {
        if (rs_tries_++ == 0) {
            printf("pbrec: rec-state rc=%d%s gave no state, once more\n", e.rc, e.timeout ? " timed out" : "");
            want_state();
            return;
        }
        printf("pbrec: rec-state rc=%d%s gave no state again, every key unknown\n", e.rc,
               e.timeout ? " timed out" : "");
        rs_tries_ = 0;
        view_.rs = RecState{};
        rebuild_wanted_ = true;
        return;
    }
    rs_tries_ = 0;
    view_.rs = s;
    printf("pbrec: rec-state root %s, card %s, p4 %s, mtp %s, %zu mounts%s%s\n", s.root.empty() ? "-" : s.root.c_str(),
           s.card.empty() ? "none" : s.card.c_str(), s.p4.empty() ? "-" : s.p4.c_str(),
           s.mtp.empty() ? "-" : s.mtp.c_str(), s.mounts.size(), s.bwrite_settle.empty() ? "" : ", settle ",
           s.bwrite_settle.c_str());
    rebuild_wanted_ = true;
    if (!s.bwrite_settle.empty() && view_.tools.mark && !mark_tried_ && !writing_ && !leaving_ && !held_ &&
        !pending_ && !own_ && !progress_ && exit_ < 0) {
        mark_tried_ = true;
        engine_pick("-", {tool("rec-mark"), "settle"}, now);
    }
}

void Flow::tool_ended(const Ended& e, int64_t now)
{
    std::string res = e.timeout ? "fail timed out" : tool_result(e.out);
    const std::vector<std::string>& a = e.job.steps[0].argv;
    if (a.size() < 3)
        return;
    if (e.ok && res == "ok") {
        if (a[2] == "off")
            own_mounts_.erase(std::remove(own_mounts_.begin(), own_mounts_.end(), a[1]), own_mounts_.end());
        else if (std::find(own_mounts_.begin(), own_mounts_.end(), a[1]) == own_mounts_.end())
            own_mounts_.push_back(a[1]);
        set_state(std::string("done ") + row_id(e.job.row));
    } else {
        std::string why = res.compare(0, 5, "fail ") ? "rc " + std::to_string(e.rc) : res.substr(5);
        page_.toast("drive not changed", e.timeout ? "took too long" : res.compare(0, 5, "fail ") ? "" : why, now);
        set_state(std::string("failed ") + row_id(e.job.row) + " " + why);
        printf("pbrec: %s failed rc=%d %s\n", row_id(e.job.row), e.rc, why.c_str());
    }
    want_state();
}

void Flow::lock_test(int64_t now)
{
    if (env_.park)
        return;
    bool was = held_;
    held_ = lock_held(probe_.locks, lock_path_) || (own_ && !eng_reaped_);
    if (exit_ >= 0 || pending_)
        return;
    if (!held_) {
        if (was)
            freed(now);
        return;
    }
    if (!was)
        read_es(now);
    if (!own_ && !own_mark_ && !progress_ && !pending_)
        attach(now);
}

bool Flow::es_fresh(const EngineState& e) const
{
    return e.valid && (!own_ || (fork_cs_ >= 0 && e.start >= fork_cs_));
}

void Flow::read_es(int64_t now)
{
    std::string path = env_.dir + "/engine.state";
    struct stat st;
    if (stat(path.c_str(), &st) != 0 && errno == ENOENT) {
        es_ = EngineState{};
        return;
    }
    EngineState e = parse_engine_state(slurp(path, 4096));
    if (!e.valid)
        return;
    es_ = e;
    if (!held_)
        return;
    if (!own_ && !e.ended())
        attached_ = e.start;
    if (!own_ && e.row == "-" && !e.ended() && !own_mark_) {
        own_mark_ = true;
        if (progress_) {
            progress_ = false;
            rebuild();
        }
    }
    if (progress_)
        show_progress(now);
}

void Flow::attach(int64_t now)
{
    if (own_)
        return;
    if (es_.valid && !es_.ended() && es_.row == "-") {
        own_mark_ = true;
        printf("pbrec: engine lock held by rec-mark, the hub stays\n");
        return;
    }
    attached_ = es_.valid && !es_.ended() ? es_.start : -1;
    printf("pbrec: engine lock held, row %s\n", es_.valid && !es_.ended() ? es_.row.c_str() : "unknown");
    show_progress(now);
}

void Flow::show_progress(int64_t now)
{
    bool mine = own_ || pending_;
    bool fresh = mine ? es_fresh(es_) && fork_cs_ >= 0 : es_.valid && !es_.ended();
    std::string row = mine ? eng_row_ : fresh ? es_.row : "unknown";
    if (!progress_) {
        progress_ = true;
        progress_at_ = now;
        printf("pbrec: progress page for %s\n", row.c_str());
    }
    Progress p;
    p.header = fresh ? engine_page(es_.row) : "recovery";
    if (fresh) {
        p.step = step_word(es_.step);
        p.done = es_.done;
        p.total = es_.total;
        p.count = es_.paused ? "paused" : es_.total ? count_word(es_.done, es_.total) : "";
    }
    page_.progress(p);
    set_state("running " + row);
}

void Flow::to_hub(const std::string& row)
{
    bool was = progress_;
    progress_ = false;
    Row r;
    if (row_named(row, r)) {
        sticky_ = true;
        rebuild(&r);
    } else if (was || rebuild_wanted_) {
        rebuild();
    }
}

void Flow::freed(int64_t now)
{
    read_es(now);
    bool own = own_;
    bool fresh = es_fresh(es_);
    std::string row = own ? eng_row_ : es_.valid ? es_.row : "";
    bool mark = own_mark_ || row == "-";
    EngineState e = es_;
    own_ = own_mark_ = false;
    eng_pid_ = -1;
    held_ = false;
    printf("pbrec: engine lock free, row %s, %s\n", row.empty() ? "unknown" : row.c_str(),
           e.valid && e.ended() ? e.end.c_str() : "no end");
    want_state();
    if (mark) {
        if (e.valid && e.row == "-")
            engine_end(e, "-", own, eng_rc_, now);
        held_picks(now);
        return;
    }
    if (own)
        engine_end(fresh ? e : EngineState{}, row, true, eng_rc_, now);
    else if (!e.valid || (e.start < own_cs_ && e.start != attached_)) {
        if (off_)
            wake(now);
        to_hub("");
        set_state("menu");
    } else
        engine_end(e, e.row, false, 0, now);
    attached_ = -1;
}

bool Flow::shown_before(const EngineState& e) const
{
    std::string key = e.row + " " + std::to_string(e.start) + " ";
    std::string s = slurp(env_.dir + "/engine.shown", 512);
    return !s.compare(0, key.size(), key);
}

void Flow::engine_end(EngineState e, std::string row, bool own, int rc, int64_t now)
{
    std::string end = e.valid && e.ended() ? e.end : "stopped";
    if (e.valid) {
        std::string line = e.row + " " + std::to_string(e.start) + " " + end + "\n";
        if (!write_atomic(env_.dir + "/engine.shown", line.data(), line.size(), env_.dir + "/engine.shown.new"))
            printf("pbrec: %s/engine.shown not written\n", env_.dir.c_str());
        if (rename((env_.dir + "/engine.state").c_str(), (env_.dir + "/engine.last").c_str()))
            printf("pbrec: engine.state not renamed: %s\n", strerror(errno));
        else
            es_ = EngineState{};
    }
    printf("pbrec: engine %s ended, %s%s\n", row.c_str(), end.c_str(),
           own && !e.valid ? (rc == 127 ? ", not started" : ", no state") : "");
    if (row == "-")
        return;
    if (off_)
        wake(now);
    to_hub(row);
    std::string title = engine_title(row);
    if (own && !e.valid) {
        std::string why = rc == 127 ? "not started" : "stopped";
        page_.toast(title + " failed", rc == 127 ? "did not start" : "did not finish", now);
        set_state("failed " + row + " " + why);
    } else if (e.ended() && e.ok()) {
        page_.toast(title + " done", "", now);
        set_state("done " + row);
    } else {
        std::string why = e.ended() ? e.what() : "stopped";
        page_.toast(title + " failed", e.ended() ? why : "did not finish", now);
        if (why.empty())
            why = "failed";
        set_state("failed " + row + " " + why);
    }
}

void Flow::show_end_at_start(int64_t now)
{
    read_es(now);
    if (es_.valid && es_.ended() && !shown_before(es_)) {
        printf("pbrec: engine %s ended before this run, shown now\n", es_.row.c_str());
        engine_end(es_, es_.row, false, 0, now);
    }
}

std::vector<std::string> Flow::engine_env() const
{
    std::vector<std::string> e = {"PATH=" + bin_,
                                  "HOME=/",
                                  "FUNEOS_RUN_DIR=" + env_.dir,
                                  "BLOCKIE_REC_ABCTL=" + env_.abctl,
                                  "BLOCKIE_REC_MISC=" + env_.misc,
                                  "BLOCKIE_REC_CARD=" + env_.card,
                                  "BLOCKIE_REC_SUPER=" + env_.super};
    if (!env_.pick.empty())
        e.push_back("BLOCKIE_REC_PICK=" + env_.pick);
    return e;
}

void Flow::engine_pick(const std::string& row, std::vector<std::string> argv, int64_t now)
{
    std::string why;
    if (!exec_ok(argv[0], probe_.owner, why)) {
        printf("pbrec: %s %s\n", argv[0].c_str(), why.c_str());
        fail_engine(row, "not started", now, "did not start");
        return;
    }
    if (row != "-" && read_int(probe_.usb, 0) != 1) {
        fail_engine(row, "usb power", now, "plug in a charger");
        return;
    }
    if (mounts_disk(argv[0]) && run_.queued(JobKind::Tool)) {
        fail_engine(row, "busy", now, "busy, try again");
        return;
    }
    if (mounts_disk(argv[0]) && view_.tools.mount) {
        std::vector<std::string> nodes;
        for (const MountLine& m : view_.rs.mounts)
            if (m.state != "off" && on_card(view_.rs, m.node))
                nodes.push_back(m.node);
        for (const std::string& n : own_mounts_)
            if (on_card(view_.rs, n) && std::find(nodes.begin(), nodes.end(), n) == nodes.end())
                nodes.push_back(n);
        for (const std::string& n : nodes)
            run_.push(Job{JobKind::Unmount, Row::Mount, {{Tool::Abctl, {tool("rec-mount"), n, "off"}}}, 0});
    }
    eng_row_ = row;
    eng_argv_ = std::move(argv);
    if (run_.queued(JobKind::State)) {
        run_.drop(JobKind::State);
        want_state();
    }
    pending_ = true;
    lock_until_ = -1;
    fork_cs_ = -1;
    if (row != "-")
        show_progress(now);
    engine_try(now);
}

void Flow::engine_try(int64_t now)
{
    if (!pending_ || exit_ >= 0)
        return;
    if (!run_.live() && run_.queued(JobKind::State)) {
        run_.drop(JobKind::State);
        want_state();
    }
    if (stuck()) {
        if (lock_fd_ >= 0)
            ::close(lock_fd_);
        lock_fd_ = -1;
        printf("pbrec: a queue child is stuck, %s not started\n", eng_row_.c_str());
        fail_engine(eng_row_, "busy", now, "busy, try again");
        return;
    }
    if (!run_.idle() || usb_out())
        return;
    if (lock_fd_ < 0) {
        std::string why;
        lock_fd_ = open_lock(lock_path_, why);
        if (lock_fd_ < 0) {
            printf("pbrec: %s not opened: %s\n", lock_path_.c_str(), why.c_str());
            fail_engine(eng_row_, "busy", now, "busy, try again");
            return;
        }
        lock_until_ = now + kLockRetryMs;
    }
    if (flock(lock_fd_, LOCK_EX | LOCK_NB) != 0) {
        if (now < lock_until_)
            return;
        ::close(lock_fd_);
        lock_fd_ = -1;
        printf("pbrec: engine lock held past %lld ms, %s not started\n", (long long)kLockRetryMs, eng_row_.c_str());
        fail_engine(eng_row_, "busy", now, "busy, try again");
        return;
    }
    bool cut = !cut_.empty() && !env_.pick.empty();
    if (cut) {
        std::string c = cut_ + "\n";
        cut = write_atomic(env_.dir + "/engine.cut", c.data(), c.size(), env_.dir + "/engine.cut.new");
        printf("pbrec: engine.cut %s %s\n", cut_.c_str(), cut ? "written" : "not written");
    }
    int log = ::open((env_.dir + "/engine.log").c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    fork_cs_ = uptime_cs(probe_.uptime);
    Spawn s{eng_argv_, engine_env(), log, lock_fd_, kEngineNice, false};
    std::string why;
    pid_t pid = log < 0 ? -1 : probe_.fork_engine ? probe_.fork_engine(s, why) : spawn(s, why);
    if (log < 0)
        why = "engine.log not opened";
    else
        ::close(log);
    if (pid < 0 && cut && unlink((env_.dir + "/engine.cut").c_str()))
        printf("pbrec: engine.cut not removed: %s\n", strerror(errno));
    ::close(lock_fd_);
    lock_fd_ = -1;
    pending_ = false;
    if (pid < 0) {
        printf("pbrec: engine %s not forked: %s\n", summary(eng_argv_).c_str(), why.c_str());
        fail_engine(eng_row_, "fork", now, "");
        return;
    }
    cut_.clear();
    eng_pid_ = pid;
    own_ = true;
    eng_reaped_ = false;
    eng_rc_ = 0;
    held_ = true;
    own_mark_ = eng_row_ == "-";
    printf("pbrec: engine %s start pid %d\n", summary(eng_argv_).c_str(), (int)pid);
}

void Flow::engine_reap(int64_t now)
{
    int rc = 0;
    if (!own_ || eng_reaped_ || !reaped(eng_pid_, rc))
        return;
    eng_reaped_ = true;
    eng_rc_ = rc;
    printf("pbrec: engine %s pid %d exited rc=%d\n", eng_row_.c_str(), (int)eng_pid_, rc);
    lock_test(now);
}

void Flow::usb_start(const char* mode, int64_t now)
{
    struct stat st;
    usb_ino_ = stat((env_.dir + "/usb.result").c_str(), &st) == 0 ? st.st_ino : 0;
    std::string why;
    Spawn s{{tool("blk-usb"), "mtp", mode}, {}, -1, -1, 0, true};
    pid_t pid = spawn(s, why);
    usb_at_ = now;
    if (usb_pid_ > 0)
        usb_strays_.push_back(usb_pid_);
    usb_pid_ = pid;
    if (pid < 0) {
        printf("pbrec: blk-usb mtp %s not started: %s\n", mode, why.c_str());
        return;
    }
    printf("pbrec: blk-usb mtp %s pid %d\n", mode, (int)pid);
}

void Flow::usb_tick(int64_t now)
{
    int rc = 0;
    if (usb_more_ > 0 && reaped(usb_more_, rc)) {
        printf("pbrec: blk-usb mtp off pid %d exited rc=%d\n", (int)usb_more_, rc);
        usb_more_ = -1;
        more_at_ = -1;
    }
    if (more_at_ >= 0 && now - more_at_ >= kUsbWaitMs) {
        printf("pbrec: blk-usb mtp off pid %d still runs past %lld ms\n", (int)usb_more_, (long long)kUsbWaitMs);
        more_at_ = -1;
    }
    if (usb_pid_ > 0 && reaped(usb_pid_, rc)) {
        printf("pbrec: blk-usb pid %d exited rc=%d\n", (int)usb_pid_, rc);
        usb_pid_ = -1;
    }
    for (size_t i = 0; i < usb_strays_.size();) {
        if (reaped(usb_strays_[i], rc)) {
            printf("pbrec: late blk-usb pid %d exited rc=%d\n", (int)usb_strays_[i], rc);
            usb_strays_.erase(usb_strays_.begin() + (long)i);
        } else {
            i++;
        }
    }
    if (leave_usb_ == 1 && !usb_out()) {
        leave_usb_ = 2;
        usb_start("off", now);
        return;
    }
    if (leave_usb_ == 3 && more_at_ < 0) {
        leave_usb_ = 0;
        leave_writes(now);
    }
    if (usb_at_ < 0 || (usb_pid_ > 0 && now - usb_at_ < kUsbWaitMs))
        return;
    usb_at_ = -1;
    struct stat st;
    std::string path = env_.dir + "/usb.result", res;
    if (stat(path.c_str(), &st) == 0 && st.st_ino != usb_ino_) {
        std::string t = slurp(path, 256);
        res = printable(t.substr(0, t.find('\n')), 96);
    }
    if (res != "ok") {
        printf("pbrec: blk-usb %s, mtp off once more\n", res.empty() ? "gave no result" : res.c_str());
        std::string why;
        Spawn s{{tool("blk-usb"), "mtp", "off"}, {}, -1, -1, 0, true};
        if (more_at_ < 0) {
            if (usb_more_ > 0)
                usb_strays_.push_back(usb_more_);
            usb_more_ = spawn(s, why);
            more_at_ = usb_more_ > 0 ? now : -1;
        }
    }
    if (usb_row_) {
        usb_row_ = false;
        if (writing_) {
            printf("pbrec: usb storage toggle ended under a write, %s\n", res.empty() ? "no result" : res.c_str());
        } else if (res == "ok") {
            set_state("done usb-storage");
        } else {
            std::string why = res.empty() ? "no result" : res.compare(0, 5, "fail ") ? res : res.substr(5);
            page_.toast(std::string(row_title(Row::UsbStorage)) + " failed", res.empty() ? "did not finish" : why, now);
            set_state("failed usb-storage " + why);
        }
        want_state();
    }
    if (leave_usb_ == 2) {
        leave_usb_ = more_at_ >= 0 ? 3 : 0;
        if (!leave_usb_)
            leave_writes(now);
    }
}

bool Flow::state_free() const
{
    return !env_.park && started_ && view_.tools.state && !writing_ && !leaving_ && !pending_ && !held_ && exit_ < 0;
}

void Flow::state_tick(int64_t now)
{
    if (!state_free())
        return;
    if (!progress_ && page_.form() == HubPage::Form::Hub && rs_at_ >= 0 && now - rs_at_ >= kStateMs)
        rs_want_ = true;
    if (!rs_want_ || run_.queued(JobKind::State))
        return;
    lock_test(now);
    if (!state_free())
        return;
    rs_want_ = false;
    rs_at_ = now;
    run_.push(Job{JobKind::State, Row::PowerOff, {{Tool::Abctl, {tool("rec-state")}}}, 0});
}

void Flow::uevents()
{
    char b[8192];
    for (;;) {
        ssize_t n = probe_.uevent_recv ? probe_.uevent_recv(uev_, b, sizeof b) : recv(uev_, b, sizeof b, MSG_DONTWAIT);
        if (n < 0 && errno == ENOBUFS) {
            printf("pbrec: uevent socket overflowed, rec-state again\n");
            want_state();
            continue;
        }
        if (n <= 0)
            return;
        if (uevent_card(b, (size_t)n)) {
            printf("pbrec: card uevent, rec-state again\n");
            want_state();
        }
    }
}

void Flow::inotify_read(int64_t now)
{
    alignas(inotify_event) char b[4096];
    bool seen = false;
    ssize_t n;
    while ((n = ::read(ino_, b, sizeof b)) > 0)
        for (ssize_t i = 0; i + (ssize_t)sizeof(inotify_event) <= n;) {
            const inotify_event* e = (const inotify_event*)(b + i);
            if ((e->mask & IN_MOVED_TO) && e->len && !strcmp(e->name, "engine.state"))
                seen = true;
            i += (ssize_t)sizeof(inotify_event) + e->len;
        }
    if (!seen)
        return;
    lock_test(now);
    read_es(now);
}

void Flow::screen_tick(int64_t now)
{
    if (!progress_ || off_ || exit_ >= 0 || !page_.quiet(now))
        return;
    int64_t from = std::max(last_input_, progress_at_);
    if (now - from < (int64_t)(tok::settings_screenOffDefault >> kFxBits) * 1000)
        return;
    page_.dark(now);
    off_ = true;
    off_drawn_ = false;
    printf("pbrec: screen off on the progress page after %lld s with no input\n", (long long)((now - from) / 1000));
}

void Flow::wake(int64_t now)
{
    if (!off_)
        return;
    off_ = off_drawn_ = false;
    page_.light(now);
    if (lit_ > 0)
        light_.set(lit_);
    else
        lit_ = light_.write();
    last_input_ = now;
    printf("pbrec: screen on\n");
}

void Flow::motion_tick(int64_t now)
{
    const char* m = page_.motion(now);
    std::string name = m ? m : "";
    if (name == mot_)
        return;
    if (!mot_.empty() && (log_info_on() || !env_.pick.empty()))
        printf("pbrec: motion %s frames %d late %d worst %lld flip %lld us by %s\n", mot_.c_str(), mot_frames_,
               mot_late_, (long long)mot_worst_, (long long)(mot_flip_ / 1000),
               p_.show_state().crtc ? "setcrtc" : "flip");
    if (!mot_.empty() && prof::g_on && prof_frames_ > 0)
        prof_line();
    prof_ = prof::Acc{};
    prof_work_ = prof_worst_ = 0;
    prof_frames_ = 0;
    prof_scopes_ = prof_cpus_ = 0;
    mot_ = name;
    mot_frames_ = mot_late_ = 0;
    mot_worst_ = mot_flip_ = 0;
    mot_at_ = -1;
}

void Flow::prof_line()
{
    auto us = [&](int64_t ns) { return (long long)(ns / prof_frames_ / 1000); };
    std::string secs, khz, cpu = probe_.sys + "/devices/system/cpu/";
    for (int s = 0; s < prof::kSecs; s++)
        if (prof_.n[s] && s != prof::Copy)
            secs += std::string(" ") + prof::kSecName[s] + " " + std::to_string(us(prof_.ns[s]));
    for (int c = 0; c < 64; c++)
        if (prof_cpus_ >> c & 1)
            khz += (khz.empty() ? "" : ",") + std::to_string(c) + ":" +
                   sys_word(cpu + "cpu" + std::to_string(c) + "/cpufreq/scaling_cur_freq");
    cpu_set_t set;
    CPU_ZERO(&set);
    uint64_t pin = 0;
    if (sched_getaffinity(0, sizeof set, &set) == 0)
        for (int c = 0; c < 64; c++)
            if (CPU_ISSET(c, &set))
                pin |= 1ull << c;
    printf("pbrec: prof %s frames %d work %lld us max %lld us scopes %llu present %lld us%s cpus %s online %s pin %s "
           "khz %s\n",
           mot_.c_str(), prof_frames_, us(prof_work_), (long long)(prof_worst_ / 1000),
           (unsigned long long)(prof_scopes_ / (uint64_t)prof_frames_), us(prof_.ns[prof::Copy]), secs.c_str(),
           cpu_list(prof_cpus_).c_str(), sys_word(cpu + "online").c_str(), cpu_list(pin).c_str(),
           khz.empty() ? "-" : khz.c_str());
}

void Flow::present(int64_t now)
{
    bool anim = page_.animating(now);
    motion_tick(now);
    if ((anim || !shown_) && p_.claim() && anim) {
        bool pf = prof::frame_begin_at(prof::mono_ns());
        page_.frame(now, p_);
        drawn_at_ = now;
        if (pf) {
            prof::Frame f;
            prof::frame_end_at(prof::mono_ns(), f);
            if (!mot_.empty()) {
                for (int s = 0; s < prof::kSecs; s++) {
                    prof_.ns[s] += f.work.ns[s];
                    prof_.n[s] += f.work.n[s];
                    prof_scopes_ += f.work.n[s];
                }
                prof_work_ += f.work_ns;
                prof_worst_ = std::max(prof_worst_, f.work_ns);
                prof_frames_++;
                int c = sched_getcpu();
                if (c >= 0 && c < 64)
                    prof_cpus_ |= 1ull << c;
            }
        }
        if (!mot_.empty()) {
            if (mot_at_ >= 0) {
                int64_t gap = now - mot_at_;
                int64_t bound = (p_.period_us() * 6 / 5 + 500) / 1000;
                bool counted = mot_frames_ >= 2;
                mot_late_ += (counted && gap > bound) || p_.pans() == mot_pans_;
                if (counted)
                    mot_worst_ = std::max(mot_worst_, gap);
            }
            mot_frames_++;
            mot_at_ = now;
            mot_pans_ = p_.pans();
        }
    }
    if (off_ && !off_drawn_ && !page_.animating(now)) {
        off_drawn_ = true;
        light_.set(0);
    }
    PanDone d;
    while (p_.take_done(d))
        if (!mot_.empty())
            mot_flip_ = std::max(mot_flip_, d.pan_ns);
    ShowState st = p_.show_state();
    if (!shown_ && st.shown) {
        shown_ = true;
        printf("pbrec: first frame by %s after %lld ms\n", st.first == FirstPath::Crtc ? "setcrtc" : "flip",
               (long long)(now - first_ms_));
    }
    if (exit_ >= 0)
        return;
    if (!st.err.empty()) {
        if (st.err_after == 0) {
            printf("pbrec: no presenter: %s\n", st.err.c_str());
            quit(kExitNoPresenter);
        } else {
            printf("pbrec: present failed: %s\n", st.err.c_str());
            quit(kExitFail);
        }
        return;
    }
    if (!shown_ && now - first_ms_ >= kShownMs) {
        printf("pbrec: no presenter: no shown frame in %lld ms\n", (long long)kShownMs);
        quit(kExitNoPresenter);
    }
}

void Flow::light(int64_t now)
{
    if (!shown_ || light_done_ || exit_ >= 0)
        return;
    if (light_at_ < 0) {
        lit_ = light_.write();
        light_at_ = now;
    }
    int b = 0, a = 0;
    bool lit = light_.lit(b, a);
    if (!lit && now - light_at_ < kLightMs)
        return;
    light_done_ = true;
    light_ok_ = lit;
    printf("pbrec: backlight readback %d, actual %d, after %lld ms\n", b, a, (long long)(now - light_at_));
    if (!lit && !view_.park) {
        printf("pbrec: no presenter: no backlight\n");
        quit(kExitNoPresenter);
    }
}

void Flow::open_gate(int64_t now)
{
    for (int fd : in_.fds())
        drain(fd);
    std::vector<int> homes;
    scan_.homes(homes);
    for (int fd : homes)
        drain(fd);
    gate_ = true;
    quiet_ = now;
    printf("pbrec: input gate open after %lld ms, %d key and %d touch devices\n", (long long)(now - t0_),
           scan_.keys(), scan_.touch());
}

int Flow::timeout(int64_t now) const
{
    int64_t at = next_beat_;
    auto take = [&](int64_t t) {
        if (t >= 0)
            at = std::min(at, t);
    };
    if (now - t0_ < kInputWaitMs)
        take(next_scan_);
    take(run_.deadline());
    if (!run_.idle() && !run_.live() && !run_.held())
        take(now);
    take(in_.deadline());
    take(page_.wake_at(now));
    bool exit_held = held_ && (exit_ == kExitReboot || exit_ == kExitOff);
    take(frame_due_);
    if ((exit_ >= 0 && !exit_held) || !fifo_q_.empty() || rebuild_wanted_ ||
        (rs_want_ && state_free() && !run_.queued(JobKind::State)))
        take(now + 16);
    if (!shown_ || (shown_ && !light_done_) || pending_)
        take(now + kPollMs);
    if (usb_at_ >= 0)
        take(usb_at_ + kUsbWaitMs);
    if (more_at_ >= 0)
        take(more_at_ + kUsbWaitMs);
    if (!gate_ && !view_.park)
        take(t0_ + kInputWaitMs);
    if (misc_.busy() && !misc_stuck_)
        take(misc_at_ + kChildMs);
    if (presented_)
        take(next_counts_);
    if (rs_at_ >= 0 && !progress_ && state_free())
        take(rs_at_ + kStateMs);
    if (progress_ && !off_)
        take(std::max(last_input_, progress_at_) + (int64_t)(tok::settings_screenOffDefault >> kFxBits) * 1000);
    return (int)std::clamp<int64_t>(at - now, 0, kBeatMs);
}

int Flow::next_wait(int64_t now)
{
    frame_due_ = presented_ && page_.animating(now) && !off_drawn_ ? now + p_.frame_wait(now, drawn_at_) : -1;
    return timeout(now);
}

int Flow::step(int wait_ms)
{
    int64_t now = now_();
    int t = wait_ms >= 0 ? wait_ms : next_wait(now);
    std::vector<pollfd> f;
    std::vector<int> tags;
    auto add = [&](int fd, int tag) {
        if (fd < 0)
            return;
        f.push_back({fd, POLLIN, 0});
        tags.push_back(tag);
    };
    add(sfd_, kSig);
    add(p_.event_fd(), kPresent);
    add(misc_.event_fd(), kMisc);
    add(ino_, kNotify);
    add(uev_, kUevent);
    std::vector<int> more;
    if (gate_) {
        for (int fd : in_.fds())
            add(fd, kInput);
        add(fifo_, kFifo);
        scan_.homes(more);
        for (int fd : more)
            add(fd, kHome);
        more.clear();
    }
    runner_.fds(more);
    for (int fd : more)
        add(fd, kChild);
    more.clear();
    scan_.spies(more);
    for (int fd : more)
        add(fd, kSpy);
    if (poll(f.data(), f.size(), t) < 0 && errno != EINTR)
        perror("pbrec: poll");
    now = now_();
    std::vector<Event> evs;
    std::vector<int64_t> homes;
    for (size_t i = 0; i < f.size(); i++) {
        if (!f[i].revents)
            continue;
        int fd = f[i].fd;
        switch (tags[i]) {
        case kSig: {
            signalfd_siginfo si;
            while (::read(fd, &si, sizeof si) == sizeof si)
                signal((int)si.ssi_signo);
            break;
        }
        case kPresent:
        case kMisc: {
            uint64_t x;
            ssize_t r = ::read(fd, &x, sizeof x);
            (void)r;
            break;
        }
        case kInput: {
            const std::vector<int>& open = in_.fds();
            if (std::find(open.begin(), open.end(), fd) == open.end())
                break;
            if (!in_.read(fd, evs)) {
                scan_.forget(fd);
                if (in_.drop(fd))
                    touch_down_ = false;
            }
            break;
        }
        case kFifo:
            fifo_read();
            break;
        case kChild:
            runner_.on_fd(fd);
            break;
        case kSpy:
            scan_.on_spy(fd);
            break;
        case kHome:
            scan_.on_home(fd, homes);
            break;
        case kNotify:
            inotify_read(now);
            break;
        case kUevent:
            uevents();
            break;
        }
    }
    misc_poll(now);
    Ended e;
    while (run_.step(e))
        ended(e, now);
    engine_reap(now);
    usb_tick(now);
    in_.tick(now, evs);
    events(evs, now);
    for (int64_t at : homes)
        home(at, now);
    return tick(now);
}

int Flow::tick(int64_t now)
{
    if (now >= next_beat_) {
        beat(now);
        if (now - t0_ >= kInputWaitMs)
            scan_.scan();
        if (started_) {
            lock_test(now);
            read_es(now);
        }
    }
    if (now - t0_ < kInputWaitMs && now >= next_scan_) {
        scan_.scan();
        next_scan_ = now + 1000;
    }
    if (!started_ && !env_.park && table_done_ && misc_done_) {
        started_ = true;
        lock_test(now);
        if (!held_)
            show_end_at_start(now);
        want_state();
    }
    Ended e;
    while (run_.step(e))
        ended(e, now);
    engine_try(now);
    state_tick(now);
    if (rebuild_wanted_ && !writing_ && !progress_ && exit_ < 0 && !page_.confirming() && page_.settled(now) &&
        !page_.touching())
        rebuild();
    screen_tick(now);
    if (presented_)
        present(now);
    light(now);
    counts(now);
    if (exit_ < 0 && !gate_ && !view_.park) {
        if (shown_ && light_ok_ && scan_.any() && table_done_ && misc_done_) {
            open_gate(now);
        } else if (!scan_.any() && now - t0_ >= kInputWaitMs) {
            printf("pbrec: no presenter: no input\n");
            quit(kExitNoPresenter);
        }
    }
    if (gate_)
        fifo_pump(now);
    confirm_state();
    return exit_ >= 0 ? finish(now) : -1;
}

}
