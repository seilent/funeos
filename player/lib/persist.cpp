#include "persist.h"

#include <cstdio>
#include <cstring>
#include <dirent.h>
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

void Persist::push(Job j)
{
    {
        std::lock_guard<std::mutex> l(mu_);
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
    j.p = j.data.data();
    j.n = j.data.size();
    push(std::move(j));
}

void Persist::write(const std::string& path, std::shared_ptr<const void> owner, const void* p, size_t n)
{
    Job j;
    j.path = path;
    j.owner = std::move(owner);
    j.p = p;
    j.n = n;
    push(std::move(j));
}

void Persist::wait_idle()
{
    std::unique_lock<std::mutex> l(mu_);
    idle_.wait(l, [this] { return q_.empty() && !busy_; });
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
        busy_ = true;
        l.unlock();
        bool ok = mkdirs(dir_of(j.path)) && write_atomic(j.path, j.p, j.n, j.tmp);
        if (!ok)
            fprintf(stderr, "funeos: persist %s failed\n", j.path.c_str());
        l.lock();
        busy_ = false;
        if (!ok)
            failures_++;
        if (q_.empty())
            idle_.notify_all();
    }
    idle_.notify_all();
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
