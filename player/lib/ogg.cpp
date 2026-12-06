#include "ogg.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <unistd.h>

#include "../audio/src/source.h"

namespace fd {

namespace {

constexpr uint64_t kTailScan = 128 * 1024;
constexpr int kOtherPages = 4096;
constexpr int kTailCrcFails = 64;

struct CrcTable {
    uint32_t t[256];
};

constexpr CrcTable make_crc()
{
    CrcTable r{};
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i << 24;
        for (int k = 0; k < 8; k++)
            c = c & 0x80000000u ? c << 1 ^ 0x04C11DB7u : c << 1;
        r.t[i] = c;
    }
    return r;
}

constexpr CrcTable kCrc = make_crc();

uint32_t le32(const uint8_t* p) { return (uint32_t)p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0]; }
uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p + 4) << 32 | le32(p); }

bool pread_all(int fd, uint64_t off, void* dst, size_t n, int* err = nullptr)
{
    uint8_t* p = (uint8_t*)dst;
    while (n > 0) {
        ssize_t r = pread(fd, p, n, (off_t)off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0 && err && !*err)
            *err = errno;
        if (r <= 0)
            return false;
        p += r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return true;
}

uint32_t page_crc(const uint8_t* head, size_t head_n, const uint8_t* body, size_t body_n)
{
    static const uint8_t zero[4] = {};
    uint32_t c = ogg_crc(head, 22);
    c = ogg_crc(zero, 4, c);
    c = ogg_crc(head + 26, head_n - 26, c);
    return ogg_crc(body, body_n, c);
}

}

uint32_t ogg_crc(const uint8_t* p, size_t n, uint32_t crc)
{
    for (size_t i = 0; i < n; i++)
        crc = crc << 8 ^ kCrc.t[(crc >> 24 ^ p[i]) & 0xFF];
    return crc;
}

bool OggPackets::get(uint64_t off, void* dst, size_t n) const
{
    if (off > size_ || n > size_ - off)
        return false;
    if (src_)
        return n == 0 || src_->pread(dst, (int64_t)n, (int64_t)off) == (int64_t)n;
    return pread_all(fd_, off, dst, n, err_);
}

bool OggPackets::fail()
{
    bad_ = true;
    end_ = true;
    rem_ = 0;
    return false;
}

bool OggPackets::load(uint64_t pos, bool first)
{
    for (int guard = 0; guard < kOtherPages; guard++) {
        if (stop_ && stop_->load()) {
            if (stopped_)
                *stopped_ = true;
            return fail();
        }
        if (!get(pos, head_, 27) || memcmp(head_, "OggS", 4) != 0 || head_[4] != 0)
            return fail();
        nseg_ = head_[26];
        if (!get(pos + 27, head_ + 27, (size_t)nseg_))
            return fail();
        body_len_ = 0;
        for (int i = 0; i < nseg_; i++)
            body_len_ += head_[27 + i];
        body_off_ = pos + 27 + (uint64_t)nseg_;
        if (body_len_ > size_ - body_off_)
            return fail();
        next_ = body_off_ + body_len_;
        loaded_ = false;
        seg_ = 0;
        pos_ = 0;
        uint32_t s = le32(head_ + 14);
        if (first) {
            if ((head_[5] & 3) != 2)
                return fail();
            serial_ = s;
            return true;
        }
        if (s == serial_)
            return true;
        pos = next_;
    }
    return fail();
}

bool OggPackets::body()
{
    if (loaded_)
        return true;
    buf_.resize(body_len_);
    if (body_len_ && !get(body_off_, buf_.data(), body_len_))
        return fail();
    if (page_crc(head_, 27 + (size_t)nseg_, buf_.data(), body_len_) != le32(head_ + 22))
        return fail();
    loaded_ = true;
    return true;
}

bool OggPackets::advance()
{
    if (head_[27 + seg_] < 255) {
        end_ = true;
        return false;
    }
    if (seg_ + 1 < nseg_) {
        seg_++;
        rem_ = head_[27 + seg_];
        return true;
    }
    do {
        if (!load(next_, false))
            return false;
        if (!(head_[5] & 1))
            return fail();
    } while (nseg_ == 0);
    rem_ = head_[27];
    return true;
}

bool OggPackets::open()
{
    if (!load(0, true))
        return false;
    while (nseg_ == 0)
        if (!load(next_, false))
            return false;
    rem_ = head_[27];
    end_ = false;
    taken_ = 0;
    return true;
}

size_t OggPackets::read(void* dst, size_t n)
{
    uint8_t* d = (uint8_t*)dst;
    size_t got = 0;
    while (got < n && !bad_) {
        if (rem_ == 0) {
            if (end_ || !advance())
                break;
            continue;
        }
        if (!body())
            break;
        size_t k = std::min<size_t>(rem_, n - got);
        if (k > kOggPacketCap - taken_) {
            fail();
            break;
        }
        memcpy(d + got, buf_.data() + pos_, k);
        pos_ += (uint32_t)k;
        rem_ -= (uint32_t)k;
        got += k;
        taken_ += k;
    }
    return got;
}

bool OggPackets::skip(uint64_t n)
{
    while (n > 0 && !bad_) {
        if (rem_ == 0) {
            if (end_ || !advance())
                return false;
            continue;
        }
        uint32_t k = (uint32_t)std::min<uint64_t>(rem_, n);
        if (k > kOggPacketCap - taken_)
            return fail();
        pos_ += k;
        rem_ -= k;
        n -= k;
        taken_ += k;
    }
    return n == 0;
}

bool OggPackets::next()
{
    while (!bad_) {
        if (rem_) {
            if (rem_ > kOggPacketCap - taken_)
                return fail();
            pos_ += rem_;
            taken_ += rem_;
            rem_ = 0;
        }
        if (end_ || !advance())
            break;
    }
    if (bad_)
        return false;
    end_ = false;
    taken_ = 0;
    if (seg_ + 1 < nseg_) {
        seg_++;
    } else {
        do {
            if (!load(next_, false))
                return false;
        } while (nseg_ == 0);
        if (head_[5] & 1)
            return fail();
    }
    rem_ = head_[27 + seg_];
    return true;
}

uint64_t OggPackets::tell()
{
    while (rem_ == 0 && !end_ && !bad_ && advance()) {
    }
    return rem_ ? body_off_ + pos_ : 0;
}

bool ogg_last_granule(int fd, uint64_t size, uint32_t serial, uint64_t& granule, int* err)
{
    size_t n = (size_t)std::min(size, kTailScan);
    if (n < 27)
        return false;
    std::vector<uint8_t> b(n);
    if (!pread_all(fd, size - n, b.data(), n, err))
        return false;
    int fails = 0;
    for (size_t i = n - 27 + 1; i-- > 0 && fails < kTailCrcFails;) {
        const uint8_t* p = b.data() + i;
        if (memcmp(p, "OggS", 4) != 0 || p[4] != 0)
            continue;
        size_t nseg = p[26];
        if (i + 27 + nseg > n)
            continue;
        size_t body = 0;
        for (size_t k = 0; k < nseg; k++)
            body += p[27 + k];
        if (i + 27 + nseg + body > n || le32(p + 14) != serial)
            continue;
        if (page_crc(p, 27 + nseg, p + 27 + nseg, body) != le32(p + 22)) {
            fails++;
            continue;
        }
        uint64_t g = le64(p + 6);
        if (g == ~0ull)
            continue;
        granule = g;
        return true;
    }
    return false;
}

}
