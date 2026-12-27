#include "streams.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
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
constexpr uint8_t kFullHead[] = {0xff, 0xf1, 0x50, 0x80, 0x2f, 0x7f, 0xfc};
constexpr size_t kFullAu = 372;

size_t adts_frame(const DemoTrack& t) { return sizeof kAdtsHead + (t.full ? kFullAu : sizeof kSilentAu); }

uint8_t adts_byte(const DemoTrack& t, size_t i)
{
    if (i < sizeof kAdtsHead)
        return t.full ? kFullHead[i] : kAdtsHead[i];
    i -= sizeof kAdtsHead;
    if (!t.full || i < 5)
        return kSilentAu[i];
    switch (i) {
    case 5:
        return 0x1b;
    case 6:
        return 0xff;
    case 7:
        return 0xc0;
    case 276:
        return 0x37;
    case 277:
        return 0xa7;
    case 278:
        return 0x80;
    case kFullAu - 1:
        return 0x70;
    default:
        return 0;
    }
}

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

uint64_t demo_key(DemoFormat f, uint32_t seconds, uint8_t track, uint32_t rate, uint8_t bits)
{
    uint64_t x = (rate == 48000 ? 1u : rate == 96000 ? 2u : 0u) | (bits == 24 ? 4u : 0u);
    return kKeyMark | x << 48 | (uint64_t)track << 40 | (uint64_t)f << 32 | seconds;
}

bool demo_track(uint64_t key, DemoTrack& out)
{
    uint32_t s = (uint32_t)key;
    uint8_t f = (uint8_t)(key >> 32);
    uint8_t x = (uint8_t)(key >> 48);
    if ((key & (0xffull << 56)) != kKeyMark || f > (uint8_t)DemoFormat::Adts || !s || s > 3600 ||
        (f == (uint8_t)DemoFormat::Adts ? (x & 0xf7) != 0 : (x & 0xf8) || (x & 3) == 3))
        return false;
    out.format = (DemoFormat)f;
    out.seconds = s;
    out.track = (uint8_t)(key >> 40);
    out.rate = (x & 3) == 1 ? 48000 : (x & 3) == 2 ? 96000 : kDemoRate;
    out.bits = x & 4 ? 24 : 16;
    out.full = x & 8;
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

int32_t demo_value(const DemoTrack& t, uint64_t frame, int ch)
{
    if (t.format == DemoFormat::Adts)
        return 0;
    int32_t v = demo_sample(frame, ch, t.track);
    return t.bits == 24 ? v * 256 + (int32_t)((frame * 31 + (uint64_t)ch * 7 + t.track) & 0xff) : v;
}

DemoBytes::DemoBytes(const DemoTrack& t, uint64_t start, bool total) : t_(t), start_(start)
{
    uint64_t frames = t.frames();
    if (t.format == DemoFormat::Adts) {
        blocks_ = (frames + kDemoAdtsDelay + kDemoAu - 1) / kDemoAu;
        uint64_t first = start ? (start + kDemoAdtsDelay) / kDemoAu : 0;
        size_ = (blocks_ - std::min(blocks_, first)) * adts_frame(t);
        return;
    }
    if (t.format == DemoFormat::Wav) {
        uint32_t fb = 2u * t.bits / 8;
        uint64_t data = (frames - std::min(frames, start)) * fb;
        head_.insert(head_.end(), {'R', 'I', 'F', 'F'});
        put_le(head_, 36 + data, 4);
        head_.insert(head_.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
        put_le(head_, 16, 4);
        put_le(head_, 1, 2);
        put_le(head_, 2, 2);
        put_le(head_, t.rate, 4);
        put_le(head_, (uint64_t)t.rate * fb, 4);
        put_le(head_, fb, 2);
        put_le(head_, t.bits, 2);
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
    uint64_t bits = (uint64_t)t.rate << 44 | (uint64_t)1 << 41 | (uint64_t)(t.bits - 1) << 36 | (total ? frames : 0);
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
    return 4 + utf8_len(block) + (n < kDemoBlock ? 2 : 0) + 1 + 2 * (1 + (size_t)n * (t_.bits / 8)) + 2;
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
    uint8_t rate = t_.rate == 44100 ? 0x09 : t_.rate == 48000 ? 0x0a : t_.rate == 96000 ? 0x0b : 0x00;
    frame_.push_back((uint8_t)((n < kDemoBlock ? 0x70 : 0xc0) | rate));
    frame_.push_back(t_.bits == 24 ? 0x1c : 0x18);
    utf8_put(frame_, block);
    if (n < kDemoBlock) {
        frame_.push_back((uint8_t)((n - 1) >> 8));
        frame_.push_back((uint8_t)(n - 1));
    }
    frame_.push_back(crc8(frame_.data(), frame_.size()));
    for (int ch = 0; ch < 2; ch++) {
        frame_.push_back(0x02);
        for (uint64_t i = 0; i < n; i++) {
            uint32_t v = (uint32_t)demo_value(t_, block * kDemoBlock + i, ch);
            if (t_.bits == 24)
                frame_.push_back((uint8_t)(v >> 16));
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
            dst[done++] = adts_byte(t_, (size_t)(at % adts_frame(t_)));
            continue;
        }
        if (t_.format == DemoFormat::Wav) {
            uint64_t bs = t_.bits / 8, b = at - head_.size();
            uint32_t v = (uint32_t)demo_value(t_, start_ + b / (2 * bs), (int)(b / bs % 2));
            dst[done++] = (uint8_t)(v >> (8 * (b % bs)));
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

std::string DemoServer::identity(uint64_t key) const { return svc_track_path(id_, key) + "/" + ident_; }

void DemoServer::put(uint8_t type, const LinkWriter& w) { out_.push_back(svc_packet(type, 0, 0, w)); }

void DemoServer::end(uint32_t stream, uint32_t gen, uint8_t status, const char* reason)
{
    namespace t = sp::tag::END;
    LinkWriter w;
    w.u32(t::stream, stream).u32(t::gen, gen).u8(t::status, status);
    if (reason)
        w.str(t::reason, reason);
    put(sp::msg::END, w);
}

void DemoServer::note(const SvcMessage& m, bool open)
{
    DemoAsk a;
    a.stream = (uint32_t)m.body.u("stream");
    a.open = open;
    a.role = m.body.has("role") ? (int)m.body.u("role") : -1;
    a.resume = m.body.u("resume");
    a.segment = m.body.has("resumeSegment") ? (int64_t)m.body.u("resumeSegment") : -1;
    a.segment_at = m.body.u("resumeSegmentAt");
    a.report = m.body.str("report");
    auto p = paths_.find(a.stream);
    a.path = open ? m.body.str("path") : p != paths_.end() ? p->second : "";
    if (log_)
        fprintf(stderr, "demo: %s %u role %d\n", open ? "open" : "role", a.stream, a.role);
    if (asks_.size() < 4096)
        asks_.push_back(a);
}

void DemoServer::handle(const SvcMessage& m)
{
    uint32_t id = (uint32_t)m.body.u("stream");
    switch (m.frame.type) {
    case sp::msg::OPEN: {
        note(m, true);
        Stream s;
        s.gen = ++gens_;
        std::string sid;
        if (!svc_track_key(m.body.str("path"), sid, s.key) || sid != id_ || !demo_track(s.key, s.t)) {
            end(id, s.gen, sp::val::END_STATUS::failed, "not found");
            return;
        }
        auto alt = served_.find(s.key);
        if (alt != served_.end())
            s.t = alt->second;
        s.bytes = std::make_unique<DemoBytes>(s.t, 0, lengths_);
        std::string ident = identity(s.key) + (alt != served_.end() ? "b" : "");
        uint64_t resume = m.body.u("resume");
        if (resume && m.body.str("identity") == ident && resume <= s.bytes->size())
            s.sent = resume;
        namespace t = sp::tag::OPENED;
        LinkWriter w;
        w.u32(t::stream, id).u32(t::gen, s.gen);
        if (sized_)
            w.u64(t::size, s.bytes->size());
        w.flag(t::timed, timed_)
            .u64(t::lengthSamples, lengths_ ? s.t.frames() + (s.key == lost_key_ ? lost_ : 0) : 0)
            .u32(t::rate, s.t.rate)
            .u8(t::format, demo_format(s.t.format))
            .bytes(t::identity, ident.data(), ident.size());
        if (s.t.format == DemoFormat::Adts)
            w.u32(t::delay, kDemoAdtsDelay);
        if (reports_) {
            std::string was = m.body.str("report"), head = was.substr(0, was.find('/'));
            std::string report = (was.empty() ? "r" + std::to_string(++report_seq_) : head) + "/" + ident;
            w.bytes(t::report, report.data(), report.size());
        }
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
        uint32_t gen = (uint32_t)m.body.u("gen");
        if (seeks_.size() < 4096)
            seeks_.push_back({id, gen, (uint32_t)m.body.u("ms"), paths_[id]});
        namespace v = sp::val::END_STATUS;
        const char* why = s.changed && !changes_ ? "quality changed" : nullptr;
        if (cross_)
            end(id, s.gen, s.changed && changes_ ? v::changed : v::failed, why);
        if (s.changed || fault_ == DemoFault::SeekFail) {
            s.gen = gen;
            s.done = true;
            end(id, gen, s.changed && changes_ ? v::changed : v::failed, why);
            return;
        }
        uint64_t frames = s.t.frames();
        uint64_t to = std::min(frames ? frames - 1 : 0, (uint64_t)m.body.u("ms") * s.t.rate / 1000);
        uint64_t start = s.t.format == DemoFormat::Flac ? to - to % kDemoBlock : to;
        if (s.t.format == DemoFormat::Adts) {
            uint64_t au = (to + kDemoAdtsDelay) / kDemoAu;
            start = au && (au - 1) * kDemoAu > kDemoAdtsDelay ? (au - 1) * kDemoAu - kDemoAdtsDelay : 0;
        }
        s.bytes = std::make_unique<DemoBytes>(s.t, start, lengths_);
        s.old_sent = s.gen && fault_ == DemoFault::OldGen;
        s.gen = gen;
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
    case sp::msg::ROLE:
        note(m, false);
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
        bool waits = fault_ == DemoFault::Change && !s.changed && (!change_key_ || s.key == change_key_) &&
                     !served_.count(s.key);
        if (waits && (s.sent >= change_after_ || kick_.load())) {
            kick_ = false;
            s.changed = s.done = true;
            served_[s.key] = change_key_ ? change_to_ : s.t;
            fired_++;
            if (!cross_) {
                if (changes_)
                    end(e.first, s.gen, sp::val::END_STATUS::changed);
                else
                    end(e.first, s.gen, sp::val::END_STATUS::failed, "quality changed");
            }
            any = true;
            continue;
        }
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
            if (waits)
                continue;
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
        if (!room || starve_)
            continue;
        if (hold_ && s.sent < kDemoHold) {
            room = std::min(room, kDemoHold - s.sent);
        } else if (hold_) {
            if (!s.held)
                s.held = now_ms + kDemoHoldMs;
            if (now_ms < s.held)
                continue;
        }
        size_t n = (size_t)std::min<uint64_t>({room, (uint64_t)sp::dataBytes, s.bytes->size() - s.sent});
        bool mark = marks_ && s.sent % kDemoMark == 0;
        if (marks_)
            n = (size_t)std::min<uint64_t>(n, mark ? (uint64_t)(sp::dataBytes - sp::dataMarkBytes)
                                                   : (s.sent / kDemoMark + 1) * kDemoMark - s.sent);
        if (drip_) {
            if (now_ms < drip_at_)
                continue;
            drip_at_ = now_ms + 10;
            n = 1;
        }
        std::vector<uint8_t> buf(n);
        n = s.bytes->read(s.sent, buf.data(), n);
        if (fault_ == DemoFault::BadTail && s.t.format == DemoFormat::Flac && n && s.sent + n == s.bytes->size())
            buf[n - 1] ^= 0xff;
        uint64_t off = s.sent + (fault_ == DemoFault::OffHi ? 1 : 0);
        LinkWriter w;
        w.u32(t::stream, e.first).u32(t::gen, s.gen).u64(t::offset, off).bytes(t::bytes, buf.data(), n);
        if (mark)
            w.u32(t::segment, (uint32_t)(s.sent / kDemoMark)).u64(t::segmentAt, s.sent);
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
