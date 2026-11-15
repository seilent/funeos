#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../core/clock.h"
#include "../core/crash.h"
#include "../gfx/present.h"
#include "../gfx/shape.h"
#include "../sys/backlight.h"
#include "../ui/tokens.h"
#include "rescue.h"
#ifndef FD_ALSA
#include "../gfx/png.h"
#endif

using namespace fd;

namespace {

std::string env(const char* k, const std::string& d)
{
    const char* v = getenv(k);
    return v && *v ? v : d;
}

int64_t mono() { return clock_ms(CLOCK_MONOTONIC); }

void sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }

std::string exe_dir()
{
    char buf[512];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0)
        return ".";
    buf[n] = 0;
    char* s = strrchr(buf, '/');
    return s ? std::string(buf, (size_t)(s - buf)) : ".";
}

bool open_fonts(Fonts& fonts)
{
    std::string dir = env("FUNEOS_FONTS", "/usr/share/funeos/fonts");
    struct stat st;
    if (!getenv("FUNEOS_FONTS") && (stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)))
        dir = exe_dir() + "/fonts";
    std::string fall = env("FUNEOS_FALLBACK_DIR", "/usr/resource/fonts");
    return fonts.open(dir, {fall + "/default.otf", fall + "/Korean.ttf"}, rtl_faces(dir));
}

int usage()
{
    fprintf(stderr, "usage: funeos-rescue --held [--logo]\n"
                    "       funeos-rescue --rescue ENTRY [--why WHY] [--ums] [--logo]\n"
#ifndef FD_ALSA
                    "       funeos-rescue --shot PATH PAGE\n"
#endif
    );
    return 64;
}

int loop(Fonts& fonts, const RescueEnv& re, const RescueArgs& a)
{
    sigset_t mask;
    sigemptyset(&mask);
    for (int sig : {SIGTERM, SIGINT, SIGHUP, SIGUSR1})
        sigaddset(&mask, sig);
    sigprocmask(SIG_BLOCK, &mask, nullptr);
    int sfd = signalfd(-1, &mask, SFD_CLOEXEC);
    int ep = epoll_create1(EPOLL_CLOEXEC);
    if (sfd < 0 || ep < 0) {
        perror("funeos-rescue: event setup");
        return 1;
    }
    Presenter p;
    if (!p.open(env("FD_PRESENT", "warp+kick"), env("FD_FB", "") != "mem"))
        return 1;
    Input in(KeyUse::Menu);
    in.open_all(false);
    auto watch = [&](int fd) {
        epoll_event e{};
        e.events = EPOLLIN;
        e.data.fd = fd;
        epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e);
    };
    watch(sfd);
    if (p.event_fd() >= 0)
        watch(p.event_fd());
    std::vector<int> down;
    for (int fd : in.fds()) {
        watch(fd);
        for (int c : keys_down(fd, nullptr))
            down.push_back(c);
    }
    int64_t now = mono();
    ignore_held(in, down, now);
    Backlight bl;
    bl.open(re.root + board::kBacklight + "/brightness");
    bl.percent(tok::settings_brightnessDefault >> 16);
    bl.on();
    Rescue r(fonts, re, a, mono);
    r.open(now);
    printf("funeos-rescue: %s, entry %s%s\n", FUNEOS_VERSION, a.entry.c_str(), a.ums ? ", usb storage" : "");
    bool dimmed = false;
    int sig = 0;
    std::vector<Event> evs;
    while (!sig && !r.done()) {
        now = mono();
        int64_t at = r.wake_at(now), held = in.deadline();
        if (held >= 0)
            at = std::min(at, held);
        int timeout = (int)std::clamp<int64_t>(at - now, 0, 60000);
        if (!dimmed && r.page().animating(now))
            timeout = std::min(timeout, (int)std::max<int64_t>(1, p.period_us() / 1000));
        epoll_event ev[8];
        int n = epoll_wait(ep, ev, 8, timeout);
        now = mono();
        evs.clear();
        for (int i = 0; i < n; i++) {
            int fd = ev[i].data.fd;
            if (fd == sfd) {
                signalfd_siginfo si;
                if (read(sfd, &si, sizeof si) != sizeof si)
                    continue;
                if (si.ssi_signo == SIGUSR1) {
                    p.flush();
                    if (!r.dump(p.screen()))
                        fprintf(stderr, "funeos-rescue: frame dump not written\n");
                } else {
                    sig = (int)si.ssi_signo;
                }
            } else if (fd == p.event_fd()) {
                uint64_t x;
                ssize_t got = read(fd, &x, sizeof x);
                (void)got;
                rescue_drain(p);
            } else {
                in.read(fd, evs);
            }
        }
        in.tick(now, evs);
        for (const Event& e : evs)
            r.event(e, now);
        r.tick(now);
        if (r.dark() != dimmed) {
            dimmed = r.dark();
            if (dimmed) {
                bl.off();
                p.sleep(true);
            } else {
                p.sleep(false);
                bl.on();
            }
        }
        if (!dimmed)
            rescue_frame(r, p, now);
    }
    r.quit();
    if (dimmed) {
        p.sleep(false);
        bl.on();
    }
    p.stop();
    if (sig) {
        printf("funeos-rescue: signal %d\n", sig);
        return 128 + sig;
    }
    printf("funeos-rescue: exit %d\n", r.exit_code());
    return r.exit_code();
}

#ifndef FD_ALSA
int shot(Fonts& fonts, const std::string& path, const std::string& name)
{
    Presenter p;
    if (!p.open(env("FD_PRESENT", "warp+kick"), false))
        return 1;
    RecoveryPage page(fonts);
    RescueView v;
    v.card = v.card_rw = v.data = true;
    v.backups = 2;
    v.images = 3;
    v.k = RescueK::Flash;
    v.k_version = "v0.5.0";
    for (const SetSpec& sp : rescueset_specs())
        v.set_values.push_back({sp.key, rescueset_word(sp, sp.def)});
    std::string form = name, line;
    size_t dash = name.find('-');
    std::string head = name.substr(0, dash), tail = dash == std::string::npos ? "" : name.substr(dash + 1);
    const RescueRow* ask = head == "confirm" ? rescue_row(tail.c_str()) : nullptr;
    const SetSpec* sheet = head == "sheet" ? rescueset_spec(tail) : nullptr;
    if ((head == "confirm" && !ask) || (head == "sheet" && !sheet)) {
        fprintf(stderr, "funeos-rescue: shot %s names no row\n", name.c_str());
        return 2;
    }
    if (ask)
        head = ask->page == RescuePage::Data       ? "data"
               : ask->page == RescuePage::Settings ? "settings"
               : ask->page == RescuePage::Reset    ? "reset"
               : ask->page == RescuePage::Usb     ? "usb"
               : ask->page == RescuePage::Backups ? "backups"
                                                  : "top";
    if (sheet)
        head = "settings";
    RescuePage at = head == "settings"   ? RescuePage::Settings
                    : head == "data"     ? RescuePage::Data
                    : head == "reset"    ? RescuePage::Reset
                    : head == "usb"      ? RescuePage::Usb
                    : head == "firmware" ? RescuePage::Firmware
                    : head == "images"   ? RescuePage::Images
                    : head == "backups"  ? RescuePage::Backups
                    : head == "storage"  ? RescuePage::Storage
                                         : RescuePage::Top;
    RescueArgs a;
    if (head == "top")
        a.entry = tail.empty() || tail == "nostart" ? "key" : tail;
    if (tail == "nostart")
        v.start = false;
    if (tail == "gate")
        a.why = "v1.upt does not check";
    if (tail == "keepold")
        v.kept_two = true;
    if (tail == "nocard")
        v.card = v.card_rw = false;
    if (tail == "nodata")
        v.data = false;
    if (tail == "on")
        v.usb_on = true;
    if (tail == "older")
        v.k_version = "older v0.4.1";
    if (tail == "restore")
        v.k = RescueK::Restore;
    if (tail == "stock")
        v.k = RescueK::Stock;
    std::vector<ImageRow> imgs = {{"", "v1-v0.5.0.upt", "v0.5.0", 0, false},
                                  {"", "fw/v1-v0.5.1.upt", "v0.5.1", 0, true},
                                  {"", "old/v1-v0.4.1.upt", "v0.4.1", 6, false}};
    if (tail == "more")
        for (int i = 2; i < 8; i++)
            imgs.push_back({"", "fw/v1-v0.3." + std::to_string(i) + ".upt", "v0.3." + std::to_string(i), 6, false});
    std::vector<RecoveryPage::Row> rows;
    if (at == RescuePage::Images || at == RescuePage::Backups) {
        std::vector<RecoveryPage::Row> items;
        if (at == RescuePage::Images) {
            items.push_back({"update", "update.upt", RecoveryPage::Act::None, {}, "remove on a computer"});
            for (const ImageRow& m : imgs) {
                items.push_back({"image", m.name, RecoveryPage::Act::Row, {image_title(m)}, image_value(m), {},
                                 "update firmware", "keep firmware", image_body(fonts, m, v.k_version)});
                if (m.rc == 6 || m.test)
                    items.back().sub = kSettingsBack;
            }
            line = "2 not listed";
        } else {
            for (const char* n : {"v1-20261114-101500.tar", "v1-20261101-213000.tar"}) {
                RecoveryPage::Row r = rescue_page_row(*rescue_row("restoretar"));
                r.id = "backuptar";
                r.title = backup_name(n);
                r.body = r.title;
                items.push_back(r);
            }
        }
        rows = rescue_list(items, 0);
        for (const RecoveryPage::Row& r : rescue_rows(at, v))
            rows.push_back(r);
    } else {
        rows = rescue_rows(at, v);
        if (at == RescuePage::Top)
            line = rescue_top_line(a, v.start, false);
        if (at == RescuePage::Storage)
            line = "usb storage on. eject the card on the computer, then stop";
        if (at == RescuePage::Settings)
            line = kSettingsLine;
        if (at == RescuePage::Data && v.kept_two)
            line = "a restore or reset was cut off. two copies are kept";
        if (tail == "nocard")
            line = card_line({"ro", "card has errors, START FUNEOS repairs it"});
        if (tail == "nodata")
            line = "internal storage not ready";
        if (at == RescuePage::Firmware && v.k == RescueK::Stock)
            line = "no K for v1";
    }
    int focus = 0;
    if (at == RescuePage::Top && (tail == "crash" || tail == "gate"))
        for (int i = 0; i < (int)rows.size(); i++)
            if (strcmp(rows[(size_t)i].id, "safe") == 0)
                focus = i;
    page.menu(rescue_page_header(at), line, rows, focus);
    if (tail == "confirm" || ask) {
        std::string want = ask && std::string(ask->id) == "restoretar" ? "backuptar" : ask ? ask->id : "";
        for (int i = 0; i < (int)rows.size(); i++)
            if (!rows[(size_t)i].asks.empty() && (want.empty() || want == rows[(size_t)i].id)) {
                page.tap_row(i, 0);
                break;
            }
    } else if (head == "working") {
        page.status_page("recovery", tail == "still" ? "still working 12 s" : "working",
                         {{"backup to card", "funeos/eq/custom.ini"}});
    } else if (head == "toast") {
        VerbDone d;
        d.rc = tail == "fail" ? 1 : 0;
        d.out = tail == "fail" ? "datafw: data dir busy\n"
                               : "datafw: backup v1-20261114-101500.tar, md5 0f3c9a71, 18 files\n";
        std::string l, sub;
        rescue_toast("backup", "backup to card", d, l, sub);
        page.toast(l, sub, 0);
    } else if (head == "powerdialog") {
        page.open_list("power", {"screen off", "power off", "reboot"}, 0, 0);
    } else if (sheet) {
        for (int i = 0; i < (int)rows.size(); i++)
            if (rows[(size_t)i].id == std::string(sheet->key))
                page.menu(rescue_page_header(at), line, rows, i);
        std::vector<std::string> items;
        std::vector<int> vals;
        int mark = rescue_sheet(*sheet, sheet->def, items, vals);
        page.open_values(sheet->title, items, mark, sheet->wrap, 0);
    }
    for (int t = 0;; t = std::min(t + 16, 500)) {
        if (page.animating(t) || t >= 500) {
            page.frame(t, p);
            p.flip();
        }
        if (t >= 500)
            break;
    }
    if (!write_png(path, p.screen())) {
        fprintf(stderr, "funeos-rescue: cannot write %s\n", path.c_str());
        return 1;
    }
    printf("funeos-rescue: %s -> %s\n", form.c_str(), path.c_str());
    return 0;
}
#endif

}

int main(int argc, char** argv)
{
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    crash::install("funeos-rescue", 2, FUNEOS_VERSION);
    std::string root = env("FUNEOS_ROOT", "");
    if (argc < 2)
        return usage();
    std::string mode = argv[1];
    RescueArgs a;
    bool held = mode == "--held";
    for (int i = 2; i < argc; i++) {
        std::string s = argv[i];
        if (s == "--logo")
            a.logo = true;
        else if (s == "--ums" && !held)
            a.ums = true;
        else if (s == "--why" && !held && i + 1 < argc)
            a.why = argv[++i];
        else if (mode == "--rescue" && a.entry.empty() && s.compare(0, 2, "--") != 0)
            a.entry = s;
#ifndef FD_ALSA
        else if (mode == "--shot" && i + 1 < argc)
            break;
#endif
        else
            return usage();
    }
    if (held) {
        HeldEnv e;
        e.root = root;
        e.logo = a.logo;
        e.now = mono;
        e.sleep_ms = sleep_ms;
        return run_held(e);
    }
    Fonts fonts;
#ifndef FD_ALSA
    if (mode == "--shot" && argc == 4)
        return open_fonts(fonts) ? shot(fonts, argv[2], argv[3]) : 1;
#endif
    if (mode != "--rescue" || a.entry.empty())
        return usage();
    if (!open_fonts(fonts))
        return 1;
    RescueEnv re;
    re.root = root;
    re.run = env("FUNEOS_RUN_DIR", "/tmp/funeos");
    re.data = env("FUNEOS_DATA_DIR", "/data/funeos");
    re.card = env("FUNEOS_LIBRARY_ROOT", board::kMount);
    return loop(fonts, re, a);
}
