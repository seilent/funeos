#include "source.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../../core/plat.h"
#include "prefetch.h"

namespace fa {

namespace {

struct Streams {
    std::mutex mu;
    std::vector<std::pair<std::string, SourceOpener>> list;
    std::vector<std::string> held, gone;
};

void mark(std::vector<std::string>& v, const std::string& prefix, bool on)
{
    v.erase(std::remove(v.begin(), v.end(), prefix), v.end());
    if (on)
        v.push_back(prefix);
}

Streams& streams()
{
    static Streams* s = new Streams;
    return *s;
}

bool has_prefix(const std::string& path, const std::string& prefix)
{
    return path.size() > prefix.size() && !path.compare(0, prefix.size(), prefix);
}

}

void register_stream(const std::string& prefix, SourceOpener opener)
{
    Streams& st = streams();
    std::lock_guard<std::mutex> g(st.mu);
    for (auto& e : st.list)
        if (e.first == prefix) {
            e.second = std::move(opener);
            return;
        }
    st.list.emplace_back(prefix, std::move(opener));
}

void unregister_stream(const std::string& prefix)
{
    Streams& st = streams();
    std::lock_guard<std::mutex> g(st.mu);
    for (size_t i = 0; i < st.list.size(); i++)
        if (st.list[i].first == prefix) {
            st.list.erase(st.list.begin() + long(i));
            break;
        }
    mark(st.held, prefix, false);
    mark(st.gone, prefix, false);
}

void hold_stream(const std::string& prefix, bool on)
{
    Streams& st = streams();
    std::lock_guard<std::mutex> g(st.mu);
    mark(st.held, prefix, on);
}

void gone_stream(const std::string& prefix, bool on)
{
    Streams& st = streams();
    std::lock_guard<std::mutex> g(st.mu);
    mark(st.gone, prefix, on);
}

bool stream_held(const std::string& path)
{
    Streams& st = streams();
    std::lock_guard<std::mutex> g(st.mu);
    for (const std::string& p : st.held)
        if (has_prefix(path, p))
            return true;
    return false;
}

bool stream_gone(const std::string& path)
{
    Streams& st = streams();
    std::lock_guard<std::mutex> g(st.mu);
    for (const std::string& p : st.gone)
        if (path == p || (p.back() == ':' && has_prefix(path, p)))
            return true;
    return false;
}

bool stream_claimed(const std::string& path)
{
    Streams& st = streams();
    std::lock_guard<std::mutex> g(st.mu);
    for (const auto& e : st.list)
        if (has_prefix(path, e.first))
            return true;
    return false;
}

std::shared_ptr<StreamSource> open_stream(const std::string& path, StreamSource* replaces)
{
    Streams& st = streams();
    SourceOpener fn;
    {
        std::lock_guard<std::mutex> g(st.mu);
        for (const auto& e : st.list)
            if (has_prefix(path, e.first))
                fn = e.second;
    }
    return fn ? fn(path, replaces) : nullptr;
}

int64_t StreamSource::read(void* dst, int64_t n)
{
    int64_t got = pread(dst, n, pos_);
    if (got > 0)
        pos_ += got;
    return got;
}

bool StreamSource::seek(int64_t pos)
{
    if (pos < 0 || (size() >= 0 && pos > size()))
        return false;
    if (timed() && !in_window(pos))
        return false;
    pos_ = pos;
    return true;
}

int64_t StreamSource::pread(void* dst, int64_t n, int64_t off)
{
    if (aborted_ || off < 0 || n < 0)
        return -1;
    if (timed() && !in_window(off))
        return -1;
    int64_t sz = size();
    if (sz >= 0)
        n = std::max<int64_t>(0, std::min(n, sz - off));
    uint8_t* out = static_cast<uint8_t*>(dst);
    int64_t done = 0;
    while (done < n) {
        int64_t got = copy_at(out + done, n - done, off + done);
        if (got > 0) {
            done += got;
            continue;
        }
        Ready r = ready_at(off + done, n - done);
        if (r == Ready::End)
            break;
        if (r == Ready::Failed)
            return done ? done : -1;
        if (r == Ready::Moved || r == Ready::Changed) {
            aborted_ = true;
            return -1;
        }
        if (r == Ready::Yes)
            continue;
        if (!waiter_ || !waiter_->wait(*this, off + done, n - done)) {
            aborted_ = true;
            return -1;
        }
    }
    return done;
}

static int64_t awake_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return int64_t(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

ssize_t music_pread(int fd, void* dst, size_t n, off_t off)
{
    int64_t from = awake_ms();
    ssize_t r = ::pread(fd, dst, n, off);
    int e = errno;
    int64_t took = awake_ms() - from;
    if (took >= slow_read_ms.load(std::memory_order_relaxed))
        fprintf(stderr, "funeos: a music read of %zu bytes took %lld ms%s%s\n", n, (long long)took,
                r < 0 ? ", failed: " : "", r < 0 ? strerror(e) : "");
    errno = e;
    return r;
}

static constexpr uint32_t kDryChunk = 128 << 10;
static constexpr int64_t kAskStep = 128 << 10, kAskMax = 512 << 10;

std::atomic<int> ReadAhead::inject_fail{0};
std::atomic<int> ReadAhead::inject_eio_at{-1};

static ssize_t file_pread(int fd, void* dst, size_t n, int64_t off)
{
    int at = ReadAhead::inject_eio_at.load();
    if (at >= 0 && off + int64_t(n) > at) {
        ReadAhead::inject_eio_at = 0;
        errno = EIO;
        return -1;
    }
    return music_pread(fd, dst, n, off);
}

ReadAhead::ReadAhead(uint32_t capacity, uint32_t chunk) : cap_(capacity), chunk_(chunk), stream_(this)
{
    int n = inject_fail.load();
    while (n > 0 && !inject_fail.compare_exchange_weak(n, n - 1)) {
    }
    buf_ = n == 1 ? nullptr : static_cast<uint8_t*>(malloc(cap_));
}

ReadAhead::~ReadAhead()
{
    close_all();
    free(buf_);
}

void ReadAhead::close_slot(Slot& s)
{
    if (s.fd >= 0)
        close(s.fd);
    s = Slot{};
}

Source* ReadAhead::current()
{
    if (slot_[0].kind == Slot::Kind::Stream)
        return slot_[0].stream.get();
    return &stream_;
}

void ReadAhead::close_next()
{
    close_slot(slot_[1]);
    if constexpr (fd::board::kMem.prefetch > 0)
        prefetch::closed(this, 1);
}

void ReadAhead::close_all()
{
    close_slot(slot_[0]);
    close_slot(slot_[1]);
    if constexpr (fd::board::kMem.prefetch > 0) {
        prefetch::closed(this, 0);
        prefetch::closed(this, 1);
    }
}

void ReadAhead::trim()
{
    close_all();
    uintptr_t page = uintptr_t(sysconf(_SC_PAGESIZE)), lo = uintptr_t(buf_);
    uintptr_t a = (lo + page - 1) & ~(page - 1), b = (lo + cap_) & ~(page - 1);
    if (buf_ && b > a)
        madvise(reinterpret_cast<void*>(a), b - a, MADV_DONTNEED);
}

static int open_file(const std::string& path, int64_t& size, int64_t& mtime)
{
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }
    size = st.st_size;
    mtime = st.st_mtim.tv_sec;
    return fd;
}

bool ReadAhead::current_id(int64_t& size, int64_t& mtime) const
{
    const Slot& s = slot_[0];
    if (s.kind != Slot::Kind::File)
        return false;
    size = s.bytes;
    mtime = s.mtime;
    return true;
}

bool ReadAhead::open_current(const std::string& path, bool carry)
{
    Slot& s = slot_[0];
    if (s.kind == Slot::Kind::Stream && s.path == path && s.stream && !s.stream->timed() &&
        !s.stream->endless() &&
        s.stream->ready_at(0, 1) != Ready::Changed && !s.stream->failed()) {
        close_slot(slot_[1]);
        s.stream->clear_abort();
        s.stream->seek(0);
        return true;
    }
    std::shared_ptr<StreamSource> was = carry && s.kind == Slot::Kind::Stream && s.path == path ? s.stream : nullptr;
    close_all();
    if (stream_claimed(path)) {
        s.stream = open_stream(path, was.get());
        was.reset();
        if (!s.stream)
            return false;
        s.kind = Slot::Kind::Stream;
        s.path = path;
        s.stream->set_role(StreamRole::Current);
        return true;
    }
    s.fd = open_file(path, s.size, s.mtime);
    if (s.fd < 0)
        return false;
    s.bytes = s.size;
    s.kind = Slot::Kind::File;
    s.path = path;
    s.started = true;
    if constexpr (fd::board::kMem.prefetch > 0)
        prefetch::opened(this, 0, path);
    return true;
}

void ReadAhead::adopt_current(const std::string& path, std::shared_ptr<StreamSource> st)
{
    close_all();
    Slot& s = slot_[0];
    s.kind = Slot::Kind::Stream;
    s.path = path;
    s.stream = std::move(st);
    if (s.stream) {
        s.stream->clear_abort();
        s.stream->set_role(StreamRole::Current);
    }
}

bool ReadAhead::open_next(const std::string& path)
{
    close_slot(slot_[1]);
    if constexpr (fd::board::kMem.prefetch > 0)
        prefetch::closed(this, 1);
    if (stream_claimed(path))
        return false;
    Slot& s = slot_[1];
    s.fd = open_file(path, s.size, s.mtime);
    if (s.fd < 0)
        return false;
    s.bytes = s.size;
    s.kind = Slot::Kind::File;
    s.path = path;
    if constexpr (fd::board::kMem.prefetch > 0)
        prefetch::opened(this, 1, path);
    return true;
}

bool ReadAhead::rotate()
{
    close_slot(slot_[0]);
    slot_[0] = std::move(slot_[1]);
    slot_[1] = Slot{};
    if constexpr (fd::board::kMem.prefetch > 0)
        prefetch::rotated(this);
    Slot& s = slot_[0];
    if (s.kind == Slot::Kind::None)
        return false;
    if (s.kind == Slot::Kind::Stream)
        return true;
    if (!s.started) {
        s.started = true;
        s.ring_lo = 0;
        s.file_lo = s.file_hi = 0;
    }
    return true;
}

uint64_t ReadAhead::end_abs() const
{
    const Slot& a = slot_[0];
    const Slot& b = slot_[1];
    if (b.fd >= 0 && b.started)
        return b.ring_lo + uint64_t(b.file_hi - b.file_lo);
    return a.ring_lo + uint64_t(a.file_hi - a.file_lo);
}

void ReadAhead::reclaim()
{
    Slot& a = slot_[0];
    int64_t keep = std::min(std::max(a.hold >= 0 ? std::min(a.hold, a.pos) : a.pos, a.file_lo), a.file_hi);
    int64_t d = keep - a.file_lo;
    if (d > 0) {
        a.file_lo += d;
        a.ring_lo += uint64_t(d);
    }
}

bool ReadAhead::fill_dry()
{
    Slot& a = slot_[0];
    return fill(a, a.ring_lo + uint64_t(a.file_hi - a.file_lo), std::min(chunk_, kDryChunk));
}

bool ReadAhead::fill(Slot& s, uint64_t at, uint32_t chunk)
{
    uint64_t used = at - slot_[0].ring_lo;
    if (used >= cap_)
        return false;
    uint64_t free_b = cap_ - used;
    uint64_t off = at % cap_;
    uint64_t n = std::min<uint64_t>({chunk, free_b, cap_ - off, uint64_t(s.size - s.file_hi)});
    if (n == 0)
        return false;
    ssize_t r;
    do {
        r = file_pread(s.fd, buf_ + off, size_t(n), s.file_hi);
    } while (r < 0 && errno == EINTR);
    if (r <= 0) {
        s.failed = s.failed || r < 0;
        s.size = s.file_hi;
        return false;
    }
    s.file_hi += r;
    bytes_read_ += uint64_t(r);
    reads_++;
    if constexpr (fd::board::kMem.prefetch > 0)
        prefetch::reading(this, &s == &slot_[1] ? 1 : 0, s.file_hi);
    return true;
}

void ReadAhead::ask_ahead()
{
    int64_t left = cap_, room = kAskMax, from = awake_ms();
    for (Slot& s : slot_) {
        if (s.fd < 0)
            break;
        int64_t end = std::min(s.size, s.file_hi + left);
        int64_t at = s.asked >= s.file_hi && s.asked <= end ? s.asked : s.file_hi;
        while (at < end && room > 0) {
            int64_t n = std::min({kAskStep, end - at, room});
            fd::plat::read_ahead(s.fd, at, size_t(n));
            at += n;
            room -= n;
        }
        s.asked = at;
        left -= end - s.file_hi;
    }
    int64_t took = awake_ms() - from;
    if (took >= slow_read_ms.load(std::memory_order_relaxed))
        fprintf(stderr, "funeos: asking for music data took %lld ms\n", (long long)took);
}

bool ReadAhead::pump(bool deep)
{
    Slot& a = slot_[0];
    if (a.kind == Slot::Kind::None)
        return false;
    reclaim();
    if (end_abs() - a.ring_lo + chunk_ > cap_)
        return false;
    if (deep)
        ask_ahead();
    if (a.kind == Slot::Kind::File && a.file_hi < a.size)
        return fill(a, end_abs(), chunk_);
    Slot& b = slot_[1];
    if (b.fd < 0)
        return false;
    if (!b.started) {
        b.started = true;
        b.ring_lo = a.ring_lo + uint64_t(a.file_hi - a.file_lo);
        b.file_lo = b.file_hi = 0;
    }
    if (b.file_hi < b.size)
        return fill(b, end_abs(), chunk_);
    return false;
}

void ReadAhead::reset_at(int64_t pos)
{
    Slot& a = slot_[0];
    a.ring_lo = 0;
    a.file_lo = a.file_hi = a.asked = pos;
    Slot& b = slot_[1];
    if (b.fd >= 0) {
        b.started = false;
        b.file_lo = b.file_hi = 0;
    }
}

int64_t ReadAhead::Stream::read(void* dst, int64_t n)
{
    Slot& a = ra_->slot_[0];
    a.hold = -1;
    if (a.fd < 0)
        return -1;
    uint8_t* out = static_cast<uint8_t*>(dst);
    int64_t done = 0;
    while (done < n && a.pos < a.size) {
        if (a.pos >= a.file_lo && a.pos < a.file_hi) {
            int64_t avail = std::min(a.file_hi - a.pos, n - done);
            uint64_t abs = a.ring_lo + uint64_t(a.pos - a.file_lo);
            uint64_t off = abs % ra_->cap_;
            int64_t first = std::min<int64_t>(avail, int64_t(ra_->cap_ - off));
            memcpy(out + done, ra_->buf_ + off, size_t(first));
            if (first < avail)
                memcpy(out + done + first, ra_->buf_, size_t(avail - first));
            done += avail;
            a.pos += avail;
            continue;
        }
        if (a.pos != a.file_hi || a.pos < a.file_lo)
            ra_->reset_at(a.pos);
        ra_->reclaim();
        if (!ra_->fill_dry())
            break;
    }
    return done == 0 && n > 0 && a.failed ? -1 : done;
}

bool ReadAhead::Stream::seek(int64_t pos)
{
    Slot& a = ra_->slot_[0];
    if (a.fd < 0 || pos < 0 || pos > a.size)
        return false;
    a.hold = -1;
    a.pos = pos;
    return true;
}

const uint8_t* ReadAhead::Stream::borrow(int64_t n)
{
    Slot& a = ra_->slot_[0];
    if (a.fd < 0 || n <= 0 || n > int64_t(ra_->cap_) || a.pos + n > a.size)
        return nullptr;
    while (a.pos < a.file_lo || a.pos + n > a.file_hi) {
        if (a.pos < a.file_lo || a.pos > a.file_hi) {
            if (a.hold >= 0)
                return nullptr;
            ra_->reset_at(a.pos);
        }
        ra_->reclaim();
        if (!ra_->fill_dry())
            return nullptr;
    }
    uint64_t off = (a.ring_lo + uint64_t(a.pos - a.file_lo)) % ra_->cap_;
    if (off + uint64_t(n) > ra_->cap_)
        return nullptr;
    a.hold = a.pos;
    a.pos += n;
    return ra_->buf_ + off;
}

int64_t ReadAhead::Stream::tell() const
{
    return ra_->slot_[0].pos;
}

int64_t ReadAhead::Stream::size() const
{
    return ra_->slot_[0].size;
}

int64_t ReadAhead::Stream::pread(void* dst, int64_t n, int64_t off)
{
    const Slot& a = ra_->slot_[0];
    if (a.fd < 0)
        return -1;
    int64_t done = 0;
    while (done < n) {
        ssize_t r = file_pread(a.fd, static_cast<uint8_t*>(dst) + done, size_t(n - done), off + done);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            return done ? done : -1;
        if (r == 0)
            break;
        done += r;
    }
    return done;
}

}
