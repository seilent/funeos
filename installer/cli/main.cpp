#include <cstdio>
#include <string>
#include <vector>

#include "../core/adbkey.h"
#include "../core/clock.h"
#include "../core/lock.h"
#include "../core/log.h"
#include "../core/os.h"
#include "../core/release.h"
#include "../core/stock.h"
#include "../core/unit.h"
#include "../core/usb.h"

#ifdef _WIN32
#include <windows.h>
#endif

using namespace fd::inst;

namespace {

int usage()
{
    fprintf(stderr, "usage: funeos-install [--release DIR] [--backup DIR] install | restore android|fastboot|locked | "
                    "status | report\n");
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

int status(const std::string& data, const std::string& release_dir)
{
    Clock& clock = system_clock();
    Log log(clock);
    log.open(log_path(data, clock.unix_s(), ""));
    std::string why;
    const StockTable& stock = stock_builtin(&why);
    if (!why.empty())
        return fail(why);
    Release r;
    why = release_check(release_dir, release_policy(), r);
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

int run(const std::vector<std::string>& args)
{
    std::string release_dir = exe_dir(), backup;
    std::vector<std::string> words;
    for (size_t i = 0; i < args.size(); i++) {
        if ((args[i] == "--release" || args[i] == "--backup") && i + 1 < args.size()) {
            (args[i] == "--release" ? release_dir : backup) = args[i + 1];
            i++;
            continue;
        }
        if (args[i].rfind("--", 0) == 0)
            return usage();
        words.push_back(args[i]);
    }
    if (!known(words))
        return usage();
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
    if (words[0] == "status")
        return status(data, release_dir);
    fprintf(stderr, "funeos-install: %s is not implemented yet\n", words[0].c_str());
    return 2;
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
