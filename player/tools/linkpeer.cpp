#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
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
constexpr uint64_t kRich = 1ull << pr::feature::settings | 1ull << pr::feature::liveRows |
                           1ull << pr::feature::rowPages | 1ull << pr::feature::playerPkg;
constexpr size_t kStatementCap = 4096, kShaBytes = 32, kTrailerBytes = 12;
constexpr int64_t kBusyRetryMs = 5000;
constexpr int kBusyTries = 60;
constexpr int64_t kBookStateMs = 120000;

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

std::string text(const Bytes& b, uint8_t tag)
{
    size_t at = 0, n = 0;
    return find(b, tag, at, n) ? std::string((const char*)b.data() + at, n) : "";
}

std::vector<Bytes> all(const Bytes& b, uint8_t tag)
{
    std::vector<Bytes> out;
    for (size_t i = 0; i + 3 <= b.size();) {
        size_t len = b[i + 1] | b[i + 2] << 8;
        if (i + 3 + len > b.size())
            break;
        if (b[i] == tag)
            out.emplace_back(b.begin() + (long)i + 3, b.begin() + (long)(i + 3 + len));
        i += 3 + len;
    }
    return out;
}

std::string joined(const Bytes& b, uint8_t tag)
{
    std::string s;
    for (const Bytes& x : all(b, tag))
        s += (s.empty() ? "" : ",") + std::string(x.begin(), x.end());
    return s;
}

std::string tags(const Bytes& b)
{
    std::string s;
    for (size_t i = 0; i + 3 <= b.size();) {
        size_t len = b[i + 1] | b[i + 2] << 8;
        if (i + 3 + len > b.size())
            break;
        if (b[i] != tg::error::code && b[i] != tg::error::text)
            s += (s.empty() ? "" : ",") + std::to_string(b[i]);
        i += 3 + len;
    }
    return s.empty() ? "none" : s;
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
        const char* colon = strrchr(path, ':');
        if (colon && !strchr(path, '/')) {
            sockaddr_in in{};
            in.sin_family = AF_INET;
            in.sin_port = htons((uint16_t)atoi(colon + 1));
            std::string host(path, (size_t)(colon - path));
            fd_ = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
            return fd_ >= 0 && inet_pton(AF_INET, host.c_str(), &in.sin_addr) == 1 &&
                   connect(fd_, (sockaddr*)&in, sizeof in) == 0;
        }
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
            if (r <= 0 && errno != EINTR) {
                closed_ = true;
                return false;
            }
            if (r > 0)
                at += (size_t)r;
        }
        return true;
    }
    void shut() { shutdown(fd_, SHUT_WR); }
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
            if (r <= 0) {
                closed_ = true;
                return false;
            }
            buf_.insert(buf_.end(), b, b + r);
        }
    }
    bool idle(int64_t until)
    {
        Frame f;
        while (next(f, until)) {
        }
        return !closed_;
    }
    bool closed() const { return closed_; }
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
    bool closed_ = false;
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

bool read_trailer(const char* path, std::string& out, uint32_t& size)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return false;
    unsigned char t[kTrailerBytes];
    long end = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    bool ok = end >= (long)kTrailerBytes && fseek(f, end - (long)kTrailerBytes, SEEK_SET) == 0 &&
              fread(t, 1, sizeof t, f) == sizeof t;
    uint32_t len = ok ? (uint32_t)t[0] | (uint32_t)t[1] << 8 | (uint32_t)t[2] << 16 | (uint32_t)t[3] << 24 : 0;
    ok = ok && len <= kStatementCap && len <= (uint64_t)end - kTrailerBytes && (uint64_t)end <= UINT32_MAX;
    out.assign(ok ? len : 0, '\0');
    ok = ok && fseek(f, end - (long)kTrailerBytes - (long)len, SEEK_SET) == 0 && fread(&out[0], 1, len, f) == len;
    fclose(f);
    size = ok ? (uint32_t)end : 0;
    return ok;
}

void settings_lines(const Frame& f)
{
    std::string t = text(f.body, tg::SETTINGS::text);
    printf("linkpeer: SETTINGS rev %llu\n", (unsigned long long)num(f.body, tg::SETTINGS::rev));
    for (size_t at = 0; at < t.size();) {
        size_t e = t.find('\n', at);
        printf("linkpeer: SETTINGS %s\n", t.substr(at, e == std::string::npos ? e : e - at).c_str());
        at = e == std::string::npos ? t.size() : e + 1;
    }
}

bool rich(Peer& p, const Frame& hello)
{
    uint64_t bits = num(hello.body, tg::HELLO_reply::features);
    printf("linkpeer: board %s bits 30 %d 53 %d 56 %d imageBuild '%s' imageVersion '%s' pkgMinSeq %llu pkgArmed '%s'\n",
           text(hello.body, tg::HELLO_reply::board).c_str(), (int)((bits >> pr::feature::liveRows) & 1),
           (int)((bits >> pr::feature::rowPages) & 1), (int)((bits >> pr::feature::playerPkg) & 1),
           text(hello.body, tg::HELLO_reply::imageBuild).c_str(),
           text(hello.body, tg::HELLO_reply::imageVersion).c_str(),
           (unsigned long long)num(hello.body, tg::HELLO_reply::pkgMinSeq),
           text(hello.body, tg::HELLO_reply::pkgArmed).c_str());
    Frame f;
    for (int64_t until = mono_ms() + 5000; p.next(f, until);) {
        if (f.type == m::SETTINGS) {
            settings_lines(f);
            return true;
        }
        if (f.type != m::SCHEMA)
            continue;
        std::string pivot = text(f.body, tg::SCHEMA::pivot);
        for (const Bytes& r : all(f.body, tg::SCHEMA::row)) {
            std::string flags;
            for (const Bytes& x : all(r, tg::Row::flag))
                flags += (flags.empty() ? "" : ",") + std::to_string(x.empty() ? 0 : x[0]);
            printf("linkpeer: SCHEMA %s %s '%s' kind %llu page '%s' values '%s' words '%s' flags '%s'\n", pivot.c_str(),
                   text(r, tg::Row::key).c_str(), text(r, tg::Row::label).c_str(),
                   (unsigned long long)num(r, tg::Row::kind), text(r, tg::Row::page).c_str(),
                   joined(r, tg::Row::value).c_str(), joined(r, tg::Row::word).c_str(), flags.c_str());
        }
    }
    fprintf(stderr, "linkpeer: no SETTINGS push in 5 s\n");
    return false;
}

int set(Peer& p, const char* line, uint16_t& seq)
{
    Writer w;
    w.str(tg::SET::text, line);
    uint16_t s = ++seq;
    std::vector<Frame> pushes;
    Frame f;
    if (!p.send(m::SET, kWant, s, w.b) || !p.reply(m::SET, s, f, mono_ms() + 5000, &pushes)) {
        fprintf(stderr, "linkpeer: SET %s got no reply\n", line);
        return 1;
    }
    if (f.flags & kError)
        printf("linkpeer: SET %s code %llu '%s' refused '%s'\n", line, (unsigned long long)num(f.body, tg::error::code),
               text(f.body, tg::error::text).c_str(), joined(f.body, tg::error::refused).c_str());
    else
        printf("linkpeer: SET %s rev %llu kept '%s' refused '%s'\n", line,
               (unsigned long long)num(f.body, tg::SET_reply::rev), joined(f.body, tg::SET_reply::kept).c_str(),
               joined(f.body, tg::SET_reply::refused).c_str());
    for (const Frame& x : pushes)
        if (x.type == m::SETTINGS) {
            settings_lines(x);
            return 0;
        }
    for (int64_t until = mono_ms() + 5000; p.next(f, until);)
        if (f.type == m::SETTINGS) {
            settings_lines(f);
            return 0;
        }
    printf("linkpeer: no SETTINGS push after SET in 5 s\n");
    return 0;
}

int eq(Peer& p, const char* out, const char* what, uint16_t& seq)
{
    Writer w;
    w.u8(tg::EQ_SET::output, (uint8_t)atoi(out));
    if (strcmp(what, "on") == 0 || strcmp(what, "off") == 0)
        w.u8(tg::EQ_SET::on, strcmp(what, "on") == 0);
    else
        w.str(tg::EQ_SET::key, what);
    uint16_t s = ++seq;
    Frame f;
    if (!p.send(m::EQ_SET, kWant, s, w.b) || !p.reply(m::EQ_SET, s, f, mono_ms() + 5000)) {
        fprintf(stderr, "linkpeer: EQ_SET %s %s got no reply\n", out, what);
        return 1;
    }
    if (f.flags & kError)
        printf("linkpeer: EQ_SET %s %s code %llu '%s'\n", out, what, (unsigned long long)num(f.body, tg::error::code),
               text(f.body, tg::error::text).c_str());
    else
        printf("linkpeer: EQ_SET %s %s ok\n", out, what);
    return 0;
}

int queue_op(Peer& p, const char* cmd, const char* slot, const char* to, uint16_t& seq)
{
    bool move = strcmp(cmd, "move") == 0;
    if ((!move && strcmp(cmd, "remove") != 0) || (move && !to)) {
        fprintf(stderr, "linkpeer: queue takes remove SLOT or move SLOT TO\n");
        return 2;
    }
    Writer w;
    w.u8(tg::QUEUE_OP::cmd, pr::val::QUEUE_CMD::page).u32(tg::QUEUE_OP::offset, 0).u32(tg::QUEUE_OP::count, 1);
    uint16_t s = ++seq;
    std::vector<Frame> pushes;
    Frame f;
    if (!p.send(m::QUEUE_OP, kWant, s, w.b) || !p.reply(m::QUEUE_OP, s, f, mono_ms() + 5000, &pushes) ||
        (f.flags & kError)) {
        fprintf(stderr, "linkpeer: QUEUE_OP page got no reply\n");
        return 1;
    }
    uint64_t rev = num(f.body, tg::QUEUE_OP_reply::rev, UINT64_MAX);
    for (const Frame& x : pushes)
        if (x.type == m::QUEUE)
            rev = num(x.body, tg::QUEUE::rev, rev);
    if (rev == UINT64_MAX) {
        fprintf(stderr, "linkpeer: no queue rev in the page\n");
        return 1;
    }
    Writer op;
    op.u8(tg::QUEUE_OP::cmd, move ? pr::val::QUEUE_CMD::move : pr::val::QUEUE_CMD::remove)
        .u32(tg::QUEUE_OP::rev, (uint32_t)rev)
        .u32(tg::QUEUE_OP::slot, (uint32_t)atoi(slot));
    if (move)
        op.u32(tg::QUEUE_OP::to, (uint32_t)atoi(to));
    s = ++seq;
    if (!p.send(m::QUEUE_OP, kWant, s, op.b) || !p.reply(m::QUEUE_OP, s, f, mono_ms() + 5000)) {
        fprintf(stderr, "linkpeer: QUEUE_OP %s %s got no reply\n", cmd, slot);
        return 1;
    }
    if (f.flags & kError)
        printf("linkpeer: QUEUE_OP %s %s rev %llu code %llu '%s'\n", cmd, slot, (unsigned long long)rev,
               (unsigned long long)num(f.body, tg::error::code), text(f.body, tg::error::text).c_str());
    else
        printf("linkpeer: QUEUE_OP %s %s rev %llu ok\n", cmd, slot, (unsigned long long)rev);
    return 0;
}

int pkg(Peer& p, const Frame& hello, const char* path, uint16_t& seq)
{
    std::string st;
    uint32_t size = 0;
    if (!read_trailer(path, st, size)) {
        fprintf(stderr, "linkpeer: %s has no trailer or its statement is over %zu bytes\n", path, kStatementCap);
        return 1;
    }
    std::string board = text(hello.body, tg::HELLO_reply::board);
    Bytes sha(kShaBytes);
    Writer w;
    w.str(tg::PKG_BEGIN::board, board)
        .u32(tg::PKG_BEGIN::size, size)
        .raw(tg::PKG_BEGIN::sha, sha.data(), sha.size())
        .str(tg::PKG_BEGIN::sig, st);
    uint16_t s = ++seq;
    Frame f;
    if (!p.send(m::PKG_BEGIN, kWant, s, w.b) || !p.reply(m::PKG_BEGIN, s, f, mono_ms() + 15000)) {
        fprintf(stderr, "linkpeer: PKG_BEGIN %s got no reply\n", path);
        return 1;
    }
    if (f.flags & kError)
        printf("linkpeer: PKG_BEGIN %s code %llu '%s'\n", path, (unsigned long long)num(f.body, tg::error::code),
               text(f.body, tg::error::text).c_str());
    else
        printf("linkpeer: PKG_BEGIN %s offset %llu\n", path,
               (unsigned long long)num(f.body, tg::PKG_BEGIN_reply::offset));
    return 0;
}

bool hex_bytes(const char* s, Bytes& out)
{
    if (strlen(s) != 2 * kShaBytes || strspn(s, "0123456789abcdefABCDEF") != 2 * kShaBytes)
        return false;
    out.resize(kShaBytes);
    for (size_t i = 0; i < kShaBytes; i++) {
        char two[3] = {s[2 * i], s[2 * i + 1], 0};
        out[i] = (uint8_t)strtoul(two, nullptr, 16);
    }
    return true;
}

struct Kind {
    const char* name;
    uint8_t begin, data, end, abort;
};
constexpr Kind kPkg{"PKG", m::PKG_BEGIN, m::PKG_DATA, m::PKG_END, m::PKG_ABORT};
constexpr Kind kBook{"BOOK", m::BOOK_BEGIN, m::BOOK_DATA, m::BOOK_END, m::BOOK_ABORT};
static_assert(tg::PKG_BEGIN_reply::offset == tg::BOOK_BEGIN_reply::offset &&
                  tg::PKG_DATA::offset == tg::BOOK_DATA::offset && tg::PKG_DATA::data == tg::BOOK_DATA::data &&
                  tg::PKG_END::sha == tg::BOOK_END::sha && tg::PKG_ABORT::offset == tg::BOOK_ABORT::offset &&
                  tg::PKG_ABORT::code == tg::BOOK_ABORT::code && pr::pkgChunk == pr::bookChunk,
              "a book goes over the link as a package does");

bool aborted(const Kind& k, const Frame& f, uint32_t at)
{
    if (f.type != k.abort)
        return false;
    printf("linkpeer: %s_ABORT at %llu code %llu, sent to %u\n", k.name,
           (unsigned long long)num(f.body, tg::PKG_ABORT::offset), (unsigned long long)num(f.body, tg::PKG_ABORT::code),
           at);
    return true;
}

int push_begin(Peer& p, const Kind& k, const Bytes& body, const char* path, uint16_t& seq, uint64_t& off)
{
    Frame f;
    for (int tries = 1;; tries++) {
        uint16_t s = ++seq;
        if (!p.send(k.begin, kWant, s, body) || !p.reply(k.begin, s, f, mono_ms() + 15000)) {
            fprintf(stderr, "linkpeer: %s_BEGIN %s got no reply\n", k.name, path);
            return 1;
        }
        if (!(f.flags & kError)) {
            off = num(f.body, tg::PKG_BEGIN_reply::offset);
            return 0;
        }
        uint64_t code = num(f.body, tg::error::code);
        printf("linkpeer: %s_BEGIN %s try %d of %d code %llu '%s' tag %s\n", k.name, path, tries, kBusyTries,
               (unsigned long long)code, text(f.body, tg::error::text).c_str(), tags(f.body).c_str());
        fflush(stdout);
        if (code != pr::err::busy)
            return 4;
        if (tries == kBusyTries)
            return 5;
        int64_t wait = mono_ms() + kBusyRetryMs;
        while (p.next(f, wait)) {
        }
    }
}

int push(Peer& p, const Kind& k, const Bytes& begin, const char* path, const Bytes& sha, uint32_t size, uint32_t limit,
         uint16_t& seq)
{
    uint64_t off = 0;
    int rc = push_begin(p, k, begin, path, seq, off);
    if (rc)
        return rc;
    if (off > size) {
        fprintf(stderr, "linkpeer: %s_BEGIN %s offset %llu over %u\n", k.name, path, (unsigned long long)off, size);
        return 4;
    }
    uint32_t at = (uint32_t)off, sent = 0;
    printf("linkpeer: %s_BEGIN %s offset %u of %u\n", k.name, path, at, size);
    FILE* in = fopen(path, "rb");
    if (!in || fseek(in, (long)at, SEEK_SET) != 0) {
        fprintf(stderr, "linkpeer: %s not read from %u: %s\n", path, at, strerror(errno));
        if (in)
            fclose(in);
        return 8;
    }
    Bytes buf((size_t)pr::pkgChunk);
    Frame f;
    while (at < size && (!limit || sent < limit)) {
        uint32_t n = std::min<uint32_t>((uint32_t)buf.size(), size - at);
        if (limit)
            n = std::min<uint32_t>(n, limit - sent);
        if (fread(buf.data(), 1, n, in) != n) {
            fprintf(stderr, "linkpeer: %s short read at %u\n", path, at);
            fclose(in);
            return 8;
        }
        Writer d;
        d.u32(tg::PKG_DATA::offset, at).raw(tg::PKG_DATA::data, buf.data(), n);
        if (!p.send(k.data, 0, ++seq, d.b)) {
            fprintf(stderr, "linkpeer: %s_DATA at %u not sent: %s\n", k.name, at, strerror(errno));
            fclose(in);
            return 1;
        }
        at += n;
        sent += n;
        for (int64_t until = mono_ms() + 1; p.next(f, until);)
            if (aborted(k, f, at)) {
                fclose(in);
                return 6;
            }
    }
    fclose(in);
    if (limit) {
        p.shut();
        for (int64_t until = mono_ms() + 10000; p.next(f, until);)
            if (aborted(k, f, at))
                return 6;
        printf("linkpeer: stopped at %u after %u bytes, no %s_END\n", at, sent, k.name);
        return 3;
    }
    Writer e;
    e.raw(tg::PKG_END::sha, sha.data(), sha.size());
    uint16_t s = ++seq;
    std::vector<Frame> pushes;
    if (!p.send(k.end, kWant, s, e.b) || !p.reply(k.end, s, f, mono_ms() + 60000, &pushes)) {
        fprintf(stderr, "linkpeer: %s_END %s got no reply\n", k.name, path);
        return 1;
    }
    for (const Frame& x : pushes)
        if (aborted(k, x, at))
            return 6;
    if (f.flags & kError) {
        uint64_t code = num(f.body, tg::error::code);
        printf("linkpeer: %s_END %s code %llu '%s' tag %s\n", k.name, path, (unsigned long long)code,
               text(f.body, tg::error::text).c_str(), tags(f.body).c_str());
        return code == pr::err::busy ? 5 : 7;
    }
    std::string where;
    if (k.end == m::BOOK_END)
        where = ", path '" + text(f.body, tg::BOOK_END_reply::path) + "' internal " +
                std::to_string(num(f.body, tg::BOOK_END_reply::internal));
    printf("linkpeer: %s_END %s stored, %u bytes%s\n", k.name, path, size, where.c_str());
    return 0;
}

int book(Peer& p, const Frame& hello, const char* path, const Bytes& sha, uint32_t limit, uint16_t& seq)
{
    uint64_t cap = num(hello.body, tg::HELLO_reply::bookMax);
    printf("linkpeer: bookMax %llu\n", (unsigned long long)cap);
    if (!cap) {
        fprintf(stderr, "linkpeer: the device takes no book\n");
        return 4;
    }
    struct stat st = {};
    bool drop = !path;
    if (!drop && (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
                  (uint64_t)st.st_size > UINT32_MAX)) {
        fprintf(stderr, "linkpeer: %s is no file of 1 byte to 4 GiB\n", path);
        return 8;
    }
    const char* slash = drop ? nullptr : strrchr(path, '/');
    std::string name = drop ? "" : slash ? slash + 1 : path;
    Writer w;
    w.str(tg::BOOK_BEGIN::name, name)
        .u32(tg::BOOK_BEGIN::size, (uint32_t)st.st_size)
        .raw(tg::BOOK_BEGIN::sha, sha.data(), sha.size());
    if (drop) {
        uint64_t off = 0;
        int rc = push_begin(p, kBook, w.b, "drop", seq, off);
        printf("linkpeer: BOOK_BEGIN drop %s\n", rc ? "refused" : "ok");
        return rc;
    }
    int rc = push(p, kBook, w.b, path, sha, (uint32_t)st.st_size, limit, seq);
    if (rc)
        return rc;
    fflush(stdout);
    Frame f;
    for (int64_t until = mono_ms() + kBookStateMs; p.next(f, until);)
        if (f.type == m::BOOK_STATE) {
            printf("linkpeer: BOOK_STATE '%s' state %llu '%s'\n", text(f.body, tg::BOOK_STATE::name).c_str(),
                   (unsigned long long)num(f.body, tg::BOOK_STATE::state), text(f.body, tg::BOOK_STATE::text).c_str());
            return 0;
        }
    if (p.closed()) {
        fprintf(stderr, "linkpeer: the device closed the session before BOOK_STATE\n");
        return 1;
    }
    printf("linkpeer: no BOOK_STATE in %lld ms\n", (long long)kBookStateMs);
    return 9;
}

}

int main(int argc, char** argv)
{
    bool eq_mode = argc > 2 && strcmp(argv[2], "eq") == 0, queue_mode = argc > 2 && strcmp(argv[2], "queue") == 0;
    bool push_mode = argc > 2 && strcmp(argv[2], "push") == 0, book_mode = argc > 2 && strcmp(argv[2], "book") == 0;
    bool drop_mode = argc == 4 && book_mode && strcmp(argv[3], "drop") == 0;
    if (argc < ((eq_mode || queue_mode || push_mode || (book_mode && !drop_mode)) ? 5 : 4)) {
        fprintf(stderr, "usage: funeos-linkpeer SOCKET VIEW KEY|@last [PARENT] [COUNT] [GAP_MS]\n"
                        "       funeos-linkpeer SOCKET pkg FILE\n"
                        "       funeos-linkpeer SOCKET push FILE SHA256 [STOP]\n"
                        "       funeos-linkpeer SOCKET book FILE SHA256 [STOP]\n"
                        "       funeos-linkpeer SOCKET book drop\n"
                        "       funeos-linkpeer SOCKET set KEY=VALUE\n"
                        "       funeos-linkpeer SOCKET eq OUTPUT on|off|KEY\n"
                        "       funeos-linkpeer SOCKET queue remove SLOT\n"
                        "       funeos-linkpeer SOCKET queue move SLOT TO\n"
                        "SOCKET is a unix socket path or HOST:PORT\n"
                        "push sends FILE from the unit's offset, then PKG_END\n"
                        "with STOP, STOP bytes from that offset and no PKG_END\n"
                        "book does the same for an epub file, then waits 2 minutes for BOOK_STATE\n"
                        "book drop removes the part of a book not sent whole\n"
                        "a busy unit gets 60 asks, 5 s apart\n"
                        "push exits 0 stored, 1 link, 2 usage, 3 stopped, 4 refused, 5 busy, 6 aborted, "
                        "7 not stored, 8 file\n"
                        "book exits the same, and 9 stored with no BOOK_STATE\n");
        return 2;
    }
    Bytes sha;
    std::string st;
    uint32_t size = 0, limit = 0;
    if (push_mode || (book_mode && !drop_mode)) {
        char* end = nullptr;
        unsigned long long cut = argc > 5 ? strtoull(argv[5], &end, 10) : 0;
        if (!hex_bytes(argv[4], sha) || (argc > 5 && (!*argv[5] || *end || !cut || cut > UINT32_MAX))) {
            fprintf(stderr, "linkpeer: %s takes FILE, its SHA256 in hex and a byte count above 0\n", argv[2]);
            return 2;
        }
        limit = (uint32_t)cut;
        if (push_mode && !read_trailer(argv[3], st, size)) {
            fprintf(stderr, "linkpeer: %s has no trailer or its statement is over %zu bytes\n", argv[3], kStatementCap);
            return 8;
        }
    }
    bool pkg_mode = strcmp(argv[2], "pkg") == 0, set_mode = strcmp(argv[2], "set") == 0;
    uint64_t features = pkg_mode || set_mode || push_mode ? kRich
                        : eq_mode                         ? kFeatures | 1ull << pr::feature::eq
                        : queue_mode                      ? kFeatures | 1ull << pr::feature::queue
                                                          : kFeatures;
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
        .u64(tg::HELLO::features, features);
    Frame f;
    uint16_t seq = 1;
    if (!p.send(m::HELLO, kWant, seq, h.b) || !p.reply(m::HELLO, seq, f, mono_ms() + 5000) || (f.flags & kError)) {
        fprintf(stderr, "linkpeer: no HELLO reply\n");
        return 1;
    }
    if ((pkg_mode || set_mode || push_mode) && !rich(p, f))
        return 1;
    if (pkg_mode)
        return pkg(p, f, argv[3], seq);
    if (push_mode) {
        Writer w;
        w.str(tg::PKG_BEGIN::board, text(f.body, tg::HELLO_reply::board))
            .u32(tg::PKG_BEGIN::size, size)
            .raw(tg::PKG_BEGIN::sha, sha.data(), sha.size())
            .str(tg::PKG_BEGIN::sig, st);
        return push(p, kPkg, w.b, argv[3], sha, size, limit, seq);
    }
    if (book_mode)
        return book(p, f, drop_mode ? nullptr : argv[3], sha, limit, seq);
    if (set_mode)
        return set(p, argv[3], seq);
    if (eq_mode)
        return eq(p, argv[3], argv[4], seq);
    if (queue_mode)
        return queue_op(p, argv[3], argv[4], argc > 5 ? argv[5] : nullptr, seq);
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
            if (p.closed())
                fprintf(stderr, "linkpeer: the device closed the session at request %d\n", i);
            else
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
        if (gap > 0 && i + 1 < count && !p.idle(mono_ms() + gap)) {
            fprintf(stderr, "linkpeer: the device closed the session after request %d\n", i);
            return 1;
        }
    }
    printf("linkpeer: done, %d of %d answered with an error\n", bad, count);
    return 0;
}
