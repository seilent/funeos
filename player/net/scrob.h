#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../core/json.h"
#include "net.h"

namespace fd {

struct PlayEntry;

constexpr int kScrobSvcs = 2;
constexpr int kScrobLastFm = 0, kScrobListenBrainz = 1;
constexpr size_t kScrobBatch = 50;
constexpr int64_t kScrobFutureS = 600;
constexpr int64_t kScrobHoldS = 14 * 3600 + kScrobFutureS;
constexpr int64_t kScrobLastFmMaxAgeS = 14 * 24 * 3600;
constexpr int64_t kScrobListenMinS = 1033430400;
constexpr int64_t kScrobClusterGapS = 3600;
constexpr int64_t kScrobRangePadS = 60;
constexpr int kScrobReadsPerRange = 5;
constexpr size_t kScrobRangeTuples = 5000;
constexpr int kScrobLastFmLimit = 200;
constexpr uint64_t kScrobPageCap = 512 * 1024;
constexpr size_t kScrobOwn = 1000;
constexpr int64_t kScrobOwnFloorS = 14 * 24 * 3600 + 15 * 3600;
constexpr int kScrobUncoveredWindows = 3;
constexpr int kScrobReadRetries = 3;
constexpr int64_t kScrobReadRetryS = 3600;
constexpr const char* kScrobLastFmUrl = "https://ws.audioscrobbler.com/2.0/";
constexpr const char* kScrobListenBrainzUrl = "https://api.listenbrainz.org";
constexpr const char* kScrobLastFmAuthUrl = "https://www.last.fm/api/auth/";
constexpr size_t kScrobTokenMax = 64;
constexpr size_t kScrobAuthTextMax = 128;

struct ScrobListen {
    uint32_t seq = 0;
    int64_t start_s = 0;
    int32_t zone_s = 0;
    bool has_zone = false;
    std::string artist, title, album, album_artist;
    int64_t dur_s = 0;
    uint16_t track_no = 0;
    std::vector<std::string> mbids;
};

enum class ScrobMap : uint8_t { Send, Pass, Stop };
ScrobMap scrob_map(const PlayEntry& e, bool log_zone, int32_t log_zone_s, int64_t now_s, ScrobListen& out);

std::string scrob_quote(const std::string& s);
std::string scrob_sign(const std::map<std::string, std::string>& params, const std::string& secret);
std::string scrob_lastfm_body(std::map<std::string, std::string>& params, const std::string& secret);
std::string scrob_lastfm_form(const std::vector<ScrobListen>& batch, const std::string& key, const std::string& secret,
                              const std::string& session);
std::string scrob_lb_body(const std::vector<ScrobListen>& batch, const std::string& version);
std::string scrob_lastfm_read(const std::string& base, const std::string& user, const std::string& key, int64_t from,
                              int64_t to);
std::string scrob_lb_read(const std::string& base, const std::string& user, int64_t max_ts, int count);
std::string scrob_agent(const std::string& version);

enum class ScrobSent : uint8_t { Ok, Retry, NotSent, Skip, Reauth, Key, Hold };
const char* scrob_sent_name(ScrobSent s);

struct ScrobTuple {
    int64_t s = 0;
    uint64_t a = 0, t = 0;
};

uint64_t scrob_fold(const std::string& s);

class ScrobJson {
public:
    explicit ScrobJson(size_t cap) : r_(cap, 16) {}
    virtual ~ScrobJson() {}
    void feed(const uint8_t* p, size_t n);
    void end();
    bool bad() const { return bad_; }
    bool done() const { return done_; }

protected:
    virtual void value(JsonTok t, const std::string& text) = 0;
    virtual void open() {}
    virtual void close() {}
    bool in(size_t depth, const char* name) const { return path_.size() > depth && path_[depth] == name; }
    std::vector<std::string> path_;
    std::vector<bool> arr_;
    std::string key_;
    JsonReader r_;

private:
    void pump();
    bool bad_ = false, done_ = false;
};

class ScrobPostSink : public NetSink, public ScrobJson {
public:
    explicit ScrobPostSink(bool lastfm) : ScrobJson(64 * 1024), lastfm_(lastfm) {}
    void put(const uint8_t* p, size_t n) override
    {
        if (lastfm_)
            feed(p, n);
    }
    bool has_error = false;
    int64_t error = 0;
    std::vector<std::string> ignored;

protected:
    void value(JsonTok t, const std::string& text) override;

private:
    bool lastfm_;
};

class ScrobReadSink : public NetSink, public ScrobJson {
public:
    explicit ScrobReadSink(bool lastfm) : ScrobJson(kScrobPageCap + 1), lastfm_(lastfm) {}
    void put(const uint8_t* p, size_t n) override { feed(p, n); }
    std::vector<ScrobTuple> tuples;
    int dated = 0;
    int64_t total = -1, error = 0;
    bool has_error = false, shape = false, rising = false, over = false;

protected:
    void value(JsonTok t, const std::string& text) override;
    void open() override;
    void close() override;

private:
    bool item(size_t& depth) const;
    bool lastfm_;
    bool live_ = false, has_s_ = false;
    int64_t s_ = 0;
    std::string artist_, title_;
};

struct ScrobPostOut {
    ScrobSent r = ScrobSent::Ok;
    int code = 0;
    int64_t wait_s = 0;
    std::vector<std::string> ignored;
};

ScrobPostOut scrob_lastfm_result(const NetDone& d, const ScrobPostSink& s);
ScrobPostOut scrob_lb_result(const NetDone& d);

class ScrobAuthSink : public NetSink, public ScrobJson {
public:
    ScrobAuthSink() : ScrobJson(16 * 1024) {}
    ~ScrobAuthSink() override;
    void put(const uint8_t* p, size_t n) override { feed(p, n); }
    void wipe();
    bool has_error = false, has_valid = false, valid = false;
    int64_t error = 0;
    std::string token, name, sk, user_name;

protected:
    void value(JsonTok t, const std::string& text) override;
};

enum class ScrobLbAns : uint8_t { Ok, Invalid, Retry, Unknown };

ScrobLbAns scrob_lb_check_result(const NetDone& d, const ScrobAuthSink& s);

enum class ScrobAuthAns : uint8_t { Ok, Wait, Retry, Back, Expired, Fail, Unknown };

struct ScrobAuthOut {
    ScrobAuthAns a = ScrobAuthAns::Unknown;
    int code = 0;
    int64_t wait_s = 0;
};

ScrobAuthOut scrob_auth_result(const NetDone& d, const ScrobAuthSink& s, bool session);

enum class ScrobRead : uint8_t { Ok, Retry, Counted, Permanent };
ScrobRead scrob_read_result(const NetDone& d, const ScrobReadSink& s, bool lastfm);

enum class ScrobOwnKind : uint8_t { Sent, Matched, Phone };

struct ScrobOwn {
    uint64_t log = 0;
    uint32_t seq = 0;
    int64_t s = 0;
    uint64_t a = 0, t = 0;
    ScrobOwnKind kind = ScrobOwnKind::Sent;
};

struct ScrobOwnRec {
    int64_t from_s = 0;
    std::vector<ScrobOwn> e;
};

void scrob_own_add(ScrobOwnRec& r, const ScrobOwn& o, int64_t now_s);
void scrob_own_floor(ScrobOwnRec& r, int64_t now_s);
std::vector<uint8_t> scrob_own_bytes(const ScrobOwnRec r[kScrobSvcs]);
bool scrob_own_parse(const std::vector<uint8_t>& b, ScrobOwnRec r[kScrobSvcs]);

enum class ScrobVerdict : uint8_t { Send, Matched, Uncovered, Failed };

struct ScrobCheckIn {
    int svc = kScrobLastFm;
    uint64_t log = 0;
    std::vector<ScrobListen> e;
    bool has_c = false;
    int32_t c = 0;
    int64_t now_s = 0;
    std::map<uint64_t, uint32_t> sent;
    const ScrobOwnRec* own[kScrobSvcs] = {nullptr, nullptr};
};

struct ScrobAsk {
    int64_t a = 0, b = 0, at = 0;
    int count = 0;
};

class ScrobCheck {
public:
    void start(const ScrobCheckIn& in);
    bool next(ScrobAsk& ask);
    void page(const ScrobReadSink& s);
    void failed();
    std::vector<ScrobVerdict> verdicts(std::vector<ScrobTuple>& matched) const;

private:
    struct Acc {
        ScrobTuple t;
        bool own = false;
    };
    struct Range {
        size_t cluster = 0;
        int kind = -1;
        int64_t cand = 0, a = 0, b = 0, at = 0;
        int asks = 0;
        size_t tuples = 0;
        bool done = false, started = false;
    };
    struct Cluster {
        std::vector<size_t> idx;
        std::vector<size_t> ranges;
        int64_t a = 0, b = 0;
        bool failed = false;
    };
    void add(size_t cluster, int64_t a, int64_t b);
    void cover(int64_t a, int64_t b);
    bool covered(int64_t a, int64_t b) const;
    bool merge(const std::vector<ScrobTuple>& t, int64_t a, int64_t b, Range& r);
    bool excluded(const ScrobTuple& t) const;
    std::vector<Acc> accounts() const;
    void exact(const std::vector<Acc>& acc, std::vector<bool>& claimed, std::vector<int>& by) const;
    bool cluster_covered(const Cluster& c, int kind, int64_t cand) const;
    void shifts();

    ScrobCheckIn in_;
    std::vector<uint64_t> fa_, ft_;
    std::vector<Cluster> clusters_;
    std::vector<Range> ranges_;
    std::vector<std::pair<int64_t, int64_t>> cov_;
    std::map<int64_t, std::vector<ScrobTuple>> got_;
    int cur_ = -1;
    bool shifted_ = false;
};

}
