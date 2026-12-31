#include "pipesink.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "../../board/board.h"
#include "eq.h"
#include "ratestage.h"
#include "thread.h"

namespace fa {

namespace {

constexpr uint32_t kStep = 1024;
constexpr uint32_t kOutCap = kStep * 6 + 64;
constexpr int kPushMs = 1000;
constexpr int kGainRampMs = 300;

int64_t now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return int64_t(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

void close_target(PipeTarget& t)
{
    if (t.pcm >= 0)
        ::close(t.pcm);
    if (t.ctl >= 0)
        ::close(t.ctl);
    t = PipeTarget{};
}

}

size_t PipeSink::reserve()
{
    if (ready_.load())
        return 0;
    if (!q27_) {
        q27_ = new int32_t[kMaxBlock * 2];
        res_ = new int32_t[kOutCap * 2];
        bytes_ = new uint8_t[kOutCap * 8];
        eq_ = new Eq();
    }
    rs_.alloc();
    const char* what = nullptr;
    size_t size = 0, n = 0;
    bool null = !rs_.coef() || !rs_.buf();
    if (int e = lock_parts(what, size, n); e && (required_ || null)) {
        fprintf(stderr, "funeos: engine lock %s %zu KiB: %s, the pipe is not used\n", what, size >> 10, strerror(e));
        return 0;
    }
    ready_.store(true, std::memory_order_release);
    return n;
}

int PipeSink::lock(bool, const char*& what, size_t& size)
{
    size_t n = 0;
    return ready_.load() ? lock_parts(what, size, n) : 0;
}

int PipeSink::lock_parts(const char*& what, size_t& size, size_t& bytes)
{
    struct Part {
        const char* what;
        const void* p;
        size_t n;
    } parts[] = {
        {"pipe q27", q27_, kMaxBlock * 2 * sizeof(int32_t)},
        {"pipe out", res_, kOutCap * 2 * sizeof(int32_t)},
        {"pipe bytes", bytes_, kOutCap * 8},
        {"pipe eq", eq_, sizeof *eq_},
        {"pipe resampler", rs_.coef(), rs_.coef_bytes()},
        {"pipe resampler", rs_.buf(), rs_.buf_bytes()},
    };
    int err = 0;
    for (const Part& t : parts) {
        if (t.p && mlock(t.p, t.n) == 0) {
            bytes += t.n;
        } else if (!err) {
            err = t.p ? errno : ENOMEM;
            what = t.what;
            size = t.n;
        }
    }
    return err;
}

PipeSink::~PipeSink()
{
    close_target(cur_);
    if (seq_.load() != applied_)
        close_target(next_);
    delete[] q27_;
    delete[] res_;
    delete[] bytes_;
    delete eq_;
}

void PipeSink::attach(const PipeTarget& t)
{
    if (t.pcm >= 0)
        fcntl(t.pcm, F_SETFL, fcntl(t.pcm, F_GETFL) | O_NONBLOCK);
    if (t.ctl >= 0)
        fcntl(t.ctl, F_SETFL, fcntl(t.ctl, F_GETFL) | O_NONBLOCK);
    std::lock_guard<std::mutex> l(mu_);
    if (seq_.load() != applied_)
        close_target(next_);
    next_ = t;
    attached_ = t.pcm >= 0;
    seq_.fetch_add(1, std::memory_order_release);
    if (!used_)
        apply();
}

void PipeSink::detach()
{
    attach(PipeTarget{});
}

void PipeSink::take()
{
    if (seq_.load(std::memory_order_acquire) == applied_ || !mu_.try_lock())
        return;
    if (seq_.load() != applied_)
        apply();
    mu_.unlock();
}

void PipeSink::use(bool on)
{
    while (!mu_.try_lock())
        sleep_us(200);
    used_ = on;
    if (seq_.load() != applied_)
        apply();
    mu_.unlock();
}

void PipeSink::apply()
{
    if (open_ && cur_.pcm >= 0) {
        held_ = pipe_delay();
        holding_ = true;
    }
    close_target(cur_);
    uint32_t was = cur_.rate;
    cur_ = next_;
    next_ = PipeTarget{};
    applied_ = seq_.load();
    lost_ = false;
    lost_said_ = false;
    if (cur_.pcm >= 0) {
        gain_now_ = 0;
        holding_ = false;
        unsent_ = 0;
        bound_ = false;
        reset_eq();
    }
    if (open_ && cur_.pcm >= 0 && cur_.rate != was)
        rs_.setup(in_.rate, cur_.rate);
}

void PipeSink::command(const char* c)
{
    if (cur_.ctl < 0)
        return;
    char buf[64];
    while (::recv(cur_.ctl, buf, sizeof buf, MSG_DONTWAIT) > 0) {
    }
    ::send(cur_.ctl, c, strlen(c), MSG_DONTWAIT | MSG_NOSIGNAL);
}

bool PipeSink::open(const PcmFormat& in, SinkInfo& info, const SinkRequest&)
{
    use(true);
    if (start(in, info))
        return true;
    use(false);
    return false;
}

bool PipeSink::start(const PcmFormat& in, SinkInfo& info)
{
    open_refused_ = false;
    if (cur_.pcm < 0 || !cur_.rate)
        return false;
    if (uint64_t(cur_.rate) * kStep > uint64_t(in.rate) * (kOutCap - 64) || !rs_.setup(in.rate, cur_.rate)) {
        open_refused_ = true;
        return false;
    }
    in_ = in;
    info.format = OutFormat::S24;
    info.channels = 2;
    info.period = kStep;
    info.buffer = kStep * 4;
    tpdf_.s = kPipeSeed;
    gain_now_ = std::min(gain_now_, gain_target());
    open_ = true;
    drained_ = false;
    bound_ = false;
    command("Resume");
    return true;
}

uint32_t PipeSink::link() const { return cur_.rate; }

bool PipeSink::fading() const { return open_ && eq_->left; }

void PipeSink::reset_eq()
{
    if (!eq_)
        return;
    eq_reset(eq_->st);
    eq_->left = 0;
    eq_->ran = false;
}

void PipeSink::set_eq(const EqRateRow* row, bool fade)
{
    Eq& e = *eq_;
    bool same = (row ? row->count : 0) == e.row.count;
    if (same && row)
        same = row->rate == e.row.rate && row->preamp_q == e.row.preamp_q;
    for (uint32_t b = 0; same && b < e.row.count; b++) {
        const BiquadQ &x = row->bq[b], &y = e.row.bq[b];
        same = x.slot == y.slot && x.shift == y.shift && x.delta == y.delta;
        for (int k = 0; same && k < 5; k++)
            same = x.k[k] == y.k[k];
    }
    if (same)
        return;
    uint32_t kept = 0;
    for (uint32_t b = 0; b < e.row.count; b++)
        kept |= 1u << e.row.bq[b].slot;
    e.left = 0;
    if (fade && e.ran && (kept || row)) {
        e.past = e.row;
        e.past_st = e.st;
        if (e.past.rate != cur_.rate)
            e.past.count = 0;
        e.left = e.len = std::min(kFadeMax, cur_.rate / 100);
    }
    e.row = row ? *row : EqRateRow{};
    for (uint32_t b = 0; b < e.row.count; b++)
        if (!(kept >> e.row.bq[b].slot & 1))
            memset(e.st.s[e.row.bq[b].slot], 0, sizeof e.st.s[0]);
}

void PipeSink::prime_eq(const void* data, uint32_t frames)
{
    const int32_t* s = static_cast<const int32_t*>(data);
    for (uint32_t n; frames; frames -= n, s += size_t(n) * 2) {
        n = std::min(frames, kStep);
        for (uint32_t i = 0; i < n * 2; i++)
            q27_[i] = s[i] * 16;
        run_eq(rs_.run(q27_, n, res_, kOutCap));
    }
}

void PipeSink::run_eq(uint32_t frames)
{
    Eq& e = *eq_;
    uint32_t n = std::min(frames, e.left);
    if (n)
        memcpy(e.buf, res_, size_t(n) * 2 * sizeof(int32_t));
    if (n && e.past.count)
        eq_run(e.past, e.past_st, nullptr, e.buf, n, 2, e.past.preamp_q);
    if (e.row.count && e.row.rate == cur_.rate)
        eq_run(e.row, e.st, nullptr, res_, frames, 2, e.row.preamp_q);
    if (n) {
        uint32_t step = (1u << 30) / e.len, k = (e.len - e.left) * step;
        for (uint32_t i = 0; i < n * 2; i++) {
            int64_t q = k >> 15, w = (q * q >> 15) * (3 * 32768 - 2 * q) >> 15;
            res_[i] = e.buf[i] + int32_t((int64_t(res_[i]) - e.buf[i]) * w >> 15);
            k += i & 1 ? step : 0;
        }
        e.left -= n;
    }
    e.ran = true;
}

Tpdf* PipeSink::dither(int32_t gain, uint32_t frames)
{
    if (!gain)
        return nullptr;
    if (cur_.format != PipeFormat::S16 || rs_.active() || gain != (1 << 29))
        return &tpdf_;
    int32_t low = 0;
    for (uint32_t i = 0; i < frames * 2; i++)
        low |= res_[i];
    return low & 0xfff ? &tpdf_ : nullptr;
}

uint32_t PipeSink::convert(const int32_t* q27, uint32_t frames, PipeFormat f, int32_t gain, uint8_t* out,
                           Tpdf* dither)
{
    OutFormat o = f == PipeFormat::S16 ? OutFormat::S16 : f == PipeFormat::S24_4 ? OutFormat::S24 : OutFormat::S32;
    return q27_out(q27, frames, o, gain, out, dither);
}

bool PipeSink::push(const uint8_t* p, size_t n)
{
    int64_t until = now_ms() + kPushMs;
    while (n) {
        ssize_t w = ::write(cur_.pcm, p, n);
        if (w > 0) {
            p += w;
            n -= size_t(w);
            sent_ += uint64_t(w) / frame_bytes(cur_.format);
            continue;
        }
        if (w < 0 && errno != EAGAIN && errno != EINTR) {
            gone_ = gone_ || seq_.load() == applied_;
            lost_ = true;
            left_ = n;
            return false;
        }
        if (seq_.load() != applied_) {
            sleep_us(200);
            left_ = n;
            return false;
        }
        int64_t left = until - now_ms();
        if (left <= 0) {
            xruns_++;
            left_ = n;
            return false;
        }
        pollfd q{cur_.pcm, POLLOUT, 0};
        poll(&q, 1, int(left < 100 ? left : 100));
    }
    return true;
}

bool PipeSink::retune(const PcmFormat& in, SinkInfo& info)
{
    take();
    if (!open_ || cur_.pcm < 0 || lost_.load() ||
        uint64_t(cur_.rate) * kStep > uint64_t(in.rate) * (kOutCap - 64))
        return false;
    pipe_delay();
    if (bound_)
        return false;
    uint32_t m = rs_.flush(res_, kOutCap);
    run_eq(m);
    if (m)
        push(bytes_, convert(res_, m, cur_.format, gain_now_, bytes_, dither(gain_now_, m)));
    reset_eq();
    if (!rs_.setup(in.rate, cur_.rate))
        return false;
    bound_ = true;
    bound_at_ = sent_;
    bound_in_ = in_.rate;
    in_ = in;
    info.format = OutFormat::S24;
    info.channels = 2;
    info.period = kStep;
    info.buffer = kStep * 4;
    return true;
}

int32_t PipeSink::gain_target() const { return int32_t(std::min<int64_t>(1 << 29, gain_.load() * makeup_ >> 16)); }

void PipeSink::set_makeup(int half_db)
{
    static_assert(kBassStep == 10 && kBassModes == 2);
    makeup_ = half_db >= 20 ? 207243 : half_db >= 10 ? 116541 : 1 << 16;
    gain_now_ = std::min(gain_now_, gain_target());
}

bool PipeSink::makeup_gain(int32_t& now, int32_t& top) const
{
    now = gain_now_;
    top = gain_target();
    return true;
}

int PipeSink::write(const void* data, uint32_t frames)
{
    take();
    if (!open_ || cur_.pcm < 0 || lost_.load()) {
        if (open_ && cur_.pcm < 0 && holding_)
            held_ += frames;
        if (in_.rate)
            sleep_us(long(uint64_t(frames) * 1000000 / in_.rate));
        return -1;
    }
    uint32_t done = 0;
    dropped_ += unsent_;
    unsent_ = 0;
    int64_t target = gain_target();
    int64_t step = std::max<int64_t>(1, (int64_t(1) << 29) * frames / (int64_t(in_.rate) * kGainRampMs / 1000));
    gain_now_ = int32_t(gain_now_ < target ? std::min(target, gain_now_ + step) : std::max(target, gain_now_ - step));
    int32_t gain = gain_now_;
    while (done < frames) {
        uint32_t n = frames - done < kStep ? frames - done : kStep;
        const int32_t* s = static_cast<const int32_t*>(data) + size_t(done) * 2;
        for (uint32_t i = 0; i < n * 2; i++)
            q27_[i] = s[i] * 16;
        uint32_t at = 0;
        while (at < n) {
            uint32_t used = 0;
            uint32_t m = rs_.run(q27_ + size_t(at) * 2, n - at, res_, kOutCap, &used);
            at += used;
            run_eq(m);
            if (m && !push(bytes_, convert(res_, m, cur_.format, gain, bytes_, dither(gain, m)))) {
                uint64_t out = left_ / frame_bytes(cur_.format);
                unsent_ = uint32_t(out * in_.rate / cur_.rate) + (frames - done - at);
                return -1;
            }
            if (!used && !m)
                break;
        }
        done += n;
    }
    frames_.fetch_add(frames, std::memory_order_relaxed);
    return int(frames);
}

bool PipeSink::position(uint32_t& delay, timespec& ts)
{
    take();
    ts = timespec{};
    if (open_ && cur_.pcm < 0 && holding_) {
        delay = held_;
        return true;
    }
    if (!open_ || cur_.pcm < 0)
        return false;
    delay = pipe_delay();
    return true;
}

bool PipeSink::pipe_queued(int& n)
{
    if (ioctl(cur_.pcm, FIONREAD, &n) == 0)
        return true;
    int err = errno;
    n = 0;
    gone_ = gone_ || seq_.load() == applied_;
    lost_ = true;
    if (!lost_said_)
        fprintf(stderr, "funeos: pipe FIONREAD: %s, the pipe is lost\n", strerror(err));
    lost_said_ = true;
    return false;
}

uint32_t PipeSink::pipe_delay()
{
    int queued = 0;
    pipe_queued(queued);
    uint64_t out = uint64_t(queued) / frame_bytes(cur_.format) + uint64_t(pcm_delay_.load()) * cur_.rate / 10000;
    uint64_t after = sent_ > bound_at_ ? sent_ - bound_at_ : 0;
    if (bound_ && out <= after)
        bound_ = false;
    uint64_t before = bound_ ? out - after : 0;
    return uint32_t((before * bound_in_ + (out - before) * in_.rate) / cur_.rate) + rs_.buffered() + unsent_;
}

bool PipeSink::flush()
{
    command("Drop");
    command("Resume");
    rs_.reset();
    reset_eq();
    unsent_ = 0;
    bound_ = false;
    return true;
}

void PipeSink::drain()
{
    if (open_ && cur_.pcm >= 0 && !lost_.load()) {
        uint32_t m = rs_.flush(res_, kOutCap);
        run_eq(m);
        if (m)
            push(bytes_, convert(res_, m, cur_.format, gain_now_, bytes_, dither(gain_now_, m)));
    }
    int64_t until = now_ms() + 3000;
    int queued = 1;
    while (cur_.pcm >= 0 && seq_.load() == applied_ && now_ms() < until && pipe_queued(queued) && queued > 0)
        sleep_us(10000);
    drained_ = true;
}

void PipeSink::close()
{
    if (open_ && !drained_) {
        command("Drop");
        command("Pause");
    }
    open_ = false;
    drained_ = false;
    holding_ = false;
    gone_ = false;
    unsent_ = 0;
    rs_.reset();
    reset_eq();
    use(false);
}

bool RouteSink::open(const PcmFormat& in, SinkInfo& info, const SinkRequest& req)
{
    cur_ = want_alt_.load() ? b_ : a_;
    return cur_->open(in, info, req);
}

bool RouteSink::prepare() { return cur_->prepare(); }

int RouteSink::write(const void* data, uint32_t frames) { return cur_->write(data, frames); }

bool RouteSink::position(uint32_t& delay, timespec& ts) { return cur_->position(delay, ts); }

bool RouteSink::flush() { return cur_->flush(); }

void RouteSink::stop() { cur_->stop(); }

void RouteSink::drain() { cur_->drain(); }

void RouteSink::close() { cur_->close(); }

uint32_t RouteSink::xruns() const { return a_->xruns() + b_->xruns(); }

bool RouteSink::stalled() const { return cur_->stalled(); }

bool RouteSink::retune(const PcmFormat& in, SinkInfo& info) { return cur_->retune(in, info); }

namespace {

int64_t now_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return int64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
}

}

bool NullSink::open(const PcmFormat& in, SinkInfo& info, const SinkRequest& req)
{
    SinkGeometry g =
        *fd::board::kPcmName ? SinkGeometry{kNamedPeriod, kNamedPeriods} : sink_geometry(in.rate, req, 0, 0, 0, 0);
    info.format = OutFormat::S32;
    info.channels = 2;
    info.period = g.period;
    info.buffer = buffer_ = g.period * g.count;
    rate_ = in.rate;
    t0_ = now_ns();
    written_ = base_ = 0;
    return true;
}

uint64_t NullSink::played(int64_t now) const
{
    uint64_t p = base_ + uint64_t(now - t0_) * rate_.load() / 1000000000;
    return std::min(p, written_);
}

int NullSink::write(const void* data, uint32_t frames)
{
    if (frames > buffer_) {
        const int32_t* s = static_cast<const int32_t*>(data);
        uint32_t done = 0;
        while (done < frames) {
            uint32_t n = std::min(buffer_, frames - done);
            write(s + size_t(done) * 2, n);
            done += n;
        }
        return int(frames);
    }
    for (int64_t at = now_ns(); written_ + frames > played(at) + buffer_; at = now_ns())
        nap(written_ + frames - buffer_ - played(at));
    int64_t now = now_ns();
    uint64_t p = played(now);
    if (written_ == p) {
        t0_ = now;
        base_ = p;
    } else if (now - t0_ >= 1000000000 && rate_.load()) {
        t0_ += int64_t((p - base_) * 1000000000 / rate_.load());
        base_ = p;
    }
    const int32_t* s = static_cast<const int32_t*>(data);
    int32_t peak = 0;
    for (uint32_t i = 0; i < frames * 2; i++) {
        int32_t v = s[i] == INT32_MIN ? INT32_MAX : s[i] < 0 ? -s[i] : s[i];
        peak = std::max(peak, v);
    }
    if (peak > peak_.load())
        peak_ = peak;
    written_ += frames;
    frames_ += frames;
    return int(frames);
}

bool NullSink::position(uint32_t& delay, timespec& ts)
{
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t now = int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
    delay = uint32_t(written_ - played(now));
    return true;
}

bool NullSink::flush()
{
    written_ = played(now_ns());
    return true;
}

void NullSink::drain()
{
    for (int64_t at = now_ns(); played(at) < written_; at = now_ns())
        nap(written_ - played(at));
}

void NullSink::nap(uint64_t frames)
{
    uint32_t r = rate_.load();
    sleeps_.fetch_add(1, std::memory_order_relaxed);
    sleep_us(r ? long(frames * 1000000 / r + 1) : 1000);
}

}
