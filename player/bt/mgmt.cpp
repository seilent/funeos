#include "mgmt.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/socket.h>
#include <unistd.h>

#include "../con/proto.h"

namespace fd {

namespace {

const int kAfBluetooth = 31;
const int kProtoHci = 1;
const uint16_t kDevNone = 0xffff;
const uint16_t kChannelControl = 3;
const uint16_t kOpFast = 0x0008;
const uint16_t kEvComplete = 0x0001;
const uint16_t kEvStatus = 0x0002;
const uint16_t kEvNewLinkKey = 0x0009;
const uint16_t kNewLinkKeyLen = 26;
const uint16_t kEvAuthFailed = 0x0011;
const uint16_t kAuthFailedLen = 8;
const uint16_t kEvDisconnected = 0x000C;
const uint16_t kDisconnectedLen = 8;
const uint16_t kIndex = 0;
const int kStatusBusy = 0x0a;

struct SockaddrHci {
    sa_family_t family;
    unsigned short dev;
    unsigned short channel;
};

uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }

}

std::vector<uint8_t> bt_mgmt_fast(bool on)
{
    return {uint8_t(kOpFast), uint8_t(kOpFast >> 8), uint8_t(kIndex), uint8_t(kIndex >> 8), 1, 0, uint8_t(on ? 1 : 0)};
}

int bt_mgmt_status(const uint8_t* p, size_t n)
{
    if (n < 9)
        return -1;
    uint16_t ev = le16(p), len = le16(p + 4);
    if ((ev != kEvComplete && ev != kEvStatus) || len < 3 || n < size_t(6 + len) || le16(p + 6) != kOpFast)
        return -1;
    return p[8];
}

bool bt_mgmt_key(const uint8_t* p, size_t n, std::string& address, bool& stored, int& type)
{
    if (n < size_t(6 + kNewLinkKeyLen))
        return false;
    uint16_t ev = le16(p), len = le16(p + 4);
    if (ev != kEvNewLinkKey || le16(p + 2) != kIndex || len < kNewLinkKeyLen || n < size_t(6 + len))
        return false;
    char a[18];
    snprintf(a, sizeof a, "%02X:%02X:%02X:%02X:%02X:%02X", p[12], p[11], p[10], p[9], p[8], p[7]);
    address = a;
    stored = p[6] != 0;
    type = p[14];
    return true;
}

bool bt_mgmt_failed(const uint8_t* p, size_t n, std::string& address)
{
    if (n < size_t(6 + kAuthFailedLen))
        return false;
    uint16_t ev = le16(p), len = le16(p + 4);
    if (ev != kEvAuthFailed || le16(p + 2) != kIndex || len < kAuthFailedLen || n < size_t(6 + len))
        return false;
    char a[18];
    snprintf(a, sizeof a, "%02X:%02X:%02X:%02X:%02X:%02X", p[11], p[10], p[9], p[8], p[7], p[6]);
    address = a;
    return true;
}

bool bt_mgmt_down(const uint8_t* p, size_t n, std::string& address)
{
    if (n < size_t(6 + kDisconnectedLen))
        return false;
    uint16_t ev = le16(p), len = le16(p + 4);
    if (ev != kEvDisconnected || le16(p + 2) != kIndex || len < kDisconnectedLen || n < size_t(6 + len))
        return false;
    char a[18];
    snprintf(a, sizeof a, "%02X:%02X:%02X:%02X:%02X:%02X", p[11], p[10], p[9], p[8], p[7], p[6]);
    address = a;
    return true;
}

bool BtMgmt::open()
{
    if (fd_ >= 0)
        return true;
    int s = socket(kAfBluetooth, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, kProtoHci);
    if (s < 0) {
        int e = errno;
        if (failed_ != e)
            printf("funeos: bluetooth mgmt socket failed: %s\n", strerror(e));
        failed_ = e;
        errno = e;
        return false;
    }
    SockaddrHci a = {};
    a.family = kAfBluetooth;
    a.dev = kDevNone;
    a.channel = kChannelControl;
    if (bind(s, (sockaddr*)&a, sizeof a) < 0) {
        int e = errno;
        ::close(s);
        if (failed_ != e)
            printf("funeos: bluetooth mgmt socket failed: %s\n", strerror(e));
        failed_ = e;
        errno = e;
        return false;
    }
    fd_ = s;
    failed_ = 0;
    return true;
}

void BtMgmt::close()
{
    if (fd_ >= 0)
        ::close(fd_);
    fd_ = -1;
    want_ = sent_ = confirmed_ = -1;
    waiting_ = retried_ = false;
}

void BtMgmt::want(bool on, int64_t now)
{
    want_ = on ? 1 : 0;
    if (waiting_ && now - sent_at_ >= kBtMgmtWaitMs) {
        waiting_ = retried_ = false;
        printf("funeos: bluetooth fast connectable %d no reply\n", sent_);
    }
    if (!waiting_ && want_ != confirmed_)
        send(now);
}

void BtMgmt::send(int64_t now)
{
    if (fd_ < 0)
        return;
    std::vector<uint8_t> p = bt_mgmt_fast(want_ == 1);
    if (::send(fd_, p.data(), p.size(), MSG_DONTWAIT) != (ssize_t)p.size()) {
        printf("funeos: bluetooth fast connectable write failed: %d\n", errno);
        return;
    }
    sent_ = want_;
    sent_at_ = now;
    waiting_ = true;
}

void BtMgmt::read(int64_t now, std::vector<BtMgmtKey>& keys)
{
    if (fd_ < 0)
        return;
    uint8_t b[1024];
    for (;;) {
        ssize_t n = recv(fd_, b, sizeof b, MSG_DONTWAIT);
        if (n <= 0)
            break;
        BtMgmtKey k;
        if (bt_mgmt_key(b, (size_t)n, k.address, k.stored, k.type)) {
            keys.push_back(k);
            continue;
        }
        if (bt_mgmt_failed(b, (size_t)n, k.address)) {
            k.failed = true;
            keys.push_back(k);
            continue;
        }
        if (bt_mgmt_down(b, (size_t)n, k.address)) {
            k.down = true;
            keys.push_back(k);
            continue;
        }
        int st = bt_mgmt_status(b, (size_t)n);
        if (st < 0 || !waiting_)
            continue;
        waiting_ = false;
        if (st == 0) {
            confirmed_ = sent_;
            retried_ = false;
            if (want_ != confirmed_)
                send(now);
            continue;
        }
        printf("funeos: bluetooth fast connectable %d refused: status %d\n", sent_, st);
        if (st == kStatusBusy && !retried_) {
            retried_ = true;
            send(now);
        } else {
            retried_ = false;
        }
    }
    con::wipe(b, sizeof b);
    if (waiting_ && now - sent_at_ >= kBtMgmtWaitMs) {
        waiting_ = retried_ = false;
        printf("funeos: bluetooth fast connectable %d no reply\n", sent_);
    }
}

}
