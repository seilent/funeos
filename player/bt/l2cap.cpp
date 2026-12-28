#include "l2cap.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <endian.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

namespace fd {

namespace {

const int kAfBluetooth = 31;
const int kProtoL2cap = 0;
const int kProtoHci = 1;
const int kSolBluetooth = 274;
const int kBtSecurity = 4;
const uint8_t kSecurityLow = 1;
const uint8_t kSecurityMedium = 2;
const int kSolL2cap = 6;
const int kL2capOptions = 1;
const uint8_t kModeErtm = 3;
const uint16_t kMtu = 32767;
const uint16_t kChannelRaw = 0;
const uint8_t kAclLink = 1;
const uint16_t kConnected = 1;
const uint32_t kLinkAuth = 0x0002;
const uint32_t kLinkEncrypt = 0x0004;
const unsigned long kGetConnInfo = _IOR('H', 213, int);
const int kSolHci = 0;
const int kHciFilter = 2;
const uint8_t kCommandPkt = 0x01;
const uint8_t kEventPkt = 0x04;
const uint8_t kEvConnComplete = 0x03;
const uint8_t kEvDisconnComplete = 0x05;
const uint8_t kEvCmdStatus = 0x0f;
const uint8_t kEvModeChange = 0x14;
const uint16_t kOpSniff = 0x0803;
const uint16_t kOpExitSniff = 0x0804;
const uint16_t kSniffMax = 800;
const uint16_t kSniffMin = 80;
const uint16_t kSniffAttempt = 4;
const uint16_t kSniffTimeout = 1;

struct __attribute__((packed)) Bdaddr {
    uint8_t b[6];
};

struct SockaddrL2 {
    sa_family_t family;
    unsigned short psm;
    Bdaddr bdaddr;
    unsigned short cid;
    uint8_t type;
};

struct SockaddrHci {
    sa_family_t family;
    unsigned short dev;
    unsigned short channel;
};

struct Security {
    uint8_t level;
    uint8_t key_size;
};

struct Options {
    uint16_t omtu;
    uint16_t imtu;
    uint16_t flush_to;
    uint8_t mode;
    uint8_t fcs;
    uint8_t max_tx;
    uint16_t txwin_size;
};

struct ConnInfo {
    uint16_t handle;
    Bdaddr bdaddr;
    uint8_t type;
    uint8_t out;
    uint16_t state;
    uint32_t link_mode;
};

struct ConnInfoReq {
    Bdaddr bdaddr;
    uint8_t type;
    ConnInfo info[1];
    uint8_t spare[256];
};

struct HciFilter {
    uint32_t type_mask;
    uint32_t event_mask[2];
    uint16_t opcode;
};

std::string address_text(const uint8_t* b)
{
    char a[18];
    snprintf(a, sizeof a, "%02X:%02X:%02X:%02X:%02X:%02X", b[5], b[4], b[3], b[2], b[1], b[0]);
    return a;
}

uint16_t handle_of(const uint8_t* p) { return uint16_t((p[0] | p[1] << 8) & 0x0fff); }

int hci_events(uint32_t events)
{
    int s = socket(kAfBluetooth, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, kProtoHci);
    if (s < 0)
        return -1;
    SockaddrHci a = {};
    a.family = kAfBluetooth;
    a.dev = 0;
    a.channel = kChannelRaw;
    HciFilter f = {};
    f.type_mask = 1u << kEventPkt;
    f.event_mask[0] = events;
    if (bind(s, (sockaddr*)&a, sizeof a) < 0 || setsockopt(s, kSolHci, kHciFilter, &f, sizeof f) < 0) {
        int e = errno;
        close(s);
        errno = e;
        return -1;
    }
    return s;
}

int fail(int s, L2capInfo& info, int e)
{
    info.error = e;
    if (s >= 0)
        close(s);
    return -1;
}

bool acl_info(const std::string& address, ConnInfo& out)
{
    ConnInfoReq req = {};
    if (!bt_bdaddr(address, req.bdaddr.b))
        return false;
    req.type = kAclLink;
    int s = socket(kAfBluetooth, SOCK_RAW | SOCK_CLOEXEC, kProtoHci);
    if (s < 0)
        return false;
    SockaddrHci a = {};
    a.family = kAfBluetooth;
    a.dev = 0;
    a.channel = kChannelRaw;
    bool up = bind(s, (sockaddr*)&a, sizeof a) == 0 && ioctl(s, kGetConnInfo, &req) == 0;
    close(s);
    if (!up || memcmp(req.info[0].bdaddr.b, req.bdaddr.b, 6) || req.info[0].type != kAclLink ||
        req.info[0].state != kConnected)
        return false;
    out = req.info[0];
    return true;
}

}

bool bt_bdaddr(const std::string& s, uint8_t out[6])
{
    unsigned v[6];
    char tail;
    if (s.size() != 17 || sscanf(s.c_str(), "%2x:%2x:%2x:%2x:%2x:%2x%c", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5],
                                 &tail) != 6)
        return false;
    for (int i = 0; i < 6; i++)
        out[i] = uint8_t(v[5 - i]);
    return true;
}

bool bt_acl_up(const std::string& address)
{
    ConnInfo c = {};
    return acl_info(address, c);
}

bool bt_acl_handle(const std::string& address, uint16_t& handle)
{
    ConnInfo c = {};
    if (!acl_info(address, c))
        return false;
    handle = c.handle;
    return true;
}

int bt_hci_open() { return hci_events((1u << kEvCmdStatus) | (1u << kEvModeChange)); }

int bt_hci_links() { return hci_events((1u << kEvConnComplete) | (1u << kEvDisconnComplete)); }

bool bt_hci_sniff(int fd, uint16_t handle, bool on)
{
    uint16_t op = on ? kOpSniff : kOpExitSniff;
    uint16_t v[5] = {handle, kSniffMax, kSniffMin, kSniffAttempt, kSniffTimeout};
    int n = on ? 10 : 2;
    uint8_t p[14];
    p[0] = kCommandPkt;
    p[1] = uint8_t(op);
    p[2] = uint8_t(op >> 8);
    p[3] = uint8_t(n);
    for (int i = 0; i < n / 2; i++) {
        p[4 + 2 * i] = uint8_t(v[i]);
        p[5 + 2 * i] = uint8_t(v[i] >> 8);
    }
    return write(fd, p, 4 + n) == 4 + n;
}

int bt_hci_read(int fd, BtHciEvent& e)
{
    uint8_t b[260];
    ssize_t n = read(fd, b, sizeof b);
    if (n <= 0)
        return -1;
    if (n < 3 || b[0] != kEventPkt || b[2] + 3 > n)
        return 0;
    const uint8_t* p = b + 3;
    e = BtHciEvent();
    if (b[1] == kEvCmdStatus && b[2] >= 4) {
        uint16_t op = uint16_t(p[2] | p[3] << 8);
        if (op != kOpSniff && op != kOpExitSniff)
            return 0;
        e.type = op == kOpSniff ? BtHciEvent::SniffStatus : BtHciEvent::ExitStatus;
        e.status = p[0];
        return 1;
    }
    if (b[1] == kEvModeChange && b[2] >= 6) {
        e.type = BtHciEvent::ModeChange;
        e.status = p[0];
        e.handle = handle_of(p + 1);
        e.mode = p[3];
        e.interval = uint16_t(p[4] | p[5] << 8);
        return 1;
    }
    if (b[1] == kEvConnComplete && b[2] >= 10) {
        e.type = BtHciEvent::LinkUp;
        e.status = p[0];
        e.handle = handle_of(p + 1);
        e.address = address_text(p + 3);
        return 1;
    }
    if (b[1] == kEvDisconnComplete && b[2] >= 4) {
        e.type = BtHciEvent::LinkEnd;
        e.status = p[0];
        e.handle = handle_of(p + 1);
        e.reason = p[3];
        return 1;
    }
    return 0;
}

bool bt_acl_auth(const std::string& address, bool& listed)
{
    ConnInfo c = {};
    listed = acl_info(address, c);
    return listed && (c.link_mode & kLinkAuth);
}

bool bt_acl_encrypted(const std::string& address)
{
    ConnInfo c = {};
    return acl_info(address, c) && (c.link_mode & kLinkEncrypt);
}

int bt_l2cap_connect(const std::string& address, uint16_t psm, bool ertm, int timeout_ms, L2capInfo& info, int stop)
{
    info = L2capInfo();
    SockaddrL2 dst = {};
    if (!bt_bdaddr(address, dst.bdaddr.b))
        return fail(-1, info, EINVAL);
    int s = socket(kAfBluetooth, SOCK_SEQPACKET | SOCK_CLOEXEC, kProtoL2cap);
    if (s < 0)
        return fail(-1, info, errno);
    SockaddrL2 src = {};
    src.family = kAfBluetooth;
    if (bind(s, (sockaddr*)&src, sizeof src) < 0)
        return fail(s, info, errno);
    Security sec = {kSecurityLow, 0};
    if (setsockopt(s, kSolBluetooth, kBtSecurity, &sec, sizeof sec) < 0)
        return fail(s, info, errno);
    Options o = {};
    socklen_t ol = sizeof o;
    if (ertm) {
        if (getsockopt(s, kSolL2cap, kL2capOptions, &o, &ol) < 0)
            return fail(s, info, errno);
        o.mode = kModeErtm;
        o.imtu = kMtu;
        o.omtu = kMtu;
        if (setsockopt(s, kSolL2cap, kL2capOptions, &o, sizeof o) < 0)
            return fail(s, info, errno);
    }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    dst.family = kAfBluetooth;
    dst.psm = htole16(psm);
    if (connect(s, (sockaddr*)&dst, sizeof dst) < 0) {
        if (errno != EINPROGRESS && errno != EAGAIN)
            return fail(s, info, errno);
        pollfd p[2] = {{s, POLLOUT, 0}, {stop, POLLIN, 0}};
        timespec t0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        int r, left = timeout_ms;
        while ((r = poll(p, 2, left)) < 0 && errno == EINTR) {
            timespec t;
            clock_gettime(CLOCK_MONOTONIC, &t);
            left = timeout_ms - int((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000);
            if (left < 0)
                left = 0;
        }
        if (r <= 0)
            return fail(s, info, r == 0 ? ETIMEDOUT : errno);
        if (p[1].revents)
            return fail(s, info, ECANCELED);
        int e = 0;
        socklen_t el = sizeof e;
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &el) < 0)
            e = errno;
        if (e)
            return fail(s, info, e);
    }
    ol = sizeof o;
    if (getsockopt(s, kSolL2cap, kL2capOptions, &o, &ol) < 0)
        return fail(s, info, errno);
    info.imtu = o.imtu;
    info.omtu = o.omtu;
    info.mode = o.mode;
    return s;
}

int bt_l2cap_listen(uint16_t psm, L2capInfo& info)
{
    info = L2capInfo();
    int s = socket(kAfBluetooth, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, kProtoL2cap);
    if (s < 0)
        return fail(-1, info, errno);
    SockaddrL2 a = {};
    a.family = kAfBluetooth;
    a.psm = htole16(psm);
    if (bind(s, (sockaddr*)&a, sizeof a) < 0)
        return fail(s, info, errno);
    Security sec = {kSecurityMedium, 0};
    if (setsockopt(s, kSolBluetooth, kBtSecurity, &sec, sizeof sec) < 0)
        return fail(s, info, errno);
    Options o = {};
    socklen_t ol = sizeof o;
    if (getsockopt(s, kSolL2cap, kL2capOptions, &o, &ol) < 0)
        return fail(s, info, errno);
    o.mode = kModeErtm;
    o.imtu = kMtu;
    o.omtu = kMtu;
    if (setsockopt(s, kSolL2cap, kL2capOptions, &o, sizeof o) < 0 || listen(s, 1) < 0)
        return fail(s, info, errno);
    return s;
}

int bt_l2cap_accept(int fd, std::string& address, L2capInfo& info)
{
    info = L2capInfo();
    SockaddrL2 a = {};
    socklen_t al = sizeof a;
    int s = accept4(fd, (sockaddr*)&a, &al, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (s < 0)
        return fail(-1, info, errno);
    address = address_text(a.bdaddr.b);
    Options o = {};
    socklen_t ol = sizeof o;
    if (getsockopt(s, kSolL2cap, kL2capOptions, &o, &ol) < 0)
        return fail(s, info, errno);
    info.imtu = o.imtu;
    info.omtu = o.omtu;
    info.mode = o.mode;
    return s;
}

}
