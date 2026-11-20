#include "trust.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#include "proto.h"

namespace fd::con {

namespace {

std::string parent(const std::string& path)
{
    size_t at = path.rfind('/');
    return at == std::string::npos ? "." : at == 0 ? "/" : path.substr(0, at);
}

bool read_small(int fd, std::string& out, size_t cap)
{
    out.clear();
    char b[512];
    for (;;) {
        ssize_t n = read(fd, b, sizeof b);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return false;
        if (n == 0)
            return true;
        out.append(b, (size_t)n);
        if (out.size() > cap)
            return false;
    }
}

bool exe(const std::string& path, uid_t uid, int flags)
{
    int fd = ::open(path.c_str(), flags | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && trusted(st, uid, false) && (st.st_mode & S_IXUSR);
    ::close(fd);
    return ok;
}

}

bool trusted(const struct stat& st, uid_t uid, bool secret)
{
    return S_ISREG(st.st_mode) && st.st_uid == uid && !(st.st_mode & 022) && st.st_nlink == 1 &&
           (!secret || !(st.st_mode & 077));
}

int open_trusted(const std::string& path, uid_t uid, bool secret, struct stat* out)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !trusted(st, uid, secret)) {
        ::close(fd);
        errno = EPERM;
        return -1;
    }
    if (out)
        *out = st;
    return fd;
}

bool dir_ok(const std::string& path, uid_t uid)
{
    struct stat st;
    return lstat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == uid && !(st.st_mode & 022);
}

bool dirs_ok(const Paths& p)
{
    struct stat st;
    std::string bt = parent(p.bonds());
    return dir_ok(p.data(), p.uid) && dir_ok(p.dev(), p.uid) &&
           (dir_ok(bt, p.uid) || (lstat(bt.c_str(), &st) != 0 && errno == ENOENT));
}

bool seq_zero(const std::string& path)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return false;
    struct stat st;
    std::string s;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && read_small(fd, s, 16);
    ::close(fd);
    return ok && (s == "0" || s == "0\n");
}

bool read_key(const std::string& path, uid_t uid, uint8_t* key)
{
    int fd = open_trusted(path, uid, true);
    if (fd < 0)
        return false;
    std::string s;
    bool ok = read_small(fd, s, 65);
    ::close(fd);
    bool good = false;
    std::string k;
    if (ok && !(s.size() == 65 && s[64] != '\n')) {
        if (s.size() == 65)
            s.pop_back();
        if (s.size() == 64 && unhex(s, k) && k.size() == kKey) {
            memcpy(key, k.data(), kKey);
            good = true;
        }
    }
    if (!k.empty())
        wipe(&k[0], k.size());
    if (!s.empty())
        wipe(&s[0], s.size());
    return good;
}

bool addr(const std::string& s, std::string& out)
{
    if (s.size() != 17)
        return false;
    std::string a;
    for (size_t i = 0; i < 17; i++) {
        char c = s[i];
        if (i % 3 == 2) {
            if (c != ':' && c != '_')
                return false;
            a += ':';
            continue;
        }
        if (c >= 'a' && c <= 'f')
            c = (char)(c - 'a' + 'A');
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F')))
            return false;
        a += c;
    }
    out = a;
    return true;
}

std::string path_addr(const std::string& path)
{
    size_t at = path.rfind("/dev_");
    std::string a;
    if (at == std::string::npos || !addr(path.substr(at + 5), a))
        return "";
    return a;
}

bool read_list(const std::string& path, uid_t uid, bool secret, std::vector<std::string>& out, bool& ok)
{
    out.clear();
    ok = false;
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return false;
    struct stat st;
    std::string s;
    bool read = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && read_small(fd, s, 4096);
    ::close(fd);
    if (!read)
        return false;
    ok = trusted(st, uid, secret);
    size_t at = 0;
    while (at < s.size()) {
        size_t nl = s.find('\n', at);
        std::string line = s.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? s.size() : nl + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        std::string a;
        if (!addr(line, a)) {
            out.clear();
            ok = false;
            return false;
        }
        bool seen = false;
        for (auto& x : out)
            seen = seen || x == a;
        if (!seen)
            out.push_back(a);
    }
    return true;
}

int key_type(const std::string& path, uid_t uid, int& type)
{
    type = -1;
    int fd = open_trusted(path, uid, false);
    if (fd < 0)
        return errno ? errno : EIO;
    std::string s;
    errno = 0;
    bool read = read_small(fd, s, 16384);
    int err = read ? 0 : errno ? errno : EFBIG;
    ::close(fd);
    if (!read)
        return err;
    bool in = false;
    size_t at = 0;
    while (at < s.size()) {
        size_t nl = s.find('\n', at);
        std::string line = s.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? s.size() : nl + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!line.empty() && line[0] == '[') {
            in = line == "[LinkKey]";
            continue;
        }
        if (!in || line.compare(0, 5, "Type=") != 0)
            continue;
        std::string v = line.substr(5);
        if (!v.empty() && v.size() <= 3 && v.find_first_not_of("0123456789") == std::string::npos)
            type = std::atoi(v.c_str());
        return 0;
    }
    return 0;
}

int create(const std::string& path, uid_t uid, mode_t mode)
{
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != uid || st.st_nlink != 1) {
        ::close(fd);
        errno = EPERM;
        return -1;
    }
    return fd;
}

bool write_list(const std::string& path, uid_t uid, const std::vector<std::string>& addrs)
{
    std::string dir = parent(path), tmp = path + ".tmp", s;
    if (mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST)
        return false;
    if (!dir_ok(dir, uid))
        return false;
    for (auto& a : addrs)
        s += a + "\n";
    unlink(tmp.c_str());
    int fd = create(tmp, uid);
    if (fd < 0)
        return false;
    bool ok = write(fd, s.data(), s.size()) == (ssize_t)s.size() && fsync(fd) == 0;
    ::close(fd);
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    int d = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d < 0)
        return false;
    ok = fsync(d) == 0;
    ::close(d);
    return ok;
}

Helper helper(const Paths& p)
{
    struct stat st;
    bool nodev = lstat(p.nodev().c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == p.uid;
    if (!nodev && lstat(p.bin().c_str(), &st) == 0)
        return exe(p.bin(), p.uid, O_PATH) ? Helper::Dev : Helper::None;
    return exe(p.helper(), p.uid, O_PATH) ? Helper::Image : Helper::None;
}

int open_helper(const Paths& p, bool& dev)
{
    Helper h = helper(p);
    dev = h == Helper::Dev;
    if (h == Helper::None)
        return -1;
    int fd = ::open((dev ? p.bin() : p.helper()).c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !trusted(st, p.uid, false) || !(st.st_mode & S_IXUSR)) {
        ::close(fd);
        return -1;
    }
    return fd;
}

Arm read_arm(const Paths& p, bool build, uint32_t seq)
{
    Arm a;
    a.build = build;
    a.seq = seq == 0 && seq_zero(p.seq());
    a.dirs = dirs_ok(p);
    bool ok = false;
    std::vector<std::string> l;
    a.flag = a.dirs && read_list(p.flag(), p.uid, false, l, ok) && ok;
    if (a.flag)
        a.allow = l;
    if (a.dirs) {
        int fd = open_trusted(p.unpair(), p.uid, false);
        a.unpair = fd >= 0;
        if (fd >= 0)
            ::close(fd);
        a.helper = helper(p);
    }
    const char* why[] = {"build", "seq", "dirs", "flag", "unpair", "allow", "helper"};
    bool bad[] = {!a.build, !a.seq, !a.dirs, !a.flag, a.unpair, a.allow.empty(), a.helper == Helper::None};
    for (int i = 0; i < 7 && a.why.empty(); i++)
        if (bad[i])
            a.why = why[i];
    return a;
}

}
