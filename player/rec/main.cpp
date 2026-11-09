#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/signalfd.h>
#include <time.h>
#include <unistd.h>

#include "../core/clock.h"
#include "../gfx/font.h"
#include "../gfx/present.h"
#include "flow.h"
#ifndef FD_ALSA
#include "../gfx/png.h"
#endif

using namespace fd;
using namespace fd::rec;

namespace {

using Row = fd::rec::Row;
using Rows = fd::rec::Rows;

int64_t mono() { return clock_ms(CLOCK_MONOTONIC); }

#ifndef FD_ALSA
int shot(const std::string& how, const std::string& path)
{
    Fonts fonts;
    const char* dir = getenv("BLOCKIE_REC_FONTS");
    if (!fonts.open(dir ? dir : "", {})) {
        fprintf(stderr, "pbrec: shot fonts %s not opened\n", dir ? dir : "(unset)");
        return 1;
    }
    Presenter p;
    if (!p.open("copy", false))
        return 1;
    View v;
    v.slot = 'a';
    v.abctl = v.misc = v.wipe = true;
    v.table_known = true;
    v.table.valid = true;
    v.table.cls = "ours";
    v.table.a = {15, 2, 0, 0, true};
    v.table.b = {13, 1, 1, 0, true};
    v.bcb.kind = BcbKind::Ours;
    v.bcb.reason = "menu";
    if (how == "slotb") {
        v.slot = 'b';
        v.table.a = {14, 2, 0, 0, true};
        v.table.b = {15, 1, 1, 0, true};
    } else if (how == "fallback") {
        v.bcb.reason = "fallback";
    } else if (how == "foreignwipe") {
        v.bcb = Bcb{BcbKind::Foreign, "user", Ask::Wipe};
    } else if (how == "invalid") {
        v.table = Table{};
    } else if (how == "park") {
        v.park = true;
        v.park_line = "misc unreachable";
    } else if (how != "menu" && how != "confirmwipe" && how != "writing" && how != "failed") {
        fprintf(stderr, "pbrec: shot %s, want menu, confirmwipe, slotb, fallback, foreignwipe, invalid, writing, "
                        "failed or park\n",
                how.c_str());
        return 2;
    }
    RecoveryPage page(fonts);
    Rows rows = make_rows(v);
    std::string line = slot_line(v);
    if (v.park)
        page.working(line);
    else
        page.menu(line, rows.page, rows.focus);
    if (how == "confirmwipe") {
        auto it = std::find(rows.ids.begin(), rows.ids.end(), Row::Wipe);
        if (it != rows.ids.end())
            page.tap_row((int)(it - rows.ids.begin()), 0);
    } else if (how == "writing") {
        page.working(row_title(Row::Blockie));
    } else if (how == "failed") {
        page.toast(std::string(row_title(Row::Blockie)) + " failed", "misc busy", 0);
    }
    for (int t = 0;; t = std::min(t + 16, 500)) {
        if (page.animating(t) || t >= 500)
            page.frame(t, p);
        if (t >= 500)
            break;
    }
    if (!write_png(path, p.screen())) {
        fprintf(stderr, "pbrec: cannot write %s\n", path.c_str());
        return 1;
    }
    printf("pbrec: shot %s -> %s\n", how.c_str(), path.c_str());
    return 0;
}
#endif

}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    printf("pbrec: start pid=%d pgid=%d sid=%d\n", (int)getpid(), (int)getpgrp(), (int)getsid(0));
#ifndef FD_ALSA
    if (argc == 4 && !strcmp(argv[1], "--shot"))
        return shot(argv[2], argv[3]);
#endif
    if (argc != 2 || strcmp(argv[1], "--recovery")) {
        fprintf(stderr, "usage: pbrec --recovery\n");
        return kExitUsage;
    }
    printf("pbrec: version %s\n", FUNEOS_VERSION);
    sigset_t mask;
    sigemptyset(&mask);
    for (int sig : {SIGTERM, SIGINT, SIGHUP, SIGUSR1, SIGUSR2, SIGCHLD})
        sigaddset(&mask, sig);
    sigprocmask(SIG_BLOCK, &mask, nullptr);
    signal(SIGPIPE, SIG_IGN);
    int sfd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    if (sfd < 0)
        perror("pbrec: signalfd");
    Probe probe;
    Env env = read_env([](const char* k) { return (const char*)getenv(k); }, probe);
    Fonts fonts;
    if (!fonts.open(env.fonts, {}))
        printf("pbrec: fonts %s not opened\n", env.fonts.c_str());
    Presenter p;
    ForkRunner runner;
    Flow flow(fonts, p, env, probe, runner, mono);
    flow.set_signal_fd(sfd);
    flow.start();
    if (!p.open("copy", true))
        return flow.no_presenter("open failed");
    flow.begin();
    int rc;
    while ((rc = flow.step(-1)) < 0) {
    }
    p.stop();
    return rc;
}
