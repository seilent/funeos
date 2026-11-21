#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

#include "../link/proto.h"

namespace {

namespace pr = fd::proto;
namespace m = pr::msg;
namespace tg = pr::tag;

using Bytes = std::vector<uint8_t>;

constexpr uint8_t kReply = pr::flagReply, kError = pr::flagError, kWant = pr::flagWant;
constexpr uint64_t kFeatures =
    1ull << pr::feature::library | 1ull << pr::feature::artistSongs | 1ull << pr::feature::libPages;

int64_t mono_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

struct Writer {
    Bytes b;
    Writer& raw(uint8_t tag, const void* p, size_t n)
    {
        b.push_back(tag);
        b.push_back((uint8_t)n);
        b.push_back((uint8_t)(n >> 8));
        b.insert(b.end(), (const uint8_t*)p, (const uint8_t*)p + n);
        return *this;
    }
    Writer& u8(uint8_t tag, uint8_t v) { return raw(tag, &v, 1); }
    Writer& u16(uint8_t tag, uint16_t v)
    {
        uint8_t x[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
        return raw(tag, x, 2);
    }
    Writer& u32(uint8_t tag, uint32_t v)
    {
        uint8_t x[4];
        for (int i = 0; i < 4; i++)
            x[i] = (uint8_t)(v >> (8 * i));
        return raw(tag, x, 4);
    }
    Writer& u64(uint8_t tag, uint64_t v)
    {
        uint8_t x[8];
        for (int i = 0; i < 8; i++)
            x[i] = (uint8_t)(v >> (8 * i));
        return raw(tag, x, 8);
    }
    Writer& str(uint8_t tag, const std::string& s) { return raw(tag, s.data(), s.size()); }
};

struct Frame {
    uint8_t type = 0, flags = 0;
    uint16_t seq = 0;
    Bytes body;
};

bool find(const Bytes& b, uint8_t tag, size_t& at, size_t& n)
{
    for (size_t i = 0; i + 3 <= b.size();) {
        size_t len = b[i + 1] | b[i + 2] << 8;
        if (i + 3 + len > b.size())
            return false;
        if (b[i] == tag) {
            at = i + 3;
            n = len;
            return true;
        }
        i += 3 + len;
    }
    return false;
}

uint64_t num(const Bytes& b, uint8_t tag, uint64_t none = 0)
{
    size_t at = 0, n = 0;
    if (!find(b, tag, at, n) || n > 8)
        return none;
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++)
        v |= (uint64_t)b[at + i] << (8 * i);
    return v;
}

class Peer {
public:
    bool open(const char* path)
    {
        fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un sa{};
        sa.sun_family = AF_UNIX;
        snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
        return fd_ >= 0 && connect(fd_, (sockaddr*)&sa, sizeof sa) == 0;
    }
    bool send(uint8_t type, uint8_t flags, uint16_t seq, const Bytes& body)
    {
        Bytes f = {(uint8_t)body.size(), (uint8_t)(body.size() >> 8), type, flags, (uint8_t)seq, (uint8_t)(seq >> 8)};
        f.insert(f.end(), body.begin(), body.end());
        for (size_t at = 0; at < f.size();) {
            ssize_t r = ::send(fd_, f.data() + at, f.size() - at, MSG_NOSIGNAL);
            if (r <= 0 && errno != EINTR)
                return false;
            if (r > 0)
                at += (size_t)r;
        }
        return true;
    }
    bool next(Frame& f, int64_t until)
    {
        for (;;) {
            if (buf_.size() >= 6) {
                size_t len = buf_[0] | buf_[1] << 8;
                if (buf_.size() >= 6 + len) {
                    f.type = buf_[2];
                    f.flags = buf_[3];
                    f.seq = (uint16_t)(buf_[4] | buf_[5] << 8);
                    f.body.assign(buf_.begin() + 6, buf_.begin() + 6 + (long)len);
                    buf_.erase(buf_.begin(), buf_.begin() + 6 + (long)len);
                    if (f.type == m::PING && (f.flags & kWant) && !(f.flags & (kReply | kError))) {
                        send(m::PING, kReply, f.seq, {});
                        continue;
                    }
                    return true;
                }
            }
            int64_t left = until - mono_ms();
            if (left <= 0)
                return false;
            pollfd p{fd_, POLLIN, 0};
            if (poll(&p, 1, (int)left) <= 0)
                continue;
            uint8_t b[4096];
            ssize_t r = read(fd_, b, sizeof b);
            if (r <= 0)
                return false;
            buf_.insert(buf_.end(), b, b + r);
        }
    }
    bool reply(uint8_t type, uint16_t seq, Frame& f, int64_t until, std::vector<Frame>* pushes = nullptr)
    {
        while (next(f, until)) {
            if (f.type == type && f.seq == seq && (f.flags & (kReply | kError)))
                return true;
            if (pushes && !(f.flags & (kReply | kError)))
                pushes->push_back(f);
        }
        return false;
    }

private:
    int fd_ = -1;
    Bytes buf_;
};

std::string last_key(Peer& p, uint16_t& seq, uint8_t view, const std::string& parent, uint32_t lib)
{
    uint32_t total = 0;
    for (int pass = 0; pass < 2; pass++) {
        Writer w;
        w.u8(tg::LIB_GET::view, view)
            .str(tg::LIB_GET::parent, parent)
            .u32(tg::LIB_GET::offset, pass ? total - 1 : 0)
            .u32(tg::LIB_GET::count, 1)
            .u32(tg::LIB_GET::libRev, lib);
        uint16_t s = ++seq;
        std::vector<Frame> pushes;
        Frame f;
        if (!p.send(m::LIB_GET, kWant, s, w.b) || !p.reply(m::LIB_GET, s, f, mono_ms() + 10000, &pushes))
            return "";
        for (const Frame& x : pushes) {
            if (x.type != m::LIB)
                continue;
            total = (uint32_t)num(x.body, tg::LIB::total);
            size_t at = 0, n = 0;
            if (pass && total && find(x.body, 7, at, n)) {
                Bytes row(x.body.begin() + (long)at, x.body.begin() + (long)(at + n));
                size_t k = 0, kn = 0;
                if (find(row, 4, k, kn))
                    return std::string((const char*)row.data() + k, kn);
            }
        }
        if (!total)
            return "";
    }
    return "";
}

}

int main(int argc, char** argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: funeos-linkpeer SOCKET VIEW KEY|@last [PARENT] [COUNT] [GAP_MS]\n");
        return 2;
    }
    uint8_t view = (uint8_t)atoi(argv[2]);
    std::string key = argv[3], parent = argc > 4 ? argv[4] : "";
    int count = argc > 5 ? atoi(argv[5]) : 1, gap = argc > 6 ? atoi(argv[6]) : 0;
    Peer p;
    if (!p.open(argv[1])) {
        fprintf(stderr, "linkpeer: connect %s: %s\n", argv[1], strerror(errno));
        return 1;
    }
    Writer h;
    h.u32(tg::HELLO::magic, (uint32_t)pr::magic)
        .u16(tg::HELLO::major, (uint16_t)pr::major)
        .u16(tg::HELLO::minor, (uint16_t)pr::minor)
        .str(tg::HELLO::appVersion, "linkpeer")
        .u64(tg::HELLO::features, kFeatures);
    Frame f;
    uint16_t seq = 1;
    if (!p.send(m::HELLO, kWant, seq, h.b) || !p.reply(m::HELLO, seq, f, mono_ms() + 5000) || (f.flags & kError)) {
        fprintf(stderr, "linkpeer: no HELLO reply\n");
        return 1;
    }
    uint32_t lib = (uint32_t)num(f.body, tg::HELLO_reply::libRev);
    if (!((num(f.body, tg::HELLO_reply::features) >> pr::feature::libPages) & 1)) {
        fprintf(stderr, "linkpeer: the device has no bit 51\n");
        return 1;
    }
    if (key == "@last")
        key = last_key(p, seq, view, parent, lib);
    if (key.empty()) {
        fprintf(stderr, "linkpeer: no key\n");
        return 1;
    }
    printf("linkpeer: view %u parent '%s' key '%s' libRev %u, %d requests\n", view, parent.c_str(), key.c_str(), lib,
           count);
    int bad = 0;
    for (int i = 0; i < count; i++) {
        Writer w;
        w.u8(tg::LIB_INDEX::view, view);
        if (!parent.empty())
            w.str(tg::LIB_INDEX::parent, parent);
        w.str(tg::LIB_INDEX::key, key).u32(tg::LIB_INDEX::libRev, lib);
        uint16_t s = ++seq;
        int64_t t0 = mono_ms();
        if (!p.send(m::LIB_INDEX, kWant, s, w.b) || !p.reply(m::LIB_INDEX, s, f, t0 + 15000)) {
            fprintf(stderr, "linkpeer: request %d got no reply\n", i);
            return 1;
        }
        int64_t ms = mono_ms() - t0;
        if (f.flags & kError) {
            bad++;
            printf("linkpeer: %d code %llu in %lld ms\n", i, (unsigned long long)num(f.body, tg::error::code),
                   (long long)ms);
        } else {
            printf("linkpeer: %d row %llu of %llu in %lld ms\n", i,
                   (unsigned long long)num(f.body, tg::LIB_INDEX_reply::offset),
                   (unsigned long long)num(f.body, tg::LIB_INDEX_reply::total), (long long)ms);
        }
        fflush(stdout);
        if (gap > 0)
            usleep((useconds_t)gap * 1000);
    }
    printf("linkpeer: done, %d of %d answered with an error\n", bad, count);
    return 0;
}
