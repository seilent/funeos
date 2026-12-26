#include "sleeprun.h"

#include <algorithm>
#include <cerrno>
#include <sys/eventfd.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "sd.h"

namespace fd {

namespace {

const char* const kEndNames[] = {"none", "aborted", "rtc", "other", "retry", "key", "jack", "refill", "bt", "bound"};

}

bool read_count(const std::string& path, std::string& out)
{
    out = read_small(path);
    return !out.empty();
}

SleepRun::SleepRun(Sleeper& s, SleepPorts& p, CountRead read) : s_(s), p_(p), read_(std::move(read))
{
    efd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
}

SleepRun::~SleepRun()
{
    stop();
    if (efd_ >= 0 && !detached_)
        ::close(efd_);
}

void SleepRun::stop()
{
    if (job_)
        job_->abort = true;
    if (th_.joinable()) {
        if (job_ && job_->done.load()) {
            th_.join();
        } else {
            th_.detach();
            detached_ = true;
        }
    }
    job_.reset();
    if (stage_ != SleepStage::Idle) {
        if (stage_ == SleepStage::Counting && mode_ == SleepMode::Play)
            s_.log("abort stop 0");
        s_.disarm();
        p_.woke();
        finish();
    }
    bt_release();
}

void SleepRun::bt_release()
{
    if (bt_held_)
        p_.bt_post(false);
    bt_held_ = false;
}

void SleepRun::screen_on()
{
    off_screen_ = false;
    fails_ = 0;
    play_primed_ = false;
    stage_n_ = bt_n_ = 0;
    retry_at_ = 0;
    if (stage_ == SleepStage::Idle)
        bt_release();
}

void SleepRun::reap()
{
    if (th_.joinable() && job_ && job_->done.load()) {
        th_.join();
        if (job_->abort.load())
            job_.reset();
    }
    uint64_t x;
    while (efd_ >= 0 && read(efd_, &x, sizeof x) == (ssize_t)sizeof x) {
    }
}

bool SleepRun::start(int64_t now, int64_t alarm_at, bool flag, SleepMode mode, bool ride)
{
    reap();
    now_ = now;
    if (active() || disabled() || counting() || now < retry_at_)
        return false;
    stage_ = SleepStage::Winding;
    at_ = now;
    alarm_at_ = alarm_at;
    alarm_ = user_ = refill_ = bound_ = 0;
    flag_ = flag;
    reply_ = -1;
    mode_ = mode;
    ride_ = ride;
#ifdef FD_PREFETCH
    pf_from_ = -1;
    pf_done_ = false;
#endif
    sync_due_ = mode_ == SleepMode::Idle || !play_primed_ || p_.dirty();
    if (sync_due_)
        p_.save();
    if (mode_ == SleepMode::Idle)
        p_.hold(true);
    if (mode_ == SleepMode::Play)
        play_primed_ = true;
    posted_ = !ride && !bt_held_ && p_.bt();
    if (posted_)
        p_.bt_post(true);
    log_event("funeos: sleep winding%s%s, alarm in %lld ms\n", mode_ == SleepMode::Play ? " while playing" : "",
              ride ? ", bluetooth up" : "", (long long)(alarm_at < 0 ? -1 : alarm_at - now));
    return true;
}

void SleepRun::bt_suspended(bool ok)
{
    if (stage_ == SleepStage::Winding && posted_)
        reply_ = ok ? 1 : 0;
}

void SleepRun::finish()
{
    if (posted_ && mode_ == SleepMode::Play && reply_ == 1)
        bt_held_ = true;
    else if (posted_)
        p_.bt_post(false);
    if (mode_ == SleepMode::Idle)
        bt_release();
    posted_ = false;
    if (mode_ == SleepMode::Idle)
        p_.hold(false);
    stage_ = SleepStage::Idle;
}

SleepWake SleepRun::abort(const char* stage, int err, bool fail)
{
    if (job_)
        job_->abort = true;
    s_.disarm();
    s_.log(std::string("abort ") + stage + " " + std::to_string(err));
    log_event("funeos: sleep abort %s %d\n", stage, err);
    p_.woke();
    finish();
    std::string st(stage);
    bool bt = st == "uart" || st == "link";
    bt_n_ = bt ? bt_n_ + 1 : 0;
    if (bt_n_ >= kSleepFails)
        retry_at_ = now_ + std::min<int64_t>(60000, int64_t(1000) << std::min(bt_n_ - kSleepFails, 6));
    if (mode_ == SleepMode::Play) {
        bool counts = !bt && st != "input" && st != "key";
        stage_n_ += counts;
        if (counts && stage_n_ >= 3)
            retry_at_ = now_ + std::min<int64_t>(60000, int64_t(1000) << std::min(stage_n_ - 3, 6));
        return {SleepEnd::Retry, 0, true, bt, st == "key"};
    }
    if (bt)
        return {SleepEnd::Retry, 0, false, true};
    if (fail && ++fails_ >= kSleepFails)
        off_screen_ = true;
    return {SleepEnd::Aborted, 0};
}

const char* SleepRun::moved(const char* stage)
{
    return ride_ && !tty_seen_.empty() && s_.tty_count() != tty_seen_ ? "uart" : stage;
}

const char* SleepRun::mem_why(int err)
{
    WakeIrq irq = err == EBUSY ? s_.wake_irq() : WakeIrq::None;
    return irq == WakeIrq::Bt      ? "uart"
           : irq == WakeIrq::Rtc   ? "rtc"
           : irq == WakeIrq::Key   ? "key"
           : irq == WakeIrq::Other ? "other"
                                   : moved("mem");
}

SleepEnd SleepRun::woke_end(bool jack, int64_t j0)
{
    bool play = mode_ == SleepMode::Play;
    int64_t at = s_.epoch();
    SleepEnd timed = !play                       ? (alarm_ > 0 && at >= alarm_ ? SleepEnd::Rtc : SleepEnd::Other)
                     : user_ > 0 && at >= user_   ? SleepEnd::Rtc
                     : at >= refill_              ? SleepEnd::Refill
                     : bound_ > 0 && at >= bound_ ? SleepEnd::Bound
                                                  : SleepEnd::Other;
    WakeIrq irq = s_.wake_irq();
    if (irq == WakeIrq::Key)
        return SleepEnd::Key;
    bool key = p_.input_pending(), codec = !key && (play || timed != SleepEnd::Rtc) && jack_woke(j0);
    if (irq == WakeIrq::None && !play)
        return codec ? SleepEnd::Jack : timed;
    if (key || jack || codec)
        return play ? (key ? SleepEnd::Key : SleepEnd::Jack) : codec ? SleepEnd::Jack : SleepEnd::Other;
    return irq == WakeIrq::Bt ? SleepEnd::Bt : irq == WakeIrq::Other ? SleepEnd::Other : timed;
}

SleepWake SleepRun::enter(int64_t now, const std::string& count)
{
    if (p_.input_pending())
        return abort("input", 0, false);
    if (ride_ && p_.link_pending())
        return abort("link", 0, false);
    int e = s_.disarm();
    if (e)
        return abort("alarm", e, false);
    if (alarm_at_ >= 0) {
        int64_t wall = s_.epoch();
        if (wall < 0)
            return abort("alarm", EIO, false);
        alarm_ = wall + std::max<int64_t>(1, (alarm_at_ - now + 999) / 1000);
        e = s_.arm(alarm_);
        if (e)
            return abort("alarm", e, false);
    }
    SleepIo& io = s_.io();
    p_.heartbeat();
    io.sync();
    s_.log("enter boot " + std::to_string(io.boot_ms()) + " alarm " + std::to_string(alarm_) + " battery " +
           std::to_string(p_.battery()) + " flag " + (flag_ ? "1" : "0"));
    e = s_.write_count(count);
    if (e)
        return abort(moved("count"), e, false);
    int64_t b0 = io.boot_ms(), m0 = io.mono_ms(), j0 = s_.jack_wakes();
    s_.mark_rtc();
    e = s_.enter();
    int64_t b1 = io.boot_ms(), m1 = io.mono_ms();
    p_.heartbeat();
    p_.resumed();
    if (e) {
        if (e == EINVAL || e == ENOENT)
            off_boot_ = true;
        return abort(mem_why(e), e, true);
    }
    int64_t slept = std::max<int64_t>(0, (b1 - b0) - (m1 - m0));
    SleepEnd end = woke_end(p_.woke(), j0);
    const char* cls = kEndNames[int(end)];
    s_.disarm();
    s_.log("wake slept " + std::to_string(slept) + " cause " + cls);
    log_event("funeos: sleep %lld ms, wake %s\n", (long long)slept, cls);
    s_.returned();
    fails_ = bt_n_ = 0;
    retry_at_ = 0;
    finish();
    return {end, slept};
}

SleepWake SleepRun::prime(int64_t now)
{
    if (p_.input_pending())
        return abort("input", 0, false);
    if (ride_ && p_.link_pending())
        return abort("link", 0, false);
    int e = s_.disarm();
    if (e)
        return abort("alarm", e, false);
    int64_t wall = s_.epoch();
    if (wall < 0)
        return abort("alarm", EIO, false);
    int64_t left = (p_.lpa_remaining_ms() - int64_t(board::kLpaWakeMarginMs)) / 1000;
    if (left < 1)
        return abort("refill", 0, false);
    refill_ = wall + left;
    user_ = alarm_at_ >= 0 ? wall + std::max<int64_t>(1, (alarm_at_ - now + 999) / 1000) : 0;
    int64_t next = ride_ ? p_.lpa_bound_ms() : -1;
    bound_ = next >= 0 ? wall + std::max<int64_t>(1, (next + 999) / 1000) + kSleepBoundMarginS : 0;
    if (bound_ >= refill_)
        bound_ = 0;
    alarm_ = user_ ? std::min(user_, refill_) : refill_;
    if (bound_)
        alarm_ = std::min(alarm_, bound_);
    e = s_.arm(alarm_);
    if (e)
        return abort("alarm", e, false);
    SleepIo& io = s_.io();
    p_.heartbeat();
    if (sync_due_)
        io.sync();
    s_.log("enter play boot " + std::to_string(io.boot_ms()) + " alarm " + std::to_string(user_) + " refill " +
           std::to_string(refill_) + " bound " + std::to_string(bound_) + " battery " + std::to_string(p_.battery()) +
           " flag " + (flag_ ? "1" : "0") + " rtc " + std::to_string(wall));
    window_ = io.mono_ms();
    count_job(now);
    return {};
}

SleepWake SleepRun::enter_play(const std::string& count)
{
    if (p_.input_pending())
        return abort("input", 0, false);
    if (ride_ && p_.link_pending())
        return abort("link", 0, false);
    if (!p_.lpa_ready())
        return abort("lpa", 0, false);
    SleepIo& io = s_.io();
    int e = s_.write_count(count);
    if (e)
        return abort(moved("count"), e, false);
    int64_t armed = s_.armed();
    if (armed < 0 || armed <= s_.epoch())
        return abort("alarm", 0, false);
    int64_t b0 = io.boot_ms(), m0 = io.mono_ms(), j0 = s_.jack_wakes();
    int64_t window = m0 - window_;
    s_.mark_rtc();
    e = s_.enter();
    int64_t b1 = io.boot_ms(), m1 = io.mono_ms();
    p_.heartbeat();
    p_.resumed();
    if (e) {
        if (e == EINVAL || e == ENOENT)
            off_boot_ = true;
        return abort(mem_why(e), e, false);
    }
    int64_t slept = std::max<int64_t>(0, (b1 - b0) - (m1 - m0));
    int64_t at = s_.epoch();
    SleepEnd end = woke_end(p_.woke(), j0);
    const char* cls = kEndNames[int(end)];
    s_.disarm();
    std::string note = p_.lpa_note();
    s_.log("wake play slept " + std::to_string(slept) + " cause " + cls + " window " + std::to_string(window) +
           (note.empty() ? "" : " " + note) + " rtc " + std::to_string(at));
    log_event("funeos: sleep %lld ms while playing, wake %s, window %lld ms\n", (long long)slept, cls, (long long)window);
    s_.returned();
    fails_ = stage_n_ = bt_n_ = 0;
    retry_at_ = 0;
    finish();
    return {end, slept, true};
}

void SleepRun::count_job(int64_t now)
{
    auto job = std::make_shared<Job>();
    std::string path = s_.paths().count;
    CountRead rd = read_;
    int efd = efd_;
    tty_seen_ = ride_ ? s_.tty_count() : "";
    job_ = job;
    th_ = std::thread([job, path, rd, efd] {
        std::string v;
        bool ok = rd(path, v);
        job->value = v;
        job->ok = ok;
        job->done.store(true);
        if (!job->abort.load()) {
            uint64_t one = 1;
            ssize_t n = write(efd, &one, sizeof one);
            (void)n;
        }
    });
    stage_ = SleepStage::Counting;
    at_ = now;
}

#ifdef FD_PREFETCH
bool SleepRun::wait_prefetch(int64_t now)
{
    if (pf_done_)
        return false;
    if (pf_from_ < 0) {
        if (!p_.prefetching()) {
            pf_done_ = true;
            return false;
        }
        pf_from_ = now;
    }
    if (p_.prefetching() && now - pf_from_ < kSleepPrefetchMs)
        return true;
    s_.log("wait prefetch " + std::to_string(now - pf_from_));
    log_event("funeos: sleep wait prefetch %lld ms\n", (long long)(now - pf_from_));
    at_ = now;
    pf_done_ = true;
    return false;
}
#endif

SleepWake SleepRun::tick(int64_t now, SleepBlock gate)
{
    reap();
    now_ = now;
    if (stage_ == SleepStage::Idle)
        return {};
    if (gate != SleepBlock::None) {
        const char* st = gate == SleepBlock::Link        ? "link"
                         : gate == SleepBlock::Input     ? "input"
                         : stage_ == SleepStage::Winding ? "wind"
                                                         : "count";
        return abort(st, 0, false);
    }
    if (stage_ == SleepStage::Winding) {
        if (posted_ && reply_ == 0)
            return abort("bt", EBUSY, false);
#ifdef FD_PREFETCH
        if (mode_ == SleepMode::Play && wait_prefetch(now))
            return {};
#endif
        if (mode_ == SleepMode::Play && (!posted_ || reply_ == 1) && p_.lpa_ready()) {
            if (th_.joinable())
                return abort("count", EBUSY, false);
            return prime(now);
        }
        if (mode_ == SleepMode::Idle && (!posted_ || reply_ == 1) && !p_.sink_open() && !p_.rest_going()) {
            if (th_.joinable())
                return abort("count", EBUSY, false);
            count_job(now);
            return {};
        }
        if (now - at_ >= kSleepWindMs)
            return abort("wind", ETIMEDOUT, false);
        return {};
    }
    if (job_ && job_->done.load() && !job_->abort.load()) {
        if (th_.joinable())
            th_.join();
        std::shared_ptr<Job> job = std::move(job_);
        if (!job->ok)
            return abort(moved("count"), EIO, true);
        return mode_ == SleepMode::Play ? enter_play(job->value) : enter(now, job->value);
    }
    if (now - at_ >= kSleepCountMs)
        return abort(moved("count"), ETIMEDOUT, true);
    return {};
}

}
