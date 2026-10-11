#include "library.h"

#include <cstdio>
#include <sys/eventfd.h>
#include <unistd.h>

#include "util.h"

namespace fd {

namespace {

void signal_fd(int fd)
{
    uint64_t one = 1;
    ssize_t r = write(fd, &one, sizeof one);
    (void)r;
}

}

Library::~Library() { stop(); }

bool Library::start(const ScanOptions& o, Persist* persist, bool scan_now)
{
    o_ = o;
    o_.cancel = &cancel_;
    persist_ = persist;
    efd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd_ < 0)
        return false;
    want_ = scan_now;
    th_ = std::thread([this] { run(); });
    return true;
}

void Library::stop()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
        cancel_ = true;
    }
    cv_.notify_all();
    if (th_.joinable())
        th_.join();
    if (efd_ >= 0) {
        ::close(efd_);
        efd_ = -1;
    }
}

void Library::rescan()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        want_ = true;
    }
    cv_.notify_all();
}

void Library::hold(bool on)
{
    std::unique_lock<std::mutex> l(mu_);
    held_ = on;
    cancel_ = on;
    cv_.notify_all();
    if (on)
        cv_.wait(l, [this] { return !scanning_.load(); });
}

std::shared_ptr<const Snapshot> Library::take()
{
    uint64_t v;
    if (efd_ >= 0) {
        ssize_t r = read(efd_, &v, sizeof v);
        (void)r;
    }
    std::lock_guard<std::mutex> l(mu_);
    std::shared_ptr<const Snapshot> s;
    s.swap(ready_);
    return s;
}

ScanStats Library::last() const
{
    std::lock_guard<std::mutex> l(mu_);
    return last_;
}

void Library::run()
{
    lower_priority(19, true);
    std::string err;
    std::shared_ptr<const Snapshot> cur = Snapshot::load(o_.data_dir, &err);
    if (cur) {
        fprintf(stderr, "funeos: library %u tracks from %s\n", cur->tracks(), o_.data_dir.c_str());
        std::lock_guard<std::mutex> l(mu_);
        ready_ = cur;
    } else {
        fprintf(stderr, "funeos: library.bin %s, scanning from scratch\n", err.c_str());
    }
    if (cur)
        signal_fd(efd_);
    for (;;) {
        {
            std::unique_lock<std::mutex> l(mu_);
            cv_.wait(l, [this] { return quit_ || (want_ && !held_); });
            if (quit_)
                return;
            want_ = false;
            scanning_ = true;
        }
        found_ = 0;
        ScanStats st;
        std::shared_ptr<const Snapshot> next = scan_library(o_, cur, persist_, &found_, st);
        fprintf(stderr, "funeos: scan %s: %u tracks, %u parsed, %u reused, %u removed in %lld ms, peak anon %ld kB%s%s\n",
                st.status != ScanStatus::Done ? (st.status == ScanStatus::CardOut ? "card out" : "failed")
                : st.unchanged                ? "unchanged"
                                              : "done",
                st.tracks, st.parsed, st.reused, st.removed, (long long)st.ms, st.peak_anon_kb,
                st.error.empty() ? "" : ", ", st.error.c_str());
        bool fresh = next && next != cur;
        {
            std::lock_guard<std::mutex> l(mu_);
            last_ = st;
            if (fresh)
                ready_ = next;
            if (st.error == "cancelled")
                want_ = true;
            scanning_ = false;
        }
        cv_.notify_all();
        if (fresh) {
            cur = next;
            signal_fd(efd_);
        }
    }
}

}
