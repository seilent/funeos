#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <unistd.h>
#include <vector>

#include "../core/clock.h"
#include "../core/crash.h"
#include "../core/keybits.h"
#include "../gfx/present.h"
#include "../gfx/rscratch.h"
#include "../gfx/shape.h"
#include "../sys/backlight.h"
#include "../sys/upttext.h"
#include "../ui/accent.h"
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

std::string present_spec()
{
#if FD_DEVCTL
    return env("FD_PRESENT", "warp+kick");
#else
    return "warp+kick";
#endif
}

bool fb_screen()
{
#if FD_DEVCTL
    return env("FD_FB", "") != "mem";
#else
    return true;
#endif
}

int64_t mono() { return clock_ms(CLOCK_MONOTONIC); }

void sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }

bool open_fonts(Fonts& fonts)
{
    std::string dir = env("FUNEOS_FONTS", "/usr/share/funeos/fonts");
    std::string fall = env("FUNEOS_FALLBACK_DIR", "/usr/resource/fonts");
    if (!fonts.open(dir, {fall + "/default.otf", fall + "/Korean.ttf"}, ranged_faces(dir)))
        return false;
#if FD_DEVCTL
    fonts.set_text_runs(env("FUNEOS_TEXT_RUNS", "1") == "1");
#else
    fonts.set_text_runs(true);
#endif
    return true;
}

int usage()
{
    fprintf(stderr, "usage: funeos-rescue --held [--logo]\n"
                    "       funeos-rescue --rescue ENTRY [--why WHY] [--player V] [--ums] [--logo]\n"
                    "       funeos-rescue --rescue firmware --class C --version V --seq S --size N --mtime T --build B "
                    "--image P\n"
                    "       funeos-rescue --rescue firmware --known-good B\n"
                    "       funeos-rescue --rescue keepk --version V --seq S --size N --mtime T --build B --image P\n"
                    "       funeos-rescue --rescue player --version V --seq S --size N --mtime T --need N --image P "
                    "[--quiet | --back]\n"
#ifndef FD_ALSA
                    "       funeos-rescue --shot PATH PAGE\n"
#endif
    );
    return 64;
}

std::string* hand_field(RescueArgs& a, const std::string& s)
{
    return s == "--class"        ? &a.cls
           : s == "--version"    ? &a.version
           : s == "--seq"        ? &a.seq
           : s == "--size"       ? &a.size
           : s == "--mtime"      ? &a.mtime
           : s == "--build"      ? &a.build
           : s == "--image"      ? &a.image
           : s == "--known-good" ? &a.known
           : s == "--need"       ? &a.need
           : s == "--player"     ? &a.player
                                 : nullptr;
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
    if (!p.open(present_spec(), fb_screen()))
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
    for (int fd : in.fds())
        watch(fd);
    int64_t now = mono();
    Backlight bl;
    bl.open(re.root + board::kernel().backlight + "/brightness");
    bl.percent(tok::settings_brightnessDefault >> 16);
    if (a.quiet)
        bl.off();
    else
        bl.on();
    reserve_press_glow();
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
        if (rescue_board() == kRescueNw) {
            bool play = false, vol = false;
            std::vector<int> codes;
            for (int fd : in.fds())
                if (key_bits(nullptr, fd, codes)) {
                    play = play || std::find(codes.begin(), codes.end(), board::kKeyPlay) != codes.end();
                    vol = vol || std::find(codes.begin(), codes.end(), board::kKeyVolDown) != codes.end();
                }
            r.keys(play, vol, now);
        }
        for (const Event& e : evs)
            r.event(e, now);
        r.tick(now);
        if (!a.quiet && r.dark() != dimmed) {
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
FwImage shot_image(const char* name, const char* version, FwClass c, uint32_t seq, bool older, bool test, char build)
{
    FwImage m;
    m.path = std::string("/card/") + name;
    m.name = name;
    m.version = version;
    m.cls = c;
    m.seq = seq;
    m.older = older;
    m.test = test;
    m.id = build != 0;
    m.cardfw = m.rescue = true;
    m.build = build ? std::string(32, build) : "";
    return m;
}

FwList shot_list(const std::string& tail, RescueView& v, FwRecord& k, bool dev_name)
{
    FwList L;
    L.record = tail != "norecord" && tail != "old";
    k = {board::kName, std::string(32, 'c'), std::string(board::kName) + ".upt.v0.4.5-0123abcd.bak",
         std::string(32, 'd'), std::string(32, 'e')};
    std::vector<FwImage> imgs;
    if (tail != "empty") {
        imgs = {shot_image("v1-v0.6.0.upt", "v0.6.0", FwClass::Signed, 6000000, false, false, 'a'),
                shot_image("fw/v1-v0.5.0.upt", "v0.5.0", FwClass::Signed, 5000000, false, false, 'b'),
                shot_image("old/v1-v0.4.4.upt", "v0.4.4", FwClass::Signed, 4004, true, false, 'f'),
                shot_image("test/v1-v0.6.0-12-g1a2b3c4.upt", "v0.6.0-12-g1a2b3c4", FwClass::Signed, 6000000, false,
                           true, '1'),
                shot_image("dev/v1-dev.upt", dev_name ? "v0.7.0-1234-g1a2b3c4d5e6f-dirty" : "v0.7.0", FwClass::Unsigned,
                           7000000, false, false, '2')};
        if (tail == "more")
            for (int i = 2; i < 8; i++)
                imgs.push_back(shot_image(("fw/v1-v0.3." + std::to_string(i) + ".upt").c_str(),
                                          ("v0.3." + std::to_string(i)).c_str(), FwClass::Signed, (uint32_t)(3000 + i),
                                          true, false, (char)('3' + i)));
    }
    if (tail == "root") {
        FwImage r = shot_image("v1.upt", "v0.8.0", FwClass::Signed, 8000000, false, false, '9');
        r.root = true;
        imgs.push_back(r);
        v.k = RescueK::Restore;
    }
    if (L.record) {
        FwImage t = shot_image(k.twin.c_str(), "v0.4.5", FwClass::Signed, 4005, true, false, 'e');
        t.known = true;
        imgs.push_back(t);
    } else {
        v.k = RescueK::Stock;
        v.stock_old = tail == "old";
    }
    L.rows = fw_order(imgs, std::string(32, 'b'), L.record ? &k : nullptr);
    for (const FwImage& m : L.rows) {
        if (m.known)
            v.k_version = m.title;
        if (m.root)
            v.root_version = m.title;
    }
    L.update = tail == "update" || tail == "updateours";
    L.update_ours = tail == "updateours";
    L.not_listed = tail == "notlisted" ? 4096 : 0;
    L.not_read = tail == "notread" || tail == "notreadtimed" || tail == "cuttimed" ? 4096 : 0;
    L.cut = tail == "notread" || tail == "cuttimed";
    L.timed = tail == "notreadtimed" || tail == "cuttimed";
    L.capped = tail == "capped" || tail == "cappedtimed";
    L.walk_timed = tail == "cappedtimed";
    L.recovery.name = std::string(board::kName) + ".upt";
    L.recovery_hidden = tail == "old";
    return L;
}

int shot(Fonts& fonts, const std::string& path, const std::string& name)
{
    Presenter p;
    if (!p.open(present_spec(), false))
        return 1;
    RecoveryPage page(fonts);
    RescueView v;
    v.card = v.card_rw = v.mounted = v.system = v.data = v.image = true;
    v.upt = board::kRecoveryNames[0];
    v.backups = 2;
    v.k = RescueK::Flash;
    for (const SetSpec& sp : rescueset_specs())
        v.set_values.push_back({sp.key, rescueset_word(sp, sp.def)});
    std::string form = name, line;
    size_t plus = name.find('+');
    std::string stem = name.substr(0, plus);
    const char* unread = nullptr;
    bool dev_name = false, pick = false, tinted = false, long_line = false;
    for (size_t at = plus; at != std::string::npos;) {
        size_t next = name.find('+', at + 1);
        std::string state = name.substr(at + 1, next == std::string::npos ? next : next - at - 1);
        if (state == "noseq" || state == "nobuild") {
            unread = state == "noseq" ? kSeqUnread : kBuildUnread;
        } else if (state == "devname") {
            dev_name = true;
        } else if (state == "longline") {
            long_line = true;
        } else if (state == "select") {
            pick = true;
        } else if (state == "hue") {
            tinted = true;
        } else {
            fprintf(stderr, "funeos-rescue: shot %s names no image state\n", name.c_str());
            return 2;
        }
        at = next;
    }
    int hue = 0;
    bool off = true;
    accent_read(tinted ? "accentHue=200\n" : "", hue, off);
    set_accent_hue(hue);
    set_accent_off(off);
    size_t dash = stem.find('-');
    std::string head = stem.substr(0, dash), tail = dash == std::string::npos ? "" : stem.substr(dash + 1);
    const RescueRow* ask = head == "confirm" ? rescue_row(tail.c_str()) : nullptr;
    std::string fwcase = head == "fwconfirm" ? tail : "";
    bool k_unsigned = fwcase == "knownunsigned";
    if (k_unsigned)
        fwcase = "known";
    if (!fwcase.empty() || head == "install" || (ask && ask->page == RescuePage::Firmware))
        head = "firmware";
    const SetSpec* sheet = head == "sheet" ? rescueset_spec(tail) : nullptr;
    if ((head == "confirm" && !ask) || (head == "sheet" && !sheet)) {
        fprintf(stderr, "funeos-rescue: shot %s names no row\n", name.c_str());
        return 2;
    }
    if (ask && ask->page != RescuePage::Firmware)
        head = ask->page == RescuePage::Data       ? "data"
               : ask->page == RescuePage::Settings ? "settings"
               : ask->page == RescuePage::Reset    ? "reset"
               : ask->page == RescuePage::Usb     ? "usb"
               : ask->page == RescuePage::Logs    ? "logs"
               : ask->page == RescuePage::Backups ? "backups"
                                                  : "top";
    if (sheet)
        head = "settings";
    bool copied = head == "toast" && (tail == "logs" || tail == "logsro" || tail == "logsbusy" || tail == "logsfull" ||
                                     tail == "logserrors" || tail == "logsunchecked");
    RescuePage at = copied && (rescue_board() & (kRescueNw | kRescueVR)) ? RescuePage::Logs
                    : head == "settings" ? RescuePage::Settings
                    : head == "data"     ? RescuePage::Data
                    : head == "reset"    ? RescuePage::Reset
                    : head == "usb"      ? RescuePage::Usb
                    : head == "logs"     ? RescuePage::Logs
                    : head == "firmware" ? RescuePage::Firmware
                    : head == "backups"  ? RescuePage::Backups
                    : head == "storage"  ? RescuePage::Storage
                                         : RescuePage::Top;
    size_t sub = head == "top" ? tail.find('-') : std::string::npos;
    std::string part = sub == std::string::npos ? "" : tail.substr(sub + 1);
    tail = tail.substr(0, sub);
    bool slot = part == "player" || part == "player-more", more = part == "more" || part == "player-more";
    if (!part.empty() && !slot && !more) {
        fprintf(stderr, "funeos-rescue: shot %s names no page\n", name.c_str());
        return 2;
    }
    RescueArgs a;
    if (head == "top")
        a.entry = tail.empty() || tail == "nostart" ? "key" : tail;
    if (a.entry == "package")
        a.why = "player update damaged: statement";
    if (a.entry == "crashmark" || a.entry == "crashgate") {
        a.why = a.entry == "crashmark" ? "a reinstall was already tried" : "ap80.upt is not signed";
        a.entry = "crash";
    }
    bool half = a.entry == "journalhalf" || tail == "half";
    bool two = a.entry == "journaltwo";
    if (a.entry == "journalhalf" || two)
        a.entry = "journal";
    if (a.entry == "recoverygate") {
        a.why = "update.upt is for another player";
        a.entry = "recovery";
    }
    v.player = a.entry == "package" || slot || (ask && strcmp(ask->id, "builtin") == 0) ||
               (head == "toast" && tail == "builtinfail");
    if (v.player)
        a.player = "v0.5.1";
    bool known = ask || tail == "keepold" || tail == "nocard" || tail == "carderrors" || tail == "cardunknown" ||
                 tail == "nodata" || tail == "unfixed" || tail == "failed" || tail == "other" || half || two ||
                 tail == "on" || tail == "confirm";
    if (head == "top" && a.entry != "key" && !known && rescue_line(a).empty()) {
        fprintf(stderr, "funeos-rescue: shot %s names no entry\n", name.c_str());
        return 1;
    }
    if (tail == "nostart" || half)
        v.start = v.data = false;
    if (tail == "nostart" && (rescue_board() & kRescueRec)) {
        a.entry = tail;
        v.start = true;
        v.mounted = false;
    }
    if (tail == "keepold" || two)
        v.kept_two = true;
    if (tail == "nocard" || tail == "cardunknown")
        v.card = v.card_rw = false;
    if (tail == "carderrors")
        v.card_rw = false;
    v.unfixed = tail == "unfixed" || (ask && ask->show == RescueShow::Unfixed) ? "check"
                : tail == "failed" || (ask && ask->show == RescueShow::Failed) ? "failed"
                : tail == "other"                                              ? "other"
                                                                               : "";
    if (tail == "nodata" || !v.unfixed.empty())
        v.mounted = v.data = false;
    if (tail == "on")
        v.usb_on = true;
    if (tail == "restorek")
        tail = "root";
    if (tail == "stock" && head == "firmware")
        tail = "norecord";
    v.reboot = rescue_asks_reboot(a, v.start, false);
    std::vector<RecoveryPage::Row> rows;
    FwRecord krec;
    FwList fw;
    FwImage asked;
    if (at == RescuePage::Firmware) {
        std::string list = fwcase == "norecord"     ? "norecord"
                           : fwcase == "moveupdate" ? "updateours"
                           : fwcase == "stockold"   ? "old"
                           : fwcase == "known"      ? ""
                                                    : tail;
        fw = shot_list(list, v, krec, dev_name);
        if (unread)
            unread_rows(fw);
        if (!v.card_rw) {
            fw = FwList();
            v.k = RescueK::None;
        }
        const char* want = fwcase == "update" || fwcase == "norecord" || fwcase == "nocardfw" ? "v1-v0.6.0.upt"
                           : fwcase == "older"                         ? "old/v1-v0.4.4.upt"
                           : fwcase == "test" || fwcase == "testnoid"  ? "test/v1-v0.6.0-12-g1a2b3c4.upt"
                           : fwcase == "unsigned" || fwcase == "unknownkey" ? "dev/v1-dev.upt"
                           : fwcase == "damaged"   ? "v1-v0.6.0.upt"
                           : fwcase == "reinstall" ? "fw/v1-v0.5.0.upt"
                                                   : "";
        for (FwImage& m : fw.rows)
            if (m.name == want)
                asked = m;
        if (fwcase == "nocardfw")
            asked.rescue = false;
        if (fwcase == "testnoid")
            asked.id = false;
        if (fwcase == "unknownkey")
            asked.cls = FwClass::UnknownKey;
        if (fwcase == "damaged")
            asked.damaged = true;
        for (FwImage& m : fw.rows)
            if (k_unsigned && m.known)
                m.cls = FwClass::Unsigned;
    }
    std::string target = ask && std::string(ask->id) == "restoretar" ? "backuptar"
                         : ask                                       ? ask->id
                         : fwcase == "known"                         ? "known"
                         : fwcase == "stockold"                      ? "stock"
                         : fwcase == "moveupdate"                    ? "updatemove"
                         : !fwcase.empty()                           ? "imageyes"
                                                                     : "";
    if (at == RescuePage::Firmware || at == RescuePage::Backups) {
        std::vector<RecoveryPage::Row> items, back;
        std::vector<std::string> paths;
        int list_at = 0;
        FwLineCtx c;
        std::function<std::string(const std::string&)> line_of = [](const std::string& paged) { return paged; };
        if (at == RescuePage::Firmware) {
            bool kbad = fwcase.empty() && tail == "damaged";
            items = image_rows(fw, v, asked.path.empty() ? nullptr : &asked, kbad, paths);
            c.card = v.card_rw                ? ""
                     : tail == "cardunknown" ? card_line({"none", kCardUnknown})
                                             : card_line({"ro", "card has errors, fix on a computer"});
            if (long_line)
                c.card = "card has errors and is read only, check it on a computer, then copy the update files again";
            c.image = unread ? unread : "";
            c.running = "v0.5.0";
            c.k_damaged = kbad;
            line_of = [&fw, &c](const std::string& paged) {
                FwLineCtx p = c;
                p.paged = paged;
                return fw_line(fw, p);
            };
        } else {
            std::vector<const char*> names = {"v1-20261114-101500.tar", "v1-20261101-213000.tar"};
            if (tail == "scripts")
                names = {"v1-גיבוי.tar", "v1-نسخة.tar", "v1-สำรอง.tar"};
            for (const char* n : names) {
                RecoveryPage::Row r = rescue_page_row(*rescue_row("restoretar"));
                r.id = "backuptar";
                r.title = backup_name(n);
                r.body = r.title;
                items.push_back(r);
            }
        }
        for (const RecoveryPage::Row& r : rescue_rows(at, v)) {
            const RescueRow* t = rescue_row(r.id);
            if (t && t->kind == RescueKind::Back)
                back.push_back(r);
        }
        bool split = at == RescuePage::Firmware;
        for (int i = 0; split && i < (int)items.size(); i++)
            if (!items[(size_t)i].asks.empty() && target == items[(size_t)i].id) {
                list_at = rescue_list_at(page, items, back, i, split, line_of);
                break;
            }
        RescueList l = rescue_list(page, items, back, list_at, split, line_of);
        rows = l.rows;
        rows.insert(rows.end(), back.begin(), back.end());
        line = l.line;
    } else {
        rows = rescue_rows(at, v);
        bool own_state = (rescue_board() & (kRescueFlat | kRescueNw)) != 0;
        if (at == RescuePage::Top) {
            std::string state;
            if (own_state)
                state = !v.data                 ? "internal storage unreadable"
                        : tail == "nocard"      ? card_line({"none", ""})
                        : tail == "carderrors"  ? card_line({"ro", rescue_board() == kRescueNw
                                                                       ? "card has errors, fix on a computer"
                                                                       : "card has errors, START FUNE to fix"})
                        : tail == "cardunknown" ? card_line({"none", kCardUnknown})
                                                : "";
            line = two ? std::string(kDataKeptTwo) + "\v" + rescue_key_hint()
                   : v.unfixed == "other"
                       ? std::string(kStorageOther) + "\v" + rescue_key_hint()
                       : rescue_top_line(a, v.start, false, state);
        }
        if (at == RescuePage::Storage)
            line = "usb storage on. eject the card on the computer, then stop usb storage";
        if (at == RescuePage::Settings)
            line = kSettingsLine;
        if ((at == RescuePage::Data || at == RescuePage::Reset) && v.kept_two)
            line = kDataKeptTwo;
        own_state = own_state && at == RescuePage::Top;
        if (half && at != RescuePage::Top)
            line = rescue_repair_line();
        if (tail == "nocard" && !own_state)
            line = card_line({"none", ""});
        if (tail == "carderrors" && !own_state)
            line = card_line({"ro", rescue_board() == kRescueNw ? "card has errors, fix on a computer"
                                                                : "card has errors, START FUNE to fix"});
        if (tail == "cardunknown" && !own_state)
            line = card_line({"none", kCardUnknown});
        if (tail == "nodata" && !own_state)
            line = "internal storage unreadable";
        auto data = [](const RecoveryPage::Row& r) { return strcmp(r.id, "data") == 0; };
        RescueList l = at == RescuePage::Top ? rescue_top(page, rows, more ? 1 : 0, line)
                                             : rescue_fit_rows(page, rows, 0, line);
        if (two && std::none_of(l.rows.begin(), l.rows.end(), data))
            l = rescue_top(page, rows, 1, line);
        rows = l.rows;
    }
    int focus = 0;
    const char* want = at == RescuePage::Logs || copied ? "logs"
                       : two                                  ? "data"
                                                              : rescue_focus(a, v.start, false);
    if (at == RescuePage::Top || at == RescuePage::Logs)
        for (int i = 0; i < (int)rows.size(); i++)
            if (strcmp(rows[(size_t)i].id, want) == 0)
                focus = i;
    page.menu(rescue_page_header(at), line, rows, focus);
    page.split_line(at == RescuePage::Firmware);
    if (tail == "confirm" || ask || !fwcase.empty()) {
        int hit = -1;
        for (int i = 0; i < (int)rows.size() && hit < 0; i++)
            if (!rows[(size_t)i].asks.empty() && (target.empty() || target == rows[(size_t)i].id))
                hit = i;
        if (hit < 0) {
            fprintf(stderr, "funeos-rescue: shot %s taps no row\n", name.c_str());
            return 1;
        }
        page.tap_row(hit, 0);
    } else if (head == "working" && tail == "logs") {
        page.status_page("recovery", "working 12 s. keep the card in", {{"copy logs", ""}});
    } else if (head == "working") {
        page.status_page("recovery", tail == "still" ? "working 12 s" : "working",
                         {{"back up to the card", "funeos/eq/custom.ini"}});
    } else if (stem == "install" || stem == "install-player") {
        page.status_page("recovery", "working 40 s. keep the card in",
                         {{stem == "install" ? "installing v0.6.0" : "installing fune v0.5.1", ""}});
    } else if (head == "toast") {
        VerbDone d;
        bool pl = tail == "player", kk = tail == "keepk";
        bool bi = tail == "builtin" || tail == "builtinfail";
        bool reset = tail == "factorycard", back = tail == "restorecard";
        bool card = tail == "logserrors" || tail == "logsunchecked";
        bool copy = tail == "logs" || tail == "logsro" || tail == "logsbusy" || tail == "logsfull" || card;
        d.rc = tail == "fail" || tail == "flash" || kk || pl || tail == "builtinfail" ? 1 : 0;
        if (tail == "logsro" || tail == "logsbusy" || tail == "logsfull" || card || reset || back)
            d.rc = 1;
        std::string bn = board::kName;
        d.out = tail == "fail"           ? "datafw: data dir busy\n"
                : reset || back          ? "datafw: a card repair is pending for the inserted card\n"
                : tail == "flash"        ? "cardfw: v0.6.0 not installed: card full, needs 60 MB\n"
                : kk                     ? "cardfw: v0.5.3.1-12-g1a2b3c4 not kept: card full, needs 60 MB\n"
                : pl                     ? "space\n"
                : tail == "builtin"      ? "removed\n"
                : tail == "builtinfail"  ? "busy\n"
                : tail == "logsfull"     ? "datafw: card free 900 KB, the logs need 26624 KB\n"
                : tail == "logs"         ? "datafw: logs " + bn + "-20261220-101500, 41 files\n"
                : tail == "logsro"       ? "datafw: card /mnt/sd_0 not mounted rw\n"
                : card                   ? std::string(tail == "logserrors" ? kLogsCardErrors : kLogsNotChecked) + "\n"
                : tail == "logsbusy"     ? "datafw: data dir busy\n"
                                         : "datafw: backup v1-20261114-101500.tar, md5 0f3c9a71, 18 files\n";
        std::string l, sub;
        rescue_toast(tail == "flash" ? "flash"
                     : kk            ? "keepk"
                     : pl            ? "plinstall"
                     : bi            ? "builtin"
                     : copy          ? "logs"
                     : reset         ? "factory"
                     : back          ? "restoretar"
                                     : "backup",
                     tail == "flash" ? "v0.6.0"
                     : kk            ? "v0.5.3.1-12-g1a2b3c4"
                     : pl            ? "fune v0.5.1"
                     : bi            ? "built in player"
                     : copy          ? "copy logs"
                     : reset         ? "factory reset"
                     : back          ? "restore"
                                     : "back up to the card",
                     d, l, sub);
        page.toast(l, sub, 0);
    } else if (head == "powerdialog") {
        std::vector<std::string> items = rescue_power_items();
        for (int i = 4; tail == "many" && i <= 9; i++)
            items.push_back("row " + std::to_string(i));
        page.open_list("power", items, 0, 0);
    } else if (sheet) {
        for (int i = 0; i < (int)rows.size(); i++)
            if (rows[(size_t)i].id == std::string(sheet->key))
                page.menu(rescue_page_header(at), line, rows, i);
        std::vector<std::string> items;
        std::vector<int> vals;
        int mark = rescue_sheet(*sheet, sheet->def, items, vals);
        page.open_values(sheet->title, items, mark, sheet->wrap, 0);
    }
    int stop = 500, picked = -1;
    for (int t = 0;; t = std::min(t + 16, stop)) {
        if (pick && picked < 0 && t > 0 && page.confirm_open() && page.settled(t)) {
            page.event({Ev::PowerTap, t}, t);
            picked = t;
            stop = t + 500;
        }
        if (page.animating(t) || t >= stop) {
            page.frame(t, p);
            p.flip();
        }
        if (t >= stop)
            break;
    }
    if (pick && picked < 0) {
        fprintf(stderr, "funeos-rescue: shot %s has no settled ask to select\n", name.c_str());
        return 1;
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
        else if (s == "--quiet" && mode == "--rescue" && !a.quiet && !a.back)
            a.quiet = true;
        else if (s == "--back" && mode == "--rescue" && !a.back && !a.quiet)
            a.back = true;
        else if (mode == "--rescue" && a.entry.empty() && s.compare(0, 2, "--") != 0)
            a.entry = s;
        else if (std::string* f = mode == "--rescue" && i + 1 < argc ? hand_field(a, s) : nullptr; f && f->empty())
            *f = argv[++i];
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
    RasterScratch scratch;
    if (!scratch.ok())
        return 1;
    scratch.bind();
    Fonts fonts;
#ifndef FD_ALSA
    if (mode == "--shot" && argc == 4)
        return open_fonts(fonts) ? shot(fonts, argv[2], argv[3]) : 1;
#endif
    if (mode != "--rescue" || a.entry.empty() || ((a.quiet || a.back) && a.entry != "player"))
        return usage();
    if (!open_fonts(fonts))
        return 1;
    RescueEnv re;
    re.root = root;
    re.run = env("FUNEOS_RUN_DIR", "/tmp/funeos");
    re.data = env("FUNEOS_DATA_DIR", "/data/funeos");
    re.card = env("FUNEOS_LIBRARY_ROOT", board::kMount);
    bool root_data = (rescue_board() & (kRescueFlat | kRescueNw)) != 0;
    re.data_mount = env("FUNEOS_DATA_MOUNT", (rescue_board() & kRescueRec) ? kRecMount
                                             : root_data                   ? kRootData
                                                                           : re.data_mount);
    return loop(fonts, re, a);
}
