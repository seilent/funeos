#include "uaccap.h"
#include "alsa.h"
#include "../../core/logevent.h"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <time.h>
#include <tinyalsa/asoundlib.h>
#include <unistd.h>

extern "C" int pcm_state(struct pcm* pcm);

namespace fa {

namespace {

constexpr const char* kCardId = "UAC2Gadget";
constexpr unsigned kPeriod = 512, kPeriods = 16, kFrameBytes = 8;
constexpr int kWaitMs = 10;

int error_of(int e) { return e ? e : EIO; }

}

GadgetUacDev::GadgetUacDev(const std::string& root) : root_(root) {}

GadgetUacDev::~GadgetUacDev() { close(); }

bool GadgetUacDev::exists() const { return access((root_ + "/proc/asound/" + kCardId).c_str(), F_OK) == 0; }

int GadgetUacDev::fail(const char* what, int e)
{
    if (e != ENODEV && e != said_) {
        said_ = e;
        fd::log_event("funeos: usb audio %s failed: %s\n", what, strerror(e));
    }
    close();
    return -e;
}

bool GadgetUacDev::open()
{
    if (mixer_)
        return true;
    int c = find_card((root_ + kSoundDir).c_str(), kCardId);
    if (c < 0)
        return false;
    card_ = unsigned(c);
    mixer_ = mixer_open(card_);
    if (!mixer_) {
        fail("control open", error_of(errno));
        return false;
    }
    rate_ctl_ = mixer_get_ctl_by_name(mixer_, "Capture Rate");
    pitch_ctl_ = mixer_get_ctl_by_name(mixer_, "Capture Pitch 1000000");
    if (!rate_ctl_ || !pitch_ctl_) {
        fail("rate and pitch controls", ENOENT);
        return false;
    }
    drop_said_ = false;
    dropped_ = 0;
    return true;
}

void GadgetUacDev::close_pcm()
{
    if (pcm_)
        pcm_close(pcm_);
    pcm_ = nullptr;
    rate_ = 0;
}

void GadgetUacDev::close()
{
    close_pcm();
    if (mixer_)
        mixer_close(mixer_);
    mixer_ = nullptr;
    rate_ctl_ = pitch_ctl_ = nullptr;
}

int GadgetUacDev::host_rate() const
{
    int v = mixer_ctl_get_value(rate_ctl_, 0);
    return v >= 0 ? v : -error_of(errno);
}

int GadgetUacDev::card_rate() const
{
    struct pcm_params* p = pcm_params_get(card_, 0, PCM_IN);
    int e = errno;
    if (!p)
        return -error_of(e);
    int r = int(pcm_params_get_min(p, PCM_PARAM_RATE));
    pcm_params_free(p);
    return r;
}

bool GadgetUacDev::restart() { return pcm_prepare(pcm_) == 0 && pcm_start(pcm_) == 0; }

bool GadgetUacDev::overrun()
{
    overruns_++;
    return restart();
}

int GadgetUacDev::start_at(int rate)
{
    close_pcm();
    struct pcm_config cfg{};
    cfg.channels = 2;
    cfg.rate = unsigned(rate);
    cfg.period_size = kPeriod;
    cfg.period_count = kPeriods;
    cfg.format = PCM_FORMAT_S32_LE;
    cfg.start_threshold = 1;
    cfg.stop_threshold = kPeriod * kPeriods;
    struct pcm* p = pcm_open(card_, 0, PCM_IN | PCM_NONBLOCK | PCM_NORESTART, &cfg);
    int e = errno;
    if (!p || !pcm_is_ready(p)) {
        if (e == EINVAL && card_rate() != rate)
            return 0;
        return fail("capture open", error_of(e));
    }
    pcm_ = p;
    rate_ = rate;
    fcntl(pcm_get_file_descriptor(pcm_), F_SETFD, FD_CLOEXEC);
    if (!restart())
        return fail("capture start", error_of(errno));
    said_ = 0;
    fd::log_event("funeos: usb audio capture opened at %d Hz\n", rate);
    return 0;
}

void GadgetUacDev::drop()
{
    int32_t buf[kPeriod * 2];
    int n;
    while ((n = pcm_readi(pcm_, buf, kPeriod)) > 0)
        dropped_ += uint32_t(n);
    if (!drop_said_ && dropped_ > uint32_t(rate_) / 2) {
        drop_said_ = true;
        fd::log_event("funeos: usb audio data while the host stream is inactive, %u frames dropped\n", dropped_);
    }
}

void GadgetUacDev::check_speed() const
{
    std::string dir = root_ + "/sys/class/udc";
    DIR* d = opendir(dir.c_str());
    if (!d)
        return;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.')
            continue;
        char s[32] = "";
        int h = ::open((dir + "/" + e->d_name + "/current_speed").c_str(), O_RDONLY | O_CLOEXEC);
        ssize_t n = h >= 0 ? ::read(h, s, sizeof s - 1) : 0;
        if (h >= 0)
            ::close(h);
        if (n > 0 && strncmp(s, "full-speed", 10) == 0)
            fd::log_event("funeos: usb audio at full speed, 176.4 and 192 kHz drop data\n");
    }
    closedir(d);
}

int GadgetUacDev::prepare(int& ready)
{
    ready = 0;
    int r = host_rate();
    if (r < 0)
        return fail("rate read", -r);
    if (pcm_) {
        int s = pcm_state(pcm_);
        if (s == PCM_STATE_DISCONNECTED)
            return fail("capture", ENODEV);
        if (s != PCM_STATE_RUNNING && !overrun())
            return fail("capture restart", error_of(errno));
    }
    if (r == 0) {
        if (!pcm_) {
            int c = card_rate();
            return c > 0 ? start_at(c) : fail("capture rate read", error_of(-c));
        }
        drop();
        return 0;
    }
    dropped_ = 0;
    if (!pcm_ || r != rate_)
        return start_at(r);
    if (queued() < int(kPeriod))
        return 0;
    check_speed();
    ready = 1;
    return 0;
}

int GadgetUacDev::info(fd::UacInfo& out)
{
    out.format = 1;
    out.rate = rate_;
    out.bits = 32;
    return 0;
}

ssize_t GadgetUacDev::read(void* buf, size_t n)
{
    if (!pcm_)
        return -1;
    int r = host_rate();
    if (r < 0) {
        fail("rate read", -r);
        return -1;
    }
    if (r != 0 && r != rate_) {
        close_pcm();
        return -1;
    }
    int e = 0;
    if (r != 0) {
        int w = pcm_wait(pcm_, kWaitMs);
        if (w == -EINTR)
            return 0;
        e = w < 0 ? -w : 0;
    }
    if (!e) {
        int got = pcm_readi(pcm_, buf, unsigned(n / kFrameBytes));
        int after = got > 0 ? host_rate() : 0;
        if (after > 0 && after != rate_) {
            close_pcm();
            return -1;
        }
        if (got > 0)
            return ssize_t(got) * kFrameBytes;
        e = got < 0 ? error_of(errno) : EAGAIN;
    }
    if (e == EAGAIN)
        return r != 0 ? 0 : -1;
    if (e == EPIPE) {
        if (overrun())
            return r != 0 ? 0 : -1;
        e = error_of(errno);
    }
    fail("capture read", e);
    return -1;
}

int GadgetUacDev::queued()
{
    if (!pcm_ || pcm_state(pcm_) != PCM_STATE_RUNNING)
        return -1;
    unsigned avail = 0;
    timespec at;
    if (pcm_get_htimestamp(pcm_, &avail, &at) != 0)
        return -1;
    return int(std::min(avail, kPeriod * kPeriods));
}

int GadgetUacDev::capacity() const { return int(kPeriod * kPeriods); }

bool GadgetUacDev::pitch_range(int& lo, int& hi) const
{
    if (!pitch_ctl_)
        return false;
    lo = mixer_ctl_get_range_min(pitch_ctl_);
    hi = mixer_ctl_get_range_max(pitch_ctl_);
    return lo > 0 && hi > lo;
}

bool GadgetUacDev::steer(int pitch) { return pitch_ctl_ && mixer_ctl_set_value(pitch_ctl_, 0, pitch) == 0; }

int GadgetUacDev::wait_fd() const { return pcm_ ? pcm_get_poll_fd(pcm_) : -1; }

}
