#include "uptdata.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "inflate.h"

namespace fd {

namespace {

constexpr uint64_t kPieceMost = kUptPiece + (kUptPiece >> 12) + (kUptPiece >> 14) + (kUptPiece >> 25) + 13;

size_t room_of(uint64_t full, size_t k)
{
    return (size_t)std::min<uint64_t>(kUptPiece, full - k * kUptPiece);
}

}

bool UptData::open(const UptEntry& e, Read read)
{
    read_ = std::move(read);
    off_ = e.off;
    full_ = part_ = 0;
    ends_.clear();
    held_k_ = SIZE_MAX;
    const uint64_t all = e.from + e.full + e.rest;
    if (e.from > all || e.full > all - e.from)
        return false;
    std::vector<uint64_t> ends;
    in_.resize((size_t)e.pieces * 4);
    if (e.pieces && !read_(off_, in_.data(), in_.size()))
        return false;
    uint64_t end = in_.size();
    for (size_t i = 0; i < in_.size(); i += 4) {
        const uint8_t* t = in_.data() + i;
        uint32_t n = (uint32_t)t[0] | (uint32_t)t[1] << 8 | (uint32_t)t[2] << 16 | (uint32_t)t[3] << 24;
        if (n == 0 || n > kPieceMost)
            return false;
        end += n;
        ends.push_back(end);
    }
    if (e.pieces && end != e.size)
        return false;
    ends_ = std::move(ends);
    full_ = all;
    from_ = e.from;
    part_ = e.full;
    return true;
}

bool UptData::piece(size_t k, uint8_t* p)
{
    uint64_t from = k ? ends_[k - 1] : ends_.size() * 4;
    in_.resize((size_t)(ends_[k] - from));
    return read_(off_ + from, in_.data(), in_.size()) && inflate_exact(in_.data(), in_.size(), p, room_of(full_, k));
}

bool UptData::get(uint64_t at, uint8_t* p, size_t n)
{
    if (at > part_ || n > part_ - at)
        return false;
    at += from_;
    if (ends_.empty())
        return n == 0 || read_(off_ + at, p, n);
    while (n) {
        size_t k = (size_t)(at / kUptPiece), in = (size_t)(at % kUptPiece), room = room_of(full_, k);
        size_t take = std::min(n, room - in);
        if (take == room && k != held_k_) {
            if (!piece(k, p))
                return false;
        } else {
            if (k != held_k_) {
                held_k_ = SIZE_MAX;
                held_.resize(room);
                if (!piece(k, held_.data()))
                    return false;
                held_k_ = k;
            }
            memcpy(p, held_.data() + in, take);
        }
        p += take;
        at += take;
        n -= take;
    }
    return true;
}

}
