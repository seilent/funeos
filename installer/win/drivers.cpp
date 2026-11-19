#include "drivers.h"

#include <cstdio>
#include <cstring>

#include "../core/unit.h"

#ifdef _WIN32
#include <windows.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>

#include "../core/os.h"
#include "libwdi.h"
#endif

namespace fd::inst {

namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

bool same_text(const std::string& a, const char* b)
{
    if (a.size() != std::strlen(b))
        return false;
    for (size_t i = 0; i < a.size(); i++)
        if (lower(a[i]) != lower(b[i]))
            return false;
    return true;
}

const char* compat_for(uint16_t vid, uint16_t pid)
{
    if (vid == kSonyVid)
        return kAdbCompat;
    return vid == kUbootVid && pid == kUbootPid ? kFastbootCompat : nullptr;
}

bool hex_at(const std::string& s, size_t at, size_t n, unsigned& out)
{
    out = 0;
    for (size_t i = at; i < at + n; i++) {
        char c = lower(s[i]);
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0)
            return false;
        out = out * 16 + (unsigned)v;
    }
    return true;
}

bool same_id(const DriverDev& a, const DriverDev& b)
{
    return a.vid == b.vid && a.pid == b.pid && a.composite == b.composite && (!a.composite || a.mi == b.mi);
}

void add(std::vector<DriverPkg>& out, const DriverDev& d, int from)
{
    for (const DriverPkg& p : out)
        if (same_id(p.dev, d))
            return;
    char name[48];
    if (d.composite)
        snprintf(name, sizeof name, "funeos-%04x-%04x-%02x.inf", d.vid, d.pid, d.mi);
    else
        snprintf(name, sizeof name, "funeos-%04x-%04x.inf", d.vid, d.pid);
    DriverPkg p;
    p.dev = d;
    p.from = from;
    p.inf = name;
    out.push_back(p);
}

}

bool driver_dev(const UsbDevice& d, DriverDev& out)
{
    const char* c = compat_for(d.vid, d.pid);
    const UsbIface* f = !c ? nullptr : c == kAdbCompat ? d.iface(0xff, 0x42, 0x01) : d.iface(0xff, 0x42, 0x03);
    if (!f)
        return false;
    out = DriverDev();
    out.vid = d.vid;
    out.pid = d.pid;
    out.composite = d.ifaces.size() > 1;
    out.mi = out.composite ? f->number : 0;
    out.compatible = c;
    return true;
}

std::string driver_id(const DriverDev& d)
{
    char b[16];
    if (d.composite)
        snprintf(b, sizeof b, "%04x:%04x:%02x", d.vid, d.pid, d.mi);
    else
        snprintf(b, sizeof b, "%04x:%04x", d.vid, d.pid);
    return b;
}

bool driver_id_parse(const std::string& s, DriverDev& out)
{
    unsigned v = 0, p = 0, m = 0;
    bool composite = s.size() == 12;
    if ((s.size() != 9 && !composite) || s[4] != ':' || (composite && s[9] != ':') || !hex_at(s, 0, 4, v) ||
        !hex_at(s, 5, 4, p) || (composite && !hex_at(s, 10, 2, m)))
        return false;
    const char* c = compat_for((uint16_t)v, (uint16_t)p);
    if (!c)
        return false;
    out = DriverDev();
    out.vid = (uint16_t)v;
    out.pid = (uint16_t)p;
    out.composite = composite;
    out.mi = (uint8_t)m;
    out.compatible = c;
    return true;
}

std::vector<DriverPkg> driver_plan(const std::vector<DriverDev>& driverless, const std::vector<DriverDev>& wanted,
                                   const DriverPolicy& policy)
{
    std::vector<DriverPkg> out;
    int sony = -1;
    bool stock_pid = false;
    for (const DriverDev& w : wanted) {
        const char* c = compat_for(w.vid, w.pid);
        for (size_t i = 0; c && i < driverless.size(); i++) {
            const DriverDev& d = driverless[i];
            if (!same_id(d, w) || !same_text(d.compatible, c))
                continue;
            add(out, d, (int)i);
            if (d.vid == kSonyVid && sony < 0)
                sony = (int)i;
            stock_pid = stock_pid || (d.vid == kSonyVid && d.pid == kStockAdbPid);
            break;
        }
    }
    if (sony >= 0 && !stock_pid) {
        DriverDev d = driverless[sony];
        d.pid = kStockAdbPid;
        add(out, d, -1);
    }
    if (policy.stage_fastboot) {
        DriverDev d;
        d.vid = kUbootVid;
        d.pid = kUbootPid;
        d.compatible = kFastbootCompat;
        d.desc = "NW-A105 fastboot";
        add(out, d, -1);
    }
    return out;
}

std::string driver_refused(const std::string& arg)
{
    std::string s = std::to_string(arg.size()) + " bytes";
    char b[4];
    for (size_t i = 0; i < arg.size() && i < 32; i++) {
        snprintf(b, sizeof b, "%02x", (unsigned char)arg[i]);
        s += (i ? "" : " ") + std::string(b);
    }
    return arg.size() > 32 ? s + " ..." : s;
}

std::string driver_text(const DriverPkg& p)
{
    char b[96];
    snprintf(b, sizeof b, "%04x:%04x", p.dev.vid, p.dev.pid);
    std::string s = b;
    if (p.dev.composite) {
        snprintf(b, sizeof b, " mi %02x", p.dev.mi);
        s += b;
    }
    return s + (p.from >= 0 ? " present " : " staged ") + p.inf + " (" + p.dev.desc + ")";
}

#ifdef _WIN32

namespace {

constexpr UINT kLogMsg = WM_APP + 2;
std::string* g_log = nullptr;

void read_one()
{
    char b[1024];
    DWORD n = 0;
    if (wdi_read_logger(b, sizeof b, &n) == WDI_SUCCESS && n > 0 && g_log)
        *g_log += std::string(b, strnlen(b, n < sizeof b ? n : sizeof b)) + "\n";
}

LRESULT CALLBACK log_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m != kLogMsg)
        return DefWindowProcW(h, m, w, l);
    read_one();
    return 0;
}

void drain(HWND w)
{
    MSG m;
    while (w && PeekMessageW(&m, w, kLogMsg, kLogMsg, PM_REMOVE))
        read_one();
}

std::string scratch(std::string& why)
{
    wchar_t w[MAX_PATH + 1];
    UINT n = GetSystemWindowsDirectoryW(w, MAX_PATH + 1);
    if (!n || n > MAX_PATH) {
        why = !n ? "GetSystemWindowsDirectoryW error " + std::to_string(GetLastError())
                 : "GetSystemWindowsDirectoryW needs " + std::to_string(n) + " characters";
        return "";
    }
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;RC;;;OW)",
                                                              SDDL_REVISION_1, &sd, nullptr)) {
        why = "ConvertStringSecurityDescriptorToSecurityDescriptorW error " + std::to_string(GetLastError());
        return "";
    }
    SECURITY_ATTRIBUTES sa = {sizeof sa, sd, FALSE};
    std::string dir;
    for (int i = 0; i < 4 && dir.empty(); i++) {
        std::string d = path_join(path_join(narrow(w), "Temp"), "funeos-drivers-" + random_hex(8));
        if (CreateDirectoryW(wpath(d).c_str(), &sa)) {
            dir = d;
            continue;
        }
        DWORD e = GetLastError();
        why = "CreateDirectoryW " + d + ": error " + std::to_string(e);
        if (e != ERROR_ALREADY_EXISTS)
            break;
    }
    LocalFree(sd);
    return dir;
}

int install_all(std::string& log, const std::vector<DriverDev>& wanted)
{
    if (!IsUserAnAdmin()) {
        log += "not elevated\n";
        return 2;
    }
    WNDCLASSW wc = {};
    wc.lpfnWndProc = log_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"funeos-install-drivers";
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    g_log = &log;
    if (w)
        wdi_register_logger(w, kLogMsg, 0);
    wdi_device_info* list = nullptr;
    wdi_options_create_list lo = {};
    lo.trim_whitespaces = TRUE;
    int r = wdi_create_list(&list, &lo);
    drain(w);
    log += std::string("list: ") + wdi_strerror(r) + "\n";
    std::vector<DriverDev> devs;
    std::vector<wdi_device_info*> src;
    for (wdi_device_info* p = list; p; p = p->next) {
        DriverDev d;
        d.vid = p->vid;
        d.pid = p->pid;
        d.mi = p->mi;
        d.composite = p->is_composite != FALSE;
        d.compatible = p->compatible_id ? p->compatible_id : "";
        d.desc = p->desc ? p->desc : "";
        log += "driverless " + std::string(p->hardware_id ? p->hardware_id : "") + " " + d.compatible + " (" + d.desc +
               ")\n";
        devs.push_back(d);
        src.push_back(p);
    }
    for (const DriverDev& d : wanted)
        log += "wanted " + driver_id(d) + "\n";
    std::vector<DriverPkg> plan = driver_plan(devs, wanted, DriverPolicy());
    std::string why, dir = plan.empty() ? "" : scratch(why);
    if (!plan.empty() && dir.empty())
        log += "temp dir: " + why + "\n";
    int failed = 0;
    for (const DriverPkg& p : plan) {
        wdi_device_info d = {};
        if (p.from >= 0)
            d = *src[p.from];
        d.next = nullptr;
        d.vid = p.dev.vid;
        d.pid = p.dev.pid;
        d.is_composite = p.dev.composite ? TRUE : FALSE;
        d.mi = p.dev.mi;
        std::string desc = p.dev.desc.empty() ? p.inf : p.dev.desc;
        d.desc = &desc[0];
        wdi_options_prepare_driver po = {};
        po.driver_type = WDI_WINUSB;
        po.device_guid = const_cast<char*>(kDriverGuid);
        wdi_options_install_driver io = {};
        io.pending_install_timeout = 120000;
        int pr = dir.empty() ? WDI_ERROR_RESOURCE : wdi_prepare_driver(&d, dir.c_str(), p.inf.c_str(), &po);
        int ir = pr == WDI_SUCCESS ? wdi_install_driver(&d, dir.c_str(), p.inf.c_str(), &io) : pr;
        drain(w);
        log += driver_text(p) + ": " + wdi_strerror(ir) + "\n";
        if (ir != WDI_SUCCESS)
            failed++;
    }
    wdi_destroy_list(list);
    if (!dir.empty()) {
        std::vector<std::string> names;
        if (!list_dir(dir, names, &why))
            log += "temp dir: " + why + "\n";
        for (const std::string& n : names)
            remove_file(path_join(dir, n));
        if (!RemoveDirectoryW(wpath(dir).c_str())) {
            DWORD e = GetLastError();
            log += "temp dir: RemoveDirectoryW " + dir + ": error " + std::to_string(e) + "\n";
        }
    }
    if (w) {
        drain(w);
        wdi_unregister_logger(w);
        DestroyWindow(w);
    }
    g_log = nullptr;
    if (plan.empty()) {
        log += "no device to install\n";
        return 3;
    }
    return failed ? 1 : 0;
}

}

int drivers_main(const std::vector<std::string>& args, bool dll_dirs)
{
    std::string out, log;
    std::vector<DriverDev> wanted;
    for (size_t i = 1; i + 1 < args.size(); i++) {
        DriverDev d;
        if (args[i] == "--out")
            out = args[++i];
        else if (args[i] != "--dev")
            continue;
        else if (driver_id_parse(args[++i], d))
            wanted.push_back(d);
        else
            log += "not a player id: " + driver_refused(args[i]) + "\n";
    }
    int rc = 4;
    if (dll_dirs)
        rc = install_all(log, wanted);
    else
        log += "SetDefaultDllDirectories failed\n";
    if (!out.empty())
        write_file(out, log);
    return rc;
}

bool drivers_elevate(void* owner, const std::string& data, const DriverDev& dev, std::string& log, std::string& why)
{
    std::vector<wchar_t> exe(32768);
    DWORD n = GetModuleFileNameW(nullptr, exe.data(), (DWORD)exe.size());
    std::string out = path_join(path_join(data, "logs"), "drivers-" + random_hex(4) + ".txt");
    if (!n || n >= exe.size() || !make_dirs(dir_of(out))) {
        why = kDriverFailed;
        return false;
    }
    std::wstring params = L"--drivers --out \"" + wide(out) + L"\"";
    if (dev.vid)
        params += L" --dev " + wide(driver_id(dev));
    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof sei;
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    sei.hwnd = (HWND)owner;
    sei.lpVerb = L"runas";
    sei.lpFile = exe.data();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_HIDE;
    BOOL ran = ShellExecuteExW(&sei);
    DWORD err = ran ? 0 : GetLastError();
    if (SUCCEEDED(co))
        CoUninitialize();
    if (!ran || !sei.hProcess) {
        log += "elevation: error " + std::to_string(err) + "\n";
        why = kDriverDecline;
        return false;
    }
    DWORD code = 1;
    bool ended = WaitForSingleObject(sei.hProcess, kDriverWaitMs) == WAIT_OBJECT_0;
    if (ended)
        GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    if (!ended) {
        log += "drivers: no exit in " + std::to_string(kDriverWaitMs / 60000) + " minutes\n";
        why = kDriverFailed;
        return false;
    }
    std::string text;
    if (read_file(out, text))
        log += text;
    remove_file(out);
    log += "drivers exit " + std::to_string(code) + "\n";
    if (code == 0)
        return true;
    why = code == 2 ? kDriverDecline : kDriverFailed;
    return false;
}

#endif

}
