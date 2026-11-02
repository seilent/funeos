#include <atomic>
#include <csignal>
#include <cstdio>
#include <string>
#include <vector>

#include "../core/adbkey.h"
#include "../core/awake.h"
#include "../core/clock.h"
#include "../core/flow.h"
#include "../core/lock.h"
#include "../core/log.h"
#include "../core/ops.h"
#include "../core/os.h"
#include "../core/release.h"
#include "../core/report.h"
#include "../core/stock.h"
#include "../core/unit.h"
#include "../core/usb.h"

#ifdef _WIN32
#include <windows.h>
#endif

#ifndef FUNEOS_INSTALL_VERSION
#define FUNEOS_INSTALL_VERSION "dev"
#endif

using namespace fd::inst;

namespace {

constexpr uint64_t kStatusMs = 30000;
constexpr size_t kReportLines = 5000;

std::atomic<int> g_stop{0};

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
    explicit ConsoleUi(Clock& c) : clock_(c) {}

    void gate(Gate g, const std::string& text) override
    {
        name_ = g == Gate::Wait ? "" : gate_name(g);
        printf("\n%s%s%s\n", name_.c_str(), name_.empty() ? "" : ": ", text.c_str());
        fflush(stdout);
        last_ = clock_.now_ms();
        text_ = text;
    }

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
        printf("\nBack up the player's internal storage first? [Y/n]: ");
        fflush(stdout);
        std::string a = read_line();
        c.internal = a.empty() || a == "y" || a == "Y" || a == "yes";
        printf("Partition backup: 1 everything but the funeOS copy (about 4.6 GB, default), 2 without Android's copy "
               "(about 1.2 GB), 3 none: ");
        fflush(stdout);
        a = read_line();
        c.parts = a == "2" ? PartSet::NoStock : a == "3" ? PartSet::None : PartSet::All;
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

    void tick() override
    {
        if (clock_.now_ms() - last_ < kStatusMs)
            return;
        last_ = clock_.now_ms();
        printf("still waiting%s%s\n", name_.empty() ? ": " : " at ", name_.empty() ? text_.c_str() : name_.c_str());
        fflush(stdout);
    }

private:
    Clock& clock_;
    uint64_t last_ = 0;
    bool told_ = false;
    std::string name_, text_;
};

int usage()
{
    fprintf(stderr, "usage: funeos-install [--release DIR] [--backup DIR] [--gpt FILE] install | restore "
                    "android|fastboot|locked | status | report\n");
    return 2;
}

int fail(const std::string& why)
{
    fprintf(stderr, "funeos-install: %s\n", why.c_str());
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
        return w.size() == 2 && (w[1] == "android" || w[1] == "fastboot" || w[1] == "locked");
    return w.size() == 1 && (w[0] == "install" || w[0] == "status" || w[0] == "report");
}

struct Args {
    std::string release_dir, backup, gpt, dev_boot;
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
    Release r;
    why = release_check(args.release_dir, release_policy(), r);
    if (why.empty())
        printf("release: %s seq %u%s, %s\n", r.version.c_str(), r.seq, r.test_signed ? " test signed" : "",
               r.sha_hex.c_str());
    else
        printf("release: %s%s\n", why.c_str(), file_exists(r.upt) ? "" : ". Extract the zip first.");
    AdbKey key;
    if (!key.load_or_make(path_join(data, "adbkey"), why))
        return fail(why);
    std::unique_ptr<Transport> usb = usb_transport(why);
    if (!usb)
        return fail(why);
    StatusIo io{*usb, clock, log, &key, stock, data};
    printf("%s", status_text(unit_status(io)).c_str());
    return 0;
}

int report(const std::string& data, const Args& args)
{
    std::string serial = newest_unit(data), why;
    Journal j;
    if (!serial.empty() && !j.open(path_join(unit_dir(data, serial), kJournalFile), why))
        return fail(why);
    ReportIn in;
    in.version = FUNEOS_INSTALL_VERSION;
    in.serial = serial;
    in.folder = !args.backup.empty() ? args.backup : j.folder();
    in.data = data;
    in.outcome = "report";
    in.journal = serial.empty() ? nullptr : &j;
    in.at = system_clock().unix_s();
    in.log = unit_log(data, serial, kReportLines);
    std::string path = write_report(in, why);
    if (path.empty())
        return fail(why);
    printf("report: %s\n", path.c_str());
    return 0;
}

int flow(const std::string& data, const Args& args)
{
    Clock& clock = system_clock();
    Log log(clock);
    log.open(log_path(data, clock.unix_s(), ""));
    log.line(std::string("funeos-install ") + FUNEOS_INSTALL_VERSION + " on " + os_text());
    std::string why;
    const StockTable& stock = stock_builtin(&why);
    if (!why.empty())
        return fail(why);
    Release rel;
    bool install = args.words[0] == "install";
    if (install) {
        why = release_check(args.release_dir, release_policy(), rel);
        if (!why.empty())
            return fail(why + (file_exists(rel.upt) ? "" : ". Extract the zip first."));
        printf("funeOS %s, seq %u\n", rel.version.c_str(), rel.seq);
    }
    AdbKey key;
    if (!key.load_or_make(path_join(data, "adbkey"), why))
        return fail(why);
    std::unique_ptr<Transport> usb = usb_transport(why);
    if (!usb)
        return fail(why);
    Awake awake;
    if (!awake.start(why))
        printf("warning: %s\n", why.c_str());
    printf("%s\n", kKeepAwake);
    if (pc_battery_low(pc_power()))
        printf("warning: this computer runs on battery under %d %%; connect its charger.\n", kPcBatteryLow);
    catch_stop();
    ConsoleUi ui(clock);
    FlowIo io{*usb, clock, log, key, stock, ui};
    io.release = install ? &rel : nullptr;
    io.data = data;
    io.folder = args.backup;
    io.gpt_file = args.gpt;
    io.dev_boot_stock = args.dev_boot;
    io.version = FUNEOS_INSTALL_VERSION;
    Flow f(io);
    FlowResult r = install ? f.install() : f.restore(args.words[1]);
    awake.stop();
    printf("\n%s%s%s\n%s\n", outcome_name(r.outcome), r.text.empty() ? "" : ": ", r.text.c_str(), r.state.c_str());
    if (r.outcome == Outcome::Done) {
        printf("Backup folder: %s\n", f.folder().c_str());
        return 0;
    }
    ReportIn in;
    in.version = FUNEOS_INSTALL_VERSION;
    in.serial = f.serial();
    in.folder = f.folder();
    in.data = data;
    in.outcome = std::string(outcome_name(r.outcome)) + " " + r.code;
    in.journal = &f.journal();
    in.log = f.serial().empty() ? log.tail() : unit_log(data, f.serial(), kReportLines);
    in.reads = f.reads();
    in.at = clock.unix_s();
    std::string path = write_report(in, why);
    if (!path.empty())
        printf("Report: %s\n", path.c_str());
    return r.outcome == Outcome::Cancelled ? 3 : 1;
}

int run(const std::vector<std::string>& argv)
{
    Args args;
    args.release_dir = exe_dir();
    for (size_t i = 0; i < argv.size(); i++) {
        const std::string& a = argv[i];
        std::string* to = a == "--release"          ? &args.release_dir
                          : a == "--backup"         ? &args.backup
                          : a == "--gpt"            ? &args.gpt
                          : a == "--dev-boot-stock" ? &args.dev_boot
                                                    : nullptr;
        if (to && i + 1 < argv.size()) {
            *to = argv[++i];
            continue;
        }
        if (a.rfind("--", 0) == 0)
            return usage();
        args.words.push_back(a);
    }
    if (!known(args.words))
        return usage();
    if (!args.dev_boot.empty() && release_build())
        return fail("--dev-boot-stock is for developer builds only");
    if (running_as_root())
        return fail("Do not run this as root. To let it open the player as your own user, run once: " + udev_command());
    if (arm64_windows())
        return fail("This computer has an ARM processor. Use an x64 PC or Linux.");
    std::string data = data_dir();
    if (data.empty())
        return fail("no folder for the installer's data (HOME or LOCALAPPDATA is not set)");
    InstanceLock lock;
    std::string why;
    if (!lock.take(data, why))
        return fail(why);
    if (args.words[0] == "status")
        return status(data, args);
    if (args.words[0] == "report")
        return report(data, args);
    return flow(data, args);
}

}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> a;
    for (int i = 1; i < argc; i++)
        a.push_back(narrow(argv[i]));
    return run(a);
}
#else
int main(int argc, char** argv) { return run(std::vector<std::string>(argv + 1, argv + argc)); }
#endif
