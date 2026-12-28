#include "fetchart.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <set>
#include <utility>

#include "../lib/util.h"
#include "../net/api.h"
#include "../net/fetchnames.h"
#include "../net/scrob.h"

namespace fd {

namespace {

constexpr const char* kTadbBase = "https://www.theaudiodb.com/api/v1/json/123";
constexpr const char* kDiscogsBase = "https://api.discogs.com";
constexpr const char* kWikidataBase = "https://www.wikidata.org";
constexpr const char* kCommonsBase = "https://commons.wikimedia.org";
constexpr const char* kDeezerBase = "https://api.deezer.com";
constexpr const char* kCaaBase = "https://coverartarchive.org";
constexpr const char* kArtMail = "github@seilent.net";
constexpr const char* kDeezerEmpty[] = {"d41d8cd98f00b204e9800998ecf8427e", "e23066163f21176a822b54001ee648a2"};
constexpr uint64_t kArtJsonCap = 512 * 1024;
constexpr size_t kArtParse = 2 * kArtJsonCap;
constexpr bool kArtBig = board::kBackdropW >= 720;
constexpr uint64_t kArtImageCap = board::kMem.ram_kb >= 262144 ? 2u << 20 : 384u << 10;
static_assert(kArtImageCap <= kCoverMaxBytes && kArtImageCap <= kSrcMaxBytes, "art image cap");
constexpr int64_t kWikiStep = 1920;
constexpr size_t kArtCands = 4;
constexpr size_t kArtRows = 256;
constexpr int64_t kArtSide = 65535;
constexpr int64_t kArtAspect = 2;
constexpr int64_t kMbTop = 100;
constexpr int64_t kCoverNear = 2;
constexpr size_t kWikiFiles = 50;

struct ArtGap {
    const char* gate;
    int64_t ms;
    FetchSrc own;
};

constexpr ArtGap kArtGaps[] = {{kMbHost, 1000, FetchSrc::Musicbrainz},
                               {"wikimedia", 300, FetchSrc::Wikimedia},
                               {"www.theaudiodb.com", 2000, FetchSrc::Theaudiodb},
                               {"r2.theaudiodb.com", 1000, FetchSrc::Theaudiodb},
                               {"api.discogs.com", 2400, FetchSrc::Discogs},
                               {"i.discogs.com", 1000, FetchSrc::Discogs},
                               {"api.deezer.com", 1000, FetchSrc::Deezer},
                               {"dzcdn", 1000, FetchSrc::Deezer}};

constexpr const char* kWikiLangs[][2] = {
    {"JP", "ja"}, {"KR", "ko"}, {"CN", "zh"}, {"TW", "zh"}, {"HK", "zh"}, {"FR", "fr"}, {"DE", "de"},
    {"AT", "de"}, {"ES", "es"}, {"MX", "es"}, {"AR", "es"}, {"IT", "it"}, {"RU", "ru"}, {"BR", "pt"},
    {"PT", "pt"}, {"SE", "sv"}, {"NO", "no"}, {"FI", "fi"}, {"DK", "da"}, {"NL", "nl"}, {"PL", "pl"},
    {"IS", "is"}, {"UA", "uk"}, {"TR", "tr"}, {"ID", "id"}, {"TH", "th"}, {"VN", "vi"}};

constexpr const char* kWikiSkip[] = {"logo", "signature", "wordmark", "autograph"};

constexpr const char* kEditionWords[] = {"deluxe",   "edition",     "remaster", "remastered",
                                         "expanded", "anniversary", "bonus",    "special"};

const std::vector<std::string> kMbHosts = {kMbHost};
const std::vector<std::string> kTadbHosts = {"www.theaudiodb.com", "r2.theaudiodb.com"};
const std::vector<std::string> kDiscogsHosts = {"api.discogs.com", "i.discogs.com"};
const std::vector<std::string> kWikiHosts = {"www.wikidata.org", "commons.wikimedia.org", "upload.wikimedia.org",
                                             ".wikipedia.org"};
const std::vector<std::string> kDeezerHosts = {"api.deezer.com", ".dzcdn.net"};
const std::vector<std::string> kCaaHosts = {"coverartarchive.org", "archive.org", ".archive.org"};
const std::vector<std::string> kDeezerDeny = {"0d659e802c2d9c13e8cf4e0fab3f85b176173a649b60d9ddc03af2397fb43275",
                                              "bd8dae144dc585a7eb090e2071fe386bbe0df6ebcc47ee0d96d5ec5c23274530",
                                              "5caf39f825879e7982065e4402d7dde41be7ffcee984a0e1d273a7efb2b78f00"};

bool host_ends(const std::string& h, const char* tail)
{
    size_t n = strlen(tail);
    return h.size() > n && h.compare(h.size() - n, n, tail) == 0;
}

std::string art_gate(const std::string& h)
{
    if (h == "www.wikidata.org" || host_ends(h, ".wikimedia.org") || host_ends(h, ".wikipedia.org"))
        return "wikimedia";
    if (host_ends(h, ".dzcdn.net"))
        return "dzcdn";
    return h;
}

bool http_url(const std::string& s) { return s.compare(0, 4, "http") == 0; }

int art_side(const std::string& t) { return (int)std::clamp<int64_t>(jnum(t).l, 0, kArtSide); }

bool deezer_real(const std::string& u, const char* kind)
{
    std::string k = std::string("/") + kind + "/";
    return http_url(u) && u.find(k + "/") == std::string::npos &&
           std::none_of(std::begin(kDeezerEmpty), std::end(kDeezerEmpty),
                        [&](const char* id) { return u.find(k + id + "/") != std::string::npos; });
}

FetchAsk json_ask(const std::string& url, const std::string& agent, const std::vector<std::string>& hosts)
{
    FetchAsk a;
    a.req.url = url;
    a.req.headers.emplace_back("User-Agent", agent);
    a.req.body_cap = kArtJsonCap;
    a.req.hosts = hosts;
    a.parse = kArtParse;
    return a;
}

FetchAsk image_ask(const std::string& url, const std::string& agent, const std::vector<std::string>& hosts)
{
    FetchAsk a = json_ask(url, agent, hosts);
    a.req.body_cap = kArtImageCap;
    a.parse = kArtImageCap;
    a.image = true;
    return a;
}

struct Crop {
    int64_t w = 0, h = 0;
};

Crop crop_of(int64_t w, int64_t h, int64_t tw, int64_t th)
{
    Crop c;
    if (w * th > h * tw) {
        c.h = h;
        c.w = std::max<int64_t>(1, h * tw / th);
    } else {
        c.w = w;
        c.h = std::max<int64_t>(1, w * th / tw);
    }
    return c;
}

double art_score(int w, int h)
{
    if (w <= 0 || h <= 0)
        return 0;
    Crop c = crop_of(w, h, board::kBackdropW, board::kBackdropH);
    return std::min((double)c.w / board::kBackdropW, (double)c.h / board::kBackdropH);
}

struct Cand {
    std::string url, credit;
    int w = 0, h = 0, group = 0;
};

void cand_rank(std::vector<Cand>& c, bool sized)
{
    if (c.size() > kArtCands)
        c.resize(kArtCands);
    if (!sized || std::any_of(c.begin(), c.end(), [](const Cand& x) { return x.w <= 0 || x.h <= 0; }))
        return;
    std::stable_sort(c.begin(), c.end(), [](const Cand& a, const Cand& b) {
        if (a.group != b.group)
            return a.group < b.group;
        return art_score(a.w, a.h) > art_score(b.w, b.h);
    });
}

}

std::string mb_agent(const std::string& version) { return "funeOS/" + version; }

std::string lucene(const std::string& s)
{
    std::string out;
    for (char c : s) {
        if (c && strchr("+-&|!(){}[]^\"~*?:\\/", c))
            out += '\\';
        out += c;
    }
    return out;
}

std::string mbid_of(const std::string& s)
{
    std::string t = trim(s);
    for (char& c : t)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return uuid_ok(t) ? t : std::string();
}

namespace {

bool digit(char c) { return c >= '0' && c <= '9'; }

std::string id_after(const std::string& url, const char* mark)
{
    size_t n = strlen(mark);
    for (size_t at = url.find(mark); at != std::string::npos; at = url.find(mark, at + 1)) {
        size_t e = at + n;
        while (e < url.size() && digit(url[e]))
            e++;
        if (e > at + n)
            return url.substr(at + n, e - at - n);
    }
    return std::string();
}

std::string qid_of(const std::string& url)
{
    size_t s = url.rfind('/');
    if (s == std::string::npos || s + 2 >= url.size() || url[s + 1] != 'Q')
        return std::string();
    for (size_t i = s + 2; i < url.size(); i++)
        if (!digit(url[i]))
            return std::string();
    return url.substr(s + 1);
}

std::string wiki_decode(const std::string& s)
{
    std::string out = pct_decode(s);
    std::replace(out.begin(), out.end(), '_', ' ');
    return out;
}

std::string commons_file(const std::string& url)
{
    static const std::string mark = "commons.wikimedia.org/wiki/File:";
    size_t i = url.find(mark);
    return i == std::string::npos ? std::string() : wiki_decode(url.substr(i + mark.size()));
}

std::string upload_file(const std::string& url)
{
    std::string path = url.substr(0, url.find('?'));
    if (path.find("/wikipedia/commons/") == std::string::npos)
        return std::string();
    std::vector<std::string> parts;
    for (size_t a = 0;;) {
        size_t b = path.find('/', a);
        parts.push_back(path.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos)
            break;
        a = b + 1;
    }
    bool thumb = path.find("/wikipedia/commons/thumb/") != std::string::npos;
    if (thumb && parts.size() < 2)
        return std::string();
    return wiki_decode(parts[parts.size() - (thumb ? 2 : 1)]);
}

bool ascii_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\x0B' || c == '\f' || c == '\r'; }

std::string wiki_text(const std::string& html)
{
    std::string a;
    for (size_t i = 0; i < html.size();) {
        if (html[i] == '<') {
            size_t e = html.find('>', i);
            if (e == std::string::npos) {
                a.append(html, i, std::string::npos);
                break;
            }
            i = e + 1;
            continue;
        }
        a += html[i++];
    }
    static const std::pair<const char*, const char*> named[] = {{"quot", "\""}, {"apos", "'"}, {"lt", "<"},
                                                                {"gt", ">"},    {"amp", "&"},  {"nbsp", " "}};
    std::string b;
    for (size_t i = 0; i < a.size();) {
        if (a[i] == '&') {
            size_t j = i + 1;
            bool num = j < a.size() && a[j] == '#', hex = false;
            if (num) {
                j++;
                hex = j < a.size() && (a[j] == 'x' || a[j] == 'X');
                if (hex)
                    j++;
            }
            size_t d = j;
            while (j < a.size() &&
                   (hex ? hex_nibble(a[j]) >= 0 : num ? digit(a[j]) : (a[j] >= 'a' && a[j] <= 'z')))
                j++;
            if (j > d && j < a.size() && a[j] == ';') {
                std::string e = a.substr(d, j - d);
                if (num) {
                    uint32_t cp = 0;
                    bool ok = true;
                    for (char c : e) {
                        cp = cp * (hex ? 16 : 10) + (uint32_t)hex_nibble(c);
                        if (cp > 0x10FFFF) {
                            ok = false;
                            break;
                        }
                    }
                    if (ok && (cp < 0xD800 || cp > 0xDFFF)) {
                        utf8_put(b, cp);
                        i = j + 1;
                        continue;
                    }
                } else {
                    auto m = std::find_if(std::begin(named), std::end(named),
                                          [&e](const std::pair<const char*, const char*>& x) { return e == x.first; });
                    if (m != std::end(named)) {
                        b += m->second;
                        i = j + 1;
                        continue;
                    }
                }
            }
        }
        b += a[i++];
    }
    std::string c;
    for (size_t i = 0; i < b.size(); i++) {
        bool nb = (unsigned char)b[i] == 0xC2 && i + 1 < b.size() && (unsigned char)b[i + 1] == 0xA0;
        if (nb || ascii_space(b[i])) {
            if (nb)
                i++;
            if (!c.empty() && c.back() != ' ')
                c += ' ';
            continue;
        }
        c += b[i];
    }
    while (!c.empty() && c.back() == ' ')
        c.pop_back();
    return c;
}

std::string wiki_lang(const std::string& country)
{
    for (const auto& l : kWikiLangs)
        if (country == l[0])
            return l[1];
    return "en";
}

using JsonRow = std::vector<std::string>;

class RowsJson : public ScrobJson {
public:
    RowsJson(const char* list, std::vector<std::string> keys)
        : ScrobJson(kArtJsonCap + 1), list_(list), keys_(std::move(keys))
    {
    }
    std::vector<JsonRow> rows;
    bool error = false;

protected:
    void open() override
    {
        if (path_.size() == 2 && !arr_[0] && in(1, "error"))
            error = true;
        if (path_.size() == 3 && !arr_[0] && in(1, list_) && arr_[1] && !arr_[2]) {
            take_ = rows.size() < kArtRows;
            if (take_)
                rows.emplace_back(keys_.size());
        }
    }
    void value(JsonTok t, const std::string& text) override
    {
        size_t n = path_.size();
        if (n == 1 && key_ == "error")
            error = true;
        if (n < 3 || n > 4 || arr_[0] || !in(1, list_) || !arr_[1] || arr_[2] || (n == 4 && arr_[3]) || rows.empty() ||
            !take_)
            return;
        if (t != JsonTok::String && t != JsonTok::Number)
            return;
        std::string k = n == 4 ? path_[3] + "." + key_ : key_;
        for (size_t i = 0; i < keys_.size(); i++)
            if (k == keys_[i])
                rows.back()[i] = text;
    }

private:
    const char* list_;
    std::vector<std::string> keys_;
    bool take_ = false;
};

struct MbHit {
    std::string id, name, sort;
    int64_t score = 0;
    std::vector<std::string> aliases;
};

class MbSearchJson : public ScrobJson {
public:
    MbSearchJson() : ScrobJson(kArtJsonCap + 1) {}
    std::vector<MbHit> hits;

protected:
    bool in_hit() const { return path_.size() >= 3 && !arr_[0] && in(1, "artists") && arr_[1] && !arr_[2]; }
    void open() override
    {
        if (path_.size() == 3 && in_hit()) {
            take_ = hits.size() < kArtRows;
            if (take_)
                hits.emplace_back();
        }
    }
    void value(JsonTok t, const std::string& text) override
    {
        if (!in_hit() || hits.empty() || !take_)
            return;
        size_t n = path_.size();
        bool str = t == JsonTok::String;
        MbHit& h = hits.back();
        if (n == 3) {
            if (key_ == "id" && str)
                h.id = text;
            else if (key_ == "name" && str)
                h.name = text;
            else if (key_ == "sort-name" && str)
                h.sort = text;
            else if (key_ == "score" && t == JsonTok::Number)
                h.score = jnum(text).l;
        } else if (n == 5 && path_[3] == "aliases" && arr_[3] && !arr_[4] && key_ == "name" && str &&
                   h.aliases.size() < kArtRows) {
            h.aliases.push_back(text);
        }
    }

private:
    bool take_ = false;
};

struct MbRel {
    std::string type, url;
    bool ended = false;
};

class MbRelJson : public ScrobJson {
public:
    MbRelJson() : ScrobJson(kArtJsonCap + 1) {}
    std::string country;
    std::vector<MbRel> rels;

protected:
    bool in_rel() const { return path_.size() >= 3 && !arr_[0] && in(1, "relations") && arr_[1] && !arr_[2]; }
    void open() override
    {
        if (path_.size() == 3 && in_rel()) {
            take_ = rels.size() < kArtRows;
            if (take_)
                rels.emplace_back();
        }
    }
    void value(JsonTok t, const std::string& text) override
    {
        size_t n = path_.size();
        bool str = t == JsonTok::String;
        if (n == 1 && key_ == "country" && str) {
            country = text;
            return;
        }
        if (!in_rel() || rels.empty() || !take_)
            return;
        if (n == 3 && key_ == "type" && str)
            rels.back().type = text;
        else if (n == 3 && key_ == "ended")
            rels.back().ended = t == JsonTok::True;
        else if (n == 4 && path_[3] == "url" && !arr_[3] && key_ == "resource" && str)
            rels.back().url = text;
    }

private:
    bool take_ = false;
};

std::string mb_pick(const std::vector<MbHit>& all, const std::string& name, bool& shared)
{
    size_t folds = 0;
    std::string want = names_fold(name);
    if (want.empty())
        return std::string();
    auto match = [](const MbHit& h, std::string (*f)(const std::string&), const std::string& w) {
        if (f(h.name) == w || f(h.sort) == w)
            return true;
        return std::any_of(h.aliases.begin(), h.aliases.end(), [&](const std::string& a) { return f(a) == w; });
    };
    auto plain = [](const std::string& s) { return trim(s); };
    std::string kana = names_kana(name), bare = trim(name);
    const MbHit *same = nullptr, *folded = nullptr, *kanaone = nullptr;
    size_t kanas = 0;
    for (const MbHit& h : all) {
        if (match(h, names_fold, want)) {
            folds++;
            if (!folded)
                folded = &h;
            if (!same && match(h, plain, bare))
                same = &h;
        }
        if (match(h, names_kana, kana)) {
            kanas++;
            kanaone = &h;
        }
    }
    const MbHit* top = nullptr;
    if (!all.empty() && all[0].score == kMbTop) {
        std::string s = all[0].sort;
        for (size_t at = s.find(", "); at != std::string::npos; at = s.find(", ", at + 1))
            s.replace(at, 2, " ");
        if (names_fold(s) == want)
            top = &all[0];
    }
    shared = folds > 1;
    const MbHit* r = same ? same : folded ? folded : top ? top : kanas == 1 ? kanaone : nullptr;
    return r ? mbid_of(r->id) : std::string();
}

struct MbSong {
    std::string title, artist, id;
};

class MbSongJson : public ScrobJson {
public:
    MbSongJson() : ScrobJson(kArtJsonCap + 1) {}
    std::vector<MbSong> songs;

protected:
    bool in_song() const { return path_.size() >= 3 && !arr_[0] && in(1, "recordings") && arr_[1] && !arr_[2]; }
    bool in_artist() const
    {
        return path_.size() == 6 && in_song() && in(3, "artist-credit") && arr_[3] && !arr_[4] && in(5, "artist") &&
               !arr_[5];
    }
    void open() override
    {
        if (path_.size() == 3 && in_song()) {
            title_.clear();
            from_ = songs.size();
        }
        if (in_artist()) {
            take_ = songs.size() < 4 * kArtRows;
            if (take_)
                songs.push_back({title_, std::string(), std::string()});
        }
    }
    void value(JsonTok t, const std::string& text) override
    {
        if (t != JsonTok::String || !in_song())
            return;
        if (path_.size() == 3 && key_ == "title") {
            title_ = text;
            for (size_t i = from_; i < songs.size(); i++)
                songs[i].title = text;
        }
        if (!in_artist() || !take_)
            return;
        if (key_ == "id")
            songs.back().id = text;
        else if (key_ == "name")
            songs.back().artist = text;
    }

private:
    std::string title_;
    size_t from_ = 0;
    bool take_ = false;
};

class ArtChain : public FetchChain {
public:
    ArtChain(const FetchItem& it, const std::string& agent, const std::vector<std::string>& images)
        : it_(it), agent_(agent), images_(images)
    {
    }
    bool next(FetchAsk& out) override
    {
        if (sent_) {
            sent_ = false;
            miss();
        }
        if (ask(out)) {
            sent_ = true;
            return true;
        }
        if (at_ >= cands_.size())
            return false;
        out = image_ask(cands_[at_].url, agent_, images_);
        out.credit = cands_[at_].credit;
        out.deny = deny();
        at_++;
        return true;
    }
    FetchVerdict read(int status, const std::string& body, std::string& text, bool& ro) override
    {
        text.clear();
        ro = false;
        sent_ = false;
        if (!status_ok(status)) {
            miss();
            return status == kStatusNotFound ? FetchVerdict::Empty : FetchVerdict::More;
        }
        return take(body);
    }

protected:
    virtual bool ask(FetchAsk& out) = 0;
    virtual void miss() = 0;
    virtual FetchVerdict take(const std::string& body) = 0;
    virtual std::vector<std::string> deny() const { return {}; }
    FetchAsk json(const std::string& url, const std::vector<std::string>& hosts) const
    {
        return json_ask(url, agent_, hosts);
    }
    template <class J> bool parse(J& j, const std::string& body) const
    {
        j.feed((const uint8_t*)body.data(), body.size());
        j.end();
        return !j.bad();
    }

    FetchItem it_;
    std::string agent_;
    const std::vector<std::string>& images_;
    std::vector<Cand> cands_;
    size_t at_ = 0;
    bool sent_ = false;
};

bool song_match(const FetchItem& it, const std::string& song, const std::string& artist, const std::string& title)
{
    std::string want = lyric_artist_key(it.artist);
    return !want.empty() && lyric_artist_key(artist) == want &&
           lyric_artist_key(lyric_clean(title, artist).title) == lyric_artist_key(song);
}

class MbArtistChain : public ArtChain {
public:
    MbArtistChain(const FetchItem& it, const std::string& agent) : ArtChain(it, agent, kMbHosts)
    {
        it_.ids->mbid = mbid_of(it_.mbid);
        step_ = it_.ids->mbid.empty() ? Step::Search : Step::Artist;
    }

protected:
    enum class Step : uint8_t { Search, Song, Artist, Done };
    bool ask(FetchAsk& out) override
    {
        if (step_ == Step::Song) {
            out = json(std::string(kMbBase) + "/recording/?query=" +
                           api_enc("artist:\"" + lucene(trim(it_.artist)) + "\" AND recording:\"" +
                                   lucene(it_.songs[0]) + "\"") +
                           "&fmt=json&limit=10",
                       kMbHosts);
            return true;
        }
        if (step_ == Step::Search && !names_fold(it_.artist).empty()) {
            out = json(std::string(kMbBase) + "/artist/?query=" + api_enc(lucene(trim(it_.artist))) +
                           "&fmt=json&limit=10",
                       kMbHosts);
            return true;
        }
        if (step_ == Step::Artist) {
            out = json(std::string(kMbBase) + "/artist/" + it_.ids->mbid + "?inc=url-rels&fmt=json", kMbHosts);
            return true;
        }
        return false;
    }
    void miss() override { step_ = step_ == Step::Song ? Step::Artist : Step::Done; }
    FetchVerdict take(const std::string& body) override
    {
        if (step_ == Step::Search) {
            MbSearchJson j;
            step_ = Step::Done;
            if (!parse(j, body))
                return FetchVerdict::Failed;
            if (j.hits.empty())
                return FetchVerdict::Empty;
            bool shared = false;
            std::string id = mb_pick(j.hits, it_.artist, shared);
            if (id.empty())
                return FetchVerdict::Rejected;
            it_.ids->mbid = id;
            step_ = shared && !it_.songs.empty() ? Step::Song : Step::Artist;
            return FetchVerdict::More;
        }
        if (step_ == Step::Song) {
            MbSongJson j;
            step_ = Step::Artist;
            if (!parse(j, body))
                return FetchVerdict::More;
            std::set<std::string> who;
            for (const MbSong& s : j.songs)
                if (std::string id = mbid_of(s.id); !id.empty() && song_match(it_, it_.songs[0], s.artist, s.title))
                    who.insert(id);
            if (who.size() == 1)
                it_.ids->mbid = *who.begin();
            return FetchVerdict::More;
        }
        step_ = Step::Done;
        MbRelJson j;
        if (!parse(j, body))
            return FetchVerdict::Failed;
        FetchIds& ids = *it_.ids;
        ids.country = j.country;
        std::string f;
        for (const MbRel& r : j.rels) {
            if (r.ended)
                continue;
            if (r.type == "wikidata" && ids.qid.empty())
                ids.qid = qid_of(r.url);
            else if (r.type == "discogs" && ids.discogs.empty())
                ids.discogs = id_after(r.url, "/artist/");
            else if (r.type == "image" && ids.images.size() < kWikiFiles && !(f = commons_file(r.url)).empty())
                ids.images.push_back(f);
        }
        return FetchVerdict::More;
    }

private:
    Step step_ = Step::Search;
};

class TadbChain : public ArtChain {
public:
    TadbChain(const FetchItem& it, const std::string& agent) : ArtChain(it, agent, kTadbHosts) {}

protected:
    bool ask(FetchAsk& out) override
    {
        std::string id = !it_.ids->mbid.empty() ? it_.ids->mbid : mbid_of(it_.mbid);
        if (asked_ || id.empty())
            return false;
        asked_ = true;
        out = json(std::string(kTadbBase) + "/artist-mb.php?i=" + id, kTadbHosts);
        return true;
    }
    void miss() override {}
    FetchVerdict take(const std::string& body) override
    {
        RowsJson j("artists", {"strArtistThumb", "strArtistFanart", "strArtistFanart2", "strArtistFanart3"});
        if (!parse(j, body))
            return FetchVerdict::Failed;
        if (j.rows.empty())
            return FetchVerdict::Empty;
        for (const std::string& u : j.rows[0])
            if (http_url(u))
                cands_.push_back({u});
        cand_rank(cands_, false);
        return cands_.empty() ? FetchVerdict::Empty : FetchVerdict::More;
    }

private:
    bool asked_ = false;
};

class DiscogsChain : public ArtChain {
public:
    DiscogsChain(const FetchItem& it, const std::string& agent) : ArtChain(it, agent, kDiscogsHosts) {}

protected:
    bool ask(FetchAsk& out) override
    {
        if (asked_ || it_.ids->discogs.empty())
            return false;
        asked_ = true;
        out = json(std::string(kDiscogsBase) + "/artists/" + it_.ids->discogs, kDiscogsHosts);
        return true;
    }
    void miss() override {}
    FetchVerdict take(const std::string& body) override
    {
        RowsJson j("images", {"type", "uri", "width", "height"});
        if (!parse(j, body))
            return FetchVerdict::Failed;
        for (const JsonRow& r : j.rows)
            if (http_url(r[1]))
                cands_.push_back({r[1], std::string(), art_side(r[2]), art_side(r[3]), r[0] == "primary" ? 0 : 1});
        std::stable_sort(cands_.begin(), cands_.end(), [](const Cand& a, const Cand& b) { return a.group < b.group; });
        cand_rank(cands_, true);
        return cands_.empty() ? FetchVerdict::Empty : FetchVerdict::More;
    }

private:
    bool asked_ = false;
};

struct WikiPage {
    std::string title, url, thumb, mime, attribution, artist;
    int64_t w = 0, h = 0;
    int infos = 0;
};

class WikiInfoJson : public ScrobJson {
public:
    WikiInfoJson() : ScrobJson(kArtJsonCap + 1) {}
    std::vector<std::pair<std::string, std::string>> norm;
    std::vector<WikiPage> pages;

protected:
    bool in_query(size_t n) const { return path_.size() >= n && !arr_[0] && in(1, "query") && !arr_[1]; }
    bool in_info() const
    {
        return in_query(6) && in(2, "pages") && !arr_[2] && !arr_[3] && path_[4] == "imageinfo" && arr_[4] &&
               !arr_[5] && !pages.empty() && pages.back().infos == 1;
    }
    void open() override
    {
        size_t n = path_.size();
        if (n == 4 && in_query(4) && in(2, "normalized") && arr_[2] && !arr_[3]) {
            take_ = norm.size() < kArtRows;
            if (take_)
                norm.emplace_back();
        } else if (n == 4 && in_query(4) && in(2, "pages") && !arr_[2] && !arr_[3]) {
            take_ = pages.size() < kArtRows;
            if (take_)
                pages.emplace_back();
        } else if (n == 6 && in_query(6) && in(2, "pages") && !arr_[2] && path_[4] == "imageinfo" && arr_[4] &&
                   !arr_[5] && !pages.empty() && take_) {
            pages.back().infos++;
        }
    }
    void value(JsonTok t, const std::string& text) override
    {
        size_t n = path_.size();
        bool str = t == JsonTok::String, num = t == JsonTok::Number;
        if (!take_)
            return;
        if (n == 4 && in_query(4) && in(2, "normalized") && arr_[2] && !arr_[3] && str && !norm.empty()) {
            if (key_ == "from")
                norm.back().first = text;
            else if (key_ == "to")
                norm.back().second = text;
            return;
        }
        if (n == 4 && in_query(4) && in(2, "pages") && !arr_[2] && !arr_[3] && key_ == "title" && str &&
            !pages.empty()) {
            pages.back().title = text;
            return;
        }
        if (n == 6 && in_info()) {
            WikiPage& p = pages.back();
            if (key_ == "url" && str)
                p.url = text;
            else if (key_ == "thumburl" && str)
                p.thumb = text;
            else if (key_ == "mime" && str)
                p.mime = text;
            else if (key_ == "width" && num)
                p.w = art_side(text);
            else if (key_ == "height" && num)
                p.h = art_side(text);
            return;
        }
        if (n == 8 && in_info() && path_[6] == "extmetadata" && !arr_[6] && !arr_[7] && key_ == "value" && str) {
            if (path_[7] == "Attribution")
                pages.back().attribution = text;
            else if (path_[7] == "Artist")
                pages.back().artist = text;
        }
    }

private:
    bool take_ = false;
};

class WikiClaimsJson : public ScrobJson {
public:
    WikiClaimsJson() : ScrobJson(kArtJsonCap + 1) {}
    std::vector<std::string> files;

protected:
    void value(JsonTok t, const std::string& text) override
    {
        if (path_.size() == 6 && !arr_[0] && in(1, "claims") && in(2, "P18") && arr_[2] && path_[4] == "mainsnak" &&
            path_[5] == "datavalue" && key_ == "value" && t == JsonTok::String && files.size() < kArtRows)
            files.push_back(text);
    }
};

class WikiLinksJson : public ScrobJson {
public:
    explicit WikiLinksJson(const std::string& qid) : ScrobJson(kArtJsonCap + 1), qid_(qid) {}
    std::vector<std::pair<std::string, std::string>> sites;

protected:
    void value(JsonTok t, const std::string& text) override
    {
        if (path_.size() == 5 && !arr_[0] && in(1, "entities") && path_[2] == qid_ && in(3, "sitelinks") &&
            key_ == "title" && t == JsonTok::String && sites.size() < kArtRows)
            sites.emplace_back(path_[4], text);
    }

private:
    std::string qid_;
};

class WikiSummaryJson : public ScrobJson {
public:
    WikiSummaryJson() : ScrobJson(kArtJsonCap + 1) {}
    std::string source;

protected:
    void value(JsonTok t, const std::string& text) override
    {
        if (path_.size() == 2 && !arr_[0] && in(1, "originalimage") && key_ == "source" && t == JsonTok::String)
            source = text;
    }
};

std::string px_swap(const std::string& url, int64_t px)
{
    std::string out;
    for (size_t i = 0; i < url.size();) {
        size_t j = i + 1;
        while (url[i] == '/' && j < url.size() && digit(url[j]))
            j++;
        if (j > i + 1 && url.compare(j, 3, "px-") == 0) {
            out += "/" + std::to_string(px) + "px-";
            i = j + 3;
            continue;
        }
        out += url[i++];
    }
    return out;
}

std::string wiki_sized(const WikiPage& p)
{
    std::string url = !p.thumb.empty() ? p.thumb : p.url;
    if constexpr (!kArtBig) {
        int64_t tw = std::min<int64_t>(board::kBackdropW, p.w);
        if (unit_fits((int)tw, (int)(p.h * tw / p.w), board::kBackdropW, board::kBackdropH))
            return url;
        int64_t fw = std::min(board::kBackdropW, kUnitFloorW), fh = std::min(board::kBackdropH, kUnitFloorH);
        int64_t w = std::max<int64_t>(fw, (fh * p.w + p.h - 1) / p.h);
        return w < p.w ? px_swap(url, w) : !p.url.empty() ? p.url : url;
    }
    int64_t need = std::max<int64_t>(board::kBackdropW, (board::kBackdropH * p.w + p.h - 1) / p.h);
    if (std::min(need, p.w) <= board::kBackdropW)
        return url;
    if (kWikiStep < p.w)
        return px_swap(url, kWikiStep);
    return !p.url.empty() ? p.url : url;
}

class WikiChain : public ArtChain {
public:
    WikiChain(const FetchItem& it, const std::string& agent) : ArtChain(it, agent, kWikiHosts) {}

protected:
    enum class Step : uint8_t { Start, Claims, Links, Lead, Info, Done };
    void add(const std::string& f)
    {
        if (!f.empty() && files_.size() < kWikiFiles && std::find(files_.begin(), files_.end(), f) == files_.end())
            files_.push_back(f);
    }
    bool ask(FetchAsk& out) override
    {
        const std::string& q = it_.ids->qid;
        if (step_ == Step::Start) {
            langs_ = {wiki_lang(it_.ids->country)};
            if (langs_[0] != "en")
                langs_.push_back("en");
            step_ = q.empty() ? Step::Info : Step::Claims;
        }
        if (step_ == Step::Claims) {
            out = json(std::string(kWikidataBase) + "/w/api.php?action=wbgetclaims&entity=" + q +
                           "&property=P18&format=json",
                       kWikiHosts);
            return true;
        }
        if (step_ == Step::Links) {
            std::string f;
            for (const std::string& l : langs_)
                f += (f.empty() ? "" : "|") + l + "wiki";
            out = json(std::string(kWikidataBase) + "/w/api.php?action=wbgetentities&ids=" + q +
                           "&props=sitelinks&sitefilter=" + api_enc(f) + "&format=json",
                       kWikiHosts);
            return true;
        }
        if (step_ == Step::Lead && lead_ < leads_.size()) {
            std::string t = leads_[lead_].second;
            std::replace(t.begin(), t.end(), ' ', '_');
            out = json("https://" + leads_[lead_].first + ".wikipedia.org/api/rest_v1/page/summary/" + api_enc(t),
                       kWikiHosts);
            return true;
        }
        if (step_ == Step::Lead)
            step_ = Step::Info;
        if (step_ != Step::Info)
            return false;
        for (const std::string& f : it_.ids->images)
            add(f);
        if (files_.empty()) {
            step_ = Step::Done;
            return false;
        }
        titles_.clear();
        std::string all;
        for (const std::string& f : files_) {
            if (titles_.size() >= kWikiFiles)
                break;
            std::string t = "File:" + f;
            std::replace(t.begin(), t.end(), '_', ' ');
            all += (all.empty() ? "" : "|") + t;
            titles_.push_back(std::move(t));
        }
        out = json(std::string(kCommonsBase) + "/w/api.php?action=query&format=json&prop=imageinfo&iiprop=" +
                       api_enc("url|size|mime|extmetadata") + "&iiurlwidth=" + std::to_string(board::kBackdropW) +
                       "&iiextmetadatafilter=" +
                       api_enc("LicenseShortName|LicenseUrl|Artist|Attribution|AttributionRequired") +
                       "&titles=" + api_enc(all),
                   kWikiHosts);
        return true;
    }
    void miss() override
    {
        if (step_ == Step::Claims)
            step_ = Step::Links;
        else if (step_ == Step::Links)
            step_ = Step::Info;
        else if (step_ == Step::Lead)
            lead_++;
        else
            step_ = Step::Done;
    }
    FetchVerdict take(const std::string& body) override
    {
        if (step_ == Step::Claims)
            return claims(body);
        if (step_ == Step::Links)
            return links(body);
        if (step_ == Step::Lead)
            return lead(body);
        return info(body);
    }

private:
    FetchVerdict claims(const std::string& body)
    {
        step_ = Step::Links;
        WikiClaimsJson j;
        if (!parse(j, body))
            return FetchVerdict::Failed;
        for (const std::string& f : j.files)
            add(f);
        return j.files.empty() ? FetchVerdict::Empty : FetchVerdict::More;
    }
    FetchVerdict links(const std::string& body)
    {
        step_ = Step::Lead;
        lead_ = 0;
        WikiLinksJson j(it_.ids->qid);
        if (!parse(j, body))
            return FetchVerdict::Failed;
        for (const std::string& l : langs_)
            for (const auto& s : j.sites)
                if (s.first == l + "wiki") {
                    leads_.emplace_back(l, s.second);
                    break;
                }
        return leads_.empty() ? FetchVerdict::Empty : FetchVerdict::More;
    }
    FetchVerdict lead(const std::string& body)
    {
        lead_++;
        WikiSummaryJson j;
        if (!parse(j, body))
            return FetchVerdict::Failed;
        std::string f = upload_file(j.source);
        add(f);
        return f.empty() ? FetchVerdict::Empty : FetchVerdict::More;
    }
    FetchVerdict info(const std::string& body)
    {
        step_ = Step::Done;
        WikiInfoJson j;
        if (!parse(j, body))
            return FetchVerdict::Failed;
        int fw = std::min(board::kBackdropW, kUnitFloorW), fh = std::min(board::kBackdropH, kUnitFloorH);
        for (const std::string& t : titles_) {
            std::string name = t;
            for (const auto& n : j.norm)
                if (n.first == t)
                    name = n.second;
            auto p = std::find_if(j.pages.begin(), j.pages.end(), [&](const WikiPage& x) { return x.title == name; });
            if (p == j.pages.end() || !p->infos)
                continue;
            std::string url = !p->thumb.empty() ? p->thumb : p->url, lower = name;
            for (char& c : lower)
                if (c >= 'A' && c <= 'Z')
                    c = (char)(c - 'A' + 'a');
            bool skip = std::any_of(std::begin(kWikiSkip), std::end(kWikiSkip),
                                    [&lower](const char* s) { return lower.find(s) != std::string::npos; });
            if (url.empty() || p->mime != "image/jpeg" || skip || p->w < fw || p->h < fh ||
                p->w > p->h * kArtAspect || p->h > p->w * kArtAspect)
                continue;
            std::string author = wiki_text(p->attribution);
            if (author.empty())
                author = wiki_text(p->artist);
            if (author.empty())
                author = name.compare(0, 5, "File:") == 0 ? name.substr(5) : name;
            cands_.push_back({wiki_sized(*p), author, (int)p->w, (int)p->h, 0});
        }
        cand_rank(cands_, true);
        return cands_.empty() ? (j.pages.empty() ? FetchVerdict::Empty : FetchVerdict::Rejected) : FetchVerdict::More;
    }

    Step step_ = Step::Start;
    std::vector<std::string> langs_, files_, titles_;
    std::vector<std::pair<std::string, std::string>> leads_;
    size_t lead_ = 0;
};

class DeezerChain : public ArtChain {
public:
    DeezerChain(const FetchItem& it, const std::string& agent) : ArtChain(it, agent, kDeezerHosts) {}

protected:
    bool ask(FetchAsk& out) override
    {
        std::string artist = trim(it_.artist);
        if (artist.empty() || (asked_ && (!shared_ || song_ >= it_.songs.size())))
            return false;
        std::string url = asked_ ? "/search?limit=10&q=" + api_enc(artist + " " + it_.songs[song_])
                                 : "/search/artist?q=" + api_enc(artist);
        asked_ = true;
        out = json(std::string(kDeezerBase) + url, kDeezerHosts);
        return true;
    }
    void miss() override
    {
        if (shared_)
            next_song();
    }
    FetchVerdict take(const std::string& body) override { return shared_ ? take_song(body) : take_artist(body); }
    std::vector<std::string> deny() const override { return kDeezerDeny; }

private:
    void add(const std::string& url)
    {
        if (deezer_real(url, "artist"))
            cands_.push_back({url});
    }
    void next_song()
    {
        if (++song_ < it_.songs.size())
            return;
        shared_ = false;
        song_ = it_.songs.size();
        if (it_.check)
            return;
        for (const std::string& u : same_)
            add(u);
        cand_rank(cands_, false);
    }
    FetchVerdict take_artist(const std::string& body)
    {
        RowsJson j("data", {"name", "nb_fan", "picture_xl"});
        if (!parse(j, body) || j.error)
            return FetchVerdict::Failed;
        if (j.rows.empty())
            return FetchVerdict::Empty;
        std::string want = names_fold(it_.artist), bare = trim(it_.artist), key = lyric_artist_key(it_.artist);
        std::vector<const JsonRow*> hits;
        bool near = false;
        for (const JsonRow& r : j.rows) {
            if (names_fold(r[0]) == want)
                hits.push_back(&r);
            near = near || (!key.empty() && lyric_artist_key(r[0]) == key);
        }
        auto fans = [](const JsonRow* r) { return (*r)[1].empty() ? 0 : jnum((*r)[1]).l; };
        std::stable_sort(hits.begin(), hits.end(), [&](const JsonRow* a, const JsonRow* b) {
            bool ea = trim((*a)[0]) == bare, eb = trim((*b)[0]) == bare;
            return ea != eb ? ea : fans(a) > fans(b);
        });
        for (const JsonRow* r : hits)
            same_.push_back((*r)[2]);
        shared_ = !it_.songs.empty() && (hits.size() > 1 || (hits.empty() && near));
        if (shared_)
            return FetchVerdict::More;
        if (it_.check)
            return FetchVerdict::Rejected;
        for (const std::string& u : same_)
            add(u);
        cand_rank(cands_, false);
        return cands_.empty() ? FetchVerdict::Rejected : FetchVerdict::More;
    }
    FetchVerdict take_song(const std::string& body)
    {
        RowsJson j("data", {"title", "artist.name", "artist.picture_xl", "artist.id"});
        if (!parse(j, body) || j.error)
            return FetchVerdict::Failed;
        const JsonRow* one = nullptr;
        bool many = false;
        for (const JsonRow& r : j.rows)
            if (song_match(it_, it_.songs[song_], r[1], r[0])) {
                many = many || (one && (*one)[3] != r[3]);
                one = &r;
            }
        if (one && !many) {
            shared_ = false;
            song_ = it_.songs.size();
            add((*one)[2]);
            return cands_.empty() ? FetchVerdict::Rejected : FetchVerdict::More;
        }
        next_song();
        return shared_ || !cands_.empty() ? FetchVerdict::More : FetchVerdict::Rejected;
    }

    bool asked_ = false, shared_ = false;
    size_t song_ = 0;
    std::vector<std::string> same_;
};

bool cover_artist(const std::string& a, const std::string& want)
{
    std::string k = lyric_artist_key(want);
    return k.empty() ? names_fold(a) == names_fold(want) : lyric_artist_key(a) == k;
}

bool edition_tail(const std::string& s, size_t from, size_t to)
{
    std::string w;
    for (size_t i = from; i <= to; i++) {
        char c = i < to ? s[i] : ' ';
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        if (c >= 'a' && c <= 'z') {
            w += c;
            continue;
        }
        if (std::any_of(std::begin(kEditionWords), std::end(kEditionWords), [&w](const char* x) { return w == x; }))
            return true;
        w.clear();
    }
    return false;
}

std::string cover_title(const std::string& title, const std::string& artist)
{
    std::string t = trim(title);
    size_t end = t.size();
    while (end > 0 && (t[end - 1] == ')' || t[end - 1] == ']')) {
        char shut = t[end - 1], start = shut == ')' ? '(' : '[';
        size_t at = std::string::npos, depth = 0;
        for (size_t i = end; i-- > 0;) {
            if (t[i] == shut) {
                depth++;
            } else if (t[i] == start && --depth == 0) {
                at = i;
                break;
            }
        }
        if (at == std::string::npos || !edition_tail(t, at + 1, end - 1))
            break;
        size_t head = at;
        while (head > 0 && (unsigned char)t[head - 1] <= ' ')
            head--;
        if (!head)
            break;
        end = head;
    }
    return lyric_fold(lyric_clean(t.substr(0, end), artist).title);
}

bool cover_match(const FetchItem& it, const std::string& artist, const std::string& title, int64_t count)
{
    std::string want = cover_title(it.album, it.artist);
    if (want.empty() || !cover_artist(artist, it.artist) || cover_title(title, artist) != want)
        return false;
    if (count <= 0)
        return true;
    int64_t d = count - (int64_t)it.count;
    return d <= kCoverNear && -d <= kCoverNear;
}

std::string deezer_term(std::string s)
{
    s.erase(std::remove(s.begin(), s.end(), '"'), s.end());
    return trim(s);
}

class DeezerCoverChain : public ArtChain {
public:
    DeezerCoverChain(const FetchItem& it, const std::string& agent) : ArtChain(it, agent, kDeezerHosts) {}

protected:
    bool ask(FetchAsk& out) override
    {
        std::string artist = deezer_term(it_.artist), album = deezer_term(it_.album);
        if (asked_ || album.empty() || artist.empty())
            return false;
        asked_ = true;
        out = json(std::string(kDeezerBase) + "/search/album?q=" +
                       api_enc("artist:\"" + artist + "\" album:\"" + album + "\""),
                   kDeezerHosts);
        return true;
    }
    void miss() override {}
    FetchVerdict take(const std::string& body) override
    {
        RowsJson j("data", {"title", "nb_tracks", "artist.name", kArtBig ? "cover_xl" : "cover_big"});
        if (!parse(j, body) || j.error)
            return FetchVerdict::Failed;
        if (j.rows.empty())
            return FetchVerdict::Empty;
        for (const JsonRow& r : j.rows)
            if (cover_match(it_, r[2], r[0], r[1].empty() ? 0 : jnum(r[1]).l)) {
                if (deezer_real(r[3], "cover"))
                    cands_.push_back({r[3]});
                break;
            }
        return cands_.empty() ? FetchVerdict::Rejected : FetchVerdict::More;
    }

private:
    bool asked_ = false;
};

struct MbCredit {
    std::string name, join;
};

struct MbGroup {
    std::string id, title;
    std::vector<MbCredit> credits;
};

class MbGroupJson : public ScrobJson {
public:
    MbGroupJson() : ScrobJson(kArtJsonCap + 1) {}
    std::vector<MbGroup> groups;

protected:
    bool in_group() const { return path_.size() >= 3 && !arr_[0] && in(1, "release-groups") && arr_[1] && !arr_[2]; }
    bool in_credit() const
    {
        return path_.size() == 5 && in_group() && path_[3] == "artist-credit" && arr_[3] && !arr_[4] && !groups.empty();
    }
    void open() override
    {
        if (path_.size() == 3 && in_group()) {
            take_ = groups.size() < kArtRows;
            if (take_)
                groups.emplace_back();
        } else if (in_credit()) {
            credit_ = take_ && groups.back().credits.size() < kArtRows;
            if (credit_)
                groups.back().credits.emplace_back();
        }
    }
    void value(JsonTok t, const std::string& text) override
    {
        if (t != JsonTok::String || !in_group() || groups.empty() || !take_)
            return;
        MbGroup& g = groups.back();
        if (path_.size() == 3 && key_ == "id")
            g.id = text;
        else if (path_.size() == 3 && key_ == "title")
            g.title = text;
        else if (in_credit() && credit_ && !g.credits.empty() && key_ == "name")
            g.credits.back().name = text;
        else if (in_credit() && credit_ && !g.credits.empty() && key_ == "joinphrase")
            g.credits.back().join = text;
    }

private:
    bool take_ = false, credit_ = false;
};

class MbCoverChain : public ArtChain {
public:
    MbCoverChain(const FetchItem& it, const std::string& agent) : ArtChain(it, agent, kCaaHosts) {}

protected:
    bool ask(FetchAsk& out) override
    {
        if (asked_ || trim(it_.album).empty() || trim(it_.artist).empty())
            return false;
        asked_ = true;
        std::string q =
            "releasegroup:\"" + lucene(trim(it_.album)) + "\" AND artist:\"" + lucene(trim(it_.artist)) + "\"";
        out = json(std::string(kMbBase) + "/release-group/?query=" + api_enc(q) + "&fmt=json&limit=10", kMbHosts);
        return true;
    }
    void miss() override {}
    FetchVerdict take(const std::string& body) override
    {
        MbGroupJson j;
        if (!parse(j, body))
            return FetchVerdict::Failed;
        if (j.groups.empty())
            return FetchVerdict::Empty;
        for (const MbGroup& g : j.groups) {
            std::string credit;
            for (const MbCredit& c : g.credits)
                credit += c.name + c.join;
            if (!cover_match(it_, credit, g.title, 0))
                continue;
            it_.ids->group = mbid_of(g.id);
            if (!it_.ids->group.empty())
                cands_.push_back({std::string(kCaaBase) + "/release-group/" + it_.ids->group +
                                  (kArtBig ? "/front-1200" : "/front-500")});
            break;
        }
        return cands_.empty() ? FetchVerdict::Rejected : FetchVerdict::More;
    }

private:
    bool asked_ = false;
};

class TadbCoverChain : public ArtChain {
public:
    TadbCoverChain(const FetchItem& it, const std::string& agent) : ArtChain(it, agent, kTadbHosts) {}

protected:
    bool ask(FetchAsk& out) override
    {
        if (asked_ || trim(it_.album).empty() || trim(it_.artist).empty())
            return false;
        asked_ = true;
        out = json(std::string(kTadbBase) + "/searchalbum.php?s=" + api_enc(trim(it_.artist)) +
                       "&a=" + api_enc(trim(it_.album)),
                   kTadbHosts);
        return true;
    }
    void miss() override {}
    FetchVerdict take(const std::string& body) override
    {
        RowsJson j("album", {"strAlbum", "strArtist", "strAlbumThumb"});
        if (!parse(j, body))
            return FetchVerdict::Failed;
        if (j.rows.empty())
            return FetchVerdict::Empty;
        for (const JsonRow& r : j.rows)
            if (cover_match(it_, r[1], r[0], 0)) {
                if (http_url(r[2]))
                    cands_.push_back({r[2]});
                break;
            }
        return cands_.empty() ? FetchVerdict::Rejected : FetchVerdict::More;
    }

private:
    bool asked_ = false;
};

class DiscogsMasterJson : public ScrobJson {
public:
    DiscogsMasterJson() : ScrobJson(kArtJsonCap + 1) {}
    std::string title, artist;
    int64_t tracks = 0;
    std::vector<std::pair<std::string, bool>> images;

protected:
    bool in_list(const char* list) const { return path_.size() == 3 && !arr_[0] && in(1, list) && arr_[1] && !arr_[2]; }
    void open() override
    {
        if (in_list("tracklist")) {
            track_ = true;
        } else if (in_list("images")) {
            take_ = images.size() < kArtRows;
            if (take_)
                images.emplace_back();
        } else if (in_list("artists")) {
            artists_++;
        }
    }
    void close() override
    {
        if (in_list("tracklist") && track_)
            tracks++;
    }
    void value(JsonTok t, const std::string& text) override
    {
        if (t != JsonTok::String)
            return;
        if (path_.size() == 1 && !arr_[0] && key_ == "title")
            title = text;
        else if (in_list("artists") && artists_ == 1 && key_ == "name")
            artist = text;
        else if (in_list("tracklist") && key_ == "type_")
            track_ = text == "track";
        else if (in_list("images") && take_ && !images.empty() && key_ == "uri")
            images.back().first = text;
        else if (in_list("images") && take_ && !images.empty() && key_ == "type")
            images.back().second = text == "primary";
    }

private:
    bool track_ = false, take_ = false;
    int artists_ = 0;
};

std::string discogs_name(const std::string& s)
{
    size_t n = s.size();
    if (n < 4 || s[n - 1] != ')')
        return s;
    size_t i = n - 1;
    while (i > 0 && digit(s[i - 1]))
        i--;
    if (i == n - 1 || i < 2 || s[i - 1] != '(' || s[i - 2] != ' ')
        return s;
    return s.substr(0, i - 2);
}

class DiscogsCoverChain : public ArtChain {
public:
    DiscogsCoverChain(const FetchItem& it, const std::string& agent) : ArtChain(it, agent, kDiscogsHosts) {}

protected:
    enum class Step : uint8_t { Rels, Master, Done };
    bool ask(FetchAsk& out) override
    {
        if (step_ == Step::Rels && !it_.ids->group.empty()) {
            out = json(std::string(kMbBase) + "/release-group/" + it_.ids->group + "?inc=url-rels&fmt=json", kMbHosts);
            return true;
        }
        if (step_ == Step::Master && !master_.empty()) {
            out = json(std::string(kDiscogsBase) + "/masters/" + master_, kDiscogsHosts);
            return true;
        }
        step_ = Step::Done;
        return false;
    }
    void miss() override { step_ = Step::Done; }
    FetchVerdict take(const std::string& body) override
    {
        if (step_ == Step::Rels) {
            step_ = Step::Done;
            MbRelJson j;
            if (!parse(j, body))
                return FetchVerdict::Failed;
            for (const MbRel& r : j.rels)
                if (!r.ended && r.type == "discogs" && master_.empty())
                    master_ = id_after(r.url, "/master/");
            if (master_.empty())
                return FetchVerdict::Empty;
            step_ = Step::Master;
            return FetchVerdict::More;
        }
        step_ = Step::Done;
        DiscogsMasterJson j;
        if (!parse(j, body))
            return FetchVerdict::Failed;
        if (!cover_match(it_, discogs_name(j.artist), j.title, j.tracks))
            return FetchVerdict::Rejected;
        for (bool primary : {true, false}) {
            auto i = std::find_if(j.images.begin(), j.images.end(), [primary](const std::pair<std::string, bool>& x) {
                return http_url(x.first) && (x.second || !primary);
            });
            if (i != j.images.end()) {
                cands_.push_back({i->first});
                break;
            }
        }
        return cands_.empty() ? FetchVerdict::Empty : FetchVerdict::More;
    }

private:
    Step step_ = Step::Rels;
    std::string master_;
};

template <class C> std::shared_ptr<FetchChain> make_chain(const FetchItem& it, const std::string& agent)
{
    return std::make_shared<C>(it, agent);
}

class ImageSource : public FetchSource {
public:
    using Make = std::shared_ptr<FetchChain> (*)(const FetchItem&, const std::string&);
    ImageSource(FetchSrc s, FetchKind k, Make m, std::string agent)
        : src_(s), kind_(k), make_(m), agent_(std::move(agent))
    {
    }
    FetchSrc src() const override { return src_; }
    FetchKind kind() const override { return kind_; }
    int64_t gap_ms(const std::string& gate) const override
    {
        for (const ArtGap& g : kArtGaps)
            if (gate == g.gate)
                return g.ms;
        return FetchSource::gap_ms(gate);
    }
    std::string gate(const std::string& host) const override { return art_gate(host); }
    FetchSrc owner(const std::string& gate) const override
    {
        for (const ArtGap& g : kArtGaps)
            if (gate == g.gate)
                return g.own;
        return FetchSrc::None;
    }
    std::shared_ptr<FetchChain> chain(const FetchItem& item) override
    {
        return item.ids && item.kind == kind_ ? make_(item, agent_) : nullptr;
    }

private:
    FetchSrc src_;
    FetchKind kind_;
    Make make_;
    std::string agent_;
};

}

std::vector<std::unique_ptr<FetchSource>> fetch_art(const std::string& version)
{
    std::string agent = "funeOS/" + version + " (" + kArtMail + ")";
    std::vector<std::unique_ptr<FetchSource>> out;
    auto add = [&](FetchSrc s, FetchKind k, ImageSource::Make m) {
        out.push_back(std::make_unique<ImageSource>(s, k, m, agent));
    };
    add(FetchSrc::Musicbrainz, FetchKind::Artist, make_chain<MbArtistChain>);
    add(FetchSrc::Theaudiodb, FetchKind::Artist, make_chain<TadbChain>);
    add(FetchSrc::Discogs, FetchKind::Artist, make_chain<DiscogsChain>);
    add(FetchSrc::Wikimedia, FetchKind::Artist, make_chain<WikiChain>);
    add(FetchSrc::Deezer, FetchKind::Artist, make_chain<DeezerChain>);
    add(FetchSrc::Deezer, FetchKind::Cover, make_chain<DeezerCoverChain>);
    add(FetchSrc::Musicbrainz, FetchKind::Cover, make_chain<MbCoverChain>);
    add(FetchSrc::Theaudiodb, FetchKind::Cover, make_chain<TadbCoverChain>);
    add(FetchSrc::Discogs, FetchKind::Cover, make_chain<DiscogsCoverChain>);
    return out;
}

}
