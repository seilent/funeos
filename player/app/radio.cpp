#include "radio.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sys/eventfd.h>
#include <unistd.h>
#include <utility>

#include "../lib/index.h"
#include "../lib/util.h"
#include "../net/url.h"
#include "../ui/player.h"

namespace fd {

namespace {

bool clean_url(const std::string& in, std::string& url, std::string& host)
{
    Url u;
    if (in.size() > kStationUrlMax || !url_parse(in, u))
        return false;
    url = u.text();
    host = u.host;
    return url.size() <= kStationUrlMax;
}

const char* shown_word(RadioModel::St s)
{
    switch (s) {
    case RadioModel::St::Off:
        return "off";
    case RadioModel::St::Connecting:
        return "connecting";
    case RadioModel::St::Buffering:
        return "buffering";
    case RadioModel::St::Playing:
        return "playing";
    case RadioModel::St::Waiting:
        return "waiting";
    case RadioModel::St::Failed:
        return "failed";
    }
    return "?";
}

const char* st_word(StationNow::St s)
{
    switch (s) {
    case StationNow::St::Off:
        return "off";
    case StationNow::St::Connecting:
        return "connecting";
    case StationNow::St::Buffering:
        return "buffering";
    case StationNow::St::Playing:
        return "playing";
    case StationNow::St::Waiting:
        return "waiting";
    case StationNow::St::Failed:
        return "failed";
    }
    return "?";
}

bool same_words(const TrackView& a, const TrackView& b)
{
    return a.title == b.title && a.artist == b.artist && a.album == b.album;
}

std::string quoted(const std::string& s)
{
    std::string out = "\"";
    for (char c : s)
        out += c == '"' || c == '\n' ? '\'' : c;
    return out + "\"";
}

}

Radio::Bell::Bell() : fd(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {}

Radio::Bell::~Bell()
{
    if (fd >= 0)
        ::close(fd);
}

void Radio::Bell::ring() const
{
    uint64_t one = 1;
    ssize_t r = fd >= 0 ? ::write(fd, &one, sizeof one) : 0;
    (void)r;
}

Radio::Radio(NetService& net, Player& player, Persist& persist, std::string card_root)
    : player_(player), card_root_(std::move(card_root)), hub_(net, [b = bell_] { b->ring(); }),
      store_(persist, clean_url, [b = bell_] { b->ring(); })
{
    player_.set_station_lookup([this](const std::string& path, TrackView& out) {
        out = view(path.substr(strlen(kStationPath)));
        return true;
    });
    player_.set_station_step([this](int dir) { return step(dir); });
    player_.set_station_rest([this] { hub_.pause(); });
    player_.remote_changed();
}

Radio::~Radio()
{
    player_.set_station_lookup(nullptr);
    player_.set_station_step(nullptr);
    player_.set_station_rest(nullptr);
}

void Radio::drain()
{
    uint64_t n;
    ssize_t r = ::read(bell_->fd, &n, sizeof n);
    (void)r;
}

std::string Radio::playing_url() const
{
    return player_.station() ? player_.path().substr(strlen(kStationPath)) : std::string();
}

std::string Radio::name_of(const std::string& url) const
{
    int i = store_.set().find(url);
    if (i >= 0)
        return store_.set().rows[(size_t)i].name;
    std::string text, host;
    return clean_url(url, text, host) ? host : "radio";
}

TrackView Radio::view(const std::string& url) const
{
    TrackView v;
    v.path = kStationPath + url;
    std::string name = name_of(url);
    if (m_.url == url && m_.st != RadioModel::St::Off && m_.st != RadioModel::St::Failed && !m_.title.empty()) {
        v.title = m_.title;
        v.artist = m_.artist;
        v.album = name;
    } else {
        v.title = name;
    }
    return v;
}

uint32_t Radio::row(const std::string& url)
{
    uint32_t t = player_.remote().add(RemoteKind::Station, view(url));
    if (t != kNone)
        player_.remote_changed();
    return t;
}

void Radio::names()
{
    const fa::PlayQueue& q = player_.queue();
    RemoteRows& all = player_.remote();
    bool any = false;
    for (uint32_t r = 0; r < q.count(); r++) {
        if (player_.owed(r) || !station_path(q.path(r)))
            continue;
        TrackView v = view(std::string(q.path(r)).substr(strlen(kStationPath)));
        const TrackView* was = all.get(all.find(hash64(v.path)));
        if (was && !same_words(*was, v))
            any = all.add(RemoteKind::Station, std::move(v)) != kNone || any;
    }
    if (any)
        player_.remote_changed();
}

void Radio::show(const std::string& url)
{
    const TrackView* was = player_.remote().get(player_.track());
    TrackView v = view(url);
    if (was && was->path == v.path && same_words(*was, v))
        return;
    if (player_.remote().add(RemoteKind::Station, std::move(v)) != kNone)
        player_.remote_changed();
}

bool Radio::clean(const std::string& typed, std::string& url, std::string& host) const
{
    std::string s = trim(typed);
    return clean_url(s.find("://") == std::string::npos ? "http://" + s : s, url, host);
}

bool Radio::edit(StationOp op, const std::string& url, const std::string& name, uint32_t id, const std::string& to)
{
    return store_.edit(op, url, name, id, to);
}

bool Radio::play(const std::string& typed)
{
    std::string url, host;
    if (!clean(typed, url, host))
        return false;
    uint32_t t = row(url);
    return t != kNone && player_.play_station(t, false);
}

bool Radio::step(int dir)
{
    const std::vector<StationRow>& rows = store_.set().rows;
    int n = (int)rows.size(), at = store_.set().find(playing_url());
    if (!n || (n == 1 && at == 0))
        return false;
    if (!dir)
        return true;
    int to = at < 0 ? (dir > 0 ? 0 : n - 1) : (at + dir % n + n) % n;
    bool paused = !player_.playing();
    std::string url = rows[(size_t)to].url;
    uint32_t t = row(url);
    return t != kNone && player_.play_station(t, paused);
}

bool Radio::moved() const { return player_.station_sounds() != sounds_; }

int64_t Radio::tick(int64_t now)
{
    int64_t due = hub_.tick(now);
    store_.take();
    std::string url = playing_url();
    bool on = !url.empty() && player_.playing();
    bool sounded = std::exchange(sounds_, player_.station_sounds());
    StationNow n = hub_.now();
    if (n.url != url)
        n = StationNow();
    if (url != at_ || !on) {
        at_ = url;
        heard_ = false;
        from_ = gap_at_ = -1;
    }
    if (on && from_ < 0)
        from_ = now;
    if (on && heard_ && sounded && !sounds_) {
        gap_at_ = now;
        gaps_++;
    }
    if (on && sounds_ && (!heard_ || gap_at_ >= 0))
        fprintf(stderr, "funeos: radio: sounds after %lld ms\n",
                (long long)(now - (gap_at_ >= 0 ? gap_at_ : from_)));
    gap_at_ = sounds_ ? -1 : gap_at_;
    RadioModel m;
    m.url = url;
    m.name = url.empty() ? std::string() : name_of(url);
    if (!n.title.empty()) {
        size_t cut = n.title.find(" - ");
        m.artist = cut == std::string::npos ? std::string() : trim(std::string_view(n.title).substr(0, cut));
        m.title = cut == std::string::npos ? n.title : trim(std::string_view(n.title).substr(cut + 3));
        if (m.title.empty())
            std::swap(m.title, m.artist);
    }
    if (n.st == StationNow::St::Failed) {
        m.st = RadioModel::St::Failed;
        m.why = n.why;
        m.title.clear();
        m.artist.clear();
    } else if (on) {
        bool fills = n.st == StationNow::St::Buffering || n.st == StationNow::St::Playing;
        heard_ = heard_ || sounds_;
        m.st = sounds_                                     ? RadioModel::St::Playing
               : fills                                     ? RadioModel::St::Buffering
               : n.st == StationNow::St::Waiting && heard_ ? RadioModel::St::Waiting
                                                           : RadioModel::St::Connecting;
        m.since = heard_ ? n.since : from_;
        m.again = m.st == RadioModel::St::Waiting ? n.again : 0;
        m.percent = m.st == RadioModel::St::Buffering ? n.percent : 0;
        if (m.st == RadioModel::St::Waiting)
            m.why = n.why;
    } else {
        m.title.clear();
        m.artist.clear();
    }
    if (!(m == m_)) {
        m_ = std::move(m);
        now_rev_++;
        if (!url.empty())
            show(url);
    }
    if (seen_ != store_.rev()) {
        seen_ = store_.rev();
        names();
    }
    if (m_.st == RadioModel::St::Buffering) {
        int64_t at = now + 250;
        due = due < 0 ? at : std::min(due, at);
    }
    return due;
}

std::string Radio::note() const
{
    StationNow n = hub_.now();
    char b[220];
    snprintf(b, sizeof b, "%s since %lld again %lld kbps %u percent %u aac %d stations %zu shown %s rate %u gaps %u",
             st_word(n.st), (long long)n.since, (long long)n.again, (unsigned)n.kbps, (unsigned)n.percent,
             n.aac ? 1 : 0, store_.set().rows.size(), shown_word(m_.st), (unsigned)n.rate, (unsigned)gaps_);
    return std::string(b) + " why " + quoted(n.why) + " name " + quoted(n.name) + " title " + quoted(n.title);
}

}
