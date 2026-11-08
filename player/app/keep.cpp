#include "keep.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <sstream>
#include <sys/inotify.h>
#include <unistd.h>

#include "../lib/util.h"

extern char** environ;

namespace fd {

namespace {

std::string read_head(const std::string& path, bool nofollow)
{
    int f = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | (nofollow ? O_NOFOLLOW : 0));
    if (f < 0)
        return "";
    char buf[128];
    ssize_t n = ::read(f, buf, sizeof buf - 1);
    ::close(f);
    return n > 0 ? std::string(buf, (size_t)n) : "";
}

std::string first_line(const std::string& path, bool nofollow)
{
    int f = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | (nofollow ? O_NOFOLLOW : 0));
    if (f < 0)
        return "";
    char buf[128];
    ssize_t n = ::read(f, buf, sizeof buf - 1);
    ::close(f);
    if (n <= 0)
        return "";
    std::string s(buf, (size_t)n);
    size_t e = s.find('\n');
    return e == std::string::npos ? s : s.substr(0, e);
}

}

void KeepMarker::open(const std::string& run_dir, const std::string& boot_id)
{
    path_ = run_dir + "/keep";
    boot_path_ = boot_id;
}

std::string KeepMarker::boot() const
{
    std::string b = first_line(boot_path_, false);
    return b.size() == 36 ? b : "";
}

bool KeepMarker::write()
{
    std::string b = boot();
    if (b.empty() || path_.empty())
        return false;
    b += "\n";
    return write_atomic(path_, b.data(), b.size());
}

bool KeepMarker::valid() const
{
    std::string b = boot();
    if (b.empty() || path_.empty())
        return false;
    std::string m = read_head(path_, true);
    if (m == b + "\n")
        return true;
    if (!m.empty())
        unlink(path_.c_str());
    return false;
}

void KeepMarker::remove()
{
    if (!path_.empty())
        unlink(path_.c_str());
}

SwitchGuard::~SwitchGuard() { end(); }

void SwitchGuard::start(const std::string& target, int64_t now)
{
    end();
    on_ = true;
    target_ = target;
    left_ = kGuardFileMs;
    from_ = now;
    step2_ = -1;
    if (!path_.empty()) {
        ino_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        size_t slash = path_.rfind('/');
        std::string dir = slash == std::string::npos ? "." : slash == 0 ? "/" : path_.substr(0, slash);
        if (ino_ >= 0 && inotify_add_watch(ino_, dir.c_str(),
                                           IN_CREATE | IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE | IN_MODIFY) < 0) {
            ::close(ino_);
            ino_ = -1;
        }
        starts_++;
    }
    look(now);
}

void SwitchGuard::end()
{
    on_ = false;
    if (ino_ >= 0)
        ::close(ino_);
    ino_ = -1;
    step2_ = from_ = -1;
}

void SwitchGuard::look(int64_t now)
{
    if (!on_ || step2_ >= 0)
        return;
    std::string named = path_.empty() ? "" : first_line(path_, false);
    bool counting = from_ >= 0;
    if (named == target_) {
        step2_ = now;
        return;
    }
    if (named.empty() && !counting)
        from_ = now;
    else if (!named.empty() && counting) {
        left_ -= now - from_;
        from_ = -1;
    }
}

void SwitchGuard::read(int64_t now)
{
    if (ino_ >= 0) {
        char buf[1024];
        while (::read(ino_, buf, sizeof buf) > 0) {
        }
    }
    look(now);
}

bool SwitchGuard::expired(int64_t now)
{
    if (!on_)
        return false;
    look(now);
    if (step2_ >= 0)
        return now - step2_ >= kGuardStartMs;
    return from_ >= 0 && now - from_ >= left_;
}

int64_t SwitchGuard::next_at() const
{
    if (!on_)
        return -1;
    if (step2_ >= 0)
        return step2_ + kGuardStartMs;
    return from_ >= 0 ? from_ + left_ : -1;
}

std::vector<std::string> leave_argv(const std::string& cmd, const std::string& target)
{
    std::vector<std::string> out;
    std::istringstream in(cmd);
    for (std::string w; in >> w;) {
        size_t at;
        while ((at = w.find("{}")) != std::string::npos)
            w.replace(at, 2, target);
        out.push_back(w);
    }
    return out;
}

pid_t leave_spawn(const std::vector<std::string>& argv)
{
    if (argv.empty())
        return -1;
    std::vector<char*> args;
    for (const std::string& a : argv)
        args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    if (posix_spawn_file_actions_init(&fa) != 0)
        return -1;
    if (posix_spawnattr_init(&at) != 0) {
        posix_spawn_file_actions_destroy(&fa);
        return -1;
    }
    sigset_t none, def;
    sigemptyset(&none);
    sigemptyset(&def);
    for (int sig : {SIGHUP, SIGINT, SIGQUIT, SIGPIPE, SIGALRM, SIGTERM, SIGUSR1, SIGUSR2, SIGCHLD})
        sigaddset(&def, sig);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setsigdefault(&at, &def);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    pid_t pid = -1;
    int err = posix_spawnp(&pid, args[0], &fa, &at, args.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    if (err) {
        fprintf(stderr, "funeos: leave %s: %s\n", args[0], strerror(err));
        return -1;
    }
    return pid;
}

}
