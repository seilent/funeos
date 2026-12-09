#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <string>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../gfx/present.h"

using namespace fd;

namespace {

int64_t now_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

void gradient(Presenter& p, uint32_t tint)
{
    Canvas c(p.draw_target());
    for (int y = 0; y < kPortraitH; y++) {
        uint32_t v = (uint32_t)(y * 255 / (kPortraitH - 1));
        c.fill({0, y, kPortraitW, y + 1}, (v << 16 | v << 8 | v) & tint);
    }
}

int64_t pct(std::vector<int64_t> v, int p)
{
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, v.size() * (size_t)p / 100)];
}

void counts(const Presenter& p)
{
    printf("RESULT counters flips %u waits %u missed %u busy %u stale %u failed %u presenter %s\n", p.pans(),
           p.waits(), p.missed(), p.busy(), p.stale(), p.failed(), p.lost() ? "lost" : "ok");
}

int flip(int frames, bool full)
{
    Presenter p;
    if (!p.open("direct", true))
        return 1;
    p.sleep(false);
    gradient(p, 0xFFFFFF);
    p.present(kScreen);
    p.flush();
    PanDone d;
    while (p.take_done(d)) {
    }
    const int band = 64;
    Canvas c(p.draw_target());
    std::vector<int64_t> ends;
    int64_t conv = p.convert_ns();
    int64_t t0 = now_ns();
    for (int i = 0; i < frames; i++) {
        int y = i * 8 % (kPortraitH - band);
        Rect r{0, y, kPortraitW, y + band};
        if (full)
            gradient(p, i & 1 ? 0xFFFFFF : 0xFFFF00);
        c.fill(r, i & 1 ? 0xFF0000 : 0x00FF00);
        p.present(full ? kScreen : r);
        while (p.take_done(d))
            ends.push_back(d.end_ns);
    }
    p.flush();
    int64_t t1 = now_ns();
    while (p.take_done(d))
        ends.push_back(d.end_ns);
    std::vector<int64_t> gaps;
    for (size_t i = 1; i < ends.size(); i++)
        gaps.push_back(ends[i] - ends[i - 1]);
    printf("RESULT flip %s frames %d events %zu p50 %.2f ms p99 %.2f ms max %.2f ms wall %.1f ms convert %.2f ms/frame\n",
           full ? "full" : "band", frames, ends.size(), pct(gaps, 50) / 1e6, pct(gaps, 99) / 1e6,
           gaps.empty() ? 0.0 : *std::max_element(gaps.begin(), gaps.end()) / 1e6, (t1 - t0) / 1e6,
           frames ? (p.convert_ns() - conv) / 1e6 / frames : 0.0);
    conv = p.convert_ns();
    for (int i = 0; i < 10; i++)
        p.present(kScreen);
    p.flush();
    printf("RESULT convert full %.2f ms/frame (%d px)\n", (p.convert_ns() - conv) / 1e6 / 10, kPortraitW * kPortraitH);
    counts(p);
    return 0;
}

int touch_open()
{
    DIR* d = opendir("/dev/input");
    if (!d)
        return -1;
    int fd = -1;
    while (dirent* e = readdir(d)) {
        if (strncmp(e->d_name, "event", 5) != 0)
            continue;
        std::string path = std::string("/dev/input/") + e->d_name;
        int f = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (f < 0)
            continue;
        char name[128] = {};
        bool match = false;
        if (ioctl(f, EVIOCGNAME(sizeof name - 1), name) >= 0)
            for (const char* const* p = board::kInputTouch; *p && !match; p++)
                match = strstr(name, *p) != nullptr;
        if (match) {
            fd = f;
            break;
        }
        ::close(f);
    }
    closedir(d);
    return fd;
}

bool touched(int fd, int ms)
{
    input_event ev[16];
    while (read(fd, ev, sizeof ev) > 0) {
    }
    int64_t end = now_ns() + (int64_t)ms * 1000000;
    for (;;) {
        int64_t left = (end - now_ns()) / 1000000;
        if (left <= 0)
            return false;
        pollfd f{fd, POLLIN, 0};
        if (poll(&f, 1, (int)left) <= 0)
            continue;
        ssize_t n = read(fd, ev, sizeof ev);
        for (ssize_t i = 0; i * (ssize_t)sizeof ev[0] < n; i++)
            if (ev[i].type == EV_ABS)
                return true;
    }
}

int dpms(int cycles, int hold_ms, bool touch)
{
    Presenter p;
    if (!p.open("direct", true))
        return 1;
    int tfd = -1;
    if (touch && (tfd = touch_open()) < 0) {
        fprintf(stderr, "drmprobe: no %s input device\n", board::kInputTouch[0]);
        return 1;
    }
    p.sleep(false);
    gradient(p, 0xFFFFFF);
    p.present(kScreen);
    p.flush();
    PanDone d;
    while (p.take_done(d)) {
    }
    int flips = 0, touches = 0;
    for (int i = 0; i < cycles; i++) {
        int64_t a = now_ns();
        p.sleep(true);
        int64_t b = now_ns();
        usleep((useconds_t)hold_ms * 1000);
        p.sleep(false);
        gradient(p, i & 1 ? 0xFFFFFF : 0x00FFFF);
        p.present(kScreen);
        p.flush();
        int got = 0;
        while (p.take_done(d))
            got++;
        flips += got > 0;
        printf("drmprobe: cycle %d off %.1f ms flip %s", i + 1, (b - a) / 1e6, got ? "ok" : "none");
        if (touch) {
            printf(", touch the panel\n");
            fflush(stdout);
            bool t = touched(tfd, 10000);
            touches += t;
            printf("drmprobe: cycle %d touch %s", i + 1, t ? "ok" : "none");
        }
        printf("\n");
        fflush(stdout);
    }
    printf("RESULT dpms cycles %d flips %d", cycles, flips);
    if (touch)
        printf(" touches %d", touches);
    printf("\n");
    counts(p);
    if (tfd >= 0)
        ::close(tfd);
    return flips == cycles && (!touch || touches == cycles) ? 0 : 1;
}

}

int main(int argc, char** argv)
{
    std::string what = argc > 1 ? argv[1] : "";
    if (what == "flip")
        return flip(argc > 2 ? atoi(argv[2]) : 600, argc > 3 && strcmp(argv[3], "full") == 0);
    if (what == "dpms")
        return dpms(argc > 2 ? atoi(argv[2]) : 10, argc > 3 ? atoi(argv[3]) : 1000,
                    argc > 4 && strcmp(argv[4], "touch") == 0);
    fprintf(stderr, "usage: funeos-drmprobe flip [frames] [band|full]\n"
                    "       funeos-drmprobe dpms [cycles] [hold ms] [touch]\n");
    return 2;
}
