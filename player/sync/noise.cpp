#include "noise.h"

#include <cstring>

#include "../link/frame.h"

namespace fd {

namespace {

const WebKey kBase = {9};

void put_field(std::string& m, const void* p, size_t n)
{
    m.push_back((char)(n & 0xff));
    m.push_back((char)(n >> 8));
    m.append((const char*)p, n);
}

void put_u64(std::string& m, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        m.push_back((char)(v >> (8 * i)));
}

uint64_t get_u64(const uint8_t* p)
{
    uint64_t v = 0;
    for (int i = 8; i-- > 0;)
        v = v << 8 | p[i];
    return v;
}

std::string text(const WebKey& k) { return std::string((const char*)k.data(), k.size()); }

}

void SyncCipher::clear()
{
    link_wipe(k.data(), k.size());
    n = 0;
    on = false;
}

bool SyncCipher::seal(const std::string& ad, const std::string& in, std::string& out)
{
    if (!on || n == kSyncNonceEnd)
        return false;
    out.resize(in.size() + kWebAeadTag);
    if (!web_aead_seal(k, n, ad.data(), ad.size(), in.data(), in.size(), (uint8_t*)&out[0]))
        return false;
    n++;
    return true;
}

bool SyncCipher::open(const std::string& ad, const std::string& in, std::string& out)
{
    if (!on || n == kSyncNonceEnd || in.size() < kWebAeadTag)
        return false;
    std::string plain(in.size() - kWebAeadTag, '\0');
    if (!web_aead_open(k, n, ad.data(), ad.size(), in.data(), in.size(), (uint8_t*)plain.data())) {
        link_wipe(&plain[0], plain.size());
        return false;
    }
    out.swap(plain);
    n++;
    return true;
}

SyncHandshake::SyncHandshake(bool initiator, const WebKey& s, const WebKey& s_pub, std::string prologue)
    : initiator_(initiator), prologue_(std::move(prologue)), s_(s), s_pub_(s_pub)
{
}

SyncHandshake::~SyncHandshake()
{
    for (WebKey* k : {&s_, &e_, &ck_})
        link_wipe(k->data(), k->size());
}

bool SyncHandshake::start(const WebKey& rs)
{
    memcpy(h_.data(), kSyncNoiseName, h_.size());
    ck_ = h_;
    return mix_hash(prologue_.data(), prologue_.size()) && mix_hash(rs.data(), rs.size());
}

bool SyncHandshake::mix_hash(const void* p, size_t n)
{
    std::string m = text(h_);
    m.append((const char*)p, n);
    return web_sha256(m.data(), m.size(), h_.data());
}

bool SyncHandshake::mix_key(const WebKey& ikm)
{
    uint8_t out[64];
    bool ok = web_derive(ck_.data(), ck_.size(), ikm.data(), ikm.size(), "", out, sizeof out);
    if (ok) {
        memcpy(ck_.data(), out, 32);
        memcpy(c_.k.data(), out + 32, 32);
        c_.n = 0;
        c_.on = true;
    }
    link_wipe(out, sizeof out);
    return ok;
}

bool SyncHandshake::dh(const WebKey& priv, const WebKey& pub)
{
    WebKey shared{};
    bool ok = web_x25519(priv.data(), pub.data(), shared.data()) && mix_key(shared);
    link_wipe(shared.data(), shared.size());
    return ok;
}

bool SyncHandshake::seal_hash(const std::string& in, std::string& out)
{
    return c_.seal(text(h_), in, out) && mix_hash(out.data(), out.size());
}

bool SyncHandshake::open_hash(const std::string& in, std::string& out)
{
    std::string ad = text(h_);
    return c_.open(ad, in, out) && mix_hash(in.data(), in.size());
}

bool SyncHandshake::write1(const WebKey& rs, const WebKey& e, const std::string& payload, std::string& out)
{
    if (!initiator_ || step_ != 0)
        return false;
    step_ = -1;
    rs_ = rs;
    e_ = e;
    std::string s, p;
    if (!start(rs_) || !sync_public(e_, e_pub_) || !mix_hash(e_pub_.data(), e_pub_.size()) ||
        !dh(e_, rs_) || !seal_hash(text(s_pub_), s) || !dh(s_, rs_) || !seal_hash(payload, p))
        return false;
    out = text(e_pub_) + s + p;
    step_ = 1;
    return true;
}

bool SyncHandshake::read1(const std::string& msg, WebKey& rs, std::string& payload)
{
    if (initiator_ || step_ != 0 || msg.size() < kSyncMsg1Bytes - 8 || msg.size() > kSyncMsg1Max)
        return false;
    step_ = -1;
    std::string s;
    memcpy(re_.data(), msg.data(), 32);
    if (!start(s_pub_) || !mix_hash(re_.data(), re_.size()) || !dh(s_, re_) ||
        !open_hash(msg.substr(32, 48), s) || s.size() != 32)
        return false;
    memcpy(rs_.data(), s.data(), 32);
    if (!dh(s_, rs_) || !open_hash(msg.substr(80), payload))
        return false;
    rs = rs_;
    step_ = 1;
    return true;
}

bool SyncHandshake::write2(const WebKey& e, const std::string& payload, std::string& out)
{
    if (initiator_ || step_ != 1)
        return false;
    step_ = -1;
    e_ = e;
    std::string p;
    if (!sync_public(e_, e_pub_) || !mix_hash(e_pub_.data(), e_pub_.size()) || !dh(e_, re_) || !dh(e_, rs_) ||
        !seal_hash(payload, p))
        return false;
    out = text(e_pub_) + p;
    step_ = 2;
    return true;
}

bool SyncHandshake::read2(const std::string& msg, std::string& payload)
{
    if (!initiator_ || step_ != 1 || msg.size() < kSyncMsg2Bytes || msg.size() > kSyncMsg2Max)
        return false;
    step_ = -1;
    memcpy(re_.data(), msg.data(), 32);
    if (!mix_hash(re_.data(), re_.size()) || !dh(e_, re_) || !dh(s_, re_) || !open_hash(msg.substr(32), payload))
        return false;
    step_ = 2;
    return true;
}

bool SyncHandshake::split(SyncCipher& tx, SyncCipher& rx)
{
    if (step_ != 2)
        return false;
    step_ = -1;
    uint8_t out[64];
    uint8_t none = 0;
    bool ok = web_derive(ck_.data(), ck_.size(), &none, 0, "", out, sizeof out);
    if (ok) {
        SyncCipher& one = initiator_ ? tx : rx;
        SyncCipher& two = initiator_ ? rx : tx;
        memcpy(one.k.data(), out, 32);
        memcpy(two.k.data(), out + 32, 32);
        one.n = two.n = 0;
        one.on = two.on = true;
    }
    link_wipe(out, sizeof out);
    c_.clear();
    for (WebKey* k : {&s_, &e_, &ck_})
        link_wipe(k->data(), k->size());
    return ok;
}

void SyncReader::feed(const void* p, size_t n)
{
    if (why_.empty())
        buf_.append((const char*)p, n);
}

int SyncReader::next(std::string& plain)
{
    if (!why_.empty())
        return -1;
    if (buf_.size() < 2)
        return 0;
    size_t len = (uint8_t)buf_[0] | (size_t)(uint8_t)buf_[1] << 8;
    if (len < kWebAeadTag || len > kSyncRecordMax + kWebAeadTag) {
        why_ = "record length";
        return -1;
    }
    if (buf_.size() < 2 + len)
        return 0;
    if (rx_.n == kSyncNonceEnd) {
        why_ = "record counter";
        return -1;
    }
    if (!rx_.open(buf_.substr(0, 2), buf_.substr(2, len), plain)) {
        why_ = "record tag";
        return -1;
    }
    buf_.erase(0, 2 + len);
    return 1;
}

bool sync_public(const WebKey& priv, WebKey& pub)
{
    WebKey none{};
    return !web_same(priv.data(), none.data(), none.size()) && web_x25519(priv.data(), kBase.data(), pub.data());
}

std::string sync_prologue(const SyncGroupId& group)
{
    std::string p = kSyncPrologue;
    p.append((const char*)group.data(), group.size());
    return p;
}

bool sync_record(SyncCipher& tx, const std::string& plain, std::string& out)
{
    if (plain.size() > kSyncRecordMax || !tx.on)
        return false;
    size_t len = plain.size() + kWebAeadTag;
    std::string ad = {(char)(len & 0xff), (char)(len >> 8)}, ct;
    if (!tx.seal(ad, plain, ct))
        return false;
    out += ad + ct;
    return true;
}

SyncPairKeys::~SyncPairKeys()
{
    link_wipe(box.data(), box.size());
    link_wipe(confirm.data(), confirm.size());
}

bool sync_commit(const WebKey& e, const SyncNonce& n, WebKey& out)
{
    std::string m = text(e);
    m.append((const char*)n.data(), n.size());
    return web_sha256(m.data(), m.size(), out.data());
}

bool sync_sas(const WebKey& ea, const WebKey& eb, const SyncNonce& na, const SyncNonce& nb, uint32_t& out)
{
    std::string m = "funeos-sync sas 1";
    m += text(ea) + text(eb);
    m.append((const char*)na.data(), na.size()).append((const char*)nb.data(), nb.size());
    uint8_t h[32];
    if (!web_sha256(m.data(), m.size(), h))
        return false;
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v = v << 8 | h[i];
    out = (uint32_t)(v % 1000000);
    return true;
}

bool sync_pair_keys(const uint8_t* shared, const WebKey& ea, const WebKey& eb, const SyncNonce& na,
                    const SyncNonce& nb, SyncPairKeys& out)
{
    std::string salt((const char*)na.data(), na.size());
    salt.append((const char*)nb.data(), nb.size());
    std::string keys = text(ea) + text(eb);
    return web_derive((const uint8_t*)salt.data(), salt.size(), shared, 32, "funeos-sync box 1" + keys,
                      out.box.data(), out.box.size()) &&
           web_derive((const uint8_t*)salt.data(), salt.size(), shared, 32, "funeos-sync confirm 1" + keys,
                      out.confirm.data(), out.confirm.size());
}

bool sync_transcript(const WebKey& commit, const SyncPairSide& b, const SyncPairSide& a, WebKey& out)
{
    std::string m = "funeos-sync pair 1";
    put_field(m, commit.data(), commit.size());
    for (const SyncPairSide* s : {&b, &a}) {
        put_field(m, s->e.data(), s->e.size());
        put_field(m, s->n.data(), s->n.size());
        put_field(m, s->name.data(), s->name.size());
        put_field(m, s->board.data(), s->board.size());
        put_field(m, s->group.data(), (s == &b || s->grouped) ? s->group.size() : 0);
    }
    return web_sha256(m.data(), m.size(), out.data());
}

bool sync_pair_group(const SyncGroupId* own, const SyncPairSide& b, const SyncPairSide& a, SyncGroupId& out)
{
    if (a.grouped && own && a.group != *own)
        return false;
    out = a.grouped ? a.group : b.group;
    return true;
}

bool sync_box_seal(const SyncPairKeys& k, bool from_a, const WebKey& transcript, const SyncBox& b, std::string& out)
{
    if (b.record.size() > kSyncGroupMax)
        return false;
    std::string plain = text(b.key);
    put_u64(plain, b.unit);
    put_u64(plain, (uint64_t)b.wall);
    put_u64(plain, b.highest);
    put_field(plain, b.record.data(), b.record.size());
    std::string ck = text(transcript) + plain;
    WebKey confirm{};
    if (!web_hmac(k.confirm.data(), k.confirm.size(), ck.data(), ck.size(), confirm.data()))
        return false;
    plain += text(confirm);
    out.resize(plain.size() + kWebAeadTag);
    bool ok = web_aead_seal(k.box, from_a ? 0 : 1, transcript.data(), transcript.size(), plain.data(), plain.size(),
                            (uint8_t*)&out[0]);
    link_wipe(&plain[0], plain.size());
    return ok;
}

bool sync_box_open(const SyncPairKeys& k, bool from_a, const WebKey& transcript, const std::string& in,
                   SyncBox& out)
{
    constexpr size_t head = 32 + 8 + 8 + 8 + 2;
    if (in.size() < head + 32 + kWebAeadTag || in.size() > kSyncBoxMax)
        return false;
    std::string plain(in.size() - kWebAeadTag, '\0');
    if (!web_aead_open(k.box, from_a ? 0 : 1, transcript.data(), transcript.size(), in.data(), in.size(),
                       (uint8_t*)&plain[0]))
        return false;
    const uint8_t* p = (const uint8_t*)plain.data();
    size_t rec = p[head - 2] | (size_t)p[head - 1] << 8;
    if (rec > kSyncGroupMax || head + rec + 32 != plain.size())
        return false;
    SyncBox b;
    memcpy(b.key.data(), p, 32);
    b.unit = get_u64(p + 32);
    b.wall = (int64_t)get_u64(p + 40);
    b.highest = get_u64(p + 48);
    b.record.assign(plain, head, rec);
    std::string ck = text(transcript) + plain.substr(0, head + rec);
    WebKey want{};
    bool ok = web_hmac(k.confirm.data(), k.confirm.size(), ck.data(), ck.size(), want.data()) &&
              web_same(want.data(), p + head + rec, 32);
    link_wipe(&plain[0], plain.size());
    if (ok)
        out = b;
    return ok;
}

}
