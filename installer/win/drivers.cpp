#include "drivers.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "../core/flow.h"
#include "../core/unit.h"

#ifdef _WIN32
#include <windows.h>
#include <sddl.h>
#include <setupapi.h>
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

bool same_compat(const std::string& got, const char* want)
{
    std::string tail = want + 4;
    size_t at = got.size() < tail.size() ? 0 : got.size() - tail.size();
    return at > 0 && (got[at - 1] == '\\' || got[at - 1] == '&') && same_text(got.substr(at), tail.c_str());
}

template <size_t N> bool in_list(const uint16_t (&ids)[N], uint16_t pid)
{
    return std::find(ids, ids + N, pid) != ids + N;
}

const char* m500_compat(uint16_t pid)
{
    if (!kM500Ships)
        return nullptr;
    return in_list(m500_guess::kFastbootPids, pid) ? kFastbootCompat
           : in_list(m500_guess::kAdbPids, pid)    ? kAdbCompat
                                                   : nullptr;
}

const char* compat_for(uint16_t vid, uint16_t pid)
{
    if (vid == kSonyVid)
        return stock_pid(pid) ? kAdbCompat : nullptr;
    if (vid == kGoogleVid)
        return pid == kFuneosPid ? kAdbCompat : m500_compat(pid);
    if (vid == kMtkVid)
        return pid == kMtkPid ? kMtkCompat : nullptr;
    if (vid == kRockVid)
        return pid == kRockLoaderPid ? kRkCompat
               : std::find(std::begin(kDX160AdbPids), std::end(kDX160AdbPids), pid) != std::end(kDX160AdbPids)
                   ? kAdbCompat
                   : nullptr;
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
    bool whole = c == kMtkCompat || c == kRkCompat;
    const UsbIface* f = !c || c == kMtkCompat ? nullptr
                        : c == kRkCompat      ? d.iface(0xff, 0x06, 0x05)
                        : c == kAdbCompat     ? d.iface(0xff, 0x42, 0x01)
                                              : d.iface(0xff, 0x42, 0x03);
    if (!f && c != kMtkCompat)
        return false;
    out = DriverDev();
    out.vid = d.vid;
    out.pid = d.pid;
    out.composite = !whole && d.ifaces.size() > 1;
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
    if (!c || ((c == kMtkCompat || c == kRkCompat) && composite))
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
    bool staged_0d00 = false;
    for (const DriverDev& w : wanted) {
        const char* c = compat_for(w.vid, w.pid);
        for (size_t i = 0; c && i < driverless.size(); i++) {
            const DriverDev& d = driverless[i];
            if (!same_id(d, w) || (c != kMtkCompat && c != kRkCompat && !same_compat(d.compatible, c)))
                continue;
            add(out, d, (int)i);
            if (d.vid == kSonyVid && sony < 0)
                sony = (int)i;
            staged_0d00 = staged_0d00 || (d.vid == kSonyVid && d.pid == kStockAdbPid);
            break;
        }
    }
    if (sony >= 0 && !staged_0d00) {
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
    if (policy.stage_mtk) {
        DriverDev d;
        d.vid = kMtkVid;
        d.pid = kMtkPid;
        d.compatible = kMtkCompat;
        d.desc = kA40Ships ? "NW-A30, NW-A40 and NW-A50 download mode" : "NW-A30 and NW-A50 download mode";
        add(out, d, -1);
    }
    if (policy.stage_m500) {
        DriverDev d;
        d.vid = kGoogleVid;
        d.pid = m500_guess::kFastbootPids[0];
        d.compatible = kFastbootCompat;
        d.desc = "M500 bootloader mode";
        add(out, d, -1);
    }
    if (policy.stage_rk) {
        DriverDev d;
        d.vid = kRockVid;
        d.pid = kRockLoaderPid;
        d.compatible = kRkCompat;
        d.desc = "DX160 loader mode";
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

std::string driver_other(const std::string& log)
{
    const std::string key = "other driver ", dkey = "other device ";
    std::string name, desc;
    for (size_t at = 0; at < log.size();) {
        size_t end = log.find('\n', at);
        size_t stop = end == std::string::npos ? log.size() : end;
        if (log.compare(at, key.size(), key) == 0)
            name = log.substr(at + key.size(), stop - at - key.size());
        else if (log.compare(at, dkey.size(), dkey) == 0)
            desc = log.substr(at + dkey.size(), stop - at - dkey.size());
        at = stop + 1;
    }
    if (name.empty())
        return "";
    return "Windows uses another driver (" + name + ") for the player's connection. In Device Manager, uninstall " +
           (desc.empty() ? std::string("the player's device") : "\"" + desc + "\"") +
           " with its driver, then connect the player again.";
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
        std::string name = random_hex(8);
        if (name.empty()) {
            why = "no random name (RtlGenRandom failed)";
            break;
        }
        std::string d = path_join(path_join(narrow(w), "Temp"), "funeos-drivers-" + name);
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

struct PipeRead {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    ULONG client = 0;
    std::string text;
};

DWORD WINAPI pipe_read(void* arg)
{
    PipeRead* r = (PipeRead*)arg;
    if (!ConnectNamedPipe(r->pipe, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED)
        return 1;
    if (!GetNamedPipeClientProcessId(r->pipe, &r->client))
        r->client = 0;
    char b[4096];
    DWORD got = 0;
    while (ReadFile(r->pipe, b, sizeof b, &got, nullptr) && got)
        r->text.append(b, got);
    return 0;
}

std::wstring quoted(const std::wstring& a)
{
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : a) {
        if (c == L'\\') {
            slashes++;
            continue;
        }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}

void pipe_stop(HANDLE th)
{
    while (WaitForSingleObject(th, 100) == WAIT_TIMEOUT)
        CancelSynchronousIo(th);
    CloseHandle(th);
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
    auto mtk = [](const auto& d) { return d.vid == kMtkVid; };
    auto rk = [](const auto& d) { return d.vid == kRockVid && d.pid == kRockLoaderPid; };
    auto m500 = [](const auto& d) {
        return kM500Ships && d.vid == kGoogleVid && in_list(m500_guess::kFastbootPids, d.pid);
    };
    auto unplanned = [&](auto is) {
        return std::any_of(wanted.begin(), wanted.end(), is) &&
               std::none_of(plan.begin(), plan.end(), [&](const DriverPkg& p) { return is(p.dev); });
    };
    bool stage = unplanned(mtk), stage_rk = unplanned(rk), stage_m500 = unplanned(m500);
    std::string other, other_desc;
    if ((plan.empty() && !wanted.empty()) || stage || stage_rk || stage_m500) {
        wdi_device_info* all = nullptr;
        wdi_options_create_list la = {};
        la.list_all = TRUE;
        la.trim_whitespaces = TRUE;
        int ar = wdi_create_list(&all, &la);
        if (ar != WDI_SUCCESS)
            log += std::string("list all: ") + wdi_strerror(ar) + "\n";
        if (ar == WDI_SUCCESS) {
            for (wdi_device_info* p = all; p; p = p->next) {
                DriverDev d;
                d.vid = p->vid;
                d.pid = p->pid;
                d.mi = p->mi;
                d.composite = p->is_composite != FALSE;
                std::string drv = p->driver ? p->driver : "";
                for (const DriverDev& x : wanted)
                    if (same_id(d, x) && !drv.empty() && !same_text(drv, "WinUSB")) {
                        other = drv;
                        other_desc = p->desc ? p->desc : "";
                    }
            }
            wdi_destroy_list(all);
        }
        drain(w);
    }
    if ((stage || stage_rk || stage_m500) && other.empty()) {
        DriverPolicy policy;
        policy.stage_mtk = stage;
        policy.stage_rk = stage_rk;
        policy.stage_m500 = stage_m500;
        plan = driver_plan(devs, wanted, policy);
    }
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
    if (plan.empty() && !other.empty()) {
        log += "other driver " + other + "\n";
        if (!other_desc.empty())
            log += "other device " + other_desc + "\n";
        return 5;
    }
    if (plan.empty()) {
        log += "no device to install\n";
        return 3;
    }
    return failed ? 1 : 0;
}

}

std::string driver_store_inf(const char* name)
{
    wchar_t w[MAX_PATH + 1];
    UINT n = GetSystemWindowsDirectoryW(w, MAX_PATH + 1);
    if (!n || n > MAX_PATH)
        return "";
    std::wstring dir = std::wstring(w) + L"\\INF\\";
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((dir + L"oem*.inf").c_str(), &f);
    if (h == INVALID_HANDLE_VALUE)
        return "";
    std::string found;
    do {
        std::wstring path = dir + f.cFileName;
        DWORD need = 0;
        if (!SetupGetInfInformationW(path.c_str(), INFINFO_INF_NAME_IS_ABSOLUTE, nullptr, 0, &need) || !need)
            continue;
        std::vector<BYTE> buf(need);
        PSP_INF_INFORMATION info = (PSP_INF_INFORMATION)buf.data();
        SP_ORIGINAL_FILE_INFO_W orig = {};
        orig.cbSize = sizeof orig;
        if (SetupGetInfInformationW(path.c_str(), INFINFO_INF_NAME_IS_ABSOLUTE, info, need, nullptr) &&
            SetupQueryInfOriginalFileInformationW(info, 0, nullptr, &orig) &&
            same_text(narrow(orig.OriginalInfName), name))
            found = narrow(f.cFileName);
    } while (found.empty() && FindNextFileW(h, &f));
    FindClose(h);
    return found;
}

std::string driver_service(uint16_t vid, uint16_t pid)
{
    char want[32];
    snprintf(want, sizeof want, "USB\\VID_%04X&PID_%04X", vid, pid);
    HDEVINFO set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE)
        return "";
    std::string out;
    SP_DEVINFO_DATA d = {};
    d.cbSize = sizeof d;
    for (DWORD i = 0; out.empty() && SetupDiEnumDeviceInfo(set, i, &d); i++) {
        wchar_t ids[1024] = {};
        if (!SetupDiGetDeviceRegistryPropertyW(set, &d, SPDRP_HARDWAREID, nullptr, (BYTE*)ids,
                                               sizeof ids - 2 * sizeof(wchar_t), nullptr))
            continue;
        bool hit = false;
        for (const wchar_t* p = ids; *p && !hit; p += wcslen(p) + 1) {
            std::string id = narrow(p);
            hit = same_text(id.substr(0, strlen(want)), want);
        }
        wchar_t svc[256] = {};
        if (hit)
            out = SetupDiGetDeviceRegistryPropertyW(set, &d, SPDRP_SERVICE, nullptr, (BYTE*)svc,
                                                    sizeof svc - sizeof(wchar_t), nullptr)
                      ? narrow(svc)
                      : "none";
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
}

void driver_hooks(FlowIo& io)
{
    io.mtk_inf = [] { return driver_store_inf(kMtkInf); };
    io.rk_inf = [] { return driver_store_inf(kRkInf); };
    io.rk_bare = [] { return driver_service(kRockVid, kRockLoaderPid) == "none"; };
    if (!kM500Ships)
        return;
    io.m500_inf = [] { return driver_store_inf(kM500Inf); };
    io.m500_bare = [] { return driver_service(kGoogleVid, m500_guess::kFastbootPids[0]) == "none"; };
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
        drivers_pipe_write(out, log);
    return rc;
}

bool drivers_pipe_write(const std::string& pipe, const std::string& text)
{
    if (pipe.rfind("\\\\.\\pipe\\", 0) != 0)
        return false;
    HANDLE h = CreateFileW(wide(pipe).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD n = 0;
    bool ok = GetFileType(h) == FILE_TYPE_PIPE && WriteFile(h, text.data(), (DWORD)text.size(), &n, nullptr) &&
              n == text.size();
    CloseHandle(h);
    return ok;
}

bool drivers_elevate(void* owner, const DriverDev& dev, bool here, std::string& log, std::string& why, bool* again)
{
    if (again)
        *again = true;
    std::vector<wchar_t> exe(32768);
    DWORD n = GetModuleFileNameW(nullptr, exe.data(), (DWORD)exe.size());
    if (!n || n >= exe.size()) {
        log += "pipe: GetModuleFileNameW error " + std::to_string(GetLastError()) + "\n";
        why = kDriverFailed;
        return false;
    }
    std::string name = random_hex(8);
    if (name.empty()) {
        log += "pipe: no random name (RtlGenRandom failed)\n";
        why = kDriverFailed;
        return false;
    }
    std::string pipe = "\\\\.\\pipe\\funeos-drivers-" + name;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)",
                                                              SDDL_REVISION_1, &sd, nullptr)) {
        log += "pipe: security descriptor error " + std::to_string(GetLastError()) + "\n";
        why = kDriverFailed;
        return false;
    }
    SECURITY_ATTRIBUTES sa = {sizeof sa, sd, FALSE};
    PipeRead pr;
    pr.pipe = CreateNamedPipeW(wide(pipe).c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
                               PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 0, 1 << 16, 0, &sa);
    DWORD pe = pr.pipe == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    LocalFree(sd);
    if (pr.pipe == INVALID_HANDLE_VALUE) {
        log += "pipe: error " + std::to_string(pe) + "\n";
        why = kDriverFailed;
        return false;
    }
    HANDLE th = CreateThread(nullptr, 0, pipe_read, &pr, 0, nullptr);
    if (!th) {
        log += "pipe: thread error " + std::to_string(GetLastError()) + "\n";
        CloseHandle(pr.pipe);
        why = kDriverFailed;
        return false;
    }
    std::wstring params = quoted(wide(kDriversFlag)) + L" " + quoted(L"--out") + L" " + quoted(wide(pipe));
    if (dev.vid)
        params += L" " + quoted(L"--dev") + L" " + quoted(wide(driver_id(dev)));
    HANDLE proc = nullptr;
    DWORD err = 0;
    if (here) {
        std::wstring cmd = quoted(exe.data()) + L" " + params;
        STARTUPINFOW si = {};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi = {};
        if (CreateProcessW(exe.data(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            proc = pi.hProcess;
        } else {
            err = GetLastError();
        }
    } else {
        HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        SHELLEXECUTEINFOW sei = {};
        sei.cbSize = sizeof sei;
        sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC | SEE_MASK_NOZONECHECKS;
        sei.hwnd = (HWND)owner;
        sei.lpVerb = L"runas";
        sei.lpFile = exe.data();
        sei.lpParameters = params.c_str();
        sei.nShow = SW_HIDE;
        BOOL ran = ShellExecuteExW(&sei);
        err = ran ? 0 : GetLastError();
        if (SUCCEEDED(co))
            CoUninitialize();
        proc = ran ? sei.hProcess : nullptr;
    }
    if (!proc) {
        pipe_stop(th);
        CloseHandle(pr.pipe);
        log += std::string(here ? "child: CreateProcessW error " : "elevation: error ") + std::to_string(err) + "\n";
        why = here ? kDriverFailed : kDriverDecline;
        return false;
    }
    DWORD code = 1;
    bool ended = WaitForSingleObject(proc, kDriverWaitMs) == WAIT_OBJECT_0;
    if (ended)
        GetExitCodeProcess(proc, &code);
    DWORD child = GetProcessId(proc);
    CloseHandle(proc);
    pipe_stop(th);
    CloseHandle(pr.pipe);
    bool reported = !pr.text.empty() && pr.client == child;
    if (reported)
        log += pr.text;
    else if (!pr.text.empty())
        log += "pipe: a report from process " + std::to_string(pr.client) + ", not the driver run, dropped\n";
    else
        log += "pipe: no report from the driver run\n";
    if (!ended) {
        log += "drivers: no exit in " + std::to_string(kDriverWaitMs / 60000) + " minutes\n";
        why = kDriverStillRuns;
        if (again)
            *again = false;
        return false;
    }
    log += "drivers exit " + std::to_string(code) + "\n";
    if (code == 0)
        return true;
    std::string other = code == 5 && reported ? driver_other(pr.text) : "";
    why = code == 2 ? kDriverDecline : !other.empty() ? other : kDriverFailed;
    if (again)
        *again = code != 4;
    return false;
}

#endif

}
