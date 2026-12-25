#include "fetchlyrics.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <utility>

#include "../lib/util.h"
#include "../net/api.h"
#include "../net/fetchnames.h"
#include "../net/scrob.h"

namespace fd {

namespace {

constexpr const char* kLrclibHost = "lrclib.net";
constexpr const char* kLrclibUrl = "https://lrclib.net/api/get";
constexpr const char* kLrclibSearch = "https://lrclib.net/api/search";
constexpr const char* kNeteaseHost = "music.163.com";
constexpr const char* kNeteaseSearch = "https://music.163.com/api/cloudsearch/pc";
constexpr const char* kNeteaseLyric = "https://music.163.com/api/song/lyric";
constexpr const char* kNeteaseReferer = "https://music.163.com/";
constexpr const char* kNeteaseInstrumental = "纯音乐";
constexpr int kLrclibTries = 6, kNeteaseTries = 4;
constexpr int64_t kLrclibGapMs = 1000, kNeteaseGapMs = 1500;
constexpr uint64_t kLyricsBodyCap = 256 * 1024;
constexpr size_t kLyricsParse = 5 * kLyricsBodyCap;
constexpr size_t kLrclibCleanQueries = 3;
constexpr int64_t kNeteaseNearMs = 5000, kNeteaseMatchMs = 3000, kNeteaseOk = 200;
constexpr int kNeteaseCap = 3;
constexpr size_t kNeteaseRows = 256;
constexpr size_t kLrclibRows = 256;
constexpr size_t kLrclibNameCap = 4096;
constexpr uint64_t kFindBodyCap = 512 * 1024;
constexpr size_t kFindRows = 10, kFindNameCap = 512;
constexpr double kFindMaxS = 86400;

int64_t secs(uint32_t ms) { return ((int64_t)ms + 500) / 1000; }

bool lyric_blank(const std::string& s) { return s.size() <= kLrcCap && uni_blank(s); }

bool mix_ok(const std::string& text)
{
    NeMixWhy v = nemix_check(text, false);
    return v == NeMixWhy::Ok || v == NeMixWhy::Han;
}

bool lyric_fits(const std::string& s) { return s.size() <= kLrcCap && !uni_blank(s) && mix_ok(s); }

FetchAsk lyrics_ask(const std::string& url, const std::string& agent)
{
    FetchAsk a;
    a.req.url = url;
    a.req.headers.emplace_back("User-Agent", agent);
    a.req.body_cap = kLyricsBodyCap;
    a.parse = kLyricsParse;
    return a;
}

struct LrclibRow {
    std::string track, artist, synced, plain;
    bool has_track = false, has_artist = false, has_synced = false, has_plain = false, instrumental = false;
    JNum dur;
    void take(const std::string& key, JsonTok t, const std::string& text);
};

void LrclibRow::take(const std::string& key, JsonTok t, const std::string& text)
{
    bool str = t == JsonTok::String;
    if (key == "trackName") {
        has_track = str;
        track = text;
    } else if (key == "artistName") {
        has_artist = str;
        artist = text;
    } else if (key == "syncedLyrics") {
        has_synced = str;
        synced = text;
    } else if (key == "plainLyrics") {
        has_plain = str;
        plain = text;
    } else if (key == "instrumental") {
        instrumental = t == JsonTok::True;
    } else if (key == "duration") {
        dur = t == JsonTok::Number ? jnum(text) : JNum();
    }
}

class LrclibJson : public ScrobJson, public LrclibRow {
public:
    LrclibJson() : ScrobJson(kLyricsBodyCap + 1) {}

protected:
    void value(JsonTok t, const std::string& text) override;
};

void LrclibJson::value(JsonTok t, const std::string& text)
{
    if (path_.size() == 1 && !arr_[0])
        take(key_, t, text);
}

class LrclibList : public ScrobJson {
public:
    explicit LrclibList(uint64_t cap = kLyricsBodyCap) : ScrobJson(cap + 1) {}
    std::vector<LrclibRow> rows;

protected:
    void value(JsonTok t, const std::string& text) override;
    void open() override;
    void close() override;

private:
    bool in_row() const { return path_.size() == 2 && arr_[0] && !arr_[1]; }
    LrclibRow cur_;
};

void LrclibList::value(JsonTok t, const std::string& text)
{
    if (in_row())
        cur_.take(key_, t, text);
}

void LrclibList::open()
{
    if (in_row())
        cur_ = LrclibRow();
}

void LrclibList::close()
{
    if (in_row() && rows.size() < kLrclibRows)
        rows.push_back(std::move(cur_));
}

class LrclibChain : public FetchChain {
public:
    LrclibChain(const FetchItem& it, std::string agent);
    bool next(FetchAsk& out) override;
    FetchVerdict read(int status, const std::string& body, std::string& text, bool& ro) override;

private:
    enum class Round : uint8_t { First, Split, Clean, Search, Done };
    void ask(const std::string& track, const std::string& artist, bool dur);
    void after(bool synced, bool instrumental);
    void clean();
    void search();
    bool matches(const LrclibRow& j, const std::string& track) const;
    bool same_artist(const LrclibJson& j) const;
    bool pick(std::vector<LrclibRow>& rows, std::string& t, bool& synced) const;

    FetchItem it_;
    std::string agent_, track_, artist_;
    std::vector<std::pair<std::string, std::string>> clean_;
    size_t at_ = 0;
    Round round_ = Round::First;
    FetchAsk ask_;
    bool ready_ = false, pending_ = false, text_ = false;
};

LrclibChain::LrclibChain(const FetchItem& it, std::string agent) : it_(it), agent_(std::move(agent))
{
    ask(it_.title, it_.artist, it_.dur_ms > 0);
}

void LrclibChain::ask(const std::string& track, const std::string& artist, bool dur)
{
    track_ = track;
    artist_ = artist;
    std::string url = std::string(kLrclibUrl) + "?track_name=" + api_enc(track) + "&artist_name=" + api_enc(artist);
    if (dur)
        url += "&duration=" + std::to_string(secs(it_.dur_ms));
    ask_ = lyrics_ask(url, agent_);
    ask_.req.hosts = {kLrclibHost};
    ready_ = true;
}

bool LrclibChain::next(FetchAsk& out)
{
    if (pending_) {
        pending_ = false;
        after(false, false);
    }
    if (!ready_)
        return false;
    out = ask_;
    ready_ = false;
    pending_ = true;
    return true;
}

void LrclibChain::after(bool synced, bool instrumental)
{
    if (synced) {
        round_ = Round::Done;
        return;
    }
    switch (round_) {
    case Round::First:
        if (!it_.dur_ms || instrumental) {
            round_ = Round::Done;
            return;
        }
        if (it_.split) {
            round_ = Round::Split;
            ask(it_.left, it_.right, true);
            return;
        }
        clean();
        return;
    case Round::Split:
        clean();
        return;
    case Round::Clean:
        if (++at_ < clean_.size()) {
            ask(clean_[at_].first, clean_[at_].second, true);
            return;
        }
        search();
        return;
    case Round::Search:
        round_ = Round::Done;
        return;
    case Round::Done:
        return;
    }
}

void LrclibChain::clean()
{
    const LyricClean& c = it_.clean;
    std::set<std::pair<std::string, std::string>> sent = {{it_.title, it_.artist}};
    if (it_.split)
        sent.insert({it_.left, it_.right});
    std::vector<std::string> artists;
    if (c.has_artist)
        artists.push_back(c.artist);
    artists.insert(artists.end(), c.tags.begin(), c.tags.end());
    if (!c.has_artist)
        artists.push_back(it_.artist);
    clean_.clear();
    for (const std::string& a : artists)
        if (!c.title.empty() && sent.insert({c.title, a}).second && clean_.size() < kLrclibCleanQueries)
            clean_.push_back({c.title, a});
    at_ = 0;
    if (clean_.empty()) {
        search();
        return;
    }
    round_ = Round::Clean;
    ask(clean_[0].first, clean_[0].second, true);
}

void LrclibChain::search()
{
    if ((text_ && !it_.again) || lyric_artist_key(it_.artist).empty()) {
        round_ = Round::Done;
        return;
    }
    round_ = Round::Search;
    track_ = lyric_tails(it_.title);
    artist_ = it_.artist;
    std::string url =
        std::string(kLrclibSearch) + "?track_name=" + api_enc(track_) + "&artist_name=" + api_enc(artist_);
    ask_ = lyrics_ask(url, agent_);
    ask_.req.hosts = {kLrclibHost};
    ready_ = true;
}

bool LrclibChain::matches(const LrclibRow& j, const std::string& track) const
{
    if (!j.dur.on || j.track.size() > kLrclibNameCap)
        return false;
    return lyric_fold(j.has_track ? j.track : std::string()) == lyric_fold(track) &&
           std::fabs(j.dur.d - (double)secs(it_.dur_ms)) <= kLrclibMatchS;
}

bool LrclibChain::same_artist(const LrclibJson& j) const
{
    std::string name = j.has_artist ? j.artist : std::string(), k = lyric_artist_key(artist_);
    if (name.size() > kLrclibNameCap)
        return false;
    return k.empty() ? names_fold(name) == names_fold(artist_) : lyric_artist_key(name) == k;
}

bool LrclibChain::pick(std::vector<LrclibRow>& rows, std::string& t, bool& synced) const
{
    std::string want = " " + lyric_fold(names_fold(artist_)) + " ";
    LrclibRow* plain = nullptr;
    for (LrclibRow& r : rows) {
        std::string name = r.has_artist ? r.artist : std::string();
        if (r.instrumental || name.size() > kLrclibNameCap || (!matches(r, it_.title) && !matches(r, track_)) ||
            (" " + lyric_fold(names_fold(name)) + " ").find(want) == std::string::npos)
            continue;
        if (r.has_synced && lyric_fits(r.synced)) {
            t = std::move(r.synced);
            synced = true;
            return true;
        }
        if (!plain && r.has_plain && lyric_fits(r.plain))
            plain = &r;
    }
    if (!plain)
        return false;
    t = std::move(plain->plain);
    return true;
}

FetchVerdict LrclibChain::read(int status, const std::string& body, std::string& text, bool& ro)
{
    ro = false;
    pending_ = false;
    if (!status_ok(status)) {
        after(false, false);
        return status == kStatusNotFound ? FetchVerdict::Empty : FetchVerdict::More;
    }
    std::string t;
    bool synced = false;
    if (round_ == Round::Search) {
        LrclibList j;
        j.feed((const uint8_t*)body.data(), body.size());
        j.end();
        if (j.bad()) {
            round_ = Round::Done;
            return FetchVerdict::Failed;
        }
        if (!pick(j.rows, t, synced)) {
            after(false, false);
            return FetchVerdict::Empty;
        }
    } else {
        LrclibJson j;
        j.feed((const uint8_t*)body.data(), body.size());
        j.end();
        if (j.bad()) {
            round_ = Round::Done;
            return FetchVerdict::Failed;
        }
        if (round_ != Round::First && (!matches(j, track_) || (round_ == Round::Clean && !same_artist(j)))) {
            after(false, false);
            return FetchVerdict::Rejected;
        }
        synced = j.has_synced && !j.instrumental && !lyric_blank(j.synced);
        bool plain = j.has_plain && !j.instrumental && !lyric_blank(j.plain);
        if (!synced && !plain) {
            bool ends = round_ == Round::First && j.instrumental;
            after(false, ends);
            return ends ? FetchVerdict::Instrumental : FetchVerdict::Empty;
        }
        t = std::move(synced ? j.synced : j.plain);
    }
    if (t.size() > kLrcCap || !mix_ok(t)) {
        after(false, false);
        return FetchVerdict::Rejected;
    }
    text = std::move(t);
    text_ = true;
    after(synced, false);
    return FetchVerdict::Text;
}

class LrclibSource : public FetchSource {
public:
    explicit LrclibSource(std::string agent) : agent_(std::move(agent)) {}
    FetchSrc src() const override { return FetchSrc::Lrclib; }
    FetchKind kind() const override { return FetchKind::Lyrics; }
    int tries() const override { return kLrclibTries; }
    int64_t gap_ms(const std::string& host) const override
    {
        return host == kLrclibHost ? kLrclibGapMs : FetchSource::gap_ms(host);
    }
    std::shared_ptr<FetchChain> chain(const FetchItem& item) override
    {
        if (item.title.empty() || item.artist.empty())
            return nullptr;
        return std::make_shared<LrclibChain>(item, agent_);
    }

private:
    std::string agent_;
};

struct NeSong {
    int64_t id = 0, dt = 0;
    std::string name, artist;
    std::vector<std::string> cores, keys;
};

class NeteaseJson : public ScrobJson {
public:
    explicit NeteaseJson(uint64_t cap = kLyricsBodyCap) : ScrobJson(cap + 1) {}
    JNum code;
    bool nolyric = false, uncollected = false, has_lyric = false;
    std::string lyric;
    std::vector<NeSong> songs;

protected:
    void value(JsonTok t, const std::string& text) override;
    void open() override;
    void close() override;

private:
    bool in_song() const;
    bool in_ar() const;
    NeSong cur_;
    std::string name_;
    std::vector<std::string> names_, ar_names_, ar_more_;
    bool has_id_ = false, ar_take_ = false;
};

bool NeteaseJson::in_song() const
{
    return path_.size() >= 4 && !arr_[0] && path_[1] == "result" && !arr_[1] && path_[2] == "songs" && arr_[2] &&
           !arr_[3];
}

bool NeteaseJson::in_ar() const { return in_song() && path_.size() >= 5 && path_[4] == "ar" && arr_[4]; }

void NeteaseJson::open()
{
    size_t n = path_.size();
    if (n >= 2 && n <= 3 && !arr_[0] && path_[1] == "result" && !arr_[1] && (n == 2 || path_[2] == "songs"))
        songs.clear();
    if (!in_song())
        return;
    if (n == 4) {
        cur_ = NeSong();
        name_.clear();
        names_.clear();
        ar_names_.clear();
        ar_more_.clear();
        has_id_ = false;
    } else if (n == 6 && in_ar()) {
        ar_take_ = ar_names_.size() < kNeteaseRows;
        if (ar_take_)
            ar_names_.emplace_back();
    }
}

void NeteaseJson::close()
{
    if (path_.size() != 4 || !in_song() || !has_id_ || songs.size() >= kNeteaseRows)
        return;
    cur_.name = name_;
    for (const std::string& a : ar_names_)
        if (!a.empty())
            cur_.artist += (cur_.artist.empty() ? "" : ", ") + a;
    names_.push_back(name_);
    for (const std::string& n : names_)
        if (n.size() <= kLrcCap)
            cur_.cores.push_back(netease_core(n));
    for (const std::vector<std::string>* v : {&ar_names_, &ar_more_})
        for (const std::string& a : *v)
            if (a.size() <= kLrcCap)
                cur_.keys.push_back(lyric_artist_key(a));
    songs.push_back(std::move(cur_));
}

void NeteaseJson::value(JsonTok t, const std::string& text)
{
    size_t n = path_.size();
    bool str = t == JsonTok::String;
    if (n == 1 && !arr_[0]) {
        if (key_ == "code")
            code = t == JsonTok::Number ? jnum(text) : JNum();
        else if (key_ == "nolyric")
            nolyric = t == JsonTok::True;
        else if (key_ == "uncollected")
            uncollected = t == JsonTok::True;
        return;
    }
    if (n == 2 && !arr_[0] && path_[1] == "lrc" && !arr_[1] && key_ == "lyric") {
        has_lyric = str;
        lyric = text;
        return;
    }
    if (!in_song())
        return;
    if (n == 4) {
        if (key_ == "id") {
            has_id_ = t == JsonTok::Number;
            cur_.id = has_id_ ? jnum(text).l : 0;
        } else if (key_ == "dt") {
            cur_.dt = t == JsonTok::Number ? jnum(text).l : 0;
        } else if (key_ == "name") {
            name_ = str ? text : std::string();
        }
    } else if (n == 5 && arr_[4] && (path_[4] == "alia" || path_[4] == "tns")) {
        if (str && names_.size() < kNeteaseRows)
            names_.push_back(text);
    } else if (n == 5 && in_ar()) {
        if (ar_names_.size() < kNeteaseRows)
            ar_names_.emplace_back();
    } else if (n == 6 && in_ar() && !arr_[5] && key_ == "name" && ar_take_) {
        ar_names_.back() = str ? text : std::string();
    } else if (n == 7 && in_ar() && !arr_[5] && arr_[6] && (path_[6] == "alia" || path_[6] == "tns")) {
        if (str && ar_more_.size() < kNeteaseRows)
            ar_more_.push_back(text);
    }
}

class NeteaseChain : public FetchChain {
public:
    NeteaseChain(const FetchItem& it, std::string agent);
    bool next(FetchAsk& out) override;
    FetchVerdict read(int status, const std::string& body, std::string& text, bool& ro) override;

private:
    enum class Phase : uint8_t { Q1, Q2, Lyric, Done };
    void advance();
    void post(const char* url, std::string body);
    void search(const std::string& q);
    void end_look();
    bool matches(const NeSong& s) const;

    FetchItem it_;
    std::string agent_, title_, artist_, core_, query_;
    std::map<std::string, std::vector<NeSong>> searches_;
    std::vector<NeSong> songs_;
    std::vector<int64_t> cands_;
    std::set<int64_t> tried_;
    size_t at_ = 0;
    int look_ = 1, asked_ = 0;
    Phase phase_ = Phase::Q1;
    FetchAsk ask_;
    bool ready_ = false, pending_ = false, lyric_ = false, strict_ = false;
};

NeteaseChain::NeteaseChain(const FetchItem& it, std::string agent) : it_(it), agent_(std::move(agent))
{
    title_ = it_.split ? it_.left : it_.tails;
    artist_ = it_.split ? it_.right : it_.device;
    core_ = it_.core;
    if (core_.empty())
        end_look();
    advance();
}

FetchAsk netease_ask(const char* url, std::string body, const std::string& agent)
{
    FetchAsk a = lyrics_ask(url, agent);
    a.req.hosts = {kNeteaseHost};
    a.req.method = "POST";
    a.req.body = std::move(body);
    a.req.headers.emplace_back("Referer", kNeteaseReferer);
    a.req.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
    return a;
}

void NeteaseChain::post(const char* url, std::string body)
{
    ask_ = netease_ask(url, std::move(body), agent_);
    ready_ = true;
}

void NeteaseChain::search(const std::string& q)
{
    query_ = q;
    lyric_ = false;
    post(kNeteaseSearch, "s=" + api_form(q) + "&type=1&limit=10&offset=0");
}

bool NeteaseChain::matches(const NeSong& s) const
{
    int64_t d = it_.dur_ms;
    if (s.dt < d - kNeteaseMatchMs || s.dt > d + kNeteaseMatchMs)
        return false;
    return std::find(s.cores.begin(), s.cores.end(), core_) != s.cores.end();
}

std::set<std::string> ne_evidence(const FetchItem& it)
{
    const LyricClean& c = it.clean;
    std::vector<std::string> all;
    if (c.has_artist) {
        std::u32string part;
        for (char32_t ch : uni_cps(c.artist) + U',') {
            if (ch != ',' && ch != U'、' && ch != '&' && ch != U'×') {
                part += ch;
                continue;
            }
            std::string s = uni_utf8(part);
            if (!uni_blank(s))
                all.push_back(s);
            part.clear();
        }
    }
    all.insert(all.end(), c.tags.begin(), c.tags.end());
    all.insert(all.end(), it.artists.begin(), it.artists.end());
    all.push_back(it.artist);
    std::string bare;
    if (names_bare(it.artist, bare))
        all.push_back(bare);
    std::set<std::string> keys;
    for (const std::string& a : all) {
        std::string k = lyric_artist_key(a);
        if (!k.empty())
            keys.insert(k);
    }
    return keys;
}

void NeteaseChain::end_look()
{
    if (look_ == 2 || asked_ == kNeteaseCap) {
        phase_ = Phase::Done;
        return;
    }
    const LyricClean& c = it_.clean;
    std::string other = c.has_artist ? c.artist : !c.tags.empty() ? c.tags[0] : it_.device;
    if (c.title.empty() || (c.title == title_ && other == artist_) || it_.clean_core.empty()) {
        phase_ = Phase::Done;
        return;
    }
    title_ = c.title;
    artist_ = other;
    core_ = it_.clean_core;
    look_ = 2;
    phase_ = Phase::Q1;
}

void NeteaseChain::advance()
{
    while (!ready_ && phase_ != Phase::Done) {
        if (phase_ == Phase::Q1) {
            std::string q = title_ + " " + artist_;
            auto s = searches_.find(q);
            if (s == searches_.end()) {
                search(q);
                return;
            }
            songs_ = s->second;
            phase_ = Phase::Q2;
        } else if (phase_ == Phase::Q2) {
            int64_t d = it_.dur_ms;
            bool near = std::any_of(songs_.begin(), songs_.end(), [d](const NeSong& x) {
                return x.dt >= d - kNeteaseNearMs && x.dt <= d + kNeteaseNearMs;
            });
            if (!near) {
                auto s = searches_.find(title_);
                if (s == searches_.end()) {
                    search(title_);
                    return;
                }
                std::set<int64_t> ids;
                for (const NeSong& x : songs_)
                    ids.insert(x.id);
                for (const NeSong& x : s->second)
                    if (!ids.count(x.id))
                        songs_.push_back(x);
            }
            cands_.clear();
            for (const NeSong& x : songs_) {
                if (!matches(x) || (look_ == 2 && tried_.count(x.id)))
                    continue;
                if (look_ == 2 && std::none_of(x.keys.begin(), x.keys.end(),
                                               [this](const std::string& k) { return it_.keys.count(k) > 0; }))
                    continue;
                cands_.push_back(x.id);
            }
            at_ = 0;
            phase_ = Phase::Lyric;
        } else if (at_ >= cands_.size() || asked_ == kNeteaseCap) {
            end_look();
        } else {
            asked_++;
            tried_.insert(cands_[at_]);
            lyric_ = true;
            post(kNeteaseLyric, "id=" + std::to_string(cands_[at_]) + "&lv=1&tv=-1");
        }
    }
}

bool NeteaseChain::next(FetchAsk& out)
{
    if (pending_) {
        pending_ = false;
        if (lyric_)
            at_++;
        else
            searches_.emplace(query_, std::vector<NeSong>());
        advance();
    }
    if (!ready_)
        return false;
    out = ask_;
    ready_ = false;
    pending_ = true;
    return true;
}

FetchVerdict NeteaseChain::read(int status, const std::string& body, std::string& text, bool& ro)
{
    ro = false;
    pending_ = false;
    if (!status_ok(status)) {
        if (lyric_)
            end_look();
        else
            searches_.emplace(query_, std::vector<NeSong>());
        advance();
        return FetchVerdict::More;
    }
    std::string raw, t;
    bool nolyric = false, uncollected = false, synced = false;
    {
        NeteaseJson j;
        j.feed((const uint8_t*)body.data(), body.size());
        j.end();
        if (j.bad() || !j.code.on || j.code.l != kNeteaseOk) {
            phase_ = Phase::Done;
            return FetchVerdict::Failed;
        }
        if (!lyric_) {
            bool none = j.songs.empty();
            searches_[query_] = std::move(j.songs);
            advance();
            return none ? FetchVerdict::Empty : FetchVerdict::More;
        }
        if (j.has_lyric)
            raw = std::move(j.lyric);
        nolyric = j.nolyric;
        uncollected = j.uncollected;
    }
    if (nolyric || (!uncollected && raw.find(kNeteaseInstrumental) != std::string::npos)) {
        phase_ = Phase::Done;
        return FetchVerdict::Instrumental;
    }
    if (!uncollected && raw.size() > kLrcCap) {
        at_++;
        advance();
        return FetchVerdict::Rejected;
    }
    if (uncollected || !netease_text(raw, t, synced)) {
        at_++;
        advance();
        return FetchVerdict::Empty;
    }
    if (nemix_check(t, strict_) != NeMixWhy::Ok) {
        strict_ = true;
        at_++;
        advance();
        return FetchVerdict::Rejected;
    }
    if (!synced && !strict_)
        strict_ = nemix_check(t, true) == NeMixWhy::Ok;
    text = std::move(t);
    if (synced || look_ == 2)
        phase_ = Phase::Done;
    else
        end_look();
    advance();
    return FetchVerdict::Text;
}

class NeteaseSource : public FetchSource {
public:
    explicit NeteaseSource(std::string agent) : agent_(std::move(agent)) {}
    FetchSrc src() const override { return FetchSrc::Netease; }
    FetchKind kind() const override { return FetchKind::Lyrics; }
    int tries() const override { return kNeteaseTries; }
    int64_t gap_ms(const std::string& host) const override
    {
        return host == kNeteaseHost ? kNeteaseGapMs : FetchSource::gap_ms(host);
    }
    std::shared_ptr<FetchChain> chain(const FetchItem& item) override
    {
        if (!item.dur_ms || item.title.empty() || item.artist.empty())
            return nullptr;
        return std::make_shared<NeteaseChain>(item, agent_);
    }

private:
    std::string agent_;
};

FindAsk find_ask(FetchAsk a, std::shared_ptr<FindReader> r)
{
    a.req.body_cap = kFindBodyCap;
    a.parse = 2 * kFindBodyCap;
    return {std::move(a), std::move(r)};
}

bool find_text(const std::string& s) { return s.size() <= kLrcCap && !uni_blank(s); }

class LrclibFind : public FindReader {
public:
    FetchVerdict read(int status, const std::string& body, std::string& text, bool& ro) override;
};

FetchVerdict LrclibFind::read(int status, const std::string& body, std::string& text, bool& ro)
{
    (void)status;
    (void)text;
    ro = false;
    LrclibList j(kFindBodyCap);
    j.feed((const uint8_t*)body.data(), body.size());
    j.end();
    if (j.bad())
        return FetchVerdict::Failed;
    std::set<std::pair<std::string, int64_t>> had;
    for (LrclibRow& r : j.rows) {
        r.track = trim(text_plain(r.track));
        r.artist = trim(text_plain(r.artist));
    }
    for (bool synced : {true, false})
        for (LrclibRow& r : j.rows) {
            std::string& t = synced ? r.synced : r.plain;
            bool timed = r.has_synced && find_text(r.synced);
            if (hits.size() >= kFindRows || r.instrumental || timed != synced || !(synced ? timed : r.has_plain) ||
                !find_text(t) || r.track.empty() || r.track.size() > kFindNameCap || r.artist.size() > kFindNameCap)
                continue;
            int64_t ms = r.dur.on && r.dur.d > 0 && r.dur.d < kFindMaxS ? (int64_t)(r.dur.d * 1000) : 0;
            if (!had.insert({lyric_fold(r.track) + "\n" + lyric_fold(r.artist), (ms + 500) / 1000}).second)
                continue;
            hits.push_back({std::move(r.track), std::move(r.artist), std::move(t), 0, ms});
            r.instrumental = true;
        }
    return hits.empty() ? FetchVerdict::Empty : FetchVerdict::More;
}

class NeteaseFind : public FindReader {
public:
    explicit NeteaseFind(bool lyric) : lyric_(lyric) {}
    FetchVerdict read(int status, const std::string& body, std::string& text, bool& ro) override;

private:
    bool lyric_;
};

FetchVerdict NeteaseFind::read(int status, const std::string& body, std::string& text, bool& ro)
{
    (void)status;
    ro = false;
    NeteaseJson j(kFindBodyCap);
    j.feed((const uint8_t*)body.data(), body.size());
    j.end();
    if (j.bad() || !j.code.on || j.code.l != kNeteaseOk)
        return FetchVerdict::Failed;
    if (lyric_) {
        bool synced = false;
        if (j.nolyric || j.uncollected || !j.has_lyric || j.lyric.size() > kLrcCap ||
            !netease_text(j.lyric, text, synced))
            return FetchVerdict::Empty;
        return FetchVerdict::Text;
    }
    for (NeSong& s : j.songs) {
        s.name = trim(text_plain(s.name));
        s.artist = trim(text_plain(s.artist));
        if (hits.size() < kFindRows && !s.name.empty() && s.name.size() <= kFindNameCap &&
            s.artist.size() <= kFindNameCap)
            hits.push_back({std::move(s.name), std::move(s.artist), std::string(), s.id, s.dt > 0 ? s.dt : 0});
    }
    return hits.empty() ? FetchVerdict::Empty : FetchVerdict::More;
}

}

std::unique_ptr<FetchSource> fetch_lrclib(const std::string& version)
{
    return std::make_unique<LrclibSource>(scrob_agent(version));
}

std::unique_ptr<FetchSource> fetch_netease(const std::string& version)
{
    return std::make_unique<NeteaseSource>(scrob_agent(version));
}

FindAsk find_lrclib(const std::string& version, const std::string& title, const std::string& artist)
{
    std::string url = std::string(kLrclibSearch) + "?track_name=" + api_enc(title);
    if (!artist.empty())
        url += "&artist_name=" + api_enc(artist);
    FetchAsk a = lyrics_ask(url, scrob_agent(version));
    a.req.hosts = {kLrclibHost};
    return find_ask(std::move(a), std::make_shared<LrclibFind>());
}

FindAsk find_netease(const std::string& version, const std::string& title, const std::string& artist)
{
    std::string q = artist.empty() ? title : title + " " + artist;
    return find_ask(netease_ask(kNeteaseSearch, "s=" + api_form(q) + "&type=1&limit=10&offset=0", scrob_agent(version)),
                    std::make_shared<NeteaseFind>(false));
}

FindAsk find_netease_text(const std::string& version, int64_t id)
{
    return find_ask(netease_ask(kNeteaseLyric, "id=" + std::to_string(id) + "&lv=1&tv=-1", scrob_agent(version)),
                    std::make_shared<NeteaseFind>(true));
}

void fetch_names(FetchItem& it)
{
    if (!it.dur_ms || it.title.empty() || it.artist.empty())
        return;
    it.split = lyric_split(it.title, it.artist, it.left, it.right);
    if (!it.split)
        it.tails = lyric_tails(it.title);
    it.device = it.artist;
    for (const std::string& a : it.artists)
        if (!uni_blank(a)) {
            it.device = a;
            break;
        }
    it.core = netease_core(it.split ? it.left : it.tails);
    it.clean = lyric_clean(it.title, it.artist);
    it.clean_core = netease_core(it.clean.title);
    it.keys = ne_evidence(it);
}

}
