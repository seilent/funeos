#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <sys/signalfd.h>
#include <time.h>
#include <unistd.h>

#include "../core/clock.h"
#include "../gfx/font.h"
#include "../gfx/present.h"
#include "../gfx/rscratch.h"
#include "../ui/accent.h"
#include "../ui/size.h"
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
RecState shot_state()
{
    RecState s;
    s.known = true;
    s.root = "yes";
    s.card = "/dev/mmcblk1";
    s.card_bytes = 31914983424ull;
    s.card_cid = "1b534d4542315154";
    s.p4 = "yes";
    s.mtp = "off";
    s.mounts = {{"/dev/mmcblk1p3", "off", "ro.rw", "blockie os"}, {"/dev/mmcblk1p4", "off", "ro.rw", "blockie data"}};
    return s;
}

const char* const kShots[] = {"menu", "confirmwipe", "slotb", "fallback", "foreignwipe", "invalid", "writing", "failed",
                              "park", "noslot", "tools", "install", "installcard", "rootold", "statefail",
                              "statefailinstall", "erase", "progress40", "progressdots", "progresspaused",
                              "progresswake", "progressend", "done", "failedlong", "stopped", "norow", "mount",
                              "mountdialog", "mountsure", "mounthead", "mountlong", "bcblong", "reasonlong",
                              "slotahost", "fourpivots", "confirmblockie"};
const char* const kMotions[] = {"motion-pivot", "motion-pivotdrag", "motion-dialog", "motion-toast", "motion-glow",
                                "motion-dots", "motion-push", "motion-pop", "motion-flash",
                                "motion-scroll", "motion-fling", "motion-flashmount"};

int shot(const std::string& how, const std::string& path)
{
    bool still = std::find(std::begin(kShots), std::end(kShots), how) != std::end(kShots);
    bool motion = std::find(std::begin(kMotions), std::end(kMotions), how) != std::end(kMotions);
    if (!still && !motion) {
        std::string all;
        for (const char* n : kShots)
            all += std::string(all.empty() ? "" : ", ") + n;
        for (const char* n : kMotions)
            all += std::string(", ") + n;
        fprintf(stderr, "pbrec: shot %s, want %s\n", how.c_str(), all.c_str());
        return 2;
    }
    RasterScratch scratch;
    if (!scratch.ok())
        return 1;
    scratch.bind();
    Fonts fonts;
    const char* dir = getenv("BLOCKIE_REC_FONTS");
    if (!fonts.open(dir ? dir : "", {})) {
        fprintf(stderr, "pbrec: shot fonts %s not opened\n", dir ? dir : "(unset)");
        return 1;
    }
    set_accent_off(motion);
    Presenter p;
    if (!p.open(kPresentMode, false))
        return 1;
    View v;
    v.slot = 'a';
    v.abctl = v.misc = v.wipe = v.keys_return = true;
    v.table_known = true;
    v.table.valid = true;
    v.table.cls = "ours";
    v.table.a = {15, 2, 0, 0, true};
    v.table.b = {13, 1, 1, 0, true};
    v.bcb.kind = BcbKind::Ours;
    v.bcb.reason = "menu";
    v.tools = {true, true, true, true, true};
    v.rs = shot_state();
    if (how == "slotb" || how == "confirmblockie") {
        v.slot = 'b';
        v.table.a = {14, 2, 0, 0, true};
        v.table.b = {15, 1, 1, 0, true};
    } else if (how == "fallback") {
        v.bcb.reason = "fallback";
    } else if (how == "slotahost") {
        v.keys_return = false;
    } else if (how == "foreignwipe") {
        v.bcb = Bcb{BcbKind::Foreign, "user", Ask::Wipe};
    } else if (how == "bcblong") {
        v.bcb = Bcb{BcbKind::Foreign, "factory_reset_requested_by_user1", Ask::Wipe};
    } else if (how == "invalid") {
        v.table = Table{};
    } else if (how == "park" || how == "noslot") {
        v.park = true;
        v.park_line = how == "park" ? "misc unreachable" : "no bootable slot";
    } else if (how == "install" || how == "installcard") {
        v.bcb.reason = "install";
        v.rs.root = "no";
        if (how == "install")
            v.rs.card.clear();
    } else if (how == "rootold") {
        v.rs.root = "old";
    } else if (how == "statefail" || how == "statefailinstall") {
        v.rs = RecState{};
        if (how == "statefailinstall")
            v.bcb.reason = "install";
    }
    HubPage page(fonts);
    Rows rows = make_rows(v);
    if (how == "fourpivots")
        for (Pivot pv : {Pivot::Install, Pivot::Android}) {
            Item it = rows.page[0];
            it.pivot = pv;
            rows.page.push_back(it);
        }
    std::string line = slot_line(v);
    if (v.park)
        page.park(line);
    else
        page.hub(line, rows.page, rows.focus);
    auto at = [&](Row r) {
        auto it = std::find(rows.ids.begin(), rows.ids.end(), r);
        return it == rows.ids.end() ? -1 : (int)(it - rows.ids.begin());
    };
    Progress pr;
    pr.header = engine_page("erase-card");
    pr.step = step_word("erase");
    auto ended = [&](const std::string& word, const std::string& sub, int64_t t) {
        page.hub(line, rows.page, at(Row::EraseCard));
        page.toast(engine_title("erase-card") + " " + word, sub, t);
    };
    int64_t end = 500;
    std::function<void(int64_t)> drive;
    if (how == "confirmwipe") {
        page.tap_row(at(Row::Wipe), 0);
    } else if (how == "confirmblockie") {
        page.tap_row(at(Row::Blockie), 0);
    } else if (how == "writing") {
        page.working("switching to blockie");
    } else if (how == "failed") {
        page.toast(std::string(row_title(Row::Blockie)) + " failed", "misc busy", 0);
    } else if (how == "tools") {
        page.switch_pivot(Pivot::Tools, 0);
    } else if (how == "erase") {
        page.switch_pivot(Pivot::Tools, 0);
        drive = [&](int64_t t) {
            if (t == 304)
                page.tap_row(at(Row::EraseCard), t);
        };
        end = 800;
    } else if (how == "progress40" || how == "progresswake" || how == "progresspaused") {
        pr.total = 31914983424ull;
        pr.done = pr.total * 2 / 5;
        pr.count = how == "progresspaused" ? "paused" : count_word(pr.done, pr.total);
        page.progress(pr);
        if (how == "progresswake") {
            page.dark(0);
            drive = [&](int64_t t) {
                if (t == 208)
                    page.light(t);
            };
        }
    } else if (how == "progressdots") {
        page.progress(pr);
        end = 1500;
    } else if (how == "norow") {
        Progress none;
        none.header = "recovery";
        page.progress(none);
        end = 1500;
    } else if (how == "progressend") {
        page.progress(pr);
        page.dark(0);
        drive = [&](int64_t t) {
            if (t == 304) {
                page.light(t);
                ended("done", "", t);
            }
        };
        end = 800;
    } else if (how == "done") {
        ended("done", "", 0);
    } else if (how == "failedlong") {
        ended("failed", "no deployment", 0);
    } else if (how == "reasonlong") {
        ended("failed",
              "card write failed at block 1048576 of 62333952 after 3 tries, each retry answered with an io error", 0);
    } else if (how == "stopped") {
        ended("failed", "did not finish", 0);
    } else if (!how.compare(0, 5, "mount")) {
        RecState rs = v.rs;
        if (how == "mountlong" && rs.mounts.size() > 1)
            rs.mounts[1].name = "blockie data partition with a long label";
        page.hub(line, rows.page, at(Row::Mount));
        page.open_page(row_title(Row::Mount), mount_items(rs), at(Row::Mount), 0);
        drive = [&](int64_t t) {
            if (t == 1104 && how == "mountdialog")
                page.tap_row(1, t);
            if (t == 1104 && how == "mountsure")
                page.tap_row(0, t);
            if (t == 1504 && how == "mountsure")
                page.item(1, t);
            if (t == 1104 && how == "mounthead")
                page.event({Ev::VolUp, t}, t);
        };
        end = how == "mount" || how == "mountlong" ? 1100 : 2100;
    }
    if (motion) {
        int frames = 90;
        std::function<void(int, int64_t)> at_frame;
        fx y2 = tok::page_contentTop + sz().settingsPitch * 2 + sz().settingsPitch / 2;
        if (how == "motion-pivot") {
            at_frame = [&](int n, int64_t t) {
                if (n == 6)
                    page.switch_pivot(Pivot::Tools, t);
            };
        } else if (how == "motion-pivotdrag") {
            at_frame = [&](int n, int64_t t) {
                fx x = fx_int(180) - fx_int(20 * std::clamp(n - 6, 0, 6));
                if (n == 6)
                    page.event({Ev::TouchDown, t, x, y2}, t);
                else if (n > 6 && n <= 12)
                    page.event({Ev::TouchMove, t, x, y2}, t);
                else if (n == 13)
                    page.event({Ev::TouchUp, t, x, y2}, t);
            };
        } else if (how == "motion-dialog") {
            at_frame = [&](int n, int64_t t) {
                if (n == 6)
                    page.tap_row(at(Row::Android), t);
            };
        } else if (how == "motion-toast") {
            frames = 270;
            at_frame = [&](int n, int64_t t) {
                if (n == 6)
                    page.toast(std::string(row_title(Row::Blockie)) + " failed", "misc busy", t);
            };
        } else if (how == "motion-glow") {
            frames = 36;
            at_frame = [&](int n, int64_t t) {
                if (n == 6)
                    page.event({Ev::TouchDown, t, canvas_w() / 2, y2}, t);
            };
        } else if (how == "motion-flash") {
            page.hub(line, rows.page, at(Row::UsbStorage));
            frames = 24;
            at_frame = [&](int n, int64_t t) {
                if (n == 6)
                    page.event({Ev::PowerTap, t}, t);
            };
        } else if (how == "motion-scroll") {
            frames = 30;
            at_frame = [&](int n, int64_t t) {
                if (n == 6)
                    for (int i = 0; i < 3; i++)
                        page.event({Ev::VolDown, t}, t);
            };
        } else if (how == "motion-flashmount") {
            page.hub(line, rows.page, at(Row::Mount));
            page.open_page(row_title(Row::Mount), mount_items(v.rs), at(Row::Mount), -2000);
            frames = 24;
            at_frame = [&](int n, int64_t t) {
                if (n == 6)
                    page.event({Ev::PowerTap, t}, t);
            };
        } else if (how == "motion-fling") {
            RecState rs = v.rs;
            MountLine m = rs.mounts.empty() ? MountLine{} : rs.mounts[0];
            rs.mounts.clear();
            for (int i = 1; i <= 8; i++) {
                m.node = "/dev/mmcblk1p" + std::to_string(i);
                m.name = "part " + std::to_string(i);
                rs.mounts.push_back(m);
            }
            page.hub(line, rows.page, at(Row::Mount));
            page.open_page(row_title(Row::Mount), mount_items(rs), at(Row::Mount), -2000);
            frames = 60;
            fx y = page.sub_y(5);
            at_frame = [&, y](int n, int64_t t) {
                fx x = canvas_w() / 2;
                if (n == 6)
                    page.event({Ev::TouchDown, t, x, y}, t);
                else if (n > 6 && n <= 10)
                    page.event({Ev::TouchMove, t, x, y - fx_int(12 * (n - 6))}, t);
                else if (n == 11)
                    page.event({Ev::TouchUp, t, x, y - fx_int(48)}, t);
            };
        } else if (how == "motion-push" || how == "motion-pop") {
            page.hub(line, rows.page, at(Row::Mount));
            if (how == "motion-pop")
                page.open_page(row_title(Row::Mount), mount_items(v.rs), at(Row::Mount), -2000);
            at_frame = [&](int n, int64_t t) {
                if (n == 6 && how == "motion-push")
                    page.open_page(row_title(Row::Mount), mount_items(v.rs), at(Row::Mount), t);
                if (n == 6 && how == "motion-pop")
                    page.back(t);
            };
        } else {
            frames = 270;
            page.progress(pr);
        }
        for (int n = 0; n <= frames; n++) {
            int64_t t = (int64_t)n * 1000 / 60;
            if (at_frame)
                at_frame(n, t);
            page.frame(t, p);
            char name[32];
            snprintf(name, sizeof name, "/f%04d.png", n);
            if (!write_png(path + name, p.screen())) {
                fprintf(stderr, "pbrec: cannot write %s%s\n", path.c_str(), name);
                return 1;
            }
        }
    } else {
        for (int64_t t = 0;; t += 16) {
            if (drive)
                drive(t);
            bool last = t >= end;
            if (page.animating(t) || last)
                page.frame(t, p);
            if (last)
                break;
        }
        if (!write_png(path, p.screen())) {
            fprintf(stderr, "pbrec: cannot write %s\n", path.c_str());
            return 1;
        }
    }
    printf("pbrec: shot %s -> %s%s\n", how.c_str(), path.c_str(), motion ? ", frames at 60 fps" : "");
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
    RasterScratch scratch;
    if (!scratch.ok())
        return 1;
    scratch.bind();
    Fonts fonts;
    if (!fonts.open(env.fonts, {})) {
        printf("pbrec: fonts %s not opened\n", env.fonts.c_str());
        return 1;
    }
    Presenter p;
    ForkRunner runner;
    Flow flow(fonts, p, env, probe, runner, mono);
    flow.set_signal_fd(sfd);
    flow.start();
    printf("%s\n", pin_cpus(probe.sys, [](const cpu_set_t& s) { return sched_setaffinity(0, sizeof s, &s); }).c_str());
    if (!p.open(kPresentMode, true))
        return flow.no_presenter("open failed");
    flow.begin();
    int rc;
    while ((rc = flow.step(-1)) < 0) {
    }
    p.stop();
    return rc;
}
