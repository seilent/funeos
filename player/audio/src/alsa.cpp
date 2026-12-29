#include "alsa.h"
#include "../../sys/soundcard.h"
#include "engine.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sound/asound.h>
#include <sys/ioctl.h>
#include <time.h>
#include <tinyalsa/asoundlib.h>
#include <unistd.h>

extern "C" int pcm_state(struct pcm* pcm);

namespace fa {

namespace {

constexpr uint32_t kEngineDownAbove = 384000;
constexpr int64_t kDrainTailNs = 20000000;

}

void AlsaSink::set_error(const char* e)
{
    snprintf(error_, sizeof error_, "%s", e ? e : "");
}

int find_card(const char* sound_dir, const char* want)
{
    return fd::sound_card([sound_dir, want](unsigned c) {
        int h = fd::sound_open(sound_dir, c, "id", O_RDONLY);
        if (h < 0)
            return false;
        char id[64];
        ssize_t n = ::read(h, id, sizeof id - 1);
        ::close(h);
        if (n <= 0)
            return false;
        while (n > 0 && (id[n - 1] == '\n' || id[n - 1] == ' '))
            n--;
        id[n] = 0;
        return strcmp(id, want) == 0;
    });
}

bool AlsaSink::internal_card()
{
    if (!slot_ || !*fd::board::kInternalCardId)
        return false;
    int c = find_card(sound_dir_.c_str(), fd::board::kInternalCardId);
    internal_ = c >= 0;
    if (c >= 0)
        card_ = unsigned(c);
    return c >= 0;
}

bool AlsaSink::usb_card()
{
    int c = fd::usb_sound_card(sound_dir_.c_str());
    if (c >= 0)
        card_ = unsigned(c);
    return c >= 0;
}

bool AlsaSink::coax_card()
{
    int c = find_card(sound_dir_.c_str(), fd::board::kCoaxCardId);
    if (c >= 0)
        card_ = unsigned(c);
    return c >= 0;
}

bool AlsaSink::bounded_card()
{
    return coax_ ? coax_card() : internal_card();
}

bool AlsaSink::holder() const
{
    if (!loader_)
        return false;
    int card = coax_ ? find_card(sound_dir_.c_str(), fd::board::kCoaxCardId) : int(card_);
    if (card < 0)
        return false;
    char path[160];
    snprintf(path, sizeof path, "%s/controlC%d", dev_dir_.c_str(), card);
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct snd_pcm_info info{};
    info.device = device_;
    info.subdevice = 0;
    info.stream = SNDRV_PCM_STREAM_PLAYBACK;
    int r = ioctl(fd, SNDRV_CTL_IOCTL_PCM_INFO, &info);
    ::close(fd);
    return r == 0 && info.subdevices_count > 0 && info.subdevices_avail == 0;
}

bool AlsaSink::held()
{
    if (!holder())
        return false;
    open_waits_ = true;
    if (Engine::debug())
        fprintf(stderr, "funeos: pcm card %u device %u held by another process, waiting\n", card_, device_);
    return true;
}

uint32_t AlsaSink::down_rate(const PcmFormat& in, uint32_t channels, uint32_t top, uint32_t shifts) const
{
    if (!top || in.rate <= top || (in.pad & kDopFlag) || channels != 2)
        return 0;
    for (uint32_t s = 1; s <= shifts; s++) {
        uint32_t t = in.rate >> s;
        if (t << s != in.rate || t > top)
            continue;
        bool std_rate = false;
        for (uint32_t c : kStdRates)
            std_rate = std_rate || c == t;
        return std_rate && RateStage::fits(in.rate, t) ? t : 0;
    }
    return 0;
}

uint32_t AlsaSink::down_ratio(const PcmFormat& in, uint32_t top)
{
    if (!loader_ || in.channels > 2 || (in.pad & kLiveFlag))
        return 1;
    uint32_t t = 0;
    if (top && in.rate > top && bounded_card())
        t = down_rate(in, 2, top, 3);
    if (!t && in.rate > kEngineDownAbove && bounded_card())
        t = down_rate(in, 2, fd::board::kPcmRateMax, 2);
    return t ? in.rate / t : 1;
}

uint32_t AlsaSink::up_rates(const PcmFormat& in, uint32_t channels, uint32_t* out) const
{
    if ((in.pad & kDopFlag) || channels != 2)
        return 0;
    auto fits = [this](uint32_t r, uint32_t t) { return !(gaps_ && gap_rate(t)) && RateStage::fits(r, t); };
    return fa::up_rates(in.rate, lo_, hi_, fits, out);
}

bool AlsaSink::refused(uint32_t rate) const
{
    for (uint32_t i = 0; i < nrefused_; i++)
        if (refused_[i] == rate)
            return true;
    return false;
}

bool AlsaSink::gap_rate(uint32_t rate)
{
    for (uint32_t g : fd::board::kPcmRateGaps)
        if (rate && g == rate)
            return true;
    bool listed = !fd::board::kPcmRateList[0];
    for (uint32_t c : fd::board::kPcmRateList)
        listed = listed || c == rate;
    return rate && !listed;
}

uint32_t AlsaSink::twice(const PcmFormat& f) const
{
    if (!fd::board::kFilterStage || !filter_ || !slot_ || internal_ == 0 || !filter_fits(f))
        return 0;
    PcmFormat o = f;
    o.rate *= 2;
    return native_rate(o) ? o.rate : 0;
}

uint32_t AlsaSink::out_rate(const PcmFormat& f) const
{
    if (uint32_t t = twice(f))
        return t;
    if (native_rate(f))
        return f.rate;
    if ((f.pad & kDopFlag) || f.channels > 2)
        return 0;
    auto fits = [](uint32_t r, uint32_t t) { return !gap_rate(t) && RateStage::fits(r, t); };
    uint32_t up[kStdRateCount];
    return fa::up_rates(f.rate, rate_min(), fd::board::kPcmRateMax, fits, up) ? up[0] : 0;
}

uint32_t AlsaSink::target(const PcmFormat& in, uint32_t channels) const
{
    if (uint32_t t = twice(in))
        return t;
    if (ceil_ && in.rate > ceil_)
        return down_rate(in, channels, ceil_, 2);
    if (in.rate >= lo_ && !(gaps_ && gap_rate(in.rate)))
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
    if constexpr (fd::board::kLpaPeriodBytes > 0 || fd::board::kLpaRingMinBytes > 0) {
        if (!req.exact && lpa()) {
            constexpr uint32_t top = fd::board::kLpaPeriodBytes / kLpaFrameBytes / 32 * 32;
            constexpr uint32_t floor_frames = fd::board::kLpaRingMinBytes / (kLpaFrameBytes / 2);
            if (top && g.period > top)
                g.period = top;
            if (floor_frames)
                g.count = within(std::max(g.count, (floor_frames + g.period - 1) / g.period), cmin, cmax);
        }
    }
    for (int i = 0; i < ncand && !pcm_ && !open_err_ && !open_waits_; i++) {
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
        struct pcm* p = pcm_open(card_, device_, PCM_OUT | PCM_MONOTONIC | PCM_NORESTART | PCM_NONBLOCK, &cfg);
        int e = errno;
        if (p && pcm_is_ready(p)) {
            int fd = pcm_get_file_descriptor(p);
            int fl = fcntl(fd, F_GETFL);
            if (fl < 0 || fcntl(fd, F_SETFL, fl & ~O_NONBLOCK) != 0) {
                open_err_ = errno ? errno : EIO;
                last_err_ = open_err_;
                set_error(strerror(open_err_));
                fprintf(stderr, "funeos: pcm open at %u Hz failed: %s, errno %d\n", rate, error_, open_err_);
                pcm_close(p);
                continue;
            }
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
            if (e != EINVAL && !held())
                open_err_ = e ? e : EIO;
            int shown = open_err_ ? open_err_ : e;
            last_err_ = shown;
            set_error(strerror(shown));
            if (open_err_ || (Engine::debug() && !open_waits_))
                fprintf(stderr, "funeos: pcm open at %u Hz failed: %s, errno %d\n", rate, error_, shown);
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
    open_waits_ = false;
    open_err_ = 0;
    last_err_ = 0;
    if (!fd::board::kPcmCleared && !test_cleared_.load()) {
        set_error("no pcm on this board before its silent checks");
        open_refused_ = true;
        return false;
    }
    if (!loader_) {
        set_error("codec loader missing");
        open_refused_ = true;
        return false;
    }
    if (slot_ && *fd::board::kInternalCardId && !internal_card()) {
        set_error("no internal card");
        open_err_ = ENODEV;
        last_err_ = open_err_;
        fprintf(stderr, "funeos: pcm open failed: no card %s\n", fd::board::kInternalCardId);
        return false;
    }
    if (usb_ && !usb_card()) {
        set_error("no usb audio card");
        open_err_ = ENODEV;
        last_err_ = open_err_;
        fprintf(stderr, "funeos: pcm open failed: no usb audio card\n");
        return false;
    }
    if (coax_ && !coax_card()) {
        set_error("no coax card");
        open_err_ = ENODEV;
        last_err_ = open_err_;
        fprintf(stderr, "funeos: pcm open failed: no card %s\n", fd::board::kCoaxCardId);
        return false;
    }
    struct pcm_params* pp = pcm_params_get(card_, device_, PCM_OUT | PCM_NONBLOCK);
    if (!pp && held())
        return false;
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
    bool bounded = internal_ > 0 || coax_;
    uint32_t floor = bounded ? rate_min() : 0;
    ceil_ = bounded ? fd::board::kPcmRateMax : usb_ ? rmax : 0;
    gaps_ = bounded;
    lo_ = std::max(rmin, floor);
    hi_ = ceil_ && (!rmax || rmax > ceil_) ? ceil_ : rmax;
    nrefused_ = 0;
    uint32_t down = down_rate(in, channels, ceil_, 2);
    if (ceil_ && in.rate > ceil_ && !down && !(in.pad & kDopFlag)) {
        if (pp)
            pcm_params_free(pp);
        set_error("rate above the board ceiling");
        open_refused_ = true;
        return false;
    }
    bool gapped = gaps_ && gap_rate(in.rate);
    uint32_t up2 = twice(in);
    bool direct = in.rate >= lo_ && !down && !gapped && !up2;
    uint32_t tries[2 + kStdRateCount];
    uint32_t n = direct || up2 ? 1 : 0;
    tries[0] = up2 ? up2 : in.rate;
    if (up2) {
        set_error("filter stage not set up");
    } else if (req.exact) {
        uint32_t up = direct ? 0 : out_rate(in);
        if (up > in.rate)
            tries[n++] = up;
        else if (!direct)
            set_error("exact geometry needs the input rate");
    } else if (down) {
        tries[n++] = down;
        uint32_t quarter = usb_ ? down_rate(in, channels, down - 1, 2) : 0;
        if (quarter && quarter >= lo_)
            tries[n++] = quarter;
    } else {
        n += up_rates(in, channels, tries + n);
        uint32_t half = usb_ && direct ? down_rate(in, channels, in.rate - 1, 2) : 0;
        if (half && half >= lo_)
            tries[n++] = half;
    }
    if (gapped && !n) {
        if (pp)
            pcm_params_free(pp);
        set_error("rate the board cannot clock");
        open_refused_ = true;
        return false;
    }
    bool refined = false;
    for (uint32_t k = 0; k < n && !pcm_ && !open_waits_; k++) {
        uint32_t t = tries[k];
        if (direct && k && !refined && !usb_ && !coax_)
            break;
        if (t == in.rate) {
            stage_.off();
        } else if (!stage_.setup(in.rate, t, up2 ? filter_ : nullptr)) {
            if (!stage_.lock_err())
                continue;
            open_err_ = stage_.lock_err();
            last_err_ = open_err_;
            fprintf(stderr, "funeos: output: rate stage lock %zu KiB: %s, the open fails\n", stage_.lock_size() >> 10,
                    strerror(open_err_));
            break;
        }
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
        open_refused_ = params && !open_err_ && !open_waits_;
        return false;
    }
    if (pcm_rate_ != in.rate && Engine::debug())
        fprintf(stderr, "funeos: sink rate %u to %u, fold %s\n", in.rate, pcm_rate_,
                stage_.halved() ? "half" : stage_.folded() ? "on" : "off");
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
    return st != PCM_STATE_RUNNING && st != PCM_STATE_PREPARED && !(stopped_ && st == PCM_STATE_SETUP);
}

int AlsaSink::stream_state() const
{
    return pcm_ ? pcm_state(pcm_) : -1;
}

int AlsaSink::last_errno() const
{
    return last_err_;
}

bool AlsaSink::card_gone() const
{
    return usb_ && !fd::usb_playback_card(sound_dir_.c_str(), card_);
}

bool AlsaSink::prepare()
{
    if (!pcm_)
        return false;
    pcm_written_ = 0;
    bound_ = false;
    stopped_ = false;
    if (pcm_prepare(pcm_) == 0)
        return true;
    int e = errno;
    last_err_ = e;
    fprintf(stderr, "funeos: pcm prepare failed: %s, errno %d\n", strerror(e), e);
    return false;
}

uint32_t AlsaSink::queue() const
{
    unsigned int avail = 0;
    timespec ts{};
    if (pcm_get_htimestamp(pcm_, &avail, &ts) != 0 || avail >= pcm_info_.buffer)
        return 0;
    return uint32_t(uint64_t(pcm_info_.buffer - avail) * rate_ / pcm_rate_);
}

int AlsaSink::write_pcm(const void* data, uint32_t frames)
{
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t fb = size_t(pcm_info_.channels) * out_bytes(pcm_info_.format);
    uint32_t done = 0;
    for (int attempt = 0; attempt < 3 && done < frames;) {
        int64_t c0 = 0, w0 = 0;
        bool timed = cost_ && cost_write_;
        if (timed)
            StartCost::now(c0, w0);
        int r = pcm_writei(pcm_, p + done * fb, frames - done);
        if (timed) {
            cost_->set(StartCost::Write, c0, w0);
            cost_write_ = false;
        }
        if (r >= 0) {
            stopped_ = false;
            pcm_written_ += uint32_t(r);
            done += uint32_t(r);
            if (done < frames && pcm_state(pcm_) == PCM_STATE_XRUN)
                continue;
            break;
        }
        if (errno == EPIPE || errno == ESTRPIPE) {
            xruns_++;
            uint32_t lost = queue();
            if (pcm_prepare(pcm_) != 0) {
                last_err_ = errno;
                set_error(pcm_get_error(pcm_));
                return kWritePrepareFailed;
            }
            pcm_written_ = 0;
            bound_ = false;
            if (recover_)
                recover_(recover_ctx_, lost);
            attempt++;
            continue;
        }
        last_err_ = errno;
        set_error(pcm_get_error(pcm_));
        return done ? int(done) : -1;
    }
    return int(done);
}

bool AlsaSink::put(void* ctx, const uint8_t* bytes, uint32_t frames)
{
    AlsaSink* s = static_cast<AlsaSink*>(ctx);
    int r = s->write_pcm(bytes, frames);
    s->put_left_ = r > 0 ? frames - uint32_t(r) : frames;
    s->put_err_ = r < 0 ? r : 0;
    return s->put_left_ == 0;
}

int AlsaSink::write(const void* data, uint32_t frames)
{
    if (!pcm_)
        return -1;
    if (!stage_.active())
        return write_pcm(data, frames);
    uint32_t used = 0;
    put_left_ = 0;
    put_err_ = 0;
    if (stage_.run(data, frames, pcm_info_.format, put, this, &used))
        return int(frames);
    uint32_t back = uint32_t(uint64_t(put_left_) * rate_ / pcm_rate_);
    if (used > back)
        return int(used - back);
    return put_err_;
}

bool AlsaSink::queued(uint64_t& q, timespec& ts)
{
    if (!pcm_ || stopped_)
        return false;
    unsigned int avail = 0;
    if (pcm_get_htimestamp(pcm_, &avail, &ts) != 0)
        return false;
    q = avail >= pcm_info_.buffer ? 0 : pcm_info_.buffer - avail;
    return true;
}

bool AlsaSink::position(uint32_t& delay, timespec& ts)
{
    uint64_t q = 0;
    if (!queued(q, ts))
        return false;
    if (!stage_.active() && !bound_ && pcm_rate_ == rate_) {
        delay = uint32_t(q);
        return true;
    }
    uint64_t played = pcm_written_ > q ? pcm_written_ - q : 0;
    if (bound_ && played >= bound_at_)
        bound_ = false;
    uint64_t before = bound_ ? std::min<uint64_t>(q, bound_at_ - played) : 0;
    uint64_t up = fd::board::kFilterStage && pcm_rate_ == 2 * rate_ ? rate_ : 0;
    uint64_t d = before * bound_in_ / pcm_rate_ + ((q - before) * rate_ + up) / pcm_rate_;
    delay = uint32_t(d) + stage_.delay();
    return true;
}

bool AlsaSink::flush()
{
    if (!pcm_)
        return true;
    stage_.reset();
    bound_ = false;
    stopped_ = false;
    int64_t c0 = 0, w0 = 0, c1 = 0, w1 = 0;
    if (cost_)
        StartCost::now(c0, w0);
    pcm_stop(pcm_);
    if (cost_) {
        cost_->set(StartCost::Stop, c0, w0);
        StartCost::now(c1, w1);
    }
    int r = pcm_prepare(pcm_);
    int e = errno;
    if (cost_)
        cost_->set(StartCost::Prepare, c1, w1);
    pcm_written_ = 0;
    if (r != 0)
        fprintf(stderr, "funeos: pcm prepare failed: %s, errno %d\n", strerror(e), e);
    return r == 0;
}

void AlsaSink::stop()
{
    if (!pcm_)
        return;
    stage_.reset();
    bound_ = false;
    int64_t c0 = 0, w0 = 0;
    if (cost_)
        StartCost::now(c0, w0);
    pcm_stop(pcm_);
    if (cost_)
        cost_->set(StartCost::Stop, c0, w0);
    pcm_written_ = 0;
    stopped_ = true;
}

void AlsaSink::push_tail()
{
    unsigned int avail = 0;
    timespec ts{};
    if (!pcm_ || stopped_ || !stage_.active() || pcm_get_htimestamp(pcm_, &avail, &ts) != 0 || avail < kStageOut)
        return;
    stage_.flush(pcm_info_.format, put, this);
    if (pcm_state(pcm_) == PCM_STATE_PREPARED)
        pcm_start(pcm_);
}

void AlsaSink::drain()
{
    if (!pcm_)
        return;
    if (stopped_) {
        stage_.reset();
        pcm_stop(pcm_);
        return;
    }
    if (stage_.active())
        stage_.flush(pcm_info_.format, put, this);
    uint32_t delay = 0;
    timespec ts{};
    if (position(delay, ts) && delay > 0)
        pcm_start(pcm_);
    if constexpr (fd::board::kPcmDrainState) {
        int fd = pcm_get_file_descriptor(pcm_);
        int fl = fcntl(fd, F_GETFL);
        int r = fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) != 0 ? -1 : ioctl(fd, SNDRV_PCM_IOCTL_DRAIN);
        int e = errno;
        if (fl >= 0)
            fcntl(fd, F_SETFL, fl);
        if (r != 0 && e != EAGAIN)
            fprintf(stderr, "funeos: pcm drain failed: errno %d\n", e);
    }
    long period_us = long(1000000.0 * pcm_info_.period / pcm_rate_);
    long limit_us = long(2000000.0 * pcm_info_.buffer / pcm_rate_) + 200000;
    const long nap_ns = (period_us / 2 + 1) * 1000;
    for (long waited = 0; waited < limit_us; waited += period_us / 2 + 1) {
        uint64_t q = 0;
        if (!queued(q, ts) || q == 0)
            break;
        timespec s{0, nap_ns};
        if (fd::board::kPcmDrainState && q < pcm_written_) {
            timespec now{};
            clock_gettime(CLOCK_MONOTONIC, &now);
            int64_t left = (int64_t(ts.tv_sec) - now.tv_sec) * 1000000000 + ts.tv_nsec - now.tv_nsec +
                           int64_t(q * 1000000000 / pcm_rate_) + kDrainTailNs;
            if (left <= 0)
                break;
            s.tv_nsec = long(std::min<int64_t>(left, nap_ns));
        }
        nanosleep(&s, nullptr);
    }
    pcm_stop(pcm_);
    if constexpr (fd::board::kPcmDrainState) {
        pcm_written_ = 0;
        stopped_ = true;
    }
}

bool AlsaSink::retune(const PcmFormat& in, SinkInfo& info)
{
    if (!pcm_ || exact_ || (in.pad & kDopFlag) || twice(in))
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
    stopped_ = false;
    if (pcm_) {
        pcm_close(pcm_);
        pcm_ = nullptr;
    }
}

std::string AlsaSink::params() const
{
    if (!fd::board::kPcmCleared)
        return "no pcm on this board before its silent checks";
    if (!loader_)
        return "codec loader missing";
    int card = usb_                                     ? fd::usb_sound_card(sound_dir_.c_str())
               : slot_ && *fd::board::kInternalCardId ? find_card(sound_dir_.c_str(), fd::board::kInternalCardId)
               : coax_                                 ? find_card(sound_dir_.c_str(), fd::board::kCoaxCardId)
                                                      : int(card_);
    if (card < 0)
        return usb_ ? "no usb audio card" : coax_ ? "no coax card" : "no internal card";
    struct pcm_params* pp = pcm_params_get(unsigned(card), device_, PCM_OUT);
    if (!pp)
        return "pcm_params_get failed";
    char buf[4096];
    pcm_params_to_string(pp, buf, sizeof buf);
    pcm_params_free(pp);
    return buf;
}

bool AlsaSink::codec_loader_found()
{
    return !*fd::board::kCodecLoader || access(fd::board::kCodecLoader, F_OK) == 0;
}

}
