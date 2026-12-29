#include "listensum.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <string_view>
#include <unistd.h>
#include <unordered_set>
#include <utility>

#include "../core/logevent.h"
#include "listenlog.h"
#include "section.h"
#include "util.h"

namespace fd {

namespace {

constexpr int64_t kDay = 86400;
constexpr uint32_t kHeadUnits = kListenHead / kListenUnit;

struct Moment {
    uint32_t unit, from, value;
    bool step;
};

struct Song {
    uint32_t unit, first;
};

struct Link {
    uint64_t key;
    uint32_t unit, secs;
    uint16_t plays;
    uint8_t file, nth;
};

struct Texts {
    std::string title, artist, album, album_artist;
    std::vector<std::string> artists;
    uint32_t disc = 0;
};

struct File {
    int fd = -1;
    uint64_t id = 0;
    File() = default;
    File(File&& o) noexcept : fd(std::exchange(o.fd, -1)), id(o.id) {}
    File& operator=(File&&) = delete;
    ~File()
    {
        if (fd >= 0)
            ::close(fd);
    }
};

Texts texts_of(const ListenRec& r)
{
    Texts t;
    listen_fields(r, [&](ListenTag tag, std::string_view s) {
        switch (tag) {
        case ListenTag::Title:
            t.title = s;
            break;
        case ListenTag::Artist:
            t.artist = s;
            break;
        case ListenTag::OneArtist:
            t.artists.emplace_back(s);
            break;
        case ListenTag::Album:
            t.album = s;
            break;
        case ListenTag::AlbumArtist:
            t.album_artist = s;
            break;
        case ListenTag::Disc:
            t.disc = s.size() == 2 ? (uint32_t)((uint8_t)s[0] | (uint8_t)s[1] << 8) : 0;
            break;
        default:
            break;
        }
    });
    if (t.artists.empty() && !t.artist.empty())
        t.artists.push_back(t.artist);
    if (t.album_artist.empty())
        t.album_artist = t.artist;
    return t;
}

uint64_t join(std::initializer_list<std::string_view> parts, uint64_t salt = 0)
{
    uint64_t h = salt;
    for (std::string_view s : parts)
        h = hash64(fold_lower(s), h + 1);
    return h;
}

template <class F> void keys_of(const Texts& t, ListenTop top, F&& fn)
{
    if (top == ListenTop::Songs) {
        if (!t.title.empty())
            fn(join({t.artist, t.title, t.album}, t.disc), 0);
    } else if (top == ListenTop::Albums) {
        if (!t.album.empty())
            fn(join({t.album_artist, t.album}), 0);
    } else {
        for (size_t i = 0; i < t.artists.size() && i < 256; i++)
            fn(join({t.artists[i]}), (uint8_t)i);
    }
}

int64_t span_start(int64_t local_s, int ahead, bool year)
{
    time_t at = (time_t)local_s;
    std::tm t{};
    gmtime_r(&at, &t);
    std::tm m{};
    m.tm_year = t.tm_year + (year ? ahead : 0);
    m.tm_mon = year ? 0 : t.tm_mon + ahead;
    m.tm_mday = 1;
    return (int64_t)timegm(&m);
}

void bounds(ListenSpan span, int64_t local_s, int64_t& from, int64_t& to)
{
    from = INT64_MIN;
    to = INT64_MAX;
    if (span == ListenSpan::All)
        return;
    bool year = span == ListenSpan::Year;
    int at = span == ListenSpan::LastMonth ? -1 : 0;
    from = span_start(local_s, at, year);
    to = span_start(local_s, at + 1, year);
}

std::vector<File> files_in(const std::string& dir)
{
    std::vector<File> out;
    DIR* d = opendir(dir.c_str());
    if (!d)
        return out;
    while (const dirent* e = readdir(d)) {
        std::string_view n = e->d_name;
        if (n.size() < 5 || n.substr(n.size() - 4) != ".bin")
            continue;
        File f;
        f.fd = ::open((dir + "/" + e->d_name).c_str(), O_RDONLY | O_CLOEXEC);
        uint8_t b[kListenHead];
        ListenHead h;
        if (f.fd < 0 || pread(f.fd, b, sizeof b, 0) != (ssize_t)sizeof b || !listen_head(b, sizeof b, h) ||
            h.reader > kListenReader)
            continue;
        f.id = h.id;
        out.push_back(std::move(f));
        if (out.size() == 255)
            break;
    }
    closedir(d);
    return out;
}

bool span_time(const ListenPlay& p, uint32_t unit, const std::vector<Moment>& ms, int64_t& at)
{
    bool timed = p.timed;
    at = p.start;
    auto it = std::upper_bound(ms.begin(), ms.end(), unit, [](uint32_t u, const Moment& m) { return u < m.unit; });
    for (; it != ms.end(); ++it) {
        if (it->from > unit || it->step != timed)
            continue;
        at += it->step ? (int64_t)(int32_t)it->value : (int64_t)it->value;
        timed = true;
    }
    return timed;
}

}

bool listen_sum(const std::string& dir, ListenSpan span, ListenTop top, int64_t local_s, size_t rows,
                const std::atomic<bool>& stop, ListenSum& out)
{
    out = ListenSum();
    std::vector<File> files = files_in(dir);
    std::unordered_set<uint64_t> gone;
    for (const File& f : files)
        listen_scan(f.fd, kHeadUnits, UINT32_MAX, [&](const ListenRec& r) {
            if (r.kind != ListenKind::Gone)
                return false;
            gone.insert(listen_u64(r, 4));
            return true;
        });
    int64_t from, to;
    bounds(span, local_s, from, to);
    uint64_t secs = 0;
    std::vector<int32_t> days;
    std::vector<Link> all;
    for (size_t i = 0; i < files.size(); i++) {
        const File& f = files[i];
        if (gone.count(f.id))
            continue;
        std::vector<Moment> moments;
        std::vector<Song> songs;
        std::vector<Link> links;
        bool ok = listen_scan(f.fd, kHeadUnits, UINT32_MAX, [&](const ListenRec& r) {
            if (r.kind == ListenKind::Clock || r.kind == ListenKind::Step)
                moments.push_back({r.unit, listen_u32(r, 8), listen_u32(r, 4), r.kind == ListenKind::Step});
            else if (r.kind == ListenKind::Song) {
                songs.push_back({r.unit, (uint32_t)links.size()});
                keys_of(texts_of(r), top, [&](uint64_t key, uint8_t nth) {
                    links.push_back({key, r.unit, 0, 0, (uint8_t)i, nth});
                });
            }
            return !stop.load(std::memory_order_relaxed);
        });
        ok = ok && listen_scan(f.fd, kHeadUnits, UINT32_MAX, [&](const ListenRec& r) {
            ListenPlay p;
            if (!listen_play(r, p))
                return !stop.load(std::memory_order_relaxed);
            int64_t at = 0;
            bool timed = span_time(p, r.unit, moments, at);
            if (span != ListenSpan::All && (!timed || at < from || at >= to))
                return true;
            out.plays += p.counted;
            secs += p.heard_s;
            if (timed)
                if (int32_t day = (int32_t)(at / kDay); days.empty() || days.back() != day)
                    days.push_back(day);
            auto it = std::lower_bound(songs.begin(), songs.end(), p.song,
                                       [](const Song& s, uint32_t unit) { return s.unit < unit; });
            if (it == songs.end() || it->unit != p.song)
                return true;
            uint32_t end = it + 1 == songs.end() ? (uint32_t)links.size() : (it + 1)->first;
            for (uint32_t k = it->first; k < end; k++) {
                links[k].secs += p.heard_s;
                links[k].plays = (uint16_t)std::min<uint32_t>(links[k].plays + p.counted, UINT16_MAX);
            }
            return true;
        });
        if (stop.load())
            return false;
        if (!ok)
            log_event("funeos: statistics: a file does not read to its end\n");
        for (const Link& l : links)
            if (l.plays)
                all.push_back(l);
    }
    std::sort(days.begin(), days.end());
    out.days = (uint32_t)(std::unique(days.begin(), days.end()) - days.begin());
    out.secs = (uint32_t)std::min<uint64_t>(secs, UINT32_MAX);
    struct Total {
        size_t at;
        uint32_t plays, secs;
    };
    std::sort(all.begin(), all.end(), [](const Link& a, const Link& b) { return a.key < b.key; });
    std::vector<Total> best;
    auto more = [](const Total& a, const Total& b) {
        return a.plays != b.plays ? a.plays > b.plays : a.secs != b.secs ? a.secs > b.secs : a.at < b.at;
    };
    for (size_t i = 0; i < all.size();) {
        Total t{i, 0, 0};
        for (uint64_t key = all[i].key; i < all.size() && all[i].key == key; i++) {
            t.plays += all[i].plays;
            t.secs += all[i].secs;
        }
        best.insert(std::upper_bound(best.begin(), best.end(), t, more), t);
        if (best.size() > rows)
            best.pop_back();
    }
    for (const Total& t : best) {
        const Link& l = all[t.at];
        listen_scan(files[l.file].fd, l.unit, l.unit + kListenUnitsMax, [&](const ListenRec& r) {
            if (r.unit != l.unit || r.kind != ListenKind::Song)
                return false;
            Texts x = texts_of(r);
            ListenRow row;
            row.plays = t.plays;
            row.secs = t.secs;
            row.title = top == ListenTop::Songs    ? x.title
                        : top == ListenTop::Albums ? x.album
                                                   : x.artists[l.nth];
            row.sub = top == ListenTop::Songs ? x.artist : top == ListenTop::Albums ? x.album_artist : "";
            out.top.push_back(std::move(row));
            return false;
        });
    }
    return !stop.load();
}

}
