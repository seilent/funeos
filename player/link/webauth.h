#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "proto.h"
#include "session.h"

namespace fd {

class Persist;

constexpr size_t kWebTokensMax = 8;
constexpr size_t kWebIpsMax = 16;
constexpr int kWebPairFree = 2;
constexpr int64_t kWebPairCoolMs = 60000;
constexpr int64_t kWebPairCoolMaxMs = 3600000;
constexpr int kWebLoginFree = 5;
constexpr int64_t kWebLoginCoolMs = 600000;
constexpr int64_t kWebLoginCoolMaxMs = 86400000;
constexpr size_t kWebCapGuesses = 10;
constexpr int64_t kWebCapWindowMs = 600000;
constexpr int64_t kWebCapRefillMs = 900000;
constexpr const char* kWebContext = "funeos-web login 1";
constexpr size_t kWebPadMax = 256;
constexpr int kWebFailMac = 1;
constexpr int kWebFailDerive = 2;
constexpr int kWebFailRandom = 4;
constexpr int kWebFailHmac = 8;
constexpr int kWebFailSeed = 16;
constexpr int kWebFailHash = 32;

extern std::atomic<int> web_inject_fail;

using WebKey = std::array<uint8_t, 32>;
using WebNonce = std::array<uint8_t, proto::webNonceBytes>;
using WebPairNonce = std::array<uint8_t, proto::webPairNonceBytes>;
using WebPoint = std::array<uint8_t, proto::webShareBytes>;
using WebPad = std::array<uint8_t, proto::webScalarBytes + proto::webShareBytes>;

struct WebToken {
    uint32_t id = 0;
    WebKey cur{}, next{}, old{};
    bool has_next = false, has_old = false;
    std::string label;
    int64_t first = 0, last = 0;

    ~WebToken()
    {
        link_wipe(cur.data(), cur.size());
        link_wipe(next.data(), next.size());
        link_wipe(old.data(), old.size());
    }
};

struct WebAccount {
    std::string user;
    WebKey salt{}, w0{};
    WebPoint L{};
    uint32_t iterations = 0;

    ~WebAccount();
};

struct WebOp {
    std::mutex mu;
    bool done = false, ok = false;
    WebKey sk{}, pd{}, pb{}, token{}, key{}, w0{}, confirm_v{}, confirm_p{}, shared{};
    WebPairNonce nd{}, nb{};
    WebPoint L{}, x{}, y{};
    WebPad pad{};
    std::string id_p, id_v;
    uint32_t sas = 0;

    ~WebOp();
    bool ready()
    {
        std::lock_guard<std::mutex> l(mu);
        return done;
    }
};

struct WebAsk {
    uint32_t gen = 0;
    std::string label, ip, sas;
    bool reset = false;
    int64_t until = 0;
};

class WebCool {
public:
    WebCool(int free, int64_t base, int64_t max, bool evict = false)
        : free_(free), base_(base), max_(max), evict_(evict)
    {
    }
    int64_t until(const std::string& ip, int64_t t) const;
    bool full(const std::string& ip, int64_t t) const;
    int64_t fail(const std::string& ip, int64_t t);
    void clear(const std::string& ip);
    void clear() { ips_.clear(); }
    std::vector<std::string> recent() const;

private:
    struct Ip {
        std::string ip;
        int fails = 0;
        int64_t until = 0, at = 0;
    };

    int free_;
    int64_t base_, max_;
    bool evict_;
    std::vector<Ip> ips_;
};

class WebCap {
public:
    WebCap(size_t max = kWebCapGuesses, int64_t refill = kWebCapRefillMs, int64_t window = kWebCapWindowMs)
        : max_(max), refill_(refill), window_(window), budget_((int64_t)max * refill)
    {
    }
    int64_t until(int64_t t);
    int64_t guess(int64_t t);
    size_t guesses(int64_t t);

private:
    void refill(int64_t t);

    size_t max_;
    int64_t refill_, window_;
    std::deque<int64_t> seen_;
    int64_t budget_, last_ = 0;
};

class WebSeal : public LinkSeal {
public:
    WebSeal(const WebKey& key, bool hold);
    ~WebSeal() override;
    bool check(uint32_t ctr, const std::string& frame, const std::string& mac) override;
    bool held() const override { return hold_; }
    void release() { hold_ = false; }
    bool pad(uint8_t dir, uint32_t ctr, uint8_t tag, uint8_t* p, size_t n) const;

private:
    WebKey key_, pad_key_{};
    bool hold_, pad_ok_ = false;
};

class WebRandom {
public:
    WebRandom();
    ~WebRandom();
    WebRandom(const WebRandom&) = delete;
    WebRandom& operator=(const WebRandom&) = delete;
    bool ok() const;
    bool fill(void* out, size_t n);

private:
    void* ctx_;
};

constexpr size_t kWebHashBytes = 104;
constexpr size_t kWebAeadTag = 16;

class WebHash {
public:
    WebHash();
    ~WebHash();
    WebHash(const WebHash& o);
    WebHash& operator=(const WebHash& o);
    void reset();
    void add(const void* p, size_t n);
    bool end(uint8_t* out) const;
    void save(uint8_t* out) const;
    void load(const uint8_t* in);

private:
    void* ctx_;
};

class WebAuth {
public:
    WebAuth(std::string dir, Persist* persist);
    ~WebAuth();
    WebAuth(const WebAuth&) = delete;
    WebAuth& operator=(const WebAuth&) = delete;

    bool ready() const { return ready_; }
    bool loaded() const { return loaded_; }
    bool lost() const { return lost_; }
    bool remake();
    const std::array<uint8_t, proto::webIdBytes>& id() const { return id_; }
    const WebAccount* account() const { return account_.user.empty() ? nullptr : &account_; }
    void set_account(const WebAccount& a);
    void drop_account();
    void keep();
    std::shared_ptr<WebOp> commit(uint32_t own);
    bool committing() const { return (bool)kept_op_; }
    bool saving() const { return !saving_.empty(); }
    bool faking() const { return (bool)faking_; }
    bool unsaved() const { return failed_ != 0; }
    void poll();
    const std::vector<WebToken>& tokens() const { return tokens_; }
    WebToken* token(uint32_t id);
    uint32_t add(uint32_t id, const WebKey& cur, const std::string& label, int64_t wall, WebToken* evicted = nullptr);
    bool put(const WebToken& t);
    std::shared_ptr<WebOp> admit(uint32_t id, const WebKey& cur, const std::string& label, int64_t wall);
    void unadmit(uint32_t id);
    const WebToken* evicting(uint32_t id) const;
    std::vector<uint32_t> take_evicted() { return std::exchange(evicted_, {}); }
    uint32_t new_id();
    void drop(uint32_t id);
    void drop_tokens();
    void touched() { dirty_tokens_ = true; }
    bool random(void* out, size_t n) { return rng_.fill(out, n); }
    bool fake(const std::string& user, WebKey& salt, WebKey& w0, WebPoint& L) const;
    std::shared_ptr<WebOp> save();
    std::shared_ptr<WebOp> run(std::function<bool(WebOp&)> fn, std::shared_ptr<WebOp> op = nullptr);

    WebCool pair_cool{kWebPairFree, kWebPairCoolMs, kWebPairCoolMaxMs, true};
    WebCool login_cool{kWebLoginFree, kWebLoginCoolMs, kWebLoginCoolMaxMs};
    WebCap cap;

private:
    struct Saving {
        std::shared_ptr<WebOp> op;
        uint8_t files = 0;
    };
    struct Admit {
        std::shared_ptr<WebOp> op;
        uint32_t id = 0, epoch = 0;
        WebToken evicted;
    };

    void load();
    void refake();
    void fake_done();
    std::shared_ptr<WebOp> track(std::shared_ptr<WebOp> op, uint8_t files);

    std::string dir_;
    Persist* persist_;
    WebRandom rng_;
    std::array<uint8_t, proto::webIdBytes> id_{};
    WebKey secret_{}, fake_key_{};
    WebPoint fake_L_{};
    WebAccount account_, kept_account_;
    std::vector<WebToken> tokens_, kept_tokens_;
    std::shared_ptr<WebOp> kept_op_, faking_;
    std::deque<Saving> saving_;
    std::deque<Admit> admits_, landed_;
    std::vector<uint32_t> evicted_;
    uint32_t epoch_ = 0, kept_epoch_ = 0, kept_own_ = 0;
    uint8_t failed_ = 0;
    bool ready_ = true, loaded_ = false, faked_ = false, dirty_ids_ = false, dirty_login_ = false,
         dirty_tokens_ = false, lost_ = false, kept_lost_ = false;
};

std::string web_clean(const std::string& s);
std::string web_clean(const std::string& s, size_t most);
std::string web_fold(const std::string& s);
bool web_sha256(const void* p, size_t n, uint8_t* out);
bool web_hmac(const uint8_t* key, size_t kn, const void* p, size_t n, uint8_t* out);
bool web_derive(const uint8_t* salt, size_t sn, const uint8_t* ikm, size_t in, const std::string& info, uint8_t* out,
                size_t on);
bool web_same(const void* a, const void* b, size_t n);
bool web_x25519(const uint8_t* scalar, const uint8_t* u, uint8_t* out);
bool web_point(const uint8_t* p, size_t n);
bool web_scalar(const uint8_t* p, size_t n);
std::string web_transcript(const std::string& context, const std::string& id_p, const std::string& id_v,
                           const WebPoint& x, const WebPoint& y, const WebPoint& z, const WebPoint& v,
                           const WebKey& w0);
bool web_spake(const std::string& context, WebOp& op, const WebKey* y);
bool web_proof(const WebKey& t, const uint8_t* nonce, uint64_t boot, uint8_t* out);
bool web_mac(const WebKey& k, uint32_t ctr, const std::string& frame, uint8_t* out);
bool web_aead_seal(const WebKey& k, uint64_t n, const void* ad, size_t an, const void* in, size_t len, uint8_t* out);
bool web_aead_open(const WebKey& k, uint64_t n, const void* ad, size_t an, const void* in, size_t len, uint8_t* out);
bool web_sas(const WebKey& pb, const WebKey& pd, const WebPairNonce& nb, const WebPairNonce& nd, uint32_t& out);
bool web_pad(const uint8_t* shared, const WebKey& pb, const WebKey& pd, const WebPairNonce& nb, const WebPairNonce& nd,
             WebPad& out);

}
