#include "persist.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <iterator>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include "util.h"

namespace fd {

namespace {

constexpr int kNameTries = 999;
constexpr size_t kMadeKept = 64;

std::string numbered(const std::string& base, int n) { return n > 1 ? base + " " + std::to_string(n) : base; }

bool same_file(const std::string& path, const std::vector<uint8_t>& data)
{
    std::vector<uint8_t> have;
    return read_file(path, have, data.size()) && have == data;
}

bool create_file(const std::string& path, const std::vector<uint8_t>& data, int& err)
{
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) {
        err = errno;
        return false;
    }
    size_t at = 0;
    err = 0;
    while (!err && at < data.size()) {
        ssize_t n = ::write(fd, data.data() + at, data.size() - at);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            err = n < 0 ? errno : EIO;
        else
            at += (size_t)n;
    }
    if (!err && fsync(fd) != 0)
        err = errno;
    if (::close(fd) != 0 && !err)
        err = errno;
    if (err)
        ::unlink(path.c_str());
    return !err;
}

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
            if (!j.fn && !q.fn && !j.made && !q.made && q.path == j.path) {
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
    if (j.made) {
        made_.push_back({j.seq, "", EBUSY});
        if (made_.size() > kMadeKept)
            made_.erase(made_.begin(), made_.end() - kMadeKept);
        return;
    }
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

std::vector<PersistMade> Persist::take_made(const std::vector<uint64_t>& seqs)
{
    std::lock_guard<std::mutex> l(mu_);
    std::vector<PersistMade> out;
    auto mine = [&](const PersistMade& m) { return std::find(seqs.begin(), seqs.end(), m.seq) != seqs.end(); };
    std::copy_if(made_.begin(), made_.end(), std::back_inserter(out), mine);
    made_.erase(std::remove_if(made_.begin(), made_.end(), mine), made_.end());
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

uint64_t Persist::write_new(const std::string& dir, const std::string& base, const std::string& ext,
                           std::vector<uint8_t> data)
{
    Job j;
    j.path = dir + "/" + base + ext;
    j.dir = dir;
    j.base = base;
    j.ext = ext;
    j.made = true;
    j.data = std::move(data);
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
        PersistMade made{j.seq, "", 0};
        if (j.fn) {
            j.fn();
        } else if (j.made) {
            if (int e = fail_made_.load())
                made.err = e;
            else
                made.name = write_new_file(j.dir, j.base, j.ext, j.data, made.err);
            if (made.name.empty() && !made.err)
                made.err = EIO;
            if (made.err)
                fprintf(stderr, "funeos: persist %s failed: %s\n", j.path.c_str(), strerror(made.err));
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
        if (j.made) {
            if (gone_ && under(j.path)) {
                made.name.clear();
                made.err = EBUSY;
            }
            made_.push_back(made);
            if (made_.size() > kMadeKept)
                made_.erase(made_.begin(), made_.end() - kMadeKept);
        } else if (!ok || (gone_ && under(j.path))) {
            fail(j);
        }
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

std::string write_new_file(const std::string& dir, const std::string& base, const std::string& ext,
                           const std::vector<uint8_t>& data, int& err)
{
    errno = 0;
    if (!mkdirs(dir)) {
        err = errno ? errno : EIO;
        return "";
    }
    for (int n = 1; n <= kNameTries; n++) {
        std::string name = numbered(base, n) + ext, path = dir + "/" + name;
        struct stat st;
        if (lstat(path.c_str(), &st) == 0) {
            if (S_ISREG(st.st_mode) && (size_t)st.st_size == data.size() && same_file(path, data)) {
                err = 0;
                return name;
            }
            continue;
        }
        if (create_file(path, data, err)) {
            fsync_dir(dir);
            return name;
        }
        if (err != EEXIST)
            return "";
    }
    err = EEXIST;
    return "";
}

}
