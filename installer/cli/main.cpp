#include <atomic>
#include <csignal>
#include <cstdio>
#include <string>
#include <vector>

#include "../core/adbkey.h"
#include "../core/clock.h"
#include "../core/fastboot.h"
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
#endif

#ifndef FUNEOS_INSTALL_VERSION
#define FUNEOS_INSTALL_VERSION "dev"
#endif

using namespace fd::inst;

namespace {

constexpr uint64_t kStatusMs = 30000;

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
#endif

    void say(const std::string& line) override
    {
        printf("%s\n", line.c_str());
        fflush(stdout);
    }

    bool ask(Ask, const std::string& text) override
    {
        printf("\n%s\nType yes to go on: ", text.c_str());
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
        printf("Partition backup: 1 small: partition table, small partitions and Android's boot (about 0.23 GB, "
               "default), 2 everything but the Android system funeOS replaces (about 4.6 GB), 3 none: ");
        fflush(stdout);
        a = read_line();
        c.parts = a == "2" ? PartSet::All : a == "3" ? PartSet::None : PartSet::Small;
        printf("Backup folder [%s]: ", c.folder.c_str());
        fflush(stdout);
        a = read_line();
        if (!a.empty())
            c.folder = a;
        return true;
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

    std::string set_folder() override
    {
        return "run restore sony again with --backup naming the folder that holds its backup";
    }

    void tick() override
    {
        if (clock_.now_ms() - last_ < kStatusMs)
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
        for (const std::string& l : lines_of(log))
            log_.line("driver: " + l);
        if (!ok)
            printf("%s\n", why.c_str());
        last_ = clock_.now_ms();
    }

    DriverDev dev_;
#endif
    Clock& clock_;
    Log& log_;
    uint64_t last_ = 0;
    bool told_ = false, kept_on_ = false;
    std::string name_, text_, cmd_;
};

int usage()
{
#ifdef _WIN32
    show("usage: funeos-install [--cli] [--release DIR] [--backup DIR] [--gpt FILE] install | backup | restore "
         "android|fastboot|locked|sony | status | report");
#else
    show("usage: funeos-install [--release DIR] [--backup DIR] [--gpt FILE] install | backup | restore "
         "android|fastboot|locked|sony | status | report");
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
        return w.size() == 2 && (w[1] == "android" || w[1] == "fastboot" || w[1] == "locked" || w[1] == "sony");
    if (w[0] == "a30check")
        return w.size() == 2 && (w[1] == "hashes" || w[1] == "logs");
    return w.size() == 1 && (w[0] == "install" || w[0] == "backup" || w[0] == "status" || w[0] == "report" ||
                             w[0] == "fbcheck" || w[0] == "dx160check");
}

struct Args {
    std::string release_dir, feed, backup, gpt, dev_boot, serial;
    std::vector<std::string> words;
};

int status(const std::string& data, const Args& args)
{
    Clock& clock = system_clock();
    Log log(clock);
    log.open(log_path(data, clock.unix_s(), ""));
    std::string why;
    const StockTable& stock = stock_builtin(&why);
    if (!why.empty())
        return fail(why);
    A105Release r;
    why = args.release_dir.empty() ? "" : release_check(args.release_dir, release_policy(), r);
    if (!args.release_dir.empty() && why.empty())
        printf("release: %s seq %u%s, %s\n", r.version.c_str(), r.seq, r.test_signed ? " test signed" : "",
               r.sha_hex.c_str());
    else if (!args.release_dir.empty())
        printf("release: %s\n", why.c_str());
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

int dx160check(const std::string& data)
{
    Clock& clock = system_clock();
    Log log(clock);
    log.open(log_path(data, clock.unix_s(), ""));
    std::string why;
    std::unique_ptr<Transport> usb = usb_transport(why);
    if (!usb)
        return fail(why);
    std::vector<UsbDevice> loaders;
    for (const UsbDevice& d : usb->list())
        if (unit_kind(d) == UnitKind::DX160Loader)
            loaders.push_back(d);
    if (loaders.size() != 1)
        return fail(loaders.empty() ? "no DX160 in loader mode" : "more than one Rockchip loader is connected");
    Rkusb rk(*usb, clock, log);
    std::vector<uint8_t> parm;
    RkError e = rk.open(loaders[0]);
    if (e.ok()) {
        printf("emmc: %llu sectors\n", (unsigned long long)rk.emmc());
        e = rk.layout(parm);
    }
    if (e.ok())
        printf("layout: ok, userdata from %u to %llu\n", rk.userdata().start, (unsigned long long)rk.end());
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
    bool reset = e.ok() || (e.status == RkStatus::Layout && rk.parm());
    RkError r = reset ? rk.reset() : RkError();
    rk.close();
    printf("rd 1: %s\n", !reset ? "not sent" : r.ok() ? "sent" : "failed");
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
    if (!args.feed.empty())
        rel.feed = args.feed;
    rel.version = FUNEOS_INSTALL_VERSION;
    rel.rerun = ui.rerun(true);
    rel.retry = ui.retry(true);
    rel.cancelled = [] { return g_stop.load() != 0; };
    rel.say = [](const std::string& line) {
        printf("%s\n", line.c_str());
        fflush(stdout);
    };
    catch_stop();
    std::string why = run_start(data, rel, install, env, log);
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
    io.release_a30 = install && env.a30 ? &env.release_a30 : nullptr;
    io.release_a50 = install && env.a50 ? &env.release_a50 : nullptr;
    io.release_dx160 = install && env.dx160 ? &env.release_dx160 : nullptr;
    io.a105_why = env.a105_why;
    io.a30_why = env.a30_why;
    io.a50_why = env.a50_why;
    io.awake_why = env.awake_why;
    io.data = data;
    io.folder = args.backup;
    io.gpt_file = args.gpt;
    io.dev_boot_stock = args.dev_boot;
    io.version = FUNEOS_INSTALL_VERSION;
    sony_sources(data, rel, env, log, io);
#ifdef _WIN32
    io.mtk_inf = [] { return driver_store_inf(kMtkInf); };
#endif
    Flow f(io);
    const std::string& word = args.words[0];
    FlowResult r = install              ? f.install()
                   : word == "backup"   ? f.backup()
                   : word == "a30check" ? f.a30_check(args.words[1])
                                        : f.restore(args.words[1]);
    env.awake.stop();
    printf("\n%s%s%s\n%s\n", outcome_name(r.outcome), r.text.empty() ? "" : ": ", r.text.c_str(), r.state.c_str());
    if (r.outcome == Outcome::Done) {
        if (word != "a30check")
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
                                                    : nullptr;
        if (to && i + 1 < argv.size()) {
            *to = argv[++i];
            if (to == &args.release_dir && to->empty())
                return fail("--release names no folder.");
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
        show("This installer runs under another account than the one signed in to Windows, so its files would go to "
             "that account. Close it and start it again as the account signed in to Windows. The driver install asks "
             "for an administrator's password itself.");
        return 1;
    }
    g_here = admin_token();
    g_token = "token: type " + type + ", admins " + (g_here ? "enabled" : "no") + ", driver " +
              (g_here ? "child" : "runas") + ", desktop user " + (shell ? "same" : "none");
#endif
    if (arm64_windows())
        return fail("This computer has an ARM processor. Use an x64 PC or Linux.");
    std::string data = data_dir();
    if (data.empty())
        return fail("The installer has no folder for its data (HOME or LOCALAPPDATA is not set).");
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
        return dx160check(data);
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
