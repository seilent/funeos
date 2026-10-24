#include "index.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "../core/json.h"
#include "../lib/util.h"
#include "../net/url.h"
#include "proto.h"

namespace fd {

namespace sp = svcproto;

namespace {

constexpr size_t kMagicLen = 8;
constexpr size_t kBodyLen = kMagicLen + sig::kIdLen + 4 + sig::kShaLen;
constexpr char kSeqMagic[] = "FSVCSEQ1";

using E = SvcIndexError;

struct Doc {
    JsonReader r{kSvcIndexMax, 8};
    JsonTok t = JsonTok::Need;

    JsonTok next() { return t = r.next(); }

    bool skip_value()
    {
        next();
        if (t == JsonTok::ObjBegin || t == JsonTok::ArrBegin) {
            int level = 1;
            return r.skip(level) != JsonTok::Error && level == 0;
        }
        return t == JsonTok::String || t == JsonTok::Number || t == JsonTok::True || t == JsonTok::False ||
               t == JsonTok::Null;
    }

    bool num(int64_t& v, int64_t lo, int64_t hi)
    {
        return next() == JsonTok::Number && r.int64(v) && v >= lo && v <= hi;
    }

    bool str(std::string& s, size_t cap)
    {
        if (next() != JsonTok::String || r.text().size() > cap)
            return false;
        s = r.text();
        return true;
    }
};

bool hex32(const std::string& s, uint8_t* out)
{
    if (s.size() != 2 * sig::kShaLen)
        return false;
    for (size_t i = 0; i < sig::kShaLen; i++) {
        int v = 0;
        for (int k = 0; k < 2; k++) {
            char c = s[2 * i + (size_t)k];
            int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (d < 0)
                return false;
            v = v * 16 + d;
        }
        out[i] = (uint8_t)v;
    }
    return true;
}

int board_id(const std::string& s)
{
    if (s == "ap80")
        return sp::val::BOARD::ap80;
    if (s == "v1")
        return sp::val::BOARD::v1;
    if (s == "r1")
        return sp::val::BOARD::r1;
    return -1;
}

std::string norm(const std::string& url)
{
    Url u;
    if (url.size() > kSvcUrlMax || !url_parse(url, u) || !u.tls() || u.host.empty())
        return "";
    std::string t = u.text();
    return t.size() <= kSvcUrlMax ? t : "";
}

bool once(uint32_t& seen, int bit)
{
    if (seen & (1u << bit))
        return false;
    seen |= 1u << bit;
    return true;
}

E entry(Doc& d, const Url& base, SvcIndexEntry& e)
{
    uint32_t seen = 0;
    int64_t v = 0;
    std::string s;
    for (;;) {
        d.next();
        if (d.t == JsonTok::ObjEnd)
            break;
        if (d.t != JsonTok::Key)
            return E::Json;
        std::string k = d.r.text();
        if (k == "id") {
            if (!once(seen, 0) || !d.str(e.id, kSvcIdMax) || !svc_id_ok(e.id))
                return E::Field;
        } else if (k == "version") {
            if (!once(seen, 1) || !d.num(v, 1, UINT32_MAX))
                return E::Field;
            e.version = (uint32_t)v;
        } else if (k == "proto") {
            if (!once(seen, 2) || !d.num(v, 1, 255))
                return E::Field;
            e.major = (uint8_t)v;
        } else if (k == "minImage") {
            if (!once(seen, 3) || !d.num(v, 0, UINT32_MAX))
                return E::Field;
            e.min_image = (uint32_t)v;
        } else if (k == "maxImage") {
            if (!once(seen, 4) || !d.num(v, 0, UINT32_MAX))
                return E::Field;
            e.max_image = (uint32_t)v;
        } else if (k == "boards") {
            if (!once(seen, 5) || d.next() != JsonTok::ArrBegin)
                return E::Field;
            for (;;) {
                d.next();
                if (d.t == JsonTok::ArrEnd)
                    break;
                int b = d.t == JsonTok::String ? board_id(d.r.text()) : -1;
                if (b < 0 || e.boards.size() >= kSvcBoardsMax)
                    return E::Field;
                for (uint8_t o : e.boards)
                    if (o == b)
                        return E::Field;
                e.boards.push_back((uint8_t)b);
            }
            if (e.boards.empty())
                return E::Field;
        } else if (k == "size") {
            if (!once(seen, 6) || !d.num(v, 1, (int64_t)kSvcBinaryMax + (int64_t)kSvcHeaderMax))
                return E::Field;
            e.size = (uint64_t)v;
        } else if (k == "sha256") {
            if (!once(seen, 7) || !d.str(s, 2 * sig::kShaLen) || !hex32(s, e.sha))
                return E::Field;
        } else if (k == "url") {
            Url u;
            if (!once(seen, 8) || !d.str(e.url, kSvcUrlMax))
                return E::Field;
            if (!url_parse(e.url, u) || !u.tls())
                return E::Url;
            if (u.host != base.host || u.port != base.port)
                return E::Host;
        } else if (!d.skip_value()) {
            return E::Json;
        }
    }
    if ((seen & 0x1e7) != 0x1e7)
        return E::Field;
    if (e.max_image && e.min_image > e.max_image)
        return E::Field;
    return E::None;
}

}

const char* svc_index_error_name(SvcIndexError e)
{
    switch (e) {
    case E::None:
        return "signed";
    case E::Layout:
    case E::Signature:
        return "signature";
    case E::Key:
        return "key";
    case E::Json:
        return "json";
    case E::Field:
        return "field";
    case E::Url:
        return "url";
    case E::Host:
        return "host";
    case E::Expiry:
        return "expiry";
    case E::Replay:
        return "replay";
    case E::Store:
        return "store";
    }
    return "signature";
}

std::string svc_index_body(const uint8_t* key, const uint8_t* json, size_t n)
{
    std::string b(kSvcIndexMagic, kMagicLen);
    b.append((const char*)key, sig::kIdLen);
    for (int i = 0; i < 4; i++)
        b += (char)((uint64_t)n >> (8 * i));
    uint8_t sum[sig::kShaLen];
    sig::sha256(json, n, sum);
    b.append((const char*)sum, sig::kShaLen);
    return b;
}

SvcIndexError svc_index_parse(const uint8_t* json, size_t n, const std::string& url, SvcIndex& out)
{
    out = SvcIndex();
    Url base;
    if (!url_parse(url, base) || !base.tls() || base.host.empty())
        return E::Url;
    if (n == 0 || n > kSvcIndexMax)
        return E::Json;
    Doc d;
    d.r.feed((const char*)json, n);
    d.r.finish();
    if (d.next() != JsonTok::ObjBegin)
        return E::Json;
    SvcIndex idx;
    uint32_t seen = 0;
    int64_t v = 0;
    for (;;) {
        d.next();
        if (d.t == JsonTok::ObjEnd)
            break;
        if (d.t != JsonTok::Key)
            return E::Json;
        std::string k = d.r.text();
        if (k == "seq") {
            if (!once(seen, 0) || !d.num(v, 1, UINT32_MAX))
                return E::Field;
            idx.seq = (uint32_t)v;
        } else if (k == "issued") {
            if (!once(seen, 1) || !d.num(v, 1, INT64_MAX / 2))
                return E::Field;
            idx.issued = v;
        } else if (k == "expires") {
            if (!once(seen, 2) || !d.num(v, 1, INT64_MAX / 2))
                return E::Field;
            idx.expires = v;
        } else if (k == "url") {
            std::string u;
            if (!once(seen, 4) || !d.str(u, kSvcUrlMax))
                return E::Field;
            if (norm(u).empty() || norm(u) != norm(url))
                return E::Url;
        } else if (k == "entries") {
            if (!once(seen, 3) || d.next() != JsonTok::ArrBegin)
                return E::Field;
            for (;;) {
                d.next();
                if (d.t == JsonTok::ArrEnd)
                    break;
                if (d.t != JsonTok::ObjBegin || idx.entries.size() >= kSvcIndexEntries)
                    return E::Field;
                SvcIndexEntry e;
                E c = entry(d, base, e);
                if (c != E::None)
                    return c;
                for (const SvcIndexEntry& o : idx.entries)
                    if (o.id == e.id && o.version == e.version && o.major == e.major)
                        return E::Field;
                idx.entries.push_back(std::move(e));
            }
        } else if (!d.skip_value()) {
            return E::Json;
        }
    }
    if (d.next() != JsonTok::End)
        return E::Json;
    if (seen != 0x1f)
        return E::Field;
    if (idx.expires <= idx.issued || idx.expires - idx.issued > kSvcIndexDays * 86400)
        return E::Expiry;
    out = std::move(idx);
    return E::None;
}

SvcIndexError svc_index_check(const uint8_t* sigp, size_t sn, const uint8_t* json, size_t jn, const std::string& url,
                              int64_t now_s, SvcIndex& out)
{
    out = SvcIndex();
    if (sn != kSvcIndexSigLen || memcmp(sigp, kSvcIndexMagic, kMagicLen) != 0)
        return E::Layout;
    const uint8_t* key = sigp + kMagicLen;
    const uint8_t* lp = key + sig::kIdLen;
    uint32_t len = (uint32_t)lp[0] | (uint32_t)lp[1] << 8 | (uint32_t)lp[2] << 16 | (uint32_t)lp[3] << 24;
    if (len == 0 || len > kSvcIndexMax || len != jn)
        return E::Layout;
    switch (sig::verify(sig::Purpose::SvcIndex, key, sigp, kBodyLen, sigp + kBodyLen)) {
    case sig::Verdict::Ok:
        break;
    case sig::Verdict::UnknownKey:
        return E::Key;
    case sig::Verdict::Bad:
        return E::Signature;
    }
    uint8_t sum[sig::kShaLen];
    sig::sha256(json, jn, sum);
    if (memcmp(sum, lp + 4, sig::kShaLen) != 0)
        return E::Signature;
    SvcIndex idx;
    E c = svc_index_parse(json, jn, url, idx);
    if (c != E::None)
        return c;
    memcpy(idx.key, key, sig::kIdLen);
    memcpy(idx.json_sha, sum, sig::kShaLen);
    idx.test = sig::test_key(sig::Purpose::SvcIndex, key);
    idx.stale = now_s <= 0 || now_s >= idx.expires || idx.issued - now_s > kSvcIssueAhead;
    out = std::move(idx);
    return E::None;
}

const SvcIndexEntry* svc_index_pick(const SvcIndex& idx, const std::string& id, uint8_t board, uint32_t image_seq,
                                    bool dev_image, const SvcFloor& floor)
{
    const SvcIndexEntry* best = nullptr;
    for (const SvcIndexEntry& e : idx.entries) {
        if (e.id != id || e.major != (uint8_t)sp::major)
            continue;
        bool on = false;
        for (uint8_t b : e.boards)
            on = on || b == board;
        if (!on)
            continue;
        if (!dev_image && ((e.min_image && image_seq < e.min_image) || (e.max_image && image_seq > e.max_image)))
            continue;
        if (floor.check(e.id, e.major, e.version) != SvcSig::Ok)
            continue;
        if (!best || e.version > best->version)
            best = &e;
    }
    return best;
}

bool SvcIndexSeq::load(const std::string& path, uid_t owner)
{
    path_ = path;
    entries_.clear();
    std::vector<uint8_t> b;
    int r =
        svc_read_owned(path, owner, kMagicLen + 2 + kSvcSeqMax * (sig::kIdLen + 2 + kSvcUrlMax + 4 + sig::kShaLen), b);
    ok_ = r == 0 || (r > 0 && parse(b.data(), b.size()));
    if (!ok_)
        entries_.clear();
    return ok_;
}

bool SvcIndexSeq::parse(const uint8_t* p, size_t n)
{
    entries_.clear();
    ok_ = false;
    if (n < kMagicLen + 2 || memcmp(p, kSeqMagic, kMagicLen) != 0)
        return false;
    size_t at = kMagicLen, count = (size_t)p[at] | (size_t)p[at + 1] << 8;
    at += 2;
    if (count > kSvcSeqMax)
        return false;
    std::vector<SvcSeqEntry> v;
    for (size_t i = 0; i < count; i++) {
        SvcSeqEntry e;
        if (n - at < sig::kIdLen + 2)
            return false;
        memcpy(e.key, p + at, sig::kIdLen);
        at += sig::kIdLen;
        size_t len = (size_t)p[at] | (size_t)p[at + 1] << 8;
        at += 2;
        if (len == 0 || len > kSvcUrlMax || n - at < len + 4 + sig::kShaLen)
            return false;
        e.url.assign((const char*)p + at, len);
        at += len;
        e.seq = (uint32_t)p[at] | (uint32_t)p[at + 1] << 8 | (uint32_t)p[at + 2] << 16 | (uint32_t)p[at + 3] << 24;
        at += 4;
        memcpy(e.json_sha, p + at, sig::kShaLen);
        at += sig::kShaLen;
        for (const SvcSeqEntry& o : v)
            if (o.url == e.url && memcmp(o.key, e.key, sig::kIdLen) == 0)
                return false;
        v.push_back(std::move(e));
    }
    if (at != n)
        return false;
    entries_ = std::move(v);
    ok_ = true;
    return true;
}

std::string SvcIndexSeq::bytes() const
{
    std::string b(kSeqMagic, kMagicLen);
    b += (char)(entries_.size() & 0xff);
    b += (char)(entries_.size() >> 8);
    for (const SvcSeqEntry& e : entries_) {
        b.append((const char*)e.key, sig::kIdLen);
        b += (char)(e.url.size() & 0xff);
        b += (char)(e.url.size() >> 8);
        b += e.url;
        for (int i = 0; i < 4; i++)
            b += (char)(e.seq >> (8 * i));
        b.append((const char*)e.json_sha, sig::kShaLen);
    }
    return b;
}

SvcIndexError SvcIndexSeq::check(const SvcIndex& idx, const std::string& url) const
{
    std::string at = norm(url);
    if (!ok_)
        return E::Store;
    if (at.empty())
        return E::Url;
    for (const SvcSeqEntry& e : entries_)
        if (e.url == at && memcmp(e.key, idx.key, sig::kIdLen) == 0)
            return idx.seq < e.seq || (idx.seq == e.seq && memcmp(idx.json_sha, e.json_sha, sig::kShaLen) != 0)
                       ? E::Replay
                       : E::None;
    return E::None;
}

SvcIndexError SvcIndexSeq::accept(const SvcIndex& idx, const std::string& url)
{
    E c = check(idx, url);
    if (c != E::None)
        return c;
    std::string at = norm(url);
    std::vector<SvcSeqEntry> old = entries_;
    SvcSeqEntry* e = nullptr;
    for (SvcSeqEntry& x : entries_)
        if (x.url == at && memcmp(x.key, idx.key, sig::kIdLen) == 0)
            e = &x;
    if (!e) {
        if (entries_.size() >= kSvcSeqMax) {
            auto spare = std::find_if(entries_.begin(), entries_.end(), [](const SvcSeqEntry& x) {
                return !sig::known(sig::Purpose::SvcIndex, x.key) || sig::test_key(sig::Purpose::SvcIndex, x.key);
            });
            if (spare == entries_.end())
                return E::Store;
            entries_.erase(spare);
        }
        entries_.push_back(SvcSeqEntry{});
        e = &entries_.back();
        memcpy(e->key, idx.key, sig::kIdLen);
        e->url = at;
    }
    e->seq = idx.seq;
    memcpy(e->json_sha, idx.json_sha, sig::kShaLen);
    std::string b = bytes();
    if (path_.empty() || !write_atomic(path_, b.data(), b.size(), "", 0600)) {
        entries_ = std::move(old);
        return E::Store;
    }
    return E::None;
}

}
