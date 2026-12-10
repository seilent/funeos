#include "os.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <ntsecapi.h>
#include <sddl.h>
#include <aclapi.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <sys/stat.h>
#include <winhttp.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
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

#ifdef _WIN32
size_t root_len(const std::string& p)
{
    size_t at = 0;
    if (p.rfind("\\\\?\\UNC\\", 0) == 0)
        at = 8;
    else if (p.rfind("\\\\?\\", 0) == 0)
        return p.size() >= 7 && p[5] == ':' && is_sep(p[6]) ? 7 : 0;
    else if (p.size() >= 2 && is_sep(p[0]) && is_sep(p[1]))
        at = 2;
    else
        return p.size() >= 3 && p[1] == ':' && is_sep(p[2]) ? 3 : 0;
    size_t server = p.find_first_of("/\\", at);
    if (server == std::string::npos || server == at)
        return 0;
    size_t share = p.find_first_of("/\\", server + 1);
    return share == std::string::npos ? p.size() : share + 1;
}

std::string full_path(const std::string& path)
{
    std::string p = path;
    for (char& c : p)
        if (c == '/')
            c = '\\';
    if (p.rfind("\\\\?\\", 0) == 0)
        return p;
    std::wstring w = wide(p);
    DWORD n = w.empty() ? 0 : GetFullPathNameW(w.c_str(), 0, nullptr, nullptr);
    if (!n)
        return "";
    std::wstring full(n, L'\0');
    DWORD m = GetFullPathNameW(w.c_str(), n, &full[0], nullptr);
    if (!m || m >= n)
        return "";
    full.resize(m);
    return narrow(full.c_str());
}

bool token_info(HANDLE process, TOKEN_INFORMATION_CLASS c, void* out, DWORD size)
{
    HANDLE t = nullptr;
    DWORD n = 0;
    bool ok = OpenProcessToken(process, TOKEN_QUERY, &t) && GetTokenInformation(t, c, out, size, &n);
    if (t)
        CloseHandle(t);
    return ok;
}

PSECURITY_DESCRIPTOR owner_sd(bool dir)
{
    alignas(TOKEN_USER) uint8_t own[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    wchar_t* sid = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (token_info(GetCurrentProcess(), TokenUser, own, sizeof own) &&
        ConvertSidToStringSidW(((TOKEN_USER*)own)->User.Sid, &sid)) {
        std::wstring sddl = std::wstring(dir ? L"D:P(A;OICI;FA;;;" : L"D:P(A;;FA;;;") + sid + L")";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr))
            sd = nullptr;
    }
    LocalFree(sid);
    return sd;
}
#endif

std::string g_modeless;

bool modeless(const std::string& path)
{
#ifdef _WIN32
    std::wstring w = wpath(path);
    std::vector<wchar_t> vol(w.size() + 2);
    DWORD flags = 0;
    bool none = !w.empty() && GetVolumePathNameW(w.c_str(), vol.data(), (DWORD)vol.size()) &&
                GetVolumeInformationW(vol.data(), nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) &&
                !(flags & FILE_PERSISTENT_ACLS);
#else
    struct statfs s;
    bool none = statfs(path.c_str(), &s) == 0 && (s.f_type == MSDOS_SUPER_MAGIC || s.f_type == EXFAT_SUPER_MAGIC);
#endif
    if (none && g_modeless.empty())
        g_modeless = path;
    return none;
}

#ifdef _WIN32
bool owner_dir(const std::string& path, PSECURITY_DESCRIPTOR sd, bool bare_ok)
{
    std::wstring w = wpath(path);
    BOOL present = FALSE, given = FALSE;
    PACL want = nullptr, have = nullptr;
    PSECURITY_DESCRIPTOR now = nullptr;
    SECURITY_DESCRIPTOR_CONTROL ctl = 0;
    DWORD rev = 0;
    void *a = nullptr, *b = nullptr;
    if (w.empty() || !GetSecurityDescriptorDacl(sd, &present, &want, &given) || !present || !want)
        return false;
    bool same = GetNamedSecurityInfoW(&w[0], SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &have,
                                      nullptr, &now) == ERROR_SUCCESS &&
                GetSecurityDescriptorControl(now, &ctl, &rev) && (ctl & SE_DACL_PROTECTED) && have &&
                have->AceCount == 1 && want->AceCount == 1 && GetAce(have, 0, &a) && GetAce(want, 0, &b) &&
                ((ACE_HEADER*)a)->AceSize == ((ACE_HEADER*)b)->AceSize &&
                memcmp(a, b, ((ACE_HEADER*)b)->AceSize) == 0;
    LocalFree(now);
    return same || (bare_ok && modeless(path)) ||
           SetNamedSecurityInfoW(&w[0], SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                 nullptr, nullptr, want, nullptr) == ERROR_SUCCESS;
}
#endif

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
    std::string p = full_path(path);
    if (p.size() > 2 && p[1] == ':' && p[2] == '\\')
        return wide("\\\\?\\" + p);
    if (p.rfind("\\\\", 0) == 0 && p.rfind("\\\\?\\", 0) != 0)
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
#ifdef _WIN32
    std::string p = root_len(path) ? path : full_path(path);
    size_t root = root_len(p), at = p.find_last_of("/\\");
    if (!root)
        return "";
    return at < root || at + 1 == root ? p.substr(0, root) : p.substr(0, at);
#else
    size_t at = path.find_last_of('/');
    if (at == std::string::npos)
        return ".";
    return at == 0 ? path.substr(0, 1) : path.substr(0, at);
#endif
}

bool make_dirs(const std::string& path, bool owner_only, Found found, bool* refused)
{
    if (path.empty())
        return false;
    size_t start = 1;
    bool ok = true, denied = false;
#ifdef _WIN32
    size_t root = root_len(path);
    if (root)
        start = root;
    PSECURITY_DESCRIPTOR sd = owner_only ? owner_sd(true) : nullptr;
    SECURITY_ATTRIBUTES sa = {sizeof sa, sd, FALSE};
    ok = !owner_only || sd;
#endif
    for (size_t at = start; ok && at <= path.size(); at++) {
        if ((at < path.size() && !is_sep(path[at])) || is_sep(path[at - 1]))
            continue;
        std::string part = path.substr(0, at);
        bool last = std::all_of(path.begin() + at, path.end(), is_sep);
#ifdef _WIN32
        if (part.back() == ':' || part.size() <= root)
            continue;
        std::wstring w = wpath(part);
        if (CreateDirectoryW(w.c_str(), sd ? &sa : nullptr)) {
            if (sd && last)
                modeless(part);
        } else if (GetLastError() != ERROR_ALREADY_EXISTS || (last && found == Found::Fresh)) {
            ok = false;
        } else if (sd && last && found != Found::Keep) {
            ok = owner_dir(part, sd, found == Found::Own);
            denied = !ok;
        }
#else
        if (mkdir(part.c_str(), owner_only ? 0700 : 0755) == 0) {
            ok = !owner_only || sync_dir(part);
            if (ok && owner_only && last)
                modeless(part);
        } else {
            ok = errno == EEXIST && !(last && found == Found::Fresh);
            if (ok && owner_only && last && found != Found::Keep && chmod(part.c_str(), 0700) != 0) {
                ok = found == Found::Own && errno == EPERM && modeless(part);
                denied = !ok;
            }
        }
#endif
    }
#ifdef _WIN32
    LocalFree(sd);
#endif
    if (ok && owner_only && found == Found::Strict && modeless(path))
        ok = false;
    if (refused)
        *refused = denied;
    return ok;
}

std::string modeless_folder()
{
    std::string f;
    f.swap(g_modeless);
    return f;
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

bool path_missing(const std::string& path)
{
#ifdef _WIN32
    if (GetFileAttributesW(wpath(path).c_str()) != INVALID_FILE_ATTRIBUTES)
        return false;
    DWORD e = GetLastError();
    return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
#else
    struct stat st;
    return stat(path.c_str(), &st) != 0 && (errno == ENOENT || errno == ENOTDIR);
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

FILE* open_owner(const std::string& path)
{
#ifdef _WIN32
    std::wstring w = wpath(path);
    if (w.empty())
        return nullptr;
    DeleteFileW(w.c_str());
    return open_new(path, true);
#else
    unlink(path.c_str());
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return nullptr;
    FILE* f = fdopen(fd, "wb");
    if (!f)
        close(fd);
    return f;
#endif
}

#ifdef _WIN32
FILE* open_new(const std::string& path, bool owner_only)
{
    std::wstring w = wpath(path);
    PSECURITY_DESCRIPTOR sd = owner_only ? owner_sd(false) : nullptr;
    SECURITY_ATTRIBUTES sa = {sizeof sa, sd, FALSE};
    HANDLE h = w.empty() || (owner_only && !sd)
                   ? INVALID_HANDLE_VALUE
                   : CreateFileW(w.c_str(), GENERIC_WRITE, 0, sd ? &sa : nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    LocalFree(sd);
    if (h == INVALID_HANDLE_VALUE)
        return nullptr;
    int fd = _open_osfhandle((intptr_t)h, _O_WRONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return nullptr;
    }
    FILE* f = _fdopen(fd, "wb");
    if (!f)
        _close(fd);
    return f;
}
#endif

#ifdef _WIN32
namespace {

bool same_file(const BY_HANDLE_FILE_INFORMATION& x, HANDLE b)
{
    BY_HANDLE_FILE_INFORMATION y;
    return GetFileInformationByHandle(b, &y) && x.dwVolumeSerialNumber == y.dwVolumeSerialNumber &&
           x.nFileIndexHigh == y.nFileIndexHigh && x.nFileIndexLow == y.nFileIndexLow;
}

HANDLE named_open(const std::wstring& w, DWORD access, DWORD share, DWORD create)
{
    HANDLE name = w.empty() ? INVALID_HANDLE_VALUE
                            : CreateFileW(w.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                          create, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (name == INVALID_HANDLE_VALUE)
        return name;
    BY_HANDLE_FILE_INFORMATION fi;
    FILE_ATTRIBUTE_TAG_INFO t;
    bool ok = GetFileInformationByHandle(name, &fi);
    bool reparse = ok && (fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    if (reparse)
        ok = GetFileInformationByHandleEx(name, FileAttributeTagInfo, &t, sizeof t) &&
             !IsReparseTagNameSurrogate(t.ReparseTag);
    HANDLE h = ok ? CreateFileW(w.c_str(), access, share, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | (reparse ? 0 : FILE_FLAG_OPEN_REPARSE_POINT), nullptr)
                  : INVALID_HANDLE_VALUE;
    if (h != INVALID_HANDLE_VALUE && !same_file(fi, h)) {
        CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    }
    CloseHandle(name);
    return h;
}

HANDLE read_handle(const std::string& path, Link link)
{
    std::wstring w = wpath(path);
    DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE;
    if (link == Link::Refuse)
        return named_open(w, GENERIC_READ, share, OPEN_EXISTING);
    return w.empty() ? INVALID_HANDLE_VALUE
                     : CreateFileW(w.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                                   nullptr);
}

}
#endif

bool read_file(const std::string& path, std::string& out, uint64_t max, Link link)
{
    out.clear();
#ifdef _WIN32
    HANDLE h = read_handle(path, link);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    int fd = _open_osfhandle((intptr_t)h, _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return false;
    }
    FILE* f = _fdopen(fd, "rb");
    if (!f) {
        _close(fd);
        return false;
    }
    struct _stat64 st;
    if (_fstat64(_fileno(f), &st) != 0 || (st.st_mode & _S_IFMT) != _S_IFREG || (uint64_t)st.st_size > max) {
        fclose(f);
        return false;
    }
#else
    int flags = O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC | (link == Link::Refuse ? O_NOFOLLOW : 0);
    int fd = ::open(path.c_str(), flags);
    if (fd < 0)
        return false;
    struct stat st;
    FILE* f = nullptr;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (uint64_t)st.st_size <= max && fcntl(fd, F_SETFL, 0) == 0)
        f = fdopen(fd, "rb");
    if (!f) {
        ::close(fd);
        return false;
    }
#endif
    char buf[65536];
    size_t n;
    while (out.size() <= max && (n = fread(buf, 1, sizeof buf, f)) > 0)
        out.append(buf, n);
    bool ok = !ferror(f) && out.size() <= max;
    fclose(f);
    if (!ok)
        out.clear();
    return ok;
}

bool write_file(const std::string& path, const std::string& data, bool owner_only)
{
    std::string tmp = path + ".part";
#ifdef _WIN32
    std::wstring wt = wpath(tmp);
    DeleteFileW(wt.c_str());
    PSECURITY_DESCRIPTOR sd = owner_only ? owner_sd(false) : nullptr;
    SECURITY_ATTRIBUTES sa = {sizeof sa, sd, FALSE};
    HANDLE h = owner_only && !sd ? INVALID_HANDLE_VALUE
                                 : CreateFileW(wt.c_str(), GENERIC_WRITE, 0, sd ? &sa : nullptr, CREATE_NEW,
                                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    LocalFree(sd);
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
    unlink(tmp.c_str());
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, owner_only ? 0600 : 0644);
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

namespace {

#ifdef _WIN32
HANDLE append_handle(const std::string& path)
{
    HANDLE h = named_open(wpath(path), FILE_APPEND_DATA, FILE_SHARE_READ, OPEN_ALWAYS);
    BY_HANDLE_FILE_INFORMATION fi;
    if (h != INVALID_HANDLE_VALUE && (!GetFileInformationByHandle(h, &fi) || fi.nNumberOfLinks != 1)) {
        CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    }
    return h;
}
#else
int append_fd(const std::string& path)
{
    return ::open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
}
#endif

}

bool append_sync(const std::string& path, const std::string& data)
{
#ifdef _WIN32
    HANDLE h = append_handle(path);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD w = 0;
    bool ok = WriteFile(h, data.data(), (DWORD)data.size(), &w, nullptr) && w == data.size() && FlushFileBuffers(h);
    CloseHandle(h);
    return ok;
#else
    bool fresh = !file_exists(path);
    int fd = append_fd(path);
    if (fd < 0)
        return false;
    bool ok = write_all(fd, data.data(), data.size()) && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    return ok && (!fresh || sync_dir(path));
#endif
}

FILE* open_append(const std::string& path)
{
#ifdef _WIN32
    HANDLE h = append_handle(path);
    if (h == INVALID_HANDLE_VALUE)
        return nullptr;
    int fd = _open_osfhandle((intptr_t)h, _O_APPEND | _O_WRONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return nullptr;
    }
    FILE* f = _fdopen(fd, "ab");
    if (!f)
        _close(fd);
    return f;
#else
    int fd = append_fd(path);
    if (fd < 0)
        return nullptr;
    FILE* f = fdopen(fd, "ab");
    if (!f)
        close(fd);
    return f;
#endif
}

bool remove_file(const std::string& path)
{
#ifdef _WIN32
    std::wstring w = wpath(path);
    return !w.empty() && (DeleteFileW(w.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND);
#else
    return unlink(path.c_str()) == 0 || errno == ENOENT;
#endif
}

bool remove_dir(const std::string& path)
{
#ifdef _WIN32
    std::wstring w = wpath(path);
    if (w.empty())
        return false;
    if (RemoveDirectoryW(w.c_str()))
        return true;
    DWORD e = GetLastError();
    return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
#else
    return rmdir(path.c_str()) == 0 || errno == ENOENT;
#endif
}

bool is_link(const std::string& path)
{
#ifdef _WIN32
    std::wstring w = wpath(path);
    DWORD a = w.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(w.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
        return false;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(w.c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE)
        return true;
    FindClose(f);
    return (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0 || IsReparseTagNameSurrogate(fd.dwReserved0);
#else
    struct stat st;
    return lstat(path.c_str(), &st) == 0 && S_ISLNK(st.st_mode);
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

bool seek_file(FILE* f, uint64_t at)
{
#ifdef _WIN32
    return _fseeki64(f, (int64_t)at, SEEK_SET) == 0;
#else
    return fseeko(f, (off_t)at, SEEK_SET) == 0;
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

bool free_space(const std::string& dir, uint64_t& out, std::string* why)
{
#ifdef _WIN32
    if (wpath(dir).empty()) {
        if (why)
            *why = dir + " does not resolve to a full path";
        return false;
    }
#endif
    std::string d = dir;
    while (!d.empty() && !file_exists(d) && dir_of(d) != d)
        d = dir_of(d);
#ifdef _WIN32
    ULARGE_INTEGER free;
    std::wstring w = wpath(d);
    if (w.empty()) {
        if (why)
            *why = d + " does not resolve to a full path";
        return false;
    }
    if (GetFileAttributesW(w.c_str()) == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        bool gone = e == ERROR_PATH_NOT_FOUND || e == ERROR_FILE_NOT_FOUND || e == ERROR_INVALID_DRIVE;
        if (why)
            *why = gone ? dir + ": its drive does not exist"
                        : "GetFileAttributesW " + d + ": error " + std::to_string(e);
        return false;
    }
    if (!GetDiskFreeSpaceExW(w.c_str(), &free, nullptr, nullptr)) {
        DWORD e = GetLastError();
        if (why)
            *why = "GetDiskFreeSpaceExW " + d + ": error " + std::to_string(e);
        return false;
    }
    out = free.QuadPart;
#else
    struct statvfs v;
    if (statvfs(d.c_str(), &v) != 0) {
        int err = errno;
        if (why)
            *why = "statvfs " + d + ": " + strerror(err);
        return false;
    }
    out = (uint64_t)v.f_bavail * v.f_frsize;
#endif
    return true;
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

std::string current_dir()
{
#ifdef _WIN32
    wchar_t* d = _wgetcwd(nullptr, 0);
    std::string out = narrow(d);
#else
    char* d = getcwd(nullptr, 0);
    std::string out = d ? d : "";
#endif
    free(d);
    return out;
}

std::string absolute_path(const std::string& path)
{
#ifdef _WIN32
    std::string p = full_path(path);
    while (p.size() > root_len(p) && is_sep(p.back()))
        p.pop_back();
    return p;
#else
    std::string p = path, out;
    if (p == "~" || p.rfind("~/", 0) == 0) {
        std::string home = home_dir();
        if (home.empty())
            return "";
        p = home + p.substr(1);
    }
    if (p.empty())
        return "";
    if (p[0] != '/') {
        std::string dir = current_dir();
        if (dir.empty())
            return "";
        p = path_join(dir, p);
    }
    for (size_t at = 0; at < p.size();) {
        size_t end = p.find('/', at);
        if (end == std::string::npos)
            end = p.size();
        std::string seg = p.substr(at, end - at);
        if (!seg.empty() && seg != ".")
            out += "/" + seg;
        at = end + 1;
    }
    return out.empty() ? "/" : out;
#endif
}

#ifdef _WIN32
std::string desktop_dir()
{
    PWSTR p = nullptr;
    std::string out = SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &p)) ? narrow(p) : "";
    CoTaskMemFree(p);
    return out;
}
#endif

bool list_dir(const std::string& dir, std::vector<std::string>& out, std::string* why)
{
    out.clear();
#ifdef _WIN32
    std::wstring w = wpath(path_join(dir, "*"));
    if (w.empty()) {
        if (why)
            *why = dir + " does not resolve to a full path";
        return false;
    }
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW(w.c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND || e == ERROR_DIRECTORY) {
            DWORD a = GetFileAttributesW(wpath(dir).c_str());
            DWORD ae = a == INVALID_FILE_ATTRIBUTES ? GetLastError() : 0;
            if (ae == ERROR_FILE_NOT_FOUND || ae == ERROR_PATH_NOT_FOUND)
                return true;
            if (!ae && !(a & FILE_ATTRIBUTE_DIRECTORY)) {
                if (why)
                    *why = dir + " is not a folder";
                return false;
            }
            if (!ae && e == ERROR_FILE_NOT_FOUND)
                return true;
        }
        if (why)
            *why = "FindFirstFileW " + dir + ": error " + std::to_string(e);
        return false;
    }
    do {
        std::string n = narrow(f.cFileName);
        if (n != "." && n != "..")
            out.push_back(n);
    } while (FindNextFileW(h, &f));
    DWORD e = GetLastError();
    FindClose(h);
    if (e != ERROR_NO_MORE_FILES) {
        out.clear();
        if (why)
            *why = "FindNextFileW " + dir + ": error " + std::to_string(e);
        return false;
    }
#else
    DIR* d = opendir(dir.c_str());
    if (!d) {
        int err = errno;
        if (err == ENOENT)
            return true;
        if (why)
            *why = err == ENOTDIR ? dir + " is not a folder" : "opendir " + dir + ": " + strerror(err);
        return false;
    }
    int e = 0;
    for (;;) {
        errno = 0;
        dirent* ent = readdir(d);
        if (!ent) {
            e = errno;
            break;
        }
        std::string n = ent->d_name;
        if (n != "." && n != "..")
            out.push_back(n);
    }
    closedir(d);
    if (e) {
        out.clear();
        if (why)
            *why = "readdir " + dir + ": " + strerror(e);
        return false;
    }
#endif
    return true;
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

bool running_elevated()
{
#ifdef _WIN32
    TOKEN_ELEVATION_TYPE e = TokenElevationTypeDefault;
    return token_info(GetCurrentProcess(), TokenElevationType, &e, sizeof e) && e == TokenElevationTypeFull;
#else
    return false;
#endif
}

#ifdef _WIN32
std::string token_type()
{
    TOKEN_ELEVATION_TYPE e = TokenElevationTypeDefault;
    if (!token_info(GetCurrentProcess(), TokenElevationType, &e, sizeof e))
        return "unread";
    return e == TokenElevationTypeFull ? "full" : e == TokenElevationTypeLimited ? "limited" : "default";
}

bool admin_token()
{
    SID_IDENTIFIER_AUTHORITY nt = {SECURITY_NT_AUTHORITY};
    PSID admins = nullptr;
    if (!AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0,
                                  &admins))
        return false;
    BOOL member = FALSE;
    bool in = CheckTokenMembership(nullptr, admins, &member) && member;
    FreeSid(admins);
    return in;
}

bool other_user(bool& shell)
{
    HWND w = GetShellWindow();
    shell = w != nullptr;
    if (!w)
        return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    alignas(TOKEN_USER) uint8_t own[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    alignas(TOKEN_USER) uint8_t desk[sizeof own];
    bool same = p && token_info(p, TokenUser, desk, sizeof desk) &&
                token_info(GetCurrentProcess(), TokenUser, own, sizeof own) &&
                EqualSid(((TOKEN_USER*)own)->User.Sid, ((TOKEN_USER*)desk)->User.Sid);
    if (p)
        CloseHandle(p);
    return !same;
}

namespace {

std::string http_error(DWORD e)
{
    switch (e) {
    case ERROR_WINHTTP_TIMEOUT:
        return "the download stalled";
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:
        return "the server name did not resolve";
    case ERROR_WINHTTP_CANNOT_CONNECT:
        return "the server did not answer";
    case ERROR_WINHTTP_CONNECTION_ERROR:
        return "the connection broke";
    case ERROR_WINHTTP_SECURE_FAILURE:
    case ERROR_WINHTTP_SECURE_CERT_DATE_INVALID:
    case ERROR_WINHTTP_SECURE_CERT_CN_INVALID:
    case ERROR_WINHTTP_SECURE_INVALID_CA:
    case ERROR_WINHTTP_SECURE_CERT_REV_FAILED:
    case ERROR_WINHTTP_SECURE_CERT_REVOKED:
    case ERROR_WINHTTP_SECURE_CHANNEL_ERROR:
    case ERROR_WINHTTP_SECURE_INVALID_CERT:
        return "the secure connection failed";
    default:
        break;
    }
    return "WinHTTP error " + std::to_string(e);
}

bool winhttp_get(HMODULE m, const std::string& url, const std::string& agent, uint64_t stall_ms,
                 const HttpSink& sink, const std::function<bool()>& cancelled, HttpGot& got)
{
    auto open = (decltype(&WinHttpOpen))(void*)GetProcAddress(m, "WinHttpOpen");
    auto crack = (decltype(&WinHttpCrackUrl))(void*)GetProcAddress(m, "WinHttpCrackUrl");
    auto connect = (decltype(&WinHttpConnect))(void*)GetProcAddress(m, "WinHttpConnect");
    auto request = (decltype(&WinHttpOpenRequest))(void*)GetProcAddress(m, "WinHttpOpenRequest");
    auto option = (decltype(&WinHttpSetOption))(void*)GetProcAddress(m, "WinHttpSetOption");
    auto timeouts = (decltype(&WinHttpSetTimeouts))(void*)GetProcAddress(m, "WinHttpSetTimeouts");
    auto send = (decltype(&WinHttpSendRequest))(void*)GetProcAddress(m, "WinHttpSendRequest");
    auto receive = (decltype(&WinHttpReceiveResponse))(void*)GetProcAddress(m, "WinHttpReceiveResponse");
    auto headers = (decltype(&WinHttpQueryHeaders))(void*)GetProcAddress(m, "WinHttpQueryHeaders");
    auto read = (decltype(&WinHttpReadData))(void*)GetProcAddress(m, "WinHttpReadData");
    auto close = (decltype(&WinHttpCloseHandle))(void*)GetProcAddress(m, "WinHttpCloseHandle");
    if (!open || !crack || !connect || !request || !option || !timeouts || !send || !receive || !headers || !read ||
        !close) {
        got.why = "WinHTTP did not load";
        got.detail = "winhttp.dll lacks a WinHTTP call";
        return false;
    }
    std::wstring w = wide(url), a = wide(agent);
    URL_COMPONENTS u = {};
    u.dwStructSize = sizeof u;
    u.dwSchemeLength = u.dwHostNameLength = u.dwUrlPathLength = u.dwExtraInfoLength = (DWORD)-1;
    HINTERNET s = nullptr, c = nullptr, r = nullptr;
    DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER, code = 0, len = sizeof code;
    int t = (int)stall_ms;
    const char* step = nullptr;
    if (!crack(w.c_str(), 0, 0, &u))
        step = "WinHttpCrackUrl";
    else if (!(s = open(a.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
                        0)))
        step = "WinHttpOpen";
    else if (!timeouts(s, t, t, t, t) || !option(s, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof never))
        step = "WinHttpSetOption";
    else if (!(c = connect(s, std::wstring(u.lpszHostName, u.dwHostNameLength).c_str(), u.nPort, 0)))
        step = "WinHttpConnect";
    else if (!(r = request(c, L"GET", std::wstring(u.lpszUrlPath, u.dwUrlPathLength + u.dwExtraInfoLength).c_str(),
                           nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                           u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)))
        step = "WinHttpOpenRequest";
    else if (!send(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
        step = "WinHttpSendRequest";
    else if (!receive(r, nullptr))
        step = "WinHttpReceiveResponse";
    else if (!headers(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code,
                      &len, WINHTTP_NO_HEADER_INDEX))
        step = "WinHttpQueryHeaders";
    DWORD e = step ? GetLastError() : 0;
    got.status = (int)code;
    bool ok = !step && code == 200;
    std::vector<uint8_t> buf(1u << 16);
    while (ok) {
        DWORD n = 0;
        if (cancelled && cancelled()) {
            ok = false;
            break;
        }
        if (!read(r, buf.data(), (DWORD)buf.size(), &n)) {
            e = GetLastError();
            step = "WinHttpReadData";
            ok = false;
            break;
        }
        if (n == 0)
            break;
        got.bytes += n;
        ok = sink(buf.data(), n);
    }
    for (HINTERNET h : {r, c, s})
        if (h)
            close(h);
    if (step) {
        got.why = http_error(e);
        got.detail = std::string(step) + " " + url + ": error " + std::to_string(e);
    } else if (code != 200) {
        got.why = code == 407                ? std::string("the proxy asks for a sign in")
                  : code >= 300 && code < 400 ? std::string("the network sent a redirect, as a sign in page does")
                                              : "the server answered " + std::to_string(code);
        got.detail = "HTTP " + std::to_string(code) + " for " + url;
    }
    return ok;
}

}

bool http_get(const std::string& url, const std::string& agent, uint64_t stall_ms, const HttpSink& sink,
              const std::function<bool()>& cancelled, HttpGot& got)
{
    got = HttpGot();
    HMODULE m = LoadLibraryExW(L"winhttp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) {
        got.why = "WinHTTP did not load";
        got.detail = "LoadLibraryExW winhttp.dll: error " + std::to_string(GetLastError());
        return false;
    }
    bool ok = winhttp_get(m, url, agent, stall_ms, sink, cancelled, got);
    FreeLibrary(m);
    return ok;
}
#endif
}
