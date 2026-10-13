#include "persist.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include "util.h"

namespace fd {

Persist::~Persist() { stop(); }

void Persist::start()
{
    if (th_.joinable())
        return;
    quit_ = false;
    th_ = std::thread([this] { run(); });
    pthread_setname_np(th_.native_handle(), "fd-persist");
}

void Persist::stop()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
    }
    cv_.notify_all();
    if (th_.joinable())
        th_.join();
}

bool Persist::held(const std::string& path) const
{
    return !held_.empty() && path.compare(0, held_.size(), held_) == 0;
}

void Persist::hold(const std::string& prefix)
{
    std::unique_lock<std::mutex> l(mu_);
    held_ = prefix;
    if (prefix.empty())
        return;
    q_.erase(std::remove_if(q_.begin(), q_.end(), [this](const Job& j) { return held(j.path); }), q_.end());
    cv_.wait(l, [this] { return !held(busy_); });
}

void Persist::push(Job j)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (held(j.path))
            return;
        for (Job& q : q_)
            if (q.path == j.path) {
                q = std::move(j);
                return;
            }
        q_.push_back(std::move(j));
    }
    cv_.notify_one();
}

void Persist::write(const std::string& path, std::vector<uint8_t> data, const std::string& tmp)
{
    Job j;
    j.path = path;
    j.tmp = tmp;
    j.data = std::move(data);
    j.segs = {{j.data.data(), j.data.size()}};
    push(std::move(j));
}

void Persist::write(const std::string& path, std::shared_ptr<const void> owner, std::vector<Segment> segs)
{
    Job j;
    j.path = path;
    j.owner = std::move(owner);
    j.segs = std::move(segs);
    push(std::move(j));
}

void Persist::remove(const std::string& path, const std::string& keep)
{
    Job j;
    j.path = path;
    j.keep = keep;
    j.unlink = true;
    push(std::move(j));
}

void Persist::run()
{
    lower_priority(5, false);
    std::unique_lock<std::mutex> l(mu_);
    for (;;) {
        cv_.wait(l, [this] { return quit_ || !q_.empty(); });
        if (q_.empty() && quit_)
            break;
        Job j = std::move(q_.front());
        q_.pop_front();
        busy_ = j.path;
        l.unlock();
        struct stat st;
        if (j.unlink) {
            if (stat(j.keep.c_str(), &st) == 0 && ::unlink(j.path.c_str()) == 0)
                fsync_dir(dir_of(j.path));
        } else if (!(mkdirs(dir_of(j.path)) && write_atomic(j.path, j.segs, j.tmp))) {
            fprintf(stderr, "funeos: persist %s failed\n", j.path.c_str());
        }
        l.lock();
        busy_.clear();
        cv_.notify_all();
    }
}

void remove_tmp(const std::string& dir)
{
    DIR* d = opendir(dir.c_str());
    if (!d)
        return;
    while (dirent* e = readdir(d)) {
        size_t n = strlen(e->d_name);
        if (n > 4 && strcmp(e->d_name + n - 4, ".tmp") == 0)
            unlink((dir + "/" + e->d_name).c_str());
    }
    closedir(d);
}

}
