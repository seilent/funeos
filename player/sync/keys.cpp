#include "keys.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../core/ifaces.h"
#include "../lib/util.h"
#include "../link/frame.h"
#include "beacon.h"

namespace fd {

namespace {

constexpr size_t kPeersCap = 131072;

enum class Got { absent, ok, bad, newer };

struct Out {
    std::string b;

    void u8(uint8_t v) { b.push_back((char)v); }
    void u64(uint64_t v)
    {
        for (int i = 0; i < 8; i++)
            b.push_back((char)(v >> (8 * i)));
    }
    void raw(const void* p, size_t n) { b.append((const char*)p, n); }
    void str(const std::string& s)
    {
        b.push_back((char)(s.size() & 0xff));
        b.push_back((char)(s.size() >> 8));
        b += s;
    }
};

struct In {
    const std::vector<uint8_t>& v;
    size_t at = 0;
    bool ok = true;

    bool raw(void* p, size_t n)
    {
        ok = ok && n <= v.size() - at;
        if (ok) {
            memcpy(p, v.data() + at, n);
            at += n;
        }
        return ok;
    }
    uint8_t u8()
    {
        uint8_t x = 0;
        raw(&x, 1);
        return x;
    }
    uint64_t u64()
    {
        uint8_t p[8] = {};
        raw(p, 8);
        uint64_t x = 0;
        for (int i = 8; i-- > 0;)
            x = x << 8 | p[i];
        return x;
    }
    std::string str(size_t cap)
    {
        uint8_t p[2] = {};
        raw(p, 2);
        size_t n = p[0] | (size_t)p[1] << 8;
        ok = ok && n <= cap && n <= v.size() - at;
        std::string s;
        if (ok) {
            s.assign((const char*)v.data() + at, n);
            at += n;
        }
        return s;
    }
};

bool own_dir(const std::string& dir)
{
    mkdirs(dir_of(dir));
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST)
        return false;
    return chmod(dir.c_str(), 0700) == 0;
}

bool write_file(const std::string& path, const char* magic, const std::string& body)
{
    std::string d;
    d.reserve(body.size() + 9);
    d.append(magic, 4);
    d.push_back((char)kSyncFileVersion);
    d += body;
    uint32_t crc = crc32(d.data(), d.size());
    for (int i = 0; i < 4; i++)
        d.push_back((char)(crc >> (8 * i)));
    bool ok = own_dir(dir_of(path)) && write_atomic(path, d.data(), d.size(), "", 0600);
    link_wipe(&d[0], d.size());
    return ok;
}

Got read_body(const std::string& path, const char* magic, size_t cap, std::vector<uint8_t>& body, std::string& why)
{
    errno = 0;
    if (!read_file(path, body, cap)) {
        if (errno == ENOENT)
            return Got::absent;
        why = errno ? strerror(errno) : "size";
        return Got::bad;
    }
    if (body.size() < 9 || memcmp(body.data(), magic, 4)) {
        why = "form";
        return Got::bad;
    }
    uint32_t crc = 0;
    for (int i = 4; i-- > 0;)
        crc = crc << 8 | body[body.size() - 4 + (size_t)i];
    if (crc32(body.data(), body.size() - 4) != crc) {
        why = "crc";
        return Got::bad;
    }
    if (body[4] > kSyncFileVersion)
        return Got::newer;
    if (body[4] != kSyncFileVersion) {
        why = "form";
        return Got::bad;
    }
    body.erase(body.end() - 4, body.end());
    body.erase(body.begin(), body.begin() + 5);
    return Got::ok;
}

const char* magic_of(const std::string& file)
{
    return file == "id"        ? kSyncIdMagic
           : file == "peers"   ? kSyncPeersMagic
           : file == "pending" ? kSyncPendMagic
                               : kSyncCtrMagic;
}

bool same(const SyncPeer& a, const SyncPeer& b)
{
    return a.unit == b.unit && a.name == b.name && a.board == b.board && a.addr == b.addr && a.box == b.box &&
           a.paired == b.paired && a.seen == b.seen;
}

bool fresh(const SyncPeer& p, int64_t now)
{
    return !p.box.empty() && p.paired >= 0 && now >= 0 && now >= p.paired - kSyncClockStepMs &&
           now - p.paired < kSyncPendingMs;
}

void wipe(std::vector<uint8_t>& v)
{
    if (!v.empty())
        link_wipe(v.data(), v.size());
}

}

SyncKeys::SyncKeys(std::string dir) : dir_(std::move(dir)) {}

SyncKeys::~SyncKeys() { link_wipe(priv_.data(), priv_.size()); }

bool SyncKeys::fail(const std::string& file, const std::string& what)
{
    fprintf(stderr, "funeos: sync store %s: %s\n", file.c_str(), what.c_str());
    if (ready_ || why_.empty() || what == kSyncNewer)
        why_ = what == kSyncNewer ? what : file + " " + what;
    ready_ = false;
    return false;
}

bool SyncKeys::load()
{
    ready_ = true;
    why_.clear();
    peers_.clear();
    ctrs_.clear();
    unkept();
    if (!rng_ || !rng_->ok())
        rng_ = std::make_unique<WebRandom>();
    std::vector<uint8_t> v;
    std::string why;
    Got g = read_body(dir_ + "/id", kSyncIdMagic, 256, v, why);
    if (g == Got::newer)
        return fail("id", kSyncNewer);
    if (g == Got::bad)
        return fail("id", why);
    if (g == Got::ok) {
        In r{v};
        r.raw(priv_.data(), priv_.size());
        r.raw(pub_.data(), pub_.size());
        wipe(v);
        if (!r.ok || r.at != v.size())
            return fail("id", "size");
    } else {
        if (!rng_->ok() || !random(priv_.data(), priv_.size()))
            return fail("id", "random pool");
        Out o;
        o.b.reserve(priv_.size() + pub_.size());
        o.raw(priv_.data(), priv_.size());
        if (!sync_public(priv_, pub_))
            return fail("id", "key");
        o.raw(pub_.data(), pub_.size());
        bool ok = write_file(dir_ + "/id", kSyncIdMagic, o.b);
        link_wipe(&o.b[0], o.b.size());
        if (!ok)
            return fail("id", strerror(errno));
    }
    g = read_body(dir_ + "/peers", kSyncPeersMagic, kPeersCap, v, why);
    if (g == Got::newer)
        return fail("peers", kSyncNewer);
    if (g == Got::bad)
        return fail("peers", why);
    if (g == Got::ok) {
        In r{v};
        uint8_t n = r.u8();
        std::vector<SyncPeer> got;
        for (uint8_t i = 0; r.ok && i < n; i++) {
            SyncPeer p;
            r.raw(p.key.data(), p.key.size());
            p.unit = r.u64();
            p.name = r.str(kSyncNameMax);
            p.board = r.str(kSyncBoardMax);
            p.addr = r.str(kSyncAddrMax);
            p.box = r.str(kSyncBoxMax);
            p.paired = (int64_t)r.u64();
            p.seen = (int64_t)r.u64();
            got.push_back(p);
        }
        if (!r.ok || r.at != v.size() || n >= kSyncMembers)
            return fail("peers", "size");
        peers_ = got;
    }
    for (const SyncPeer& p : peers_)
        if (!ctr(p.key))
            return false;
    g = read_body(dir_ + "/pending", kSyncPendMagic, 1024, v, why);
    if (g == Got::newer)
        return fail("pending", kSyncNewer);
    bool lost = g == Got::bad;
    if (g == Got::ok) {
        In r{v};
        SyncPending& p = pending_;
        r.raw(p.keys.box.data(), p.keys.box.size());
        r.raw(p.keys.confirm.data(), p.keys.confirm.size());
        r.raw(p.transcript.data(), p.transcript.size());
        r.raw(p.group.data(), p.group.size());
        p.from_a = r.u8();
        p.name = r.str(kSyncNameMax);
        p.board = r.str(kSyncBoardMax);
        p.addr = r.str(kSyncAddrMax);
        p.until = (int64_t)r.u64();
        lost = !r.ok || r.at != v.size();
        wipe(v);
        why = "size";
        has_pending_ = true;
    }
    if (lost) {
        fprintf(stderr, "funeos: sync store pending: %s, the pairing it held is dropped\n", why.c_str());
        has_pending_ = true;
        if (!unkeep())
            return fail("pending", why);
    }
    return ready_;
}

bool SyncKeys::remake()
{
    if (ready_ || why_.empty() || why_ == kSyncNewer)
        return ready_;
    std::vector<std::string> files = {"peers", "pending"};
    if (DIR* d = opendir((dir_ + "/ctr").c_str())) {
        while (const dirent* e = readdir(d))
            if (e->d_name[0] != '.')
                files.push_back(std::string("ctr/") + e->d_name);
        closedir(d);
    }
    files.push_back("id");
    for (const std::string& f : files) {
        std::vector<uint8_t> v;
        std::string why;
        Got g = read_body(dir_ + "/" + f, magic_of(f), kPeersCap, v, why);
        wipe(v);
        if (g == Got::newer)
            return fail(f, kSyncNewer);
    }
    for (const std::string& f : files)
        if (unlink((dir_ + "/" + f).c_str()) != 0 && errno != ENOENT)
            return fail(f, strerror(errno));
    return load();
}

std::unique_ptr<SyncHandshake> SyncKeys::handshake(bool initiator, const SyncGroupId& group) const
{
    return ready_ ? std::make_unique<SyncHandshake>(initiator, priv_, pub_, sync_prologue(group)) : nullptr;
}

bool SyncKeys::dh(const WebKey& peer, WebKey& out) const
{
    return ready_ && web_x25519(priv_.data(), peer.data(), out.data());
}

bool SyncKeys::random(void* out, size_t n) { return rng_ && rng_->fill(out, n); }

bool SyncKeys::reply_group(const SyncGroupId* own, SyncGroupId& out)
{
    if (own) {
        out = *own;
        return true;
    }
    return ready_ && random(out.data(), out.size());
}

const SyncPeer* SyncKeys::peer(const WebKey& key) const
{
    for (const SyncPeer& p : peers_)
        if (web_same(p.key.data(), key.data(), key.size()))
            return &p;
    return nullptr;
}

bool SyncKeys::save_peers(const std::vector<SyncPeer>& v)
{
    if (!ready_ || v.size() >= kSyncMembers)
        return false;
    Out o;
    o.u8((uint8_t)v.size());
    for (const SyncPeer& p : v) {
        if (p.name.size() > kSyncNameMax || p.board.size() > kSyncBoardMax || p.addr.size() > kSyncAddrMax ||
            p.box.size() > kSyncBoxMax)
            return false;
        o.raw(p.key.data(), p.key.size());
        o.u64(p.unit);
        o.str(p.name);
        o.str(p.board);
        o.str(p.addr);
        o.str(p.box);
        o.u64((uint64_t)p.paired);
        o.u64((uint64_t)p.seen);
    }
    if (write_file(dir_ + "/peers", kSyncPeersMagic, o.b))
        return true;
    fprintf(stderr, "funeos: sync store peers not written: %s\n", strerror(errno));
    return false;
}

bool SyncKeys::put(const SyncPeer& p)
{
    if (!ready_)
        return false;
    SyncPeer n = p;
    n.name = web_clean(n.name, kSyncNameMax);
    if (!sync_board_code(n.board))
        n.board.clear();
    std::vector<SyncPeer> v = peers_;
    bool found = false;
    for (SyncPeer& x : v)
        if (web_same(x.key.data(), n.key.data(), n.key.size())) {
            if (same(x, n))
                return true;
            x = n;
            found = true;
        }
    if (!found) {
        WebKey shared{};
        bool good = !web_same(n.key.data(), pub_.data(), pub_.size()) && dh(n.key, shared);
        link_wipe(shared.data(), shared.size());
        if (!good)
            return false;
        v.push_back(n);
    }
    if (!save_peers(v))
        return false;
    peers_ = v;
    return true;
}

bool SyncKeys::drop(const WebKey& key)
{
    if (!ready_)
        return false;
    std::vector<SyncPeer> v;
    for (const SyncPeer& x : peers_)
        if (!web_same(x.key.data(), key.data(), key.size()))
            v.push_back(x);
    if (v.size() == peers_.size())
        return true;
    if (!unkeep() || !save_peers(v))
        return false;
    peers_ = v;
    return true;
}

bool SyncKeys::keep(const SyncPending& p, int64_t now)
{
    if (!ready_ || now < 0 || p.addr.size() > kSyncAddrMax)
        return false;
    SyncPending k = p;
    k.name = web_clean(k.name, kSyncNameMax);
    if (!sync_board_code(k.board))
        k.board.clear();
    k.until = now + kSyncPendingMs;
    Out o;
    o.b.reserve(512);
    o.raw(k.keys.box.data(), k.keys.box.size());
    o.raw(k.keys.confirm.data(), k.keys.confirm.size());
    o.raw(k.transcript.data(), k.transcript.size());
    o.raw(k.group.data(), k.group.size());
    o.u8(k.from_a);
    o.str(k.name);
    o.str(k.board);
    o.str(k.addr);
    o.u64((uint64_t)k.until);
    bool ok = write_file(dir_ + "/pending", kSyncPendMagic, o.b);
    link_wipe(&o.b[0], o.b.size());
    if (!ok)
        return false;
    pending_ = k;
    has_pending_ = true;
    return true;
}

void SyncKeys::unkept()
{
    has_pending_ = false;
    link_wipe(pending_.keys.box.data(), pending_.keys.box.size());
    link_wipe(pending_.keys.confirm.data(), pending_.keys.confirm.size());
}

bool SyncKeys::unkeep()
{
    if (!has_pending_)
        return true;
    if ((unlink((dir_ + "/pending").c_str()) != 0 && errno != ENOENT) || !fsync_dir(dir_)) {
        fprintf(stderr, "funeos: sync store pending not removed: %s\n", strerror(errno));
        return false;
    }
    unkept();
    return true;
}

void SyncKeys::expire(int64_t now)
{
    if (now < 0)
        return;
    if (has_pending_ && !pending(now))
        (void)unkeep();
    std::vector<SyncPeer> v = peers_;
    bool old = false;
    for (SyncPeer& p : v)
        if (!p.box.empty() && !fresh(p, now)) {
            p.box.clear();
            old = true;
        }
    if (old && save_peers(v))
        peers_ = v;
}

const SyncPending* SyncKeys::pending(int64_t now) const
{
    bool good = has_pending_ && now >= 0 && now < pending_.until &&
                pending_.until - now <= kSyncPendingMs + kSyncClockStepMs;
    return good ? &pending_ : nullptr;
}

std::string SyncKeys::ctr_name(const WebKey& key)
{
    uint8_t h[32];
    if (!web_sha256(key.data(), key.size(), h))
        return std::string();
    char s[17];
    for (int i = 0; i < 8; i++)
        snprintf(s + 2 * i, 3, "%02x", h[i]);
    return s;
}

SyncKeys::Ctr* SyncKeys::ctr(const WebKey& key)
{
    std::string name = ctr_name(key);
    if (!ready_ || name.empty())
        return nullptr;
    auto it = ctrs_.find(name);
    if (it != ctrs_.end())
        return &it->second;
    std::vector<uint8_t> v;
    std::string why, file = "ctr/" + name;
    Got g = read_body(dir_ + "/" + file, kSyncCtrMagic, 64, v, why);
    if (g == Got::newer) {
        fail(file, kSyncNewer);
        return nullptr;
    }
    if (g == Got::bad) {
        fail(file, why);
        return nullptr;
    }
    Ctr c;
    if (g == Got::ok) {
        In r{v};
        c.out = r.u64();
        c.in = r.u64();
        if (!r.ok || r.at != v.size()) {
            fail(file, "size");
            return nullptr;
        }
    }
    c.sent = c.out;
    c.last = c.in;
    return &(ctrs_[name] = c);
}

bool SyncKeys::save_ctr(const WebKey& key, const Ctr& c)
{
    Out o;
    o.u64(c.out);
    o.u64(c.in);
    if (write_file(dir_ + "/ctr/" + ctr_name(key), kSyncCtrMagic, o.b))
        return true;
    fprintf(stderr, "funeos: sync store counter not written: %s\n", strerror(errno));
    return false;
}

bool SyncKeys::next(const WebKey& key, uint64_t& out)
{
    Ctr* c = ctr(key);
    if (!c)
        return false;
    if (c->sent >= c->out) {
        if (c->out > kSyncNonceEnd - kSyncCtrBlock)
            return false;
        Ctr n = *c;
        n.out = c->out + kSyncCtrBlock;
        if (!save_ctr(key, n))
            return false;
        c->out = n.out;
    }
    out = ++c->sent;
    return true;
}

void SyncKeys::skip(const WebKey& key)
{
    if (Ctr* c = ctr(key))
        c->sent = c->out;
}

bool SyncKeys::take(const WebKey& key, uint64_t v)
{
    Ctr* c = ctr(key);
    if (!c || v <= c->last || v > kSyncNonceEnd - kSyncCtrBlock)
        return false;
    if (v > c->in) {
        Ctr n = *c;
        n.in = (v + kSyncCtrBlock - 1) / kSyncCtrBlock * kSyncCtrBlock;
        if (!save_ctr(key, n))
            return false;
        c->in = n.in;
    }
    c->last = v;
    return true;
}

bool SyncKeys::payload(const WebKey& key, int64_t now, std::string& out)
{
    expire(now);
    uint64_t v = 0;
    if (!next(key, v))
        return false;
    out.clear();
    for (int i = 0; i < 8; i++)
        out.push_back((char)(v >> (8 * i)));
    const SyncPeer* p = peer(key);
    if (p && fresh(*p, now))
        out += p->box;
    return true;
}

SyncAdmit SyncKeys::admit(const WebKey& rs, const std::string& payload, int64_t now,
                          const std::function<bool(const SyncBox&)>& good)
{
    if (!ready_ || payload.size() < 8)
        return SyncAdmit::refused;
    expire(now);
    uint64_t v = 0;
    for (int i = 8; i-- > 0;)
        v = v << 8 | (uint8_t)payload[(size_t)i];
    if (peer(rs))
        return take(rs, v) ? SyncAdmit::member : SyncAdmit::refused;
    const SyncPending* pd = pending(now);
    SyncBox b;
    if (!pd || payload.size() == 8 || !good ||
        !sync_box_open(pd->keys, pd->from_a, pd->transcript, payload.substr(8), b) ||
        !web_same(b.key.data(), rs.data(), rs.size()) || peers_.size() + 1 >= kSyncMembers || !good(b))
        return SyncAdmit::refused;
    SyncPeer p;
    p.key = rs;
    p.unit = b.unit;
    p.name = pd->name;
    p.board = pd->board;
    p.addr = pd->addr;
    p.paired = p.seen = now;
    if (!take(rs, v) || !put(p))
        return SyncAdmit::refused;
    (void)unkeep();
    return SyncAdmit::paired;
}

}
