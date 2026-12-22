#include "sdp.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "l2cap.h"

namespace fd {

namespace {

const uint16_t kSdpPsm = 1;
const int kMaxNodes = 2048;
const size_t kMaxLists = 16384;
const uint8_t kMaxCont = 16;

int64_t now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

bool parse(const uint8_t*& p, const uint8_t* end, SdpDe& out, int depth, int& nodes)
{
    if (p >= end || depth > 8 || ++nodes > kMaxNodes)
        return false;
    uint8_t h = *p++;
    out.type = h >> 3;
    int si = h & 7;
    size_t len = 0;
    if (out.type == 0) {
        len = 0;
    } else if (si < 5) {
        len = size_t(1) << si;
    } else {
        size_t k = size_t(1) << (si - 5);
        if (size_t(end - p) < k)
            return false;
        for (size_t i = 0; i < k; i++)
            len = len << 8 | *p++;
    }
    if (size_t(end - p) < len)
        return false;
    const uint8_t* e = p + len;
    if (out.type == 6 || out.type == 7) {
        while (p < e) {
            SdpDe c;
            if (!parse(p, e, c, depth + 1, nodes))
                return false;
            out.seq.push_back(std::move(c));
        }
        return true;
    }
    if (out.type == 4 || out.type == 8)
        out.text.assign((const char*)p, len);
    else if (out.type == 3 && len == 16)
        out.u = uint64_t(p[2]) << 8 | p[3];
    else
        for (size_t i = 0; i < len && i < 8; i++)
            out.u = out.u << 8 | p[i];
    p = e;
    return true;
}

}

bool sdp_parse(const uint8_t*& p, const uint8_t* end, SdpDe& out)
{
    int nodes = 0;
    return parse(p, end, out, 0, nodes);
}

std::map<uint16_t, SdpDe> sdp_attrs(const SdpDe& rec)
{
    std::map<uint16_t, SdpDe> m;
    for (size_t i = 0; i + 1 < rec.seq.size(); i += 2)
        m[uint16_t(rec.seq[i].u)] = rec.seq[i + 1];
    return m;
}

uint16_t sdp_obex_psm(const std::map<uint16_t, SdpDe>& a)
{
    auto it = a.find(0x000D);
    if (it == a.end())
        return 0;
    uint16_t psm = 0;
    for (auto& stack : it->second.seq)
        if (stack.seq.size() > 1 && stack.seq[0].seq.size() > 1 && stack.seq[0].seq[0].u == 0x0100 &&
            !stack.seq[1].seq.empty() && stack.seq[1].seq[0].u == 0x0008)
            psm = uint16_t(stack.seq[0].seq[1].u);
    return (psm & 0x0101) == 0x0001 && psm >= 0x1001 ? psm : 0;
}

bool sdp_is_tg(const std::map<uint16_t, SdpDe>& a)
{
    auto it = a.find(0x0001);
    if (it == a.end())
        return false;
    for (auto& u : it->second.seq)
        if (u.u == 0x110C)
            return true;
    return false;
}

bool sdp_tg_query(int fd, int timeout_ms, std::vector<uint8_t>& lists, std::string& why, int stop)
{
    lists.clear();
    why.clear();
    int64_t end = now_ms() + timeout_ms;
    std::vector<uint8_t> cont = {0};
    for (int round = 0; round < 32; round++) {
        std::vector<uint8_t> q = {0x06, 0x00, uint8_t(round + 1), 0, 0, 0x35, 0x03, 0x19, 0x11, 0x0C, 0xFF, 0xFF,
                                  0x35, 0x09, 0x09, 0x00, 0x09, 0x09, 0x00, 0x0D, 0x09, 0x03, 0x11};
        q.insert(q.end(), cont.begin(), cont.end());
        q[3] = uint8_t((q.size() - 5) >> 8);
        q[4] = uint8_t(q.size() - 5);
        if (send(fd, q.data(), q.size(), MSG_NOSIGNAL) != ssize_t(q.size())) {
            why = std::string("send: ") + strerror(errno);
            return false;
        }
        pollfd pf[2] = {{fd, POLLIN, 0}, {stop, POLLIN, 0}};
        uint8_t buf[4096];
        int r = 0;
        int64_t left = end - now_ms();
        while (left > 0 && (r = poll(pf, 2, int(left))) < 0 && errno == EINTR)
            left = end - now_ms();
        if (r > 0 && pf[1].revents) {
            why = strerror(ECANCELED);
            return false;
        }
        iovec io = {buf, sizeof buf};
        msghdr m = {};
        m.msg_iov = &io;
        m.msg_iovlen = 1;
        ssize_t n = left > 0 && r > 0 && pf[0].revents ? recvmsg(fd, &m, 0) : -1;
        if (n > 0 && (m.msg_flags & MSG_TRUNC)) {
            why = "reply truncated";
            return false;
        }
        if (n < 7 || buf[0] != 0x07) {
            char b[64];
            snprintf(b, sizeof b, "reply %zd bytes pdu 0x%02x", n, n > 0 ? buf[0] : 0);
            why = b;
            return false;
        }
        size_t count = size_t(buf[5] << 8 | buf[6]);
        if (buf[1] != q[1] || buf[2] != q[2] || size_t(buf[3] << 8 | buf[4]) != size_t(n) - 5 ||
            7 + count + 1 > size_t(n) || buf[7 + count] > kMaxCont || 7 + count + 1 + buf[7 + count] != size_t(n) ||
            lists.size() + count > kMaxLists) {
            why = "bad reply";
            return false;
        }
        lists.insert(lists.end(), buf + 7, buf + 7 + count);
        uint8_t cl = buf[7 + count];
        cont.assign(buf + 7 + count, buf + 7 + count + 1 + cl);
        if (!cl)
            return true;
    }
    why = "too many rounds";
    return false;
}

uint16_t sdp_lists_psm(const std::vector<uint8_t>& lists)
{
    const uint8_t* p = lists.data();
    SdpDe top;
    if (!sdp_parse(p, lists.data() + lists.size(), top))
        return 0;
    for (auto& rec : top.seq)
        if (uint16_t psm = sdp_obex_psm(sdp_attrs(rec)))
            return psm;
    return 0;
}

uint16_t bt_sdp_obex_psm(const std::string& address, int timeout_ms, std::string& why, int stop)
{
    why.clear();
    int64_t end = now_ms() + timeout_ms;
    L2capInfo li;
    int fd = bt_l2cap_connect(address, kSdpPsm, false, timeout_ms, li, stop);
    if (fd < 0) {
        why = std::string("connect: ") + strerror(li.error);
        return 0;
    }
    std::vector<uint8_t> lists;
    int64_t left = end - now_ms();
    bool ok = left > 0 && sdp_tg_query(fd, int(left), lists, why, stop);
    close(fd);
    if (!ok) {
        if (why.empty())
            why = "timeout";
        return 0;
    }
    uint16_t psm = sdp_lists_psm(lists);
    if (!psm)
        why = "no cover art psm";
    return psm;
}

}
