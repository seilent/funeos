#include "namedsink.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace fa {

namespace {

void nap_ms(int ms)
{
    timespec s{ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&s, nullptr);
}

int64_t mono_ms()
{
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

}

void NamedSink::set_error(const char* e)
{
    snprintf(error_, sizeof error_, "%s", e);
}

bool NamedSink::setup()
{
    if (ops_->open(&pcm_, name_) != 0 || !pcm_) {
        pcm_ = nullptr;
        set_error("no named pcm");
        return false;
    }
    if (!ops_->ioplug(pcm_)) {
        ops_->close(pcm_);
        pcm_ = nullptr;
        set_error("the named pcm is no ioplug");
        open_refused_ = true;
        return false;
    }
    bool s32 = in_.bits > 16;
    uint32_t rate = in_.rate, period = kNamedPeriod, periods = kNamedPeriods;
    if (ops_->setup(pcm_, s32, 2, &rate, &period, &periods) != 0 || rate != in_.rate || !period || !periods) {
        ops_->close(pcm_);
        pcm_ = nullptr;
        set_error(rate != in_.rate ? "rate refined away" : "no hw params");
        open_refused_ = rate != in_.rate;
        return false;
    }
    info_.format = s32 ? OutFormat::S32 : OutFormat::S16;
    info_.channels = 2;
    info_.period = period;
    info_.buffer = period * periods;
    rate_ = rate;
    return true;
}

bool NamedSink::open(const PcmFormat& in, SinkInfo& info, const SinkRequest&)
{
    close();
    error_[0] = 0;
    broken_ = false;
    reopens_ = 0;
    open_refused_ = false;
    if (in.channels > 2 || (in.pad & kDopFlag)) {
        set_error("channels not supported");
        open_refused_ = true;
        return false;
    }
    in_ = in;
    if (!setup())
        return false;
    info = info_;
    return true;
}

bool NamedSink::reopen()
{
    for (int k = 0; k < kReopens; k++) {
        for (int waited = 0; waited < reopen_ms_; waited += 10) {
            if (quitting())
                return false;
            nap_ms(10);
        }
        if (pcm_) {
            ops_->close(pcm_);
            pcm_ = nullptr;
        }
        reopens_++;
        if (setup() && ops_->prepare(pcm_) == 0) {
            fprintf(stderr, "funeos: %s reopened (%d of %d)\n", name_, k + 1, kReopens);
            return true;
        }
        fprintf(stderr, "funeos: %s reopen %d of %d failed: %s\n", name_, k + 1, kReopens, error_);
    }
    broken_ = true;
    return false;
}

bool NamedSink::prepare()
{
    return pcm_ && ops_->prepare(pcm_) == 0;
}

int NamedSink::write(const void* data, uint32_t frames)
{
    if (!pcm_ || broken_.load())
        return -1;
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t fb = size_t(info_.channels) * out_bytes(info_.format);
    int wait_ms = int(uint64_t(info_.period) * 1000 / (rate_ ? rate_ : 48000)) + 1;
    uint32_t done = 0;
    int64_t idle = -1;
    bool stalled = false;
    while (done < frames) {
        long r = ops_->writei(pcm_, p + done * fb, frames - done);
        if (r > 0) {
            done += uint32_t(r);
            idle = -1;
            stalled = false;
            continue;
        }
        if (quitting())
            break;
        if (r == -EINTR)
            continue;
        if (r == 0 || r == -EAGAIN) {
            int64_t now = mono_ms();
            if (idle < 0)
                idle = now;
            if (now - idle < stall_ms_) {
                ops_->wait(pcm_, wait_ms);
                continue;
            }
            fprintf(stderr, "funeos: %s took no frame in %d ms\n", name_, stall_ms_);
            if (stalled) {
                broken_ = true;
                return done ? int(done) : -1;
            }
            stalled = true;
        } else {
            if (r == -EPIPE || r == -ESTRPIPE) {
                xruns_++;
                if (ops_->recover(pcm_, int(r)) == 0)
                    continue;
            }
            fprintf(stderr, "funeos: %s write failed: %s\n", name_, strerror(int(-r)));
        }
        idle = -1;
        if (!reopen())
            return done ? int(done) : -1;
    }
    return int(done);
}

bool NamedSink::position(uint32_t& delay, timespec& ts)
{
    if (!pcm_ || broken_.load())
        return false;
    long d = 0;
    if (ops_->delay(pcm_, &d) != 0)
        return false;
    delay = d > 0 ? uint32_t(d) : 0;
    if (ops_->stamp(pcm_, &ts) != 0 || (!ts.tv_sec && !ts.tv_nsec))
        clock_gettime(CLOCK_MONOTONIC, &ts);
    return true;
}

bool NamedSink::flush()
{
    if (!pcm_)
        return true;
    ops_->drop(pcm_);
    ops_->prepare(pcm_);
    return true;
}

void NamedSink::drain()
{
    if (!pcm_ || broken_.load())
        return;
    uint32_t delay = 0;
    timespec ts{};
    if (position(delay, ts) && delay > 0)
        ops_->start(pcm_);
    long period_us = long(1000000.0 * info_.period / (rate_ ? rate_ : 48000));
    long limit_us = long(2000000.0 * info_.buffer / (rate_ ? rate_ : 48000)) + 200000;
    for (long waited = 0; waited < limit_us && !quitting(); waited += period_us / 2 + 1) {
        if (!position(delay, ts) || delay == 0)
            break;
        timespec s{0, (period_us / 2 + 1) * 1000};
        nanosleep(&s, nullptr);
    }
    ops_->drop(pcm_);
}

void NamedSink::close()
{
    if (pcm_) {
        ops_->close(pcm_);
        pcm_ = nullptr;
    }
}

}
