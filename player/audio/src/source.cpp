#include "source.h"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <new>
#include <sys/stat.h>
#include <unistd.h>

namespace fa {

std::atomic<int> ReadAhead::inject_fail{0};

ReadAhead::ReadAhead(uint32_t capacity, uint32_t chunk) : cap_(capacity), chunk_(chunk), stream_(this)
{
    int fail = inject_fail.exchange(0);
    if (fail == 2)
        throw std::bad_alloc();
    buf_ = fail ? nullptr : static_cast<uint8_t*>(malloc(cap_));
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

void ReadAhead::close_all()
{
    close_slot(slot_[0]);
    close_slot(slot_[1]);
}

static int open_file(const std::string& path, int64_t& size)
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
    return fd;
}

bool ReadAhead::open_current(const std::string& path)
{
    close_all();
    Slot& s = slot_[0];
    s.fd = open_file(path, s.size);
    if (s.fd < 0)
        return false;
    s.started = true;
    return true;
}

bool ReadAhead::open_next(const std::string& path)
{
    close_slot(slot_[1]);
    Slot& s = slot_[1];
    s.fd = open_file(path, s.size);
    return s.fd >= 0;
}

bool ReadAhead::rotate()
{
    close_slot(slot_[0]);
    slot_[0] = slot_[1];
    slot_[1] = Slot{};
    Slot& s = slot_[0];
    if (s.fd < 0)
        return false;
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
    int64_t keep = std::min(std::max(a.pos, a.file_lo), a.file_hi);
    int64_t d = keep - a.file_lo;
    if (d > 0) {
        a.file_lo += d;
        a.ring_lo += uint64_t(d);
    }
}

bool ReadAhead::fill(Slot& s, uint64_t at)
{
    uint64_t used = at - slot_[0].ring_lo;
    if (used >= cap_)
        return false;
    uint64_t free_b = cap_ - used;
    uint64_t off = at % cap_;
    uint64_t n = std::min<uint64_t>({chunk_, free_b, cap_ - off, uint64_t(s.size - s.file_hi)});
    if (n == 0)
        return false;
    ssize_t r;
    do {
        r = ::pread(s.fd, buf_ + off, size_t(n), s.file_hi);
    } while (r < 0 && errno == EINTR);
    if (r <= 0) {
        s.size = s.file_hi;
        return false;
    }
    s.file_hi += r;
    bytes_read_ += uint64_t(r);
    reads_++;
    return true;
}

bool ReadAhead::pump()
{
    Slot& a = slot_[0];
    if (a.fd < 0)
        return false;
    reclaim();
    if (end_abs() - a.ring_lo + chunk_ > cap_)
        return false;
    if (a.file_hi < a.size)
        return fill(a, end_abs());
    Slot& b = slot_[1];
    if (b.fd < 0)
        return false;
    if (!b.started) {
        b.started = true;
        b.ring_lo = a.ring_lo + uint64_t(a.file_hi - a.file_lo);
        b.file_lo = b.file_hi = 0;
    }
    if (b.file_hi < b.size)
        return fill(b, end_abs());
    return false;
}

void ReadAhead::reset_at(int64_t pos)
{
    Slot& a = slot_[0];
    a.ring_lo = 0;
    a.file_lo = a.file_hi = pos;
    Slot& b = slot_[1];
    if (b.fd >= 0) {
        b.started = false;
        b.file_lo = b.file_hi = 0;
    }
}

int64_t ReadAhead::Stream::read(void* dst, int64_t n)
{
    Slot& a = ra_->slot_[0];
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
        if (!ra_->fill(a, a.ring_lo + uint64_t(a.file_hi - a.file_lo)))
            break;
    }
    return done;
}

bool ReadAhead::Stream::seek(int64_t pos)
{
    Slot& a = ra_->slot_[0];
    if (a.fd < 0 || pos < 0 || pos > a.size)
        return false;
    a.pos = pos;
    return true;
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
        ssize_t r = ::pread(a.fd, static_cast<uint8_t*>(dst) + done, size_t(n - done), off + done);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        done += r;
    }
    return done;
}

}
