#include <atomic>
#include <csignal>
#include <cstdio>
#include <string>
#include <vector>

#include "../core/adb.h"
#include "../core/adbkey.h"
#include "../core/clock.h"
#include "../../player/sys/ext4.h"
#include "../core/fastboot.h"
#include "../core/fetch.h"
#include "../core/flow.h"
#include "../core/lock.h"
#include "../core/log.h"
#include "../core/ops.h"
#include "../core/os.h"
#include "../core/release.h"
#include "../core/report.h"
#include "../core/rkusb.h"
#include "../core/run.h"
#include "../core/stock.h"
#include "../core/unit.h"
#include "../core/usb.h"

#ifdef _WIN32
#include <windows.h>

#include "../win/drivers.h"
#include "../win/wizard.h"
#else
#include <unistd.h>
#endif

#ifndef FUNEOS_INSTALL_VERSION
#define FUNEOS_INSTALL_VERSION "dev"
#endif

using namespace fd::inst;

namespace {

constexpr uint64_t kStatusMs = 10000;

std::atomic<int> g_stop{0};
#ifdef _WIN32
bool g_gui = false, g_here = false;
std::string g_token;
#endif

void show(const std::string& text)
{
#ifdef _WIN32
    if (g_gui) {
        MessageBoxW(nullptr, wide(text).c_str(), L"funeOS installer", MB_OK | MB_ICONERROR);
        return;
    }
#endif
    fprintf(stderr, "%s\n", text.c_str());
}

#ifdef _WIN32
BOOL WINAPI on_ctrl(DWORD type)
{
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT)
        return FALSE;
    return g_stop.fetch_add(1) == 0 ? TRUE : FALSE;
}
#else
void on_int(int)
{
    if (g_stop.fetch_add(1) > 0)
        std::signal(SIGINT, SIG_DFL);
}
#endif

void catch_stop()
{
#ifdef _WIN32
    SetConsoleCtrlHandler(on_ctrl, TRUE);
#else
    std::signal(SIGINT, on_int);
#endif
}

std::string read_line()
{
    std::string s;
    int c;
    while ((c = fgetc(stdin)) != EOF && c != '\n')
        if (c != '\r')
            s += (char)c;
    return s;
}

class ConsoleUi : public Ui {
public:
    ConsoleUi(Clock& c, Log& l, const std::string& cmd) : clock_(c), log_(l), cmd_(cmd) {}

    void gate(Gate g, const std::string& text) override
    {
        bool follows = g == Gate::Wait && name_.empty() && !text_.empty();
        name_ = g == Gate::Wait ? "" : gate_name(g);
        text_ = text;
#ifdef _WIN32
        if (g == Gate::Driver && dev_.vid)
            text_ = dev_.vid == kMtkVid                  ? (g_here ? kDriverCliDownloadHere : kDriverCliDownload)
                    : dev_.compatible == kFastbootCompat ? (g_here ? kDriverCliLoaderHere : kDriverCliLoader)
                    : g_here                             ? kDriverCliHere
                                                         : kDriverCli;
        if (g == Gate::Driver && dev_.vid == kRockVid && dev_.pid == kRockLoaderPid)
            text_ = g_here ? kDriverCliRkHere : kDriverCliRk;
#endif
        printf("%s%s%s%s\n", follows ? "" : "\n", name_.c_str(), name_.empty() ? "" : ": ", text_.c_str());
        if (g == Gate::A30Entry && cmd_ == "install" && !kept_on_) {
            kept_on_ = true;
            printf("%s\n", kKeepAwake);
        }
        fflush(stdout);
        last_ = clock_.now_ms();
#ifdef _WIN32
        if (g == Gate::Driver)
            offer();
#endif
    }

#ifdef _WIN32
    void driver(const UsbDevice& d) override
    {
        if (!driver_dev(d, dev_))
            dev_ = DriverDev();
    }

    DriverRun driver_run() override { return run_; }
#endif

    void say(const std::string& line) override
    {
        printf("%s\n", line.c_str());
        fflush(stdout);
    }

    bool ask(Ask a, const std::string& text) override
    {
        printf("\n%s\n%s", text.c_str(),
               a == Ask::OwnSet  ? "Type yes if it is, or no if it is from another player: "
               : a == Ask::Again ? "Type yes to install it again: "
                                 : "Type yes to go on: ");
        fflush(stdout);
        return read_line() == "yes";
    }

    bool choose(Choices& c, const std::vector<std::string>& notes) override
    {
        for (const std::string& n : notes)
            printf("%s\n", n.c_str());
        printf("\nBack up the player's internal storage to this computer first? [Y/n]: ");
        fflush(stdout);
        std::string a = read_line();
        c.internal = a.empty() || a == "y" || a == "Y" || a == "yes";
        if (c.dx160) {
            printf("Partition backup: 1 small: partition table, Android's boot and recovery, and the small partitions "
                   "(about %.2f GB, default), 2 everything: the same and the internal storage as one image",
                   (double)c.dx160_small / 1e9);
            if (c.dx160_all)
                printf(" (about %.1f GB)", (double)c.dx160_all / 1e9);
            printf(": ");
        } else if (!c.m500) {
            printf("Partition backup: 1 small: partition table, small partitions and Android's boot (about 0.23 GB, "
                   "default), 2 everything but the Android system funeOS replaces (about 4.6 GB), 3 none: ");
        }
        fflush(stdout);
        a = c.m500 ? "" : read_line();
        c.parts = a == "2" ? PartSet::All : a == "3" && !c.dx160 ? PartSet::None : PartSet::Small;
        printf("Backup folder [%s]: ", c.folder.c_str());
        fflush(stdout);
        a = trimmed(read_line());
        if (a.size() >= 2 && (a[0] == '"' || a[0] == '\'') && a.back() == a[0])
            a = a.substr(1, a.size() - 2);
        if (!a.empty())
            c.folder = a;
        return true;
    }

    std::string pick(const std::vector<std::string>& players) override
    {
        printf("\nWhich player?\n");
        for (size_t i = 0; i < players.size(); i++)
            printf("%zu %s\n", i + 1, player_label(players[i]).c_str());
        for (;;) {
            printf("Type the player's number: ");
            fflush(stdout);
            std::string a = trimmed(read_line());
            for (size_t i = 0; i < players.size(); i++)
                if (a == std::to_string(i + 1))
                    return players[i];
            if (feof(stdin) || ferror(stdin) || g_stop.load() != 0)
                return "";
        }
    }

    int version(const std::string& text, const std::vector<std::string>& rows) override
    {
        printf("\n%s\n", text.c_str());
        for (size_t i = 0; i < rows.size(); i++)
            printf("%zu %s\n", i + 1, rows[i].c_str());
        for (;;) {
            printf("Type the version's number [1]: ");
            fflush(stdout);
            std::string a = trimmed(read_line());
            if (feof(stdin) || ferror(stdin) || g_stop.load() != 0)
                return -1;
            if (a.empty())
                return 0;
            for (size_t i = 0; i < rows.size(); i++)
                if (a == std::to_string(i + 1))
                    return (int)i;
        }
    }

    int unit(const std::string&, const std::vector<std::string>& rows, int plugged, bool matched) override
    {
        printf("\nType the number of the player you are restoring.\n");
        for (size_t i = 0; i < rows.size(); i++)
            printf("%zu %s%s\n", i + 1, rows[i].c_str(), (int)i == plugged && matched ? " (plugged in)" : "");
        for (;;) {
            if (plugged >= 0)
                printf("Type the number [%d]: ", plugged + 1);
            else
                printf("Type the number: ");
            fflush(stdout);
            std::string a = trimmed(read_line());
            if (a.empty() && plugged >= 0)
                return plugged;
            for (size_t i = 0; i < rows.size(); i++)
                if (a == std::to_string(i + 1))
                    return (int)i;
            if (feof(stdin) || ferror(stdin) || g_stop.load() != 0)
                return -1;
        }
    }

    bool cancelled() override
    {
        if (g_stop.load() == 0)
            return false;
        if (!told_) {
            told_ = true;
            printf("\nStopping after this step.\n");
            fflush(stdout);
        }
        return true;
    }

    std::string rerun(bool install) override { return install ? "run install again" : "run the restore again"; }

    std::string retry(bool install) override { return install ? "Run install again." : "Run the restore again."; }

    std::string restore_android() override { return "Run restore android"; }

    std::string restore_locked() override { return "run restore locked"; }

    std::string start_over(bool install) override
    {
        return install ? "press Ctrl+C, then run install again" : "press Ctrl+C, then run the restore again";
    }

    std::string other_folder(bool stopped) override
    {
        return (stopped ? "run " : "press Ctrl+C, then run ") + cmd_ + " again with --backup FOLDER";
    }

    std::string release_folder() override
    {
        return "Run the installer again with --release naming a folder that holds it.";
    }

    std::string install_funeos() override { return "run install"; }

    std::string restore_sony(bool again) override { return again ? "run restore sony again" : "run restore sony"; }

    std::string restore_ibasso(bool again) override
    {
        return again ? "run restore ibasso again" : "run restore ibasso";
    }

    std::string restore_hiby(bool again) override { return again ? "run restore hiby again" : "run restore hiby"; }

    std::string set_folder() override
    {
        return "run restore sony again with --backup naming the folder that holds its backup";
    }

    void gate_off() override
    {
        name_.clear();
        text_.clear();
    }

    void tick() override
    {
        if ((name_.empty() && text_.empty()) || clock_.now_ms() - last_ < kStatusMs)
            return;
        last_ = clock_.now_ms();
        printf("still waiting%s%s\n", name_.empty() ? ": " : " at ", name_.empty() ? text_.c_str() : name_.c_str());
        fflush(stdout);
#ifdef _WIN32
        if (name_ == gate_name(Gate::Driver))
            offer();
#endif
    }

private:
#ifdef _WIN32
    void offer()
    {
        if (!dev_.vid)
            return;
        printf("Type yes to install the driver: ");
        fflush(stdout);
        if (read_line() != "yes")
            return;
        printf("%s\n", kDriverRuns);
        fflush(stdout);
        std::string log, why;
        bool ok = drivers_elevate(nullptr, dev_, g_here, log, why);
        run_ = ok ? DriverRun::None : DriverRun::Failed;
        for (const std::string& l : lines_of(log))
            log_.line("driver: " + l);
        if (!ok)
            printf("%s\n", why.c_str());
        last_ = clock_.now_ms();
    }

    DriverDev dev_;
    DriverRun run_ = DriverRun::None;
#endif
    Clock& clock_;
    Log& log_;
    uint64_t last_ = 0;
    bool told_ = false, kept_on_ = false;
    std::string name_, text_, cmd_;
};

int usage()
{
    std::string words = kDX160Ships ? "android|fastboot|locked|sony|ibasso" : "android|fastboot|locked|sony";
    if (kM500Ships)
        words += "|hiby";
    std::string player;
    for (const std::string& p : shipped_players())
        player += (player.empty() ? "" : "|") + p;
#ifdef _WIN32
    show("usage: funeos-install [--cli] [--release DIR] [--backup DIR] [--gpt FILE] install [--player " + player +
         "] [--version V] | backup | restore " + words + " | logs [--player " + player + "] | status | report");
#else
    show("usage: funeos-install [--release DIR] [--backup DIR] [--gpt FILE] install [--player " + player +
         "] [--version V] | backup | restore " + words + " | logs [--player " + player + "] | status | report");
#endif
    return 2;
}

int fail(const std::string& why)
{
#ifdef _WIN32
    if (g_gui) {
        show(upper_first(why));
        return 1;
    }
#endif
    show("funeos-install: " + why);
    return 1;
}

bool terminal()
{
#ifdef _WIN32
    DWORD mode = 0;
    return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode) != 0;
#else
    return isatty(STDIN_FILENO) != 0;
#endif
}

bool arm64_windows()
{
#ifdef _WIN32
    using Fn = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    Fn f = k ? (Fn)(void*)GetProcAddress(k, "IsWow64Process2") : nullptr;
    USHORT proc = 0, native = 0;
    return f && f(GetCurrentProcess(), &proc, &native) && native == 0xaa64;
#else
    return false;
#endif
}

bool known(const std::vector<std::string>& w)
{
    if (w.empty())
        return false;
    if (w[0] == "restore")
        return w.size() == 2 && (w[1] == "android" || w[1] == "fastboot" || w[1] == "locked" || w[1] == "sony" ||
                                 (w[1] == "ibasso" && kDX160Ships) || (w[1] == "hiby" && kM500Ships));
    if (w[0] == "a30check")
        return w.size() == 2 && (w[1] == "hashes" || w[1] == "logs");
    return w.size() == 1 && (w[0] == "install" || w[0] == "backup" || w[0] == "logs" || w[0] == "status" ||
                             w[0] == "report" || w[0] == "fbcheck" || w[0] == "dx160check");
}

struct Args {
    std::string release_dir, feed, backup, gpt, dev_boot, serial, upt, player, version;
    std::vector<std::string> words;
};

void print_newest(const std::string& data, const Args& args, const FuneosRead& f, Log& log)
{
    ReleaseIn in;
    if (!args.feed.empty())
        in.feed = args.feed;
    in.version = FUNEOS_INSTALL_VERSION;
    FeedNewest n;
    std::string why = feed_newest(data, in, f.board, n, log);
    if (!why.empty()) {
        printf("newest: not read (%s)\n", why.c_str());
        return;
    }
    Against a = funeos_against(f, n.any.seq);
    printf("newest: funeOS %s, seq %u%s\n", n.any.version.c_str(), n.any.seq, n.any.image ? "" : ", player update");
    printf("update: %s\n", a == Against::Older   ? "available"
                           : a == Against::Same  ? "up to date"
                           : a == Against::Newer ? "the player is newer"
                                                 : "not known");
}

int status(const std::string& data, const Args& args)
{
    Clock& clock = system_clock();
    Log log(clock);
    log.open(log_path(data, clock.unix_s(), ""));
    std::string why;
    const StockTable& stock = stock_builtin(&why);
    if (!why.empty())
        return fail(why);
    if (!args.release_dir.empty()) {
        const std::string& dir = args.release_dir;
        bool any = false;
        auto shown = [&](const char* file, const std::string& bad, const Release& r) {
            any = true;
            if (bad.empty())
                printf("release %s: %s seq %u%s, %s\n", file, r.version.c_str(), r.seq,
                       r.test_signed ? " test signed" : "", r.sha_hex.c_str());
            else
                printf("release %s: %s\n", file, bad.c_str());
        };
        if (file_exists(path_join(dir, fd::kA105Board.file))) {
            A105Release r;
            shown(fd::kA105Board.file, release_check(dir, release_policy(), r), r);
        }
        for (const fd::UptBoard* b : kSonyBoards)
            if (sony_ships(*b) && file_exists(path_join(dir, b->file))) {
                A30Release r;
                shown(b->file, release_check(dir, release_policy(), *b, r), r);
            }
        if (kDX160Ships && file_exists(path_join(dir, fd::kDX160Board.file))) {
            DX160Release r;
            shown(fd::kDX160Board.file, release_check(dir, release_policy(), r), r);
        }
        if (kM500Ships && file_exists(path_join(dir, fd::kM500Board.file))) {
            M500Release r;
            shown(fd::kM500Board.file, release_check(dir, release_policy(), r), r);
        }
        if (!any)
            printf("release: %s\n", no_release(dir).c_str());
    }
    AdbKey key;
    if (!key.load_or_make(path_join(data, "adbkey"), why))
        return fail(why);
    std::unique_ptr<Transport> usb = usb_transport(why);
    if (!usb)
        return fail(why);
    StatusIo io{*usb, clock, log, &key, stock, data};
    UnitStatus st = unit_status(io);
#ifdef _WIN32
    std::string service = st.state == "a30-download" ? driver_service(kMtkVid, kMtkPid) : "";
#endif
    a30_status(data, st);
    dx160_records(data, st);
#ifdef _WIN32
    if (!service.empty() && lower(service) != "winusb") {
        UsbDevice d;
        d.vid = kMtkVid;
        d.pid = kMtkPid;
        if (st.state == "a30-download")
            st.state = "a30-nodriver";
        st.notes.push_back(service == "none" ? no_driver_text(d)
                                             : "Windows binds " + service + " to it, not WinUSB.");
    }
#endif
    printf("%s", status_text(st).c_str());
    if (args.release_dir.empty() && st.fune.seq && !st.fune.board.empty())
        print_newest(data, args, st.fune, log);
    return 0;
}

int fbcheck(const std::string& data, const Args& args)
{
    if (args.serial.empty())
        return fail("fbcheck needs --serial");
    if (!unit_key_ok(args.serial))
        return fail("fbcheck: --serial " + args.serial + " is not a serial the installer uses");
    Clock& clock = system_clock();
    Log log(clock);
    log.add_key(args.serial);
    log.open(log_path(data, clock.unix_s(), args.serial));
    std::string why;
    std::unique_ptr<Transport> usb = usb_transport(why);
    if (!usb)
        return fail(why);
    for (const UsbDevice& d : usb->list()) {
        if (unit_kind(d) != UnitKind::Fastboot || (!d.serial.empty() && lower(d.serial) != lower(args.serial)))
            continue;
        Fastboot fb(*usb, clock, log);
        UsbError e = fb.open(d, false, args.serial);
        if (e != UsbError::Ok)
            return fail(std::string("fastboot open: ") + usb_error_name(e));
        if (fb.probe() == FbProbe::Other) {
            fb.close();
            continue;
        }
        if (fb.probe() != FbProbe::Ours)
            return fail("probe: " + fb.probe_text());
        FbReply r = fb.getvar("current-slot");
        fb.close();
        std::string line = "current-slot: " + (r.ok() ? r.text : fb_reply_text(r));
        log.line(line);
        printf("%s\n", line.c_str());
        return r.ok() ? 0 : 1;
    }
    return fail("no u-boot fastboot device with serial " + args.serial);
}

bool keep_bytes(void* arg, const uint8_t* p, size_t n)
{
    std::vector<uint8_t>& v = *(std::vector<uint8_t>*)arg;
    v.insert(v.end(), p, p + n);
    return true;
}

int upt_check(Log& log, const std::string& upt)
{
    size_t at = upt.find_last_of("/\\");
    if (upt.substr(at == std::string::npos ? 0 : at + 1) != fd::kDX160Board.file)
        return fail(std::string("dx160check: --upt names no ") + fd::kDX160Board.file);
    DX160Release r;
    std::string why = release_check(dir_of(upt), release_policy(), r);
    if (!why.empty())
        return fail("dx160check: " + why);
    printf("release: %s seq %u %s, %s\n", r.version.c_str(), r.seq, r.test_signed ? "test signed" : "release signed",
           r.sha_hex.c_str());
    int bad = 0;
    for (const DX160Head& h : r.heads) {
        if (h.kind != "boot")
            continue;
        std::vector<uint8_t> img;
        std::string w = dx160_boot(r, h, img);
        std::string line = "boot " + h.fw + ": " + (w.empty() ? "ok" : w);
        log.line("dx160check " + line);
        printf("%s\n", line.c_str());
        bad += !w.empty();
    }
    std::vector<uint8_t> logo;
    std::string lw = entry_read(r, *r.entry("logo"), logo);
    printf("logo: %s, %zu bytes\n", lw.empty() ? "ok" : lw.c_str(), logo.size());
    return bad || !lw.empty() ? 1 : 0;
}

std::string dx160_entry(Transport& usb, Clock& clock, Log& log, const std::string& data)
{
    std::vector<UsbDevice> units;
    for (const UsbDevice& d : usb.list()) {
        UnitKind k = unit_kind(d);
        if (k == UnitKind::DX160Android || (k == UnitKind::DX160Funeos && d.iface(0xff, 0x42, 0x01)))
            units.push_back(d);
    }
    if (units.size() != 1)
        return units.empty() ? "no DX160 in loader mode, nor in Android or funeOS with USB debugging on"
                             : "more than one DX160 is connected";
    bool android = unit_kind(units[0]) == UnitKind::DX160Android;
    AdbKey key;
    std::string why, line;
    if (android && !key.load_or_make(path_join(data, "adbkey"), why))
        return why;
    Adb a(usb, clock, log);
    UsbError e = a.open(units[0]);
    if (e != UsbError::Ok)
        return std::string("adb open: ") + usb_error_name(e);
    AdbState st = a.connect(android ? &key : nullptr, 5000);
    for (int i = 0; st == AdbState::NeedAllow && i < 60 && g_stop.load() == 0; i++) {
        std::string fp = key.fingerprint();
        if (!i)
            printf("%s\n", gate_text(Gate::Allow, {fp.substr(fp.size() > 8 ? fp.size() - 8 : 0)}).c_str());
        fflush(stdout);
        st = a.wait_allow(1000);
    }
    if (st != AdbState::Connected) {
        a.close();
        return "adb did not connect (" + a.error() + ")";
    }
    std::vector<std::string> props;
    bool read = !android || dx160_props(a, props);
    std::string board = android ? "" : dx160_board(a);
    if (!read || (android ? !dx160_model(props) : board != "dx160")) {
        why = !read ? "Android did not answer (" + a.error() + ")"
              : android ? "not an iBasso DX160 (" + props[0] + " " + props[1] + " " + props[2] + ")"
                        : "not an iBasso DX160 (funeOS board " + board + ")";
        a.close();
        return why;
    }
    if (android) {
        line = a.reboot_loader() ? "reboot:loader sent" : "reboot:loader: " + a.error();
    } else {
        std::string boot = sh_text(a, "cat /proc/sys/kernel/random/boot_id"), holder;
        std::string owner = unit_lock_owner(random_hex(8), boot.empty() ? "unknown" : boot);
        UnitLock l = unit_lock_take(a, owner, holder, &why);
        if (l != UnitLock::Ours) {
            a.close();
            return l == UnitLock::Other ? "the unit lock is held by " + holder : "the unit lock: " + why;
        }
        std::string got = loader_word(a);
        if (got != "sent")
            unit_lock_release(a, owner);
        line = "loader word " + got;
    }
    a.close();
    log.line("dx160check entry: " + line);
    printf("entry: %s\n", line.c_str());
    fflush(stdout);
    return line == "reboot:loader sent" || line == "loader word sent" ? "" : "no loader mode (" + line + ")";
}

int dx160check(const std::string& data, const Args& args)
{
    Clock& clock = system_clock();
    Log log(clock);
    log.open(log_path(data, clock.unix_s(), ""));
    if (!args.upt.empty())
        return upt_check(log, args.upt);
    std::string why;
    std::unique_ptr<Transport> usb = usb_transport(why);
    if (!usb)
        return fail(why);
    auto listed = [&] {
        std::vector<UsbDevice> v;
        for (const UsbDevice& d : usb->list())
            if (unit_kind(d) == UnitKind::DX160Loader)
                v.push_back(d);
        return v;
    };
    std::vector<UsbDevice> loaders = listed();
    if (loaders.empty()) {
        why = dx160_entry(*usb, clock, log, data);
        if (!why.empty())
            return fail(why);
        for (int i = 0; i < 120 && loaders.empty() && g_stop.load() == 0; i++) {
            clock.sleep_ms(500);
            loaders = listed();
        }
    }
    if (loaders.size() != 1)
        return fail(loaders.empty() ? "no DX160 in loader mode" : "more than one Rockchip loader is connected");
    Rkusb rk(*usb, clock, log);
    std::vector<uint8_t> parm, sb, boot;
    RkError e = rk.open(loaders[0]);
    if (e.ok()) {
        printf("emmc: %llu sectors\n", (unsigned long long)rk.emmc());
        e = rk.layout(parm);
    }
    bool laid = e.ok();
    if (e.ok())
        printf("layout: ok, userdata from %u to %llu\n", rk.userdata().start, (unsigned long long)rk.end());
    if (e.ok())
        e = rk.read(rk_part("metadata")->start + 2, 2, keep_bytes, &sb);
    std::string key;
    if (e.ok()) {
        std::string u = fd::ext4_uuid(sb.data());
        key = u.empty() ? "" : kDX160Prefix + u;
        printf("key: %s\n", key.empty() ? "none, the metadata superblock gives no UUID" : key.c_str());
        e = rk.read(rk_part("boot")->start, rk_part("boot")->size, keep_bytes, &boot);
    }
    if (e.ok()) {
        const DX160Head* h = dx160_head_of(boot.data(), boot.size(), dx160_stock());
        printf("head: %s\n", h ? ("ibasso " + h->fw).c_str() : "unknown, no ibasso row of this installer");
    }
    for (size_t i = 0; i < kRkResidues; i++) {
        const RkResidue& r = rk.residues()[i];
        if (!r.csws)
            continue;
        char line[160];
        size_t n = (size_t)snprintf(line, sizeof line, "residue %s: %llu CSWs, %llu nonzero", r.op,
                                    (unsigned long long)r.csws, (unsigned long long)r.nonzero);
        if (r.nonzero && n < sizeof line)
            snprintf(line + n, sizeof line - n, ", %u to %u", r.low, r.high);
        log.say("dx160check %s", line);
        printf("%s\n", line);
    }
    std::string path = key.empty() ? "" : path_join(unit_dir(data, key), kJournalFile), bad;
    Journal j;
    bool held = !path.empty() && file_exists(path) &&
                (is_link(path) || !j.open(path, bad, false) || journal_broken(j));
    bool reset = !held && ((laid && !rk.cut()) || (e.status == RkStatus::Layout && rk.parm()));
    RkError r = reset ? rk.reset() : RkError();
    rk.close();
    printf("rd 1: %s\n", held    ? "not sent, the install record of this player holds a part being written"
                         : !reset ? "not sent"
                         : r.ok() ? "sent"
                                  : "failed");
    fflush(stdout);
    if (e.ok() && r.ok())
        return 0;
    bool guard = e.status == RkStatus::Interface || e.status == RkStatus::Layout;
    bool unplug = rk.cut() || (!reset && e.status != RkStatus::Usb) || (reset && !r.ok());
    std::string text = e.ok() ? "" : rk_error_text(e) + ".";
    if (!r.ok())
        text += (text.empty() ? "" : " ") + rk_error_text(r) + ".";
    if (guard)
        text += std::string(" ") + kDX160Layout;
    if (unplug)
        text += std::string(" ") + kDX160Replug;
    return fail(text);
}

int report(const std::string& data, const Args& args)
{
    Journal j;
    ReportIn in = newest_log(data, FUNEOS_INSTALL_VERSION, kRunReportLines, j);
    if (!args.backup.empty())
        in.folder = args.backup;
    in.release = args.release_dir;
    std::string why, path = write_log(in, current_dir(), why);
    Log log(system_clock());
    if (log.open(log_path(data, in.at, in.serial)))
        log.line(saved_line(in, path, why));
    if (path.empty())
        return fail(why);
    printf("Log: %s\n", path.c_str());
    return 0;
}

int flow(const std::string& data, const Args& args)
{
    Clock& clock = system_clock();
    Log log(clock);
    log.open(log_path(data, clock.unix_s(), ""));
#ifdef _WIN32
    log.line(g_token);
#endif
    log.line(tool_banner(FUNEOS_INSTALL_VERSION));
    bool install = args.words[0] == "install";
    RunEnv env;
    ConsoleUi ui(clock, log, args.words[0] + (args.words.size() > 1 ? " " + args.words[1] : ""));
    ReleaseIn rel;
    rel.dir = args.release_dir;
    if (!rel.dir.empty())
        log.line(kReleaseLog + rel.dir, true);
    if (!args.feed.empty())
        rel.feed = args.feed;
    rel.version = FUNEOS_INSTALL_VERSION;
    rel.rerun = ui.rerun(true);
    rel.retry = ui.retry(true);
    rel.again = true;
    rel.cancelled = [] { return g_stop.load() != 0; };
    rel.say = [](const std::string& line) {
        printf("%s\n", line.c_str());
        fflush(stdout);
    };
    catch_stop();
    bool picked = install || args.words[0] == "logs";
    std::string pick = picked ? args.player : "";
    if (picked && pick.empty())
        pick = ui.pick(shipped_players());
    std::string why;
    VersionPick version = VersionPick::None;
    bool asks = install && !pick.empty() && (terminal() || !args.version.empty());
    bool chosen = !asks || version_pick(data, rel, pick, args.version, ui, version, why, log);
    if (!why.empty())
        return fail(why);
    if ((picked && pick.empty()) || !chosen) {
        log.line("cancelled");
        printf("\n%s: Stopped after the last step.\nNothing on the player was changed.\n",
               outcome_name(Outcome::Cancelled));
        return 3;
    }
    why = run_start(data, rel, install, pick, env, log);
    if (!env.feed.outdated.empty())
        printf("%s\n", env.feed.outdated.c_str());
    if (env.a105.cancelled) {
        log.line("cancelled: " + why);
        printf("\n%s: %s\nNothing on the player was changed.\n", outcome_name(Outcome::Cancelled), why.c_str());
        return 3;
    }
    if (!why.empty())
        return fail(why);
    for (const std::string& l : env.a105.lines)
        printf("%s\n", l.c_str());
    printf("%s\n", kKeepAwake);
    for (const std::string& w : env.warnings)
        printf("warning: %s\n", w.c_str());
    FlowIo io{*env.usb, clock, log, env.key, *env.stock, ui};
    io.a105 = install && env.a105.any() ? &env.a105 : nullptr;
    io.a105_bad =
        install && !env.a105.any() && (env.a105.offered || !env.a105.refused.empty() || !env.a105.failed.empty());
    for (size_t i = 0; i < kSonyCount; i++) {
        io.release_sony[i] = install && env.sony[i] ? &env.release_sony[i] : nullptr;
        io.sony_why[i] = env.sony_why[i];
    }
    io.release_dx160 = install && env.dx160 ? &env.release_dx160 : nullptr;
    io.release_m500 = install && env.m500 ? &env.release_m500 : nullptr;
    io.a105_why = env.a105_why;
    io.awake_why = env.awake_why;
    io.data = data;
    io.folder = args.backup;
    io.gpt_file = args.gpt;
    io.dev_boot_stock = args.dev_boot;
    io.pick = pick;
    io.version_pick = version;
    io.version = FUNEOS_INSTALL_VERSION;
    io.logs_dir = current_dir();
    sony_sources(data, rel, env, log, io);
#ifdef _WIN32
    driver_hooks(io);
#endif
    Flow f(io);
    const std::string& word = args.words[0];
    FlowResult r = install              ? f.install()
                   : word == "backup"   ? f.backup()
                   : word == "logs"     ? f.logs()
                   : word == "a30check" ? f.a30_check(args.words[1])
                                        : f.restore(args.words[1]);
    env.awake.stop();
    printf("\n%s%s%s\n%s\n", outcome_name(r.outcome), r.text.empty() ? "" : ": ", r.text.c_str(), r.state.c_str());
    if (r.outcome == Outcome::Done) {
        if (word != "a30check" && word != "logs" && r.code != "updated" && r.code != "newest")
            printf("Backup folder: %s\n", f.folder().c_str());
        return 0;
    }
    return r.outcome == Outcome::Cancelled ? 3 : 1;
}

int run(const std::vector<std::string>& argv, bool wizard)
{
    Args args;
    for (size_t i = 0; i < argv.size(); i++) {
        const std::string& a = argv[i];
        std::string* to = a == "--release"          ? &args.release_dir
                          : a == "--feed"           ? &args.feed
                          : a == "--backup"         ? &args.backup
                          : a == "--gpt"            ? &args.gpt
                          : a == "--dev-boot-stock" ? &args.dev_boot
                          : a == "--serial"         ? &args.serial
                          : a == "--upt"            ? &args.upt
                          : a == "--player"         ? &args.player
                          : a == "--version"        ? &args.version
                                                    : nullptr;
        if (to && i + 1 < argv.size()) {
            *to = argv[++i];
            if (to == &args.release_dir && to->empty())
                return fail("--release names no folder.");
            if (to == &args.backup && to->empty())
                return fail("--backup names no folder.");
            if (to == &args.feed && to->empty())
                return fail("--feed names no address.");
            continue;
        }
        if (a.rfind("--", 0) == 0)
            return usage();
        args.words.push_back(a);
    }
    if (wizard ? !args.words.empty() : !known(args.words))
        return usage();
    if (!args.feed.empty() && release_build())
        return fail("--feed is for developer builds only");
    if (!args.dev_boot.empty() && release_build())
        return fail("--dev-boot-stock is for developer builds only");
    if (!args.words.empty() && args.words[0] == "fbcheck" && release_build())
        return fail("fbcheck is for developer builds only");
    if (!args.words.empty() && args.words[0] == "a30check" && release_build())
        return fail("a30check is for developer builds only");
    if (!args.words.empty() && args.words[0] == "dx160check" && release_build())
        return fail("dx160check is for developer builds only");
    if (!args.upt.empty() && (args.words.empty() || args.words[0] != "dx160check"))
        return fail("--upt is for dx160check only");
    if (!args.player.empty() && (args.words.empty() || (args.words[0] != "install" && args.words[0] != "logs")))
        return fail("--player is for install and logs only");
    if (!args.player.empty() && player_board(args.player) == Board::Any)
        return usage();
    if (!args.version.empty() && (args.words.empty() || args.words[0] != "install" || !args.release_dir.empty()))
        return fail("--version is for install without --release only");
    if (!args.version.empty() && args.version[0] != 'v')
        args.version = "v" + args.version;
    if (!args.backup.empty()) {
        args.backup = absolute_path(args.backup);
        if (args.backup.empty())
            return fail("--backup names a folder that is not a full path.");
    }
    if (running_as_root())
        return fail("Do not run this as root. To let it open the player as your own user, run once: " + udev_command());
    if (running_elevated()) {
        show("Do not run this as administrator. Start it again as your own user, without Run as administrator. The "
             "driver install asks for an administrator itself.");
        return 1;
    }
#ifdef _WIN32
    std::string type = token_type();
    if (type == "unread") {
        show("Windows did not tell the installer which rights it runs with. Start it again as your own user, without "
             "Run as administrator.");
        return 1;
    }
    bool shell = false;
    if (other_user(shell)) {
        show("You started the installer under another account than the one signed in to Windows, so its files would "
             "go to that account. Close it and start it again as the account signed in to Windows. The driver install "
             "asks for an administrator's password itself.");
        return 1;
    }
    g_here = admin_token();
    g_token = "elevation: type " + type + ", admins " + (g_here ? "enabled" : "no") + ", driver " +
              (g_here ? "child" : "runas") + ", desktop user " + (shell ? "same" : "none");
#endif
    if (arm64_windows())
        return fail("This computer has an ARM processor. Use an x64 PC or Linux.");
    std::string data = data_dir();
    if (data.empty())
        return fail("There is no folder for the installer's data (HOME or LOCALAPPDATA is not set).");
    InstanceLock lock;
    std::string why;
    if (!lock.take(data, why))
        return fail(why);
#ifdef _WIN32
    if (wizard)
        return wizard_main(
            {data, args.release_dir, args.feed, args.backup, args.gpt, FUNEOS_INSTALL_VERSION, g_token, g_here});
#endif
    if (args.words[0] == "status")
        return status(data, args);
    if (args.words[0] == "report")
        return report(data, args);
    if (args.words[0] == "fbcheck")
        return fbcheck(data, args);
    if (args.words[0] == "dx160check")
        return dx160check(data, args);
    return flow(data, args);
}

}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
{
    bool dll_dirs = SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32) != FALSE;
    std::vector<std::string> a;
    bool cli = false;
    WizardArgs shot;
    bool drivers = argc > 1 && narrow(argv[1]) == kDriversFlag;
    for (int i = 1; i < argc; i++) {
        std::string s = narrow(argv[i]);
        if (s == "--cli")
            cli = true;
        else if (!drivers && (s == "--page" || s == "--shot") && i + 1 < argc)
            (s == "--page" ? shot.page : shot.shot) = narrow(argv[++i]);
        else
            a.push_back(s);
    }
    if (!a.empty() && a[0] == kDriversFlag)
        return drivers_main(a, dll_dirs);
    if (!shot.page.empty() || !shot.shot.empty()) {
        g_gui = true;
        if (release_build())
            return fail("--page is for developer builds only");
        if (shot.page.empty() || shot.shot.empty() || cli || !a.empty())
            return usage();
        shot.version = FUNEOS_INSTALL_VERSION;
        return wizard_main(shot);
    }
    if (!cli) {
        g_gui = true;
        return run(a, true);
    }
    bool own = GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_UNKNOWN && AllocConsole();
    if (own) {
        freopen("CONIN$", "r", stdin);
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
    }
    SetConsoleOutputCP(CP_UTF8);
    int rc = run(a, false);
    if (own) {
        printf("\nPress Enter to close.");
        fflush(stdout);
        read_line();
    }
    return rc;
}
#else
int main(int argc, char** argv) { return run(std::vector<std::string>(argv + 1, argv + argc), false); }
#endif
