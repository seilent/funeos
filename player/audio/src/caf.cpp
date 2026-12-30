#include "caf.h"
#include <algorithm>
#include <cstring>
#include "mp4.h"

namespace fa {

namespace {

constexpr int kMaxChunks = 1024;
constexpr uint64_t kMaxCookie = 64u << 10;

uint32_t be32(const uint8_t* p)
{
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

uint64_t be64(const uint8_t* p)
{
    return uint64_t(be32(p)) << 32 | be32(p + 4);
}

class Varints {
public:
    Varints(Source* src, uint64_t pos, uint64_t end) : src_(src), pos_(pos), end_(end) {}

    bool next(uint64_t& v)
    {
        v = 0;
        for (int i = 0; i < 8; i++) {
            if (at_ == have_ && !fill())
                return false;
            uint8_t b = buf_[at_++];
            v = v << 7 | (b & 0x7f);
            if (!(b & 0x80))
                return true;
        }
        return false;
    }

private:
    bool fill()
    {
        if (pos_ >= end_)
            return false;
        uint32_t n = uint32_t(std::min<uint64_t>(sizeof buf_, end_ - pos_));
        if (src_->pread(buf_, n, int64_t(pos_)) != int64_t(n))
            return false;
        pos_ += n;
        have_ = n;
        at_ = 0;
        return true;
    }

    Source* src_;
    uint64_t pos_, end_;
    uint8_t buf_[4096];
    uint32_t have_ = 0, at_ = 0;
};

bool desc(const uint8_t* d, CafInfo& info, std::string& err)
{
    uint64_t bits = be64(d);
    double rate;
    memcpy(&rate, &bits, sizeof rate);
    info.format = be32(d + 8);
    info.flags = be32(d + 12);
    info.bytes_per_packet = be32(d + 16);
    info.frames_per_packet = be32(d + 20);
    info.channels = be32(d + 24);
    info.bits = be32(d + 28);
    if (!(rate >= 1 && rate <= 1e7)) {
        err = "bad caf sample rate";
        return false;
    }
    info.rate = uint32_t(rate + 0.5);
    if (info.channels < 1 || info.channels > 8) {
        err = "bad caf channel count";
        return false;
    }
    if (info.format == fourcc("lpcm")) {
        uint32_t container = info.bytes_per_packet / info.channels;
        bool real = info.flags & 1, fits = real ? (container == 4 || container == 8) && info.bits == container * 8
                                                : container >= 2 && container <= 4 && info.bits > (container - 1) * 8 &&
                                                      info.bits <= container * 8;
        if (info.frames_per_packet != 1 || info.bytes_per_packet != container * info.channels || !fits) {
            err = "caf pcm layout unsupported";
            return false;
        }
        return true;
    }
    if (info.format == fourcc("alac")) {
        if (info.bytes_per_packet != 0 || info.frames_per_packet < 1 || info.frames_per_packet > 65536) {
            err = "caf alac layout unsupported";
            return false;
        }
        return true;
    }
    err = "unsupported caf codec";
    return false;
}

bool packets(Source* src, uint64_t pos, uint64_t len, uint64_t data, CafInfo& info, std::string& err)
{
    uint8_t h[24];
    if (len < 24 || src->pread(h, 24, int64_t(pos)) != 24) {
        err = "bad packet table";
        return false;
    }
    int64_t count = int64_t(be64(h)), valid = int64_t(be64(h + 8));
    int32_t priming = int32_t(be32(h + 16)), remainder = int32_t(be32(h + 20));
    uint64_t cap = std::min<uint64_t>({data, kCafMaxPackets, len - 24});
    if (count < 1 || uint64_t(count) > cap || valid < 0 || priming < 0 || remainder < 0 ||
        uint64_t(valid) + uint32_t(priming) > uint64_t(count) * info.frames_per_packet) {
        err = "bad packet table";
        return false;
    }
    info.sizes.reserve(size_t(count));
    info.index.reserve(size_t(count) / kCafIndexStep + 1);
    Varints r(src, pos + 24, pos + len);
    uint64_t off = 0;
    for (int64_t i = 0; i < count; i++) {
        if (i % kCafIndexStep == 0)
            info.index.push_back(off);
        uint64_t v;
        if (!r.next(v)) {
            err = "short packet table";
            return false;
        }
        if (v == 0 || v > kCafMaxPacket) {
            err = "bad packet size";
            return false;
        }
        off += v;
        if (off > data) {
            err = "packet table past data";
            return false;
        }
        info.sizes.push_back(uint32_t(v));
    }
    info.pakt = true;
    info.valid_frames = uint64_t(valid);
    info.priming = uint32_t(priming);
    info.remainder = uint32_t(remainder);
    return true;
}

}

bool caf_parse(Source* src, CafInfo& info, std::string& err)
{
    info = CafInfo{};
    int64_t fsize = src->size();
    uint8_t h[12];
    if (fsize < 8 || src->pread(h, 8, 0) != 8 || memcmp(h, "caff", 4) != 0 || h[4] != 0 || h[5] != 1) {
        err = "not caf version 1";
        return false;
    }
    uint64_t pos = 8, end = uint64_t(fsize), declared = 0, pakt_pos = 0, pakt_len = 0;
    bool have_desc = false, have_data = false, have_pakt = false;
    for (int n = 0; n < kMaxChunks && pos + 12 <= end; n++) {
        if (src->pread(h, 12, int64_t(pos)) != 12)
            break;
        uint32_t type = be32(h);
        int64_t size = int64_t(be64(h + 4));
        uint64_t body = pos + 12, left = end - body;
        if (size < 0 && !(size == -1 && type == fourcc("data"))) {
            err = "bad caf chunk size";
            return false;
        }
        uint64_t len = size < 0 ? left : uint64_t(size);
        if (type == fourcc("desc")) {
            uint8_t d[32];
            if (len < 32 || src->pread(d, 32, int64_t(body)) != 32) {
                err = "bad caf desc";
                return false;
            }
            if (!desc(d, info, err))
                return false;
            have_desc = true;
        } else if (type == fourcc("kuki")) {
            if (len > kMaxCookie || len > left) {
                err = "bad caf cookie";
                return false;
            }
            info.cookie.resize(size_t(len));
            if (src->pread(info.cookie.data(), int64_t(len), int64_t(body)) != int64_t(len)) {
                err = "bad caf cookie";
                return false;
            }
        } else if (type == fourcc("pakt")) {
            pakt_pos = body;
            pakt_len = std::min(len, left);
            have_pakt = true;
        } else if (type == fourcc("data")) {
            if (len < 4 || left < 4) {
                err = "bad caf data";
                return false;
            }
            info.data_offset = body + 4;
            info.data_size = std::min(len, left) - 4;
            declared = len - 4;
            have_data = true;
        }
        if (size < 0 || len >= left)
            break;
        pos = body + len;
    }
    if (!have_desc || !have_data) {
        err = have_desc ? "no caf data" : "no caf desc";
        return false;
    }
    if (info.format == fourcc("alac")) {
        if (!have_pakt) {
            err = "no packet table";
            return false;
        }
        if (!packets(src, pakt_pos, pakt_len, declared, info, err))
            return false;
    }
    return true;
}

uint64_t caf_packet_offset(const CafInfo& info, uint32_t packet)
{
    uint64_t off = info.index[packet / kCafIndexStep];
    for (uint32_t i = packet - packet % kCafIndexStep; i < packet; i++)
        off += info.sizes[i];
    return info.data_offset + off;
}

}
