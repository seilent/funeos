#include "devctl.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/input.h>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utility>

#include "../bt/spawn.h"
#include "../con/trust.h"
#include "../core/logevent.h"
#include "../lib/search.h"
#include "labels.h"

namespace fd {

namespace {

__attribute__((used)) const char kDevctlMark[] = "FUNEOS_DEVCTL 1";

const char* const kRkWords[] = {"page", "phase", "overlay", "qp",   "saver", "lyrics", "mv",  "screen", "hold",
                                "play", "pause", "key",     "rest", "hit",   "scroll", "ask", "cut"};
static_assert(sizeof kRkWords / sizeof kRkWords[0] == (size_t)DevRk::Cut + 1, "every record kind has a word");

const char* const kClsWords[] = {"power", "usb", "fw", "data", "net", "bt", "vol", "chg", "lock", "sys", "ask"};
constexpr int kClsCount = (int)(sizeof kClsWords / sizeof kClsWords[0]);
constexpr int64_t kWadbFirstMs = 8000;
constexpr const char* kDevLockOwner = "/tmp/funeos-devlock/owner";

bool lock_owner(char (&to)[64])
{
    int f = ::open(kDevLockOwner, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    ssize_t n = f < 0 ? -1 : ::read(f, to, sizeof to - 1);
    if (f >= 0)
        ::close(f);
    to[std::max<ssize_t>(n, 0)] = 0;
    return n > 0;
}

int low_step() { return scale_n(1, fa::kMaxVolume); }

const char* const kHitWords[] = {"up", "down", "refused", "dropped", "held", "dragged"};

struct KeyName {
    const char* name;
    int code;
    Ev ev;
};

const KeyName kKeys[] = {
    {"play", board::kKeyPlay, Ev::Play},         {"prev", board::kKeyPrev, Ev::Prev},
    {"next", board::kKeyNext, Ev::Next},         {"power", board::kKeyPower, Ev::PowerTap},
    {"volup", board::kKeyVolUp, Ev::VolUp},      {"voldown", board::kKeyVolDown, Ev::VolDown},
    {"hold", board::kHoldKey, Ev::HoldLocked},   {"ring.cw", board::kKeyRingCw, Ev::KnobCw},
    {"ring.ccw", board::kKeyRingCcw, Ev::KnobCcw},
};

const KeyName* key_named(const char* w)
{
    for (const KeyName& k : kKeys)
        if (!strcmp(w, k.name))
            return &k;
    return nullptr;
}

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
    case Over::Picker:
        return "picker";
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
    case Ev::PlayUp:
        return "playup";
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

void cls_text(uint16_t c, char* buf, size_t cap)
{
    size_t n = 0;
    buf[0] = 0;
    if (c & kClsUnclassed) {
        fill(buf, cap, n, "unclassed");
        return;
    }
    for (int i = 0; i < kClsCount; i++)
        if (c & (1u << i))
            fill(buf, cap, n, "%s%s", n ? "," : "", kClsWords[i]);
    if (!n)
        fill(buf, cap, n, "ui");
}

uint16_t cls_bit(const char* w)
{
    for (int i = 0; i < kClsCount; i++)
        if (!strcmp(w, kClsWords[i]))
            return (uint16_t)(1u << i);
    return 0;
}

bool hold_ev(Ev k)
{
    return k == Ev::PowerHold || k == Ev::PowerHoldShort || k == Ev::PlayHoldLong || k == Ev::PlayHold ||
           k == Ev::PrevHold || k == Ev::NextHold || k == Ev::VolUpHold || k == Ev::VolDownHold;
}

bool touch_ev(Ev k) { return k == Ev::TouchDown || k == Ev::TouchMove || k == Ev::TouchUp; }

bool key_lease(DevLk k) { return k == DevLk::Key || k == DevLk::Knob; }

Ev press_key(Ev k)
{
    switch (k) {
    case Ev::PrevDown:
        return Ev::Prev;
    case Ev::PlayDown:
        return Ev::Play;
    case Ev::NextDown:
        return Ev::Next;
    default:
        return key_of(k);
    }
}

size_t scope_len(const char* id)
{
    const char* d = strchr(id, '.');
    if (d && (!strncmp(id, "page.", 5) || !strncmp(id, "dialog.", 7)))
        d = strchr(d + 1, '.');
    return d ? (size_t)(d - id) : strlen(id);
}

}

DevCtl::DevCtl(App& app, Input& in, const std::string& run_dir, const std::string& dev_dir)
    : app_(app), in_(in), dir_(run_dir + "/devctl"), flag_(dev_dir + "/devctl"), dev_(dev_dir),
      lease_path_(run_dir + "/devctl/lease"), helper_(con::Paths{}.helper()), srv_(kDevSock, kDevSlots, kDevReqMs)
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
    if (want && access(helper_.c_str(), F_OK) == 0) {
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

void DevCtl::wadb()
{
    static const std::string dir = "/data/funeos-wadb", prog = dir + "/funeos-wadb", key = dir + "/key";
    struct stat st;
    if (lstat(dir.c_str(), &st) != 0)
        return;
    bool ok = S_ISDIR(st.st_mode) && st.st_uid == 0 && getuid() == 0 && !(st.st_mode & 022);
    char line[64] = {}, peer[16] = {}, own[16] = {}, more = 0;
    for (const std::string& path : {prog, key, dir + "/auto"}) {
        int f = ok ? con::open_trusted(path, 0, true) : -1;
        if (f < 0) {
            if (ok && errno == ENOENT && access((dir + "/auto").c_str(), F_OK) != 0)
                return;
            fprintf(stderr, "funeos: wadb: %s refused\n", ok ? path.c_str() : dir.c_str());
            return;
        }
        if (path.back() == 'o' && ::read(f, line, sizeof line - 1) < 0)
            line[0] = 0;
        ::close(f);
    }
    in_addr a, b;
    if (sscanf(line, "%15[0-9.] %15[0-9.]%c", peer, own, &more) < 2 || (more && more != '\n') ||
        inet_pton(AF_INET, peer, &a) != 1 || inet_pton(AF_INET, own, &b) != 1) {
        fprintf(stderr, "funeos: wadb: %s/auto not read\n", dir.c_str());
        return;
    }
    const std::string first = dir + "/first.sh";
    int g = con::open_trusted(first, 0, true);
    if (g >= 0) {
        ::close(g);
        std::string out;
        bool cut = false;
        int rc = spawn_for({"/bin/sh", first}, kWadbFirstMs, nullptr, out, cut);
        if (rc != 0) {
            fprintf(stderr, "funeos: wadb: first.sh ended with %d%s, no start\n", rc, cut ? " at its limit" : "");
            return;
        }
    } else if (errno != ENOENT) {
        fprintf(stderr, "funeos: wadb: %s refused\n", first.c_str());
        return;
    }
    if (spawn_wait({"/bin/sh", "-c", "\"$0\" \"$@\" > /data/funeos-wadb/out 2>&1 &", prog, peer, key, "0", own}) != 0) {
        fprintf(stderr, "funeos: wadb: no start\n");
        return;
    }
    app_.wifi_on_from(0);
    log_event("funeos: wadb: asked to start, wi-fi stays on\n");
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
    els_ = std::make_unique<DevEl[]>(kDevEls + 1);
    timespec ts{};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    uint64_t ns = (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
    epoch_ = (uint32_t)(ns ^ (ns >> 32)) ^ (uint32_t)getpid();
    if (!epoch_)
        epoch_ = 1;
    seq_ = held_ = told_ = 0;
    for (Wait& w : waits_)
        w = Wait{};
    seen_ = look();
    drop_lease();
    rest_said_ = cut_touch_ = foreign_ = style_up_ = false;
    char id[kDevIdMax];
    DevTree::style_did(app_, style_n_, id, sizeof id);
    cut_press_ = -1;
    scroll_scope_[0] = 0;
    scroll_at_ = INT64_MIN;
    quiet_until_ = -1;
    frame_ = 0;
    asm volatile("" : : "r"(kDevctlMark));
    armed_ = true;
    found_lease();
}

void DevCtl::disarm()
{
    if (!armed_)
        return;
    sound_end("the control is off");
    if (lease_.kind != DevLk::None) {
        if (lease_.node >= 0)
            in_.lease_cut(lease_.node, last_now_, nullptr);
        if (lease_.tnode >= 0)
            in_.lease_cut(lease_.tnode, last_now_, nullptr);
        if (lease_.knode >= 0)
            in_.lease_cut(lease_.knode, last_now_, nullptr);
        if (lease_.down) {
            app_.touch_lost(last_now_);
            DevTree::touch_cut(app_, lease_.at);
        }
        lease_ups();
        lease_file(false);
        drop_lease();
    }
    srv_.close();
    cut_fd_ = -1;
    cut_on_ = false;
    if (rmdir(dir_.c_str()) != 0 && errno != ENOENT)
        fprintf(stderr, "funeos: devctl: %s not removed: %s\n", dir_.c_str(), strerror(errno));
    for (Wait& w : waits_)
        w = Wait{};
    ring_.reset();
    out_.reset();
    els_.reset();
    armed_ = false;
}

DevCtl::Seen DevCtl::look() const
{
    Seen s;
    s.phase = app_.phase();
    s.top = app_.top();
    s.depth = app_.depth();
    s.over = app_.overlay();
    s.edit = s.over == Over::PullDown && app_.pulldown().editing();
    s.qp = app_.quickplay_front();
    s.saver = app_.saver_shown();
    s.lyrics = app_.now_playing().lyrics_shown();
    s.mv = app_.mv_session();
    s.screen = app_.screen_on();
    s.hold = hold && hold();
    s.playing = playing && playing();
    s.ask = DevTree::ask(app_);
    return s;
}

void DevCtl::put(DevRk kind, int64_t now, int32_t a, int32_t b, uint64_t key, const char* word, const char* id)
{
    seq_++;
    if (held_ < (uint32_t)kDevRing)
        held_++;
    Rec& r = ring_[seq_ % kDevRing];
    r.seq = seq_;
    r.kind = kind;
    r.frame = frame_;
    r.ms = now;
    r.a = a;
    r.b = b;
    r.key = key;
    r.word = word;
    snprintf(r.id, sizeof r.id, "%s", id ? id : "");
    rest_said_ = kind == DevRk::Rest;
    for (Wait& w : waits_)
        if (w.fd >= 0 && w.kind == kind && (int32_t)(seq_ - w.after) > 0) {
            int fd = w.fd;
            w = Wait{};
            told_ = seq_;
            answer(fd, rec_line(r, out_.get(), kDevReserve, 0));
        }
}

void DevCtl::key(const Event& e, int64_t now, uint32_t frame)
{
    if (!armed_ || touch_ev(e.kind))
        return;
    frame_ = frame;
    bool m = has_key() && lease_ev(e) && e.pressed() >= lease_.at && e.pressed() <= lease_.until &&
             !press_end(e.kind) && e.kind != Ev::SelectDown;
    int mark = !m ? 0 : lease_.kind == DevLk::Knob && lease_second(e) ? 2 : 1;
    put(DevRk::Key, now, (int32_t)e.src, mark, (uint64_t)e.pressed(), ev_word(e.kind));
}

void DevCtl::hit(bool down, int64_t now, uint32_t frame)
{
    if (!armed_)
        return;
    frame_ = frame;
    char id[kDevIdMax];
    if (!DevTree::pressed(app_, id, sizeof id))
        snprintf(id, sizeof id, "none");
    if (DevTree::styled(app_) && strncmp(id, "kbd.", 4)) {
        style_note(now);
        style_up_ = !down;
        if (!down)
            return;
        style_name(id);
    }
    put(DevRk::Hit, now, down ? 1 : 0, mine(id, false), 0, nullptr, shown(id));
}

const char* DevCtl::style_name(char* id) const
{
    for (const char* want : {lease_.id, lease_.id2})
        if (size_t n = strlen(id); lease_.kind != DevLk::None && !strncmp(want, id, n) && want[n] == '~')
            return strcpy(id, want);
    return id;
}

void DevCtl::style_note(int64_t now)
{
    char id[kDevIdMax] = "none";
    uint32_t n = style_n_;
    style::DevDid did = (style::DevDid)DevTree::style_did(app_, n, id, sizeof id);
    bool more = n != std::exchange(style_n_, n);
    style_name(id);
    if (more && (did == style::DevDid::Hold || did == style::DevDid::Drag))
        put(DevRk::Hit, now, did == style::DevDid::Hold ? 4 : 5, mine(id, false), 0, nullptr, shown(id));
    if (!std::exchange(style_up_, false))
        return;
    const char* at = more && did == style::DevDid::Tap ? id : "none";
    put(DevRk::Hit, now, 0, mine(at, false), 0, nullptr, shown(at));
}

void DevCtl::blind(int64_t now)
{
    if (!armed_)
        return;
    const char* id = lease_.pair && !key_lease(lease_.kind) && lease_.downs ? lease_.id2 : lease_.id;
    put(DevRk::Hit, now, 3, mine(id, false), 0, "blind", shown(id));
    if (lease_.pair)
        lease_dead("blind");
}

void DevCtl::pass(int64_t now, uint32_t frame, bool blind)
{
    if (!armed_)
        return;
    frame_ = frame;
    last_now_ = now;
    if (quiet_until_ >= 0 && now >= quiet_until_)
        quiet_until_ = -1;
    if (blocked && blocked() && lease_.kind != DevLk::None && !lease_.dead) {
        lease_dead("refused");
        refuse(now, "sound", lease_.id);
    }
    if (style_up_ || DevTree::styled(app_))
        style_note(now);
    Seen s = look();
    if (s.top != seen_.top || s.depth != seen_.depth)
        put(DevRk::Page, now, (int32_t)s.depth, 0, 0, app_.page_name());
    if (s.phase != seen_.phase)
        put(DevRk::Phase, now, 0, 0, 0, phase_name(s.phase));
    if (s.over != seen_.over || s.edit != seen_.edit)
        put(DevRk::Overlay, now, 0, 0, 0, s.edit ? "pulledit" : over_word(s.over));
    if (s.ask != seen_.ask)
        put(DevRk::Ask, now, 0, 0, 0, s.ask ? s.ask : "none");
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
    const char* scope = DevTree::scope_of(app_);
    int64_t off = DevTree::scroll(app_, scope);
    if (strcmp(scope, scroll_scope_)) {
        snprintf(scroll_scope_, sizeof scroll_scope_, "%s", scope);
        scroll_at_ = off;
    } else if (off != INT64_MIN && scroll_at_ != INT64_MIN && off != scroll_at_) {
        int64_t d = off - scroll_at_;
        scroll_at_ = off;
        Rec& last = ring_[seq_ % kDevRing];
        if (held_ && last.kind == DevRk::Scroll && !strcmp(last.id, scope) && (int32_t)(last.seq - told_) > 0) {
            last.key = (uint64_t)((int64_t)last.key + d);
            last.ms = now;
            last.frame = frame;
            last.b = mine(scope, true);
        } else {
            put(DevRk::Scroll, now, 0, mine(scope, true), (uint64_t)d, nullptr, scope);
        }
    }
    if ((lease_.kind == DevLk::Key || (lease_.kind == DevLk::Knob && now > lease_.until)) && !lease_.dead) {
        bool down = false, pending = false;
        watch_key(now, down, pending);
        if (lease_.post >= 0 && now > lease_.post && !pair_open()) {
            if (down || pending) {
                lease_dead("deadline");
            } else {
                int fd = lease_.fd;
                lease_file(false);
                drop_lease();
                if (fd >= 0) {
                    size_t n = head(out_.get(), kDevReserve);
                    fill(out_.get(), kDevReserve, n, " ended %08x:%u\n", epoch_, seq_);
                    answer(fd, n);
                }
            }
        }
    }
    rest_now_ = !blind && !s.hold && app_.held_inputs() == 0 && !app_.np_waiting() &&
                DevTree::still(app_, scope, now) && (!app_.walk_calm() || app_.walk_settled(now));
    if (rest_now_ && (!rest_said_ || strcmp(ring_[seq_ % kDevRing].id, scope)))
        put(DevRk::Rest, now, 0, 0, 0, nullptr, scope);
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
        else if (r.kind == DevRk::Hit)
            fill(at, room, n, " %d %d", (int)r.a, (int)r.b);
        else if (r.kind == DevRk::Key)
            fill(at, room, n, " %d %lld %d %s", (int)r.a, (long long)r.key, (int)r.b, r.word);
        else if (r.kind == DevRk::Scroll)
            fill(at, room, n, " %lld %d", (long long)(int64_t)r.key, (int)r.b);
        fill(at, room, n, "\n");
        return n;
    }
    switch (r.kind) {
    case DevRk::Page:
        fill(at, room, n, " %s %d", r.word, (int)r.a);
        break;
    case DevRk::Key:
        fill(at, room, n, " %s %s %lld %d", r.word, src_word((Src)r.a), (long long)r.key, (int)r.b);
        break;
    case DevRk::Phase:
    case DevRk::Overlay:
    case DevRk::Ask:
    case DevRk::Qp:
    case DevRk::Saver:
    case DevRk::Lyrics:
    case DevRk::Mv:
    case DevRk::Screen:
    case DevRk::Hold:
        fill(at, room, n, " %s", r.word);
        break;
    case DevRk::Hit:
        if (r.a == 2)
            fill(at, room, n, " refused %s %s", r.word, r.id);
        else if (r.a == 3)
            fill(at, room, n, " dropped %s %s", r.word, r.id[0] ? r.id : "none");
        else
            fill(at, room, n, " %s %s", kHitWords[r.a], r.id);
        break;
    case DevRk::Scroll:
        fill(at, room, n, " %s %lld", r.id, (long long)(int64_t)r.key);
        break;
    case DevRk::Rest:
        fill(at, room, n, " %s", r.id[0] ? r.id : "-");
        break;
    case DevRk::Cut:
        fill(at, room, n, " %s %s", r.word, r.id[0] ? r.id : "-");
        break;
    case DevRk::Play:
    case DevRk::Pause:
        break;
    }
    fill(at, room, n, "\n");
    return n;
}

size_t DevCtl::el_line(const DevEl& e, char* at, size_t room, size_t n) const
{
    int rx = 0, ry = 0;
    touch_from_px(in_.touch_cal_now(), e.px, e.py, rx, ry);
    char cls[96];
    cls_text(e.cls, cls, sizeof cls);
    fill(at, room, n, "%s %d %d %d %d %d %d %s ", e.id, e.rect.x0, e.rect.y0, e.rect.x1, e.rect.y1, rx, ry, cls);
    static const char* const kFlags[] = {"clip", "on", "off", "focus", "nohit", "nopress"};
    size_t f0 = n;
    for (int i = 0; i < 6; i++)
        if (e.flags & (1u << i))
            fill(at, room, n, "%s%s", n > f0 ? "," : "", kFlags[i]);
    if (n == f0)
        fill(at, room, n, "-");
    char text[kDevTextMax];
    size_t t = 0;
    for (; t + 1 < sizeof text && e.text[t]; t++)
        text[t] = (unsigned char)e.text[t] < 0x20 || e.text[t] == 0x7f ? '?' : e.text[t];
    text[t] = 0;
    fill(at, room, n, " %s\n", text);
    return n;
}

const DevCtl::Rec* DevCtl::find(DevRk kind, uint32_t after) const
{
    uint32_t oldest = seq_ - held_ + 1;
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
    uint32_t oldest = seq_ - held_ + 1;
    int32_t d = (int32_t)(oldest - (after + 1));
    return d > 0 ? d : 0;
}

void DevCtl::answer(int fd, size_t n, bool keep)
{
    for (Wait& w : waits_)
        if (w.fd == fd)
            w = Wait{};
    if (n >= kDevReserve) {
        size_t m = head(out_.get(), kDevReserve);
        fill(out_.get(), kDevReserve, m, " err big %zu\n", n);
        n = m;
    }
    bool kept = srv_.answer(fd, out_.get(), n, keep) && keep;
    if (!kept && fd == cut_fd_)
        cut_fd_ = -1;
    if (!kept && fd == lease_.fd) {
        lease_.fd = -1;
        lease_dead("gone");
    }
}

void DevCtl::say(int fd, const char* text, bool keep)
{
    size_t n = head(out_.get(), kDevReserve);
    fill(out_.get(), kDevReserve, n, " %s\n", text);
    answer(fd, n, keep);
}

bool DevCtl::flagged(const char* name) const
{
    char p[256];
    snprintf(p, sizeof p, "%s/%s", dev_.c_str(), name);
    return access(p, F_OK) == 0;
}

int DevCtl::vol_cap() const
{
#ifdef FD_BOARD_V1
    return 0;
#else
    return 60;
#endif
}

void DevCtl::drop_lease()
{
    lease_ = Lease{};
    if (limit)
        limit(-1);
}

bool DevCtl::sound_fit() const
{
    char now[64];
    bool same = lock_owner(now) && (!sound_ || !volume || volume() <= 0 || !strcmp(now, sound_owner_));
    return same && sound && jack && jack();
}

void DevCtl::sound_on(int64_t now)
{
    if (!sound_ || !volume || volume() <= 0)
        lock_owner(sound_owner_);
    if (!sound_ && sound)
        sound(true);
    sound_ = true;
    sound_seen_ = now;
    sound_until_ = now + kDevSoundMs;
}

void DevCtl::sound_look(int64_t now)
{
    if (!sound_)
        return;
    int vol = volume ? volume() : 0;
    bool due = vol > 0 && now >= sound_seen_ + kDevSoundLookMs;
    if (due)
        sound_seen_ = now;
    if (vol > low_step())
        sound_end("above the lowest step");
    else if (vol > 0 && !(jack && jack()))
        sound_end("the output is not the jack");
    else if (due && !sound_fit())
        sound_end("the device lock changed");
    else if (now >= sound_until_)
        sound_end("no command in 60 s");
}

void DevCtl::sound_end(const char* why)
{
    if (!sound_)
        return;
    if (volume && volume() > 0)
        log_event("funeos: devctl: volume to 0, %s\n", why);
    sound_ = false;
    if (sound)
        sound(false);
}

int DevCtl::mine(const char* id, bool scope) const
{
    bool keys = key_lease(lease_.kind);
    if (lease_.kind == DevLk::None || (keys && (scope || !lease_.pair)) || !strcmp(id, "none"))
        return 0;
    if (!scope && !lease_.pan) {
        if (!keys && !strcmp(id, lease_.id))
            return 1;
        return lease_.pair && !strcmp(id, lease_.id2) ? 2 : 0;
    }
    size_t s = scope_len(lease_.id);
    if (!lease_.id[s])
        return 1;
    if (scope)
        return strlen(id) == s && !strncmp(id, lease_.id, s);
    return !strncmp(id, lease_.id, s) && id[s] == '.';
}

const char* DevCtl::shown(const char* id) const
{
    return !strncmp(id, "kbd.key", 7) && DevTree::secret(app_) ? "kbd.key" : id;
}

bool DevCtl::has_key() const { return key_lease(lease_.kind) || lease_.knode >= 0; }

bool DevCtl::lease_ev(const Event& e) const
{
    return e.src == Src::Board && (key_of(e.kind) == lease_.tap || lease_second(e));
}

bool DevCtl::lease_second(const Event& e) const { return lease_.kcode >= 0 && key_of(e.kind) == lease_.ktap; }

bool DevCtl::foreign_ev(const Event& e) const
{
    if (e.src != Src::Board || e.pressed() < lease_.at)
        return false;
    if (lease_.kcode >= 0 && (touch_ev(e.kind) || press_key(e.kind) == lease_.ktap))
        return touch_ev(e.kind);
    if (lease_.knode >= 0 || (lease_.pair && key_lease(lease_.kind)))
        return !touch_ev(e.kind) && e.kind != Ev::MediaPlay && e.kind != Ev::MediaPause &&
               press_key(e.kind) != lease_.tap;
    return touch_ev(e.kind) == key_lease(lease_.kind);
}

const char* DevCtl::pair_want() const
{
    bool keys = key_lease(lease_.kind);
    if (!lease_.pair || lease_.downs >= (keys ? 1 : 2))
        return nullptr;
    return keys || lease_.downs ? lease_.id2 : lease_.id;
}

bool DevCtl::pair_open() const
{
    return lease_.pair && (lease_.down || pair_want());
}

void DevCtl::lease_dead(const char* why)
{
    if (lease_.kind == DevLk::None || lease_.dead)
        return;
    lease_.dead = true;
    lease_.why = why;
    if (lease_.sound && !strcmp(why, "gone"))
        sound_end("the control is gone");
}

void DevCtl::lease_foreign()
{
    if (lease_.kind == DevLk::None || lease_.dead)
        return;
    foreign_ = true;
    lease_dead("foreign");
}

void DevCtl::watch_key(int64_t now, bool& down, bool& pending)
{
    in_.lease_keys(lease_.node, lease_.code, lease_.at, down, pending);
    if (lease_.kind == DevLk::Knob && lease_.knode >= 0) {
        bool kdown = false, kpending = false;
        in_.lease_keys(lease_.knode, lease_.kcode, lease_.at, kdown, kpending);
        down = down || kdown;
        pending = pending || kpending;
    }
    lease_.seen = lease_.seen || down || pending;
    if (!lease_.seen || down || lease_.post >= 0)
        return;
    int hold_ms, hold_long, dbl, key_hold, vol_hold, vol_repeat;
    Input::timing_ms(hold_ms, hold_long, dbl, key_hold, vol_hold, vol_repeat);
    lease_.post = now + dbl + 200;
    if (lease_.fd >= 0)
        srv_.extend(lease_.fd, std::max(lease_.post, lease_.pair ? lease_.until : 0) + kDevReqMs);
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
        if (fd == cut_fd_)
            cut_fd_ = -1;
        if (fd == lease_.fd) {
            lease_.fd = -1;
            lease_dead("gone");
        }
        return;
    }
    if (r == 0)
        return;
    if (n > kCtlLineMax)
        return say(fd, "err usage");
    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
        n--;
    line[n] = 0;
    serve(fd, line, now);
}

void DevCtl::serve(int fd, char* line, int64_t now)
{
    const char* w[16] = {};
    size_t c = 0;
    for (char* p = strtok(line, " \t"); p; p = strtok(nullptr, " \t")) {
        if (c == 16)
            return say(fd, "err usage");
        w[c++] = p;
    }
    if (!c)
        return say(fd, "err usage");
    char* out = out_.get();
    size_t n = head(out, kDevReserve);
    if (fd == lease_.fd && lease_.kind != DevLk::None) {
        if (lease_.dead)
            return;
        if (!strcmp(w[0], "end") && c == 1) {
            lease_file(false);
            drop_lease();
            return say(fd, "ok");
        }
        if (!strcmp(w[0], "foreign") && c == 1)
            return lease_foreign();
        return say(fd, "err lease", true);
    }
    if (!strcmp(w[0], "release") && c == 1) {
        lease_dead("gone");
        return say(fd, "ok");
    }
    if (!strcmp(w[0], "lease"))
        return lease_ask(fd, w, c, now);
    if (!strcmp(w[0], "get") && c == 2) {
        if (!strcmp(w[1], "seq")) {
            fill(out, kDevReserve, n, "\n");
            return answer(fd, n);
        }
        if (quiet(now))
            return say(fd, "err quiet");
        if (!strcmp(w[1], "state")) {
            fill(out, kDevReserve, n, " ");
            int k = state_fill(app_, n < kDevReserve ? out + n : nullptr, n < kDevReserve ? kDevReserve - n : 0);
            if (k > 0)
                n += (size_t)k;
            if (DevTree::styled(app_) && n > 0 && n < kDevReserve && out[n - 1] == '\n') {
                n--;
                fill(out, kDevReserve, n, " first %d\n", DevTree::style_first(app_));
            }
            return answer(fd, n);
        }
        if (!strcmp(w[1], "label")) {
            fill(out, kDevReserve, n, " %s\n", stats_word(app_, now));
            return answer(fd, n);
        }
        if (!strcmp(w[1], "style")) {
            fill(out, kDevReserve, n, " %s\n", app_.style_state().c_str());
            return answer(fd, n);
        }
        if (!strcmp(w[1], "playing"))
            return say(fd, playing && playing() ? "play" : "pause");
        if (!strcmp(w[1], "read")) {
            fill(out, kDevReserve, n, " %s\n", app_.read_note().c_str());
            return answer(fd, n);
        }
        if (!strcmp(w[1], "radio") && radio_note) {
            fill(out, kDevReserve, n, " radio %s\n", radio_note().c_str());
            return answer(fd, n);
        }
        if (!strcmp(w[1], "hold"))
            return say(fd, hold && hold() ? "on" : "off");
        if (!strcmp(w[1], "guards")) {
            fill(out, kDevReserve, n, " noscrob %d noaudio %d nullsink %d volume %d volcap %d hold %s secret %d\n",
                 flagged("noscrob"), flagged("noaudio"), flagged("nullsink"), volume ? volume() : -1, vol_cap(),
                 hold && hold() ? "on" : "off", DevTree::secret(app_));
            return answer(fd, n);
        }
        return say(fd, "err usage");
    }
    if (!strcmp(w[0], "radio") && c >= 3 && !strcmp(w[1], "play")) {
        bool loud = c == 4 && !strcmp(w[3], "--sound");
        if (!radio_play || (c != 3 && !loud))
            return say(fd, "err usage");
        int vol = volume ? volume() : -1;
        if (!flagged("noaudio") && !(vol == 0 && flagged("nullsink"))) {
            if (!loud || vol < 0 || vol > low_step() || !limit || (fixed && fixed()) || (vol > 0 && !sound_fit()))
                return say(fd, "refused sound");
            limit(vol);
            if (vol > 0)
                sound_on(now);
        }
        return say(fd, radio_play(w[2]) ? "ok" : "err address");
    }
    if (!strcmp(w[0], "read") && c == 3 && !strcmp(w[1], "open")) {
        struct stat st;
        if (w[2][0] != '/' || lstat(w[2], &st) != 0 || !S_ISREG(st.st_mode))
            return say(fd, "err path");
        app_.read_book(w[2], (uint64_t)st.st_size, (int64_t)st.st_mtime, now);
        return say(fd, "ok");
    }
    if (!strcmp(w[0], "read") && c == 2 && !strcmp(w[1], "close")) {
        app_.read_drop(now);
        return say(fd, "ok");
    }
    if (!strcmp(w[0], "wifi")) {
        long s = 0;
        if (c == 3 && !strcmp(w[1], "hold") && num(w[2], 1, kDevWifiMaxS, s)) {
            app_.hold_wifi(now + s * 1000);
            return say(fd, "ok");
        }
        if (c == 2 && (!strcmp(w[1], "on") || !strcmp(w[1], "off"))) {
            app_.hold_wifi(0);
            app_.wifi_on_from(w[1][1] == 'n' ? 0 : INT64_MAX);
            return say(fd, "ok");
        }
        if (c == 3 && !strcmp(w[1], "off") && num(w[2], 1, kDevWifiMaxS, s)) {
            app_.hold_wifi(0);
            app_.wifi_on_from(now + s * 1000);
            return say(fd, "ok");
        }
        return say(fd, "err usage");
    }
    if (!strcmp(w[0], "btmenu")) {
        if (c == 2 && (!strcmp(w[1], "on") || !strcmp(w[1], "off"))) {
            app_.pair_menu(w[1][1] == 'n', now);
            return say(fd, "ok");
        }
        if (c == 3 && !strcmp(w[1], "tap") && strlen(w[2]) == 17) {
            app_.pair_menu_tap(w[2]);
            return say(fd, "ok");
        }
        if (c == 2 && !strcmp(w[1], "state")) {
            fill(out, kDevReserve, n, " %s\n", app_.pair_menu_note().c_str());
            return answer(fd, n);
        }
        return say(fd, "err usage");
    }
#if FD_NET
    if (!strcmp(w[0], "update")) {
        long above = -1;
        if (!update)
            return say(fd, "err off");
        if (c == 2 && !strcmp(w[1], "state")) {
            fill(out, kDevReserve, n, " %s\n", update_note().c_str());
            return answer(fd, n);
        }
        bool look = c >= 2 && !strcmp(w[1], "look");
        if ((c == 2 && (look || !strcmp(w[1], "get") || !strcmp(w[1], "stop") || !strcmp(w[1], "day"))) ||
            (c == 4 && look && !strcmp(w[2], "above") && num(w[3], 0, INT_MAX, above)))
            return say(fd, update(w[1], above, now) ? "ok" : "err busy");
        return say(fd, "err usage");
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
    if (!strcmp(w[0], "tree")) {
        if (quiet(now))
            return say(fd, "err quiet");
        bool check = c >= 2 && !strcmp(w[1], "--check");
        const char* scope = c > (check ? 2u : 1u) ? w[check ? 2 : 1] : "";
        size_t k = DevTree::tree(app_, scope, els_.get(), kDevEls + 1, check), m = 0, len = n + 16;
        for (; m < k && m < kDevEls; m++) {
            size_t l = el_line(els_[m], nullptr, 0, 0);
            if (len + l + 8 >= kDevReserve)
                break;
            len += l;
        }
        fill(out, kDevReserve, n, " tree %zu\n", m);
        for (size_t i = 0; i < m; i++)
            n = el_line(els_[i], out, kDevReserve, n);
        if (m < k)
            fill(out, kDevReserve, n, "more\n");
        return answer(fd, n);
    }
    if (!strcmp(w[0], "find") && c >= 3) {
        if (quiet(now))
            return say(fd, "err quiet");
        char q[kCtlLineMax + 2], f[kDevTextMax];
        size_t qn = 0;
        for (size_t i = 2; i < c; i++)
            fill(q, sizeof q, qn, "%s%s", i > 2 ? " " : "", w[i]);
        if (qn >= sizeof q)
            return say(fd, "err usage");
        static_assert(kCtlLineMax <= kFoldMax, "a find query folds as search_fold does");
        search_fold_to(std::string_view(q, qn), f, sizeof f);
        size_t k = DevTree::tree(app_, w[1], els_.get(), kDevEls + 1, false), hits = 0;
        bool part = false, more = k > kDevEls;
        k = std::min(k, kDevEls);
        auto match = [&](const DevEl& el) { return part ? strstr(el.text, f) != nullptr : !strcmp(f, el.text); };
        for (size_t i = 0; i < k; i++)
            hits += match(els_[i]);
        if (!hits) {
            part = true;
            for (size_t i = 0; i < k; i++)
                hits += match(els_[i]);
        }
        size_t sent = 0, len = n + 16, end = 0;
        for (; end < k; end++) {
            if (!match(els_[end]))
                continue;
            size_t l = el_line(els_[end], nullptr, 0, 0);
            if (len + l + 8 >= kDevReserve)
                break;
            len += l;
            sent++;
        }
        more = more || end < k;
        fill(out, kDevReserve, n, " find %zu\n", sent);
        for (size_t i = 0; i < end; i++)
            if (match(els_[i]))
                n = el_line(els_[i], out, kDevReserve, n);
        if (more)
            fill(out, kDevReserve, n, "more\n");
        return answer(fd, n);
    }
    if (!strcmp(w[0], "rect") && c == 2) {
        DevEl e{};
        DevOff off;
        int r = DevTree::find(app_, w[1], e, off);
        if (r == 2) {
            fill(out, kDevReserve, n, " off %s %d\n", off.dir < 0 ? "up" : "down", off.rows);
            return answer(fd, n);
        }
        if (r != 1)
            return say(fd, "err unknown");
        int rx = 0, ry = 0;
        touch_from_px(in_.touch_cal_now(), e.px, e.py, rx, ry);
        const std::string* path = nullptr;
        in_.touch_node(path);
        char cls[96];
        cls_text(e.cls, cls, sizeof cls);
        fill(out, kDevReserve, n, " rect %s %d %d %d %d raw %d %d node %s %s slot %d sig %016llx frame %u rest %d cls %s\n",
             e.id, e.rect.x0, e.rect.y0, e.rect.x1, e.rect.y1, rx, ry, path ? path->c_str() : "-",
             path ? (in_.touch_mt_b() ? "mt-b" : "mt-a") : "-", in_.touch_mt_b() ? in_.touch_slots() - 1 : -1,
             (unsigned long long)DevTree::sig(app_), frame_, rest_now_ ? 1 : 0, cls);
        return answer(fd, n);
    }
    if (!strcmp(w[0], "raw") && c == 4) {
        long mx = 0, my = 0;
        DevEl e{};
        DevOff off;
        if (!num(w[2], 0, 1000, mx) || !num(w[3], 0, 1000, my))
            return say(fd, "err usage");
        if (DevTree::find(app_, w[1], e, off) != 1)
            return say(fd, "err unknown");
        int64_t w64 = e.rect.x1 - 1 - e.rect.x0, h64 = e.rect.y1 - 1 - e.rect.y0;
        fx px = (fx)((e.rect.x0 + (w64 * mx + 500) / 1000) * kOne), py = (fx)((e.rect.y0 + (h64 * my + 500) / 1000) * kOne);
        int rx = 0, ry = 0;
        touch_from_px(in_.touch_cal_now(), px, py, rx, ry);
        DevEl under{};
        int got = DevTree::at(app_, px, py, under);
        char cls[96] = "-";
        if (got == 1)
            cls_text(under.cls, cls, sizeof cls);
        fill(out, kDevReserve, n, " raw %s %d %d %d %d under %s cls %s\n", e.id, (int)(px >> kFxBits),
             (int)(py >> kFxBits), rx, ry, got == 1 ? under.id : got < 0 ? "none" : "-", cls);
        return answer(fd, n);
    }
    if (!strcmp(w[0], "keys") && c == 1) {
        if (quiet(now))
            return say(fd, "err quiet");
        const char* jack = "-";
        if (board::kPcmNeedsJack && board::kJackKind == board::JackKind::Extcon) {
            const char* s = strrchr(board::kJackExtcon, '/');
            jack = s ? s + 1 : board::kJackExtcon;
        } else if (board::kPcmNeedsJack && *board::kJackSwitch) {
            jack = board::kJackSwitch;
        }
        fill(out, kDevReserve, n, " keys %zu volcap %d span %d jack %s bt %d\n", sizeof kKeys / sizeof kKeys[0],
             vol_cap(), -board::kVolumeFloorDb2, jack, board::kBtCleared ? 1 : 0);
        for (const KeyName& k : kKeys) {
            const std::string* path = nullptr;
            if (k.code >= 0)
                in_.key_node(k.code, path);
            fill(out, kDevReserve, n, "%s %d %s\n", k.name, k.code, path ? path->c_str() : "-");
        }
        return answer(fd, n);
    }
    if (!strcmp(w[0], "timing") && c == 1) {
        if (quiet(now))
            return say(fd, "err quiet");
        int hold_ms, hold_long, dbl, key_hold, vol_hold, vol_repeat;
        Input::timing_ms(hold_ms, hold_long, dbl, key_hold, vol_hold, vol_repeat);
        fill(out, kDevReserve, n,
             " timing hold %d holdlong %d double %d keyhold %d volhold %d volrepeat %d ringpair %d period %d\n",
             hold_ms, hold_long, dbl, key_hold, vol_hold, vol_repeat, board::kRingPairMs, period ? period() : 0);
        return answer(fd, n);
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
        uint32_t s = lost ? after + 1 + (uint32_t)lost : after + 1, e = s;
        size_t len = n + 32;
        for (; (int32_t)(seq_ - e) >= 0; e++) {
            size_t l = rec_line(ring_[e % kDevRing], nullptr, 0, 0);
            if (len + l + 32 >= kDevReserve)
                break;
            len += l;
        }
        fill(out, kDevReserve, n, " events %u lost %d\n", (unsigned)(e - s), lost);
        for (uint32_t i = s; i != e; i++)
            n = rec_line(ring_[i % kDevRing], out, kDevReserve, n);
        if (e != s && (int32_t)(e - 1 - told_) > 0)
            told_ = e - 1;
        if (e != seq_ + 1)
            fill(out, kDevReserve, n, "more %08x:%u\n", epoch_, e - 1);
        return answer(fd, n);
    }
    if (!strcmp(w[0], "wait")) {
        if (c != 3 && c != 5)
            return say(fd, "err usage");
        size_t k = 0;
        while (k <= (size_t)DevRk::Cut && strcmp(w[1], kRkWords[k]))
            k++;
        long ms = 0;
        if (k > (size_t)DevRk::Cut || (c == 5 && (strcmp(w[2], "after") || !mark(w[3], epoch, after))) ||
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
        if (const Rec* r = find(kind, after)) {
            if ((int32_t)(r->seq - told_) > 0)
                told_ = r->seq;
            return answer(fd, rec_line(*r, out, kDevReserve, 0));
        }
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

bool DevCtl::lease_el(int fd, const char* id, bool press, DevEl& e)
{
    DevOff off;
    int r = DevTree::find(app_, id, e, off);
    if (r == 2) {
        say(fd, "refused offscreen");
        return false;
    }
    if (r != 1) {
        say(fd, "err unknown");
        return false;
    }
    if (press && (e.flags & kElNoPress)) {
        char t[kDevIdMax + 16];
        snprintf(t, sizeof t, "err nopress %.*s", (int)scope_len(e.id), e.id);
        say(fd, t);
        return false;
    }
    if (e.cls & kClsUnclassed) {
        char t[kDevIdMax + 20];
        snprintf(t, sizeof t, "refused unclassed %s", e.id);
        say(fd, t);
        return false;
    }
    return true;
}

bool DevCtl::lease_key(int fd, int code, Lease& l, int& node, const std::string*& path)
{
    l.code = code;
    l.tap = in_.tap_of(code);
    node = in_.key_node(code, path);
    if (node < 0 || !path) {
        say(fd, "err nonode");
        return false;
    }
    bool down = false, pending = false;
    in_.lease_keys(node, code, INT64_MIN, down, pending);
    if (down || pending) {
        say(fd, "err input-busy");
        return false;
    }
    return true;
}

void DevCtl::lease_ask(int fd, const char* const* w, size_t c, int64_t now)
{
    if (lease_.kind != DevLk::None)
        return say(fd, "err busy");
    if (foreign_)
        return say(fd, "refused foreign");
    if (c < 5)
        return say(fd, "err usage");
    static const char* const kKinds[] = {"tap", "longpress", "swipe", "fling", "key", "knob"};
    DevLk kind = DevLk::None;
    for (int i = 0; i < 6; i++)
        if (!strcmp(w[1], kKinds[i]))
            kind = (DevLk)(i + 1);
    long ms = 0;
    if (kind == DevLk::None || !num(w[4], 1, kDevWaitMaxMs, ms))
        return say(fd, "err usage");
    Lease l;
    l.kind = kind;
    l.styled = DevTree::styled(app_);
    snprintf(l.id, sizeof l.id, "%s", w[2]);
    bool scrob = false, loud = false;
    const char* key = nullptr;
    for (size_t i = 5; i < c; i++) {
        long v = 0;
        if (!strcmp(w[i], "--allow") && i + 1 < c && cls_bit(w[i + 1])) {
            l.allow |= cls_bit(w[++i]);
        } else if (!strcmp(w[i], "--hold")) {
            l.hold = true;
        } else if (!strcmp(w[i], "--count") && i + 1 < c && num(w[i + 1], 1, 50, v)) {
            l.count = (int)v;
            i++;
        } else if (!strcmp(w[i], "--scrob")) {
            scrob = true;
        } else if (!strcmp(w[i], "--sound")) {
            loud = true;
        } else if (!strcmp(w[i], "--pair") && i + 1 < c && !l.pair) {
            l.pair = true;
            snprintf(l.id2, sizeof l.id2, "%s", w[++i]);
        } else if (!strcmp(w[i], "--double")) {
            l.twice = true;
        } else if (!strcmp(w[i], "--key") && i + 1 < c && !key) {
            key = w[++i];
        } else {
            return say(fd, "err usage");
        }
    }
    if (l.pair && ((kind != DevLk::Tap && kind != DevLk::Key) || l.hold || l.count != 1))
        return say(fd, "err usage");
    if (l.twice && (kind != DevLk::Key || l.pair || l.hold || l.count != 1))
        return say(fd, "err usage");
    if (key && ((kind != DevLk::Swipe && !key_lease(kind)) || (kind == DevLk::Swipe && l.hold) || l.pair ||
                l.twice || (kind != DevLk::Knob && l.count != 1)))
        return say(fd, "err usage");
    if (hold && hold())
        return say(fd, "err hold");
    if (in_.waking() || cut_on_)
        return say(fd, "err input-busy");
    if (seams && seams())
        return say(fd, "refused seam");
    int vol = volume ? volume() : -1;
    if (!flagged("noscrob") && !scrob)
        return say(fd, "refused scrob");
    const KeyName* press = kind == DevLk::Key ? key_named(l.id) : nullptr;
    bool softer = press && press->ev == Ev::VolDown && in_.tap_of(press->code) == Ev::VolDown;
    if (!flagged("noaudio") && !((vol == 0 || softer) && flagged("nullsink"))) {
        l.sound = loud && vol >= 0 && vol <= low_step();
        if (!l.sound || !limit || (fixed && fixed()) || (vol > 0 && !sound_fit())) {
            if (!softer || !loud)
                return say(fd, "refused sound");
            l.sound = false;
        }
    }
    uint16_t need = 0;
    const std::string* path = nullptr;
    int hold_ms, hold_long, dbl, key_hold, vol_hold, vol_repeat;
    Input::timing_ms(hold_ms, hold_long, dbl, key_hold, vol_hold, vol_repeat);
    if (key_lease(kind)) {
        const KeyName* k = key_named(l.id);
        if (!k || k->code < 0)
            return say(fd, "err nokey");
        if ((kind == DevLk::Knob) != (k->ev == Ev::KnobCw || k->ev == Ev::KnobCcw))
            return say(fd, "err usage");
        if (l.pair && k->ev != Ev::Play && k->ev != Ev::Prev && k->ev != Ev::Next)
            return say(fd, "err usage");
        if (l.twice && in_.tap_of(k->code) != Ev::Play)
            return say(fd, "err nodouble");
        if (!lease_key(fd, k->code, l, l.node, path))
            return;
        if (k->code == board::kKeyPower && ms > hold_ms - 150)
            need |= kClsPower;
        if ((k->code == board::kKeyVolUp || k->code == board::kKeyVolDown) && ms > vol_hold - 150)
            need |= kClsVol;
        if (l.tap == Ev::VolUp)
            need |= vol >= vol_cap() ? kClsVol : 0;
        if (k->ev == Ev::HoldLocked)
            need |= kClsLock;
        need |= DevTree::key_cls(app_, (int)l.tap);
        bool turn = kind == DevLk::Knob || l.tap == Ev::KnobCw || l.tap == Ev::KnobCcw;
        if (l.sound && vol > 0 && turn)
            return say(fd, "refused sound");
        if (l.sound && l.tap == Ev::VolUp &&
            (vol > 0 || turn || l.hold || l.pair || l.count != 1 || ms > vol_hold - 150 || !sound_fit() ||
             app_.prefs().volume_step != 1))
            return say(fd, "refused sound");
        l.until = now + ms + 100;
        if (board::kHoldKey >= 0 && k->code == board::kHoldKey) {
            int f = ::open(path->c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            uint8_t bits[KEY_MAX / 8 + 1] = {};
            if (f >= 0 && ioctl(f, EVIOCGKEY(sizeof bits), bits) >= 0)
                l.keyh = (bits[k->code / 8] >> (k->code % 8)) & 1;
            if (f >= 0)
                ::close(f);
        }
    } else {
        DevEl e{}, probe{};
        if (!lease_el(fd, l.id, kind == DevLk::Tap || kind == DevLk::Longpress, e))
            return;
        l.pan = (e.flags & kElNoPress) && !(DevTree::at(app_, e.px, e.py, probe) == 1 && !strcmp(probe.id, e.id));
        need = e.cls;
        if ((kind == DevLk::Swipe || kind == DevLk::Fling) &&
            (!strncmp(l.id, "vol.", 4) || app_.overlay() == Over::Volume))
            need |= kClsVol;
        if (l.sound && (!strncmp(l.id, "vol.", 4) || app_.overlay() == Over::Volume))
            return say(fd, "refused sound");
    }
    if (key) {
        const KeyName* k = key_named(key);
        if (!k || k->code < 0)
            return say(fd, "err nokey");
        bool both = kind == DevLk::Key, vols = k->ev == Ev::VolUp || k->ev == Ev::VolDown;
        if (vols ? kind == DevLk::Knob : both || (k->ev != Ev::Play && k->ev != Ev::Prev && k->ev != Ev::Next))
            return say(fd, "err usage");
        int code = l.code;
        Ev tap = l.tap;
        if (both && tap != Ev::Play && tap != Ev::Prev && tap != Ev::Next)
            return say(fd, "err usage");
        const std::string* kp = nullptr;
        if (!lease_key(fd, k->code, l, l.knode, kp))
            return;
        snprintf(l.kpath, sizeof l.kpath, "%s", kp->c_str());
        if (l.sound && l.tap == Ev::VolUp)
            return say(fd, "refused sound");
        if (l.tap == Ev::VolUp)
            need |= vol >= vol_cap() ? kClsVol : 0;
        need |= DevTree::key_cls(app_, (int)l.tap);
        if (key_lease(kind)) {
            l.kcode = l.code;
            l.ktap = l.tap;
            l.code = code;
            l.tap = tap;
        }
    }
    if (l.pair) {
        DevEl e{};
        if (!lease_el(fd, l.id2, true, e))
            return;
        need |= e.cls;
    }
    if (!key_lease(kind) || l.pair) {
        char* end = nullptr;
        unsigned long long sig = strtoull(w[3], &end, 16);
        if (!*w[3] || *end || sig != DevTree::sig(app_))
            return say(fd, "refused sig");
        l.sig = sig;
        DevTree::sig_vals(app_, l.vals);
        const std::string* tp = nullptr;
        int tn = in_.touch_node(tp), ts = in_.touch_mt_b() ? in_.touch_slots() - 1 : -1;
        if (tn < 0 || !tp)
            return say(fd, "err nonode");
        if (key_lease(kind)) {
            l.tnode = tn;
            l.tslot = ts;
            snprintf(l.tpath, sizeof l.tpath, "%s", tp->c_str());
        } else {
            l.node = tn;
            l.slot = ts;
            path = tp;
        }
        l.until = now + ms + 1000;
    }
    if (need & ~l.allow) {
        char t[128] = "refused ";
        cls_text((uint16_t)(need & ~l.allow), t + 8, sizeof t - 8);
        return say(fd, t);
    }
    snprintf(l.path, sizeof l.path, "%s", path->c_str());
    l.at = now;
    l.fd = fd;
    lease_ = l;
    if (l.sound) {
        limit(l.tap == Ev::VolUp ? low_step() : vol);
        if (vol > 0 || l.tap == Ev::VolUp)
            sound_on(now);
    }
    lease_file(true);
    srv_.extend(fd, lease_.until + kDevReqMs);
    size_t n = head(out_.get(), kDevReserve);
    fill(out_.get(), kDevReserve, n, " ok %08x:%u node %s %s slot %d code %d until %lld ring %d quiet %d", epoch_,
         seq_, lease_.path, key_lease(kind) ? "key" : (lease_.slot >= 0 ? "mt-b" : "mt-a"), lease_.slot, lease_.code,
         (long long)lease_.until, board::kRingPairMs, quiet(now) ? 1 : 0);
    if (lease_.tnode >= 0)
        fill(out_.get(), kDevReserve, n, " touch %s %s %d", lease_.tpath, lease_.tslot >= 0 ? "mt-b" : "mt-a",
             lease_.tslot);
    if (lease_.knode >= 0)
        fill(out_.get(), kDevReserve, n, " key %s %d", lease_.kpath, lease_.kcode >= 0 ? lease_.kcode : lease_.code);
    fill(out_.get(), kDevReserve, n, "\n");
    answer(fd, n, true);
}

void DevCtl::refuse(int64_t now, const char* why, const char* id)
{
    put(DevRk::Hit, now, 2, mine(id, false), 0, why, shown(id));
    if (lease_.fd >= 0) {
        char t[64];
        snprintf(t, sizeof t, "refused %s", why);
        say(lease_.fd, t, true);
    }
}

void DevCtl::gate(std::vector<Event>& evs, int64_t now)
{
    if (!armed_)
        return;
    bool live = lease_.kind != DevLk::None && !lease_.dead;
    size_t k = 0;
    for (size_t i = 0; i < evs.size(); i++) {
        const Event& e = evs[i];
        bool drop = false;
        if (live && foreign_ev(e))
            lease_foreign();
        if (touch_ev(e.kind)) {
            if (e.kind == Ev::TouchDown)
                cut_touch_ = cut_on_;
            if (cut_touch_) {
                drop = true;
                if (e.kind == Ev::TouchUp)
                    cut_touch_ = false;
            } else if (live && !lease_.pair && !key_lease(lease_.kind) && lease_.first &&
                       e.kind == Ev::TouchDown) {
                lease_.first = false;
                const char* why = nullptr;
                DevEl el{}, under{};
                DevOff off;
                int px = (int)(e.px_x >> kFxBits), py = (int)(e.px_y >> kFxBits);
                int got = e.px_x == kNoPx ? 0 : DevTree::at(app_, e.px_x, e.px_y, under);
                if (DevTree::sig(app_) != lease_.sig)
                    why = "sig";
                else if (!lease_.pan && (got != 1 || strcmp(under.id, lease_.id)))
                    why = "other";
                else if (lease_.pan && DevTree::find(app_, lease_.id, el, off) != 1)
                    why = "gone";
                else if (lease_.pan && (e.px_x == kNoPx || px < el.rect.x0 || px >= el.rect.x1 || py < el.rect.y0 ||
                                        py >= el.rect.y1))
                    why = "miss";
                else if (lease_.pan && (got < 0 || (got == 1 && (under.cls & ~lease_.allow))))
                    why = "other";
                else if (app_.overlay() == Over::Volume &&
                         (lease_.sound || ((lease_.kind == DevLk::Swipe || lease_.kind == DevLk::Fling) &&
                                           !(lease_.allow & kClsVol))))
                    why = "vol";
                if (why) {
                    drop = cut_touch_ = true;
                    lease_dead("refused");
                    refuse(now, why, strcmp(why, "other") ? lease_.id : got == 1 ? under.id : "none");
                } else {
                    lease_.down = true;
                }
            } else if (live && !lease_.pair && !key_lease(lease_.kind) && e.kind == Ev::TouchUp) {
                lease_.down = false;
            }
        } else if (!press_end(e.kind) && cut_press_ >= 0 && e.pressed() == cut_press_) {
            drop = true;
        } else if (cut_on_ && e.src == Src::Board && !blind_passes(e.kind)) {
            drop = true;
            cut_press_ = e.pressed();
        } else if (!press_end(e.kind) && live && has_key() && lease_ev(e) && e.pressed() >= lease_.at &&
                   e.pressed() <= lease_.until) {
            lease_.seen = true;
            const char* why = nullptr;
            bool vol_up = e.kind == Ev::VolUp;
            bool held = lease_.hold && lease_second(e) == (lease_.kind == DevLk::Knob && lease_.kcode >= 0);
            if (hold_ev(e.kind) && !held)
                why = "hold";
            else if ((e.kind == Ev::PowerHold || e.kind == Ev::PowerHoldShort || e.kind == Ev::PlayHoldLong) &&
                     !(lease_.allow & kClsPower))
                why = "power";
            else if (vol_up && lease_.sound && volume && volume() > 0)
                why = "sound";
            else if (vol_up && volume && volume() >= vol_cap() && !(lease_.allow & kClsVol))
                why = "vol";
            else if ((e.kind == Ev::VolUp || e.kind == Ev::VolDown) && ++lease_.steps > lease_.count && !held)
                why = "repeat";
            else if (DevTree::key_cls(app_, (int)e.kind) & ~lease_.allow)
                why = "class";
            if (why) {
                drop = true;
                cut_press_ = e.pressed();
                if (lease_.pair || lease_.knode >= 0)
                    lease_dead("refused");
                refuse(now, why, lease_.id);
            }
        }
        if (!drop)
            evs[k++] = e;
    }
    evs.resize(k);
    cut_on_ = cut_on_ && cut_fd_ >= 0;
}

bool DevCtl::admit(const Event& e, int64_t now)
{
    if (!armed_ || (!lease_.pair && lease_.knode < 0))
        return true;
    if (!touch_ev(e.kind))
        return !(lease_.dead && has_key() && lease_ev(e) && !press_end(e.kind) && e.pressed() >= lease_.at);
    if (!lease_.pair)
        return true;
    if (e.kind == Ev::TouchDown) {
        cut_touch_ = true;
        const char* want = pair_want();
        if (lease_.dead)
            return false;
        if (!want) {
            lease_foreign();
            return false;
        }
        uint64_t v[kDevSigs];
        DevTree::sig_vals(app_, v);
        DevEl under{};
        int got = e.px_x == kNoPx ? 0 : DevTree::at(app_, e.px_x, e.px_y, under);
        const char *why = nullptr, *id = want;
        for (size_t i = 0; !why && i < kDevSigs; i++)
            if (v[i] != lease_.vals[i])
                why = DevTree::sig_word(i);
        if (!why && (got != 1 || strcmp(under.id, want))) {
            why = "other";
            id = got == 1 ? under.id : "none";
        } else if (!why && (under.cls & ~lease_.allow)) {
            why = "class";
        } else if (!why && lease_.sound && app_.overlay() == Over::Volume) {
            why = "vol";
        }
        if (why) {
            lease_dead("refused");
            refuse(now, why, id);
            return false;
        }
        cut_touch_ = false;
        lease_.downs++;
        lease_.down = true;
        return true;
    }
    bool ok = !cut_touch_;
    if (e.kind == Ev::TouchUp) {
        lease_.down = cut_touch_ = false;
        if (lease_.post >= 0)
            lease_.post = std::max(lease_.post, now + 200);
    }
    return ok;
}

void DevCtl::cut(int64_t now, std::vector<Event>& evs)
{
    if (!armed_ || lease_.kind == DevLk::None)
        return;
    bool due = lease_.dead;
    bool keys = key_lease(lease_.kind), touches = !keys || lease_.pair;
    if (!due && touches && DevTree::styled(app_) != lease_.styled) {
        lease_dead("refused");
        refuse(now, "style", lease_.id);
        due = true;
    }
    if (!due && seams && seams()) {
        lease_dead("refused");
        refuse(now, "seam", lease_.id);
        due = true;
    }
    if (!due && now > lease_.until) {
        bool down = true, pending = false;
        if (keys) {
            for (const Event& e : evs)
                lease_.seen = lease_.seen || (lease_ev(e) && e.pressed() >= lease_.at && e.pressed() <= lease_.until);
            watch_key(now, down, pending);
        }
        due = down || lease_.post < 0 || pair_open();
    }
    if (!due)
        return;
    last_now_ = now;
    size_t k = 0;
    for (size_t i = 0; i < evs.size(); i++) {
        const Event& e = evs[i];
        bool ours = (touches && touch_ev(e.kind)) ||
                    (has_key() && lease_ev(e) && !press_end(e.kind) && e.pressed() >= lease_.at);
        if (!ours)
            evs[k++] = e;
    }
    evs.resize(k);
    if (lease_.node >= 0)
        in_.lease_cut(lease_.node, now, &evs);
    if (lease_.tnode >= 0)
        in_.lease_cut(lease_.tnode, now, &evs);
    if (lease_.knode >= 0)
        in_.lease_cut(lease_.knode, now, &evs);
    for (size_t i = k; i < evs.size(); i++)
        if (press_end(evs[i].kind))
            evs[k++] = evs[i];
    evs.resize(k);
    if (touches) {
        if (lease_.down) {
            app_.touch_lost(now);
            DevTree::touch_cut(app_, lease_.at);
        }
        cut_touch_ = true;
    }
    lease_ups();
    put(DevRk::Cut, now, 0, 0, 0, lease_.dead ? (lease_.why ? lease_.why : "gone") : "deadline", shown(lease_.id));
    int fd = lease_.fd;
    lease_file(false);
    drop_lease();
    cut_on_ = true;
    if (fd >= 0) {
        say(fd, "cut", true);
        if (srv_.owns(fd)) {
            cut_fd_ = fd;
            srv_.extend(fd, now + kDevReqMs);
        }
    }
}

void DevCtl::lease_ups()
{
    bool keys = key_lease(lease_.kind);
    ups(lease_.path, keys ? lease_.code : -1, keys ? -1 : lease_.slot, lease_.keyh);
    if (lease_.tnode >= 0)
        ups(lease_.tpath, -1, lease_.tslot, -1);
    if (lease_.knode >= 0)
        ups(lease_.kpath, lease_.kcode >= 0 ? lease_.kcode : lease_.code, -1, -1);
}

void DevCtl::ups(const char* path, int code, int slot, int keyh)
{
    if (!path || !*path)
        return;
    int f = ::open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (f < 0) {
        fprintf(stderr, "funeos: devctl: %s not opened for the lease cut: %s\n", path, strerror(errno));
        return;
    }
    input_event ev[8];
    int n = 0;
    auto add = [&](int type, int c, int value) {
        ev[n] = input_event{};
        ev[n].type = (uint16_t)type;
        ev[n].code = (uint16_t)c;
        ev[n].value = value;
        n++;
    };
    uint8_t bits[KEY_MAX / 8 + 1] = {};
    bool got = ioctl(f, EVIOCGKEY(sizeof bits), bits) >= 0;
    if (!got)
        fprintf(stderr, "funeos: devctl: %s key state for the lease cut: %s\n", path, strerror(errno));
    auto down = [&](int c) { return got && c >= 0 && c <= KEY_MAX && ((bits[c / 8] >> (c % 8)) & 1); };
    if (code >= 0) {
        if (down(code))
            add(EV_KEY, code, 0);
    } else if (slot >= 0) {
        struct {
            uint32_t code;
            int32_t v[kTouchSlots];
        } r{};
        r.code = ABS_MT_TRACKING_ID;
        for (int32_t& v : r.v)
            v = -1;
        if (ioctl(f, EVIOCGMTSLOTS(sizeof r), &r) != 0) {
            fprintf(stderr, "funeos: devctl: %s slots for the lease cut: %s\n", path, strerror(errno));
        } else if (slot < kTouchSlots) {
            bool other = false;
            for (int s = 0; s < kTouchSlots; s++)
                other = other || (s != slot && r.v[s] != -1);
            if (r.v[slot] != -1) {
                add(EV_ABS, ABS_MT_SLOT, slot);
                add(EV_ABS, ABS_MT_TRACKING_ID, -1);
            }
            if (!other && down(BTN_TOUCH))
                add(EV_KEY, BTN_TOUCH, 0);
        }
    } else if (down(BTN_TOUCH)) {
        add(EV_KEY, BTN_TOUCH, 0);
        add(EV_SYN, SYN_MT_REPORT, 0);
    }
    if (keyh >= 0 && board::kHoldKey >= 0 && got && down(board::kHoldKey) != (keyh == 1))
        add(EV_KEY, board::kHoldKey, keyh);
    if (n) {
        add(EV_SYN, SYN_REPORT, 0);
        if (write(f, ev, sizeof ev[0] * (size_t)n) != (ssize_t)(sizeof ev[0] * (size_t)n))
            fprintf(stderr, "funeos: devctl: %s lease cut write: %s\n", path, strerror(errno));
    }
    ::close(f);
}

void DevCtl::lease_file(bool on)
{
    if (!on) {
        if (unlink(lease_path_.c_str()) != 0 && errno != ENOENT)
            fprintf(stderr, "funeos: devctl: %s not removed: %s\n", lease_path_.c_str(), strerror(errno));
        return;
    }
    char t[2 * (kDevPathMax + 64)];
    bool keys = key_lease(lease_.kind);
    int len = snprintf(t, sizeof t, "node %s code %d slot %d keyh %d\n", lease_.path, keys ? lease_.code : -1,
                       keys ? -1 : lease_.slot, lease_.keyh);
    if (lease_.tnode >= 0)
        len += snprintf(t + len, sizeof t - (size_t)len, "node %s code -1 slot %d keyh -1\n", lease_.tpath,
                        lease_.tslot);
    if (lease_.knode >= 0)
        len += snprintf(t + len, sizeof t - (size_t)len, "node %s code %d slot -1 keyh -1\n", lease_.kpath,
                        lease_.kcode >= 0 ? lease_.kcode : lease_.code);
    int f = ::open(lease_path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (f < 0 || write(f, t, (size_t)len) != len)
        fprintf(stderr, "funeos: devctl: %s not written: %s\n", lease_path_.c_str(), strerror(errno));
    if (f >= 0)
        ::close(f);
}

void DevCtl::found_lease()
{
    int f = ::open(lease_path_.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (f < 0)
        return;
    char t[2 * (kDevPathMax + 64)] = {};
    ssize_t n = ::read(f, t, sizeof t - 1);
    ::close(f);
    char* rest = nullptr;
    for (char* p = n > 0 ? strtok_r(t, "\n", &rest) : nullptr; p; p = strtok_r(nullptr, "\n", &rest)) {
        char path[kDevPathMax] = {};
        int code = -1, slot = -1, keyh = -1;
        struct stat st;
        if (sscanf(p, "node %63s code %d slot %d keyh %d", path, &code, &slot, &keyh) == 4 &&
            !strncmp(path, "/dev/input/", 11) && !strstr(path, "..") && lstat(path, &st) == 0 && S_ISCHR(st.st_mode))
            ups(path, code, slot, keyh);
    }
    if (unlink(lease_path_.c_str()) != 0)
        fprintf(stderr, "funeos: devctl: %s not removed: %s\n", lease_path_.c_str(), strerror(errno));
}

void DevCtl::expire(int64_t now)
{
    if (!armed_)
        return;
    sound_look(now);
    srv_.expire(now, [&](int fd) {
        if (fd == cut_fd_) {
            cut_fd_ = -1;
            return;
        }
        if (fd == lease_.fd) {
            lease_.fd = -1;
            lease_dead("gone");
            return;
        }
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
    if (sound_) {
        int64_t d = volume && volume() > 0 ? std::min(sound_until_, sound_seen_ + kDevSoundLookMs) : sound_until_;
        if (t < 0 || d < t)
            t = d;
    }
    if (lease_.kind != DevLk::None) {
        int64_t d = lease_.dead ? last_now_ : (lease_.post >= 0 && !pair_open() ? lease_.post : lease_.until) + 1;
        if (t < 0 || d < t)
            t = d;
    }
    return t;
}

}
