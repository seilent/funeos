#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <linux/input.h>
#include <poll.h>
#include <sched.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../app/ctl.h"
#include "../board/board.h"
#include "../core/fx.h"

namespace {

static_assert(sizeof(input_event) == 2 * sizeof(long) + 8, "input_event must match the kernel layout");

constexpr int kSlotsMax = 64;
constexpr int64_t kNsMs = 1000000;
constexpr long kTapMs = 60;
constexpr long kKeyMs = 60;
constexpr long kSteps = 6;
constexpr long kMoveMs = fd::board::kTouchReportMs > 0 ? fd::board::kTouchReportMs : 10;
constexpr long kRevealMs = 400, kRevealSteps = 8, kRevealStill = 150;
constexpr long kConfirmMs = 1000;
constexpr long kEndWaitMs = 800;
constexpr long kDoubleMs = (long)(fd::tok::input_knobDoubleMs >> fd::kFxBits);
constexpr long kKeyEndMs = kDoubleMs + 100;
constexpr long kForeignMs = 200;
constexpr long kCutWaitMs = 50;
constexpr long kGestMaxMs = fd::kDevWaitMaxMs - 1000;
constexpr long kGapMaxMs = 100;
constexpr long kAgainMaxMs = 500;
constexpr long kHeldMaxMs = 5000;
constexpr size_t kDragLegs = 6;
constexpr long kPollMs = 20;

using Words = std::vector<std::string>;
using Look = std::function<int(const Words&, const std::string&)>;

std::string g_sock;
char g_buf[fd::kDevReserve + 1];
volatile sig_atomic_t g_live = 0;
int g_out = -1;
input_event g_ups[4];
size_t g_ups_n = 0;
volatile sig_atomic_t g_key_live = 0;
int g_key_out = -1;
input_event g_key_ups[2];

int usage()
{
    fprintf(stderr, "usage: funeos-devctl get state|label|seq|playing|hold\n"
                    "       funeos-devctl wait KIND [after EPOCH:SEQ] MS\n"
                    "       funeos-devctl events after EPOCH:SEQ\n"
                    "       funeos-devctl quiet on MS | quiet off\n"
                    "       funeos-devctl wifi hold S | wifi on | wifi off [S]\n"
                    "         hold: Wi-Fi stays on for S seconds (1 to 43200), the player does not sleep meanwhile\n"
                    "         off S: Wi-Fi is off for S seconds and on again after them, from a sleep too\n"
                    "       funeos-devctl btmenu on|off|state | btmenu tap ADDRESS\n"
                    "       funeos-devctl update look [above SEQ] | update get | update stop | update day | update state\n"
                    "       funeos-devctl tap ID [MS] | longpress ID [MS] | reveal ID\n"
                    "       funeos-devctl swipe FROM TO MS [STEPS] [--back] [--key play|prev|next|volup|voldown AT]\n"
                    "         --back: one touch goes to TO and straight back, MS and STEPS each way\n"
                    "         --key: a 60 ms key press AT ms into the touch, over before it lifts\n"
                    "       funeos-devctl drag FROM HOLD TO MS HOLD [TO MS HOLD]... (up to 6 TO)\n"
                    "         one touch: down at FROM for HOLD ms, then to each TO in MS ms and HOLD ms there, then up\n"
                    "       funeos-devctl fling FROM TO MS\n"
                    "       funeos-devctl key NAME [MS] [--key volup|voldown AT] | knob cw|ccw [N] [--held KEY MS]\n"
                    "         --key: a 60 ms volume key press AT ms into play, prev or next, over before that is up\n"
                    "         --held: play, prev or next goes down MS (0 to 5000) before the clicks, up 60 ms after\n"
                    "         its own hold needs --hold, its key records end in 2\n"
                    "       funeos-devctl double play [GAP] [--again MS] (GAP 0 to 100 ms)\n"
                    "         --again: a second double, its first press MS (0 to 500) after the first one is up\n"
                    "         under a style play has no double press: each double is two plays\n"
                    "       funeos-devctl pair key next|prev|play ID GAP | pair tap ID ID GAP (GAP 0 to 100 ms)\n"
                    "       FROM, TO: ID or ID@X,Y (per mille inside its rect)\n"
                    "       gesture options: --sig HEX --moving --then KIND MS --allow CLASS --hold --scrob --sound\n");
    return 2;
}

int gone(const std::string& sock)
{
    fprintf(stderr, "funeos-devctl: gone, no player listens on %s\n", sock.c_str());
    return 2;
}

bool pre(const std::string& s, const char* w) { return !s.compare(0, strlen(w), w); }

bool num(const std::string& s, long lo, long hi, long& out)
{
    char* end = nullptr;
    errno = 0;
    long v = strtol(s.c_str(), &end, 10);
    if (s.empty() || *end || errno || v < lo || v > hi)
        return false;
    out = v;
    return true;
}

int ival(const std::string& s) { return (int)strtol(s.c_str(), nullptr, 10); }

bool hex(const std::string& s)
{
    if (s.empty() || s.size() > 16)
        return false;
    for (char c : s)
        if (!isxdigit((unsigned char)c))
            return false;
    return true;
}

bool word(const std::string& s)
{
    if (s.empty() || s.size() > 8)
        return false;
    for (char c : s)
        if (c < 'a' || c > 'z')
            return false;
    return true;
}

bool kind_word(const std::string& k)
{
    static const char* const kKinds[] = {"page", "phase", "overlay", "qp",   "saver", "lyrics", "mv",  "screen", "hold",
                                         "play", "pause", "key",     "rest", "hit",   "scroll", "ask", "cut"};
    for (const char* w : kKinds)
        if (k == w)
            return true;
    return false;
}

Words words(const std::string& s)
{
    Words w;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\n'))
            i++;
        size_t j = i;
        while (j < s.size() && s[j] != ' ' && s[j] != '\n')
            j++;
        if (j > i)
            w.push_back(s.substr(i, j - i));
        i = j;
    }
    return w;
}

Words lines(const std::string& s)
{
    Words l;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = s.find('\n', i);
        if (j == std::string::npos)
            j = s.size();
        if (j > i)
            l.push_back(s.substr(i, j - i));
        i = j + 1;
    }
    return l;
}

std::string body(const std::string& r)
{
    size_t sp = r.find(' '), nl = r.find('\n'), colon = r.find(':');
    if (colon == std::string::npos || colon > sp || colon > nl)
        return r;
    if (sp != std::string::npos && sp < nl)
        return r.substr(sp + 1);
    return nl != std::string::npos ? r.substr(nl) : std::string();
}

int rc_of(const std::string& b)
{
    if (pre(b, "err usage") || pre(b, "err busy") || pre(b, "err nopress"))
        return 2;
    if (pre(b, "err ") || pre(b, "timeout") || pre(b, "lost "))
        return 1;
    return 0;
}

int failed(const std::string& r)
{
    fwrite(r.data(), 1, r.size(), stdout);
    int k = rc_of(body(r));
    return k ? k : 1;
}

void show(const std::string& l) { printf("%s\n", l.c_str()); }

int64_t mono_ns()
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

void nap_until(int64_t at)
{
    timespec ts{(time_t)(at / 1000000000), (long)(at % 1000000000)};
    int e;
    do
        e = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
    while (e == EINTR);
}

int setup()
{
    const char* run = getenv("FUNEOS_RUN_DIR");
    std::string dir = std::string(run && *run ? run : "/tmp/funeos") + "/devctl";
    g_sock = dir + "/" + fd::kDevSock;
    struct stat st;
    if (lstat(dir.c_str(), &st) != 0) {
        if (errno == ENOENT)
            return gone(g_sock);
        fprintf(stderr, "funeos-devctl: %s: %s\n", dir.c_str(), strerror(errno));
        return 2;
    }
    if (geteuid() != 0 && geteuid() != st.st_uid) {
        fprintf(stderr, "funeos-devctl: %s belongs to uid %u, run as root or that uid\n", dir.c_str(),
                (unsigned)st.st_uid);
        return 2;
    }
    if (geteuid() == 0 && (!S_ISDIR(st.st_mode) || st.st_uid != 0 || (st.st_mode & 07777) != 0700)) {
        fprintf(stderr, "funeos-devctl: %s refused: mode %o uid %u, want a root owned 0700 dir\n", dir.c_str(),
                (unsigned)(st.st_mode & 07777), (unsigned)st.st_uid);
        return 2;
    }
    if (g_sock.size() >= sizeof(sockaddr_un::sun_path)) {
        fprintf(stderr, "funeos-devctl: %s is over %zu bytes\n", g_sock.c_str(), sizeof(sockaddr_un::sun_path) - 1);
        return 2;
    }
    return 0;
}

int dial()
{
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, g_sock.c_str(), g_sock.size() + 1);
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (s < 0) {
        fprintf(stderr, "funeos-devctl: socket: %s\n", strerror(errno));
        return -1;
    }
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        int e = errno;
        close(s);
        if (e == ENOENT || e == ECONNREFUSED)
            gone(g_sock);
        else
            fprintf(stderr, "funeos-devctl: %s: %s\n", g_sock.c_str(), strerror(e));
        return -1;
    }
    return s;
}

bool put(int s, const std::string& line)
{
    if (send(s, line.data(), line.size(), MSG_NOSIGNAL) == (ssize_t)line.size())
        return true;
    fprintf(stderr, "funeos-devctl: %s: %s\n", g_sock.c_str(), strerror(errno));
    return false;
}

bool take(int s, int wait_ms, std::string& out)
{
    pollfd p{s, POLLIN, 0};
    int pr = poll(&p, 1, wait_ms);
    ssize_t n = pr == 1 ? recv(s, g_buf, sizeof g_buf, MSG_TRUNC | MSG_DONTWAIT) : -1;
    if (pr == 1 && n < 0 && errno == ECONNRESET)
        n = recv(s, g_buf, sizeof g_buf, MSG_TRUNC | MSG_DONTWAIT);
    if (n <= 0) {
        fprintf(stderr, "funeos-devctl: no reply from %s\n", g_sock.c_str());
        return false;
    }
    if ((size_t)n > fd::kDevReserve) {
        fprintf(stderr, "funeos-devctl: a reply of %zd bytes, over %zu\n", n, fd::kDevReserve);
        return false;
    }
    out.assign(g_buf, (size_t)n);
    return true;
}

int ask(const std::string& line, long wait_ms, std::string& out)
{
    int s = dial();
    if (s < 0)
        return 2;
    bool ok = put(s, line) && take(s, (int)wait_ms + 2000, out);
    close(s);
    return ok ? 0 : 2;
}

void lift_key()
{
    if (!g_key_live)
        return;
    ssize_t w = write(g_key_out, g_key_ups, sizeof g_key_ups);
    (void)w;
    g_key_live = 0;
}

void on_signal(int)
{
    if (g_live && g_out >= 0) {
        ssize_t w = write(g_out, g_ups, g_ups_n * sizeof g_ups[0]);
        (void)w;
    }
    lift_key();
    _exit(2);
}

void trap()
{
    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sigfillset(&sa.sa_mask);
    for (int s : {SIGTERM, SIGHUP, SIGINT, SIGPIPE})
        sigaction(s, &sa, nullptr);
}

void add(std::vector<input_event>& v, int type, int code, int value)
{
    input_event e{};
    e.type = (uint16_t)type;
    e.code = (uint16_t)code;
    e.value = value;
    v.push_back(e);
}

void arm_ups(const std::vector<input_event>& u)
{
    g_live = 0;
    g_ups_n = std::min(u.size(), sizeof g_ups / sizeof g_ups[0]);
    std::copy(u.begin(), u.begin() + (long)g_ups_n, g_ups);
}

struct Rt {
    int pol = -1;
    sched_param sp{};

    bool on()
    {
        if (!fd::board::kUiRt)
            return true;
        pol = sched_getscheduler(0);
        sched_param p{};
        p.sched_priority = 3;
        if (pol >= 0 && sched_getparam(0, &sp) == 0 && sched_setscheduler(0, SCHED_FIFO, &p) == 0)
            return true;
        fprintf(stderr, "funeos-devctl: SCHED_FIFO 3: %s\n", strerror(errno));
        return false;
    }

    void off()
    {
        if (fd::board::kUiRt && pol >= 0 && sched_setscheduler(0, pol, &sp) != 0)
            fprintf(stderr, "funeos-devctl: scheduler restore: %s\n", strerror(errno));
        pol = -1;
    }
};

struct Opts {
    Words pos;
    std::string sig, then, flags, key;
    long then_ms = 0, key_at = 0, again = -1;
    bool moving = false, back = false, held = false;
};

bool parse(int argc, char** argv, Opts& o)
{
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--sig" && i + 1 < argc && hex(argv[i + 1])) {
            o.sig = argv[++i];
        } else if (a == "--moving") {
            o.moving = true;
        } else if (a == "--back") {
            o.back = true;
        } else if (a == "--again" && i + 1 < argc && o.again < 0 && num(argv[i + 1], 0, kAgainMaxMs, o.again)) {
            i++;
        } else if (a == "--key" && i + 2 < argc && o.key.empty() && word(argv[i + 1]) &&
                   num(argv[i + 2], 1, fd::kDevWaitMaxMs, o.key_at)) {
            o.key = argv[i + 1];
            i += 2;
        } else if (a == "--held" && i + 2 < argc && o.key.empty() && word(argv[i + 1]) &&
                   num(argv[i + 2], 0, kHeldMaxMs, o.key_at)) {
            o.key = argv[i + 1];
            o.held = true;
            i += 2;
        } else if (a == "--then" && i + 2 < argc && kind_word(argv[i + 1]) &&
                   num(argv[i + 2], 1, fd::kDevWaitMaxMs, o.then_ms)) {
            o.then = argv[i + 1];
            i += 2;
        } else if (a == "--allow" && i + 1 < argc && word(argv[i + 1])) {
            o.flags += std::string(" --allow ") + argv[++i];
        } else if (a == "--hold" || a == "--scrob" || a == "--sound") {
            o.flags += " " + a;
        } else if (pre(a, "--")) {
            return false;
        } else {
            o.pos.push_back(a);
        }
    }
    return true;
}

struct El {
    std::string id, node, form, sig, head, line, dir;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0, rx = 0, ry = 0, slot = -1, rows = 0;
    bool rest = false, off = false;
};

int rect(const std::string& id, El& e)
{
    std::string r;
    if (int k = ask("rect " + id, 0, r))
        return k;
    Words w = words(r);
    e = El{};
    e.line = r;
    if (w.size() == 4 && w[1] == "off") {
        e.id = id;
        e.head = w[0];
        e.off = true;
        e.dir = w[2];
        e.rows = ival(w[3]);
        return 0;
    }
    if (w.size() < 23 || w[1] != "rect" || w[7] != "raw" || w[10] != "node" || w[13] != "slot" || w[15] != "sig" ||
        w[19] != "rest")
        return failed(r);
    e.head = w[0];
    e.id = w[2];
    e.x0 = ival(w[3]);
    e.y0 = ival(w[4]);
    e.x1 = ival(w[5]);
    e.y1 = ival(w[6]);
    e.rx = ival(w[8]);
    e.ry = ival(w[9]);
    e.node = w[11];
    e.form = w[12];
    e.slot = ival(w[14]);
    e.sig = w[16];
    e.rest = w[20] == "1";
    return 0;
}

int ready(const Words& ids, std::vector<El>& els, const Opts& o)
{
    for (int pass = 0;; pass++) {
        els.assign(ids.size(), El{});
        std::string moving;
        for (size_t i = 0; i < ids.size(); i++) {
            if (int k = rect(ids[i], els[i]))
                return k;
            if (els[i].off)
                return 0;
            if (!els[i].rest && moving.empty())
                moving = els[i].head;
        }
        if (moving.empty() || o.moving)
            return 0;
        if (pass) {
            fprintf(stderr, "funeos-devctl: err moving\n");
            return 1;
        }
        std::string r;
        if (int k = ask("wait rest after " + moving + " 3000", 3000, r))
            return k;
    }
}

int offscreen(const std::vector<El>& els)
{
    for (const El& e : els)
        if (e.off) {
            fprintf(stderr, "funeos-devctl: offscreen %s %s %d\n", e.id.c_str(), e.dir.c_str(), e.rows);
            return 1;
        }
    return 0;
}

struct Pt {
    std::string id;
    int mx = 500, my = 500;
    bool at = false;
};

bool point(const std::string& s, Pt& p)
{
    p = Pt{};
    size_t a = s.rfind('@');
    if (a == std::string::npos) {
        p.id = s;
        return !s.empty();
    }
    size_t c = s.find(',', a);
    long x = 0, y = 0;
    if (!a || c == std::string::npos || !num(s.substr(a + 1, c - a - 1), 0, 1000, x) ||
        !num(s.substr(c + 1), 0, 1000, y))
        return false;
    p.id = s.substr(0, a);
    p.mx = (int)x;
    p.my = (int)y;
    p.at = true;
    return true;
}

struct Spot {
    int rx = 0, ry = 0;
    double px = 0, py = 0;
    std::string under, cls;
};

Spot centre(const El& e)
{
    Spot p;
    p.rx = e.rx;
    p.ry = e.ry;
    p.px = (e.x0 + e.x1) / 2.0;
    p.py = (e.y0 + e.y1) / 2.0;
    return p;
}

int spot(const std::string& id, int mx, int my, Spot& p)
{
    std::string r;
    if (int k = ask("raw " + id + " " + std::to_string(mx) + " " + std::to_string(my), 0, r))
        return k;
    Words w = words(r);
    if (w.size() != 11 || w[1] != "raw" || w[7] != "under" || w[9] != "cls")
        return failed(r);
    p.px = ival(w[3]);
    p.py = ival(w[4]);
    p.rx = ival(w[5]);
    p.ry = ival(w[6]);
    p.under = w[8];
    p.cls = w[10];
    return 0;
}

std::string scope_of(const std::string& id)
{
    size_t d = id.find('.');
    if (d != std::string::npos && (!id.compare(0, d, "page") || !id.compare(0, d, "dialog")))
        d = id.find('.', d + 1);
    return id.substr(0, d);
}

bool digits(const std::string& s)
{
    size_t i = !s.empty() && s[0] == '-';
    if (i >= s.size())
        return false;
    for (; i < s.size(); i++)
        if (s[i] < '0' || s[i] > '9')
            return false;
    return true;
}

struct Hit {
    int a = -1, mine = 0;
    bool quiet = false;
    std::string id;
};

bool hit_of(const Words& w, Hit& h)
{
    h = Hit{};
    if (w[1] != "hit" || w.size() < 6)
        return false;
    if (digits(w[4])) {
        h.quiet = true;
        h.a = ival(w[4]);
        h.mine = ival(w[5]);
        return true;
    }
    h.a = w[4] == "down" ? 1 : w[4] == "up" ? 0 : w[4] == "refused" ? 2 : w[4] == "dropped" ? 3
          : w[4] == "held" ? 4 : w[4] == "dragged" ? 5 : -1;
    h.id = w.size() > 6 ? w[6] : w[5];
    return h.a >= 0;
}

bool scroll_of(const Words& w, const std::string& scope, long& delta, bool& mine)
{
    if (w[1] != "scroll" || w.size() < 6)
        return false;
    bool quiet = digits(w[4]);
    delta = strtol(w[quiet ? 4 : 5].c_str(), nullptr, 10);
    mine = quiet ? w[5] == "1" : w[4] == scope;
    return true;
}

bool key_rec(const Words& w, const char* mine = "1")
{
    if (w[1] != "key" || w.size() < 7)
        return false;
    size_t m = digits(w[4]) ? 6 : 7;
    return w.size() > m && w[m] == mine;
}

bool key_is(const Words& w, const char* name)
{
    size_t i = digits(w[4]) ? 7 : 4;
    return w.size() > i && w[i] == name;
}

int scan(std::string after, int64_t until_ns, const Look& look, const std::string& kind = {})
{
    for (;;) {
        std::string r;
        if (int k = ask("events after " + after, 0, r))
            return k;
        Words l = lines(r);
        Words h = l.empty() ? Words{} : words(l[0]);
        if (h.size() != 5 || h[1] != "events" || h[3] != "lost" || h[4] != "0")
            return failed(l.empty() ? r : l[0] + "\n");
        bool more = false;
        for (size_t i = 1; i < l.size(); i++) {
            Words w = words(l[i]);
            if (w.size() == 2 && w[0] == "more") {
                after = w[1];
                more = true;
                continue;
            }
            if (w.size() < 4)
                continue;
            after = w[0];
            if (int v = look(w, l[i]))
                return v > 0 ? 0 : 1;
        }
        if (more)
            continue;
        int64_t now = mono_ns();
        if (now >= until_ns)
            return 4;
        if (kind.empty()) {
            nap_until(now + kPollMs * kNsMs);
            continue;
        }
        long ms = (long)((until_ns - now + kNsMs - 1) / kNsMs);
        if (int k = ask("wait " + kind + " after " + after + " " + std::to_string(ms), ms, r))
            return k;
        if (pre(body(r), "err "))
            return failed(r);
    }
}

int bad(const Words& w, const std::string& l)
{
    Hit h;
    if (w[1] == "cut" || (hit_of(w, h) && (h.a == 2 || h.a == 3))) {
        show(l);
        return -1;
    }
    return 0;
}

int confirmed(int s, const char* what, long ms)
{
    if (s == 4)
        fprintf(stderr, "funeos-devctl: no %s in %ld ms\n", what, ms);
    return s == 4 ? 1 : s;
}

int over(long total)
{
    if (total <= kGestMaxMs)
        return 0;
    fprintf(stderr, "funeos-devctl: err usage, the gesture takes %ld ms, over %ld\n", total, kGestMaxMs);
    return 2;
}

struct Gest {
    int out = -1, in = -1, lease = -1, slot = -1, code = -1, kcode = -1, slots = 0, fx = 0, fy = 0, ring = 0;
    bool mtb = false, keys = false, down = false, rep = false, quiet = false, done = false, ended = false;
    std::string path, mark, kpath;
    std::vector<input_event> q;
    size_t seen = 0;
    Gest *with = nullptr, *holder = nullptr;

    Gest() = default;
    Gest(const Gest&) = delete;
    Gest& operator=(const Gest&) = delete;

    ~Gest()
    {
        g_live = 0;
        if (g_out == out)
            g_out = -1;
        for (int f : {out, in, lease})
            if (f >= 0)
                close(f);
    }

    int open(const std::string& p)
    {
        path = p;
        if (!pre(p, "/dev/input/") || p.find("..") != std::string::npos) {
            fprintf(stderr, "funeos-devctl: %s refused: not under /dev/input\n", p.c_str());
            return 2;
        }
        out = ::open(p.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        struct stat st;
        int ver = 0;
        if (out < 0 || fstat(out, &st) != 0 || ioctl(out, EVIOCGVERSION, &ver) != 0) {
            fprintf(stderr, "funeos-devctl: %s: %s\n", p.c_str(), strerror(errno));
            return 2;
        }
        if (!S_ISCHR(st.st_mode)) {
            fprintf(stderr, "funeos-devctl: %s refused: not a char device\n", p.c_str());
            return 2;
        }
        in = ::open(p.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (in < 0) {
            fprintf(stderr, "funeos-devctl: %s: %s\n", p.c_str(), strerror(errno));
            return 2;
        }
        input_absinfo a{};
        if (!keys && ioctl(out, EVIOCGABS(ABS_MT_POSITION_X), &a) == 0)
            fx = a.fuzz;
        a = input_absinfo{};
        if (!keys && ioctl(out, EVIOCGABS(ABS_MT_POSITION_Y), &a) == 0)
            fy = a.fuzz;
        a = input_absinfo{};
        if (mtb) {
            if (ioctl(out, EVIOCGABS(ABS_MT_SLOT), &a) != 0) {
                fprintf(stderr, "funeos-devctl: %s mt slot: %s\n", p.c_str(), strerror(errno));
                return 2;
            }
            slots = std::min(a.maximum + 1, kSlotsMax);
            if (slot < 0 || slot >= slots) {
                fprintf(stderr, "funeos-devctl: %s has %d slots, the player names slot %d\n", p.c_str(), slots, slot);
                return 2;
            }
        }
        input_event ev[64];
        ssize_t n;
        do
            n = read(in, ev, sizeof ev);
        while (n > 0);
        g_out = out;
        return 0;
    }

    int ids(int32_t* v)
    {
        struct {
            uint32_t code;
            int32_t v[kSlotsMax];
        } r{};
        r.code = ABS_MT_TRACKING_ID;
        if (ioctl(out, EVIOCGMTSLOTS(sizeof r), &r) != 0) {
            fprintf(stderr, "funeos-devctl: %s mt slots: %s\n", path.c_str(), strerror(errno));
            return 2;
        }
        memcpy(v, r.v, sizeof r.v);
        return 0;
    }

    int pressed(int c)
    {
        uint8_t bits[KEY_MAX / 8 + 1] = {};
        if (c < 0 || c > KEY_MAX || ioctl(out, EVIOCGKEY(sizeof bits), bits) < 0) {
            fprintf(stderr, "funeos-devctl: %s keys: %s\n", path.c_str(), strerror(errno));
            return -1;
        }
        return (bits[c / 8] >> (c % 8)) & 1;
    }

    int busy()
    {
        int b = 0;
        if (mtb) {
            int32_t v[kSlotsMax];
            if (ids(v))
                return 2;
            for (int s = 0; s < slots; s++)
                b |= v[s] != -1;
        } else {
            b = pressed(keys ? code : BTN_TOUCH);
            if (b < 0)
                return 2;
        }
        if (b)
            fprintf(stderr, "funeos-devctl: err input-busy\n");
        return b;
    }

    int grant(const std::string& line)
    {
        if (line.size() > fd::kCtlLineMax)
            return usage();
        lease = dial();
        std::string r;
        if (lease < 0 || !put(lease, line) || !take(lease, 2000, r))
            return 2;
        Words w = words(r);
        if (w.size() < 16 || w[1] != "ok" || w[3] != "node" || w[6] != "slot" || w[8] != "code" || w[10] != "until" ||
            w[12] != "ring" || w[14] != "quiet")
            return failed(r);
        const char* form = keys ? "key" : mtb ? "mt-b" : "mt-a";
        if (keys && w[5] == form) {
            path = w[4];
            code = ival(w[9]);
        }
        if (w[4] != path || w[5] != form || (keys ? code < 0 || code > KEY_MAX : ival(w[7]) != slot)) {
            fprintf(stderr, "funeos-devctl: the lease names %s %s slot %s code %s, opened %s %s slot %d code %d\n",
                    w[4].c_str(), w[5].c_str(), w[7].c_str(), w[9].c_str(), path.c_str(), form, slot, code);
            return 2;
        }
        if (with) {
            const char* tf = with->mtb ? "mt-b" : "mt-a";
            if (w.size() < 20 || w[16] != "touch" || w[17] != with->path || w[18] != tf || ival(w[19]) != with->slot) {
                std::string got = w.size() < 20 ? "none" : w[17] + " " + w[18] + " slot " + w[19];
                fprintf(stderr, "funeos-devctl: the lease names touch %s, opened %s %s slot %d\n", got.c_str(),
                        with->path.c_str(), tf, with->slot);
                return 2;
            }
        }
        if (w.size() >= 18 && w[16] == "key") {
            kpath = w[17];
            kcode = ival(w[w.size() > 18 ? 18 : 9]);
        }
        mark = w[2];
        ring = ival(w[13]);
        quiet = w[15] == "1";
        return 0;
    }

    void foreign()
    {
        if (lease < 0 || !put(lease, "foreign"))
            return;
        int64_t until = mono_ns() + kForeignMs * kNsMs;
        for (;;) {
            int64_t left = until - mono_ns();
            pollfd p{lease, POLLIN, 0};
            if (left <= 0 || poll(&p, 1, (int)(left / kNsMs) + 1) != 1 || !(p.revents & POLLIN))
                return;
            ssize_t n = recv(lease, g_buf, sizeof g_buf, MSG_TRUNC | MSG_DONTWAIT);
            if (n <= 0 || (size_t)n > fd::kDevReserve)
                return;
            if (pre(body(std::string(g_buf, (size_t)n)), "cut"))
                return;
        }
    }

    bool echo(const input_event& e)
    {
        if (e.type == EV_MSC)
            return true;
        if (keys && down && e.type == EV_KEY && e.code == code && e.value == 2) {
            rep = true;
            return true;
        }
        if (rep && e.type == EV_SYN && e.code == SYN_REPORT) {
            rep = false;
            return true;
        }
        int fz = e.type != EV_ABS ? 0 : e.code == ABS_MT_POSITION_X ? fx : e.code == ABS_MT_POSITION_Y ? fy : 0;
        for (size_t k = seen; k < q.size(); k++) {
            const input_event& w = q[k];
            if (w.type == e.type && w.code == e.code &&
                (w.value == e.value || (fz && std::abs(w.value - e.value) < 2 * fz))) {
                seen = k + 1;
                return true;
            }
        }
        return false;
    }

    int said(int wait_ms)
    {
        if (holder)
            return holder->said(wait_ms);
        pollfd p{lease, POLLIN, 0};
        if (lease < 0 || poll(&p, 1, wait_ms) != 1)
            return 0;
        std::string r;
        if (!(p.revents & POLLIN)) {
            fprintf(stderr, "funeos-devctl: the lease closed\n");
            return 1;
        }
        if (!take(lease, 0, r))
            return 1;
        if (!done || !pre(body(r), "ended"))
            return failed(r);
        close(lease);
        lease = -1;
        ended = true;
        return 0;
    }

    int check()
    {
        input_event ev[64];
        ssize_t n = 0;
        while (!done && (n = read(in, ev, sizeof ev)) > 0)
            for (ssize_t i = 0; i < n / (ssize_t)sizeof ev[0]; i++)
                if (!echo(ev[i])) {
                    if (int k = said((int)kCutWaitMs))
                        return k;
                    fprintf(stderr, "funeos-devctl: foreign input type %d code %d value %d\n", ev[i].type, ev[i].code,
                            ev[i].value);
                    return 3;
                }
        if (n < 0 && errno != EAGAIN && errno != EINTR) {
            fprintf(stderr, "funeos-devctl: %s read: %s\n", path.c_str(), strerror(errno));
            return 2;
        }
        if (mtb && down) {
            int32_t v[kSlotsMax];
            if (ids(v))
                return 2;
            for (int s = 0; s < slots; s++)
                if (s != slot && v[s] != -1) {
                    fprintf(stderr, "funeos-devctl: foreign input in slot %d, tracking id %d\n", s, v[s]);
                    return 3;
                }
        }
        return with ? with->check() : said(0);
    }

    int frame(const std::vector<input_event>& f)
    {
        q.insert(q.end(), f.begin(), f.end());
        size_t len = f.size() * sizeof f[0];
        if (write(out, f.data(), len) != (ssize_t)len) {
            fprintf(stderr, "funeos-devctl: %s write: %s\n", path.c_str(), strerror(errno));
            return 2;
        }
        return check();
    }

    int idle(int64_t at_ns)
    {
        for (;;) {
            int64_t left = at_ns - mono_ns();
            if (left <= 2 * kNsMs)
                break;
            pollfd p[3] = {{lease, POLLIN, 0}, {in, POLLIN, 0}, {with ? with->in : -1, POLLIN, 0}};
            if (poll(p, 3, (int)(left / kNsMs) - 1) > 0)
                if (int k = check())
                    return k;
        }
        nap_until(at_ns);
        return 0;
    }

    void lift()
    {
        if (!g_live)
            return;
        ssize_t w = write(out, g_ups, g_ups_n * sizeof g_ups[0]);
        (void)w;
        g_live = 0;
    }

    int end()
    {
        if (int k = check())
            return k;
        if (ended)
            return 0;
        std::string r;
        if (send(lease, "end", 3, MSG_NOSIGNAL) != 3) {
            int e = errno;
            if (int k = said(0))
                return k;
            if (ended)
                return 0;
            fprintf(stderr, "funeos-devctl: %s: %s\n", g_sock.c_str(), strerror(e));
            return 2;
        }
        if (!take(lease, 2000, r))
            return 2;
        std::string b = body(r);
        return pre(b, "ok") || pre(b, "ended") ? 0 : failed(r);
    }
};

void press_frames(const Gest& g, const Spot& a, std::vector<input_event>& dn, std::vector<input_event>& up)
{
    int tid = 0x7000 + (getpid() & 0xfff);
    add(dn, EV_ABS, ABS_MT_SLOT, g.mtb ? g.slot : 0);
    add(dn, EV_ABS, ABS_MT_TRACKING_ID, tid);
    add(dn, EV_ABS, ABS_MT_POSITION_X, a.rx);
    add(dn, EV_ABS, ABS_MT_POSITION_Y, a.ry);
    add(dn, EV_KEY, BTN_TOUCH, 1);
    add(dn, EV_SYN, SYN_REPORT, 0);
    if (g.mtb)
        add(up, EV_ABS, ABS_MT_SLOT, g.slot);
    add(up, EV_ABS, ABS_MT_TRACKING_ID, -1);
    add(up, EV_KEY, BTN_TOUCH, 0);
    add(up, EV_SYN, SYN_REPORT, 0);
}

int second_key(Gest& h, int code, bool& down, bool on)
{
    std::vector<input_event> kv;
    add(kv, EV_KEY, code, on ? 1 : 0);
    add(kv, EV_SYN, SYN_REPORT, 0);
    if (on) {
        g_key_ups[0] = kv[0];
        g_key_ups[0].value = 0;
        g_key_ups[1] = kv[1];
        g_key_out = h.out;
        g_key_live = 1;
        down = true;
    }
    int r = h.frame(kv);
    if (!on && !r) {
        g_key_live = 0;
        down = false;
    }
    return r;
}

struct Leg {
    Spot to;
    long ms = 0, hold = 0;
};

int touch(const char* kind, const El& e, const Opts& o, const Spot& a, const Spot* b, long ms, long steps, long still,
          std::string& mark, const std::vector<Leg>* path = nullptr)
{
    if (e.form != "mt-a" && e.form != "mt-b") {
        fprintf(stderr, "funeos-devctl: no touch node for %s\n", e.id.c_str());
        return 1;
    }
    Gest g;
    g.mtb = e.form == "mt-b";
    g.slot = g.mtb ? e.slot : -1;
    if (int k = g.open(e.node))
        return k;
    if (int k = g.busy())
        return k;
    std::vector<input_event> dn, up;
    press_frames(g, a, dn, up);
    arm_ups(up);
    long legs = o.back ? 2 : 1, total = ms * legs + still;
    for (size_t i = 0; path && i < path->size(); i++)
        total += (*path)[i].ms + (*path)[i].hold;
    bool keyed = !o.key.empty();
    Gest h;
    Rt rt;
    int k = g.grant(std::string("lease ") + kind + " " + e.id + " " + (o.sig.empty() ? e.sig : o.sig) + " " +
                    std::to_string(total) + o.flags + (keyed ? " --key " + o.key : ""));
    if (!k && keyed) {
        h.keys = true;
        h.code = g.kcode;
        h.holder = &g;
        k = h.open(g.kpath);
        g_out = g.out;
        if (!k)
            k = h.busy();
        if (!k)
            g.with = &h;
    }
    if (!k && g.quiet && !rt.on())
        k = 2;
    if (!k)
        k = g.check();
    if (!k) {
        mark = g.mark;
        int64_t t0 = mono_ns();
        int turn = keyed ? 0 : 2;
        auto until = [&](int64_t at) {
            for (; turn < 2; turn++) {
                int64_t due = t0 + (o.key_at + turn * kKeyMs) * kNsMs;
                if (due > at)
                    break;
                if (int r = g.idle(due))
                    return r;
                if (int r = second_key(h, h.code, h.down, !turn))
                    return r;
            }
            return g.idle(at);
        };
        g_live = 1;
        g.down = true;
        k = g.frame(dn);
        auto step = [&](const Spot& from, const Spot& to, double at, int64_t due) {
            std::vector<input_event> mv;
            if (g.mtb)
                add(mv, EV_ABS, ABS_MT_SLOT, g.slot);
            add(mv, EV_ABS, ABS_MT_POSITION_X, from.rx + (int)std::lround((to.rx - from.rx) * at));
            add(mv, EV_ABS, ABS_MT_POSITION_Y, from.ry + (int)std::lround((to.ry - from.ry) * at));
            add(mv, EV_SYN, SYN_REPORT, 0);
            int r = until(due);
            return r ? r : g.frame(mv);
        };
        for (long i = 1; !k && b && i <= steps * legs; i++)
            k = step(a, *b, (double)(i > steps ? 2 * steps - i : i) / steps, t0 + ms * kNsMs * i / steps);
        int64_t from_ns = t0 + still * kNsMs;
        const Spot* from = &a;
        for (size_t j = 0; !k && path && j < path->size(); j++) {
            const Leg& leg = (*path)[j];
            long n = std::max(1L, leg.ms / kMoveMs);
            for (long i = 1; !k && i <= n; i++)
                k = step(*from, leg.to, (double)i / n, from_ns + leg.ms * kNsMs * i / n);
            from_ns += (leg.ms + leg.hold) * kNsMs;
            from = &leg.to;
        }
        if (!k)
            k = until(t0 + total * kNsMs);
        if (!k) {
            k = g.frame(up);
            g_live = 0;
            g.down = false;
            g.done = h.done = true;
        }
    }
    if (k == 3)
        g.foreign();
    if (k) {
        g.lift();
        lift_key();
    }
    rt.off();
    if (k)
        return k;
    bool lifted = false, key = !keyed;
    long wait = keyed ? std::max(kEndWaitMs, kKeyEndMs) : kEndWaitMs;
    int s = scan(mark, mono_ns() + wait * kNsMs, [&](const Words& w, const std::string&) {
        Hit r;
        bool hit = hit_of(w, r);
        if (w[1] == "cut" || (hit && (r.a == 2 || r.a == 3)))
            return 1;
        lifted = lifted || (hit && r.a == 0);
        key = key || key_rec(w);
        return lifted && key ? 1 : 0;
    });
    if (s == 1 || s == 2)
        return s;
    return g.end();
}

int press(const char* kind, const std::string& name, long ms, long n, const Opts& o, std::string& mark, long gap = -1,
          long again = -1)
{
    long rp = fd::board::kRingPairMs, d = std::max(1L, rp / 6);
    bool twice = gap >= 0;
    bool two = twice && again >= 0;
    long one = 2 * ms + gap, total = n ? (n - 1) * 2 * rp + 3 * d : two ? 2 * one + again : twice ? one : ms;
    long lead = o.held ? o.key_at : 0;
    total += o.held ? lead + kKeyMs : 0;
    std::string line = std::string("lease ") + kind + " " + name + " - " + std::to_string(total) + o.flags;
    if (n)
        line += " --count " + std::to_string(n);
    if (twice)
        line += " --double";
    bool keyed = !o.key.empty();
    if (keyed)
        line += " --key " + o.key;
    Gest g, h;
    g.keys = h.keys = true;
    int k = g.grant(line);
    if (!k && n && g.ring != rp) {
        fprintf(stderr, "funeos-devctl: the lease names ring %d ms, this client is built for %ld\n", g.ring, rp);
        k = 2;
    }
    if (!k)
        k = g.open(g.path);
    if (!k)
        k = g.busy();
    bool apart = keyed && g.kpath != g.path;
    if (!k && apart) {
        h.code = g.kcode;
        h.holder = &g;
        k = h.open(g.kpath);
        g_out = g.out;
        if (!k)
            k = h.busy();
        if (!k)
            g.with = &h;
    } else if (!k && keyed) {
        k = g.pressed(g.kcode);
        if (k == 1)
            fprintf(stderr, "funeos-devctl: err input-busy\n");
        k = k < 0 ? 2 : k;
    }
    if (k) {
        if (g.lease >= 0)
            send(g.lease, "end", 3, MSG_NOSIGNAL);
        return k;
    }
    std::vector<input_event> dn, up;
    add(dn, EV_KEY, g.code, 1);
    add(dn, EV_SYN, SYN_REPORT, 0);
    add(up, EV_KEY, g.code, 0);
    add(up, EV_SYN, SYN_REPORT, 0);
    arm_ups(up);
    Rt rt;
    if (g.quiet && !rt.on())
        return 2;
    mark = g.mark;
    int64_t t0 = mono_ns();
    g_live = 1;
    Gest& v = apart ? h : g;
    if (o.held)
        k = g.check();
    if (!k && o.held)
        k = second_key(v, g.kcode, h.down, true);
    for (long i = 0; !k && i < (n ? n * 4 : two ? 8 : twice ? 4 : 2); i++) {
        bool on = i % 2 == 0;
        for (int j = 0; !k && keyed && !o.held && !on && j < 2; j++) {
            k = g.idle(t0 + (o.key_at + j * kKeyMs) * kNsMs);
            if (!k)
                k = second_key(v, g.kcode, h.down, !j);
        }
        if (k)
            break;
        k = g.idle(t0 + (n ? lead + (i / 4) * 2 * rp + (i % 4) * d
                           : (i / 4) * (one + again) + (i % 4 / 2) * (ms + gap) + (i % 2) * ms) *
                            kNsMs);
        if (!k && on)
            k = g.check();
        if (k)
            break;
        g.down = on;
        k = g.frame(on ? dn : up);
    }
    if (!k && o.held)
        k = g.idle(t0 + total * kNsMs);
    if (!k && o.held)
        k = second_key(v, g.kcode, h.down, false);
    g.done = h.done = !k;
    if (k == 3)
        g.foreign();
    if (k) {
        lift_key();
        g.lift();
    }
    g_live = 0;
    rt.off();
    if (k)
        return k;
    long got = 0, want = n ? n : two || keyed ? 2 : 1;
    bool other = !o.held;
    int s = scan(mark, mono_ns() + kKeyEndMs * kNsMs, [&](const Words& w, const std::string&) {
        Hit h;
        if (w[1] == "cut" || (hit_of(w, h) && h.a == 2))
            return 1;
        got += key_rec(w);
        other = other || key_rec(w, "2");
        return got >= want && other ? 1 : 0;
    });
    if (s == 1 || s == 2)
        return s;
    return g.end();
}

int pair(const std::string& name, const std::vector<El>& els, long gap, const Opts& o, std::string& mark, double& sent)
{
    const El& t = els.back();
    bool keys = !name.empty();
    if (t.form != "mt-a" && t.form != "mt-b") {
        fprintf(stderr, "funeos-devctl: no touch node for %s\n", t.id.c_str());
        return 1;
    }
    Gest g, h;
    Gest& p = keys ? h : g;
    g.keys = keys;
    p.mtb = t.form == "mt-b";
    p.slot = p.mtb ? t.slot : -1;
    if (keys) {
        g.with = &h;
        h.holder = &g;
    }
    if (int k = p.open(t.node))
        return k;
    if (int k = p.busy())
        return k;
    int k = g.grant("lease " + (keys ? "key " + name : "tap " + els[0].id) + " " + (o.sig.empty() ? t.sig : o.sig) +
                    " " + std::to_string(2 * kTapMs + gap) + " --pair " + t.id + o.flags);
    if (!k && keys)
        k = g.open(g.path);
    if (!k && keys)
        k = g.busy();
    Rt rt;
    if (!k && g.quiet && !rt.on())
        k = 2;
    if (k) {
        if (g.lease >= 0)
            send(g.lease, "end", 3, MSG_NOSIGNAL);
        return k;
    }
    std::vector<input_event> dn[2], up[2];
    if (keys) {
        add(dn[0], EV_KEY, g.code, 1);
        add(dn[0], EV_SYN, SYN_REPORT, 0);
        add(up[0], EV_KEY, g.code, 0);
        add(up[0], EV_SYN, SYN_REPORT, 0);
    } else {
        press_frames(g, centre(els[0]), dn[0], up[0]);
    }
    press_frames(p, centre(t), dn[1], up[1]);
    mark = g.mark;
    int64_t at = mono_ns(), off = at;
    Gest* c = &g;
    for (int i = 0; !k && i < 2; i++) {
        k = g.idle(at);
        if (!k)
            k = g.check();
        if (k)
            break;
        c = i ? &p : &g;
        arm_ups(up[i]);
        g_out = c->out;
        g_live = 1;
        c->down = true;
        int64_t on = mono_ns();
        sent = (double)(on - off) / kNsMs;
        k = c->frame(dn[i]);
        if (!k)
            k = g.idle(on + kTapMs * kNsMs);
        if (k)
            break;
        off = mono_ns();
        k = c->frame(up[i]);
        if (!k) {
            g_live = 0;
            c->down = false;
        }
        at = off + gap * kNsMs;
    }
    g.done = h.done = !k;
    if (k == 3)
        g.foreign();
    if (k)
        c->lift();
    rt.off();
    if (k)
        return k;
    int ups = 0, want = keys ? 1 : 2;
    bool key = !keys;
    int s = scan(mark, mono_ns() + std::max(kEndWaitMs, kKeyEndMs) * kNsMs, [&](const Words& w, const std::string&) {
        Hit r;
        if (w[1] == "cut" || (hit_of(w, r) && r.a > 1))
            return 1;
        key = key || key_rec(w);
        ups += w[1] == "hit" && r.a == 0;
        return key && ups >= want ? 1 : 0;
    });
    if (s == 1 || s == 2)
        return s;
    return g.end();
}

int timing(const char* name, long& v)
{
    std::string r;
    if (int k = ask("timing", 0, r))
        return k;
    Words w = words(r);
    for (size_t i = 2; w.size() > 1 && w[1] == "timing" && i + 1 < w.size(); i++)
        if (w[i] == name) {
            v = strtol(w[i + 1].c_str(), nullptr, 10);
            return 0;
        }
    return failed(r);
}

bool hit_is(const Hit& h, const std::string& id, int nth = 1)
{
    if (h.quiet)
        return h.mine == nth;
    return h.id == id || (h.id == "kbd.key" && pre(id, "kbd.key."));
}

int confirm_tap(std::string& mark, const std::string& id)
{
    int st = 0;
    std::string at = mark;
    int k = confirmed(scan(mark, mono_ns() + kConfirmMs * kNsMs,
                           [&](const Words& w, const std::string& l) {
                               if (int b = bad(w, l))
                                   return b;
                               Hit h;
                               if (!hit_of(w, h))
                                   return 0;
                               show(l);
                               if (h.a != (st ? 0 : 1) || !hit_is(h, id))
                                   return -1;
                               at = w[0];
                               return st++ ? 1 : 0;
                           }),
                      "hit down and up", kConfirmMs);
    if (!k)
        mark = at;
    return k;
}

int confirm_pair(std::string& mark, const std::vector<El>& els, bool keys)
{
    size_t st = 0, want = els.size() * 2;
    bool key = !keys;
    std::string at = mark;
    int k = confirmed(scan(mark, mono_ns() + kConfirmMs * kNsMs,
                           [&](const Words& w, const std::string& l) {
                               if (int b = bad(w, l))
                                   return b;
                               if (keys && key_rec(w)) {
                                   show(l);
                                   key = true;
                                   return st == want ? 1 : 0;
                               }
                               Hit h;
                               if (!hit_of(w, h))
                                   return 0;
                               show(l);
                               const std::string& id = els[std::min(st / 2, els.size() - 1)].id;
                               int nth = id == els[0].id && !keys ? 1 : 2;
                               if (st == want || h.a != (st % 2 ? 0 : 1) || !hit_is(h, id, nth))
                                   return -1;
                               at = w[0];
                               return ++st == want && key ? 1 : 0;
                           }),
                      "report of both inputs", kConfirmMs);
    if (!k)
        mark = at;
    return k;
}

int confirm_long(std::string& mark, const std::string& id)
{
    int st = 0;
    std::string prev = mark, at = mark;
    int k = confirmed(scan(mark, mono_ns() + kConfirmMs * kNsMs,
                           [&](const Words& w, const std::string& l) {
                               std::string was = prev;
                               prev = w[0];
                               if (int b = bad(w, l))
                                   return b;
                               if (st && (w[1] == "page" || w[1] == "overlay")) {
                                   show(l);
                                   at = was;
                                   return 1;
                               }
                               Hit h;
                               if (!hit_of(w, h) || (st && h.a == 0))
                                   return 0;
                               show(l);
                               if (st && h.a == 4) {
                                   at = w[0];
                                   return 1;
                               }
                               if (st || h.a != 1 || !hit_is(h, id))
                                   return -1;
                               st = 1;
                               return 0;
                           }),
                      "page or overlay record after the hit down", kConfirmMs);
    if (!k)
        mark = at;
    return k;
}

int confirm_swipe(const std::string& mark, const std::string& id, double dx, double dy, const Opts& o)
{
    std::string sc = scope_of(id);
    double d = std::fabs(dx) > std::fabs(dy) ? dx : dy;
    long ms = o.then.empty() ? kConfirmMs : o.then_ms;
    return confirmed(scan(mark, mono_ns() + ms * kNsMs,
                          [&](const Words& w, const std::string& l) {
                              if (int b = bad(w, l))
                                  return b;
                              if (!o.then.empty() && w[1] == o.then) {
                                  show(l);
                                  return 1;
                              }
                              long v = 0;
                              bool mine = false;
                              if (o.then.empty() && scroll_of(w, sc, v, mine)) {
                                  if (!mine || !v || (d < 0) != (v > 0))
                                      return 0;
                                  show(l);
                                  return 1;
                              }
                              Hit h;
                              if (o.then.empty() && sc == "style" && hit_of(w, h) && h.a == 5) {
                                  show(l);
                                  return 1;
                              }
                              if (o.then.empty() && sc == "style" && hit_of(w, h) && h.a == 0 && h.id == id) {
                                  show(l);
                                  fprintf(stderr, "funeos-devctl: the player took it as a tap on %s\n", id.c_str());
                                  return -1;
                              }
                              if (!hit_of(w, h) || h.a != 1 || h.quiet || h.id == "none" || scope_of(h.id) == sc)
                                  return 0;
                              show(l);
                              return -1;
                          },
                          o.then),
                     o.then.empty() ? "scroll record of the swipe's scope" : "--then record", ms);
}

int confirm_keys(std::string& mark, long n, const char* name = nullptr)
{
    long got = 0;
    std::string at = mark;
    int k = confirmed(scan(mark, mono_ns() + kConfirmMs * kNsMs,
                           [&](const Words& w, const std::string& l) {
                               if (int b = bad(w, l))
                                   return b;
                               if (!key_rec(w))
                                   return 0;
                               show(l);
                               if (name && !key_is(w, name))
                                   return -1;
                               at = w[0];
                               return ++got >= n ? 1 : 0;
                           }),
                      "board key record", kConfirmMs);
    if (!k)
        mark = at;
    return k;
}

int then(const Opts& o, const std::string& mark)
{
    return confirmed(scan(mark, mono_ns() + o.then_ms * kNsMs,
                          [&](const Words& w, const std::string& l) {
                              if (w[1] != o.then)
                                  return 0;
                              show(l);
                              return 1;
                          },
                          o.then),
                     "--then record", o.then_ms);
}

bool allowed(const std::string& cls, const std::string& flags)
{
    if (cls == "ui")
        return true;
    Words f = words(flags);
    for (size_t i = 0; i <= cls.size();) {
        size_t j = std::min(cls.find(',', i), cls.size());
        bool in = false;
        for (size_t k = 0; k + 1 < f.size(); k++)
            in = in || (f[k] == "--allow" && f[k + 1] == cls.substr(i, j - i));
        if (!in)
            return false;
        i = j + 1;
    }
    return true;
}

int reveal(const std::string& id, const Opts& o, std::string& mark)
{
    std::string content = scope_of(id) + ".content";
    long limit = -1;
    for (long n = 0;; n++) {
        std::vector<El> els;
        if (int k = ready({id}, els, o))
            return k;
        if (mark.empty())
            mark = els[0].head;
        if (!els[0].off) {
            fwrite(els[0].line.data(), 1, els[0].line.size(), stdout);
            return 0;
        }
        if (limit < 0)
            limit = els[0].rows + 1;
        if (n >= limit) {
            fprintf(stderr, "funeos-devctl: %s still off %s %d after %ld swipes\n", id.c_str(), els[0].dir.c_str(),
                    els[0].rows, n);
            return 1;
        }
        bool down = els[0].dir == "down";
        std::vector<El> c;
        if (int k = ready({content}, c, o))
            return k;
        if (int k = offscreen(c))
            return k;
        Spot a, b;
        bool start = false;
        for (int y : {750, 650, 550}) {
            if (int k = spot(content, 500, down ? y : 1000 - y, a))
                return k;
            start = a.under == "-" || allowed(a.cls, o.flags);
            if (start)
                break;
        }
        if (!start) {
            fprintf(stderr, "funeos-devctl: err nostart %s\n", content.c_str());
            return 1;
        }
        if (int k = spot(content, 500, down ? 250 : 750, b))
            return k;
        std::string m;
        if (int k = touch("swipe", c[0], o, a, &b, kRevealMs, kRevealSteps, kRevealStill, m))
            return k;
        if (!o.moving) {
            std::string r;
            if (int k = ask("wait rest after " + m + " 3000", 3000, r))
                return k;
        }
    }
}

int run(const std::string& verb, const Opts& o, std::string& mark)
{
    const Words& p = o.pos;
    long ms = 0, n = 0;
    if ((o.back && verb != "swipe") || (o.again >= 0 && verb != "double") ||
        (!o.key.empty() && (o.held ? verb != "knob" : verb != "swipe" && verb != "key")))
        return usage();
    if (verb == "key") {
        ms = kKeyMs;
        if (p.empty() || p.size() > 2 || (p.size() == 2 && !num(p[1], 1, fd::kDevWaitMaxMs, ms)))
            return usage();
        if (int k = over(ms))
            return k;
        if (!o.key.empty() && o.key_at + kKeyMs >= ms) {
            fprintf(stderr, "funeos-devctl: err usage, the second key is up at %ld ms, the first at %ld\n",
                    o.key_at + kKeyMs, ms);
            return 2;
        }
        if (int k = press("key", p[0], ms, 0, o, mark))
            return k;
        return confirm_keys(mark, o.key.empty() ? 1 : 2);
    }
    if (verb == "double") {
        long gap = kGapMaxMs;
        if (p.empty() || p.size() > 2 || p[0] != "play" || (p.size() == 2 && !num(p[1], 0, kGapMaxMs, gap)))
            return usage();
        std::string r;
        if (int k = ask("get state", 0, r))
            return k;
        Words w = words(r);
        bool styled = std::find(w.begin(), w.end(), "first") != w.end();
        if (int k = press("key", p[0], kKeyMs, 0, o, mark, gap, o.again))
            return k;
        return confirm_keys(mark, (o.again < 0 ? 1 : 2) * (styled ? 2 : 1), styled ? "play" : "playdouble");
    }
    if (verb == "knob") {
        n = 1;
        if (p.empty() || p.size() > 2 || (p[0] != "cw" && p[0] != "ccw") || (p.size() == 2 && !num(p[1], 1, 50, n)))
            return usage();
        long rp = fd::board::kRingPairMs;
        if (rp <= 0) {
            fprintf(stderr, "funeos-devctl: no knob on this board\n");
            return 1;
        }
        if (int k = over((o.held ? o.key_at + kKeyMs : 0) + (n - 1) * 2 * rp + 3 * std::max(1L, rp / 6)))
            return k;
        if (int k = press("knob", "ring." + p[0], 0, n, o, mark))
            return k;
        return confirm_keys(mark, n);
    }
    if (verb == "reveal") {
        if (p.size() != 1)
            return usage();
        return reveal(p[0], o, mark);
    }
    if (verb == "tap" || verb == "longpress") {
        ms = kTapMs;
        if (p.empty() || p.size() > 2 || (p.size() == 2 && !num(p[1], 1, fd::kDevWaitMaxMs, ms)))
            return usage();
        if (p.size() == 1 && verb == "longpress") {
            if (timing("keyhold", ms))
                return 2;
            ms += 200;
        }
        if (int k = over(ms))
            return k;
        std::vector<El> els;
        if (int k = ready({p[0]}, els, o))
            return k;
        if (int k = offscreen(els))
            return k;
        if (int k = touch(verb.c_str(), els[0], o, centre(els[0]), nullptr, ms, 0, 0, mark))
            return k;
        return verb == "tap" ? confirm_tap(mark, els[0].id) : confirm_long(mark, els[0].id);
    }
    if (verb == "drag") {
        size_t to = p.size() < 5 ? 0 : (p.size() - 2) / 3;
        Pt at;
        long hold = 0;
        if (!to || to > kDragLegs || p.size() != 2 + 3 * to || !point(p[0], at) ||
            !num(p[1], 0, fd::kDevWaitMaxMs, hold))
            return usage();
        std::vector<Pt> pts{at};
        std::vector<Leg> legs(to);
        long total = hold;
        for (size_t i = 0; i < to; i++) {
            if (!point(p[2 + 3 * i], at) || !num(p[3 + 3 * i], 1, fd::kDevWaitMaxMs, legs[i].ms) ||
                !num(p[4 + 3 * i], 0, fd::kDevWaitMaxMs, legs[i].hold))
                return usage();
            pts.push_back(at);
            total += legs[i].ms + legs[i].hold;
        }
        if (int k = over(total))
            return k;
        Words ids;
        for (const Pt& q : pts)
            ids.push_back(q.id);
        std::vector<El> els;
        if (int k = ready(ids, els, o))
            return k;
        if (int k = offscreen(els))
            return k;
        std::vector<Spot> spots;
        for (size_t i = 0; i < pts.size(); i++) {
            Spot s = centre(els[i]);
            if (int k = pts[i].at ? spot(els[i].id, pts[i].mx, pts[i].my, s) : 0)
                return k;
            spots.push_back(s);
        }
        for (size_t i = 0; i < to; i++)
            legs[i].to = spots[i + 1];
        if (int k = touch("swipe", els[0], o, spots[0], nullptr, 0, 0, hold, mark, &legs))
            return k;
        return confirm_swipe(mark, els[0].id, spots[to].px - spots[0].px, spots[to].py - spots[0].py, o);
    }
    if (verb == "pair") {
        if (p.size() != 4 || (p[0] != "key" && p[0] != "tap") || !num(p[3], 0, kGapMaxMs, ms))
            return usage();
        bool keys = p[0] == "key";
        if (keys && p[1] != "next" && p[1] != "prev" && p[1] != "play")
            return usage();
        std::vector<El> els;
        if (int k = ready(keys ? Words{p[2]} : Words{p[1], p[2]}, els, o))
            return k;
        if (int k = offscreen(els))
            return k;
        double sent = 0;
        if (int k = pair(keys ? p[1] : "", els, ms, o, mark, sent))
            return k;
        if (int k = confirm_pair(mark, els, keys))
            return k;
        printf("gap %ld sent %.1f\n", ms, sent);
        return 0;
    }
    long steps = 0;
    if (p.size() < 3 || p.size() > (verb == "swipe" ? 4u : 3u) || !num(p[2], 1, fd::kDevWaitMaxMs, ms) ||
        (p.size() == 4 && !num(p[3], 1, 100, steps)))
        return usage();
    Pt a, b;
    if (!point(p[0], a) || !point(p[1], b))
        return usage();
    long still = verb == "swipe" ? ms / (steps ? steps : kSteps) : 0;
    if (!steps)
        steps = std::max(kSteps, (ms + kMoveMs / 2) / kMoveMs);
    long total = ms * (o.back ? 2 : 1) + still;
    if (int k = over(total))
        return k;
    if (!o.key.empty() && o.key_at + kKeyMs > total) {
        fprintf(stderr, "funeos-devctl: err usage, the key is up at %ld ms, the finger at %ld\n", o.key_at + kKeyMs,
                total);
        return 2;
    }
    std::vector<El> els;
    if (int k = ready({a.id, b.id}, els, o))
        return k;
    if (int k = offscreen(els))
        return k;
    Spot sa = centre(els[0]), sb = centre(els[1]);
    if (int k = a.at ? spot(els[0].id, a.mx, a.my, sa) : 0)
        return k;
    if (int k = b.at ? spot(els[1].id, b.mx, b.my, sb) : 0)
        return k;
    if (int k = touch(verb.c_str(), els[0], o, sa, &sb, ms, steps, still, mark))
        return k;
    if (!o.key.empty()) {
        std::string at = mark;
        if (int k = confirm_keys(at, 1))
            return k;
    }
    return confirm_swipe(mark, els[0].id, sb.px - sa.px, sb.py - sa.py, o);
}

int plain(int argc, char** argv)
{
    std::string line;
    for (int i = 1; i < argc; i++)
        line += std::string(i > 1 ? " " : "") + argv[i];
    if (line.size() > fd::kCtlLineMax)
        return usage();
    long wait_ms = 0;
    if (!strcmp(argv[1], "wait")) {
        char* end = nullptr;
        errno = 0;
        wait_ms = strtol(argv[argc - 1], &end, 10);
        if (argc < 4 || *end || errno || wait_ms < 1 || wait_ms > fd::kDevWaitMaxMs)
            return usage();
    }
    if (int k = setup())
        return k;
    std::string r;
    if (int k = ask(line, wait_ms, r))
        return k;
    fwrite(r.data(), 1, r.size(), stdout);
    return rc_of(body(r));
}

}

int main(int argc, char** argv)
{
    if (argc < 2)
        return usage();
    std::string verb = argv[1];
    static const char* const kGestures[] = {"tap", "longpress", "swipe", "fling", "reveal",
                                            "key", "double",    "knob",  "pair",  "drag"};
    bool gesture = false;
    for (const char* g : kGestures)
        gesture = gesture || verb == g;
    if (!gesture)
        return plain(argc, argv);
    Opts o;
    if (!parse(argc, argv, o))
        return usage();
    if (geteuid() != 0) {
        fprintf(stderr, "funeos-devctl: run as root\n");
        return 2;
    }
    if (int k = setup())
        return k;
    trap();
    std::string mark;
    int k = run(verb, o, mark);
    if (k || o.then.empty() || verb == "swipe" || verb == "fling" || verb == "drag")
        return k;
    return then(o, mark);
}
