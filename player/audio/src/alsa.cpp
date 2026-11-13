#include "alsa.h"
#include "engine.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <time.h>
#include <tinyalsa/asoundlib.h>
#include <unistd.h>

extern "C" int pcm_state(struct pcm* pcm);

namespace fa {

void AlsaSink::set_error(const char* e)
{
    snprintf(error_, sizeof error_, "%s", e ? e : "");
}

bool AlsaSink::internal_card()
{
    if (!*fd::board::kInternalCardId)
        return false;
    if (internal_ >= 0)
        return internal_ != 0;
    char path[160];
    snprintf(path, sizeof path, "%s/card%u/id", sound_dir_.c_str(), card_);
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    char id[64];
    ssize_t n = ::read(fd, id, sizeof id - 1);
    ::close(fd);
    if (n <= 0)
        return false;
    while (n > 0 && (id[n - 1] == '\n' || id[n - 1] == ' '))
        n--;
    id[n] = 0;
    internal_ = strcmp(id, fd::board::kInternalCardId) == 0;
    return internal_ != 0;
}

uint32_t AlsaSink::down_rate(const PcmFormat& in, uint32_t channels) const
{
    if (!ceil_ || in.rate <= ceil_ || (in.pad & kDopFlag) || channels != 2)
        return 0;
    for (uint32_t s = 1; s <= 2; s++) {
        uint32_t t = in.rate >> s;
        if (t << s != in.rate || t > ceil_)
            continue;
        bool std_rate = false;
        for (uint32_t c : kStdRates)
            std_rate = std_rate || c == t;
        return std_rate && RateStage::fits(in.rate, t) ? t : 0;
    }
    return 0;
}

uint32_t AlsaSink::up_rates(const PcmFormat& in, uint32_t channels, uint32_t* out) const
{
    if ((in.pad & kDopFlag) || channels != 2)
        return 0;
    return fa::up_rates(in.rate, lo_, hi_, RateStage::fits, out);
}

bool AlsaSink::refused(uint32_t rate) const
{
    for (uint32_t i = 0; i < nrefused_; i++)
        if (refused_[i] == rate)
            return true;
    return false;
}

uint32_t AlsaSink::target(const PcmFormat& in, uint32_t channels) const
{
    if (ceil_ && in.rate > ceil_)
        return down_rate(in, channels);
    if (in.rate >= lo_)
        return in.rate;
    uint32_t up[kStdRateCount];
    uint32_t n = up_rates(in, channels, up);
    for (uint32_t i = 0; i < n; i++)
        if (!refused(up[i]))
            return up[i];
    return 0;
}

bool AlsaSink::open_at(const PcmFormat& in, uint32_t channels, uint32_t rate, const SinkRequest& req,
                       struct pcm_params* pp, bool& refined)
{
    uint32_t pmin = 0, pmax = 0, cmin = 2, cmax = 0;
    if (pp) {
        pmin = pcm_params_get_min(pp, PCM_PARAM_PERIOD_SIZE);
        pmax = pcm_params_get_max(pp, PCM_PARAM_PERIOD_SIZE);
        cmin = pcm_params_get_min(pp, PCM_PARAM_PERIODS);
        cmax = pcm_params_get_max(pp, PCM_PARAM_PERIODS);
    }
    const enum pcm_format pcm_formats[] = {PCM_FORMAT_S16_LE, PCM_FORMAT_S24_LE, PCM_FORMAT_S32_LE};
    OutFormat cands[3];
    int ncand = out_candidates(in, cands);
    SinkGeometry g = sink_geometry(rate, req, pmin, pmax, cmin, cmax);
    for (int i = 0; i < ncand && !pcm_; i++) {
        enum pcm_format pf = pcm_formats[int(cands[i])];
        if (pp && !pcm_params_format_test(pp, pf))
            continue;
        struct pcm_config cfg{};
        cfg.channels = channels;
        cfg.rate = rate;
        cfg.period_size = g.period;
        cfg.period_count = g.count;
        cfg.format = pf;
        cfg.start_threshold = req.start_one ? g.period : req.start;
        struct pcm* p = pcm_open(card_, device_, PCM_OUT | PCM_MONOTONIC | PCM_NORESTART, &cfg);
        if (p && pcm_is_ready(p)) {
            if (pcm_get_rate(p) != rate) {
                refined = true;
                set_error("rate refined away");
                pcm_close(p);
                continue;
            }
            if (req.exact &&
                (pcm_get_config(p)->period_size != g.period || pcm_get_buffer_size(p) != g.period * g.count)) {
                set_error("geometry refined away");
                pcm_close(p);
                continue;
            }
            pcm_ = p;
            pcm_info_.format = cands[i];
            pcm_info_.channels = channels;
            pcm_info_.period = pcm_get_config(p)->period_size;
            pcm_info_.buffer = pcm_get_buffer_size(p);
        } else {
            set_error(p ? pcm_get_error(p) : "pcm_open failed");
            if (p)
                pcm_close(p);
        }
    }
    return pcm_ != nullptr;
}

void AlsaSink::track_info()
{
    info_ = pcm_info_;
    if (pcm_rate_ != rate_) {
        info_.period = uint32_t(uint64_t(pcm_info_.period) * rate_ / pcm_rate_);
        info_.buffer = uint32_t(uint64_t(pcm_info_.buffer) * rate_ / pcm_rate_);
    }
}

bool AlsaSink::open(const PcmFormat& in, SinkInfo& info, const SinkRequest& req)
{
    close();
    error_[0] = 0;
    open_refused_ = false;
    if (!fd::board::kPcmCleared && !test_cleared_.load()) {
        set_error("no pcm on this board before its silent checks");
        open_refused_ = true;
        return false;
    }
    struct pcm_params* pp = pcm_params_get(card_, device_, PCM_OUT);
    uint32_t chmin = 1, chmax = 2, rmin = 0, rmax = 0;
    if (pp) {
        chmin = pcm_params_get_min(pp, PCM_PARAM_CHANNELS);
        chmax = pcm_params_get_max(pp, PCM_PARAM_CHANNELS);
        rmin = pcm_params_get_min(pp, PCM_PARAM_RATE);
        rmax = pcm_params_get_max(pp, PCM_PARAM_RATE);
    }
    uint32_t channels = in.channels;
    if (channels < std::max(chmin, 2u))
        channels = 2;
    if (chmax && channels > chmax) {
        if (pp)
            pcm_params_free(pp);
        set_error("channels not supported");
        open_refused_ = true;
        return false;
    }
    bool internal = internal_card();
    uint32_t floor = internal ? fd::board::kPcmRateMin : 0;
    ceil_ = internal ? fd::board::kPcmRateMax : 0;
    lo_ = std::max(rmin, floor);
    hi_ = ceil_ && (!rmax || rmax > ceil_) ? ceil_ : rmax;
    nrefused_ = 0;
    uint32_t down = down_rate(in, channels);
    if (ceil_ && in.rate > ceil_ && !down) {
        if (pp)
            pcm_params_free(pp);
        set_error("rate above the board ceiling");
        open_refused_ = true;
        return false;
    }
    bool direct = in.rate >= lo_ && !down;
    uint32_t tries[1 + kStdRateCount];
    uint32_t n = direct ? 1 : 0;
    tries[0] = in.rate;
    if (req.exact) {
        if (!direct)
            set_error("exact geometry needs the input rate");
    } else if (down) {
        tries[n++] = down;
    } else {
        n += up_rates(in, channels, tries + n);
    }
    bool refined = false;
    for (uint32_t k = 0; k < n && !pcm_; k++) {
        uint32_t t = tries[k];
        if (direct && k && !refined)
            break;
        if (t == in.rate)
            stage_.off();
        else if (!stage_.setup(in.rate, t))
            continue;
        if (open_at(in, channels, t, req, pp, refined))
            pcm_rate_ = t;
        else if (t != in.rate && nrefused_ < kStdRateCount)
            refused_[nrefused_++] = t;
    }
    bool params = pp != nullptr;
    if (pp)
        pcm_params_free(pp);
    if (!pcm_) {
        stage_.off();
        open_refused_ = params;
        return false;
    }
    if (pcm_rate_ != in.rate)
        fprintf(stderr, "funeos: sink rate %u to %u\n", in.rate, pcm_rate_);
    rate_ = in.rate;
    in_ = in;
    pcm_written_ = 0;
    bound_ = false;
    exact_ = req.exact;
    track_info();
    info = info_;
    return true;
}

int AlsaSink::poll_fd() const
{
    return pcm_ ? pcm_get_poll_fd(pcm_) : -1;
}

bool AlsaSink::broken() const
{
    if (!pcm_)
        return false;
    int st = pcm_state(pcm_);
    return st != PCM_STATE_RUNNING && st != PCM_STATE_PREPARED;
}

bool AlsaSink::prepare()
{
    if (!pcm_)
        return false;
    pcm_written_ = 0;
    bound_ = false;
    return pcm_prepare(pcm_) == 0;
}

bool AlsaSink::write_pcm(const void* data, uint32_t frames)
{
    for (int attempt = 0; attempt < 3; attempt++) {
        int64_t c0 = 0, w0 = 0;
        bool timed = cost_ && cost_write_;
        if (timed)
            StartCost::now(c0, w0);
        int r = pcm_writei(pcm_, data, frames);
        if (timed) {
            cost_->set(StartCost::Write, c0, w0);
            cost_write_ = false;
        }
        if (r >= 0) {
            pcm_written_ += uint32_t(r);
            return true;
        }
        if (errno == EPIPE || errno == ESTRPIPE) {
            xruns_++;
            pcm_prepare(pcm_);
            pcm_written_ = 0;
            bound_ = false;
            if (recover_)
                recover_(recover_ctx_);
            continue;
        }
        set_error(pcm_get_error(pcm_));
        return false;
    }
    return false;
}

bool AlsaSink::put(void* ctx, const uint8_t* bytes, uint32_t frames)
{
    return static_cast<AlsaSink*>(ctx)->write_pcm(bytes, frames);
}

int AlsaSink::write(const void* data, uint32_t frames)
{
    if (!pcm_)
        return -1;
    if (!stage_.active())
        return write_pcm(data, frames) ? int(frames) : -1;
    return stage_.run(data, frames, pcm_info_.format, put, this) ? int(frames) : -1;
}

bool AlsaSink::position(uint32_t& delay, timespec& ts)
{
    if (!pcm_)
        return false;
    unsigned int avail = 0;
    if (pcm_get_htimestamp(pcm_, &avail, &ts) != 0)
        return false;
    uint64_t q = avail >= pcm_info_.buffer ? 0 : pcm_info_.buffer - avail;
    if (!stage_.active() && !bound_ && pcm_rate_ == rate_) {
        delay = uint32_t(q);
        return true;
    }
    uint64_t played = pcm_written_ > q ? pcm_written_ - q : 0;
    if (bound_ && played >= bound_at_)
        bound_ = false;
    uint64_t before = bound_ ? std::min<uint64_t>(q, bound_at_ - played) : 0;
    uint64_t d = before * bound_in_ / pcm_rate_ + (q - before) * rate_ / pcm_rate_;
    delay = uint32_t(d) + stage_.delay();
    return true;
}

void AlsaSink::flush()
{
    if (!pcm_)
        return;
    stage_.reset();
    bound_ = false;
    int64_t c0 = 0, w0 = 0, c1 = 0, w1 = 0;
    if (cost_)
        StartCost::now(c0, w0);
    pcm_stop(pcm_);
    if (cost_) {
        cost_->set(StartCost::Stop, c0, w0);
        StartCost::now(c1, w1);
    }
    pcm_prepare(pcm_);
    if (cost_)
        cost_->set(StartCost::Prepare, c1, w1);
    pcm_written_ = 0;
}

void AlsaSink::drain()
{
    if (!pcm_)
        return;
    if (stage_.active())
        stage_.flush(pcm_info_.format, put, this);
    uint32_t delay = 0;
    timespec ts{};
    if (position(delay, ts) && delay > 0)
        pcm_start(pcm_);
    long period_us = long(1000000.0 * pcm_info_.period / pcm_rate_);
    long limit_us = long(2000000.0 * pcm_info_.buffer / pcm_rate_) + 200000;
    for (long waited = 0; waited < limit_us; waited += period_us / 2 + 1) {
        if (!position(delay, ts) || delay == 0)
            break;
        timespec s{0, (period_us / 2 + 1) * 1000};
        nanosleep(&s, nullptr);
    }
    pcm_stop(pcm_);
}

bool AlsaSink::retune(const PcmFormat& in, SinkInfo& info)
{
    if (!pcm_ || exact_ || (in.pad & kDopFlag))
        return false;
    uint32_t delay = 0;
    timespec ts{};
    position(delay, ts);
    if (bound_)
        return false;
    uint32_t channels = in.channels < 2 ? 2 : in.channels;
    if (channels != pcm_info_.channels || target(in, channels) != pcm_rate_ ||
        (!stage_.active() && in.rate == pcm_rate_))
        return false;
    if (stage_.active() && !stage_.flush(pcm_info_.format, put, this))
        return false;
    if (in.rate == pcm_rate_)
        stage_.off();
    else if (!stage_.setup(in.rate, pcm_rate_))
        return false;
    bound_ = true;
    bound_at_ = pcm_written_;
    bound_in_ = rate_;
    rate_ = in.rate;
    in_ = in;
    track_info();
    info = info_;
    return true;
}

void AlsaSink::close()
{
    stage_.reset();
    bound_ = false;
    if (pcm_) {
        pcm_close(pcm_);
        pcm_ = nullptr;
    }
}

std::string AlsaSink::params() const
{
    if (!fd::board::kPcmCleared)
        return "no pcm on this board before its silent checks";
    struct pcm_params* pp = pcm_params_get(card_, device_, PCM_OUT);
    if (!pp)
        return "pcm_params_get failed";
    char buf[4096];
    pcm_params_to_string(pp, buf, sizeof buf);
    pcm_params_free(pp);
    return buf;
}

}
