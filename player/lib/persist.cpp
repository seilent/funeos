#include "persist.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <iterator>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include "util.h"

namespace fd {

namespace {

dev_t fs_dev(const std::string& path)
{
    struct stat st;
    std::string p = path;
    do {
        p = dir_of(p);
        if (stat(p.c_str(), &st) == 0)
            return st.st_dev;
    } while (p != "/" && p != ".");
    return 0;
}

}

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

bool Persist::under(const std::string& path) const
{
    return !held_.empty() && path.compare(0, held_.size(), held_) == 0;
}

void Persist::hold(const std::string& prefix, HoldKind kind)
{
    std::lock_guard<std::mutex> l(mu_);
    held_ = prefix;
    holding_ = !prefix.empty();
    if (prefix.empty())
        return;
    gen_++;
    gone_ = kind == HoldKind::Gone;
    for (const Job& j : q_)
        if (under(j.path))
            fail(j);
    q_.erase(std::remove_if(q_.begin(), q_.end(), [this](const Job& j) { return under(j.path); }), q_.end());
    if (!under(busy_))
        ack_ = gen_.load();
}

uint64_t Persist::push(Job j)
{
    uint64_t seq;
    {
        std::lock_guard<std::mutex> l(mu_);
        seq = j.seq = next_++;
        if (under(j.path)) {
            fail(j);
            return seq;
        }
        for (Job& q : q_)
            if (!j.fn && !q.fn && q.path == j.path) {
                j.replaced = std::move(q.replaced);
                j.replaced.push_back(q.seq);
                q = std::move(j);
                return seq;
            }
        q_.push_back(std::move(j));
    }
    cv_.notify_all();
    return seq;
}

void Persist::fail(const Job& j)
{
    failed_.push_back(j.seq);
    failed_.insert(failed_.end(), j.replaced.begin(), j.replaced.end());
    if (failed_.size() > 64)
        failed_.erase(failed_.begin(), failed_.end() - 64);
}

uint64_t Persist::done_below()
{
    std::lock_guard<std::mutex> l(mu_);
    uint64_t low = busy_seq_ ? busy_seq_ : next_;
    for (const Job& j : q_)
        low = std::min(low, j.seq);
    return low;
}

std::vector<uint64_t> Persist::take_failed(const std::vector<uint64_t>& seqs)
{
    std::lock_guard<std::mutex> l(mu_);
    std::vector<uint64_t> out;
    auto mine = [&](uint64_t s) { return std::find(seqs.begin(), seqs.end(), s) != seqs.end(); };
    std::copy_if(failed_.begin(), failed_.end(), std::back_inserter(out), mine);
    failed_.erase(std::remove_if(failed_.begin(), failed_.end(), mine), failed_.end());
    return out;
}

void Persist::gate(int jobs)
{
    std::unique_lock<std::mutex> l(mu_);
    gate_ = jobs > 0 ? std::min(jobs, (int)q_.size()) : jobs;
    cv_.notify_all();
    if (jobs > 0)
        cv_.wait(l, [this] { return (gate_ == 0 || q_.empty()) && !busy_seq_; });
}

uint64_t Persist::write(const std::string& path, std::vector<uint8_t> data, const std::string& tmp)
{
    Job j;
    j.path = path;
    j.tmp = tmp;
    j.data = std::move(data);
    j.segs = {{j.data.data(), j.data.size()}};
    return push(std::move(j));
}

uint64_t Persist::write(const std::string& path, std::shared_ptr<const void> owner, std::vector<Segment> segs)
{
    Job j;
    j.path = path;
    j.owner = std::move(owner);
    j.segs = std::move(segs);
    return push(std::move(j));
}

uint64_t Persist::remove(const std::string& path, const std::string& keep)
{
    Job j;
    j.path = path;
    j.keep = keep;
    j.unlink = true;
    return push(std::move(j));
}

uint64_t Persist::call(std::function<void()> fn)
{
    Job j;
    j.fn = std::move(fn);
    return push(std::move(j));
}

void Persist::run()
{
    tid_ = self_tid();
    lower_priority(5, false);
    std::unique_lock<std::mutex> l(mu_);
    for (;;) {
        cv_.wait(l, [this] { return quit_ || (!q_.empty() && gate_ != 0); });
        if (q_.empty() && quit_)
            break;
        if (gate_ > 0)
            gate_--;
        Job j = std::move(q_.front());
        q_.pop_front();
        busy_ = j.path;
        busy_seq_ = j.seq;
        l.unlock();
        struct stat st;
        bool ok = true;
        if (j.fn) {
            j.fn();
        } else if (j.unlink) {
            ok = stat(j.keep.c_str(), &st) == 0;
            if (ok && ::unlink(j.path.c_str()) == 0)
                fsync_dir(dir_of(j.path));
            else if (ok)
                ok = errno == ENOENT;
        } else {
            errno = 0;
            ok = mkdirs(dir_of(j.path)) && write_atomic(j.path, j.segs, j.tmp);
            int err = errno;
            if (ok && !rofs_.empty()) {
                rofs_.erase(std::remove(rofs_.begin(), rofs_.end(), fs_dev(j.path)), rofs_.end());
            } else if (!ok && err != EROFS) {
                fprintf(stderr, "funeos: persist %s failed\n", j.path.c_str());
            } else if (!ok) {
                dev_t dv = fs_dev(j.path);
                if (std::find(rofs_.begin(), rofs_.end(), dv) == rofs_.end()) {
                    fprintf(stderr, "funeos: persist %s failed, read only\n", j.path.c_str());
                    rofs_.push_back(dv);
                }
            }
        }
        l.lock();
        if (!ok || (gone_ && under(j.path)))
            fail(j);
        busy_.clear();
        busy_seq_ = 0;
        if (!held_.empty())
            ack_ = gen_.load();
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
