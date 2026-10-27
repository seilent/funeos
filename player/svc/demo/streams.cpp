#include "streams.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <sys/socket.h>

#include "../proto.h"
#include "demo.h"

namespace fd {

namespace sp = svcproto;

namespace {

constexpr uint64_t kKeyMark = 0x5dull << 56;
constexpr size_t kFlacHead = 42;
constexpr size_t kWavHead = 44;
constexpr uint8_t kAdtsHead[] = {0xff, 0xf1, 0x50, 0x80, 0x01, 0xbf, 0xfc};
constexpr uint8_t kSilentAu[] = {0x21, 0x00, 0x03, 0x20, 0x64, 0x1c};
constexpr size_t kAdtsFrame = sizeof kAdtsHead + sizeof kSilentAu;

uint8_t crc8(const uint8_t* p, size_t n)
{
    uint8_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = (uint8_t)(c & 0x80 ? c << 1 ^ 0x07 : c << 1);
    }
    return c;
}

uint16_t crc16(const uint8_t* p, size_t n)
{
    uint16_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)(p[i] << 8);
        for (int k = 0; k < 8; k++)
            c = (uint16_t)(c & 0x8000 ? c << 1 ^ 0x8005 : c << 1);
    }
    return c;
}

size_t utf8_len(uint64_t v)
{
    if (v < 0x80)
        return 1;
    size_t n = 2;
    for (uint64_t lim = 0x800; v >= lim && n < 7; lim <<= 5)
        n++;
    return n;
}

void utf8_put(std::vector<uint8_t>& o, uint64_t v)
{
    size_t n = utf8_len(v);
    if (n == 1) {
        o.push_back((uint8_t)v);
        return;
    }
    o.push_back((uint8_t)((0xff00 >> n) | (v >> (6 * (n - 1)))));
    for (size_t i = n - 1; i-- > 0;)
        o.push_back((uint8_t)(0x80 | ((v >> (6 * i)) & 0x3f)));
}

void put_le(std::vector<uint8_t>& o, uint64_t v, int n)
{
    for (int i = 0; i < n; i++)
        o.push_back((uint8_t)(v >> (8 * i)));
}

}

uint8_t demo_format(DemoFormat f)
{
    return f == DemoFormat::Wav    ? sp::val::FORMAT::wav
           : f == DemoFormat::Adts ? sp::val::FORMAT::adts
                                   : sp::val::FORMAT::flac;
}

uint64_t demo_key(DemoFormat f, uint32_t seconds, uint8_t track)
{
    return kKeyMark | (uint64_t)track << 40 | (uint64_t)f << 32 | seconds;
}

bool demo_track(uint64_t key, DemoTrack& out)
{
    uint32_t s = (uint32_t)key;
    uint8_t f = (uint8_t)(key >> 32);
    if ((key & (0xffull << 56)) != kKeyMark || (key >> 48 & 0xff) || f > (uint8_t)DemoFormat::Adts || !s || s > 3600)
        return false;
    out.format = (DemoFormat)f;
    out.seconds = s;
    out.track = (uint8_t)(key >> 40);
    return true;
}

int16_t demo_sample(uint64_t frame, int ch, uint8_t track)
{
    uint32_t x = (uint32_t)frame * 0x9e3779b1u ^ (uint32_t)(frame >> 32) * 0x7feb352du ^ (uint32_t)ch * 0x85ebca77u ^
                 (uint32_t)track * 0xc2b2ae3du;
    x ^= x >> 15;
    x *= 0x2c1b3c6du;
    x ^= x >> 12;
    return (int16_t)((int)(x % 4001) - 2000);
}

DemoBytes::DemoBytes(const DemoTrack& t, uint64_t start) : t_(t), start_(start)
{
    uint64_t frames = t.frames();
    if (t.format == DemoFormat::Adts) {
        blocks_ = (frames + kDemoAdtsDelay + kDemoAu - 1) / kDemoAu;
        uint64_t first = start ? (start + kDemoAdtsDelay) / kDemoAu : 0;
        size_ = (blocks_ - std::min(blocks_, first)) * kAdtsFrame;
        return;
    }
    if (t.format == DemoFormat::Wav) {
        uint64_t data = (frames - std::min(frames, start)) * 4;
        head_.insert(head_.end(), {'R', 'I', 'F', 'F'});
        put_le(head_, 36 + data, 4);
        head_.insert(head_.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
        put_le(head_, 16, 4);
        put_le(head_, 1, 2);
        put_le(head_, 2, 2);
        put_le(head_, t.rate, 4);
        put_le(head_, (uint64_t)t.rate * 4, 4);
        put_le(head_, 4, 2);
        put_le(head_, 16, 2);
        head_.insert(head_.end(), {'d', 'a', 't', 'a'});
        put_le(head_, data, 4);
        size_ = head_.size() + data;
        return;
    }
    blocks_ = (frames + kDemoBlock - 1) / kDemoBlock;
    head_ = {'f', 'L', 'a', 'C', 0x80, 0, 0, 34};
    uint8_t si[34] = {};
    si[0] = kDemoBlock >> 8;
    si[1] = kDemoBlock & 0xff;
    si[2] = kDemoBlock >> 8;
    si[3] = kDemoBlock & 0xff;
    uint64_t bits = (uint64_t)t.rate << 44 | (uint64_t)1 << 41 | (uint64_t)15 << 36 | frames;
    for (int i = 0; i < 8; i++)
        si[10 + i] = (uint8_t)(bits >> (56 - 8 * i));
    head_.insert(head_.end(), si, si + 34);
    at_block_ = start_ / kDemoBlock;
    at_off_ = head_.size();
    size_ = head_.size();
    for (uint64_t b = at_block_; b < blocks_; b++)
        size_ += frame_bytes(b);
}

size_t DemoBytes::frame_bytes(uint64_t block) const
{
    uint64_t n = std::min<uint64_t>(kDemoBlock, t_.frames() - block * kDemoBlock);
    return 4 + utf8_len(block) + (n < kDemoBlock ? 2 : 0) + 1 + 2 * (1 + (size_t)n * 2) + 2;
}

void DemoBytes::build(uint64_t block)
{
    if (frame_block_ == block)
        return;
    frame_block_ = block;
    uint64_t n = std::min<uint64_t>(kDemoBlock, t_.frames() - block * kDemoBlock);
    frame_.clear();
    frame_.push_back(0xff);
    frame_.push_back(0xf8);
    frame_.push_back((uint8_t)((n < kDemoBlock ? 0x70 : 0xc0) | (t_.rate == 44100 ? 9 : 0)));
    frame_.push_back(0x18);
    utf8_put(frame_, block);
    if (n < kDemoBlock) {
        frame_.push_back((uint8_t)((n - 1) >> 8));
        frame_.push_back((uint8_t)(n - 1));
    }
    frame_.push_back(crc8(frame_.data(), frame_.size()));
    for (int ch = 0; ch < 2; ch++) {
        frame_.push_back(0x02);
        for (uint64_t i = 0; i < n; i++) {
            uint16_t v = (uint16_t)demo_sample(block * kDemoBlock + i, ch, t_.track);
            frame_.push_back((uint8_t)(v >> 8));
            frame_.push_back((uint8_t)v);
        }
    }
    uint16_t c = crc16(frame_.data(), frame_.size());
    frame_.push_back((uint8_t)(c >> 8));
    frame_.push_back((uint8_t)c);
}

size_t DemoBytes::read(uint64_t off, uint8_t* dst, size_t n)
{
    size_t done = 0;
    while (done < n && off + done < size_) {
        uint64_t at = off + done;
        if (at < head_.size()) {
            size_t k = std::min(n - done, (size_t)(head_.size() - at));
            memcpy(dst + done, head_.data() + at, k);
            done += k;
            continue;
        }
        if (t_.format == DemoFormat::Adts) {
            size_t in = (size_t)(at % kAdtsFrame);
            dst[done++] = in < sizeof kAdtsHead ? kAdtsHead[in] : kSilentAu[in - sizeof kAdtsHead];
            continue;
        }
        if (t_.format == DemoFormat::Wav) {
            uint64_t b = at - head_.size();
            uint64_t f = start_ + b / 4;
            uint16_t v = (uint16_t)demo_sample(f, (int)(b / 2 % 2), t_.track);
            dst[done++] = (uint8_t)(b % 2 ? v >> 8 : v);
            continue;
        }
        if (at < at_off_) {
            at_block_ = start_ / kDemoBlock;
            at_off_ = head_.size();
        }
        while (at >= at_off_ + frame_bytes(at_block_)) {
            at_off_ += frame_bytes(at_block_);
            at_block_++;
        }
        build(at_block_);
        size_t in = (size_t)(at - at_off_);
        size_t k = std::min(n - done, frame_.size() - in);
        memcpy(dst + done, frame_.data() + in, k);
        done += k;
    }
    return done;
}

std::string DemoServer::identity(uint64_t key) const { return svc_track_path(kSvcDemoId, key) + "/" + ident_; }

void DemoServer::put(uint8_t type, const LinkWriter& w) { out_.push_back(svc_packet(type, 0, 0, w)); }

void DemoServer::handle(const SvcMessage& m)
{
    uint32_t id = (uint32_t)m.body.u("stream");
    switch (m.frame.type) {
    case sp::msg::OPEN: {
        Stream s;
        s.gen = ++gens_;
        std::string sid;
        if (!svc_track_key(m.body.str("path"), sid, s.key) || sid != kSvcDemoId || !demo_track(s.key, s.t)) {
            LinkWriter w;
            w.u32(sp::tag::END::stream, id).u32(sp::tag::END::gen, s.gen).u8(sp::tag::END::status,
                                                                             sp::val::END_STATUS::failed);
            w.str(sp::tag::END::reason, "not found");
            put(sp::msg::END, w);
            return;
        }
        s.bytes = std::make_unique<DemoBytes>(s.t, 0);
        std::string ident = identity(s.key);
        uint64_t resume = m.body.u("resume");
        if (resume && m.body.str("identity") == ident && resume <= s.bytes->size())
            s.sent = resume;
        namespace t = sp::tag::OPENED;
        LinkWriter w;
        w.u32(t::stream, id).u32(t::gen, s.gen);
        if (sized_)
            w.u64(t::size, s.bytes->size());
        w.flag(t::timed, true)
            .u64(t::lengthSamples, s.t.frames())
            .u32(t::rate, s.t.rate)
            .u8(t::format, demo_format(s.t.format))
            .bytes(t::identity, ident.data(), ident.size());
        if (s.t.format == DemoFormat::Adts)
            w.u32(t::delay, kDemoAdtsDelay);
        put(sp::msg::OPENED, w);
        streams_[id] = std::move(s);
        paths_[id] = m.body.str("path");
        return;
    }
    case sp::msg::CREDIT: {
        auto it = streams_.find(id);
        if (it != streams_.end() && it->second.gen == (uint32_t)m.body.u("gen"))
            it->second.limit = std::max(it->second.limit, m.body.u("limit"));
        if (credits_.size() < 4096)
            credits_.push_back({id, (uint32_t)m.body.u("gen"), m.body.u("limit"), paths_[id]});
        return;
    }
    case sp::msg::SEEK: {
        auto it = streams_.find(id);
        if (it == streams_.end())
            return;
        Stream& s = it->second;
        uint64_t frames = s.t.frames();
        uint64_t to = std::min(frames ? frames - 1 : 0, (uint64_t)m.body.u("ms") * s.t.rate / 1000);
        uint64_t start = s.t.format == DemoFormat::Flac ? to - to % kDemoBlock : to;
        if (s.t.format == DemoFormat::Adts) {
            uint64_t au = (to + kDemoAdtsDelay) / kDemoAu;
            start = au && (au - 1) * kDemoAu > kDemoAdtsDelay ? (au - 1) * kDemoAu - kDemoAdtsDelay : 0;
        }
        s.bytes = std::make_unique<DemoBytes>(s.t, start);
        s.old_sent = s.gen && fault_ == DemoFault::OldGen;
        s.gen = (uint32_t)m.body.u("gen");
        s.sent = s.limit = 0;
        s.done = false;
        namespace t = sp::tag::SEEKED;
        LinkWriter w;
        w.u32(t::stream, id).u32(t::gen, s.gen).u64(t::startSample, start);
        put(sp::msg::SEEKED, w);
        return;
    }
    case sp::msg::CLOSE:
        streams_.erase(id);
        return;
    default:
        return;
    }
}

bool DemoServer::pump(int64_t now_ms)
{
    if (!out_.empty())
        return false;
    bool any = false;
    for (auto& e : streams_) {
        Stream& s = e.second;
        if (s.done)
            continue;
        namespace t = sp::tag::DATA;
        if (s.old_sent) {
            s.old_sent = false;
            uint8_t b = 0;
            LinkWriter w;
            w.u32(t::stream, e.first).u32(t::gen, s.gen - 1).u64(t::offset, 0).bytes(t::bytes, &b, 1);
            put(sp::msg::DATA, w);
            any = true;
        }
        if (s.sent >= s.bytes->size()) {
            LinkWriter w;
            w.u32(sp::tag::END::stream, e.first).u32(sp::tag::END::gen, s.gen).u8(sp::tag::END::status,
                                                                                  sp::val::END_STATUS::ok);
            put(sp::msg::END, w);
            s.done = true;
            any = true;
            continue;
        }
        uint64_t top = s.limit && fault_ == DemoFault::PastLimit ? s.limit + 1 : s.limit;
        uint64_t room = top > s.sent ? top - s.sent : 0;
        if (!room)
            continue;
        size_t n = (size_t)std::min<uint64_t>({room, (uint64_t)sp::dataBytes, s.bytes->size() - s.sent});
        if (drip_) {
            if (now_ms < drip_at_)
                continue;
            drip_at_ = now_ms + 10;
            n = 1;
        }
        std::vector<uint8_t> buf(n);
        n = s.bytes->read(s.sent, buf.data(), n);
        uint64_t off = s.sent + (fault_ == DemoFault::OffHi ? 1 : 0);
        LinkWriter w;
        w.u32(t::stream, e.first).u32(t::gen, s.gen).u64(t::offset, off).bytes(t::bytes, buf.data(), n);
        put(sp::msg::DATA, w);
        s.sent += n;
        sent_total_ += n;
        any = true;
    }
    return any;
}

bool DemoServer::flush()
{
    size_t i = 0;
    for (; i < out_.size(); i++) {
        ssize_t r;
        while ((r = send(fd_, out_[i].data(), out_[i].size(), MSG_DONTWAIT | MSG_NOSIGNAL)) < 0 && errno == EINTR) {
        }
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        if (r < 0) {
            out_.clear();
            return false;
        }
    }
    out_.erase(out_.begin(), out_.begin() + (long)i);
    return true;
}

}
