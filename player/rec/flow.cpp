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
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../core/gesture.h"
#include "../core/log.h"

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

enum Tag { kSig, kPresent, kInput, kFifo, kChild, kSpy, kMisc };

void touch_out(const Event& e)
{
    printf("pbrec: touch %s px %d %d u %d %d hit 0 out 1\n", e.kind == Ev::TouchDown ? "down" : "up", fx_round(e.px_x),
           fx_round(e.px_y), fx_round(e.x), fx_round(e.y));
}

}

Flow::Flow(Fonts& fonts, Presenter& p, const Env& env, const Probe& probe, Runner& runner,
           std::function<int64_t()> now)
    : p_(p), env_(env), probe_(probe), runner_(runner), now_(std::move(now)), run_(runner, now_), page_(fonts),
      in_(KeyUse::Menu), scan_(in_, probe, !env.pick.empty()), beat_(env.dir), light_(probe.backlight)
{
    run_.set_build([this](Row r) {
        const Table& t = view_.table;
        return row_steps(r, env_.abctl, env_.misc, probe_.bb, env_.userdata, hold_b(t), t.bproof && !t.b.successful);
    });
    if (!env_.pick.empty())
        in_.set_touch_out(touch_out);
}

Flow::~Flow()
{
    shut_excl();
    if (fifo_ >= 0)
        ::close(fifo_);
}

void Flow::start()
{
    t0_ = now_();
    for (const std::string& l : env_.log)
        printf("pbrec: %s\n", l.c_str());
    beat(t0_);
    view_.park = env_.park;
    view_.park_line = env_.line;
    view_.slot = boot_slot(slurp(probe_.bootconfig));
    view_.abctl = env_.abctl_ok;
    view_.misc = env_.misc_ok;
    if (!env_.park && env_.userdata_ok && env_.bb_ok) {
        std::string why;
        view_.wipe = wipe_disk_ok(env_.userdata, probe_, why);
        if (!view_.wipe)
            printf("pbrec: no wipe row, %s\n", why.c_str());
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

void Flow::rebuild()
{
    rebuild_wanted_ = false;
    int f = page_.focus();
    bool keep = input_seen_ && !want_focus_ && f >= 0 && f < (int)rows_.ids.size();
    if (keep)
        focus_row_ = rows_.ids[(size_t)f];
    rows_ = make_rows(view_);
    line_ = slot_line(view_);
    int focus = rows_.focus;
    for (size_t i = 0; (want_focus_ || keep) && i < rows_.ids.size(); i++)
        if (rows_.ids[i] == focus_row_)
            focus = (int)i;
    confirm_ = false;
    if (view_.park) {
        page_.working(line_);
    } else {
        page_.menu(line_, rows_.page, focus);
    }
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
    if (exit_ >= 0)
        return;
    exit_ = code;
    if (code != kExitReboot && code != kExitOff)
        run_.stop();
}

int Flow::finish(int64_t now)
{
    if (!run_.idle())
        return -1;
    if ((exit_ == kExitReboot || exit_ == kExitOff) && page_.animating(now))
        return -1;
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
        printf("pbrec: info log %s\n", log_info_on() ? "on" : "off");
    } else if (sig == SIGUSR1) {
        printf("pbrec: frame dump %s\n", dump_frame(p_, env_.dir) ? "written" : "not written");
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
        if (writing_ || exit_ >= 0) {
            printf("pbrec: pick line '%s' dropped\n", printable(l, kLineMax).c_str());
            fifo_q_.pop_front();
            fifo_held_ = fifo_held_ ? fifo_held_ - 1 : 0;
            continue;
        }
        if (!page_.settled(now)) {
            for (; fifo_held_ < fifo_q_.size(); fifo_held_++)
                printf("pbrec: pick line '%s' held until the page settles\n",
                       printable(fifo_q_[fifo_held_], kLineMax).c_str());
            return;
        }
        Row r;
        if (row_named(l, r) && page_.confirm_open()) {
            valid_input();
            printf("pbrec: pick line '%s' closes the open confirm first\n", row_id(r));
            page_.answer(false, now);
            confirm_state();
            return;
        }
        fifo_q_.pop_front();
        fifo_held_ = fifo_held_ ? fifo_held_ - 1 : 0;
        fifo_line(l, now);
    }
}

void Flow::fifo_line(const std::string& l, int64_t now)
{
    valid_input();
    printf("pbrec: pick line '%s'\n", printable(l, kLineMax).c_str());
    Row r;
    RecoveryPage::Act a = RecoveryPage::Act::None;
    if (row_named(l, r)) {
        auto it = std::find(rows_.ids.begin(), rows_.ids.end(), r);
        if (it != rows_.ids.end())
            a = page_.tap_row((int)(it - rows_.ids.begin()), now);
        else
            printf("pbrec: pick line '%s' names no shown row\n", row_id(r));
    } else if (l == "confirm" || l == "cancel") {
        a = page_.answer(l == "confirm", now);
    } else if (l == "up" || l == "down" || l == "select") {
        Ev k = l == "up" ? Ev::VolUp : l == "down" ? Ev::VolDown : Ev::PowerTap;
        a = page_.event({k, now}, now);
    }
    act(a, now);
}

void Flow::valid_input()
{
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
        if (!gate_ || view_.park || exit_ >= 0 || writing_)
            continue;
        if (e.pressed() < quiet_) {
            printf("pbrec: input pressed before the menu was back, dropped\n");
            continue;
        }
        bool valid = e.kind != Ev::TouchDown && e.kind != Ev::TouchMove && e.kind != Ev::TouchUp;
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
            valid_input();
        act(page_.event(e, now), now);
    }
}

void Flow::act(RecoveryPage::Act a, int64_t now)
{
    Row r;
    if (a != RecoveryPage::Act::None && row_of(a, r))
        pick(r, now);
    confirm_state();
}

void Flow::pick(Row r, int64_t now)
{
    if (writing_ || exit_ >= 0)
        return;
    if (stuck() || ((r == Row::Android || r == Row::Wipe) && run_.queued(JobKind::Show))) {
        fail_row(r, "busy", "busy", now);
        return;
    }
    if (rebuild_wanted_) {
        std::vector<Row> ids = make_rows(view_).ids;
        if (std::find(ids.begin(), ids.end(), r) == ids.end()) {
            printf("pbrec: %s is not a row of the newest table, refused\n", row_id(r));
            fail_row(r, "busy", "busy", now);
            return;
        }
        rebuild();
    }
    if (r == Row::Wipe) {
        int fd = -1;
        if (holders_empty(env_.userdata, probe_))
            fd = probe_.open_excl ? probe_.open_excl(env_.userdata.c_str())
                                  : ::open(env_.userdata.c_str(), O_RDONLY | O_EXCL | O_CLOEXEC);
        if (fd < 0) {
            fail_row(r, "busy", "userdata in use", now);
            return;
        }
        excl_ = fd;
    }
    writing_ = true;
    touch_down_ = false;
    if (r == Row::PowerOff) {
        set_state("powering off");
    } else {
        page_.working(row_title(r));
        set_state(std::string("writing ") + row_id(r));
    }
    printf("pbrec: pick %s\n", row_id(r));
    run_.push(Job{JobKind::Row, r, {}, 0});
}

void Flow::confirm_state()
{
    if (writing_ || view_.park || exit_ >= 0)
        return;
    bool open = page_.confirming();
    if (open == confirm_)
        return;
    confirm_ = open;
    int f = page_.focus();
    if (open && f >= 0 && f < (int)rows_.ids.size())
        set_state(std::string("confirm ") + row_id(rows_.ids[f]));
    else
        set_state("menu");
}

void Flow::fail_row(Row r, const std::string& rc, const std::string& why, int64_t now)
{
    writing_ = false;
    quiet_ = now;
    want_focus_ = true;
    focus_row_ = r;
    rebuild();
    page_.toast(std::string(row_title(r)) + " failed", why, now);
    set_state(std::string("failed ") + row_id(r) + " " + rc);
    printf("pbrec: %s failed rc=%s %s\n", row_id(r), rc.c_str(), why.c_str());
}

void Flow::ended(const Ended& e, int64_t now)
{
    if (exit_ >= 0)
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
    }
}

void Flow::row_ended(const Ended& e, int64_t now)
{
    shut_excl();
    Row r = e.job.row;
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
    std::string why = e.timeout     ? "timed out"
                      : e.unstarted ? printable(e.err, 96)
                                    : fail_reason(e.job.steps[e.job.at].tool, e.err);
    std::string rc = e.timeout ? "timeout" : e.unstarted || why == "misc busy" ? "busy" : std::to_string(e.rc);
    fail_row(r, rc, why, now);
    read_misc(now);
    show();
}

void Flow::present(int64_t now)
{
    bool anim = page_.animating(now);
    if ((anim || !shown_) && p_.claim() && anim)
        page_.frame(now, p_);
    PanDone d;
    while (p_.take_done(d)) {
    }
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
        light_.write();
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
    if (!run_.idle() && !run_.live())
        take(now);
    take(in_.deadline());
    take(page_.wake_at(now));
    if (page_.animating(now) || exit_ >= 0 || !fifo_q_.empty() || rebuild_wanted_)
        take(now + 16);
    if (!shown_ || (shown_ && !light_done_))
        take(now + kPollMs);
    if (!gate_ && !view_.park)
        take(t0_ + kInputWaitMs);
    if (misc_.busy() && !misc_stuck_)
        take(misc_at_ + kChildMs);
    if (presented_)
        take(next_counts_);
    return (int)std::clamp<int64_t>(at - now, 0, kBeatMs);
}

int Flow::step(int wait_ms)
{
    int64_t now = now_();
    int t = wait_ms >= 0 ? wait_ms : timeout(now);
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
    if (gate_) {
        for (int fd : in_.fds())
            add(fd, kInput);
        add(fifo_, kFifo);
    }
    std::vector<int> more;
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
        case kPresent: {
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
                in_.drop(fd);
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
        case kMisc: {
            uint64_t x;
            ssize_t r = ::read(fd, &x, sizeof x);
            (void)r;
            break;
        }
        }
    }
    misc_poll(now);
    Ended e;
    while (run_.step(e))
        ended(e, now);
    in_.tick(now, evs);
    events(evs, now);
    return tick(now);
}

int Flow::tick(int64_t now)
{
    if (now >= next_beat_) {
        beat(now);
        if (now - t0_ >= kInputWaitMs)
            scan_.scan();
    }
    if (now - t0_ < kInputWaitMs && now >= next_scan_) {
        scan_.scan();
        next_scan_ = now + 1000;
    }
    Ended e;
    while (run_.step(e))
        ended(e, now);
    if (rebuild_wanted_ && !writing_ && exit_ < 0 && !page_.confirming() && page_.settled(now))
        rebuild();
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
