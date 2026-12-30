#include "os.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <memory>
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
#include <netdb.h>
#include <poll.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#include "../../player/net/url.h"
#include "release.h"
#endif

#include "../../player/net/http.h"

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
#else
FILE* open_new(const std::string& path, bool owner_only)
{
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, owner_only ? 0600 : 0644);
    if (fd < 0)
        return nullptr;
    FILE* f = fdopen(fd, "wb");
    if (!f)
        close(fd);
    return f;
}
#endif

bool empty_file(FILE* f)
{
    if (fflush(f) != 0 || fseek(f, 0, SEEK_SET) != 0)
        return false;
#ifdef _WIN32
    return _chsize_s(_fileno(f), 0) == 0;
#else
    return ftruncate(fileno(f), 0) == 0;
#endif
}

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

FILE* open_read(const std::string& path, uint64_t max, Link link)
{
#ifdef _WIN32
    HANDLE h = read_handle(path, link);
    if (h == INVALID_HANDLE_VALUE)
        return nullptr;
    int fd = _open_osfhandle((intptr_t)h, _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return nullptr;
    }
    FILE* f = _fdopen(fd, "rb");
    if (!f) {
        _close(fd);
        return nullptr;
    }
    struct _stat64 st;
    if (_fstat64(_fileno(f), &st) != 0 || (st.st_mode & _S_IFMT) != _S_IFREG || (uint64_t)st.st_size > max) {
        fclose(f);
        return nullptr;
    }
    return f;
#else
    int flags = O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC | (link == Link::Refuse ? O_NOFOLLOW : 0);
    int fd = ::open(path.c_str(), flags);
    if (fd < 0)
        return nullptr;
    struct stat st;
    FILE* f = nullptr;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (uint64_t)st.st_size <= max && fcntl(fd, F_SETFL, 0) == 0)
        f = fdopen(fd, "rb");
    if (!f)
        ::close(fd);
    return f;
#endif
}

bool read_line(FILE* f, std::string& l)
{
    l.clear();
    int c;
    while ((c = getc(f)) != EOF && c != '\n')
        l += (char)c;
    if (c == EOF && l.empty())
        return false;
    if (!l.empty() && l.back() == '\r')
        l.pop_back();
    return true;
}

bool read_file(const std::string& path, std::string& out, uint64_t max, Link link)
{
    out.clear();
    FILE* f = open_read(path, max, link);
    if (!f)
        return false;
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

bool rename_file(const std::string& from, const std::string& to, bool* synced)
{
#ifdef _WIN32
    if (synced)
        *synced = true;
    return MoveFileExW(wpath(from).c_str(), wpath(to).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
    if (rename(from.c_str(), to.c_str()) != 0)
        return false;
    bool ok = sync_dir(to);
    if (!synced)
        return ok;
    *synced = ok;
    return true;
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

std::string os_error(bool crt)
{
#ifdef _WIN32
    if (!crt) {
        DWORD e = GetLastError();
        return "error " + std::to_string(e);
    }
#else
    (void)crt;
#endif
    int e = errno;
    return strerror(e);
}

namespace {

constexpr int kTickMs = 250;

bool body_fits(const HttpAsk& ask, const std::string& range, HttpGot& got)
{
    int64_t start = -1, end = -1, total = -1;
    bool rest = got.status == 206 && ask.from && http_content_range(range, start, end, total) &&
                (uint64_t)start == ask.from && (total < 0 || end + 1 == total) &&
                (got.tag.empty() || got.tag == ask.tag);
    got.start = rest ? ask.from : 0;
    return rest || got.status == 200;
}

std::string body_tag(const std::string& etag, const std::string& modified)
{
    return !etag.empty() && etag.compare(0, 2, "W/") != 0 ? etag : modified;
}

void status_got(int code, const std::string& url, HttpGot& got)
{
    got.why = code == 407                 ? std::string("the proxy asks for a sign in")
              : code >= 300 && code < 400 ? std::string("the network sent a redirect, as a sign in page does")
                                          : "the server answered " + std::to_string(code);
    got.detail = "HTTP " + std::to_string(code) + " for " + url;
}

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

bool http_lost(DWORD e)
{
    return e == ERROR_WINHTTP_TIMEOUT || e == ERROR_WINHTTP_NAME_NOT_RESOLVED || e == ERROR_WINHTTP_CANNOT_CONNECT ||
           e == ERROR_WINHTTP_CONNECTION_ERROR || e == ERROR_WINHTTP_INVALID_SERVER_RESPONSE ||
           e == ERROR_WINHTTP_RESEND_REQUEST;
}

struct Pull {
    HMODULE m = nullptr;
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr), take = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::string url, agent;
    uint64_t stall_ms = 0;
    HttpAsk ask;
    HttpGot got;
    std::vector<uint8_t> buf = std::vector<uint8_t>(1u << 16);
    DWORD n = 0;
    bool wanted = true, done = false, ok = false;
    volatile LONG gone = 0;

    ~Pull()
    {
        for (HANDLE h : {ready, take})
            if (h)
                CloseHandle(h);
        if (m)
            FreeLibrary(m);
    }
};

bool winhttp_get(Pull& p)
{
    HMODULE m = p.m;
    const std::string &url = p.url, &agent = p.agent;
    HttpGot& got = p.got;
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
    int t = (int)p.stall_ms;
    const char* step = nullptr;
    std::wstring extra;
    if (p.ask.from)
        extra = wide("Range: bytes=" + std::to_string(p.ask.from) + "-\r\nIf-Range: " + p.ask.tag);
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
    else if (!send(r, extra.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : extra.c_str(), (DWORD)extra.size(),
                   WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
        step = "WinHttpSendRequest";
    else if (!receive(r, nullptr))
        step = "WinHttpReceiveResponse";
    else if (!headers(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code,
                      &len, WINHTTP_NO_HEADER_INDEX))
        step = "WinHttpQueryHeaders";
    DWORD e = step ? GetLastError() : 0;
    got.status = (int)code;
    auto field = [&](DWORD which) {
        wchar_t v[256];
        DWORD size = sizeof v;
        bool has = !step && headers(r, which, WINHTTP_HEADER_NAME_BY_INDEX, v, &size, WINHTTP_NO_HEADER_INDEX);
        return has ? narrow(v) : std::string();
    };
    got.after = field(WINHTTP_QUERY_RETRY_AFTER);
    got.tag = body_tag(field(WINHTTP_QUERY_ETAG), field(WINHTTP_QUERY_LAST_MODIFIED));
    std::string length = field(WINHTTP_QUERY_CONTENT_LENGTH);
    got.sized = !length.empty();
    got.fits = !step && body_fits(p.ask, field(WINHTTP_QUERY_CONTENT_RANGE), got);
    bool ok = got.fits, cut = false;
    while (ok) {
        if (p.gone) {
            ok = false;
            break;
        }
        if (!read(r, p.buf.data(), (DWORD)p.buf.size(), &p.n)) {
            e = GetLastError();
            step = "WinHttpReadData";
            ok = false;
            break;
        }
        if (p.n == 0) {
            cut = !length.empty() && length != std::to_string(got.bytes);
            ok = !cut;
            break;
        }
        got.bytes += p.n;
        SetEvent(p.ready);
        WaitForSingleObject(p.take, INFINITE);
        ok = p.wanted;
    }
    for (HINTERNET h : {r, c, s})
        if (h)
            close(h);
    if (step) {
        got.why = http_error(e);
        got.detail = std::string(step) + " " + url + ": error " + std::to_string(e);
        got.lost = got.fits || http_lost(e);
    } else if (cut) {
        got.why = "the connection broke";
        got.detail = "read " + url + ": " + std::to_string(got.bytes) + " of " + length + " bytes";
        got.lost = true;
    } else if (!got.fits) {
        status_got((int)code, url, got);
    }
    return ok;
}

DWORD WINAPI pull_work(void* arg)
{
    std::unique_ptr<std::shared_ptr<Pull>> own((std::shared_ptr<Pull>*)arg);
    Pull& p = **own;
    p.ok = winhttp_get(p);
    p.done = true;
    SetEvent(p.ready);
    return 0;
}

}

bool http_get(const std::string& url, const std::string& agent, uint64_t stall_ms, const HttpAsk& ask,
              const HttpSink& sink, const std::function<bool()>& cancelled, HttpGot& got)
{
    got = HttpGot();
    auto p = std::make_shared<Pull>();
    p->url = url;
    p->agent = agent;
    p->stall_ms = stall_ms;
    p->ask = ask;
    p->m = LoadLibraryExW(L"winhttp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!p->m) {
        got.why = "WinHTTP did not load";
        got.detail = "LoadLibraryExW winhttp.dll: error " + std::to_string(GetLastError());
        return false;
    }
    auto own = std::make_unique<std::shared_ptr<Pull>>(p);
    HANDLE t = p->ready && p->take ? CreateThread(nullptr, 0, pull_work, own.get(), 0, nullptr) : nullptr;
    if (!t) {
        got.why = "the download did not start";
        got.detail = "CreateThread: error " + std::to_string(GetLastError());
        return false;
    }
    own.release();
    CloseHandle(t);
    for (;;) {
        if (WaitForSingleObject(p->ready, kTickMs) == WAIT_OBJECT_0) {
            got = p->got;
            if (p->done)
                return p->ok;
            p->wanted = sink(p->buf.data(), p->n);
            SetEvent(p->take);
        }
        if (cancelled && cancelled()) {
            InterlockedExchange(&p->gone, 1);
            SetEvent(p->take);
            got = HttpGot();
            return false;
        }
    }
}
#else
namespace {

constexpr const char* kCaFiles[] = {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                                    "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem"};
constexpr uint64_t kCaMax = 4ull << 20;

struct Wire {
    int fd = -1, err = 0;
    uint64_t stall_ms = 0;
    const std::function<bool()>* cancelled = nullptr;
    bool stalled = false, stopped = false;

    ~Wire()
    {
        if (fd >= 0)
            close(fd);
    }
};

struct Tls {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt ca;

    Tls()
    {
        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&conf);
        mbedtls_ctr_drbg_init(&drbg);
        mbedtls_x509_crt_init(&ca);
    }

    ~Tls()
    {
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&conf);
        mbedtls_ctr_drbg_free(&drbg);
        mbedtls_x509_crt_free(&ca);
    }
};

struct Lookup {
    std::mutex m;
    std::condition_variable cv;
    bool done = false, abandoned = false;
    int g = 0, err = 0;
    addrinfo* list = nullptr;
};

bool wire_wait(Wire& w, short events)
{
    for (uint64_t waited = 0;;) {
        if (*w.cancelled && (*w.cancelled)()) {
            w.stopped = true;
            return false;
        }
        pollfd p = {w.fd, events, 0};
        int r = poll(&p, 1, kTickMs);
        if (r > 0)
            return true;
        if (r < 0 && errno != EINTR) {
            w.err = errno;
            return false;
        }
        if (r == 0 && (waited += kTickMs) >= w.stall_ms) {
            w.stalled = true;
            return false;
        }
    }
}

int wire_send(void* ctx, const unsigned char* p, size_t n)
{
    Wire& w = *(Wire*)ctx;
    for (;;) {
        ssize_t s = send(w.fd, p, n, MSG_NOSIGNAL);
        if (s >= 0)
            return (int)s;
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            w.err = errno;
            return MBEDTLS_ERR_NET_SEND_FAILED;
        }
        if (!wire_wait(w, POLLOUT))
            return MBEDTLS_ERR_NET_SEND_FAILED;
    }
}

int wire_recv(void* ctx, unsigned char* p, size_t n)
{
    Wire& w = *(Wire*)ctx;
    for (;;) {
        ssize_t r = recv(w.fd, p, n, 0);
        if (r >= 0)
            return (int)r;
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            w.err = errno;
            return MBEDTLS_ERR_NET_RECV_FAILED;
        }
        if (!wire_wait(w, POLLIN))
            return MBEDTLS_ERR_NET_RECV_FAILED;
    }
}

int os_entropy(void*, unsigned char* out, size_t n)
{
    return random_bytes(out, n) ? 0 : MBEDTLS_ERR_CTR_DRBG_ENTROPY_SOURCE_FAILED;
}

std::string tls_text(int r)
{
    char b[160], code[16];
    mbedtls_strerror(r, b, sizeof b);
    snprintf(code, sizeof code, "-0x%04x", (unsigned)-r);
    return std::string(b) + " (" + code + ")";
}

void wire_fail(const Wire& w, int r, const std::string& step, const std::string& url, HttpGot& got)
{
    if (w.stopped)
        return;
    got.why = w.stalled ? "the download stalled" : w.err ? "the connection broke" : "the secure connection failed";
    got.detail = step + " " + url + ": " +
                 (w.stalled ? "nothing in " + std::to_string(w.stall_ms / 1000) + " s"
                  : w.err   ? std::string(strerror(w.err))
                            : tls_text(r));
    got.lost = w.stalled || w.err || got.status || r == MBEDTLS_ERR_SSL_CONN_EOF;
}

bool ca_load(mbedtls_x509_crt& ca, HttpGot& got)
{
    const char* path = nullptr;
    std::string names;
    size_t n = sizeof kCaFiles / sizeof kCaFiles[0];
    for (size_t i = 0; i < n; i++) {
        if (!path && !path_missing(kCaFiles[i]))
            path = kCaFiles[i];
        names += std::string(i == 0 ? "" : i + 1 == n ? " or " : ", ") + kCaFiles[i];
    }
    if (!path) {
        got.why = "no CA certificates at " + names;
        got.detail = "no CA bundle";
        return false;
    }
    std::string pem;
    bool loaded = read_file(path, pem, kCaMax, Link::Follow) && !pem.empty();
    int r = loaded ? mbedtls_x509_crt_parse(&ca, (const unsigned char*)pem.c_str(), pem.size() + 1) : 0;
    if (!loaded || r < 0) {
        got.why = std::string("the CA certificates in ") + path + " do not read";
        got.detail = loaded ? std::string("mbedtls_x509_crt_parse ") + path + ": " + tls_text(r)
                            : std::string("read ") + path + ": not a file of 1 byte to 4 MiB that reads";
        return false;
    }
    if (r > 0)
        got.note = std::string("the CA certificates in ") + path + ": " + std::to_string(r) +
                   " did not parse and are left out";
    return true;
}

bool wire_lookup(const Url& u, const std::string& url, Wire& w, addrinfo*& list, HttpGot& got)
{
    auto look = std::make_shared<Lookup>();
    std::thread([look, host = u.host, port = std::to_string(u.port)] {
        addrinfo hints = {};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* l = nullptr;
        int g = getaddrinfo(host.c_str(), port.c_str(), &hints, &l);
        int e = errno;
        std::lock_guard<std::mutex> k(look->m);
        if (look->abandoned) {
            if (g == 0)
                freeaddrinfo(l);
            return;
        }
        look->g = g;
        look->err = e;
        look->list = l;
        look->done = true;
        look->cv.notify_one();
    }).detach();
    std::unique_lock<std::mutex> k(look->m);
    for (uint64_t waited = 0; !look->done;) {
        if (*w.cancelled && (*w.cancelled)()) {
            w.stopped = true;
            look->abandoned = true;
            return false;
        }
        if (!look->cv.wait_for(k, std::chrono::milliseconds(kTickMs), [&] { return look->done; }) &&
            (waited += kTickMs) >= w.stall_ms) {
            look->abandoned = true;
            got.why = "the server name did not resolve";
            got.detail = "getaddrinfo " + url + ": no answer in " + std::to_string(w.stall_ms / 1000) + " s";
            got.lost = true;
            return false;
        }
    }
    if (look->g != 0) {
        got.why = "the server name did not resolve";
        got.detail = "getaddrinfo " + url + ": " + (look->g == EAI_SYSTEM ? strerror(look->err) : gai_strerror(look->g));
        got.lost = true;
        return false;
    }
    list = look->list;
    return true;
}

bool wire_open(const Url& u, const std::string& url, Wire& w, HttpGot& got)
{
    addrinfo* list = nullptr;
    if (!wire_lookup(u, url, w, list, got))
        return false;
    for (addrinfo* a = list; a && w.fd < 0 && !w.stopped; a = a->ai_next) {
        w.fd = socket(a->ai_family, a->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, a->ai_protocol);
        if (w.fd < 0) {
            w.err = errno;
            continue;
        }
        int e = connect(w.fd, a->ai_addr, a->ai_addrlen) == 0 ? 0 : errno;
        if (e == EINPROGRESS && !wire_wait(w, POLLOUT)) {
            e = -1;
        } else if (e == EINPROGRESS) {
            socklen_t len = sizeof e;
            if (getsockopt(w.fd, SOL_SOCKET, SO_ERROR, &e, &len) != 0)
                e = errno;
        }
        if (e) {
            if (e > 0)
                w.err = e;
            close(w.fd);
            w.fd = -1;
        }
    }
    freeaddrinfo(list);
    if (w.fd >= 0) {
        w.err = 0;
        w.stalled = false;
        return true;
    }
    if (!w.stopped) {
        got.why = "the server did not answer";
        got.detail = "connect " + url + ": " +
                     (w.err      ? std::string(strerror(w.err))
                      : w.stalled ? "no answer in " + std::to_string(w.stall_ms / 1000) + " s"
                                  : std::string("no address"));
        got.lost = true;
    }
    return false;
}

bool tls_open(const Url& u, Tls& t, Wire& w, const std::string& url, HttpGot& got)
{
    const char* step = "mbedtls_ctr_drbg_seed";
    int r = mbedtls_ctr_drbg_seed(&t.drbg, os_entropy, nullptr, nullptr, 0);
    if (!r) {
        step = "mbedtls_ssl_config_defaults";
        r = mbedtls_ssl_config_defaults(&t.conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
    }
    if (!r) {
        mbedtls_ssl_conf_min_tls_version(&t.conf, MBEDTLS_SSL_VERSION_TLS1_2);
        mbedtls_ssl_conf_max_tls_version(&t.conf, MBEDTLS_SSL_VERSION_TLS1_2);
        mbedtls_ssl_conf_authmode(&t.conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&t.conf, &t.ca, nullptr);
        mbedtls_ssl_conf_rng(&t.conf, mbedtls_ctr_drbg_random, &t.drbg);
        step = "mbedtls_ssl_setup";
        r = mbedtls_ssl_setup(&t.ssl, &t.conf);
    }
    if (!r) {
        step = "mbedtls_ssl_set_hostname";
        r = mbedtls_ssl_set_hostname(&t.ssl, u.host.c_str());
    }
    if (r) {
        got.why = "the secure connection failed";
        got.detail = std::string(step) + " " + url + ": " + tls_text(r);
        return false;
    }
    mbedtls_ssl_set_bio(&t.ssl, &w, wire_send, wire_recv, nullptr);
    do {
        r = mbedtls_ssl_handshake(&t.ssl);
    } while (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE);
    uint32_t flags = mbedtls_ssl_get_verify_result(&t.ssl);
    if (!r && flags)
        r = MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
    if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
        char info[512] = {};
        std::string text;
        if (mbedtls_x509_crt_verify_info(info, sizeof info, "", flags) > 0)
            for (const char* c = info; *c; c++) {
                if (*c != '\n')
                    text += *c;
                else if (c[1])
                    text += "; ";
            }
        got.why = "the secure connection failed";
        got.detail = "certificate " + url + ": " + (text.empty() ? tls_text(r) : text);
        return false;
    }
    if (r) {
        wire_fail(w, r, "TLS handshake", url, got);
        return false;
    }
    return true;
}

}

bool http_get(const std::string& url, const std::string& agent, uint64_t stall_ms, const HttpAsk& ask,
              const HttpSink& sink, const std::function<bool()>& cancelled, HttpGot& got)
{
    got = HttpGot();
    Url u;
    if (!url_parse(url, u)) {
        got.why = "the address " + url + " does not read";
        got.detail = "url_parse " + url;
        return false;
    }
    if (!u.tls() && release_build()) {
        got.why = "the address " + url + " is not https";
        got.detail = "plain http in a release build";
        return false;
    }
    Wire w;
    w.stall_ms = stall_ms;
    w.cancelled = &cancelled;
    Tls t;
    bool tls = u.tls();
    if ((tls && !ca_load(t.ca, got)) || !wire_open(u, url, w, got) || (tls && !tls_open(u, t, w, url, got)))
        return false;
    HttpHeaders extra = {{"User-Agent", agent}, {"Connection", "close"}};
    if (ask.from)
        extra.push_back({"If-Range", ask.tag});
    std::string req = http_request("GET", u.authority(), u.target, extra, ask.from ? (int64_t)ask.from : -1, -1, -1);
    for (size_t at = 0; at < req.size();) {
        const unsigned char* p = (const unsigned char*)req.data() + at;
        int n = tls ? mbedtls_ssl_write(&t.ssl, p, req.size() - at) : wire_send(&w, p, req.size() - at);
        if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        if (n <= 0) {
            wire_fail(w, n, "send", url, got);
            return false;
        }
        at += (size_t)n;
    }
    HttpParser hp;
    hp.reset(false);
    std::vector<uint8_t> buf(1u << 16);
    bool ok = true, done = false;
    while (ok && !done) {
        if (cancelled && cancelled()) {
            ok = false;
            break;
        }
        int n = tls ? mbedtls_ssl_read(&t.ssl, buf.data(), buf.size()) : wire_recv(&w, buf.data(), buf.size());
        if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        if (n < 0 && n != MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
            wire_fail(w, n, "read", url, got);
            ok = false;
            break;
        }
        if (n <= 0) {
            bool notified = !tls || n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
            done = notified && hp.eof() == HttpParser::Ev::Done;
            if (!done) {
                got.why = "the connection broke";
                got.detail = "read " + url + ": " + (notified ? hp.error() : "closed with no close_notify");
                got.lost = true;
                ok = false;
            }
            break;
        }
        for (size_t at = 0; ok && !done;) {
            size_t used = 0, body_n = 0;
            const uint8_t* body = nullptr;
            HttpParser::Ev e = hp.feed(buf.data() + at, (size_t)n - at, buf.size(), used, body, body_n);
            at += used;
            if (e == HttpParser::Ev::Head) {
                auto field = [&](const char* name) {
                    const std::string* v = hp.response().header(name);
                    return v ? *v : std::string();
                };
                got.status = hp.response().status;
                got.sized = hp.response().length >= 0 || hp.response().header("transfer-encoding");
                got.after = field("retry-after");
                got.tag = body_tag(field("etag"), field("last-modified"));
                ok = got.fits = body_fits(ask, field("content-range"), got);
            } else if (e == HttpParser::Ev::Body) {
                got.bytes += body_n;
                ok = sink(body, body_n);
            } else if (e == HttpParser::Ev::Done) {
                done = true;
            } else if (e == HttpParser::Ev::Error) {
                got.why = "the connection broke";
                got.detail = "HTTP " + url + ": " + hp.error();
                got.lost = true;
                ok = false;
            } else {
                break;
            }
        }
    }
    if (tls && ok && done)
        mbedtls_ssl_close_notify(&t.ssl);
    if (got.why.empty() && got.status && !got.fits)
        status_got(got.status, url, got);
    return ok && done;
}
#endif
}
