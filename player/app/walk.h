#pragma once
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../core/clock.h"
#include "../core/log.h"
#include "../lib/library.h"
#include "../lib/search.h"
#include "../lib/section.h"
#include "../lib/util.h"
#include "../ui/app.h"
#include "../ui/size.h"
#if FD_DEVCTL
#include "dragfeed.h"
#endif

namespace fd {

#if FD_DEVCTL
struct Step {
    int at;
    int what;
    int arg;
    int x = 0;
};

enum { SCw, SCcw, SPress, SRelease, SBack, SPivot, SDown, SMove, SUp, SJump, SPower, SSheet, RDown, RUp, RKey };

inline fx canvas_at(int32_t size, int per_mille) { return (fx)((int64_t)size * per_mille / 1000); }
#endif

template <class F> bool section_find(const SectionModel* m, const Snapshot& s, F match, int& row, int& col)
{
    for (row = 0; m && row < m->count(); row++)
        for (col = 0; col < m->cells(row); col++) {
            Kind k;
            uint32_t i;
            if (!m->item(row, col, k, i))
                continue;
            if (match(k == Kind::Artist  ? artist_name(s, i)
                      : k == Kind::Album ? s.str(s.album(i).title)
                                         : s.str(s.track(i).title)))
                return true;
        }
    return false;
}

template <class F> int list_find(const ListModel* m, F match)
{
    for (int k = 0, item = 0; m && k < m->count(); k++) {
        Row row;
        m->fill(k, row);
        bool song = row.song && row.kind == Row::Item;
        item += song;
        if (match(row, song ? std::to_string(item) : row.number))
            return k;
    }
    return -1;
}

#if FD_DEVCTL
struct Walk {
    static constexpr int64_t kHoldMs = 2500, kTapMs = 90, kPressMs = 700, kQuietMs = 120, kReactMs = 5000,
                             kSettleMs = 30000, kSaverPastMs = 10000, kReachMs = 300000, kStrokeGapMs = 200,
                             kLyricLineMs = 20000;
    static constexpr int kMaxMs = 600000, kMaxRows = 1000, kSwipeFrames = 18, kRowFrames = 12, kStillFrames = 6,
                         kTries = 24;
    static constexpr size_t kFileMax = 1u << 16, kFilmMax = 32;
    static constexpr fx kSeek = 4 * kOne;
    static constexpr const char* kBlocked = "no point off a bluetooth row";

    enum class Verb : uint8_t {
        Wait, Hold, Home, Pivot, Open, Scroll, Play, Volume, Lyrics, Quickplay, Saver, Wake, Back, NowPlaying, Resume,
        Repeat, QpSwipe, BackSwipe, QpPlaying, LetterUp, Letter, Jump, VolStep, Offset, LyricsLine
    };
    struct Line {
        int no = 0;
        Verb verb = Verb::Wait;
        int n = 0;
        bool flag = false, skipped = false;
        std::string name;
    };
    using Sig = std::tuple<Phase, PageId, size_t, Over, bool, bool, bool, bool>;
    using T = App::WalkTarget;

    App& app;
    DragFeed& drag;
    std::vector<Step>& script;
    size_t& next_step;
    int64_t start_ms;
    std::string record;
    std::vector<Line> lines;
    std::string skips, repeat_was;
    std::function<void(int, int, const char*)> shoot;
    std::function<bool()> playing, will_play, book_queue;
    std::function<int()> percent;
    bool live = false, acted = false, vol_open = false, more = false, down = false;
    int at = -1, tries = 0, cycle = -1, vol_from = -1;
    int64_t hold_until = -1, busy_at = 0, calm_at = 0, acted_at = 0, until = -1, goal = 0, film_until = -1,
            film_left = 0;
    uint32_t film_dropped = 0;
    Sig before;

    Walk(App& a, DragFeed& d, std::vector<Step>& s, size_t& n, int64_t start, std::string rec)
        : app(a), drag(d), script(s), next_step(n), start_ms(start), record(std::move(rec))
    {
    }
    Walk(const Walk&) = delete;
    Walk& operator=(const Walk&) = delete;

    static bool number(const std::string& w, int lo, int hi, int& out)
    {
        if (w.empty() || w.size() > 9 || w.find_first_not_of("0123456789") != std::string::npos)
            return false;
        out = atoi(w.c_str());
        return out >= lo && out <= hi;
    }

    bool parse(const std::string& text, int& bad, std::string& why)
    {
        static const char* const homes[] = {"music",    "books",     "playlists", "history",
                                            "settings", "streaming", "apps"};
        static const std::pair<const char*, Verb> bare[] = {{"play", Verb::Play}, {"volume", Verb::Volume},
                                                            {"quickplay", Verb::Quickplay}, {"saver", Verb::Saver},
                                                            {"wake", Verb::Wake}, {"back", Verb::Back},
                                                            {"nowplaying", Verb::NowPlaying}, {"resume", Verb::Resume},
                                                            {"letter", Verb::Letter}, {"offset", Verb::Offset}};
        lines.clear();
        int no = 0;
        for (size_t p = 0; p < text.size(); no++) {
            size_t e = std::min(text.find('\n', p), text.size());
            std::vector<std::string> w;
            std::string word;
            for (size_t i = p; i <= e; i++) {
                char c = i < e ? text[i] : ' ';
                if (c != ' ' && c != '\t' && c != '\r') {
                    word += c;
                } else if (!word.empty()) {
                    w.push_back(word);
                    word.clear();
                }
            }
            p = e + 1;
            bad = no + 1;
            if (w.empty())
                continue;
            Line l;
            l.no = bad;
            const std::string& v = w[0];
            std::string rest;
            for (size_t i = 1; i < w.size(); i++)
                rest += (i > 1 ? " " : "") + w[i];
            if (v == "wait" || v == "hold") {
                l.verb = v == "wait" ? Verb::Wait : Verb::Hold;
                if (w.size() != 2 || !number(w[1], 0, kMaxMs, l.n)) {
                    why = v + " takes one number of ms up to " + std::to_string(kMaxMs);
                    return false;
                }
            } else if (v == "home") {
                l.verb = Verb::Home;
                l.name = search_fold(rest);
                if (l.name == "bluetooth") {
                    why = "home bluetooth is refused, no walk reaches the Bluetooth page";
                    return false;
                }
                if (w.size() != 2 || std::none_of(std::begin(homes), std::end(homes),
                                                  [&l](const char* h) { return l.name == h; })) {
                    why = "home takes one of music books playlists history settings streaming apps";
                    return false;
                }
            } else if (v == "open" && w.size() > 1 && w[1][0] == '#') {
                l.verb = Verb::Open;
                l.flag = true;
                if (w.size() != 2 || !number(w[1].substr(1), 1, kMaxRows, l.n)) {
                    why = "open #N takes an entry number from 1 to " + std::to_string(kMaxRows);
                    return false;
                }
            } else if (v == "open" || v == "pivot") {
                l.verb = v == "open" ? Verb::Open : Verb::Pivot;
                l.name = search_fold(rest);
                if (l.name.empty()) {
                    why = v + " takes a name";
                    return false;
                }
            } else if (v == "scroll" && w.size() == 3 && w[1] == "up" && w[2] == "letter") {
                l.verb = Verb::LetterUp;
            } else if (v == "scroll") {
                l.verb = Verb::Scroll;
                l.flag = w.size() == 3 && w[1] == "down";
                if (w.size() != 3 || (w[1] != "down" && w[1] != "up") || !number(w[2], 1, kMaxRows, l.n)) {
                    why = "scroll takes down or up and a number of rows from 1 to " + std::to_string(kMaxRows);
                    return false;
                }
            } else if (v == "repeat") {
                l.verb = Verb::Repeat;
                if (w.size() != 2 || w[1] != "one") {
                    why = "repeat takes one";
                    return false;
                }
            } else if (v == "quickplay" && w.size() > 1) {
                l.verb = w[1] == "playing" ? Verb::QpPlaying : Verb::QpSwipe;
                if (w.size() != 2 || (w[1] != "swipe" && w[1] != "playing")) {
                    why = "quickplay takes nothing, swipe or playing";
                    return false;
                }
            } else if (v == "back" && w.size() > 1) {
                l.verb = Verb::BackSwipe;
                if (w.size() != 2 || w[1] != "swipe") {
                    why = "back takes nothing or swipe";
                    return false;
                }
            } else if (v == "volume" && w.size() > 1) {
                l.verb = Verb::VolStep;
                l.flag = w[1] == "up";
                if (w.size() != 2 || (w[1] != "up" && w[1] != "down")) {
                    why = "volume takes nothing, up or down";
                    return false;
                }
            } else if (v == "jump") {
                l.verb = Verb::Jump;
                l.name = rest;
                std::string fold = search_fold(rest);
                while (l.n < kSectionCount && fold != section_letter(l.n) && rest != section_letter(l.n))
                    l.n++;
                if (w.size() != 2 || l.n == kSectionCount) {
                    why = "jump takes one letter of the letter grid";
                    return false;
                }
            } else if (v == "lyrics" && w.size() == 2 && w[1] == "line") {
                l.verb = Verb::LyricsLine;
            } else if (v == "lyrics") {
                l.verb = Verb::Lyrics;
                l.flag = w.size() == 2 && w[1] == "other";
                if (w.size() > 2 || (w.size() == 2 && !l.flag)) {
                    why = "lyrics takes nothing, other or line";
                    return false;
                }
            } else {
                const auto* b = std::find_if(std::begin(bare), std::end(bare),
                                             [&v](const std::pair<const char*, Verb>& k) { return v == k.first; });
                if (b == std::end(bare)) {
                    why = "unknown verb " + v;
                    return false;
                }
                if (w.size() != 1) {
                    why = v + " takes nothing";
                    return false;
                }
                l.verb = b->second;
            }
            lines.push_back(l);
        }
        return true;
    }

    void put(const std::string& state)
    {
        std::string s = skips + state + "\n";
        if (!write_atomic(record, s.data(), s.size(), "", 0644))
            fprintf(stderr, "funeos: %s not written\n", record.c_str());
    }

    void refuse(int no, const std::string& why)
    {
        fprintf(stderr, "funeos: walk refused, line %d: %s\n", no, why.c_str());
        skips.clear();
        put("stop " + std::to_string(no) + " " + why);
    }

    void start(const std::string& path, int64_t now)
    {
        int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            if (fd >= 0)
                ::close(fd);
            return refuse(0, path + " is not a regular file");
        }
        std::string text;
        char b[4096];
        ssize_t r = 0;
        while (text.size() < kFileMax && ((r = ::read(fd, b, sizeof b)) > 0 || (r < 0 && errno == EINTR)))
            if (r > 0)
                text.append(b, (size_t)r);
        int err = errno;
        ::close(fd);
        if (r < 0)
            return refuse(0, path + " did not read: " + strerror(err));
        int bad = 0;
        std::string why;
        if (text.size() >= kFileMax)
            return refuse(0, path + " is over 64 KiB");
        if (!parse(text, bad, why))
            return refuse(bad, why);
        if (lines.empty())
            return refuse(0, path + " holds no step");
        skips.clear();
        cycle++;
        live = true;
        vol_open = more = down = false;
        vol_from = -1;
        at = -1;
        busy_at = calm_at = now;
        hold_until = now + hold_after(0, 0);
        log_info("funeos: walk start, %zu lines\n", lines.size());
    }

    void stop(int64_t now, const std::string& why)
    {
        if (!live)
            return;
        bool held = drag.down || next_step < script.size(), lost = drag.down || down;
        script.resize(next_step);
        drag.drop();
        if (lost)
            app.touch_lost(now);
        else if (held)
            app.touch_cut(now);
        live = more = down = false;
        int no = at >= 0 && at < (int)lines.size() ? lines[(size_t)at].no : lines.empty() ? 0 : lines[0].no;
        fprintf(stderr, "funeos: walk stop, line %d: %s\n", no, why.c_str());
        put("stop " + std::to_string(no) + " " + why);
    }

    void input(int64_t now)
    {
        if (live)
            stop(now, "real input");
    }

    void film(const std::string& path)
    {
        bool was = film_until >= 0;
        film_until = -1;
        int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0 && errno != ENOENT)
            fprintf(stderr, "funeos: walk film: %s did not open: %s\n", path.c_str(), strerror(errno));
        if (fd >= 0) {
            struct stat st;
            char b[kFilmMax];
            bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
                      st.st_size < (off_t)kFilmMax;
            ssize_t r = ok ? ::read(fd, b, sizeof b) : -1;
            ::close(fd);
            int s = 0;
            if (r <= 0 || !number(trim(std::string(b, (size_t)r)), 1, INT_MAX, s))
                fprintf(stderr, "funeos: walk film: %s is not one number of boot seconds in a file of this user\n",
                        path.c_str());
            else if ((int64_t)s * 1000 > clock_ms(CLOCK_BOOTTIME))
                film_until = (int64_t)s * 1000;
            else
                fprintf(stderr, "funeos: walk film: %s deadline %d is past\n", path.c_str(), s);
        }
        if (was && film_until < 0)
            film_end();
    }

    void film_end()
    {
        log_info("funeos: walk film: %u real input events dropped, input back\n", film_dropped);
        film_until = -1;
        film_dropped = 0;
    }

    bool filming()
    {
        if (film_until < 0)
            return false;
        film_left = film_until - clock_ms(CLOCK_BOOTTIME);
        if (film_left > 0)
            return true;
        film_end();
        return false;
    }

    void film_drop(std::vector<Event>& evs, size_t had)
    {
        if (evs.size() <= had)
            return;
        if (film_until >= 0) {
            if (!film_dropped)
                log_info("funeos: walk film: real input dropped until %lld\n", (long long)(film_until / 1000));
            film_dropped += (uint32_t)(evs.size() - had);
        }
        evs.erase(evs.begin() + (long)had, evs.end());
    }

    int64_t hold_after(int from, int64_t ms) const
    {
        for (int k = from; k < (int)lines.size() && lines[(size_t)k].verb == Verb::Hold; k++)
            ms = lines[(size_t)k].n;
        return ms;
    }

    void next(int64_t now)
    {
        at++;
        while (at < (int)lines.size() && lines[(size_t)at].verb == Verb::Hold)
            at++;
        hold_until = until = -1;
        acted = more = false;
        tries = 0;
        if (at >= (int)lines.size()) {
            live = false;
            put("end");
            log_info("funeos: walk end\n");
            return;
        }
        put("run " + std::to_string(lines[(size_t)at].no));
        log_info("funeos: walk line %d at %lld ms\n", lines[(size_t)at].no, (long long)(now - start_ms));
    }

    void done(int64_t now, int64_t ms)
    {
        Verb v = lines[(size_t)at].verb;
        vol_open = v == Verb::Volume || v == Verb::VolStep || (vol_open && v == Verb::Wait);
        hold_until = now + hold_after(at + 1, ms);
        if (shoot && still(v) && app.walk_settled(now))
            shoot(cycle, lines[(size_t)at].no, word(v));
    }

    bool still(Verb v) const
    {
        if (app.overlay() != Over::None || app.saver_shown())
            return false;
        PageId t = app.top();
        if (v == Verb::Back)
            return (app.phase() == Phase::Home && !app.quickplay_front()) ||
                   (app.phase() == Phase::Page &&
                    (t == PageId::Hub || t == PageId::Books || t == PageId::Artist || t == PageId::Album ||
                     t == PageId::List || t == PageId::Settings || t == PageId::AlbumCol));
        return (v == Verb::Scroll || v == Verb::Open || v == Verb::Pivot || v == Verb::Home ||
                v == Verb::QpSwipe || v == Verb::BackSwipe || v == Verb::LetterUp || v == Verb::Jump) &&
               (app.phase() == Phase::Page || app.phase() == Phase::Home);
    }

    static const char* word(Verb v)
    {
        switch (v) {
        case Verb::Scroll:
        case Verb::LetterUp:
            return "scroll";
        case Verb::Open:
            return "open";
        case Verb::Pivot:
            return "pivot";
        case Verb::Home:
            return "home";
        case Verb::Back:
        case Verb::BackSwipe:
            return "back";
        case Verb::QpSwipe:
            return "quickplay";
        case Verb::Jump:
            return "jump";
        default:
            return "";
        }
    }

    void skip(int64_t now, const std::string& why)
    {
        std::string s = "skip " + std::to_string(lines[(size_t)at].no) + " " + why;
        log_info("funeos: walk %s\n", s.c_str());
        skips += s + "\n";
        lines[(size_t)at].skipped = true;
        vol_open = false;
        hold_until = now;
    }

    int64_t resting() const
    {
        if (hold_until >= 0)
            return hold_until;
        return at >= 0 && at < (int)lines.size() && lines[(size_t)at].verb == Verb::Wait ? until : -1;
    }

    int64_t due(int64_t now, int period) const
    {
        if (next_step < script.size() || drag.live || !drag.queued.empty())
            return now + period;
        int64_t quiet = more ? kStrokeGapMs : kQuietMs;
        if (now - busy_at < quiet)
            return busy_at + quiet;
        return resting() > now ? resting() : now + period;
    }

    bool opener_skipped() const
    {
        int k = at - 1;
        while (k >= 0 && (lines[(size_t)k].verb == Verb::Wait || lines[(size_t)k].verb == Verb::Hold))
            k--;
        if (k < 0 || !lines[(size_t)k].skipped)
            return false;
        return lines[(size_t)k].verb == Verb::Lyrics || lines[(size_t)k].verb == Verb::Volume;
    }

    Sig sig() const
    {
        return Sig(app.phase(), app.top(), app.depth(), app.overlay(), app.quickplay_front(), app.saver_shown(),
                   app.now_playing().lyrics_shown(), app.mv_session());
    }

    static int mille(fx v, fx size) { return (int)(((int64_t)v * 1000 + size / 2) / size); }

    void tap(int64_t now, fx x, fx y, int64_t press)
    {
        int64_t rel = now - start_ms;
        if (rel + press > INT_MAX)
            return stop(now, "the player ran past the step clock range");
        int ms = (int)rel, mx = mille(x, canvas_w()), my = mille(y, canvas_h());
        if (!app.walk_clear(canvas_at(canvas_w(), mx), canvas_at(canvas_h(), my)))
            return stop(now, kBlocked);
        script.push_back({ms, RDown, my, mx});
        script.push_back({ms + (int)press, RUp, my, mx});
        before = sig();
        acted = true;
        acted_at = now;
    }

    void react(int64_t now, const char* what)
    {
        if (sig() != before)
            done(now, kHoldMs);
        else if (now - acted_at >= kReactMs)
            stop(now, std::string(what) + " changed nothing on the screen");
    }

    void line(fx x0, fx y0, fx x1, fx y1, int frames, bool hold)
    {
        char s[DragFeed::kLineMax];
        snprintf(s, sizeof s, "%d %d %d %d %d%s", std_px(x0), std_px(y0), std_px(x1), std_px(y1), frames,
                 hold ? " hold" : "");
        drag.line(s, true);
    }

    bool clear(fx x, fx lo, fx hi, fx want, fx& at)
    {
        for (fx step = 0; step <= hi - lo; step += kSeek)
            for (fx y : {want - step, want + step})
                if (y >= lo && y <= hi && app.walk_clear(x, y)) {
                    at = y;
                    return true;
                }
        return false;
    }

    fx stroke(int64_t now, fx d)
    {
        fx x, top, bottom, pitch, room;
        if (!app.walk_point(T::Top, 0, x, top) || !app.walk_point(T::Bottom, 0, x, bottom) ||
            !app.walk_point(T::Pitch, 0, x, pitch) || pitch <= 0 || !app.walk_point(T::Room, d > 0, x, room))
            return 0;
        if (app.phase() == Phase::Home)
            top = std::max<fx>(top, tok::statusTop + tok::statusHeight);
        fx slop = std_u(tok::touchSlop) + kOne, edge = (bottom - top) / 10, far = top;
        const ListView* docks = app.top() == PageId::Album      ? &app.album_page().pane()
                                : app.top() == PageId::SvcAlbum ? &app.svc_album().pane()
                                                                : nullptr;
        if (d > 0 && app.phase() == Phase::Page && docks)
            far = std::min(top, docks->top() - docks->collapse());
        fx bound = d > 0 ? far + (bottom - far) / 10 : bottom - edge,
           most = (d > 0 ? bottom - edge - bound : bound - top - edge) - slop,
           len = std::min({std::abs(d), room, most});
        if (len <= 0)
            return 0;
        for (fx least = std::min(len, pitch / 8); len > 0 && len >= least; len = len * 3 / 4) {
            fx span = len + slop, from;
            fx lo = d > 0 ? std::max(top + edge, bound + span) : top + edge,
               hi = d > 0 ? bottom - edge : bound - span;
            if (!clear(x, lo, hi, (lo + hi) / 2, from))
                continue;
            fx lead = d > 0 ? from - slop : from + slop, to = d > 0 ? lead - len : lead + len;
            line(x, from, x, lead, 1, true);
            line(x, lead, x, to, std::max(kStillFrames, (int)((int64_t)len * kRowFrames / pitch)), true);
            line(x, to, x, to, kStillFrames, false);
            return len;
        }
        stop(now, kBlocked);
        return 0;
    }

    std::string geometry(int row)
    {
        fx x, y = 0, top = 0, bottom = 0, pitch = 0, room0 = 0, room1 = 0;
        bool whole = app.walk_point(T::Row, row, x, y);
        app.walk_point(T::Top, 0, x, top);
        app.walk_point(T::Bottom, 0, x, bottom);
        app.walk_point(T::Pitch, 0, x, pitch);
        app.walk_point(T::Room, 0, x, room0);
        app.walk_point(T::Room, 1, x, room1);
        char s[160];
        snprintf(s, sizeof s, " (index %d, row y %d, whole %d, top %d, bottom %d, pitch %d, room %d %d)", row, std_px(y),
                 whole ? 1 : 0, std_px(top), std_px(bottom), std_px(pitch), std_px(room0), std_px(room1));
        return s;
    }

    bool reach(int64_t now, fx y)
    {
        fx x, top, bottom;
        return app.walk_point(T::Top, 0, x, top) && app.walk_point(T::Bottom, 0, x, bottom) &&
               stroke(now, y - (top + bottom) / 2);
    }

    void swipe(int64_t now, bool ahead)
    {
        fx x, top, bottom, y;
        fx w = canvas_w(), d = ahead ? w / 6 : -w / 6;
        if (!app.walk_point(T::Top, 0, x, top) || !app.walk_point(T::Bottom, 0, x, bottom))
            return stop(now, "no list body to swipe on");
        if (!clear(w / 2 + d, top + (bottom - top) / 5, bottom - (bottom - top) / 5, (top + bottom) / 2, y))
            return stop(now, kBlocked);
        line(w / 2 + d, y, w / 2 - d, y, kSwipeFrames, false);
    }

    const Chrome* pivots()
    {
        if (app.phase() != Phase::Page)
            return nullptr;
        switch (app.top()) {
        case PageId::Hub:
            return &app.hub().chrome();
        case PageId::Books:
            return &app.books_hub().chrome();
        case PageId::Artist:
            return &app.artist_page().chrome();
        case PageId::Settings:
            return &app.settings_page().chrome();
        default:
            return nullptr;
        }
    }

    bool find(const Line& l, int& row, int& col)
    {
        if (app.phase() != Phase::Page)
            return false;
        int seen = 0;
        auto named = [&](const char* s) {
            return l.flag ? ++seen == l.n : search_fold(s).compare(0, l.name.size(), l.name) == 0;
        };
        if (app.top() == PageId::Hub || app.top() == PageId::Books) {
            Hub& h = app.top() == PageId::Hub ? app.hub() : app.books_hub();
            std::shared_ptr<const Snapshot> s = h.library();
            return s && section_find(h.model(), *s, named, row, col);
        }
        const ListModel* m = app.top() == PageId::Artist     ? app.artist_page().pane().model()
                             : app.top() == PageId::Album    ? app.album_page().pane().model()
                             : app.top() == PageId::List     ? app.list_page().pane().model()
                             : app.top() == PageId::AlbumCol ? app.albcol_page().pane().model()
                             : app.top() == PageId::Stream   ? app.stream_page().pane().model()
                                                             : nullptr;
        col = 0;
        row = list_find(m, [&](const Row& r, const std::string&) {
            return r.kind == Row::Item && !r.cells[0].letter && named(r.primary.c_str());
        });
        return row >= 0;
    }

    void home(int64_t now, const Line& l)
    {
        if (acted)
            return react(now, "home");
        if (app.phase() != Phase::Home || app.quickplay_front() || app.overlay() != Over::None)
            return stop(now, "not on home");
        int i = 0;
        while (i < app.home_items_count() && search_fold(app.home_item_name(i)) != l.name)
            i++;
        if (i == app.home_items_count())
            return skip(now, l.name + " is not on home");
        fx x, y;
        if (app.walk_point(T::Home, i, x, y))
            return tap(now, x, y, kTapMs);
        if (++tries > kTries || !reach(now, y))
            stop(now, l.name + " not reached");
    }

    void pivot(int64_t now, const Line& l)
    {
        const Chrome* c = pivots();
        if (!c)
            return stop(now, "no pivots on this screen");
        int want = 0;
        while (want < c->pivots() && search_fold(c->name(want)) != l.name)
            want++;
        if (want == c->pivots())
            return stop(now, "no pivot " + l.name);
        if (c->active() == want)
            return done(now, kHoldMs);
        if (++tries > c->pivots())
            return stop(now, "pivot " + l.name + " not reached");
        swipe(now, want > c->active());
    }

    void open(int64_t now, const Line& l)
    {
        if (acted)
            return react(now, "open");
        int row = -1, col = 0;
        if (!find(l, row, col))
            return stop(now, l.flag ? "no entry #" + std::to_string(l.n) : "no entry " + l.name);
        fx x, y, cy;
        bool whole = app.walk_point(T::Row, row, x, y);
        if (!app.walk_point(T::Col, col, x, cy))
            return stop(now, "no entry column");
        if (whole)
            return tap(now, x, y, kTapMs);
        if (until < 0)
            until = now + kReachMs;
        if (now >= until || !reach(now, y))
            stop(now, "entry not reached" + geometry(row));
    }

    void scroll(int64_t now, const Line& l)
    {
        fx x, pitch, up, down;
        if (!app.walk_point(T::Pitch, 0, x, pitch) || pitch <= 0 || !app.walk_point(T::Room, 0, x, up) ||
            !app.walk_point(T::Room, 1, x, down))
            return stop(now, "no list to scroll");
        if (!acted) {
            int64_t rows = (int64_t)l.n * pitch;
            goal = l.flag ? up + std::min<int64_t>(rows, down) : up - std::min<int64_t>(rows, up);
            acted = true;
        }
        int64_t d = goal - up;
        if (std::abs(d) > pitch / 8 && ++tries > kTries)
            return stop(now, "rows left after " + std::to_string(kTries) + " strokes");
        fx moved = std::abs(d) <= pitch / 8 ? 0 : stroke(now, (fx)std::clamp<int64_t>(d, -INT32_MAX, INT32_MAX));
        more = moved > 0 && std::abs(d) - moved > pitch / 8;
        if (!moved && live)
            done(now, kHoldMs);
    }

    void touch(int64_t now, T target, const char* what, int64_t press = kTapMs)
    {
        if (acted)
            return react(now, what);
        fx x, y;
        if (!app.walk_point(target, 0, x, y))
            return stop(now, std::string(what) + " has nothing to tap on this screen");
        tap(now, x, y, press);
    }

    void lyrics(int64_t now, const Line& l)
    {
        if (acted)
            return react(now, "lyrics");
        if (app.phase() != Phase::Np || app.overlay() != Over::None)
            return stop(now, "not on now playing");
        if (app.mv_session() || app.now_playing().lyrics_shown())
            return stop(now, "lyrics are up, back closes them");
        fx x, y;
        if (!app.walk_point(T::Mark, 0, x, y))
            return skip(now, "no lyrics on this track");
        tap(now, x, y, l.flag ? kPressMs : kTapMs);
    }

    void saver(int64_t now)
    {
        if (app.saver_shown() || app.mv_session())
            return done(now, kHoldMs);
        if (!acted) {
            if (app.phase() != Phase::Np || app.overlay() != Over::None)
                return stop(now, "not on now playing");
            if (app.prefs().saver_mode == SaverMode::Off)
                return skip(now, "the saver is off");
            acted = true;
            until = now + app.saver_after() + kSaverPastMs;
            return;
        }
        if (now >= until) {
            const char* b = app.saver_block();
            stop(now, std::string("no saver showed") + (b ? std::string(", ") + b : std::string()));
        }
    }

    void wake(int64_t now)
    {
        if (!acted && !app.saver_shown() && !app.mv_session())
            return app.prefs().saver_mode == SaverMode::Off ? skip(now, "the saver is off")
                                                            : stop(now, "no saver to wake");
        touch(now, T::Center, "wake");
    }

    void back(int64_t now)
    {
        if (acted)
            return react(now, "back");
        if (opener_skipped())
            return skip(now, "its opener was skipped");
        fx x, y;
        if (app.overlay() == Over::Volume) {
            if (app.walk_point(T::Back, 0, x, y))
                return tap(now, x, y, kTapMs);
            if (until < 0)
                until = now + kReactMs;
            if (now >= until)
                stop(now, "the volume overlay takes no exit tap and does not close");
            return;
        }
        if (app.overlay() == Over::Sheet) {
            if (!app.lyrics_sheet_up() || !app.walk_point(T::Back, 0, x, y))
                return stop(now, "the sheet takes no back tap");
            return tap(now, x, y, kTapMs);
        }
        if (app.mv_session())
            return touch(now, T::Center, "back");
        bool none = app.overlay() == Over::None && !app.saver_shown();
        if (none && app.phase() == Phase::Np && vol_open)
            return skip(now, "the volume overlay closed itself");
        if (none && app.phase() == Phase::Home && !app.quickplay_front())
            return skip(now, "nothing to go back from on home");
        touch(now, T::Back, "back");
    }

    void now_playing(int64_t now)
    {
        if (app.phase() == Phase::Np)
            return done(now, kHoldMs);
        if (acted)
            return stop(now, "now playing did not open");
        app.open_now_playing(now);
        if (app.phase() != Phase::NpEnter && app.phase() != Phase::Np)
            return stop(now, "now playing did not open");
        acted = true;
    }

    void resume(int64_t now)
    {
        if (!playing || !will_play)
            return stop(now, "resume has no player state");
        if (!acted && app.phase() != Phase::Np)
            return stop(now, "resume needs Now Playing");
        bool rx = app.receiver_sole() || (app.receiver_link() && !playing());
        if (!acted && (rx || app.phone_track()))
            return stop(now, "resume is refused in the receiver role");
        if (playing())
            return done(now, kHoldMs);
        if (!acted && will_play()) {
            acted = true;
            acted_at = now;
            return;
        }
        if (acted) {
            if (now - acted_at >= kReactMs)
                stop(now, "resume did not start playback");
            return;
        }
        int64_t rel = now - start_ms;
        if (rel > INT_MAX)
            return stop(now, "the player ran past the step clock range");
        script.push_back({(int)rel, RKey, (int)Ev::Play});
        acted = true;
        acted_at = now;
    }

    void repeat(int64_t now)
    {
        std::string r = app.now_playing().repeat_word();
        if (r == "one")
            return done(now, kHoldMs);
        if (!acted && (app.receiver_sole() || app.phone_track()))
            return stop(now, "repeat is refused in the receiver role");
        if (!book_queue)
            return stop(now, "repeat has no player state");
        if (!acted && book_queue())
            return stop(now, "a book queue takes no repeat");
        if (acted && r == repeat_was) {
            if (now - acted_at >= kReactMs)
                stop(now, "repeat changed nothing on the screen");
            return;
        }
        fx x, y;
        if (++tries > 2)
            return stop(now, "repeat did not reach one");
        if (!app.walk_point(T::Repeat, 0, x, y))
            return stop(now, "repeat has no ring to tap on this screen");
        repeat_was = r;
        tap(now, x, y, kTapMs);
    }

    void qp_swipe(int64_t now)
    {
        if (acted)
            return react(now, "quickplay swipe");
        if (app.phase() != Phase::Home || app.quickplay_front())
            return stop(now, "not on home");
        if (!app.prefs().quickplay)
            return skip(now, "QUICKPLAY is off");
        int lit = app.focus();
        fx x, y, w = canvas_w();
        if (lit < 0 || lit >= app.home_items_count())
            return stop(now, "no Home row is lit");
        if (!strcmp(app.home_item_name(lit), "bluetooth"))
            return stop(now, "the lit Home row is the bluetooth row");
        if (!app.walk_point(T::Home, lit, x, y))
            return stop(now, "the lit Home row is off screen");
        if (!app.walk_clear(x - w / 6, y))
            return stop(now, kBlocked);
        line(x - w / 6, y, x + w / 6, y, kSwipeFrames, false);
        before = sig();
        acted = true;
        acted_at = now;
    }

    void back_swipe(int64_t now)
    {
        if (acted)
            return react(now, "back swipe");
        fx x, y;
        if (!app.walk_point(T::Strip, 0, x, y))
            return stop(now, "Quickplay is not in front");
        if (!app.walk_clear(x, y))
            return stop(now, kBlocked);
        line(x, y, x - canvas_w() / 3, y, kSwipeFrames, false);
        before = sig();
        acted = true;
        acted_at = now;
    }

    void qp_playing(int64_t now)
    {
        if (acted) {
            if (app.phase() == Phase::Np)
                return done(now, kHoldMs);
            if (now - acted_at >= kReactMs)
                stop(now, "quickplay playing changed nothing on the screen");
            return;
        }
        if (app.phase() != Phase::Home || !app.quickplay_front())
            return stop(now, "Quickplay is not in front");
        if (app.receiver_sole() || app.phone_track())
            return stop(now, "quickplay playing is refused in the receiver role");
        if (!app.quickplay().playing_shown())
            return skip(now, "nothing is playing");
        fx x, y;
        if (app.walk_point(T::QpPlaying, 0, x, y))
            return tap(now, x, y, kTapMs);
        if (++tries > kTries || !reach(now, y))
            stop(now, "the playing tile not reached");
    }

    bool albums() const
    {
        return app.phase() == Phase::Page && app.top() == PageId::Hub && app.hub().pivot() == kAlbumPivot;
    }

    bool lettered() const
    {
        return app.phase() == Phase::Page && app.top() == PageId::Hub &&
               (app.hub().pivot() == kAlbumPivot || app.hub().whole_songs());
    }

    bool letter_cell(int& row, int& col)
    {
        const SectionModel* m = lettered() ? app.hub().model() : nullptr;
        fx x, y;
        for (row = m ? app.hub().pane().first_visible() : 0; m && row < m->count(); row++)
            for (col = 0; col < m->cells(row); col++)
                if (m->is_letter(row, col) && app.walk_point(T::Row, row, x, y))
                    return true;
        return false;
    }

    void letter_up(int64_t now)
    {
        int row, col;
        fx x, up, pitch;
        if (!albums())
            return stop(now, "not on the albums grid");
        if (letter_cell(row, col))
            return done(now, kHoldMs);
        if (!app.walk_point(T::Room, 0, x, up) || up <= 0)
            return stop(now, "no letter above");
        if (!app.walk_point(T::Pitch, 0, x, pitch) || pitch <= 0)
            return stop(now, "no list to scroll");
        if (++tries > kTries)
            return stop(now, "no letter after " + std::to_string(kTries) + " strokes");
        stroke(now, -pitch);
    }

    void letter(int64_t now)
    {
        if (acted) {
            if (app.overlay() == Over::Jump)
                return done(now, kHoldMs);
            if (now - acted_at >= kReactMs)
                stop(now, "letter changed nothing on the screen");
            return;
        }
        int row, col;
        fx x, y, cy;
        if (!letter_cell(row, col))
            return stop(now, "no letter cell whole on screen");
        if (!app.walk_point(T::Row, row, x, y) || !app.walk_point(T::Col, col, x, cy))
            return stop(now, "no letter cell point");
        tap(now, x, y, kTapMs);
    }

    void jump(int64_t now, const Line& l)
    {
        if (acted) {
            if (app.phase() == Phase::Page && app.top() == PageId::AlbumCol)
                return done(now, kHoldMs);
            bool songs = app.hub().whole_songs();
            bool list = songs && app.overlay() == Over::None && app.phase() == Phase::Page && app.top() == PageId::Hub;
            if (list && app.hub().focus_section() == l.n)
                return done(now, kHoldMs);
            if (now - acted_at >= kReactMs)
                stop(now, app.overlay() == Over::Jump ? "the letter grid is still up"
                          : list                      ? "the list is not at letter " + l.name
                          : songs                     ? "no songs list after the pick"
                                                      : "no letter page opened");
            return;
        }
        if (app.overlay() != Over::Jump)
            return stop(now, "no letter grid up");
        if (!app.jump().has(l.n))
            return stop(now, "letter " + l.name + " is dim");
        fx x, y;
        if (app.walk_point(T::Jump, l.n, x, y))
            return tap(now, x, y, kTapMs);
        if (++tries > kTries || !reach(now, y))
            stop(now, "letter " + l.name + " not reached");
    }

    void vol_step(int64_t now, const Line& l)
    {
        if (!percent)
            return stop(now, "volume has no player state");
        if (acted) {
            int n = percent();
            bool pair = !l.flag && vol_from >= 0;
            if (l.flag ? n > goal : pair ? n <= vol_from : n < goal) {
                if (!l.flag)
                    vol_from = -1;
                return done(now, kHoldMs);
            }
            if (app.overlay() != Over::Volume)
                return stop(now, "the volume overlay closed");
            if (now - acted_at >= kReactMs && pair)
                stop(now, "volume down left the level at " + std::to_string(n) + ", not " +
                              std::to_string(vol_from));
            else if (now - acted_at >= kReactMs)
                stop(now, std::string("volume ") + (l.flag ? "up" : "down") + " changed nothing");
            return;
        }
        fx x, y, stride;
        if (app.overlay() != Over::Volume)
            return stop(now, "the volume overlay is not up");
        if (!app.walk_point(T::Volume, 2, x, stride) || !app.walk_point(T::Volume, l.flag ? 0 : 1, x, y) ||
            !app.walk_clear(x, y))
            return stop(now, "the volume overlay takes no drag now");
        fx slop = std_u(tok::touchSlop) + kOne, lead = l.flag ? y - slop : y + slop,
           to = l.flag ? lead - stride : lead + stride;
        line(x, y, x, lead, 1, true);
        line(x, lead, x, to, kSwipeFrames, true);
        line(x, to, x, to, kStillFrames, false);
        goal = percent();
        if (l.flag)
            vol_from = (int)goal;
        acted = true;
        acted_at = now;
    }

    void lyrics_line(int64_t now)
    {
        const NowPlaying& np = app.now_playing();
        if (!acted) {
            if (app.phase() != Phase::Np || app.overlay() != Over::None || app.mv_session() ||
                np.lyric_shown() == NowPlaying::kNoLyrics || app.lyrics().lines.empty())
                return stop(now, "no synced lyrics showing");
            goal = np.lyric_shown();
            until = now + kLyricLineMs;
            acted = true;
            return;
        }
        if (np.lyric_shown() != goal)
            return done(now, kHoldMs);
        if (now < until)
            return;
        log_info("funeos: walk line %d lyrics line cap %lld ms\n", lines[(size_t)at].no, (long long)kLyricLineMs);
        done(now, kHoldMs);
    }

    void offset(int64_t now)
    {
        if (acted) {
            if (app.lyrics_sheet_up())
                return done(now, kHoldMs);
            if (now - acted_at >= kReactMs)
                stop(now, "offset changed nothing on the screen");
            return;
        }
        fx x, y;
        if (!app.walk_point(T::Lyric, 0, x, y))
            return stop(now, "the lyrics sheet is not allowed here");
        tap(now, x, y, kTapMs);
    }

    void run(int64_t now)
    {
        const Line& l = lines[(size_t)at];
        bool reacting = acted && l.verb != Verb::Scroll && l.verb != Verb::Saver;
        if (app.overlay() != Over::None && l.verb != Verb::Wait && !reacting &&
            !((l.verb == Verb::Back || l.verb == Verb::VolStep) && app.overlay() == Over::Volume) &&
            !(l.verb == Verb::Jump && app.overlay() == Over::Jump) && !(l.verb == Verb::Back && app.lyrics_sheet_up()))
            return stop(now, "an overlay is up");
        switch (l.verb) {
        case Verb::Wait:
            if (until < 0)
                until = now + l.n;
            if (now >= until)
                done(now, 0);
            return;
        case Verb::Hold:
            return;
        case Verb::Home:
            return home(now, l);
        case Verb::Pivot:
            return pivot(now, l);
        case Verb::Open:
            return open(now, l);
        case Verb::Scroll:
            return scroll(now, l);
        case Verb::Play:
            return touch(now, T::Ring, "play");
        case Verb::Volume:
            return touch(now, T::Art, "volume");
        case Verb::Lyrics:
            return lyrics(now, l);
        case Verb::Quickplay:
            if (!acted && app.phase() == Phase::Home && !app.prefs().quickplay)
                return skip(now, "QUICKPLAY is off");
            return touch(now, T::Peek, "quickplay");
        case Verb::Saver:
            return saver(now);
        case Verb::Wake:
            return wake(now);
        case Verb::Back:
            return back(now);
        case Verb::NowPlaying:
            return now_playing(now);
        case Verb::Resume:
            return resume(now);
        case Verb::Repeat:
            return repeat(now);
        case Verb::QpSwipe:
            return qp_swipe(now);
        case Verb::BackSwipe:
            return back_swipe(now);
        case Verb::QpPlaying:
            return qp_playing(now);
        case Verb::LetterUp:
            return letter_up(now);
        case Verb::Letter:
            return letter(now);
        case Verb::Jump:
            return jump(now, l);
        case Verb::VolStep:
            return vol_step(now, l);
        case Verb::Offset:
            return offset(now);
        case Verb::LyricsLine:
            return lyrics_line(now);
        }
    }

    void tick(int64_t now)
    {
        if (!live)
            return;
        if (next_step < script.size() || drag.live || !drag.queued.empty()) {
            busy_at = calm_at = now;
            return;
        }
        if (now - busy_at < (more ? kStrokeGapMs : kQuietMs))
            return;
        if (resting() > now) {
            calm_at = now;
            return;
        }
        if (more ? !app.walk_calm() : !app.walk_settled(now)) {
            if (now - calm_at >= kSettleMs)
                stop(now, "the screen did not settle");
            return;
        }
        calm_at = now;
        if (hold_until >= 0) {
            next(now);
            if (!live)
                return;
        }
        run(now);
    }
};
#endif

}
