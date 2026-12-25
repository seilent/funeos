#include "uaccap.h"
#include "alsa.h"
#include "dsdrate.h"
#include "../../core/logevent.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <sys/socket.h>
#include <time.h>
#include <tinyalsa/asoundlib.h>
#include <unistd.h>
#include <utility>

extern "C" int pcm_state(struct pcm* pcm);

namespace fa {

namespace {

constexpr const char* kCardId = "UAC2Gadget";
constexpr unsigned kPeriod = 512, kPeriods = 16, kFrameBytes = 8;
constexpr int kWaitMs = 10;
constexpr int kNetlinkUac2 = 24;
constexpr int kDopRate = 176400;
constexpr int kCopyUs = 2500;
constexpr int kPitchUnity = 1000000, kTuneStep = 100, kTuneMax = 5;

int error_of(int e) { return e ? e : EIO; }

}

bool UacCapture::exists() const { return access((root_ + "/proc/asound/" + kCardId).c_str(), F_OK) == 0; }

int UacCapture::fail(const char* what, int e)
{
    if (e != ENODEV && e != said_) {
        said_ = e;
        fd::log_event("funeos: usb audio %s failed: %s\n", what, strerror(e));
    }
    close();
    return -e;
}

bool UacCapture::find()
{
    int c = find_card((root_ + kSoundDir).c_str(), kCardId);
    if (c < 0)
        return false;
    card_ = unsigned(c);
    return true;
}

bool GadgetUacDev::open()
{
    if (mixer_)
        return true;
    if (!find())
        return false;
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

void UacCapture::close_pcm()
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

int UacCapture::card_rate() const
{
    struct pcm_params* p = pcm_params_get(card_, 0, PCM_IN);
    int e = errno;
    if (!p)
        return -error_of(e);
    int r = int(pcm_params_get_min(p, PCM_PARAM_RATE));
    pcm_params_free(p);
    return r;
}

bool UacCapture::restart() { return pcm_prepare(pcm_) == 0 && pcm_start(pcm_) == 0; }

bool UacCapture::overrun()
{
    overruns_++;
    return restart();
}

int UacCapture::start_at(int rate)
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

void UacCapture::check_speed() const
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

int UacCapture::check_pcm()
{
    int s = pcm_ ? pcm_state(pcm_) : PCM_STATE_RUNNING;
    if (s == PCM_STATE_DISCONNECTED)
        return fail("capture", ENODEV);
    if (s != PCM_STATE_RUNNING && !overrun())
        return fail("capture restart", error_of(errno));
    return 0;
}

int GadgetUacDev::prepare(int& ready)
{
    ready = 0;
    int r = host_rate();
    if (r < 0)
        return fail("rate read", -r);
    if (int e = check_pcm())
        return e;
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

int UacCapture::info(fd::UacInfo& out)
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

int UacCapture::queued()
{
    if (!pcm_ || pcm_state(pcm_) != PCM_STATE_RUNNING)
        return -1;
    unsigned avail = 0;
    timespec at;
    if (pcm_get_htimestamp(pcm_, &avail, &at) != 0)
        return -1;
    return int(std::min(avail, kPeriod * kPeriods));
}

int UacCapture::capacity() const { return int(kPeriod * kPeriods); }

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

SonyUacDev::~SonyUacDev()
{
    stop_pcm();
    if (sock_ >= 0)
        ::close(sock_);
}

bool SonyUacDev::open()
{
    if (sock_ < 0) {
        int s = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, kNetlinkUac2);
        if (s < 0) {
            fail("message socket", errno);
            return false;
        }
        sockaddr_nl a{};
        a.nl_family = AF_NETLINK;
        a.nl_groups = 1;
        if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
            int e = errno;
            ::close(s);
            fail("message socket", e);
            return false;
        }
        sock_ = s;
    }
    return find();
}

void SonyUacDev::stop_pcm()
{
    if (!pcm_)
        return;
    pcm_stop(pcm_);
    usleep(kCopyUs);
    close_pcm();
}

void SonyUacDev::close()
{
    stop_pcm();
    dsd_ = false;
}

void SonyUacDev::event(const std::string& text)
{
    auto of = [&](const char* key) {
        size_t i = text.find(key);
        if (i == std::string::npos)
            return std::string();
        i += strlen(key);
        return text.substr(i, text.find('\n', i) - i);
    };
    std::string action = of("ACTION="), format = of("FORMAT=");
    int freq = atoi(of("FREQ=").c_str());
    if (action != "PLAY") {
        host_ = Host::Stopped;
        return;
    }
    host_ = format == "PCM" && freq > 0 ? Host::Pcm : Host::Dsd;
    broke_ = broke_ || host_ == Host::Dsd;
    want_ = host_ == Host::Pcm ? freq : 0;
    dop_ = format == "DOP" && freq == 96000 ? 192000 : kDopRate;
}

void SonyUacDev::events()
{
    alignas(nlmsghdr) char buf[1024];
    for (;;) {
        sockaddr_nl from{};
        socklen_t len = sizeof from;
        ssize_t n = recvfrom(sock_, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && errno == ENOBUFS) {
            if (!lost_said_)
                fd::log_event("funeos: usb audio host messages lost\n");
            lost_said_ = true;
            continue;
        }
        if (n <= 0)
            return;
        const nlmsghdr* h = reinterpret_cast<const nlmsghdr*>(buf);
        if (from.nl_pid == 0 && NLMSG_OK(h, size_t(n)))
            event(std::string(static_cast<const char*>(NLMSG_DATA(h)), h->nlmsg_len - NLMSG_HDRLEN));
    }
}

int SonyUacDev::prepare(int& ready)
{
    ready = 0;
    events();
    dsd_ = host_ == Host::Dsd;
    if (host_ != Host::Pcm) {
        stop_pcm();
        ready = dsd_ ? 1 : 0;
        return 0;
    }
    if (int e = check_pcm())
        return e;
    bool broke = std::exchange(broke_, false);
    if (!pcm_ || rate_ != want_ || broke) {
        stop_pcm();
        return start_at(want_);
    }
    if (queued() < int(kPeriod))
        return 0;
    check_speed();
    ready = 1;
    return 0;
}

int SonyUacDev::info(fd::UacInfo& out)
{
    UacCapture::info(out);
    if (dsd_)
        out.rate = dop_;
    return 0;
}

ssize_t SonyUacDev::read(void* buf, size_t n)
{
    size_t room = n / kFrameBytes;
    if (dsd_) {
        events();
        if (host_ != Host::Dsd)
            return -1;
        int32_t* o = static_cast<int32_t*>(buf);
        for (size_t i = 0; i < room; i++)
            o[2 * i] = o[2 * i + 1] = int32_t((i & 1 ? 0xfau : 0x05u) << 24 | uint32_t(kDsdIdle) << 16 |
                                              uint32_t(kDsdIdle) << 8);
        return ssize_t(room * kFrameBytes);
    }
    if (!pcm_)
        return -1;
    int w = pcm_wait(pcm_, kWaitMs);
    if (w == -EINTR)
        return 0;
    int held = w < 0 ? 0 : queued();
    events();
    bool dop_rate = rate_ >= kDopRate, stopped = host_ == Host::Stopped;
    if (broke_ || (host_ == Host::Pcm && want_ != rate_) || (stopped && (dop_rate || held <= 0))) {
        stop_pcm();
        return -1;
    }
    int e = w < 0 ? -w : 0;
    if (!e && held >= 0) {
        if (dop_rate)
            held -= rate_ * (kCopyUs / 100) / 10000;
        if (held <= 0)
            return 0;
        int got = pcm_readi(pcm_, buf, unsigned(std::min(size_t(held), room)));
        if (got > 0)
            return ssize_t(got) * kFrameBytes;
        e = got < 0 ? error_of(errno) : EAGAIN;
    }
    if (e == EAGAIN)
        return 0;
    if (!e || e == EPIPE) {
        if (overrun())
            return 0;
        e = error_of(errno);
    }
    fail("capture read", e);
    return -1;
}

int SonyUacDev::wait_fd() const { return pcm_ ? pcm_get_poll_fd(pcm_) : sock_; }

int SonyUacDev::queued() { return dsd_ ? -1 : UacCapture::queued(); }

bool SonyUacDev::pitch_range(int& lo, int& hi) const
{
    lo = kPitchUnity - kTuneMax * kTuneStep;
    hi = kPitchUnity + kTuneMax * kTuneStep;
    return true;
}

bool SonyUacDev::tune(const char* name, int v) const
{
    char s[8];
    int n = snprintf(s, sizeof s, "%d", v), h = ::open((tune_ + name).c_str(), O_WRONLY | O_CLOEXEC);
    if (h < 0)
        return false;
    bool ok = ::write(h, s, size_t(n)) == n;
    int e = errno;
    ::close(h);
    errno = e;
    return ok;
}

bool SonyUacDev::steer(int pitch)
{
    int d = pitch - kPitchUnity, v = std::min((std::abs(d) + kTuneStep / 2) / kTuneStep, kTuneMax);
    return tune(d > 0 ? "f_plus" : "f_minus", v) && tune("f_thresh", d > 0 ? 100 : 0);
}

}
