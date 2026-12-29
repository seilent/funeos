#include "webauth.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>

#include "mbedtls/chachapoly.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecp.h"
#include "mbedtls/entropy.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/sha256.h"

extern "C" {
#include "mbedtls/constant_time.h"
}

#include "../core/ifaces.h"
#include "../core/rand.h"
#include "../lib/hidden.h"
#include "../lib/persist.h"
#include "../lib/util.h"
#include "frame.h"

namespace fd {

std::atomic<int> web_inject_fail{0};

namespace {

const uint8_t kM[] = {0x02, 0x88, 0x6e, 0x2f, 0x97, 0xac, 0xe4, 0x6e, 0x55, 0xba, 0x9d, 0xd7, 0x24, 0x25, 0x79, 0xf2,
                      0x99, 0x3b, 0x64, 0xe1, 0x6e, 0xf3, 0xdc, 0xab, 0x95, 0xaf, 0xd4, 0x97, 0x33, 0x3d, 0x8f, 0xa1,
                      0x2f};
const uint8_t kN[] = {0x03, 0xd8, 0xbb, 0xd6, 0xc6, 0x39, 0xc6, 0x29, 0x37, 0xb0, 0x4d, 0x99, 0x7f, 0x38, 0xc3, 0x77,
                      0x07, 0x19, 0xc6, 0x29, 0xd7, 0x01, 0x4d, 0x49, 0xa2, 0x4b, 0x4f, 0x98, 0xba, 0xa1, 0x29, 0x2b,
                      0x49};
constexpr uint8_t kFileIds = 1, kFileTokens = 2, kFileLogin = 4;

int seed(void*, unsigned char* out, size_t len)
{
    if (web_inject_fail & kWebFailSeed)
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    size_t n = 0;
    while (n < len) {
        ssize_t r = rand_fill(out + n, len - n);
        if (r > 0)
            n += (size_t)r;
        else if (!(r < 0 && errno == EINTR))
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    }
    return 0;
}

struct Drbg {
    mbedtls_ctr_drbg_context drbg;
    bool ok = false;

    Drbg()
    {
        mbedtls_ctr_drbg_init(&drbg);
        ok = mbedtls_ctr_drbg_seed(&drbg, seed, nullptr, (const unsigned char*)"funeos-web", 10) == 0;
    }
    ~Drbg() { mbedtls_ctr_drbg_free(&drbg); }
};

enum class Read { absent, ok, bad };

Read read_store(const std::string& path, std::vector<uint8_t>& v, size_t cap, std::string& why)
{
    struct stat st;
    if (lstat(path.c_str(), &st) != 0) {
        why = strerror(errno);
        return errno == ENOENT ? Read::absent : Read::bad;
    }
    if (!S_ISREG(st.st_mode)) {
        why = "not a file";
        return Read::bad;
    }
    errno = 0;
    if (!read_file(path, v, cap)) {
        why = errno ? strerror(errno) : "size";
        return Read::bad;
    }
    return Read::ok;
}

struct Group {
    mbedtls_ecp_group g;
    bool ok = false;

    explicit Group(mbedtls_ecp_group_id id)
    {
        mbedtls_ecp_group_init(&g);
        ok = mbedtls_ecp_group_load(&g, id) == 0;
    }
    ~Group() { mbedtls_ecp_group_free(&g); }
};

struct Point {
    mbedtls_ecp_point p;

    Point() { mbedtls_ecp_point_init(&p); }
    ~Point() { mbedtls_ecp_point_free(&p); }
};

struct Mpi {
    mbedtls_mpi m;

    Mpi() { mbedtls_mpi_init(&m); }
    ~Mpi() { mbedtls_mpi_free(&m); }
};

const mbedtls_md_info_t* sha() { return mbedtls_md_info_from_type(MBEDTLS_MD_SHA256); }

bool encode(const mbedtls_ecp_group& g, const mbedtls_ecp_point& p, WebPoint& out)
{
    size_t n = 0;
    return mbedtls_ecp_point_write_binary(&g, &p, MBEDTLS_ECP_PF_UNCOMPRESSED, &n, out.data(), out.size()) == 0 &&
           n == out.size();
}

bool fake_point(WebOp& o)
{
    Drbg rng;
    Group g(MBEDTLS_ECP_DP_SECP256R1);
    Point p;
    Mpi m;
    return rng.ok && g.ok && mbedtls_mpi_read_binary(&m.m, o.sk.data(), o.sk.size()) == 0 &&
           mbedtls_ecp_mul(&g.g, &p.p, &m.m, &g.g.G, mbedtls_ctr_drbg_random, &rng.drbg) == 0 && encode(g.g, p.p, o.L);
}

void put_len(std::string& s, size_t n)
{
    for (int i = 0; i < 8; i++)
        s.push_back((char)((uint64_t)n >> (8 * i)));
}

void put_field(std::string& s, const void* p, size_t n)
{
    put_len(s, n);
    s.append((const char*)p, n);
}

template <class T> void put_raw(std::vector<uint8_t>& v, const T& x)
{
    const uint8_t* p = (const uint8_t*)&x;
    v.insert(v.end(), p, p + sizeof x);
}

void put_bytes(std::vector<uint8_t>& v, const void* p, size_t n)
{
    const uint8_t* b = (const uint8_t*)p;
    v.insert(v.end(), b, b + n);
}

void put_str(std::vector<uint8_t>& v, const std::string& s)
{
    v.push_back((uint8_t)std::min<size_t>(s.size(), 255));
    put_bytes(v, s.data(), std::min<size_t>(s.size(), 255));
}

struct Reader {
    const std::vector<uint8_t>& v;
    size_t at = 0;
    bool ok = true;

    bool take(void* out, size_t n)
    {
        ok = ok && at + n <= v.size();
        if (ok) {
            memcpy(out, v.data() + at, n);
            at += n;
        }
        return ok;
    }
    std::string str()
    {
        uint8_t n = 0;
        std::string s;
        if (take(&n, 1)) {
            s.resize(n);
            take(&s[0], n);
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

bool write_secret(const std::string& path, const std::vector<uint8_t>& v)
{
    return write_atomic(path, v.data(), v.size(), "", 0600);
}

void wipe(std::vector<uint8_t>& v)
{
    if (!v.empty())
        link_wipe(v.data(), v.size());
}

struct WebFiles {
    std::vector<uint8_t> id, secret, login, tokens;

    ~WebFiles()
    {
        wipe(id);
        wipe(secret);
        wipe(login);
        wipe(tokens);
    }
};

bool account_tag(const WebAccount& a, WebKey& tag)
{
    tag.fill(0);
    if (a.user.empty())
        return true;
    std::vector<uint8_t> v;
    put_str(v, a.user);
    put_raw(v, a.iterations);
    put_bytes(v, a.salt.data(), a.salt.size());
    put_bytes(v, a.w0.data(), a.w0.size());
    put_bytes(v, a.L.data(), a.L.size());
    bool ok = web_sha256(v.data(), v.size(), tag.data());
    wipe(v);
    return ok;
}

}

WebAccount::~WebAccount()
{
    link_wipe(w0.data(), w0.size());
    link_wipe(L.data(), L.size());
}

WebSeal::WebSeal(const WebKey& key, bool hold) : key_(key), hold_(hold)
{
    static const char info[] = "funeos-web pad key 1";
    pad_ok_ = mbedtls_hkdf_expand(sha(), key_.data(), key_.size(), (const uint8_t*)info, sizeof info - 1,
                                  pad_key_.data(), pad_key_.size()) == 0;
}

WebSeal::~WebSeal()
{
    link_wipe(key_.data(), key_.size());
    link_wipe(pad_key_.data(), pad_key_.size());
}

bool WebSeal::pad(uint8_t dir, uint32_t ctr, uint8_t tag, uint8_t* p, size_t n) const
{
    if (!pad_ok_ || n > kWebPadMax)
        return false;
    static const char head[] = "funeos-web scrob pad 1";
    uint8_t info[sizeof head - 1 + 6];
    memcpy(info, head, sizeof head - 1);
    uint8_t* q = info + sizeof head - 1;
    q[0] = dir;
    for (int i = 0; i < 4; i++)
        q[1 + i] = (uint8_t)(ctr >> (8 * i));
    q[5] = tag;
    uint8_t k[kWebPadMax];
    bool ok = mbedtls_hkdf_expand(sha(), pad_key_.data(), pad_key_.size(), info, sizeof info, k, n) == 0;
    for (size_t i = 0; ok && i < n; i++)
        p[i] ^= k[i];
    link_wipe(k, sizeof k);
    return ok;
}

bool WebSeal::check(uint32_t ctr, const std::string& frame, const std::string& mac)
{
    uint8_t want[proto::webMacBytes];
    bool ok = web_mac(key_, ctr, frame, want) && mac.size() == sizeof want && web_same(want, mac.data(), sizeof want);
    link_wipe(want, sizeof want);
    return ok;
}

WebOp::~WebOp()
{
    for (WebKey* k : {&sk, &pb, &pd, &token, &key, &w0, &confirm_v, &confirm_p, &shared})
        link_wipe(k->data(), k->size());
    link_wipe(nd.data(), nd.size());
    link_wipe(nb.data(), nb.size());
    link_wipe(pad.data(), pad.size());
}

int64_t WebCool::until(const std::string& ip, int64_t t) const
{
    for (const Ip& x : ips_)
        if (x.ip == ip && x.until > t)
            return x.until;
    return 0;
}

bool WebCool::full(const std::string& ip, int64_t t) const
{
    if (ips_.size() < kWebIpsMax)
        return false;
    for (const Ip& x : ips_)
        if (x.ip == ip || x.until <= t)
            return false;
    return true;
}

int64_t WebCool::fail(const std::string& ip, int64_t t)
{
    auto it = std::find_if(ips_.begin(), ips_.end(), [&](const Ip& x) { return x.ip == ip; });
    if (it == ips_.end()) {
        if (!evict_ && full(ip, t))
            return 0;
        if (ips_.size() >= kWebIpsMax) {
            auto old = ips_.end();
            for (auto x = ips_.begin(); x != ips_.end(); ++x)
                if (x->until <= t && (old == ips_.end() || x->at < old->at))
                    old = x;
            if (old == ips_.end())
                old = std::min_element(ips_.begin(), ips_.end(),
                                       [](const Ip& a, const Ip& b) { return a.until < b.until; });
            ips_.erase(old);
        }
        ips_.push_back(Ip{ip, 0, 0, t});
        it = ips_.end() - 1;
    }
    it->fails++;
    it->at = t;
    if (it->fails < free_)
        return 0;
    int shift = std::min(it->fails - free_, 30);
    it->until = t + std::min(base_ << shift, max_);
    return it->until;
}

void WebCool::clear(const std::string& ip)
{
    ips_.erase(std::remove_if(ips_.begin(), ips_.end(), [&](const Ip& x) { return x.ip == ip; }), ips_.end());
}

std::vector<std::string> WebCool::recent() const
{
    std::vector<Ip> v = ips_;
    std::sort(v.begin(), v.end(), [](const Ip& a, const Ip& b) { return a.at > b.at; });
    std::vector<std::string> out;
    for (const Ip& x : v)
        out.push_back(x.ip);
    return out;
}

void WebCap::refill(int64_t t)
{
    budget_ = std::min<int64_t>(budget_ + std::max<int64_t>(t - last_, 0), (int64_t)max_ * refill_);
    last_ = t;
}

size_t WebCap::guesses(int64_t t)
{
    while (!seen_.empty() && t - seen_.front() >= window_)
        seen_.pop_front();
    return seen_.size();
}

int64_t WebCap::until(int64_t t)
{
    refill(t);
    return budget_ >= refill_ ? 0 : t + refill_ - budget_;
}

int64_t WebCap::guess(int64_t t)
{
    refill(t);
    budget_ -= refill_;
    guesses(t);
    seen_.push_back(t);
    if (seen_.size() > 4 * max_)
        seen_.pop_front();
    return until(t);
}

WebRandom::WebRandom() : ctx_(new Drbg) {}

bool WebRandom::ok() const { return ((const Drbg*)ctx_)->ok; }

WebRandom::~WebRandom() { delete (Drbg*)ctx_; }

bool WebRandom::fill(void* out, size_t n)
{
    Drbg* d = (Drbg*)ctx_;
    return !(web_inject_fail & kWebFailRandom) && d->ok &&
           mbedtls_ctr_drbg_random(&d->drbg, (unsigned char*)out, n) == 0;
}

WebAuth::WebAuth(std::string dir, Persist* persist) : dir_(std::move(dir)), persist_(persist) { load(); }

WebAuth::~WebAuth()
{
    link_wipe(secret_.data(), secret_.size());
    link_wipe(fake_key_.data(), fake_key_.size());
}

void WebAuth::load()
{
    auto pool = [](const char* what) { fprintf(stderr, "funeos: web random pool %s\n", what); };
    ready_ = rng_.ok();
    if (!ready_)
        pool("not seeded");
    std::string why;
    auto bad = [&](const char* file, const std::string& what) {
        fprintf(stderr, "funeos: web store %s unreadable: %s\n", file, what.c_str());
        ready_ = false;
    };
    std::vector<uint8_t> v;
    Read g = read_store(dir_ + "/id", v, 64, why);
    if (g == Read::ok && v.size() == id_.size())
        memcpy(id_.data(), v.data(), id_.size());
    else if (g != Read::absent)
        bad("id", g == Read::ok ? "size" : why);
    else if (random(id_.data(), id_.size()))
        dirty_ids_ = true;
    else if (std::exchange(ready_, false))
        pool("gave no id");
    g = read_store(dir_ + "/secret", v, 64, why);
    if (g == Read::ok && v.size() == secret_.size())
        memcpy(secret_.data(), v.data(), secret_.size());
    else if (g != Read::absent)
        bad("secret", g == Read::ok ? "size" : why);
    else if (random(secret_.data(), secret_.size()))
        dirty_ids_ = true;
    else if (std::exchange(ready_, false))
        pool("gave no secret");
    wipe(v);
    g = read_store(dir_ + "/login", v, 1024, why);
    bool no_login = g == Read::absent;
    if (g == Read::ok) {
        Reader r{v};
        char magic[4];
        WebAccount a;
        bool ours = r.take(magic, 4) && !memcmp(magic, kWebLoginMagic, 4);
        if (ours) {
            a.user = r.str();
            r.take(&a.iterations, sizeof a.iterations);
            r.take(a.salt.data(), a.salt.size());
            r.take(a.w0.data(), a.w0.size());
            r.take(a.L.data(), a.L.size());
        }
        if (ours && r.ok && r.at == v.size())
            account_ = a;
        else
            bad("login", "form");
        wipe(v);
    } else if (g == Read::bad) {
        bad("login", why);
    }
    g = read_store(dir_ + "/tokens", v, 4096, why);
    lost_ = no_login && g != Read::absent;
    if (g == Read::ok) {
        Reader r{v};
        char magic[4];
        uint8_t n = 0;
        WebKey tag{}, want{};
        std::vector<WebToken> got;
        bool head = r.take(magic, 4) && !memcmp(magic, kWebTokensMagic, 4) && r.take(tag.data(), tag.size()) &&
                    r.take(&n, 1) && n <= kWebTokensMax;
        for (uint8_t i = 0; head && i < n && r.ok; i++) {
            WebToken t;
            uint8_t flags = 0;
            r.take(&t.id, sizeof t.id);
            r.take(&t.first, sizeof t.first);
            r.take(&t.last, sizeof t.last);
            r.take(&flags, 1);
            r.take(t.cur.data(), t.cur.size());
            r.take(t.next.data(), t.next.size());
            r.take(t.old.data(), t.old.size());
            t.label = r.str();
            t.has_next = flags & 1;
            t.has_old = flags & 2;
            if (r.ok && t.id)
                got.push_back(t);
        }
        if (!head || !r.ok || r.at != v.size())
            bad("tokens", "form");
        else if (!account_tag(account_, want))
            bad("tokens", "hash");
        else if (web_same(tag.data(), want.data(), tag.size()))
            tokens_ = got;
        else
            dirty_tokens_ = true;
        wipe(v);
        link_wipe(tag.data(), tag.size());
        link_wipe(want.data(), want.size());
    } else if (g == Read::bad) {
        bad("tokens", why);
    }
    loaded_ = ready_;
    if (ready_)
        refake();
}

void WebAuth::refake()
{
    WebKey tag{};
    auto op = std::make_shared<WebOp>();
    std::string info = "funeos-web fake 1";
    bool ok = account_tag(account_, tag);
    info.append((const char*)tag.data(), tag.size());
    ok = ok && web_hmac(secret_.data(), secret_.size(), info.data(), info.size(), fake_key_.data()) &&
         web_hmac(fake_key_.data(), fake_key_.size(), "L", 1, op->sk.data());
    op->sk[0] &= 0x7f;
    op->sk[31] |= 1;
    link_wipe(tag.data(), tag.size());
    link_wipe(&info[0], info.size());
    faked_ = false;
    fake_L_.fill(0);
    faking_ = ok ? run(fake_point, op) : nullptr;
    if (!faking_ || faking_->ready())
        fake_done();
}

void WebAuth::fake_done()
{
    std::shared_ptr<WebOp> op = std::move(faking_);
    faked_ = op && op->ok;
    if (faked_) {
        fake_L_ = op->L;
        return;
    }
    link_wipe(fake_key_.data(), fake_key_.size());
    fprintf(stderr, "funeos: web fake login values not made\n");
    ready_ = false;
}

bool WebAuth::remake()
{
    if (!loaded_ || ready_)
        return ready_;
    ready_ = true;
    refake();
    return ready_;
}

void WebAuth::set_account(const WebAccount& a)
{
    account_ = a;
    dirty_login_ = true;
    lost_ = false;
    refake();
}

void WebAuth::drop_account()
{
    account_ = WebAccount();
    dirty_login_ = true;
    lost_ = false;
    epoch_++;
    refake();
}

void WebAuth::keep()
{
    kept_account_ = account_;
    kept_tokens_ = tokens_;
    kept_lost_ = lost_;
    for (const Admit& a : admits_)
        if (a.evicted.id && a.epoch == epoch_)
            kept_tokens_.push_back(a.evicted);
}

std::shared_ptr<WebOp> WebAuth::commit(uint32_t own)
{
    kept_epoch_ = epoch_;
    kept_own_ = own;
    kept_op_ = save();
    return kept_op_;
}

void WebAuth::poll()
{
    if (faking_ && faking_->ready())
        fake_done();
    landed_.clear();
    while (!saving_.empty() && saving_.front().op->ready()) {
        Saving s = std::move(saving_.front());
        saving_.pop_front();
        if (s.op->ok) {
            failed_ &= (uint8_t)~s.files;
            continue;
        }
        failed_ |= s.files;
        dirty_ids_ = dirty_ids_ || (s.files & kFileIds);
        dirty_tokens_ = dirty_tokens_ || (s.files & kFileTokens);
        dirty_login_ = dirty_login_ || (s.files & kFileLogin);
    }
    bool undone = false;
    while (!admits_.empty() && admits_.front().op->ready()) {
        Admit a = std::move(admits_.front());
        admits_.pop_front();
        if (a.op->ok) {
            if (a.evicted.id) {
                evicted_.push_back(a.evicted.id);
                kept_tokens_.erase(std::remove_if(kept_tokens_.begin(), kept_tokens_.end(),
                                                  [&](const WebToken& t) { return t.id == a.evicted.id; }),
                                   kept_tokens_.end());
            }
            landed_.push_back(a);
            continue;
        }
        bool back = epoch_ == a.epoch;
        tokens_.erase(std::remove_if(tokens_.begin(), tokens_.end(), [&](const WebToken& t) { return t.id == a.id; }),
                      tokens_.end());
        kept_tokens_.erase(
            std::remove_if(kept_tokens_.begin(), kept_tokens_.end(), [&](const WebToken& t) { return t.id == a.id; }),
            kept_tokens_.end());
        dirty_tokens_ = true;
        if (back)
            put(a.evicted);
        undone = true;
    }
    if (undone)
        save();
    if (!kept_op_ || !kept_op_->ready())
        return;
    bool ok = kept_op_->ok;
    kept_op_.reset();
    if (!ok) {
        if (!account_.user.empty()) {
            account_ = kept_account_;
            refake();
        }
        lost_ = kept_lost_;
        if (epoch_ == kept_epoch_)
            tokens_ = kept_tokens_;
        else
            tokens_.erase(std::remove_if(tokens_.begin(), tokens_.end(),
                                         [&](const WebToken& t) { return t.id == kept_own_; }),
                          tokens_.end());
        dirty_login_ = dirty_tokens_ = true;
        save();
    }
    kept_account_ = WebAccount();
    kept_tokens_.clear();
}

WebToken* WebAuth::token(uint32_t id)
{
    for (WebToken& t : tokens_)
        if (t.id == id)
            return &t;
    return nullptr;
}

uint32_t WebAuth::new_id()
{
    uint32_t id = 0;
    while (!id || token(id))
        if (!random(&id, sizeof id))
            return 0;
    return id;
}

uint32_t WebAuth::add(uint32_t id, const WebKey& cur, const std::string& label, int64_t wall, WebToken* evicted)
{
    if (evicted)
        *evicted = WebToken();
    if (!id || token(id))
        return 0;
    if (tokens_.size() >= kWebTokensMax) {
        auto old = std::min_element(tokens_.begin(), tokens_.end(),
                                    [](const WebToken& a, const WebToken& b) { return a.last < b.last; });
        if (evicted)
            *evicted = *old;
        tokens_.erase(old);
    }
    WebToken t;
    t.id = id;
    t.cur = cur;
    t.label = label;
    t.first = t.last = wall;
    tokens_.push_back(t);
    dirty_tokens_ = true;
    return id;
}

std::shared_ptr<WebOp> WebAuth::admit(uint32_t id, const WebKey& cur, const std::string& label, int64_t wall)
{
    WebToken evicted;
    uint32_t got = add(id, cur, label, wall, &evicted);
    std::shared_ptr<WebOp> op = save();
    if (got)
        admits_.push_back({op, got, epoch_, evicted});
    return op;
}

void WebAuth::unadmit(uint32_t id)
{
    WebToken back;
    for (std::deque<Admit>* q : {&landed_, &admits_}) {
        auto it = std::find_if(q->begin(), q->end(), [&](const Admit& a) { return a.id == id; });
        if (it == q->end())
            continue;
        if (it->epoch == epoch_)
            back = it->evicted;
        q->erase(it);
    }
    tokens_.erase(std::remove_if(tokens_.begin(), tokens_.end(), [&](const WebToken& t) { return t.id == id; }),
                  tokens_.end());
    kept_tokens_.erase(
        std::remove_if(kept_tokens_.begin(), kept_tokens_.end(), [&](const WebToken& t) { return t.id == id; }),
        kept_tokens_.end());
    dirty_tokens_ = true;
    if (put(back))
        evicted_.erase(std::remove(evicted_.begin(), evicted_.end(), back.id), evicted_.end());
}

const WebToken* WebAuth::evicting(uint32_t id) const
{
    for (const std::deque<Admit>* q : {&landed_, &admits_})
        for (const Admit& a : *q)
            if (id && a.evicted.id == id && a.epoch == epoch_)
                return &a.evicted;
    return nullptr;
}

bool WebAuth::put(const WebToken& t)
{
    if (!t.id || token(t.id) || tokens_.size() >= kWebTokensMax)
        return false;
    tokens_.push_back(t);
    dirty_tokens_ = true;
    return true;
}

void WebAuth::drop(uint32_t id)
{
    tokens_.erase(std::remove_if(tokens_.begin(), tokens_.end(), [&](const WebToken& t) { return t.id == id; }),
                  tokens_.end());
    dirty_tokens_ = true;
    epoch_++;
}

void WebAuth::drop_tokens()
{
    tokens_.clear();
    dirty_tokens_ = true;
    epoch_++;
}

bool WebAuth::fake(const std::string& user, WebKey& salt, WebKey& w0, WebPoint& L) const
{
    bool ok = faked_ &&
              web_hmac(fake_key_.data(), fake_key_.size(), ("salt " + user).data(), user.size() + 5, salt.data()) &&
              web_hmac(fake_key_.data(), fake_key_.size(), ("w0 " + user).data(), user.size() + 3, w0.data());
    w0[0] &= 0x7f;
    w0[31] |= 1;
    L = ok ? fake_L_ : WebPoint{};
    return ok;
}

std::shared_ptr<WebOp> WebAuth::track(std::shared_ptr<WebOp> op, uint8_t files)
{
    saving_.push_back({op, files});
    return op;
}

std::shared_ptr<WebOp> WebAuth::save()
{
    WebKey tag{};
    uint8_t which = (uint8_t)((dirty_ids_ ? kFileIds : 0) | (dirty_tokens_ || dirty_login_ ? kFileTokens : 0) |
                              (dirty_login_ ? kFileLogin : 0));
    if (!loaded_)
        return track(run([](WebOp&) { return false; }), which);
    if (!account_tag(account_, tag)) {
        fprintf(stderr, "funeos: web login store not written: account hash\n");
        link_wipe(tag.data(), tag.size());
        return track(run([](WebOp&) { return false; }), which);
    }
    auto files = std::make_shared<WebFiles>();
    std::vector<uint8_t> &id = files->id, &secret = files->secret, &login = files->login, &tokens = files->tokens;
    bool ids = std::exchange(dirty_ids_, false), lg = std::exchange(dirty_login_, false),
         tk = std::exchange(dirty_tokens_, false) || lg;
    if (ids) {
        put_bytes(id, id_.data(), id_.size());
        put_bytes(secret, secret_.data(), secret_.size());
    }
    if (lg) {
        put_bytes(login, kWebLoginMagic, 4);
        put_str(login, account_.user);
        put_raw(login, account_.iterations);
        put_bytes(login, account_.salt.data(), account_.salt.size());
        put_bytes(login, account_.w0.data(), account_.w0.size());
        put_bytes(login, account_.L.data(), account_.L.size());
    }
    if (tk) {
        put_bytes(tokens, kWebTokensMagic, 4);
        put_bytes(tokens, tag.data(), tag.size());
        tokens.push_back((uint8_t)tokens_.size());
        for (const WebToken& t : tokens_) {
            put_raw(tokens, t.id);
            put_raw(tokens, t.first);
            put_raw(tokens, t.last);
            tokens.push_back((uint8_t)((t.has_next ? 1 : 0) | (t.has_old ? 2 : 0)));
            put_bytes(tokens, t.cur.data(), t.cur.size());
            put_bytes(tokens, t.next.data(), t.next.size());
            put_bytes(tokens, t.old.data(), t.old.size());
            put_str(tokens, t.label);
        }
    }
    link_wipe(tag.data(), tag.size());
    std::string dir = dir_;
    bool del = lg && account_.user.empty();
    std::shared_ptr<WebOp> op = run([files, dir, ids, lg, tk, del](WebOp&) {
        bool ok = own_dir(dir);
        ok = ok && (!ids || (write_secret(dir + "/id", files->id) && write_secret(dir + "/secret", files->secret)));
        ok = ok && (!del || write_secret(dir + "/login", files->login));
        ok = ok && (!tk || write_secret(dir + "/tokens", files->tokens));
        ok = ok && (!lg || del || write_secret(dir + "/login", files->login));
        if (!ok)
            fprintf(stderr, "funeos: web login store write failed: %s\n", strerror(errno));
        return ok;
    });
    return track(op, which);
}

std::shared_ptr<WebOp> WebAuth::run(std::function<bool(WebOp&)> fn, std::shared_ptr<WebOp> op)
{
    if (!op)
        op = std::make_shared<WebOp>();
    {
        std::lock_guard<std::mutex> l(op->mu);
        op->done = op->ok = false;
    }
    auto job = [op, fn = std::move(fn)] {
        bool ok = fn(*op);
        std::lock_guard<std::mutex> l(op->mu);
        op->ok = ok;
        op->done = true;
    };
    if (persist_)
        persist_->call(std::move(job));
    else
        job();
    return op;
}

std::string web_clean(const std::string& s) { return web_clean(s, (size_t)proto::webLabelMaxBytes); }

std::string web_clean(const std::string& s, size_t most)
{
    std::string out, one;
    const char* p = s.data();
    const char* end = p + s.size();
    while (p < end) {
        uint32_t c = utf8_next(p, end);
        if (text_mark(c))
            continue;
        one.clear();
        utf8_put(one, c);
        if (c == 0x1f3f4) {
            size_t n = text_flag_tags(p, end);
            one.append(p, n);
            p += n;
        }
        if (out.size() + one.size() > most)
            break;
        out += one;
    }
    return out;
}

std::string web_fold(const std::string& s)
{
    std::string out = s;
    for (char& c : out)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return out;
}

bool web_sha256(const void* p, size_t n, uint8_t* out)
{
    return !(web_inject_fail & kWebFailHash) && mbedtls_sha256((const uint8_t*)p, n, out, 0) == 0;
}

WebHash::WebHash() : ctx_(new mbedtls_sha256_context) { reset(); }

WebHash::~WebHash()
{
    mbedtls_sha256_free((mbedtls_sha256_context*)ctx_);
    delete (mbedtls_sha256_context*)ctx_;
}

WebHash::WebHash(const WebHash& o) : ctx_(new mbedtls_sha256_context)
{
    mbedtls_sha256_init((mbedtls_sha256_context*)ctx_);
    mbedtls_sha256_clone((mbedtls_sha256_context*)ctx_, (const mbedtls_sha256_context*)o.ctx_);
}

WebHash& WebHash::operator=(const WebHash& o)
{
    if (this != &o)
        mbedtls_sha256_clone((mbedtls_sha256_context*)ctx_, (const mbedtls_sha256_context*)o.ctx_);
    return *this;
}

void WebHash::reset()
{
    auto* c = (mbedtls_sha256_context*)ctx_;
    mbedtls_sha256_init(c);
    mbedtls_sha256_starts(c, 0);
}

void WebHash::add(const void* p, size_t n)
{
    mbedtls_sha256_update((mbedtls_sha256_context*)ctx_, (const uint8_t*)p, n);
}

bool WebHash::end(uint8_t* out) const
{
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_clone(&c, (const mbedtls_sha256_context*)ctx_);
    bool ok = !(web_inject_fail & kWebFailHash) && mbedtls_sha256_finish(&c, out) == 0;
    mbedtls_sha256_free(&c);
    return ok;
}

void WebHash::save(uint8_t* out) const
{
    const auto* c = (const mbedtls_sha256_context*)ctx_;
    for (int i = 0; i < 8; i++)
        for (int k = 0; k < 4; k++)
            out[i * 4 + k] = (uint8_t)(c->MBEDTLS_PRIVATE(state)[i] >> (8 * k));
    for (int i = 0; i < 2; i++)
        for (int k = 0; k < 4; k++)
            out[32 + i * 4 + k] = (uint8_t)(c->MBEDTLS_PRIVATE(total)[i] >> (8 * k));
    memcpy(out + 40, c->MBEDTLS_PRIVATE(buffer), 64);
}

void WebHash::load(const uint8_t* in)
{
    reset();
    auto* c = (mbedtls_sha256_context*)ctx_;
    for (int i = 0; i < 8; i++) {
        uint32_t v = 0;
        for (int k = 4; k-- > 0;)
            v = v << 8 | in[i * 4 + k];
        c->MBEDTLS_PRIVATE(state)[i] = v;
    }
    for (int i = 0; i < 2; i++) {
        uint32_t v = 0;
        for (int k = 4; k-- > 0;)
            v = v << 8 | in[32 + i * 4 + k];
        c->MBEDTLS_PRIVATE(total)[i] = v;
    }
    memcpy(c->MBEDTLS_PRIVATE(buffer), in + 40, 64);
}

bool web_hmac(const uint8_t* key, size_t kn, const void* p, size_t n, uint8_t* out)
{
    return !(web_inject_fail & kWebFailHmac) && mbedtls_md_hmac(sha(), key, kn, (const uint8_t*)p, n, out) == 0;
}

bool web_derive(const uint8_t* salt, size_t sn, const uint8_t* ikm, size_t in, const std::string& info, uint8_t* out,
                size_t on)
{
    return !(web_inject_fail & kWebFailDerive) &&
           mbedtls_hkdf(sha(), salt, sn, ikm, in, (const uint8_t*)info.data(), info.size(), out, on) == 0;
}

bool web_same(const void* a, const void* b, size_t n) { return mbedtls_ct_memcmp(a, b, n) == 0; }

bool web_x25519(const uint8_t* scalar, const uint8_t* u, uint8_t* out)
{
    Drbg rng;
    Group g(MBEDTLS_ECP_DP_CURVE25519);
    Point p, r;
    Mpi d;
    uint8_t k[32];
    memcpy(k, scalar, sizeof k);
    k[0] &= 248;
    k[31] &= 127;
    k[31] |= 64;
    size_t n = 0;
    bool ok = rng.ok && g.ok && mbedtls_mpi_read_binary_le(&d.m, k, sizeof k) == 0 &&
              mbedtls_ecp_point_read_binary(&g.g, &p.p, u, 32) == 0 &&
              mbedtls_ecp_mul(&g.g, &r.p, &d.m, &p.p, mbedtls_ctr_drbg_random, &rng.drbg) == 0 &&
              mbedtls_ecp_point_write_binary(&g.g, &r.p, MBEDTLS_ECP_PF_UNCOMPRESSED, &n, out, 32) == 0 && n == 32;
    link_wipe(k, sizeof k);
    uint8_t any = 0;
    for (size_t i = 0; ok && i < 32; i++)
        any |= out[i];
    return ok && any;
}

bool web_point(const uint8_t* p, size_t n)
{
    Group g(MBEDTLS_ECP_DP_SECP256R1);
    Point x;
    return g.ok && n == (size_t)proto::webShareBytes && p[0] == 0x04 &&
           mbedtls_ecp_point_read_binary(&g.g, &x.p, p, n) == 0 && mbedtls_ecp_check_pubkey(&g.g, &x.p) == 0;
}

bool web_scalar(const uint8_t* p, size_t n)
{
    Group g(MBEDTLS_ECP_DP_SECP256R1);
    Mpi d;
    return g.ok && n == (size_t)proto::webScalarBytes && mbedtls_mpi_read_binary(&d.m, p, n) == 0 &&
           mbedtls_mpi_cmp_int(&d.m, 0) > 0 && mbedtls_mpi_cmp_mpi(&d.m, &g.g.N) < 0;
}

std::string web_transcript(const std::string& context, const std::string& id_p, const std::string& id_v,
                           const WebPoint& x, const WebPoint& y, const WebPoint& z, const WebPoint& v,
                           const WebKey& w0)
{
    Group g(MBEDTLS_ECP_DP_SECP256R1);
    Point m, n;
    WebPoint em{}, en{};
    std::string tt;
    if (!g.ok || mbedtls_ecp_point_read_binary(&g.g, &m.p, kM, sizeof kM) ||
        mbedtls_ecp_point_read_binary(&g.g, &n.p, kN, sizeof kN) || !encode(g.g, m.p, em) || !encode(g.g, n.p, en))
        return tt;
    put_field(tt, context.data(), context.size());
    put_field(tt, id_p.data(), id_p.size());
    put_field(tt, id_v.data(), id_v.size());
    put_field(tt, em.data(), em.size());
    put_field(tt, en.data(), en.size());
    put_field(tt, x.data(), x.size());
    put_field(tt, y.data(), y.size());
    put_field(tt, z.data(), z.size());
    put_field(tt, v.data(), v.size());
    put_field(tt, w0.data(), w0.size());
    return tt;
}

bool web_spake(const std::string& context, WebOp& op, const WebKey* y_in)
{
    Drbg rng;
    Group g(MBEDTLS_ECP_DP_SECP256R1);
    Point m, n, x, l, a, b, yp, c, t, z, v;
    Mpi w0, nw0, y, one;
    auto f = mbedtls_ctr_drbg_random;
    void* r = &rng.drbg;
    bool ok = rng.ok && g.ok && mbedtls_ecp_point_read_binary(&g.g, &m.p, kM, sizeof kM) == 0 &&
              mbedtls_ecp_point_read_binary(&g.g, &n.p, kN, sizeof kN) == 0 &&
              mbedtls_ecp_point_read_binary(&g.g, &x.p, op.x.data(), op.x.size()) == 0 &&
              mbedtls_ecp_check_pubkey(&g.g, &x.p) == 0 &&
              mbedtls_ecp_point_read_binary(&g.g, &l.p, op.L.data(), op.L.size()) == 0 &&
              mbedtls_mpi_read_binary(&w0.m, op.w0.data(), op.w0.size()) == 0 &&
              mbedtls_mpi_sub_mpi(&nw0.m, &g.g.N, &w0.m) == 0 && mbedtls_mpi_lset(&one.m, 1) == 0;
    if (ok && y_in)
        ok = mbedtls_mpi_read_binary(&y.m, y_in->data(), y_in->size()) == 0;
    else if (ok)
        ok = mbedtls_ecp_gen_privkey(&g.g, &y.m, f, r) == 0;
    ok = ok && mbedtls_ecp_mul(&g.g, &a.p, &y.m, &g.g.G, f, r) == 0 &&
         mbedtls_ecp_mul(&g.g, &b.p, &w0.m, &n.p, f, r) == 0 && mbedtls_ecp_muladd(&g.g, &yp.p, &one.m, &a.p, &one.m, &b.p) == 0 &&
         mbedtls_ecp_mul(&g.g, &c.p, &nw0.m, &m.p, f, r) == 0 &&
         mbedtls_ecp_muladd(&g.g, &t.p, &one.m, &x.p, &one.m, &c.p) == 0 && !mbedtls_ecp_is_zero(&t.p) &&
         mbedtls_ecp_mul(&g.g, &z.p, &y.m, &t.p, f, r) == 0 && mbedtls_ecp_mul(&g.g, &v.p, &y.m, &l.p, f, r) == 0;
    WebPoint ez{}, ev{};
    ok = ok && encode(g.g, yp.p, op.y) && encode(g.g, z.p, ez) && encode(g.g, v.p, ev);
    std::string tt = ok ? web_transcript(context, op.id_p, op.id_v, op.x, op.y, ez, ev, op.w0) : std::string();
    uint8_t main[32], confirm[64];
    ok = ok && !tt.empty();
    if (ok) {
        ok = web_sha256(tt.data(), tt.size(), main) &&
             web_derive(nullptr, 0, main, sizeof main, "ConfirmationKeys", confirm, sizeof confirm) &&
             web_derive(nullptr, 0, main, sizeof main, "SharedKey", op.shared.data(), op.shared.size());
    }
    ok = ok && web_hmac(confirm + 32, 32, op.x.data(), op.x.size(), op.confirm_v.data()) &&
         web_hmac(confirm, 32, op.y.data(), op.y.size(), op.confirm_p.data());
    link_wipe(main, sizeof main);
    link_wipe(confirm, sizeof confirm);
    link_wipe(ez.data(), ez.size());
    link_wipe(ev.data(), ev.size());
    if (!tt.empty())
        link_wipe(&tt[0], tt.size());
    return ok;
}

bool web_proof(const WebKey& t, const uint8_t* nonce, uint64_t boot, uint8_t* out)
{
    std::string m = "funeos-web auth 1";
    m.append((const char*)nonce, proto::webNonceBytes);
    for (int i = 0; i < 8; i++)
        m.push_back((char)(boot >> (8 * i)));
    return web_hmac(t.data(), t.size(), m.data(), m.size(), out);
}

bool web_mac(const WebKey& k, uint32_t ctr, const std::string& frame, uint8_t* out)
{
    mbedtls_md_context_t c;
    mbedtls_md_init(&c);
    uint8_t le[4] = {(uint8_t)ctr, (uint8_t)(ctr >> 8), (uint8_t)(ctr >> 16), (uint8_t)(ctr >> 24)};
    uint8_t full[32];
    bool ok = !(web_inject_fail & kWebFailMac) && mbedtls_md_setup(&c, sha(), 1) == 0 &&
              mbedtls_md_hmac_starts(&c, k.data(), k.size()) == 0 &&
              mbedtls_md_hmac_update(&c, le, sizeof le) == 0 &&
              mbedtls_md_hmac_update(&c, (const uint8_t*)frame.data(), frame.size()) == 0 &&
              mbedtls_md_hmac_finish(&c, full) == 0;
    mbedtls_md_free(&c);
    if (ok)
        memcpy(out, full, proto::webMacBytes);
    link_wipe(full, sizeof full);
    return ok;
}

bool web_aead_seal(const WebKey& k, uint64_t n, const void* ad, size_t an, const void* in, size_t len, uint8_t* out)
{
    uint8_t nonce[12] = {};
    for (int i = 0; i < 8; i++)
        nonce[4 + i] = (uint8_t)(n >> (8 * i));
    mbedtls_chachapoly_context c;
    mbedtls_chachapoly_init(&c);
    bool ok = mbedtls_chachapoly_setkey(&c, k.data()) == 0 &&
              mbedtls_chachapoly_encrypt_and_tag(&c, len, nonce, (const uint8_t*)ad, an, (const uint8_t*)in, out,
                                                 out + len) == 0;
    mbedtls_chachapoly_free(&c);
    return ok;
}

bool web_aead_open(const WebKey& k, uint64_t n, const void* ad, size_t an, const void* in, size_t len, uint8_t* out)
{
    if (len < kWebAeadTag)
        return false;
    uint8_t nonce[12] = {};
    for (int i = 0; i < 8; i++)
        nonce[4 + i] = (uint8_t)(n >> (8 * i));
    const uint8_t* p = (const uint8_t*)in;
    size_t body = len - kWebAeadTag;
    mbedtls_chachapoly_context c;
    mbedtls_chachapoly_init(&c);
    bool ok = mbedtls_chachapoly_setkey(&c, k.data()) == 0 &&
              mbedtls_chachapoly_auth_decrypt(&c, body, nonce, (const uint8_t*)ad, an, p + body, p, out) == 0;
    mbedtls_chachapoly_free(&c);
    return ok;
}

bool web_sas(const WebKey& pb, const WebKey& pd, const WebPairNonce& nb, const WebPairNonce& nd, uint32_t& out)
{
    std::string m = "funeos-web sas";
    m.append((const char*)pb.data(), pb.size()).append((const char*)pd.data(), pd.size());
    m.append((const char*)nb.data(), nb.size()).append((const char*)nd.data(), nd.size());
    uint8_t h[32];
    if (!web_sha256(m.data(), m.size(), h))
        return false;
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v = v << 8 | h[i];
    out = (uint32_t)(v % 1000000);
    return true;
}

bool web_pad(const uint8_t* shared, const WebKey& pb, const WebKey& pd, const WebPairNonce& nb, const WebPairNonce& nd,
             WebPad& out)
{
    std::string salt((const char*)nb.data(), nb.size()), info = "funeos-web account 1";
    salt.append((const char*)nd.data(), nd.size());
    info.append((const char*)pb.data(), pb.size()).append((const char*)pd.data(), pd.size());
    return web_derive((const uint8_t*)salt.data(), salt.size(), shared, 32, info, out.data(), out.size());
}

}
