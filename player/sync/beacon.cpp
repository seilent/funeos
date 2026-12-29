#include "beacon.h"

#include <arpa/inet.h>
#include <cstring>

#include "../link/frame.h"
#include "keys.h"

namespace fd {

namespace {

const char* const kBoards[] = {"v1", "r1", "a105", "dx160", "m500", "a30", "a40", "a50"};

}

bool sync_beacon_key(const uint8_t* shared, WebKey& out)
{
    return web_derive(nullptr, 0, shared, 32, "funeos-sync beacon key 1", out.data(), out.size());
}

bool sync_beacon_tag(const WebKey& kb, const WebKey& sender, const std::string& addr, const std::string& sealed,
                     SyncTag& out)
{
    in_addr a{};
    if (inet_pton(AF_INET, addr.c_str(), &a) != 1)
        return false;
    std::string m = "funeos-sync beacon 1";
    m.append((const char*)sender.data(), sender.size());
    m.append((const char*)&a, sizeof a);
    m += sealed;
    uint8_t h[32];
    if (!web_hmac(kb.data(), kb.size(), m.data(), m.size(), h))
        return false;
    memcpy(out.data(), h, out.size());
    return true;
}

uint8_t sync_board_code(const std::string& board)
{
    for (size_t i = 0; i < sizeof kBoards / sizeof *kBoards; i++)
        if (board == kBoards[i])
            return (uint8_t)(i + 1);
    return 0;
}

std::string sync_board_name(uint8_t code)
{
    return code && code <= sizeof kBoards / sizeof *kBoards ? kBoards[code - 1] : "";
}

void SyncBeacons::forget()
{
    for (Member& m : members_)
        link_wipe(m.kb.data(), m.kb.size());
    members_.clear();
}

bool SyncBeacons::members(const std::vector<WebKey>& peers)
{
    forget();
    bool ok = peers.size() <= kSyncTags;
    WebKey shared{};
    members_.reserve(kSyncTags);
    for (size_t i = 0; ok && i < peers.size(); i++) {
        members_.push_back({});
        members_.back().key = peers[i];
        ok = keys_.dh(peers[i], shared) && sync_beacon_key(shared.data(), members_.back().kb);
    }
    link_wipe(shared.data(), shared.size());
    if (!ok)
        forget();
    return ok;
}

bool SyncBeacons::build(const std::string& own, uint16_t port, bool visible, const std::string& name,
                        const std::string& board, std::string& out)
{
    SyncNonce nonce{};
    std::array<SyncTag, kSyncTags> tags{};
    if (!keys_.random(nonce.data(), nonce.size()) || !keys_.random(tags.data(), sizeof tags))
        return false;
    std::string head(kSyncBeaconMagic, 4), tail;
    head.push_back((char)kSyncBeaconVersion);
    head.push_back((char)(visible ? kSyncBeaconVisible : 0));
    head.push_back((char)(port & 0xff));
    head.push_back((char)(port >> 8));
    head.append((const char*)nonce.data(), nonce.size());
    if (visible) {
        tail = web_clean(name, kSyncBeaconName);
        tail.resize(kSyncBeaconName, '\0');
        tail.push_back((char)sync_board_code(board));
    }
    for (size_t i = 0; i < members_.size(); i++)
        if (!sync_beacon_tag(members_[i].kb, keys_.key(), own, head + tail, tags[i]))
            return false;
    out = head;
    out.append((const char*)tags.data(), sizeof tags);
    out += tail;
    sent_.push_back(nonce);
    if (sent_.size() > kSyncSentNonces)
        sent_.pop_front();
    return true;
}

bool SyncBeacons::parse(const std::string& from, const std::string& own, const std::string& d, SyncBeacon& out) const
{
    if (from.empty() || from == own || d.size() < kSyncBeaconBytes || memcmp(d.data(), kSyncBeaconMagic, 4) ||
        (uint8_t)d[4] != kSyncBeaconVersion || ((uint8_t)d[5] & ~kSyncBeaconVisible))
        return false;
    bool visible = (uint8_t)d[5] & kSyncBeaconVisible;
    if (d.size() != (visible ? kSyncBeaconVisibleBytes : kSyncBeaconBytes))
        return false;
    SyncBeacon b;
    b.port = (uint16_t)((uint8_t)d[6] | (uint8_t)d[7] << 8);
    memcpy(b.nonce.data(), d.data() + 8, b.nonce.size());
    memcpy(b.tags.data(), d.data() + kSyncBeaconHead, sizeof b.tags);
    if (!b.port)
        return false;
    for (const SyncNonce& n : sent_)
        if (n == b.nonce)
            return false;
    b.visible = visible;
    if (visible) {
        std::string n(d.data() + kSyncBeaconBytes, kSyncBeaconName);
        n.resize(strnlen(n.data(), n.size()));
        b.name = web_clean(n, kSyncBeaconName);
        b.board = sync_board_name((uint8_t)d[kSyncBeaconBytes + kSyncBeaconName]);
        if (b.name != n)
            return false;
    }
    b.sealed = d.substr(0, kSyncBeaconHead) + d.substr(kSyncBeaconBytes);
    out = b;
    return true;
}

bool SyncBeacons::match(const std::string& from, const SyncBeacon& b, WebKey& out) const
{
    bool found = false;
    for (const Member& m : members_) {
        SyncTag want{};
        bool hit = false;
        if (!sync_beacon_tag(m.kb, m.key, from, b.sealed, want))
            continue;
        for (const SyncTag& t : b.tags)
            hit |= web_same(t.data(), want.data(), want.size());
        if (hit && !found)
            out = m.key;
        found |= hit;
    }
    return found;
}

bool SyncTries::take(const std::string& ip, bool member, int64_t t, bool pairs)
{
    Ip* at = nullptr;
    for (Ip& x : ips_)
        if (x.ip == ip)
            at = &x;
    if (at && t - at->at < kSyncTryIpMs) {
        if ((!member && !pairs) || at->twice || (!member && cap_.until(t)))
            return false;
        at->twice = true;
        if (!member)
            cap_.guess(t);
        return true;
    }
    if (!at) {
        auto old = ips_.end();
        for (auto x = ips_.begin(); x != ips_.end(); ++x)
            if (t - x->at >= kSyncTryIpMs && (old == ips_.end() || x->at < old->at))
                old = x;
        if (ips_.size() >= kSyncTryIps && old == ips_.end() && !member)
            return false;
        if (ips_.size() >= kSyncTryIps && old != ips_.end())
            ips_.erase(old);
    }
    if (!member) {
        if (cap_.until(t))
            return false;
        cap_.guess(t);
    }
    if (at) {
        at->at = t;
        at->twice = false;
    } else {
        ips_.push_back(Ip{ip, t});
    }
    return true;
}

}
