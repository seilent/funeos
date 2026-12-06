#include "bip.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>

namespace fd {

const uint8_t kBipTarget[16] = {0x71, 0x63, 0xDD, 0x54, 0x4A, 0x7E, 0x11, 0xE2,
                                0xB4, 0x7C, 0x00, 0x50, 0xC2, 0x49, 0x00, 0x48};

namespace {

const char kThumb[] = "x-bt/img-thm";
const size_t kHeaderCap = 64;

int64_t now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

std::vector<uint8_t> packet(uint8_t op, const uint32_t* conn)
{
    std::vector<uint8_t> v = {op, 0, 0};
    if (conn) {
        v.push_back(kObexConnectionId);
        obex_put32(v, *conn);
    }
    return v;
}

}

void obex_put16(std::vector<uint8_t>& v, uint16_t x)
{
    v.push_back(uint8_t(x >> 8));
    v.push_back(uint8_t(x));
}

void obex_put32(std::vector<uint8_t>& v, uint32_t x)
{
    obex_put16(v, uint16_t(x >> 16));
    obex_put16(v, uint16_t(x));
}

std::vector<uint8_t> obex_done(std::vector<uint8_t> v)
{
    v[1] = uint8_t(v.size() >> 8);
    v[2] = uint8_t(v.size());
    return v;
}

const ObexHeader* ObexPacket::find(uint8_t id) const
{
    for (auto& h : headers)
        if (h.id == id)
            return &h;
    return nullptr;
}

bool obex_parse(const uint8_t* p, size_t n, bool connect, ObexPacket& out)
{
    out = ObexPacket();
    if (connect && n == 3)
        connect = false;
    size_t i = connect ? 7 : 3;
    if (n < i || size_t(p[1] << 8 | p[2]) != n)
        return false;
    out.code = p[0];
    if (connect) {
        out.version = p[3];
        out.flags = p[4];
        out.max_packet = uint16_t(p[5] << 8 | p[6]);
    }
    while (i < n) {
        ObexHeader h;
        h.id = p[i];
        int kind = h.id >> 6;
        if (kind < 2) {
            if (i + 3 > n)
                return false;
            size_t len = size_t(p[i + 1] << 8 | p[i + 2]);
            if (len < 3 || len > n - i)
                return false;
            h.data = p + i + 3;
            h.size = len - 3;
            i += len;
        } else if (kind == 2) {
            if (i + 2 > n)
                return false;
            h.value = p[i + 1];
            i += 2;
        } else {
            if (i + 5 > n)
                return false;
            h.value = uint32_t(p[i + 1]) << 24 | uint32_t(p[i + 2]) << 16 | uint32_t(p[i + 3]) << 8 | p[i + 4];
            i += 5;
        }
        if (out.headers.size() >= kHeaderCap)
            return false;
        out.headers.push_back(h);
    }
    return true;
}

std::vector<uint8_t> obex_connect(uint16_t max_packet)
{
    std::vector<uint8_t> v = {kObexConnect, 0, 0, 0x10, 0x00};
    obex_put16(v, max_packet);
    v.push_back(kObexTarget);
    obex_put16(v, 3 + sizeof kBipTarget);
    v.insert(v.end(), kBipTarget, kBipTarget + sizeof kBipTarget);
    return obex_done(v);
}

std::vector<uint8_t> obex_get(const uint32_t* conn, const std::string& handle)
{
    std::vector<uint8_t> v = packet(kObexGet, conn);
    if (!handle.empty()) {
        v.push_back(kObexType);
        obex_put16(v, uint16_t(3 + sizeof kThumb));
        v.insert(v.end(), kThumb, kThumb + sizeof kThumb);
        v.push_back(kObexImgHandle);
        obex_put16(v, uint16_t(3 + 2 * (handle.size() + 1)));
        for (char c : handle)
            obex_put16(v, uint8_t(c));
        obex_put16(v, 0);
    }
    return obex_done(v);
}

std::vector<uint8_t> obex_abort(const uint32_t* conn) { return obex_done(packet(kObexAbort, conn)); }

std::vector<uint8_t> obex_disconnect(const uint32_t* conn) { return obex_done(packet(kObexDisconnect, conn)); }

bool bip_handle_ok(const std::string& h)
{
    return h.size() == 7 && std::all_of(h.begin(), h.end(), [](char c) { return c >= '0' && c <= '9'; });
}

BipSession::BipSession(int fd, size_t max_packet, BipTimes t, int stop)
    : fd_(fd), stop_(stop), max_(uint16_t(std::max<size_t>(255, std::min<size_t>(max_packet, kBipBuffer - 1)))), t_(t),
      buf_(kBipBuffer)
{
    body_.reserve(kBipBodyCap);
}

bool BipSession::fail(const char* why)
{
    alive_ = false;
    busy_ = false;
    outstanding_ = false;
    error_ = why;
    return false;
}

bool BipSession::send(const std::vector<uint8_t>& p)
{
    int64_t until = now_ms() + t_.response_ms;
    for (;;) {
        ssize_t w = ::send(fd_, p.data(), p.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w == ssize_t(p.size()))
            return true;
        if (w >= 0 || (errno != EAGAIN && errno != EINTR))
            return fail("send");
        int64_t left = until - now_ms();
        if (left <= 0)
            return fail("send timeout");
        pollfd q[2] = {{fd_, POLLOUT, 0}, {stop_, POLLIN, 0}};
        if (poll(q, 2, int(left)) > 0 && q[1].revents)
            return fail(strerror(ECANCELED));
    }
}

bool BipSession::request(const std::vector<uint8_t>& p)
{
    if (!send(p))
        return false;
    outstanding_ = true;
    response_at_ = now_ms() + t_.response_ms;
    return true;
}

int BipSession::receive(int wake, ObexPacket& out, bool connect)
{
    for (;;) {
        int64_t now = now_ms(), until = response_at_;
        if (busy_ && get_at_ < until)
            until = get_at_;
        if (now >= until) {
            fail("timeout");
            return -1;
        }
        pollfd q[3] = {{fd_, POLLIN, 0}, {wake, POLLIN, 0}, {stop_, POLLIN, 0}};
        int r = poll(q, 3, int(until - now));
        if (r < 0 && errno != EINTR) {
            fail("poll");
            return -1;
        }
        if (r <= 0)
            continue;
        if (q[2].revents) {
            fail(strerror(ECANCELED));
            return -1;
        }
        if (!q[0].revents) {
            if (q[1].revents)
                return 0;
            continue;
        }
        iovec io = {buf_.data(), buf_.size()};
        msghdr m = {};
        m.msg_iov = &io;
        m.msg_iovlen = 1;
        ssize_t n = recvmsg(fd_, &m, MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            continue;
        if (n < 0) {
            fail("recv");
            return -1;
        }
        if (n == 0) {
            fail("closed");
            return -1;
        }
        if (m.msg_flags & MSG_TRUNC) {
            fail("truncated");
            return -1;
        }
        if (size_t(n) > max_) {
            fail("over max packet");
            return -1;
        }
        if (!obex_parse(buf_.data(), size_t(n), connect, out)) {
            fail("bad packet");
            return -1;
        }
        return 1;
    }
}

bool BipSession::connect()
{
    if (!alive_ || busy_ || outstanding_ || !request(obex_connect(max_)))
        return false;
    ObexPacket r;
    if (receive(-1, r, true) <= 0)
        return false;
    outstanding_ = false;
    code_ = r.code;
    if (r.code != kObexOk)
        return fail("connect refused");
    if (r.max_packet < 255)
        return fail("peer max packet");
    peer_max_ = r.max_packet;
    if (const ObexHeader* h = r.find(kObexConnectionId)) {
        has_conn_ = true;
        conn_ = h->value;
    }
    return true;
}

bool BipSession::start(const std::string& handle)
{
    if (!alive_ || busy_ || outstanding_ || !bip_handle_ok(handle))
        return false;
    busy_ = true;
    oversize_ = false;
    code_ = 0;
    body_.clear();
    get_at_ = now_ms() + t_.get_ms;
    return request(obex_get(id(), handle));
}

BipSession::Step BipSession::step(int wake)
{
    if (!alive_ || !busy_ || !outstanding_) {
        fail("no request");
        return Fail;
    }
    ObexPacket r;
    int k = receive(wake, r, false);
    if (k < 0)
        return Fail;
    if (k == 0)
        return Woken;
    outstanding_ = false;
    for (auto& h : r.headers) {
        if ((h.id != kObexBody && h.id != kObexEndOfBody) || oversize_)
            continue;
        if (body_.size() + h.size > kBipBodyCap) {
            oversize_ = true;
            body_.clear();
            continue;
        }
        body_.insert(body_.end(), h.data, h.data + h.size);
    }
    if (r.code == kObexContinue) {
        if (!oversize_)
            return More;
        return abort() ? Done : Fail;
    }
    code_ = r.code;
    busy_ = false;
    return Done;
}

bool BipSession::next()
{
    if (!alive_ || !busy_ || outstanding_)
        return false;
    return request(obex_get(id(), ""));
}

bool BipSession::abort()
{
    if (!alive_ || !busy_ || outstanding_)
        return false;
    busy_ = false;
    code_ = 0;
    body_.clear();
    if (!request(obex_abort(id())))
        return false;
    ObexPacket r;
    if (receive(-1, r, false) <= 0)
        return false;
    outstanding_ = false;
    return true;
}

void BipSession::disconnect()
{
    if (!alive_ || outstanding_) {
        alive_ = false;
        return;
    }
    busy_ = false;
    std::vector<uint8_t> p = obex_disconnect(id());
    if (send(p)) {
        outstanding_ = true;
        response_at_ = now_ms() + t_.disconnect_ms;
        ObexPacket r;
        receive(-1, r, false);
    }
    alive_ = false;
    outstanding_ = false;
}

BipSession::Step BipSession::get(const std::string& handle)
{
    if (!start(handle))
        return Fail;
    for (;;) {
        Step s = step();
        if (s != More)
            return s;
        if (!next())
            return Fail;
    }
}

}
