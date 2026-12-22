#include "watch.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/logevent.h"

namespace fd {

namespace {

constexpr uint32_t kDirMask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE | IN_DELETE_SELF | IN_CREATE |
                               IN_ATTRIB | IN_ONLYDIR;

int sys_init() { return inotify_init1(IN_NONBLOCK | IN_CLOEXEC); }

int sys_add(int fd, const char* path, uint32_t mask) { return inotify_add_watch(fd, path, mask); }

int sys_rm(int fd, int wd) { return inotify_rm_watch(fd, wd); }

const WatchOps kSysOps = {sys_init, sys_add, sys_rm};

bool dir_at(const std::string& p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

int64_t mtime_ns(const struct stat& st) { return (int64_t)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec; }

}

LibWatch::~LibWatch() { stop(); }

bool LibWatch::start(const std::string& root, const std::string& skip, int64_t now)
{
    stop();
    if (!ops_)
        ops_ = &kSysOps;
    root_ = root;
    skip_ = skip;
    on_ = true;
    struct stat st;
    root_dev_ = stat(root_.c_str(), &st) == 0 ? st.st_dev : 0;
    mtime_ = root_mtime();
    fd_ = ops_->init();
    if (fd_ < 0) {
        fprintf(stderr, "funeos: library watch: %s, a rescan at each activation and a root check every 60 s\n",
                strerror(errno));
        full_up_ = true;
        slow_at_ = now + kWatchSlowMs;
        return true;
    }
    watch_tree(root_, false, now);
    slow_at_ = full_up_ ? now + kWatchSlowMs : -1;
    return true;
}

void LibWatch::stop()
{
    if (fd_ >= 0)
        close(fd_);
    fd_ = root_wd_ = -1;
    on_ = false;
    dirs_.clear();
    pending_.clear();
    all_ = lost_ = full_up_ = false;
    last_ = slow_at_ = -1;
}

bool LibWatch::skipped(const std::string& path) const
{
    if (!skip_.empty() && (path == skip_ || path.compare(0, skip_.size() + 1, skip_ + "/") == 0))
        return true;
    if (path.size() <= root_.size())
        return false;
    std::string rel = path.substr(root_.size() + 1);
    return !rel.empty() && (rel[0] == '.' || rel.find("/.") != std::string::npos);
}

void LibWatch::watch_tree(const std::string& dir, bool count, int64_t now)
{
    if (skipped(dir))
        return;
    int wd = ops_->add(fd_, dir.c_str(), kDirMask);
    if (wd < 0) {
        if (errno == ENOSPC && !full_up_) {
            full_up_ = true;
            slow_at_ = now + kWatchSlowMs;
            fprintf(stderr, "funeos: library watch: out of watches at %s\n", dir.c_str());
            lose(now);
        }
        return;
    }
    dirs_[wd] = dir;
    if (dir == root_)
        root_wd_ = wd;
    DIR* d = opendir(dir.c_str());
    if (!d)
        return;
    std::vector<std::string> subs;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.')
            continue;
        std::string p = dir + "/" + e->d_name;
        if (e->d_type == DT_DIR || (e->d_type == DT_UNKNOWN && dir_at(p)))
            subs.push_back(p);
        else if (count)
            note(p, false, now);
    }
    closedir(d);
    for (const std::string& s : subs)
        watch_tree(s, count, now);
}

void LibWatch::unwatch(const std::string& dir)
{
    for (auto it = dirs_.begin(); it != dirs_.end();) {
        const std::string& p = it->second;
        if (p == dir || p.compare(0, dir.size() + 1, dir + "/") == 0) {
            if (ops_->rm)
                ops_->rm(fd_, it->first);
            it = dirs_.erase(it);
        } else {
            ++it;
        }
    }
}

bool LibWatch::watched(const std::string& dir) const
{
    for (const auto& kv : dirs_)
        if (kv.second == dir)
            return true;
    return false;
}

bool LibWatch::same_root() const
{
    struct stat st;
    return stat(root_.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && (!root_dev_ || st.st_dev == root_dev_);
}

void LibWatch::note(const std::string& path, bool born, int64_t now)
{
    last_ = now;
    if (pending_.size() >= kWatchPendingMax) {
        all_ = true;
        return;
    }
    pending_.try_emplace(path, born);
}

void LibWatch::lose(int64_t now)
{
    lost_ = all_ = true;
    last_ = now;
}

void LibWatch::read(int64_t now)
{
    if (fd_ < 0)
        return;
    alignas(inotify_event) char buf[4096];
    ssize_t n;
    while ((n = ::read(fd_, buf, sizeof buf)) > 0) {
        for (char* p = buf; p + sizeof(inotify_event) <= buf + n;) {
            const auto* e = reinterpret_cast<const inotify_event*>(p);
            p += sizeof(inotify_event) + e->len;
            if (e->mask & IN_Q_OVERFLOW) {
                lose(now);
                continue;
            }
            auto it = dirs_.find(e->wd);
            if (it == dirs_.end())
                continue;
            if (e->mask & IN_IGNORED) {
                bool root = e->wd == root_wd_;
                if (root)
                    root_wd_ = -1;
                dirs_.erase(it);
                if (root)
                    lose(now);
                continue;
            }
            if ((e->mask & IN_DELETE_SELF) || !e->len)
                continue;
            std::string path = it->second + "/" + e->name;
            if (skipped(path))
                continue;
            if (e->mask & IN_ISDIR) {
                if (e->mask & (IN_CREATE | IN_MOVED_TO)) {
                    watch_tree(path, true, now);
                } else if (e->mask & IN_ATTRIB) {
                    if (!watched(path))
                        watch_tree(path, true, now);
                } else {
                    unwatch(path);
                    note(path, false, now);
                }
                continue;
            }
            note(path, (e->mask & IN_CREATE) != 0, now);
        }
    }
}

bool LibWatch::self_write(const std::string& path)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0)
        return false;
    std::lock_guard<std::mutex> l(mu_);
    for (size_t i = 0; i < self_.size(); i++) {
        const Self& s = self_[i];
        if (s.path == path && s.ino == st.st_ino && s.size == st.st_size && s.mtime_ns == mtime_ns(st)) {
            self_.erase(self_.begin() + (long)i);
            return true;
        }
    }
    return false;
}

void LibWatch::wrote(const std::string& path)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0)
        return;
    std::lock_guard<std::mutex> l(mu_);
    self_.push_back({path, st.st_ino, st.st_size, mtime_ns(st)});
    if (self_.size() > kWatchSelfMax)
        self_.erase(self_.begin());
}

int64_t LibWatch::root_mtime() const
{
    struct stat st;
    return stat(root_.c_str(), &st) == 0 ? mtime_ns(st) : 0;
}

bool LibWatch::take(std::vector<std::string>& paths, bool& all, int64_t now)
{
    paths.clear();
    all = false;
    if (!on_)
        return false;
    if (full_up_ && slow_at_ >= 0 && now >= slow_at_) {
        slow_at_ = now + kWatchSlowMs;
        int64_t m = root_mtime();
        if (m != mtime_) {
            mtime_ = m;
            all_ = true;
            last_ = now - kWatchQuietMs;
        }
    }
    if (last_ < 0 || now - last_ < kWatchQuietMs)
        return false;
    last_ = -1;
    if (all_) {
        all_ = false;
        pending_.clear();
        all = true;
        if (!same_root()) {
            lost_ = true;
            return true;
        }
        lost_ = false;
        if (fd_ >= 0) {
            auto t0 = std::chrono::steady_clock::now();
            watch_tree(root_, false, now);
            log_event("funeos: library watch rewalk of %zu dirs in %lld ms\n", dirs_.size(),
                      (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - t0)
                          .count());
        }
        return true;
    }
    for (const auto& kv : pending_) {
        struct stat st;
        bool here = stat(kv.first.c_str(), &st) == 0;
        if ((!here && kv.second) || (here && self_write(kv.first)))
            continue;
        paths.push_back(kv.first);
    }
    pending_.clear();
    return !paths.empty();
}

int64_t LibWatch::next_at() const
{
    int64_t t = last_ >= 0 ? last_ + kWatchQuietMs : -1;
    if (full_up_ && slow_at_ >= 0 && (t < 0 || slow_at_ < t))
        t = slow_at_;
    return t;
}

void LibWatch::activation(int64_t now)
{
    if (!on_)
        return;
    if ((root_wd_ < 0 && same_root()) || full_up_) {
        all_ = true;
        last_ = now - kWatchQuietMs;
    }
}

}
