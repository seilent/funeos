#include "os.h"

#include <cerrno>
#include <cstdlib>
#include <vector>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#include <ntsecapi.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#endif

namespace fd::inst {

namespace {

#ifdef _WIN32
constexpr char kSep = '\\';
#else
constexpr char kSep = '/';

bool write_all(int fd, const char* p, size_t n)
{
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return false;
        p += w;
        n -= (size_t)w;
    }
    return true;
}

bool sync_dir(const std::string& path)
{
    int d = ::open(dir_of(path).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d < 0)
        return false;
    bool ok = fsync(d) == 0;
    close(d);
    return ok;
}
#endif

bool is_sep(char c) { return c == '/' || c == kSep; }

}

#ifdef _WIN32
std::wstring wide(const std::string& s)
{
    if (s.empty())
        return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

std::wstring wpath(const std::string& path)
{
    std::string p = path;
    for (char& c : p)
        if (c == '/')
            c = '\\';
    if (p.rfind("\\\\?\\", 0) == 0)
        return wide(p);
    std::wstring w = wide(p);
    DWORD n = w.empty() ? 0 : GetFullPathNameW(w.c_str(), 0, nullptr, nullptr);
    if (n) {
        std::wstring full(n, L'\0');
        DWORD m = GetFullPathNameW(w.c_str(), n, &full[0], nullptr);
        if (m && m < n) {
            full.resize(m);
            p = narrow(full.c_str());
        }
    }
    if (p.size() > 2 && p[1] == ':' && p[2] == '\\')
        return wide("\\\\?\\" + p);
    if (p.rfind("\\\\", 0) == 0)
        return wide("\\\\?\\UNC\\" + p.substr(2));
    return wide(p);
}

std::string narrow(const wchar_t* s)
{
    if (!s || !*s)
        return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    std::string out((size_t)(n > 0 ? n - 1 : 0), '\0');
    if (n > 1)
        WideCharToMultiByte(CP_UTF8, 0, s, -1, &out[0], n, nullptr, nullptr);
    return out;
}
#endif

std::string data_dir()
{
#ifdef _WIN32
    std::string base = narrow(_wgetenv(L"LOCALAPPDATA"));
#else
    const char* x = getenv("XDG_DATA_HOME");
    const char* h = getenv("HOME");
    std::string base = x && *x == '/' ? std::string(x) : h && *h ? path_join(path_join(h, ".local"), "share") : "";
#endif
    return base.empty() ? "" : path_join(base, "funeos-install");
}

std::string path_join(const std::string& a, const std::string& b)
{
    if (a.empty())
        return b;
    return is_sep(a.back()) ? a + b : a + kSep + b;
}

std::string dir_of(const std::string& path)
{
    size_t at = path.find_last_of(kSep == '/' ? "/" : "/\\");
    if (at == std::string::npos)
        return ".";
    return at == 0 ? path.substr(0, 1) : path.substr(0, at);
}

bool make_dirs(const std::string& path)
{
    if (path.empty())
        return false;
    size_t start = 1;
#ifdef _WIN32
    if (path.rfind("\\\\?\\", 0) == 0) {
        start = 4;
    } else if (path.rfind("\\\\", 0) == 0) {
        size_t server = path.find_first_of("\\/", 2);
        size_t share = server == std::string::npos ? server : path.find_first_of("\\/", server + 1);
        start = share == std::string::npos ? path.size() : share + 1;
    }
#endif
    for (size_t at = start; at <= path.size(); at++) {
        if (at < path.size() && !is_sep(path[at]))
            continue;
        std::string part = path.substr(0, at);
#ifdef _WIN32
        if (part.back() == ':')
            continue;
        if (!CreateDirectoryW(wpath(part).c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
            return false;
#else
        if (mkdir(part.c_str(), 0755) != 0 && errno != EEXIST)
            return false;
#endif
    }
    return true;
}

bool file_exists(const std::string& path)
{
#ifdef _WIN32
    return GetFileAttributesW(wpath(path).c_str()) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st;
    return stat(path.c_str(), &st) == 0;
#endif
}

bool file_size(const std::string& path, uint64_t& size)
{
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(wpath(path).c_str(), GetFileExInfoStandard, &a) ||
        (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return false;
    size = (uint64_t)a.nFileSizeHigh << 32 | a.nFileSizeLow;
    return true;
#else
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    size = (uint64_t)st.st_size;
    return true;
#endif
}

FILE* open_file(const std::string& path, const char* mode)
{
#ifdef _WIN32
    return _wfopen(wpath(path).c_str(), wide(mode).c_str());
#else
    return fopen(path.c_str(), mode);
#endif
}

bool read_file(const std::string& path, std::string& out)
{
    out.clear();
    FILE* f = open_file(path, "rb");
    if (!f)
        return false;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        out.append(buf, n);
    bool ok = !ferror(f);
    fclose(f);
    return ok;
}

bool write_file(const std::string& path, const std::string& data, bool owner_only)
{
    std::string tmp = path + ".part";
#ifdef _WIN32
    (void)owner_only;
    std::wstring wt = wpath(tmp);
    HANDLE h = CreateFileW(wt.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD w = 0;
    bool ok = data.empty() || (WriteFile(h, data.data(), (DWORD)data.size(), &w, nullptr) && w == data.size());
    ok = ok && FlushFileBuffers(h);
    CloseHandle(h);
    ok = ok && MoveFileExW(wt.c_str(), wpath(path).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok)
        DeleteFileW(wt.c_str());
    return ok;
#else
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, owner_only ? 0600 : 0644);
    if (fd < 0)
        return false;
    bool ok = write_all(fd, data.data(), data.size()) && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    ok = ok && rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok)
        unlink(tmp.c_str());
    return ok && sync_dir(path);
#endif
}

bool append_sync(const std::string& path, const std::string& data)
{
#ifdef _WIN32
    HANDLE h = CreateFileW(wpath(path).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD w = 0;
    bool ok = WriteFile(h, data.data(), (DWORD)data.size(), &w, nullptr) && w == data.size() && FlushFileBuffers(h);
    CloseHandle(h);
    return ok;
#else
    bool fresh = !file_exists(path);
    int fd = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0)
        return false;
    bool ok = write_all(fd, data.data(), data.size()) && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    return ok && (!fresh || sync_dir(path));
#endif
}

bool remove_file(const std::string& path)
{
#ifdef _WIN32
    return DeleteFileW(wpath(path).c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND;
#else
    return unlink(path.c_str()) == 0 || errno == ENOENT;
#endif
}

bool rename_file(const std::string& from, const std::string& to)
{
#ifdef _WIN32
    return MoveFileExW(wpath(from).c_str(), wpath(to).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
    return rename(from.c_str(), to.c_str()) == 0 && sync_dir(to);
#endif
}

bool flush_file(FILE* f)
{
    if (fflush(f) != 0)
        return false;
#ifdef _WIN32
    return _commit(_fileno(f)) == 0;
#else
    return fsync(fileno(f)) == 0;
#endif
}

uint64_t free_space(const std::string& dir)
{
    std::string d = dir;
    while (!d.empty() && !file_exists(d) && dir_of(d) != d)
        d = dir_of(d);
#ifdef _WIN32
    ULARGE_INTEGER free;
    return GetDiskFreeSpaceExW(wpath(d).c_str(), &free, nullptr, nullptr) ? free.QuadPart : 0;
#else
    struct statvfs v;
    return statvfs(d.c_str(), &v) == 0 ? (uint64_t)v.f_bavail * v.f_frsize : 0;
#endif
}

std::string home_dir()
{
#ifdef _WIN32
    return narrow(_wgetenv(L"USERPROFILE"));
#else
    const char* h = getenv("HOME");
    return h ? h : "";
#endif
}

std::vector<std::string> list_dir(const std::string& dir)
{
    std::vector<std::string> out;
#ifdef _WIN32
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW(wpath(path_join(dir, "*")).c_str(), &f);
    if (h == INVALID_HANDLE_VALUE)
        return out;
    do {
        std::string n = narrow(f.cFileName);
        if (n != "." && n != "..")
            out.push_back(n);
    } while (FindNextFileW(h, &f));
    FindClose(h);
#else
    DIR* d = opendir(dir.c_str());
    if (!d)
        return out;
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (n != "." && n != "..")
            out.push_back(n);
    }
    closedir(d);
#endif
    return out;
}

bool random_bytes(void* out, size_t n)
{
    uint8_t* p = (uint8_t*)out;
#ifdef _WIN32
    while (n > 0) {
        ULONG take = n > 65536 ? 65536 : (ULONG)n;
        if (!RtlGenRandom(p, take))
            return false;
        p += take;
        n -= take;
    }
#else
    while (n > 0) {
        ssize_t r = getrandom(p, n, 0);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        p += r;
        n -= (size_t)r;
    }
#endif
    return true;
}

std::string random_hex(size_t bytes)
{
    std::vector<uint8_t> b(bytes);
    if (!random_bytes(b.data(), b.size()))
        return "";
    static const char* x = "0123456789abcdef";
    std::string out;
    for (uint8_t c : b) {
        out += x[c >> 4];
        out += x[c & 15];
    }
    return out;
}

std::string host_name()
{
#ifdef _WIN32
    wchar_t b[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD n = MAX_COMPUTERNAME_LENGTH + 1;
    return GetComputerNameW(b, &n) ? narrow(b) : "pc";
#else
    char b[256] = {};
    if (gethostname(b, sizeof b - 1) != 0 || !b[0])
        return "pc";
    return b;
#endif
}

bool running_as_root()
{
#ifdef _WIN32
    return false;
#else
    return geteuid() == 0;
#endif
}

std::string exe_dir()
{
#ifdef _WIN32
    std::vector<wchar_t> b(32768);
    DWORD n = GetModuleFileNameW(nullptr, b.data(), (DWORD)b.size());
    if (n == 0 || n >= b.size())
        return ".";
    return dir_of(narrow(b.data()));
#else
    char b[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", b, sizeof b - 1);
    if (n <= 0)
        return ".";
    b[n] = 0;
    return dir_of(b);
#endif
}

}
