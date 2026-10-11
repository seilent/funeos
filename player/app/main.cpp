#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../core/input.h"
#include "../core/markers.h"
#include "../gfx/font.h"
#include "../gfx/png.h"
#include "../gfx/present.h"
#include "../ui/app.h"

using namespace fd;

namespace {

constexpr int64_t kFrameNs = 16666667;
constexpr int kStep = 16;

int64_t now_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

std::string env(const char* k, const char* def)
{
    const char* v = getenv(k);
    return v && *v ? v : def;
}

bool is_dir(const std::string& p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string exe_dir()
{
    char buf[512];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0)
        return ".";
    buf[n] = 0;
    char* s = strrchr(buf, '/');
    if (s)
        *s = 0;
    return buf;
}

long rss_kb()
{
    FILE* f = fopen("/proc/self/status", "r");
    if (!f)
        return -1;
    char line[256];
    long kb = -1;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "VmRSS: %ld", &kb) == 1)
            break;
    fclose(f);
    return kb;
}

struct PhaseStats {
    std::vector<int> work_us;
    std::vector<int> gap_us;
    int64_t span_ns = 0;
};

struct Stats {
    bool on = false;
    PhaseStats ph[6];
    int64_t last_end = -1;
    Phase last_phase = Phase::Home;

    void add(Phase p, int64_t t0, int64_t t1)
    {
        if (!on)
            return;
        PhaseStats& s = ph[(int)p];
        s.work_us.push_back((int)((t1 - t0) / 1000));
        if (last_end >= 0 && last_phase == p && t1 - last_end < 100000000) {
            s.gap_us.push_back((int)((t1 - last_end) / 1000));
            s.span_ns += t1 - last_end;
        }
        last_end = t1;
        last_phase = p;
    }

    static void line(const char* what, std::vector<int> v)
    {
        if (v.empty())
            return;
        std::sort(v.begin(), v.end());
        long long sum = 0;
        for (int x : v)
            sum += x;
        auto ms = [](long long us) { return std::to_string(us / 1000) + "." + std::to_string(us % 1000 / 100); };
        printf("  %-6s avg %s p50 %s p95 %s max %s ms\n", what, ms(sum / (long long)v.size()).c_str(),
               ms(v[v.size() / 2]).c_str(), ms(v[v.size() * 95 / 100]).c_str(), ms(v.back()).c_str());
    }

    void print(const Presenter& p)
    {
        if (!on)
            return;
        printf("RESULT present %s rss %ld kB\n", p.describe().c_str(), rss_kb());
        for (int i = 0; i < 6; i++) {
            PhaseStats& s = ph[i];
            if (s.work_us.empty())
                continue;
            long long fps10 = s.span_ns > 0 ? (long long)s.gap_us.size() * 10000000000LL / s.span_ns : 0;
            int late = 0;
            for (int g : s.gap_us)
                if (g > 20833)
                    late++;
            printf("RESULT %s: %zu frames, %lld.%lld fps, %d late\n", phase_name((Phase)i), s.work_us.size(),
                   fps10 / 10, fps10 % 10, late);
            line("work", s.work_us);
            line("frame", s.gap_us);
        }
    }
};

struct Step {
    int at;
    int what;
};

enum { SCw, SCcw, SPress, SRelease, SPrev };

std::vector<Step> auto_script(int cycles)
{
    std::vector<Step> s;
    for (int k = 0; k < cycles; k++) {
        int b = 1500 + k * 4200;
        s.push_back({b, SCw});
        s.push_back({b + 400, SCw});
        s.push_back({b + 800, SCcw});
        s.push_back({b + 1200, SCcw});
        s.push_back({b + 1600, SPress});
        s.push_back({b + 1680, SRelease});
        s.push_back({b + 3400, SPrev});
    }
    return s;
}

void apply_step(int what, int64_t ms, Input& in, std::vector<Event>& out)
{
    switch (what) {
    case SCw:
        out.push_back({Ev::KnobCw, ms});
        break;
    case SCcw:
        out.push_back({Ev::KnobCcw, ms});
        break;
    case SPress:
        in.knob().press(ms, out);
        break;
    case SRelease:
        in.knob().release(ms, out);
        break;
    case SPrev:
        out.push_back({Ev::Prev, ms});
        break;
    }
}

int run_shot(Fonts& fonts, const std::string& path, const std::string& screen)
{
    Presenter p;
    if (!p.open(env("FD_PRESENT", "warp+kick"), false))
        return 1;
    App app(fonts);
    app.start(0);
    int sel = -1, back = -1, end = 1000;
    std::string kind = screen.substr(0, screen.find(':'));
    int at = screen.find(':') == std::string::npos ? 0 : atoi(screen.c_str() + screen.find(':') + 1);
    if (kind == "hub") {
        sel = 1000;
        end = 3000;
    } else if (kind == "t2") {
        sel = 1000;
        end = 1000 + at;
    } else if (kind == "t4") {
        sel = 1000;
        back = 3000;
        end = 3000 + at;
    } else if (kind != "home") {
        fprintf(stderr, "funeos: FUNEOS_SHOT_SCREEN is home, hub, t2:MS or t4:MS\n");
        return 2;
    }
    for (int t = 0;; t = std::min(t + kStep, end)) {
        if (sel >= 0 && t >= sel) {
            app.select(sel);
            sel = -1;
        }
        if (back >= 0 && t >= back) {
            app.back(back);
            back = -1;
        }
        if (app.animating())
            app.frame(t, p);
        if (t >= end)
            break;
    }
    if (!write_png(path, p.screen())) {
        fprintf(stderr, "funeos: cannot write %s\n", path.c_str());
        return 1;
    }
    printf("funeos: %s phase %s focus %d -> %s\n", screen.c_str(), phase_name(app.phase()), app.focus(), path.c_str());
    return 0;
}

}

int main(int argc, char** argv)
{
    bool safe = argc > 1 && strcmp(argv[1], "--safe") == 0;
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, nullptr, _IOLBF, 0);

    std::string font_dir = env("FUNEOS_FONTS", "/usr/share/funeos/fonts");
    if (!getenv("FUNEOS_FONTS") && !is_dir(font_dir))
        font_dir = exe_dir() + "/fonts";
    std::string fall = env("FUNEOS_FALLBACK_DIR", "/usr/resource/fonts");
    Fonts fonts;
    if (!fonts.open(font_dir, {fall + "/default.otf", fall + "/Korean.ttf"}))
        return 1;

    std::string shot = env("FUNEOS_SHOT", "");
    if (!shot.empty())
        return run_shot(fonts, shot, env("FUNEOS_SHOT_SCREEN", "home"));

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGHUP);
    sigprocmask(SIG_BLOCK, &mask, nullptr);
    int sfd = signalfd(-1, &mask, SFD_CLOEXEC);

    Presenter p;
    if (!p.open(env("FD_PRESENT", "warp+kick"), env("FD_FB", "") != "mem"))
        return 1;
    Input in;
    in.open_all(getenv("FUNEOS_TOUCHLOG") != nullptr);
    Markers mk;
    mk.start(env("FUNEOS_RUN_DIR", "/tmp"), env("FUNEOS_DEV_DIR", "/data/funeos/dev") + "/healthy_s",
             env("FUNEOS_DATA_DIR", "/data/funeos") + "/clean");

    int cycles = atoi(env("FUNEOS_AUTO", "0").c_str());
    int secs = atoi(env("FUNEOS_SECS", "0").c_str());
    std::vector<Step> script = auto_script(cycles);
    size_t next_step = 0;
    Stats st;
    st.on = cycles > 0 || getenv("FUNEOS_STATS");

    int ep = epoll_create1(EPOLL_CLOEXEC);
    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    int hfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (sfd < 0 || ep < 0 || tfd < 0 || hfd < 0) {
        perror("funeos: event setup");
        return 1;
    }
    auto watch = [&](int fd) {
        epoll_event e{};
        e.events = EPOLLIN;
        e.data.fd = fd;
        epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e);
    };
    watch(sfd);
    watch(tfd);
    watch(hfd);
    for (int fd : in.fds())
        watch(fd);
    itimerspec hb{};
    hb.it_value.tv_sec = 2;
    hb.it_interval.tv_sec = 2;
    timerfd_settime(hfd, 0, &hb, nullptr);

    int64_t t0 = now_ns();
    int64_t start_ms = t0 / 1000000;
    App app(fonts);
    app.start(start_ms);
    printf("funeos: present %s, fonts %s, healthy after %d s%s\n", p.describe().c_str(), font_dir.c_str(),
           mk.healthy_s(), safe ? ", safe" : "");

    int64_t frame_target = 0;
    bool armed = false, first = true, running = true;
    std::vector<Event> evs;
    auto arm = [&](int64_t now) {
        if (armed)
            return;
        int64_t t = std::max(frame_target + kFrameNs, now);
        itimerspec its{};
        its.it_value.tv_sec = t / 1000000000;
        its.it_value.tv_nsec = t % 1000000000;
        timerfd_settime(tfd, TFD_TIMER_ABSTIME, &its, nullptr);
        frame_target = t;
        armed = true;
    };
    arm(t0);

    while (running) {
        int64_t now = now_ns();
        int64_t nms = now / 1000000;
        int timeout = -1;
        auto limit = [&](int64_t at_ms) {
            int d = (int)std::clamp<int64_t>(at_ms - nms, 0, 60000);
            timeout = timeout < 0 ? d : std::min(timeout, d);
        };
        if (in.deadline() >= 0)
            limit(in.deadline());
        if (next_step < script.size())
            limit(start_ms + script[next_step].at);
        else if (cycles > 0)
            limit(start_ms + script.back().at + 1500);
        if (secs > 0)
            limit(start_ms + secs * 1000);
        epoll_event ev[8];
        int n = epoll_wait(ep, ev, 8, timeout);
        now = now_ns();
        nms = now / 1000000;
        bool frame = false;
        for (int i = 0; i < n; i++) {
            int fd = ev[i].data.fd;
            if (fd == sfd) {
                signalfd_siginfo si;
                if (read(sfd, &si, sizeof si) == sizeof si) {
                    if (si.ssi_signo == SIGTERM)
                        mk.stop();
                    running = false;
                }
            } else if (fd == tfd) {
                uint64_t x;
                if (read(tfd, &x, sizeof x) > 0)
                    frame = true;
                armed = false;
            } else if (fd == hfd) {
                uint64_t x;
                if (read(hfd, &x, sizeof x) > 0)
                    mk.heartbeat(nms);
            } else if (!in.read(fd, evs)) {
                epoll_ctl(ep, EPOLL_CTL_DEL, fd, nullptr);
            }
        }
        in.tick(nms, evs);
        while (next_step < script.size() && nms >= start_ms + script[next_step].at) {
            apply_step(script[next_step].what, nms, in, evs);
            next_step++;
        }
        for (const Event& e : evs)
            app.event(e, nms);
        evs.clear();
        if (cycles > 0 && next_step == script.size() && nms >= start_ms + script.back().at + 1500)
            running = false;
        if (secs > 0 && nms >= start_ms + secs * 1000)
            running = false;
        if (frame && app.animating()) {
            Phase ph = app.phase();
            int64_t a = now_ns();
            app.frame(a / 1000000, p);
            int64_t b = now_ns();
            st.add(ph, a, b);
            if (first) {
                mk.first_frame(b / 1000000);
                first = false;
            }
        }
        if (app.animating())
            arm(now_ns());
    }
    st.print(p);
    printf("funeos: exit, heartbeat %u\n", mk.seq());
    return 0;
}
