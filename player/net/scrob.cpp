#include "scrob.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "../core/ifaces.h"
#include "../lib/kana.h"
#include "../lib/md5.h"
#include "../lib/playlog.h"
#include "../lib/util.h"
#include "../svc/store.h"
#include "api.h"

namespace fd {

namespace {

const int kLbCounts[] = {100, 400, 1000};

template <class T> void put(std::vector<uint8_t>& out, const T& v)
{
    const uint8_t* p = (const uint8_t*)&v;
    out.insert(out.end(), p, p + sizeof v);
}

struct Cursor {
    const std::vector<uint8_t>& b;
    size_t at = 0;
    bool ok = true;
    template <class T> T get()
    {
        T v{};
        ok = ok && b.size() - at >= sizeof v;
        if (ok) {
            memcpy(&v, b.data() + at, sizeof v);
            at += sizeof v;
        }
        return v;
    }
};

int64_t number(JsonTok t, const std::string& text, JsonReader& r, bool& ok)
{
    int64_t v = 0;
    ok = false;
    if (t == JsonTok::Number) {
        ok = r.int64(v);
    } else if (t == JsonTok::String && !text.empty()) {
        char* end = nullptr;
        long long x = strtoll(text.c_str(), &end, 10);
        ok = end && !*end;
        v = (int64_t)x;
    }
    return v;
}

bool auth_text_ok(const std::string& s, size_t max)
{
    if (s.empty() || s.size() > max)
        return false;
    for (unsigned char c : s)
        if (c <= ' ' || c > '~')
            return false;
    return true;
}

}

ScrobMap scrob_map(const PlayEntry& e, bool log_zone, int32_t log_zone_s, int64_t now_s, ScrobListen& l)
{
    l = ScrobListen();
    l.seq = e.seq;
    if (e.live_seen || !e.timed)
        return ScrobMap::Pass;
    std::string artist = e.artist;
    if (artist.empty())
        for (size_t i = 0; i < e.artists.size(); i++)
            artist += (i ? ", " : "") + e.artists[i];
    l.artist = trim(artist);
    l.title = trim(e.title);
    if (l.artist.empty() || l.title.empty())
        return ScrobMap::Pass;
    if (e.has_zone) {
        l.zone_s = e.zone_s;
    } else if (log_zone) {
        l.zone_s = log_zone_s;
    } else {
        return ScrobMap::Stop;
    }
    l.has_zone = true;
    l.start_s = e.start_local_s - l.zone_s;
    if (l.start_s - now_s > kScrobHoldS)
        return ScrobMap::Pass;
    if (l.start_s - now_s > kScrobFutureS)
        return ScrobMap::Stop;
    l.album = trim(e.album);
    l.album_artist = trim(e.album_artist);
    l.dur_s = e.dur_ms / 1000;
    l.track_no = e.track_no;
    bool all = true;
    for (const std::string& m : e.mbids)
        all = all && uuid_ok(m);
    if (all)
        l.mbids = e.mbids;
    return ScrobMap::Send;
}

std::string scrob_quote(const std::string& s)
{
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"') {
            out += "\\\"";
        } else if (c == '\\') {
            out += "\\\\";
        } else if (c < ' ') {
            char b[8];
            snprintf(b, sizeof b, "\\u%04x", c);
            out += b;
        } else {
            out += (char)c;
        }
    }
    return out + "\"";
}

std::string scrob_sign(const std::map<std::string, std::string>& params, const std::string& secret)
{
    std::string s;
    for (const auto& kv : params)
        if (kv.first != "format" && kv.first != "callback")
            s += kv.first + kv.second;
    s += trim(secret);
    Md5 m;
    m.update(s.data(), s.size());
    std::string hex = m.hex();
    std::fill(s.begin(), s.end(), 0);
    return hex;
}

std::string scrob_lastfm_body(std::map<std::string, std::string>& p, const std::string& secret)
{
    std::string sig = scrob_sign(p, secret), out;
    for (const auto& kv : p)
        out += (out.empty() ? "" : "&") + api_enc(kv.first) + "=" + api_enc(kv.second);
    out += "&api_sig=" + sig + "&format=json";
    for (auto& kv : p)
        std::fill(kv.second.begin(), kv.second.end(), 0);
    return out;
}

std::string scrob_lastfm_form(const std::vector<ScrobListen>& batch, const std::string& key, const std::string& secret,
                              const std::string& session)
{
    std::map<std::string, std::string> p;
    p["api_key"] = key;
    p["sk"] = session;
    p["method"] = "track.scrobble";
    for (size_t i = 0; i < batch.size(); i++) {
        const ScrobListen& l = batch[i];
        std::string n = "[" + std::to_string(i) + "]";
        p["artist" + n] = l.artist;
        p["track" + n] = l.title;
        p["timestamp" + n] = std::to_string(l.start_s);
        if (!l.album.empty())
            p["album" + n] = l.album;
        p["duration" + n] = std::to_string(l.dur_s);
        if (!l.album_artist.empty() && l.album_artist != l.artist)
            p["albumArtist" + n] = l.album_artist;
        if (l.track_no)
            p["trackNumber" + n] = std::to_string(l.track_no);
    }
    return scrob_lastfm_body(p, secret);
}

std::string scrob_lb_body(const std::vector<ScrobListen>& batch, const std::string& version)
{
    std::string b = "{\"listen_type\":\"";
    b += batch.size() == 1 ? "single" : "import";
    b += "\",\"payload\":[";
    for (size_t i = 0; i < batch.size(); i++) {
        const ScrobListen& l = batch[i];
        if (i)
            b += ',';
        b += "{\"listened_at\":" + std::to_string(l.start_s) + ",";
        b += "\"track_metadata\":{\"artist_name\":" + scrob_quote(l.artist) + ",\"track_name\":" + scrob_quote(l.title);
        if (!l.album.empty())
            b += ",\"release_name\":" + scrob_quote(l.album);
        b += ",\"additional_info\":{";
        b += "\"duration_ms\":" + std::to_string(l.dur_s * 1000) + ",";
        if (!l.mbids.empty()) {
            b += "\"artist_mbids\":[";
            for (size_t k = 0; k < l.mbids.size(); k++)
                b += (k ? "," : "") + scrob_quote(l.mbids[k]);
            b += "],";
        }
        if (l.track_no)
            b += "\"tracknumber\":" + scrob_quote(std::to_string(l.track_no)) + ",";
        b += "\"media_player\":\"funeOS\",\"submission_client\":\"funeOS\",\"submission_client_version\":" +
             scrob_quote(version);
        b += "}}}";
    }
    return b + "]}";
}

std::string scrob_lastfm_read(const std::string& base, const std::string& user, const std::string& key, int64_t from,
                              int64_t to)
{
    return base + "?method=user.getrecenttracks&user=" + api_enc(user) + "&from=" + std::to_string(from) +
           "&to=" + std::to_string(to) + "&limit=" + std::to_string(kScrobLastFmLimit) + "&api_key=" + api_enc(key) +
           "&format=json";
}

std::string scrob_lb_read(const std::string& base, const std::string& user, int64_t max_ts, int count)
{
    return base + "/1/user/" + api_enc(user) + "/listens?max_ts=" + std::to_string(max_ts) +
           "&count=" + std::to_string(count);
}

std::string scrob_agent(const std::string& version)
{
    return "funeOS/" + version + " (https://github.com/seilent/funeos)";
}

const char* scrob_sent_name(ScrobSent s)
{
    switch (s) {
    case ScrobSent::Ok:
        return "ok";
    case ScrobSent::Retry:
        return "retry";
    case ScrobSent::NotSent:
        return "not sent";
    case ScrobSent::Skip:
        return "skip";
    case ScrobSent::Reauth:
        return "reauth";
    case ScrobSent::Key:
        return "key";
    case ScrobSent::Hold:
        return "hold";
    }
    return "?";
}

uint64_t scrob_fold(const std::string& s)
{
    std::string t = trim(s), out;
    const char* p = t.data();
    const char* end = p + t.size();
    while (p < end)
        utf8_put(out, lower(utf8_next(p, end)));
    return hash64(out);
}

void ScrobJson::feed(const uint8_t* p, size_t n)
{
    if (bad_ || done_)
        return;
    r_.feed((const char*)p, n);
    pump();
}

void ScrobJson::end()
{
    if (bad_ || done_)
        return;
    r_.finish();
    pump();
    if (!done_)
        bad_ = true;
}

void ScrobJson::pump()
{
    for (;;) {
        JsonTok t = r_.next();
        switch (t) {
        case JsonTok::Need:
            return;
        case JsonTok::Error:
            bad_ = true;
            return;
        case JsonTok::End:
            done_ = true;
            return;
        case JsonTok::Key:
            key_ = r_.text();
            break;
        case JsonTok::ObjBegin:
        case JsonTok::ArrBegin:
            path_.push_back(!arr_.empty() && arr_.back() ? std::string("[]") : key_);
            arr_.push_back(t == JsonTok::ArrBegin);
            key_.clear();
            open();
            break;
        case JsonTok::ObjEnd:
        case JsonTok::ArrEnd:
            close();
            path_.pop_back();
            arr_.pop_back();
            key_.clear();
            break;
        default:
            if (!arr_.empty() && arr_.back())
                key_ = "[]";
            value(t, r_.text());
            key_.clear();
            break;
        }
    }
}

void ScrobPostSink::value(JsonTok t, const std::string& text)
{
    bool ok = false;
    if (path_.size() == 1 && key_ == "error") {
        int64_t v = number(t, text, r_, ok);
        if (ok) {
            has_error = true;
            error = v;
        }
        return;
    }
    if (key_ == "code" && path_.size() >= 3 && path_[1] == "scrobbles" && path_.back() == "ignoredMessage") {
        int64_t v = number(t, text, r_, ok);
        if (ok && v != 0 && ignored.size() < kScrobBatch)
            ignored.push_back(std::to_string(v));
    }
}

bool ScrobReadSink::item(size_t& depth) const
{
    if (lastfm_) {
        if (path_.size() >= 3 && path_[1] == "recenttracks" && path_[2] == "track") {
            depth = path_.size() >= 4 && path_[3] == "[]" ? 4 : 3;
            return path_.size() >= depth;
        }
        return false;
    }
    if (path_.size() >= 4 && path_[1] == "payload" && path_[2] == "listens" && path_[3] == "[]") {
        depth = 4;
        return true;
    }
    return false;
}

void ScrobReadSink::open()
{
    if (lastfm_ && path_.size() == 2 && path_[1] == "recenttracks")
        shape = true;
    if (!lastfm_ && path_.size() == 3 && path_[1] == "payload" && path_[2] == "listens")
        shape = true;
    size_t d = 0;
    if (item(d) && path_.size() == d && !arr_.back()) {
        live_ = has_s_ = false;
        s_ = 0;
        artist_.clear();
        title_.clear();
    }
}

void ScrobReadSink::close()
{
    size_t d = 0;
    if (!item(d) || path_.size() != d || arr_.back() || live_ || !has_s_)
        return;
    if (!tuples.empty() && s_ > tuples.back().s)
        rising = true;
    dated++;
    if (tuples.size() >= kScrobRangeTuples) {
        over = true;
        return;
    }
    tuples.push_back({s_, scrob_fold(artist_), scrob_fold(title_)});
}

void ScrobReadSink::value(JsonTok t, const std::string& text)
{
    bool ok = false;
    if (path_.size() == 1 && key_ == "error") {
        int64_t v = number(t, text, r_, ok);
        if (ok) {
            has_error = true;
            error = v;
        }
        return;
    }
    if (lastfm_ && path_.size() == 3 && path_[1] == "recenttracks" && path_[2] == "@attr" && key_ == "total") {
        int64_t v = number(t, text, r_, ok);
        if (ok)
            total = v;
        return;
    }
    size_t d = 0;
    if (!item(d) || path_.size() < d)
        return;
    size_t rel = path_.size() - d;
    if (lastfm_) {
        if (rel == 0 && key_ == "name" && t == JsonTok::String)
            title_ = text;
        else if (rel == 1 && path_.back() == "artist" && key_ == "#text" && t == JsonTok::String)
            artist_ = text;
        else if (rel == 1 && path_.back() == "date" && key_ == "uts") {
            int64_t v = number(t, text, r_, ok);
            if (ok) {
                s_ = v;
                has_s_ = true;
            }
        } else if (rel == 1 && path_.back() == "@attr" && key_ == "nowplaying" && t == JsonTok::String &&
                   text == "true")
            live_ = true;
        return;
    }
    if (rel == 0 && key_ == "listened_at") {
        int64_t v = number(t, text, r_, ok);
        if (ok) {
            s_ = v;
            has_s_ = true;
        }
    } else if (rel == 1 && path_.back() == "track_metadata" && t == JsonTok::String) {
        if (key_ == "artist_name")
            artist_ = text;
        else if (key_ == "track_name")
            title_ = text;
    }
}

ScrobPostOut scrob_lastfm_result(const NetDone& d, const ScrobPostSink& s)
{
    ScrobPostOut o;
    if (d.result != NetResult::Ok) {
        o.r = d.wrote ? ScrobSent::Retry : ScrobSent::NotSent;
        return o;
    }
    o.wait_s = api_wait_s(d.resp, false);
    if (s.bad() || !s.done()) {
        o.r = ScrobSent::Retry;
        return o;
    }
    if (!s.has_error) {
        o.ignored = s.ignored;
        return o;
    }
    o.code = (int)s.error;
    switch (o.code) {
    case 8:
    case 11:
    case 16:
    case 29:
        o.r = ScrobSent::Retry;
        break;
    case 9:
        o.r = ScrobSent::Reauth;
        break;
    case 6:
    case 7:
        o.r = ScrobSent::Skip;
        break;
    case 10:
    case 13:
    case 26:
        o.r = ScrobSent::Key;
        break;
    default:
        o.r = ScrobSent::Hold;
    }
    return o;
}

ScrobPostOut scrob_lb_result(const NetDone& d)
{
    ScrobPostOut o;
    if (d.result != NetResult::Ok) {
        o.r = d.wrote ? ScrobSent::Retry : ScrobSent::NotSent;
        return o;
    }
    int st = d.resp.status;
    o.code = st;
    o.wait_s = api_wait_s(d.resp, true);
    o.r = st == 200 ? ScrobSent::Ok
          : st == 401 ? ScrobSent::Reauth
          : st == 400 ? ScrobSent::Skip
          : st == 429 || st >= 500 ? ScrobSent::Retry
                                   : ScrobSent::Hold;
    return o;
}

ScrobAuthSink::~ScrobAuthSink() { wipe(); }

void ScrobAuthSink::wipe()
{
    svc_wipe(token);
    svc_wipe(name);
    svc_wipe(sk);
    svc_wipe(user_name);
    r_.wipe();
}

void ScrobAuthSink::value(JsonTok t, const std::string& text)
{
    bool ok = false;
    if (path_.size() == 1 && key_ == "valid" && (t == JsonTok::True || t == JsonTok::False)) {
        has_valid = true;
        valid = t == JsonTok::True;
        return;
    }
    if (path_.size() == 1 && key_ == "error") {
        int64_t v = number(t, text, r_, ok);
        if (ok) {
            has_error = true;
            error = v;
        }
        return;
    }
    if (t != JsonTok::String)
        return;
    if (path_.size() == 1 && key_ == "token")
        token = text;
    else if (path_.size() == 1 && key_ == "user_name")
        user_name = text;
    else if (path_.size() == 2 && path_[1] == "session" && key_ == "key")
        sk = text;
    else if (path_.size() == 2 && path_[1] == "session" && key_ == "name")
        name = text;
}

ScrobAuthOut scrob_auth_result(const NetDone& d, const ScrobAuthSink& s, bool session)
{
    ScrobAuthOut o;
    if (d.result != NetResult::Ok) {
        o.a = ScrobAuthAns::Retry;
        return o;
    }
    int st = d.resp.status;
    o.wait_s = api_wait_s(d.resp, false);
    if (st >= 500) {
        o.a = ScrobAuthAns::Retry;
        return o;
    }
    if (st == 429) {
        o.a = ScrobAuthAns::Back;
        return o;
    }
    if (s.bad() || !s.done()) {
        o.a = ScrobAuthAns::Retry;
        return o;
    }
    if (s.has_error) {
        o.code = (int)s.error;
        switch (o.code) {
        case 8:
        case 11:
        case 16:
            o.a = ScrobAuthAns::Retry;
            break;
        case 29:
            o.a = ScrobAuthAns::Back;
            break;
        case 10:
        case 13:
        case 26:
            o.a = ScrobAuthAns::Fail;
            break;
        case 4:
            o.a = session ? ScrobAuthAns::Fail : ScrobAuthAns::Unknown;
            break;
        case 14:
            o.a = session ? ScrobAuthAns::Wait : ScrobAuthAns::Unknown;
            break;
        case 15:
            o.a = session ? ScrobAuthAns::Expired : ScrobAuthAns::Unknown;
            break;
        default:
            o.a = ScrobAuthAns::Unknown;
        }
        return o;
    }
    bool ok = st >= 200 && st < 300 &&
              (session ? auth_text_ok(s.sk, kScrobAuthTextMax) && auth_text_ok(s.name, kScrobAuthTextMax)
                       : auth_text_ok(s.token, kScrobTokenMax));
    o.a = ok ? ScrobAuthAns::Ok : ScrobAuthAns::Unknown;
    return o;
}

ScrobLbAns scrob_lb_check_result(const NetDone& d, const ScrobAuthSink& s)
{
    if (d.result != NetResult::Ok)
        return ScrobLbAns::Retry;
    int st = d.resp.status;
    if (st == 429 || st >= 500)
        return ScrobLbAns::Retry;
    if (st == 400 || st == 401)
        return ScrobLbAns::Invalid;
    if (st < 200 || st >= 300 || s.bad() || !s.done() || !s.has_valid)
        return ScrobLbAns::Unknown;
    if (!s.valid)
        return ScrobLbAns::Invalid;
    return auth_text_ok(s.user_name, kScrobAuthTextMax) ? ScrobLbAns::Ok : ScrobLbAns::Unknown;
}

ScrobRead scrob_read_result(const NetDone& d, const ScrobReadSink& s, bool lastfm)
{
    if (d.result != NetResult::Ok)
        return d.over_cap ? ScrobRead::Permanent : ScrobRead::Retry;
    int st = d.resp.status;
    bool json = !s.bad() && s.done();
    if (lastfm && json && s.has_error) {
        int64_t c = s.error;
        if (c == 8 || c == 11 || c == 16 || c == 29)
            return ScrobRead::Counted;
        return ScrobRead::Permanent;
    }
    if (st == 429 || st >= 500)
        return ScrobRead::Counted;
    if (st >= 400)
        return ScrobRead::Permanent;
    if (!json)
        return st >= 200 && st < 300 ? ScrobRead::Retry : ScrobRead::Permanent;
    if (!s.shape || s.rising)
        return ScrobRead::Permanent;
    return ScrobRead::Ok;
}

void scrob_own_floor(ScrobOwnRec& r, int64_t now_s)
{
    int64_t floor = now_s - kScrobOwnFloorS;
    r.e.erase(std::remove_if(r.e.begin(), r.e.end(), [&](const ScrobOwn& o) { return o.s < floor; }), r.e.end());
    r.from_s = std::max(r.from_s, floor);
    if (r.e.size() > kScrobOwn) {
        std::sort(r.e.begin(), r.e.end(), [](const ScrobOwn& a, const ScrobOwn& b) { return a.s < b.s; });
        r.e.erase(r.e.begin(), r.e.begin() + (long)(r.e.size() - kScrobOwn));
        r.from_s = std::max(r.from_s, r.e.front().s);
    }
}

void scrob_own_add(ScrobOwnRec& r, const ScrobOwn& o, int64_t now_s)
{
    for (const ScrobOwn& x : r.e)
        if (x.log == o.log && x.seq == o.seq && x.s == o.s && x.a == o.a && x.t == o.t && x.kind == o.kind)
            return;
    r.e.push_back(o);
    scrob_own_floor(r, now_s);
}

std::vector<uint8_t> scrob_own_bytes(const ScrobOwnRec r[kScrobSvcs])
{
    std::vector<uint8_t> b;
    put(b, kScrobOwnMagic);
    for (int s = 0; s < kScrobSvcs; s++) {
        put(b, r[s].from_s);
        put(b, (uint32_t)r[s].e.size());
        for (const ScrobOwn& o : r[s].e) {
            put(b, o.log);
            put(b, o.seq);
            put(b, o.s);
            put(b, o.a);
            put(b, o.t);
            put(b, (uint8_t)o.kind);
        }
    }
    return b;
}

bool scrob_own_parse(const std::vector<uint8_t>& b, ScrobOwnRec r[kScrobSvcs])
{
    Cursor c{b};
    if (c.get<uint32_t>() != kScrobOwnMagic || !c.ok)
        return false;
    ScrobOwnRec out[kScrobSvcs];
    for (int s = 0; s < kScrobSvcs && c.ok; s++) {
        out[s].from_s = c.get<int64_t>();
        uint32_t n = c.get<uint32_t>();
        if (!c.ok || n > kScrobOwn * 2)
            return false;
        for (uint32_t i = 0; c.ok && i < n; i++) {
            ScrobOwn o;
            o.log = c.get<uint64_t>();
            o.seq = c.get<uint32_t>();
            o.s = c.get<int64_t>();
            o.a = c.get<uint64_t>();
            o.t = c.get<uint64_t>();
            uint8_t k = c.get<uint8_t>();
            if (k > (uint8_t)ScrobOwnKind::Phone)
                return false;
            o.kind = (ScrobOwnKind)k;
            out[s].e.push_back(o);
        }
    }
    if (!c.ok || c.at != b.size())
        return false;
    for (int s = 0; s < kScrobSvcs; s++)
        r[s] = std::move(out[s]);
    return true;
}

void ScrobCheck::add(size_t cluster, int64_t a, int64_t b)
{
    Range r;
    r.cluster = cluster;
    r.a = a;
    r.b = b;
    clusters_[cluster].ranges.push_back(ranges_.size());
    ranges_.push_back(r);
}

void ScrobCheck::start(const ScrobCheckIn& in)
{
    in_ = in;
    fa_.clear();
    ft_.clear();
    clusters_.clear();
    ranges_.clear();
    cov_.clear();
    got_.clear();
    cur_ = -1;
    shifted_ = false;
    for (const ScrobListen& l : in_.e) {
        fa_.push_back(scrob_fold(l.artist));
        ft_.push_back(scrob_fold(l.title));
    }
    std::vector<size_t> order(in_.e.size());
    for (size_t i = 0; i < order.size(); i++)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) { return in_.e[x].start_s < in_.e[y].start_s; });
    for (size_t k = 0; k < order.size(); k++) {
        int64_t s = in_.e[order[k]].start_s;
        if (clusters_.empty() || s - in_.e[clusters_.back().idx.back()].start_s > kScrobClusterGapS)
            clusters_.push_back(Cluster());
        clusters_.back().idx.push_back(order[k]);
    }
    for (size_t c = 0; c < clusters_.size(); c++) {
        Cluster& cl = clusters_[c];
        cl.a = in_.e[cl.idx.front()].start_s - kScrobRangePadS;
        cl.b = in_.e[cl.idx.back()].start_s + kScrobRangePadS;
        add(c, cl.a, cl.b);
        ranges_.back().kind = -1;
    }
    cur_ = ranges_.empty() ? -1 : 0;
}

bool ScrobCheck::covered(int64_t a, int64_t b) const
{
    int64_t at = a;
    for (const auto& c : cov_) {
        if (c.first > at)
            break;
        if (c.second >= at)
            at = c.second + 1;
        if (at > b)
            return true;
    }
    return at > b;
}

void ScrobCheck::cover(int64_t a, int64_t b)
{
    if (a > b)
        return;
    cov_.push_back({a, b});
    std::sort(cov_.begin(), cov_.end());
    std::vector<std::pair<int64_t, int64_t>> m;
    for (const auto& c : cov_) {
        if (!m.empty() && c.first <= m.back().second + 1)
            m.back().second = std::max(m.back().second, c.second);
        else
            m.push_back(c);
    }
    cov_.swap(m);
}

bool ScrobCheck::next(ScrobAsk& ask)
{
    while (cur_ >= 0) {
        Range& r = ranges_[(size_t)cur_];
        if (!r.started) {
            r.started = true;
            int64_t top = r.b;
            while (top >= r.a && covered(top, top)) {
                int64_t low = top;
                for (const auto& c : cov_)
                    if (c.first <= top && c.second >= top)
                        low = c.first;
                top = low - 1;
            }
            if (top < r.a)
                r.done = true;
            r.at = top + 1;
        }
        if (!r.done && r.asks < kScrobReadsPerRange) {
            ask.a = r.a;
            ask.b = r.b;
            ask.at = r.at;
            ask.count = kLbCounts[std::min(r.asks, 2)];
            return true;
        }
        if ((size_t)cur_ + 1 < ranges_.size()) {
            cur_++;
            continue;
        }
        if (!shifted_) {
            shifted_ = true;
            shifts();
            if ((size_t)cur_ + 1 < ranges_.size()) {
                cur_++;
                continue;
            }
        }
        cur_ = -1;
    }
    return false;
}

bool ScrobCheck::merge(const std::vector<ScrobTuple>& t, int64_t a, int64_t b, Range& r)
{
    std::map<int64_t, std::vector<ScrobTuple>> page;
    for (const ScrobTuple& x : t)
        if (x.s >= a && x.s <= b)
            page[x.s].push_back(x);
    for (auto& kv : page) {
        std::vector<ScrobTuple>& have = got_[kv.first];
        std::vector<ScrobTuple> add;
        for (const ScrobTuple& x : kv.second) {
            auto same = [&](const ScrobTuple& y) { return y.a == x.a && y.t == x.t; };
            size_t in_page = (size_t)std::count_if(kv.second.begin(), kv.second.end(), same);
            size_t in_have = (size_t)std::count_if(have.begin(), have.end(), same);
            size_t in_add = (size_t)std::count_if(add.begin(), add.end(), same);
            if (in_have + in_add < in_page)
                add.push_back(x);
        }
        if (r.tuples + add.size() > kScrobRangeTuples)
            return false;
        r.tuples += add.size();
        have.insert(have.end(), add.begin(), add.end());
    }
    return true;
}

void ScrobCheck::page(const ScrobReadSink& s)
{
    if (cur_ < 0)
        return;
    Range& r = ranges_[(size_t)cur_];
    r.asks++;
    int64_t oldest = INT64_MAX;
    for (const ScrobTuple& x : s.tuples)
        oldest = std::min(oldest, x.s);
    bool kept = !s.over && merge(s.tuples, r.a, r.b, r);
    if (!kept) {
        r.done = true;
        if (oldest != INT64_MAX && oldest + 1 <= r.at - 1)
            cover(oldest + 1, r.at - 1);
        return;
    }
    bool lfm = in_.svc == kScrobLastFm;
    int count = kLbCounts[std::min(r.asks - 1, 2)];
    bool end = lfm ? s.dated < kScrobLastFmLimit || (s.total >= 0 && s.total <= s.dated) || s.dated == 0
                   : s.dated < count || s.dated == 0 || oldest <= r.a;
    if (end) {
        cover(r.a, r.at - 1);
        r.done = true;
        return;
    }
    if (oldest + 1 >= r.at) {
        r.done = true;
        return;
    }
    cover(oldest + 1, r.at - 1);
    r.at = oldest + 1;
}

void ScrobCheck::failed()
{
    if (cur_ >= 0) {
        ranges_[(size_t)cur_].done = true;
        clusters_[ranges_[(size_t)cur_].cluster].failed = true;
    }
    cur_ = -1;
}

bool ScrobCheck::excluded(const ScrobTuple& t) const
{
    for (int s = 0; s < kScrobSvcs; s++)
        if (in_.own[s])
            for (const ScrobOwn& o : in_.own[s]->e)
                if (o.a == t.a && o.t == t.t && o.s >= t.s - 1 && o.s <= t.s + 1)
                    return true;
    return false;
}

std::vector<ScrobCheck::Acc> ScrobCheck::accounts() const
{
    std::vector<Acc> acc;
    for (const auto& kv : got_)
        for (const ScrobTuple& t : kv.second)
            acc.push_back({t, false});
    if (const ScrobOwnRec* r = in_.own[in_.svc])
        for (const ScrobOwn& o : r->e) {
            bool ok = o.kind == ScrobOwnKind::Phone || o.kind == ScrobOwnKind::Matched;
            if (o.kind == ScrobOwnKind::Sent) {
                auto it = in_.sent.find(o.log);
                ok = it != in_.sent.end() && o.seq <= it->second;
            }
            if (ok)
                acc.push_back({{o.s, o.a, o.t}, true});
        }
    return acc;
}

void ScrobCheck::exact(const std::vector<Acc>& acc, std::vector<bool>& claimed, std::vector<int>& by) const
{
    std::vector<size_t> order(in_.e.size());
    for (size_t i = 0; i < order.size(); i++)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) { return in_.e[x].start_s < in_.e[y].start_s; });
    for (size_t i : order) {
        int both = -1, one = -1;
        for (size_t j = 0; j < acc.size() && both < 0; j++) {
            if (claimed[j] || acc[j].t.s < in_.e[i].start_s - 1 || acc[j].t.s > in_.e[i].start_s + 1)
                continue;
            bool a = acc[j].t.a == fa_[i], t = acc[j].t.t == ft_[i];
            if (a && t)
                both = (int)j;
            else if ((a || t) && one < 0)
                one = (int)j;
        }
        int j = both >= 0 ? both : one;
        if (j >= 0) {
            claimed[(size_t)j] = true;
            by[i] = j;
        }
    }
}

bool ScrobCheck::cluster_covered(const Cluster& c, int kind, int64_t cand) const
{
    for (size_t ri : c.ranges) {
        const Range& r = ranges_[ri];
        if ((r.kind == -1 || (r.kind == kind && r.cand == cand)) && !covered(r.a, r.b))
            return false;
    }
    return true;
}

void ScrobCheck::shifts()
{
    std::vector<Acc> acc = accounts();
    std::vector<bool> claimed(acc.size(), false);
    std::vector<int> by(in_.e.size(), -1);
    exact(acc, claimed, by);
    const ScrobOwnRec* own = in_.own[in_.svc];
    int64_t from = own ? own->from_s : INT64_MAX;
    for (size_t c = 0; c < clusters_.size(); c++) {
        const Cluster& cl = clusters_[c];
        if (cl.idx.size() < 2 || !covered(cl.a, cl.b))
            continue;
        bool hit = false;
        for (size_t i : cl.idx)
            hit = hit || by[i] >= 0;
        if (hit)
            continue;
        std::vector<std::pair<int, int64_t>> kinds;
        for (size_t i : cl.idx) {
            const ScrobListen& l = in_.e[i];
            if (!l.has_zone)
                continue;
            std::pair<int, int64_t> k0{0, l.zone_s}, k1{1, (int64_t)l.zone_s - in_.c};
            if (k0.second && std::find(kinds.begin(), kinds.end(), k0) == kinds.end())
                kinds.push_back(k0);
            if (in_.has_c && k1.second && std::find(kinds.begin(), kinds.end(), k1) == kinds.end())
                kinds.push_back(k1);
        }
        for (const auto& k : kinds) {
            int64_t a = cl.a + k.second, b = std::min(cl.b + k.second, in_.now_s + kScrobRangePadS);
            if (a > b || a < from)
                continue;
            add(c, a, b);
            ranges_.back().kind = k.first;
            ranges_.back().cand = k.second;
        }
    }
}

std::vector<ScrobVerdict> ScrobCheck::verdicts(std::vector<ScrobTuple>& matched) const
{
    std::vector<ScrobVerdict> v(in_.e.size(), ScrobVerdict::Send);
    std::vector<Acc> acc = accounts();
    std::vector<bool> claimed(acc.size(), false);
    std::vector<int> by(in_.e.size(), -1);
    exact(acc, claimed, by);
    const ScrobOwnRec* own = in_.own[in_.svc];
    int64_t from = own ? own->from_s : INT64_MAX;
    for (const Cluster& cl : clusters_) {
        bool hit = false;
        for (size_t i : cl.idx)
            hit = hit || by[i] >= 0;
        if (hit || cl.idx.size() < 2 || cl.failed || !covered(cl.a, cl.b))
            continue;
        std::vector<size_t> counted;
        for (size_t i : cl.idx) {
            size_t n = 0;
            for (size_t j : cl.idx)
                n += fa_[j] == fa_[i] && ft_[j] == ft_[i];
            if (n == 1)
                counted.push_back(i);
        }
        int best_kind = -1;
        size_t best_n = 0;
        bool tie = false;
        std::vector<std::pair<size_t, size_t>> best;
        for (int kind = 0; kind < 2; kind++) {
            std::vector<bool> c2 = claimed;
            std::vector<std::pair<size_t, size_t>> got;
            bool ok = true;
            for (size_t i : counted) {
                const ScrobListen& l = in_.e[i];
                if (!l.has_zone || (kind == 1 && !in_.has_c))
                    continue;
                int64_t cand = kind == 0 ? l.zone_s : (int64_t)l.zone_s - in_.c;
                if (!cand)
                    continue;
                if (cl.a + cand < from || !cluster_covered(cl, kind, cand)) {
                    ok = false;
                    continue;
                }
                int64_t at = l.start_s + cand;
                for (size_t j = 0; j < acc.size(); j++) {
                    if (acc[j].own || c2[j] || acc[j].t.s < at - 1 || acc[j].t.s > at + 1)
                        continue;
                    if (acc[j].t.a != fa_[i] || acc[j].t.t != ft_[i] || excluded(acc[j].t))
                        continue;
                    c2[j] = true;
                    got.push_back({i, j});
                    break;
                }
            }
            if (!ok)
                continue;
            if (got.size() > best_n) {
                best_n = got.size();
                best_kind = kind;
                best = got;
                tie = false;
            } else if (got.size() == best_n && best_n) {
                tie = true;
            }
        }
        if (best_kind < 0 || tie || best_n < 2)
            continue;
        for (const auto& m : best) {
            claimed[m.second] = true;
            by[m.first] = (int)m.second;
        }
    }
    for (const Cluster& cl : clusters_) {
        bool open = cl.failed;
        bool cov = covered(cl.a, cl.b);
        for (size_t ri : cl.ranges)
            cov = cov && (ranges_[ri].kind == -1 || covered(ranges_[ri].a, ranges_[ri].b) || !ranges_[ri].started);
        for (size_t i : cl.idx) {
            if (by[i] >= 0) {
                v[i] = ScrobVerdict::Matched;
                if (!acc[(size_t)by[i]].own)
                    matched.push_back(acc[(size_t)by[i]].t);
                continue;
            }
            if (open)
                v[i] = ScrobVerdict::Failed;
            else if (!cov)
                v[i] = ScrobVerdict::Uncovered;
        }
    }
    return v;
}

}
