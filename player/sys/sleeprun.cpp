#include "sleeprun.h"

#include <algorithm>
#include <cerrno>
#include <sys/eventfd.h>
#include <unistd.h>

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
}

void SleepRun::screen_on()
{
    off_screen_ = false;
    fails_ = 0;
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

bool SleepRun::start(int64_t now, int64_t alarm_at, bool flag)
{
    reap();
    if (active() || disabled() || counting())
        return false;
    stage_ = SleepStage::Winding;
    at_ = now;
    alarm_at_ = alarm_at;
    alarm_ = 0;
    flag_ = flag;
    reply_ = -1;
    p_.save();
    p_.hold(true);
    posted_ = p_.bt();
    if (posted_)
        p_.bt_post(true);
    log_info("funeos: sleep winding, alarm in %lld ms\n", (long long)(alarm_at < 0 ? -1 : alarm_at - now));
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
    if (posted_)
        p_.bt_post(false);
    posted_ = false;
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

SleepWake SleepRun::tick(int64_t now, bool gate_ok)
{
    reap();
    if (stage_ == SleepStage::Idle)
        return {};
    if (!gate_ok)
        return abort(stage_ == SleepStage::Winding ? "wind" : "count", 0, false);
    if (stage_ == SleepStage::Winding) {
        if (posted_ && reply_ == 0)
            return abort("bt", EBUSY, false);
        if ((!posted_ || reply_ == 1) && !p_.sink_open()) {
            if (th_.joinable())
                return abort("count", EBUSY, false);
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
        return enter(now, job->value);
    }
    if (now - at_ >= kSleepCountMs)
        return abort("count", ETIMEDOUT, true);
    return {};
}

}
