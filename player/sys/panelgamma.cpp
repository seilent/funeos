#include "panelgamma.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"

namespace fd {

namespace {

constexpr int kLutN = 257;

struct GammaLut {
    uint32_t entry[3][kLutN];
};
static_assert(sizeof(GammaLut) == 3084, "DISPLAY_GAMMA_T of a 32 bit kernel");

struct PqParam {
    uint32_t shp_gain;
    uint32_t sat_gain;
    uint32_t hue_adj[4];
    uint32_t sat_adj[4];
};
static_assert(sizeof(PqParam) == 40, "DISP_PQ_PARAM of a 32 bit kernel");

constexpr unsigned long kSetGammaLut = _IOW('x', 20, GammaLut);
constexpr unsigned long kGetPqParam = _IOR('x', 52, PqParam);
constexpr unsigned long kSetPqParam = _IOW('x', 18, PqParam);
static_assert(kGetPqParam == 0x80287834ul, "DISP_IOCTL_GET_PQPARAM");
static_assert(kSetPqParam == 0x40287812ul, "DISP_IOCTL_SET_PQPARAM");
constexpr auto kRefused = std::chrono::milliseconds(1000);

std::atomic<bool> g_pq{false};

uint32_t identity(int i) { return i < kLutN - 1 ? 4u * (uint32_t)i : 1023u; }

}

std::string panel_gamma_write(const char* dev, const PanelGains& gains)
{
    GammaLut lut;
    const int g[3] = {gains.red, gains.green, gains.blue};
    for (int c = 0; c < 3; c++) {
        if (g[c] < 0 || g[c] > 1000)
            return "gain " + std::to_string(g[c]) + " outside 0 to 1000";
        for (int i = 0; i < kLutN; i++)
            lut.entry[c][i] = std::min<uint32_t>(1023, (identity(i) * (uint32_t)g[c] + 500) / 1000);
    }
    int fd = ::open(dev, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return std::string(dev) + ": " + strerror(errno);
    if (!g_pq.load()) {
        PqParam pq{};
        const char* what = nullptr;
        if (ioctl(fd, kGetPqParam, &pq) != 0)
            what = "get pq param";
        else if (ioctl(fd, kSetPqParam, &pq) != 0)
            what = "set pq param";
        if (what) {
            int err = errno;
            ::close(fd);
            return std::string(dev) + ": " + what + ": " + strerror(err);
        }
        g_pq.store(true);
    }
    auto t0 = std::chrono::steady_clock::now();
    int r = ioctl(fd, kSetGammaLut, &lut);
    int err = errno;
    auto took = std::chrono::steady_clock::now() - t0;
    ::close(fd);
    if (r != 0)
        return std::string(dev) + ": set gamma lut: " + strerror(err);
    if (took >= kRefused) {
        g_pq.store(false);
        return "the display kept BLS on, table not taken";
    }
    return "";
}

bool panel_gains(const std::string& s, PanelGains& gains)
{
    const char* p = s.c_str();
    int* gs[] = {&gains.red, &gains.green, &gains.blue};
    for (int* g : gs) {
        p += strspn(p, " \t\r\n");
        size_t n = strspn(p, "0123456789");
        if (n == 0 || n > 4)
            return false;
        *g = (int)strtol(p, nullptr, 10);
        if (*g > 1000)
            return false;
        p += n;
    }
    p += strspn(p, " \t\r\n");
    return p == s.c_str() + s.size();
}

PanelGamma::~PanelGamma() { stop(); }

bool PanelGamma::open(const char* dev, const std::string& mark)
{
    stop();
    if (!*dev)
        return false;
    s_ = std::make_shared<Shared>();
    s_->dev = dev;
    s_->mark = mark;
    s_->marked = access(mark.c_str(), F_OK) == 0;
    touched_ = s_->marked;
    th_ = std::thread(run, s_);
    return true;
}

void PanelGamma::set(const PanelGains& gains)
{
    if (!s_)
        return;
    std::lock_guard<std::mutex> l(s_->mu);
    if (s_->want == gains && (s_->pending || s_->busy || (s_->known && s_->written == gains)))
        return;
    s_->want = gains;
    s_->pending = true;
    s_->cv.notify_all();
}

void PanelGamma::user(const PanelGains& gains)
{
    if (gains == user_)
        return;
    user_ = gains;
    apply();
}

void PanelGamma::dev(const std::string& path)
{
    if (!s_)
        return;
    if (access(path.c_str(), F_OK) != 0) {
        dev_on_ = false;
    } else {
        PanelGains g;
        if (!panel_gains(read_small(path), g)) {
            fprintf(stderr, "funeos: panel gamma: %s holds no three gains 0 to 1000\n", path.c_str());
            return;
        }
        dev_on_ = true;
        dev_ = g;
    }
    apply();
}

void PanelGamma::apply()
{
    if (!s_)
        return;
    const PanelGains& g = dev_on_ ? dev_ : user_;
    if (!touched_ && g == kPanelGainsIdentity)
        return;
    touched_ = true;
    set(g);
}

void PanelGamma::stop()
{
    if (!s_)
        return;
    bool done;
    {
        std::lock_guard<std::mutex> l(s_->mu);
        done = !s_->busy;
        s_->quit = true;
        s_->cv.notify_all();
    }
    if (done)
        th_.join();
    else
        th_.detach();
    s_.reset();
    dev_on_ = false;
}

void PanelGamma::run(std::shared_ptr<Shared> s)
{
    std::string logged;
    bool mark_said = false;
    std::unique_lock<std::mutex> l(s->mu);
    for (;;) {
        s->cv.wait(l, [&s] { return s->quit || s->pending; });
        if (s->quit)
            break;
        PanelGains g = s->want;
        s->pending = false;
        s->busy = true;
        l.unlock();
        auto t0 = std::chrono::steady_clock::now();
        std::string err = panel_gamma_write(s->dev.c_str(), g);
        long long ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        if (err.empty())
            log_event("funeos: panel gamma %d %d %d written in %lld ms\n", g.red, g.green, g.blue, ms);
        else if (err != logged)
            fprintf(stderr, "funeos: panel gamma: %s\n", err.c_str());
        logged = err;
        bool tint = g != kPanelGainsIdentity;
        if (err.empty() && tint != s->marked) {
            s->marked = tint ? write_atomic(s->mark, "", 0) : !(unlink(s->mark.c_str()) == 0 || errno == ENOENT);
            if (s->marked != tint && !mark_said)
                fprintf(stderr, "funeos: %s not %s\n", s->mark.c_str(), tint ? "written" : "removed");
            mark_said = s->marked != tint;
        }
        l.lock();
        s->busy = false;
        s->known = err.empty();
        if (s->known)
            s->written = g;
    }
}

}
