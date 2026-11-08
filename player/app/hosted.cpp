#include "hosted.h"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/util.h"

namespace fd {

namespace {

std::string tidy(const std::string& base, const std::string& tail)
{
    std::vector<std::string> parts;
    size_t i = 0;
    while (i <= base.size()) {
        size_t j = base.find('/', i);
        if (j == std::string::npos)
            j = base.size();
        if (j > i)
            parts.push_back(base.substr(i, j - i));
        i = j + 1;
    }
    i = 0;
    while (i <= tail.size()) {
        size_t j = tail.find('/', i);
        if (j == std::string::npos)
            j = tail.size();
        std::string c = tail.substr(i, j - i);
        if (c == "..") {
            if (!parts.empty())
                parts.pop_back();
        } else if (!c.empty() && c != ".") {
            parts.push_back(c);
        }
        i = j + 1;
    }
    std::string out;
    for (const std::string& c : parts)
        out += "/" + c;
    return out.empty() ? "/" : out;
}

std::string canonical(const std::string& p)
{
    std::string head = p, tail;
    while (!head.empty()) {
        char buf[PATH_MAX];
        if (realpath(head.c_str(), buf))
            return tidy(buf, tail);
        size_t s = head.find_last_of('/');
        if (s == std::string::npos)
            break;
        tail = head.substr(s) + tail;
        head = head.substr(0, s);
    }
    return p;
}

}

bool path_inside(const std::string& path, const std::string& root)
{
    std::string p = canonical(path), r = canonical(root);
    while (r.size() > 1 && r.back() == '/')
        r.pop_back();
    return p == r || (p.size() > r.size() && p.compare(0, r.size(), r) == 0 && p[r.size()] == '/');
}

HostPaths host_paths(const HostEnv& env, unsigned uid)
{
    HostPaths p;
    p.root = env("FUNEOS_LIBRARY_ROOT", board::kMount);
    std::string xdg = env("XDG_DATA_HOME", "");
    std::string def = (xdg.empty() ? env("HOME", "") + "/.local/share" : xdg) + "/funeos";
    p.data = env("FUNEOS_DATA_DIR", def);
    if (path_inside(p.data, p.root)) {
        p.refused = true;
        p.data = def;
    }
    std::string rt = env("XDG_RUNTIME_DIR", "");
    p.run = env("FUNEOS_RUN_DIR", (rt.empty() ? "/run/user/" + std::to_string(uid) : rt) + "/funeos");
    p.dev = env("FUNEOS_DEV_DIR", p.data + "/dev");
    p.art = env("FUNEOS_ART_DIR", p.data + "/card/art");
    p.fall = env("FUNEOS_FALLBACK_DIR", "/usr/share/funeos/fonts");
    p.mount = env("FUNEOS_MOUNT_ROOT", board::kMountRoot);
    return p;
}

int run_lock(const std::string& run)
{
    if (mkdir(run.c_str(), 0700) != 0 && errno != EEXIST) {
        size_t s = run.find_last_of('/');
        if (s == std::string::npos || s == 0 || !mkdirs(run.substr(0, s)) ||
            (mkdir(run.c_str(), 0700) != 0 && errno != EEXIST))
            return -1;
    }
    struct stat st{};
    if (stat(run.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid()) {
        errno = EPERM;
        return -1;
    }
    if ((st.st_mode & 077) && chmod(run.c_str(), 0700) != 0)
        return -1;
    int fd = ::open((run + "/funeos.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int e = errno;
        ::close(fd);
        errno = e;
        return -1;
    }
    return fd;
}

int host_exit(bool restart, bool activated, bool lost)
{
    if (lost)
        return 4;
    if (!restart)
        return 0;
    return activated ? 3 : 5;
}

void MountWatch::start(const std::string& mount, Probe mounted, Edge edge)
{
    mount_ = mount;
    mounted_ = std::move(mounted);
    edge_ = std::move(edge);
    out_ = false;
    poll();
}

void MountWatch::poll()
{
    if (mount_.empty() || !mounted_)
        return;
    bool out = !mounted_(mount_);
    if (out == out_)
        return;
    out_ = out;
    fprintf(stderr, "funeos: %s %s\n", mount_.c_str(), out ? "is not mounted, the library is out" : "is back");
    if (edge_)
        edge_(out);
}

bool HostPower::read(int64_t now)
{
    bool was = b_.powered();
    b_.read();
    at_ = now;
    return b_.powered() != was;
}

bool HostPower::drain(int64_t now)
{
    bool changed = false;
    Uevent e;
    while (ev_.next(e))
        changed |= uevent(e, now);
    return changed;
}

void PlayingMark::open(const std::string& path)
{
    path_ = path;
    on_ = false;
    unlink(path_.c_str());
}

void PlayingMark::set(bool on)
{
    if (on == on_ || path_.empty())
        return;
    on_ = on;
    if (on)
        write_atomic(path_, "1\n", 2, "", 0644);
    else
        unlink(path_.c_str());
}

}
