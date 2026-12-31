#include "tagfind.h"

#include <algorithm>
#include <cstdlib>

#include "../core/log.h"
#include "../lib/util.h"
#include "../net/api.h"
#include "../net/fetchnames.h"
#include "../net/scrob.h"
#include "fetch.h"
#include "fetchart.h"

namespace fd {

namespace {

constexpr uint64_t kTagFindCap = 1024 * 1024;
constexpr uint64_t kTagFindParse = 128 * 1024;
constexpr size_t kTagFindText = 1024, kTagFindRead = 25, kTagFindHits = 10, kTagFindSongs = 500;
constexpr int64_t kTagFindNearMs = 8000, kTagFindNumMax = 9999;
constexpr int kStatusBusy = 503;

std::string tag_text(const std::string& s)
{
    if (s.size() > kTagFindText)
        return std::string();
    std::string t = trim(text_plain(s));
    return t.size() > kTagFindText ? std::string() : t;
}

int64_t tag_num(JsonTok t, const std::string& s) { return t == JsonTok::Number ? std::max<int64_t>(jnum(s).l, 0) : 0; }

int tag_count(JsonTok t, const std::string& s) { return (int)std::min(tag_num(t, s), kTagFindNumMax); }

std::string tag_count_text(int n) { return n > 0 ? std::to_string(n) : std::string(); }

struct TagCredit {
    std::string all, name, artist;
    bool over = false;

    void open()
    {
        name.clear();
        artist.clear();
    }
    void close()
    {
        const std::string& s = name.empty() ? artist : name;
        if (s.empty() || over)
            return;
        over = all.size() + 2 + s.size() > kTagFindText;
        if (over)
            all.clear();
        else
            all += (all.empty() ? "" : "; ") + s;
    }
};

class TagAnswer : public NetSink, public ScrobJson {
public:
    TagAnswer() : ScrobJson(kTagFindCap + 1) {}
    void put(const uint8_t* p, size_t n) override { feed(p, n); }
    virtual std::vector<TagHit> hits() { return {}; }
    virtual std::vector<TagSong> songs() { return {}; }

protected:
    bool row(size_t depth, const char* list) const
    {
        return path_.size() >= depth + 2 && !arr_[depth - 1] && path_[depth] == list && arr_[depth] && !arr_[depth + 1];
    }
    bool at_row(size_t depth, const char* list) const { return path_.size() == depth + 2 && row(depth, list); }
    bool at_artist(size_t depth) const
    {
        return path_.size() == depth + 3 && row(depth, "artist-credit") && path_[depth + 2] == "artist" &&
               !arr_[depth + 2];
    }
    void credit(size_t depth, JsonTok t, const std::string& text, TagCredit& c) const
    {
        if (t != JsonTok::String || key_ != "name")
            return;
        if (at_row(depth, "artist-credit"))
            c.name = tag_text(text);
        else if (at_artist(depth))
            c.artist = tag_text(text);
    }
};

struct TagRelease {
    std::string album, date;
    TagCredit credit;
    bool same = false, official = false, plain = false, second = false, has_offset = false;
    int count = 0, mediums = 0, position = 0, tracks = 0, offset = 0, songs = 0;
    int64_t ms = 0;

    bool better(const TagRelease& o) const
    {
        if (same != o.same)
            return same;
        if (official != o.official)
            return official;
        if ((plain && !second) != (o.plain && !o.second))
            return plain && !second;
        if (date.empty() != o.date.empty())
            return !date.empty();
        return date < o.date;
    }
};

class TagSongAnswer : public TagAnswer {
public:
    explicit TagSongAnswer(const TagQuery& q) : ms_(q.ms), album_(lyric_artist_key(q.album_title)) {}
    std::vector<TagHit> hits() override
    {
        auto off = [this](const TagHit& h) {
            return ms_ <= 0 ? 0 : h.ms <= 0 ? INT64_MAX : std::abs((long long)(h.ms - ms_));
        };
        std::stable_sort(rows_.begin(), rows_.end(), [&](const TagHit& a, const TagHit& b) { return off(a) < off(b); });
        std::vector<TagHit> out;
        for (TagHit& h : rows_) {
            bool had = std::any_of(out.begin(), out.end(), [&](const TagHit& o) {
                return o.title == h.title && o.artist == h.artist && o.album == h.album;
            });
            if (!had && out.size() < kTagFindHits)
                out.push_back(std::move(h));
        }
        return out;
    }

protected:
    bool in_song() const { return rows_.size() < kTagFindRead && row(1, "recordings"); }
    bool in_release() const { return in_song() && row(3, "releases"); }
    void open() override
    {
        if (!in_song())
            return;
        if (path_.size() == 3) {
            song_ = TagHit();
            credit_ = TagCredit();
            best_ = TagRelease();
            has_best_ = false;
        } else if (at_row(3, "artist-credit")) {
            credit_.open();
        } else if (at_row(3, "releases")) {
            rel_ = TagRelease();
        } else if (in_release() && at_row(5, "artist-credit")) {
            rel_.credit.open();
        } else if (in_release() && at_row(5, "media")) {
            rel_.mediums++;
        } else if (in_release() && row(5, "media") && at_row(7, "track")) {
            rel_.songs++;
        }
    }
    void close() override
    {
        if (!in_song())
            return;
        if (path_.size() == 3)
            keep();
        else if (at_row(3, "artist-credit"))
            credit_.close();
        else if (in_release() && at_row(5, "artist-credit"))
            rel_.credit.close();
        else if (at_row(3, "releases") && !rel_.album.empty() && (!has_best_ || rel_.better(best_))) {
            best_ = std::move(rel_);
            has_best_ = true;
        }
    }
    void value(JsonTok t, const std::string& text) override
    {
        if (!in_song())
            return;
        bool str = t == JsonTok::String;
        if (path_.size() == 3) {
            if (key_ == "title" && str)
                song_.title = tag_text(text);
            else if (key_ == "first-release-date" && str)
                song_.date = tag_text(text);
            else if (key_ == "length")
                song_.ms = tag_num(t, text);
            return;
        }
        credit(3, t, text, credit_);
        if (!in_release())
            return;
        credit(5, t, text, rel_.credit);
        size_t n = path_.size();
        if (n == 5) {
            if (key_ == "title" && str) {
                rel_.album = tag_text(text);
                rel_.same = !album_.empty() && lyric_artist_key(rel_.album) == album_;
            } else if (key_ == "date" && str) {
                rel_.date = tag_text(text);
            } else if (key_ == "status" && str) {
                rel_.official = text == "Official";
            } else if (key_ == "track-count") {
                rel_.count = tag_count(t, text);
            }
        } else if (path_[5] == "release-group" && !arr_[5]) {
            if (n == 6 && key_ == "primary-type" && str)
                rel_.plain = text == "Album";
            else if (n == 7 && path_[6] == "secondary-types" && str)
                rel_.second = true;
        } else if (at_row(5, "media") && rel_.mediums == 1) {
            if (key_ == "position") {
                rel_.position = tag_count(t, text);
            } else if (key_ == "track-count") {
                rel_.tracks = tag_count(t, text);
            } else if (key_ == "track-offset" && t == JsonTok::Number) {
                rel_.offset = tag_count(t, text);
                rel_.has_offset = true;
            }
        } else if (row(5, "media") && at_row(7, "track") && rel_.songs == 1 && key_ == "length") {
            rel_.ms = tag_num(t, text);
        }
    }

private:
    void keep()
    {
        if (song_.title.empty())
            return;
        TagHit h = std::move(song_);
        h.artist = credit_.all;
        if (has_best_) {
            h.album = best_.album;
            h.album_artist = best_.credit.all.empty() && !best_.credit.over ? h.artist : best_.credit.all;
            if (!best_.date.empty())
                h.date = best_.date;
            h.track = best_.has_offset ? std::to_string(best_.offset + 1) : std::string();
            h.tracks = tag_count_text(best_.tracks);
            h.disc = tag_count_text(best_.position);
            h.discs = best_.tracks > 0 && best_.tracks == best_.count ? "1" : "";
            if (h.ms <= 0)
                h.ms = best_.ms;
        }
        rows_.push_back(std::move(h));
    }

    int64_t ms_;
    std::string album_;
    std::vector<TagHit> rows_;
    TagHit song_;
    TagCredit credit_;
    TagRelease rel_, best_;
    bool has_best_ = false;
};

class TagAlbumAnswer : public TagAnswer {
public:
    explicit TagAlbumAnswer(const TagQuery& q) : songs_(q.songs) {}
    std::vector<TagHit> hits() override
    {
        auto rank = [this](const Row& r) { return (songs_ && r.h.songs != songs_ ? 2 : 0) + (r.official ? 0 : 1); };
        std::stable_sort(rows_.begin(), rows_.end(), [&](const Row& a, const Row& b) { return rank(a) < rank(b); });
        std::vector<TagHit> out;
        for (Row& r : rows_) {
            bool had = std::any_of(out.begin(), out.end(), [&](const TagHit& o) {
                return o.album == r.h.album && o.album_artist == r.h.album_artist && o.songs == r.h.songs &&
                       o.date.compare(0, 4, r.h.date, 0, 4) == 0;
            });
            if (!had && out.size() < kTagFindHits)
                out.push_back(std::move(r.h));
        }
        return out;
    }

protected:
    bool in_release() const { return rows_.size() < kTagFindRead && row(1, "releases"); }
    void open() override
    {
        if (!in_release())
            return;
        if (path_.size() == 3) {
            row_ = Row();
            credit_ = TagCredit();
            mediums_ = tracks_ = 0;
        } else if (at_row(3, "artist-credit")) {
            credit_.open();
        } else if (at_row(3, "media")) {
            mediums_++;
        }
    }
    void close() override
    {
        if (!in_release())
            return;
        if (at_row(3, "artist-credit"))
            credit_.close();
        if (path_.size() != 3 || row_.h.album.empty())
            return;
        row_.h.album_artist = credit_.all;
        row_.h.discs = tag_count_text(mediums_);
        if (mediums_ == 1)
            row_.h.tracks = tag_count_text(tracks_);
        rows_.push_back(std::move(row_));
    }
    void value(JsonTok t, const std::string& text) override
    {
        if (!in_release())
            return;
        bool str = t == JsonTok::String;
        credit(3, t, text, credit_);
        if (at_row(3, "media") && key_ == "track-count")
            tracks_ = tag_count(t, text);
        if (path_.size() != 3)
            return;
        if (key_ == "id" && str)
            row_.h.key = mbid_of(text);
        else if (key_ == "title" && str)
            row_.h.album = tag_text(text);
        else if (key_ == "date" && str)
            row_.h.date = tag_text(text);
        else if (key_ == "status" && str)
            row_.official = text == "Official";
        else if (key_ == "track-count")
            row_.h.songs = (uint32_t)tag_count(t, text);
    }

private:
    struct Row {
        TagHit h;
        bool official = false;
    };

    uint32_t songs_;
    std::vector<Row> rows_;
    Row row_;
    TagCredit credit_;
    int mediums_ = 0, tracks_ = 0;
};

class TagListAnswer : public TagAnswer {
public:
    std::vector<TagSong> songs() override
    {
        settle();
        return std::move(songs_);
    }

protected:
    bool in_song() const { return row(1, "media") && row(3, "tracks") && songs_.size() < kTagFindSongs; }
    void open() override
    {
        if (at_row(1, "media")) {
            disc_ = 0;
            mediums_++;
        } else if (in_song() && path_.size() == 5) {
            song_ = TagSong();
            credit_ = TagCredit();
        } else if (in_song() && at_row(5, "artist-credit")) {
            credit_.open();
        }
    }
    void close() override
    {
        if (at_row(1, "media")) {
            settle();
        } else if (in_song() && at_row(5, "artist-credit")) {
            credit_.close();
        } else if (in_song() && path_.size() == 5) {
            song_.artist = credit_.all;
            songs_.push_back(std::move(song_));
        }
    }
    void value(JsonTok t, const std::string& text) override
    {
        if (at_row(1, "media") && key_ == "position")
            disc_ = tag_count(t, text);
        if (!in_song())
            return;
        credit(5, t, text, credit_);
        if (path_.size() != 5)
            return;
        if (key_ == "position")
            song_.track = tag_count(t, text);
        else if (key_ == "title" && t == JsonTok::String)
            song_.title = tag_text(text);
        else if (key_ == "length")
            song_.ms = tag_num(t, text);
    }

private:
    void settle()
    {
        for (; from_ < songs_.size(); from_++)
            songs_[from_].disc = disc_ > 0 ? disc_ : mediums_;
    }

    std::vector<TagSong> songs_;
    TagSong song_;
    TagCredit credit_;
    size_t from_ = 0;
    int disc_ = 0, mediums_ = 0;
};

std::string tag_term(const std::string& s, bool loose)
{
    if (!loose)
        return "\"" + lucene(s) + "\"";
    std::string t = s;
    for (char& c : t)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return "(" + lucene(t) + ")";
}

std::string tag_search_url(const TagQuery& q, bool loose)
{
    std::string artist = trim(q.artist.substr(0, q.artist.find(';'))), album = trim(q.album_title), s;
    if (q.album) {
        s = "+release:" + tag_term(album, loose);
    } else {
        std::string title = trim(lyric_clean(q.title, q.artist).title);
        s = "+recording:" + tag_term(title.empty() ? trim(q.title) : title, loose);
    }
    if (!artist.empty())
        s += " +artist:" + tag_term(artist, false);
    if (q.album && q.songs)
        s += " tracks:" + std::to_string(q.songs);
    if (!q.album && !album.empty())
        s += " release:" + tag_term(album, false);
    if (!q.album && q.ms > 0)
        s += " dur:[" + std::to_string(std::max<int64_t>(q.ms - kTagFindNearMs, 0)) + " TO " +
             std::to_string(q.ms + kTagFindNearMs) + "]";
    return std::string(kMbBase) + (q.album ? "/release/?query=" : "/recording/?query=") + api_enc(s) +
           "&fmt=json&limit=15";
}

}

uint64_t TagFind::add(Ask a, bool empty)
{
    a.id = ++ids_;
    uint64_t id = a.id;
    kick_ = true;
    if (empty || asks_.size() > kTagFindWait) {
        end(a, empty ? TagFound::Nothing : TagFound::Failed);
        return id;
    }
    if (asks_.empty())
        net_.begin();
    asks_.push_back(std::move(a));
    return id;
}

uint64_t TagFind::search(const TagQuery& q, TagHitsFn done)
{
    Ask a;
    a.q = q;
    a.hits = std::move(done);
    return add(std::move(a), trim(q.album ? q.album_title : q.title).empty());
}

uint64_t TagFind::songs(const std::string& key, TagSongsFn done)
{
    Ask a;
    a.key = mbid_of(key);
    a.songs = std::move(done);
    bool empty = a.key.empty();
    return add(std::move(a), empty);
}

void TagFind::end(Ask& a, TagFound s, std::vector<TagHit> hits, std::vector<TagSong> songs)
{
    if (a.songs)
        ended_.emplace_back(a.id, [f = std::move(a.songs), s, songs = std::move(songs)] { f(s, songs); });
    else
        ended_.emplace_back(a.id, [f = std::move(a.hits), s, hits = std::move(hits)] { f(s, hits); });
}

void TagFind::remove(size_t i)
{
    asks_.erase(asks_.begin() + (long)i);
    kick_ = true;
    if (i)
        return;
    net_.begin();
    if (!asks_.empty())
        return;
    busy_from_ = -1;
    net_.keep(false);
}

void TagFind::finish(TagFound s, std::vector<TagHit> hits, std::vector<TagSong> songs)
{
    if (s != TagFound::Failed)
        busy_from_ = -1;
    end(asks_.front(), s, std::move(hits), std::move(songs));
    remove(0);
}

void TagFind::cancel(uint64_t id)
{
    ended_.erase(std::remove_if(ended_.begin(), ended_.end(), [id](const auto& e) { return e.first == id; }),
                 ended_.end());
    for (size_t i = 0; i < asks_.size(); i++)
        if (asks_[i].id == id) {
            remove(i);
            return;
        }
}

void TagFind::show(TagFound s, std::vector<TagHit> hits)
{
    view_.state = s;
    view_.hits = std::move(hits);
    view_.seq++;
    kick_ = true;
}

void TagFind::app_search(const TagQuery& q)
{
    cancel(app_id_);
    show(TagFound::Loading, {});
    Ask a;
    a.screen = true;
    a.q = q;
    a.hits = [this](TagFound s, std::vector<TagHit> hits) {
        app_id_ = 0;
        show(s, std::move(hits));
    };
    app_id_ = add(std::move(a), trim(q.album ? q.album_title : q.title).empty());
}

void TagFind::app_stop()
{
    if (view_.state == TagFound::Off)
        return;
    cancel(app_id_);
    app_id_ = 0;
    show(TagFound::Off, {});
}

bool TagFind::busy(const NetDone& d, int64_t now)
{
    if (d.result != NetResult::Ok || d.resp.status != kStatusBusy)
        return false;
    if (busy_from_ < 0)
        busy_from_ = now;
    again_at_ =
        std::max(now + std::max(api_wait_s(d.resp, false) * 1000, kFetchGapMs), sent_at_ + kTagFindGapMs);
    if (used_)
        used_(std::min(again_at_, now + kTagFindHoldMs));
    Ask& a = asks_.front();
    a.busy = true;
    return a.asked < kTagFindAsks && again_at_ - busy_from_ <= kTagFindBusyMs;
}

void TagFind::got(int64_t now, const NetDone& d, NetSink& sink)
{
    TagAnswer& r = static_cast<TagAnswer&>(sink);
    Ask& a = asks_.front();
    if (busy(d, now))
        return;
    if (d.result == NetResult::NoNetwork || d.result == NetResult::Cancelled) {
        finish(TagFound::NoNetwork);
        return;
    }
    if (d.result == NetResult::Ok && d.resp.status == kStatusNotFound) {
        finish(TagFound::Nothing);
        return;
    }
    if (!d.over_cap)
        r.end();
    if ((d.result != NetResult::Ok && !d.over_cap) || !status_ok(d.resp.status) || (r.bad() && !d.over_cap)) {
        finish(TagFound::Failed);
        return;
    }
    std::vector<TagHit> hits = r.hits();
    std::vector<TagSong> songs = r.songs();
    size_t n = hits.size() + songs.size();
    log_info("funeos: tag lookup found %zu\n", n);
    if (n) {
        finish(TagFound::Found, std::move(hits), std::move(songs));
    } else if (d.over_cap) {
        finish(TagFound::Failed);
    } else if (a.songs || a.loose) {
        finish(TagFound::Nothing);
    } else {
        a.loose = true;
        kick_ = true;
    }
}

void TagFind::step(int64_t now, const HandFacts& f)
{
    if (asks_.empty())
        return;
    switch (net_.ready(now, f)) {
    case HandNet::Go::Ready:
        break;
    case HandNet::Go::Late:
        finish(asks_.front().busy || (free_at_ && now < free_at_()) ? TagFound::Failed : TagFound::NoNetwork);
        return;
    case HandNet::Go::NoLink:
        finish(TagFound::NoNetwork);
        return;
    default:
        return;
    }
    Ask& a = asks_.front();
    if (again_at_ - now > kTagFindBusyMs || (a.asked && busy_from_ >= 0 && now - busy_from_ > kTagFindBusyMs)) {
        finish(TagFound::Failed);
        return;
    }
    if (now < again_at_ || (sent_at_ >= 0 && now - sent_at_ < kTagFindGapMs) || (free_at_ && now < free_at_()))
        return;
    HttpRequest r;
    std::shared_ptr<TagAnswer> sink;
    if (a.songs) {
        r.url = std::string(kMbBase) + "/release/" + a.key + "?inc=recordings+artist-credits&fmt=json";
        sink = std::make_shared<TagListAnswer>();
    } else {
        r.url = tag_search_url(a.q, a.loose);
        if (a.q.album)
            sink = std::make_shared<TagAlbumAnswer>(a.q);
        else
            sink = std::make_shared<TagSongAnswer>(a.q);
    }
    r.headers.emplace_back("User-Agent", scrob_agent(version_));
    r.body_cap = kTagFindCap;
    r.hosts = {kMbHost};
    switch (net_.send(now, std::move(r), std::move(sink), kTagFindParse)) {
    case HandNet::Go::Ready:
        sent_at_ = now;
        a.asked++;
        if (used_)
            used_(now + kTagFindGapMs);
        return;
    case HandNet::Go::NoRoom:
        finish(TagFound::Failed);
        return;
    default:
        return;
    }
}

void TagFind::tick(int64_t now, const HandFacts& f)
{
    kick_ = false;
    NetDone d;
    std::shared_ptr<NetSink> sink;
    while (net_.take(now, d, sink))
        got(now, d, *sink);
    net_.seen(now, f);
    bool off = net_.off(f);
    for (size_t i = 0; i < asks_.size();) {
        bool dark = asks_[i].screen && !f.screen_on;
        if (!off && !dark) {
            i++;
            continue;
        }
        end(asks_[i], dark ? TagFound::Off : TagFound::NoNetwork);
        remove(i);
    }
    step(now, f);
    while (!ended_.empty()) {
        std::function<void()> tell = std::move(ended_.front().second);
        ended_.pop_front();
        tell();
    }
}

int64_t TagFind::due(int64_t now) const
{
    if (!ended_.empty())
        return now;
    return asks_.empty() ? -1 : now + kFetchPollMs / 4;
}

}
