#include "sleeprun.h"

#include <algorithm>
#include <cerrno>
#include <sys/eventfd.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/log.h"
#include "sd.h"

namespace fd {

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
        s_.disarm();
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
    stage_n_ = 0;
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

bool SleepRun::start(int64_t now, int64_t alarm_at, bool flag, SleepMode mode)
{
    reap();
    now_ = now;
    if (active() || disabled() || counting() || (mode == SleepMode::Play && now < retry_at_))
        return false;
    stage_ = SleepStage::Winding;
    at_ = now;
    alarm_at_ = alarm_at;
    alarm_ = user_ = refill_ = 0;
    flag_ = flag;
    reply_ = -1;
    mode_ = mode;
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
    posted_ = !bt_held_ && p_.bt();
    if (posted_)
        p_.bt_post(true);
    log_info("funeos: sleep winding%s, alarm in %lld ms\n", mode_ == SleepMode::Play ? " while playing" : "",
             (long long)(alarm_at < 0 ? -1 : alarm_at - now));
    return true;
}

void SleepRun::bt_suspended(bool ok)
{
    if (stage_ == SleepStage::Winding && posted_)
        reply_ = ok ? 1 : 0;
}

void SleepRun::finish()
{
    p_.woke();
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
    log_info("funeos: sleep abort %s %d\n", stage, err);
    finish();
    if (mode_ == SleepMode::Play) {
        bool counts = std::string(stage) != "input";
        stage_n_ += counts;
        if (counts && stage_n_ >= 3)
            retry_at_ = now_ + std::min<int64_t>(60000, int64_t(1000) << std::min(stage_n_ - 3, 6));
        return {SleepEnd::Retry, 0, true};
    }
    if (fail && ++fails_ >= kSleepFails)
        off_screen_ = true;
    return {SleepEnd::Aborted, 0};
}

SleepWake SleepRun::enter(int64_t now, const std::string& count)
{
    if (p_.input_pending())
        return abort("input", 0, false);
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
        return abort("count", e, false);
    int64_t b0 = io.boot_ms(), m0 = io.mono_ms();
    e = s_.enter();
    int64_t b1 = io.boot_ms(), m1 = io.mono_ms();
    p_.heartbeat();
    if (e) {
        if (e == EINVAL || e == ENOENT)
            off_boot_ = true;
        return abort("mem", e, true);
    }
    int64_t slept = std::max<int64_t>(0, (b1 - b0) - (m1 - m0));
    SleepCause c = s_.cause(alarm_);
    s_.disarm();
    s_.log("wake slept " + std::to_string(slept) + " cause " + (c == SleepCause::Rtc ? "rtc" : "other"));
    log_info("funeos: sleep %lld ms, wake %s\n", (long long)slept, c == SleepCause::Rtc ? "rtc" : "other");
    s_.returned();
    fails_ = 0;
    finish();
    return {c == SleepCause::Rtc ? SleepEnd::Rtc : SleepEnd::Other, slept};
}

SleepWake SleepRun::prime(int64_t now)
{
    if (p_.input_pending())
        return abort("input", 0, false);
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
    alarm_ = user_ ? std::min(user_, refill_) : refill_;
    e = s_.arm(alarm_);
    if (e)
        return abort("alarm", e, false);
    SleepIo& io = s_.io();
    p_.heartbeat();
    if (sync_due_)
        io.sync();
    s_.log("enter play boot " + std::to_string(io.boot_ms()) + " alarm " + std::to_string(user_) + " refill " +
           std::to_string(refill_) + " battery " + std::to_string(p_.battery()) + " flag " + (flag_ ? "1" : "0") +
           " rtc " + std::to_string(wall));
    window_ = io.mono_ms();
    count_job(now);
    return {};
}

SleepWake SleepRun::enter_play(const std::string& count)
{
    if (p_.input_pending())
        return abort("input", 0, false);
    if (!p_.lpa_ready())
        return abort("lpa", 0, false);
    SleepIo& io = s_.io();
    int e = s_.write_count(count);
    if (e)
        return abort("count", e, false);
    int64_t b0 = io.boot_ms(), m0 = io.mono_ms();
    int64_t window = m0 - window_;
    e = s_.enter();
    int64_t b1 = io.boot_ms(), m1 = io.mono_ms();
    p_.heartbeat();
    if (e) {
        if (e == EINVAL || e == ENOENT)
            off_boot_ = true;
        return abort("mem", e, false);
    }
    int64_t slept = std::max<int64_t>(0, (b1 - b0) - (m1 - m0));
    int64_t at = s_.epoch();
    SleepEnd end = p_.input_pending()                  ? SleepEnd::Key
                   : p_.jack_pending()                 ? SleepEnd::Jack
                   : user_ > 0 && at >= user_          ? SleepEnd::Rtc
                   : at >= refill_                     ? SleepEnd::Refill
                                                       : SleepEnd::Other;
    static const char* const names[] = {"none", "aborted", "rtc", "other", "retry", "key", "jack", "refill"};
    const char* cls = names[int(end)];
    s_.disarm();
    std::string note = p_.lpa_note();
    s_.log("wake play slept " + std::to_string(slept) + " cause " + cls + " window " + std::to_string(window) +
           (note.empty() ? "" : " " + note) + " rtc " + std::to_string(at));
    log_info("funeos: sleep %lld ms while playing, wake %s, window %lld ms\n", (long long)slept, cls, (long long)window);
    s_.returned();
    fails_ = 0;
    stage_n_ = 0;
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
    log_info("funeos: sleep wait prefetch %lld ms\n", (long long)(now - pf_from_));
    at_ = now;
    pf_done_ = true;
    return false;
}
#endif

SleepWake SleepRun::tick(int64_t now, bool gate_ok)
{
    reap();
    now_ = now;
    if (stage_ == SleepStage::Idle)
        return {};
    if (!gate_ok)
        return abort(stage_ == SleepStage::Winding ? "wind" : "count", 0, false);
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
        if (mode_ == SleepMode::Idle && (!posted_ || reply_ == 1) && !p_.sink_open()) {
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
            return abort("count", EIO, true);
        return mode_ == SleepMode::Play ? enter_play(job->value) : enter(now, job->value);
    }
    if (now - at_ >= kSleepCountMs)
        return abort("count", ETIMEDOUT, true);
    return {};
}

}
