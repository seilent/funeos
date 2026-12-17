#include "devctl.h"

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../con/trust.h"
#include "labels.h"

namespace fd {

namespace {

__attribute__((used)) const char kDevctlMark[] = "FUNEOS_DEVCTL 1";

const char* const kRkWords[] = {"page",   "phase",  "overlay", "qp",   "saver", "lyrics", "mv",
                                "screen", "hold",   "play",    "pause", "key",
#ifdef FD_BOARD_A105
                                "step",
#endif
                                "rest"};
static_assert(sizeof kRkWords / sizeof kRkWords[0] == (size_t)DevRk::Rest + 1, "every record kind has a word");

const char* over_word(Over o)
{
    switch (o) {
    case Over::None:
        return "none";
    case Over::Sheet:
        return "sheet";
    case Over::Dialog:
        return "dialog";
    case Over::Jump:
        return "jump";
    case Over::Volume:
        return "volume";
    case Over::Keyboard:
        return "keyboard";
    case Over::PullDown:
        return "pulldown";
    case Over::Guard:
        return "guard";
    case Over::Adjust:
        return "adjust";
    }
    return "?";
}

const char* ev_word(Ev k)
{
    switch (k) {
    case Ev::KnobCw:
        return "knobcw";
    case Ev::KnobCcw:
        return "knobccw";
    case Ev::KnobSelect:
        return "knobselect";
    case Ev::KnobDouble:
        return "knobdouble";
    case Ev::Prev:
        return "prev";
    case Ev::PrevHold:
        return "prevhold";
    case Ev::Play:
        return "play";
    case Ev::PlayHold:
        return "playhold";
    case Ev::PlayHoldLong:
        return "playholdlong";
    case Ev::PlayDouble:
        return "playdouble";
    case Ev::Next:
        return "next";
    case Ev::NextHold:
        return "nexthold";
    case Ev::PrevHoldEnd:
        return "prevholdend";
    case Ev::NextHoldEnd:
        return "nextholdend";
    case Ev::TouchDown:
        return "touchdown";
    case Ev::TouchMove:
        return "touchmove";
    case Ev::TouchUp:
        return "touchup";
    case Ev::MediaPlay:
        return "mediaplay";
    case Ev::MediaPause:
        return "mediapause";
    case Ev::RemoteRew:
        return "remoterew";
    case Ev::RemoteFf:
        return "remoteff";
    case Ev::RemoteRewEnd:
        return "remoterewend";
    case Ev::RemoteFfEnd:
        return "remoteffend";
    case Ev::VolUp:
        return "volup";
    case Ev::VolDown:
        return "voldown";
    case Ev::PowerTap:
        return "powertap";
    case Ev::PowerHold:
        return "powerhold";
    case Ev::PowerDouble:
        return "powerdouble";
    case Ev::PowerHoldShort:
        return "powerholdshort";
    case Ev::PowerHoldShortEnd:
        return "powerholdshortend";
    case Ev::VolUpHold:
        return "voluphold";
    case Ev::VolDownHold:
        return "voldownhold";
    case Ev::VolUpRelease:
        return "voluprelease";
    case Ev::VolDownRelease:
        return "voldownrelease";
    case Ev::SelectDown:
        return "selectdown";
    case Ev::SelectUp:
        return "selectup";
    case Ev::HoldLocked:
        return "holdlocked";
    case Ev::PivotPrev:
        return "pivotprev";
    case Ev::PivotNext:
        return "pivotnext";
    case Ev::Pad:
        return "pad";
    case Ev::PadHold:
        return "padhold";
    case Ev::PadUp:
        return "padup";
    case Ev::PrevDown:
        return "prevdown";
    case Ev::PlayDown:
        return "playdown";
    case Ev::NextDown:
        return "nextdown";
    }
    return "?";
}

const char* src_word(Src s)
{
    switch (s) {
    case Src::Board:
        return "board";
    case Src::Remote:
        return "remote";
    case Src::Avrcp:
        return "avrcp";
    }
    return "?";
}

__attribute__((format(printf, 4, 5))) void fill(char* buf, size_t cap, size_t& n, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(n < cap ? buf + n : nullptr, n < cap ? cap - n : 0, fmt, ap);
    va_end(ap);
    if (w > 0)
        n += (size_t)w;
}

bool num(const char* s, long lo, long hi, long& out)
{
    char* end = nullptr;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (!*s || *end || errno || v < lo || v > hi)
        return false;
    out = v;
    return true;
}

bool mark(const char* s, uint32_t& epoch, uint32_t& seq)
{
    const char* colon = strchr(s, ':');
    if (!colon || colon == s || colon - s > 8 || !colon[1] || strlen(colon + 1) > 10)
        return false;
    uint32_t ev = 0;
    for (const char* p = s; p < colon; p++) {
        uint32_t d;
        if (*p >= '0' && *p <= '9')
            d = (uint32_t)(*p - '0');
        else if (*p >= 'a' && *p <= 'f')
            d = (uint32_t)(*p - 'a' + 10);
        else if (*p >= 'A' && *p <= 'F')
            d = (uint32_t)(*p - 'A' + 10);
        else
            return false;
        ev = ev << 4 | d;
    }
    uint64_t sv = 0;
    for (const char* p = colon + 1; *p; p++) {
        if (*p < '0' || *p > '9')
            return false;
        sv = sv * 10 + (uint64_t)(*p - '0');
    }
    if (sv > UINT32_MAX)
        return false;
    epoch = ev;
    seq = (uint32_t)sv;
    return true;
}

}

DevCtl::DevCtl(App& app, const std::string& run_dir, const std::string& dev_dir)
    : app_(app), dir_(run_dir + "/devctl"), flag_(dev_dir + "/devctl"), srv_(kDevSock, kDevSlots, kDevReqMs)
{
}

bool DevCtl::flag()
{
    int f = con::open_trusted(flag_, getuid(), true);
    bool want = f >= 0;
    if (f >= 0) {
        ::close(f);
    } else if (errno != ENOENT) {
        struct stat st;
        if (lstat(flag_.c_str(), &st) == 0)
            fprintf(stderr, "funeos: devctl: dev/devctl refused: mode %o uid %u\n", (unsigned)(st.st_mode & 07777),
                    (unsigned)st.st_uid);
        else
            fprintf(stderr, "funeos: devctl: dev/devctl refused: %s\n", strerror(errno));
    }
    if (want && access(con::Paths{}.helper().c_str(), F_OK) == 0) {
        fprintf(stderr, "funeos: devctl: dev/devctl refused on a funeCON image\n");
        want = false;
    }
    bool was = armed_;
    if (want && !armed_)
        arm();
    else if (!want && armed_)
        disarm();
    return armed_ && !was;
}

void DevCtl::arm()
{
    if (mkdir(dir_.c_str(), 0700) != 0 && errno != EEXIST) {
        fprintf(stderr, "funeos: devctl: %s: %s\n", dir_.c_str(), strerror(errno));
        return;
    }
    std::string err;
    if (!srv_.open(dir_, err)) {
        fprintf(stderr, "funeos: devctl: %s\n", err.c_str());
        return;
    }
    ring_ = std::make_unique<Rec[]>(kDevRing);
    out_ = std::make_unique<char[]>(kDevReserve);
    timespec ts{};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    uint64_t ns = (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
    epoch_ = (uint32_t)(ns ^ (ns >> 32)) ^ (uint32_t)getpid();
    if (!epoch_)
        epoch_ = 1;
    seq_ = 0;
    for (Wait& w : waits_)
        w = Wait{};
    seen_ = look();
    rest_said_ = false;
    quiet_until_ = -1;
    frame_ = 0;
    asm volatile("" : : "r"(kDevctlMark));
    armed_ = true;
}

void DevCtl::disarm()
{
    if (!armed_)
        return;
    srv_.close();
    if (rmdir(dir_.c_str()) != 0 && errno != ENOENT)
        fprintf(stderr, "funeos: devctl: %s not removed: %s\n", dir_.c_str(), strerror(errno));
    for (Wait& w : waits_)
        w = Wait{};
    ring_.reset();
    out_.reset();
    armed_ = false;
}

DevCtl::Seen DevCtl::look() const
{
    Seen s;
    s.phase = app_.phase();
    s.top = app_.top();
    s.depth = app_.depth();
    s.over = app_.overlay();
    s.qp = app_.quickplay_front();
    s.saver = app_.saver_shown();
    s.lyrics = app_.now_playing().lyrics_shown();
    s.mv = app_.mv_session();
    s.screen = app_.screen_on();
    s.hold = hold && hold();
    s.playing = playing && playing();
    return s;
}

void DevCtl::put(DevRk kind, int64_t now, int32_t a, int32_t b, uint64_t key, const char* word)
{
    seq_++;
    Rec& r = ring_[seq_ % kDevRing];
    r = {seq_, kind, frame_, now, a, b, key, word};
    rest_said_ = kind == DevRk::Rest;
    for (Wait& w : waits_)
        if (w.fd >= 0 && w.kind == kind && (int32_t)(seq_ - w.after) > 0) {
            int fd = w.fd;
            w = Wait{};
            answer(fd, rec_line(r, out_.get(), kDevReserve, 0));
        }
}

void DevCtl::key(const Event& e, int64_t now, uint32_t frame)
{
    if (!armed_ || e.kind == Ev::TouchDown || e.kind == Ev::TouchMove || e.kind == Ev::TouchUp)
        return;
    frame_ = frame;
    put(DevRk::Key, now, (int32_t)e.src, 0, (uint64_t)e.pressed(), ev_word(e.kind));
}

void DevCtl::pass(int64_t now, uint32_t frame, bool blind)
{
    if (!armed_)
        return;
    frame_ = frame;
    if (quiet_until_ >= 0 && now >= quiet_until_)
        quiet_until_ = -1;
    Seen s = look();
    if (s.top != seen_.top || s.depth != seen_.depth)
        put(DevRk::Page, now, (int32_t)s.depth, 0, 0, app_.page_name());
    if (s.phase != seen_.phase)
        put(DevRk::Phase, now, 0, 0, 0, phase_name(s.phase));
    if (s.over != seen_.over)
        put(DevRk::Overlay, now, 0, 0, 0, over_word(s.over));
    if (s.qp != seen_.qp)
        put(DevRk::Qp, now, 0, 0, 0, s.qp ? "front" : "rest");
    if (s.saver != seen_.saver)
        put(DevRk::Saver, now, 0, 0, 0, s.saver ? "on" : "off");
    if (s.lyrics != seen_.lyrics)
        put(DevRk::Lyrics, now, 0, 0, 0, s.lyrics ? "on" : "off");
    if (s.mv != seen_.mv)
        put(DevRk::Mv, now, 0, 0, 0, s.mv ? "on" : "off");
    if (s.screen != seen_.screen)
        put(DevRk::Screen, now, 0, 0, 0, s.screen ? "on" : "off");
    if (s.hold != seen_.hold)
        put(DevRk::Hold, now, 0, 0, 0, s.hold ? "on" : "off");
    if (s.playing != seen_.playing)
        put(s.playing ? DevRk::Play : DevRk::Pause, now, 0, 0, 0, nullptr);
    seen_ = s;
    bool rest = !blind && !s.hold && app_.held_inputs() == 0 && !app_.np_waiting() &&
                (app_.walk_calm() ? app_.walk_settled(now) : !app_.animating());
    if (rest && !rest_said_)
        put(DevRk::Rest, now, 0, 0, 0, nullptr);
}

size_t DevCtl::head(char* at, size_t room) const
{
    size_t n = 0;
    fill(at, room, n, "%08x:%u", epoch_, seq_);
    return n;
}

size_t DevCtl::rec_line(const Rec& r, char* at, size_t room, size_t n) const
{
    fill(at, room, n, "%08x:%u %s %u %lld", epoch_, r.seq, kRkWords[(size_t)r.kind], r.frame, (long long)r.ms);
    if (quiet_until_ >= 0) {
        if (r.kind == DevRk::Page)
            fill(at, room, n, " %d", (int)r.a);
        else if (r.kind == DevRk::Key)
            fill(at, room, n, " %d %lld", (int)r.a, (long long)r.key);
        fill(at, room, n, "\n");
        return n;
    }
    switch (r.kind) {
    case DevRk::Page:
        fill(at, room, n, " %s %d", r.word, (int)r.a);
        break;
    case DevRk::Key:
        fill(at, room, n, " %s %s %lld", r.word, src_word((Src)r.a), (long long)r.key);
        break;
    case DevRk::Phase:
    case DevRk::Overlay:
    case DevRk::Qp:
    case DevRk::Saver:
    case DevRk::Lyrics:
    case DevRk::Mv:
    case DevRk::Screen:
    case DevRk::Hold:
        fill(at, room, n, " %s", r.word);
        break;
#ifdef FD_BOARD_A105
    case DevRk::Step:
        fill(at, room, n, " %d", (int)r.a);
        break;
#endif
    case DevRk::Play:
    case DevRk::Pause:
    case DevRk::Rest:
        break;
    }
    fill(at, room, n, "\n");
    return n;
}

const DevCtl::Rec* DevCtl::find(DevRk kind, uint32_t after) const
{
    uint32_t oldest = seq_ >= kDevRing ? seq_ - (uint32_t)kDevRing + 1 : 1;
    uint32_t s = (int32_t)(after + 1 - oldest) > 0 ? after + 1 : oldest;
    for (; (int32_t)(seq_ - s) >= 0; s++) {
        const Rec& r = ring_[s % kDevRing];
        if (r.kind == kind)
            return &r;
    }
    return nullptr;
}

int DevCtl::behind(uint32_t after) const
{
    uint32_t oldest = seq_ >= kDevRing ? seq_ - (uint32_t)kDevRing + 1 : 1;
    int32_t d = (int32_t)(oldest - (after + 1));
    return d > 0 ? d : 0;
}

void DevCtl::answer(int fd, size_t n)
{
    for (Wait& w : waits_)
        if (w.fd == fd)
            w = Wait{};
    if (n >= kDevReserve) {
        size_t m = head(out_.get(), kDevReserve);
        fill(out_.get(), kDevReserve, m, " err big %zu\n", n);
        n = m;
    }
    srv_.answer(fd, out_.get(), n, false);
}

void DevCtl::say(int fd, const char* text)
{
    size_t n = head(out_.get(), kDevReserve);
    fill(out_.get(), kDevReserve, n, " %s\n", text);
    answer(fd, n);
}

void DevCtl::read(int fd, int64_t now)
{
    char line[kCtlLineMax + 2];
    size_t n = 0;
    int r = srv_.read_raw(fd, line, sizeof line - 1, n);
    if (r < 0) {
        for (Wait& w : waits_)
            if (w.fd == fd)
                w = Wait{};
        return;
    }
    if (r == 0)
        return;
    if (n > kCtlLineMax)
        return say(fd, "err usage");
    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
        n--;
    line[n] = 0;
    serve(fd, line, n, now);
}

void DevCtl::serve(int fd, const char* text, size_t len, int64_t now)
{
    char line[kCtlLineMax + 1];
    memcpy(line, text, len + 1);
    const char* w[8] = {};
    size_t c = 0;
    for (char* p = strtok(line, " \t"); p; p = strtok(nullptr, " \t")) {
        if (c == 8)
            return say(fd, "err usage");
        w[c++] = p;
    }
    if (!c)
        return say(fd, "err usage");
    char* out = out_.get();
    size_t n = head(out, kDevReserve);
    if (!strcmp(w[0], "get") && c == 2) {
        if (!strcmp(w[1], "seq")) {
            fill(out, kDevReserve, n, "\n");
            return answer(fd, n);
        }
        if (quiet(now))
            return say(fd, "err quiet");
        if (!strcmp(w[1], "state")) {
            std::string s = state_line(app_);
            while (!s.empty() && s.back() == '\n')
                s.pop_back();
            fill(out, kDevReserve, n, " %s\n", s.c_str());
            return answer(fd, n);
        }
        if (!strcmp(w[1], "label")) {
            fill(out, kDevReserve, n, " %s\n", stats_label(app_, now).c_str());
            return answer(fd, n);
        }
#ifdef FD_BOARD_A105
        if (!strcmp(w[1], "style")) {
            fill(out, kDevReserve, n, " %s\n", app_.style_state().c_str());
            return answer(fd, n);
        }
#endif
        if (!strcmp(w[1], "playing"))
            return say(fd, playing && playing() ? "play" : "pause");
        if (!strcmp(w[1], "hold"))
            return say(fd, hold && hold() ? "on" : "off");
        return say(fd, "err usage");
    }
#ifdef FD_BOARD_A105
    if (!strcmp(w[0], "step") && c == 2) {
        long k = 0;
        if (!num(w[1], step_go + 1, step_go + 1, k))
            return say(fd, "err usage");
        if (app_.style_state().find(" settled 1") == std::string::npos)
            return say(fd, "err busy");
        step_go = (int)k;
        log_info("funeos: auto list step %d released\n", step_go);
        return say(fd, "ok");
    }
#endif
    if (!strcmp(w[0], "quiet")) {
        long ms = 0;
        if (c == 3 && !strcmp(w[1], "on") && num(w[2], 1, kDevWaitMaxMs, ms)) {
            quiet_until_ = now + ms;
            return say(fd, "ok");
        }
        if (c == 2 && !strcmp(w[1], "off")) {
            quiet_until_ = -1;
            return say(fd, "ok");
        }
        return say(fd, "err usage");
    }
    uint32_t epoch = epoch_, after = seq_;
    if (!strcmp(w[0], "events")) {
        if (c != 3 || strcmp(w[1], "after") || !mark(w[2], epoch, after))
            return say(fd, "err usage");
        if (epoch != epoch_)
            return say(fd, "err epoch");
        if ((int32_t)(after - seq_) > 0)
            return say(fd, "err seq");
        int lost = behind(after);
        uint32_t s = lost ? after + 1 + (uint32_t)lost : after + 1;
        fill(out, kDevReserve, n, " events %u lost %d\n", (unsigned)(seq_ - s + 1), lost);
        for (; (int32_t)(seq_ - s) >= 0; s++)
            n = rec_line(ring_[s % kDevRing], out, kDevReserve, n);
        return answer(fd, n);
    }
    if (!strcmp(w[0], "wait")) {
        if (c != 3 && c != 5)
            return say(fd, "err usage");
        size_t k = 0;
        while (k <= (size_t)DevRk::Rest && strcmp(w[1], kRkWords[k]))
            k++;
        long ms = 0;
        if (k > (size_t)DevRk::Rest || (c == 5 && (strcmp(w[2], "after") || !mark(w[3], epoch, after))) ||
            !num(w[c - 1], 1, kDevWaitMaxMs, ms))
            return say(fd, "err usage");
        if (epoch != epoch_)
            return say(fd, "err epoch");
        if ((int32_t)(after - seq_) > 0)
            return say(fd, "err seq");
        DevRk kind = (DevRk)k;
        if (int lost = behind(after)) {
            fill(out, kDevReserve, n, " lost %d\n", lost);
            return answer(fd, n);
        }
        if (const Rec* r = find(kind, after))
            return answer(fd, rec_line(*r, out, kDevReserve, 0));
        for (const Wait& x : waits_)
            if (x.fd == fd)
                return say(fd, "err busy");
        for (Wait& x : waits_)
            if (x.fd < 0) {
                x = {fd, kind, after};
                srv_.extend(fd, now + ms);
                return;
            }
        return say(fd, "err busy");
    }
    say(fd, "err usage");
}

void DevCtl::expire(int64_t now)
{
    if (!armed_)
        return;
    srv_.expire(now, [&](int fd) {
        for (const Wait& w : waits_)
            if (w.fd == fd)
                return say(fd, "timeout");
    });
}

int64_t DevCtl::next_at() const
{
    if (!armed_)
        return -1;
    int64_t t = srv_.next_at();
    if (quiet_until_ >= 0 && (t < 0 || quiet_until_ < t))
        t = quiet_until_;
    return t;
}

}
