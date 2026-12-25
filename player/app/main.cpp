#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../bt/bt.h"
#include "../bt/btart.h"
#include "../bt/btcover.h"
#include "../bt/link.h"
#include "../bt/spawn.h"
#include "../core/clock.h"
#include "../core/crash.h"
#include "../core/ifaces.h"
#include "../core/input.h"
#include "../core/late.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/markers.h"
#include "../core/memledger.h"
#include "../gfx/font.h"
#include "../gfx/png.h"
#include "../gfx/present.h"
#include "../gfx/rscratch.h"
#include "../gfx/shape.h"
#include "../lib/art.h"
#include "../lib/ident.h"
#include "../lib/library.h"
#include "../lib/memres.h"
#include "../lib/persist.h"
#include "../lib/tz.h"
#include "../lib/tzdata.h"
#include "../lib/util.h"
#include "../lib/watch.h"
#ifdef FD_BOARD_PB
#include <sys/wait.h>

#include "ctl.h"
#include "hostflow.h"
#include "keep.h"
#endif
#include "../audio/src/chunks.h"
#include "../link/phonesrc.h"
#include "../link/server.h"
#include "../net/net.h"
#include "../net/wifi.h"
#if FD_NET
#include "fetch.h"
#include "fetchart.h"
#include "fetchlyrics.h"
#include "lyricfind.h"
#include "scrobsend.h"
#include "scrobsign.h"
#include "../sig/sig.h"
#include "../svc/admit.h"
#include "../svc/builtin.h"
#include "../svc/install.h"
#include "../svc/ipc.h"
#include "../svc/manager.h"
#include "../svc/view.h"
#include "../web/cardfs.h"
#include "../web/host.h"
#endif
#ifdef FD_READER
#include "../gfx/flow.h"
#include "../read/helper.h"
#include "../read/owner.h"
#endif
#include "../svc/proto.h"
#include "../sys/a105upt.h"
#include "../sys/backlight.h"
#include "../sys/batrec.h"
#include "../sys/cpuboost.h"
#include "../sys/fatdir.h"
#include "../sys/gpufloor.h"
#include "../sys/jackwatch.h"
#include "../sys/led.h"
#ifdef FD_SCREEN_OFF_IDLE
#include "../sys/lowpower.h"
#endif
#include "../sys/memgate.h"
#include "../sys/panelgamma.h"
#include "../sys/remotesw.h"
#include "../sys/rtc.h"
#include "../sys/sleep.h"
#include "../sys/sleeprun.h"
#include "../sys/sys.h"
#include "../sys/uac.h"
#include "../sys/uaclink.h"
#include "../sys/uirt.h"
#ifdef FD_BOARD_A105
#include <fcntl.h>
#include <mutex>
#include <sys/eventfd.h>

#include "../bt/spawn.h"
#include "../sys/a105update.h"
#include "../sys/abdata.h"
#include "../sys/boottarget.h"
#include "../sys/setup.h"
#include "../sys/update.h"
#include "../ui/recoverypage.h"
#include "../ui/recoveryrun.h"
#endif
#include "../ui/accent.h"
#include "../ui/app.h"
#if FD_DEVCTL
#include "../ui/fill.h"
#endif
#include "../ui/player.h"
#include "../ui/qppan.h"
#include "../ui/setuppage.h"
#include "../ui/size.h"
#include "../ui/switchwords.h"
#include "../ui/tiles.h"
#include "powerdown.h"
#include "sleeploop.h"
#if FD_DEVCTL
#include "dragfeed.h"
#endif
#include "hosted.h"
#include "labels.h"
#include "readers.h"
#include "shotrun.h"
#include "slidecases.h"
#include "walk.h"
#include "stats.h"
#if FD_DEVCTL
#include "devctl.h"
#endif
#if defined(FD_ALSA) && !defined(FD_BOARD_PB)
#include "../audio/src/agmsink.h"
#include "../audio/src/alsa.h"
#endif
#if defined(FD_ALSA) && defined(FD_BOARD_PB)
#include "../audio/src/alsalib.h"
#endif

using namespace fd;

namespace {

const char kVersionTag[] = "FUNEOS_VERSION " FUNEOS_VERSION;
const char* const kVersion = kVersionTag + sizeof("FUNEOS_VERSION ") - 1;
constexpr int64_t kLightDelayMs = 100;
static_assert(kLightDelayMs * 1000000 >= 2 * kFrameNs, "the backlight comes on two panel frames after the wake pan");
constexpr int kStep = 16;
constexpr size_t kLogCap = 256 * 1024;

template <class P> bool scan_lit(P& p)
{
    uint32_t seq = 0;
    auto lk = p.scan_lock();
    p.scan_front(&seq);
    return seq != 0;
}
constexpr size_t kNewest = (size_t)(tok::history_rows >> kFxBits);
constexpr int64_t kShotWall = 1791726660;
constexpr int64_t kShotOldWall = 1530590760;
constexpr int64_t kShotNovWall = 1794405060;
constexpr int64_t kShotD31Wall = 1793454660;
constexpr int64_t kShotNoonWall = 1791720000;
constexpr int64_t kShotY2000Wall = 971272260;
constexpr int64_t kShotY2099Wall = 4095409860;
std::atomic<bool> shot_fit_go{false};

static_assert(board::kHasWifi == bool(FD_NET));
#if FD_NET
static_assert(std::string_view(board::kName) != "v1" || board::kSvcBoard == svcproto::val::BOARD::v1);
static_assert(std::string_view(board::kName) != "r1" || board::kSvcBoard == svcproto::val::BOARD::r1);
static_assert(std::string_view(board::kName) != "a105" || board::kSvcBoard == svcproto::val::BOARD::a105);
static_assert(std::string_view(board::kName) != "a30" || board::kSvcBoard == svcproto::val::BOARD::a30);
static_assert(std::string_view(board::kName) != "a40" || board::kSvcBoard == svcproto::val::BOARD::a30);
static_assert(std::string_view(board::kName) != "a50" || board::kSvcBoard == svcproto::val::BOARD::a30);
static_assert(board::kSvcBoard == 0 || svc_floors(board::kSvcBoard)->board == board::kSvcBoard);
static_assert(board::kSvcBoard == 0 || svc_floors(board::kSvcBoard)->ashmem == !board::kMemfd);
#endif

int64_t now_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

using UiSched = std::conditional_t<board::kUiRt, UiRt, NoUiRt>;

template <class P>
UiRtPresent present_rt(P& p)
{
    UiRtPresent r;
    if constexpr (std::is_same_v<P, PresenterT<R565, Rows>>) {
        if (!p.threaded())
            return r;
        r.set = [](void* c, int policy, int level) { return static_cast<P*>(c)->set_thread_policy(policy, level); };
        r.get = [](void* c) { return static_cast<P*>(c)->thread_policy(); };
        r.clock = [](void* c, clockid_t* k) { return static_cast<P*>(c)->thread_clock(k); };
        r.p = &p;
    } else {
        (void)p;
    }
    return r;
}

template <class P> bool present_pages(P& p, const std::string& dev)
{
#if FD_DEVCTL
    if constexpr (std::is_same_v<P, RotPresenter>) {
        if (!*board::kernel().flip_marker || access((dev + "/noflip").c_str(), F_OK) != 0)
            return false;
        p.set_one_page(true);
        log_info("funeos: present one page (dev/noflip), kick\n");
        return true;
    } else {
        (void)p;
        (void)dev;
        return false;
    }
#else
    (void)p;
    (void)dev;
    return false;
#endif
}

std::string env(const char* k, const char* def)
{
    const char* v = getenv(k);
    return v && *v ? v : def;
}

std::string present_spec(const char* def)
{
#if FD_DEVCTL
    return env("FD_PRESENT", def);
#else
    return def;
#endif
}

bool fb_screen()
{
#if FD_DEVCTL
    return env("FD_FB", "") != "mem";
#else
    return true;
#endif
}

#if FD_DEVCTL
#define FD_DEV_ENV(k, def) env(k, def)
#define FD_DEV_SET(k) (getenv(k) != nullptr)
#define FD_DEV_FLAG(dir, name) (access(((dir) + "/" name).c_str(), F_OK) == 0)
#define FD_DEV_READ(dir, name) read_small((dir) + "/" name)
#define FD_DEV_PATH(dir, name) ((dir) + "/" name)
#else
#define FD_DEV_ENV(k, def) std::string(def)
#define FD_DEV_SET(k) false
#define FD_DEV_FLAG(dir, name) false
#define FD_DEV_READ(dir, name) std::string()
#define FD_DEV_PATH(dir, name) std::string()
#endif

std::string changes_read(const std::string& path)
{
    struct stat st;
    std::vector<uint8_t> b;
    if (lstat(path.c_str(), &st) != 0)
        return "";
    std::string t, why = "not a file";
    if (S_ISREG(st.st_mode) && read_file(path, b, sig::kPlNotesMax, O_NOFOLLOW | O_NONBLOCK)) {
        t.assign(b.begin(), b.end());
        why = sig::changes_problem(t.data(), t.size(), "");
    } else if (S_ISREG(st.st_mode)) {
        why = "not read";
    }
    if (why.empty())
        return t;
    fprintf(stderr, "funeos: %s not listed in what's new, %s\n", path.c_str(), why.c_str());
    return "";
}

std::vector<FwChange> shot_news(const std::string& m)
{
    if (m.empty())
        return {};
    if (m == "wide")
        return {{"v0.5.0", {std::string(sig::kChangeText, 'W')}}};
    if (m == "three")
        return {{"v0.5.0",
                 {"Library scans skip every folder that has not changed since the last scan of the card",
                  "AUTO UPDATE installs them quietly"}}};
    std::vector<FwChange> out = {{"v0.5.0",
                                  {"Player updates without a full flash", "AUTO UPDATE installs them quietly",
                                   "WHAT'S NEW in Settings > system > ABOUT"}}};
    if (m == "16") {
        out.clear();
        for (int v = 17; v >= 2; v--)
            out.push_back({"v0.5." + std::to_string(v),
                           {"Library loads faster on big cards", "Clock fix", "Scrobbling fixes"}});
    }
    return out;
}

std::vector<FwChange> news_read(const std::string& root, const std::string& data)
{
    std::string notes = data.empty() ? "" : changes_read(data + "/player/notes");
    return fw_news(notes, changes_read(root + "/etc/funeos/changes"), sig::kChangeVersions);
}

bool is_dir(const std::string& p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string exe_path()
{
    char buf[512];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0)
        return "";
    buf[n] = 0;
    return buf;
}

std::string exe_dir()
{
    std::string p = exe_path();
    size_t s = p.rfind('/');
    return s == std::string::npos ? "." : p.substr(0, s);
}

long rss_kb()
{
    FILE* f = fopen("/proc/self/status", "r");
    if (!f)
        return -1;
    char line[256];
    long kb = -1;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "VmRSS: %ld", &kb) == 1)
            break;
    fclose(f);
    return kb;
}

int read_battery(const std::string& path)
{
    FILE* f = fopen(path.c_str(), "r");
    if (!f)
        return -1;
    int v = -1;
    if (fscanf(f, "%d", &v) != 1)
        v = -1;
    fclose(f);
    return v < 0 ? -1 : std::min(v, 100);
}

#if FD_DEVCTL
constexpr int kCycleMs = 12600;

std::vector<Step> auto_script(int cycles, bool albums)
{
    std::vector<Step> s;
    for (int k = 0; k < cycles; k++) {
        int b = 1500 + k * kCycleMs;
        s.push_back({b, SCw, 0});
        s.push_back({b + 400, SCw, 0});
        s.push_back({b + 800, SCcw, 0});
        s.push_back({b + 1200, SCcw, 0});
        s.push_back({b + 1600, SPress, 0});
        s.push_back({b + 1680, SRelease, 0});
        s.push_back({b + 3200, SPivot, albums && (k & 1) ? kAlbumPivot : kSongPivot});
        for (int i = 0; i < 8; i++)
            s.push_back({b + 3400 + i * 120, SCw, 0});
        s.push_back({b + 4800, SDown, 300});
        for (int i = 1; i <= 8; i++)
            s.push_back({b + 4800 + i * 10, SMove, 300 - 20 * i});
        s.push_back({b + 4880, SUp, 140});
        s.push_back({b + 6600, SJump, 0});
        s.push_back({b + 7400, SBack, 0});
        s.push_back({b + 8000, SPower, 0});
        s.push_back({b + 8800, SBack, 0});
        s.push_back({b + 9400, SSheet, 0});
        s.push_back({b + 10200, SBack, 0});
        s.push_back({b + 11000, SBack, 0});
    }
    return s;
}
#endif
constexpr int64_t kPanelNs = 16300000;
constexpr int kTapLift = 50;

inline std::vector<uint32_t> style_tracks(const Snapshot& s, uint32_t n, bool mix)
{
    std::vector<uint32_t> tracks;
    const LibAlbum& album = s.album(s.album_order(n));
    for (uint32_t k = 0; mix && k < 8 && n + k < s.music_albums(); k++)
        tracks.push_back(s.album_track(s.album(s.album_order(n + k)).first));
    for (uint32_t k = 0; !mix && k < album.count; k++)
        tracks.push_back(s.album_track(album.first + k));
    return tracks;
}

#ifndef FD_ALSA
enum class MotionAct : uint8_t { Tap, Edge, Fling, Stop, Key, Drag, Path };

struct MotionStep {
    int at;
    style::Target want;
    MotionAct act = MotionAct::Tap;
    Ev key = Ev::Play;
    int dy = 0;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0, n = 0;
};

MotionStep motion_path(int at, int x0, int y0, int x1, int y1, int n)
{
    MotionStep s{at, {}, MotionAct::Path};
    s.x0 = x0;
    s.y0 = y0;
    s.x1 = x1;
    s.y1 = y1;
    s.n = n;
    return s;
}

struct MotionStart {
    style::Screen screen;
    uint32_t row;
    bool play = false, mix = false, onalbums = false, none = false;
};

struct MotionCase {
    const char* name;
    int length;
    MotionStart start;
    std::vector<MotionStep> steps;
};

const std::vector<MotionCase>& motion_cases()
{
    using H = style::Hit;
    using S = style::Screen;
    constexpr MotionAct kEdge = MotionAct::Edge, kKey = MotionAct::Key;
    static const std::vector<MotionCase> cases = {
        {"rest", 1000, {S::Home, 0}, {}},
        {"nav", 8600, {S::Home, 0},
         {{600, {H::Item, 0}},
          {1800, {H::Row, 0}},
          {3100, {H::Row, 1}},
          {4700, {}, kEdge},
          {6400, {}, kEdge},
          {7600, {H::Header, 0}}}},
        {"homenp", 3000, {S::Home, 1, true}, {{600, {H::Hero, 0}}, {1800, {}, kEdge}}},
        {"homescroll", 6600, {S::Home, 1, true},
         {{600, {}, MotionAct::Drag, Ev::Play, -840},
          {2400, {}, MotionAct::Drag, Ev::Play, 840},
          {4200, {}, MotionAct::Fling}}},
        {"homenext", 3000, {S::Home, 1, true}, {{600, {}, kKey, Ev::Next}}},
        {"homeend", 4000, {S::Home, 1, true}, {}},
        {"homeprev", 4200, {S::Home, 1, true}, {{600, {}, kKey, Ev::Next}, {2400, {}, kKey, Ev::Prev}}},
        {"homenextmix", 3000, {S::Home, 1, true, true}, {{600, {}, kKey, Ev::Next}}},
        {"homebatch", 3600, {S::Home, 1, true, true},
         {{600, {}, kKey, Ev::Next}, {720, {}, kKey, Ev::Next}, {840, {}, kKey, Ev::Next}}},
        {"hometwo", 4200, {S::Home, 1, true}, {{600, {}, kKey, Ev::Next}, {2400, {}, kKey, Ev::Next}}},
        {"homeclear", 2400, {S::Home, 1, true}, {}},
        {"homeclearlimit", 4400, {S::Home, 1, true}, {{600, {}, MotionAct::Fling}}},
        {"hometapmove", 4000, {S::Home, 1, true},
         {{600, {}, kKey, Ev::Next}, {860, {H::Recent, 1}}, {2600, {}, kEdge}}},
        {"hometaparrive", 4000, {S::Home, 1, true},
         {{600, {}, kKey, Ev::Next}, {860, {H::Recent, 0}}, {2600, {}, kEdge}}},
        {"hometapsplit", 4000, {S::Home, 1, true},
         {{600, {}, kKey, Ev::Next}, {860, {H::Recent, 3}}, {2600, {}, kEdge}}},
        {"homemovemid", 4000, {S::Home, 1, true}, {{600, {}, kKey, Ev::Next}, {860, {H::Item, 0}}, {2600, {}, kEdge}}},
        {"homeswitch", 4200, {S::Home, 1, true}, {}},
        {"homerescan", 3000, {S::Home, 1, true}, {{600, {}, kKey, Ev::Next}}},
        {"homelimitnext", 4400, {S::Home, 1, true}, {{600, {}, MotionAct::Fling}, {2600, {}, kKey, Ev::Next}}},
        {"homegrowlimit", 5400, {S::Home, 1, true},
         {{600, {}, MotionAct::Fling}, {2600, {H::Recent, 6}}, {4000, {}, kEdge}}},
        {"homeheroscroll", 4600, {S::Home, 1},
         {{600, {}, MotionAct::Drag, Ev::Play, -200}, {1800, {H::Hero, 0}}, {3200, {}, kEdge}}},
        {"homeherosmall", 4600, {S::Home, 1},
         {{600, {}, MotionAct::Drag, Ev::Play, -100}, {1800, {H::Hero, 0}}, {3200, {}, kEdge}}},
        {"homebands", 4600, {S::Home, 1, true},
         {{600, {}, MotionAct::Drag, Ev::Play, -480}, {1800, {H::Item, 0}}, {3200, {}, kEdge}}},
        {"homekeyscroll", 6000, {S::Home, 1, true},
         {{600, {}, MotionAct::Drag, Ev::Play, -300},
          {1800, {}, kKey, Ev::Next},
          {3400, {H::Item, 1}},
          {4600, {}, kEdge}}},
        {"hometwoback", 4200, {S::Home, 1, true},
         {{600, {H::Item, 0}}, {1800, {}, kEdge}, {2100, {}, kKey, Ev::Next}, {2200, {}, kKey, Ev::Next}}},
        {"homepull", 3000, {S::Home, 1, true}, {{600, {}, MotionAct::Drag, Ev::Play, 120}}},
        {"edgeright", 3400, {S::Home, 0}, {{600, {H::Item, 0}}, motion_path(1800, 716, 640, 428, 640, 13)}},
        {"homeup", 3400, {S::Albums, 0}, {{600, {H::Row, 1}}, motion_path(1800, 360, 1276, 360, 988, 13)}},
        {"homeupmusic", 3400, {S::Home, 0}, {{600, {H::Item, 0}}, motion_path(1800, 360, 1276, 360, 988, 13)}},
        {"homeupnp", 3000, {S::Home, 1, true}, {{600, {H::Hero, 0}}, motion_path(1800, 360, 1276, 360, 988, 13)}},
        {"homeupdeep", 6000, {S::Music, 1, true},
         {{600, {H::Row, 0}},
          {1800, {H::Row, 1}},
          {3100, {}, kKey, Ev::PlayDouble},
          motion_path(4400, 360, 1276, 360, 988, 13)}},
        {"homeupdeepphone", 6000, {S::Music, 1, true},
         {{600, {H::Row, 0}},
          {1800, {H::Row, 1}},
          {3100, {}, kKey, Ev::PlayDouble},
          motion_path(4400, 360, 1276, 360, 988, 13)}},
        {"bandtap", 2400, {S::Albums, 0}, {motion_path(600, 660, 600, 660, 600, 0)}},
        {"banddrag", 2400, {S::Albums, 0}, {motion_path(600, 660, 900, 660, 500, 20)}},
        {"homeband", 3600, {S::Home, 1, true},
         {{600, {}, MotionAct::Drag, Ev::Play, -300}, motion_path(1800, 360, 1260, 360, 900, 18)}},
        {"bandfling", 3000, {S::Albums, 0}, {{600, {}, MotionAct::Fling}, motion_path(900, 360, 1260, 360, 1260, 0)}},
        {"sharedband", 8200, {S::Home, 0},
         {{600, {H::Item, 3}},
          motion_path(3000, 660, 700, 660, 400, 15),
          motion_path(4200, 360, 1260, 360, 1260, 0),
          motion_path(6800, 716, 640, 428, 640, 13)}},
        {"homeupshared", 4600, {S::Home, 0}, {{600, {H::Item, 3}}, motion_path(3000, 360, 1276, 360, 988, 13)}},
        {"homeupguard", 3400, {S::Home, 0}, {motion_path(1800, 360, 1276, 360, 988, 13)}},
        {"corner", 5000, {S::Albums, 0},
         {motion_path(600, 700, 1260, 700, 972, 13),
          {2200, {H::Item, 0}},
          motion_path(3600, 700, 1260, 412, 1260, 13)}},
        {"hold", 5000, {S::Albums, 0},
         {{600, {}, kKey, Ev::HoldLocked}, {1400, {}, kKey, Ev::HoldLocked}, {2500, {}, kKey, Ev::HoldLocked}}},
        {"holdhome", 7000, {S::Home, 1, true},
         {{600, {}, kKey, Ev::HoldLocked}, {3000, {H::Hero, 0}}, {4400, {}, kKey, Ev::HoldLocked}}},
        {"holdskip", 5200, {S::Albums, 1, true},
         {{600, {}, kKey, Ev::Next}, {1000, {}, kKey, Ev::HoldLocked}, {2200, {}, kKey, Ev::Next}}},
        {"holdtap", 3400, {S::Albums, 0},
         {{600, {}, kKey, Ev::HoldLocked}, motion_path(1400, 404, 1065, 404, 1065, 0)}},
        {"scrub", 4200, {S::Songs, 0},
         {motion_path(600, 716, 700, 716, 1200, 50), motion_path(2400, 716, 1200, 716, 330, 60)}},
        {"scrubalbums", 4200, {S::Albums, 0},
         {motion_path(600, 716, 700, 716, 1200, 50), motion_path(2400, 716, 1200, 716, 330, 60)}},
        {"idle", 30000, {S::Home, 1, true}, {{1000, {H::Item, 0}}, {2400, {}, kEdge}, {11000, {}, kKey, Ev::Next}}},
        {"fling", 4200, {S::Albums, 0}, {{600, {}, MotionAct::Fling}, {2712, {}, MotionAct::Stop}}},
        {"barnp", 10300, {S::Home, 0, false, false, false, true},
         {{4200, {H::Item, 0}}, {5400, {H::Header, 0}}, {9200, {H::Recent, 0}}}},
        {"album", 6910, {S::Albums, 0},
         {{600, {H::Row, 1}}, {2200, {H::Row, 1}}, {3800, {}, kEdge}, {5410, {H::Header, 0}}}},
        {"keys", 18260, {S::Albums, 1, false, true},
         {{0, {}, kKey, Ev::PlayDouble},
          {1800, {}, kKey, Ev::Next},
          {3300, {}, kKey, Ev::Next},
          {4600, {}, kKey, Ev::Prev},
          {5900, {}, kKey, Ev::Play},
          {7100, {}, kKey, Ev::Play},
          {8300, {}, kKey, Ev::PlayDouble},
          {9510, {}, kKey, Ev::Next},
          {12310, {H::Header, 0}},
          {13110, {H::Header, 0}},
          {13910, {}, kKey, Ev::Next},
          {15110, {}, kKey, Ev::PlayDown},
          {16310, {}, kKey, Ev::VolUp},
          {16410, {}, kKey, Ev::VolUpRelease},
          {16460, {}, kKey, Ev::VolUp},
          {16560, {}, kKey, Ev::VolUpRelease}}},
        {"rapid", 3840, {S::Np, 1, false, true},
         {{500, {}, kKey, Ev::Next},
          {620, {}, kKey, Ev::Next},
          {740, {}, kKey, Ev::Next},
          {960, {}, kKey, Ev::Next},
          {2240, {}, kKey, Ev::Prev},
          {2340, {}, kKey, Ev::Prev}}},
        {"homerapid", 3840, {S::Home, 1, false, true},
         {{500, {}, kKey, Ev::Next},
          {620, {}, kKey, Ev::Next},
          {740, {}, kKey, Ev::Next},
          {960, {}, kKey, Ev::Next},
          {2240, {}, kKey, Ev::Prev},
          {2340, {}, kKey, Ev::Prev}}},
        {"volume", 12100, {S::Np, 0, false, false, true},
         {{500, {}, kKey, Ev::VolUp},     {600, {}, kKey, Ev::VolUpRelease},
          {650, {}, kKey, Ev::VolUp},     {750, {}, kKey, Ev::VolUpRelease},
          {800, {}, kKey, Ev::VolUp},     {900, {}, kKey, Ev::VolUpRelease},
          {950, {}, kKey, Ev::VolUp},     {1050, {}, kKey, Ev::VolUpRelease},
          {1100, {}, kKey, Ev::VolUp},    {1200, {}, kKey, Ev::VolUpRelease},
          {1250, {}, kKey, Ev::VolUp},    {1350, {}, kKey, Ev::VolUpRelease},
          {1800, {}, kKey, Ev::VolDown},  {1900, {}, kKey, Ev::VolDownRelease},
          {3350, {}, kKey, Ev::VolDown},  {3450, {}, kKey, Ev::VolDownRelease},
          {3530, {}, kKey, Ev::VolDown},  {3630, {}, kKey, Ev::VolDownRelease},
          {3710, {}, kKey, Ev::VolDown},  {3810, {}, kKey, Ev::VolDownRelease},
          {3890, {}, kKey, Ev::VolDown},  {3990, {}, kKey, Ev::VolDownRelease},
          {5590, {}, kKey, Ev::PlayDouble},
          {6190, {}, kKey, Ev::VolUp},    {6290, {}, kKey, Ev::VolUpRelease},
          {6340, {}, kKey, Ev::VolUp},    {6440, {}, kKey, Ev::VolUpRelease},
          {6490, {}, kKey, Ev::VolUp},    {6590, {}, kKey, Ev::VolUpRelease},
          {6900, {}, kKey, Ev::PlayDown}, {7300, {}, kKey, Ev::PlayHold},
          {8900, {}, kKey, Ev::PlayDown}, {9300, {}, kKey, Ev::PlayHold},
          {10600, {}, kKey, Ev::VolUp},   {10700, {}, kKey, Ev::VolUpRelease}}},
        {"homekey", 3000, {S::Home, 1}, {{600, {}, kKey, Ev::PlayDouble}, {1800, {}, kEdge}}},
        {"plnp", 3000, {S::Playlist, 0}, {{600, {H::Row, 0}}, {1800, {}, kEdge}}},
        {"songsnp", 3000, {S::Songs, 0}, {{600, {H::Row, 1}}, {1800, {}, kEdge}}},
        {"songsoff", 5500, {S::Songs, 0},
         {{600, {H::Row, 1}},
          {1800, {}, kKey, Ev::Next},
          {1920, {}, kKey, Ev::Next},
          {2040, {}, kKey, Ev::Next},
          {2160, {}, kKey, Ev::Next},
          {2280, {}, kKey, Ev::Next},
          {2400, {}, kKey, Ev::Next},
          {2520, {}, kKey, Ev::Next},
          {2640, {}, kKey, Ev::Next},
          {4000, {}, kEdge}}},
        {"ringnp", 3000, {S::Albums, 1, true}, {{600, {}, kKey, Ev::PlayDouble}, {1800, {}, kEdge}}},
        {"recentnp", 3500, {S::Home, 0}, {{600, {H::Recent, 0}}, {1800, {}, kEdge}}},
        {"plback", 3470, {S::Playlists, 0}, {{600, {H::Row, 0}}, {1800, {}, kEdge}}},
        {"npnone", 3000, {S::Home, 0, false, false, false, true}, {{600, {}, kKey, Ev::PlayDouble}, {1800, {}, kEdge}}},
        {"settings", 3000, {S::Home, 0}, {{600, {H::Item, 3}}, {1800, {}, kEdge}}},
        {"homerise", 3400, {S::Home, 0}, {{600, {H::Item, 0}}, {1800, {}, kEdge}}},
        {"musicrise", 3400, {S::Music, 0}, {{600, {H::Row, 0}}, {1800, {}, kEdge}}},
        {"musicdeep", 3400, {S::Music, 0}, {{600, {H::Row, 4}}, {1800, {}, kEdge}}},
        {"artistrise", 3400, {S::Artists, 0}, {{600, {H::Row, 0}}, {1800, {}, kEdge}}},
        {"genrerise", 3400, {S::Genres, 0}, {{600, {H::Row, 0}}, {1800, {}, kEdge}}},
        {"ringfall", 3400, {S::Music, 0, true}, {{600, {H::Row, 0}}, {1800, {}, kEdge}}},
        {"folderrise", 3400, {S::Folders, 0}, {{600, {H::Row, 0}}, {1800, {}, kEdge}}},
    };
    return cases;
}

template <class Tap, class Touch, class Key>
void motion_inputs(const MotionStep& st, int at, Tap tap, Touch touch, Key key)
{
    if (st.act == MotionAct::Tap) {
        tap(at, st.want);
    } else if (st.act == MotionAct::Key) {
        bool twice = st.key == Ev::PlayDouble;
        Ev down = st.key == Ev::Prev            ? Ev::PrevDown
                  : st.key == Ev::Next          ? Ev::NextDown
                  : st.key == Ev::Play || twice ? Ev::PlayDown
                                                : st.key;
        if (twice)
            key(at - 250, down);
        if (down != st.key)
            key(at - 100, down);
        key(at + (st.key == Ev::Play ? (int)(tok::input_knobDoubleMs >> kFxBits) : 0), st.key);
    } else if (st.act == MotionAct::Stop) {
        touch(at, Ev::TouchDown, 340, 600);
        touch(at + kTapLift, Ev::TouchUp, 340, 600);
    } else if (st.act == MotionAct::Path) {
        if ((st.x0 == st.x1 && st.y0 == st.y1) || st.n <= 0) {
            touch(at, Ev::TouchDown, st.x0, st.y0);
            touch(at + kTapLift, Ev::TouchUp, st.x0, st.y0);
        } else {
            for (int k = 0; k <= st.n; k++)
                touch(at + 16 * k, k == 0 ? Ev::TouchDown : k == st.n ? Ev::TouchUp : Ev::TouchMove,
                      st.x0 + (st.x1 - st.x0) * k / st.n, st.y0 + (st.y1 - st.y0) * k / st.n);
        }
    } else if (st.act == MotionAct::Drag) {
        int n = std::abs(st.dy) / 20, y0 = st.dy < 0 ? 1100 : 180, y1 = y0 + n * 20 * (st.dy < 0 ? -1 : 1);
        for (int k = 0; k <= n; k++)
            touch(at + 16 * k, k == 0 ? Ev::TouchDown : Ev::TouchMove, 340, y0 + (y1 - y0) * k / std::max(n, 1));
        for (int k = 1; k <= 6; k++)
            touch(at + 16 * (n + k), k == 6 ? Ev::TouchUp : Ev::TouchMove, 340, y1);
    } else {
        bool fling = st.act == MotionAct::Fling;
        int n = fling ? 7 : 13;
        for (int k = 0; k <= n; k++)
            touch(at + 16 * k, k == 0 ? Ev::TouchDown : k == n ? Ev::TouchUp : Ev::TouchMove,
                  fling ? 340 : 4 + 24 * std::min(k, 12), fling ? 1000 - 100 * std::min(k, 6) : kPortraitH / 2);
    }
}
#endif

#if FD_DEVCTL
void apply_step(const Step& st, int64_t ms, App& app, std::vector<Event>& out)
{
    fx x = fx_int(120), y = fx_int(st.arg);
    fx rx = canvas_at(canvas_w(), st.x), ry = canvas_at(canvas_h(), st.arg);
    switch (st.what) {
    case RDown:
        out.push_back({Ev::TouchDown, ms, rx, ry});
        break;
    case RUp:
        out.push_back({Ev::TouchUp, ms, rx, ry});
        break;
    case RKey:
        out.push_back({(Ev)st.arg, ms});
        break;
    case SCw:
        out.push_back({Ev::KnobCw, ms});
        break;
    case SCcw:
        out.push_back({Ev::KnobCcw, ms});
        break;
    case SPress:
        out.push_back({Ev::SelectDown, ms});
        break;
    case SRelease:
        out.push_back({Ev::SelectUp, ms});
        out.push_back({Ev::KnobSelect, ms});
        break;
    case SBack:
        if (app.overlay() != Over::None)
            app.close_overlay(ms);
        else
            app.back(ms);
        break;
    case SPivot:
        if (app.phase() == Phase::Page && app.top() == PageId::Hub)
            app.hub().set_pivot(st.arg);
        break;
    case SDown:
        out.push_back({Ev::TouchDown, ms, x, y});
        break;
    case SMove:
        out.push_back({Ev::TouchMove, ms, x, y});
        break;
    case SUp:
        out.push_back({Ev::TouchUp, ms, x, y});
        break;
    case SJump:
        app.open_jump(ms);
        break;
    case SPower:
        app.open_power_menu(ms);
        break;
    case SSheet:
        if (app.hub().model() && app.hub().model()->count() &&
            app.hub().model()->is_letter(app.hub().pane().focus_row(), app.hub().pane().focus_col()))
            app.event({Ev::KnobCw, ms}, ms);
        app.open_sheet(ms);
        break;
    }
}
#endif

struct ShotSys : SysLink {
    bool exp = false, offered = false, unread = false, out = false, asked = false;
    bool exported() const override { return exp; }
    bool card_out() const override { return out; }
    bool mounted() const override { return !exp && !unread && !fmt && !rel && !out && !ejected; }
    bool card_ejected() const override { return ejected; }
    std::string card_named() const override { return named; }
    bool ejected = false;
    std::string named;
    bool releasing() const override { return rel; }
    SdThen releasing_then() const override { return rel_then; }
    bool card_changing() const override { return rel; }
    bool card_run() const override { return rec.live; }
    SdRun card_run_record() const override { return rec; }
    bool usb_offered() const override { return offered; }
    bool usb_listed() const override { return offered; }
    bool usb_dialog() const override { return asked; }
    bool usb_storage(bool) override { return true; }
    void keep_playing() override { kept++; }
    bool leave_storage(UsbLeave) override { return true; }
    UsbMode usb_row() const override { return UsbMode::Prompt; }
    bool charge_file() const override { return false; }
    bool set_usb_mode(UsbMode) override { return true; }
    void set_usb_feedback(bool) override {}
    PowerOff power_off(bool confirmed) override
    {
        if (fmt || keep)
            return PowerOff::Refused;
        PowerOff r = confirmed || !exp ? PowerOff::Started : PowerOff::NeedConfirm;
        if (live && r == PowerOff::Started)
            (exp ? pending : wanted) = true;
        return r;
    }
    void power_off_now() override {}
    bool power_pending() const override { return pending; }
    bool poweroff_wanted() const override { return wanted; }
    bool recovery_wanted() const override { return recovery; }
    bool live = false, pending = false, wanted = false, recovery = false;
    int kept = 0;
    int battery() const override { return 72; }
    bool charging() const override { return false; }
    bool battery_ok() const override { return true; }
    bool update_check(const std::string&) override { return checking = true; }
    bool fw_list() override { return checking = true; }
    bool update_checking() const override { return checking; }
    bool update_run() override { return !busy; }
    bool busy = false;
    bool formattable() const override
    {
        return !exp && !fmt && !keep && !ejected && !(rel && rel_then == SdThen::Eject);
    }
    bool format_too_large() const override { return large; }
    bool card_unfinished() const override { return held; }
    FormatFs card_fs() const override { return fs; }
    std::string card_id() const override { return "mmcblk0"; }
    bool formatting() const override { return fmt || keep; }
    int format(FormatFs) override { return 0; }
    bool card_keeping() const override { return keep; }
    bool card_checkable() const override { return formattable() && !card_check; }
    bool card_checking() const override { return card_check; }
    bool card_errors() const override { return card_errs; }
    int check_card() override { return 0; }
    bool usb_adb_down() const override { return adb_down; }
    bool logs_copy() override { return logs = true; }
    bool logs_copying() const override { return logs; }
    std::string fw_build() const override { return fw_bld; }
    bool usb_web_up() const override { return web_up; }
    bool usb_web_failed() const override { return web_failed; }
    bool usb_switch_failed() const override { return web_failed; }
    bool usb_net_up() const override { return net_up; }
    std::string usb_net_ip() const override { return net_ip; }
    bool web_up = false, web_failed = false, net_up = false;
    std::string net_ip;
    std::string fw_version() const override { return fw_ver; }
    bool fw_check(const FwImage&) override { return fw_checks; }
    bool checking = false, fmt = false, keep = false, large = false, card_check = false, rel = false, adb_down = false;
    bool held = false, card_errs = false;
    FormatFs fs = FormatFs::Fat32;
    bool fw_checks = false, logs = false;
    std::string fw_ver, fw_bld;
    SdThen rel_then = SdThen::Export;
    SdRun rec;
};

struct Paths {
    std::string root, data, art, run, dev, fall, mount;
    bool inside = false;
};

const Paths& paths()
{
    static const Paths p = [] {
        Paths q;
        if constexpr (board::kHosted) {
            HostPaths h = host_paths([](const char* k, const std::string& d) { return env(k, d.c_str()); }, getuid());
            if (h.refused)
                fprintf(stderr, "funeos: FUNEOS_DATA_DIR is inside the library root %s, %s used\n", h.root.c_str(),
                        h.data.c_str());
            q = {h.root, h.data, h.art, h.run, h.dev, h.fall, h.mount};
            q.inside = path_inside(h.data, h.root);
            if (q.inside)
                fprintf(stderr, "funeos: the data dir %s is inside the library root %s\n", h.data.c_str(),
                        h.root.c_str());
        } else {
            q.root = env("FUNEOS_LIBRARY_ROOT", board::kMount);
            q.data = env("FUNEOS_DATA_DIR", "/data/funeos");
            q.art = env("FUNEOS_ART_DIR", (q.root + "/" + kCardDir + "/art").c_str());
            q.run = env("FUNEOS_RUN_DIR", "/tmp/funeos");
            q.dev = env("FUNEOS_DEV_DIR", "/data/funeos/dev");
            q.fall = env("FUNEOS_FALLBACK_DIR", "/usr/resource/fonts");
        }
        return q;
    }();
    return p;
}

int pivot_of(const std::string& name)
{
    const char* names[] = {"albums", "artists", "playlists", "songs", "genres", "folders"};
    for (int i = 0; i < kPivots; i++)
        if (name == names[i])
            return i;
    return -1;
}

uint32_t lit_track(const std::shared_ptr<const Snapshot>& s, int pivot)
{
    if (!s || !s->music_tracks())
        return kNone;
    for (uint32_t i = 0; pivot == kAlbumPivot && i < s->tracks(); i++)
        if (track_sub(s->track(i)) && !s->track(i).kind)
            return i;
    if (pivot == kArtistPivot)
        return s->music_artists() ? s->artist_track(s->artist(s->artist_order(0)).first) : kNone;
    if (pivot == kAlbumPivot)
        return s->music_albums() ? s->album_track(s->album(s->album_order(0)).first) : kNone;
    if (pivot == kGenrePivot) {
        std::shared_ptr<const GenreList> g = genre_list(s);
        std::vector<uint32_t> tr = g->rows.empty() ? std::vector<uint32_t>{} : genre_tracks(*s, g->rows[0].name);
        return tr.empty() ? kNone : tr[0];
    }
    uint32_t deep = kNone;
    long most = 0;
    PathRec rec;
    for (uint32_t i = 0; i < s->music_tracks(); i++) {
        uint32_t t = s->song_order(i);
        long n = s->path(t, rec) ? std::count(rec.path.begin(), rec.path.end(), '/') : 0;
        if (n > most) {
            most = n;
            deep = t;
        }
    }
    return deep;
}

std::vector<std::string> split(const std::string& s, char sep = ':')
{
    std::vector<std::string> out;
    size_t a = 0;
    while (a <= s.size()) {
        size_t b = s.find(sep, a);
        if (b == std::string::npos)
            b = s.size();
        out.push_back(s.substr(a, b - a));
        a = b + 1;
    }
    return out;
}

struct ShotBt : BtSend {
    std::vector<BtCommand> sent;
    void post(const BtCommand& c) override { sent.push_back(c); }
};

struct ShotWifi : WifiSend {
    std::vector<WifiCommand> sent;
    void post(const WifiCommand& c) override { sent.push_back(c); }
};

struct ShotWeb : WebSend {
    void arm() override {}
    void page(bool) override {}
    void answer(uint32_t, bool, int64_t) override {}
    void forget(uint32_t, int64_t) override {}
    void forget_all(int64_t) override {}
    void drop_account(int64_t) override {}
    void save() override {}
    WebAnswer empty_trash(const std::vector<uint32_t>&, uint64_t) override { return {}; }
    WebAnswer restore_all() override { return {}; }
    std::vector<uint32_t> trash_ids(WebTrash& sum) override
    {
        sum = trash;
        return ids;
    }
    void remote(const WebRemote&, int64_t) override {}
    WebTrash trash;
    std::vector<uint32_t> ids;
};

WebModel shot_web(bool row, uint32_t gone, bool named = true)
{
    WebModel m;
    m.address = "http://192.0.2.20";
    m.ready = m.running = true;
    m.sessions = 1;
    WebChange c;
    c.label = !named ? "" : row ? "PixelEightProWorkProfileTabTwo01" : "Tab 2";
    c.ip = "192.0.2.30";
    c.trashed = 3;
    m.changes = {c};
    m.trash = {1, 2, gone, 200000, 1, 1, true};
    return m;
}

bool shot_web_word(const std::string& w, WebModel& m)
{
    static const char* const words[] = {"starting", "failed",  "stopped", "notready", "port80busy",
                                        "usb",      "toast",   "waiting", "slowed",   "playing",
                                        "unitlow",  "unitlowtoast", "pair", "nochanges", "usblong", "cardlong",
                                        "nonetwork", "labellong"};
    if (std::find(std::begin(words), std::end(words), w) == std::end(words))
        return false;
    m = w == "notready" ? WebModel() : shot_web(false, 0);
    if (w == "failed" || w == "stopped")
        m.address = w;
    else if (w == "port80busy")
        m.address = "port 80 busy";
    else if (w == "notready")
        m.address = "not ready";
    else if (w == "usb" || w == "toast")
        m.address = "http://10.64.12.5";
    else if (w == "usblong")
        m.address = "http://10.255.255.249";
    else if (w == "starting")
        m.address.clear();
    m.running = m.running && w != "failed" && w != "stopped" && w != "port80busy" && w != "starting" &&
                w != "nonetwork";
    if (!m.running)
        m.sessions = 0;
    m.armed = w == "waiting";
    m.slowed = w == "slowed";
    m.data_low = w == "unitlow" || w == "cardlong" || w == "labellong";
    if (w == "cardlong") {
        WebChange c = m.changes[0];
        m.changes.assign(4, c);
        for (size_t i = 0; i < m.changes.size(); i++)
            m.changes[i].ip = "192.0.2." + std::to_string(30 + i);
        m.sessions = 4;
        m.trash.gone = 4096;
    }
    if (w == "labellong") {
        m.changes[0].label = "Living Room Tablet Browser Tab 2";
        m.trash.gone = 4096;
    }
    if (w == "playing") {
        m.browsing = true;
        m.browser = "Tab 2";
    }
    if (w == "nochanges")
        m.changes[0].trashed = 0;
    if (w == "pair")
        m.ask = {1, "Tab 2", "192.0.2.30", "482913", false};
    return true;
}

WifiModel shot_wifi(const std::string& how)
{
    WifiModel m;
    m.lost = how == "unavailable";
    m.up = how != "starting" && !m.lost;
    m.only24 = board::kWifi24Only;
    m.scan = how == "scanning" ? WifiScan::Scanning : how == "failed" ? WifiScan::Failed : WifiScan::Idle;
    if (!m.up || how == "scanning" || how == "none" || how == "failed") {
        m.saved_count = 3;
        return m;
    }
    m.saved = {{0, "Signal Waters"}, {1, "kitchen-2g"}, {2, "Old Office"}};
    m.saved_count = 3;
    m.nets = {{"Signal Waters", WifiSec::Psk, -55, 2437, 0},
              {"kitchen-2g", WifiSec::Psk, -66, 2412, 1},
              {"NORTHWIND_5", WifiSec::Psk, -58, 2462, -1},
              {"Cafe Mocha Guest", WifiSec::Open, -71, 2412, -1},
              {"Lab EAP", WifiSec::Unsupported, -75, 2437, -1},
              {"A Network Name Long Enough To Clip At The Edge", WifiSec::Psk, -77, 2452, -1},
              {"\xe5\x96\xab\xe8\x8c\xb6\xe3\x83\x8d\xe3\x83\x83\xe3\x83\x88", WifiSec::Open, -80, 2472, -1},
              {"\xffguest", WifiSec::Psk, -82, 2422, -1}};
    m.connected = how != "disconnected";
    m.current = m.connected ? 0 : -1;
    m.ssid = m.connected ? "Signal Waters" : "";
    m.signal = -55;
    m.freq = 2437;
    m.ip = how == "noaddr" ? "" : m.connected ? "10.0.0.23" : "";
    m.no_address = how == "noaddr";
    if (how == "connecting" || how == "wrong" || how == "notconn") {
        m.join = how == "connecting" ? WifiJoin::Connecting : how == "wrong" ? WifiJoin::WrongKey : WifiJoin::Failed;
        m.join_ssid = "NORTHWIND_5";
        m.join_sec = WifiSec::Psk;
    }
    return m;
}

WifiModel shot_web_wifi()
{
    WifiModel m = shot_wifi("list");
    m.ip = "192.0.2.20";
    return m;
}

struct ShotStream : StreamSend {
    void clear(const std::string&) override {}
    void reset_prefs(const std::string&) override {}
    void keys_shown(const std::string&) override {}
    void keys_confirm(const std::string&, bool) override {}
};

struct ShotApps : AppsSend {
    std::string install(const std::string&) override { return ""; }
    void confirm(const std::string&, const std::vector<uint8_t>&, bool) override {}
    void remove(const std::string&) override {}
};

AppsModel shot_apps(const std::string& how)
{
    auto app = [](const char* id, const char* name, const char* word, uint32_t order, bool pages) {
        AppsRow r;
        r.id = id;
        r.name = name;
        r.word = word;
        r.order = order;
        r.pages = pages;
        r.removable = !pages;
        return r;
    };
    auto offer = [](const char* id, const char* name, bool update, const char* misfit) {
        AppsRow r;
        r.id = id;
        r.name = name;
        r.installed = false;
        r.update = update;
        r.fits = !*misfit;
        r.word = *misfit ? misfit : update ? "update" : "install";
        r.file = std::string("/card/apps/") + id + ".fnapp";
        r.version = 3;
        r.size = 1234567;
        r.sha.assign(32, 7);
        return r;
    };
    AppsModel m;
    if (how == "homeempty")
        return m;
    if (how == "one" || how == "empty") {
        m.rows = {app("snake", "SNAKE", "", 0, false)};
        return m;
    }
    if (how == "homecases" || how == "pagecases") {
        m.rows = {app("pate", "Pâté crème brûlée", "", 0, false), app("facade", "Façade", "", 1, false),
                  app("omega", "Ωμέγα", "", 2, false),            app("zhuk", "Жук", "", 3, false),
                  app("nandu", "Ñandú", "", 4, false),            app("olu", "Ölü brücke", "", 5, false)};
        return m;
    }
    if (how == "many") {
        const std::pair<const char*, const char*> names[] = {
            {"snake", "SNAKE"}, {"paddle", "PADDLE"},    {"chess", "CHESS"}, {"maze", "MAZE"},
            {"orbit", "ORBIT"}, {"battle", "SPACE BATTLE"}, {"tetra", "TETRA"}, {"mines", "MINES"},
            {"golf", "GOLF"},   {"tanks", "TANKS"},       {"racer", "RACER"}, {"cards", "SOLITAIRE"}};
        uint32_t order = 0;
        for (const auto& n : names)
            m.rows.push_back(app(n.first, n.second, "", order++, false));
        return m;
    }
    m.rows = {app("tidal", "TIDAL", "night owl", 0, true),     app("snake", "SNAKE", "", 1, false),
              app("paddle", "PADDLE", "stopped", 2, false),    app("chess", "CHESS", "app update needed", 3, false),
              offer("maze", "MAZE", false, ""),                offer("paddle", "PADDLE", true, ""),
              offer("orbit", "ORBIT", false, "firmware update needed")};
    if (how == "installing") {
        m.rows[4].word = "installing 40 %";
        m.rows[4].installing = true;
    } else if (how == "updating") {
        m.rows[2].word = "installing 60 %";
        m.rows[2].installing = true;
        m.rows.erase(m.rows.begin() + 5);
    } else if (how == "longname") {
        m.rows[4].name = "THE VERY LONG NAMED SPACE BATTLE ARENA DELUXE EDITION FOR EVERY SINGLE BOARD";
    } else if (how == "removeplaying") {
        m.rows[0].removable = true;
    } else if (how == "prefsbad" || how == "resetask" || how == "resetsheet" || how == "resetasklong") {
        m.rows[2].word = "settings unreadable";
        m.rows[2].prefs_bad = true;
        if (how == "resetasklong")
            m.rows[2].name = "THE VERY LONG NAMED SPACE BATTLE ARENA DELUXE EDITION FOR EVERY SINGLE BOARD";
    } else if (how == "linkask") {
        AppsAsk a;
        a.id = "tanks";
        a.name = "TANKS";
        a.version = 2;
        a.size = 2345678;
        a.sha.assign(32, 9);
        m.asks = {a};
    }
    return m;
}

StreamModel shot_stream(const std::string& how, const std::string& id, const std::string& name)
{
    static const std::pair<const char*, const char*> states[] = {
        {"notsigned", "not signed in"}, {"homeout", "not signed in"}, {"signedin", "signed in"},
        {"stopped", "stopped"},         {"broken", "broken"},          {"nocard", "no card"},
        {"clearing", "clearing"},       {"prefsbad", "settings unreadable"}};
    StreamModel m;
    StreamRow svc;
    svc.id = id;
    svc.name = name;
    svc.signed_in = 1;
    svc.state = "night owl";
    for (const auto& st : states)
        if (how == st.first) {
            svc.state = st.second;
            svc.signed_in = how == "signedin" ? 1 : how == "notsigned" || how == "homeout" ? 0 : -1;
        }
    StreamRow demo;
    demo.id = "svcdemo";
    demo.name = "SVCDEMO";
    demo.state = "not signed in";
    demo.signed_in = 0;
    StreamRow radio;
    radio.id = "nightradio";
    radio.name = how == "hometwo" ? "Night Radio" : "Night Radio Plus Extended";
    radio.signed_in = 1;
    radio.state = how == "longaccount" ? "night.owl.listener.long@example.com" : "Night Owl";
    StreamRow gone;
    gone.id = "nightradio";
    gone.name = "NIGHTRADIO";
    gone.state = "not installed";
    if (how == "longname" || how == "longaccount" || how == "longclear")
        m.rows = {radio, svc, demo};
    else if (how == "hometwo")
        m.rows = {svc, radio, demo};
    else if (how == "notinfw" || how == "notinfwclear")
        m.rows = {svc, gone};
    else
        m.rows = {svc, demo};
    if (how == "many" || how == "manyend")
        for (const char* n : {"Harbor FM", "kitchen radio", "Old Office Mix", "North Wind", "Cafe Mocha", "Lab Sessions"}) {
            StreamRow r;
            r.name = n;
            for (const char* c = n; *c; c++)
                if (*c != ' ')
                    r.id += *c >= 'A' && *c <= 'Z' ? (char)(*c - 'A' + 'a') : *c;
            r.state = "not signed in";
            r.signed_in = 0;
            m.rows.push_back(r);
        }
    return m;
}

StreamModel shot_keys(const std::string& how)
{
    StreamModel m = shot_stream("", "tidal", "TIDAL");
    m.keys.id = "tidal";
    m.keys.name = "TIDAL";
    m.keys.fields = {"client_id", "client_secret"};
    if (how == "keyslong")
        m.keys.fields = {"client_id", "client_secret", "pkce_client_id", "pkce_client_secret"};
    m.keys.session = 1;
    return m;
}

struct ShotLinkSvc : LinkSvc {
    uint8_t keys(uint32_t, const std::string&, std::vector<std::pair<std::string, std::string>>&&, int64_t) override
    {
        return proto::err::refused;
    }
    int keys_result(const std::string&, std::string&) override { return proto::err::refused; }
    void keys_drop(const std::string&) override {}
    uint32_t login_rev() const override { return 0; }
    std::vector<LinkSvcLogin> logins() const override { return {}; }
    bool login_redirect(const std::string&, uint32_t, const std::string&) override { return false; }
    void login_cancel(const std::string&, uint32_t) override {}
    std::vector<LinkSvcInfo> services() const override { return {}; }
    LinkSvcFacts facts(const std::string&) const override { return LinkSvcFacts(); }
    void login_phone(const std::string&, bool, bool) override {}
    uint8_t logout(const std::string&, std::string&, uint32_t&) override { return proto::err::refused; }
    int app_begin(const std::string&, uint32_t, uint32_t, const std::string&, uint32_t&, std::string&) override
    {
        return proto::err::refused;
    }
    int app_data(uint32_t, const std::string&) override { return proto::val::ABORT_CODE::busy; }
    uint8_t app_end(const std::string&, std::string&) override { return proto::err::refused; }
    void app_close() override {}
    LinkAppStage app_stage() const override { return {}; }
    std::vector<LinkAppState> app_states() override { return {}; }
};

std::vector<SvcView> shot_svc_views(const std::string& how, bool live)
{
    SvcView v;
    v.id = "tidal";
    v.name = how == "setlong" || how == "resetasklong" ? "Night Radio Plus Extended"
             : how == "logindonecases"                 ? "ÉLAN ΑΥΡΑ ЖАРА"
                                                       : "TIDAL";
    bool start = how.compare(0, 10, "phonestart") == 0;
    bool phone = how.compare(0, 5, "phone") == 0 && how != "phonestartcode";
    v.signed_in = how.compare(0, 5, "login") == 0 || how == "setout" || phone || start ? 0 : 1;
    v.phone = phone;
    v.can_login = how != "setnologin";
    if (!v.can_login)
        v.signed_in = -1;
    v.account = how == "setlong" ? "night.owl.listener.long@example.com" : "night owl";
    v.needs_card = true;
    v.pivots = {{"favorites", "favorites"}, {"albums", "albums"}, {"artists", "artists"}, {"playlists", "playlists"},
                {"search", "search"}};
    v.settings = {{"quality", "quality", {"max", "lossless", "high"}, 1}};
    if (how == "setwide")
        v.settings = {{"quality", "streaming quality on mobile data",
                       {"max", "high efficiency lossless with spatial audio when the track has it", "high"}, 1}};
    bool dl = how.compare(0, 2, "dl") == 0 || how.compare(0, 7, "signout") == 0;
    v.download = dl;
    v.online = how != "dloffline" && how != "dlopenhold";
    v.downloads = how == "dlremovesheet" || how == "dlremoveall" ? 3 : 0;
    v.logging_out = how == "signoutflight";
    v.prefs_bad = how.compare(0, 5, "reset") == 0;
    if (v.prefs_bad)
        v.signed_in = -1;
    if (how == "dloffline" || how == "dlopenhold")
        v.pivots.push_back({"downloads", "downloads", true});
    if (live) {
        SvcLogin& l = v.login;
        l.status = how == "loginstarting" || how == "phonestarting" || how == "phonestart" ? SvcLoginStatus::Starting
                   : how == "logindone" || how == "logindonecases"                         ? SvcLoginStatus::Done
                   : how == "loginfailed"                                                  ? SvcLoginStatus::Failed
                   : how == "logincancelled" || how == "phonecancelled"                    ? SvcLoginStatus::Cancelled
                                                                                           : SvcLoginStatus::Pending;
        l.phone = phone;
        if (l.status == SvcLoginStatus::Pending && phone) {
            l.authorize = "https://login.svcdemo.test/authorize?state=AB3XY";
            l.expires_at = how == "phoneexpired" ? 2000 : 1000 + 600000;
        } else if (l.status == SvcLoginStatus::Pending) {
            l.uri = how == "loginlong" ? "https://link.tidal.com/device/authorize/Q7KX2M9WZ4?client=funeos-player-long"
                                       : "https://link.tidal.com/AB3XY";
            l.code = how == "loginlong" ? "Q7KX2M9WZ4BX8PLM" : "AB3XY";
            l.expires_at = how == "loginexpired" ? 2000 : 1000 + 300000;
        }
    }
    return {v};
}

bool shot_svc_fixture(const std::string& dir, SvcView& v)
{
    std::vector<uint8_t> b;
    if (dir.empty())
        return true;
    if (!read_file(dir + "/view.txt", b, 1u << 16)) {
        fprintf(stderr, "funeos: shot svc rows %s/view.txt not readable\n", dir.c_str());
        return false;
    }
    v.can_login = true;
    for (const std::string& line : split(std::string(b.begin(), b.end()), '\n')) {
        std::vector<std::string> f = split(line, '\t');
        if (f[0] == "id" && f.size() > 1)
            v.id = f[1];
        else if (f[0] == "name" && f.size() > 1)
            v.name = f[1];
        else if (f[0] == "needs_card")
            v.needs_card = true;
        else if (f[0] == "favorites")
            v.favorites = true;
        else if (f[0] == "download")
            v.download = true;
        else if (f[0] == "nologin")
            v.can_login = false;
        else if (f[0] == "pivot" && f.size() > 2)
            v.pivots.push_back({f[1], f[2], f.size() > 3 && f[3] == "local"});
        else if (f[0] == "setting" && f.size() > 3)
            v.settings.push_back({f[1], f[2], {f.begin() + 4, f.end()}, atoi(f[3].c_str())});
    }
    return true;
}

struct ShotSvc : SvcSend {
    std::string how, rows_dir, heart;
    uint32_t asks = 0;
    std::vector<SvcPageReply> out;
    std::vector<SvcFavReply> favs;
    std::vector<SvcActReply> acts;
    std::vector<std::string> sent;

    static SvcRow row(SvcRowKind k, const std::string& title, const std::string& sub, const std::string& node = "",
                      uint64_t key = 0)
    {
        SvcRow r;
        r.kind = k;
        r.title = title;
        r.subtitle = sub;
        r.node = node;
        r.key = key;
        return r;
    }
    std::vector<SvcRow> rows(const std::string& node, const std::string& query) const
    {
        static const char* const songs[] = {"Signal Waters", "Night Drive", "Shore Hymns", "Slow Tide", "Glass City",
                                            "Late Train", "Orchard", "Blue Hour", "Northbound", "Static Bloom",
                                            "Low Sun", "Echo Park"};
        static const char* const artists[] = {"Mira Vale", "The Lanterns", "Oslo Rain", "June Harper", "Kite Theory",
                                              "Amber Coast"};
        bool lng = how == "long" || how == "albumlong" || how == "sheetlong";
        std::string longt = "An Extremely Long Title That Runs Past The Right Edge Of The Screen";
        std::vector<SvcRow> v;
        auto song = [&](int i, const std::string& by) {
            return row(SvcRowKind::Track, lng && i == 0 ? longt : songs[i % 12], lng && i == 0 ? longt : by, "",
                       0x5a00 + (uint64_t)i);
        };
        if (node == "favorites") {
            for (int i = 0; i < 30; i++)
                v.push_back(song(i, artists[i % 6]));
        } else if (node == "albums") {
            for (int i = 0; i < 40; i++)
                v.push_back(row(SvcRowKind::Album, lng && i == 0 ? longt : std::string(songs[(i + 3) % 12]) + " Sessions",
                                artists[i % 6], "album:" + std::to_string(i)));
        } else if (node == "artists") {
            for (int i = 0; i < 6; i++)
                v.push_back(row(SvcRowKind::Artist, lng && i == 0 ? longt : artists[i], "3 albums, 24 songs",
                                "artist:" + std::to_string(i)));
        } else if (node == "playlists") {
            for (int i = 0; i < 4; i++)
                v.push_back(row(SvcRowKind::Playlist, lng && i == 0 ? longt : std::string(songs[i]) + " Mix", "24 songs",
                                "playlist:" + std::to_string(i)));
            v.push_back(row(SvcRowKind::Header, "mixes", ""));
            for (int i = 0; i < 2; i++)
                v.push_back(row(SvcRowKind::Mix, std::string("Daily Mix ") + std::to_string(i + 1), "50 songs",
                                "mix:" + std::to_string(i)));
        } else if (node.compare(0, 6, "album:") == 0 || node.compare(0, 9, "playlist:") == 0 ||
                   node.compare(0, 4, "mix:") == 0) {
            for (int i = 0; i < 12; i++)
                v.push_back(song(i, artists[2]));
        } else if (node.compare(0, 7, "artist:") == 0) {
            for (int i = 0; i < 3; i++)
                v.push_back(row(SvcRowKind::Album, lng && i == 0 ? longt : std::string(songs[i + 4]) + " Sessions",
                                std::to_string(2019 + i), "album:" + std::to_string(i)));
            for (int i = 0; i < 8; i++)
                v.push_back(song(i, std::string(songs[4]) + " Sessions"));
        } else if (node == "search" && query == "night") {
            v.push_back(song(1, artists[1]));
            v.push_back(song(7, artists[3]));
            v.push_back(song(8, artists[0]));
        } else if (node == "downloads") {
            v.push_back(row(SvcRowKind::Header, "albums", ""));
            for (int i = 0; i < 2; i++)
                v.push_back(row(SvcRowKind::Album, std::string(songs[(i + 3) % 12]) + " Sessions", artists[i],
                                "dl:album:" + std::to_string(i)));
            v.push_back(row(SvcRowKind::Header, "tracks", ""));
            for (int i = 0; i < 4; i++)
                v.push_back(song(i + 2, artists[(i + 2) % 6]));
            v.push_back(row(SvcRowKind::Node, "old downloads", "12 MB", "old"));
        }
        namespace sp = svcproto;
        if (how.compare(0, 2, "dl") == 0)
            for (size_t i = 0; i < v.size(); i++) {
                uint32_t f = 0;
                if (node == "favorites")
                    f = i == 1   ? sp::rowDownloadFailed
                        : i == 2 ? sp::rowDownloaded | sp::rowDownloadBelow | sp::rowLocal
                        : i == 3 ? sp::rowDownloaded | sp::rowLocal
                        : i == 4 ? sp::rowDownloading
                                 : 0;
                else if (node == "albums")
                    f = i == 0 ? sp::rowDownloading : i == 1 ? sp::rowDownloaded | sp::rowLocal : 0;
                else if (node == "downloads")
                    f = v[i].kind == SvcRowKind::Header ? 0 : v[i].kind == SvcRowKind::Node ? sp::rowDownloaded
                                                                                             : sp::rowDownloaded | sp::rowLocal;
                v[i].flags = f;
            }
        if (how == "dlsheetold" && node == "playlists") {
            SvcRow o = row(SvcRowKind::Node, "old downloads", "12 MB", "old");
            o.flags = (uint32_t)sp::rowDownloaded;
            v.insert(v.begin() + 4, o);
        }
        return v;
    }
    uint32_t ask(const std::string& id, const std::string& node, const std::string& query, uint32_t off, uint16_t count)
    {
        uint32_t a = ++asks;
        if (how == "loading")
            return a;
        SvcPageReply r;
        r.id = id;
        r.ask = a;
        r.offset = off;
#if FD_NET
        if (!rows_dir.empty()) {
            std::vector<uint8_t> raw;
            SvcMessage m;
            SvcPageReply p;
            std::string variant = rows_dir + "/" + svc_page_file(node + "@" + heart);
            if (!read_file(variant, raw, (size_t)svcproto::controlMax))
                raw.clear();
            if ((!raw.empty() || read_file(rows_dir + "/" + svc_page_file(node), raw, (size_t)svcproto::controlMax)) &&
                svc_parse(SvcSocket::Control, true, raw.data(), raw.size(), m) == SvcFault::None &&
                svc_page_parse(m.body, node == "search", node, 0, (uint16_t)svcproto::pageMax, p)) {
                r.total = p.total;
                for (uint32_t i = off; i < p.rows.size() && i - off < count; i++)
                    r.rows.push_back(p.rows[i]);
            } else {
                r.err = SvcPageErr::Refused;
            }
            out.push_back(std::move(r));
            return a;
        }
#endif
        r.err = how == "nonetwork"                                        ? SvcPageErr::NoNetwork
                : how == "refused"                                        ? SvcPageErr::Refused
                : how == "nocard"                                         ? SvcPageErr::NoCard
                : how == "sheetfail" && node.compare(0, 6, "album:") == 0 ? SvcPageErr::Refused
                                                                          : SvcPageErr::None;
        if (r.err == SvcPageErr::None && how != "nothing") {
            std::vector<SvcRow> all = rows(node, query);
            r.total = (uint32_t)all.size();
            for (uint32_t i = off; i < all.size() && i - off < count; i++)
                r.rows.push_back(all[i]);
        }
        out.push_back(std::move(r));
        return a;
    }
    uint32_t page_get(const std::string& id, const std::string& node, uint32_t offset, uint16_t count,
                      bool local) override
    {
        return how == "dlopenhold" && !local ? ++asks : ask(id, node, "", offset, count);
    }
    uint32_t search(const std::string& id, const std::string& query, uint32_t offset, uint16_t count) override
    {
        return ask(id, "search", query, offset, count);
    }
    void login_start(const std::string& id) override { sent.push_back("login " + id); }
    void login_phone(const std::string& id) override { sent.push_back("phone " + id); }
    void login_cancel(const std::string& id) override { sent.push_back("cancel " + id); }
    SvcLogout logout(const std::string& id) override
    {
        sent.push_back("logout " + id);
        return how == "signoutcard"      ? SvcLogout::NoCard
               : how == "signoutstopped" ? SvcLogout::Stopped
               : how == "signoutbroken"  ? SvcLogout::Refused
                                         : SvcLogout::Queued;
    }
    uint32_t action(const std::string& id, const std::string&, uint64_t, uint8_t verb) override
    {
        SvcActReply r;
        r.id = id;
        r.ask = ++asks;
        r.verb = verb;
        r.changed = {"downloads"};
        if (how == "dltoastsignedout")
            r.err = SvcActErr::SignedOut;
        acts.push_back(r);
        return r.ask;
    }
    std::vector<SvcActReply> take_acts()
    {
        std::vector<SvcActReply> r;
        r.swap(acts);
        return r;
    }
    void set_pref(const std::string& id, const std::string& key, const std::string& value) override
    {
        sent.push_back("pref " + id + " " + key + " " + value);
    }
    uint32_t favorite_get(const std::string& id, uint64_t key) override
    {
        uint32_t a = ++asks;
        if (heart.compare(0, 7, "npheart") != 0)
            return a;
        SvcFavReply r;
        r.id = id;
        r.ask = a;
        r.get = true;
        (heart == "npheart" ? r.on : r.off).push_back(key);
        favs.push_back(std::move(r));
        return a;
    }
    uint32_t favorite_set(const std::string& id, uint64_t key, bool on) override
    {
        (void)key;
        (void)on;
        SvcFavReply r;
        r.id = id;
        r.ask = ++asks;
        r.err = heart == "npheartnonet"       ? SvcFavErr::NoNetwork
                : heart == "npheartsignedout" ? SvcFavErr::SignedOut
                : heart == "npheartcard"      ? SvcFavErr::NoCard
                : heart == "npheartfail"      ? SvcFavErr::Timeout
                                              : SvcFavErr::None;
        if (r.err == SvcFavErr::None)
            r.changed = {"favorites"};
        favs.push_back(r);
        return r.ask;
    }
    std::vector<SvcPageReply> take()
    {
        std::vector<SvcPageReply> r;
        r.swap(out);
        return r;
    }
    std::vector<SvcFavReply> take_favs()
    {
        std::vector<SvcFavReply> r;
        r.swap(favs);
        return r;
    }
};

struct ShotArt : SvcArt {
    std::string dir;
    ArtService* art = nullptr;
    bool pictures = false;
    std::set<std::string> asked;
    SvcArtState cover(const std::string&, const std::string& ref, SvcArtPrio, uint64_t, SvcArtFile& out) override
    {
        static const char* const files[] = {"prog320.jpg", "prog160.jpg", "prog750.jpg", "prog750s444.jpg"};
        std::string path = dir + "/" + files[hash64(ref) % 4];
        struct stat st;
        if (dir.empty() || stat(path.c_str(), &st) != 0)
            return SvcArtState::Missed;
        out.path = path;
        out.size = st.st_size;
        out.mtime = st.st_mtime;
        out.px = kThumbMax;
        return SvcArtState::Ready;
    }
    bool artist(const std::string& id, const std::string& ref, const std::string& name) override
    {
        std::vector<uint8_t> b;
        if (!pictures || !art || !asked.insert(ref).second || !read_file(dir + "/prog750.jpg", b, 1u << 20))
            return false;
        art->import(id, ref, name, std::move(b));
        return true;
    }
    void bad(const std::string&, const std::string&) override {}
    void good(const std::string&, const std::string&) override {}
    void shown(uint64_t) override {}
};

struct ShotHistory : SvcHistory {
    std::string service;
    std::map<uint64_t, TrackView> views;
    uint64_t add(uint64_t key, const std::string& title, const std::string& artist, const std::string& art)
    {
        TrackView v;
        v.path = svc_track_path(service, key);
        v.service = service;
        v.title = title;
        v.artist = artist;
        v.artists = {artist};
        v.album = "Quiet Harbor";
        v.dur_ms = 245000;
        v.art = art;
        uint64_t id = svc_history_id(v.path);
        views[id] = v;
        return id;
    }
    const TrackView* view(uint64_t id) const override
    {
        auto it = views.find(id);
        return it == views.end() ? nullptr : &it->second;
    }
    uint32_t history_rev() const override { return (uint32_t)views.size(); }
};

const char* story_peer(const char* name, const char* other)
{
    return std::string(board::kDeviceName) == name ? other : name;
}

std::string shot_long(const char* what, bool past)
{
    std::string s = std::string(what) + " long enough to take a second line on every board";
    return past ? s + " and then a third line past the two lines it is allowed to take" : s;
}

BtModel shot_bt(const std::vector<std::string>& flags, int t)
{
    auto has = [&](const char* f) { return std::find(flags.begin(), flags.end(), f) != flags.end(); };
    BtModel m;
    m.up = true;
    m.adapter = "/org/bluez/hci0";
    m.powered = true;
    if (has("cases"))
        m.alias = "Écoute de Zoë";
    if (has("longown"))
        m.alias = "An Extremely Long Player Name That Clips";
    m.role = has("headphones") ? BtRole::Headphones : BtRole::Receiver;
    auto dev = [&](const char* addr, const char* alias, bool headset, bool connected) {
        BtDevice d;
        d.address = addr;
        d.path = bt_path(addr);
        d.alias = alias;
        d.paired = d.trusted = true;
        d.connected = connected;
        d.uuids = {headset ? kBtSinkUuid : kBtSourceUuid, "0000110e-0000-1000-8000-00805f9b34fb"};
        m.devices.push_back(d);
        return d.path;
    };
    if (!has("none")) {
        bool phone = m.role == BtRole::Receiver && !has("last");
        std::string ph = dev("AA:BB:CC:00:00:01",
                             has("markone")   ? "An Êxtremely Long Phone Name That Clips"
                             : has("marktwo") ? "An Extremely Long Phône Name That Clips"
                             : has("long")    ? "An Extremely Long Phone Name That Clips"
                             : has("cases")   ? "Téléphone de Zoë"
                                              : "Pixel 8",
                             false, phone);
        m.last_phone = ph;
        if (has("active") && phone) {
            BtPcm c;
            c.path = "/org/bluealsa/hci0/dev_AA_BB_CC_00_00_01/a2dpsnk/source";
            c.device = ph;
            c.transport = "A2DP-sink";
            c.running = true;
            if (has("codec") || has("story"))
                c.codec = has("ldac") ? "LDAC" : "AAC";
            m.pcms.push_back(c);
        }
        if (phone && !has("acl")) {
            BtPlayer pl;
            pl.path = ph + "/player0";
            pl.device = ph;
            pl.title = has("long")    ? "A Song Title Long Enough To Clip At The Right Edge Of The Screen"
                       : has("cases") ? "Où ça brûle, señor, à Jönköpé"
                                      : "Wildfire Bend";
            pl.artist = has("long")     ? "An Artist Name Long Enough To Clip At The Right Edge"
                        : has("notail") ? "Élan Ünal"
                        : has("plain")  ? "Mara Hollis"
                        : has("cases")  ? "Şengül Çağrı"
                                        : "FW7";
            pl.album = has("cyralbum") ? "Щётка щётки ёлка"
                       : has("cases")  ? "¡Le garçon à Kölné, où mañana!"
                                       : "Swing On, We're Fumbling";
            pl.status = has("paused") ? "paused" : "playing";
            pl.shuffle = has("noshuffle") ? "" : has("shuffle") ? "alltracks" : "off";
            pl.repeat = has("norepeat") ? "" : has("repeat") ? "alltracks" : has("one") ? "singletrack" : "off";
            if (!has("nodur")) {
                pl.track = 4;
                pl.tracks = 11;
                pl.duration = 243000;
            }
            pl.position = 65000;
            pl.position_at = t;
            if (has("art") || has("artother")) {
                pl.img = has("art") ? "0000001" : "0000002";
                pl.obex_port = 0x1001;
            }
            m.players.push_back(pl);
            m.devices.back().player = pl.path;
        }
        if (has("two") || has("phones")) {
            const char* names[] = {"Galaxy S24", "iPhone 15", "Pixel 7a", "OnePlus 12", "Xperia 1 VI", "Moto Edge 50"};
            int n = has("phones") ? 6 : 1;
            for (int i = 0; i < n; i++) {
                char a[32];
                snprintf(a, sizeof a, "AA:BB:CC:00:00:%02d", i + 2);
                dev(a, names[i], false, i == 0 && has("other"));
            }
        }
    }
    if (m.role == BtRole::Headphones && !has("empty")) {
        int n = has("many") ? 7 : 2;
        const char* names[] = {"WH-1000XM5", "Galaxy Buds Pro", "AirPods Pro", "Jabra Elite 85t", "Sony WF-1000XM4",
                               "Bose QC Earbuds", "Pixel Buds Pro"};
        for (int i = 0; i < n; i++) {
            char a[32];
            snprintf(a, sizeof a, "BB:BB:BB:00:00:%02d", i + 1);
            std::string hp = dev(a, i == 0 && has("longalias") ? "Sennheiser Momentum 4 Wireless Headphones" : names[i],
                                 true, i == 0 && !has("idle"));
            if (i == 0 && !has("idle")) {
                m.last_headset = hp;
                if (has("active") || has("codec")) {
                    BtPcm c;
                    c.path = "/org/bluealsa/hci0/dev_BB_BB_BB_00_00_01/a2dpsrc/sink";
                    c.device = hp;
                    c.transport = "A2DP-source";
                    c.opened = has("active");
                    c.running = has("running");
                    if (has("codec"))
                        c.codec = "LDAC";
                    m.pcms.push_back(c);
                }
            }
        }
    }
    if (has("found") || has("foundmany")) {
        const char* names[] = {"JBL Tune 510BT", "Marshall Major IV", "Sennheiser Momentum 4 Wireless Headphones",
                               "Beats Studio Pro", "Anker Soundcore Life Q30", "Audio-Technica ATH-M50xBT2",
                               "Skullcandy Crusher Evo"};
        int n = has("foundmany") ? 7 : 3;
        for (int i = 0; i < n; i++) {
            BtDevice d;
            char a[32];
            snprintf(a, sizeof a, "CE:CC:CC:00:00:%02d", i + 1);
            d.address = a;
            d.path = bt_path(a);
            d.alias = has("long") && i == 0 ? "An Extremely Long Headphone Name That Clips At The Edge" : names[i];
            d.cls = 0x240404;
            m.devices.push_back(d);
        }
        BtDevice ph;
        ph.address = "DE:DD:DD:00:00:01";
        ph.path = bt_path(ph.address);
        ph.alias = "Someone's Phone";
        ph.cls = 0x5a020c;
        m.devices.push_back(ph);
        if (has("pairing"))
            m.pair_target = bt_path("CE:CC:CC:00:00:01");
        if (has("failed"))
            m.pair_failed = bt_path("CE:CC:CC:00:00:01");
        if (has("bonded"))
            for (BtDevice& d : m.devices)
                if (d.path == bt_path("CE:CC:CC:00:00:01")) {
                    d.paired = d.trusted = true;
                    d.uuids = {kBtSinkUuid};
                    d.connected = has("linked");
                    if (has("story") && !d.connected)
                        m.connect_target = d.path;
                    if (d.connected) {
                        BtPcm c;
                        c.path = d.path + "/a2dpsrc/sink";
                        c.device = d.path;
                        c.transport = "A2DP-source";
                        if (has("story"))
                            c.codec = "aptX-HD";
                        m.pcms.push_back(c);
                    }
                }
    }
    if (has("bonding"))
        m.bonding = bt_path("AA:BB:CC:00:00:02");
    if (has("picked"))
        m.last_phone = bt_path("AA:BB:CC:00:00:02");
    for (BtDevice& d : m.devices)
        if (d.path == bt_path("AA:BB:CC:00:00:02")) {
            d.paired = d.trusted = !has("bonding") && !has("unbonded");
            if (m.role == BtRole::Receiver && has("linked")) {
                d.connected = d.avrcp = true;
                if (has("story") && m.last_phone == d.path) {
                    BtPcm c;
                    c.path = d.path + "/a2dpsnk/source";
                    c.device = d.path;
                    c.transport = "A2DP-sink";
                    c.codec = "aptX-HD";
                    m.pcms.push_back(c);
                }
            }
        }
    if (has("sink"))
        for (BtDevice& d : m.devices)
            if (d.path == bt_path("AA:BB:CC:00:00:02")) {
                d.uuids = {kBtSinkUuid, "0000110e-0000-1000-8000-00805f9b34fb"};
                d.paired = d.trusted = true;
                d.connected = m.role == BtRole::Headphones;
                m.last_headset = d.path;
                if (has("sinkconn"))
                    m.connect_target = d.path;
                if (has("linked")) {
                    BtPcm c;
                    c.path = d.path + "/a2dpsrc/sink";
                    c.device = d.path;
                    c.transport = "A2DP-source";
                    c.opened = true;
                    c.codec = "aptX-HD";
                    m.pcms.push_back(c);
                }
            }
    if (has("story"))
        for (BtDevice& d : m.devices) {
            if (d.path == bt_path("AA:BB:CC:00:00:01"))
                d.alias = "Pixel 9";
            else if (d.path == bt_path("AA:BB:CC:00:00:02"))
                d.alias = story_peer("fune r1", "fune v1");
            else if (d.path == bt_path("CE:CC:CC:00:00:01"))
                d.alias = story_peer("fune v1", "fune r1");
        }
    if (has("connecting"))
        m.connect_target = m.role == BtRole::Receiver ? m.last_phone : bt_path("BB:BB:BB:00:00:01");
    if (has("connfailed"))
        m.connect_failed = m.role == BtRole::Receiver ? m.last_phone : bt_path("BB:BB:BB:00:00:01");
    if (has("companion"))
        m.companion = true;
    if (has("open")) {
        m.window = m.role == BtRole::Receiver ? BtWindow::Receiver : BtWindow::Source;
        m.window_end = t + 87000;
        if (m.role == BtRole::Receiver)
            for (BtDevice& d : m.devices)
                d.connected = false;
    }
    if (has("switch")) {
        m.up = false;
        m.switching = true;
        for (BtDevice& d : m.devices)
            d.connected = false;
        m.pcms.clear();
    }
    if (has("roleswitch")) {
        m.up = false;
        m.switching = m.role_switch = true;
        m.pcms.clear();
    }
    if (has("unpowered"))
        m.powered = false;
    if (has("off")) {
        m.off = true;
        m.up = false;
        m.devices.clear();
        m.pcms.clear();
        m.players.clear();
    }
    if (has("start")) {
        m.up = false;
        m.adapter.clear();
        m.powered = false;
        m.devices.clear();
        m.pcms.clear();
        m.players.clear();
        m.last_phone_name = has("long") ? "An Extremely Long Phone Name That Clips" : "Pixel 8";
    }
    return m;
}

void shot_phone_art(App& app)
{
    std::string path = env("FUNEOS_SHOT_PHONE_ART", ""), why;
    std::vector<uint8_t> b;
    Arena a;
    Thumbs th;
    th.want = 0;
    for (int i = 0; i < kThumbCount; i++)
        if (kThumbSizes[i] == std_px(kNpArt) || kThumbSizes[i] == std_px(tok::saverArt))
            th.want |= 1u << i;
    if (path.empty() || !read_file(path, b, 1 << 20) || !a.init(kBtArtArena) ||
        decode_art_mem(b.data(), b.size(), a, th, &why) != ArtStatus::Ok) {
        fprintf(stderr, "funeos: shot phone art %s: %s\n", path.c_str(), why.c_str());
        return;
    }
    BtArtEvent e;
    e.type = BtArtEvent::Opened;
    e.serial = 1;
    e.address = "AA:BB:CC:00:00:01";
    app.phone_art(e);
    e.type = BtArtEvent::Art;
    e.handle = "0000001";
    e.ok = true;
    for (int i = 0; i < kThumbCount; i++) {
        Image* img = th.px[i] == std_px(kNpArt) ? &e.np : th.px[i] == std_px(tok::saverArt) ? &e.saver : nullptr;
        if (img)
            thumb_image(th.mem[i].data(), th.px[i], *img);
    }
    if (bt_jpeg_size(b.data(), b.size(), e.w, e.h)) {
        e.crc = crc32(b.data(), b.size());
        e.jpg = std::move(b);
    }
    app.phone_art(e);
}

bool shot_push(ArtService& art, const std::string& name, const std::vector<uint8_t>& jpg, bool wrong = false,
               const std::string& source = "", const std::string& credit = "")
{
    static uint32_t push = 0;
    uint32_t chunk = (uint32_t)(proto::maxPayload - proto::imgDataReserve);
    PushJob b;
    b.kind = PushJob::Begin;
    b.by = LogBy::Dev;
    b.push = ++push;
    b.head.name = name;
    b.head.wrong = wrong;
    b.head.source = source;
    b.head.credit = credit;
    b.head.total = (uint32_t)jpg.size();
    b.head.crc = crc32(jpg.data(), jpg.size());
    b.head.w = board::kBackdropW;
    b.head.h = board::kBackdropH;
    art.push(b);
    PushDone d;
    if (!art.take_push(d) || d.code != PushCode::Ok)
        return false;
    for (uint32_t off = d.offset; off < jpg.size(); off += chunk) {
        PushJob j;
        j.kind = PushJob::Data;
        j.push = push;
        j.offset = off;
        j.bytes.assign(jpg.begin() + off, jpg.begin() + std::min<size_t>(jpg.size(), off + chunk));
        art.push(std::move(j));
        if (art.take_push(d))
            return false;
    }
    if (d.offset < jpg.size()) {
        PushJob e;
        e.kind = PushJob::End;
        e.push = push;
        e.crc = b.head.crc;
        art.push(e);
        if (!art.take_push(d) || d.code != PushCode::Ok)
            return false;
    }
    return true;
}

void shot_backdrops(ArtService& art, const Snapshot& snap, const std::string& path)
{
    std::vector<uint8_t> jpg;
    if (path.empty() || !read_file(path, jpg, (size_t)proto::imgMaxBytes)) {
        fprintf(stderr, "funeos: shot backdrop %s not readable\n", path.c_str());
        return;
    }
    for (uint32_t i = 0; i < snap.artists(); i++)
        if (!shot_push(art, snap.str(snap.artist(i).name), jpg))
            fprintf(stderr, "funeos: shot backdrop push for %s failed\n", snap.str(snap.artist(i).name));
}

#ifndef FD_ALSA
Lyrics shot_lyric(const std::string& how)
{
    Lyrics l;
    if (how == "pending") {
        l.pending = true;
        return l;
    }
    static const std::vector<std::string> ar = {"صقيع على المرج", "كل موجة تغني مرة أخرى", "تمسك حتى المساء",
                                                "تحت قبة رحبة جدا", "كنا أعزة وكان الشط لطيفا", "انطفأت الأقباس",
                                                "خط رأسي مرة أخرى", "خلف أيك هادئ", "لا ضياع لنرتاح"};
    static const std::vector<std::string> he = {"כפור על האחו", "כל גל שר פעם נוספת", "חכה עד הערב",
                                                "מתחת לכיפה רחבה", "היינו גאים והחוף היה נדיב", "הגיצים כבים",
                                                "תפור את ראשי שוב", "מאחורי חורש שקט", "אין אבדה לנוח"};
    std::vector<std::string> rtl;
    if (how == "ar" || how == "arend" || how == "arplain" || how == "arplainend")
        rtl = ar;
    else if (how == "he" || how == "heplain")
        rtl = he;
    else if (how == "hepoint")
        rtl = {"שָׁלוֹם", "כְּפוֹר עַל הָאָחוּ", "כָּל גַּל שָׁר פַּעַם נוֹסֶפֶת", "מִתַּחַת לַכִּפָּה", "שָׁלוֹם"};
    else if (how == "armix")
        rtl = {"صقيع على Broad Dome المرج", "Frost on the glade", "عام 2026 كان لطيفا", "عام ٢٠٢٦ في المدينة",
               "تحت قبة (رحبة جدا)", "آه يا ليل"};
    else if (how == "arlong")
        rtl = {"صقيع على المرج",
               "كل موجة تغني مرة أخرى وظللنا نرقص نحو المطر حتى خبت مشاعل الطاحونة وجاء المساء بطيئا",
               "مستشفياتهممستشفياتهممستشفياتهم", "تحت قبة رحبة جدا"};
    else if (how == "harakat")
        rtl = {"كَتَبَ", "ٱللَّٰهِ", "ظِلٌّ", "لا ضياع لنرتاح"};
    else if (how == "sorani")
        rtl = {"سەهۆڵ لە مێرگدا", "ئێمە سەربەرز بووین", "هەر شەپۆلێک دەچڕێتەوە"};
    std::string gen;
    bool plain = how == "heplain" || how == "arplain" || how == "arplainend";
    for (size_t i = 0; i < (plain ? 3 : 1) * rtl.size(); i++) {
        const std::string& t = rtl[i % rtl.size()];
        char b[32];
        int ms = how == "arend" ? (int)i * 500 : (int)i * 3000;
        snprintf(b, sizeof b, "[%02d:%02d.%02d]", ms / 60000, ms / 1000 % 60, ms / 10 % 100);
        gen += (plain ? (i % rtl.size() == 0 && i ? "\n" : "") : std::string(b)) + t + "\n";
    }
    const char* lrc = gen.c_str();
    if (how == "short")
        lrc = "[ti:demo]\n[00:00.00]Frost on the glade\n[00:02.00]Every wave sings once more\n[00:04.00]Hang on until the evening\n"
              "[00:09.00]Under a broad dome\n[00:12.00]We were proud and the shore was kind\n[00:15.00]Sparks off\n"
              "[00:18.00]Sew my head again\n[00:21.00]Behind the still grove\n[00:24.00]Nothing lost to rest\n";
    else if (how == "long")
        lrc = "[00:00.00]Frost on the glade\n[00:02.00]Every wave sings once more\n"
              "[00:04.00]We held on dancing towards the rain until the mill flares were low\n"
              "[00:09.00]Under a broad dome\n[00:12.00]We were proud and the shore was kind\n[00:15.00]Sparks off\n";
    else if (how == "cjk")
        lrc = "[00:00.00]夜明けの空\n"
              "[00:02.00]君の声が聞こえる\n"
              "[00:04.00]水車小屋の炎が低くなるまで、僕らは雨の方へ踊り続けた\n"
              "[00:09.00]丸屋根の下で\n"
              "[00:12.00]もう一度頭を縫い直す\n"
              "[00:15.00]静かな木立\n";
    else if (how == "cjkmark")
        lrc = "[00:02.00]夜明けの空\n[00:04.00]ヨルノミズタマリーチ\n[00:09.00]静かな木立\n";
    else if (how == "cjkcomma")
        lrc = "[00:02.00]夜明けの空\n[00:04.00]雨の坂道の上から、灯りを待つ\n[00:09.00]静かな木立\n";
    else if (how == "cjkopen")
        lrc = "[00:02.00]夜明けの空\n[00:04.00]はじまりの歌を「灯り」と呼ぶ\n[00:09.00]静かな木立\n";
    else if (how == "cjkspace")
        lrc = "[00:02.00]夜明けの空\n[00:04.00]\u3000灯りを待つ\n[00:09.00]\u3000\n[00:12.00]静かな木立\n";
    else if (how == "cjkwave")
        lrc = "[00:02.00]夜明けの空\n[00:04.00]夏の終わりの散歩〜海まで\n[00:09.00]静かな木立\n";
    else if (how == "cjktilde")
        lrc = "[00:02.00]夜明けの空\n[00:04.00]夏の終わりの散歩\uFF5E海まで\n[00:09.00]静かな木立\n";
    else if (how == "accent")
        lrc = "[00:00.00]Été à Zürich\n[00:02.00]Quelque part, jusqu'à Genève\n"
              "[00:04.00]Jamais déjà vu, quelque part. Éve, Ångström, Ça y est\n"
              "[00:09.00]Île de Pagny, Âme et Ugo\n[00:12.00]Östergård, Ñoño y José\n";
    else if (how == "th")
        lrc = "[00:00.00]น้ำค้างแข็งบนทุ่งหญ้า\n"
              "[00:02.00]ทุกคลื่นร้องเพลงอีกครั้ง\n"
              "[00:04.00]น้ำค้างแข็งบนทุ่งหญ้าทุกคลื่นร้องเพลงอีกครั้งรอจนถึงยามเย็น\n"
              "[00:09.00]เราภูมิใจและชายฝั่งก็ใจดี\n"
              "[00:12.00]Every wave ทุกคลื่น sings once more ร้องเพลงอีกครั้ง\n";
    else if (how == "marks")
        lrc = "[00:00.00]น้ำค้างแข็งบนทุ่งหญ้า\n"
              "[00:02.00]น้ำค้างแข็งบนทุ่งหญ้าทุกคลื่นร้องเพลงอีกครั้งรอจนถึงยามเย็น\n"
              "[00:04.00]〇か\u3099き\u3099く\u3099け\u3099こ\u3099さ\u3099し\u3099す\u3099\n"
              "[00:09.00]ทุกคลื่นร้องเพลงอีกครั้ง\n"
              "[00:12.00]Mu\u0308hle am Ufer\n";
    else if (how == "kana")
        lrc = "[00:00.00]\u307B\u309A\u3063\u3075\u309A\u3059\n"
              "[00:02.00]\u304B\u3099\u304D\u3099\u304F\u3099\u3051\u3099"
              "\u3053\u3099\u3055\u3099\u3057\u3099\u3059\u3099\n"
              "[00:04.00]\u3046\u3099\u30A6\u3099\u30EF\u3099\u309D\u3099\u30FD\u3099\u306F\u309A\u30DB\u309A\n"
              "[00:09.00]\u304B\u309A\u30BB\u309A\u31F7\u309A\u3042\u3099\u3093\u3099\n"
              "[00:12.00]\u30A6\u3099\u30A3\u30FC\u30CA\u30B9\u306E\u30CF\u309A\u30F3\n";
    else if (how == "kananfc")
        lrc = "[00:00.00]\u307D\u3063\u3077\u3059\n"
              "[00:02.00]\u304C\u304E\u3050\u3052\u3054\u3056\u3058\u305A\n"
              "[00:04.00]\u3094\u30F4\u30F7\u309E\u30FE\u3071\u30DD\n"
              "[00:09.00]\u304B\u309A\u30BB\u309A\u31F7\u309A\u3042\u3099\u3093\u3099\n"
              "[00:12.00]\u30F4\u30A3\u30FC\u30CA\u30B9\u306E\u30D1\u30F3\n";
    else if (how == "before")
        lrc = "[01:00.00]Frost on the glade\n[01:04.00]Every wave sings once more\n[01:08.00]Hang on until the evening\n"
              "[01:12.00]Under a broad dome\n[01:16.00]We were proud and the shore was kind\n";
    else if (how == "cue")
        lrc = "[00:01.50]Frost on the glade\n[00:02.50]Every wave sings once more\n[00:03.50]Hang on until the evening\n"
              "[00:04.00]Under a broad dome\n[00:04.50]We were proud and the shore was kind\n[00:05.50]Sparks off\n";
    else if (how == "idtag")
        lrc = "[ar:Demo Artist]\n[ti:Demo Title]\n[al:Demo Album]\n[by:demo]\n[offset:0]\n[length:03:00]\n";
    else if (how == "plain")
        lrc = "[ar:Demo Artist]\n[ti:Demo Title]\nFrost on the glade, we were proud\nEvery wave sings once more\nHang on until the evening comes\nUnder a "
              "broad dome\n\nWe held on dancing towards the rain\nUntil the mill flares were low\nSew my head again, say it "
              "slow\nBehind the still grove\n\nNothing lost to rest tonight\nNothing lost to fear\nOne more opus before the "
              "morn\nOne more step to take\n\nFrost on the glade, we were proud\nEvery wave sings once more\nHang on "
              "until the evening comes\nUnder a broad dome\n\nWhen the stone falls to glass\nAnd the last ferry "
              "leaves the bank\nI will find you at the gate\nI will not set her down\n\nFrost on the glade\nEvery "
              "wave sings once more\n";
    l.lines = lrc_parse((const uint8_t*)lrc, strlen(lrc), &l.plain);
    l.span = how == "cue";
    return l;
}

Lyrics slide_lyric(const std::string& how, int gap, int& from)
{
    std::vector<std::pair<int, std::string>> v = slide_case(how, gap, from);
    std::string lrc;
    for (auto& [t, text] : v) {
        char b[32];
        snprintf(b, sizeof b, "[%02d:%02d.%02d]", t / 60000, t / 1000 % 60, t / 10 % 100);
        lrc += b + text + "\n";
    }
    Lyrics l;
    l.lines = lrc_parse((const uint8_t*)lrc.data(), lrc.size(), &l.plain);
    return l;
}

std::vector<std::pair<int, std::string>> scene_case(const std::string& how)
{
    std::vector<std::pair<int, std::string>> v;
    int t = 2000;
    auto add = [&](const std::string& s, int gap) {
        v.push_back({t, s});
        t += gap;
    };
    if (how == "lylatin" || how == "lytrack") {
        const char* x[] = {"OH, I WALKED DOWN THE ROAD",
                           "EVERY WINDOW HUMS A LITTLE TUNE",
                           "THE TRAIN IS LATE AGAIN TONIGHT",
                           "SLOW DOWN AND LET THE CITY SLEEP",
                           "WE KEEP THE NIGHT IN OUR POCKETS",
                           "COUNTING STEPS BY THE RIVER",
                           "HOLD ON TO THE LAST WARM HOUR",
                           "A SONG FOR THE QUIET STREETS",
                           "SEABIRDS CLEAR ABOUT HER SHELLS, EVERY WINDOW HUMS, THE TRAIN IS LATE AGAIN, WE KEEP THE "
                           "NIGHT, COUNTING STEPS BY A RIVER,",
                           "TURN THE CORNER, THERE IS THE SEA",
                           "NOTHING ELSE MOVES BUT THE TIDE",
                           "THE RADIO PLAYS ON AND ON AND ON",
                           "STILL AWAKE AT FOUR IN THE MORNING",
                           "ONE MORE TIME BEFORE THE DAWN BREAKS IN",
                           "WAIT FOR ME AT THE END OF THE PIER",
                           "SEABIRDS CLEAR ABOUT HER SHELLS",
                           "HOME AT LAST WITH THE LIGHTS LEFT ON FOR US"};
        if (how == "lytrack")
            t = 1000;
        for (int i = 0; i < 17; i++)
            add(x[i], how == "lytrack" ? 2000 : 2000 + 500 * (i % 5));
    } else if (how == "lycjk") {
        const char* x[] = {"花の道を描いて送る",
                           "雪の香りが、ひとつずつ冷える",
                           "忘れた手紙を持ちながら",
                           "NIGHT TRAIN",
                           "川沿いの道で、足音を数える",
                           "静かな通りに歌をひとつ",
                           "朝が来るまで、このままで",
                           "夢に見せる夢に見せる、夢に見せる夢に見せる、夢に見せる夢に見せる、夢に見せる夢に見せる、"
                           "夢に見せる夢に見せる、夢に見せる",
                           "海の見える角を曲がって",
                           "ラジオは、ずっと鳴っている",
                           "四時になっても眠れない",
                           "夜明けの前に、もう一度だけ",
                           "桟橋の端で、君を待っている、潮の音を聞きながら",
                           "灯りをつけたまま家に着いた"};
        for (int i = 0; i < 14; i++)
            add(x[i], 2000 + 750 * (i % 5));
    } else if (how == "ly4k") {
        std::string cjk, latin;
        while (cjk.size() + 30 <= kLrcLineMax)
            cjk += "花の道を描いて送る、";
        while (latin.size() + 22 <= kLrcLineMax)
            latin += "AND THE NIGHT GOES ON ";
        const std::string x[] = {"GO", cjk, "HOLD ON", latin, "WAIT"};
        for (int i = 0; i < 10; i++)
            add(x[i % 5], 3000);
    } else if (how == "lyfew") {
        add("ONLY THIS LINE", 4000);
        add("AND THIS ONE", 4000);
    } else if (how == "lygap") {
        for (int i = 0; i < 4; i++)
            add("BEFORE THE QUIET " + std::to_string(i + 1), 3000);
        add("", 1000);
        add("", 20000);
        for (int i = 0; i < 4; i++)
            add("AFTER THE QUIET " + std::to_string(i + 1), 3000);
    } else if (how == "lyrtl") {
        const char* x[] = {"\xD7\x9B\xD7\xA4\xD7\x95\xD7\xA8 \xD7\xA2\xD7\x9C \xD7\x94\xD7\x90\xD7\x97\xD7\x95",
                           "\xD7\x97\xD7\x9B\xD7\x94 \xD7\xA2\xD7\x93 \xD7\x94\xD7\xA2\xD7\xA8\xD7\x91",
                           "\xD8\xB5\xD9\x82\xD9\x8A\xD8\xB9 \xD8\xB9\xD9\x84\xD9\x89 Broad Dome "
                           "\xD8\xA7\xD9\x84\xD9\x85\xD8\xB1\xD8\xAC",
                           "\xD8\xB9\xD8\xA7\xD9\x85 2026 \xD9\x83\xD8\xA7\xD9\x86 "
                           "\xD9\x84\xD8\xB7\xD9\x8A\xD9\x81\xD8\xA7"};
        for (int i = 0; i < 8; i++)
            add(x[i % 4], 3000);
    }
    return v;
}

Lyrics scene_lyric(const std::string& how)
{
    std::string lrc;
    if (how == "lyplain") {
        const char* x[] = {"Morning light along the harbour wall",
                           "The ferry turns and calls",
                           "We wait beside the gate",
                           "And count the boats that pass",
                           "",
                           "A bell rings over the square",
                           "Somebody sings a line",
                           "The pigeons lift and land",
                           "And lift and land again",
                           "",
                           "Under the bridge the river slows",
                           "The lamps come on one by one",
                           "Our shadows cross the stones",
                           "And meet at the water's edge",
                           "",
                           "Late trains hum across the town",
                           "The windows slowly dim",
                           "We walk the long way round",
                           "And talk until it's light",
                           "",
                           "Morning light along the harbour",
                           "The ferry calls again",
                           "We wave and walk back home",
                           "The day begins once more"};
        for (const char* l : x)
            lrc += std::string(l) + "\n";
    } else if (how == "ly64k") {
        while (lrc.size() + 22 < kLrcCap)
            lrc += "AND THE NIGHT GOES ON ";
        lrc += "\n";
    } else {
        for (auto& [t, text] : scene_case(how)) {
            char b[32];
            snprintf(b, sizeof b, "[%02d:%02d.%02d]", t / 60000, t / 1000 % 60, t / 10 % 100);
            lrc += b + text + "\n";
        }
    }
    Lyrics l;
    l.lines = lrc_parse((const uint8_t*)lrc.data(), lrc.size(), &l.plain);
    return l;
}
#endif

void shot_model(App& app, const std::vector<std::string>& fl, int t)
{
    app.bt_model(shot_bt(fl, t), t);
    if (std::find(fl.begin(), fl.end(), "art") != fl.end() || std::find(fl.begin(), fl.end(), "artother") != fl.end())
        shot_phone_art(app);
}

struct ShotPhone {
    int fd[2] = {-1, -1};
    LinkReader rd;
    int ask = -1;
    uint8_t ask_type = 0;

    ~ShotPhone()
    {
        if (fd[1] >= 0)
            close(fd[1]);
    }
    void drain()
    {
        uint8_t b[4096];
        ssize_t n;
        while (fd[1] >= 0 && (n = recv(fd[1], b, sizeof b, MSG_DONTWAIT)) > 0)
            rd.feed(b, (size_t)n);
        LinkFrame f;
        while (rd.next(f) == 1) {
            const proto::Msg* m = link_msg(f.type);
            if (m && std::string_view(m->dir) == "dev" && std::string_view(m->mode) == "req" &&
                (f.flags & proto::flagWant) && !(f.flags & proto::flagReply)) {
                ask = f.seq;
                ask_type = f.type;
            }
        }
    }
    void send(uint8_t type, uint8_t flags, uint16_t seq, const LinkWriter& w)
    {
        std::vector<uint8_t> b = link_frame(type, flags, seq, w.data());
        for (size_t at = 0; fd[1] >= 0 && at < b.size();) {
            ssize_t n = write(fd[1], b.data() + at, b.size() - at);
            if (n <= 0)
                return;
            at += (size_t)n;
        }
    }
};

#ifndef FD_ALSA
const char* const kRevPool[] = {"夜", "空", "星", "海", "風", "雨", "花", "光", "君", "夢", "声", "色", "音", "街",
                                "道", "雪", "月", "朝", "影", "火", "心", "春", "秋", "冬", "夏", "森", "川", "鳥",
                                "愛", "涙", "白", "青", "赤", "黒", "遠", "近", "明", "暗", "時", "旅", "歌", "詩",
                                "線", "窓", "扉", "鍵", "橋", "港", "灯", "砂", "石", "雲", "波", "紙", "糸", "鐘",
                                "鏡", "城", "庭", "の", "に", "と", "が", "を", "は", "へ", "で", "も", "や", "か"};

std::string rev_text(int seed, int n)
{
    int m = (int)(sizeof kRevPool / sizeof *kRevPool);
    std::string s;
    for (int k = 0; k < n; k++)
        s += kRevPool[(seed * 7 + k * 13 + seed / 3) % m];
    return s;
}

std::shared_ptr<const Snapshot> rev_library(const std::string& flac, const std::string& base, int n,
                                            std::vector<uint32_t>& order)
{
    std::string root = base + "/root", data = base + "/data", run = base + "/run";
    std::vector<uint8_t> bytes;
    if (!mkdirs(root) || !mkdirs(data) || !mkdirs(run) || !read_file(flac, bytes, 64 << 20) ||
        !write_atomic(root + "/rev.flac", bytes.data(), bytes.size()))
        return nullptr;
    std::string cue = "TITLE \"" + rev_text(91, 4) + "\"\nPERFORMER \"" + rev_text(92, 3) + "\"\nFILE \"rev.flac\" WAVE\n";
    for (int i = 0; i < n; i++) {
        int fr = i * 3;
        char at[16];
        snprintf(at, sizeof at, "%02d:%02d:%02d", fr / 4500, fr / 75 % 60, fr % 75);
        cue += "  TRACK " + std::to_string(i + 1) + " AUDIO\n    TITLE \"" + rev_text(i, 5 + i % 3) + "\"\n    PERFORMER \"" +
               rev_text(100 + i / 4, 3) + "\"\n    INDEX 01 " + at + "\n";
    }
    if (!write_atomic(root + "/rev.cue", cue.data(), cue.size()))
        return nullptr;
    ScanStats st;
    std::shared_ptr<const Snapshot> snap = scan_library({root, data, run, false, ~0ull}, nullptr, nullptr, nullptr, st);
    for (uint32_t i = 0; snap && i < snap->tracks(); i++)
        order.push_back(i);
    if (snap)
        std::sort(order.begin(), order.end(),
                  [&](uint32_t a, uint32_t b) { return snap->track(a).begin_ms < snap->track(b).begin_ms; });
    return snap;
}

struct ShotScratch {
    std::string dir;
    explicit ShotScratch(const char* name)
    {
        const char* tmp = getenv("TMPDIR");
        dir = std::string(tmp && *tmp ? tmp : "/tmp") + "/funeos-" + name + "-" + std::to_string(getpid());
    }
    ~ShotScratch()
    {
        if (system(("rm -rf '" + dir + "'").c_str()) != 0)
            fprintf(stderr, "funeos: %s not removed\n", dir.c_str());
    }
};

int run_ffrev(Fonts& fonts, const std::string& out, const std::vector<std::string>& f)
{
    std::string cs = f.size() > 1 ? f[1] : "", home = f.size() > 2 ? f[2] : "fh2";
    auto has = [&](const char* w) { return std::find(f.begin(), f.end(), w) != f.end(); };
    bool worker = home != "today";
    int key_us = home == "fh1" ? 3500 : 1170, face_us = home == "fh2" ? 8800 : 62000;
    int inline_us = home == "fh2" ? 1170 : 12500;
    if (cs != "track" && cs != "toastup" && cs != "pulldown" && cs != "open" && cs != "fling") {
        fprintf(stderr, "funeos: FUNEOS_SHOT_SCREEN ffrev:track|toastup|pulldown|open|fling:today|fh1|fh2[:nohold], "
                        "FUNEOS_SHOT the frames dir\n");
        return 2;
    }
    ShotScratch scratch("ffrev");
    std::string base = scratch.dir;
    std::vector<uint32_t> order;
    std::shared_ptr<const Snapshot> snap = rev_library(paths().root + "/flac/cjk.flac", base, 40, order);
    Presenter p;
    if (!snap || order.size() < 8 || !mkdirs(out) || !p.open(present_spec("warp+kick"), false)) {
        fprintf(stderr, "funeos: ffrev library or frames dir %s not ready\n", out.c_str());
        return 1;
    }
    PrefStore prefs;
    prefs.attach(nullptr, base + "/data");
    Prefs pr = prefs.get();
    pr.screen_off_s = 0;
    pr.saver_mode = SaverMode::Off;
    pr.background = Background::Gray;
    pr.accent_off = false;
    prefs.set(pr, 0);
    TileCache tiles;
    App app(fonts, tiles);
    Player player(nullptr, (uint32_t)kShotWall);
    player.attach(nullptr, base + "/data", base + "/root");
    player.set_library(snap);
    app.set_player(&player);
    app.set_prefs(&prefs);
    app.set_clock([] { return kShotWall; }, [](int64_t) { return true; });
    app.set_holds(!has("nohold"));
    if (worker) {
        fonts.set_gate([key_us, face_us](uint64_t k) {
            int us = k == 0 ? face_us : k >= Fonts::kCopyItem ? 0 : key_us;
            if (us > 0)
                usleep((useconds_t)us);
        });
        if (!fonts.start_worker()) {
            fprintf(stderr, "funeos: ffrev: no font worker\n");
            return 1;
        }
    }
    app.start(0);
    app.set_library(snap);
    app.set_artist_list(album_artist_list(snap));
    std::vector<std::pair<int, std::function<void(int)>>> acts;
    auto row_y = [&](int row) {
        const ListView& p = app.hub().pane();
        return (fx)((pos64)p.top() + p.row_top(row) + p.row_h(row) / 2);
    };
    bool nosong = false;
    auto song_y = [&] {
        const SectionModel* m = app.hub().model();
        for (int row = 2; m && row < std::min(m->count(), 6); row++) {
            Kind k;
            uint32_t i;
            if (m->item(row, 0, k, i) && k == Kind::Song)
                return row_y(row);
        }
        nosong = true;
        return row_y(0);
    };
    auto hub = [&] {
        acts.push_back({1000, [&](int t) { app.select(t); }});
        acts.push_back({2400, [&](int) { app.hub().set_pivot(kSongPivot); }});
    };
    int from = 0, to = 0;
    if (cs != "open" && cs != "fling")
        acts.push_back({200, [&](int) { player.play(order, 0, PlayIntent::InOrder); }});
    if (cs == "track") {
        acts.push_back({5000, [&](int) { player.play_at(6); }});
        from = 4900, to = 6500;
    } else if (cs == "toastup") {
        acts.push_back({5000, [&](int) { player.play_at(4); }});
        acts.push_back({6000, [&](int) { player.play_at(7); }});
        from = 5900, to = 7500;
    } else if (cs == "pulldown") {
        acts.push_back({4500, [&](int t) { app.open_pulldown(t); }});
        acts.push_back({5000, [&](int) { player.play_at(6); }});
        acts.push_back({5300, [&](int) { player.play_at(10); }});
        from = 4900, to = 6600;
    } else if (cs == "open") {
        hub();
        auto touch = [&](Ev e) {
            return [&, e](int t) {
                fx y = song_y();
                if (!nosong)
                    app.event({e, t, tok::hubEdge + fx_int(20), y}, t);
            };
        };
        acts.push_back({4000, touch(Ev::TouchDown)});
        acts.push_back({4100, touch(Ev::TouchUp)});
        from = 3900, to = 5600;
    } else {
        hub();
        for (int i = 0; i <= 5; i++) {
            Ev k = i == 0 ? Ev::TouchDown : i == 5 ? Ev::TouchUp : Ev::TouchMove;
            fx y = fx_int(280 - 44 * i);
            acts.push_back({4000 + i * kStep, [&app, k, y](int t) { app.event({k, t, fx_int(120), y}, t); }});
        }
        from = 3900, to = 6000;
    }
    std::stable_sort(acts.begin(), acts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    size_t next = 0;
    int idx = 0;
    std::string last;
    uint32_t inl = fonts.fallback_rasters();
    bool faces = fonts.faces_ready();
    int64_t t0 = now_ns() / 1000000;
    for (int64_t t = 0; t <= to;) {
        int64_t real = now_ns() / 1000000 - t0;
        if (real < t)
            usleep((useconds_t)((t - real) * 1000));
        app.drain(t);
        while (next < acts.size() && t >= acts[next].first) {
            acts[next].second((int)t);
            next++;
        }
        if (nosong) {
            fprintf(stderr, "funeos: ffrev %s: no song row in hub rows 2 to 5\n", cs.c_str());
            return 1;
        }
        if (fonts.pump())
            app.fonts_ready();
        if (tiles.pump())
            app.art_ready();
        app.fonts_ui(t);
        app.tick(t);
        if (app.animating() && !app.frame_held(t)) {
            app.frame(t, p);
            p.flip();
        }
        uint32_t n = fonts.fallback_rasters() - inl;
        inl += n;
        int64_t stall = (int64_t)n * inline_us / 1000;
        if (!worker && !faces && fonts.faces_ready())
            stall += face_us / 1000;
        faces = fonts.faces_ready();
        int64_t step = std::max<int64_t>(kStep, stall);
        for (; from + idx * 1000 / 30 < t + step && from + idx * 1000 / 30 <= to; idx++) {
            int64_t at = from + idx * 1000 / 30;
            if (at < t)
                continue;
            char name[32];
            snprintf(name, sizeof name, "/f%04d.png", idx);
            std::vector<uint8_t> held;
            bool ok = at < t + stall && !last.empty()
                          ? read_file(last, held, 64 << 20) && write_atomic(out + name, held.data(), held.size())
                          : (p.flush(), write_png(out + name, p.screen()));
            if (!ok) {
                fprintf(stderr, "funeos: cannot write %s%s\n", out.c_str(), name);
                return 1;
            }
            if (at >= t + stall)
                last = out + name;
        }
        t += step;
    }
    printf("funeos: ffrev %s %s%s: %d frames, %u inline fallback rasters -> %s\n", cs.c_str(), home.c_str(),
           has("nohold") ? " nohold" : "", idx, inl, out.c_str());
    return 0;
}

std::string mvclip_song(bool latin, const std::string& form, int64_t& len)
{
    const char* const kana[] = {"窓辺に置いた青い瓶", "午後の光がこぼれていく", "古い地図を指でなぞる",
                                "知らない町の名前", "坂の上から海が見えた", "風見の鳥が回っている",
                                "ノートの隅に描いた星", "鐘の音が遠くで響く", "雨上がりの石畳",
                                "傘をたたんで歩き出す", "水たまりに映る雲", "小さな橋を渡ったら",
                                "灯りがひとつまたひとつ", "名前を呼ぶ声がした", "振り返れば夕焼け",
                                "影がふたつ伸びていく", "空の向こうへ", "手を伸ばして", "光の粒を集めて",
                                "君の歌になる", "夜が明けるまで", "ここで待っている", "時計の針が止まっても",
                                "胸の奥で鳴り続ける", "言葉にならない思いを", "そっと風に預けた"};
    const char* const word[] = {"Copper kettle on the sill", "Afternoon spills down the stairs",
                                "Tracing towns on folded maps", "Names I never learned to say",
                                "From the hill the water shows", "Weather vanes are turning round",
                                "Stars drawn in a notebook corner", "Bells that ring across the bay",
                                "Cobbles drying after rain", "Folding up the old umbrella",
                                "Clouds asleep in every puddle", "Over one more narrow bridge",
                                "Lanterns waking one by one", "Someone called my name out loud",
                                "Turning back to amber skies", "Two long shadows on the road",
                                "Over the edge of the sky", "Reach a little higher", "Gather every grain of light",
                                "It turns into your song", "Until the morning breaks", "I will be waiting here",
                                "Even if the clock stands still", "Something keeps on ringing",
                                "All the words I could not find", "I gave them to the wind"};
    const char* const roma[] = {"madobe ni oita aoi bin", "gogo no hikari ga koborete iku",
                                "furui chizu wo yubi de nazoru", "shiranai machi no namae",
                                "saka no ue kara umi ga mieta", "kazami no tori ga mawatte iru",
                                "nooto no sumi ni egaita hoshi", "kane no oto ga tooku de hibiku",
                                "ameagari no ishidatami", "kasa wo tatande arukidasu", "mizutamari ni utsuru kumo",
                                "chiisana hashi wo watattara", "akari ga hitotsu mata hitotsu",
                                "namae wo yobu koe ga shita", "furikaereba yuuyake", "kage ga futatsu nobite iku",
                                "sora no mukou e", "te wo nobashite", "hikari no tsubu wo atsumete",
                                "kimi no uta ni naru", "yoru ga akeru made", "koko de matte iru",
                                "tokei no hari ga tomatte mo", "mune no oku de naritsuzukeru",
                                "kotoba ni naranai omoi wo", "sotto kaze ni azuketa"};
    const std::string forms[] = {"plain", "sub", "long", "ruby", "longsub", "longtag", "blank", "dense", "burst",
                                 "sparse"};
    if (std::find(std::begin(forms), std::end(forms), form) == std::end(forms))
        return {};
    const int64_t step = form == "dense" ? 1500 : form == "sparse" ? 7000 : 3500;
    const bool joined = form == "long" || form == "ruby";
    auto text = [&](int k, bool other) {
        bool lat = latin != other;
        const char* const* set = lat ? word : kana;
        std::string t = set[k];
        for (int j = 1; joined && j <= (lat ? 2 : 3); j++)
            t += std::string(lat ? ", " : "、") + set[(k + 6 * j + 1) % 26];
        return t;
    };
    std::string lrc;
    auto tag = [](int64_t at, char open, char close) {
        char t[32];
        snprintf(t, sizeof t, "%c%02lld:%02lld.%02lld%c", open, (long long)(at / 60000), (long long)(at / 1000 % 60),
                 (long long)(at / 10 % 100), close);
        return std::string(t);
    };
    auto stamp = [&](int64_t at, const std::string& t) { lrc += tag(at, '[', ']') + t + "\n"; };
    int64_t at = 17000;
    auto spoken = [&](int k, int64_t next) {
        std::string r = roma[k], t;
        for (int j = 1; j <= 3; j++)
            r += std::string(", ") + roma[(k + 6 * j + 1) % 26];
        int64_t n = std::count(r.begin(), r.end(), ' ') + 1, w = 0;
        for (size_t a = 0; a <= r.size(); w++) {
            size_t b = std::min(r.find(' ', a), r.size());
            t += tag(at + next * w / n, '<', '>') + r.substr(a, b - a) + (b < r.size() ? " " : "");
            a = b + 1;
        }
        return t;
    };
    auto letters = [](const std::string& s) {
        return std::count_if(s.begin(), s.end(), [](char c) { return ((unsigned char)c & 0xC0) != 0x80; });
    };
    auto told = [&](int k) {
        bool lat = !latin;
        std::string t = text(k, true);
        for (int j = 1; letters(t) <= 45; j++)
            t += std::string(lat ? ", " : "、") + (lat ? word : kana)[(k + 6 * j + 1) % 26];
        return t;
    };
    auto sing = [&](int k, int64_t next) {
        stamp(at, text(k, false));
        if (form == "sub")
            stamp(at, text(k, true));
        if (form == "ruby" && !latin)
            lrc += "[ro:]" + spoken(k, next) + "\n";
        if (form == "longsub")
            lrc += "[tr:]" + told(k) + "\n";
        if (form == "blank")
            stamp(at + next / 2, "");
        at += next;
    };
    auto verse = [&](int first, bool runs, bool tail) {
        for (int i = 0; i < 8; i++)
            sing(first + i, runs && i >= 2 && i < 4 ? 900 : tail && i >= 5 ? 800 : step);
    };
    auto chorus = [&]() {
        for (int i = 0; i < 6; i++)
            sing(16 + i, step);
    };
    bool burst = form == "burst";
    verse(0, burst, false);
    chorus();
    verse(8, false, burst);
    chorus();
    at += 20000;
    for (int i = 0; i < 4; i++)
        sing(22 + i, !burst ? step : i < 2 ? 600 : 6000);
    chorus();
    len = at + 20000;
    return lrc;
}

bool mvclip_cover(const std::string& kind, const std::string& dir, std::vector<uint8_t>& jpg)
{
    const int side = 600, cell = side / 8, lo = 2 * cell + cell / 5, hi = 3 * cell - cell / 5;
    Buffer b(side, side);
    Surface s = b.surface();
    for (int y = 0; y < side; y++)
        for (int x = 0; x < side; x++) {
            bool patch = kind == "peak" && x >= lo && x < hi && y >= lo && y < hi;
            s.at(x, y) = LiveF::pack(!patch ? 0x7A7A7Au : (x / 6 + y / 6) % 2 ? 0xFFFFFFu : 0u);
        }
    std::string png = dir + "/cover.png";
    if (!write_png(png, s))
        return false;
    int fd = ::open(png.c_str(), O_RDONLY | O_CLOEXEC);
    Arena a;
    std::string why;
    bool ok = fd >= 0 && a.init(kArtArena) &&
              encode_cover(fd, side, side, kArtGetQuality, a, jpg, nullptr, &why) == CoverCode::Ok;
    if (fd >= 0)
        ::close(fd);
    if (!ok)
        fprintf(stderr, "funeos: mvclip %s cover: %s\n", kind.c_str(), why.c_str());
    return ok;
}

int run_mvclip(Fonts& fonts, const std::string& out, const std::vector<std::string>& f)
{
    constexpr int64_t kShowMs = 2000;
    int secs = f.size() > 1 ? atoi(f[1].c_str()) : 40;
    size_t n = 2;
    bool latin = f.size() > n && f[n] == "latin";
    n += latin;
    bool text = f.size() > n && f[n] == "text";
    n += text;
    MvStyle style = MvStyle::Classic;
    if (f.size() > n && mv_style_of(f[n], style))
        n++;
    std::string form, look, lrc_at;
    if (f.size() > n + 1 && f[n] == "song") {
        form = f[n + 1];
        n += 2;
        if (form == "lrc" && f.size() > n)
            lrc_at = f[n++];
        if (f.size() > n && (f[n] == "flat" || f[n] == "peak"))
            look = f[n++];
    }
    int64_t len = 0;
    std::string song;
    if (form == "lrc") {
        std::vector<uint8_t> text;
        if (!lrc_at.empty() && read_file(lrc_at, text, 1 << 20))
            song.assign(text.begin(), text.end());
        len = (int64_t)secs * 1000;
    } else if (!form.empty()) {
        song = mvclip_song(latin, form, len);
    }
    bool bad = (!form.empty() && song.empty()) || secs <= 0;
    int64_t touch = -1, key = -1, vol = -1, back = -1, start = -1;
    auto stamp = [&bad](const std::string& s, const char* name, int64_t& v) {
        size_t m = strlen(name);
        if (s.compare(0, m, name) != 0 || s.size() == m || s.find_first_not_of("0123456789", m) != std::string::npos)
            return false;
        errno = 0;
        long long x = strtoll(s.c_str() + m, nullptr, 10);
        bad = bad || v >= 0 || errno == ERANGE;
        v = x;
        return true;
    };
    std::string pic;
    for (; n < f.size(); n++)
        if (f[n].compare(0, 6, "cover=") == 0 && pic.empty() && f[n].size() > 6 && f[n].find('/') == std::string::npos)
            pic = f[n].substr(6);
        else if (!stamp(f[n], "touch=", touch) && !stamp(f[n], "key=", key) && !stamp(f[n], "vol", vol) &&
                 !stamp(f[n], "back=", back) && !stamp(f[n], "from=", start))
            bad = true;
    bad = bad || (!pic.empty() && !look.empty());
    len += std::max<int64_t>(0, start);
    int64_t to = (int64_t)secs * 1000, end = to;
    bad = bad || touch > to || key > to || back > to;
    if (!bad && touch >= 0)
        end = touch + 50 + (tok::motion_npWake >> kFxBits);
    if (!bad && key >= 0)
        end = key + 50 + (tok::motion_npWake >> kFxBits);
    if (!bad && back >= 0)
        end = back + (tok::motion_npWake >> kFxBits);
    if (bad || (touch >= 0) + (key >= 0) + (back >= 0) > 1 || end > to) {
        std::string styles;
        for (int i = 0; i < (int)MvStyle::Count; i++)
            styles += std::string(!i ? "" : i + 1 < (int)MvStyle::Count ? ", " : " or ") + mv_style_word((MvStyle)i);
        fprintf(stderr,
                "funeos: FUNEOS_SHOT_SCREEN mvclip[:SECONDS[:latin][:text][:STYLE][:song:FORM[:flat|:peak]]"
                "[:cover=FILE][:from=MS][:touch=MS|:key=MS|:back=MS][:volMS]], text the lyrics view in place of STATIC "
                "MV at 60 frames a second, from the song's position at the start, STYLE %s, FORM plain, sub, long, "
                "ruby, longsub, "
                "longtag, blank, dense, burst, sparse or lrc:PATH (a timed LRC file played for SECONDS), "
                "FILE a picture in FUNEOS_SHOT_PICTURES as the folder art in place of flat or peak, MS with its wake "
                "inside SECONDS, FUNEOS_SHOT the frames dir\n",
                styles.c_str());
        return 2;
    }
    if ((touch >= 0 && touch < kShowMs) || (key >= 0 && key < kShowMs) || (back >= 0 && back < kShowMs)) {
        fprintf(stderr, "funeos: FUNEOS_SHOT_SCREEN mvclip touch=MS, key=MS or back=MS from 2000, once lyrics mode "
                        "shows STATIC MV\n");
        return 2;
    }
    ShotScratch scratch("mvclip");
    std::string root = scratch.dir + "/root", data = scratch.dir + "/data", run = scratch.dir + "/run",
                arts = scratch.dir + "/art", cover = env("FUNEOS_SHOT_PICTURES", "") + "/../render/base.jpg",
                art_name = "cover.jpg";
    if (!pic.empty()) {
        size_t dot = pic.rfind('.');
        cover = env("FUNEOS_SHOT_PICTURES", "") + "/" + pic;
        art_name = "front" + (dot == std::string::npos ? std::string() : pic.substr(dot));
    }
    const std::string kana_cue = "TITLE \"海辺の手紙\"\nPERFORMER \"灯台\"\nFILE \"mv.flac\" WAVE\n  TRACK 01 AUDIO\n"
                                 "    TITLE \"夜明けの駅\"\n    PERFORMER \"灯台\"\n    INDEX 01 00:00:00\n";
    const std::string latin_cue = "TITLE \"Harbour Letters\"\nPERFORMER \"Lantern Hill\"\nFILE \"mv.flac\" WAVE\n"
                                  "  TRACK 01 AUDIO\n    TITLE \"Morning Platform\"\n    PERFORMER \"Lantern Hill\"\n"
                                  "    INDEX 01 00:00:00\n";
    const std::string tag_cue = "TITLE \"Harbour Letters\"\nPERFORMER \"Lantern Hill and the Copper Kettle Choir\"\n"
                                "FILE \"mv.flac\" WAVE\n  TRACK 01 AUDIO\n"
                                "    TITLE \"Morning Platforms Where the Harbour Lanterns Wait for a Tide\"\n"
                                "    PERFORMER \"Lantern Hill and the Copper Kettle Choir\"\n    INDEX 01 00:00:00\n";
    const std::string latin_lrc = "[00:04.00]Wild\n"
                                  "[00:06.80]Her salt flora\n"
                                  "[00:09.60]Lost spray sailboat up her lull egos gray eon by eon\n"
                                  "[00:12.40]I knot ruby tinsel\n"
                                  "[00:15.00]Do\n"
                                  "[00:17.00]Magical surface gardens\n"
                                  "[00:19.00]Do\n"
                                  "[00:21.00]Magical surface gardens\n"
                                  "[00:31.00]Kerosine dream\n";
    const std::string kana_lrc = "[00:04.00]夜明け前の駅で\n"
                                 "[00:06.80]白い息をひとつ数えた\n"
                                 "[00:09.60]遠くで汽笛が呼んでいる\n"
                                 "[00:12.40]まだ名前のない朝へ\n"
                                 "[00:15.00]風が止んだら\n"
                                 "[00:15.00]When the wind falls still\n"
                                 "[00:17.00]星の上へ渡ろう\n"
                                 "[00:19.00]ふたりの影を連れて\n"
                                 "[00:27.20]線路沿いの坂道を君と歩いた日の、ちいさな約束を今もまだ覚えている\n"
                                 "[00:29.80]星の上へ渡ろう\n"
                                 "[00:31.60]ふたりの影を連れて\n";
    const std::string &cue = form == "longtag" ? tag_cue : latin ? latin_cue : kana_cue,
                      &lrc = !song.empty() ? song : latin ? latin_lrc : kana_lrc;
    std::vector<uint8_t> flac, jpg;
    bool built = mkdirs(root) && mkdirs(data) && mkdirs(run) && mkdirs(arts) &&
                 read_file(paths().root + "/flac/cjk.flac", flac, 64 << 20) &&
                 (look.empty() ? read_file(cover, jpg, 64 << 20) : mvclip_cover(look, scratch.dir, jpg)) &&
                 write_atomic(root + "/mv.flac", flac.data(), flac.size()) &&
                 write_atomic(root + "/" + art_name, jpg.data(), jpg.size()) &&
                 write_atomic(root + "/mv.cue", cue.data(), cue.size());
    ScanStats st;
    std::shared_ptr<const Snapshot> snap =
        built ? scan_library({root, data, run, false, ~0ull}, nullptr, nullptr, nullptr, st) : nullptr;
    bool art_on = snap && snap->tracks() == 1 &&
                  (snap->track(0).art_kind ||
                   (snap->track(0).album < snap->albums() && snap->album(snap->track(0).album).art_kind));
    Presenter p;
    if (!art_on || !mkdirs(out) || !p.open(present_spec("warp+kick"), false)) {
        fprintf(stderr, "funeos: mvclip library with the cover %s or frames dir %s not ready\n", cover.c_str(),
                out.c_str());
        return 1;
    }
    PrefStore prefs;
    prefs.attach(nullptr, data);
    Prefs pr = prefs.get();
    pr.screen_off_s = 0;
    pr.saver_mode = SaverMode::Off;
    pr.background = Background::Gray;
    pr.accent_off = false;
    pr.lyrics_style = text ? LyricsStyle::Text : LyricsStyle::MV;
    pr.mv_style = style;
    pr.mv_random = false;
    pr.lyrics_mode = true;
    prefs.set(pr, 0);
    ArtService art;
    art.set_artists(board::kBackdropW, board::kBackdropH, (uint32_t)(proto::maxPayload - proto::imgDataReserve),
                    (uint32_t)proto::imgMaxBytes);
    if (!art.start_sync(arts, data)) {
        fprintf(stderr, "funeos: mvclip art service on %s not started\n", arts.c_str());
        return 1;
    }
    art.set_card(root);
    TileCache tiles;
    tiles.set_service(&art, root);
    App app(fonts, tiles);
    app.set_backdrops(&art);
    int64_t t = 0;
    Player player(nullptr, (uint32_t)kShotWall);
    player.attach(nullptr, data, root);
    player.set_library(snap);
    player.shot_clock([&t] { return t; }, {song.empty() ? to + 1000 : len});
    app.set_player(&player);
    app.set_prefs(&prefs);
    app.set_clock([] { return kShotWall; }, [](int64_t) { return true; });
    app.start(0);
    app.set_library(snap);
    app.set_artist_list(album_artist_list(snap));
    Lyrics l;
    l.lines = lrc_parse((const uint8_t*)lrc.data(), lrc.size(), &l.plain);
    int64_t from = -1, k0 = -1, press = -1;
    int idx = 0, quads = 0;
    int64_t quads_at = 0;
    uint64_t first = 0;
    bool moved = false, ground = false, down = false, up = false, lifted = false, backed = false;
    fx cx = fx_int(kPortraitW / 2), cy = fx_int(kPortraitH / 2);
    for (int64_t k = 0; from < 0 || t <= from + end; t = ++k * 1000 / 60) {
        app.drain(t);
        if (from < 0 && t >= 1000) {
            from = t;
            k0 = k;
            player.play(std::vector<uint32_t>{0}, 0, PlayIntent::InOrder);
            app.shot_lyrics_load(l);
            if (start > 0)
                player.seek_ms(start);
            app.open_now_playing(t);
        }
        if (vol >= 0 && from >= 0 && t >= from + vol) {
            app.event({Ev::VolUp, t}, t);
            vol = -1;
        }
        if (!text && from >= 0 && t == from + kShowMs && !app.saver().mv()) {
            fprintf(stderr, "funeos: mvclip: lyrics mode did not show STATIC MV\n");
            return 1;
        }
        if (from >= 0 && touch >= 0 && !down && t - from >= touch) {
            app.event({Ev::TouchDown, t, cx, cy}, t);
            down = true;
        }
        if (down && !up && t - from >= touch + 50) {
            app.event({Ev::TouchUp, t, cx, cy}, t);
            up = true;
        }
        if (from >= 0 && key >= 0 && press < 0 && t - from >= key) {
            press = t - (tok::input_knobHoldMs >> kFxBits);
            app.event({Ev::PowerHoldShort, t, 0, 0, Src::Board, false, -1, false, press}, t);
        }
        if (press >= 0 && !lifted && t - from >= key + 50) {
            app.event({Ev::PowerHoldShortEnd, t, 0, 0, Src::Board, false, -1, false, press}, t);
            lifted = true;
        }
        if (from >= 0 && back >= 0 && !backed && t - from >= back) {
            app.event({Ev::PowerDouble, t}, t);
            backed = true;
        }
        if (fonts.pump())
            app.fonts_ready();
        if (tiles.pump())
            app.art_ready();
        app.fonts_ui(t);
        app.tick(t);
        if (app.animating() && !app.frame_held(t)) {
            app.frame(t, p);
            p.flip();
        }
        ground = ground || text || (from >= 0 && app.saver().mv() && app.saver().mv_ground_image());
        if (int q = app.shot_now_playing().lyric_quads(); text && from >= 0 && q > quads) {
            quads = q;
            quads_at = player.position_ms();
        }
        for (; k0 >= 0 && (text ? 1 : 2) * idx <= k - k0 && idx * 1000 / (text ? 60 : 30) <= end; idx++) {
            char name[32];
            snprintf(name, sizeof name, "/f%04d.png", idx);
            p.flush();
            auto s = p.screen();
            uint64_t h = 1469598103934665603ull;
            for (int y = 0; y < s.h; y++)
                for (int x = 0; x < s.w; x++)
                    h = (h ^ (uint32_t)s.at(x, y)) * 1099511628211ull;
            first = idx ? first : h;
            moved = moved || h != first;
            if (!write_png(out + name, s)) {
                fprintf(stderr, "funeos: cannot write %s%s\n", out.c_str(), name);
                return 1;
            }
        }
    }
    if (!ground || !moved) {
        fprintf(stderr, "funeos: mvclip %d s: %s\n", secs,
                !ground ? "the saver laid no mv ground" : "every frame is the same");
        return 1;
    }
    if (text)
        printf("funeos: mvclip text: most lyric quads %d at %lld ms\n", quads, (long long)quads_at);
    if (const Saver::MvPlan* pl = app.saver().mv_planned()) {
        const Saver::MvWalk& wk = app.saver().mv_walked();
        const std::vector<Saver::MvTake>& shots = app.saver().mv_live_takes();
        const char* const kinds[] = {"intro", "white", "entry", "half", "gap", "outro", "floor", "face"};
        printf("funeos: mvclip plan %zu lines, %zu sections, end %lld ms, landed %lld ms, %zu subjects, %d found\n",
               pl->lines.size(), pl->sections.size(), (long long)pl->end, (long long)wk.landed, wk.subjects.size(),
               wk.found);
        const char* const roles[] = {"intro", "verse", "pre", "preend", "post", "chorus", "tail", "bridge", "lastverse",
                                     "gapend", "outro", "none"};
        static_assert(std::size(roles) == (size_t)MvRole::Count + 1, "every mv role has its name");
        for (const Saver::MvLine& line : pl->lines)
            if (!line.blank)
                printf("funeos: mvclip line %lld %s run %d span %d\n", (long long)line.ms, roles[(int)line.role],
                       line.run, line.span);
        for (const auto& [k, ev] : Saver::mv_events(*pl))
            printf("funeos: mvclip event %c %lld\n", k, (long long)ev);
        for (const Saver::MvTake& s : shots) {
            double lo = 1e9, hi = 0, turn = 0;
            for (int64_t u = s.at; u < s.end; u += 50) {
                Saver::MvPose ps = Saver::mv_pose(*pl, shots, u);
                lo = std::min(lo, ps.scale / 65536.0);
                hi = std::max(hi, ps.scale / 65536.0);
                turn = std::max(turn, std::abs(ps.roll / 65536.0));
            }
            double c = std::cos(turn * M_PI / 180), n = std::sin(turn * M_PI / 180),
                   cover = std::max(kPortraitW * c + kPortraitH * n, kPortraitW * n + kPortraitH * c) / Saver::mv_h();
            printf("funeos: mvclip shot %lld %lld %s chorus %d move %d dir %d sign %d stop %.1f %.1f scale %.4f"
                   " fell %d card %lld least %lld row %d cam %d zoom %.2f drift %.2f %.2f range %.4f %.4f"
                   " roll %.2f fill %.4f tilt %.2f %.2f from %.4f exit %.4f %.2f\n",
                   (long long)s.at, (long long)s.end, kinds[(int)s.kind], (int)s.chorus, s.move, s.dir, s.sign, s.sx,
                   s.sy, Saver::mv_pose(*pl, shots, s.at).scale / 65536.0, (int)s.fell, (long long)s.card,
                   (long long)s.least, s.row == kMvNone ? -1 : (int)s.row, s.mv == kMvNone ? -1 : (int)s.mv,
                   (std::exp(s.go.rate * 1000) - 1) * 100, -s.go.vx * 1000 / kPortraitW * 100,
                   -s.go.vy * 1000 / kPortraitH * 100, lo, hi, turn, cover, -s.go.tx / kPortraitW * 100,
                   -s.go.ty / kPortraitH * 100, s.go.from, s.go.oz, -s.go.oy / kPortraitH * 100);
        }
        printf("funeos: mvclip %zu shots in %lld ms, %.1f a minute\n", shots.size(), (long long)pl->end,
               (double)shots.size() * 60000 / (double)std::max<int64_t>(1, pl->end));
    }
    printf("funeos: mvclip ops %s peak %d least room %d drops %u fx drops %u\n", mv_style_word(style),
           app.saver().mv_ops_peak(), app.saver().mv_ops_least(), app.saver().mv_drops(), app.saver().mv_fx_drops());
    printf("funeos: mvclip %d s: %d frames -> %s\n", secs, idx, out.c_str());
    RasterUse ru = raster_take();
    log_info("funeos: raster peak mvclip %s: %u B, touch %zu B, range %zu B, tails %u\n", mv_style_word(style), ru.peak,
             board::kRasterTouch, board::kRasterRange, ru.tails);
    return 0;
}

#ifdef FD_READER
constexpr int kShotReadMs = 20000;
constexpr long kShotReadRoomKb = 1L << 20;
ReadBase* shot_read = nullptr;

int run_read_shot(Fonts& fonts, const std::string& path, const std::vector<std::string>& f)
{
    std::string form = f.size() > 2 ? f[2] : "", src = env("FUNEOS_SHOT_PICTURES", "") + "/../read/" + form + ".txt";
    std::vector<uint8_t> raw;
    std::vector<std::string> rows;
    if ((form == "vertical" || form == "horizontal" || form == "ruby") && read_file(src, raw, 1u << 16))
        rows = split(std::string(raw.begin(), raw.end()), '\n');
    if (rows.size() < 3 || rows[1].empty()) {
        fprintf(stderr, "funeos: FUNEOS_SHOT_SCREEN read:MS:vertical|horizontal|ruby, no fixture %s\n", src.c_str());
        return 2;
    }
    BlobStyle style;
    style.mode = (uint8_t)(rows[0] == "vertical" ? ReadMode::Vertical : ReadMode::Horizontal);
    ItemRuns runs;
    runs.style = &style;
    runs.styles = 1;
    int margin = std_px(tok::readMargin);
    FlowLook look;
    look.w = kPortraitW - 2 * margin;
    look.h = kPortraitH - 2 * margin;
    look.body = std_text_px(tok::readBody);
    look.vertical = flow_vertical(runs, ReadMode::Unset);
    std::vector<std::string> fill;
    for (const char *p = rows[1].data(), *e = p + rows[1].size(); p < e;) {
        const char* c = p;
        utf8_next(p, e);
        fill.emplace_back(c, p);
    }
    TextStyle body{Weight::Regular, look.body, 0, Case::Mixed, false, true};
    int64_t em = look.vertical ? (int64_t)look.body * 64 : fonts.run(body, fill[0], Dir::Ltr).width64;
    size_t room = em > 0 ? (size_t)((int64_t)(look.vertical ? look.h : look.w) * 64 / em) : 0, at = 0;
    std::string text, pool;
    std::vector<BlobSpan> spans;
    std::vector<BlobBlock> blocks;
    std::vector<BlobRuby> rubies;
    for (size_t i = 2; i < rows.size(); i++) {
        const std::string& row = rows[i];
        uint32_t start = (uint32_t)text.size();
        for (size_t k = 0; k < row.size();) {
            size_t bar = row[k] == '{' ? row.find('|', k) : std::string::npos;
            size_t end = bar == std::string::npos ? bar : row.find('}', bar);
            if (row[k] == '^') {
                for (size_t j = 1; j < room; j++)
                    text += fill[at++ % fill.size()];
                k++;
            } else if (end != std::string::npos) {
                BlobRuby y;
                y.base = (uint32_t)text.size();
                text += row.substr(k + 1, bar - k - 1);
                y.base_end = (uint32_t)text.size();
                y.ruby = (uint32_t)pool.size();
                pool += row.substr(bar + 1, end - bar - 1);
                y.ruby_end = (uint32_t)pool.size();
                if (y.base_end > y.base && y.ruby_end > y.ruby)
                    rubies.push_back(y);
                k = end + 1;
            } else {
                text += row[k++];
            }
        }
        if (text.size() == start)
            continue;
        blocks.push_back({start, (uint32_t)i, 0, (uint8_t)ReadBlock::Para, 0, {}});
        spans.push_back({start, (uint32_t)text.size(), 0, (uint32_t)i});
    }
    for (BlobRuby& y : rubies) {
        y.ruby += (uint32_t)text.size();
        y.ruby_end += (uint32_t)text.size();
    }
    std::string all = text + pool;
    runs.text = runs.pool = all.data();
    runs.span = spans.data();
    runs.block = blocks.data();
    runs.ruby = rubies.data();
    runs.text_n = (uint32_t)text.size();
    runs.pool_n = (uint32_t)all.size();
    runs.spans = (uint32_t)spans.size();
    runs.blocks = (uint32_t)blocks.size();
    runs.rubies = (uint32_t)rubies.size();
    Arena arena;
    ReadVec<FlowPage> pages;
    Flow flow(fonts);
    if (!arena.init((size_t)board::kReadArenaKb << 10) || !flow.begin(runs, look, arena, pages, nullptr)) {
        fprintf(stderr, "funeos: read %s: no reader arena\n", form.c_str());
        return 1;
    }
    FlowStep st = flow.paginate();
    while (st == FlowStep::More)
        st = flow.paginate();
    if (st != FlowStep::Done || !flow.pages()) {
        fprintf(stderr, "funeos: read %s: no page, %s\n", form.c_str(), read_part_name(flow.part()));
        return 1;
    }
    FlowLaid laid;
    if (!flow_laid(arena, laid)) {
        fprintf(stderr, "funeos: read %s: no laid page buffer\n", form.c_str());
        return 1;
    }
    FlowStep ls = flow.lay(0, laid);
    while (ls == FlowStep::More)
        ls = flow.lay(0, laid);
    if (ls != FlowStep::Done) {
        fprintf(stderr, "funeos: read %s: page 1 not laid, %s\n", form.c_str(), read_part_name(flow.part()));
        return 1;
    }
    Buffer page;
    Canvas c(page.surface());
    const Palette& pal = palette(Scheme::Black);
    c.fill(kScreen, pal.bg);
    flow.paint(c, laid, margin, margin, pal.ink);
    if (!write_png(path, page.surface())) {
        fprintf(stderr, "funeos: cannot write %s\n", path.c_str());
        return 1;
    }
    printf("funeos: read %s: %u pages, %s page order, %u glyphs on the first -> %s\n", form.c_str(), flow.pages(),
           flow_rtl(ReadDir::Default, look.vertical) ? "rtl" : "ltr", laid.n, path.c_str());
    return 0;
}
#endif
#endif

[[maybe_unused]] int drop_presses(std::vector<Event>& evs)
{
    size_t had = evs.size();
    evs.erase(std::remove_if(evs.begin(), evs.end(), [](const Event& e) { return !blind_passes(e.kind); }), evs.end());
    return (int)(had - evs.size());
}

void log_flags_refresh()
{
#if FD_DEVCTL
    log_info_set(env("FUNEOS_LOG_INFO", "0") == "1" || access((paths().dev + "/log").c_str(), F_OK) == 0);
    log_frames_set(log_info_on() && access((paths().dev + "/frames").c_str(), F_OK) == 0);
#else
    log_info_set(access((paths().dev + "/log").c_str(), F_OK) == 0);
#endif
}

#ifdef FD_BOARD_A105
InstallRun::Io shot_io(const std::string& card, const std::string& backup, int capacity)
{
    InstallRun::Io io;
    io.backup = [backup] { return backup; };
    io.seen = [] { return std::string("card"); };
    io.check = [card] { return card; };
    io.capacity = [capacity] { return capacity; };
    io.charger = [] { return false; };
    io.write = [](RecoveryPage::Act) { return std::string(); };
    return io;
}

int run_recovery_shot(Fonts& fonts, const std::string& path, const std::string& screen)
{
    Presenter p;
    if (!p.open(present_spec("warp+kick"), false))
        return 1;
    std::vector<std::string> f = split(screen);
    int end = f.size() > 1 ? atoi(f[1].c_str()) : 500;
    std::string how = f.size() > 2 ? f[2] : "menu", sub = f.size() > 3 ? f[3] : "";
    int arg = f.size() > 3 ? atoi(f[3].c_str()) : 0, n = f.size() > 4 ? atoi(f[4].c_str()) : -1;
    RecoveryPage page(fonts);
    std::unique_ptr<InstallRun> ir;
    bool slot_b = how == "slotb" || how == "slotbconfirm", own_b = how == "menub";
    uint8_t ab[kAbSize] = {0, 'A', 'B', '0', kAbMajor};
    const uint8_t own[4] = {14, 6, 0, 0}, stock[4] = {15, 0, 1, 0};
    memcpy(ab + (own_b ? 12 : 8), own, 4);
    memcpy(ab + (own_b ? 8 : 12), stock, 4);
    ab_seal(ab);
    std::string line = slot_b  ? boot_slot_line("other=funeos\nown=stock\n", "androidboot.slot_suffix=_b", ab)
                       : own_b ? boot_slot_line("other=stock\n", "androidboot.slot_suffix=_b", ab)
                               : boot_slot_line("other=stock\n", "androidboot.slot_suffix=_a", ab);
    bool player = how == "builtin" || how == "builtinconfirm" || how == "builtindone" || how == "builtinfail" ||
                  how == "package" || how == "crash";
    page.menu(line, slot_b ? "bootfuneos" : "bootandroid", player, !slot_b, how == "package" ? "a105builtin" : "");
    bool hold = how == "hold" && (sub.empty() || sub == "copy" || sub == "confirm");
    bool install = how == "install" && (sub.empty() || sub == "confirm" || sub == "failed" || sub == "lowbattery" ||
                                        (sub == "card" && n >= 0 && n <= (int)UpdCard::Unreadable));
    if (how == "slotb") {
        for (int i = 0; i < arg; i++)
            page.event({Ev::Next, 0}, 0);
    } else if (how == "slotbconfirm") {
        page.open_confirm(0);
    } else if (how == "menu" || how == "failed" || how == "menub") {
        for (int i = 0; i < (how == "failed" ? 4 : arg); i++)
            page.event({Ev::Next, 0}, 0);
        if (how == "failed")
            page.toast("reboot to fastboot failed", "boot setting not saved", 0);
    } else if (how == "confirm") {
        page.open_confirm(0);
    } else if (how == "installconfirm") {
        page.tap_row(1, 0);
    } else if (how == "logsconfirm") {
        page.tap_row(2, 0);
    } else if (how == "installfailed") {
        page.menu(line, "", false, !slot_b, "installcard");
        page.toast("install failed", sub.empty() ? "no a105.upt" : sub, 0);
    } else if (how == "logsdone") {
        page.menu(line, "", false, !slot_b, "copylogs");
        page.toast("logs copied", "in funeos-logs on the card", 0);
    } else if (how == "logsfailed") {
        page.menu(line, "", false, !slot_b, "copylogs");
        page.toast("logs not copied", sub.empty() ? "no card" : sub, 0);
    } else if (how == "crash") {
        crash_toast(page, 0);
    } else if (how == "builtin") {
        page.event({Ev::Next, 0}, 0);
    } else if (how == "builtinconfirm") {
        page.tap_row(1, 0);
    } else if (how == "builtinwork") {
        page.working("working");
    } else if (how == "builtindone" || how == "builtinfail") {
        RecoveryRun::Io io;
        UpdData r = how == "builtindone" ? UpdData::Ok : UpdData::NotMounted;
        io.builtin = [r](std::string&) { return r; };
        RecoveryRun rr(page, [](BootTarget) { return std::string(); }, "", io);
        rr.act(RecoveryPage::Act::BuiltIn, 0);
        for (int i = 0; i < 5000 && rr.busy(); i++) {
            usleep(1000);
            rr.tick(0);
        }
    } else if (how == "package") {
        package_toast(page, 0);
    } else if (how == "slotreset") {
        RecoveryRun rr(page, [](BootTarget) { return std::string(kBootSlotReset); }, "");
        rr.act(RecoveryPage::Act::Funeos, 0);
    } else if (how == "restarting") {
        page.working("restarting");
    } else if (how == "checking") {
        show_update(page, {"checking the update"});
    } else if (how == "writing") {
        show_update(page, {"writing 2 of 4", UpdKey::Nothing, true});
    } else if (how == "battery") {
        show_update(page, {"waiting for charge", UpdKey::Cancels, false, 23, update_battery_min()});
    } else if (how == "batterywriting") {
        show_update(page, {"waiting for charge", UpdKey::PowersOff, true, 23, update_battery_min()});
    } else if (how == "finished") {
        show_update(page, {"restarting"});
    } else if (hold || install) {
        UpdCard c = sub == "card" ? (UpdCard)n : sub == "failed" ? UpdCard::NoCard : UpdCard::Ready;
        std::string card = upd_card_word(c);
        InstallRun::Io io = shot_io(card, sub == "copy" ? "copying\n42%\n" : "", sub == "lowbattery" ? 5 : 80);
        io.slot = [line] { return line; };
        ir = std::make_unique<InstallRun>(page, io, "", (int64_t)(tok::power_screenOffDefaultS >> 16) * 1000);
        UpdRecord r;
        r.reserved[0] = install ? kRecHoldDone : 0;
        ir->start(r, "", 0);
        ir->tick(0);
        for (int i = 0; i < 5000 && install && ir->card() != card; i++) {
            usleep(1000);
            ir->tick(0);
        }
        if (sub == "confirm")
            page.tap_row(hold ? 1 : 0, 0);
        else if (sub == "failed")
            ir->act(page.tap_row(0, 0), 0);
    } else if (how == "installing") {
        show_update(page, {"writing 1 of 4", UpdKey::Nothing, true}, "installing");
    } else if (how == "chargewait" && sub == "unread") {
        show_charge_wait(page, -1, update_battery_min());
#ifndef FD_ALSA
    } else if (how == "longline") {
        page.menu("this unit starts android from slot a, the other slot failed to start 3 times and holds "
                  "the last fune update",
                  "bootandroid", false, !slot_b, "");
    } else if (how == "longrow") {
        page.set_row(0, "slot a, funeos 0.6.0.3 from the card, slot b, funeos 0.6.0.2", page.rows()[0].asks);
#endif
    } else {
        fprintf(stderr, "funeos: recovery shot %s, want menu[:N], confirm[:select], installconfirm, logsconfirm, "
                        "installfailed[:WORD], logsdone, logsfailed[:WORD], crash, slotreset, restarting, checking, "
                        "writing, battery, batterywriting, finished, failed, slotb[:N], slotbconfirm[:select], menub, "
                        "hold[:copy|:confirm], install[:confirm|:failed|:lowbattery|:card:N], installing, "
                        "chargewait:unread, builtin, builtinconfirm[:select], builtinwork, builtindone, builtinfail, "
                        "longline, longrow or package\n",
                how.c_str());
        return 2;
    }
    bool pick = sub == "select";
    for (int t = 0;; t = std::min(t + kStep, end)) {
        if (pick && t > 0 && page.confirm_open() && page.settled(t)) {
            page.event({Ev::PowerTap, t}, t);
            pick = false;
        }
        if (page.animating(t) || t >= end)
            page.frame(t, p);
        if (t >= end)
            break;
    }
    if (pick) {
        fprintf(stderr, "funeos: recovery shot %s: no settled ask to select by %d ms\n", screen.c_str(), end);
        return 1;
    }
    if (!write_png(path, p.screen())) {
        fprintf(stderr, "funeos: cannot write %s\n", path.c_str());
        return 1;
    }
    printf("funeos: %s -> %s\n", screen.c_str(), path.c_str());
    return 0;
}

class UpdPage {
public:
    explicit UpdPage(Fonts& f) : fonts_(f) {}
    void start()
    {
        if (started_)
            return;
        started_ = true;
        kick_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        std::thread([this] {
            loop();
            std::lock_guard<std::mutex> g(m_);
            done_ = true;
            idle_.notify_all();
        }).detach();
    }
    void finish()
    {
        if (!started_)
            return;
        std::unique_lock<std::mutex> g(m_);
        stop_ = true;
        uint64_t one = 1;
        if (kick_ >= 0 && write(kick_, &one, sizeof one) < 0)
            perror("funeos: update page kick");
        idle_.wait_for(g, std::chrono::milliseconds(1000), [this] { return parked_ || done_; });
        g.unlock();
        std::lock_guard<std::mutex> d(draw_);
        quit_ = true;
    }
    void show(const UpdShow& s)
    {
        std::lock_guard<std::mutex> g(m_);
        show_ = s;
        seq_++;
        wake_ = screen_.show(s) || wake_;
    }
    void dark()
    {
        std::lock_guard<std::mutex> g(m_);
        sleep_ = screen_.dark() || sleep_;
    }
    bool lost() const { return lost_; }
    bool shows() const { return up_ && !lost_; }

private:
    void loop()
    {
        RasterScratch scratch;
        if (!scratch.ok())
            return;
        scratch.bind();
        Presenter p;
        if (!p.open(present_spec("warp+kick"), fb_screen())) {
            fprintf(stderr, "funeos: update page: no presenter\n");
            return;
        }
        up_ = true;
        auto page_own = std::make_unique<RecoveryPage>(fonts_);
        RecoveryPage& page = *page_own;
        uint64_t shown = 0;
        bool dimmed = false;
        int64_t drawn = -1;
        for (;;) {
            UpdShow s;
            uint64_t n;
            bool off, on, stop;
            {
                std::lock_guard<std::mutex> g(m_);
                s = show_;
                n = seq_;
                off = sleep_;
                on = wake_;
                stop = stop_;
                sleep_ = wake_ = false;
            }
            {
                std::lock_guard<std::mutex> d(draw_);
                if (quit_)
                    park();
                int64_t nms = now_ns() / 1000000;
                if (n != shown) {
                    show_update(page, s);
                    shown = n;
                }
                if (off) {
                    p.sleep(true);
                    dimmed = true;
                }
                if (on && dimmed) {
                    p.sleep(false);
                    dimmed = false;
                    show_update(page, s);
                }
                if (!dimmed && page.animating(nms) && p.claim()) {
                    page.frame(nms, p);
                    drawn = nms;
                }
                p.ready();
            }
            if (p.lost()) {
                lost_ = true;
                fprintf(stderr, "funeos: update page ends, the update goes on headless\n");
                return;
            }
            int64_t t = now_ns() / 1000000;
            if (stop && (dimmed || !page.animating(t))) {
                {
                    std::lock_guard<std::mutex> g(m_);
                    parked_ = true;
                }
                idle_.notify_all();
                park();
            }
            pollfd f[2] = {{p.event_fd(), POLLIN, 0}, {kick_, POLLIN, 0}};
            if (poll(f, 2, !dimmed && page.animating(t) ? p.frame_wait(t, drawn) : 50) > 0)
                for (const pollfd& x : f)
                    if (x.revents & POLLIN) {
                        uint64_t v;
                        ssize_t r = read(x.fd, &v, sizeof v);
                        (void)r;
                    }
        }
    }

    [[noreturn]] static void park()
    {
        for (;;)
            pause();
    }

    Fonts& fonts_;
    std::mutex m_, draw_;
    std::condition_variable idle_;
    UpdShow show_;
    uint64_t seq_ = 0;
    UpdScreen screen_;
    int kick_ = -1;
    bool sleep_ = false, wake_ = false, started_ = false, stop_ = false, parked_ = false, done_ = false, quit_ = false;
    std::atomic<bool> up_{false}, lost_{false};
};

std::string first_line(const std::string& path)
{
    std::string t = read_text(path);
    return t.substr(0, t.find('\n'));
}

UpdEnv recovery_env(const std::string& run)
{
    UpdEnv e = upd_env();
    e.run_dir = run;
    e.tmp_dir = run + "/update";
    e.battery_min = update_battery_min();
    e.screen_off_ms = (int64_t)(tok::power_screenOffDefaultS >> 16) * 1000;
    return e;
}

UpdHooks recovery_hooks(const UpdEnv& e, const std::string& run, int& dog, int64_t& fed)
{
    UpdHooks h;
    h.watchdog = [&dog] {
        if (dog < 0)
            dog = ::open("/dev/watchdog", O_WRONLY | O_CLOEXEC);
        return dog >= 0;
    };
    h.feed = [&dog, &fed] {
        int64_t nms = now_ns() / 1000000;
        if (dog >= 0 && nms - fed >= 1000 && write(dog, ".", 1) == 1)
            fed = nms;
    };
    h.log = [](const std::string& s) {
        printf("%s\n", s.c_str());
        int k = ::open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
        if (k >= 0) {
            std::string l = s + "\n";
            if (write(k, l.data(), l.size()) < 0)
                perror("funeos: kmsg");
            close(k);
        }
    };
    h.capacity = [] {
        std::string t = first_line(std::string(board::kBatterySupply) + "/capacity");
        return t.empty() ? -1 : atoi(t.c_str());
    };
    h.charger = [] { return first_line(board::kUsbOnline) == "1"; };
    h.now_ms = [] { return now_ns() / 1000000; };
    h.sleep_ms = [](int ms) { usleep((useconds_t)ms * 1000); };
    h.mem_available = [] {
        long kb = mem::available_kb("/proc/meminfo");
        return kb < 0 ? (uint64_t)0 : (uint64_t)kb * 1024;
    };
    std::function<void()> feed = h.feed;
    std::function<void(int)> pause = h.sleep_ms;
    h.mount = [&e, run, feed, pause](uint8_t src, std::string& root) {
        root = run + (src == kRecData ? "/mnt-data" : "/mnt-card");
        return src == kRecData ? upd_mount_data(e, root, feed) : upd_mount_card(e, root, feed, pause);
    };
    h.umount = [run](uint8_t src) { umount((run + (src == kRecData ? "/mnt-data" : "/mnt-card")).c_str()); };
    h.run = [](const std::vector<std::string>& argv, int64_t ms, std::string& out, bool& cut, int& sig) {
        return spawn_for(argv, ms, nullptr, out, cut, &sig);
    };
#if FUNEOS_SEQ == 0
    h.stop = [&e, run, feed, pause, stop_at = std::string(), stop_read = false](const char* stage) mutable {
        if (!stop_read) {
            stop_read = true;
            std::string root = run + "/mnt-card";
            if (upd_mount_card(e, root, feed, pause)) {
                stop_at = first_line(root + "/" + kCardDir + "/dev/updstop");
                umount(root.c_str());
            }
        }
        return !stop_at.empty() && stop_at == stage;
    };
#endif
    return h;
}

UpdEnd recovery_update(Fonts& fonts, const UpdEnv& e, const std::string& run, int& dog, int64_t& fed,
                       std::string& why, bool& page_lost)
{
    UpdPage& page = *new UpdPage(fonts);
    Input in(KeyUse::Menu);
    bool keys = false;
    int dropped = 0;
    UpdHooks h = recovery_hooks(e, run, dog, fed);
    h.page = [&] {
        std::string mark = run + "/funeos.page";
        if (access(mark.c_str(), F_OK) == 0) {
            h.log("funeos-update: the page started earlier in this boot, this run is headless");
            return;
        }
        if (!write_atomic(mark, "", 0))
            h.log("funeos-update: page marker not written");
        page.start();
    };
    h.show = [&](const UpdShow& s) { page.show(s); };
    h.screen_off = [&] { page.dark(); };
    h.power = [&] {
        if (!keys) {
            in.open_all(false);
            keys = true;
        }
        std::vector<Event> evs;
        for (int fd : in.fds()) {
            pollfd pf{fd, POLLIN, 0};
            if (poll(&pf, 1, 0) > 0)
                in.read(fd, evs);
        }
        in.tick(now_ns() / 1000000, evs);
        for (const Event& ev : evs)
            if (ev.kind == Ev::PowerTap) {
                if (page.shows())
                    return true;
                dropped++;
            }
        return false;
    };
    UpdEnd end = upd_run(e, h, &why);
    page.finish();
    page_lost = page.lost();
    if (dropped > 0)
        fprintf(stderr, "funeos: recovery update dropped %d keys with no screen\n", dropped);
    return end;
}

InstallRun::Io install_io(const UpdEnv& e, const std::string& run, int& dog, int64_t& fed,
                          InstallRun*& self, Presenter& p, RecoveryPage& page, int wake)
{
    InstallRun::Io io;
    UpdRecord rec;
    upd_install_read(e, rec);
    std::string card = run + "/mnt-cardwatch";
    io.backup = [run] { return read_text(run + "/funeos.backup"); };
    io.skipped = [run] { write_atomic(run + "/funeos.backup", "skip\n", 5); };
    io.hold_end = [&e] { return upd_hold_end(e); };
    io.seen = [&e, rec, card] { return upd_card_seen(e, rec, card); };
    io.check = [&e, rec, card, run, &dog, &fed, &self] {
        std::function<void()> feed = recovery_hooks(e, run, dog, fed).feed;
        return std::string(upd_card_word(upd_card_check(e, rec, card, [&] {
            feed();
            return !self->cancelled();
        })));
    };
    io.slot = [] { return boot_slot_line(); };
    io.wake = [wake] {
        uint64_t one = 1;
        if (write(wake, &one, sizeof one) < 0)
            perror("funeos: recovery wake");
    };
    io.write = [&e, run, &dog](RecoveryPage::Act a) {
        int64_t own = 0;
        if (a != RecoveryPage::Act::Android)
            return upd_install_off(e, a == RecoveryPage::Act::Fastboot ? UpdOff::Fastboot : UpdOff::PowerOff,
                                   recovery_hooks(e, run, dog, own).feed);
        std::string why;
        return upd_install_exit(e, why) == UpdExit::Done ? std::string() : why;
    };
    io.pick = [&e, run, &dog, &fed, &self](std::string& why) {
        UpdHooks h = recovery_hooks(e, run, dog, fed);
        h.show = [&self](const UpdShow& s) { self->show(s); };
        h.screen_off = [&self] { self->screen_off(); };
        h.power = [&self] { return self->power(); };
        return upd_pick(e, h, why);
    };
    io.capacity = [] {
        std::string t = first_line(std::string(board::kBatterySupply) + "/capacity");
        return t.empty() ? -1 : atoi(t.c_str());
    };
    io.charger = [] { return first_line(board::kUsbOnline) == "1"; };
    io.say = [&e](const std::string& line) { upd_install_say(e, line); };
    io.sleep = [&p](bool on) { p.sleep(on); };
    io.status = [&page](const UpdShow& s) { show_update(page, s, "installing"); };
    return io;
}

#if FD_DEVCTL
void recovery_ctl(const std::string& run, std::vector<Event>& evs)
{
    std::string path = run + "/funeos.reccmd", cmd = read_text(path);
    if (cmd.empty())
        return;
    unlink(path.c_str());
    for (size_t at = 0; at < cmd.size();) {
        size_t nl = cmd.find('\n', at);
        std::string w = trim(cmd.substr(at, nl == std::string::npos ? std::string::npos : nl - at));
        at = nl == std::string::npos ? cmd.size() : nl + 1;
        bool known = w == "next" || w == "prev" || w == "select" || w == "back";
        Ev k = w == "next" ? Ev::Next : w == "prev" ? Ev::Prev : w == "select" ? Ev::PowerTap : Ev::PlayDouble;
        if (known)
            evs.push_back({k, 0});
    }
}

void recovery_state(const std::string& run, RecoveryPage& page, int64_t now, std::string& last)
{
    std::string s = "rows";
    for (const RecoveryPage::Row& r : page.rows())
        s += std::string(" ") + (*r.id ? r.id : "-");
    s += "\nfocus " + std::to_string(page.focus()) + "\nconfirm " + (page.confirm_open() ? "1" : "0") + "\ntoast " +
         (page.toast_visible(now) ? page.toast_text() : "") + "\n";
    if (s != last && write_atomic(run + "/funeos.recstate", s.data(), s.size()))
        last = s;
}
#endif

int run_recovery(Fonts& fonts)
{
    std::string run = paths().run, why;
    int dog = -1;
    int64_t fed = 0;
    UpdEnv e = recovery_env(run);
    bool page_lost = false;
    UpdEnd end = recovery_update(fonts, e, run, dog, fed, why, page_lost);
    switch (end) {
    case UpdEnd::Reboot:
        return write_atomic(run + "/funeos.reboot", "update", 6) ? 0 : 1;
    case UpdEnd::PowerOff:
        return write_atomic(run + "/funeos.poweroff", "update", 6) ? 0 : 1;
    case UpdEnd::Stop:
        return 1;
    case UpdEnd::Menu:
    case UpdEnd::Install:
        break;
    }
    if (dog < 0 && access((run + "/funeos.wdt").c_str(), F_OK) == 0)
        dog = ::open("/dev/watchdog", O_WRONLY | O_CLOEXEC);
    sigset_t mask;
    sigemptyset(&mask);
    for (int sig : {SIGTERM, SIGINT, SIGHUP})
        sigaddset(&mask, sig);
    sigprocmask(SIG_BLOCK, &mask, nullptr);
    int sfd = signalfd(-1, &mask, SFD_CLOEXEC);
    int ep = epoll_create1(EPOLL_CLOEXEC);
    if (sfd < 0 || ep < 0) {
        perror("funeos: recovery event setup");
        return 1;
    }
    if (page_lost) {
        fprintf(stderr, "funeos: recovery ends with no screen, the update page lost its presenter\n");
        return 1;
    }
    {
        std::vector<uint8_t> ini;
        std::string at = run + "/mnt-data";
        if (upd_mount_data(e, at, recovery_hooks(e, run, dog, fed).feed, true)) {
            errno = 0;
            if (!read_file(at + "/funeos/settings.ini", ini, 1u << 16, O_NOFOLLOW)) {
                if (errno != ENOENT)
                    fprintf(stderr, "funeos: recovery accent: settings.ini read failed: %s\n",
                            errno ? strerror(errno) : "over 64 KiB");
                ini.clear();
            }
            if (umount(at.c_str()))
                fprintf(stderr, "funeos: recovery accent: unmount of the data partition failed: %s\n", strerror(errno));
        } else {
            fprintf(stderr, "funeos: recovery accent: the data partition did not mount read only\n");
        }
        int hue = 0;
        bool off = true;
        accent_read(std::string(ini.begin(), ini.end()), hue, off);
        set_accent_hue(hue);
        set_accent_off(off);
    }
    Presenter p;
    if (!p.open(present_spec("warp+kick"), fb_screen()))
        return 1;
    Input in(KeyUse::Menu);
    in.open_all(false);
    auto watch = [&](int fd) {
        epoll_event e{};
        e.events = EPOLLIN;
        e.data.fd = fd;
        epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e);
    };
    watch(sfd);
    if (p.event_fd() >= 0)
        watch(p.event_fd());
    for (int fd : in.fds())
        watch(fd);
    RecoveryPage page(fonts);
    int wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake >= 0)
        watch(wake);
    InstallRun* self = nullptr;
    std::unique_ptr<InstallRun> ir;
    UpdRecord rec;
    bool armed = end == UpdEnd::Install && upd_install_read(e, rec);
    if (end == UpdEnd::Install && !armed)
        printf("funeos: recovery install record not read, the plain menu\n");
    if (armed) {
        ir = std::make_unique<InstallRun>(page, install_io(e, run, dog, fed, self, p, page, wake), run,
                                          e.screen_off_ms);
        self = ir.get();
        ir->start(rec, why, now_ns() / 1000000);
    }
    const char* confirm = boot_switches(BootTarget::Funeos)    ? "bootfuneos"
                          : boot_switches(BootTarget::Android) ? "bootandroid"
                                                               : "";
    std::string slot = boot_slot_line();
    AbConfig cfg;
    int fs = ab_config(e.ab_conf, e.cmdline, cfg) ? funeos_slot(cfg) : -1;
    bool player = false, own_slot = fs >= 0 && fs == cfg.own;
    if (!ir) {
        player = upd_data_slot(e, run + "/mnt-data", recovery_hooks(e, run, dog, fed).feed);
        uint8_t s[kMiscSector];
        std::string w = !e.misc.empty() && sector_read(e.misc, s, e.io) == AbError::Ok ? rec_entry(s) : "";
        bool pkg = w == "package" || w == "packageadb";
        page.menu(slot, confirm, player, own_slot, pkg ? "a105builtin" : "");
        if (w == "crash" || w == "crashadb" || pkg)
            printf("funeos: recovery %s entry\n", w.c_str());
        if (w == "crash" || w == "crashadb")
            crash_toast(page, now_ns() / 1000000);
        if (pkg)
            package_toast(page, now_ns() / 1000000);
    }
    printf("funeos: recovery %s, %s, confirm %s, player %s\n", FUNEOS_VERSION, slot.c_str(),
           *confirm ? confirm : "none", player ? "yes" : "no");
    RecoveryRun::Io rio;
    rio.builtin = [&e, run, &dog](std::string& line) {
        int64_t own = 0;
        UpdHooks h = recovery_hooks(e, run, dog, own);
        h.feed = nullptr;
        UpdData r = upd_builtin(e, run + "/mnt-data", h, line);
        printf("funeos: recovery built in player %s%s%s\n",
               r == UpdData::Ok           ? "set"
               : r == UpdData::NotMounted ? "not set, data not mounted"
               : r == UpdData::Check      ? "not set, the storage wants a check"
                                          : "not set",
               line.empty() ? "" : ", ", line.c_str());
        return r;
    };
    rio.install = [&e, run](bool older, std::string& version) {
        std::string why = upd_recovery_install(e, run + "/mnt-card", older, &version);
        printf("funeos: recovery install from the card%s%s\n", why.empty() ? " armed" : ", ", why.c_str());
        return why;
    };
    rio.logs = [&e] {
        bool data = upd_mount_data(e, "/data", {}, true);
        std::string why = data ? upd_mount_card_rw(e, board::kMount, "/data/funeos") : "data not read";
        if (why.empty()) {
            LogCopier copier;
            LogsDone done;
            if (!copier.start()) {
                why = "logs not copied";
            } else {
                while (!copier.take(done))
                    usleep(100000);
                why = done.rc == 0 ? "" : done.line.empty() ? "logs not copied" : done.line;
            }
            sync();
            if (umount(board::kMount) != 0)
                printf("funeos: recovery card not unmounted, %s\n", strerror(errno));
        }
        if (data && umount2("/data", MNT_DETACH) != 0)
            printf("funeos: recovery data not unmounted, %s\n", strerror(errno));
        printf("funeos: recovery copy logs%s%s\n", why.empty() ? " done" : ", ", why.c_str());
        return why;
    };
    rio.wake = [wake] {
        uint64_t one = 1;
        if (write(wake, &one, sizeof one) < 0)
            perror("funeos: recovery wake");
    };
    RecoveryRun rr(page, [](BootTarget t) {
        std::string why = boot_target(t);
        printf("funeos: recovery %s%s%s\n", boot_target_name(t), why.empty() ? "" : ", ", why.c_str());
        return why;
    }, run, rio);
    bool running = true;
    std::vector<Event> evs;
    int64_t drawn = -1;
    int dropped = 0;
#if FD_DEVCTL
    std::string state;
#endif
    for (;;) {
        int64_t nms = now_ns() / 1000000;
        bool lit = !ir || !ir->dark();
        bool gone = p.lost();
        if (ir ? ir->finish(nms, gone) : rr.finish(nms, gone))
            break;
        if (!running || (gone && !(ir ? ir->busy() : rr.busy())))
            break;
        int timeout = lit && !gone && page.animating(nms) ? p.frame_wait(nms, drawn) : -1;
        for (int64_t at : {page.wake_at(nms), in.deadline(), ir ? ir->wake_at(nms) : (int64_t)-1})
            if (at >= 0) {
                int d = (int)std::clamp<int64_t>(at - nms, 0, 60000);
                timeout = timeout < 0 ? d : std::min(timeout, d);
            }
        if (dog >= 0) {
            if (write(dog, ".", 1) != 1)
                perror("funeos: recovery watchdog");
            timeout = timeout < 0 ? 10000 : std::min(timeout, 10000);
        }
#if FD_DEVCTL
        timeout = timeout < 0 ? 200 : std::min(timeout, 200);
#endif
        epoll_event ev[8];
        int n = epoll_wait(ep, ev, 8, timeout);
        nms = now_ns() / 1000000;
        evs.clear();
        for (int i = 0; i < n; i++) {
            int fd = ev[i].data.fd;
            if (fd == sfd) {
                signalfd_siginfo si;
                if (read(sfd, &si, sizeof si) == sizeof si)
                    running = false;
            } else if (fd == p.event_fd() || fd == wake) {
                uint64_t x;
                ssize_t r = read(fd, &x, sizeof x);
                (void)r;
            } else {
                in.read(fd, evs);
            }
        }
        in.tick(nms, evs);
#if FD_DEVCTL
        recovery_ctl(run, evs);
#endif
        if (!evs.empty()) {
            p.ready();
            gone = p.lost();
        }
        if (gone)
            dropped += drop_presses(evs);
        for (const Event& e : evs) {
            Event m = e;
            if (m.kind == Ev::Play)
                m.kind = Ev::PowerTap;
            if (ir && !ir->key(e, nms))
                ir->act(page.event(m, nms), nms);
            else if (!ir && !rr.busy())
                rr.act(page.event(m, nms), nms);
        }
        if (ir)
            ir->tick(nms);
        else
            rr.tick(nms);
#if FD_DEVCTL
        recovery_state(run, page, nms, state);
#endif
        gone = p.lost();
        if ((!ir || !ir->dark()) && !gone && page.animating(nms) && p.claim()) {
            page.frame(nms, p);
            drawn = nms;
        }
    }
    if (p.lost())
        fprintf(stderr, "funeos: recovery ends with no screen, %d inputs dropped\n", dropped);
    int rc = (ir && ir->stopped()) || p.lost() ? 1 : 0;
    ir.reset();
    p.stop();
    return rc;
}

int run_chargewait(Fonts& fonts)
{
    std::string run = paths().run, supply = board::kBatterySupply;
    sigset_t mask;
    sigemptyset(&mask);
    for (int sig : {SIGTERM, SIGINT, SIGHUP})
        sigaddset(&mask, sig);
    sigprocmask(SIG_BLOCK, &mask, nullptr);
    int sfd = signalfd(-1, &mask, SFD_CLOEXEC), ep = epoll_create1(EPOLL_CLOEXEC);
    int hfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (sfd < 0 || ep < 0 || hfd < 0) {
        perror("funeos: charge wait event setup");
        return 1;
    }
    Presenter p;
    if (!p.open(present_spec("warp+kick"), fb_screen()))
        return 1;
    p.sleep(true);
    Input in(KeyUse::Menu);
    in.open_all(false);
    auto watch = [&](int fd) {
        epoll_event e{};
        e.events = EPOLLIN;
        e.data.fd = fd;
        epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e);
    };
    for (int fd : {sfd, hfd, p.event_fd()})
        if (fd >= 0)
            watch(fd);
    for (int fd : in.fds())
        watch(fd);
    itimerspec hb{};
    hb.it_value.tv_sec = 2;
    hb.it_interval.tv_sec = 2;
    timerfd_settime(hfd, 0, &hb, nullptr);
    RecoveryPage page(fonts);
    ChargeWait w(update_battery_min());
    ChargeWait::End end = ChargeWait::End::None;
    uint32_t seq = 0;
    int64_t read_at = now_ns() / 1000000 - ChargeWait::kReadMs;
    bool lit = false, quit = false;
    auto status = [&] { show_charge_wait(page, w.capacity(), update_battery_min()); };
    log_event("funeos: charge wait %s\n", FUNEOS_VERSION);
    std::vector<Event> evs;
    while (end == ChargeWait::End::None && !quit) {
        int64_t nms = now_ns() / 1000000;
        if (nms - read_at >= ChargeWait::kReadMs) {
            read_at = nms;
            std::string c = first_line(supply + "/capacity"), v = first_line(supply + "/voltage_now");
            end = w.read(nms, c.empty() ? -1 : atoi(c.c_str()), v.empty() ? -1 : atoll(v.c_str()),
                         first_line(board::kUsbOnline) == "1");
            if (end != ChargeWait::End::None)
                break;
            if (lit)
                status();
        }
        if (lit && !w.showing(nms)) {
            p.sleep(true);
            lit = false;
        }
        int timeout = (int)std::clamp<int64_t>(read_at + ChargeWait::kReadMs - nms, 0, ChargeWait::kReadMs);
        for (int64_t at : {lit ? w.wake_at() : (int64_t)-1, in.deadline()})
            if (at >= 0)
                timeout = std::min(timeout, (int)std::clamp<int64_t>(at - nms, 0, ChargeWait::kReadMs));
        if (lit && !p.lost() && page.animating(nms))
            timeout = std::min(timeout, 16);
        epoll_event ev[8];
        int n = epoll_wait(ep, ev, 8, timeout);
        nms = now_ns() / 1000000;
        evs.clear();
        for (int i = 0; i < n; i++) {
            int fd = ev[i].data.fd;
            uint64_t x;
            if (fd == sfd) {
                signalfd_siginfo si;
                quit = read(sfd, &si, sizeof si) == sizeof si;
            } else if (fd == hfd) {
                if (read(hfd, &x, sizeof x) > 0) {
                    std::string l = std::to_string(++seq) + "\n";
                    write_atomic(run + "/funeos.hb", l.data(), l.size());
                }
            } else if (fd == p.event_fd()) {
                ssize_t r = read(fd, &x, sizeof x);
                (void)r;
            } else {
                in.read(fd, evs);
            }
        }
        in.tick(nms, evs);
        for (const Event& e : evs) {
            ChargeWait::End k = w.key(nms, e.kind == Ev::PowerTap);
            if (end == ChargeWait::End::None)
                end = k;
            if (!lit && !p.lost()) {
                p.sleep(false);
                lit = true;
            }
            status();
        }
        if (lit && !p.lost() && page.animating(nms) && p.claim())
            page.frame(nms, p);
    }
    if (lit && !quit && end == ChargeWait::End::PowerOff)
        p.sleep(true);
    log_event("funeos: charge wait ends, %s\n", quit                                 ? "stopped"
                                                 : end == ChargeWait::End::Reboot ? "reboot"
                                                                                  : "power off");
    if (!quit && !write_atomic(run + (end == ChargeWait::End::Reboot ? "/funeos.reboot" : "/funeos.poweroff"),
                               "chargewait", 10))
        fprintf(stderr, "funeos: charge wait mark not written\n");
    p.stop();
    return 0;
}
#endif

template <class P> struct PageLoop {
    FrameHooks hooks;
    std::string run, mark, name;
    P& p;
    bool probe = false;
    Backend b;
    Frame fr;
    uint64_t seq = 0;
    Input in{KeyUse::Menu};
    Markers mk;
    std::thread worker;
    std::atomic<bool> done{false};
    bool busy = false, quit = false, first = true, running = true, lit = false;
    int sfd = -1, ep = -1, hfd = -1;

    PageLoop(P& presenter, bool up_probe) : p(presenter), probe(up_probe) {}

    void watch(int fd)
    {
        epoll_event e{};
        e.events = EPOLLIN;
        e.data.fd = fd;
        epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e);
    }

    bool open(const std::string& data, const char* what)
    {
        name = what;
        sigset_t mask;
        sigemptyset(&mask);
        for (int sig : {SIGTERM, SIGINT, SIGHUP, SIGUSR1, SIGUSR2, SIGCHLD})
            sigaddset(&mask, sig);
        sigprocmask(SIG_BLOCK, &mask, nullptr);
        sfd = signalfd(-1, &mask, SFD_CLOEXEC);
        set_ui_scheme(App::pref_scheme(Prefs{}));
        in.open_all(false);
        mk.start(run, FD_DEV_PATH(paths().dev, "healthy_s"), data + "/clean");
        ep = epoll_create1(EPOLL_CLOEXEC);
        hfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        if (sfd < 0 || ep < 0 || hfd < 0) {
            perror((std::string("funeos: ") + what + " event setup").c_str());
            return false;
        }
        watch(sfd);
        watch(hfd);
        if (p.event_fd() >= 0)
            watch(p.event_fd());
        for (int fd : in.fds())
            watch(fd);
        itimerspec hb{};
        hb.it_value.tv_sec = 2;
        hb.it_interval.tv_sec = 2;
        timerfd_settime(hfd, 0, &hb, nullptr);
        return true;
    }

    template <class F> void work(F fn)
    {
        busy = true;
        done = false;
        worker = std::thread([this, fn]() mutable {
            fn();
            done = true;
        });
    }

    void dump()
    {
        Surface s = p.screen();
        std::vector<Pix> rows((size_t)kPortraitW * kPortraitH);
        for (int y = 0; y < kPortraitH; y++)
            std::copy_n(s.row(y), kPortraitW, rows.data() + (size_t)y * kPortraitW);
        write_atomic(run + "/funeos.fb", rows.data(), rows.size() * sizeof(Pix), "", 0600);
#ifdef FD_GL
        if (p.gpu_up())
            log_info("funeos: %s dump is the cpu target, not the gpu frame on the panel\n", name.c_str());
#endif
    }

    bool blind()
    {
        p.ready();
#ifdef FD_GL
        lit = lit || scan_lit(p);
        return p.lost() || (p.scan_on() && !p.gpu_off() && (!p.gpu_up() || !lit));
#else
        return p.lost();
#endif
    }

    bool gone() const
    {
#ifdef FD_GL
        return p.lost() || crash::ended();
#else
        return p.lost();
#endif
    }

    Shown show(SetupPage& page, int64_t nms)
    {
        p.begin_frame(now_ns(), -1);
        Shown s = page.frame(nms, fr, b, p, hooks, ++seq);
#ifdef FD_GL
        b.rest(!page.animating(nms));
#endif
        p.flip();
        return s;
    }

    template <class Act, class Settled> int loop(SetupPage& page, Act act, Settled settled)
    {
        std::vector<Event> evs;
        int64_t drawn = -1;
        int dropped = 0;
#ifdef FD_GL
        if (!p.gpu_pool().empty())
            b.attach(p, App::gpu_classes(probe), gpu_class_bit(kClsScreen), probe);
#endif
        auto owed = [&](int64_t at) { return page.animating(at) || b.due(); };
        while (running) {
            int64_t nms = now_ns() / 1000000;
            int timeout = !p.lost() && owed(nms) ? p.frame_wait(nms, drawn) : busy ? 16 : -1;
            for (int64_t at : {page.wake_at(nms), in.deadline()})
                if (at >= 0) {
                    int d = (int)std::clamp<int64_t>(at - nms, 0, 60000);
                    timeout = timeout < 0 ? d : std::min(timeout, d);
                }
            epoll_event ev[8];
            int n = epoll_wait(ep, ev, 8, timeout);
            nms = now_ns() / 1000000;
            evs.clear();
            for (int i = 0; i < n; i++) {
                int fd = ev[i].data.fd;
                if (fd == sfd) {
                    signalfd_siginfo si;
                    if (read(sfd, &si, sizeof si) != sizeof si)
                        continue;
                    if (si.ssi_signo == SIGUSR1) {
                        dump();
                    } else if (si.ssi_signo == SIGHUP) {
                        log_flags_refresh();
                        printf("funeos: debug log %s\n", log_info_on() ? "on" : "off");
                    } else if (si.ssi_signo == SIGTERM || si.ssi_signo == SIGINT) {
                        quit = true;
                    }
                } else if (fd == hfd) {
                    uint64_t x;
                    if (read(hfd, &x, sizeof x) > 0)
                        mk.heartbeat(nms);
                } else if (fd == p.event_fd()) {
                    uint64_t x;
                    ssize_t r = read(fd, &x, sizeof x);
                    (void)r;
                } else {
                    in.read(fd, evs);
                }
            }
            in.tick(nms, evs);
            if (!evs.empty() && blind())
                dropped += drop_presses(evs);
            for (const Event& e : evs) {
                SetupPage::Act a = page.event(e, nms);
                if (a == SetupPage::Act::PowerOff) {
                    mk.poweroff();
                    mk.stop();
                    running = false;
                } else {
                    act(a, nms);
                }
            }
            if (busy && done.load()) {
                worker.join();
                busy = false;
                settled(nms);
            }
#ifdef FD_GL
            p.gpu_files();
#endif
            if (owed(nms) && p.claim()) {
                Shown s = show(page, nms);
                drawn = nms;
                if (first && (s == Shown::Gpu || s == Shown::Cpu)) {
                    mk.first_frame(nms);
                    first = false;
                }
            }
            if (!mark.empty() && (blind() || !owed(now_ns() / 1000000))) {
                write_atomic(run + "/" + mark, "", 0);
                running = false;
            }
            if (quit && !busy)
                running = false;
            if (gone() && !busy)
                running = false;
        }
        if (worker.joinable())
            worker.join();
#ifdef FD_GL
        b.detach();
#endif
        p.stop();
        if (!gone())
            return 0;
        fprintf(stderr, "funeos: %s ends with no screen, %d inputs dropped\n", name.c_str(), dropped);
        return 1;
    }
};

#ifdef FD_BOARD_A105
const char* const kSetupWhys[] = {"protective mbr", "primary header crc", "backup entry crc", "primary entry 5 renamed",
    "primary entry 29 present", "primary entry 13 overlaps", "primary userdata not last", "backup sector count",
    "the end of storage is not empty", "storage is unsafe to write", "internal storage unreadable",
    "partitions differ from fune's setup", "state old/bad/none", "no room for fune", "internal storage unreadable",
    "formatting failed", "internal storage could not be written",
    "could not switch to android", "stock copy running"};

void setup_words(const std::vector<SizeChoice>& sizes, std::vector<std::string>& values, std::vector<std::string>& items)
{
    for (const SizeChoice& c : sizes) {
        values.push_back(size_word(c));
        items.push_back(size_item(c));
    }
}

std::string battery_line() { return "battery under " + std::to_string(update_battery_min()) + "%"; }

int run_setup_shot(Fonts& fonts, const std::string& path, const std::string& screen)
{
    set_ui_scheme(App::pref_scheme(Prefs{}));
    Presenter p;
    if (!p.open(present_spec("warp+kick"), false))
        return 1;
    std::vector<std::string> f = split(screen);
    int end = f.size() > 1 ? atoi(f[1].c_str()) : 500;
    std::string how = f.size() > 2 ? f[2] : "offer";
    int arg = f.size() > 3 ? atoi(f[3].c_str()) : -1;
    SetupPage page(fonts);
    std::vector<std::string> values, items;
    setup_words(split_sizes(15405056, 30777344), values, items);
    if (how == "offer" || how == "sheet" || how == "confirm" || how == "battery") {
        page.choose(values, items, arg >= 0 ? arg : 1);
        if (how == "sheet")
            page.open_sheet(0);
        else if (how == "confirm")
            page.open_confirm(0);
        else if (how == "battery")
            page.toast(battery_line(), "plug it in first", 0);
    } else if (how == "writing") {
        page.working("setting up storage");
    } else if (how == "formatting") {
        page.working("formatting");
    } else if (how == "restoring") {
        page.working("restoring android storage");
    } else if (how == "restarting") {
        page.working("restarting");
#ifndef FD_ALSA
    } else if (how == "longline") {
        page.working("setting up storage, the card stays in, the battery stays over half and the power key stays up");
#endif
    } else if (how == "choice") {
        page.choice(0);
    } else if (how == "android") {
        page.choice(0);
        page.event({Ev::Prev, 1000}, 1000);
        page.event({Ev::Prev, 1100}, 1100);
        page.event({Ev::Play, 1200}, 1200);
        end = std::max(end, 2200);
    } else if (how == "error" && arg >= 0 && arg < (int)(sizeof kSetupWhys / sizeof *kSetupWhys)) {
        page.error(kSetupWhys[arg], 0);
    } else if (how == "flow" || how == "flowturn" || how == "flowturnend") {
        std::string why;
        for (const char* w : kSetupWhys)
            why += (why.empty() ? "" : ", ") + std::string(w);
        page.error(why, 0);
    } else {
        fprintf(stderr, "funeos: setup shot %s, want offer, sheet, confirm, battery, writing, formatting, restoring, "
                        "restarting, longline, choice, android, error:N, flow[:N], flowturn or flowturnend\n",
                how.c_str());
        return 2;
    }
    Backend b;
    Frame fr;
    FrameHooks h;
    int picks = how == "flow" ? std::max(arg, 1) : 0, done = 0, last = 0;
    bool soon = how == "flowturnend", turn = how == "flowturn" || soon;
    for (int t = 0;; t = std::min(t + kStep, end)) {
        if ((done < picks || turn) && t > last && page.confirm_open() && !page.animating(t)) {
            page.event({turn ? Ev::Next : Ev::Play, t}, t);
            done++;
            last = t;
            turn = turn && page.animating(t);
            if (soon && !turn)
                end = std::min(end, t + 500);
        }
        if (page.animating(t) || t >= end)
            page.frame(t, fr, b, p, h);
        if (t >= end)
            break;
    }
    if (turn) {
        fprintf(stderr, "funeos: setup shot %s: still turning after %d turns at %d ms\n", screen.c_str(), done, end);
        return 1;
    }
    if (done < picks && (done == 0 || page.confirm_open())) {
        fprintf(stderr, "funeos: setup shot %s: %d of %d selects by %d ms\n", screen.c_str(), done, picks, end);
        return 1;
    }
    if (!write_png(path, p.screen())) {
        fprintf(stderr, "funeos: cannot write %s\n", path.c_str());
        return 1;
    }
    printf("funeos: %s -> %s\n", screen.c_str(), path.c_str());
    return 0;
}

bool setup_battery_ok()
{
    std::string ps = board::kBatterySupply, cap = trim(read_text(ps + "/capacity")), st = trim(read_text(ps + "/status"));
    return st == "Charging" || st == "Full" || (!cap.empty() && atoi(cap.c_str()) >= update_battery_min());
}

std::string repair_gate(EmmcDev& disk, const DiskCheck& k)
{
    uint8_t ext[kSector];
    if (!k.repair_primary && !k.repair_backup)
        return "";
    if (!disk.ext_csd(ext) || !reliable_writes(ext))
        return "storage is unsafe to write";
    return setup_battery_ok() ? "" : battery_line() + ", plug in";
}

int run_setup(Fonts& fonts, Presenter& p, bool up_probe, bool& restorable, std::string& disk_id)
{
    std::string mode = env("FUNEOS_DATA_MODE", "normal"), run = paths().run;
    std::string data = paths().data, ask = run + "/funeos.restore";
    std::string restore_end = run + "/funeos.restore.end", status = run + "/funeos.setup";
    bool restore = access(ask.c_str(), F_OK) == 0;
    unlink(ask.c_str());
    bool fastboot = restore_to_fastboot(restore, restore ? read_text(restore_end) : "",
                                        read_text("/proc/sys/kernel/random/boot_id"), (int64_t)time(nullptr));
    if (restore)
        unlink(restore_end.c_str());
    EmmcDev disk(FD_DEV_ENV("FUNEOS_SETUP_DISK", board::kSetupDisk));
    DiskCheck k;
    if (disk.ok())
        k = setup_check(disk, mode != "normal");
    else
        k.why = "internal storage unreadable";
    SetupPlan pl = setup_plan(k, mode, restore);
    printf("funeos: setup %s, record %s, data %s%s%s\n", setup_action_name(k.action),
           setup_state_name(k.rec.valid ? k.rec.state : SetupState::None), mode.c_str(), k.why.empty() ? "" : ", ",
           k.why.c_str());
    if (pl.run == SetupRun::Player) {
        std::string w = repair_gate(disk, k);
        if (w.empty() && (k.repair_primary || k.repair_backup || k.pending))
            w = setup_repair(disk, k);
        if (w.empty() && pl.mark_done)
            w = setup_done(disk, k);
        if (!w.empty())
            fprintf(stderr, "funeos: setup %s\n", w.c_str());
        restorable = w.empty() && (k.action == SetupAction::Normal || k.action == SetupAction::Format);
        disk_id = disk_guid(k);
        return -1;
    }
    PageLoop<Presenter> lp(p, up_probe);
    lp.run = run;
    if (!lp.open(data, "setup"))
        return 1;

    SetupPage page(fonts);
    std::vector<std::string> values, items;
    setup_words(k.sizes, values, items);
    std::string result;
    auto tell = [&status](const std::string& word) {
        std::string l = word + "\n";
        write_atomic(status, l.data(), l.size());
    };
    auto fail = [&](const std::string& why, int64_t at) {
        page.error(why, at);
        tell("error " + why);
    };
    auto choose = [&] {
        page.choose(values, items, k.pick);
        tell("offer");
    };
    auto start = [&](const char* line, const char* word, std::function<std::string()> fn) {
        page.working(line);
        tell(word);
        lp.work([&result, fn] { result = fn(); });
    };
    auto format = [&] {
        start("formatting", "formatting", [&] {
            std::string w = repair_gate(disk, k), dev = emmc_part(kFuneosPart);
            if (w.empty())
                w = setup_repair(disk, k);
            if (!w.empty())
                return w;
            if (dev.empty())
                return std::string("no funeos partition");
            return setup_format(disk, k, format_io(dev, run + "/format"));
        });
    };
    int64_t t0 = now_ns() / 1000000;
    uint8_t ext[kSector];
    if (pl.run == SetupRun::Setup) {
        choose();
    } else if (pl.run == SetupRun::Format) {
        format();
    } else if (pl.run == SetupRun::Choice) {
        page.choice(t0);
        tell("choice");
    } else if (pl.run == SetupRun::Restore && (!disk.ext_csd(ext) || !reliable_writes(ext))) {
        fail("storage is unsafe to write", t0);
    } else if (pl.run == SetupRun::Restore) {
        start("restoring android storage", "restoring", [&] {
            sync();
            RestoreIo io;
            io.setup_dir = data + "/setup";
            io.stock_slot = [] {
                return stock_slot_active(misc_device(), read_text(kAbConfig), read_text("/proc/cmdline"));
            };
            if (fastboot)
                io.fastboot = [] {
                    std::string misc = misc_device();
                    return !misc.empty() && bcb_write(misc, BcbCommand::Bootloader) == AbError::Ok;
                };
            return setup_restore(disk, k, io);
        });
    } else {
        fail(!k.why.empty() ? k.why : mode == "error" ? "two funeos partitions" : "no funeos partition", t0);
    }
    return lp.loop(
        page,
        [&](SetupPage::Act a, int64_t nms) {
            if (a == SetupPage::Act::Start && !setup_battery_ok()) {
                page.toast(battery_line(), "plug it in first", nms);
                tell("battery");
            } else if (a == SetupPage::Act::Start && !k.sizes.empty()) {
                Split s = k.sizes[(size_t)page.pick()].split;
                start("setting up storage", "writing", [&disk, &k, s, run]() mutable {
                    if (!fresh_guid(s.guid))
                        return std::string("no random guid");
                    std::string w = stop_copy(run + "/funeos-stockcopy.pid");
                    if (!w.empty())
                        return w;
                    sync();
                    return setup_split(disk, k, s);
                });
            } else if (a == SetupPage::Act::Format) {
                format();
            } else if (a == SetupPage::Act::Fastboot || a == SetupPage::Act::Android) {
                BootTarget t = a == SetupPage::Act::Fastboot ? BootTarget::Fastboot : BootTarget::Android;
                std::string why = boot_target(t);
                printf("funeos: setup %s%s%s\n", boot_target_name(t), why.empty() ? "" : ", ", why.c_str());
                if (why.empty()) {
                    page.working("restarting");
                    tell("restarting");
                    lp.mark = "funeos.reboot";
                } else {
                    page.failed(boot_target_failed(t), why, nms);
                }
            }
        },
        [&](int64_t nms) {
            printf("funeos: setup %s\n", result.empty() ? "written" : result.c_str());
            if (result.empty()) {
                page.working("restarting");
                tell("restarting");
                lp.mark = "funeos.reboot";
            } else {
                fail(result, nms);
            }
        });
}
#endif

template <class P> int run_format(Fonts& fonts, P& p, bool up_probe)
{
    if (env("FUNEOS_DATA_MODE", "normal") != "choice")
        return -1;
    std::string root = env("FUNEOS_ROOT", ""), line = env("FUNEOS_DATA_LINE", "not read");
    PageLoop<P> lp(p, up_probe);
    lp.run = paths().run;
    std::string status = lp.run + "/funeos.setup";
    if (!lp.open(paths().data, "format page"))
        return 1;
    SetupPage page(fonts);
    int rc = -1;
    auto tell = [&status](const std::string& word) {
        std::string l = word + "\n";
        write_atomic(status, l.data(), l.size());
    };
    page.error(line, now_ns() / 1000000);
    tell("error " + line);
    printf("funeos: format page, internal storage %s\n", line.c_str());
    return lp.loop(
        page,
        [&](SetupPage::Act a, int64_t) {
            if (a != SetupPage::Act::Format)
                return;
            page.working("formatting");
            tell("formatting");
            lp.work([&rc, &line, root] {
                int x = spawn_wait({root + "/usr/libexec/funeos-data", "erase"});
                std::string dl = root + "/tmp/funeos/funeos-data", old = root + "/tmp/funeos-data";
                struct stat ds;
                if (access(dl.c_str(), F_OK) != 0 && lstat(old.c_str(), &ds) == 0 && S_ISREG(ds.st_mode) &&
                    ds.st_uid == 0)
                    dl = old;
                std::string l = trim(read_small(dl));
                rc = x == 0 && l == "formatted" ? 0 : 1;
                if (rc != 0)
                    line = l.rfind("choice ", 0) == 0 && l != "choice format failed" ? l.substr(7)
                                                                                     : "formatting failed";
            });
        },
        [&](int64_t nms) {
            printf("funeos: format page, %s\n", rc == 0 ? "formatted" : line.c_str());
            if (rc == 0) {
                page.working("restarting");
                tell("restarting");
                lp.mark = "funeos.restart";
            } else {
                page.error(line, nms);
                tell("error " + line);
            }
        });
}

struct ShotAct {
    int at;
    std::function<void(int)> fn;
    bool wait = false;
    bool still = false;
};

constexpr int kShotWaitMs = 2000;

struct ShotGlyphGate {
    std::mutex m;
    std::condition_variable cv;
    bool shut = false;

    void set(bool on)
    {
        {
            std::lock_guard<std::mutex> lk(m);
            shut = on;
        }
        cv.notify_all();
    }
};

struct ShotGlyphFree {
    std::shared_ptr<ShotGlyphGate> g;

    ~ShotGlyphFree()
    {
        if (g)
            g->set(false);
    }
};

bool shot_glyph_hold(Fonts& fonts, App& app, Player& player, bool& broken, std::vector<ShotAct>& acts,
                     ShotGlyphFree& freed, int from, int to, int end, bool hold, std::function<uint32_t()> shown,
                     bool warm)
{
    bool whole = to <= end;
    to = std::min(to, end);
    bool last = to == end;
    auto g = std::make_shared<ShotGlyphGate>();
    freed.g = g;
    auto owed = std::make_shared<bool>(false);
    fonts.set_gate([g](uint64_t) {
        std::unique_lock<std::mutex> lk(g->m);
        g->cv.wait_for(lk, std::chrono::seconds(10), [&] { return !g->shut; });
    });
    if (!fonts.start_worker()) {
        fprintf(stderr, "funeos: glyph: no font worker\n");
        return false;
    }
    auto cold = [&fonts, &app, &player, shown] {
        TrackView v = player.info(shown());
        std::vector<WarmText> l;
        if (v.valid)
            app.now_playing().warm(v.artist, v.album, v.title, {}, l);
        bool any = false;
        for (const WarmText& w : l)
            any = any || !(w.run ? fonts.cached(w.st, std::string_view(w.s), w.dir, w.bucket)
                                 : fonts.cached(w.st, w.s.c_str(), w.bucket));
        return any;
    };
    auto settle = [&fonts, &app] {
        for (int i = 0; i < 2000 && fonts.queued() > 0; i++) {
            if (fonts.pump())
                app.fonts_ready();
            usleep(1000);
        }
        if (fonts.pump())
            app.fonts_ready();
    };
    auto open = [g, settle] {
        g->set(false);
        settle();
    };
    acts.push_back({from - 600, [&fonts, &broken, from](int) {
                        for (int i = 0; i < 2000 && !fonts.faces_ready(); i++)
                            usleep(1000);
                        if (!fonts.faces_ready()) {
                            fprintf(stderr, "funeos: glyph: fallback faces not ready at %d ms\n", from - 600);
                            broken = true;
                        }
                    }});
    acts.push_back({from, [g, hold, warm, cold, settle, &fonts, &broken, from](int) {
                        fonts.drop_warm();
                        settle();
                        g->set(hold);
                        if (hold && warm && cold()) {
                            fprintf(stderr, "funeos: glyph: the playing track's strings not cached at %d ms\n", from);
                            broken = true;
                        }
                    }});
    for (int t = from + 1; hold && !warm && t < to; t += kStep)
        acts.push_back({t, [owed, &app, open](int) {
                            if (!*owed && app.np_glyph_owed()) {
                                *owed = true;
                                open();
                            }
                        }});
    acts.push_back({to, [owed, &app, &broken, from, to, whole, last, hold, warm, shown, cold, open](int) {
                        *owed = *owed || app.np_glyph_owed();
                        bool check = whole && hold && !warm && !*owed && shown() != kNone, left = check && cold();
                        if (!last)
                            open();
                        if (check) {
                            const char* why = left ? "a shown string still cold, no band row owed"
                                                   : "every shown string cached, no band row owed";
                            fprintf(stderr, "funeos: glyph: %s from %d to %d ms\n", why, from, to);
                            broken = true;
                        }
                    }});
    return true;
}

constexpr const char* kShotLongBook = "A Book Title Long Enough To Run Past The Page Edge";
constexpr int64_t kShotStyleAt = 72000;
constexpr const char* kShotCardPicture = "tall.jpg";
constexpr const char* kShotCardGone = "gone.jpg";
constexpr const char* kShotCardText = "Nothing playing";
constexpr const char* kShotCardSub = "Pick something";
constexpr const char* kShotCardLong = "A very long line that runs past two lines of the hero to show the ellipsis";

bool shot_books(const std::string& root, const std::string& data, bool many, bool book_names, bool kana, bool on = true)
{
    set_books_on(on);
    auto wav = [](const std::string& path, uint32_t rate, const std::string& title = "") {
        uint32_t n = rate * 2 * 40, sl = (uint32_t)title.size() + 1, list = title.empty() ? 0 : 20 + sl + (sl & 1);
        std::vector<uint8_t> b(44 + n + list);
        auto put = [&](size_t at, uint32_t v, int bytes) {
            for (int i = 0; i < bytes; i++)
                b[at + i] = (uint8_t)(v >> (8 * i));
        };
        memcpy(b.data(), "RIFF", 4);
        put(4, 36 + n + list, 4);
        memcpy(b.data() + 8, "WAVEfmt ", 8);
        put(16, 16, 4);
        put(20, 1, 2);
        put(22, 1, 2);
        put(24, rate, 4);
        put(28, rate * 2, 4);
        put(32, 2, 2);
        put(34, 16, 2);
        memcpy(b.data() + 36, "data", 4);
        put(40, n, 4);
        if (list) {
            memcpy(b.data() + 44 + n, "LIST", 4);
            put(48 + n, list - 8, 4);
            memcpy(b.data() + 52 + n, "INFOINAM", 8);
            put(60 + n, sl, 4);
            memcpy(b.data() + 64 + n, title.data(), title.size());
        }
        return write_atomic(path, b.data(), b.size());
    };
    bool ok = true;
    for (const char* book : {"Tale", "Slow"}) {
        std::string dir = root + "/Audiobooks/" + book;
        ok = ok && mkdirs(dir);
        for (int i = 1; ok && i <= 3; i++)
            ok = wav(dir + "/0" + std::to_string(i) + ".wav", strcmp(book, "Slow") ? 8000 : 7000);
    }
    if (many) {
        std::string dir = root + "/Audiobooks/Many";
        ok = ok && mkdirs(dir);
        for (int i = 1; ok && i <= 6; i++)
            ok = wav(dir + "/0" + std::to_string(i) + ".wav", 8000);
    }
    if (book_names) {
        std::string dir = root + "/Audiobooks/Names", n = dir + "/02";
        const char* w[] = {"Frost", "on", "the", "glade", "every", "wave", "sings", "once", "more"};
        const char* t[] = {"01 היינו גאים והחוף היה נדיב מתחת לכיפה רחבה",
                           "03 水車小屋の炎が低くなるまで、僕らは雨の方へ踊り続けた",
                           "04 كنا أعزة وكان الشط لطيفا تحت قبة رحبة جدا"};
        for (size_t i = 0; n.size() < dir.size() + 252; i++)
            n += std::string(" ") + w[i % 9];
        n.resize(dir.size() + 252);
        ok = ok && mkdirs(dir);
        for (const char* c : t)
            ok = ok && wav(dir + "/" + c + ".wav", 8000);
        ok = ok && wav(dir + "/02.wav", 8000) && rename((dir + "/02.wav").c_str(), (n + ".wav").c_str()) == 0;
    }
    if (kana) {
        const char* ja = "か\u3099っこうのカ\u3099イト\u3099";
        const char* la = "Cafe\u0301 Ole\u0301";
        std::string dir = root + "/Audiobooks/Kana", tags = root + "/Audiobooks/Kana Tags";
        ok = ok && mkdirs(dir) && mkdirs(tags);
        ok = ok && wav(dir + "/01 " + ja + ".wav", 8000) && wav(dir + "/02 " + la + ".wav", 8000);
        ok = ok && wav(tags + "/01.wav", 8000, ja) && wav(tags + "/02.wav", 8000, la);
    }
    std::string long_dir = root + "/Audiobooks/" + kShotLongBook;
    ok = ok && mkdirs(long_dir);
    for (int i = 1; ok && i <= 3; i++)
        ok = wav(long_dir + "/0" + std::to_string(i) + " A Chapter Title Long Enough To Clip Before Its Time Left.wav",
                 8000);
    ScanStats st;
    ScanOptions so{root, data, data, false, ~0ull};
    so.books = on;
    return ok && scan_library(so, nullptr, nullptr, nullptr, st) != nullptr;
}

uint32_t shot_book(const Snapshot* s, const char* title, std::vector<uint32_t>& chapters)
{
    uint32_t book = kNone;
    for (uint32_t a = 0; s && a < s->albums(); a++)
        if (s->book_album(a) && !strcmp(s->str(s->album(a).title), title))
            book = a;
    chapters.clear();
    for (uint32_t i = 0; book != kNone && i < s->album(book).count; i++)
        chapters.push_back(s->album_track(s->album(book).first + i));
    return book;
}

std::string fonts_dir();

[[maybe_unused]] int run_shot(Fonts& fonts, const std::string& path, const std::string& asked)
{
    std::string screen = asked;
    SvcView shot_fx;
    if (!shot_svc_fixture(env("FUNEOS_SHOT_SVCROWS", ""), shot_fx))
        return 1;
#ifndef FD_ALSA
    if (screen.compare(0, 6, "ffrev:") == 0)
        return run_ffrev(fonts, path, split(screen));
    if (screen == "mvclip" || screen.compare(0, 7, "mvclip:") == 0)
        return run_mvclip(fonts, path, split(screen));
#ifdef FD_READER
    if (screen.compare(0, 5, "read:") == 0)
        return run_read_shot(fonts, path, split(screen));
#endif
    std::vector<std::string> lw = split(asked);
    if (lw.size() > 2 && lw[0] == "lybg" && !shot_fx.id.empty() && lw[2] == shot_fx.id)
        screen = shot_fx.id + ":" + lw[1] + ":lyrics";
#endif
#ifdef FD_BOARD_A105
    if (screen.compare(0, 6, "setup:") == 0)
        return run_setup_shot(fonts, path, screen);
    if (screen.compare(0, 9, "recovery:") == 0)
        return run_recovery_shot(fonts, path, screen);
#endif
    Presenter p;
    if (!p.open(present_spec("warp+kick"), false))
        return 1;
    Paths dirs = paths();
    PrefStore shot_prefs;
    shot_prefs.attach(nullptr, dirs.data);
    shot_prefs.load();
    {
        Prefs fit = shot_prefs.get();
        bool lyr = fit.saver_lyrics_scene, blur = fit.saver_blur, ground = fit.background != Background::Gray;
        bool tint = fit.accent_off;
        fit.saver_lyrics_scene = fit.saver_blur = false;
        fit.background = Background::Gray;
        fit.accent_off = false;
        if (fit_priority(fit, shot_prefs.read(), board::kJackKind != board::JackKind::None) || lyr || blur || ground ||
            tint)
            shot_prefs.set(fit, 0);
    }
    ArtService art;
    TileCache tiles;
    Persist shot_persist;
    art.set_artists(board::kBackdropW, board::kBackdropH, (uint32_t)(proto::maxPayload - proto::imgDataReserve),
                    (uint32_t)proto::imgMaxBytes);
    if (art.start_sync(dirs.art, dirs.data))
        tiles.set_service(&art, dirs.root);
    std::string collide_lines;
    App app(fonts, tiles);
    app.set_presenter(&p);
    app.set_backdrops(&art);
    app.set_ahead(false);
    app.shot_sprite_bands(48);
    app.set_leave_clock([] { return int64_t(0); });
    app.set_leave_rows(kPortraitH / 8);
    app.set_press_rows(kPortraitH);
#ifdef FD_BOARD_A105
    app.set_boot_target([](BootTarget) { return std::string(); });
#endif
    Player player(nullptr, (uint32_t)kShotWall);
    player.attach(nullptr, dirs.data, dirs.root);
    player.set_full_scale_present(board::kHasFullScale);
    std::string battery = env("FUNEOS_BATTERY", "");
    Marks marks;
    marks.attach(nullptr, dirs.data);
    marks.load();
    ShotSys shot_sys;
    MountSeq shot_seq;
    ShotBt shot_bt_send;
    ShotWifi shot_wifi_send;
    ShotWeb shot_web_send;
    PlayLog shot_log;
    app.set_player(&player);
    app.set_marks(&marks);
    std::vector<std::string> sf = split(screen);
    auto sf_at = [&sf](const char* k, const char* h) { return sf.size() > 2 && sf[0] == k && sf[2] == h; };
    auto shot_pad = [](const std::string& path, size_t to) {
        std::vector<uint8_t> b;
        if (!read_file(path, b, kListReadMax) || b.empty())
            b = {'#', 'E', 'X', 'T', 'M', '3', 'U', '\n'};
        if (b.back() != '\n')
            b.push_back('\n');
        if (b.size() + 2 <= to) {
            b.push_back('#');
            b.insert(b.end(), to - b.size() - 1, 'x');
            b.push_back('\n');
        }
        return write_atomic(path, b.data(), b.size());
    };
    bool big_list = sf_at("playlists", "unread") || sf_at("playlists", "unreadopen") ||
                    sf_at("playlists", "unreadrow") || sf_at("playlists", "favunread") ||
                    (!sf.empty() && sf[0] == "throughunread");
    if ((sf_at("pledit", "full") && !shot_pad(dirs.root + "/Road Trip.m3u8", kListReadMax - 4)) ||
        ((sf_at("pledit", "favfull") || sf_at("fav", "full")) &&
         !shot_pad(dirs.root + "/" + kFavoritesFile, kListReadMax - 4)) ||
        (sf_at("playlists", "favunread") && !shot_pad(dirs.root + "/" + kFavoritesFile, kListReadMax + 1)) ||
        (big_list && !shot_pad(dirs.root + "/Playlists/too big.m3u8", kListReadMax + 1))) {
        fprintf(stderr, "funeos: shot %s: a list fixture under %s not written\n", screen.c_str(), dirs.root.c_str());
        return 1;
    }
    Favorites favs, dislikes;
    favs.attach(nullptr, dirs.root, dirs.data);
    favs.reread(nullptr);
    dislikes.attach(nullptr, dirs.root, dirs.data, kDislikedFile, "dislikes");
    dislikes.reread(nullptr);
    app.set_favorites(&favs, &dislikes);
    setenv("TZ", "UTC0", 1);
    tzset();
    app.set_about("shot", "/usr/bin/funeos", dirs.root);
    int64_t shot_wall = kShotWall;
    app.set_clock([&shot_wall] { return shot_wall; }, [](int64_t) { return true; });
    app.set_battery_source([&battery] { return read_battery(battery); });
    bool fx_kind = !shot_fx.id.empty() && !sf.empty() && sf[0] == shot_fx.id;
    bool fx_press = !shot_fx.id.empty() && sf.size() > 2 && sf[0] == "rowpress" && sf[2] == "svcgrid";
    bool apps_press = sf.size() > 2 && sf[0] == "rowpress" && sf[2] == "apps";
    bool hist_th = sf.size() > 2 && sf[0] == "history" && sf[2] == "th";
    auto sf_has = [&sf](const char* x) { return std::find(sf.begin(), sf.end(), x) != sf.end(); };
    bool writes = (sf.size() > 2 && (sf[0] == "eq" || sf[0] == "settings") && sf[2] == "export") ||
                  (!sf.empty() && sf[0] == "bookpage" && sf_has("delfile")) ||
                  (!sf.empty() && sf[0] == "songdel" && sf_has("unread"));
    if (sf.size() > 2 && sf[0] == "settings" && sf[2].compare(0, 6, "import") == 0)
        for (int seq : {1, 2}) {
            std::string b = dirs.root + "/Backup/" + (seq == 2 ? "funeOS 2026-10-18 2130" : "funeOS 2026-10-12 0905");
            std::string head = "format=" + std::to_string(kBackupFormat) + "\nversion=shot\nboard=" +
                               std::string(board::kName) + "\nseq=" + std::to_string(seq) + "\n",
                        set = "accentHue=200\n";
            mkdirs(b);
            write_atomic(b + "/backup.ini", head.data(), head.size());
            write_atomic(b + "/settings.ini", set.data(), set.size());
        }
    bool pl_rename = sf.size() > 2 && sf[0] == "plview" && sf[2] == "head";
    if (writes || pl_rename)
        shot_persist.start();
    if (writes)
        app.set_persist(&shot_persist);
    app.eq_store().attach(writes ? &shot_persist : nullptr, dirs.data, dirs.root);
    app.playlist_edits().attach(pl_rename ? &shot_persist : nullptr, dirs.root, dirs.data);
    {
        static const std::pair<const char*, NavButton> buttons[] = {
            {"navnp", NavButton::NowPlaying}, {"navbt", NavButton::Bluetooth},   {"navnext", NavButton::Next},
            {"navshuffle", NavButton::Shuffle}, {"navsearch", NavButton::Search}, {"navsettings", NavButton::Settings},
        };
        Prefs pr = shot_prefs.get();
        for (const std::string& w : sf) {
            if (w == "navon")
                pr.nav_bar = true;
            if (w == "navright")
                pr.nav_order = NavOrder::BackRight;
            if (w == "btoff")
                pr.bt_radio = false;
            if (w == "wifioff")
                pr.wifi_radio = false;
            if (w == "jackoff")
                pr.jack_detect = false;
            if (w == "listsoff")
                pr.playlists = false;
            if (w == "booksoff")
                pr.books = false;
            if (w == "historyoff")
                pr.history = false;
            if (w == "appsoff")
                pr.apps = false;
            for (const auto& b : buttons)
                if (w == b.first)
                    pr.nav_button = b.second;
        }
        if (!sf.empty() && sf[0] == "style") {
            pr.ui_style = style::UiStyle::Rail;
            for (const std::string& w : sf) {
                if (w == "teal" || w == "red")
                    pr.color_scheme = w == "teal" ? style::ColorScheme::Teal : style::ColorScheme::Red;
                if (w == "rx" || w == "rxstay" || w == "signin")
                    pr.streaming = true;
            }
        }
        std::string how = sf.size() > 2 ? sf[2] : "";
        if (!sf.empty() &&
            (sf[0] == "stream" || sf[0] == "svcpage" || sf[0] == "svcbrowse" || sf[0] == "apps" || fx_kind ||
             fx_press || apps_press || hist_th) &&
            how != "homeoff" && how != "settingsoff" && how != "setoff" && how != "streamoff" && how != "streamtoast")
            pr.streaming = true;
        pr.auto_notice = true;
        if (pr != shot_prefs.get())
            shot_prefs.set(pr, 0);
    }
    if (!sf.empty() && sf[0] == "style" && std::find(sf.begin(), sf.end(), "pic") != sf.end()) {
        std::vector<uint8_t> jpg;
        std::string dir = dirs.root + "/Pictures";
        if (!read_file(env("FUNEOS_SHOT_PICTURES", "") + "/../render/" + kShotCardPicture, jpg, 64 << 20) ||
            !mkdirs(dir) || !write_atomic(dir + "/" + kShotCardPicture, jpg.data(), jpg.size())) {
            fprintf(stderr, "funeos: shot style: no card picture %s in %s\n", kShotCardPicture, dir.c_str());
            return 1;
        }
    }
    app.set_prefs(&shot_prefs);
    app.set_style_faces(board::kStyleListed && Fonts::style_present(fonts_dir()));
    ShotStream shot_stream_send;
    app.set_stream_send(&shot_stream_send);
    ShotApps shot_apps_send;
    app.set_apps_send(&shot_apps_send);
    if (!sf.empty() && (sf[0] == "stream" || sf[0] == "svcpage"))
        app.stream_model(shot_stream(sf[0] == "svcpage" && sf.size() > 2 ? sf[2] : "", "tidal", "TIDAL"), 0);
    if (!sf.empty() && (sf[0] == "apps" || apps_press)) {
        AppsModel am = shot_apps(sf.size() > 2 && !apps_press ? sf[2] : "");
        std::vector<uint8_t> png;
        read_file(env("FUNEOS_SHOT_PICTURES", "") + "/flat1000.png", png, (size_t)proto::imgMaxBytes);
        for (AppsRow& r : am.rows)
            if (r.installed && r.id == "snake" && !png.empty())
                r.icon = std::make_shared<const std::string>(png.begin(), png.end());
        app.apps_model(am, 0);
    }
    ShotSvc shot_svc;
    if (!sf.empty() && sf[0] == "svcbrowse") {
        shot_svc.how = sf.size() > 2 ? sf[2] : "hub";
        std::string browse_row = shot_svc.how == "clearing"                 ? "clearing"
                                 : shot_svc.how.compare(0, 5, "reset") == 0 ? "prefsbad"
                                                                            : "";
        std::string browse_name = shot_svc.how == "resetasklong" ? "Night Radio Plus Extended" : "TIDAL";
        app.stream_model(shot_stream(browse_row, "tidal", browse_name), 0);
        app.set_svc_send(&shot_svc);
        app.svc_model(shot_svc_views(shot_svc.how, false), 0);
    }
    ShotArt shot_art;
#if defined(FD_READER) && !defined(FD_ALSA)
    std::unique_ptr<BookReader> shot_reader;
#endif
    ShotHistory shot_hist;
    if (fx_kind || fx_press) {
        shot_svc.rows_dir = env("FUNEOS_SHOT_SVCROWS", "");
        app.stream_model(shot_stream("", shot_fx.id, shot_fx.name), 0);
        app.set_svc_send(&shot_svc);
        SvcView v = shot_fx;
        std::string how = sf.size() > 2 ? sf[2] : "";
        v.signed_in = 1;
        v.account = "night owl";
        v.online = how != "dloffline";
        v.downloads = how == "dlremoveall" ? 9 : 0;
        app.svc_model({v}, 0);
        shot_hist.service = shot_fx.id;
        shot_art.dir = env("FUNEOS_SHOT_PICTURES", "");
        shot_art.art = &art;
        shot_art.pictures = sf.size() > 2 && (sf[2] == "npphoto" || sf[2] == "artsheet" || sf[2] == "keysheet");
        app.set_svc_art(&shot_art);
        app.set_svc_history(&shot_hist);
    }
    if (hist_th) {
        app.svc_model(shot_svc_views("", false), 0);
        shot_hist.service = "tidal";
        app.set_svc_history(&shot_hist);
    }
    app.start(0);
    app.set_led(*board::kLed != 0);
    app.set_charge(*board::kAxpReg != 0);
    app.set_speed_ok(*board::kChargeCurrent != 0);
    ShotPhone phone;
    int64_t link_t = 0;
    ShotLinkSvc shot_link_svc;
    std::unique_ptr<LinkServer> link;
    std::string err;
    std::vector<std::string> f = split(screen);
    static const char* const nav_flags[] = {"navon", "navright", "navnp", "navbt", "navnext", "navshuffle", "navsearch",
                                            "navsettings"};
    f.erase(std::remove_if(f.begin() + 1, f.end(),
                           [](const std::string& w) {
                               return std::find(std::begin(nav_flags), std::end(nav_flags), w) != std::end(nav_flags);
                           }),
            f.end());
    for (const char* w : {"btoff", "wifioff", "jackoff", "listsoff", "booksoff", "historyoff", "appsoff"})
        f.erase(std::remove(f.begin() + 1, f.end(), std::string(w)), f.end());
    if (f[0] == "style")
        for (const char* w : {"teal", "red", "pic", "gone", "text", "sub", "long"})
            f.erase(std::remove(f.begin() + 1, f.end(), std::string(w)), f.end());
    auto max30_at = std::find(f.begin() + 1, f.end(), "max30");
    bool max30 = max30_at != f.end();
    if (max30) {
        f.erase(max30_at);
        Prefs pr = shot_prefs.get();
        pr.max_volume = 30;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
    }
    auto line_out_at = std::find(f.begin() + 1, f.end(), "lineout");
    bool line_out = line_out_at != f.end();
    if (line_out) {
        f.erase(line_out_at);
        Prefs pr = shot_prefs.get();
        pr.jack_output = JackOutput::Line;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
    }
    auto accent_off_at = std::find(f.begin() + 1, f.end(), "accentoff");
    if (accent_off_at != f.end()) {
        f.erase(accent_off_at);
        Prefs pr = shot_prefs.get();
        pr.accent_off = true;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
    }
    auto menu_off_at = std::find(f.begin() + 1, f.end(), "menuoff");
    if (menu_off_at != f.end()) {
        f.erase(menu_off_at);
        Prefs pr = shot_prefs.get();
        pr.power_menu = false;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
    }
    std::string collide;
    struct Report {
        std::function<bool(bool)> out;
        ~Report()
        {
            if (out)
                out(false);
        }
    } report;
    auto collide_at = std::find(f.begin() + 1, f.end(), "collide");
    if (collide_at != f.end()) {
        f.erase(collide_at);
        bool png = path.size() > 4 && path.compare(path.size() - 4, 4, ".png") == 0;
        collide = (png ? path.substr(0, path.size() - 4) : path) + ".collide.txt";
        app.saver_collide(true, [&collide_lines](const char* line) { collide_lines += line; });
        report.out = [&](bool always) {
            app.saver_collide(false);
            if (!always && collide_lines.empty())
                return true;
            FILE* c = fopen(collide.c_str(), "w");
            bool ok = c && fputs(collide_lines.c_str(), c) >= 0;
            if (c && fclose(c) != 0)
                ok = false;
            return ok;
        };
    }
    auto black_at = std::find(f.begin() + 1, f.end(), "black");
    if (black_at != f.end()) {
        f.erase(black_at);
        Prefs pr = shot_prefs.get();
        pr.background = Background::Black;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
    }
    auto bgdefault_at = std::find(f.begin() + 1, f.end(), "bgdefault");
    if (bgdefault_at != f.end()) {
        f.erase(bgdefault_at);
        Prefs pr = shot_prefs.get();
        pr.background = Prefs{}.background;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
    }
    auto accent_default_at = std::find(f.begin() + 1, f.end(), "accentdefault");
    if (accent_default_at != f.end()) {
        f.erase(accent_default_at);
        Prefs pr = shot_prefs.get();
        pr.accent_off = Prefs{}.accent_off;
        pr.accent_hue = Prefs{}.accent_hue;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
    }
    auto track_at = std::find(f.begin() + 1, f.end(), "trackartist");
    if (track_at != f.end()) {
        f.erase(track_at);
        Prefs pr = shot_prefs.get();
        pr.artists = ArtistsBy::Track;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
    }
    auto first_at = std::find(f.begin() + 1, f.end(), "trackfirst");
    bool track_first = first_at != f.end();
    if (track_first)
        f.erase(first_at);
    auto land_at = std::find(f.begin() + 1, f.end(), "onland");
    bool on_land = land_at != f.end();
    if (on_land)
        f.erase(land_at);
#ifndef FD_ALSA
    auto usb_web_at = std::find(f.begin() + 1, f.end(), "usbweb");
    bool usb_web_on = usb_web_at != f.end();
    bool usb_web = usb_web_on || std::find(f.begin() + 1, f.end(), "usbmodeweb") != f.end();
    if (usb_web_on)
        f.erase(usb_web_at);
    if (usb_web)
        usb_web_shot();
#endif
    std::string kind = f[0];
    if (std::find(f.begin(), f.end(), "chargeon") != f.end()) {
        Prefs pr = shot_prefs.get();
        pr.charge_limit = true;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
    }
    if (std::find(f.begin(), f.end(), "speed300") != f.end()) {
        Prefs pr = shot_prefs.get();
        pr.charge_speed = 300;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
    }
    static constexpr std::pair<const char*, uint8_t> hold_sets[] = {
        {"holdnone", 0},
        {"holdpower", kLockTouch | kLockVolume | kLockPower},
        {"holdmost", kLockTouch | (kLockKeys & ~kLockPower)},
        {"holdall", kLockTouch | kLockKeys}};
    for (const auto& h : hold_sets)
        if (std::find(f.begin(), f.end(), h.first) != f.end()) {
            Prefs pr = shot_prefs.get();
            pr.hold_set = h.second;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        }
    auto saver_off_at = std::find(f.begin() + 1, f.end(), "saveroff");
    if (saver_off_at != f.end()) {
        f.erase(saver_off_at);
        Prefs pr = shot_prefs.get();
        pr.saver_mode = SaverMode::Off;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
    }
    if (std::find(f.begin(), f.end(), "off10") != f.end()) {
        Prefs pr = shot_prefs.get();
        pr.screen_off_s = 10;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
    }
    bool shot_flag =
        std::find(f.begin(), f.end(), "sleepflag") != f.end() || std::find(f.begin(), f.end(), "whenidle") != f.end();
    bool shot_lost = std::find(f.begin(), f.end(), "sleeplost") != f.end();
    if (shot_flag || shot_lost) {
        SleepFacts sf;
        sf.flag = shot_flag;
        sf.lost = shot_lost;
        app.set_sleep_facts(sf);
    }
    if (std::find(f.begin(), f.end(), "usbon") != f.end()) {
        shot_sys.offered = true;
        app.set_sys(&shot_sys);
    }
    bool nocard = kind == "nocard" || kind == "cardbad" || kind == "cardejected";
    std::string target = nocard && f.size() > 2 ? f[2] : "";
    bool empty_hub = kind == "hub" && f.size() > 3 && f[2] == "empty";
    bool held_hub = kind == "hub" && f.size() == 3 && f[2] == "unfinished";
    bool books_hub = kind == "hub" && f.size() == 3 && f[2] == "booksonly";
    bool keep_lib = (!nocard || target == "queue") && !empty_hub && !held_hub && !books_hub;
    bool boot = kind == "mount" && f.size() > 2 && f[2].compare(0, 4, "boot") == 0;
    bool many = kind == "bookpage" && f.size() > 2 && f[2] == "six";
    bool book_names = kind == "bookpage" && f.size() > 2 && f[2] == "names";
    bool book_kana = kind == "bookpage" && f.size() > 2 && f[2] == "kana";
    bool jump_books = kind == "jump" && f.size() > 2 && f[2] == "books";
    bool style_books = kind == "style" && f.size() > 1 && f[1] == "audiobooks";
    if ((kind == "bookkeys" || kind == "bookpage" || kind == "bookhist" || kind == "bookhome" || jump_books ||
         style_books) &&
        !shot_books(dirs.root, dirs.data, many, book_names, book_kana, shot_prefs.get().books)) {
        fprintf(stderr, "funeos: shot %s: the books under %s not written or scanned\n", kind.c_str(),
                dirs.root.c_str());
        return 1;
    }
    std::shared_ptr<const Snapshot> snap = kind == "scan" || !keep_lib ? nullptr : Snapshot::load(dirs.data, &err);
    if (books_hub) {
        std::string bo = dirs.data + "/booksonly";
        std::shared_ptr<const Snapshot> books;
        if (!mkdirs(bo + "/data") || !shot_books(bo + "/root", bo + "/data", false, false, false) ||
            !(books = Snapshot::load(bo + "/data", &err)) || books->music_tracks() || !books->tracks()) {
            fprintf(stderr, "funeos: shot hub booksonly: no library of books alone under %s\n", bo.c_str());
            return 1;
        }
        app.set_library(books);
    } else if (!keep_lib) {
        app.set_library(Snapshot::empty());
    }
    if (snap && !boot) {
        bool no_new = kind == "history" && f.size() > 3 && f[3] == "new";
        CardView cv;
        if (kind == "phonenp")
            cv = CardView{1, 1, dirs.data, false, false, true};
        app.set_library(snap, no_new ? std::vector<uint32_t>{} : newest_albums(*snap, dirs.data, kNewest),
                        Folders::build(*snap, dirs.data + "/" + kPathsFile), {}, SearchIndex::build(snap), cv);
        app.set_artist_list(album_artist_list(snap));
        PlaylistSet lists;
        bool none = kind == "playlists" && f.size() > 2 && f[2] == "none";
        if (!none && load_playlists(dirs.data, snap->head().paths_stamp, lists)) {
            lists.scanned = true;
            if (big_list) {
                lists.unread = build_playlists(*snap, dirs.data, dirs.root, {"Playlists/too big.m3u8"}).unread;
                sort_lists(lists);
            }
            app.set_playlists(std::make_shared<const PlaylistSet>(std::move(lists)));
        }
    }
    auto num = [&](size_t i, int def) { return f.size() > i && !f[i].empty() ? atoi(f[i].c_str()) : def; };
    if (f.size() > 2 && std::find(f.begin() + 2, f.end(), "play") != f.end())
        app.shot_play_stays(true);
    std::vector<ShotAct> acts;
    bool covers_held = false;
    std::function<void(int)> frame_hook;
    ShotGlyphFree glyph_free;
    if (board::kHasWifi && std::find(f.begin(), f.end(), "wifion") != f.end()) {
        app.set_wifi(&shot_wifi_send);
        acts.push_back({500, [&app](int t) { app.wifi_model(shot_wifi("list"), t); }});
    }
    if (track_first && snap && snap->albums())
        acts.push_back({500, [&player, snap](int) {
                            player.play({snap->album_track(snap->album(0).first)}, 0, PlayIntent::InOrder);
                            player.pause();
                        }});
    int end = 1000, run = 0;
    bool broken = false, missed = false;
    Image boot_img;
    bool lit = false;
    auto gestures_on = [&] {
        Prefs pr = shot_prefs.get();
        pr.gestures = true;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
    };
    auto enter_hub = [&](int pivot) {
        acts.push_back({1000, [&](int t) { app.select(t); }});
        if (pivot != kAlbumPivot)
            acts.push_back({2400, [&app, pivot](int) { app.hub().set_pivot(pivot); }});
    };
    auto knob = [&](int at, int n) {
        for (int i = 0; i < n; i++)
            acts.push_back({at + i * 120, [&](int t) { app.event({Ev::KnobCw, t}, t); }});
        return at + n * 120;
    };
    Src key_src = board::kHasNav && kind != "nav" ? Src::Remote : Src::Board;
    auto key = [&](int at, Ev k) {
        bool nav = key_src == Src::Board && (k == Ev::VolUp || k == Ev::VolDown);
        bool wait = key_src == Src::Remote && k != Ev::VolUpRelease && k != Ev::VolDownRelease;
        acts.push_back({at, [&app, k, nav, key_src](int t) { app.event({k, t, 0, 0, key_src, nav}, t); }, wait});
    };
    const char* home_missing = nullptr;
    auto home_at = [&](const char* name) {
        for (int i = 0; i < app.home_items_count(); i++)
            if (strcmp(app.home_item_name(i), name) == 0)
                return i;
        home_missing = name;
        return 0;
    };
    auto bt_row = [&] {
        int i = home_at("bluetooth");
        for (int k = 1; k <= i; k++)
            key(900 - (i - k) * 120, Ev::KnobCw);
        key(1000, Ev::KnobSelect);
    };
    auto tab = [&](int at, Ev k, bool coarse) {
        if (!board::kHasNav || board::kPrevNextVol) {
            acts.push_back({at, [&app, k](int t) { app.event({k, t}, t); }});
            return;
        }
        bool up = (k == Ev::Next) == coarse;
        Ev v = up ? Ev::VolUp : Ev::VolDown, r = up ? Ev::VolUpRelease : Ev::VolDownRelease;
        acts.push_back({at, [&app, v, r](int t) {
                            app.event({v, t, 0, 0, Src::Board, true}, t);
                            app.event({r, t}, t);
                        }});
    };
    auto pad = [&](int at, PadKey k) {
        acts.push_back({at, [&app, k](int t) { app.event(pad_event(k, false, t), t); }});
    };
    auto tap = [&](int at, fx x, fx y) {
        acts.push_back({at, [&app, x, y](int t) { app.event({Ev::TouchDown, t, x, y}, t); }});
        acts.push_back({at + 50, [&app, x, y](int t) { app.event({Ev::TouchUp, t, x, y}, t); }});
    };
    auto std_ev = [&](int at, Ev k, fx x, fx y) {
        acts.push_back({at, [&app, k, x, y](int t) { app.event(std_event({k, t, x, y}), t); }});
    };
    auto std_tap = [&](int at, fx x, fx y) {
        std_ev(at, Ev::TouchDown, x, y);
        std_ev(at + 50, Ev::TouchUp, x, y);
    };
    auto back_tap = [&](int at) {
        std_tap(at, tok::backRingX + tok::backRing / 2, (tok::backRingY + tok::backRing) / 2);
    };
    auto nav_tap = [&](int at) {
        for (Ev k : {Ev::TouchDown, Ev::TouchUp})
            acts.push_back({k == Ev::TouchDown ? at : at + 50, [&app, k](int t) {
                                fx x = app.nav_bar().center(NavBar::Custom), y = NavBar::top() + tok::navH / 2;
                                app.event(std_event({k, t, x, y}), t);
                            }});
    };
    auto drag = [&](int at, int x0, int y0, std::vector<std::pair<int, int>> pts) {
        acts.push_back({at, [&app, x0, y0](int t) { app.event({Ev::TouchDown, t, fx_int(x0), fx_int(y0)}, t); }});
        for (size_t i = 0; i < pts.size(); i++) {
            fx x = fx_int(pts[i].first), y = fx_int(pts[i].second);
            Ev k = i + 1 < pts.size() ? Ev::TouchMove : Ev::TouchUp;
            acts.push_back({at + (int)(i + 1) * kStep, [&app, k, x, y](int t) { app.event({k, t, x, y}, t); }});
        }
        return at + (int)pts.size() * kStep;
    };
    auto line = [](int x0, int y0, int x1, int y1, int n) {
        std::vector<std::pair<int, int>> v;
        for (int i = 1; i <= n; i++)
            v.push_back({x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n});
        v.push_back({x1, y1});
        return v;
    };
    Keyboard& kb = app.keyboard();
    auto flick = [&](int at, int code, KbDir d, bool up) {
        acts.push_back({at, [&app, &kb, code, d, up](int t) {
                            fx x, y, tx, ty;
                            if (!kb.center(code, x, y))
                                return;
                            if (!kb.fan_point(code, d, tx, ty)) {
                                tx = x;
                                ty = y;
                            }
                            app.event(std_event({Ev::TouchDown, t, x, y}), t);
                            if (tx != x || ty != y)
                                app.event(std_event({Ev::TouchMove, t, tx, ty}), t);
                            if (up)
                                app.event(std_event({Ev::TouchUp, t, tx, ty}), t);
                        }});
        return at + 60;
    };
    auto page_to = [&](int at, int& page, int want) {
        for (int n = 0; page != want && n < 3; n++) {
            int next = page;
            at = flick(at, kb.page_key(page, want, next), KbDir::Tap, true);
            page = next;
        }
        return at;
    };
    auto type = [&](int at, const std::string& s) {
        int page = KbLetters, last = -1;
        auto to = [&](int want) { at = page_to(at, page, want); };
        for (char c : s) {
            int want = 0;
            int code = 0;
            KbDir d = KbDir::Tap;
            if (c == ' ') {
                at = flick(at, Keyboard::Space, KbDir::Tap, true);
                last = -1;
                continue;
            }
            if (!kb.key_of((unsigned char)c, want, code, d))
                continue;
            if (want != page)
                last = -1;
            to(want);
            if (c >= 'A' && c <= 'Z') {
                at = flick(at, Keyboard::Shift, KbDir::Tap, true);
                last = -1;
            }
            if (d == KbDir::Tap && code == last && code <= 9)
                at += (int)(tok::input_knobDoubleMs >> kFxBits) + 60;
            at = flick(at, code, d, true);
            last = d == KbDir::Tap ? code : -1;
        }
        to(KbLetters);
        return at;
    };
    auto seed = [&](const std::string& how) {
        if (!snap || how.empty() || how == "empty")
            return;
        if (how == "long") {
            for (uint32_t i = 0; i < snap->artists(); i++)
                if (strlen(snap->str(snap->artist(i).name)) > 40)
                    marks.pin(Kind::Artist, artist_key(*snap, i), true);
            for (uint32_t i = 0; i < snap->tracks(); i++)
                if (strlen(snap->str(snap->track(i).title)) > 40)
                    marks.pin(Kind::Song, snap->track(i).id, true);
            return;
        }
        int pins = how == "full" ? 3 : how == "many" ? 9 : how == "pins" ? 3 : 0;
        for (int i = 0; i < pins && snap->albums() > 0; i++) {
            Kind k = i % 3 == 0 ? Kind::Album : i % 3 == 1 ? Kind::Artist : Kind::Song;
            uint32_t a = (uint32_t)(i * 5 + 2) % snap->albums();
            uint32_t idx = k == Kind::Album ? a : k == Kind::Artist ? (uint32_t)(i * 3 + 1) % snap->artists()
                                                                    : snap->album_track(snap->album(a).first);
            marks.pin(k, mark_key(*snap, k, idx), true);
        }
        for (uint32_t a = 0; how == "full" && a < snap->albums(); a++)
            if (!snap->album(a).art_kind) {
                marks.pin(Kind::Album, album_key(*snap, a), true);
                break;
            }
        if (how == "pins")
            return;
        for (int i = 9; i >= 0 && snap->albums() > 0; i--) {
            const LibAlbum& a = snap->album((uint32_t)(i * 7 + 3) % snap->albums());
            marks.played(snap->track(snap->album_track(a.first + (uint32_t)i % a.count)).id);
        }
    };
    fx peek_x = peek_tap_x(), peek_y = peek_tap_y();
    auto unread = [&dirs, &broken] {
        if (truncate((dirs.data + "/" + kPathsFile).c_str(), 0) == 0)
            return true;
        fprintf(stderr, "funeos: shot: %s/%s not cut, %s\n", dirs.data.c_str(), kPathsFile, strerror(errno));
        broken = true;
        return false;
    };
    auto pick_delete = [&app](int t) {
        const std::vector<std::string>& v = app.sheet_verbs();
        size_t n = (size_t)(std::find(v.begin(), v.end(), "delete") - v.begin());
        for (size_t i = 0; i < n && n < v.size(); i++)
            app.event({Ev::KnobCw, t}, t);
        app.event({Ev::KnobSelect, t}, t);
    };
    auto pick_verb = [&app](const char* verb, int t) {
        const std::vector<std::string>& v = app.sheet_verbs();
        int n = (int)(std::find(v.begin(), v.end(), verb) - v.begin());
        if (n >= (int)v.size())
            return;
        for (int i = app.menu().focus(); i < n; i++)
            app.event({Ev::KnobCw, t}, t);
        app.event({Ev::KnobSelect, t}, t);
    };
    auto accept_delete = [&app, &broken, unread](int t) {
        if (!unread())
            return;
        app.event({Ev::KnobCcw, t}, t);
        const std::vector<std::string>& d = app.dialog_items();
        int fi = app.menu().focus();
        if (app.overlay() != Over::Dialog || fi < 0 || fi >= (int)d.size() || d[(size_t)fi] != kYes) {
            fprintf(stderr, "funeos: shot: the delete confirm has no focused %s\n", kYes);
            broken = true;
            return;
        }
        app.event({Ev::KnobSelect, t}, t);
    };
    auto toast_check = [&app, &broken](const char* what) {
        if (app.overlay() != Over::None || !app.shot_toast_shown()) {
            fprintf(stderr, "funeos: shot: no %s toast\n", what);
            broken = true;
        }
    };
    auto focus_tile = [](Hub& h, int r, int c, int t) {
        ListView& pane = h.pane();
        pane.set_focus(r, c, t, false);
        pane.scroll().set(std::min<pos64>(pane.row_top(r), pane.scroll().limit()));
        h.invalidate();
    };
    auto pick = [&](int at, const std::string& who) {
        if (who.empty() || who[0] != '@')
            return knob(at, atoi(who.c_str()));
        std::string want = who.substr(1);
        std::replace(want.begin(), want.end(), '_', ' ');
        acts.push_back({at, [&app, &snap, &broken, focus_tile, name = want](int t) {
                            int r = 0, c = 0;
                            auto same = [&name](const char* s) { return name == s; };
                            if (snap && section_find(app.hub().model(), *snap, same, r, c)) {
                                focus_tile(app.hub(), r, c, t);
                                return;
                            }
                            fprintf(stderr, "funeos: shot pick %s not found\n", name.c_str());
                            broken = true;
                        }});
        return at + 120;
    };
    auto move = [&](int at, size_t i, std::function<ListView&()> pane, std::function<void()> redraw) {
        std::string how = f.size() > i ? f[i] : "";
        if (how.empty() || how[0] != '@')
            return knob(at, num(i, 0));
        acts.push_back({at, [how, pane, redraw](int t) {
                            ListView& l = pane();
                            const ListModel* m = l.model();
                            bool row_n = how.size() > 1 && how[1] >= '0' && how[1] <= '9';
                            int n = m ? m->count() : 0, r = how == "@end" ? n - 1 : row_n ? atoi(how.c_str() + 1) : -1;
                            std::string title = how.substr(1);
                            std::replace(title.begin(), title.end(), '_', ' ');
                            if (r < 0 && (how[1] != '#' || how.size() > 2))
                                r = list_find(m, [&](const Row& row, const std::string& no) {
                                    bool cell = std::any_of(row.cells, row.cells + row.ncells,
                                                            [&](const Cell& c) { return c.title == title; });
                                    return how[1] == '#' ? no == how.substr(2) : row.primary == title || cell;
                                });
                            if (r < 0 || r >= n) {
                                fprintf(stderr, "funeos: shot focus %s not found\n", how.c_str());
                                return;
                            }
                            l.set_focus(r, 0, t, false);
                            l.scroll().set(how == "@end" ? l.scroll().limit()
                                                         : std::min<pos64>(l.row_top(r), l.scroll().limit()));
                            redraw();
                        }});
        return at + 120;
    };
    auto detail = [&](int pivot, const std::string& who) {
        enter_hub(pivot);
        int at = pick(2600, who);
        key(at + 200, Ev::KnobSelect);
        return at + 200;
    };
#ifndef FD_ALSA
    auto lybg_play = [&](const std::vector<std::string>& dirs) {
        std::vector<uint32_t> list;
        for (const std::string& dir : dirs) {
            std::string pre = "lybg/" + dir + "/";
            PathRec pr;
            uint32_t i = 0;
            while (snap && i < snap->tracks() && !(snap->path(i, pr) && pr.path.compare(0, pre.size(), pre) == 0))
                i++;
            if (!snap || i >= snap->tracks()) {
                fprintf(stderr, "funeos: shot: no track under %s\n", pre.c_str());
                broken = true;
                continue;
            }
            list.push_back(i);
        }
        acts.push_back({500, [&player, list](int) { player.play(list, 0, PlayIntent::InOrder); }});
        acts.push_back({1200, [&app](int t) { app.open_now_playing(t); }});
        return 2400;
    };
    auto full_strip = [&](bool percent, bool volume, bool link) {
        Prefs pr = shot_prefs.get();
        pr.battery_percent = percent;
        pr.status_volume = volume;
        if (volume)
            player.set_volume(255, 0);
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
        if (board::kHasWifi) {
            app.set_wifi(&shot_wifi_send);
            acts.push_back({500, [&app](int t) { app.wifi_model(shot_wifi("list"), t); }});
        }
        acts.push_back({500, [&app](int) { app.shot_bt_glyph(); }});
        if (link)
            acts.push_back({500, [&app](int) { app.shot_link_glyph(); }});
    };
#endif
    auto now_playing = [&](int pivot, int detents) {
        enter_hub(pivot);
        int at = knob(2600, detents);
        key(at + 200, Ev::KnobSelect);
        key(at + 1200, Ev::KnobSelect);
        return at + 1400;
    };
    auto two_tracks = [&](const char* what, uint32_t& ta, uint32_t& tb) {
        auto plain = [&](uint32_t i) {
            std::string a = snap->str(snap->track(i).artist);
            return !a.empty() && a.find_first_of(",/;&") == std::string::npos;
        };
        ta = tb = kNone;
        for (uint32_t i = 0; snap && i < snap->tracks() && tb == kNone; i++) {
            if (!plain(i))
                continue;
            if (ta == kNone)
                ta = i;
            else if (snap->track(i).album != snap->track(ta).album &&
                     snap->str(snap->track(i).artist) != snap->str(snap->track(ta).artist))
                tb = i;
        }
        if (tb == kNone)
            fprintf(stderr, "funeos: shot %s found no two artists\n", what);
        return tb != kNone;
    };
    auto push_second = [&](int when, uint32_t tb) {
        acts.push_back({when, [&art, &snap, tb](int) {
                            std::vector<uint8_t> jpg;
                            if (tb != kNone &&
                                read_file(env("FUNEOS_SHOT_BACKDROP2", ""), jpg, (size_t)proto::imgMaxBytes) &&
                                !shot_push(art, snap->str(snap->track(tb).artist), jpg))
                                fprintf(stderr, "funeos: shot backdrop next push failed\n");
                        }});
    };
    auto eq_walk = [&](int at, const std::string& how, std::function<int()> output) {
        if (!how.empty() && how != "t5")
            acts.push_back({at - 20, [&app](int t) {
                                EqPane* q = app.eq_pane();
                                for (int i = 0; q && i < (int)q->rows().size(); i++)
                                    if (q->rows()[(size_t)i].kind == EqPane::ERow::Mode)
                                        q->list().set_focus(i, 0, t, false);
                            }});
        bool rename = how == "rename" || how == "renamed" || how == "taken";
        bool cw = how == "file" || how == "bands" || how == "addband" || how == "fullbands" || how == "save" ||
                  how == "saved" || how == "delete" || rename;
        bool fit = how == "importing" || how == "imported", imp = how == "import" || how == "importfound" || fit;
        bool picker = how == "type" || how == "typestep";
        bool field = how == "edit" || how == "fieldedit";
        if (cw || picker || how == "custom" || how == "band" || field || how == "export") {
            at = knob(at, 1) + 120;
            key(at, Ev::KnobSelect);
            key(at + 120, cw ? Ev::KnobCcw : Ev::KnobCw);
            key(at + 600, Ev::KnobSelect);
            at += 600;
        }
        if (picker || how == "band" || field) {
            at = knob(at + 600, 6);
            key(at, Ev::KnobSelect);
        }
        if (picker) {
            key(at + 600, Ev::KnobSelect);
            at += 600;
        }
        if (how == "typestep") {
            key(at + 600, Ev::KnobCw);
            at += 600;
        }
        if (how == "named")
            acts.push_back({at, [&app, output](int t) {
                                EqStore& st = app.eq_store();
                                for (int i = 0; i < 5000 && st.listing(); i++) {
                                    usleep(1000);
                                    app.tick(t);
                                }
                                for (const auto& c : st.profile_choices(output()))
                                    if (c.first != "off" && c.first != "custom" && c.first != "default") {
                                        st.set_profile(output(), c.first, t);
                                        break;
                                    }
                                app.shot_eq_changed(t);
                            }});
        if (imp) {
            acts.push_back({at, [&app, output](int t) {
                                EqStore& st = app.eq_store();
                                while (st.listing()) {
                                    usleep(1000);
                                    app.tick(t);
                                }
                                EqSnap s = st.snapshot(output());
                                s.key = "custom";
                                st.restore(output(), s, t);
                                app.shot_eq_changed(t);
                            }});
            at = knob(at + 600, 4);
            key(at, Ev::KnobSelect);
        }
        if (fit) {
            at += 600;
            key(at, Ev::KnobSelect);
        }
        if (how == "gimport") {
            acts.push_back({at, [&app, output](int t) {
                                EqStore& st = app.eq_store();
                                for (int i = 0; i < 5000 && st.listing(); i++) {
                                    usleep(1000);
                                    app.tick(t);
                                }
                                st.set_mode(output(), true, t);
                            }});
            at = knob(at + 600, 2);
            key(at, Ev::KnobSelect);
        }
        if (how == "export") {
            at = knob(at + 600, 3);
            key(at, Ev::KnobSelect);
            acts.push_back({at + 100, [&app](int t) {
                                for (int i = 0; i < 5000 && app.eq_store().exporting(); i++) {
                                    usleep(1000);
                                    app.tick(t);
                                }
                            }});
            at += 100;
        }
        if (how == "imported") {
            acts.push_back({at + 600, [&app](int t) {
                                shot_fit_go = true;
                                while (!app.eq_store().importing().empty()) {
                                    usleep(1000);
                                    app.tick(t);
                                }
                            }});
            at += 600;
        }
        if (how == "bands" || how == "addband")
            at = knob(at + 600, 5);
        if (how == "addband")
            key(at, Ev::KnobSelect);
        if (how == "save" || how == "saved" || how == "delete" || rename)
            at = knob(at + 600, 1);
        if (how == "saved" || how == "delete" || rename)
            key(at, Ev::KnobSelect);
        if (how == "delete")
            key(at += 600, Ev::KnobSelect);
        if (rename) {
            at = knob(at + 600, 1);
            key(at, Ev::KnobSelect);
            at += 600;
        }
        if (how == "renamed" || how == "taken") {
            for (int i = 0; i < 8; i++)
                at = flick(at, Keyboard::Delete, KbDir::Tap, true);
            at = type(at, how == "taken" ? "Demo Headphone" : "Warm");
            at = flick(at, Keyboard::Done, KbDir::Tap, true) + 600;
        }
        if (how == "fullbands") {
            acts.push_back({at + 600, [&app, output](int t) {
                                for (int b = 1; b < fa::kEqStageBands; b++)
                                    app.eq_store().add_band(output(), t);
                                app.shot_eq_changed(t);
                            }});
            at = knob(at + 720, 14);
        }
        if (how == "edit") {
            at = knob(at + 600, 2);
            key(at, Ev::KnobSelect);
            key(at + 120, Ev::KnobCw);
            tab(at + 240, Ev::Next, true);
            at += 240;
        }
        if (how == "fieldedit") {
            at = knob(at + 600, 1);
            key(at, Ev::KnobSelect);
        }
        if (how == "pick" || how == "modepick") {
            if (how == "pick")
                at = knob(at, 1) + 120;
            key(at, Ev::KnobSelect);
            key(at + 600, Ev::KnobCw);
            at += 600;
        }
        if (how == "goff") {
            key(at, Ev::KnobSelect);
            key(at + 120, Ev::KnobCw);
            key(at + 600, Ev::KnobSelect);
            at += 1200;
        }
        bool named = how == "gsave" || how == "gnamed";
        if (how == "graphic" || how == "gband" || how == "gtop" || how == "gpreset" || named) {
            key(at, Ev::KnobSelect);
            key(at + 120, Ev::KnobCw);
            key(at + 600, Ev::KnobSelect);
            at = knob(at + 1200, 1) + 120;
            key(at, Ev::KnobSelect);
            key(at + 120, Ev::KnobCcw);
            key(at + 600, Ev::KnobSelect);
            at += 1200;
            acts.push_back({at, [&app, output](int t) {
                                static const int kCurve[fa::kEqStageBands] = {40, 30, 15, 0, -10, -10, 0, 15, 30, 45};
                                for (int b = 0; b < fa::kEqStageBands; b++)
                                    for (int k = 0; k < std::abs(kCurve[b]); k++)
                                        app.eq_store().step_gain(output(), b, kCurve[b] > 0 ? 1 : -1, false, t);
                            }});
            at += 120;
        }
        if (named)
            at = knob(at + 600, 1);
        if (how == "gnamed")
            key(at, Ev::KnobSelect);
        if (how == "gband" || how == "gtop") {
            at = knob(at + 600, how == "gtop" ? 12 : 5) + 120;
            key(at, Ev::KnobSelect);
            key(at + 120, Ev::KnobCw);
            at += 120;
        }
        if (how == "gpreset") {
            key(at + 600, Ev::KnobSelect);
            key(at + 720, Ev::KnobCw);
            at += 720;
        }
        return at;
    };
    auto eq_type = [&](int at, const std::string& how, std::function<EqPane*()> pane) {
        using R = EqPane::ERow;
        auto focus = [&](int when, R::Kind k, EqField fl, int band) {
            acts.push_back({when, [&app, pane, k, fl, band](int t) {
                                EqPane* q = pane();
                                for (int i = 0; q && i < (int)q->rows().size(); i++) {
                                    const R& r = q->rows()[(size_t)i];
                                    if (r.kind == k && (k != R::Sub || r.field == fl) && r.band == band) {
                                        q->list().set_focus(i, 0, t, false);
                                        q->list().ensure_visible(t);
                                        q->list().scroll().set(q->list().scroll().target());
                                        break;
                                    }
                                }
                            }});
        };
        bool sub = how == "freq" || how == "freqtyped" || how == "offgrid" || how == "gain" || how == "q";
        if (how == "graphic" || how == "lift") {
            at = eq_walk(at, "graphic", [pane] { return pane()->output(); });
            focus(at + 600, R::Gain, EqField::Gain, how == "lift" ? fa::kEqStageBands - 1 : 2);
        } else {
            at = eq_walk(at, "custom", [pane] { return pane()->output(); });
            if (how == "wide")
                acts.push_back({at + 300, [&app, pane](int t) {
                                    int o = pane()->output();
                                    app.eq_store().set_band(o, 0, EqField::Type, 2, t);
                                    app.eq_store().set_band(o, 0, EqField::Freq, 12345000, t);
                                    app.eq_store().set_band(o, 0, EqField::Gain, -240, t);
                                    app.eq_store().set_band(o, 0, EqField::Q, 1000, t);
                                    app.shot_eq_changed(t);
                                }});
            focus(at + 600, R::Band, EqField::Type, 0);
            if (sub || how == "wide")
                key(at + 700, Ev::KnobSelect);
            else
                focus(at + 1200, R::Preamp, EqField::Type, -1);
            if (sub)
                for (int i = 0, n = how == "gain" ? 2 : how == "q" ? 3 : 1; i < n; i++)
                    key(at + 1200 + i * 30, Ev::KnobCw);
        }
        at += 1300;
        if (how == "wide")
            return at;
        if (sub) {
            acts.push_back({at, [&app](int t) { app.shot_row_keyboard(t); }});
            at += 800;
        } else if (how == "numtap" || how == "numearly") {
            key(at, Ev::KnobSelect);
            std_tap(at + (how == "numtap" ? 900 : 120), tok::edge + fx_int(24), tok::overlayRingY);
            at += 1700;
        } else {
            acts.push_back({at, [&app](int t) { app.open_sheet(t); }});
            at += 600;
            if (how == "sheet" || how == "graphic")
                return at;
            key(at, Ev::KnobSelect);
            at += 800;
        }
        if (how == "freqtyped" || how == "offgrid" || how == "refused") {
            for (int i = 0; i < 4; i++)
                at = flick(at, Keyboard::Delete, KbDir::Tap, true);
            for (char c : std::string(how == "refused" ? "5" : how == "offgrid" ? "1234" : "2400"))
                at = flick(at, c - '0', KbDir::Tap, true);
        }
        if (how == "offgrid" || how == "refused")
            at = flick(at, Keyboard::Done, KbDir::Tap, true) + (how == "offgrid" ? 1200 : 200);
        if (how == "lift")
            flick(at, Keyboard::Done, KbDir::Tap, true);
        return at;
    };
    if (kind == "stream") {
        std::string how = f.size() > 2 ? f[2] : "rest";
        int at = 1000;
        fx ix = home_lay().text_x + fx_int(20), iy = home_lay().first - tok::homeBarTop + home_lay().pitch * 3 / 2;
        if (how == "end") {
            at = knob(1000, 6);
        } else if (how == "page") {
            at = knob(1000, 1);
            key(at, Ev::KnobSelect);
        } else if (how == "fling") {
            at = drag(1000, 150, 250, line(150, 250, 150, 205, 3));
        } else if (how == "flingback") {
            at = knob(1000, 6) + 600;
            at = drag(at, 150, 150, line(150, 150, 150, 195, 3));
        } else if (how == "press") {
            acts.push_back({1000, [&app, ix, iy](int t) { app.event({Ev::TouchDown, t, ix, iy}, t); }});
        } else if (how == "rowheld" || how == "rowkey") {
            at = knob(1000, 1);
            key(at, Ev::KnobSelect);
            at += 1800;
            if (how == "rowkey")
                acts.push_back({at, [&app](int t) { app.event({Ev::SelectDown, t}, t); }});
            else
                acts.push_back({at, [&app](int t) {
                                    const ListView& l = app.stream_page().pane();
                                    fx y = (fx)((pos64)l.top() + l.row_top(l.focus_row()) - l.offset() +
                                                l.row_h(l.focus_row()) / 2);
                                    app.event({Ev::TouchDown, t, canvas_w() / 2, y}, t);
                                }});
        } else if (how == "toastfling") {
            tap(1000, fx_int(20), fx_int(30));
            at = drag(1300, 150, 250, line(150, 250, 150, 205, 3));
        }
        end = at + num(1, 1000);
    } else if (kind == "apps") {
        std::string how = f.size() > 2 ? f[2] : "rows";
        bool walk = how != "home" && how != "homeempty" && how != "homecases" && how != "linkask";
        bool stay = how == "linkask" || how == "homeempty" || (how == "home" && !shot_prefs.get().apps);
        int at = stay ? 1000 : knob(1000, home_at("apps")) + 120;
        if (walk) {
            key(at, Ev::KnobSelect);
            if (how != "open")
                at += 1800;
        }
        if (how == "empty") {
            acts.push_back({at, [&app](int t) { app.apps_model(AppsModel{}, t); }});
            at += 800;
        }
        auto pick = [&](int row) {
            if (row > 0)
                at = knob(at, row) + 300;
            key(at, Ev::KnobSelect);
            at += 800;
        };
        if (how == "removeplaying")
            acts.push_back({500, [&player](int) {
                                TrackView v;
                                v.path = svc_track_path("tidal", 1);
                                v.service = "tidal";
                                v.kind = RemoteKind::Service;
                                v.title = "Low Sun";
                                v.artist = "Harbor";
                                v.artists = {"Harbor"};
                                v.dur_ms = 245000;
                                player.play({player.remote().add(RemoteKind::Service, v)}, 0, PlayIntent::InOrder);
                            }});
        if (how == "streamtoast")
            pick(0);
        if (how == "stopped" || how == "resetask" || how == "resetasklong")
            pick(2);
        else if (how == "newer")
            pick(6);
        else if (how == "install" || how == "longname")
            pick(4);
        else if (how == "update")
            pick(5);
        else if (how == "many")
            at = knob(at, 8) + 600;
        else if (how == "installing" || how == "offer" || how == "rowtap")
            at = knob(at, 4) + 600;
        else if (how == "rowkey")
            at = knob(at, 1) + 600;
        else if (how == "updating" || how == "prefsbad")
            at = knob(at, 2) + 600;
        if (how == "remove" || how == "clear" || how == "helpersheet" || how == "removeplaying") {
            if (how == "remove" || how == "clear")
                at = knob(at, 1) + 300;
            acts.push_back({at, [&app](int t) { app.open_sheet(t); }});
            at += 800;
            if (how == "clear")
                at = knob(at, 1) + 300;
            if (how != "helpersheet") {
                key(at, Ev::KnobSelect);
                at += 800;
            }
        }
        if (how == "sheet" || how == "resetsheet" || how == "sheetrows") {
            at = knob(at, how == "resetsheet" ? 2 : 1) + 300;
            acts.push_back({at, [&app](int t) { app.open_sheet(t); }});
            at += 800;
            if (how == "sheetrows") {
                at += 400;
                acts.push_back({at, [&app](int t) {
                                    AppsModel m = app.apps();
                                    if (!m.rows.empty())
                                        m.rows.front().word = "morning lark";
                                    app.apps_model(m, t);
                                }});
                key(at + 600, Ev::KnobCw);
            }
        } else if (how == "installerror") {
            acts.push_back({at, [&app](int t) {
                                AppsDone d;
                                d.id = "maze";
                                d.name = "MAZE";
                                d.word = "signature";
                                app.apps_done(d, t);
                            }});
            at += 800;
        } else if (how == "rowkey") {
            acts.push_back({at, [&app](int t) { app.event({Ev::SelectDown, t}, t); }});
        } else if (how == "rowtap") {
            auto touch = [&app](Ev k, int t) {
                const ListView& l = app.apps_page().pane();
                fx y = (fx)((pos64)l.top() + l.row_top(l.focus_row()) - l.offset() + l.row_h(l.focus_row()) / 2);
                app.event({k, t, canvas_w() / 2, y}, t);
            };
            acts.push_back({at, [touch](int t) { touch(Ev::TouchDown, t); }});
            acts.push_back({at + 50, [touch](int t) { touch(Ev::TouchUp, t); }});
            at += 50;
        } else if (how == "pushed" || how == "pushedcases") {
            bool cases = how == "pushedcases";
            acts.push_back({at, [&app, cases](int t) {
                                AppsDone d;
                                d.id = cases ? "echecs" : "tanks";
                                d.name = cases ? "Échecs de Zoë" : "TANKS";
                                d.ok = true;
                                d.link = true;
                                app.apps_done(d, t);
                            }});
            at += 800;
        }
        if (how == "back")
            acts.push_back({at, [&app](int t) { app.back(t); }});
        if (how == "close")
            key(at, Ev::KnobDouble);
        end = at + num(1, 500);
    } else if (kind == "svcpage") {
        std::string how = f.size() > 2 ? f[2] : "rows";
        bool clear = how == "clear" || how == "longclear" || how == "notinfwclear";
        int at = 1000;
        if (how == "settings" || how == "settingsoff") {
            at = knob(1000, how == "settings" ? 6 : 5) + 120;
            key(at, Ev::KnobSelect);
            at += 1800;
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::Streaming, t); }});
            at += 600;
        } else if (how.compare(0, 4, "home") != 0) {
            at = knob(1000, 1);
            key(at, Ev::KnobSelect);
            at += 1800;
            if (how == "manyend")
                at = knob(at, 7) + 600;
            if (how == "notinfwclear")
                at = knob(at, 1) + 300;
            if (how == "sheet" || clear) {
                acts.push_back({at, [&app](int t) { app.open_sheet(t); }});
                at += 800;
            }
            if (how == "keys" || how == "keyslong") {
                acts.push_back({at, [&app, how](int t) { app.stream_model(shot_keys(how), t); }});
                at += 800;
            }
            if (clear) {
                key(at, Ev::KnobSelect);
                at += 800;
            }
        }
        end = at + num(1, 500);
    } else if (kind == "svcbrowse") {
        std::string how = f.size() > 2 ? f[2] : "hub";
        int at = 1000;
        auto pivot = [&](int p) {
            acts.push_back({at, [&app, p](int t) { app.svc_page().switch_pivot(p, t); }});
            at += 800;
        };
        if (how.compare(0, 3, "set") == 0) {
            if (board::kHasWifi) {
                app.set_wifi(&shot_wifi_send);
                acts.push_back({500, [&app](int t) { app.wifi_model(shot_wifi("list"), t); }});
            }
            at = knob(1000, how == "setoff" ? 5 : 6);
            key(at, Ev::KnobSelect);
            at += 1800;
            acts.push_back({at, [&app](int t) {
                                app.settings_page().switch_pivot((int)SettingsPage::Pivot::Connect, t);
                                app.settings_page().land();
                            }});
            at += 300;
            SettingsPage::Key fk = how == "setoff" ? SettingsPage::Key::Streaming : SettingsPage::Key::Service;
            acts.push_back({at, [&app, fk](int t) { app.settings_page().focus_on(fk, t); }});
            at += 500;
            if (how != "set" && how != "setout" && how != "setoff") {
                key(at, Ev::KnobSelect);
                at += 800;
            }
            for (int i = 0; i < (how == "setvalue" ? 1 : how == "setclear" ? 2 : 0); i++) {
                acts.push_back({at, [&app](int t) { app.event({Ev::KnobCw, t}, t); }});
                at += 300;
            }
            if (how == "setvalue" || how == "setclear") {
                key(at, Ev::KnobSelect);
                at += 800;
            }
        } else if (how == "rowsheet" || how.compare(0, 5, "phone") == 0) {
            if (how != "rowsheet") {
                LinkHello lh;
                lh.board = board::kName;
                lh.version = FUNEOS_VERSION;
                link = std::make_unique<LinkServer>(app, lh, [&link_t] { return LinkTime{link_t, link_t}; });
                link->set_svc(&shot_link_svc);
                app.set_link(link.get());
                if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, phone.fd) == 0) {
                    link->open(phone.fd[0], kLinkDevDevice, false, 0);
                    namespace h = proto::tag::HELLO;
                    LinkWriter w;
                    w.u32(h::magic, (uint32_t)proto::magic)
                        .u16(h::major, (uint16_t)proto::major)
                        .u16(h::minor, (uint16_t)proto::minor)
                        .u64(h::features, 1ull << proto::feature::svcLogin);
                    phone.send(proto::msg::HELLO, proto::flagWant, 1, w);
                    link->poll(0);
                    phone.drain();
                }
            }
            at = knob(1000, 1);
            key(at, Ev::KnobSelect);
            at += 1800;
            acts.push_back({at, [&app](int t) { app.open_sheet(t); }});
            at += 800;
            if (how.compare(0, 10, "phonestart") == 0) {
                acts.push_back({at, [&app, how](int t) {
                                    app.svc_note(SvcNote{"tidal", SvcLogout::Dropped, false, how != "phonestartcode",
                                                         SvcNoteKind::PhoneLogin},
                                                 t);
                                    app.svc_model(shot_svc_views(how, true), t);
                                }});
                at += 1800;
            } else if (how != "rowsheet" && how != "phonesheet") {
                acts.push_back({at, [&app](int t) { app.event({Ev::KnobCw, t}, t); }});
                at += 300;
                key(at, Ev::KnobSelect);
                at += 1800;
                acts.push_back({at, [&app, how](int t) { app.svc_model(shot_svc_views(how, true), t); }});
                at += how == "phoneexpired" ? 1500 : 400;
            }
        } else if (how.compare(0, 7, "dlsheet") == 0 || how.compare(0, 7, "dltoast") == 0) {
            at = knob(1000, 1);
            key(at, Ev::KnobSelect);
            at += 1800;
            key(at, Ev::KnobSelect);
            at += 1800;
            if (how == "dlsheetalbum")
                pivot(1);
            else if (how == "dlsheetold")
                pivot(3);
            int moves = how == "dlsheetfailed" ? 1 : how == "dlsheetbelow" ? 2 : how == "dlsheetold" ? 4 : 0;
            for (int i = 0; i < moves; i++) {
                acts.push_back({at, [&app](int t) { app.event({Ev::KnobCw, t}, t); }});
                at += 300;
            }
            acts.push_back({at, [&app](int t) { app.open_sheet(t); }});
            at += 800;
            for (int i = 0; how.compare(0, 7, "dltoast") == 0 && i < 3; i++) {
                acts.push_back({at, [&app](int t) { app.event({Ev::KnobCw, t}, t); }});
                at += 300;
            }
            if (how.compare(0, 7, "dltoast") == 0) {
                key(at, Ev::KnobSelect);
                at += 800;
            }
        } else if (how == "dlremovesheet" || how == "dlremoveall" || how.compare(0, 7, "signout") == 0 ||
                   how == "clearing") {
            at = knob(1000, 1);
            key(at, Ev::KnobSelect);
            at += 1800;
            if (how != "clearing") {
                acts.push_back({at, [&app](int t) { app.open_sheet(t); }});
                at += 800;
            }
            for (int i = 0; how == "dlremoveall" && i < 2; i++) {
                acts.push_back({at, [&app](int t) { app.event({Ev::KnobCw, t}, t); }});
                at += 300;
            }
            if (how == "dlremoveall" || (how.compare(0, 7, "signout") == 0 && how != "signoutflight")) {
                key(at, Ev::KnobSelect);
                at += 800;
            }
            if (how == "signoutswap") {
                acts.push_back({at, [&app](int t) { app.svc_note(SvcNote{"tidal", SvcLogout::Dropped, true}, t); }});
                at += 800;
            }
            if (how == "signoutfailed") {
                acts.push_back({at, [&app](int t) { app.svc_note(SvcNote{"tidal", SvcLogout::Failed}, t); }});
                at += 800;
            }
        } else if (how == "resetsheet" || how == "resetask" || how == "resetasklong") {
            at = knob(1000, 1);
            key(at, Ev::KnobSelect);
            at += 1800;
            acts.push_back({at, [&app](int t) { app.open_sheet(t); }});
            at += 800;
            if (how != "resetsheet") {
                key(at, Ev::KnobSelect);
                at += 800;
            }
        } else if (how.compare(0, 5, "sheet") == 0) {
            at = knob(1000, 1);
            key(at, Ev::KnobSelect);
            at += 1800;
            key(at, Ev::KnobSelect);
            at += 1800;
            if (how == "sheetalbum" || how == "sheetalbumtrack" || how == "sheetfail")
                pivot(1);
            else if (how == "sheetartist" || how == "sheetartistsong")
                pivot(2);
            else if (how == "sheetplaylist" || how == "sheetmix")
                pivot(3);
            if (how == "sheetalbumtrack" || how == "sheetartist" || how == "sheetartistsong") {
                key(at, Ev::KnobSelect);
                at += 1800;
            }
            if (how == "sheetartistsong") {
                acts.push_back({at, [&app](int t) { app.svc_artist().switch_pivot(1, t); }});
                at += 800;
            }
            int moves = how == "sheettrack"                                ? 2
                        : how == "sheetmix"                                ? 5
                        : how == "sheetartist" || how == "sheetartistsong" ? 3
                        : how == "sheetalbumtrack"                         ? 1
                                                                           : 0;
            for (int i = 0; i < moves; i++) {
                acts.push_back({at, [&app](int t) { app.event({Ev::KnobCw, t}, t); }});
                at += 300;
            }
            acts.push_back({at, [&app](int t) { app.open_sheet(t); }});
            at += 800;
            if (how == "sheetfail") {
                key(at, Ev::KnobSelect);
                at += 800;
            }
        } else {
            if (how == "dlopenhold" && board::kHasWifi) {
                app.set_wifi(&shot_wifi_send);
                acts.push_back({500, [&app](int t) { app.wifi_model(shot_wifi("list"), t); }});
            }
            at = knob(1000, 1);
            key(at, Ev::KnobSelect);
            at += 1800;
            key(at, Ev::KnobSelect);
            at += 1800;
            if (how.compare(0, 5, "login") == 0) {
                acts.push_back({at, [&app, how](int t) { app.svc_model(shot_svc_views(how, true), t); }});
                at += how == "loginexpired" ? 1500 : 400;
            } else if (how == "fetchplay") {
                pivot(1);
                acts.push_back({at, [&app](int t) { app.open_sheet(t); }});
                at += 800;
                key(at, Ev::KnobSelect);
            } else if (how == "albums" || how == "album" || how == "albumlong" || how == "albumtap") {
                pivot(1);
                if (how != "albums") {
                    key(at, Ev::KnobSelect);
                    at += 1800;
                }
                if (how == "albumtap") {
                    auto pt = std::make_shared<std::pair<fx, fx>>(0, 0);
                    acts.push_back({at, [&app, pt, on_land](int t) {
                                        const ListView& l = app.svc_album().pane();
                                        pt->first = canvas_w() / 2;
                                        pt->second = (fx)((pos64)l.top() - l.offset() + l.row_h(0) / 2);
                                        if (on_land)
                                            app.shot_leave_restart();
                                        app.event({Ev::TouchDown, t, pt->first, pt->second}, t);
                                    }});
                    acts.push_back(
                        {at + 50, [&app, pt](int t) { app.event({Ev::TouchUp, t, pt->first, pt->second}, t); }});
                }
            } else if (how == "artists" || how == "artist" || how == "artistsongs") {
                pivot(2);
                if (how != "artists") {
                    key(at, Ev::KnobSelect);
                    at += 1800;
                }
                if (how == "artistsongs") {
                    acts.push_back({at, [&app](int t) { app.svc_artist().switch_pivot(1, t); }});
                    at += 800;
                }
            } else if (how == "playlists" || how == "node" || how == "playlistsdiv") {
                pivot(3);
                if (how == "node") {
                    key(at, Ev::KnobSelect);
                    at += 800;
                }
                if (how == "playlistsdiv") {
                    acts.push_back({at, [&app](int t) {
                                        ListView& l = app.svc_page().pane();
                                        const ListModel* m = l.model();
                                        for (int r = 0; m && r < m->count(); r++) {
                                            Row row;
                                            m->fill(r, row);
                                            if (row.kind == Row::Divider) {
                                                l.set_focus(r, 0, t, false);
                                                l.ensure_visible(t);
                                                app.svc_page().invalidate();
                                                return;
                                            }
                                        }
                                        fprintf(stderr, "funeos: shot: no divider row on the service playlists\n");
                                    }});
                    at += 1000;
                }
            } else if (how == "search" || how == "searchkb" || how == "searchhits" || how == "searchnone") {
                pivot(4);
                if (how == "searchkb") {
                    key(at, Ev::KnobSelect);
                    at += 800;
                } else if (how == "searchhits" || how == "searchnone") {
                    std::string q = how == "searchhits" ? "night" : "zz";
                    acts.push_back({at, [&app, q](int t) { app.svc_page().search(q, t); }});
                    at += 800;
                }
            }
        }
        end = at + num(1, 500);
        for (int t = 0; t <= end; t += 50)
            acts.push_back({t, [&app, &shot_svc](int at) {
                                for (const SvcPageReply& r : shot_svc.take())
                                    app.svc_page_reply(r, at);
                                for (const SvcActReply& r : shot_svc.take_acts())
                                    app.svc_act_reply(r, at);
                            }});
    } else if (fx_kind && (f.size() > 2 && (f[2] == "settings" || f[2] == "quality"))) {
        if (board::kHasWifi) {
            app.set_wifi(&shot_wifi_send);
            acts.push_back({500, [&app](int t) { app.wifi_model(shot_wifi("list"), t); }});
        }
        int at = knob(1000, 6);
        key(at, Ev::KnobSelect);
        at += 1800;
        acts.push_back({at, [&app](int t) {
                            app.settings_page().switch_pivot((int)SettingsPage::Pivot::Connect, t);
                            app.settings_page().land();
                        }});
        at += 300;
        acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::Service, t); }});
        at += 500;
        key(at, Ev::KnobSelect);
        at += 800;
        if (f[2] == "quality") {
            acts.push_back({at, [&app](int t) { app.event({Ev::KnobCw, t}, t); }});
            at += 300;
            key(at, Ev::KnobSelect);
            at += 800;
        }
        end = at + num(1, 500);
    } else if (fx_kind && f.size() > 2 && (f[2] == "qp" || f[2] == "history")) {
        seed("full");
        std::string title = "A " + shot_fx.name + " Song Title Long Enough To Clip At The Right Edge";
        marks.played(shot_hist.add(0x5a11, title, "Low Sun", ""));
        for (uint32_t i = 0; snap && i < 2 && i < snap->tracks(); i++)
            marks.played(snap->track(i).id);
        std::string art = "c:00000010-0000-4000-8000-000000000010";
        uint64_t harbor = shot_hist.add(0x5a10, "Signal Waters", "Quiet Harbor", art);
        marks.played(harbor);
        if (f.size() > 3 && f[3] == "kana")
            marks.played(shot_hist.add(0x5a12, "\u304B\u3099\u3063\u3053\u3046\u306E\u30AB\u3099\u30A4\u30C8\u3099",
                                       "\u307B\u309A\u3063\u3075\u309A\u3059", ""));
        else if (f.size() > 3 && f[3] == "kananfc")
            marks.played(shot_hist.add(0x5a12, "\u304C\u3063\u3053\u3046\u306E\u30AC\u30A4\u30C9",
                                       "\u307D\u3063\u3077\u3059", ""));
        if (f[2] == "qp") {
            std_tap(1000, peek_x, peek_y);
            end = 2050 + num(1, 500);
            if (num(3, 0) > 0)
                end = knob(1600, num(3, 0)) + num(1, 500);
        } else {
            if (f.size() > 3 && f[3] == "play")
                acts.push_back({900, [&player, &shot_hist, harbor](int) {
                                    if (const TrackView* v = shot_hist.view(harbor))
                                        player.play({player.remote().add(RemoteKind::Service, *v)}, 0,
                                                    PlayIntent::InOrder);
                                }});
            int at = knob(1000, 4) + 120;
            key(at, Ev::KnobSelect);
            end = at + 1800 + num(1, 500);
        }
    } else if (fx_kind) {
        std::string how = f.size() > 2 ? f[2] : "favorites";
        shot_svc.heart = how == "dllockedalbum" ? "dllocked" : how;
        bool heart = how.compare(0, 7, "npheart") == 0;
        int at = knob(1000, 1);
        key(at, Ev::KnobSelect);
        at += 1800;
        if (how != "dlremoveall") {
            key(at, Ev::KnobSelect);
            at += 1800;
        }
        auto fx_pivot = [&shot_fx](const std::string& node, bool local) {
            for (size_t i = 0; i < shot_fx.pivots.size(); i++)
                if (local ? shot_fx.pivots[i].local : shot_fx.pivots[i].node == node)
                    return (int)i;
            return -1;
        };
        const std::pair<const char*, const char*> pivots[] = {
            {"albums", "albums"},         {"album", "albums"},        {"artists", "artists"}, {"artist", "artists"},
            {"artistsongs", "artists"},   {"playlists", "playlists"}, {"playlist", "playlists"}, {"mixes", "mixes"},
            {"mix", "mixes"},             {"search", "search"},       {"artistring", "artists"},
            {"artistringkey", "artists"}, {"artistkey", "artists"},   {"mixkey", "mixes"}, {"albumskey", "albums"}};
        for (const auto& p : pivots)
            if (how == p.first) {
                int n = fx_pivot(p.second, false);
                if (n < 0) {
                    fprintf(stderr, "funeos: shot: %s: no %s pivot\n", screen.c_str(), p.second);
                    return 2;
                }
                acts.push_back({at, [&app, n](int t) { app.svc_page().switch_pivot(n, t); }});
                at += 800;
            }
        bool artist = how == "artistring" || how == "artistringkey" || how == "artistkey";
        if (how == "album" || how == "artist" || how == "artistsongs" || how == "playlist" || how == "mix" || artist ||
            how == "mixkey") {
            key(at, Ev::KnobSelect);
            at += 1800;
        }
        bool dl = how == "downloads" || how.compare(0, 2, "dl") == 0;
        if (dl)
            shot_svc.how = how;
        if (dl && how != "dloffline" && how != "dlremoveall" && how != "dltoast") {
            int n = fx_pivot("", true);
            if (n < 0) {
                fprintf(stderr, "funeos: shot: %s: no local pivot\n", screen.c_str());
                return 2;
            }
            acts.push_back({at, [&app, n](int t) { app.svc_page().switch_pivot(n, t); }});
            at += 800;
        }
        int rows = how == "dlsheet" || how == "dlsheetalbum" || how == "dlalbum" || how == "dlplaylist" ? 1
                   : how == "dlsheetfailed"                                                             ? 4
                   : how == "dllocked6" || how == "dlother6" || how == "dllockedalbum"                  ? 6
                   : how == "dlend"                                                                     ? 16
                                                                                                        : 0;
        for (int i = 0; i < rows; i++) {
            acts.push_back({at, [&app](int t) { app.event({Ev::KnobCw, t}, t); }});
            at += 300;
        }
        if (how == "dlalbum" || how == "dlplaylist" || how == "dllockedalbum") {
            key(at, Ev::KnobSelect);
            at += 1800;
        }
        if (how == "dlsheet" || how == "dlsheetfailed" || how == "dlsheetalbum" || how == "dltoast" ||
            how == "dlremoveall") {
            acts.push_back({at, [&app](int t) { app.open_sheet(t); }});
            at += 800;
            int moves = how == "dltoast" ? 3 : how == "dlremoveall" ? 2 : 0;
            for (int i = 0; i < moves; i++) {
                acts.push_back({at, [&app](int t) { app.event({Ev::KnobCw, t}, t); }});
                at += 300;
            }
            if (moves) {
                key(at, Ev::KnobSelect);
                at += 800;
            }
        }
        if (how == "artistsongs") {
            acts.push_back({at, [&app](int t) { app.svc_artist().switch_pivot(1, t); }});
            at += 800;
        }
        if (how == "search") {
            acts.push_back({at, [&app](int t) { app.svc_page().search("lanterns", t); }});
            at += 800;
        }
        if (how == "artistring")
            std_ev(at + num(1, 500) - 150, Ev::TouchDown, tok::detailRingX1 + tok::detailBlockRing / 2,
                   tok::detailRingTop + tok::detailBlockRing / 2);
        if (how == "artistkey")
            at = knob(at, 3) + 300;
        if (how == "artistringkey" || how == "artistkey" || how == "mixkey" || how == "albumskey")
            acts.push_back({at, [&app](int t) { app.event({Ev::SelectDown, t}, t); }});
        bool photo = how == "npphoto" || how == "artsheet" || how == "keysheet";
        bool nout = how == "npnooutput" || how == "npnooutputpaused", lhold = how == "lyricshold";
        if (how == "np" || how == "npbuffering" || nout || how == "queue" || how == "lyrics" || lhold || heart || photo) {
            key(at, Ev::KnobSelect);
            acts.push_back({at + 300, [&player, &broken, how, kind, name = shot_fx.name](int) {
                                TrackView v = player.info(player.track());
                                if (!v.valid) {
                                    fprintf(stderr, "funeos: shot %s %s: no %s row playing\n", kind.c_str(),
                                            how.c_str(), name.c_str());
                                    broken = true;
                                    return;
                                }
                                v.album = "Quiet Harbor";
                                v.dur_ms = 245000;
                                player.remote().add(RemoteKind::Service, v);
                                player.remote_changed();
                                player.seek_ms(how == "lyrics" || how == "lyricshold" ? 5000 : 83000);
                            }});
            at += 1600;
            if (how == "npbuffering")
                acts.push_back({at, [&player](int) { player.shot_buffering(true); }});
            if (nout)
                acts.push_back({at, [&player, how](int) {
                                    if (how == "npnooutputpaused")
                                        player.pause();
                                    player.shot_no_output(true);
                                }});
            if (how == "queue") {
                std_tap(at, np_lay().text_x + fx_int(46), np_lay().title_y + fx_int(2));
                at += 1000;
            }
            if (heart && how != "npheart" && how != "npheartoff") {
                std_tap(at, np_lay().ring_x[2], np_lay().slot_y[2]);
                at += 1000;
            }
#ifndef FD_ALSA
            if (how == "lyrics" || how == "keysheet" || lhold)
                acts.push_back({at, [&app](int) { app.shot_lyrics(shot_lyric("short"), true); }});
#endif
            if (how == "keysheet") {
                at += 1000;
                key(at, Ev::PlayHold);
                acts.push_back({at + 600, [&app](int t) {
                                    for (size_t i = 1; i < app.sheet_verbs().size(); i++)
                                        app.event({Ev::KnobCw, t}, t);
                                }});
                at += 1200;
                if (f.size() > 3 && f[3] == "offset") {
                    key(at, Ev::KnobSelect);
                    at += 800;
                }
            }
            if (lhold) {
                at += 1000;
                for (Ev k : {Ev::TouchDown, Ev::TouchUp})
                    acts.push_back({k == Ev::TouchDown ? at : at + 700, [&app, k](int t) {
                                        app.event({k, t, canvas_w() / 2, canvas_h() / 2}, t);
                                    }});
                at += 1500;
            }
            if (how == "artsheet") {
                at += 1000;
                std_ev(at, Ev::TouchDown, fx_int(160), fx_int(150));
                std_ev(at + 500, Ev::TouchUp, fx_int(160), fx_int(150));
                at += 500;
            }
        }
        end = at + num(1, 500);
        for (int t = 0; t <= end; t += 50)
            acts.push_back({t, [&app, &shot_svc](int at) {
                                for (const SvcPageReply& r : shot_svc.take())
                                    app.svc_page_reply(r, at);
                                for (const SvcFavReply& r : shot_svc.take_favs())
                                    app.svc_fav_reply(r, at);
                                for (const SvcActReply& r : shot_svc.take_acts())
                                    app.svc_act_reply(r, at);
                            }});
    } else if (kind == "home" || kind == "bookhome") {
        seed(f.size() > 1 ? f[1] : "");
        if (f.size() > 2 && f[2] == "off") {
            Prefs pr = shot_prefs.get();
            pr.quickplay = false;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        } else if (f.size() > 2 && f[2] == "knob") {
            end = knob(1000, num(3, 1)) + 1000;
        } else if (f.size() > 2 && (f[2] == "wrapbt" || f[2] == "wrapbtpast")) {
            app.set_bt(&shot_bt_send);
            acts.push_back({500, [&app, past = f[2] == "wrapbtpast"](int t) {
                                BtModel m = shot_bt({"headphones"}, t);
                                for (BtDevice& d : m.devices)
                                    if (d.connected)
                                        d.alias = shot_long("A headphone name", past);
                                app.bt_model(m, t);
                            }});
        } else if (f.size() > 2 && (f[2] == "slide" || f[2] == "slideup")) {
            key(1000, Ev::KnobCw);
            end = 1000 + num(3, 1000);
            if (f[2] == "slideup") {
                key(1500, Ev::KnobCcw);
                end = 1500 + num(3, 1000);
            }
        }
    } else if (kind == "qp" || kind == "qpx") {
        seed(f.size() > 2 ? f[2] : "full");
        bool qp_play = f.size() > 4 && f[4] == "play";
        if (qp_play && snap && snap->music_albums())
            acts.push_back({500, [&player, snap](int) {
                                uint32_t a = snap->album_order(snap->music_albums() > 1 ? 1 : 0);
                                player.play({snap->album_track(snap->album(a).first)}, 0, PlayIntent::InOrder);
                            }});
        int hk = f.size() > 6 && f[5] == "homeknob" ? atoi(f[6].c_str()) : 0;
        int pan = hk > 0 ? knob(1000, hk) + 800 : 1000;
        std_tap(pan, peek_x, peek_y);
        end = pan + 50 + num(1, 1000);
        if (kind == "qp") {
            if (num(3, 0) > 0)
                end = knob(pan + 600, num(3, 0)) + num(1, 1000);
            if (qp_play)
                acts.push_back({end, [&app, &broken](int) {
                                    if (!app.quickplay().playing_shown()) {
                                        fprintf(stderr, "funeos: qp: no Playing tile\n");
                                        broken = true;
                                    }
                                }});
        } else {
            int close = knob(pan + 600, num(3, 0)) + 200;
            std_tap(close, fx_int(228), fx_int(160));
            end = close + 50 + num(1, 1000);
        }
    } else if (kind == "qpswipe") {
        seed("full");
        std::string at = f.size() > 2 ? f[2] : "";
        fx x = canvas_w() - fx_int(12), y = at == "low" ? canvas_h() - fx_int(30) : at == "band" ? fx_int(60) : peek_y;
        std_tap(1000, peek_x, peek_y);
        int down = 1800;
        acts.push_back({down, [&app, x, y](int t) { app.event(std_event({Ev::TouchDown, t, x, y}), t); }});
        for (int i = 1; i <= 12; i++)
            acts.push_back({down + 16 * i, [&app, x, y, i](int t) {
                                app.event(std_event({Ev::TouchMove, t, x - fx_int(8 * i), y}), t);
                            }});
        acts.push_back({down + 16 * 13, [&app, x, y](int t) {
                            app.event(std_event({Ev::TouchUp, t, x - fx_int(96), y}), t);
                        }});
        end = down + num(1, 500);
    } else if (kind == "homeleave") {
        std::string how = f.size() > 2 ? f[2] : "rest";
        if (how != "drag" && how != "fling" && how != "rest" && how != "pull") {
            fprintf(stderr, "funeos: homeleave takes drag[:X], fling, rest or pull\n");
            return 2;
        }
        seed("full");
        app.set_sys(&shot_sys);
        int at = 2400, to = how == "drag" ? num(3, 128) : 196;
        if (how == "drag" || how == "fling") {
            std_ev(1008, Ev::TouchDown, fx_int(40), fx_int(200));
            for (int i = 1; i <= 12; i++)
                std_ev(1008 + kStep * i, Ev::TouchMove, fx_int(40 + (to - 40) * i / 12), fx_int(200));
            if (how == "fling")
                std_ev(1008 + kStep * 13, Ev::TouchUp, fx_int(to), fx_int(200));
        }
        if (how == "pull") {
            auto touch = [&app](Ev k) {
                return [&app, k](int t) {
                    fx x = 0, y = 0;
                    if (app.pulldown().center(PullDown::Brightness, x, y))
                        app.event({k, t, x, y}, t);
                };
            };
            std_tap(1000, peek_x, peek_y);
            acts.push_back({1800, [&app](int t) { app.open_pulldown(t); }});
            acts.push_back({at - 50, touch(Ev::TouchDown)});
            acts.push_back({at, touch(Ev::TouchUp)});
        } else {
            acts.push_back({at, [&app](int t) { app.shot_open_page(PageId::UsbDac, t); }});
        }
        acts.push_back({at + kStep / 2, [&app, &broken, how](int) {
                            if (app.phase() == Phase::HomeExit)
                                return;
                            fprintf(stderr, "funeos: homeleave %s: no page opened from home\n", how.c_str());
                            broken = true;
                        }});
        end = at + num(1, 0);
    } else if (kind == "heldask") {
        std::string how = f.size() > 2 ? f[2] : "usb";
        bool pair = how != "usb", moving = how == "pairmove";
        int down = moving ? 1150 : 1000;
        fx x = fx_int(moving ? 120 : 60), y = fx_int(moving ? 70 : 200);
        if (moving)
            enter_hub(kAlbumPivot);
        acts.push_back({down, [&app, x, y](int t) { app.event(std_event({Ev::TouchDown, t, x, y}), t); }});
        acts.push_back({down + 20, [&app, pair](int t) {
                            if (!pair) {
                                app.sys_event({SysEvent::UsbDialog}, t);
                                return;
                            }
                            BtEvent e;
                            e.type = BtEvent::Confirm;
                            e.ask = BtAsk::Code;
                            e.token = 1;
                            e.passkey = 123456;
                            e.path = "/org/bluez/hci0/dev_00_00_00_00_00_01";
                            e.window = BtWindow::Receiver;
                            e.value = "phone";
                            app.bt_event(e, t);
                        }});
        acts.push_back({down + 600, [&app, x, y](int t) { app.event(std_event({Ev::TouchUp, t, x, y}), t); }});
        end = down + 600 + num(1, 500);
    } else if (kind == "npopen") {
        std::string from = f.size() > 2 ? f[2] : "home";
        bool lift = from == "lift", page = from == "hub" || from == "back" || lift, ring = from == "ring";
        bool back_ring = lift || std::find(f.begin() + std::min<size_t>(3, f.size()), f.end(), "ring") != f.end();
        int at = 500 + (int)((tok::motion_toastHold + tok::motion_toastOut) >> kFxBits) + 300;
        if (page)
            enter_hub(lift ? kSongPivot : kAlbumPivot);
        if (snap && std::find(f.begin() + std::min<size_t>(2, f.size()), f.end(), "photo") != f.end())
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        if (lift)
            acts.push_back({at - 400, [&app, &broken](int t) {
                                ListView& l = app.hub().pane();
                                pos64 c = l.collapse();
                                if (c <= 0 || l.scroll().limit() < c) {
                                    fprintf(stderr, "funeos: npopen lift: the songs list does not lift\n");
                                    broken = true;
                                    return;
                                }
                                l.scroll().set(c);
                                app.hub().invalidate();
                                app.shot_page_thumb(t);
                            }});
        auto asked = [&f](const char* w) {
            return std::find(f.begin() + std::min<size_t>(2, f.size()), f.end(), w) != f.end();
        };
        bool late = asked("late");
        if (snap && snap->albums())
            acts.push_back({500, [&player, snap, late](int) {
                                std::vector<uint32_t> list{snap->album_track(snap->album(0).first)};
                                if (late && snap->albums() > 1)
                                    list.push_back(snap->album_track(snap->album(1).first));
                                player.play(list, 0, PlayIntent::InOrder);
                                player.pause();
                            }});
        if (late) {
            acts.push_back({450, [&covers_held](int) { covers_held = true; }});
            acts.push_back({at + 400, [&covers_held](int) { covers_held = false; }});
            if (asked("turn")) {
                back_tap(at + 430);
                std_ev(at + 455, Ev::TouchMove, tok::backRingX + tok::backRing / 2 + fx_int(1),
                       (tok::backRingY + tok::backRing) / 2);
            }
            if (asked("swap"))
                acts.push_back({at + 430, [&player](int) { player.next(); }});
            if (asked("vol")) {
                key(at + 430, Ev::VolUp);
                key(at + 480, Ev::VolUpRelease);
            }
        }
        if (from == "knob") {
            int back = 1500, up = at;
            up += (kStep - (up + back) % kStep) % kStep;
            acts.push_back({at, [&app, back](int) { app.shot_np_return_after(back); }});
            key(up, Ev::KnobSelect);
            at = up + back;
        } else if (ring) {
            std_tap(at - 50, home_lay().ring_x, home_lay().ring_y);
        } else {
            acts.push_back({at, [&app](int t) { app.open_now_playing(t); }});
        }
        if (std::find(f.begin() + std::min<size_t>(3, f.size()), f.end(), "padright") != f.end())
            pad(at + 1200, PadKey::Right);
        if (back_ring) {
            back_tap(at + 2000);
            at += 2050;
        } else if (from == "back") {
            int back = 1500, up = at + 1250;
            up += (kStep - (up + back) % kStep) % kStep;
            acts.push_back({at, [&app, back](int) { app.shot_np_return_after(back); }});
            std_tap(up - 50, fx_int(120), tok::npTitleY);
            at = up + back;
        }
        end = at + num(1, 0);
    } else if (kind == "play-open") {
        std::string from = f.size() > 2 ? f[2] : "hub-row";
        bool late = f.size() > 3 && f[3] == "late";
        bool back = std::find(f.begin() + std::min<size_t>(3, f.size()), f.end(), "back") != f.end();
        bool artist = from == "artist-row" || from == "artist-ring", album = from == "album-row";
        bool nav = from == "navshuffle";
        bool song = std::find(f.begin() + std::min<size_t>(3, f.size()), f.end(), "song") != f.end();
        if (from != "hub-row" && from != "sheet" && !artist && !album && !nav) {
            fprintf(stderr, "funeos: FUNEOS_SHOT_SCREEN "
                            "play-open:MS:hub-row|album-row|artist-row|artist-ring|sheet|navshuffle[:late][:back][:song][:photo]\n");
            return 2;
        }
        if (nav) {
            Prefs pr = shot_prefs.get();
            pr.nav_bar = true;
            pr.nav_button = NavButton::Shuffle;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        }
        if (snap && std::find(f.begin() + std::min<size_t>(2, f.size()), f.end(), "photo") != f.end())
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        enter_hub(album ? kAlbumPivot : artist ? kArtistPivot : kSongPivot);
        int at = 3400;
        if (nav) {
            nav_tap(at);
            at += 50;
        } else if (album || artist) {
            knob(2400, 1);
            key(2600, Ev::KnobSelect);
            if (from == "artist-row") {
                acts.push_back({3400, [&app](int t) { app.artist_page().switch_pivot(1, t); }});
                at = knob(4200, 3) + 600;
            }
        } else {
            at = knob(2600, 2) + 400;
            if (song)
                acts.push_back({at - 50, [&app, &broken](int t) {
                                    ListView& l = app.hub().pane();
                                    int r = list_find(l.model(), [](const Row& row, const std::string&) {
                                        return row.song && row.kind == Row::Item;
                                    });
                                    if (r < 0) {
                                        fprintf(stderr, "funeos: play-open song: no song row\n");
                                        broken = true;
                                        return;
                                    }
                                    l.set_focus(r, 0, t, false);
                                    l.ensure_visible(t);
                                    app.hub().invalidate();
                                }});
            if (from == "sheet") {
                acts.push_back({at, [&app](int t) { app.open_sheet(t); }});
                at += 800;
            }
        }
        if (late) {
            acts.push_back({at - 10, [&player](int) { player.hold_builds(true); }});
            acts.push_back({at + 450, [&player](int) { player.hold_builds(false); }});
        }
        if (!nav)
            key(at, Ev::KnobSelect);
        if (back) {
            back_tap(at + 2000);
            at += 2050;
        }
        end = at + num(1, 0);
    } else if (kind == "qpnp" || kind == "t8qp") {
        seed("full");
        if (snap && std::find(f.begin() + std::min<size_t>(2, f.size()), f.end(), "photo") != f.end())
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        if (snap && snap->music_albums())
            acts.push_back({500, [&player, snap](int) {
                                uint32_t a = snap->album_order(snap->music_albums() > 1 ? 1 : 0);
                                player.play({snap->album_track(snap->album(a).first)}, 0, PlayIntent::InOrder);
                            }});
        std_tap(1000, peek_x, peek_y);
        bool glyph = std::find(f.begin() + std::min<size_t>(2, f.size()), f.end(), "glyph") != f.end();
        bool ctl = std::find(f.begin() + std::min<size_t>(2, f.size()), f.end(), "glyphctl") != f.end();
        auto pt = std::make_shared<std::pair<fx, fx>>(0, 0);
        acts.push_back({2600, [&app, &broken, pt](int t) {
                            if (!app.quickplay().playing_shown()) {
                                fprintf(stderr, "funeos: qpnp: no Playing tile\n");
                                broken = true;
                            }
                            app.quickplay().tile_center(0, pt->first, pt->second);
                            app.event(std_event({Ev::TouchDown, t, pt->first, pt->second}), t);
                        }});
        acts.push_back({2650, [&app, pt](int t) { app.event(std_event({Ev::TouchUp, t, pt->first, pt->second}), t); }});
        end = 2650 + num(1, 0);
        if (kind == "t8qp") {
            back_tap(4650);
            end = 4700 + num(1, 0);
        }
        if ((glyph || ctl) &&
            !shot_glyph_hold(fonts, app, player, broken, acts, glyph_free, 2599, 2650 + 3 * kStep, end, glyph,
                             [&player] { return player.track(); }, true))
            return 1;
    } else if (kind == "qppin") {
        seed("full");
        std_tap(1000, peek_x, peek_y);
        int at = knob(1800, 6);
        acts.push_back({at + 600, [&app](int t) { app.shot_open_page(PageId::Settings, t); }});
        acts.push_back({at + 2600, [&marks, snap](int) {
                            for (uint32_t i = 0, n = 0; snap && n < 2 && i < snap->albums(); i++)
                                if (!marks.pinned(Kind::Album, album_key(*snap, i))) {
                                    marks.pin(Kind::Album, album_key(*snap, i), true);
                                    n++;
                                }
                        }});
        acts.push_back({at + 3400, [&app](int t) { app.back(t); }});
        end = at + 3400 + num(1, 0);
    } else if (kind == "bdre") {
        seed("full");
        if (snap)
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        if (snap && snap->music_albums())
            acts.push_back({500, [&player, snap](int) {
                                uint32_t a = snap->album_order(snap->music_albums() > 1 ? 1 : 0);
                                player.play({snap->album_track(snap->album(a).first)}, 0, PlayIntent::InOrder);
                            }});
        std_tap(1000, peek_x, peek_y);
        auto pt = std::make_shared<std::pair<fx, fx>>(0, 0);
        auto tile_tap = [&](int at) {
            acts.push_back({at, [&app, &broken, pt](int t) {
                                if (!app.quickplay().playing_shown()) {
                                    fprintf(stderr, "funeos: bdre: no Playing tile\n");
                                    broken = true;
                                }
                                app.quickplay().tile_center(0, pt->first, pt->second);
                                app.event(std_event({Ev::TouchDown, t, pt->first, pt->second}), t);
                            }});
            acts.push_back({at + 50, [&app, pt](int t) { app.event(std_event({Ev::TouchUp, t, pt->first, pt->second}), t); }});
        };
        tile_tap(2600);
        back_tap(5650);
        tile_tap(6450);
        end = 6500 + num(1, 0);
    } else if (kind == "qptile") {
        seed("full");
        std::string which = f.size() > 2 ? f[2] : "new";
        auto flag = [&](const char* n) { return f.size() > 3 && std::find(f.begin() + 3, f.end(), n) != f.end(); };
        bool late = flag("late"), at_end = flag("end"), part = flag("part");
        struct Pick {
            int tile = -1, y = 0, dy = 0;
            fx x = 0, cx = 0, cy = 0;
            uint32_t track = kNone;
        };
        auto pk = std::make_shared<Pick>();
        int release = late ? 3100 : 2700;
        end = 2650 + num(1, 0);
        if ((flag("glyph") || flag("glyphctl")) &&
            !shot_glyph_hold(fonts, app, player, broken, acts, glyph_free, 2599, release + (int)kHoldCapMs, end,
                             flag("glyph"), [pk] { return pk->track; }, false))
            return 1;
        int section = which == "pin" ? 0 : which == "history" ? 1 : 2;
        if (snap && snap->music_albums())
            acts.push_back({500, [&player, snap](int) {
                                uint32_t a = snap->album_order(snap->music_albums() > 1 ? 1 : 0);
                                player.play({snap->album_track(snap->album(a).first)}, 0, PlayIntent::InOrder);
                            }});
        std_tap(1000, peek_x, peek_y);
        auto shown = [part](const Rect& r) {
            return part ? r.y0 >= 0 && r.y0 < kPortraitH && r.y1 > kPortraitH && (r.y0 + r.y1) / 2 < kPortraitH
                        : r.y0 >= 0 && r.y1 <= kPortraitH;
        };
        acts.push_back({1700, [&app, &player, pk, section, at_end, part](int) {
                            Quickplay& qp = app.quickplay();
                            for (int i = 0; i < qp.count() && (pk->tile < 0 || at_end); i++) {
                                const QpTile* q = qp.tile(i);
                                if (q && q->section == section && !q->svc &&
                                    !(q->kind == Kind::Song && q->index == player.track()) &&
                                    (!part || qp.tile_rect(i, qp.offset()).y1 > kPortraitH))
                                    pk->tile = i;
                            }
                            int x0 = kPortraitW;
                            for (int i = 0; i < qp.count(); i++)
                                x0 = std::min(x0, qp.tile_rect(i, 0).x0);
                            pk->x = fx_div(fx_int(x0 / 2), ppu());
                        }});
        int lead = 2 * std_px(tok::touchSlop);
        for (int d = 0; d < 4; d++) {
            int at = 1700 + kStep + d * 13 * kStep;
            acts.push_back({at, [&app, pk, part, at_end, shown, lead](int t) {
                                Quickplay& qp = app.quickplay();
                                pk->dy = 0;
                                if (pk->tile < 0)
                                    return;
                                Rect r = qp.tile_rect(pk->tile, qp.offset());
                                int side = r.y1 - r.y0;
                                if (at_end)
                                    pk->dy = r.y0 - qp.tile_rect(pk->tile, qp.view().limit).y0;
                                else if (!shown(r))
                                    pk->dy = part ? r.y0 - (kPortraitH - side * 2 / 3)
                                             : r.y1 > kPortraitH ? r.y1 - kPortraitH + side / 8
                                                                 : r.y0 - side / 8;
                                pk->y = pk->dy > 0 ? kPortraitH * 15 / 16 : kPortraitH / 4;
                                int room = (pk->dy > 0 ? pk->y : kPortraitH - 1 - pk->y) - lead - 1;
                                pk->dy = std::clamp(pk->dy, -room, room);
                                if (pk->dy == 0)
                                    return;
                                app.event({Ev::TouchDown, t, pk->x, fx_div(fx_int(pk->y), ppu())}, t);
                            }});
            for (int k = 1; k <= 12; k++)
                acts.push_back({at + k * kStep, [&app, pk, k, lead](int t) {
                                    if (pk->dy == 0)
                                        return;
                                    int sign = pk->dy > 0 ? -1 : 1, y = pk->y + sign * lead;
                                    if (k > 1)
                                        y -= pk->dy * std::min(k - 1, 3) / 3;
                                    fx fy = fx_div(fx_int(y), ppu());
                                    app.event({k < 12 ? Ev::TouchMove : Ev::TouchUp, t, pk->x, fy}, t);
                                }});
        }
        acts.push_back({2600, [&app, &player, &broken, pk, shown](int t) {
                            Quickplay& qp = app.quickplay();
                            if (pk->tile < 0 || !shown(qp.tile_rect(pk->tile, qp.offset()))) {
                                fprintf(stderr, "funeos: qptile: no tile\n");
                                broken = true;
                                return;
                            }
                            std::vector<uint32_t> tr;
                            if (const QpTile* q = qp.tile(pk->tile); q && qp.tracks(*q, tr) && !tr.empty())
                                pk->track = tr[0];
                            qp.tile_center(pk->tile, pk->cx, pk->cy);
                            player.hold_builds(true);
                            app.event(std_event({Ev::TouchDown, t, pk->cx, pk->cy}), t);
                        }});
        acts.push_back({2650, [&app, &broken, pk](int t) {
                            if (!broken)
                                app.event(std_event({Ev::TouchUp, t, pk->cx, pk->cy}), t);
                        }});
        acts.push_back({release, [&player, &broken](int) {
                            player.hold_builds(false);
                            int64_t t0 = now_ns();
                            while (player.building() && !player.build_ready() && now_ns() - t0 < 1000000000)
                                usleep(1000);
                            if (player.building() && !player.build_ready()) {
                                fprintf(stderr, "funeos: qptile: build not ready 1 s after the release\n");
                                broken = true;
                            }
                        }});
    } else if (kind == "qpknob" || kind == "qpknob2") {
        bool right = kind == "qpknob2";
        seed("full");
        if (snap && snap->music_albums())
            acts.push_back({500, [&player, snap](int) {
                                uint32_t a = snap->album_order(snap->music_albums() > 1 ? 1 : 0);
                                player.play({snap->album_track(snap->album(a).first)}, 0, PlayIntent::InOrder);
                            }});
        std_tap(1000, peek_x, peek_y);
        auto want = std::make_shared<int>(-1);
        acts.push_back({1700, [&app, &player, want, right](int) {
                            Quickplay& qp = app.quickplay();
                            for (int i = 0; i < qp.count() && *want < 0; i++) {
                                const QpTile* q = qp.tile(i);
                                if (q && q->section == 2 && !q->svc &&
                                    !(q->kind == Kind::Song && q->index == player.track()) &&
                                    (!right || qp.tile_rect(i, qp.offset()).x1 >= qp.panel().x1 - 2))
                                    *want = i;
                            }
                        }});
        for (int k = 0; k < 24; k++)
            acts.push_back({1700 + (k + 1) * 2 * kStep, [&app, want](int t) {
                                Quickplay& qp = app.quickplay();
                                if (*want >= 0 && qp.focus() != *want)
                                    app.event({qp.focus() < *want ? Ev::KnobCw : Ev::KnobCcw, t}, t);
                            }});
        acts.push_back({2650, [&app, &player, &broken, want](int t) {
                            Quickplay& qp = app.quickplay();
                            Rect r = *want >= 0 ? qp.tile_rect(*want, qp.offset()) : Rect{};
                            if (*want < 0 || qp.focus() != *want || r.y0 < 0 || r.y1 > kPortraitH) {
                                fprintf(stderr, "funeos: qpknob: no tile\n");
                                broken = true;
                                return;
                            }
                            player.hold_builds(true);
                            app.event({Ev::KnobSelect, t}, t);
                        }});
        acts.push_back({2700, [&player, &broken](int) {
                            player.hold_builds(false);
                            int64_t t0 = now_ns();
                            while (player.building() && !player.build_ready() && now_ns() - t0 < 1000000000)
                                usleep(1000);
                            if (player.building() && !player.build_ready()) {
                                fprintf(stderr, "funeos: qpknob: build not ready 1 s after the release\n");
                                broken = true;
                            }
                        }});
        end = 2650 + num(1, 0);
    } else if (kind == "qprelease") {
        seed("full");
        std_tap(1000, peek_x, peek_y);
        end = drag(2600, 120, 120, line(120, 120, 120, 220, 6)) + num(1, 0);
    } else if (kind == "qpscroll") {
        auto has_word = [&](const char* w) { return std::find(f.begin(), f.end(), w) != f.end(); };
        bool glide = has_word("glide"), in = has_word("in");
        int dy = num(2, 0), up = 2600 + (glide ? 7 : 24) * kStep, leave = up + (glide ? 100 : 1000);
        seed("full");
        std_tap(1000, peek_x, peek_y);
        std_ev(2600, Ev::TouchDown, fx_int(120), fx_int(300));
        for (int i = 1; i <= 6; i++)
            std_ev(2600 + i * kStep, Ev::TouchMove, fx_int(120), fx_int(300 - dy * i / 6));
        std_ev(up, Ev::TouchUp, fx_int(120), fx_int(300 - dy));
        acts.push_back({leave, [&app](int) {
                            fprintf(stderr, "funeos: qpscroll: leaves at list row %d\n",
                                    -px64(-app.quickplay().offset()));
                        }});
        std_tap(leave, fx_int(228), fx_int(160));
        if (in)
            std_tap(leave + 1500, peek_x, peek_y);
        end = leave + (in ? 1500 : 0) + 50 + num(1, 0);
    } else if (kind == "qppress") {
        std::string phase = f.size() > 3 ? f[3] : f.size() > 2 ? f[2] : "down";
        int tile = f.size() > 3 ? num(2, 0) : 0;
        seed("full");
        if (snap && snap->albums())
            acts.push_back({500, [&player, snap](int) {
                                player.play({snap->album_track(snap->album(0).first)}, 0, PlayIntent::InOrder);
                            }});
        std_tap(1000, peek_x, peek_y);
        auto pt = std::make_shared<std::pair<fx, fx>>(0, 0);
        acts.push_back({2600, [&app, &broken, pt, tile](int t) {
                            Quickplay& qp = app.quickplay();
                            if (tile >= qp.count() || (tile == 0 && !qp.playing_shown())) {
                                fprintf(stderr, "funeos: qppress: no tile %d\n", tile);
                                broken = true;
                                return;
                            }
                            qp.tile_center(tile, pt->first, pt->second);
                            app.event(std_event({Ev::TouchDown, t, pt->first, pt->second}), t);
                        }});
        auto touch_at = [&](int at, int dx, int dy, Ev k) {
            acts.push_back({at, [&app, &broken, pt, dx, dy, k](int t) {
                                if (broken)
                                    return;
                                app.event(std_event({k, t, pt->first + fx_int(dx), pt->second + fx_int(dy)}), t);
                            }});
        };
        end = 2600;
        if (phase == "hold") {
            touch_at(2617, 4, 0, Ev::TouchMove);
            end = 2617;
        } else if (phase == "act") {
            touch_at(2650, 0, 0, Ev::TouchUp);
            end = 2650;
        } else if (phase == "slop") {
            touch_at(2617, 4, 0, Ev::TouchMove);
            touch_at(2633, 4, -30, Ev::TouchMove);
            touch_at(2733, 4, -30, Ev::TouchUp);
            end = 2633;
        } else if (phase == "pan") {
            touch_at(2617, -30, 0, Ev::TouchMove);
            int at = 2633;
            for (int dx : {78, 110, 140, 150, 160, 170}) {
                touch_at(at, -dx, 0, Ev::TouchMove);
                at += 16;
            }
            touch_at(at, -170, 0, Ev::TouchUp);
            end = 2617;
        } else if (phase != "down") {
            fprintf(stderr, "funeos: qppress phase %s unknown\n", phase.c_str());
            return 2;
        }
        end += num(1, 0);
    } else if (kind == "homedrag") {
        Prefs pr = shot_prefs.get();
        pr.streaming = true;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
        acts.push_back({500, [&app](int t) { app.stream_model(shot_stream("", "tidal", "TIDAL"), t); }});
        int at = knob(1000, 7) + 600;
        end = drag(at, 120, 60, line(120, 60, 120, 260, 20)) + num(1, 0);
    } else if (kind == "artist" || kind == "album" || kind == "artistx" || kind == "albumx") {
        bool art = kind[1] == 'r';
        int at = detail(art ? kArtistPivot : kAlbumPivot, f.size() > 2 ? f[2] : "1");
        end = at + num(1, 1000);
        if (kind == "artist" && f.size() == 4 && f[3] == "play")
            acts.push_back({at + 600, [&app, &player, snap](int) {
                                uint32_t a = app.artist_page().artist();
                                if (snap && a < snap->artists())
                                    player.play({snap->artist_track(snap->artist(a).first)}, 0, PlayIntent::InOrder);
                            }});
        if (kind.back() == 'x') {
            fx bx = art ? fx_int(40) : fx_int(10), by = art ? fx_int(40) : fx_int(10);
            std_tap(at + 1200, bx, by);
            end = at + 1250 + num(1, 0);
        } else {
            if (f.size() > 4 && f[4] == "songs")
                acts.push_back({at + 1000, [&](int) { app.artist_page().set_pivot(1); }});
            DetailPage* page = art ? (DetailPage*)&app.artist_page() : &app.album_page();
            auto flag = [&](const char* x) {
                return f.size() > 3 && std::find(f.begin() + 3, f.end(), x) != f.end();
            };
            bool press = flag("press0") || flag("press1") || flag("press2");
            bool word = f.size() > 3 && (f[3] == "addfocus" || f[3] == "sheet" || f[3] == "rowdrag" ||
                                         f[3].rfind("press", 0) == 0);
            bool rings = art && f.size() > 3 && !f[3].empty() && f[3][0] == '@';
            bool album_rows = !art && f.size() > 3 && !f[3].empty() && f[3] != "0" && !word;
            int k = move(rings || album_rows ? knob(at + 1100, 3) : at + 1100, 3, [page]() -> ListView& { return page->pane(); },
                         [page] { page->invalidate(); });
            if ((f.size() > 4 && f[4] == "play") || (f.size() > 5 && f[5] == "play"))
                key(k + 100, Ev::KnobSelect);
            if (!art && f.size() > 6 && f[5] == "tap")
                tap(end - num(6, 0) - 50, kept_u(tok::albumArtX + tok::tileL / 2),
                    kept_u(album_lay().art_top + tok::tileL / 2));
            else if (!art && f.size() > 5)
                acts.push_back({k + 400, [&app, off = num(5, 0)](int) {
                                    app.album_page().pane().scroll().set(kept_u(fx_int(off)));
                                    app.album_page().invalidate();
                                }});
            if (!art && flag("addfocus"))
                key(k + 500, Ev::KnobCw);
            if (!art && flag("sheet"))
                acts.push_back({k + 500, [&app](int t) { app.open_sheet(t); }});
            for (int r = 0; !art && r < 3; r++)
                if (flag(r == 0 ? "press0" : r == 1 ? "press1" : "press2")) {
                    const fx ring_x[3] = {tok::albumRingCx0, tok::albumRingCx1, tok::albumRingCx2};
                    acts.push_back({k + 500, [&app, x = ring_x[r]](int t) {
                                        fx y = (fx)((pos64)tok::albumRowsTop + tok::detailBlockRing / 2 -
                                                    app.album_page().pane().offset());
                                        app.event(std_event({Ev::TouchDown, t, x, y}), t);
                                    }});
                }
            if (!art && press)
                end = k + 700;
            if (!art && flag("rowdrag")) {
                auto y = std::make_shared<fx>(0);
                for (int i = 0; i <= 4; i++)
                    acts.push_back({k + 500 + i * kStep, [&app, y, i](int t) {
                                        if (i == 0) {
                                            const ListView& l = app.album_page().pane();
                                            *y = (fx)((pos64)l.top() + l.row_top(1) + l.row_h(1) / 2 - l.offset());
                                        }
                                        Ev e = i == 0 ? Ev::TouchDown : i < 4 ? Ev::TouchMove : Ev::TouchUp;
                                        app.event({e, t, canvas_w() / 2, *y - fx_int(10 * std::min(i, 3))}, t);
                                    }});
                end = k + 500 + 4 * kStep + num(1, 1200);
            }
        }
#ifdef FD_BOARD_PB
    } else if (kind == "keep" || kind == "mini") {
        int ms = num(1, 500);
        auto flag = [&](const char* x) { return f.size() > 2 && std::find(f.begin() + 2, f.end(), x) != f.end(); };
        bool paused = flag("paused");
        std::string target = flag("long") ? "a-very-long-session-name-that-runs-past-the-dialog-edge" : "emulation";
        std::string who;
        for (size_t i = 2; i < f.size(); i++)
            if (!f[i].empty() && f[i][0] == '@')
                who = f[i];
        int at = 1000;
        if (kind == "mini" && flag("np") && who.empty())
            at = now_playing(kAlbumPivot, 1) + 1000;
        else if (kind == "mini" && flag("np")) {
            enter_hub(kAlbumPivot);
            int picked = pick(2600, who);
            key(picked + 200, Ev::KnobSelect);
            key(picked + 1200, Ev::KnobSelect);
            key(picked + 1400, Ev::PlayDouble);
            at = picked + 2400;
        }
        if (kind == "keep")
            acts.push_back({at, [&, paused, target](int t) { app.keep_prompt(target, !paused, t); }});
        else {
            if (flag("hometap"))
                acts.push_back({at + 1000, [&app](int t) { app.mini_fade(t); }});
            acts.push_back({at, [&](int t) { app.set_mini(true, t); }});
        }
        if (kind == "mini" && flag("toast")) {
            bool late = flag("late");
            int show = late ? at + (int)(tok::motion_volumeOpenEnd >> kFxBits) + 16 : at + 100;
            acts.push_back({show, [&](int t) { app.host_toast("switching", t); }});
        }
        end = at + ms;
#endif
    } else if (kind == "usbdialog" || kind == "storage" || kind == "note" || kind == "lowbatt" || kind == "powerusb" ||
               kind == "mount" || kind == "poweroff" || kind == "vendorfail") {
        app.set_sys(&shot_sys);
        int ms = num(1, 500);
        if (kind == "poweroff") {
            std::string how = f.size() > 2 ? f[2] : "";
            shot_sys.live = true;
            if (how == "update") {
                acts.push_back({1000, [&](int) {
                                    shot_sys.recovery = true;
                                    shot_sys.wanted = true;
                                }});
                end = 1000 + ms;
            } else if (how == "holdfmt") {
                acts.push_back({800, [&](int) { shot_sys.fmt = true; }});
                key(1600, Ev::PowerHold);
                end = 1600 + ms;
            } else if (how == "wait" || how == "abandon") {
                acts.push_back({1000, [&](int) { shot_sys.exp = true; }});
                key(1800, Ev::PowerHold);
                int at = knob(2400, 2);
                key(at, Ev::KnobSelect);
                key(at + 600, Ev::KnobCcw);
                key(at + 700, Ev::KnobSelect);
                at += 700;
                if (how == "abandon") {
                    acts.push_back({at + 300, [&](int t) {
                                        shot_sys.pending = false;
                                        app.sys_event({SysEvent::Toast, SdNote::EjectFirst}, t);
                                    }});
                    at += 300;
                }
                end = at + ms;
            } else {
                fprintf(stderr, "funeos: poweroff shot takes update, wait, abandon or holdfmt\n");
                return 2;
            }
        } else if (kind == "mount" && boot) {
            std::string how = f[2];
            SdRun& r = shot_sys.rec;
            r.id = 1;
            r.live = true;
            r.trigger = RunTrigger::BootAdopt;
            r.step = RunStep::Handover;
            app.set_card_gen([] { return 1u; });
            app.set_mount_seq([&shot_seq] { return shot_seq; });
            acts.push_back({50, [&, how](int) {
                                shot_seq.answer = how == "bootnew" ? CardAnswer::No : CardAnswer::Yes;
                                if (how == "bootnew") {
                                    shot_seq.gen = 1;
                                    shot_seq.want = shot_seq.done = 1;
                                    shot_seq.scan_open = true;
                                }
                            }});
            if (how == "bootapply" && snap)
                acts.push_back({300, [&](int) {
                                    shot_seq.gen = 1;
                                    shot_seq.want = shot_seq.done = 1;
                                    shot_seq.outcome = MountOutcome::Index;
                                    CardView cv{1, 1, dirs.data, false, false, true};
                                    app.set_library(snap, newest_albums(*snap, dirs.data, kNewest),
                                                    Folders::build(*snap, dirs.data + "/" + kPathsFile), {},
                                                    SearchIndex::build(snap), cv);
                                    app.set_artist_list(album_artist_list(snap));
                                    PlaylistSet lists;
                                    if (load_playlists(dirs.data, snap->head().paths_stamp, lists))
                                        app.set_playlists(std::make_shared<const PlaylistSet>(std::move(lists)));
                                }});
            end = ms;
        } else if (kind == "mount") {
            std::string how = f.size() > 2 ? f[2] : "wait";
            bool vol = how.size() > 4 && how.compare(how.size() - 4, 4, "+vol") == 0;
            if (vol)
                how.resize(how.size() - 4);
            bool hold = how.size() > 5 && how.compare(how.size() - 5, 5, "+hold") == 0;
            if (hold)
                how.resize(how.size() - 5);
            int found = num(3, 1203);
            SdRun& r = shot_sys.rec;
            r.id = 1;
            r.trigger = how == "checkcard" ? RunTrigger::CheckCard : RunTrigger::Insert;
            r.step = how == "scannew" ? RunStep::Scanning : how == "wait" ? RunStep::Mount : RunStep::Repair;
            r.known = r.step == RunStep::Repair;
            r.phase = how == "checkcard" ? "writes" : "d";
            r.k = how == "checkcard" ? 8 : 2;
            r.n = how == "checkcard" ? 8 : 7;
            r.done = how == "checkcard" ? 3 : 40;
            r.total = how == "checkcard" ? 4 : 100;
            acts.push_back({1000, [&, found](int) {
                                shot_sys.rec.live = true;
                                app.set_scan(shot_sys.rec.step == RunStep::Scanning, found);
                            }});
            end = 1000 + ms;
            if (vol) {
                key(1000 + ms, Ev::VolUp);
                end = 1000 + ms + 400;
            }
            if (hold) {
                key(1800, Ev::PowerHold);
                end = 1800 + ms;
            }
        } else if (kind == "usbdialog") {
            auto has = [&](const char* w) { return f.size() > 2 && std::find(f.begin() + 2, f.end(), w) != f.end(); };
            int open = has("hub") ? 2600 : 1000;
            if (has("hub"))
                enter_hub(kAlbumPivot);
            if (has("play") && snap && snap->albums())
                acts.push_back({500, [&player, snap](int) {
                                    player.play({snap->album_track(snap->album(0).first)}, 0, PlayIntent::InOrder);
                                }});
            acts.push_back({open, [&](int t) {
                                shot_sys.asked = true;
                                app.sys_event({SysEvent::UsbDialog}, t);
                            }});
            end = open + ms;
            if (has("cancel")) {
                int at = knob(open + 600, 1 + board::kMtp + board::kUsbDac + usb_web_listed());
                key(at, Ev::KnobSelect);
                end = at + ms;
            }
            if (has("unplug")) {
                acts.push_back({open + 600, [&](int t) {
                                    shot_sys.asked = false;
                                    app.sys_event({SysEvent::UsbDialogClose}, t);
                                }});
                end = open + 600 + ms;
            }
        } else if (kind == "storage") {
            bool work = f.size() > 2 && f[2] == "working";
            if (work && f.size() > 3 && f[3] == "card")
                shot_sys.rel_then = SdThen::Format;
            acts.push_back({1000, [&, work](int) { (work ? shot_sys.rel : shot_sys.exp) = true; }});
            end = 1000 + ms;
            if (f.size() > 2 && f[2] == "leave") {
                key(1800, Ev::KnobSelect);
                end = 1800 + ms;
            } else if (f.size() > 2 && f[2] == "poweroff") {
                key(1800, Ev::PowerHold);
                int at = knob(2400, 2);
                key(at, Ev::KnobSelect);
                end = at + ms;
            } else if (f.size() > 2 && std::find(f.begin() + 2, f.end(), "hold") != f.end()) {
                key(1800, Ev::PowerHold);
                end = 1800 + ms;
                if (std::find(f.begin() + 2, f.end(), "close") != f.end()) {
                    tap(2300, fx_int(120), fx_int(300));
                    end = 2350 + ms;
                }
                if (std::find(f.begin() + 2, f.end(), "mount") != f.end()) {
                    acts.push_back({2400, [&](int) {
                                        shot_sys.exp = false;
                                        SdRun& r = shot_sys.rec;
                                        r.id = 1;
                                        r.trigger = RunTrigger::Insert;
                                        r.step = RunStep::Mount;
                                        r.live = true;
                                    }});
                    end = 2400 + ms;
                }
            }
        } else if (kind == "note") {
            int n = num(2, 0);
            if (f.size() > 3 && f[3] == "named")
                shot_sys.named = "/Music/Old Town Hall/Symphony No. 9/04 Presto, Allegro assai.flac";
            acts.push_back({1000, [&app, n](int t) { app.sys_event({SysEvent::Toast, (SdNote)n}, t); }});
            end = 1000 + ms;
        } else if (kind == "lowbatt") {
            acts.push_back({1000, [&](int t) { app.sys_event({SysEvent::LowBattery, SdNote::CardError, 5}, t); }});
            end = 1000 + ms;
        } else if (kind == "vendorfail") {
            acts.push_back({1000, [&](int t) {
                                SysEvent v{SysEvent::VendorFailed};
                                v.part = "vendor_a";
                                app.sys_event(v, t);
                            }});
            end = 1000 + ms;
        } else {
            shot_sys.offered = true;
            key(1000, Ev::PowerHold);
            end = 1000 + ms;
            if (f.size() > 2 && f[2] == "usb") {
                int at = knob(1800, 2 + (board::kSleep && shot_flag));
                key(at, Ev::KnobSelect);
                end = at + ms;
            }
        }
    } else if (kind == "rescan" && f.size() > 2 && f[2] == "rebuild") {
        app.set_sys(&shot_sys);
        app.set_rescan([] { return 1u; });
        app.set_rebuild([] { return 1u; });
        int at = knob(1000, 5) + 120;
        key(at, Ev::KnobSelect);
        at += 1800;
        acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::Rescan, t); }});
        auto row_y = [&app] {
            SettingsPage& s = app.settings_page();
            int row = s.row_of(SettingsPage::Key::Rescan);
            return (fx)(tok::page_contentTop + s.row_top(row) + s.row_height(row) / 2 - s.offset());
        };
        at += 1000;
        acts.push_back({at, [&app, row_y](int t) { app.event({Ev::TouchDown, t, fx_int(120), row_y()}, t); }});
        at += 500;
        acts.push_back({at, [&app, row_y](int t) { app.event({Ev::TouchUp, t, fx_int(120), row_y()}, t); }});
        end = at + num(1, 500);
    } else if (kind == "rescan") {
        app.set_sys(&shot_sys);
        app.set_rescan([] { return 1u; });
        std::string how = f.size() > 2 ? f[2] : "";
        bool vol = f[1].size() > 4 && f[1].compare(f[1].size() - 4, 4, "+vol") == 0;
        int found = !how.empty() && isdigit((unsigned char)how[0]) ? num(2, 1234) : 1234;
        int at = knob(1000, 5) + 120;
        key(at, Ev::KnobSelect);
        at += 1800;
        acts.push_back({at, [&app, &shot_sys, how, found](int t) {
                            shot_sys.out = how == "nocard";
                            if (!shot_sys.out)
                                app.set_scan(true, found, 1, 0);
                            app.settings_page().focus_on(SettingsPage::Key::Rescan, t);
                        }});
        key(at + 100, Ev::KnobSelect);
        at += 1300;
        if (how == "end" || how == "fail") {
            acts.push_back({at, [&app, how, found](int) {
                                bool fail = how == "fail";
                                app.set_scan(false, found, 1, 1, fail ? ScanStatus::Failed : ScanStatus::Done, !fail);
                            }});
            at += 1300;
        } else if (how == "hold") {
            key(at, Ev::PowerHold);
            if (f.size() > 3 && f[3] == "close") {
                at += 500;
                tap(at, fx_int(120), fx_int(300));
                at += 50;
            }
        }
        end = at + num(1, 500);
        if (vol) {
            key(end, Ev::VolUp);
            end += 400;
        }
    } else if (kind == "reader") {
#if defined(FD_READER) && !defined(FD_ALSA)
        std::string book = env("FUNEOS_SHOT_PICTURES", "") + "/../read/book.epub", how = f.size() > 2 ? f[2] : "page";
        struct stat st;
        if (!shot_read || stat(book.c_str(), &st) != 0) {
            fprintf(stderr, "funeos: shot reader: no fixture %s\n", book.c_str());
            return 1;
        }
        shot_read->run_dir = paths().run;
        shot_read->room.set_mem(
            [](long& anon, long& avail) {
                anon = 0;
                avail = kShotReadRoomKb;
                return true;
            },
            kShotReadRoomKb);
        shot_reader = std::make_unique<BookReader>(*shot_read, std::string());
        if (!shot_reader->start() || !shot_reader->run()) {
            fprintf(stderr, "funeos: shot reader: fd-read not started\n");
            return 1;
        }
        app.set_reader(shot_reader.get());
        auto settle = [&app, &broken, &p](int t) {
            int64_t until = clock_ms(CLOCK_MONOTONIC) + kShotReadMs;
            while (!broken && !app.read_settled()) {
                if (clock_ms(CLOCK_MONOTONIC) >= until) {
                    fprintf(stderr, "funeos: shot reader: not settled %d ms after the step at %d\n", kShotReadMs, t);
                    broken = true;
                }
                usleep(2000);
                app.tick(t);
                if (app.animating() && !app.frame_held(t)) {
                    app.frame(t, p);
                    p.flip();
                }
            }
        };
        uint64_t size = (uint64_t)st.st_size;
        int64_t mtime = (int64_t)st.st_mtime;
        acts.push_back({200,
                        [&app, settle, book, size, mtime](int t) {
                            app.read_book(book, size, mtime, t);
                            settle(t);
                        },
                        false, true});
        int at = 2000;
        fx w = canvas_w(), h = canvas_h();
        acts.push_back({at - 100, settle});
        if (how == "chrome") {
            tap(at, w / 2, h / 2);
            acts.push_back({at + 60, settle});
            at += 500;
        } else if (how == "sheet") {
            acts.push_back({at, [&app, w, h](int t) { app.event({Ev::TouchDown, t, w / 2, h / 2}, t); }});
            at += (tok::input_keyHoldMs >> kFxBits) + 100;
            acts.push_back({at, [&app, w, h](int t) { app.event({Ev::TouchUp, t, w / 2, h / 2}, t); }});
            at += 1000;
        } else if (how == "turn" || how == "turns") {
            for (int i = 0, n = how == "turns" ? 3 : 1; i < n; i++) {
                tap(at, w / 6, h / 2);
                acts.push_back({at + 60, settle});
                at += 1000;
            }
        } else if (how != "page") {
            fprintf(stderr, "funeos: FUNEOS_SHOT_SCREEN reader:MS:page|chrome|sheet|turn|turns, not %s\n", how.c_str());
            return 2;
        }
        end = at + num(1, 500);
#else
        fprintf(stderr, "funeos: shot reader: this board compiles the reader out\n");
        return 2;
#endif
    } else if (kind == "settings") {
        int at = knob(1000, 5) + 120;
        key(at, Ev::KnobSelect);
        at += 1800;
        std::string how = f.size() > 2 ? f[2] : "";
        using K = SettingsPage::Key;
        auto open = [&](int when, K k) {
            acts.push_back({when, [&app, k](int t) { app.settings_page().focus_on(k, t); }});
            key(when + 20, Ev::KnobSelect);
        };
        auto pick_tap = [&](int when, int col, int item) {
            auto pt = std::make_shared<std::pair<fx, fx>>(-1, -1);
            acts.push_back({when, [&app, &broken, pt, col, item](int t) {
                                Scope scope(Fit::Kept, "shot.picker");
                                const ClockPicker& p = app.picker();
                                bool got = app.overlay() == Over::Picker;
                                if (got && col < 0)
                                    p.slot_center(-1 - col, pt->first, pt->second);
                                else if (got)
                                    got = p.center(col, item, t, pt->first, pt->second);
                                if (!got) {
                                    fprintf(stderr, "funeos: shot: no picker part %d item %d\n", col, item);
                                    broken = true;
                                    return;
                                }
                                app.event(std_event({Ev::TouchDown, t, pt->first, pt->second}), t);
                            }});
            acts.push_back({when + 50, [&app, pt](int t) {
                                if (pt->first >= 0)
                                    app.event(std_event({Ev::TouchUp, t, pt->first, pt->second}), t);
                            }});
        };
        auto pick_expand = [&](int when, int col) {
            acts.push_back({when, [&app, col](int t) {
                                Scope scope(Fit::Kept, "shot.picker");
                                fx x = 0, y = 0;
                                if (app.overlay() != Over::Picker || app.picker().expanded() == col ||
                                    !app.picker().center(col, 0, t, x, y))
                                    return;
                                app.event(std_event({Ev::TouchDown, t, x, y}), t);
                                app.event(std_event({Ev::TouchUp, t + 50, x, y}), t + 50);
                            }});
        };
        if (f.size() > 4 && f[3] == "normalization" && (f[4] == "normal" || f[4] == "quiet")) {
            Prefs pr = shot_prefs.get();
            pr.normalization = f[4] == "quiet" ? Normalization::Quiet : Normalization::Normal;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        }
        if (how == "edit") {
            key(at, Ev::KnobSelect);
            at = knob(at + 500, num(3, 1)) - 120;
        } else if (how == "npback") {
            if (snap && snap->albums())
                acts.push_back({at - 1000, [&player, snap](int) {
                                    player.play({snap->album_track(snap->album(0).first)}, 0, PlayIntent::InOrder);
                                    player.pause();
                                }});
            nav_tap(at);
            back_tap(at + 2050);
            at += 2100;
        } else if (how == "accent") {
            open(at, K::Accent);
            key(at + 300, Ev::KnobCw);
            at += 300;
        } else if (how == "clearhistory") {
            seed("full");
            open(at, K::ClearHistory);
            at += 600;
        } else if (how == "powerhold") {
            acts.push_back({at, [&app](int t) { app.screen_off(t); }});
            key(at + 500, Ev::PowerHold);
            at += 500;
        } else if (how == "editkey") {
            std::string which = f.size() > 3 ? f[3] : "";
            static const std::pair<const char*, K> keys[] = {
                {"usbmode", K::UsbMode},         {"usbmodemtp", K::UsbMode},  {"usbmodeweb", K::UsbMode},
                {"saver", K::Saver},
                {"screenoff", K::ScreenOff},     {"idle", K::Idle},           {"lockknob", K::LockKnob},
                {"offkeys", K::OffKeys},         {"powermenu", K::PowerMenu},
                {"remote", K::Remote},           {"maxvolume", K::MaxVolume}, {"poweron", K::PowerOnVolume},
                {"balance", K::Balance},         {"filter", K::Filter},       {"clock", K::ClockFormat},
                {"percent", K::BatteryPercent},  {"statvol", K::StatusVolume}, {"quickplay", K::Quickplay}, {"brightness", K::Brightness},
                {"artistphoto", K::ArtistPhoto}, {"npwhenidle", K::NpWhenIdle}, {"replaygain", K::Replaygain},
                {"normalization", K::Normalization},
                {"crossfade", K::Crossfade},     {"crossfeed", K::Crossfeed}, {"tube", K::Tube}, {"playthrough", K::PlayThrough},
                {"resume", K::Resume},
                {"whenidle", K::WhenIdle},       {"volume", K::VolumeStep},
                {"phoneapp", K::Companion},
                {"codec", K::BtCodec},           {"gain", K::Gain},           {"dsdoutput", K::DsdOutput},
                {"width", K::Width},             {"priority", K::OutputPriority}, {"scrobble", K::Scrobble},
                {"chargelimit", K::ChargeLimit}, {"navbar", K::NavBar}, {"navorder", K::NavOrder},
                {"chargespeed", K::ChargeSpeed},
                {"navbutton", K::NavButton},     {"bootlogo", K::BootLogo},
                {"background", K::Background},
                {"swapkeys", K::SwapKeys},       {"fourthkey", K::FourthKey},
                {"lyricsstyle", K::LyricsStyle}, {"nosynced", K::NoSynced},   {"mvstyle", K::MvStyle},
                {"artists", K::Artists},         {"onlinelyrics", K::OnlineLyrics}, {"onlinephotos", K::OnlinePhotos},
            };
            K k = K::None;
            for (const auto& e : keys)
                if (which == e.first)
                    k = e.second;
            if (k == K::None || (which == "usbmodeweb" && !usb_web_listed())) {
                fprintf(stderr, "shot: unknown settings key %s\n", which.c_str());
                return 2;
            }
            if (which == "usbmodemtp" || which == "usbmodeweb" || which == "nosynced" || which == "mvstyle") {
                Prefs pr = shot_prefs.get();
                if (which == "usbmodemtp")
                    pr.usb_mode = UsbMode::Mtp;
                else if (which == "usbmodeweb")
                    pr.usb_mode = UsbMode::Web;
                else
                    pr.lyrics_style = LyricsStyle::MV;
                shot_prefs.set(pr, 0);
                app.set_prefs(&shot_prefs);
            }
            bool parked = which == "scrobble" && f.size() > 4 && f[4] == "parked";
            if (parked)
                acts.push_back({at - 100, [&app](int t) { app.set_scrob_parked(1, t); }});
            bool shut = f.size() > 4 && f[4] == "close";
            if (shut) {
                acts.push_back({at, [&app, k](int t) { app.settings_page().focus_on(k, t); }});
                at += 800;
            }
            bool tapped = f.size() > 4 && f[4] == "tap";
            if (tapped) {
                auto row = std::make_shared<int>(0);
                acts.push_back({at, [&app, k, row](int t) {
                                    app.settings_page().focus_on(k, t);
                                    *row = app.settings_page().focus_row();
                                    app.event({Ev::KnobCw, t}, t);
                                }});
                at += 800;
                for (Ev e : {Ev::TouchDown, Ev::TouchUp})
                    acts.push_back({at + (e == Ev::TouchDown ? 0 : 60), [&app, row, e](int t) {
                                        Rect r = app.settings_page().row_rect(*row, 0);
                                        app.event({e, t, canvas_w() / 2, fx_div(fx_int((r.y0 + r.y1) / 2), ppu())}, t);
                                    }});
            } else {
                open(at, k);
            }
            int turns = parked ? 0 : num(4, 0);
            if (tapped) {
                at += 500;
            } else if (turns > 0) {
                for (int i = 0; i < turns; i++)
                    key(at + 500 + i * 120, Ev::KnobCcw);
                at += 500 + turns * 120;
            } else if (shut) {
                at += 1200;
                key(at, Ev::KnobDouble);
            } else {
                key(at + 500, Ev::KnobCw);
                at += 500;
            }
            if (which == "powermenu" && f.size() > 4 && f[4] == "hold") {
                app.set_sys(&shot_sys);
                shot_sys.live = true;
                key(at + 600, Ev::PowerHold);
                at += 600;
            }
#ifndef FD_ALSA
            if (which == "balance" && f.size() > 4 && f[4] == "wrap") {
                acts.push_back({at + 600, [&app](int) {
                                    app.shot_adjust_lines("correction eq bluetooth and the jack line out on the dock",
                                                          "peak gain +12.0 db on the loudest band of the correction "
                                                          "profile for these open back headphones");
                                }});
                at += 600;
            }
#endif
        } else if (how == "bgpick") {
            open(at, K::Background);
            key(at + 500, Ev::KnobCw);
            key(at + 620, Ev::KnobSelect);
            at += 620;
        } else if (how == "playthrough") {
            std::string which = f.size() > 3 ? f[3] : "";
            if (which == "row" || which == "rowlib") {
                Prefs pr = shot_prefs.get();
                pr.play_through = which == "row" ? PlayThrough::Playlist : PlayThrough::Library;
                shot_prefs.set(pr, 0);
                app.set_prefs(&shot_prefs);
                acts.push_back({at, [&app](int t) { app.settings_page().focus_on(K::PlayThrough, t); }});
            } else if (which == "pick" || which == "long" || which == "loading" || which == "loaded" ||
                       which == "nocard" || which == "favunread" || which == "favunreadoff" ||
                       which == "favunreadpick") {
                bool unread = which == "favunread" || which == "favunreadoff" || which == "favunreadpick";
                marks.set_through(which == "long"            ? "A Playlist Name Long Enough To Clip At The Edge.m3u"
                                  : which == "favunreadpick" ? kFavoritesFile
                                                             : "Road Trip.m3u8");
                if (which == "nocard")
                    app.set_sys(&shot_sys);
                if (which == "favunreadoff") {
                    Prefs pr = shot_prefs.get();
                    pr.playlists = false;
                    shot_prefs.set(pr, 0);
                    app.set_prefs(&shot_prefs);
                }
                open(at, K::PlayThrough);
                at = knob(at + 500, 3);
                acts.push_back({at, [&, which, unread](int) {
                                    if (which == "nocard")
                                        shot_sys.out = true;
                                    if (which == "loading" || which == "loaded" || unread)
                                        favs.reload();
                                }});
                key(at + 100, Ev::KnobSelect);
                if (which == "loaded")
                    acts.push_back({at + 300, [&favs](int) {
                                        std::vector<uint8_t> raw;
                                        favs.loaded(read_or_tmp(favs.file(), raw, kListReadMax), raw,
                                                    leftovers(favs.file()));
                                    }});
                if (unread) {
                    acts.push_back({at + 300, [&favs](int) { favs.loaded(-EFBIG, {}, 0); }});
                    acts.push_back({at + 450, [&app, &broken](int) {
                                        const std::vector<std::string>& v = app.menu().items();
                                        if (std::find(v.begin(), v.end(), kFavsUnreadable) == v.end()) {
                                            fprintf(stderr, "funeos: shot play through: no unreadable line\n");
                                            broken = true;
                                        }
                                    }});
                }
                at += 100;
            } else {
                fprintf(stderr, "shot: unknown play through case %s\n", which.c_str());
                return 2;
            }
        } else if (how == "bootlogo") {
            std::string which = f.size() > 3 ? f[3] : "";
            std::string img = env("FUNEOS_SHOT_PICTURES", "");
            if (which == "row") {
                acts.push_back({at, [&app](int t) { app.settings_page().focus_on(K::BootLogo, t); }});
            } else if (which == "pictures" || which == "nopictures") {
                std::vector<std::string> names;
                if (which == "pictures")
                    names = {"DSC_0412.JPG", "harbour at dusk from the ferry deck, long exposure.jpg", "kyoto 2026.png",
                             "wallpaper.jpg"};
                acts.push_back({at, [&app, names](int t) {
                                    app.settings_page().focus_on(K::BootLogo, t);
                                    app.boot_logo_pictures(names, t);
                                }});
            } else if (which == "land" || which == "port" || which == "confirm") {
                std::string src = img + (which == "port" ? "/port1200.jpg" : "/photo4000.jpg");
                int fd = ::open(src.c_str(), O_RDONLY | O_CLOEXEC);
                Arena ba;
                std::vector<uint8_t> jpg;
                ImageT<X888, Rows> dec;
                std::string why;
                bool ok = fd >= 0 && ba.init(kArtArena) &&
                          encode_cover(fd, kPortraitW, kPortraitH, kBootLogoQuality, ba, jpg, nullptr, &why) == CoverCode::Ok &&
                          decode_backdrop(jpg.data(), jpg.size(), kPortraitW, kPortraitH, ba, dec, &why) == ArtStatus::Ok;
                if (fd >= 0)
                    ::close(fd);
                if (!ok) {
                    fprintf(stderr, "shot: boot logo picture %s: %s\n", src.c_str(), why.c_str());
                    return 2;
                }
                boot_img = Image::from_portrait(dec.mem.data(), dec.w, dec.h);
                bool confirm = which == "confirm";
                acts.push_back({at, [&app, &boot_img, confirm](int t) { app.boot_logo_preview(boot_img, confirm, t); }});
                at += confirm ? 600 : 100;
            } else if (which == "reset") {
                acts.push_back({at - 100, [&app, &shot_prefs](int) {
                                    Prefs pr = shot_prefs.get();
                                    pr.boot_logo = kBootPicture;
                                    shot_prefs.set(pr, 0);
                                    app.set_prefs(&shot_prefs);
                                }});
            } else {
                fprintf(stderr, "shot: unknown boot logo case %s\n", which.c_str());
                return 2;
            }
            at += 500;
        } else if (how == "row") {
            std::string which = f.size() > 3 ? f[3] : "";
            K fk = K::OutputPriority;
            if (which == "eq") {
                std::string path = dirs.data + "/eq/Sennheiser HD 800 S Oratory1990 ParametricEQ.txt";
                const std::string text = "Preamp: -3.0 dB\nFilter 1: ON PK Fc 2400 Hz Gain -3.0 dB Q 1.41\n";
                write_atomic(path, text.data(), text.size());
                acts.push_back({at - 100, [&app, path](int t) {
                                    EqStore& st = app.eq_store();
                                    st.relist(true);
                                    while (st.listing()) {
                                        usleep(1000);
                                        app.tick(t);
                                    }
                                    EqSnap s = st.snapshot(0);
                                    s.key = path;
                                    st.restore(0, s, t);
                                }});
                fk = K::Eq;
            } else if (which == "btnp") {
                Prefs pr = shot_prefs.get();
                pr.output_priority = OutputPriority::Bluetooth;
                shot_prefs.set(pr, 0);
                app.set_prefs(&shot_prefs);
            } else if (which == "logs" || which == "logscopying") {
                shot_sys.logs = which == "logscopying";
                app.set_sys(&shot_sys);
                fk = K::CopyLogs;
            } else if (which == "logscopied" || which == "logsfull" || which == "logsbusy" ||
                       which == "logschecking" || which == "logserrors") {
                shot_sys.card_check = which == "logschecking";
                shot_sys.card_errs = which == "logserrors";
                app.set_sys(&shot_sys);
                acts.push_back({at - 100, [&app, which](int t) {
                                    SysEvent e{SysEvent::LogsCopied};
                                    e.logs.rc = which == "logscopied" ? 0 : 1;
                                    e.logs.line = which == "logsfull"   ? "card free 900 KB, the logs need 26624 KB"
                                                  : which == "logsbusy" ? "card writer lock held by 812"
                                                  : which == "logschecking" || which == "logserrors"
                                                      ? "card /mnt/sd_0 not mounted rw"
                                                      : "";
                                    app.sys_event(e, t);
                                }});
                fk = K::CopyLogs;
            } else if (which == "cardnone" || which == "cardunfinished" || which == "cardbad" ||
                       which == "cardnonedim") {
                shot_sys.out = which == "cardnone" || which == "cardnonedim";
                shot_sys.held = which == "cardunfinished";
                shot_sys.unread = which == "cardunfinished" || which == "cardbad";
                app.set_sys(&shot_sys);
                fk = which == "cardnonedim" ? K::About : K::CardState;
            } else {
                fprintf(stderr, "shot: unknown settings row %s\n", which.c_str());
                return 2;
            }
            acts.push_back({at, [&app, fk](int t) { app.settings_page().focus_on(fk, t); }});
            at += 600;
        } else if (how == "rate") {
            uint32_t rate = (uint32_t)num(3, 44100);
            bool dop = f.size() > 4 && f[4] == "dop";
            std::string mode = f.size() > 5 ? f[5] : "";
            at = std::max(at, 3000);
            int out_at = mode == "swap" ? at + 1000 : 700;
            acts.push_back({600, [&player](int) { player.play({0}, 0, PlayIntent::InOrder); }});
            acts.push_back({out_at, [&player, rate, dop](int) { player.shot_output(rate, fa::OutFormat::S24, dop); }});
            K fk = mode == "unf" ? K::Replaygain : K::SampleRate;
            acts.push_back({at, [&app, fk](int t) { app.settings_page().focus_on(fk, t); }});
            at = mode == "swap" ? out_at : at + 600;
        } else if (how == "focus") {
            std::string which = f.size() > 3 ? f[3] : "";
            static const std::map<std::string, K> keys = {
                {"playthrough", K::PlayThrough}, {"statvol", K::StatusVolume}, {"eareq", K::EarEq},
                {"artists", K::Artists},         {"eq", K::Eq},
                {"chargespeed", K::ChargeSpeed}, {"hold", K::Hold},             {"swapkeys", K::SwapKeys},
                {"fourthkey", K::FourthKey},
                {"priority", K::OutputPriority}, {"volume", K::VolumeStep},     {"gain", K::Gain},
                {"dsdoutput", K::DsdOutput},     {"crossfeed", K::Crossfeed},   {"tube", K::Tube},
                {"samplerate", K::SampleRate},
                {"width", K::Width},
                {"replaygain", K::Replaygain},   {"resume", K::Resume},
                {"normalization", K::Normalization},
                {"quickplay", K::Quickplay},
                {"artistphoto", K::ArtistPhoto}, {"npwhenidle", K::NpWhenIdle}, {"keyboard", K::Keyboard}, {"lockknob", K::LockKnob}, {"offkeys", K::OffKeys},
                {"powermenu", K::PowerMenu},
                {"usbmode", K::UsbMode},         {"phoneapp", K::Companion},    {"scrobble", K::Scrobble},
                {"saver", K::Saver},             {"format", K::Format},
                {"navbutton", K::NavButton},
                {"whenidle", K::WhenIdle},
#ifdef FD_BOARD_A105
                {"restore", K::RestoreAndroid},
#endif
            };
            auto it = keys.find(which);
            K fk = it == keys.end() ? K::None : it->second;
            if (fk == K::Format)
                app.set_sys(&shot_sys);
            bool split = std::find(f.begin(), f.end(), "earsplit") != f.end(), three = false;
#ifndef FD_ALSA
            three = std::find(f.begin(), f.end(), "earthree") != f.end();
#endif
            bool one = fk == K::Eq && f.size() > 4 && f[4] == "eqone";
            if (split || three || one || std::find(f.begin(), f.end(), "earlong") != f.end()) {
                std::string path = dirs.data + (split   ? "/eq/HD 800 S Oratory.txt"
                                                : one   ? "/eq/Sennheiser_HD800S_Oratory1990.txt"
                                                : three ? "/eq/Sennheiser HD 800 S Oratory1990 Harman 2018.txt"
                                                        : "/eq/Sennheiser HD 800 S Oratory1990.txt");
                const std::string text = "Preamp: -3.0 dB\nFilter 1: ON PK Fc 2400 Hz Gain -3.0 dB Q 1.41\n";
                write_atomic(path, text.data(), text.size());
                acts.push_back({at - 300, [&app, path, one](int t) {
                                    EqStore& st = app.eq_store();
                                    st.relist(true);
                                    while (st.listing()) {
                                        usleep(1000);
                                        app.tick(t);
                                    }
                                    st.set_profile(one ? 0 : eq_correction_slot(0), path, t);
                                    app.shot_eq_changed(t);
                                }});
            }
#ifdef FD_BOARD_A105
            if (fk == K::RestoreAndroid) {
                app.set_sys(&shot_sys);
                app.set_restore([] { return true; });
            }
#endif
            if (fk == K::None) {
                fprintf(stderr, "shot: unknown settings focus %s\n", which.c_str());
                return 2;
            }
            if (std::find(f.begin(), f.end(), "nooutput") != f.end())
                acts.push_back({at - 300, [&player](int) { player.shot_no_output(true); }});
            acts.push_back({at, [&app, fk](int t) { app.settings_page().focus_on(fk, t); }});
            at += 600;
        } else if (how == "idle") {
            open(at, K::Idle);
            key(at + 500, Ev::KnobCcw);
            key(at + 700, Ev::KnobSelect);
            acts.push_back({at + 1100, [&app](int t) { app.idle_warning(t); }});
            at += 1100;
        } else if (how == "offkeys") {
            open(at, K::OffKeys);
            key(at + 500, Ev::KnobCw);
            key(at + 700, Ev::KnobSelect);
            at += 700;
        } else if (how == "powermenu") {
            open(at, K::PowerMenu);
            key(at + 500, Ev::KnobCw);
            key(at + 700, Ev::KnobSelect);
            at += 700;
        } else if (how == "hold" || how == "keyboard") {
            std::string m = f.size() > 3 ? f[3] : "";
            open(at, how == "hold" ? K::Hold : K::Keyboard);
            at += 20;
            int turns = m == "pick" ? 1 : how == "keyboard" && m == "set" ? 2 : m == "set" || m == "row" ? 4 : 0;
            for (int i = 0; i < turns; i++) {
                key(at + 600, Ev::KnobCw);
                key(at + 720, Ev::KnobSelect);
                at += i + 1 < turns ? 600 : 720;
            }
            if (m == "row") {
                key(at + 300, Ev::KnobDouble);
                at += 300;
            }
        } else if (how == "suspend") {
            if (f.size() > 3 && f[3] == "jackin") {
                SleepFacts sf;
                sf.flag = true;
                sf.jack_in = true;
                app.set_sleep_facts(sf);
            }
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(K::PowerSuspend, t); }});
            at += 300;
            key(at, Ev::KnobSelect);
#ifdef FD_BOARD_A105
        } else if (how == "reboot") {
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(K::PowerReboot, t); }});
            at += 300;
            key(at, Ev::KnobSelect);
#endif
        } else if (how == "export" || how == "importsheet" || how == "importconfirm" || how == "imported") {
            auto settle = [&app](int t) {
                for (int i = 0; i < 5000 && (app.eq_store().listing() || app.exporting_settings()); i++) {
                    usleep(1000);
                    app.tick(t);
                }
            };
            if (std::find(f.begin(), f.end(), "sys") != f.end())
                app.set_sys(&shot_sys);
            acts.push_back({at - 100, settle});
            open(at, how == "export" ? K::ExportSettings : K::ImportSettings);
            at += 20;
            if (how == "export") {
                acts.push_back({at + 100, settle});
                at += 100;
            } else if (how != "importsheet") {
                key(at + 600, Ev::KnobSelect);
                at += 600;
            }
            if (how == "imported") {
                key(at + 900, Ev::KnobCcw);
                key(at + 1000, Ev::KnobSelect);
                acts.push_back({at + 1100, settle});
                at += 1100;
            }
        } else if (how == "folders" || how == "about" || how == "clock") {
            std::string m = f.size() > 3 ? f[3] : "";
            if (how == "about" && (m == "news" || m == "sysnews"))
                app.set_news(shot_news("1"));
            if (how == "about" && m == "sysnews")
                app.set_sys(&shot_sys);
            if (how == "about" && (m == "full" || m == "checking" || m == "long" || m == "gpuoff" || m == "adboff" ||
                                   m == "package")) {
                if (m == "long")
                    app.set_about("v0.2.0-96-g09282bc-dirty", "/usr/bin/funeos", dirs.root);
                if (m == "package") {
                    app.set_about("v0.5.1", "/data/funeos/player/funeos", dirs.root);
                    app.set_package(true);
                    shot_sys.fw_ver = "v0.5.0";
                    if (f.size() > 4 && f[4] == "low")
                        acts.push_back({100, [&app](int t) { app.set_unit_low(true, t); }});
                    if (f.size() > 4 && f[4] == "news")
                        app.set_news(shot_news("1"));
                }
#ifdef FD_GL
                app.shot_gpu_off(m == "gpuoff");
#endif
                shot_sys.adb_down = m == "adboff";
                app.set_sys(&shot_sys);
                acts.push_back({600, [&player](int) { player.play({0}, 0, PlayIntent::InOrder); }});
                acts.push_back({700, [&player](int) { player.shot_output(44100, fa::OutFormat::S24); }});
                at = std::max(at, 5000);
                if (m == "checking")
                    acts.push_back({at - 100, [&](int) { shot_sys.checking = true; }});
            }
            open(at, how == "folders" ? K::Folders : how == "about" ? K::About : K::DateTime);
            at += 20;
            if (how == "about" && m == "package" && f.size() > 4 && f[4] == "builtin") {
                key(at + 600, Ev::KnobCw);
                at += 600;
            }
            if (how == "about" && m == "package" && f.size() > 4 && f[4] == "up") {
                key(at + 600, Ev::KnobCcw);
                at += 600;
            }
            if (how == "about" && f.size() > 4 && f[4] == "drag") {
                acts.push_back({at + 600, [&app](int t) {
                                    const Menu& m = app.menu();
                                    if (m.pinned() > 0)
                                        return;
                                    Rect r = m.row_rect(m.first());
                                    fx x = canvas_w() / 2, y = fx_div(fx_int((r.y0 + r.y1) / 2), ppu());
                                    fx to = y + 2 * tok::touchSlop, end = to + (fx)m.offset();
                                    app.event({Ev::TouchDown, t, x, y}, t);
                                    app.event({Ev::TouchMove, t + 16, x, to}, t + 16);
                                    app.event({Ev::TouchMove, t + 32, x, end}, t + 32);
                                    app.event({Ev::TouchMove, t + 140, x, end}, t + 140);
                                    app.event({Ev::TouchUp, t + 160, x, end}, t + 160);
                                }});
                at += 600;
            }
            if (how == "clock") {
                key(at + 600, Ev::KnobSelect);
                key(at + 1100, Ev::KnobCw);
                at += 1100;
                if (m == "edit") {
                    key(at + 100, Ev::KnobDouble);
                    key(at + 1000, Ev::KnobCw);
                    key(at + 1120, Ev::KnobSelect);
                    key(at + 1620, Ev::KnobCcw);
                    at += 1620;
                } else if (m == "edgeback") {
                    gestures_on();
                    at = drag(at + 400, 2, 160, line(2, 160, 120, 160, 6));
                } else if (m == "tapstep") {
                    pick_expand(at + 300, 0);
                    pick_tap(at + 800, 0, 1);
                    at += 1400;
                }
            }
        } else if (how == "type") {
            std::string m = f.size() > 3 ? f[3] : "";
            auto fh = [&f](const char* x) { return std::find(f.begin() + 3, f.end(), x) != f.end(); };
            if (fh("nov"))
                shot_wall = kShotNovWall;
            if (fh("d31"))
                shot_wall = kShotD31Wall;
            if (fh("noon"))
                shot_wall = kShotNoonWall;
            if (fh("y2000"))
                shot_wall = kShotY2000Wall;
            if (fh("y2099"))
                shot_wall = kShotY2099Wall;
            if (fh("12h")) {
                Prefs pr = shot_prefs.get();
                pr.clock = ClockMode::H12;
                shot_prefs.set(pr, 0);
                app.set_prefs(&shot_prefs);
            }
            bool zone = m == "zone" || m == "zonestep", page = m == "date" || m == "time";
            bool city = m == "zone" && f.size() > 5 && f[4] == "city";
            bool list_at = m == "zone" && f.size() > 5 && f[4] == "at";
            int ctry = -1;
            for (int i = 0; (city || list_at) && ctry < 0 && i < (int)std::size(tzdata::kCountries); i++)
                if (f[5].size() == 1 ? tzdata::kCountries[i].name[0] == f[5][0] : f[5] == tzdata::kCountries[i].code)
                    ctry = i;
            if ((city || list_at) && ctry < 0) {
                fprintf(stderr, "funeos: shot: no country %s in tzdata %s\n", f[5].c_str(), tzdata::kRelease);
                broken = true;
            }
            bool zmax = fh("max"), zmin = fh("min"), zwest = fh("west"), net = fh("net"), fail = fh("fail");
            bool fixture = zmax || zmin || zwest || net || fail || fh("known");
            int place = -1;
            if (city && ctry >= 0 && fh("known"))
                place = tzdata::kCountries[ctry].first + tzdata::kCountries[ctry].count / 2;
            if (zone || fixture)
                app.set_play_log(&shot_log);
            if (fixture) {
                int32_t z = zmax ? 14 * 3600 : zmin ? -12 * 3600 : zwest ? -(3 * 3600 + 1800) : 9 * 3600;
                if (place >= 0)
                    z = tz::offset_at(place, shot_wall);
                shot_log.zone(true, z);
                app.set_clock([&shot_wall] { return shot_wall; }, [&shot_wall, fail](int64_t s) {
                    if (!fail)
                        shot_wall = s;
                    return !fail;
                });
                if (net)
                    app.set_net_time([&shot_wall, z] { return shot_wall - z; }, [] { return true; });
                if (place >= 0) {
                    shot_log.set_meta(tz::place_meta({tzdata::kZones[place].id, shot_wall - z}));
                    app.zone_boot();
                }
            } else if (page && fh("done")) {
                app.set_clock([&shot_wall] { return shot_wall; }, [&shot_wall](int64_t s) {
                    shot_wall = s;
                    return true;
                });
            }
            int field = zone ? 2 : m == "time" ? 1 : 0;
            if (m == "row")
                acts.push_back({at, [&app](int t) { app.settings_page().focus_on(K::DateTime, t); }});
            else
                open(at, K::DateTime);
            for (int i = 0; i < field; i++)
                key(at + 600 + i * 120, Ev::KnobCw);
            at += 600 + field * 120;
            if (m == "zonestep") {
                key(at + 200, Ev::KnobSelect);
                at += 200;
                if (!fh("open")) {
                    key(at + 200, zmax ? Ev::KnobCcw : Ev::KnobCw);
                    at += 200;
                }
                if (fh("accept")) {
                    key(at + 200, Ev::KnobSelect);
                    at += 200;
                }
                if (fh("hold")) {
                    key(at + 200, Ev::PlayHold);
                    at += 200;
                }
                at += 200;
            } else if ((city || list_at) && ctry >= 0) {
                key(at + 200, Ev::KnobSelect);
                at += 700 + app.over_ms(Over::Sheet, false);
                acts.push_back({at, [&app, ctry](int t) {
                                    if (app.overlay() == Over::Sheet && app.menu().title() == "zone")
                                        app.shot_sheet_focus(ctry > 0 ? ctry - 1 : 1, t);
                                }});
                key(at + 20, ctry > 0 ? Ev::KnobCw : Ev::KnobCcw);
                at += 400;
                if (city) {
                    key(at, Ev::KnobSelect);
                    at += 400;
                }
                acts.push_back({at + 100, [&app, &broken, ctry, city](int) {
                                    const Menu& u = app.menu();
                                    const auto& k = tzdata::kCountries[ctry];
                                    if (app.overlay() != Over::Sheet || u.title() != (city ? k.name : "zone") ||
                                        (!city && u.focus() != ctry)) {
                                        fprintf(stderr, "funeos: shot: the %s sheet did not open on %s\n",
                                                city ? "city" : "zone", k.code);
                                        broken = true;
                                    }
                                }});
                at += 200;
                if (fh("drag") || fh("dragging") || fh("dragback")) {
                    constexpr int kMoves = 6;
                    auto touch = [&app, &broken](Ev k, int i, int t) {
                        const Menu& u = app.menu();
                        Rect w = u.window();
                        fx x = canvas_w() / 2, y = fx_div(fx_int((w.y0 + 3 * w.y1) / 4), ppu()),
                           to = y - 2 * tok::touchSlop, far = fx_div(fx_int((w.y1 - w.y0) * 2 / 5), ppu());
                        if (app.overlay() != Over::Sheet || !u.scrolls()) {
                            fprintf(stderr, "funeos: shot: the sheet has no rows out of view\n");
                            broken = true;
                            return;
                        }
                        app.event({k, t, x, i < 0 ? y : to - far / kMoves * i}, t);
                    };
                    acts.push_back({at, [touch](int t) { touch(Ev::TouchDown, -1, t); }});
                    for (int i = 0; i <= kMoves; i++)
                        acts.push_back({at + 16 * (i + 1), [touch, i](int t) { touch(Ev::TouchMove, i, t); }});
                    acts.push_back({at + 230, [touch](int t) { touch(Ev::TouchMove, kMoves, t); }});
                    if (fh("drag"))
                        acts.push_back({at + 250, [touch](int t) { touch(Ev::TouchUp, kMoves, t); }});
                    at += 300;
                    if (fh("dragback"))
                        key(at, Ev::KnobDouble);
                }
            } else if (page) {
                bool refused = fh("refused"), done = refused || fh("done"), step = done || fh("step");
                int col = fh("col2") ? 2 : (fh("col1") || fh("d31")) ? 1 : 0;
                key(at + 200, Ev::KnobSelect);
                at += 500 + app.over_ms(Over::Picker, false);
                if (fh("collapsed")) {
                    acts.push_back({at, [&app](int t) {
                                        Scope scope(Fit::Kept, "shot.picker");
                                        int c = app.overlay() == Over::Picker ? app.picker().expanded() : -1;
                                        fx x = 0, y = 0;
                                        if (c < 0 || !app.picker().center(c, 0, t, x, y))
                                            return;
                                        app.event(std_event({Ev::TouchDown, t, x, y}), t);
                                        app.event(std_event({Ev::TouchUp, t + 50, x, y}), t + 50);
                                    }});
                    acts.push_back({at + 400, [&app, &broken](int) {
                                        if (app.overlay() != Over::Picker || app.picker().expanded() >= 0) {
                                            fprintf(stderr, "funeos: shot: the picker kept a column expanded\n");
                                            broken = true;
                                        }
                                    }});
                    at += 500;
                }
                if (step || fh("expand")) {
                    pick_expand(at, col);
                    at += 500;
                }
                if (fh("flick")) {
                    auto pt = std::make_shared<std::pair<fx, fx>>(-1, -1);
                    auto move = [&](int when, Ev type, fx dy) {
                        acts.push_back({when, [&app, pt, type, dy](int t) {
                                            if (pt->first >= 0)
                                                app.event(std_event({type, t, pt->first, pt->second + dy}), t);
                                        }});
                    };
                    acts.push_back({at, [&app, &broken, pt, col](int t) {
                                        Scope scope(Fit::Kept, "shot.picker");
                                        if (app.overlay() != Over::Picker ||
                                            !app.picker().center(col, 0, t, pt->first, pt->second)) {
                                            fprintf(stderr, "funeos: shot: no picker column %d to flick\n", col);
                                            broken = true;
                                        }
                                    }});
                    move(at + 1, Ev::TouchDown, 0);
                    for (int i = 1; i <= 5; i++)
                        move(at + 1 + 16 * i, Ev::TouchMove, -fx_int(12 * i));
                    move(at + 97, Ev::TouchUp, -fx_int(60));
                    at += 4000;
                }
                if (step) {
                    pick_tap(at, col, zmin ? -1 : 1);
                    at += 700;
                }
                if (done) {
                    pick_tap(at, -1 - ClockPicker::Done, 0);
                    at += 300;
                }
                if (fh("cancel")) {
                    pick_tap(at, -1 - ClockPicker::Cancel, 0);
                    at += 300;
                }
                if (refused)
                    acts.push_back({at + 100, [&app, &broken](int) {
                                        if (app.overlay() != Over::Picker || !app.shot_toast_shown()) {
                                            fprintf(stderr, "funeos: shot: the refused done left no picker toast\n");
                                            broken = true;
                                        }
                                    }});
                at += 200;
            }
        } else if (how == "update" || how == "updated" || how == "updatefail") {
            app.set_sys(&shot_sys);
            open(at, K::About);
            at += 300;
            if (how == "update") {
                key(at + 300, Ev::KnobSelect);
            } else if (how == "updated") {
                int n = num(3, 1);
                bool unknown = f.size() > 4 && f[4] == "key", wide = f.size() > 4 && f[4] == "long";
                acts.push_back({at + 300, [&app, n, unknown, wide](int t) {
                                    SysEvent e{SysEvent::UpdateReady};
                                    e.upt.sign = (UptSign)n;
                                    e.upt.name = board::kUpdateFile;
                                    e.upt.version = wide ? "v0.4.10.999" : "v0.4.0";
                                    if (unknown)
                                        e.upt.why = "statement key";
                                    app.sys_event(e, t);
                                }});
                if (std::find(f.begin(), f.end(), "busy") != f.end()) {
                    acts.push_back({at + 900, [&app, &shot_sys](int t) {
                                        shot_sys.busy = true;
                                        shot_sys.rec.live = true;
                                        for (int i = 0; i < 4; i++)
                                            app.event({Ev::KnobCcw, t}, t);
                                        app.event({Ev::KnobSelect, t}, t);
                                    }});
                    at += 900;
                }
            } else {
                int n = num(3, 0);
                acts.push_back({at + 300, [&app, n](int t) {
                                    SysEvent e{SysEvent::UpdateFailed};
                                    e.update = (UpdateNote)n;
                                    e.upt.name = board::kUpdateFile;
                                    e.upt.other = board::kUpdateOther;
                                    if constexpr (board::kUpdateKind == board::UpdateKind::A105Ab) {
                                        static const char* const words[] = {"interrupted", "battery", "nofile",
                                                                            "badsig", "seq", "size", "stale", "tries",
                                                                            "write", "arm", "no room", "copy failed"};
                                        int w = n - (int)UpdateNote::Result;
                                        UptInfo unknown;
                                        unknown.why = "statement key";
                                        if (w >= 0 && w <= (int)(sizeof(words) / sizeof(*words))) {
                                            e.update = UpdateNote::Result;
                                            e.upt.other = w < 10   ? upt_result_text(words[w])
                                                          : w < 12 ? upt_keep_text(words[w])
                                                                   : upt_confirm_text(unknown);
                                        }
                                        if (w == 13) {
                                            std::string model = "arm model: dtbo_a equals no dtbo entry and "
                                                                "/data/funeos/model names no known model";
                                            e.update = UpdateNote::Result;
                                            e.upt.other = upt_result_text(model);
                                            e.upt.title = upt_result_title(model);
                                        }
                                    }
                                    app.sys_event(e, t);
                                }});
            }
            at += 300;
        } else if (how == "fwpick" || how == "fwkeep") {
            bool keep = how == "fwkeep";
            app.set_sys(&shot_sys);
            FwImage r;
            r.cls = FwClass::Signed;
            r.version = "v0.6.0";
            r.build = "0123abcd";
            r.seq = 6000000;
            r.id = r.root = r.cardfw = r.rescue = true;
            r.name = r.path = std::string("funeos-firmware/") + board::kName + "-v0.6.0.upt";
            r.title = "fune " + fw_shown(r.version, r.build, r.name);
            if (keep) {
                shot_sys.fw_ver = r.version;
                shot_sys.fw_bld = r.build;
                shot_sys.fw_checks = true;
                app.set_keepk(true, [] { return true; });
                open(at, K::About);
                at += 600;
                FwList fl;
                fl.rows = {r};
                acts.push_back({at, [&app, fl](int t) {
                                    SysEvent e{SysEvent::FwReady};
                                    e.fw = fl;
                                    app.sys_event(e, t);
                                }});
                at += 1000;
                acts.push_back({at, [&app](int t) {
                                    for (int i = 0; i < 16 && app.sheet_focus_path() != "\nkeep"; i++)
                                        app.event({Ev::KnobCw, t}, t);
                                    app.event({Ev::KnobSelect, t}, t);
                                }});
                at += 300;
            }
            acts.push_back({at, [&app, r](int t) {
                                SysEvent e{SysEvent::FwChecked};
                                e.ok = true;
                                e.img = r;
                                app.sys_event(e, t);
                            }});
            at += keep ? 900 : 300;
            if (!keep && std::find(f.begin(), f.end(), "busy") != f.end()) {
                acts.push_back({at + 300, [&app, &shot_sys](int t) {
                                    shot_sys.rec.live = true;
                                    for (int i = 0; i < 4; i++)
                                        app.event({Ev::KnobCcw, t}, t);
                                    app.event({Ev::KnobSelect, t}, t);
                                }});
                at += 600;
            }
        } else if (how == "news") {
            app.set_news(shot_news(f.size() > 3 ? f[3] : "1"));
            open(at, K::About);
            key(at + 600, Ev::KnobSelect);
            at += 600;
            if (f.size() > 4 && f[4] == "end")
                at = knob(at + 600, 64);
#ifdef FD_IMAGE_NOTICE
        } else if (how == "imagenotice") {
            std::string m = f.size() > 3 ? f[3] : "";
            app.set_sys(&shot_sys);
            app.set_about("v0.6.1", "/usr/bin/funeos", dirs.root);
            shot_sys.fw_ver = "v0.6.1";
            acts.push_back({at, [&app, m](int) {
                                FwNotice n;
                                n.statement = "shot";
                                n.st.version = m == "16" ? "v0.7.15" : m == "long" ? "v0.10.100.999" : "v0.7.0";
                                n.st.seq = sig::fwseq(n.st.version);
                                if (m == "16")
                                    for (int v = 15; v >= 0; v--) {
                                        std::string s = "v0.7." + std::to_string(v);
                                        n.notes += s + " Library loads faster on big cards\n" + s + " Clock fix\n" + s +
                                                   " Scrobbling fixes\n";
                                        if (v % 5)
                                            n.player.push_back(s);
                                    }
                                else if (m == "long")
                                    n.notes = n.st.version + " " + std::string(sig::kChangeText, 'W') + "\n" +
                                              n.st.version + " Album pages open faster on large cards\n";
                                else
                                    n.notes = n.st.version + " Library loads faster on big cards\n" + n.st.version +
                                              " Clock fix\n";
                                app.notice_ready(std::move(n));
                            }});
            at += 300;
            if (m == "row") {
                key(at + 600, Ev::KnobSelect);
                at += 1200;
                open(at, K::About);
                at += 600;
                acts.push_back({at, [&app](int t) {
                                    SysEvent e{SysEvent::FwReady};
                                    e.fw.images = false;
                                    e.fw.image_off = true;
                                    app.sys_event(e, t);
                                }});
                at += 600;
            }
            if (f.size() > 4 && f[4] == "scrolled") {
                key(at + 1000, Ev::KnobCw);
                key(at + 1120, Ev::KnobCw);
                key(at + 1240, Ev::KnobCw);
                at += 1240;
            }
#endif
        } else if (how == "package" || how == "builtin") {
            std::string m = f.size() > 3 ? f[3] : "";
            shot_sys.out = m == "nocard";
            app.set_sys(&shot_sys);
            app.set_about(m == "longrun" ? "v0.5.10.12" : "v0.5.1.2", "/data/funeos/player/funeos", dirs.root);
            app.set_package(true);
            shot_sys.fw_ver = "v0.5.0";
            shot_sys.fw_checks = m == "checking";
            auto row = [](const char* line, const char* v) {
                FwImage r;
                r.package = true;
                r.name = std::string("funeos-player/") + board::kName + "-player-" + v + ".fnpl";
                r.path = r.name;
                fw_pl_read(line, r);
                return r;
            };
            std::vector<FwImage> pk = {row("pin v0.6.1 6001000 v0.6.0", "v0.6.1"),
                                       row("ok v0.5.1.3 5001003 v0.5.0", "v0.5.1.3"),
                                       row("ok v0.5.1.2 5001002 v0.5.0", "v0.5.1.2"),
                                       row("older v0.5.1.1 5001001 v0.5.0", "v0.5.1.1")};
            if (m == "long")
                pk.push_back(row("pin v0.5.10.12 5010012 v0.5.0.1", "v0.5.10.12"));
            if (m == "longrun") {
                FwImage r = row("ok v0.5.10.12 5010012 v0.5.0", "v0.5.10.12");
                pk.push_back(r);
                r.name = r.path = std::string(board::kName) + "-player-v0.5.10.12.fnpl";
                pk.push_back(r);
            }
            FwList fl;
            fw_packages(fl, pk, 0, 5001002);
            if (m == "devrow") {
                FwImage d;
                int n = std::clamp(num(4, 0), 0, 21);
                d.cls = FwClass::Signed;
                d.test = d.running = d.id = true;
                d.version = std::string("v0.6.0-textwrapdevbuildcheck").substr(0, 7 + (size_t)n);
                d.name = d.path = std::string("test/") + board::kName + "-" + d.version + ".upt";
                d.title = "fune " + fw_shown(d.version, d.build, d.name);
                fl.rows.insert(fl.rows.begin(), d);
            }
            bool notread = m == "notread" || m == "notreadtimed" || m == "notreadpkg" || m == "notreadboth" ||
                           m == "pkgtimed" || m == "cuttimed";
            if (notread || m == "notlisted" || m == "capped" || m == "cappedtimed" || m == "empty" || m == "record") {
                fl.record = true;
                fl.not_listed = m == "notlisted" ? 4096 : 0;
                fl.not_read = notread ? 4096 : 0;
                fl.cut = m == "notread" || m == "notreadboth" || m == "cuttimed";
                fl.pkg_cut = m == "notreadpkg" || m == "notreadboth" || m == "pkgtimed";
                fl.timed = m == "notreadtimed" || m == "pkgtimed" || m == "cuttimed";
                fl.capped = m == "capped" || m == "cappedtimed";
                fl.walk_timed = m == "cappedtimed";
                if (m == "empty" || m == "record") {
                    FwImage k;
                    k.known = true;
                    k.version = "v0.4.5";
                    k.name = std::string(board::kName) + ".upt.v0.4.5-0123abcd.bak";
                    k.path = k.name;
                    k.title = "fune " + fw_shown(k.version, k.build, k.name);
                    if (m == "empty")
                        fl.rows.clear();
                    fl.rows.push_back(k);
                }
            }
            if (m == "busy" || m == "nocard") {
                fl = FwList{};
                fl.busy = m == "busy";
            }
            if constexpr (board::kUpdateKind == board::UpdateKind::A105Ab) {
                fl.images = false;
                fl.recovery_row = m != "empty" && m != "busy" && m != "nocard";
                fl.recovery.name = fl.recovery.path = board::kUpdateFile;
                if (m == "empty")
                    fl.rows.clear();
            }
            if (how == "builtin") {
                open(at, K::About);
                key(at + 300, Ev::KnobCw);
                key(at + 420, Ev::KnobSelect);
                at += 1400;
            } else if (m == "prompt" || m == "prompt16" || m == "prompt3" || m == "promptwide" || m == "image" ||
                       m == "image3" || m == "imagenone" || m == "imagelong" || m == "imageunsigned") {
                std::string v = f.size() > 4 ? f[4] : "", turns = f.size() > 5 ? f[5] : v;
                acts.push_back({at, [&app, m, v](int t) {
                                    SysEvent e{SysEvent::PlFinished};
                                    e.pl.ok = true;
                                    FwImage& r = e.pl.img;
                                    bool image = m == "image" || m == "image3" || m == "imagenone" ||
                                                 m == "imagelong" || m == "imageunsigned";
                                    e.pl.kind = image ? PlJob::Image : PlJob::Ready;
                                    r.package = !image;
                                    r.version = m == "imagelong"       ? "v0.6.0-1234-g1a2b3c4d5e6f"
                                                : m == "imageunsigned" ? "v0.7.0-1234-g1a2b3c4d5e6f"
                                                : image                ? "v0.6.0"
                                                : m == "prompt16"      ? "v0.5.17"
                                                                       : "v0.5.1.3";
                                    r.seq = image ? 6000000 : m == "prompt16" ? 5017000 : 5001003;
                                    r.cls = m == "imageunsigned" ? FwClass::Unsigned : FwClass::Signed;
                                    r.id = r.root = r.cardfw = image;
                                    r.rescue = image && v != "norescue";
                                    r.older = image && v == "older";
                                    r.name = image ? std::string(board::kUpdateFile)
                                                   : std::string("funeos-player/") + board::kName + "-player-" +
                                                         r.version + ".fnpl";
                                    r.title = image ? fw_shown(r.version, r.build, r.name) : "fune " + r.version;
                                    if (image) {
                                        FwImage k;
                                        k.known = true;
                                        k.version = "v0.4.5";
                                        k.name = std::string(board::kName) + ".upt.v0.4.5-0123abcd.bak";
                                        k.title = "fune " + fw_shown(k.version, k.build, k.name);
                                        e.pl.list.record = true;
                                        e.pl.list.rows = {k};
                                    }
                                    std::string n = m == "prompt16"                   ? "16"
                                                    : m == "prompt3" || m == "image3" ? "three"
                                                    : m == "promptwide"               ? "wide"
                                                    : m == "imagenone"                ? ""
                                                                                      : "1";
                                    for (const FwChange& c : shot_news(n))
                                        for (const std::string& l : c.lines)
                                            r.changes += (m == "prompt16" ? c.version : r.version) + " " + l + "\n";
                                    app.sys_event(e, t);
                                }});
                at += 300;
                if (turns == "scrolled" || turns == "back") {
                    key(at + 1000, Ev::KnobCw);
                    key(at + 1120, Ev::KnobCw);
                    key(at + 1240, Ev::KnobCw);
                    at += 1240;
                }
                if (turns == "turn") {
                    key(at + 1000, Ev::KnobCw);
                    at += 1000;
                }
                if (turns == "turn2") {
                    key(at + 1000, Ev::KnobCw);
                    key(at + 1120, Ev::KnobCw);
                    at += 1120;
                }
                if (turns == "back") {
                    key(at + 120, Ev::KnobCcw);
                    key(at + 240, Ev::KnobCcw);
                    at += 240;
                }
                if (turns == "dragbody" || turns == "dragnotes") {
                    bool notes = turns == "dragnotes";
                    acts.push_back({at + 1000, [&app, &broken, notes](int t) {
                                        const Menu& mn = app.menu();
                                        Rect r = mn.row_rect(0);
                                        int y0 = r.y0, y1 = r.y1;
                                        if (notes) {
                                            y0 = y1 = -1;
                                            for (int py = 0; py < kPortraitH; py++)
                                                if (mn.notes_hit(fx_div(fx_int(py), ppu()))) {
                                                    y0 = y0 < 0 ? py : y0;
                                                    y1 = py + 1;
                                                }
                                        }
                                        fx x = canvas_w() / 2, y = fx_div(fx_int((y0 + y1) / 2), ppu());
                                        if (app.overlay() != Over::Dialog || y1 <= y0 || mn.notes_hit(y) != notes ||
                                            (!notes && !mn.lead_hit(y))) {
                                            fprintf(stderr, "funeos: shot: the ask has no %s to drag\n",
                                                    notes ? "change lines" : "body");
                                            broken = true;
                                            return;
                                        }
                                        fx d = fx_div(fx_int(y1 - y0), ppu());
                                        app.event({Ev::TouchDown, t, x, y}, t);
                                        app.event({Ev::TouchMove, t + 16, x, y - d}, t + 16);
                                        app.event({Ev::TouchUp, t + 32, x, y - d}, t + 32);
                                    }});
                    at += 1000;
                }
            } else if (m == "notice") {
                acts.push_back({at, [&shot_prefs](int t) {
                                    Prefs p = shot_prefs.get();
                                    p.auto_notice = false;
                                    shot_prefs.set(p, t);
                                }});
                at += 300;
                if (f.size() > 4 && f[4] == "turn") {
                    key(at + 1000, Ev::KnobCcw);
                    at += 1000;
                }
            } else if (m == "quiet") {
                acts.push_back({at, [&app](int t) {
                                    SysEvent e{SysEvent::PlEnded};
                                    e.quiet = FwQuiet{"ok", "v0.5.1.3", 0, false};
                                    app.sys_event(e, t);
                                    SysEvent a{SysEvent::PlFinished};
                                    a.pl.kind = PlJob::Arm;
                                    a.pl.matched = true;
                                    a.pl.img.version = "v0.5.1.3";
                                    a.pl.img.seq = 5001003;
                                    app.sys_event(a, t);
                                }});
                key(at + 300, Ev::KnobCw);
                at += 300;
            } else if (m == "confirm") {
                acts.push_back({at, [&app, r = fl.rows[1]](int t) {
                                    SysEvent e{SysEvent::FwChecked};
                                    e.ok = true;
                                    e.img = r;
                                    app.sys_event(e, t);
                                }});
                at += 300;
            } else if (m == "uptconfirm" || m == "uptpush") {
                if (m == "uptpush") {
                    acts.push_back(
                        {at, [&app](int t) { app.link_update_ready(t, false, board::kUpdateFile, "", "", 0); }});
                    at += 300;
                }
                acts.push_back({at, [&app](int t) {
                                    SysEvent e{SysEvent::UpdateReady};
                                    e.upt.name = board::kUpdateFile;
                                    e.upt.version = "v0.6.0";
                                    e.upt.sign = UptSign::Signed;
                                    for (const FwChange& c : shot_news("1"))
                                        for (const std::string& l : c.lines)
                                            e.upt.changes += e.upt.version + " " + l + "\n";
                                    app.sys_event(e, t);
                                }});
                at += 300;
            } else if (m == "low") {
                acts.push_back({at, [&app](int t) { app.set_unit_low(true, t); }});
            } else if (m == "result") {
                acts.push_back({at, [&app](int t) {
                                    SysEvent e{SysEvent::UpdateFailed};
                                    e.update = UpdateNote::Result;
                                    std::pair<std::string, std::string> r =
                                        fw_pl_result("fune v0.5.1 installed", update_battery_min());
                                    e.upt.title = r.first;
                                    e.upt.other = r.second;
                                    app.sys_event(e, t);
                                }});
            } else {
                open(at, K::About);
                at += 600;
                acts.push_back({at, [&app, fl](int t) {
                                    SysEvent e{SysEvent::FwReady};
                                    e.fw = fl;
                                    app.sys_event(e, t);
                                }});
                at += 600;
                if (m == "pin") {
                    key(at + 1000, Ev::KnobCw);
                    key(at + 1120, Ev::KnobSelect);
                    at += 1120;
                } else if (m == "checking") {
                    key(at + 1000, Ev::KnobCw);
                    key(at + 1120, Ev::KnobCw);
                    key(at + 1240, Ev::KnobSelect);
                    at += 1240;
                } else if (m == "long" && f.size() > 4 && f[4] == "focus") {
                    key(at + 1000, Ev::KnobCw);
                    key(at + 1120, Ev::KnobCw);
                    at += 1120;
                } else if (m == "rows") {
                    key(at + 1000, Ev::KnobCw);
                    at += 1000;
                } else if (m == "minor") {
                    key(at + 1000, Ev::KnobSelect);
                    at += 1300;
                }
                if (f.size() > 4 && f[4] == "bottom")
                    at = knob(at + 600, 12);
                if (f.size() > 4 && f[4] == "root")
                    at = knob(at + 600, 3);
            }
        } else if (how == "format") {
            app.set_sys(&shot_sys);
            std::string m = f.size() > 3 ? f[3] : "";
            bool refused = m == "refused" || m == "refusedro";
            if (m == "unread")
                acts.push_back({0, [&](int) { shot_sys.unread = true; }});
            if (m == "large")
                acts.push_back({0, [&](int) { shot_sys.large = true; }});
            if (m == "sheetexfat")
                acts.push_back({0, [&](int) { shot_sys.fs = FormatFs::Exfat; }});
            if (m == "unfinished")
                acts.push_back({0, [&](int) { shot_sys.unread = shot_sys.held = true; }});
            tab(at, Ev::Next, false);
            at += 1000;
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(K::Format, t); }});
            at += 300;
            if (m == "confirm" || m == "unread" || m == "large" || m == "unfinished" || m == "sheet" ||
                m == "sheetexfat" || m == "sheetback")
                key(at, Ev::KnobSelect);
            else if (m == "capped")
                acts.push_back({at, [&app](int t) { app.sys_event({SysEvent::Toast, SdNote::FormatCapped}, t); }});
            else if (m == "screen")
                acts.push_back({at, [&](int) { shot_sys.fmt = true; }});
            else if (m == "keep" || refused)
                acts.push_back({at, [&](int) {
                                    shot_sys.keep = true;
                                    shot_sys.rec.live = true;
                                    shot_sys.rec.trigger = RunTrigger::KnownGood;
                                    shot_sys.rec.step = RunStep::KnownGood;
                                }});
            else if (m == "done" || m == "fail")
                acts.push_back({at, [&app, m](int t) {
                                    app.sys_event({SysEvent::Toast, m == "done" ? SdNote::Formatted : SdNote::FormatFailed},
                                                  t);
                                }});
            if (*board::kMkfsExfat && !board::kExfatReadOnly &&
                (m == "confirm" || m == "unread" || m == "unfinished")) {
                key(at + 700, Ev::KnobSelect);
                at += 700;
            }
            if (m == "sheetback") {
                at = knob(at + 700, 1);
                key(at + 200, Ev::KnobSelect);
                key(at + 1700, Ev::KnobDouble);
                at += 1700;
            }
            if (refused) {
                at += 700;
                SdNote sn = m == "refused" ? SdNote::FormatUnitFull : SdNote::FormatUnitReadOnly;
                acts.push_back({at, [&, sn](int t) {
                                    shot_sys.keep = false;
                                    shot_sys.rec.live = false;
                                    app.sys_event({SysEvent::Toast, sn}, t);
                                }});
            }
        } else if (how == "recovery") {
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(K::PowerRecovery, t); }});
            at += 300;
            key(at, Ev::KnobSelect);
#ifdef FD_BOARD_A105
        } else if (how == "restore") {
            app.set_sys(&shot_sys);
            app.set_restore([] { return true; });
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(K::RestoreAndroid, t); }});
            at += 300;
            if (f.size() > 3 && (f[3] == "confirm" || f[3] == "cancel"))
                key(at, Ev::KnobSelect);
            if (f.size() > 3 && f[3] == "cancel") {
                key(at + 700, Ev::KnobSelect);
                at += 700;
            }
#endif
        } else if (how == "check") {
            app.set_sys(&shot_sys);
            std::string m = f.size() > 3 ? f[3] : "";
            tab(at, Ev::Next, false);
            at += 1000;
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(K::CheckCard, t); }});
            at += 300;
            if (m == "confirm")
                key(at, Ev::KnobSelect);
            else if (m == "checking")
                acts.push_back({at, [&](int) { shot_sys.card_check = true; }});
        } else if (how == "eject") {
            app.set_sys(&shot_sys);
            std::string m = f.size() > 3 ? f[3] : "";
            if (m == "ejecting") {
                shot_sys.rel = true;
                shot_sys.rel_then = SdThen::Eject;
            }
            shot_sys.ejected = m == "ejected";
            tab(at, Ev::Next, false);
            at += 1000;
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(K::EjectCard, t); }});
            at += 300;
        } else if (how == "priority") {
            std::string which = f.size() > 3 ? f[3] : "";
            Prefs pr = shot_prefs.get();
            if (which == "newest")
                pr.output_priority = OutputPriority::Newest;
            else if (which == "bluetooth")
                pr.output_priority = OutputPriority::Bluetooth;
            else if (which == "headphones")
                pr.output_priority = OutputPriority::Headphones;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
            if (which == "headphones")
                app.jack_edge(JackState::Out, 0);
        } else if (how == "autobt") {
            acts.push_back({300, [&app](int t) { app.bt_model(shot_bt({"headphones"}, t), t); }});
        } else if (how == "scrobble") {
            Prefs pr = shot_prefs.get();
            pr.scrobble = Scrobble::On;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
            uint8_t parked = f.size() > 3 && f[3] == "parked" ? 1 : 0;
            K fk = parked && f.size() > 4 && f[4] == "unfocused" ? K::About : K::Scrobble;
            acts.push_back({at, [&app, parked, fk](int t) {
                                app.set_scrob_parked(parked, t);
                                app.settings_page().focus_on(fk, t);
                            }});
        } else if (how == "scanning") {
            acts.push_back({at, [&app](int t) {
                                app.set_scan(true, 1234);
                                app.settings_page().focus_on(K::Rescan, t);
                            }});
            at += 600;
        } else if (how == "notread") {
            uint32_t n = (uint32_t)num(3, 3);
            K k = f.size() > 4 && f[4] == "blur" ? K::Folders : K::Rescan;
            acts.push_back({at, [&app, n, k](int t) {
                                app.set_scan(false, 1234, 0, 0, ScanStatus::Done, true, n);
                                app.settings_page().focus_on(k, t);
                            }});
            at += 600;
        } else if (how == "scanfailed" || how == "errors") {
            bool errors = how == "errors";
            acts.push_back({at, [&app, errors](int t) {
                                app.set_scan(false, 1234, 0, 0, errors ? ScanStatus::Done : ScanStatus::Failed, errors,
                                             0, 0, errors, errors ? "shot" : "");
                                app.settings_page().focus_on(K::Rescan, t);
                            }});
            at += 600;
        } else if (how == "bottom") {
            at = knob(at, 30);
        } else if (how == "lift") {
            bool pick = f.size() > 3 && f[3] == "pick", early = f.size() > 3 && f[3] == "early";
            open(at, K::StatusVolume);
            if (pick)
                key(at + 500, Ev::KnobCw);
            at += early ? 80 : 1000;
            if (early)
                acts.push_back({at, [&app](int t) { app.event({Ev::KnobDouble, t}, t); }});
            else
                key(at, pick ? Ev::KnobSelect : Ev::KnobDouble);
        } else if (how == "wb") {
            Prefs pr = shot_prefs.get();
            pr.wb = std::clamp(num(3, 0), 0, kWbSteps);
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
            if (f.size() > 4 && f[4] == "row") {
                acts.push_back({at, [&app](int t) { app.settings_page().focus_on(K::Wb, t); }});
                at += 600;
            } else {
                open(at, K::Wb);
                at += 1300;
            }
        } else if (how == "led") {
            int row = std::clamp(num(3, 0), 0, kLedSlots);
            open(at, K::Led);
            at += 1300;
            acts.push_back({at, [&app, row](int t) { app.led_page().focus_on((K)((int)K::LedLevel + row), t); }});
            std::string open_as = f.size() > 4 ? f[4] : "";
            if (open_as == "sheet" || open_as == "color" || open_as == "bright") {
                key(at + 600, Ev::KnobSelect);
                at += 600;
            }
            if (open_as == "color" || open_as == "bright") {
                if (open_as == "bright")
                    key(at + 600, Ev::KnobCw);
                key(at + 700, Ev::KnobSelect);
                at += 700;
            }
            at += 600;
            if (f.size() > 5 && f[5] == "close") {
                at += 600;
                key(at, Ev::KnobDouble);
            }
        } else if (how == "pivot") {
            std::string word = f.size() > 3 ? f[3] : "1";
            int n = SettingsPage::pivot_named(word);
            if (n < 0 && !word.empty() && std::all_of(word.begin(), word.end(), ::isdigit))
                n = atoi(word.c_str());
            if (n < 0 || n >= (int)SettingsPage::Pivot::Count) {
                fprintf(stderr, "shot: unknown settings pivot %s\n", word.c_str());
                return 2;
            }
            if (std::find(f.begin(), f.end(), "lyricsmv") != f.end()) {
                Prefs pr = shot_prefs.get();
                pr.lyrics_style = LyricsStyle::MV;
                shot_prefs.set(pr, 0);
                app.set_prefs(&shot_prefs);
            }
            if (std::find(f.begin(), f.end(), "sys") != f.end())
                app.set_sys(&shot_sys);
            if (std::find(f.begin(), f.end(), "ejected") != f.end()) {
                shot_sys.ejected = true;
                app.set_sys(&shot_sys);
            }
            if (std::find(f.begin(), f.end(), "history") != f.end())
                seed("full");
            if (std::find(f.begin(), f.end(), "usbmodeweb") != f.end()) {
                Prefs pr = shot_prefs.get();
                pr.usb_mode = UsbMode::Web;
                shot_prefs.set(pr, 0);
                app.set_prefs(&shot_prefs);
            }
            if (std::find(f.begin(), f.end(), "webfailed") != f.end()) {
                shot_sys.web_failed = true;
                app.set_sys(&shot_sys);
                app.set_web(&shot_web_send);
            }
#ifndef FD_ALSA
            if (usb_web_on && !shot_sys.web_failed) {
                shot_sys.web_up = true;
                app.set_sys(&shot_sys);
                app.set_web(&shot_web_send);
            }
#endif
            acts.push_back({at, [&app, n](int t) { app.settings_page().switch_pivot(n, t); }});
            std::string steps = f.size() > 4 ? f[4] : "";
            if (steps == "bottom")
                at = knob(at + 600, 30);
            else if (!steps.empty() && std::all_of(steps.begin(), steps.end(), ::isdigit))
                at = knob(at + 600, atoi(steps.c_str()));
        } else {
            at = knob(at, num(2, 0));
        }
        end = at + num(1, 500);
    } else if (kind == "saver") {
        run = shot_run(f);
        if (run && !fonts.worker() && !fonts.start_worker()) {
            fprintf(stderr, "funeos: saver: no font worker\n");
            return 1;
        }
        std::string form = f.size() > 1 ? f[1] : "";
        int scene = -1;
        for (int s = 0; s < Saver::kTemplates; s++) {
            std::string n = Saver::name(s);
            for (char& c : n)
                c = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
            if (form == n)
                scene = s;
        }
        bool interlude = form == "interlude", gap = form == "gap";
        size_t ms_at = scene >= 0 || interlude ? 2 : 1;
        std::string how = f.size() > ms_at + 1 ? f[ms_at + 1] : "";
        int play = 1000;
        if (how == "home" && snap && snap->albums())
            acts.push_back({500, [&player, snap](int) {
                                player.play({snap->album_track(snap->album(0).first)}, 0, PlayIntent::InOrder);
                            }});
        else
            play = now_playing(kAlbumPivot, interlude ? 4 : 1);
        int at = play + (int)(tok::settings_saverStart >> kFxBits) * 1000;
        end = at + num(ms_at, 500);
#ifndef FD_ALSA
        if (how.compare(0, 2, "ly") == 0) {
            Prefs pr = shot_prefs.get();
            pr.saver_lyrics_scene = true;
            shot_prefs.set(pr, 0);
            acts.push_back({play + 100, [&app, &player, how](int) {
                                player.seek_ms(0);
                                app.shot_lyrics(scene_lyric(how), false);
                            }});
        }
        if (scene >= 0) {
            acts.push_back({at + 500, [&app, scene](int t) { app.shot_saver_scene(scene, t); }});
            end = at + 500 + num(ms_at, 500);
        }
        for (size_t i = ms_at + 2; i < f.size(); i++)
            if (f[i].size() > 1 && f[i][0] == 'p' && std::all_of(f[i].begin() + 1, f[i].end(), ::isdigit)) {
                int64_t pos = atoll(f[i].c_str() + 1);
                acts.push_back({at + 400, [&player, pos](int) { player.seek_ms(pos); }});
            }
        for (size_t i = ms_at + 1; i < f.size(); i++) {
            const std::string& w = f[i];
            size_t c = w.size() > 4 && w.back() == 'c' ? 1 : 0;
            if (w.compare(0, 3, "art") == 0 && w.size() > 3 + c &&
                std::all_of(w.begin() + 3, w.end() - (long)c, ::isdigit))
                app.shot_saver_art(at + atoi(w.c_str() + 3), c != 0);
        }
#endif
        for (size_t i = ms_at + 1; i < f.size(); i++) {
            const std::string& w = f[i];
            if (w.compare(0, 4, "next") != 0 || w.size() <= 4 || !std::all_of(w.begin() + 4, w.end(), ::isdigit))
                continue;
            int v = at + atoi(w.c_str() + 4);
            acts.push_back({v, [&app](int t) { app.event({Ev::Next, t}, t); }});
        }
        for (size_t i = ms_at + 1; i < f.size(); i++) {
            const std::string& w = f[i];
            size_t k = w.compare(0, 8, "voltouch") == 0 ? 8
                       : w.compare(0, 4, "hide") == 0  ? 4
                       : w.compare(0, 3, "vol") == 0   ? 3
                                                       : 0;
            if (k == 0 || w.size() <= k || !std::all_of(w.begin() + (long)k, w.end(), ::isdigit))
                continue;
            int v = at + atoi(w.c_str() + k);
            if (k == 8) {
                std_tap(v, tok::canvasW / 2, tok::vol_ringY);
            } else if (k == 4) {
                Prefs pr = shot_prefs.get();
                pr.saver_mode = SaverMode::Charge;
                shot_prefs.set(pr, 0);
                app.set_prefs(&shot_prefs);
                app.set_powered(true);
                acts.push_back({v, [&app](int) { app.set_powered(false); }});
            } else {
                acts.push_back({v, [&app](int t) { app.event({Ev::VolUp, t}, t); }});
            }
        }
        if (interlude) {
            acts.push_back({at + 1000, [&player, &broken](int) {
                                uint32_t was = player.track();
                                player.next();
                                if (player.track() == was) {
                                    fprintf(stderr, "funeos: saver: interlude: no next track\n");
                                    broken = true;
                                }
                            }});
            end = at + 1000 + num(ms_at, 500);
        }
        if (gap)
            end = at + (int)((tok::motion_saverWordDelayMax >> kFxBits) + Saver::secs_ms(tok::motion_saverELength) +
                             ((tok::motion_saverWhoosh + tok::motion_saverGapMax) >> kFxBits) + 100);
#ifndef FD_ALSA
        if (gap)
            app.shot_saver_pin(Saver::E);
        const std::pair<const char*, const char*> artists[] = {
            {"cjk", "吹野多ミハル"}, {"accent", "ÉLODIE ÅBERG"}, {"qj", "Quinn Jaqueline"}};
        for (const auto& a : artists)
            if (how == a.first)
                app.shot_saver_artist(a.second);
        struct Strings {
            const char *how, *title, *artist, *album;
        };
        const Strings sets[] = {{"qm4", "黄 knish to,", "DOE*72 FACET. ねぴ", "叙情書簡論"},
                                {"3em", "期間全体の回想", "KOVEX MUX", "POSTCARD CONVEX OXIDE [LAMP 2]"},
                                {"cjk3", "夜明けの街で君を待つ朝歌", "星降る夜に君と見た遠い海",
                                 "東京の空に消えた夏の思出"},
                                {"long", "The Long Road Home Through Winter Rains.",
                                 "The Midnight Orchestra Of Northern Skies",
                                 "Collected Recordings From A Lost Decade."},
                                {"cases", "Où ça brûle, señor, à Jönköpé", "Ξανθή Ζωγράφου", "Жёлтая роща и ежи"},
                                {"acc", "Åter över ébène", "Élodie Åberg", "Östra ängar"},
                                {"accmark", "åöä üåö äüå öäü", "Élodie Åberg", "Östra ängar"},
                                {"th", "น้ำค้างแข็งบนทุ่งหญ้า", "ชายฝั่ง", "เราภูมิใจ"},
                                {"kana", "\u304B\u3099\u3063\u3053\u3046\u306E\u30AB\u3099\u30A4\u30C8\u3099",
                                 "\u307B\u309A\u3063\u3075\u309A\u3059",
                                 "\u30A6\u3099\u30A3\u30FC\u30CA\u30B9\u306E\u30CF\u309A\u30F3 "
                                 "\u304B\u309A\u30BB\u309A\u31F7\u309A\u3042\u3099\u3093\u3099"},
                                {"kananfc", "\u304C\u3063\u3053\u3046\u306E\u30AC\u30A4\u30C9",
                                 "\u307D\u3063\u3077\u3059",
                                 "\u30F4\u30A3\u30FC\u30CA\u30B9\u306E\u30D1\u30F3 "
                                 "\u304B\u309A\u30BB\u309A\u31F7\u309A\u3042\u3099\u3093\u3099"}};
        for (const Strings& v : sets)
            if (how == v.how) {
                app.shot_saver_title(v.title);
                app.shot_saver_artist(v.artist);
                app.shot_saver_album(v.album);
            }
        if (std::find(f.begin() + (long)std::min(f.size(), ms_at + 1), f.end(), "cjkalbum") != f.end())
            app.shot_saver_album("叙情書簡論");
#endif
        if (std::find(f.begin() + (long)std::min(f.size(), ms_at + 1), f.end(), "blur") != f.end()) {
            Prefs pr = shot_prefs.get();
            pr.saver_blur = true;
            shot_prefs.set(pr, 0);
        }
        if (snap && std::find(f.begin() + (long)std::min(f.size(), ms_at + 1), f.end(), "photo") != f.end())
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        if (how == "phone") {
            app.force_bt_scope(true);
            app.set_bt(&shot_bt_send);
            std::vector<std::string> fl = {"active"};
            fl.insert(fl.end(), f.size() > 3 ? f.begin() + 3 : f.end(), f.end());
            acts.push_back({0, [&app, fl](int t) { shot_model(app, fl, t); }});
        }
        if (how == "toast" || how == "dialog") {
            app.set_sys(&shot_sys);
            int ev = at + 1000;
            if (how == "toast")
                acts.push_back({ev, [&app](int t) { app.sys_event({SysEvent::Toast, SdNote::Busy}, t); }});
            else
                acts.push_back({ev, [&app](int t) { app.sys_event({SysEvent::UsbDialog}, t); }});
            end = ev + num(1, 500);
        }
    } else if (kind == "saverwake") {
        bool photo = std::find(f.begin() + (long)std::min<size_t>(f.size(), 2), f.end(), "photo") != f.end();
        bool tap2 = std::find(f.begin() + (long)std::min<size_t>(f.size(), 2), f.end(), "tap2") != f.end();
        bool home = std::find(f.begin() + (long)std::min<size_t>(f.size(), 2), f.end(), "home") != f.end();
        if (std::find(f.begin() + (long)std::min<size_t>(f.size(), 2), f.end(), "blur") != f.end()) {
            Prefs pr = shot_prefs.get();
            pr.saver_blur = true;
            shot_prefs.set(pr, 0);
        }
        if (photo && snap)
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        int np = 1000;
        if (home) {
            if (snap && snap->albums())
                acts.push_back({900, [&player, snap](int) {
                                    player.play({snap->album_track(snap->album(0).first)}, 0, PlayIntent::InOrder);
                                }});
            acts.push_back({np, [&app](int t) { app.open_now_playing(t); }});
        } else {
            np = now_playing(kAlbumPivot, 1);
        }
        int up = np + (int)(tok::settings_saverStart >> kFxBits) * 1000 + (int)(tok::motion_saverFade >> kFxBits);
        int at = up + 5000;
        acts.push_back({at, [&app, &broken](int t) {
                            if (!app.saver_shown()) {
                                fprintf(stderr, "funeos: saverwake: no saver at %d\n", t);
                                broken = true;
                            }
                        }});
        if (tap2) {
            fx x = canvas_w() / 2, y = canvas_h() / 2;
            acts.push_back({at, [&app, x, y](int t) { app.event({Ev::TouchDown, t, x, y}, t); }});
            acts.push_back({at + 16, [&app, x, y](int t) { app.event({Ev::TouchUp, t, x, y}, t); }});
            std_tap(at + 33, np_lay().ring_x[1], np_lay().slot_y[1]);
        } else {
            tap(at, canvas_w() / 2, canvas_h() / 2);
        }
        if (home) {
            at += 1000;
            acts.push_back({at, [&app](int t) { app.close_now_playing(t); }});
        }
        end = at + num(1, 0);
#ifndef FD_ALSA
    } else if (kind == "saverbd") {
        std::string how = f.size() > 2 ? f[2] : "";
        bool zune = how == "zune";
        Prefs pr = shot_prefs.get();
        if (how == "blur")
            pr.saver_blur = true;
        if (zune)
            pr.lyrics_style = LyricsStyle::MV;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
        if (snap)
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        int play = now_playing(kAlbumPivot, 1);
        int at = play + (zune ? 4000 : (int)(tok::settings_saverStart >> kFxBits) * 1000);
        acts.push_back({at - 1000, [&art, &player, &snap](int) {
                            std::vector<uint8_t> jpg;
                            uint32_t t = player.track();
                            if (snap && t < snap->tracks() &&
                                read_file(env("FUNEOS_SHOT_BACKDROP2", ""), jpg, (size_t)proto::imgMaxBytes) &&
                                !shot_push(art, snap->str(snap->track(t).artist), jpg))
                                fprintf(stderr, "funeos: shot backdrop second push failed\n");
                        }});
        if (zune) {
            acts.push_back({play + 100, [&app](int) { app.shot_lyrics_load(Lyrics{}); }});
            acts.push_back({at, [&app](int t) { app.shot_toggle_lyrics(t); }});
        }
        end = at + num(1, 0);
#endif
    } else if (kind == "lyscene") {
        Prefs pr = shot_prefs.get();
        pr.saver_lyrics_scene = true;
        shot_prefs.set(pr, 0);
        std::string how = f.size() > 1 ? f[1] : "lylatin";
        int play = 0;
#ifndef FD_ALSA
        if (how == "lyplain")
            play = lybg_play({"song"});
#endif
        if (!play)
            play = now_playing(kAlbumPivot, 1);
        int at = play + (int)(tok::settings_saverStart >> kFxBits) * 1000;
#ifndef FD_ALSA
        acts.push_back({play + 100, [&app, &player, how](int) {
                            player.seek_ms(0);
                            app.shot_lyrics(scene_lyric(how), false);
                        }});
#endif
        end = at + num(2, 500);
        int64_t from = 0;
        bool walk = false;
        for (size_t i = 3; i < f.size(); i++) {
            walk = walk || f[i] == "walk";
            if (f[i].size() > 1 && f[i][0] == 'p' && std::all_of(f[i].begin() + 1, f[i].end(), ::isdigit))
                from = atoll(f[i].c_str() + 1);
        }
        if (from || walk)
            acts.push_back({play + 150, [&player, from](int) { player.seek_ms(from); }});
        for (int t = play + 400; walk && t < end; t += 250)
            acts.push_back({t, [&player, from, t, play](int) { player.seek_ms(from + t - play - 150); }});
        if (how == "lytrack")
            acts.push_back({play + 5000, [&player](int) { player.next(); }});
    } else if (kind == "lock") {
        Prefs pr = shot_prefs.get();
        pr.screen_lock = true;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
        std::string how = f.size() > 2 ? f[2] : "";
#ifndef FD_ALSA
        if (how == "wrap" || how == "wrappast") {
            bool past = how == "wrappast";
            app.shot_saver_title(shot_long("A title", past));
            app.shot_saver_artist(shot_long("An artist name", past));
            app.shot_saver_album(shot_long("An album title", past));
        }
#endif
        int at = how == "bare" ? 1500 : now_playing(kAlbumPivot, 1) + 1500;
        acts.push_back({at, [&app](int t) { app.screen_off(t); }});
        acts.push_back({at + 500, [&app](int t) { app.wake(t); }});
        int t0 = at + 500 + num(1, 500);
        end = t0;
        fx x = fx_int(120), y0 = tok::canvasH - fx_int(30);
        if (how == "drag") {
            fx dy = fx_int(num(3, 100));
            std_ev(t0, Ev::TouchDown, x, y0);
            std_ev(t0 + kStep, Ev::TouchMove, x, y0 - dy / 2);
            std_ev(t0 + 2 * kStep, Ev::TouchMove, x, y0 - dy);
            end = t0 + 3 * kStep;
        } else if (how == "commit" || how == "spring") {
            bool commit = how == "commit";
            int n = commit ? 6 : 20;
            fx dy = commit ? tok::canvasH * 3 / 5 : fx_int(30);
            std_ev(t0, Ev::TouchDown, x, y0);
            for (int i = 1; i <= n; i++)
                std_ev(t0 + i * kStep, Ev::TouchMove, x, y0 - dy * i / n);
            int up = t0 + n * kStep + (commit ? 0 : 200);
            std_ev(up, Ev::TouchUp, x, y0 - dy);
            end = up + num(3, 100);
        }
    } else if (kind == "clock") {
        std::vector<std::string> fl(f.size() > 2 ? f.begin() + 2 : f.end(), f.end());
        auto has = [&fl](const char* w) { return std::find(fl.begin(), fl.end(), w) != fl.end(); };
        Prefs pr = shot_prefs.get();
        pr.clock = has("12h") ? ClockMode::H12 : has("off") ? ClockMode::Off : ClockMode::H24;
        pr.battery_percent = has("percent");
        pr.status_volume = has("vol");
        if (pr.status_volume)
            player.set_volume(200, 0);
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
        if (has("old"))
            shot_wall = kShotOldWall;
#ifndef FD_ALSA
        if (has("link"))
            acts.push_back({500, [&app](int) { app.shot_link_glyph(); }});
#endif
        int at = has("album") ? detail(kAlbumPivot, "1") : now_playing(kAlbumPivot, 1);
        if (has("paused"))
            acts.push_back({at + 100, [&player](int) { player.pause(); }});
        if (has("seek"))
            key(at + 100, Ev::NextHold);
        end = at + num(1, 1000);
    } else if (kind == "eqrows") {
        int at = knob(1000, 5) + 120;
        key(at, Ev::KnobSelect);
        at += 1800;
        acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::Eq, t); }});
        key(at + 200, Ev::KnobSelect);
        at += 2000;
        acts.push_back({at, [&app](int t) {
                            for (int i = 0; i < 5000 && app.eq_store().listing(); i++) {
                                usleep(2000);
                                app.tick(t);
                            }
                        }});
        bool cut = f.size() > 3 && std::find(f.begin() + 3, f.end(), "cut") != f.end();
        auto cut_tap = [&](EqPane::ERow::Kind row) {
            bool low = row == EqPane::ERow::RemoveBand;
            acts.push_back({at + 900, [&app, row, low](int t) {
                                EqPane& q = app.eq_page().eq_pane();
                                ListView& l = q.list();
                                int n = (int)q.rows().size(), to = 0;
                                while (to < n && q.rows()[(size_t)to].kind != row)
                                    to++;
                                if (to == n)
                                    return;
                                l.set_focus(to + (low ? -2 : 2), 0, t, false);
                                l.scroll().set(l.row_top(to) + l.row_h(to) / 2 - (low ? l.bottom() - l.top() : 0));
                                app.shot_eq_changed(t);
                            }});
            for (Ev k : {Ev::TouchDown, Ev::TouchUp})
                acts.push_back({at + (k == Ev::TouchDown ? 1440 : 1500), [&app, low, k](int t) {
                                    EqPane& q = app.eq_page().eq_pane();
                                    ListView& l = q.list();
                                    fx y = low ? l.bottom() - l.pitch() / 4 : l.top() + l.pitch() / 4;
                                    int r = q.focus_row(), was = r < 0 ? 0 : l.row_px(r);
                                    app.event({k, t, canvas_w() / 2, y}, t);
                                    r = q.focus_row();
                                    log_info("funeos: eqrows cut %s y %d px: focus %s at %d, was at %d, list %d to %d\n",
                                             k == Ev::TouchDown ? "down" : "up", px(y),
                                             r < 0 ? "none" : q.rows()[(size_t)r].title.c_str(),
                                             r < 0 ? 0 : l.row_px(r), was, px(l.top()), px(l.bottom()));
                                }});
        };
        if (f.size() > 2 && (f[2] == "remove" || f[2] == "add")) {
            bool add = f[2] == "add";
            bool tap = std::find(f.begin() + 3, f.end(), "tap") != f.end();
            bool two = std::find(f.begin() + 3, f.end(), "two") != f.end();
            bool five = std::find(f.begin() + 3, f.end(), "five") != f.end();
            int gap = add ? 0 : num(3, 0);
            EqPane::ERow::Kind row = add ? EqPane::ERow::AddBand : EqPane::ERow::RemoveBand;
            acts.push_back({at + 50, [&app, add, two, five](int t) {
                                EqStore& st = app.eq_store();
                                EqSnap u = st.snapshot(0);
                                u.key = "custom";
                                u.custom = eq_flat();
                                if (add || two || five)
                                    u.custom.count = two ? 2 : 5;
                                st.restore(0, u, t);
                                app.shot_eq_changed(t);
                            }});
            acts.push_back({at + 300, [&app, row, tap](int t) {
                                EqPane& q = app.eq_page().eq_pane();
                                int to = -1;
                                for (int i = 0; i < (int)q.rows().size(); i++)
                                    if (q.rows()[(size_t)i].kind == row)
                                        to = i;
                                for (int i = 0; i < 40 && to >= 0 && q.list().focus_row() != to; i++)
                                    app.event({q.list().focus_row() < to ? Ev::KnobCw : Ev::KnobCcw, t}, t);
                                if (tap)
                                    app.event({Ev::KnobCcw, t}, t);
                            }});
            if (tap)
                for (Ev k : {Ev::TouchDown, Ev::TouchUp})
                    acts.push_back({at + (k == Ev::TouchDown ? 1440 : 1500), [&app, k](int t) {
                                        EqPane& q = app.eq_page().eq_pane();
                                        Rect r = q.row_rect(q.focus_row() + (k == Ev::TouchDown), 0);
                                        app.event({k, t, canvas_w() / 2, fx_div(fx_int((r.y0 + r.y1) / 2), ppu())}, t);
                                    }});
            else if (cut)
                cut_tap(row);
            else
                key(at + 1500, Ev::KnobSelect);
            if (gap > 0)
                acts.push_back({at + 1500 + gap, [&app](int t) { app.event({Ev::KnobSelect, t}, t); }});
            if (std::find(f.begin() + 3, f.end(), "turn") != f.end())
                key(at + 1550, Ev::KnobCcw);
            at += 1500 + gap;
            if (std::find(f.begin() + 3, f.end(), "close") != f.end()) {
                at += 1200;
                acts.push_back({at, [&app](int t) { app.close_overlay(t); }});
            }
            end = at + num(1, 0);
        } else if (f.size() > 2 && (f[2] == "save" || f[2] == "update" || f[2] == "reset")) {
            bool save = f[2] == "save";
            bool top = std::find(f.begin() + 3, f.end(), "top") != f.end();
            bool press = std::find(f.begin() + 3, f.end(), "press") != f.end();
            EqPane::ERow::Kind row = save              ? EqPane::ERow::SavePreset
                                     : f[2] == "update" ? EqPane::ERow::UpdatePreset
                                                        : EqPane::ERow::ResetCustom;
            acts.push_back({at + 50, [&app, save](int t) {
                                EqStore& st = app.eq_store();
                                EqSnap u = st.snapshot(0);
                                u.key = "custom";
                                u.custom = eq_flat();
                                st.restore(0, u, t);
                                if (!save && st.save_preset(0, t))
                                    st.set_band(0, 0, EqField::Gain, st.shown(0).bands[0].gain10 + 30, t);
                                app.shot_eq_changed(t);
                            }});
            acts.push_back({at + 300, [&app, row, top](int t) {
                                EqPane& q = app.eq_page().eq_pane();
                                int to = -1, last = (int)q.rows().size() - 1;
                                for (int i = 0; i < (int)q.rows().size(); i++)
                                    if (q.rows()[(size_t)i].kind == row)
                                        to = i;
                                for (int i = 0; i < 40 && top && q.list().focus_row() != last; i++)
                                    app.event({Ev::KnobCw, t}, t);
                                for (int i = 0; i < 40 && to >= 0 && q.list().focus_row() != to; i++)
                                    app.event({q.list().focus_row() < to ? Ev::KnobCw : Ev::KnobCcw, t}, t);
                            }});
            if (press) {
                acts.push_back({at + 1350, [&app](int t) { app.event({Ev::SelectDown, t}, t); }});
                acts.push_back({at + 1500, [&app](int t) { app.event({Ev::SelectUp, t}, t); }});
            }
            if (cut)
                cut_tap(row);
            else
                key(at + 1500, Ev::KnobSelect);
            at += 1500;
            if (!save) {
                key(at + 600, Ev::KnobCcw);
                key(at + 900, Ev::KnobSelect);
                at += 900;
            }
            auto has = [&](const char* w) { return std::find(f.begin() + 3, f.end(), w) != f.end(); };
            if (has("key")) {
                acts.push_back({at + 50, [&app](int t) { app.event({Ev::SelectDown, t}, t); }});
                acts.push_back({at + 600, [&app](int t) { app.event({Ev::SelectUp, t}, t); }});
            }
            const char* hand = has("kept")       ? "kept"
                               : has("leaving")  ? "leaving"
                               : has("entering") ? "entering"
                                                 : nullptr;
            if (hand) {
                auto y = std::make_shared<fx>(-1);
                bool fresh = has("entering");
                std::vector<EqPane::ERow::Kind> to = {EqPane::ERow::ExportPreset};
                if (has("kept"))
                    to = {EqPane::ERow::Preamp, EqPane::ERow::Mode};
                else if (has("leaving"))
                    to = {save ? EqPane::ERow::ResetCustom : EqPane::ERow::UpdatePreset};
                int down = at + (fresh ? 250 : 50);
                acts.push_back({fresh ? down - 1 : at - 1, [&app, y, to](int) {
                                    EqPane& q = app.eq_page().eq_pane();
                                    for (EqPane::ERow::Kind k : to)
                                        for (int i = 0; i < (int)q.rows().size() && *y < 0; i++) {
                                            Rect r = q.row_rect(i, 0);
                                            bool whole = !r.empty() && r.y1 <= px(q.list().bottom());
                                            if (whole && q.rows()[(size_t)i].kind == k)
                                                *y = fx_div(fx_int((r.y0 + r.y1) / 2), ppu());
                                        }
                                }});
                for (Ev k : {Ev::TouchDown, Ev::TouchUp})
                    acts.push_back({k == Ev::TouchDown ? down : down + 60, [&app, y, k, hand](int t) {
                                        app.event({k, t, canvas_w() / 2, *y}, t);
                                        EqPane& q = app.eq_page().eq_pane();
                                        int r = q.list().pressed_row(), n = q.focus_row();
                                        log_info("funeos: eqrows %s %s y %d px: pressed %s focus %s\n", hand,
                                                 k == Ev::TouchDown ? "down" : "up", px(*y),
                                                 r < 0 ? "none" : q.rows()[(size_t)r].title.c_str(),
                                                 n < 0 ? "none" : q.rows()[(size_t)n].title.c_str());
                                    }});
            }
            end = at + num(1, 0);
        } else if (f.size() > 3 && f[2] == "pick") {
            EqPane::ERow::Kind row = f[3] == "mode"     ? EqPane::ERow::Mode
                                     : f[3] == "preset" ? EqPane::ERow::Preset
                                                        : EqPane::ERow::Profile;
            acts.push_back({at + 50, [&app, row](int t) {
                                if (row == EqPane::ERow::Preset && app.eq_store().set_mode(0, true, t))
                                    app.shot_eq_changed(t);
                            }});
            acts.push_back({at + 300, [&app, row](int t) {
                                EqPane& q = app.eq_page().eq_pane();
                                int to = -1;
                                for (int i = 0; i < (int)q.rows().size(); i++)
                                    if (q.rows()[(size_t)i].kind == row)
                                        to = i;
                                for (int i = 0; i < 40 && to >= 0 && q.list().focus_row() != to; i++)
                                    app.event({q.list().focus_row() < to ? Ev::KnobCw : Ev::KnobCcw, t}, t);
                            }});
            key(at + 1000, Ev::KnobSelect);
            key(at + 1700, Ev::KnobCw);
            key(at + 2200, Ev::KnobSelect);
            end = at + 2200 + num(1, 0);
        } else {
            knob(at + 100, 2);
            key(at + 500, Ev::KnobSelect);
            key(at + 1100, Ev::KnobCw);
            key(at + 1300, Ev::KnobSelect);
            end = at + 1300 + num(1, 0);
        }
    } else if (kind == "ao1") {
        int at = knob(1000, 5) + 120;
        key(at, Ev::KnobSelect);
        at += 1800;
        acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::Balance, t); }});
        key(at + 400, Ev::KnobSelect);
        end = at + 400 + num(1, 0);
    } else if (kind == "eq" || kind == "eqkbd") {
        int at = knob(1000, 5) + 120;
        key(at, Ev::KnobSelect);
        at += 1800;
        std::string how = f.size() > 2 ? f[2] : "";
        bool corr = how == "correction", peak = how == "peak" || how == "peakzero" || how == "peakedit";
        if (peak)
            acts.push_back({at - 100, [&app, how](int t) {
                                EqStore& st = app.eq_store();
                                EqSnap u = st.snapshot(0);
                                u.key = "custom";
                                u.custom = eq_fresh();
                                u.custom.preamp10 = how == "peakzero" ? -30 : -10;
                                u.custom.bands[0].gain10 = 30;
                                st.restore(0, u, t);
                                app.shot_eq_changed(t);
                            }});
        if (corr || how == "headroom")
            acts.push_back({at - 100, [&app, corr](int t) {
                                EqStore& st = app.eq_store();
                                int c = eq_correction_slot(0);
                                EqSnap s = st.snapshot(c);
                                s.key = "custom";
                                s.custom = eq_fresh();
                                s.custom.preamp10 = -40;
                                s.custom.bands[0].gain10 = 30;
                                st.restore(c, s, t);
                                if (!corr) {
                                    EqSnap u = st.snapshot(0);
                                    u.key = "custom";
                                    u.custom = eq_fresh();
                                    u.custom.preamp10 = -20;
                                    u.custom.bands[0].gain10 = 20;
                                    st.restore(0, u, t);
                                }
                                app.shot_eq_changed(t);
                            }});
        if (how == "headroom" && f.size() > 3 && f[3] == "dsd") {
            acts.push_back({600, [&player](int) { player.play({0}, 0, PlayIntent::InOrder); }});
            acts.push_back({700, [&player](int) {
                                player.shot_output(352800, fa::OutFormat::S24);
                                player.shot_eq_cap(fa::eq_cap(2, 352800, 3));
                            }});
        }
        if ((how == "headroom" || corr) && f.size() > 3 && f[3] == "dop") {
            acts.push_back({600, [&player](int) { player.play({0}, 0, PlayIntent::InOrder); }});
            acts.push_back({700, [&player](int) {
                                player.shot_output(176400, fa::OutFormat::S24, true);
                                player.shot_dop_trim(1);
                            }});
        }
        acts.push_back({at, [&app, corr](int t) {
                            app.settings_page().focus_on(corr ? SettingsPage::Key::EarEq : SettingsPage::Key::Eq, t);
                        }});
        key(at + 20, Ev::KnobSelect);
        at += 1800;
        if (how == "kept" || how == "keptao" || how == "keptlist" || how == "gkept" || how == "full") {
            std::string h = how;
            acts.push_back({at, [&app, h](int t) {
                                EqStore& st = app.eq_store();
                                while (st.listing()) {
                                    usleep(1000);
                                    app.tick(t);
                                }
                                int o = app.eq_page().eq_pane().output();
                                EqProfileI bass = eq_fresh();
                                bass.bands[0].gain10 = 40;
                                bass.preamp10 = -40;
                                if (h == "full")
                                    for (int i = 0; i < (int)(tok::eq_profilesMax >> 16); i++)
                                        st.save_preset(o, bass, "F" + std::to_string(i), false, t);
                                EqSnap s = st.snapshot(o);
                                s.graphic = h == "gkept";
                                s.key = "custom";
                                s.preset = "custom";
                                s.custom = eq_fresh();
                                s.custom.count = 3;
                                for (int i = 0; i < 3; i++) {
                                    s.custom.bands[i].grid = 10 + 12 * i;
                                    s.custom.bands[i].milli_hz = eq_grid_milli_hz(10 + 12 * i);
                                    s.custom.bands[i].gain10 = 30 - 20 * i;
                                    s.gains[3 * i] = 30 - 20 * i;
                                }
                                st.restore(o, s, t);
                                if (h == "gkept") {
                                    st.set_preset(o, "flat", t);
                                    st.step_gain(o, 4, 1, false, t);
                                } else if (h != "full") {
                                    st.save_preset(o, bass, "Bass", false, t);
                                    if (h != "keptao")
                                        st.add_band(o, t);
                                } else {
                                    st.set_profile(o, st.sources().front().path, t);
                                    st.step_preamp(o, 1, false, t);
                                }
                                app.shot_eq_changed(t);
                                app.eq_page().invalidate();
                            }});
            at += 600;
            if (how == "keptao" || how == "keptlist") {
                bool ao = how == "keptao";
                acts.push_back({at, [&app, ao](int t) {
                                    EqPane& q = app.eq_page().eq_pane();
                                    q.sync(t);
                                    for (int i = 0; i < (int)q.rows().size(); i++)
                                        if (q.rows()[(size_t)i].kind == (ao ? EqPane::ERow::Preamp : EqPane::ERow::Profile))
                                            q.list().set_focus(i, 0, t, false);
                                }});
                key(at + 20, Ev::KnobSelect);
                if (ao)
                    key(at + 40, Ev::KnobCcw);
                at += 600;
            }
            how.clear();
        }
        if (corr || how == "headroom") {
            how.clear();
            at = f.size() > 3 && f[3] == "top" ? at + 600 : knob(at, 6) + 600;
        }
        if (peak) {
            at = knob(at, how == "peakedit" ? 5 : 6) + 600;
            if (how == "peakedit")
                key(at, Ev::KnobSelect);
            how.clear();
        }
        if (how == "reset" || how == "resetconfirm") {
            acts.push_back({at, [&app](int t) {
                                EqStore& st = app.eq_store();
                                int o = app.eq_page().eq_pane().output();
                                EqSnap s = st.snapshot(o);
                                s.graphic = false;
                                s.key = "custom";
                                s.custom = eq_fresh();
                                s.custom.count = 3;
                                for (int i = 0; i < 3; i++) {
                                    s.custom.bands[i].grid = 10 + 12 * i;
                                    s.custom.bands[i].milli_hz = eq_grid_milli_hz(10 + 12 * i);
                                    s.custom.bands[i].gain10 = 20 - 20 * i;
                                }
                                st.restore(o, s, t);
                                EqPane& q = app.eq_page().eq_pane();
                                q.sync(t);
                                for (int i = 0; i < (int)q.rows().size(); i++)
                                    if (q.rows()[(size_t)i].kind == EqPane::ERow::ResetCustom)
                                        q.list().set_focus(i, 0, t, false);
                                app.eq_page().invalidate();
                            }});
            at += 600;
            if (how == "resetconfirm") {
                key(at, Ev::KnobSelect);
                at += 600;
            }
            how.clear();
        }
        if (how == "update" || how == "updatelong" || how == "updateconfirm" || how == "gupdate") {
            bool g = how == "gupdate";
            std::string name = how == "updatelong" ? std::string(64, 'W') : "Bass";
            acts.push_back({at, [&app, g, name](int t) {
                                EqStore& st = app.eq_store();
                                int o = app.eq_page().eq_pane().output();
                                int gains[fa::kEqStageBands] = {30, 20, 10, 0, 0, 0, 0, 10, 20, 30};
                                EqProfileI p = eq_fresh();
                                p.bands[0].gain10 = 30;
                                if (g ? st.save_graphic(o, gains, name, false, t) : st.save_preset(o, p, name, false, t)) {
                                    if (g)
                                        st.step_gain(o, 0, 1, false, t);
                                    else
                                        st.step_preamp(o, -1, false, t);
                                }
                                app.eq_page().invalidate();
                            }});
            at += 600;
            if (how == "updateconfirm") {
                acts.push_back({at, [&app, &broken](int t) {
                                    EqPane& q = app.eq_page().eq_pane();
                                    q.sync(t);
                                    for (int i = 0; i < (int)q.rows().size(); i++)
                                        if (q.rows()[(size_t)i].kind == EqPane::ERow::UpdatePreset) {
                                            q.list().set_focus(i, 0, t, false);
                                            return;
                                        }
                                    fprintf(stderr, "funeos: shot eq: no update preset row\n");
                                    broken = true;
                                }});
                key(at + 20, Ev::KnobSelect);
                at += 600;
            }
            how.clear();
        }
        if (how == "import" || how == "importing" || how == "imported") {
            fa::EqProfile g;
            g.bands[0] = {fa::BandType::LowShelf, 105, 5, 0.7};
            g.bands[1] = {fa::BandType::Peak, 2400, -3, 1.4};
            g.bands[2] = {fa::BandType::Peak, 5500, 3, 3};
            g.bands[3] = {fa::BandType::HighShelf, 10000, 2, 0.7};
            double db[fa::kGraphicPoints];
            fa::eq_response(g, 96000, fa::kGraphicFreqs, fa::kGraphicPoints, db);
            std::string text = "GraphicEQ: ";
            char b[48];
            for (int i = 0; i < fa::kGraphicPoints; i++) {
                snprintf(b, sizeof b, "%s%g %.1f", i ? "; " : "", fa::kGraphicFreqs[i], db[i]);
                text += b;
            }
            text += "\n";
            write_atomic(dirs.root + "/EQ/Demo Headphone GraphicEQ.txt", text.data(), text.size());
            const std::string studio = "Preamp: -2.0 dB\nFilter 1: ON PK Fc 3000 Hz Gain -2.0 dB Q 1.00\n";
            write_atomic(dirs.root + "/EQ/Studio Monitor ParametricEQ.txt", studio.data(), studio.size());
            fa::EqFitOptions& fo = app.eq_store().fit_options();
            fo.budget_ms = 600000;
            fo.on_iteration = [](int i) {
                while (i == 1 && !shot_fit_go)
                    usleep(1000);
            };
        }
        if (how == "importfound") {
            const std::string studio = "Preamp: -2.0 dB\nFilter 1: ON PK Fc 3000 Hz Gain -2.0 dB Q 1.00\n";
            write_atomic(dirs.root + "/EQ/Studio Monitor ParametricEQ.txt", studio.data(), studio.size());
            std::vector<std::string> found = {
                "Downloads/oratory1990/over-ear/HD 600/HD 600 ParametricEQ.txt",
                "Downloads/crinacle/over-ear/HD 600/HD 600 ParametricEQ.txt",
                "Downloads/AutoEQ/Beyerdynamic DT 1990 PRO Analytical Earpads Balanced Cable ParametricEQ.txt",
                "Downloads/crinacle/Beyerdynamic DT 1990 PRO Analytical Earpads Balanced Cable ParametricEQ.txt"};
            for (const std::string& f : found) {
                mkdirs(dir_of(dirs.root + "/" + f));
                write_atomic(dirs.root + "/" + f, studio.data(), studio.size());
            }
            app.eq_store().set_found(std::move(found));
        }
        if (how == "gimport") {
            int g[fa::kEqStageBands] = {30, 20, 10, 0, -10, -10, 0, 10, 20, 30};
            std::string ini = eq_graphic_text(g);
            write_atomic(dirs.root + "/EQ/Demo Warm.ini", ini.data(), ini.size());
        }
        if (kind == "eqkbd")
            at = eq_type(at, how, [&app] { return &app.eq_page().eq_pane(); });
        else
            at = eq_walk(at, how, [&app] { return app.eq_page().pivot(); });
        if (how == "t5")
            acts.push_back({at, [&app](int t) { app.eq_page().switch_pivot(1, t); }});
        end = at + num(1, 500);
    } else if (kind == "playlists" || kind == "history") {
        bool hist = kind == "history";
        if (hist && !(f.size() > 2 && f[2] == "empty"))
            seed("full");
        if (hist_th)
            marks.played(shot_hist.add(0x5a12, "ร้องเพลงอีกครั้ง", "ทุกคลื่น", ""));
        int at = knob(1000, home_at(hist ? "history" : "playlists")) + 120;
        key(at, Ev::KnobSelect);
        at += 1800;
        std::string how = f.size() > 2 ? f[2] : "";
        if (how == "new" || how == "t5" || (how == "empty" && f.size() > 3 && f[3] == "new")) {
            acts.push_back({at, [&app](int t) { app.history_page().switch_pivot(1, t); }});
            if (how != "t5")
                at += 1000;
        } else if (how == "sheet") {
            at = knob(at, 1);
            acts.push_back({at, [&](int t) { app.open_sheet(t); }});
            if (f.size() > 3 && f[3] == "remove") {
                acts.push_back({at + 600, [&app, &broken](int t) {
                                    const std::vector<std::string>& v = app.sheet_verbs();
                                    auto it = std::find(v.begin(), v.end(), "remove from history");
                                    size_t n = (size_t)(it - v.begin());
                                    if (n >= v.size()) {
                                        fprintf(stderr, "funeos: shot history: no remove from history verb\n");
                                        broken = true;
                                        return;
                                    }
                                    for (size_t i = 0; i < n; i++)
                                        app.event({Ev::KnobCw, t}, t);
                                }});
                at += 1400;
            }
        } else if ((how == "qsheet" || how == "qadd" || how == "qclear" || how == "qcleared") && !hist) {
            acts.push_back({at, [&player](int) { player.play({0, 1, 2, 3, 4}, 0, PlayIntent::InOrder); }});
            at += 1000;
            acts.push_back({at, [&](int t) { app.open_sheet(t); }});
            acts.push_back({at + 400, [&app, &broken](int) {
                                if (app.sheet_verbs() !=
                                    std::vector<std::string>{"add to playlist", "clear now playing"}) {
                                    fprintf(stderr, "funeos: shot playlists: not the now playing row's sheet\n");
                                    broken = true;
                                }
                            }});
            if (how != "qsheet") {
                at += 600;
                if (how != "qadd")
                    key(at - 100, Ev::KnobCw);
                key(at, Ev::KnobSelect);
            }
            if (how == "qadd") {
                at += 600;
                key(at, Ev::KnobSelect);
                acts.push_back({at + num(1, 500) - 50, [&app, &broken](int) {
                                    std::shared_ptr<const PlaylistSet> s = app.link_lists();
                                    if (!s || std::none_of(s->lists.begin(), s->lists.end(), [](const Playlist& p) {
                                            return p.name.rfind("playlist ", 0) == 0 &&
                                                   p.tracks == std::vector<uint32_t>{0, 1, 2, 3, 4};
                                        })) {
                                        fprintf(stderr, "funeos: shot playlists: the queue is not in a new playlist\n");
                                        broken = true;
                                    }
                                }});
            } else if (how == "qcleared") {
                key(at + 600, Ev::KnobCcw);
                key(at + 800, Ev::KnobSelect);
                at += 800;
                acts.push_back({at + num(1, 500) - 50, [&player, &broken](int) {
                                    if (player.slots() || player.playing()) {
                                        fprintf(stderr, "funeos: shot playlists: the queue is not empty\n");
                                        broken = true;
                                    }
                                }});
            }
        } else if ((how == "favclear" || how == "favcleared") && !hist) {
            at = knob(at, 1);
            acts.push_back({at, [&](int t) { app.open_sheet(t); }});
            acts.push_back({at + 600, [&app, &broken](int t) {
                                const std::vector<std::string>& v = app.sheet_verbs();
                                size_t n = (size_t)(std::find(v.begin(), v.end(), "clear favorites") - v.begin());
                                if (n >= v.size()) {
                                    fprintf(stderr, "funeos: shot playlists: no clear favorites verb\n");
                                    broken = true;
                                    return;
                                }
                                for (size_t i = 0; i < n; i++)
                                    app.event({Ev::KnobCw, t}, t);
                            }});
            key(at + 1000, Ev::KnobSelect);
            at += 1000;
            if (how == "favcleared") {
                key(at + 600, Ev::KnobCcw);
                key(at + 800, Ev::KnobSelect);
                at += 800;
                acts.push_back({at + num(1, 500) - 50, [&favs, &broken](int) {
                                    if (!favs.list().tracks.empty() || favs.list().skipped) {
                                        fprintf(stderr, "funeos: shot playlists: favorites still holds songs\n");
                                        broken = true;
                                    }
                                }});
            }
        } else if (how == "make" && !hist) {
            at = knob(at, 2);
            key(at, Ev::KnobSelect);
            acts.push_back({at + num(1, 500) - 50, [&app, &broken, toast_check](int) {
                                const Playlist* p = app.playlists_page().focused();
                                if (!p || p->name.rfind("playlist ", 0) != 0 || !p->tracks.empty()) {
                                    fprintf(stderr, "funeos: shot playlists: the new playlist is not the focused row\n");
                                    broken = true;
                                }
                                toast_check("playlist made");
                            }});
        } else if (how == "move" && !hist) {
            at = knob(at, 3);
            acts.push_back({at, [&](int t) { app.open_sheet(t); }});
            auto name = std::make_shared<std::string>();
            acts.push_back({at + 600, [&app, &broken, name](int t) {
                                const Playlist* p = app.playlists_page().focused();
                                const std::vector<std::string>& v = app.sheet_verbs();
                                size_t n = (size_t)(std::find(v.begin(), v.end(), "move down") - v.begin());
                                if (!p || n >= v.size()) {
                                    fprintf(stderr, "funeos: shot playlists: no move down verb\n");
                                    broken = true;
                                    return;
                                }
                                *name = p->name;
                                for (size_t i = 0; i < n; i++)
                                    app.event({Ev::KnobCw, t}, t);
                            }});
            key(at + 1000, Ev::KnobSelect);
            acts.push_back({at + num(1, 500) + 950, [&app, &broken, name](int) {
                                std::shared_ptr<const PlaylistSet> s = app.link_lists();
                                const Playlist* p = app.playlists_page().focused();
                                if (!p || p->name != *name || !s || s->lists.size() < 2 || s->lists[1].name != *name) {
                                    fprintf(stderr, "funeos: shot playlists: the moved playlist is not second\n");
                                    broken = true;
                                }
                            }});
            at += 1000;
        } else if ((how == "npsheet" || how == "npremove" || how == "npadd" || how == "npadded") && !hist) {
            at = knob(at, 4);
            acts.push_back({at, [&](int t) { app.open_sheet(t); }});
            key(at + 600, Ev::KnobSelect);
            at += 3000;
            acts.push_back({at, [&](int t) { app.open_sheet(t); }});
            acts.push_back({at + 400, [&app, &broken](int) {
                                const std::vector<std::string>& v = app.sheet_verbs();
                                if (v.size() < 2 || v[0] != "add to playlist" || v[1] != "remove from playlist") {
                                    fprintf(stderr, "funeos: shot playlists: no add to and remove from playlist\n");
                                    broken = true;
                                }
                            }});
            if (how != "npsheet") {
                at += 600;
                if (how == "npremove")
                    key(at - 100, Ev::KnobCw);
                key(at, Ev::KnobSelect);
            }
            if (how == "npadded") {
                key(at + 600, Ev::KnobCw);
                key(at + 700, Ev::KnobCw);
                key(at + 1000, Ev::KnobSelect);
                at += 1000;
            }
        } else if (how == "play" && !hist) {
            at = knob(at, 3);
            acts.push_back({at, [&](int t) { app.open_sheet(t); }});
            key(at + 600, Ev::KnobSelect);
            at = knob(at + 1400, 1);
        } else if (!hist && (how == "unread" || how == "unreadopen" || how == "unreadrow" || how == "favunread")) {
            acts.push_back({500, [&favs](int) {
                                favs.reload();
                                favs.loaded(-EFBIG, {}, 0);
                            }});
            if (how == "unread")
                acts.push_back({at + num(1, 500) - 50, [&app, &broken, &favs](int) {
                                    std::shared_ptr<const PlaylistSet> s = app.link_lists();
                                    if (!s || s->unread.empty() || !favs.unreadable()) {
                                        fprintf(stderr, "funeos: shot playlists: no unreadable list or favorites\n");
                                        broken = true;
                                    }
                                }});
            if (how != "unread") {
                bool fav = how == "favunread";
                at = knob(at, fav ? 1 : 5);
                acts.push_back({at, [&app, &broken, &favs, fav](int) {
                                    const PlaylistsPage& p = app.playlists_page();
                                    if (fav ? p.focused() != &favs.list() : !p.focused_unread()) {
                                        fprintf(stderr, "funeos: shot playlists: the focused row is not unreadable\n");
                                        broken = true;
                                    }
                                }});
                if (how != "unreadrow") {
                    key(at + 50, Ev::KnobSelect);
                    at += 50;
                    acts.push_back({at + num(1, 500) - 50, [toast_check, fav](int) {
                                        toast_check(fav ? kFavsUnreadable : kPlaylistUnreadable);
                                    }});
                }
            }
        } else {
            at = knob(at, num(2, 0));
        }
        end = at + num(1, 500);
    } else if (kind == "pledit" || kind == "plview") {
        std::string how = f.size() > 2 ? f[2] : "";
        int at;
        if (kind == "pledit" && (how == "pick" || how == "many" || how == "new" || how == "full" || how == "favfull")) {
            if (how == "many")
                acts.push_back({900, [&app](int) {
                    std::string name;
                    for (int i = 0; i < 6; i++)
                        app.playlist_edits().create(nullptr, {(uint32_t)i}, name, LogBy::Unit);
                }});
            enter_hub(pivot_of("songs"));
            at = knob(2600, 3) + 200;
            acts.push_back({at, [&](int t) { app.open_sheet(t); }});
            at = knob(at + 600, 3);
            key(at, Ev::KnobSelect);
            at += 600;
            if (how == "many")
                at = knob(at, 5);
            if (how == "new") {
                key(at, Ev::KnobSelect);
                at += 100;
            }
            if (how == "full" || how == "favfull") {
                bool fav = how == "favfull";
                acts.push_back({at, [&app, &broken, fav](int t) {
                                    const char* name = fav ? "favorites" : "Road Trip";
                                    const std::vector<std::string>& v = app.sheet_verbs();
                                    size_t n = (size_t)(std::find(v.begin(), v.end(), name) - v.begin());
                                    if (n >= v.size()) {
                                        fprintf(stderr, "funeos: shot pledit: no %s pick\n", name);
                                        broken = true;
                                        return;
                                    }
                                    for (size_t i = 0; i < n; i++)
                                        app.event({Ev::KnobCw, t}, t);
                                    app.event({Ev::KnobSelect, t}, t);
                                }});
                at += 100;
                acts.push_back({at + num(1, 500) - 50, [toast_check, fav](int) {
                                    toast_check(fav ? kFavsFull : kPlaylistFull);
                                }});
            }
        } else {
            at = knob(1000, home_at("playlists")) + 120;
            key(at, Ev::KnobSelect);
            bool named = !how.empty() && how[0] == '@';
            at = named ? move(at + 1800, 3, [&app]() -> ListView& { return app.playlists_page().pane(); },
                              [&app] { app.playlists_page().invalidate(); })
                       : knob(at + 1800, how == "fav" || how == "favunread" ? 1 : 4);
            if (named && kind == "plview" && f.back() == "play") {
                fprintf(stderr, "funeos: shot plview: the @TITLE form takes no play\n");
                broken = true;
            }
            if (named) {
                std::string title = how.substr(1);
                std::replace(title.begin(), title.end(), '_', ' ');
                acts.push_back({at, [&app, &broken, title](int) {
                                    const Playlist* p = app.playlists_page().focused();
                                    if (!p || p->name != title) {
                                        fprintf(stderr, "funeos: shot plview: no playlist row %s\n", title.c_str());
                                        broken = true;
                                    }
                                }});
            }
            if (how == "delete" && std::find(f.begin(), f.end(), "through") != f.end())
                acts.push_back({at, [&app, &marks](int) {
                                    if (const Playlist* p = app.playlists_page().focused())
                                        marks.set_through(p->source);
                                }});
            acts.push_back({at, [&](int t) { app.open_sheet(t); }});
            at += 600;
            if (kind == "plview") {
                acts.push_back({at, [&app, &broken](int t) {
                                    const std::vector<std::string>& v = app.sheet_verbs();
                                    size_t n = (size_t)(std::find(v.begin(), v.end(), "open playlist") - v.begin());
                                    for (size_t i = 0; i < n && n < v.size(); i++)
                                        app.event({Ev::KnobCw, t}, t);
                                    if (n < v.size())
                                        app.event({Ev::KnobSelect, t}, t);
                                    if (n >= v.size() || app.phase() != Phase::PageExit) {
                                        fprintf(stderr, "funeos: shot plview: the list push did not start\n");
                                        broken = true;
                                    }
                                }});
                acts.push_back({at + 300, [&app, &broken](int) {
                                    if (app.top() != PageId::List) {
                                        fprintf(stderr, "funeos: shot plview: the list page is not on top\n");
                                        broken = true;
                                    }
                                }});
                if (!named)
                    at += 1800;
            } else if (how == "delete") {
                acts.push_back({at, [&app](int t) {
                                    const std::vector<std::string>& v = app.sheet_verbs();
                                    size_t n = (size_t)(std::find(v.begin(), v.end(), "delete playlist") - v.begin());
                                    if (n >= v.size())
                                        return;
                                    for (size_t i = 0; i < n; i++)
                                        app.event({Ev::KnobCw, t}, t);
                                    app.event({Ev::KnobSelect, t}, t);
                                }});
                acts.push_back({at + num(1, 500) - 50, [&app, &broken](int) {
                                    if (!app.delete_open()) {
                                        fprintf(stderr, "funeos: shot pledit: the delete confirm did not open\n");
                                        broken = true;
                                    }
                                }});
            }
            if (kind == "plview" && how == "empty") {
                acts.push_back({at, [&app](int t) {
                                    Playlist none;
                                    app.list_page().refresh(&none, t);
                                }});
                at += 600;
            }
            if (kind == "plview" && how == "favunread") {
                acts.push_back({at, [&favs](int) {
                                    favs.reload();
                                    favs.loaded(-EFBIG, {}, 0);
                                }});
                at += 600;
                acts.push_back({at + num(1, 500) - 50, [&app, &broken](int) {
                                    if (app.top() != PageId::List || app.list_page().rows() != 0) {
                                        fprintf(stderr, "funeos: shot plview: the favorites page still lists rows\n");
                                        broken = true;
                                    }
                                }});
            }
#ifndef FD_ALSA
            if (kind == "plview" && how == "head") {
                static const std::pair<const char*, const char*> kHeads[] = {
                    {"ja", "夜明けの空"}, {"ar", "صقيع على المرج"}, {"th", "ร้องเพลงอีกครั้ง"}, {"en", "rain songs"}};
                std::string lang = f.size() > 3 ? f[3] : "";
                const char* word = nullptr;
                for (const auto& h : kHeads)
                    if (lang == h.first)
                        word = h.second;
                if (!word) {
                    fprintf(stderr, "funeos: shot plview: head takes ja, ar, th or en\n");
                    broken = true;
                } else {
                    acts.push_back({at, [&app, &broken, word](int t) {
                                        std::string to;
                                        bool moving = false;
                                        LinkResult r = app.link_list_rename(app.list_page().source(), word, to, moving,
                                                                            t, LogBy::Unit);
                                        if (r.code) {
                                            fprintf(stderr, "funeos: shot plview: the head rename was refused: %s\n",
                                                    r.text ? r.text : "no reason");
                                            broken = true;
                                        }
                                    }});
                    at += 600;
                }
            }
#endif
            if (kind == "plview" && (how == "sheet" || how == "moved")) {
                at = knob(at, 1) + 300;
                acts.push_back({at, [&](int t) { app.open_sheet(t); }});
            }
            if (kind == "plview" && how == "moved") {
                auto song = std::make_shared<uint32_t>(kNone);
                auto row = [&app](uint32_t i) {
                    std::vector<uint32_t> v;
                    uint32_t s = 0;
                    app.list_page().selection(v, s);
                    return i < v.size() ? v[i] : kNone;
                };
                acts.push_back({at + 600, [pick_verb, row, song](int t) {
                                    *song = row(1);
                                    pick_verb("move to", t);
                                }});
                at = flick(at + 1400, Keyboard::Delete, KbDir::Tap, true);
                at = flick(at, 3, KbDir::Tap, true);
                at = flick(at, Keyboard::Done, KbDir::Tap, true) + 600;
                acts.push_back({at + num(1, 500) - 50, [&app, &broken, row, song](int) {
                                    if (app.overlay() != Over::None || *song == kNone || row(2) != *song ||
                                        app.list_page().pane().focus_row() != 2) {
                                        fprintf(stderr, "funeos: shot plview: song %u did not move to row 3\n", *song);
                                        broken = true;
                                    }
                                }});
            }
        }
        end = at + num(1, 500);
    } else if (kind == "songdel") {
        enter_hub(pivot_of("songs"));
        int at = 2600;
        if (f.size() > 2 && f[2] == "long") {
            acts.push_back({at, [&app](int t) {
                ListView& l = app.hub().pane();
                int best = -1;
                size_t len = 0;
                for (int r = 0; r < l.model()->count(); r++)
                    if (l.slot(r).primary.size() > len) {
                        len = l.slot(r).primary.size();
                        best = r;
                    }
                if (best >= 0) {
                    l.set_focus(best, 0, t, false);
                    l.ensure_visible(t);
                }
            }});
            at += 600;
        } else {
            at = knob(at, 3);
        }
        at += 200;
        acts.push_back({at, [&](int t) { app.open_sheet(t); }});
        bool sheet = f.size() > 2 && f[2] == "sheet";
        acts.push_back({at + 600, [&app, sheet](int t) {
            const std::vector<std::string>& v = app.sheet_verbs();
            size_t n = (size_t)(std::find(v.begin(), v.end(), "delete") - v.begin());
            for (size_t i = 0; i < n && n < v.size(); i++)
                app.event({Ev::KnobCw, t}, t);
            if (!sheet)
                app.event({Ev::KnobSelect, t}, t);
        }});
        end = at + 600 + num(1, 500);
        if (!sheet && std::find(f.begin() + std::min<size_t>(f.size(), 2), f.end(), "unread") != f.end()) {
            acts.push_back({at + 1400, accept_delete});
            end = at + 1400 + num(1, 1000);
            acts.push_back({end - 50, [toast_check](int) { toast_check("song not deleted"); }});
        }
    } else if (kind == "albumdel") {
        enter_hub(kAlbumPivot);
        int at = 2600;
        acts.push_back({at, [&app](int t) {
            ListView& l = app.hub().pane();
            for (int r = 0; r < l.model()->count(); r++)
                for (int c = 0; l.slot(r).kind == Row::Grid && c < l.slot(r).ncells; c++)
                    if (!l.slot(r).cells[c].letter && l.slot(r).cells[c].album != kNone) {
                        l.set_focus(r, c, t, false);
                        l.ensure_visible(t);
                        return;
                    }
        }});
        at += 800;
        acts.push_back({at, [&](int t) { app.open_sheet(t); }});
        bool sheet = f.size() > 2 && f[2] == "sheet";
        acts.push_back({at + 600, [&app, sheet](int t) {
            const std::vector<std::string>& v = app.sheet_verbs();
            size_t n = (size_t)(std::find(v.begin(), v.end(), "delete") - v.begin());
            if (n >= v.size())
                return;
            for (size_t i = 0; i < n; i++)
                app.event({Ev::KnobCw, t}, t);
            if (!sheet)
                app.event({Ev::KnobSelect, t}, t);
        }});
        end = at + 600 + num(1, 500);
    } else if (kind == "added") {
        int at = detail(kArtistPivot, "1") + 1200;
        knob(at, 1);
        key(at + 200, Ev::KnobSelect);
        end = at + 200 + num(1, 500);
    } else if (kind == "nav") {
        std::string what = f.size() > 2 ? f[2] : "home";
        auto keys = [&](int at, Ev k, int n) {
            for (int i = 0; i < n; i++)
                key(at + i * 120, k);
            return at + n * 120;
        };
        auto vol_tap = [&](int at, bool up) {
            key(at, up ? Ev::VolUp : Ev::VolDown);
            key(at + 100, up ? Ev::VolUpRelease : Ev::VolDownRelease);
            return at + 1000;
        };
        int at = 1000;
        if (what == "home") {
            at = keys(at, Ev::Next, 2);
        } else if (what == "quickplay") {
            seed("full");
            std_tap(at, peek_x, peek_y);
            at = keys(at + 800, Ev::Next, 2);
        } else if (what == "settings" || what == "settingsedit" || what == "eqedit") {
            at = keys(at, Ev::Next, 5);
            key(at, Ev::Play);
            at += 1800;
            if (what == "settings") {
                at = keys(at, Ev::Next, 3);
            } else if (what == "settingsedit") {
                at = keys(at, Ev::Next, 1);
                key(at, Ev::Play);
                at = keys(at + 300, Ev::Next, 1);
            } else {
                acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::Eq, t); }});
                key(at + 20, Ev::Play);
                at = keys(at + 1800, Ev::Next, 2);
                key(at, Ev::Play);
                key(at + 120, Ev::Next);
                key(at + 600, Ev::Play);
                at = keys(at + 1200, Ev::Next, 6);
                key(at, Ev::Play);
                at = keys(at + 600, Ev::Next, 2);
                key(at, Ev::Play);
                key(at + 120, Ev::Next);
                at = vol_tap(at + 240, true);
            }
        } else if (what == "power") {
            key(at, Ev::PowerHold);
            at = keys(at + 600, Ev::Next, 1);
#ifdef FD_BOARD_A105
        } else if (what == "reboot") {
            key(at, Ev::PowerHold);
            acts.push_back({at + 600, [&app](int t) {
                                const std::vector<std::string>& v = app.dialog_items();
                                size_t i = std::find(v.begin(), v.end(), "reboot") - v.begin();
                                for (size_t n = 0; n < i && i < v.size(); n++)
                                    app.event({Ev::KnobCw, t}, t);
                            }});
            key(at + 1200, Ev::KnobSelect);
            int down = num(3, 0);
            if (down > 0)
                acts.push_back({at + 1800, [&app, down](int t) {
                                    for (int n = 0; n < down; n++)
                                        app.event({Ev::KnobCw, t}, t);
                                }});
            at += down > 0 ? 2400 : 1800;
#endif
        } else if (what == "dialog" || what == "storage") {
            app.set_sys(&shot_sys);
            if (what == "dialog")
                acts.push_back({at, [&](int t) { app.sys_event({SysEvent::UsbDialog}, t); }});
            else
                acts.push_back({at, [&](int) { shot_sys.exp = true; }});
            at = keys(at + 600, Ev::Next, 1);
        } else {
            key(at, Ev::Play);
            at += 1600;
            if (what == "grid" || what == "letter" || what == "jump")
                at = vol_tap(at, false);
            if (what == "hub") {
                at = keys(at, Ev::Next, 3);
            } else if (what == "grid") {
                at = keys(at, Ev::Next, 2);
            } else if (what == "jump") {
                key(at, Ev::Play);
                at = keys(at + 600, Ev::Next, 3);
            } else if (what == "sheet") {
                at = vol_tap(vol_tap(at, false), false);
                at = keys(at, Ev::Next, 1);
                key(at, Ev::PlayHold);
                at = keys(at + 600, Ev::Next, 1);
            } else if (what == "volhold") {
                key(at, Ev::VolUp);
                key(at + 500, Ev::VolUpHold);
                at += 500;
            }
        }
        end = at + num(1, 500);
    } else if (kind == "navbar") {
        std::string what = f.size() > 2 ? f[2] : "press";
        fx bar_y = NavBar::top() + tok::navH / 2;
        int h = (int)(canvas_h() >> kFxBits), x = (int)(canvas_w() >> kFxBits) / 2;
        auto slot = [&](int at, int s, bool up) {
            fx sx = app.nav_bar().center(s);
            acts.push_back({at, [&app, sx, bar_y](int t) { app.event({Ev::TouchDown, t, sx, bar_y}, t); }});
            if (up)
                acts.push_back({at + 50, [&app, sx, bar_y](int t) { app.event({Ev::TouchUp, t, sx, bar_y}, t); }});
        };
        auto reveal = [&](int at) { return drag(at, x, h - 6, line(x, h - 6, x, h - 86, 4)); };
        int at = 0;
        if (what == "press") {
            enter_hub(kArtistPivot);
            at = 2600;
            slot(at, NavBar::Back, false);
        } else if (what == "power" || what == "powerlast") {
            enter_hub(kArtistPivot);
            at = 2600;
            key(at, Ev::PowerHold);
            if (what == "powerlast") {
                for (int i = 0; i < 4; i++)
                    key(at + 600 + i * 120, Ev::KnobCw);
                at += 1080;
            }
        } else if (what == "display" || what == "settings" || what == "trip" || what == "liveon") {
            at = knob(1000, 5) + 120;
            key(at, Ev::KnobSelect);
            at += 1800;
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::NavBar, t); }});
            std::vector<const char*> writes;
            if (what == "trip" || what == "liveon")
                writes.push_back("navBar=on\n");
            if (what == "trip")
                writes.push_back("navBar=off\n");
            for (const char* w : writes) {
                at += 500;
                acts.push_back({at, [&app, w](int t) {
                                    std::vector<std::string> kept, refused;
                                    app.link_set(w, kept, refused, t);
                                }});
            }
            if (what != "display") {
                at += 500;
                acts.push_back({at, [&app](int t) { app.back(t); }});
                at += 1500;
            }
        } else if (what == "home") {
            at = detail(kAlbumPivot, "1") + 1000;
            slot(at, NavBar::Home, true);
        } else if (what == "pairing" || what == "pairpress") {
            app.set_bt(&shot_bt_send);
            acts.push_back({0, [&app](int t) { shot_model(app, {"none"}, t); }});
            bt_row();
            acts.push_back({2400, [&app](int t) { app.bt_page().open(BtPage::Pairing, t); }});
            at = 3400;
            if (what == "pairpress")
                acts.push_back({at, [&app](int t) {
                                    fx y = kPairRingY + fx_div(fx_int(app.bt_page().pairing().ring_dy()), ppu());
                                    app.event({Ev::TouchDown, t, canvas_w() / 2, y}, t);
                                }});
        } else if (what == "np" || what == "reveal" || what == "queue" || what == "lyrics" || what == "mark" ||
                   what == "bt" || what == "playing") {
            bool lyr = what == "lyrics" || what == "mark";
            if (what == "bt") {
                app.set_bt(&shot_bt_send);
                acts.push_back({0, [&app](int t) { shot_model(app, {"active"}, t); }});
                bt_row();
                key(2600, Ev::PlayDouble);
                at = 3600;
            } else {
                at = now_playing(kAlbumPivot, lyr ? 3 : 1) + 1000;
            }
#ifndef FD_ALSA
            if (lyr) {
                bool mode = what == "lyrics";
                acts.push_back({at, [&player](int) { player.seek_ms(5000); }});
                acts.push_back({at + 100, [&app, mode](int) { app.shot_lyrics(shot_lyric("short"), mode); }});
                at += 1100;
            }
#endif
            if (what == "playing")
                key(at, Ev::Play);
            if (what != "np")
                at = reveal(at + 200);
            if (what == "queue")
                at = drag(at + 600, x, h - 20, line(x, h - 20, x, h - 100, 4));
        }
        end = at + num(1, 500);
    } else if (kind == "hub") {
        int pivot = held_hub    ? kArtistPivot
                    : books_hub ? kAlbumPivot
                    : f.size() > 1 ? pivot_of(empty_hub ? f[3] : f[1])
                                   : kArtistPivot;
        if (pivot < 0) {
            fprintf(stderr, "funeos: hub pivot %s unknown\n", f[1].c_str());
            return 2;
        }
        if (held_hub) {
            app.set_sys(&shot_sys);
            shot_sys.unread = shot_sys.held = true;
        }
        lit = f.size() == 3 && f[2] == "play" && pivot != kSongPivot;
        enter_hub(pivot);
        if (lit && pivot == kListPivot) {
            int at = knob(2600, 3);
            acts.push_back({at + 200, [&](int t) { app.open_sheet(t); }});
            key(at + 800, Ev::KnobSelect);
            end = knob(at + 1600, 1) + 1000;
        } else if (lit) {
            acts.push_back({900, [&player, snap, pivot](int) {
                                uint32_t t = lit_track(snap, pivot);
                                if (t != kNone)
                                    player.play({t}, 0, PlayIntent::InOrder);
                            }});
            acts.push_back({2900, [&app](int) {
                                ListView& l = app.hub().pane();
                                for (int r = 0; l.model() && r < l.model()->count(); r++) {
                                    Row& row = l.slot(r);
                                    bool on = row.accent;
                                    for (int c = 0; c < row.ncells; c++)
                                        on = on || row.cells[c].accent;
                                    if (!on)
                                        continue;
                                    if (r >= l.last_visible())
                                        l.scroll().set(std::min<pos64>(l.row_top(r - 1), l.scroll().limit()));
                                    app.hub().invalidate();
                                    break;
                                }
                            }});
            end = 3900;
        } else {
            end = move(2600, 2, [&app]() -> ListView& { return app.hub().pane(); }, [&app] { app.hub().invalidate(); }) + 1000;
            if (f.size() > 4 && f[3] == "play" && f[4] == "up") {
                key(end, Ev::KnobSelect);
                key(end + 1000, Ev::KnobCcw);
                end += 2000;
            }
            if (books_hub)
                acts.push_back({end - 50, [&app, &broken](int) {
                                    if (app.hub().line(kAlbumPivot).empty() ||
                                        app.hub().next_step() != board::kMusicHint) {
                                        fprintf(stderr, "funeos: shot hub booksonly: no empty line or no hint\n");
                                        broken = true;
                                    }
                                }});
        }
    } else if (kind == "folders") {
        enter_hub(kFolderPivot);
        int at = 2600;
        for (const std::string& part : f.size() > 2 && !f[2].empty() ? split(f[2], '+') : std::vector<std::string>{}) {
            acts.push_back({at, [&app, part](int t) {
                                const Folders* fs = app.hub().folders().get();
                                uint32_t d = fs ? fs->dir(app.hub().folder()).child : 0;
                                std::string spaced = part;
                                std::replace(spaced.begin(), spaced.end(), '_', ' ');
                                for (uint32_t k = 0; fs && k < fs->dir(app.hub().folder()).children; k++)
                                    if (part == fs->name(d + k) || spaced == fs->name(d + k))
                                        app.hub().pane().set_focus(app.hub().row_of_folder(d + k), 0, t, false);
                            }});
            key(at + 20, Ev::KnobSelect);
            at += 400;
        }
        if (f.size() > 3 && f[3] == "jump") {
            acts.push_back({at, [&](int t) { app.open_jump(t); }});
            end = at + num(1, 500);
        } else {
            end = move(at, 3, [&app]() -> ListView& { return app.hub().pane(); }, [&app] { app.hub().invalidate(); }) +
                  num(1, 500);
        }
    } else if (kind == "props") {
        enter_hub(kFolderPivot);
        int at = 2600;
        for (const std::string& part : f.size() > 2 && !f[2].empty() ? split(f[2], '+') : std::vector<std::string>{}) {
            acts.push_back({at, [&app, part](int t) {
                                const Folders* fs = app.hub().folders().get();
                                uint32_t d = fs ? fs->dir(app.hub().folder()).child : 0;
                                for (uint32_t k = 0; fs && k < fs->dir(app.hub().folder()).children; k++)
                                    if (part == fs->name(d + k))
                                        app.hub().pane().set_focus(app.hub().row_of_folder(d + k), 0, t, false);
                            }});
            key(at + 20, Ev::KnobSelect);
            at += 400;
        }
        acts.push_back({at, [&app](int t) {
                            const SectionModel* m = app.hub().model();
                            Kind k;
                            uint32_t idx;
                            for (int r = 0; m && r < m->count(); r++)
                                if (m->item(r, 0, k, idx) && k == Kind::Song) {
                                    app.hub().pane().set_focus(r, 0, t, false);
                                    break;
                                }
                        }});
        at += 400;
        if (f.size() > 3 && f[3] == "np") {
            key(at, Ev::KnobSelect);
            at += 2400;
            std_ev(at, Ev::TouchDown, np_lay().text_x + fx_int(106), np_lay().title_y - fx_int(8));
            at += 400;
        } else {
            acts.push_back({at, [&](int t) { app.open_sheet(t); }});
            acts.push_back({at + 600, [&app](int t) {
                                const std::vector<std::string>& v = app.sheet_verbs();
                                size_t n = (size_t)(std::find(v.begin(), v.end(), "info") - v.begin());
                                for (size_t i = 0; i < n && n < v.size(); i++)
                                    app.event({Ev::KnobCw, t}, t);
                            }});
            key(at + 800, Ev::KnobSelect);
            at += 800;
            if (f.size() > 3 && f[3] == "end") {
                at += 600;
                acts.push_back({at, [&app](int t) {
                                    for (int i = 0; i < 12; i++)
                                        app.event({Ev::KnobCw, t}, t);
                                }});
            }
        }
        end = at + num(1, 500);
    } else if (kind == "t2") {
        acts.push_back({1000, [&](int t) { app.select(t); }});
        end = 1000 + num(1, 0);
    } else if (kind == "t2settings") {
        int at = knob(1000, 5) + 120;
        key(at, Ev::KnobSelect);
        end = at + num(1, 0);
    } else if (kind == "t2n") {
        app.set_bt(&shot_bt_send);
        acts.push_back({800, [&](int t) { app.open_pulldown(t); }});
        auto bt_touch = [&app](Ev k) {
            return [&app, k](int t) {
                fx x = 0, y = 0;
                if (app.pulldown().center(PullDown::Bluetooth, x, y))
                    app.event({k, t, x, y}, t);
            };
        };
        acts.push_back({1600 - (int)(tok::input_keyHoldMs >> kFxBits), bt_touch(Ev::TouchDown)});
        acts.push_back({1650, bt_touch(Ev::TouchUp)});
        end = 1600 + num(1, 0);
    } else if (kind == "t4h" || kind == "t4n") {
        int at = 1000;
        if (kind == "t4h" && f.size() > 2 && f[2] == "settings") {
            at = knob(1000, 5) + 120;
            key(at, Ev::KnobSelect);
        } else if (kind == "t4h" && f.size() > 2 && f[2] == "playlists") {
            at = knob(1000, home_at("playlists")) + 120;
            key(at, Ev::KnobSelect);
        } else {
            acts.push_back({1000, [&](int t) { app.select(t); }});
        }
        bool in = kind == "t4h" && f.size() > 3 && f[3] == "in";
        if (kind == "t4n")
            acts.push_back({at + 2000, [&](int t) { app.go_home(t); }});
        else if (!in)
            acts.push_back({at + 2000, [&](int t) { app.back(t); }});
        end = at + (in ? 0 : 2000) + num(1, 0);
    } else if (kind == "t4nback") {
        auto has = [&](const char* w) { return std::find(f.begin(), f.end(), w) != f.end(); };
        if (has("qpoff")) {
            Prefs pr = shot_prefs.get();
            pr.quickplay = false;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        }
        PageId page = has("artist") ? PageId::Artist : has("album") ? PageId::Album : PageId::Queue;
        int at = 1500 + (page == PageId::Queue ? now_playing(kAlbumPivot, 2)
                                               : detail(page == PageId::Artist ? kArtistPivot : kAlbumPivot, "1"));
        acts.push_back({at, [&](int t) { app.go_home(t); }});
        if (!has("key")) {
            at += 2000;
            acts.push_back({at, [&app, &player, page](int t) {
                                if (page == PageId::Queue)
                                    app.queue_page().open(app.hub().library(), &player, t);
                                app.test_pd_page(page, t);
                            }});
        }
        if (!has("key") && !has("in")) {
            at += 2000;
            acts.push_back({at, [&](int t) { app.back(t); }});
        }
        end = at + num(1, 0);
    } else if ((kind == "t3" || kind == "t4") && f.size() > 2 && f[2] == "settings") {
        int at = knob(1000, 5) + 120;
        key(at, Ev::KnobSelect);
        at += 1800;
        acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::Eq, t); }});
        at += 400;
        key(at, Ev::KnobSelect);
        if (kind == "t4") {
            acts.push_back({at + 2000, [&](int t) { app.back(t); }});
            at += 2000;
        }
        end = at + num(1, 0);
    } else if (kind == "t3" || kind == "t4" || kind == "t3m" || kind == "t4m" || kind == "t4mtile") {
        bool grid = kind == "t3m" || kind == "t4m" || kind == "t4mtile";
        enter_hub(grid ? kAlbumPivot : kArtistPivot);
        if (grid)
            acts.push_back({2500, [&](int) {
                                for (int i = 0; i < 500 && tiles.pending(); i++) {
                                    usleep(10000);
                                    if (tiles.pump())
                                        app.art_ready();
                                }
                            }});
        int at = knob(2600, f.size() > 2 && isdigit((unsigned char)f[2][0]) ? num(2, 1) : 1);
        key(at + 200, Ev::KnobSelect);
        at += 200;
        if (kind == "t4" || kind == "t4m") {
            acts.push_back({at + 2000, [&](int t) { app.back(t); }});
            at += 2000;
        } else if (kind == "t4mtile") {
            key(at + 2000, Ev::KnobDouble);
            at += 2000;
        }
        end = at + num(1, 0);
    } else if (kind == "t3c" || kind == "t3a") {
        enter_hub(kAlbumPivot);
        acts.push_back({2600, [&](int t) { app.open_jump(t); }});
        key(3200, Ev::KnobSelect);
        int at = 3200;
        if (kind == "t3a") {
            knob(4800, 1);
            key(5000, Ev::KnobSelect);
            at = 5000;
        }
        if (f.size() > 2 && f[2] == "back") {
            at += kind == "t3a" ? 2000 : 1600;
            key(at, Ev::KnobDouble);
        }
        end = at + num(1, 0);
    } else if (kind == "albcol") {
        std::string who = f.size() > 2 && !f[2].empty() ? f[2].substr(1) : "";
        std::replace(who.begin(), who.end(), '_', ' ');
        enter_hub(kAlbumPivot);
        acts.push_back({2600, [&](int t) { app.open_jump(t); }});
        key(3200, Ev::KnobSelect);
        acts.push_back({4800, [&app, &broken, who](int t) {
                            AlbumColPage& col = app.albcol_page();
                            const ListView& l = col.pane();
                            int n = l.model() ? l.model()->count() : 0, r = 0;
                            Row row;
                            for (; r < n; r++) {
                                l.model()->fill(r, row);
                                if (!row.cells[0].letter && row.primary == who)
                                    break;
                            }
                            if (r == n) {
                                fprintf(stderr, "funeos: albcol: no album %s\n", who.c_str());
                                broken = true;
                                return;
                            }
                            col.place(r, t);
                        }});
        end = 4800 + num(1, 500);
    } else if (kind == "t3aartist") {
        std::string who = f.size() > 2 && !f.back().empty() && f.back()[0] == '@' ? f.back() : "";
        if (who.empty()) {
            enter_hub(kArtistPivot);
            knob(2600, 1);
            key(2800, Ev::KnobSelect);
        } else {
            detail(kArtistPivot, who);
        }
        knob(4800, 3);
        key(5200, Ev::KnobSelect);
        int at = 5200;
        if (f.size() > 2 && f[2] == "back") {
            at = 7200;
            key(at, Ev::KnobDouble);
        }
        end = at + num(1, 0);
    } else if (kind == "t3zartist") {
        detail(kArtistPivot, "@ヨミビト");
        knob(4800, 3);
        int at = 5200;
        key(at, Ev::KnobSelect);
        if (f.size() > 2 && f[2] == "back") {
            at = 7200;
            key(at, Ev::KnobDouble);
        }
        end = at + num(1, 0);
    } else if (kind == "thumbfade") {
        acts.push_back({1000, [&](int t) { app.select(t); }});
        acts.push_back({2000, [&app](int t) { app.hub().switch_pivot(kSongPivot, t); }});
        std::vector<std::pair<int, int>> pts = line(120, 250, 120, 170, 12);
        pts.insert(pts.end(), 8, {120, 170});
        drag(2900, 120, 250, pts);
        end = num(1, 0);
    } else if (kind == "fling") {
        std::string on = f.size() > 1 ? f[1] : "";
        int speed = num(3, 2000), from = num(4, speed), gap = num(5, f.size() > 3 ? kStep : 10);
        int lag = num(6, 0), moves = num(7, 0), phase = num(8, 0), start = num(9, 0);
        bool down = speed < 0, start_end = f.size() > 9 && f[9] == "end";
        if (!speed || !from || (from < 0) != down || gap <= 0 || lag < 0 || moves < 0 || moves == 1 || phase < 0 ||
            start < 0) {
            fprintf(stderr, "funeos: fling:PIVOT:MS[:SPEED[:FROM[:GAP[:LAG[:MOVES[:PHASE[:START]]]]]]] takes a SPEED "
                            "and a FROM of one sign, not 0 (below 0 drags down), a GAP above 0 ms, a LAG, a PHASE and "
                            "a START of 0 or more or end, MOVES 0 or at least 2\n");
            return 2;
        }
        int sp = std::abs(speed), fr = std::abs(from);
        int t0 = 2800, y0 = 300;
        std::function<const Scroll&()> sc;
        bool hub = on != "quickplay" && on != "home" && on != "settings" && on != "lyrics";
        if ((start || start_end) && !hub && on != "quickplay") {
            fprintf(stderr, "funeos: fling:%s: START runs on a hub pivot or quickplay\n", on.c_str());
            return 2;
        }
        auto start_at = [&missed, on, start, start_end](Scroll& s) {
            if (start_end || pos_int(start) <= s.limit()) {
                s.set(start_end ? s.limit() : pos_int(start));
                return;
            }
            fprintf(stderr, "funeos: fling:%s: START %d u is past the list's limit %d u\n", on.c_str(), start,
                    (int)(s.limit() >> kFxBits));
            missed = true;
        };
        if (on == "quickplay") {
            seed("full");
            std_tap(1000, peek_x, peek_y);
            t0 = 1650;
            sc = [&app]() -> const Scroll& { return app.quickplay().scroll(); };
            if (start || start_end) {
                acts.push_back({1900, [&app, start_at](int) { start_at(app.quickplay().scroll()); }});
                t0 = 2300;
            }
        } else if (on == "home") {
            Prefs pr = shot_prefs.get();
            pr.streaming = true;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
            acts.push_back({500, [&app](int t) { app.stream_model(shot_stream("", "tidal", "TIDAL"), t); }});
            t0 = 1600;
            sc = [&app]() -> const Scroll& { return app.home_scroll(); };
        } else if (on == "settings") {
            int at = knob(1000, 5) + 120;
            key(at, Ev::KnobSelect);
            t0 = at + 1800 + 600;
            sc = [&app]() -> const Scroll& { return app.settings_page().scroll(); };
        } else if (on == "lyrics") {
#ifdef FD_ALSA
            fprintf(stderr, "funeos: fling:lyrics runs on a host build\n");
            return 2;
#else
            int at = now_playing(kAlbumPivot, 3) + 1000;
            acts.push_back({at, [&player](int) { player.seek_ms(5000); }});
            acts.push_back({at + 100, [&app](int) { app.shot_lyrics(shot_lyric("plain"), true); }});
            t0 = at + 700;
            y0 = fx_floor((np_lay().lyric_top + np_lay().lyric_bottom) / 2);
            sc = [&app]() -> const Scroll& { return app.shot_now_playing().plain_scroll(); };
#endif
        } else {
            int pivot = f.size() > 1 ? pivot_of(f[1]) : kSongPivot;
            enter_hub(pivot < 0 ? kSongPivot : pivot);
            sc = [&app]() -> const Scroll& { return app.hub().pane().scroll(); };
            if (start || start_end)
                acts.push_back({2400, [&app, start_at](int) { start_at(app.hub().pane().scroll()); }});
        }
        if (down)
            y0 = 130;
        t0 += phase;
        int64_t sum = (int64_t)fr + sp;
        int n = moves ? moves : f.size() > 3 ? std::max(2, (int)((320000 + sum * gap / 2) / (sum * gap))) : 8;
        double drag = (double)gap * n * sum / 2000;
        if (down ? y0 + drag > 300 : drag > y0) {
            fprintf(stderr, "funeos: fling:PIVOT:MS[:SPEED[:FROM[:GAP[:LAG[:MOVES[:PHASE[:START]]]]]]] drags past %s "
                            "from y %d\n", down ? "y 300" : "the screen top", y0);
            return 2;
        }
        fx x = fx_int(120), y = fx_int(y0);
        auto y_of = [&](int i) {
            int64_t d = (int64_t)gap * ((int64_t)fr * i * (n - 1) + (int64_t)(sp - fr) * i * (i - 1) / 2);
            fx dy = (fx)(d * kOne / (1000 * (int64_t)(n - 1)));
            return down ? y + dy : y - dy;
        };
        auto at_down = std::make_shared<pos64>(0);
        acts.push_back({t0, [sc, at_down](int) { *at_down = sc().pos(); }});
        acts.push_back({t0, [&app, x, y](int t) { app.event({Ev::TouchDown, t, x, y}, t); }});
        for (int i = 1; i <= n; i++) {
            fx yi = y_of(i);
            acts.push_back({t0 + i * gap, [&app, x, yi](int t) { app.event({Ev::TouchMove, t, x, yi}, t); }});
        }
        fx yu = y_of(n);
        int up = t0 + n * gap + lag;
        acts.push_back({up, [sc, at_down, &missed, on, y0](int) {
                            if (sc().pos() != *at_down)
                                return;
                            fprintf(stderr, "funeos: fling:%s: the drag from 120, %d moved no list\n", on.c_str(), y0);
                            missed = true;
                        }});
        acts.push_back({up, [&app, sc, x, yu](int t) {
                            app.event({Ev::TouchUp, t, x, yu}, t);
                            fprintf(stderr, "fling: read %lld\n", (long long)sc().velocity());
                        }});
        end = up + num(2, 0);
        frame_hook = [sc, t0, &end](int t) {
            if (t >= t0 && t <= end)
                fprintf(stderr, "fling: off %d %lld\n", t, (long long)sc().pos());
        };
    } else if (kind == "gswipe") {
        std::string how = f.size() > 2 ? f[2] : "hub";
        int at = 2800;
        if (how == "edge" || how == "edger" || how == "npup") {
            gestures_on();
        }
        if (how == "hub" || how == "cancel") {
            enter_hub(kArtistPivot);
            if (how == "hub")
                drag(at, 190, 200, line(190, 200, 70, 200, 4));
            else
                drag(at, 150, 200, line(150, 200, 110, 200, 4));
        } else if (how == "clip" || how == "clipback" || how == "clipstop") {
            bool right = f.size() > 3 && f[3] == "right";
            enter_hub(right ? kArtistPivot : kAlbumPivot);
            auto mx = [right](int x) { return right ? 240 - x : x; };
            std::vector<int> xs = how == "clipback"
                                      ? std::vector<int>{173, 160, 151, 139, 128, 139, 151, 160, 173, 178, 178}
                                      : std::vector<int>{173, 160, 151, 139, 128, 118, 104, 95, 82, 71, 71};
            if (how == "clipstop")
                xs.insert(xs.end(), 19, 71);
            std::vector<std::pair<int, int>> pts;
            for (int x : xs)
                pts.push_back({mx(x), 200});
            drag(at, mx(178), 200, pts);
        } else if (how == "edge") {
            enter_hub(kSongPivot);
            drag(at, 6, 200, line(6, 200, 126, 200, 4));
        } else if (how == "edger") {
            enter_hub(kSongPivot);
            drag(at, 234, 200, line(234, 200, 114, 200, 4));
        } else if (how == "nppair") {
            std::vector<uint32_t> list;
            for (size_t k = 3; k < 5; k++) {
                std::string want = f.size() > k && !f[k].empty() ? f[k].substr(1) : "";
                std::replace(want.begin(), want.end(), '_', ' ');
                uint32_t i = 0;
                while (snap && i < snap->tracks() && want != snap->str(snap->track(i).title))
                    i++;
                if (!snap || want.empty() || i >= snap->tracks()) {
                    fprintf(stderr, "funeos: gswipe nppair: no track %s\n", want.c_str());
                    broken = true;
                    continue;
                }
                list.push_back(i);
            }
            acts.push_back({500, [&player, list](int) { player.play(list, 0, PlayIntent::InOrder); }});
            acts.push_back({1200, [&app](int t) { app.open_now_playing(t); }});
            at = 5328;
            drag(at, 190, 150, line(190, 150, 70, 150, 4));
        } else if (how == "np" || how == "npup" || how == "npcancel" || how == "npjitter" || how == "npjitterart" ||
                   how == "npvert") {
            now_playing(kAlbumPivot, 4);
            at = 5328;
            if (how == "np") {
                drag(at, 190, 150, line(190, 150, 70, 150, 4));
            } else if (how == "npcancel") {
                std::vector<std::pair<int, int>> pts = line(160, 150, 116, 150, 11);
                pts.pop_back();
                drag(at, 160, 150, pts);
            } else if (how == "npjitter" || how == "npjitterart" || how == "npvert") {
                bool vert = how == "npvert";
                int ax = (int)((tok::npArtX + tok::npArt / 2) >> kFxBits);
                int ay = (int)((tok::npArtTop + tok::npArt / 2) >> kFxBits);
                int x = how == "npjitter" ? (int)((tok::npArtX / 2) >> kFxBits) : ax, dx = how == "npjitter" ? 3 : -3;
                std::vector<std::pair<int, int>> pts = {{x + dx, ay}, {x + dx, ay}};
                if (vert) {
                    pts = {{ax - 2, ay + 20}, {ax - 4, ay + 30}, {ax - 12, ay + 40}};
                    pts.insert(pts.end(), 2, {ax - 12, ay + 60});
                }
                int up = drag(at, x, ay, pts), first = at + kStep, turn = at + 2 * kStep;
                fx moved = fx_int(vert ? -2 : dx);
                auto check = [&](int t, const char* what, std::function<bool(const NowPlaying&)> ok) {
                    acts.push_back({t + kStep / 2, [&app, &broken, how, what, ok](int) {
                                        if (!ok(app.now_playing())) {
                                            fprintf(stderr, "funeos: %s: %s\n", how.c_str(), what);
                                            broken = true;
                                        }
                                    }});
                };
                check(first, "the cover did not follow the first move", [&app, first, moved](const NowPlaying& np) {
                    return app.phase() == Phase::Np && !np.slide_live() && np.slide_offset(first) == moved;
                });
                if (vert)
                    check(turn, "the vertical lock ran no spring back", [turn](const NowPlaying& np) {
                        return !np.slide_live() && np.slide_busy() && np.slide_offset(turn) == fx_int(-4);
                    });
                if (how == "npjitterart")
                    check(up, "no volume overlay at the up with the cover at rest", [&app, up](const NowPlaying& np) {
                        return app.overlay() == Over::Volume && !np.slide_busy() && np.slide_offset(up) == 0;
                    });
                else
                    check(up, "the up left now playing or ran no spring back",
                          [&app, up, moved, vert](const NowPlaying& np) {
                              return app.overlay() == Over::None && app.phase() == Phase::Np &&
                                     (vert || (np.slide_busy() && np.slide_offset(up) == moved));
                          });
            } else {
                drag(at, 120, 310, line(120, 310, 120, 200, 4));
            }
        } else if (how == "follow" || how == "followback") {
            seed("full");
            if (f.size() > 3 && f[3] == "play" && snap && snap->music_albums())
                acts.push_back({500, [&player, snap](int) {
                                    uint32_t a = snap->album_order(snap->music_albums() > 1 ? 1 : 0);
                                    player.play({snap->album_track(snap->album(a).first)}, 0, PlayIntent::InOrder);
                                }});
            at = 1008;
            std::vector<std::pair<int, int>> pts = line(40, 200, 196, 200, 12);
            if (how == "followback") {
                pts = line(40, 200, 140, 200, 8);
                std::vector<std::pair<int, int>> back = line(140, 200, 70, 200, 6);
                pts.pop_back();
                pts.insert(pts.end(), back.begin(), back.end());
            }
            drag(at, 40, 200, pts);
        } else if (how == "closedrag" || how == "closeback" || how == "closescrolled" || how == "turn" ||
                   how == "openscrolled") {
            seed("full");
            if (f.size() > 3 && f[3] == "play" && snap && snap->music_albums())
                acts.push_back({500, [&player, snap](int) {
                                    uint32_t a = snap->album_order(snap->music_albums() > 1 ? 1 : 0);
                                    player.play({snap->album_track(snap->album(a).first)}, 0, PlayIntent::InOrder);
                                }});
            bool back = how != "turn" && how != "openscrolled";
            if (back)
                std_tap(1000, peek_x, peek_y);
            at = how == "turn" ? 1008 : how == "closescrolled" ? 3400 : 2400;
            if (how == "closescrolled")
                drag(2000, 100, 260, line(100, 260, 100, 200, 8));
            if (how == "openscrolled")
                drag(1000, 120, 220, line(120, 220, 120, 188, 6));
            if (how == "closeback") {
                drag(at, 228, 160,
                     {{220, 160}, {210, 160}, {200, 160}, {190, 160}, {185, 160}, {195, 160}, {195, 160}});
            } else if (how == "turn") {
                std::vector<std::pair<int, int>> pts;
                for (int x : {70, 100, 130, 160, 130, 100, 70, 40, 20, 20})
                    pts.push_back({x, 200});
                drag(at, 40, 200, pts);
            } else if (back) {
                drag(at, 228, 160, line(228, 160, 60, 160, 12));
            } else {
                drag(at, 40, 200, line(40, 200, 196, 200, 12));
            }
        } else if (how == "artist" || how == "artiststop") {
            at = detail(kArtistPivot, "1") + 1200;
            std::vector<std::pair<int, int>> pts = line(190, 300, 70, 300, 4);
            if (how == "artiststop")
                pts.insert(pts.end(), 25, {70, 300});
            drag(at, 190, 300, pts);
        } else if (how == "hubwrap") {
            enter_hub(pivot_of("folders"));
            drag(at, 190, 200, line(190, 200, 70, 200, 4));
        } else if (how == "hubwrapback") {
            enter_hub(kAlbumPivot);
            drag(at, 50, 200, line(50, 200, 170, 200, 4));
        } else if (how == "settingswrap" || how == "settingswrapback" || how == "edgeturn") {
            if (how == "edgeturn")
                gestures_on();
            acts.push_back({1000, [&app](int t) { app.shot_open_page(PageId::Settings, t); }});
            if (how != "settingswrapback")
                acts.push_back({2400, [&app](int t) {
                                    app.settings_page().switch_pivot((int)SettingsPage::Pivot::Count - 1, t);
                                    app.settings_page().land();
                                }});
            if (how == "settingswrap") {
                drag(at, 190, 200, line(190, 200, 70, 200, 4));
            } else if (how == "settingswrapback") {
                drag(at, 50, 200, line(50, 200, 170, 200, 4));
            } else {
                std::vector<std::pair<int, int>> pts;
                for (int y : {210, 220, 230, 230, 230})
                    pts.push_back({234, y});
                for (int x : {230, 220, 200, 170, 140})
                    pts.push_back({x, 230});
                drag(at, 234, 200, pts);
            }
        } else if (how == "artistwrap") {
            at = detail(kArtistPivot, "1") + 1200;
            acts.push_back({at - 200, [&app](int) { app.artist_page().set_pivot(1); }});
            drag(at, 190, 300, line(190, 300, 70, 300, 4));
        } else if (how == "searchwrap") {
            enter_hub(kArtistPivot);
            acts.push_back({2600, [&app](int t) {
                                app.shot_query("alpha");
                                app.open_search(t);
                            }});
            key(4200, Ev::KnobDouble);
            acts.push_back({4600, [&app](int) { app.search_hub().set_pivot(kSearchSongPivot); }});
            at = 5000;
            drag(at, 190, 200, line(190, 200, 70, 200, 4));
        }
        end = at + num(1, 0);
    } else if (kind == "t12") {
        std::string how = f.size() > 2 ? f[2] : "";
        enter_hub(kSongPivot);
        int at = knob(2600, 3) + 400;
        acts.push_back({at, [&](int t) { app.open_sheet(t); }});
        if (how == "close") {
            at += 1000;
            acts.push_back({at, [&](int t) { app.close_overlay(t); }});
        } else if (how == "edge") {
            gestures_on();
            at = drag(at + 1000, 6, 200, line(6, 200, 126, 200, 4));
        } else if (how == "thumb") {
            at = knob(knob(at + 800, 8) + 2640, 2);
            acts.push_back({at, [&](int t) { app.close_overlay(t); }});
        }
        end = at + num(1, 0);
    } else if (kind == "t13" || kind == "t13x") {
        acts.push_back({1000, [&](int t) { app.open_power_menu(t); }});
        end = 1000 + num(1, 0);
        if (kind == "t13x") {
            acts.push_back({1600, [&](int t) { app.close_overlay(t); }});
            end = 1600 + num(1, 0);
        }
    } else if (kind == "search") {
        std::string how = f.size() > 2 ? f[2] : "kb";
        bool tap_row = how == "jumptap" || how == "jumptapdone";
        bool from = how == "from" || how == "fromdone" || how == "nav" || how == "navdone" || tap_row;
        bool done = how == "fromdone" || how == "navdone" || how == "jumptapdone";
        bool col = from && f.size() > 3 && f[3] == "albcol";
        bool late = how == "switchlate", sw = how == "switch" || late;
        bool results = sw || how == "blank" || how == "hits" || how == "toheader" || how == "clear" || how == "cleared";
        std::string sub = results && f.size() > 3 ? f[3] : "";
        int src = from && f.size() > 3 ? pivot_of(f[3]) : sub == "albums" || sub == "letter" ? kAlbumPivot : -1;
        if (sub == "songs" || sub == "fling" || sub == "many")
            src = kSongPivot;
        enter_hub(col ? kAlbumPivot : src < 0 ? kArtistPivot : src);
        int at = 2600;
        if (results) {
            std::string q = how == "blank"   ? ""
                            : sub == "long"  ? "an artist name long enough to clip at the right edge"
                            : sub == "kana"  ? "ヨミビト"
                            : sub == "none"  ? "zzqx"
                            : sub == "rtl"   ? "לילה טוב"
                            : sub == "fling" ? "the"
                            : sub == "many"  ? "the"
                                             : "alpha";
            bool blank = how == "blank";
            acts.push_back({at, [&app, q, blank, sw, late](int t) {
                                if (late)
                                    app.search_worker().hold(true);
                                app.shot_query(q);
                                app.open_search(t);
                                if (blank || sw)
                                    app.shot_search_kbd(false);
                            }});
            at += 1600;
            if (sw) {
                acts.push_back({at, [&app](int t) { app.search_hub().switch_pivot(kSearchSongPivot, t); }});
                acts.push_back({at + 1200, [&app](int t) { app.open_search(t); }});
                at += 2800;
                bool none = sub == "none";
                acts.push_back({at - 10, [&app, &broken, late, none](int) {
                                    if (app.overlay() != Over::Keyboard ||
                                        app.search_hub().pivot() != kSearchSongPivot) {
                                        fprintf(stderr, "funeos: shot search: no keyboard over SONGS at DONE\n");
                                        broken = true;
                                    }
                                    if ((app.search_hub().hits() != nullptr) == late) {
                                        fprintf(stderr, "funeos: shot search: the hits %s at DONE\n",
                                                late ? "answered" : "not cached");
                                        broken = true;
                                    }
                                    std::shared_ptr<const SearchHits> h = app.search_hub().hits();
                                    if (none && h && (!h->artists.empty() || !h->albums.empty() || !h->songs.empty())) {
                                        fprintf(stderr, "funeos: shot search: the none query has hits\n");
                                        broken = true;
                                    }
                                }});
            }
            if (blank) {
                end = at + num(1, 500);
            } else {
                int up = at;
                acts.push_back({at, [&](int) {
                                    for (int i = 0; i < 500 && tiles.pending(); i++) {
                                        usleep(10000);
                                        if (tiles.pump())
                                            app.art_ready();
                                    }
                                }});
                flick(at, Keyboard::Done, KbDir::Tap, true);
                at = up + 1600;
                fx hx = fx_int(120), hy = tok::headerBand / 2;
                if (how == "toheader") {
                    end = up + num(1, 0);
                } else if (how == "clear") {
                    tap(at, hx, hy);
                    end = at + num(1, 0);
                } else if (how == "cleared") {
                    key(at, Ev::KnobDouble);
                    if (sub == "cancel") {
                        flick(at + 1600, Keyboard::Cancel, KbDir::Tap, true);
                        acts.push_back({at + 1610, [&app, &broken](int) {
                                            if (app.phase() != Phase::PageExit) {
                                                fprintf(stderr, "funeos: shot search: cancel did not pop\n");
                                                broken = true;
                                            }
                                        }});
                    }
                    end = at + 1600 + num(1, 500);
                } else if (late) {
                    acts.push_back({at, [&app, &broken](int t) {
                                        if (app.top() != PageId::SearchHits || app.search_hub().hits()) {
                                            fprintf(stderr, "funeos: shot search: no results page before the hits\n");
                                            broken = true;
                                        }
                                        app.search_worker().hold(false);
                                        for (int i = 0; i < 2000 && !app.search_hub().hits(); i++) {
                                            usleep(1000);
                                            app.search_poll(t);
                                        }
                                        if (!app.search_hub().hits()) {
                                            fprintf(stderr, "funeos: shot search: the held hits did not answer\n");
                                            broken = true;
                                        }
                                    }});
                    end = at + num(1, 500);
                } else if (sub == "press") {
                    acts.push_back({at, [&app, hx, hy](int t) { app.event({Ev::TouchDown, t, hx, hy}, t); }});
                    end = at + num(1, 500);
                } else if (sub == "jump") {
                    acts.push_back({at, [&app](int t) { app.open_jump(t); }});
                    end = at + num(1, 500);
                    acts.push_back({end - 50, [&app, &broken](int) {
                                        if (app.overlay() != Over::Jump) {
                                            fprintf(stderr, "funeos: shot search: the jump grid did not open\n");
                                            broken = true;
                                        }
                                    }});
                } else if (sub == "letter") {
                    fx lx = tok::gridX + tok::gridTile / 2, ly = tok::page_contentTop + tok::gridTile / 2;
                    acts.push_back({at, [&app, lx, ly](int t) { app.event({Ev::TouchDown, t, lx, ly}, t); }});
                    end = at + num(1, 500);
                } else if (sub == "fling") {
                    at = drag(at, 120, 280, line(120, 280, 120, 180, 3));
                    end = at + num(1, 0);
                } else {
                    end = at + num(1, 500);
                }
            }
        } else if (from) {
            if (col) {
                acts.push_back({at, [&app](int t) {
                                    const SectionModel* m = app.hub().model();
                                    for (int i = 0; m && i < kSectionCount; i++)
                                        if (m->has(i)) {
                                            app.albcol_pick_letter(i, t);
                                            break;
                                        }
                                }});
                at += 1600;
            }
            if (done)
                acts.push_back({at - 100, [&app](int) { app.shot_query("alpha"); }});
            if (how == "nav" || how == "navdone") {
                fx x = app.nav_bar().center(NavBar::Custom), y = NavBar::top() + tok::navH / 2;
                tap(at, x, y);
            } else if (tap_row) {
                acts.push_back({at, [&app](int t) { app.open_jump(t); }});
                at += 800;
                auto pt = std::make_shared<std::pair<fx, fx>>(0, 0);
                acts.push_back({at, [&app, &broken, pt](int t) {
                                    if (app.overlay() != Over::Jump || !app.jump().search_row()) {
                                        fprintf(stderr, "funeos: search jumptap: no search row in the jump grid\n");
                                        broken = true;
                                    }
                                    app.jump().cell_center(JumpGrid::kSearch, pt->first, pt->second);
                                    app.event(std_event({Ev::TouchDown, t, pt->first, pt->second}), t);
                                }});
                acts.push_back(
                    {at + 50, [&app, pt](int t) { app.event(std_event({Ev::TouchUp, t, pt->first, pt->second}), t); }});
            } else {
                acts.push_back({at, [&app](int t) { app.open_search(t); }});
            }
            at += 1600;
            if (done)
                at = flick(at, Keyboard::Done, KbDir::Tap, true) + 800;
            end = at + num(1, 500);
        } else {
            std::string q = how == "kblong" || how == "longq" ? "an artist name long enough to clip at the right edge"
                            : how == "kana"                   ? "よるかぜ"
                            : how == "longcut"                ? "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz"
                            : how == "rtl"                    ? "לילה טוב"
                            : how == "riffsongs"              ? "riff"
                            : how == "empty"                  ? "zzqx"
                            : how == "long" || how == "longalbums" ? "long"
                            : how == "kb"                     ? "fixture"
                                                              : "alpha";
            acts.push_back({at, [&app, q](int t) {
                                app.shot_query(q);
                                app.open_search(t);
                            }});
            at += 1600;
            bool kb = how == "kb" || how == "kblong" || how == "kana";
            if (!kb) {
                key(at, Ev::KnobDouble);
                bool songs = how == "songs" || how == "sheet" || how == "sheetend" || how == "riffsongs";
                int pv = how == "albums" || how == "longalbums" || how == "playalbums" ? kSearchAlbumPivot
                         : songs                                                       ? kSearchSongPivot
                                                                                       : kSearchArtistPivot;
                acts.push_back({at + 400, [&app, pv](int) { app.search_hub().set_pivot(pv); }});
                if (how == "play" || how == "playalbums")
                    acts.push_back({at + 200, [&app, &player, snap](int) {
                                        std::shared_ptr<const SearchHits> h = app.search_hub().hits();
                                        if (snap && h && !h->albums.empty())
                                            player.play({snap->album_track(snap->album(h->albums[0]).first)}, 0,
                                                        PlayIntent::InOrder);
                                    }});
                at += 800;
                if (how == "sheet" || how == "sheetend") {
                    acts.push_back({at, [&app](int t) {
                                        ListView& l = app.search_hub().pane();
                                        Kind k;
                                        uint32_t idx;
                                        for (int r = 0; r < l.model()->count(); r++)
                                            if (app.search_hub().model()->item(r, 0, k, idx)) {
                                                l.set_focus(r, 0, t, false);
                                                break;
                                            }
                                    }});
                    acts.push_back({at + 300, [&](int t) { app.open_sheet(t); }});
                    at += 300;
                    if (how == "sheetend") {
                        acts.push_back({at + 600, [&app](int t) {
                                            const std::vector<std::string>& v = app.sheet_verbs();
                                            size_t n = (size_t)(std::find(v.begin(), v.end(), "go to artist") - v.begin());
                                            for (size_t i = 0; i < n && n < v.size(); i++)
                                                app.event({Ev::KnobCw, t}, t);
                                        }});
                        at += 600;
                    }
                }
            }
            end = at + num(1, 500);
        }
    } else if (kind == "t14" || kind == "t14x") {
        int pivot = f.size() > 2 ? pivot_of(f[2]) : kAlbumPivot;
        enter_hub(pivot < 0 ? kAlbumPivot : pivot);
        acts.push_back({2600, [&](int t) { app.open_jump(t); }});
        end = 2600 + num(1, 0);
        if (kind == "t14x") {
            acts.push_back({3200, [&](int t) { app.close_overlay(t); }});
            end = 3200 + num(1, 0);
        }
    } else if (kind == "t14p" || kind == "t14back") {
        bool by_exit = kind == "t14back";
        int pivot = f.size() > 2 ? pivot_of(f[2]) : by_exit ? kAlbumPivot : -1;
        if (!by_exit && pivot != kSongPivot) {
            fprintf(stderr, "funeos: t14p:MS:songs only\n");
            return 2;
        }
        int cell = by_exit ? JumpGrid::kExit : 'l' - 'a' + 1;
        enter_hub(pivot < 0 ? kAlbumPivot : pivot);
        acts.push_back({2600, [&](int t) { app.open_jump(t); }});
        auto pt = std::make_shared<std::pair<fx, fx>>(0, 0);
        acts.push_back({3600, [&app, &broken, pt, cell, by_exit](int t) {
                            if (app.overlay() != Over::Jump || (!by_exit && !app.jump().has(cell))) {
                                fprintf(stderr, "funeos: %s: no %s cell in the jump grid\n",
                                        by_exit ? "t14back" : "t14p", by_exit ? "EXIT" : "l");
                                broken = true;
                            }
                            app.jump().cell_center(cell, pt->first, pt->second);
                            app.event(std_event({Ev::TouchDown, t, pt->first, pt->second}), t);
                        }});
        acts.push_back({3650, [&app, pt](int t) { app.event(std_event({Ev::TouchUp, t, pt->first, pt->second}), t); }});
        end = 3650 + num(1, 0);
    } else if (kind == "jump") {
        std::string how = f.size() > 2 ? f[2] : "top";
        int at = 3600;
        if (jump_books) {
            enter_hub(kAlbumPivot);
            acts.push_back({2600, [&](int t) { app.open_jump(t); }});
            acts.push_back({3400, [&](int t) { app.close_overlay(t); }});
            acts.push_back({4200, [&app](int t) { app.back(t); }});
            at = knob(5600, 1) + 120;
            key(at, Ev::KnobSelect);
            at += 1600;
            acts.push_back({at, [&](int t) { app.open_jump(t); }});
            at += 1000;
        } else {
            int open = 2500 + (tok::motion_jumpScroll >> kFxBits);
            enter_hub(pivot_of("songs"));
            acts.push_back({2500, [&app, how](int t) { app.hub().jump(how == "mid" ? 19 : 1, t); }});
#ifndef FD_ALSA
            if (how == "toast") {
                acts.push_back({open - 100, [&app](int t) { app.shot_toast(t, "toast", "shown before the grid"); }});
                acts.push_back({at + num(1, 0) - 50, [&app, &broken](int) {
                                    if (!app.shot_toast_shown()) {
                                        fprintf(stderr, "funeos: shot jump: the toast was not up at the shot\n");
                                        broken = true;
                                    }
                                }});
            }
#endif
            if (how == "tap") {
                key(open, Ev::KnobCw);
                auto pt = std::make_shared<std::pair<fx, fx>>(0, 0);
                acts.push_back({open + 400, [&app, &broken, pt](int t) {
                                    ListView& l = app.hub().pane();
                                    const SectionModel* m = app.hub().model();
                                    Rect area = Hub::content_area();
                                    int row = -1, y = 0;
                                    for (int r = l.first_visible(); m && r <= l.last_visible() && row < 0; r++) {
                                        y = (l.row_px(r) + l.row_px(r + 1)) / 2;
                                        if (r != l.focus_row() && m->is_letter(r, 0) && y >= area.y0 && y < area.y1)
                                            row = r;
                                    }
                                    if (row < 0) {
                                        fprintf(stderr, "funeos: shot jump: no letter row off the focus\n");
                                        broken = true;
                                        return;
                                    }
                                    *pt = {canvas_w() / 2, fx_div(fx_int(y), ppu())};
                                    app.event({Ev::TouchDown, t, pt->first, pt->second}, t);
                                }});
                at = open + 462;
                acts.push_back({at, [&app, pt](int t) { app.event({Ev::TouchUp, t, pt->first, pt->second}, t); }});
                acts.push_back({at + num(1, 0) - 5, [&app, &broken](int) {
                                    if (app.overlay() != Over::Jump) {
                                        fprintf(stderr, "funeos: shot jump: the letter row tap opened no grid\n");
                                        broken = true;
                                    } else if (!app.jump_listed()) {
                                        fprintf(stderr, "funeos: shot jump: the grid drew no live list\n");
                                        broken = true;
                                    }
                                }});
            } else {
                acts.push_back({open, [&](int t) { app.open_jump(t); }});
            }
        }
        if (how == "end") {
            at = drag(at, 120, 250, line(120, 250, 120, 0, 10));
        } else if (how == "fling") {
            at = drag(at, 120, 200, line(120, 200, 120, 140, 3));
        } else if (how == "strip") {
            auto pt = std::make_shared<std::pair<fx, fx>>(0, 0);
            acts.push_back({at, [&app, &broken, pt](int t) {
                                const JumpGrid& g = app.jump();
                                fx half = (jump_lay().pitch - jump_lay().gap) / 2, clip = g.clip();
                                int cell = -1;
                                for (int i = 0; i < kSectionCount && cell < 0; i++) {
                                    fx x, y;
                                    g.cell_center(i, x, y);
                                    if (g.has(i) && y - half < clip && y + half > clip) {
                                        cell = i;
                                        *pt = {x, (y - half + clip) / 2};
                                    }
                                }
                                if (cell < 0) {
                                    fprintf(stderr, "funeos: shot jump: no letter in a row cut at the clip line\n");
                                    broken = true;
                                    return;
                                }
                                app.event(std_event({Ev::TouchDown, t, pt->first, pt->second}), t);
                            }});
            acts.push_back(
                {at + 50, [&app, pt](int t) { app.event(std_event({Ev::TouchUp, t, pt->first, pt->second}), t); }});
            at += 50;
            acts.push_back({at + num(1, 0) - 50, [&app, &broken](int) {
                                if (app.overlay() == Over::Jump) {
                                    fprintf(stderr, "funeos: shot jump: the tap on the cut row picked nothing\n");
                                    broken = true;
                                }
                            }});
        } else if (how == "exit") {
            for (int k = 0; k < 3; k++)
                key(at + 200 * k, Ev::KnobCcw);
            at += 400;
        } else if (how == "search") {
            acts.push_back({at, [&app, &broken](int t) {
                                for (int i = 0; i <= kSectionCount && app.jump().focus() != JumpGrid::kSearch; i++)
                                    app.event({Ev::KnobCw, t}, t);
                                if (app.jump().focus() != JumpGrid::kSearch) {
                                    fprintf(stderr, "funeos: shot jump: the knob focus did not reach search\n");
                                    broken = true;
                                }
                            }});
            at += 400;
        }
        end = at + num(1, 0);
    } else if (kind == "bd" || kind == "bdt7" || kind == "bdt8" || kind == "bdt10" || kind == "bdmid" ||
               kind == "bdnext") {
        auto late_at = std::find(f.begin(), f.end(), "late");
        int late = kind == "bdt7" && late_at != f.end() && late_at + 1 != f.end() ? atoi((late_at + 1)->c_str()) : -1;
        if (snap && late < 0)
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        if (f.size() > 3 && f[3] == "off") {
            Prefs pr = shot_prefs.get();
            pr.artist_photo = false;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        }
        if (kind == "bdt7") {
            enter_hub(kAlbumPivot);
            int sel = knob(2600, late >= 0 ? 1 : num(2, 1));
            app.shot_play_stays(true);
            key(sel + 200, Ev::KnobSelect);
            key(sel + 1200, Ev::KnobSelect);
            acts.push_back({sel + 3400, [&app](int t) { app.open_now_playing(t); }});
            if (snap && late >= 0)
                acts.push_back({sel + 3400 + late, [&art, &snap](int) {
                                    shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
                                }});
            end = sel + 3400 + num(1, 0);
        }
        int at = kind == "bdt7" ? 0 : now_playing(kAlbumPivot, num(2, 1));
        if (kind == "bd") {
            end = at + 2000 + num(1, 0);
        } else if (kind == "bdt8") {
            key(at + 3000, Ev::PlayDouble);
            end = at + 3000 + num(1, 0);
        } else if (kind == "bdt10" || kind == "bdmid") {
            int push = kind == "bdmid" ? 600 : 3000;
            acts.push_back({at + push, [&art, &player, &snap](int) {
                                std::vector<uint8_t> jpg;
                                uint32_t t = player.track();
                                if (snap && t < snap->tracks() &&
                                    read_file(env("FUNEOS_SHOT_BACKDROP2", ""), jpg, (size_t)proto::imgMaxBytes) &&
                                    !shot_push(art, snap->str(snap->track(t).artist), jpg))
                                    fprintf(stderr, "funeos: shot backdrop second push failed\n");
                            }});
            end = at + push + num(1, 0);
        } else if (kind == "bdnext") {
            uint32_t ta = kNone, tb = kNone;
            two_tracks("bdnext", ta, tb);
            acts.push_back({at + 500, [&player, ta, tb](int) {
                                if (tb != kNone)
                                    player.play({ta, tb}, 0, PlayIntent::InOrder);
                            }});
            push_second(at + 3500, tb);
            key(at + 4500, Ev::Next);
            end = at + 4500 + num(1, 0);
        }
    } else if (kind == "abl" || kind == "apk") {
        std::string how = f.size() > 2 ? f[2] : kind == "apk" ? "photo" : "sheet";
        bool apk = kind == "apk";
        bool fallback = apk && (how == "one" || how == "multi" || how == "artists");
        bool split = apk && (how == "multi" || how == "artists");
        bool nolink = !apk && (how.rfind("nolink", 0) == 0 || how == "keys");
        std::vector<uint8_t> jpg;
        read_file(env("FUNEOS_SHOT_BACKDROP", ""), jpg, (size_t)proto::imgMaxBytes);
        if (snap && !fallback)
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        uint64_t bits = 1ull << proto::feature::artBlock;
        if (apk && how == "pickonly")
            bits = 1ull << proto::feature::artPick;
        else if (apk && how != "photoold")
            bits |= 1ull << proto::feature::artPick;
        LinkHello lh;
        lh.board = board::kName;
        lh.version = FUNEOS_VERSION;
        lh.backdrop_w = (uint16_t)board::kBackdropW;
        lh.backdrop_h = (uint16_t)board::kBackdropH;
        lh.features = link_features(true, false);
        link = std::make_unique<LinkServer>(app, lh, [&link_t] { return LinkTime{link_t, link_t}; });
        app.set_link(link.get());
        if (!nolink && socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, phone.fd) == 0) {
            link->open(phone.fd[0], kLinkDevDevice, false, 0);
            namespace h = proto::tag::HELLO;
            LinkWriter w;
            w.u32(h::magic, (uint32_t)proto::magic)
                .u16(h::major, (uint16_t)proto::major)
                .u16(h::minor, (uint16_t)proto::minor)
                .u64(h::features, bits);
            phone.send(proto::msg::HELLO, proto::flagWant, 1, w);
            link->poll(0);
            phone.drain();
        }
        bool one = !apk && how == "one";
        const char* credit = one ? "" : "Jane Doe";
        int at;
        if (how == "bt") {
            app.force_bt_scope(true);
            if (!shot_push(art, "FW7", jpg, true, "Wikimedia Commons", credit))
                fprintf(stderr, "funeos: shot backdrop push for FW7 failed\n");
            at = now_playing(kAlbumPivot, 1) + 1000;
            acts.push_back({at, [&app](int t) { shot_model(app, {"active"}, t); }});
            at += 600;
        } else {
            bool longname = how == "long" || how == "nolinklong" || how == "nolinklongok";
            acts.push_back({500, [&player, &snap, longname, split](int) {
                                for (uint32_t i = 0; snap && i < snap->tracks(); i++) {
                                    const LibTrack& tr = snap->track(i);
                                    const char* artist = snap->str(tr.artist);
                                    size_t n = strlen(artist);
                                    bool plain = n > 0 && n <= 20 && !*snap->str(tr.mbid) && !strchr(artist, ',');
                                    if (split ? !strcmp(artist, "Gemma, Hal") : longname ? n > 40 : plain) {
                                        player.play({i}, 0, PlayIntent::InOrder);
                                        return;
                                    }
                                }
                            }});
            acts.push_back({1200, [&app](int t) { app.open_now_playing(t); }});
            at = 1200;
        }
        if (how != "bt" && !fallback)
            acts.push_back({at + 2200, [&art, jpg, one, credit](int) {
                                ArtistEntry e = art.backdrop_entry();
                                if (e.name.empty() || !shot_push(art, e.name, jpg, !one, "Wikimedia Commons", credit))
                                    fprintf(stderr, "funeos: shot backdrop meta push failed\n");
                            }});
        if (how == "keys") {
            key(at + 2400, Ev::PlayHold);
            acts.push_back({at + 2900, [&app, &broken](int t) {
                                const std::vector<std::string>& v = app.sheet_verbs();
                                bool rows = true;
                                for (const char* row : {"block photo", "wrong artist"})
                                    if (std::find(v.begin(), v.end(), row) == v.end()) {
                                        fprintf(stderr, "funeos: abl keys: no %s row in the key sheet\n", row);
                                        rows = false;
                                    }
                                if (!rows) {
                                    broken = true;
                                    return;
                                }
                                for (size_t i = 0; i < v.size() && v[i] != "wrong artist"; i++)
                                    app.event({Ev::KnobCw, t}, t);
                            }});
        } else {
            std_ev(at + 2400, Ev::TouchDown, fx_int(160), fx_int(150));
            std_ev(at + 2900, Ev::TouchUp, fx_int(160), fx_int(150));
        }
        end = at + 2900 + num(1, 500);
        bool sheet = how == "sheet" || how == "one" || how == "long" || how == "bt" || how == "photo" ||
                     how == "photoold" || how == "pickonly" || how == "multi" || how == "nolink" ||
                     how == "nolinklong" || how == "keys";
        if (how == "nolinkstale")
            acts.push_back({at + 3100, [&art, &broken, jpg, credit](int) {
                                ArtistEntry e = art.backdrop_entry();
                                std::vector<uint8_t> moved = jpg;
                                moved.push_back(0);
                                if (e.name.empty() ||
                                    !shot_push(art, e.name, moved, true, "Wikimedia Commons", credit)) {
                                    fprintf(stderr, "funeos: abl nolinkstale: the changed photo push failed\n");
                                    broken = true;
                                }
                            }});
        if (how == "nolinkfull")
            acts.push_back({at + 3100, [&dirs, &broken](int) {
                                std::string tmp = dirs.art + "/phoneblock.bin.tmp";
                                if (access("/dev/full", W_OK) != 0 || symlink("/dev/full", tmp.c_str()) != 0) {
                                    fprintf(stderr, "funeos: abl nolinkfull: no full device at %s\n", tmp.c_str());
                                    broken = true;
                                }
                            }});
        if (how == "nolinkfull")
            acts.push_back({at + 3650, [&app, &broken](int) {
                                if (app.toast_text().rfind("card full / ", 0) != 0) {
                                    fprintf(stderr, "funeos: abl nolinkfull: the toast reads %s\n",
                                            app.toast_text().c_str());
                                    broken = true;
                                }
                            }});
        if (how == "artists" || how == "nolinkok" || how == "nolinkstale" || how == "nolinkfull" ||
            how == "nolinklongok") {
            key(at + 3400, Ev::KnobSelect);
            end = at + 3400 + num(1, 500);
        } else if (!sheet) {
            if (how == "wrong" || apk)
                key(at + 3300, Ev::KnobCw);
            if (apk)
                key(at + 3350, Ev::KnobCw);
            key(at + 3400, Ev::KnobSelect);
            acts.push_back({at + 3450, [&link, &phone](int t) {
                                link->poll(t);
                                phone.drain();
                            }});
            int code = how == "stale" ? proto::err::staleRev : how == "notfound" ? proto::err::notFound
                       : how == "refused" ? proto::err::refused : how == "busy" ? proto::err::busy : 0;
            const char* text = apk ? "open the phone app" : "x";
            int shown = how == "posted" ? 0 : 1;
            int reply = at + 3500;
            if (how == "asking") {
                std_ev(at + 4000, Ev::TouchDown, fx_int(160), fx_int(150));
                std_ev(at + 4500, Ev::TouchUp, fx_int(160), fx_int(150));
                reply = at + 5000;
            }
            if (how == "timeout") {
                reply += (int)proto::requestTimeoutMs;
                acts.push_back({reply, [&link](int t) { link->poll(t); }});
            } else if (how == "closed") {
                acts.push_back({reply, [&link, &phone](int t) {
                                    close(phone.fd[1]);
                                    phone.fd[1] = -1;
                                    link->poll(t);
                                }});
            } else {
                acts.push_back({reply, [&link, &phone, code, text, shown](int t) {
                                    LinkWriter w;
                                    if (code)
                                        w.u8(proto::tag::error::code, (uint8_t)code).str(proto::tag::error::text, text);
                                    else if (phone.ask_type == proto::msg::ART_PICK)
                                        w.flag(proto::tag::ART_PICK_reply::shown, shown != 0);
                                    if (phone.ask >= 0)
                                        phone.send(phone.ask_type,
                                                   code ? proto::flagReply | proto::flagError : proto::flagReply,
                                                   (uint16_t)phone.ask, w);
                                    link->poll(t);
                                }});
            }
            end = reply + num(1, 500);
        }
    } else if (kind == "np" || kind == "t8" || kind == "t9") {
        bool named = f.size() > 2 && !f[2].empty() && f[2][0] == '@';
        int at = named ? detail(kAlbumPivot, f[2]) + 1000 : now_playing(kAlbumPivot, num(2, 1));
        if (named) {
            key(at, Ev::KnobSelect);
            at += 200;
        }
        if (kind == "np") {
            if (std::find(f.begin() + std::min<size_t>(3, f.size()), f.end(), "ring1") != f.end()) {
                for (Ev k : {Ev::TouchDown, Ev::TouchUp})
                    acts.push_back({k == Ev::TouchDown ? at + 500 : at + 550, [&app, k](int t) {
                                        fx x, y;
                                        app.now_playing().ring_center(1, x, y);
                                        app.event(std_event({k, t, x, y}), t);
                                    }});
                at += 550;
            }
            if (line_out) {
                acts.push_back({at + 1000, [&player](int) {
                                    player.pause();
                                    player.shot_line_ask();
                                }});
                at += 1000;
            }
            end = at + num(1, 1000);
        } else {
            std::string opt = kind == "t8" && f.size() > 3 ? f[3] : "";
            auto ring_log = [&](int when, const char* what) {
                acts.push_back({when, [&app, what](int t) {
                                    fx a = app.now_playing().test_idle_alpha(t);
                                    fprintf(stderr, "funeos: t8: %s ring alpha %d per mille at %d ms\n", what,
                                            (int)((int64_t)a * 1000 / kOne), t);
                                }});
            };
            if (opt == "pause") {
                key(at + 1000, Ev::Play);
                at += 1000;
            } else if (opt == "next" || opt == "nextfade" || opt == "nextlive") {
                uint32_t ta = kNone, tb = kNone;
                if (!two_tracks("t8", ta, tb))
                    broken = true;
                std::vector<uint8_t> first, second;
                if (!read_file(env("FUNEOS_SHOT_BACKDROP", ""), first, (size_t)proto::imgMaxBytes) ||
                    !read_file(env("FUNEOS_SHOT_BACKDROP2", ""), second, (size_t)proto::imgMaxBytes) ||
                    first == second) {
                    fprintf(stderr, "funeos: shot t8 %s needs two different readable backdrop files\n", opt.c_str());
                    broken = true;
                }
                if (snap)
                    shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
                acts.push_back({at + 500, [&player, ta, tb](int) {
                                    if (tb != kNone)
                                        player.play({ta, tb}, 0, PlayIntent::InOrder);
                                }});
                bool live = opt == "nextlive";
                push_second(at + (live ? 1500 : 3500), tb);
                int next = at + (live ? 2000 : 4500);
                int gap = opt == "nextfade" ? 1000 : (int)(tok::motion_backdropFade >> kFxBits) + 100;
                key(next, Ev::Next);
                if (live)
                    ring_log(next + gap - 1, "nextlive");
                at = next + gap - 1000;
            } else if (opt == "touchback") {
                int down = at + (int)((tok::motion_idle + tok::motion_idleFade) >> kFxBits) + 1000;
                ring_log(down - 1, "touchback down");
                std_ev(down, Ev::TouchDown, fx_int(10), fx_int(10));
                ring_log(down + 199, "touchback");
                ring_log(down + 350, "touchback leave");
                std_ev(down + 200, Ev::TouchUp, fx_int(10), fx_int(10));
                at = down + 200 - 1000;
            } else if (opt == "queue") {
                int back = 1500, up = at + 1250;
                up += (kStep - (up + back) % kStep) % kStep;
                acts.push_back({at, [&app, back](int) { app.shot_np_return_after(back); }});
                std_tap(up - 50, fx_int(120), tok::npTitleY);
                acts.push_back({up + 400, [&app](int t) {
                                    fprintf(stderr, "funeos: t8: queue %s at %d ms\n",
                                            app.top() == PageId::Queue ? "open" : "not open", t);
                                }});
                at = up + back;
                acts.push_back({at + 300, [&app](int t) {
                                    fprintf(stderr, "funeos: t8: queue %s at %d ms\n",
                                            app.phase() == Phase::NpEnter || app.phase() == Phase::Np ? "popped"
                                                                                                      : "still open",
                                            t);
                                }});
                acts.push_back({at + 500, [&app](int) { app.shot_np_return_after(kNpReturnMs); }});
            }
            if (opt != "touchback")
                key(at + 1000, kind == "t8" ? Ev::PlayDouble : Ev::Next);
#ifndef FD_ALSA
            if (kind == "t9" && f.size() > 3 && f[3] == "lynext")
                acts.push_back({at + 1450, [&app](int) { app.shot_lyrics(scene_lyric("lylatin"), false); }});
#endif
            end = at + 1000 + num(1, 0);
            if (kind == "t9") {
                auto was = std::make_shared<uint32_t>(kNone);
                acts.push_back({at + 999, [&player, was](int) { *was = player.track(); }});
                acts.push_back({at + 1001, [&player, &broken, was](int) {
                                    if (player.track() == *was) {
                                        fprintf(stderr, "funeos: t9: next changed no track\n");
                                        broken = true;
                                    }
                                }});
            }
        }
    } else if (kind == "t8home") {
        if (snap && snap->albums())
            acts.push_back({900, [&player, snap](int) {
                                player.play({snap->album_track(snap->album(0).first)}, 0, PlayIntent::InOrder);
                                player.pause();
                            }});
        acts.push_back({1000, [&app](int t) { app.open_now_playing(t); }});
        acts.push_back({3000, [&app](int t) { app.close_now_playing(t); }});
        end = 3000 + num(1, 0);
    } else if (kind == "t8artist") {
        enter_hub(kArtistPivot);
        int at = knob(2600, 1) + 200;
        key(at, Ev::KnobSelect);
        if (snap && snap->albums())
            acts.push_back({at + 1100, [&player, snap](int) {
                                player.play({snap->album_track(snap->album(0).first)}, 0, PlayIntent::InOrder);
                                player.pause();
                            }});
        acts.push_back({at + 1200, [&app](int t) { app.open_now_playing(t); }});
        acts.push_back({at + 3200, [&app](int t) { app.close_now_playing(t); }});
        end = at + 3200 + num(1, 0);
    } else if (kind == "fav") {
        int at = now_playing(kAlbumPivot, 1) + 1000;
        std::string how = f.size() > 2 ? f[2] : "";
        if (how == "card")
            acts.push_back({at - 10, [&favs](int) { favs.reload(); }});
        if (how == "ro")
            app.set_root_access([](const char*, int) {
                errno = EROFS;
                return -1;
            });
        std_tap(at, np_lay().ring_x[2], np_lay().slot_y[2]);
        if (how == "unread") {
            acts.push_back({at + 3980, [&player, &favs, &broken](int) {
                                if (!favs.has(player.track())) {
                                    fprintf(stderr, "funeos: shot fav: the heart is not lit before the failed read\n");
                                    broken = true;
                                }
                            }});
            acts.push_back({at + 3990, [&favs, &broken, &dirs, shot_pad](int) {
                                if (!shot_pad(dirs.root + "/" + kFavoritesFile, kListReadMax + 1)) {
                                    fprintf(stderr, "funeos: shot fav: favorites not padded\n");
                                    broken = true;
                                }
                                favs.reload();
                                favs.loaded(-EFBIG, {}, 0);
                            }});
        }
        for (int more = how == "off" ? 2 : how == "unread" || how == "broken" ? 1 : 0; more > 0; more--) {
            at += 4000;
            std_tap(at, np_lay().ring_x[2], np_lay().slot_y[2]);
        }
        end = at + num(1, 500);
        if (how == "broken")
            acts.push_back({end - 50, [toast_check](int) { toast_check("disliked"); }});
        if (how == "off")
            acts.push_back({end - 50, [toast_check](int) { toast_check("dislike removed"); }});
        if (how == "full")
            acts.push_back({end - 50, [toast_check](int) { toast_check(kFavsFull); }});
        if (how == "unread")
            acts.push_back({end - 50, [toast_check, &broken, &favs, &player](int) {
                                if (!favs.unreadable() || favs.has(player.track())) {
                                    fprintf(stderr, "funeos: shot fav: favorites read or the heart still lit\n");
                                    broken = true;
                                }
                                toast_check(kFavsUnreadable);
                            }});
    } else if (kind == "bookkeys") {
        std::string which = f.size() > 2 ? f[2] : "";
        const char* title = which == "slow" ? "Slow" : which == "long" ? kShotLongBook : "Tale";
        std::vector<uint32_t> chapters;
        uint32_t book = shot_book(snap.get(), title, chapters);
        if (book == kNone) {
            fprintf(stderr, "funeos: shot bookkeys: no book %s in the library\n", title);
            return 1;
        }
        std::string origin = book_origin(album_key(*snap, book));
        acts.push_back({900, [&player, chapters, origin](int) {
                            player.play(chapters, 0, PlayIntent::InOrder, origin);
                            player.seek_ms(12000);
                        }});
        acts.push_back({1000, [&app](int t) { app.open_now_playing(t); }});
        if (which == "rings") {
            end = 2600 + num(1, 500);
        } else {
            key(2600, Ev::PlayHold);
            end = 3800 + num(1, 500);
        }
        if (std::find(f.begin() + std::min<size_t>(f.size(), 2), f.end(), "speed") != f.end()) {
            acts.push_back({3400, [&app](int t) {
                                const std::vector<std::string>& v = app.sheet_verbs();
                                if (!v.empty() && v[0].rfind("speed ", 0) == 0)
                                    app.event({Ev::KnobSelect, t}, t);
                            }});
            acts.push_back({4400, [&app, &broken, unread](int t) {
                                const std::vector<std::string>& v = app.sheet_verbs();
                                if (app.overlay() != Over::Sheet || std::find(v.begin(), v.end(), "0.75") == v.end()) {
                                    fprintf(stderr, "funeos: shot bookkeys: the speed sheet did not open\n");
                                    broken = true;
                                    return;
                                }
                                if (!unread())
                                    return;
                                app.event({Ev::KnobCw, t}, t);
                                app.event({Ev::KnobSelect, t}, t);
                            }});
            end = 4400 + num(1, 1000);
            acts.push_back({end - 50, [toast_check](int) { toast_check("speed not changed"); }});
        }
    } else if (kind == "bookpage") {
        bool kana_tags = book_kana && f.size() > 3 && f[3] == "tag";
        const char* title = f.size() > 2 && f[2] == "long" ? kShotLongBook
                          : many                           ? "Many"
                          : book_names                     ? "Names"
                          : kana_tags                      ? "Kana Tags"
                          : book_kana                      ? "Kana"
                                                           : "Tale";
        std::vector<uint32_t> chapters;
        uint32_t book = shot_book(snap.get(), title, chapters);
        if (book == kNone) {
            fprintf(stderr, "funeos: shot bookpage: no book %s in the library\n", title);
            return 1;
        }
        auto flag = [&](const char* x) { return f.size() > 2 && std::find(f.begin() + 2, f.end(), x) != f.end(); };
        bool other = flag("other");
        uint32_t music = kNone;
        for (uint32_t a = 0; other && music == kNone && a < snap->albums(); a++)
            if (!snap->book_album(a))
                music = snap->album_track(snap->album(a).first);
        if (other && music == kNone) {
            fprintf(stderr, "funeos: shot bookpage: no music album in the library\n");
            return 1;
        }
        std::string origin = book_origin(album_key(*snap, book));
        acts.push_back({900, [&player, chapters, origin](int) {
                            player.play(chapters, 0, PlayIntent::InOrder, origin);
                            player.seek_ms(12000);
                            player.set_book_speed(player.book_speed());
                            player.pause();
                        }});
        if (other)
            acts.push_back({950, [&player, music](int) {
                                player.seek_ms(12000);
                                player.play({music}, 0, PlayIntent::InOrder);
                                player.pause();
                            }});
        int at = knob(1000, 1) + 120;
        key(at, Ev::KnobSelect);
        at += 1600;
        acts.push_back({at, [&app, &broken, focus_tile, book](int t) {
                            Hub& h = app.books_hub();
                            const SectionModel* m = h.model();
                            for (int r = 0; m && r < m->count(); r++)
                                for (int c = 0; c < m->cells(r); c++) {
                                    Kind k;
                                    uint32_t i;
                                    if (m->item(r, c, k, i) && k == Kind::Album && i == book) {
                                        focus_tile(h, r, c, t);
                                        return;
                                    }
                                }
                            fprintf(stderr, "funeos: shot bookpage: the books hub shows no tile of book %u\n", book);
                            broken = true;
                        }});
        bool book_del = flag("delbook");
        if (book_del) {
            acts.push_back({at + 200, [&app](int t) { app.open_sheet(t); }});
            acts.push_back({at + 800, pick_delete});
        } else {
            key(at + 200, Ev::KnobSelect);
        }
        bool sheet_del = flag("delsheet"), file_del = flag("delfile"), file_ask = file_del && flag("ask");
        bool sheet = flag("sheet"), file_turns = file_ask && flag("turns"), file_up = file_ask && flag("turnup");
        bool rows = flag("rows") || flag("last") || sheet_del || file_del || sheet;
        int row = flag("last") ? (int)chapters.size() - 1 : 1;
        if (book_names) {
            const char* ch = flag("he") ? "1" : flag("cjk") ? "3" : flag("ar") ? "4" : "2";
            std::string file = std::string("Audiobooks/Names/0") + ch + " ";
            PathRec pr;
            row = -1;
            for (size_t i = 0; i < chapters.size() && row < 0; i++)
                if (snap->path(chapters[i], pr) && pr.path.compare(0, file.size(), file) == 0)
                    row = (int)i;
            if (row < 0) {
                fprintf(stderr, "funeos: shot bookpage: the book Names has no chapter %s\n", file.c_str());
                return 1;
            }
        }
        int to = rows ? knob(at + 1300, row + 2) : book_del ? at + 800 : at + 200;
        end = to + num(1, 2500);
        if (sheet_del || file_del) {
            if (sheet_del)
                acts.push_back({to + 300, [unread](int) { unread(); }});
            acts.push_back({to + 400, [&app](int t) { app.open_sheet(t); }});
            acts.push_back({to + 1000, pick_delete});
            if (file_del && !file_ask)
                acts.push_back({to + 1800, accept_delete});
            end = (file_del && !file_ask ? to + 1800 : to + 1000) + num(1, 1000);
            if (!file_ask)
                acts.push_back({end - 50, [toast_check](int) { toast_check("file not deleted"); }});
        }
        if (sheet) {
            acts.push_back({to + 400, [&app](int t) { app.open_sheet(t); }});
            end = to + 400 + num(1, 1000);
        }
        if (file_turns || file_up)
            acts.push_back({to + 1800, [&app, &broken](int t) {
                                int fi = app.menu().focus();
                                if (app.overlay() != Over::Dialog || !app.menu().row_rect(fi).empty())
                                    return;
                                app.event({Ev::KnobCcw, t}, t);
                                if (app.overlay() != Over::Dialog || app.menu().focus() != fi) {
                                    fprintf(stderr, "funeos: shot: the turn that reveals the focus moved it\n");
                                    broken = true;
                                }
                            }});
        if (file_up) {
            acts.push_back({to + 1920, [&app, &broken](int t) {
                                const std::vector<std::string>& d = app.dialog_items();
                                bool seen = app.overlay() == Over::Dialog;
                                for (size_t i = 0; seen && i < d.size(); i++)
                                    if (d[i] == kYes || d[i] == kNo)
                                        seen = !app.menu().row_rect((int)i).empty();
                                app.event({Ev::KnobCcw, t}, t);
                                int fi = app.menu().focus();
                                if (!seen || fi < 0 || fi >= (int)d.size() || d[(size_t)fi] != kYes) {
                                    fprintf(stderr, "funeos: shot: the turn up %s\n",
                                            seen ? "left the focus off yes" : "came with yes or no out of view");
                                    broken = true;
                                }
                            }});
            end = to + 1920 + num(1, 1000);
        }
        if (file_turns) {
            const Ev turn[] = {Ev::KnobCcw, Ev::KnobCw, Ev::KnobCcw};
            const char* want[] = {kYes, kNo, kYes};
            for (int i = 0; i < 3; i++)
                acts.push_back({to + 1920 + i * 120, [&app, &broken, k = turn[i], w = want[i]](int t) {
                                    app.event({k, t}, t);
                                    const std::vector<std::string>& d = app.dialog_items();
                                    int fi = app.menu().focus();
                                    if (app.overlay() != Over::Dialog || fi < 0 || fi >= (int)d.size() ||
                                        d[(size_t)fi] != w) {
                                        fprintf(stderr, "funeos: shot: the delete confirm has no focused %s\n", w);
                                        broken = true;
                                    }
                                }});
            acts.push_back({to + 2280, [&app](int t) { app.event({Ev::KnobCcw, t}, t); }});
            end = to + 2280 + num(1, 1000);
        }
        std::string left = chapters.empty() ? "" : "-" + format_time((int64_t)snap->track(chapters[0]).dur_ms - 12000);
        acts.push_back({end - 100, [&app, &broken, book, rows, row, other, left, book_del, file_ask, sheet](int) {
                            ListView& l = app.album_page().pane();
                            Row spot;
                            if (rows && l.model() && l.model()->count() > 0)
                                l.model()->fill(0, spot);
                            if (book_del && !app.delete_album_open()) {
                                fprintf(stderr, "funeos: shot bookpage: the delete book confirm did not open\n");
                                broken = true;
                            } else if (file_ask && !app.delete_song_open()) {
                                fprintf(stderr, "funeos: shot bookpage: the delete file confirm did not open\n");
                                broken = true;
                            } else if (sheet && app.overlay() != Over::Sheet) {
                                fprintf(stderr, "funeos: shot bookpage: the chapter sheet did not open\n");
                                broken = true;
                            } else if (!book_del && (app.top() != PageId::Album || app.album_page().album() != book)) {
                                fprintf(stderr, "funeos: shot bookpage: the book page did not open\n");
                                broken = true;
                            } else if (rows && l.focus_row() != row) {
                                fprintf(stderr, "funeos: shot bookpage: the knob focus is on row %d, not %d\n",
                                        l.focus_row(), row);
                                broken = true;
                            } else if (rows && spot.trailing != left) {
                                fprintf(stderr, "funeos: shot bookpage: the spot row reads '%s', not '%s'\n",
                                        spot.trailing.c_str(), left.c_str());
                                broken = true;
                            } else if (rows && other && spot.accent) {
                                fprintf(stderr, "funeos: shot bookpage: the spot row is lit while music plays\n");
                                broken = true;
                            }
                        }});
    } else if (kind == "bookhist") {
        std::vector<uint32_t> chapters;
        uint32_t book = shot_book(snap.get(), "Tale", chapters);
        if (book == kNone || chapters.size() < 2) {
            fprintf(stderr, "funeos: shot bookhist: no book Tale in the library\n");
            return 1;
        }
        bool sheet = f.size() > 2 && f[2] == "sheet";
        auto flag = [&](const char* x) { return sheet && std::find(f.begin() + 3, f.end(), x) != f.end(); };
        bool qpoff = flag("qpoff"), to_end = flag("end"), pin_it = flag("pin");
        if (qpoff) {
            Prefs pr = shot_prefs.get();
            pr.quickplay = false;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        }
        for (uint32_t a = 0, n = 0; a < snap->albums() && n < 4; a++)
            if (!snap->book_album(a)) {
                marks.played(snap->track(snap->album_track(snap->album(a).first)).id);
                n++;
            }
        marks.played(snap->track(chapters[1]).id);
        app.shot_play_stays(true);
        int at = knob(1000, 4) + 120;
        key(at, Ev::KnobSelect);
        at += 1800;
        key(at, Ev::KnobSelect);
        at += 1000;
        acts.push_back({at - 10, [&app, &player, &broken](int) {
                            if (app.top() != PageId::History || !player.book()) {
                                fprintf(stderr, "funeos: shot bookhist: the History book row did not play\n");
                                broken = true;
                            }
                        }});
        int so = pin_it ? at + 4500 : at;
        if (sheet) {
            acts.push_back({so, [&](int t) { app.open_sheet(t); }});
            acts.push_back({so + 50, [&app, &broken, qpoff](int) {
                                const std::vector<std::string>& v = app.sheet_verbs();
                                auto has = [&v](const char* x) { return std::find(v.begin(), v.end(), x) != v.end(); };
                                bool pin = has("pin to quickplay") || has("unpin from quickplay");
                                if (!has("open book")) {
                                    fprintf(stderr, "funeos: shot bookhist: the sheet is no book row's sheet\n");
                                    broken = true;
                                } else if (pin == qpoff) {
                                    fprintf(stderr, "funeos: shot bookhist: the sheet %s a pin item\n",
                                            pin ? "lists" : "lacks");
                                    broken = true;
                                }
                            }});
        }
        end = to_end ? knob(at + 600, 8) + num(1, 500) : at + num(1, 500);
        if (to_end)
            acts.push_back({end - 100, [&app, &broken, qpoff](int) {
                                const std::vector<std::string>& v = app.sheet_verbs();
                                int n = (int)v.size(), fi = app.menu().focus();
                                bool pin = fi > 0 && fi < n &&
                                           (v[(size_t)fi - 1] == "pin to quickplay" ||
                                            v[(size_t)fi - 1] == "unpin from quickplay");
                                if (fi != n - 1 || pin == qpoff) {
                                    fprintf(stderr, "funeos: shot bookhist: the sheet end is item %d of %d, pin %d\n",
                                            fi + 1, n, (int)pin);
                                    broken = true;
                                }
                            }});
        if (pin_it) {
            int k = knob(so + 600, 5);
            acts.push_back({k + 50, [&app, &broken](int) {
                                const std::vector<std::string>& v = app.sheet_verbs();
                                int fi = app.menu().focus();
                                if (fi < 0 || fi >= (int)v.size() || v[(size_t)fi] != "pin to quickplay") {
                                    fprintf(stderr, "funeos: shot bookhist: the knob is not on pin to quickplay\n");
                                    broken = true;
                                }
                            }});
            key(k + 100, Ev::KnobSelect);
            end = k + 100 + num(1, 500);
            acts.push_back({end - 50, [&marks, &broken, snap, book](int) {
                                if (!marks.pinned(Kind::Album, album_key(*snap, book))) {
                                    fprintf(stderr, "funeos: shot bookhist: the book is not pinned\n");
                                    broken = true;
                                }
                            }});
        }
    } else if (kind == "queue" || kind == "queuex" || kind == "queuesheet") {
        int at = now_playing(kAlbumPivot, 2) + 1000;
        std_tap(at, np_lay().text_x + fx_int(46), np_lay().title_y + fx_int(2));
        end = at + 50 + num(1, 1000);
        if (kind == "queue" && f.size() > 2 && f[2] == "empty") {
            acts.push_back({at + 1000, [&player](int) { player.clear(); }});
            end = at + 1000 + num(1, 1000);
        } else if (kind == "queue" && f.size() > 2 && f[2] == "gone") {
            acts.push_back({at + 1000, [&app](int) { app.set_library(Snapshot::empty()); }});
            end = at + 1000 + num(1, 1000);
            if (f.size() > 3 && f[3] == "tap") {
                key(at + 1600, Ev::KnobCw);
                key(at + 1800, Ev::KnobSelect);
                end = at + 1800 + num(1, 1000);
            }
        } else if (kind == "queue" && f.size() > 2 && (f[2] == "head" || f[2] == "count")) {
            std_ev(at + 1000, Ev::TouchDown, fx_int(40), f[2] == "head" ? fx_int(30) : tok::page_countBaseline - fx_int(4));
            std_ev(at + 1900, Ev::TouchUp, fx_int(40), fx_int(30));
            acts.push_back({at + 1950, [&app, &broken](int) {
                                if (app.overlay() != Over::Sheet || app.sheet_verbs().empty() ||
                                    app.sheet_verbs().back() != "clear now playing") {
                                    fprintf(stderr, "funeos: shot queue: a hold on the header opened no sheet\n");
                                    broken = true;
                                }
                            }});
            end = at + 1950 + num(1, 500);
        } else if (kind == "queue" && f.size() > 2 && f[2] == "headclear") {
            for (int k : {1000, 5000}) {
                std_ev(at + k, Ev::TouchDown, fx_int(40), fx_int(30));
                std_ev(at + k + 900, Ev::TouchUp, fx_int(40), fx_int(30));
            }
            key(at + 2200, Ev::KnobCw);
            key(at + 2300, Ev::KnobSelect);
            key(at + 3000, Ev::KnobCcw);
            key(at + 3200, Ev::KnobSelect);
            acts.push_back({at + 5850, [&app, &player, &broken](int) {
                                if (player.slots() || app.overlay() != Over::None || app.top() != PageId::Queue) {
                                    fprintf(stderr, "funeos: shot queue: not an empty queue page with no sheet\n");
                                    broken = true;
                                }
                            }});
            end = at + 5850;
        } else if (kind == "queue" && f.size() > 2 && f[2].rfind("move", 0) == 0) {
            const std::string how = f[2];
            acts.push_back({at + 1000, [&player](int) {
                                player.play({0, 1, 2, 3, 4, 5, 6, 7}, 3, PlayIntent::InOrder);
                            }});
            acts.push_back({at + 1500, [&app](int t) { app.queue_page().pane().set_focus(6, 0, t, false); }});
            end = at + 1500 + num(1, 500);
            if (how == "moveask" || how == "moverefused" || how == "moved") {
                acts.push_back({at + 2000, [&app](int t) { app.open_sheet(t); }});
                acts.push_back({at + 2600, [pick_verb](int t) { pick_verb("move to", t); }});
                int k = at + 3400;
                if (how != "moveask") {
                    k = flick(k, Keyboard::Delete, KbDir::Tap, true);
                    k = flick(k, how == "moved" ? 2 : 9, KbDir::Tap, true);
                    k = flick(k, Keyboard::Done, KbDir::Tap, true) + (how == "moved" ? 600 : 200);
                }
                end = k + num(1, 500);
                bool moved = how == "moved";
                acts.push_back({end - 50, [&app, &player, &broken, moved](int) {
                                    bool open = app.overlay() == Over::Keyboard;
                                    if (moved ? open || player.track_at(1) != 6 || player.slot() != 4 ||
                                                    app.queue_page().pane().focus_row() != 1
                                              : !open || player.track_at(6) != 6) {
                                        fprintf(stderr, "funeos: shot queue: keyboard %d, song %u in row 2, row %u plays\n",
                                                (int)open, player.track_at(1), player.slot() + 1);
                                        broken = true;
                                    }
                                }});
            }
        } else if (kind == "queue" && f.size() > 2 && (f[2] == "removed" || f[2] == "removelast")) {
            bool last = f[2] == "removelast";
            if (last)
                acts.push_back({at + 1000, [&player](int) { player.play({0, 1, 2}, 2, PlayIntent::InOrder); }});
            else
                key(at + 1500, Ev::KnobCw);
            acts.push_back({at + 2000, [&app, last](int t) {
                                if (last)
                                    app.queue_page().pane().set_focus(2, 0, t, false);
                                app.open_sheet(t);
                            }});
            auto had = std::make_shared<uint32_t>(0);
            acts.push_back({at + 2600, [&app, &player, &broken, had](int t) {
                                const std::vector<std::string>& v = app.sheet_verbs();
                                size_t n = (size_t)(std::find(v.begin(), v.end(), "remove") - v.begin());
                                *had = player.slots();
                                if (n == 0 || n >= v.size()) {
                                    fprintf(stderr, "funeos: shot queue: remove is missing or leads the sheet\n");
                                    broken = true;
                                    return;
                                }
                                for (size_t i = 0; i < n; i++)
                                    app.event({Ev::KnobCw, t}, t);
                            }});
            key(at + 3000, Ev::KnobSelect);
            end = at + 3000 + num(1, 500);
            acts.push_back({end - 50, [&app, &player, &broken, had, last](int) {
                                if (player.slots() + 1 != *had || !app.shot_toast_shown() ||
                                    (last && (player.playing() || player.slot() != 1))) {
                                    fprintf(stderr, "funeos: shot queue: %u of %u songs left, song %u, playing %d\n",
                                            player.slots(), *had, player.slot(), (int)player.playing());
                                    broken = true;
                                }
                            }});
        } else if (kind == "queuex") {
            std_tap(at + 1200, fx_int(40), fx_int(30));
            end = at + 1250 + num(1, 0);
        } else {
            int k = move(at + 1000, 2, [&app]() -> ListView& { return app.queue_page().pane(); },
                         [&app] { app.queue_page().invalidate(); });
            if (kind == "queuesheet") {
                acts.push_back({k + 200, [&](int t) { app.open_sheet(t); }});
                end = k + 200 + num(1, 0);
            }
        }
    } else if (nocard) {
        app.set_sys(&shot_sys);
        bool* state = kind == "nocard"        ? &shot_sys.out
                      : kind == "cardejected" ? &shot_sys.ejected
                                              : &shot_sys.unread;
        bool t5 = f.size() > 3 && f[3] == "t5";
        if (t5 && (target == "qp" || target == "plpage" || target == "queue")) {
            fprintf(stderr, "funeos: %s:MS:%s takes no t5, only a hub pivot or history does\n", kind.c_str(),
                    target.c_str());
            return 2;
        }
        if (target == "queue") {
            int at = now_playing(kAlbumPivot, 2) + 1000;
            std_tap(at, np_lay().text_x + fx_int(46), np_lay().title_y + fx_int(2));
            acts.push_back({at + 1000, [&app, &player, state](int) {
                                *state = true;
                                player.clear();
                                app.set_library(Snapshot::empty());
                            }});
            end = at + 1000 + num(1, 500);
        } else {
            *state = true;
            if (target == "qp") {
                std_tap(1000, peek_x, peek_y);
                end = 1050 + num(1, 1000);
            } else if (target == "plpage" || target == "history") {
                int at = knob(1000, home_at(target == "history" ? "history" : "playlists")) + 120;
                key(at, Ev::KnobSelect);
                if (t5 && target == "history")
                    acts.push_back({at + 1800, [&app](int t) { app.history_page().switch_pivot(1, t); }});
                end = at + 1800 + num(1, 500);
            } else {
                int pivot = pivot_of(target);
                pivot = pivot < 0 ? kArtistPivot : pivot;
                enter_hub(pivot);
                if (t5) {
                    int to = f.size() > 4 ? pivot_of(f[4]) : -1;
                    to = to < 0 ? (pivot == kArtistPivot ? kAlbumPivot : kArtistPivot) : to;
                    acts.push_back({2800, [&app, to](int t) { app.hub().switch_pivot(to, t); }});
                    end = 2800 + num(1, 0);
                } else {
                    end = 2600 + num(1, 500);
                }
            }
        }
    } else if (kind == "scan") {
        int pivot = f.size() > 2 ? pivot_of(f[2]) : kArtistPivot;
        enter_hub(pivot < 0 ? kArtistPivot : pivot);
        int n = num(1, 0);
        acts.push_back({0, [&app, n](int) { app.set_scan(true, n); }});
        end = 3000;
    } else if (kind == "t5" || kind == "t5artist") {
        int to = f.size() > 2 ? pivot_of(f[2]) : kArtistPivot;
        int at = 2800;
        if (kind == "t5") {
            int from = f.size() > 3 ? pivot_of(f[3]) : kAlbumPivot;
            enter_hub(from < 0 ? kAlbumPivot : from);
            bool tap = false;
            if (f.size() > 4) {
                if (f[4] == "tap")
                    tap = true;
                else
                    at = std::max(at, move(2600, 4, [&app]() -> ListView& { return app.hub().pane(); },
                                           [&app] { app.hub().invalidate(); }) + 1000);
            }
            int dir = tap ? 1 : 0;
            acts.push_back({at, [&app, to, dir](int t) { app.hub().switch_pivot(to < 0 ? kArtistPivot : to, t, dir); }});
        } else {
            at = detail(kArtistPivot, "1") + 1200;
            acts.push_back({at, [&app](int t) { app.artist_page().switch_pivot(1, t); }});
        }
        end = at + num(1, 0);
    } else if (kind == "sheet") {
        std::string where = f.size() > 2 ? f[2] : "artist";
        int at = 0;
        if (where == "qp" || where == "qplong") {
            seed(where == "qp" ? "full" : "long");
            if (landscape())
                pad(1000, PadKey::L1);
            else
                std_tap(1000, peek_x, peek_y);
            at = 1800;
        } else if (where == "albums" || where == "songs" || where == "genres" || where == "playlists" ||
                   where == "folders") {
            enter_hub(pivot_of(where));
            at = knob(2600, where == "albums" ? 2 : where == "songs" ? 3 : 1) + 200;
        } else {
            at = detail(where == "artist" ? kArtistPivot : kAlbumPivot, "1") + 1200;
            if (where == "album")
                knob(at - 400, 2);
        }
        if (where == "qp" && f.size() > 3 && f[3] == "history")
            acts.push_back({at, [&app, &broken](int t) {
                                Quickplay& qp = app.quickplay();
                                int pick = -1;
                                for (int i = 0; i < qp.count() && pick < 0; i++) {
                                    const QpTile* q = qp.tile(i);
                                    if (q && q->section == 1 && q->kind == Kind::Song)
                                        pick = i;
                                }
                                if (pick < 0) {
                                    fprintf(stderr, "funeos: shot sheet: no history song tile\n");
                                    broken = true;
                                    return;
                                }
                                qp.move(pick - qp.focus(), t);
                                qp.ensure_visible(t, 0);
                            }});
        acts.push_back({at, [&](int t) { app.open_sheet(t); }});
        end = at + num(1, 500);
    } else if (kind == "hold") {
        enter_hub(kSongPivot);
        fx hx = fx_int(120);
        acts.push_back({2800, [&app, hx](int t) {
                            ListView& l = app.hub().pane();
                            fx hy = (fx)((pos64)l.top() + l.row_top(2) - l.offset() + l.row_h(2) / 2);
                            app.event({Ev::TouchDown, t, hx, hy}, t);
                        }});
        end = 2800 + num(1, 500);
    } else if (kind == "seek") {
        int at = now_playing(kAlbumPivot, 4) + 1000;
        fx to = fx_int(num(2, 70)), y = np_lay().progress_y + fx_int(5);
        acts.push_back({at, [&app, y](int t) { app.event({Ev::TouchDown, t, fx_int(30), y}, t); }});
        acts.push_back({at + 100, [&app, to, y](int t) { app.event({Ev::TouchMove, t, to, y}, t); }});
        end = at + 100 + num(1, 500);
#ifndef FD_ALSA
    } else if (kind == "find") {
        std::string how = f.size() > 2 ? f[2] : "vol";
        static const std::map<std::string, FindState> states = {
            {"loading", FindState::Loading}, {"results", FindState::Found},    {"nothing", FindState::Nothing},
            {"nonet", FindState::NoNetwork}, {"cardfull", FindState::CardFull}, {"failed", FindState::Failed}};
        auto st = states.find(how);
        if (st == states.end() && how != "vol" && how != "sheet" && how != "title" && how != "artist") {
            fprintf(stderr, "funeos: find needs vol, sheet, title, artist, loading, results, nothing, nonet, cardfull or "
                            "failed\n");
            broken = true;
        }
        int at = now_playing(kAlbumPivot, num(3, 4)) + 1000;
        app.set_find_calls({[](uint32_t, const std::string&, const std::string&) {}, [](size_t) {}, [] {}});
        acts.push_back({at, [&app](int t) {
                            app.shot_lyrics(Lyrics(), false);
                            FindView v;
                            v.can = true;
                            v.seq = 1;
                            app.set_find_view(v, t);
                        }});
        key(at + 100, board::kCwLouder ? Ev::KnobCw : Ev::KnobCcw);
        at += 100;
        if (how != "vol") {
            std_tap(at + 1200, tok::canvasW - tok::edge - tok::adjustExit / 2, tok::vol_numberY);
            at += 2400;
        }
        if (how == "title" || how == "artist") {
            if (how == "artist")
                key(at, Ev::KnobCw);
            key(at + 200, Ev::KnobSelect);
            at += 200;
        }
        if (st != states.end()) {
            key(at, Ev::KnobCw);
            key(at + 120, Ev::KnobCw);
            key(at + 300, Ev::KnobSelect);
            at += 1300;
            FindView v;
            v.can = true;
            v.seq = 2;
            v.state = st->second;
            if (v.state == FindState::Found)
                v.rows = {{"Harbour Lights", "Copper Kettle Choir", 221000},
                          {"Harbour Lights (Live)", "Copper Kettle Choir", 254000},
                          {"Morning Platforms Where the Harbour Lanterns Wait for a Tide",
                           "Lantern Hill and the Copper Kettle Choir", 263000},
                          {"Harbour Lights", "", 219000},
                          {"夜明けの空", "ヨミビト", 197000},
                          {"Harbour Light", "Nolu Fine", 0}};
            acts.push_back({at, [&app, v](int t) { app.set_find_view(v, t); }});
        }
        end = at + num(1, 1000);
    } else if (kind == "lymode") {
        std::string how = f.size() > 2 ? f[2] : "short";
        int at = now_playing(kAlbumPivot, 3) + 1000;
        acts.push_back({at, [&player](int) { player.seek_ms(5000); }});
        acts.push_back({at + 100, [&app, how](int) { app.shot_lyrics(shot_lyric(how), true); }});
        at += 100;
        if (how == "plain" || how == "heplain" || how == "arplain" || how == "arplainend") {
            bool end = how == "arplainend";
            acts.push_back({at + 300, [&app, end](int) { end ? app.shot_plain_end() : app.shot_plain_middle(); }});
            at += 300;
        }
        end = at + num(1, 1000);
    } else if (kind == "delro") {
        enter_hub(pivot_of("albums"));
        int at = knob(2600, 2) + 200;
        acts.push_back({at, [&app](int t) { app.shot_delete_ro(t); }});
        end = at + num(1, 600);
    } else if (kind == "lypad") {
        std::string how = f.size() > 2 ? f[2] : "0";
        int at = now_playing(kAlbumPivot, 3) + 1000;
        acts.push_back({at, [&app](int) { app.shot_lyrics(shot_lyric("plain"), true); }});
        at += 400;
        if (how == "end") {
            acts.push_back({at, [&app](int) { app.shot_plain_end(); }});
            pad(at + 400, PadKey::Down);
            at += 400;
        } else {
            for (int i = 0; i < num(2, 0); i++)
                pad(at + 400 * (i + 1), PadKey::Down);
            at += 400 * num(2, 0);
        }
        end = at + num(1, 1000);
    } else if (kind == "lyoff") {
        std::string how = f.size() > 2 ? f[2] : "sheet", text = f.size() > 3 ? f[3] : "short";
        int at = now_playing(kAlbumPivot, 3) + 1000;
        acts.push_back({at, [&player](int) { player.seek_ms(5000); }});
        acts.push_back({at + 100, [&app, text](int) { app.shot_lyrics(shot_lyric(text), true); }});
        at += 1100;
        fx tx = fx_int(120), ty = fx_int(150);
        acts.push_back({at, [&app, tx, ty](int t) { app.event({Ev::TouchDown, t, tx, ty}, t); }});
        acts.push_back({at + 50, [&app, tx, ty](int t) { app.event({Ev::TouchUp, t, tx, ty}, t); }});
        at += 600;
        auto steps = [&](int n, Ev k) {
            key(at, Ev::KnobSelect);
            for (int i = 0; i < n; i++)
                key(at + 100 + i * 30, k);
            at += 100 + n * 30 + 200;
        };
        bool top = how == "ends" || how == "wide" || how == "lows", typed = how == "typed" || top;
        bool held = how == "kbdneg" || how == "kbdempty", kbopen = how == "kbd" || how == "refused" || typed || held;
        if (how == "edit" || kbopen)
            steps(5, Ev::KnobCcw);
        else if (how == "minus")
            steps(12, Ev::KnobCw);
        else if (how == "plus")
            steps(20, Ev::KnobCcw);
        else if (how == "zero")
            steps(0, Ev::KnobCcw);
        if (how == "plus" || kbopen) {
            key(at, Ev::KnobSelect);
            at += 600;
        }
        if (how == "plus")
            acts.push_back({at, [&player](int) { player.seek_ms(7500); }});
        if (kbopen) {
            acts.push_back({at, [&app](int t) { app.shot_row_keyboard(t); }});
            at += 800;
        }
        if (how == "refused" || typed || held) {
            for (int i = 0; i < 3; i++)
                at = flick(at, Keyboard::Delete, KbDir::Tap, true);
            if (how != "ends" && how != "kbdempty")
                at = flick(at, Keyboard::Minus, KbDir::Tap, true);
            for (char c : std::string(how == "kbdempty" ? "" : how == "refused" ? "70000" : top ? "60000" : "1200"))
                at = flick(at, c - '0', KbDir::Tap, true);
            if (!held)
                at = flick(at, Keyboard::Done, KbDir::Tap, true) + (typed ? 1600 : 200);
        }
        if (how == "ends" || how == "lows")
            steps(0, Ev::KnobCcw);
        end = at + num(1, 1000);
    } else if (kind == "lystick") {
        std::string how = f.size() > 2 ? f[2] : "next-none";
        const int ev = 4000;
        Prefs pr = shot_prefs.get();
        pr.lyrics_mode = how != "toast-on-a" && how != "toast-on-b" && how != "hold-menu";
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
        if (snap)
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        std::vector<uint32_t> q;
        for (uint32_t i = 0; snap && i < snap->tracks() && q.size() < 4; i++)
            if (!track_sub(snap->track(i)))
                q.push_back(i);
        auto lrc = [&snap, &dirs](uint32_t track, const Lyrics& l) {
            PathRec rec;
            if (!snap || !snap->path(track, rec))
                return;
            std::string text = "[ti:demo]\n";
            for (const LrcLine& x : l.lines) {
                char b[32];
                snprintf(b, sizeof b, "[%02d:%02d.%02d]", (int)(x.ms / 60000), (int)(x.ms / 1000 % 60), (int)(x.ms / 10 % 100));
                text += b + x.text + "\n";
            }
            for (const std::string& x : l.plain)
                text += x + "\n";
            write_atomic(lrc_path(dirs.root + "/" + rec.path), text.data(), text.size());
        };
        bool lm1 = how == "next-none" || how == "next-plain" || how == "open" || how == "close" || how == "btback" ||
                   how == "btback-back";
        if (q.size() == 4) {
            if (lm1)
                lrc(q[0], shot_lyric("short"));
            if (how == "next-plain")
                lrc(q[1], shot_lyric("plain"));
            if (how == "next-lyrics" || how == "back-follow")
                lrc(q[1], shot_lyric("short"));
            if (how == "skip3")
                lrc(q[3], shot_lyric("short"));
        }
        acts.push_back({500, [&player, q](int) {
                            if (q.size() == 4)
                                player.play(q, 0, PlayIntent::InOrder);
                        }});
        acts.push_back({600, [&player](int) { player.seek_ms(5000); }});
        if (how != "open")
            acts.push_back({1200, [&app](int t) { app.open_now_playing(t); }});
        auto next = [&](int at) { acts.push_back({at, [&app](int t) { app.event({Ev::Next, t}, t); }}); };
        if (how == "next-none" || how == "next-plain" || how == "next-lyrics" || how == "late" || how == "back-follow") {
            next(ev);
        } else if (how == "skip3") {
            next(ev);
            next(ev + 304);
            next(ev + 608);
        } else if (how == "open") {
            acts.push_back({ev, [&app](int t) { app.open_now_playing(t); }});
        } else if (how == "close") {
            acts.push_back({ev, [&app](int t) { app.close_now_playing(t); }});
        } else if (how == "btback" || how == "btback-back") {
            app.set_bt(&shot_bt_send);
            app.force_bt_scope(true);
            acts.push_back({ev - 1600, [&app](int t) { shot_model(app, {"active"}, t); }});
            acts.push_back({ev, [&app](int t) { shot_model(app, {"none"}, t); }});
            if (how == "btback-back")
                acts.push_back({ev + 160, [&app](int t) { app.back(t); }});
        } else if (how == "toast-on-b") {
            acts.push_back({ev, [&app](int t) { app.shot_toast(t, "lyrics on", "shows on songs with synced lyrics"); }});
        } else if (how == "hold-menu") {
            acts.push_back({ev + 500, [&app](int t) { app.event({Ev::PowerHoldShort, t}, t); }});
            acts.push_back({ev + 2000, [&app](int t) { app.event({Ev::PowerHold, t}, t); }});
        } else {
            acts.push_back({ev, [&app](int t) {
                                app.event({Ev::PowerHoldShort, t}, t);
                                app.event({Ev::PowerHoldShortEnd, t}, t);
                            }});
        }
        if (how == "late")
            acts.push_back({ev + 1504, [&app, &snap, lrc, q](int) {
                                if (q.size() < 4)
                                    return;
                                lrc(q[1], shot_lyric("short"));
                                app.link_lyrics_changed(snap->track(q[1]).id);
                            }});
        if (how == "back-follow")
            acts.push_back({ev + 912 + 304, [&app](int t) { app.back(t); }});
        end = ev + num(1, 0);
    } else if (kind == "lyslide") {
        std::string how = f.size() > 2 ? f[2] : "short";
        bool cue = how == "cue";
        int from = 0;
        Lyrics lyr = cue ? shot_lyric("cue") : slide_lyric(how, num(3, 1000), from);
        if (lyr.lines.empty()) {
            fprintf(stderr, "funeos: shot lyslide case %s, want short, ar, long4, fromlong, cjk, cjk3, first, first2, "
                            "empty, emptyride, emptylast, prevhide, last, oneto1, oneto2, line01, twoto1, twoto2, "
                            "partfit, netzero, arride or cue\n",
                    how.c_str());
            return 2;
        }
        std::vector<int64_t> stamps;
        int64_t a_pos;
        int at;
        if (cue) {
            acts.push_back({500, [&player, &snap](int) {
                                std::vector<uint32_t> q;
                                for (uint32_t i = 0; snap && i < snap->tracks(); i++)
                                    if (track_sub(snap->track(i)))
                                        q.push_back(i);
                                if (q.size() > 2)
                                    player.play(q, 2, PlayIntent::InOrder);
                            }});
            acts.push_back({1200, [&app](int t) { app.open_now_playing(t); }});
            at = 2400;
            stamps = {500, 1000, 1500};
            a_pos = 100;
        } else {
            at = now_playing(kAlbumPivot, 3) + 1000;
            for (size_t j = (size_t)(from + 1); j < lyr.lines.size(); j++)
                stamps.push_back(lyr.lines[j].ms);
            a_pos = from >= 0 ? lyr.lines[(size_t)from].ms : lyr.lines[0].ms - 1000;
        }
        acts.push_back({at, [&player, a_pos](int) { player.seek_ms(a_pos); }});
        acts.push_back({at + 100, [&app, lyr](int) { app.shot_lyrics(lyr, true); }});
        int tc = (at + 1100 + kStep - 1) / kStep * kStep;
        for (int64_t pos : stamps)
            acts.push_back({tc + (int)(pos - stamps[0]), [&player, pos](int) { player.seek_ms(pos); }});
        end = tc + num(1, 0);
    } else if (kind == "lycue") {
        std::string how = f.size() > 2 ? f[2] : "start";
        uint32_t start = how == "empty" ? 0 : 2;
        acts.push_back({500, [&player, &snap, start](int) {
                            std::vector<uint32_t> cue;
                            for (uint32_t i = 0; snap && i < snap->tracks(); i++)
                                if (track_sub(snap->track(i)))
                                    cue.push_back(i);
                            if (start < cue.size())
                                player.play(cue, start, PlayIntent::InOrder);
                        }});
        acts.push_back({1200, [&app](int t) { app.open_now_playing(t); }});
        int at = 2400;
        int64_t pos = how == "middle" ? 1100 : how == "end" ? 1900 : 100;
        acts.push_back({at, [&player, pos](int) { player.seek_ms(pos); }});
        acts.push_back({at + 100, [&app](int) { app.shot_lyrics(shot_lyric("cue"), true); }});
        end = at + 100 + num(1, 1000);
    } else if (kind == "lyind") {
        std::string how = f.size() > 2 ? f[2] : "short";
        auto has = [&](const char* w) { return std::find(f.begin() + 3, f.end(), w) != f.end(); };
        if (how == "fullstatus")
            full_strip(!has("nopct"), has("vol"), has("link"));
        if (how == "white" && snap)
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        if (how == "bt") {
            app.set_bt(&shot_bt_send);
            app.force_bt_scope(true);
        }
        int at = now_playing(kAlbumPivot, 3) + 1000;
        std::string lrc = how == "pending" || how == "plain" || how == "none" ? how : "short";
        bool mode = how == "mode";
        acts.push_back({at, [&app, lrc, mode](int) { app.shot_lyrics(shot_lyric(lrc), mode); }});
        if (how == "press" || how == "tap") {
            fx mx = NowPlaying::kMarkX, my = NowPlaying::kMarkY;
            std_ev(at + 20, Ev::TouchDown, mx, my);
            if (how == "tap")
                std_ev(at + 70, Ev::TouchUp, mx, my);
        }
        if (how == "longtitle")
            acts.push_back({at + 10, [&app](int) { app.shot_np_text("Gypsy jigs in quaggy yards", "", false); }});
        else if (how == "longnext")
            acts.push_back({at + 10, [&app](int) {
                                app.shot_np_text("", "A next track title long enough to run under the mark", true);
                            }});
        else if (how == "nonext")
            acts.push_back({at + 10, [&app](int) { app.shot_np_text("", "", true); }});
        else if (how == "wrap" || how == "wrappast")
            acts.push_back({at + 10, [&app, past = how == "wrappast"](int t) {
                                WebModel m;
                                m.browsing = true;
                                m.browser = shot_long("a tab", past);
                                app.set_web_model(m, t);
                                app.shot_np_view(shot_long("An artist name", past), 0);
                                app.shot_now_playing().shot_album(shot_long("An album title", past));
                                app.shot_np_text(shot_long("A title", past), shot_long("A next track title", past),
                                                 true);
                            }});
        else if (how == "bt")
            acts.push_back({at + 10, [&app](int t) { shot_model(app, {"active"}, t); }});
        at += 10;
        if (how == "idle")
            at += (int)((tok::motion_idle + tok::motion_idleFade) >> kFxBits) + 200;
        end = at + num(1, 1000);
    } else if (kind == "lydim") {
        std::string how = f.size() > 2 ? f[2] : "short", bd = f.size() > 3 ? f[3] : "";
        if (snap && bd != "none")
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        if (bd == "off") {
            Prefs pr = shot_prefs.get();
            pr.artist_photo = false;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        }
        bool toggle = how == "enter" || how == "leave";
        std::string text = how == "long" || how == "plain" ? how : "short";
        int at = lybg_play({"plain"});
        acts.push_back({at, [&player](int) { player.seek_ms(5000); }});
        acts.push_back({at + 100, [&app, text, how](int) { app.shot_lyrics(shot_lyric(text), how != "enter"); }});
        at += 100;
        if (how == "plain") {
            acts.push_back({at + 300, [&app](int) { app.shot_plain_middle(); }});
            at += 300;
        }
        if (toggle) {
            at += 600;
            acts.push_back({at, [&app](int t) { app.shot_toggle_lyrics(t); }});
        } else if (how == "t10") {
            at += 600;
            acts.push_back({at, [&art, &player, &snap](int) {
                                std::vector<uint8_t> jpg;
                                uint32_t t = player.track();
                                if (snap && t < snap->tracks() &&
                                    read_file(env("FUNEOS_SHOT_BACKDROP2", ""), jpg, (size_t)proto::imgMaxBytes) &&
                                    !shot_push(art, snap->str(snap->track(t).artist), jpg))
                                    fprintf(stderr, "funeos: shot backdrop second push failed\n");
                            }});
        }
        end = at + num(1, 1000);
    } else if (kind == "lybg") {
        std::string how = f.size() > 2 ? f[2] : "busy";
        if (snap && how != "none")
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        if (how == "off") {
            Prefs pr = shot_prefs.get();
            pr.artist_photo = false;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        }
        if (how == "bt") {
            std::vector<uint8_t> jpg;
            if (!read_file(env("FUNEOS_SHOT_BACKDROP2", ""), jpg, (size_t)proto::imgMaxBytes) ||
                !shot_push(art, "FW7", jpg))
                fprintf(stderr, "funeos: shot lybg: phone artist photo push failed\n");
            app.set_bt(&shot_bt_send);
            app.force_bt_scope(true);
        }
        bool plain = how == "artist" || how == "none";
        bool busy = how == "enter" || how == "leave" || how == "off" || how == "bt";
        int at = lybg_play(how == "t10" ? std::vector<std::string>{"bright", "busy"}
                                        : std::vector<std::string>{plain ? "plain" : busy ? "busy" : how});
        if (how == "artist")
            at += (int)(tok::motion_backdropFade >> kFxBits);
        acts.push_back({at, [&player](int) { player.seek_ms(5000); }});
        acts.push_back({at + 100, [&app, how](int) { app.shot_lyrics(shot_lyric("short"), how != "enter"); }});
        at += 100;
        if (how == "enter" || how == "leave") {
            at += 600;
            acts.push_back({at, [&app](int t) { app.shot_toggle_lyrics(t); }});
        } else if (how == "t10") {
            at += 600;
            acts.push_back({at, [&player](int) { player.next(); }});
        } else if (how == "bt") {
            at += 600;
            acts.push_back({at, [&app](int t) { shot_model(app, {"active"}, t); }});
        }
        end = at + num(1, 1000);
        if (how == "artist")
            acts.push_back({end, [&app, &player, &broken](int t) {
                                const NowPlaying& np = app.now_playing();
                                const Lyrics& l = app.lyrics();
                                if (!np.lyrics_shown() || !l.timed || l.track != player.track()) {
                                    fprintf(stderr, "funeos: lybg: artist: no timed lyrics shown\n");
                                    broken = true;
                                }
                                if (!np.backdrop_image() || app.cover_kept() || np.backdrop_fading(t)) {
                                    fprintf(stderr, "funeos: lybg: artist: no artist photo ground at rest\n");
                                    broken = true;
                                }
                            }});
    } else if (kind == "lyfade") {
        std::string how = f.size() > 2 ? f[2] : "forward";
        if (snap)
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        int at = now_playing(kAlbumPivot, 3) + 1000;
        acts.push_back({at, [&player](int) { player.seek_ms(5000); }});
        acts.push_back({at + 100, [&app](int) { app.shot_lyrics(shot_lyric("short"), false); }});
        at += 100 + (int)(tok::motion_backdropFade >> kFxBits) + 400;
        acts.push_back({at, [&app](int t) { app.shot_toggle_lyrics(t); }});
        int back = at + num(3, 380);
        if (how == "back")
            acts.push_back({back, [&app](int t) { app.back(t); }});
        else if (how == "key")
            acts.push_back({back, [&app](int t) {
                                app.event({Ev::PowerHoldShort, t}, t);
                            }});
        end = at + num(1, 0);
    } else if (kind == "mirev") {
        std::string c = f.size() > 2 ? f[2] : "push", how = f.size() > 3 ? f[3] : "fwd";
        bool fwd = how == "fwd";
        int n = fwd ? 0 : atoi(how.c_str()), s = 0, in = -1;
        auto ix = [](fx v) { return (int)(v >> kFxBits); };
        auto touch = [&](int down, int up, fx x, fx y) {
            acts.push_back({down, [&app, x, y](int t) { app.event({Ev::TouchDown, t, x, y}, t); }});
            acts.push_back({up, [&app, x, y](int t) { app.event({Ev::TouchUp, t, x, y}, t); }});
        };
        auto swipe = [&](int up) {
            gestures_on();
            int b = ix(tok::gesture_edge) / 2, down = up - 4 * kStep;
            acts.push_back({down, [&app, b](int t) { app.event({Ev::TouchDown, t, fx_int(b), fx_int(200)}, t); }});
            for (int i = 1; i <= 4; i++)
                acts.push_back({down + i * kStep, [&app, b, i](int t) {
                                    app.event({Ev::TouchMove, t, fx_int(b + 30 * i), fx_int(200)}, t);
                                }});
            acts.push_back({up, [&app, b](int t) { app.event({Ev::TouchUp, t, fx_int(b + 120), fx_int(200)}, t); }});
        };
        if (c == "push" || c == "turn") {
            enter_hub(kAlbumPivot);
            s = knob(2600, c == "push" ? 1 : 2) + 200;
            key(s, Ev::KnobSelect);
            in = fwd ? -1 : s + ix(tok::motion_swap) * n / 100;
            if (in >= 0 && c == "push")
                touch(std::max(s + 1, in - 32), in, fx_int(40), fx_int(20));
            else if (in >= 0 && board::kHasNav && !board::kPrevNextVol)
                acts.push_back({in, [&app, s](int t) {
                                    app.event({Ev::Next, t, 0, 0, Src::Board, false, -1, false, s + 1}, t);
                                }});
            else if (in >= 0)
                acts.push_back({in, [&app](int t) { app.event({Ev::VolUp, t, 0, 0, Src::Board, board::kHasNav}, t); }});
        } else if (c == "home") {
            s = 1000;
            acts.push_back({s, [&](int t) { app.select(t); }});
            in = fwd ? -1 : s + ix(tok::motion_t2Swap) * n / 100;
            if (in >= 0)
                swipe(in);
        } else if (c == "sheet" || c == "dialog" || c == "grid") {
            if (c == "sheet") {
                enter_hub(kSongPivot);
                s = knob(2600, 3) + 400;
                acts.push_back({s, [&](int t) { app.open_sheet(t); }});
            } else if (c == "dialog") {
                s = 1000;
                acts.push_back({s, [&](int t) { app.open_power_menu(t); }});
            } else {
                enter_hub(kAlbumPivot);
                s = 2600;
                acts.push_back({s, [&](int t) { app.open_jump(t); }});
            }
            int rise = app.over_ms(c == "sheet" ? Over::Sheet : c == "dialog" ? Over::Dialog : Over::Jump, false);
            in = fwd ? -1 : s + rise * n / 100;
            if (in >= 0 && c == "grid")
                swipe(in);
            else if (in >= 0)
                touch(in - 2 * kStep, in, fx_int(120), fx_int(20));
        } else if (c == "pan") {
            seed("full");
            std_tap(1000, peek_x, peek_y);
            s = 1050;
            in = fwd ? -1 : s + ix(tok::motion_quickplay) * n / 100;
            if (in >= 0) {
                auto at = std::make_shared<std::pair<fx, fx>>();
                acts.push_back({in, [&app, at](int t) {
                                    app.quickplay().tile_center(0, at->first, at->second);
                                    app.event(std_event({Ev::TouchDown, t, at->first, at->second}), t);
                                }});
                acts.push_back({in + 50, [&app, at](int t) {
                                    app.event(std_event({Ev::TouchUp, t, at->first, at->second}), t);
                                }});
            }
        } else if (c == "lyrics") {
            if (snap)
                shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
            int at = now_playing(kAlbumPivot, 3) + 1000;
            acts.push_back({at, [&player](int) { player.seek_ms(5000); }});
            acts.push_back({at + 100, [&app](int) { app.shot_lyrics(shot_lyric("short"), false); }});
            at += 100 + ix(tok::motion_backdropFade) + 400;
            acts.push_back({at, [&app](int t) { app.shot_toggle_lyrics(t); }});
            s = at + ix(tok::motion_variantFade) + 400;
            acts.push_back({s, [&app](int t) {
                                app.event({board::kHasNav ? Ev::PowerDouble : Ev::PlayDouble, t}, t);
                            }});
            in = fwd ? -1 : s + ix(tok::motion_variantFade) * n / 100;
            if (in >= 0)
                acts.push_back({in, [&app](int t) {
                                    app.event({Ev::PowerHoldShort, t}, t);
                                }});
        } else if (c == "reopen") {
            int at = knob(1000, 5) + 120;
            key(at, Ev::KnobSelect);
            at += 1800;
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::DateTime, t); }});
            key(at + 20, Ev::KnobSelect);
            at += 600;
            auto hy = std::make_shared<fx>(-1);
            acts.push_back({at, [&app, hy](int) {
                                int lo = -1, hi = -1;
                                for (int y = 0; y < (int)(canvas_h() >> kFxBits); y++)
                                    if (app.menu().hit(fx_int(y)) == 1) {
                                        lo = lo < 0 ? y : lo;
                                        hi = y;
                                    }
                                *hy = lo < 0 ? (fx)-1 : fx_int((lo + hi) / 2);
                            }});
            key(at + 100, Ev::KnobSelect);
            s = at + 600 + app.over_ms(Over::Picker, false);
            acts.push_back({s, [&app](int t) {
                                Scope scope(Fit::Kept, "shot.picker");
                                fx x = 0, y = 0;
                                app.picker().slot_center(ClockPicker::Done, x, y);
                                app.event(std_event({Ev::TouchDown, t, x, y}), t);
                                app.event(std_event({Ev::TouchUp, t + 50, x, y}), t + 50);
                            }});
            in = fwd ? -1 : s + 50 + app.over_ms(Over::Picker, true) + app.over_ms(Over::Sheet, false) * n / 100;
            if (in >= 0) {
                acts.push_back({in, [&app, hy](int t) { app.event({Ev::TouchDown, t, fx_int(120), *hy}, t); }});
                acts.push_back({in + 50, [&app, hy](int t) { app.event({Ev::TouchUp, t, fx_int(120), *hy}, t); }});
            }
        } else if (c == "f5") {
            int at = now_playing(kAlbumPivot, 4);
            s = at + ix(tok::motion_idle) - 100;
            in = fwd ? -1 : at + ix(tok::motion_idle) + ix(tok::motion_idleFade) + 300;
            if (in >= 0)
                touch(in, in + 50, tok::backRingX + tok::backRing / 2, tok::backRingY + tok::backRing / 2);
        } else if (c == "fling") {
            enter_hub(pivot_of("artists"));
            s = 2800;
            acts.push_back({s, [&app](int t) { app.event({Ev::TouchDown, t, fx_int(120), fx_int(300)}, t); }});
            for (int i = 1; i <= 8; i++)
                acts.push_back({s + i * 10, [&app, i](int t) {
                                    app.event({Ev::TouchMove, t, fx_int(120), fx_int(300 - 20 * i)}, t);
                                }});
            acts.push_back({s + 80, [&app](int t) { app.event({Ev::TouchUp, t, fx_int(120), fx_int(140)}, t); }});
            in = fwd ? -1 : s + 80 + n;
            if (in >= 0) {
                touch(in, in + 50, fx_int(120), fx_int(160));
                touch(in + 800, in + 850, fx_int(120), fx_int(160));
            }
        } else {
            fprintf(stderr, "funeos: shot mirev case %s, want push, home, sheet, dialog, grid, pan, turn, lyrics, "
                            "reopen, f5 or fling\n",
                    c.c_str());
            return 2;
        }
        end = s + num(1, 1000);
        printf("funeos: %s start %d input %d\n", screen.c_str(), s, in);
#endif
    } else if (kind == "ringpress") {
        std::string ring = f.size() > 2 ? f[2] : "np0", phase = f.size() > 3 ? f[3] : "held";
        int at = 0, album = -1;
        fx x = 0, y = 0;
        const fx np_x[3] = {np_lay().ring_x[0], np_lay().ring_x[1], np_lay().ring_x[2]};
        const fx detail_x[3] = {tok::detailRingX0, tok::detailRingX1, tok::detailRingX2};
        fx back_x = tok::backRingX + tok::backRing / 2, back_y = (tok::backRingY + tok::backRing) / 2;
        if (ring == "home" || ring == "hometrack") {
            seed("");
            if (ring == "hometrack" && snap && snap->albums())
                acts.push_back({500, [&player, snap](int) {
                                    player.play({snap->album_track(snap->album(0).first)}, 0, PlayIntent::InOrder);
                                    player.pause();
                                }});
            at = 1000;
            x = home_lay().ring_x;
            y = home_lay().ring_y;
        } else if (ring.rfind("npbt", 0) == 0) {
            app.set_bt(&shot_bt_send);
            acts.push_back({0, [&app](int t) { shot_model(app, {"active"}, t); }});
            bt_row();
            key(2600, Ev::PlayDouble);
            at = 3600;
            x = np_x[ring.back() - '0'];
            y = np_lay().slot_y[ring.back() - '0'];
        } else if (ring.rfind("np", 0) == 0 || ring == "backnp") {
            at = now_playing(kAlbumPivot, 1) + 1000;
            x = ring == "backnp" ? back_x : np_x[ring.back() - '0'];
            y = ring == "backnp" ? back_y : np_lay().slot_y[ring.back() - '0'];
#ifndef FD_ALSA
        } else if (ring.rfind("lymode", 0) == 0) {
            at = now_playing(kAlbumPivot, 3) + 1000;
            acts.push_back({at, [&player](int) { player.seek_ms(5000); }});
            acts.push_back({at + 100, [&app](int) { app.shot_lyrics(shot_lyric("short"), true); }});
            at += 1100;
            x = np_x[ring.back() - '0'];
            y = np_lay().slot_y[ring.back() - '0'];
#endif
        } else if (ring == "backalbum") {
            at = detail(kAlbumPivot, "1") + 1000;
            x = back_x;
            y = back_y;
        } else if (ring == "album0" || ring == "album1" || ring == "album2") {
            at = detail(kAlbumPivot, "1") + 1000;
            album = ring.back() - '0';
        } else if (ring.rfind("artist", 0) == 0) {
            at = detail(kArtistPivot, f.size() > 5 && !f[5].empty() && f[5][0] == '@' ? f[5] : "1") + 1000;
            x = detail_x[ring.back() - '0'] + tok::detailBlockRing / 2;
            y = tok::detailRingTop + tok::detailBlockRing / 2;
        } else if (ring == "pairbt") {
            app.set_bt(&shot_bt_send);
            acts.push_back({0, [&app](int t) { shot_model(app, {"none"}, t); }});
            bt_row();
            acts.push_back({2400, [&app](int t) { app.bt_page().open(BtPage::Pairing, t); }});
            at = 3400;
            x = canvas_w() / 2;
            y = kPairRingY;
        } else if (ring == "pairapp") {
            app.set_bt(&shot_bt_send);
            Prefs pr = shot_prefs.get();
            pr.companion = true;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
            app.set_sys(&shot_sys);
            acts.push_back({0, [&app](int t) {
                                BtModel m = shot_bt({"none"}, t);
                                m.companion = true;
                                app.bt_model(m, t);
                            }});
            at = knob(1000, 5) + 120;
            key(at, Ev::KnobSelect);
            at += 1800;
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::CompanionPair, t); }});
            key(at + 20, Ev::KnobSelect);
            at += 2800;
            x = canvas_w() / 2;
            y = kPairRingY;
        } else {
            fprintf(stderr, "funeos: ringpress ring %s unknown\n", ring.c_str());
            return 2;
        }
        bool series = f.size() > 4 && f[4] == "series";
        if (!series)
            at += num(1, 0);
        int up = phase == "tap" ? 50 : phase == "up" ? 150 : -1;
        bool kept = ring != "pairbt" && ring != "pairapp", app_ring = ring == "pairapp";
        auto pt = std::make_shared<std::pair<int, int>>(0, 0);
        auto touch = [&app, x, y, kept, app_ring, album, pt](Ev k, int t) {
            if (album >= 0) {
                Event e{k, t};
                e.px_x = fx_int(pt->first);
                e.px_y = fx_int(pt->second);
                app.event(e, t);
                return;
            }
            int dy = app_ring ? app.pair_page().pairing().ring_dy() : app.bt_page().pairing().ring_dy();
            Event e{k, t, x, kept ? y : y + fx_div(fx_int(dy), ppu())};
            app.event(kept ? std_event(e) : e, t);
        };
        if (phase != "rest")
            acts.push_back({at, [&app, &broken, album, pt, touch, on_land](int t) {
                                if (album >= 0 && !app.shot_album_ring(album, pt->first, pt->second)) {
                                    fprintf(stderr, "funeos: ringpress album ring %d not shown\n", album);
                                    broken = true;
                                    return;
                                }
                                if (on_land)
                                    app.shot_leave_restart();
                                touch(Ev::TouchDown, t);
                            }});
        if (up >= 0)
            acts.push_back({at + up, [touch](int t) { touch(Ev::TouchUp, t); }});
        end = at + (phase == "rest" ? 0 : phase == "down" ? 50 : phase == "held" ? 150 : phase == "tap" ? 200 : 400);
        if (series)
            end = at + num(1, 0);
    } else if (kind == "rowpress") {
        std::string item = f.size() > 2 ? f[2] : "hubsongs", phase = f.size() > 3 ? f[3] : "held";
        int at = 0;
        std::function<void(fx&, fx&)> where;
        auto row_y = [](const ListView& l, int r) {
            return (fx)((pos64)l.top() + l.row_top(r) - l.offset() + l.row_h(r) / 2);
        };
        auto list_row = [&](std::function<ListView&()> pane, int row, bool last) {
            where = [pane, row, last, row_y](fx& x, fx& y) {
                ListView& l = pane();
                int r = row;
                for (int k = l.first_visible(); r < 0 && k <= l.last_visible(); k++) {
                    int c = last ? l.last_visible() - (k - l.first_visible()) : k;
                    if (l.slot(c).kind == Row::Item)
                        r = c;
                }
                x = canvas_w() / 2;
                y = row_y(l, r);
            };
        };
        auto grid_cell = [&](bool letter, bool longest) {
            where = [&app, letter, longest](fx& x, fx& y) {
                ListView& l = app.hub().pane();
                size_t most = 0;
                for (int r = l.first_visible(); r <= l.last_visible(); r++)
                    for (int c = l.slot(r).ncells - 1; c >= 0; c--)
                        if (const Cell& cell = l.slot(r).cells[c]; cell.letter == letter && cell.title.size() >= most) {
                            x = l.cell_x[(size_t)c] + kept_u(l.cell_w) / 2;
                            y = (fx)((pos64)l.top() + l.row_top(r) - l.offset()) + kept_u(l.cell_w) / 2;
                            if (!longest)
                                return;
                            most = cell.title.size() + 1;
                        }
            };
        };
        auto bt_open = [&](std::vector<std::string> fl, int pivot) {
            app.set_bt(&shot_bt_send);
            acts.push_back({0, [&app, fl](int t) { shot_model(app, fl, t); }});
            bt_row();
            acts.push_back({2400, [&app, pivot](int t) { app.bt_page().open(pivot, t); }});
            return 3400;
        };
        auto bt_list = [&app]() -> ListView& { return app.bt_page().list(); };
        if (item == "hubsongs" || item == "hubsongsend") {
            enter_hub(kSongPivot);
            at = 3000;
            if (item == "hubsongsend")
                acts.push_back({2600, [&app](int t) {
                                    ListView& l = app.hub().pane();
                                    l.set_focus(l.model()->count() - 1, 0, t, false);
                                    l.scroll().set(l.scroll().limit());
                                    app.hub().invalidate();
                                }});
            list_row([&app]() -> ListView& { return app.hub().pane(); }, -1, item == "hubsongsend");
        } else if (item == "hubalbums" || item == "hubalbumslong" || item == "hubletter" || item == "hubletterfocus") {
            enter_hub(kAlbumPivot);
            at = 3000;
            grid_cell(item == "hubletter" || item == "hubletterfocus", item == "hubalbumslong");
            if (item == "hubletterfocus")
                acts.push_back({at - 400, [&app](int t) {
                                    ListView& l = app.hub().pane();
                                    for (int r = l.first_visible(); r <= l.last_visible(); r++)
                                        for (int c = 0; c < l.slot(r).ncells; c++)
                                            if (l.slot(r).cells[c].letter) {
                                                l.set_focus(r, c, t, false);
                                                app.hub().invalidate();
                                                return;
                                            }
                                }});
        } else if (item == "svcgrid") {
            if (!fx_press) {
                fprintf(stderr, "funeos: rowpress svcgrid needs FUNEOS_SHOT_SVCROWS\n");
                return 2;
            }
            at = knob(1000, 1);
            key(at, Ev::KnobSelect);
            at += 1800;
            key(at, Ev::KnobSelect);
            at += 1800;
            int n = -1;
            for (size_t i = 0; i < shot_fx.pivots.size() && n < 0; i++)
                if (shot_fx.pivots[i].node == "albums")
                    n = (int)i;
            if (n >= 0)
                acts.push_back({at, [&app, n](int t) { app.svc_page().switch_pivot(n, t); }});
            at += 1200;
            where = [&app](fx& x, fx& y) {
                ListView& l = app.svc_page().pane();
                x = l.cell_x.empty() ? 0 : l.cell_x[0] + tok::gridTile / 2;
                y = (fx)((pos64)l.top() + l.row_top(l.first_visible()) - l.offset()) + tok::gridTile / 2;
            };
        } else if (item == "apps") {
            at = knob(1000, home_at("apps")) + 120;
            key(at, Ev::KnobSelect);
            at += 1800;
            where = [&app, row_y](fx& x, fx& y) {
                x = tok::hubEdge + tok::tileL / 2;
                y = row_y(app.apps_page().pane(), 0);
            };
        } else if (item == "albcol" || item == "albcolletter" || item == "albcolring") {
            enter_hub(kAlbumPivot);
            acts.push_back({2600, [&app](int t) { app.open_jump(t); }});
            auto jp = std::make_shared<std::pair<fx, fx>>(0, 0);
            acts.push_back({3600, [&app, &broken, jp](int t) {
                                int cell = -1;
                                for (int i = 0; i < kSectionCount && cell < 0; i++)
                                    if (app.overlay() == Over::Jump && app.jump().has(i))
                                        cell = i;
                                if (cell < 0) {
                                    fprintf(stderr, "funeos: rowpress albcol: no section in the jump grid\n");
                                    broken = true;
                                    return;
                                }
                                app.jump().cell_center(cell, jp->first, jp->second);
                                app.event(std_event({Ev::TouchDown, t, jp->first, jp->second}), t);
                            }});
            acts.push_back(
                {3650, [&app, jp](int t) { app.event(std_event({Ev::TouchUp, t, jp->first, jp->second}), t); }});
            at = 5600;
            int pick = item == "albcolletter" ? 1 : item == "albcolring" ? 2 : 0;
            where = [&app, pick](fx& x, fx& y) {
                AlbumColPage& col = app.albcol_page();
                ListView& l = col.pane();
                for (int r = l.first_visible(); r <= l.last_visible(); r++) {
                    bool letter = col.album_at(r) == kNone;
                    if (letter != (pick == 1) || (letter && !l.slot(r).cells[0].letter))
                        continue;
                    fx top = (fx)((pos64)l.top() + l.row_top(r) - l.offset());
                    if (pick == 1) {
                        x = tok::tileL - tok::albcolLetter / 2;
                        y = top + tok::tileL - tok::albcolLetter / 2;
                    } else if (pick == 2) {
                        x = tok::tileL - tok::albcolRingInset;
                        y = top + tok::albcolRingDrop;
                    } else {
                        x = tok::tileL / 4;
                        y = top + tok::tileL / 2;
                    }
                    return;
                }
            };
        } else if (item == "artistsongs") {
            at = detail(kArtistPivot, "1") + 1000;
            acts.push_back({at, [&app](int) { app.artist_page().set_pivot(1); }});
            at += 400;
            list_row([&app]() -> ListView& { return app.artist_page().pane(); }, 1, false);
        } else if (item == "artistart") {
            at = detail(kArtistPivot, f.size() > 4 ? f[4] : "1") + 1000;
            where = [&app](fx& x, fx& y) {
                const ListView& l = app.artist_page().pane();
                x = kept_u(tok::hubEdge) + kept_u(tok::tileL) / 2;
                y = (fx)((pos64)l.top() - l.offset()) + kept_u(tok::tileL) / 2;
            };
        } else if (item == "album") {
            at = detail(kAlbumPivot, "1") + 1000;
            list_row([&app]() -> ListView& { return app.album_page().pane(); }, 0, false);
        } else if (item == "queue") {
            at = now_playing(kAlbumPivot, 2) + 1000;
            std_tap(at, np_lay().text_x + fx_int(46), np_lay().title_y + fx_int(2));
            at += 1400;
            list_row([&app]() -> ListView& { return app.queue_page().pane(); }, 1, false);
        } else if (item == "playlists" || item == "favorites") {
            at = knob(1000, home_at("playlists")) + 120;
            key(at, Ev::KnobSelect);
            at += 1800;
            if (item == "favorites") {
                at = knob(at, 1);
                acts.push_back({at, [&](int t) { app.open_sheet(t); }});
                at = knob(at + 600, 4);
                key(at, Ev::KnobSelect);
                at += 1800;
                list_row([&app]() -> ListView& { return app.list_page().pane(); }, 0, false);
            } else {
                list_row([&app]() -> ListView& { return app.playlists_page().pane(); }, 1, false);
            }
        } else if (item == "history") {
            seed("full");
            at = knob(1000, home_at("history")) + 120;
            key(at, Ev::KnobSelect);
            at += 1800;
            list_row([&app]() -> ListView& { return app.history_page().pane(); }, 1, false);
        } else if (item == "btphone") {
            at = bt_open({"active"}, BtPage::Phone);
            where = [](fx& x, fx& y) {
                x = canvas_w() / 2;
                y = tok::page_contentTop + sz().btRowDrop + sz().rowHeight / 2;
            };
        } else if (item == "bthead" || item == "btarc") {
            at = bt_open(item == "btarc" ? std::vector<std::string>{"headphones", "open"} : std::vector<std::string>{"headphones"},
                         BtPage::Headphones);
            list_row(bt_list, item == "btarc" ? 0 : 1, false);
        } else if (item == "btpulse") {
            at = bt_open({"headphones", "idle"}, BtPage::Headphones);
            acts.push_back({at - 100, [&app](int t) { shot_model(app, {"headphones"}, t); }});
            list_row(bt_list, 2, false);
        } else if (item == "wifi") {
            app.set_wifi(&shot_wifi_send);
            acts.push_back({500, [&app](int t) { app.wifi_model(shot_wifi("starting"), t); }});
            at = knob(1000, 5) + 120;
            key(at, Ev::KnobSelect);
            at += 1800;
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::Wifi, t); }});
            key(at + 20, Ev::KnobSelect);
            at += 1800;
            acts.push_back({at, [&app](int t) { app.wifi_model(shot_wifi("list"), t); }});
            at += 400;
            list_row([&app]() -> ListView& { return app.wifi_page().list(); }, 1, false);
        } else if (item == "home") {
            seed("");
            at = 1000;
            where = [](fx& x, fx& y) {
                x = home_lay().text_x + fx_int(20);
                y = home_lay().first - tok::homeBarTop + home_lay().pitch / 2;
            };
        } else if (item == "quickplay" || item == "quickplayr" || item == "qpplaying" || item == "qpplayingbox") {
            seed("full");
            uint32_t playing = kNone;
            for (uint32_t i = 0; snap && i < snap->albums() && playing == kNone; i++)
                if (item == "qpplaying" ||
                    (item == "qpplayingbox" && snap->album(i).art_kind == (uint8_t)ArtKind::None))
                    playing = i;
            if (item == "qpplayingbox" && playing == kNone) {
                fprintf(stderr, "funeos: rowpress qpplayingbox: no album without art in the library\n");
                return 2;
            }
            if (playing != kNone)
                acts.push_back({500, [&player, snap, playing](int) {
                                    player.play({snap->album_track(snap->album(playing).first)}, 0,
                                                PlayIntent::InOrder);
                                    player.pause();
                                }});
            std_tap(1000, peek_x, peek_y);
            at = 2600;
            int pick = item == "quickplayr" ? 1 : playing != kNone ? 2 : 0;
            where = [&app, pick](fx& x, fx& y) {
                Quickplay& q = app.quickplay();
                int t = 0;
                for (int i = 0; pick && i < q.count(); i++) {
                    const QpTile* qt = q.tile(i);
                    bool playing = qt && qt->section == kPlayingSection;
                    bool right = q.tile_rect(i, q.offset()).x1 == q.panel().x1 && !playing;
                    if (q.recs()[(size_t)i].shown && (pick == 1 ? right : playing)) {
                        t = i;
                        break;
                    }
                }
                q.tile_center(t, x, y);
            };
        } else if (item == "jump" || item == "jumpsearch") {
            enter_hub(kSongPivot);
            acts.push_back({2600, [&app](int t) { app.open_jump(t); }});
            at = 3600;
            bool row = item == "jumpsearch";
            where = [&app, row](fx& x, fx& y) {
                app.jump().cell_center(row ? JumpGrid::kSearch : app.jump().focus(), x, y);
            };
        } else {
            fprintf(stderr, "funeos: rowpress item %s unknown\n", item.c_str());
            return 2;
        }
        bool series = f.size() > 4 && f[4] == "series";
        if (!series && phase != "np")
            at += num(1, 0);
        int up = phase == "tap" ? 50 : phase == "up" || phase == "cancel" ? 150 : phase == "capture" ? 120 : -1;
        auto pt = std::make_shared<std::pair<fx, fx>>(0, 0);
        bool kept = item == "quickplay" || item == "quickplayr" || item == "qpplaying" || item == "qpplayingbox" ||
                    item == "jump" || item == "jumpsearch";
        bool by_key = item == "hubletterfocus";
        auto touch = [&app, pt, kept, by_key](Ev k, int t) {
            if (by_key) {
                if (k == Ev::TouchDown || k == Ev::TouchUp)
                    app.event({k == Ev::TouchDown ? Ev::SelectDown : Ev::SelectUp, t}, t);
                return;
            }
            Event e{k, t, pt->first, pt->second};
            app.event(kept ? std_event(e) : e, t);
        };
        if (phase != "rest")
            acts.push_back({at, [&app, where, pt, touch, on_land](int t) {
                                where(pt->first, pt->second);
                                if (on_land)
                                    app.shot_leave_restart();
                                touch(Ev::TouchDown, t);
                            }});
        if (phase == "cancel")
            acts.push_back({at + 50, [pt, touch](int t) {
                                pt->second += fx_int(40);
                                touch(Ev::TouchMove, t);
                            }});
        if (phase == "pan")
            for (int k = 1; k <= 4; k++)
                acts.push_back({at + 34 + 16 * k, [pt, touch](int t) {
                                    pt->first -= fx_int(20);
                                    touch(Ev::TouchMove, t);
                                }});
        if (phase == "capture")
            acts.push_back({at + 50, [pt, touch](int t) {
                                pt->first -= fx_int(30);
                                touch(Ev::TouchMove, t);
                            }});
        if (up >= 0)
            acts.push_back({at + up, [touch](int t) { touch(Ev::TouchUp, t); }});
        end = at + (phase == "rest" ? 0 : phase == "down" ? 50 : phase == "held" ? 150 : phase == "up" ? 650 : 200);
        if (phase == "cancel" || phase == "pan" || phase == "capture" || series)
            end = at + (series ? num(1, 0) : phase == "pan" ? 250 : 100);
        if (phase == "np") {
            int open = at + 150, back = 1500, land = open + 1250;
            land += (kStep - (land + back) % kStep) % kStep;
            acts.push_back({open, [&app](int t) { app.open_now_playing(t); }});
            acts.push_back({open, [&app, back](int) { app.shot_np_return_after(back); }});
            acts.push_back({open + 50, [touch](int t) { touch(Ev::TouchUp, t); }});
            std_tap(land - 50, fx_int(120), tok::npTitleY);
            end = land + back + num(1, 0);
        }
    } else if (kind == "press") {
        std::string item = f.size() > 2 ? f[2] : "header", phase = f.size() > 3 ? f[3] : "held";
        int at = 0;
        std::function<void(fx&, fx&)> where;
        auto settings = [&]() {
            int a = knob(1000, 5) + 120;
            key(a, Ev::KnobSelect);
            return a + 1800;
        };
        auto row = [](fx& x, fx& y) {
            x = canvas_w() / 2;
            y = tok::page_contentTop + sz().settingsPitch * 3 / 2;
        };
        if (item == "header" || item == "pivot") {
            enter_hub(kArtistPivot);
            at = 3000;
            if (item == "header")
                where = [](fx& x, fx& y) {
                    x = fx_int(40);
                    y = fx_int(20);
                };
            else
                where = [&app](fx& x, fx& y) {
                    x = fx_div(fx_int((app.hub().chrome().pivot_x64(1) >> 6) + 4), ppu());
                    y = (tok::pivotTop + tok::pivotBottom) / 2;
                };
        } else if (item == "home") {
            seed("");
            at = 1000;
            where = [](fx& x, fx& y) {
                x = home_lay().text_x + fx_int(20);
                y = home_lay().first - tok::homeBarTop + home_lay().pitch * 3 / 2;
            };
        } else if (item == "setting") {
            at = settings();
            where = row;
        } else if (item == "eq") {
            at = settings();
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::Eq, t); }});
            key(at + 20, Ev::KnobSelect);
            at += 1800;
            where = row;
        } else if (item == "dialog") {
            enter_hub(kArtistPivot);
            acts.push_back({2600, [&app](int t) { app.open_sheet(t); }});
            at = 3600;
            where = [&app](fx& x, fx& y) {
                x = canvas_w() / 2;
                y = 0;
                while (y < canvas_h() && app.menu().hit(y) != 1)
                    y += fx_int(1);
            };
        } else if (item == "volexit") {
            seed("");
            key(1000, Ev::PlayHold);
            at = 2000;
            where = [](fx& x, fx& y) {
                x = tok::vol_exitX;
                y = tok::vol_exitY;
            };
        } else {
            fprintf(stderr, "funeos: press item %s unknown\n", item.c_str());
            return 2;
        }
        bool series = f.size() > 4 && f[4] == "series";
        if (!series)
            at += num(1, 0);
        auto pt = std::make_shared<std::pair<fx, fx>>(0, 0);
        acts.push_back({at, [&app, where, pt](int t) {
                            where(pt->first, pt->second);
                            app.event({Ev::TouchDown, t, pt->first, pt->second}, t);
                        }});
        if (phase == "up")
            acts.push_back({at + 150, [&app, pt](int t) { app.event({Ev::TouchUp, t, pt->first, pt->second}, t); }});
        end = series ? at + num(1, 0) : at + (phase == "down" ? 50 : phase == "held" ? 150 : 170);
    } else if (kind == "selkey") {
        if (!board::kHasNav) {
            fprintf(stderr, "funeos: selkey needs the select key\n");
            return 2;
        }
        std::string hs = f.size() > 2 ? f[2] : "";
        int hold = num(2, 300), hold_max = (int)(tok::input_keyHoldMs >> kFxBits) - 1;
        if (hs.find_first_not_of("0123456789") != std::string::npos || hold < 1 || hold > hold_max) {
            fprintf(stderr, "funeos: selkey hold %s, want 1 to %d\n", hs.c_str(), hold_max);
            return 2;
        }
        enter_hub(kSongPivot);
        int at = knob(2600, 3) + 400, up = at + hold, act = up + (int)(tok::input_knobDoubleMs >> kFxBits);
        acts.push_back({at, [&app](int t) { app.event({Ev::SelectDown, t}, t); }});
        acts.push_back({up, [&app, at](int t) {
                            app.event({Ev::SelectUp, t, 0, 0, Src::Board, false, -1, false, at}, t);
                        }});
        acts.push_back({act, [&app, at, up](int t) {
                            app.event({Ev::Play, t, 0, 0, Src::Board, false, up, false, at}, t);
                        }});
        end = at + num(1, 0);
#ifndef FD_ALSA
    } else if (kind == "npartist" || kind == "nphour") {
        int at = now_playing(kAlbumPivot, 1) + 1000;
        bool hour = kind == "nphour";
        acts.push_back(
            {at, [&app, hour](int) { app.shot_np_view(hour ? "" : "Wayfare, Ray-K (Tomes)", hour ? 3601000 : 0); }});
        end = at + num(1, 1000);
    } else if (kind == "npalbum") {
        std::string how = f.size() > 2 ? f[2] : "", album = f.size() > 3 && !f[3].empty() ? f[3].substr(1) : "";
        bool nav = how == "titlenav", next = nav || how == "titlenext", title = how == "title" || next;
        if ((how != "clear" && how != "cut" && !title) || album.empty()) {
            fprintf(stderr, "funeos: npalbum wants npalbum:MS:clear|cut:@ALBUM or "
                            "npalbum:MS:title|titlenext|titlenav:@TITLE\n");
            return 2;
        }
        if (nav) {
            Prefs pr = shot_prefs.get();
            pr.nav_bar = true;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        }
        std::replace(album.begin(), album.end(), '_', ' ');
        int at = now_playing(kAlbumPivot, 1) + 1000;
        acts.push_back({at, [&app, album, title, next](int) {
                            NowPlaying& np = app.shot_now_playing();
                            title ? np.shot_text(album, album, next) : np.shot_album(album);
                        }});
        end = at + num(1, 1000);
        acts.push_back({end - 50, [&app, &broken, how, title](int) {
                            if (!title && app.now_playing().shot_album_cut() != (how == "cut")) {
                                fprintf(stderr, "funeos: npalbum: the album is not %s at the ring\n", how.c_str());
                                broken = true;
                            }
                        }});
#endif
    } else if (kind == "npone") {
        int at = now_playing(kAlbumPivot, 1) + 1000;
        std_tap(at, np_lay().ring_x[1], np_lay().slot_y[1]);
        std_tap(at + 700, np_lay().ring_x[1], np_lay().slot_y[1]);
        end = at + 750 + num(1, 0);
#ifndef FD_ALSA
    } else if (kind == "npstrip") {
        Prefs pr = shot_prefs.get();
        pr.nav_bar = true;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
        int at = now_playing(kAlbumPivot, 1) + 1000;
        acts.push_back({at, [&app](int t) { app.shot_nav_strip(t); }});
        end = at + num(1, 0);
#endif
    } else if (kind == "nptitle" || kind == "npswap") {
        int at = now_playing(kAlbumPivot, 1) + 1000;
        if (kind == "nptitle") {
            std_ev(at, Ev::TouchDown, np_lay().text_x + fx_int(106), np_lay().title_y - fx_int(8));
            end = at + num(1, 1000);
        } else {
            std_tap(at, np_lay().ring_x[1], np_lay().slot_y[1]);
            std_tap(at + 600, np_lay().ring_x[1], np_lay().slot_y[1]);
            end = at + 650 + num(1, 0);
        }
#ifndef FD_ALSA
    } else if (kind == "npline") {
        std::string how = f.size() > 2 ? f[2] : "artist";
        bool album = how.rfind("album", 0) == 0;
        std::string act = how.substr(std::min(how.size(), strlen(album ? "album" : "artist")));
        if ((!album && how.rfind("artist", 0) != 0) ||
            (!act.empty() && act != "hold" && act != "go" && act != "back" && act != "key" && act != "many")) {
            fprintf(stderr, "funeos: npline needs artist or album, alone or with hold, go, back, key or many\n");
            broken = true;
        }
        int at = now_playing(kAlbumPivot, 1) + 1000;
        if (act == "many") {
            uint32_t t = 0, n = snap ? snap->tracks() : 0;
            while (t < n && snap->track_artists_end(t) - snap->track(t).artist_first < 2)
                t++;
            if (t == n) {
                fprintf(stderr, "funeos: no song with two artists\n");
                broken = true;
            } else {
                acts.push_back({at, [&player, t](int) { player.play({t}, 0, PlayIntent::InOrder); }});
            }
            at += 1000;
        }
        fx x = tok::npTextX + fx_int(40), y = (album ? tok::npAlbumY : tok::npArtistY) - fx_int(6);
        if (act.empty()) {
            std_ev(at, Ev::TouchDown, x, y);
        } else if (act == "hold") {
            std_ev(at, Ev::TouchDown, x, y);
            std_ev(at + 900, Ev::TouchUp, x, y);
        } else {
            std_tap(at, x, y);
            at += 50;
        }
        if (act == "key")
            key(at + 300, Ev::VolUp);
        if (act == "back") {
            at += 3000;
            key(at, Ev::KnobDouble);
        }
        end = at + num(1, 1000);
#endif
    } else if (kind.rfind("bt", 0) == 0) {
        app.set_bt(&shot_bt_send);
        int ms = num(1, 500);
        auto model = [&](int at, std::vector<std::string> fl) {
            acts.push_back({at, [&app, fl](int t) { shot_model(app, fl, t); }});
        };
        auto rest = [&](size_t from) { return std::vector<std::string>(f.size() > from ? f.begin() + (long)from : f.end(), f.end()); };
        auto has = [&](const std::vector<std::string>& v, const char* x) { return std::find(v.begin(), v.end(), x) != v.end(); };
        if (kind == "bt" || kind == "btsheet") {
            std::string pv = f.size() > 2 ? f[2] : "phone";
            int pivot = pv == "pairing" ? 1 : pv == "headphones" ? 2 : pv == "settings" ? 4 : 0;
            std::vector<std::string> fl = rest(3);
            if (kind == "btsheet") {
                pivot = 2;
                fl = {"headphones"};
            }
            if (has(fl, "bluetooth")) {
                fl.push_back("headphones");
                Prefs pr = shot_prefs.get();
                pr.bt_audio = !has(fl, "off");
                shot_prefs.set(pr, 0);
                app.set_prefs(&shot_prefs);
            }
            model(0, has(fl, "pulse") ? std::vector<std::string>{"none"} : fl);
            if (has(fl, "jackin"))
                acts.push_back({0, [&app](int t) { app.jack_edge(JackState::In, t); }});
            if (has(fl, "nooutput"))
                acts.push_back({0, [&player](int) { player.shot_no_output(true); }});
            if (has(fl, "aptx") || has(fl, "ldac")) {
                Prefs pr = shot_prefs.get();
                if (has(fl, "aptx"))
                    pr.bt_codec = BtCodec::Aptx;
                if (has(fl, "ldac"))
                    pr.bt_codec_headphones = BtCodec::Ldac;
                shot_prefs.set(pr, 0);
                app.set_prefs(&shot_prefs);
            }
            bt_row();
            if (has(fl, "t5")) {
                acts.push_back({2400, [&app](int t) { app.bt_page().open(0, t); }});
                acts.push_back({2600, [&app, pivot](int t) { app.bt_page().switch_pivot(pivot, t); }});
                end = 2600 + ms;
            } else {
                acts.push_back({2400, [&app, pivot](int t) { app.bt_page().open(pivot, t); }});
                end = 2400 + ms;
            }
            if (has(fl, "pulse")) {
                std::vector<std::string> on = fl;
                on.erase(std::remove(on.begin(), on.end(), std::string("pulse")), on.end());
                model(2600, on);
                end = 2600 + ms;
            }
            if (pivot == 4 && has(fl, "edit")) {
                if (has(fl, "headphones") && !has(fl, "bluetooth"))
                    key(2560, Ev::KnobCw);
                key(2600, Ev::KnobSelect);
                key(2740, Ev::KnobCw);
                end = 2740 + ms;
            }
            if (has(fl, "row")) {
                knob(2600, 1);
                end = 2720 + ms;
            }
            if (has(fl, "ccw")) {
                key(2600, Ev::KnobCcw);
                end = 2600 + ms;
            }
            if (has(fl, "tap")) {
                tap(2600, fx_int(60), tok::page_contentTop + fx_int(12));
                end = 2650 + ms;
            }
            if (has(fl, "codeneeded")) {
                acts.push_back({2600, [&app](int t) {
                                    BtEvent e;
                                    e.type = BtEvent::CodeNeeded;
                                    e.path = bt_path("AA:BB:CC:00:00:02");
                                    app.bt_event(e, t);
                                }});
                end = 2600 + ms;
            }
            if (has(fl, "waits")) {
                acts.push_back({2600, [&app](int t) {
                                    BtEvent e;
                                    e.type = BtEvent::PhoneWaits;
                                    e.path = bt_path("AA:BB:CC:00:00:01");
                                    app.bt_event(e, t);
                                }});
                end = 2600 + ms;
            }
            if (has(fl, "pickagain")) {
                acts.push_back({2600, [&app](int t) {
                                    BtEvent e;
                                    e.type = BtEvent::PickAgain;
                                    e.path = bt_path("AA:BB:CC:00:00:02");
                                    e.value = "Pixel 8";
                                    app.bt_event(e, t);
                                }});
                end = 2600 + ms;
            }
            if (has(fl, "codecrefused")) {
                acts.push_back({2600, [&app](int t) {
                                    BtEvent e;
                                    e.type = BtEvent::CodecRefused;
                                    e.path = bt_path("BB:BB:BB:00:00:01");
                                    e.value = "ldac";
                                    app.bt_event(e, t);
                                }});
                end = 2600 + ms;
            }
            if (has(fl, "audiofailed")) {
                acts.push_back({2600, [&app](int t) {
                                    BtEvent e;
                                    e.type = BtEvent::AudioFailed;
                                    e.path = bt_path("BB:BB:BB:00:00:01");
                                    app.bt_event(e, t);
                                }});
                end = 2600 + ms;
            }
            if (has(fl, "rowsheet")) {
                fx hx = fx_int(120);
                acts.push_back({2600, [&app, hx](int t) {
                                    fx hy = app.bt_page().phones_top() + sz().rowHeight / 2;
                                    app.event({Ev::TouchDown, t, hx, hy}, t);
                                }});
                end = 2600 + (int)(tok::input_keyHoldMs >> kFxBits) + ms;
            }
            if (has(fl, "unkept") || has(fl, "nowatch")) {
                BtEvent nf;
                nf.type = BtEvent::PairFailed;
                nf.window = BtWindow::Receiver;
                if (has(fl, "unkept"))
                    nf.path = bt_path("AA:BB:CC:00:00:02");
                nf.value = has(fl, "unkept") ? "pairing blocked" : "pairing unavailable";
                acts.push_back({2600, [&app, nf](int t) { app.bt_event(nf, t); }});
                end = 2600 + ms;
            }
            if (has(fl, "code") || has(fl, "nocode") || has(fl, "refused")) {
                BtEvent cf;
                cf.type = BtEvent::Confirm;
                cf.token = 7;
                cf.passkey = has(fl, "nocode") ? 0 : 42719;
                cf.code = !has(fl, "nocode");
                cf.window = BtWindow::Receiver;
                cf.replaces = has(fl, "replaces");
                cf.path = bt_path("AA:BB:CC:00:00:02");
                cf.value = has(fl, "story") ? story_peer("fune r1", "fune v1")
                           : has(fl, "long")  ? "An Extremely Long Phone Name That Keeps Going Past The Second Line Of The "
                                                "Pairing Dialog Box"
                                              : "Galaxy S24";
                acts.push_back({2600, [&app, cf](int t) { app.bt_event(cf, t); }});
                end = 2600 + ms;
                if (has(fl, "refused")) {
                    BtEvent again = cf;
                    again.token = 8;
                    acts.push_back({2900, [&app, again](int t) { app.bt_event(again, t); }});
                    tap(3000, fx_int(120), fx_int(20));
                    end = 3050 + ms;
                }
                if (has(fl, "cancel")) {
                    BtEvent gone;
                    gone.type = BtEvent::ConfirmEnd;
                    gone.token = cf.token;
                    gone.path = cf.path;
                    gone.value = "cancelled";
                    acts.push_back({3000, [&app, gone](int t) { app.bt_event(gone, t); }});
                    end = 3000 + ms;
                }
                if (has(fl, "yes")) {
                    std::vector<std::string> base = {"two", has(fl, "active") ? "active" : "last"};
                    if (has(fl, "story"))
                        base.push_back("story");
                    auto with = [base](std::vector<std::string> add) {
                        add.insert(add.begin(), base.begin(), base.end());
                        return add;
                    };
                    key(3000, Ev::KnobCcw);
                    key(3150, Ev::KnobSelect);
                    if (!has(fl, "notsaved"))
                        model(3200, with({"bonding"}));
                    end = 3200 + ms;
                    if (has(fl, "bond") || has(fl, "nobond")) {
                        BtEvent e;
                        e.type = has(fl, "bond") ? BtEvent::Paired : BtEvent::PairFailed;
                        e.path = cf.path;
                        e.headset = has(fl, "sink");
                        if (has(fl, "notsaved"))
                            e.value = "pairing not saved";
                        std::vector<std::string> after = {"two", "last", "picked"};
                        if (has(fl, "nobond"))
                            after = with({"unbonded"});
                        else if (has(fl, "sink"))
                            after = with({"sink"});
                        else if (has(fl, "story"))
                            after.insert(after.end(), {"story", "connecting"});
                        if (!has(fl, "notsaved"))
                            model(3700, after);
                        acts.push_back({3710, [&app, e](int t) { app.bt_event(e, t); }});
                        end = 3710 + ms;
                    }
                    if (has(fl, "sink") && has(fl, "bond")) {
                        std::vector<std::string> hp = {"headphones", "empty", "two", "sink"};
                        if (has(fl, "story"))
                            hp.push_back("story");
                        auto plus = [hp](const char* f) {
                            std::vector<std::string> v = hp;
                            v.push_back(f);
                            return v;
                        };
                        model(3720, plus("roleswitch"));
                        end = 3720 + ms;
                        if (has(fl, "hconn") || has(fl, "hlink")) {
                            model(4500, plus("sinkconn"));
                            end = 4500 + ms;
                        }
                        if (has(fl, "hlink")) {
                            model(5000, plus("linked"));
                            end = 5000 + ms;
                        }
                    }
                    if (has(fl, "link")) {
                        std::vector<std::string> linked = {"two", "last", "picked", "linked"};
                        if (has(fl, "story"))
                            linked.push_back("story");
                        model(4200, linked);
                        end = 4200 + ms;
                    }
                }
            }
            if (has(fl, "found") && (has(fl, "bond") || has(fl, "nobond"))) {
                BtEvent e;
                e.type = has(fl, "bond") ? BtEvent::Paired : BtEvent::PairFailed;
                e.path = bt_path("CE:CC:CC:00:00:01");
                if (has(fl, "rejected"))
                    e.value = "refused";
                else if (has(fl, "noanswer"))
                    e.value = "did not answer";
                std::vector<std::string> next = has(fl, "bond")
                                                    ? std::vector<std::string>{"headphones", "idle", "found", "bonded"}
                                                    : std::vector<std::string>{"headphones", "open", "found", "failed"};
                if (has(fl, "story"))
                    next.push_back("story");
                model(2700, next);
                acts.push_back({2710, [&app, e](int t) { app.bt_event(e, t); }});
                end = 2710 + ms;
                if (has(fl, "link")) {
                    next.push_back("linked");
                    model(3200, next);
                    end = 3200 + ms;
                }
            }
            if (kind == "btsheet") {
                fx hx = fx_int(120), hy = tok::page_contentTop + fx_int(40 + 20);
                acts.push_back({2600, [&app, hx, hy](int t) { app.event({Ev::TouchDown, t, hx, hy}, t); }});
                end = 2600 + (int)(tok::input_keyHoldMs >> kFxBits) + ms;
            }
        } else if (kind == "btnp") {
            std::vector<std::string> fl = rest(2);
            if (!has(fl, "nostream"))
                fl.push_back("active");
            model(0, fl);
            bt_row();
            key(2600, Ev::PlayDouble);
            end = 2600 + ms;
            if (has(fl, "keys")) {
                key(4200, Ev::PlayHold);
                end = 5400 + ms;
            }
        } else if (kind == "btvar") {
            app.force_bt_scope(true);
            std::string how = f.size() > 2 ? f[2] : "", form = f.size() > 3 ? f[3] : "";
            bool mid = how == "stay" && form == "mid", back = how == "back";
            if (form == "nav") {
                Prefs pr = shot_prefs.get();
                pr.nav_bar = true;
                shot_prefs.set(pr, 0);
                app.set_prefs(&shot_prefs);
            }
            if (how == "out" || how == "stay" || back)
                model(0, {"active"});
            int at = now_playing(kAlbumPivot, 1) + (back ? 3000 : 1000);
#ifndef FD_ALSA
            if (form == "lyrics")
                acts.push_back({at - 500, [&app](int) { app.shot_lyrics(shot_lyric("short"), true); }});
            if (form == "toast")
                acts.push_back({at - 200, [&app](int t) { app.shot_toast(t, "toast", "shown across the switch"); }});
#endif
            if (back)
                acts.push_back({at, [&player](int) { player.resume(); }});
            if (how == "in" || back)
                model(at, {back ? "paused" : "active"});
            if (how == "out")
                model(at, {});
            if (mid)
                model(at + 450, {"active"});
            if (how == "in" && form == "move")
                model(at, {"active", "paused", "shuffle", "one"});
            end = at + ms;
        } else if (kind == "btwired") {
            model(0, {"headphones", "active"});
            acts.push_back({0, [&app](int t) { app.jack_edge(JackState::Out, t); }});
            int at = now_playing(kAlbumPivot, 1) + 1000;
            acts.push_back({at - 500, [&app](int) { app.set_bt_sending(true); }});
            acts.push_back({at, [&app](int t) {
                                app.jack_edge(JackState::In, t);
                                app.set_bt_sending(false);
                            }});
            end = at + (int)kJackSettleMs + ms;
        } else if (kind == "bttoast") {
            app.force_bt_scope(true);
            model(500, {"last"});
            model(1000, {"active"});
            end = 1000 + ms;
        } else if (kind == "btwrong") {
            model(500, {"headphones"});
            acts.push_back({1000, [&app](int t) {
                                BtEvent e;
                                e.type = BtEvent::WrongRole;
                                e.path = bt_path("AA:BB:CC:00:00:01");
                                app.bt_event(e, t);
                            }});
            end = 1000 + ms;
        } else if (kind == "btguard") {
            std::string how = f.size() > 2 ? f[2] : "";
            bool hp = how == "headphones";
            auto pull = [&](int at) {
                fx x = canvas_w() / 2;
                const fx ys[] = {fx_int(8), fx_int(40), fx_int(90)};
                for (int i = 0; i < 3; i++)
                    acts.push_back({at + i * 20, [&app, x, y = ys[i], i](int t) {
                                        app.event({i ? Ev::TouchMove : Ev::TouchDown, t, x, y}, t);
                                    }});
                acts.push_back({at + 60, [&app, x, y = ys[2]](int t) { app.event({Ev::TouchUp, t, x, y}, t); }});
                return at + 860;
            };
            auto tile = [&](int at, int item) {
                for (int i = 0; i < 2; i++)
                    acts.push_back({at + i * 50, [&app, item, i](int t) {
                                        fx cx = 0, cy = 0;
                                        if (app.pulldown().center(item, cx, cy))
                                            app.event({i ? Ev::TouchUp : Ev::TouchDown, t, cx, cy}, t);
                                    }});
                return at + 50;
            };
            model(0, hp                  ? std::vector<std::string>{"headphones"}
                     : how == "settings" ? std::vector<std::string>{"last"}
                     : how == "np"       ? std::vector<std::string>{"active"}
                                         : std::vector<std::string>{});
            bt_row();
            acts.push_back({2400, [&app, hp](int t) { app.bt_page().open(hp ? BtPage::Headphones : BtPage::Phone, t); }});
            if (how == "toast") {
                acts.push_back({2600, [&app](int t) { app.event({Ev::TouchDown, t, fx_int(120), fx_int(250)}, t); }});
                key(2650, Ev::KnobDouble);
                end = 2650 + ms;
            } else if (how == "settings") {
                app.set_sys(&shot_sys);
                int at = tile(pull(2600), PullDown::Brightness) + 1500;
                key(at, Ev::KnobDouble);
                at += 1500;
                acts.push_back(
                    {at, [&app](int t) { app.settings_page().switch_pivot((int)SettingsPage::Pivot::Connect, t); }});
                at += 1200;
                model(at, {});
                at += 400;
                acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::UsbMode, t); }});
                key(at + 20, Ev::KnobSelect);
                at += 600;
                key(at, Ev::KnobCw);
                key(at + 20, Ev::KnobCw);
                if (board::kUsbDac)
                    key(at + 40, Ev::KnobCw);
                key(at + 200, Ev::KnobSelect);
                end = at + 200 + ms;
            } else if (how == "np") {
                int at = tile(pull(2600), PullDown::Track) + 2000;
                end = tile(pull(at), PullDown::Brightness) + ms;
            } else {
                tap(2600, fx_int(40), fx_int(20));
                end = 2650 + ms;
            }
        } else if (kind == "bteq") {
            std::vector<std::string> fl = rest(2);
            model(0, has(fl, "headphones") ? std::vector<std::string>{"headphones"} : std::vector<std::string>{});
            bt_row();
            std::string how;
            for (const char* m : {"custom", "band", "edit", "file", "save", "saved", "delete", "rename", "goff", "graphic", "gband",
                                  "gtop", "gpreset"})
                if (has(fl, m))
                    how = m;
            int at = 2600;
            if (has(fl, "stage") || has(fl, "correction")) {
                if (has(fl, "correction")) {
                    std::string path = dirs.data + "/eq/HD 800 S.txt";
                    const std::string text = "Preamp: -3.0 dB\nFilter 1: ON PK Fc 2400 Hz Gain -3.0 dB Q 1.41\n";
                    write_atomic(path, text.data(), text.size());
                    acts.push_back({2300, [&app, path](int t) {
                                        EqStore& st = app.eq_store();
                                        st.relist(true);
                                        while (st.listing()) {
                                            usleep(1000);
                                            app.tick(t);
                                        }
                                        std::string id = st.headset();
                                        st.set_headset("", t);
                                        st.set_profile(kEqSlots - 1, path, t);
                                        st.set_headset(id, t);
                                        app.shot_eq_changed(t);
                                    }});
                }
                acts.push_back({2400, [&app](int t) { app.bt_page().open(BtPage::Eq, t); }});
                key(at, Ev::KnobCcw);
                if (!has(fl, "up"))
                    key(at + 100, Ev::KnobSelect);
                if (has(fl, "sheet"))
                    key(at + 200, Ev::KnobSelect);
                if (has(fl, "down")) {
                    key(at + 200, Ev::KnobCw);
                    key(at + 300, Ev::KnobCw);
                }
                at += 600;
            } else if (has(fl, "t5")) {
                acts.push_back({2400, [&app](int t) { app.bt_page().open(BtPage::Headphones, t); }});
                acts.push_back({at, [&app](int t) { app.bt_page().switch_pivot(BtPage::Eq, t); }});
            } else {
                acts.push_back({2400, [&app](int t) { app.bt_page().open(BtPage::Eq, t); }});
                if (has(fl, "type"))
                    at = eq_type(at, "sheet", [&app] { return &app.bt_page().eq_pane(); });
                else
                    at = eq_walk(at, how, [&app] { return app.bt_page().eq_pane().output(); });
            }
            end = at + ms;
        } else if (kind == "bthome") {
            model(500, rest(2));
            end = 1000 + ms;
        } else if (kind == "btvol") {
            model(0, {"active"});
            acts.push_back({1000, [&app](int t) {
                                BtEvent e;
                                e.type = BtEvent::Volume;
                                app.bt_event(e, t);
                            }});
            end = 1000 + ms;
        } else if (kind == "btpair") {
            std::string how = f.size() > 2 ? f[2] : "idle";
            Prefs pr = shot_prefs.get();
            pr.companion = true;
            if (std::find(f.begin(), f.end(), "off10") != f.end())
                pr.screen_off_s = 10;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
            app.set_sys(&shot_sys);
            bool ask = how == "ask" || how == "ringask" || how == "ringclose";
            bool own_long = std::find(f.begin(), f.end(), "longown") != f.end();
            auto pair_model = [&](int at, bool open, bool off, bool bound) {
                acts.push_back({at, [&app, open, off, bound, ask, own_long](int t) {
                                    BtModel m = ask ? shot_bt({"headphones", "active", "running"}, t)
                                                    : shot_bt({"none"}, t);
                                    if (own_long)
                                        m.alias = "An Extremely Long Player Name That Clips";
                                    m.companion = true;
                                    m.off = off;
                                    if (open) {
                                        m.window = BtWindow::Companion;
                                        m.window_end = t + 87000;
                                    }
                                    if (bound) {
                                        BtDevice d;
                                        d.address = "AA:BB:CC:00:00:02";
                                        d.path = bt_path(d.address);
                                        d.alias = "Pixel 9";
                                        d.paired = d.trusted = d.connected = true;
                                        d.uuids = {kBtSourceUuid};
                                        m.devices.push_back(d);
                                        m.companion_phone = d.path;
                                    }
                                    app.bt_model(m, t);
                                }});
            };
            pair_model(0, false, false, false);
            int at = knob(1000, 5) + 120;
            key(at, Ev::KnobSelect);
            at += 1800;
            acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::CompanionPair, t); }});
            key(at + 20, Ev::KnobSelect);
            at += 1800;
            BtEvent cf;
            cf.type = BtEvent::Confirm;
            cf.token = 7;
            cf.passkey = 42719;
            cf.path = bt_path("AA:BB:CC:00:00:02");
            cf.value = "Pixel 9";
            if (how == "open" || how == "code" || how == "refused" || how == "yes") {
                pair_model(at, true, false, false);
                at += 200;
            }
            if (how == "code" || how == "yes") {
                acts.push_back({at, [&app, cf](int t) { app.bt_event(cf, t); }});
                at += 200;
                if (how == "yes") {
                    key(at + 300, Ev::KnobCcw);
                    key(at + 450, Ev::KnobSelect);
                    acts.push_back({at + 500, [&app, cf](int t) {
                                        BtModel m = shot_bt({"none"}, t);
                                        m.companion = true;
                                        m.window = BtWindow::Companion;
                                        m.window_end = t + 87000;
                                        m.approved = cf.path;
                                        app.bt_model(m, t);
                                    }});
                    at += 500;
                }
            } else if (how == "refused") {
                acts.push_back({at, [&app](int t) { app.sys_event({SysEvent::UsbDialog}, t); }});
                acts.push_back({at + 600, [&app, cf](int t) { app.bt_event(cf, t); }});
                tap(at + 700, fx_int(120), fx_int(20));
                at += 750;
            } else if (how == "paired" || how == "connected") {
                pair_model(at, false, false, true);
                acts.push_back({at + 10, [&app](int t) {
                                    BtEvent e;
                                    e.type = BtEvent::Paired;
                                    e.path = bt_path("AA:BB:CC:00:00:02");
                                    app.bt_event(e, t);
                                    e.type = BtEvent::Rebind;
                                    app.bt_event(e, t);
                                }});
                if (how == "connected")
                    acts.push_back({at + 1000, [&app](int t) { app.pair_page().hello(t); }});
                at += how == "connected" ? 1000 : 10;
            } else if (how == "off") {
                pair_model(at, false, true, false);
            } else if (how == "ringask" || how == "ringclose") {
                key(at, Ev::KnobCcw);
                key(at + 120, Ev::KnobSelect);
                at += 1920;
                auto touch = [&app](Ev k, int t) {
                    fx y = kPairRingY + fx_div(fx_int(app.pair_page().pairing().ring_dy()), ppu());
                    app.event({k, t, canvas_w() / 2, y}, t);
                };
                acts.push_back({at, [touch](int t) { touch(Ev::TouchDown, t); }});
                acts.push_back({at + 50, [touch](int t) { touch(Ev::TouchUp, t); }});
                at += 50;
                if (how == "ringclose") {
                    key(at + 500, Ev::KnobSelect);
                    at += 500 + (tok::motion_dialogHide >> kFxBits);
                }
            }
            end = at + ms;
        } else {
            fprintf(stderr, "funeos: bluetooth shot %s unknown\n", kind.c_str());
            return 2;
        }
    } else if (kind == "linktoast") {
        app.set_bt(&shot_bt_send);
        std::vector<std::string> fl(f.size() > 2 ? f.begin() + 2 : f.end(), f.end());
        auto has = [&fl](const char* w) { return std::find(fl.begin(), fl.end(), w) != fl.end(); };
        std::string path = bt_path("AA:BB:CC:00:00:01");
        std::string alias = has("long") ? "An Extremely Long Phone Name That Clips"
                            : has("cjk") ? "山田のスマートフォン"
                            : has("rtl") ? "הטלפון של דנה"
                                         : "";
        bool up = !has("down");
        int at = has("np") ? now_playing(kAlbumPivot, 1) + 500 : 500;
        acts.push_back({at, [&app, path, alias](int t) {
                            BtModel m = shot_bt({"headphones"}, t);
                            m.companion = true;
                            m.companion_phone = path;
                            for (BtDevice& d : m.devices)
                                if (d.path == path && !alias.empty())
                                    d.alias = alias;
                            app.bt_model(m, t);
                        }});
        if (!up)
            acts.push_back({at + 100, [&app, path](int t) { app.link_live(path, false, t); }});
        acts.push_back({at + 500, [&app, path, up](int t) { app.link_live(up ? path : std::string(), false, t); }});
        end = at + 500 + num(1, 500);
    } else if (kind == "phonenp") {
        app.set_bt(&shot_bt_send);
        std::vector<std::string> fl(f.size() > 2 ? f.begin() + 2 : f.end(), f.end());
        auto has = [&fl](const char* w) { return std::find(fl.begin(), fl.end(), w) != fl.end(); };
        std::vector<std::string> bt = {"headphones"};
        if (has("long"))
            bt.push_back("long");
        bool cover = has("cover");
        int at = now_playing(kAlbumPivot, 1) + 500;
        acts.push_back({at, [&app, &player, &broken, bt, cover](int t) {
                            app.bt_model(shot_bt(bt, t), t);
                            TrackView v;
                            v.path = "phone:AABBCC000001/1";
                            v.title = "Glass Weather";
                            v.artist = "Morrow Lane";
                            v.artists = {v.artist};
                            v.album = "Small Hours";
                            v.dur_ms = 214000;
                            v.tagged = true;
                            std::string art = cover ? phone_art_path(app.card_dir(), "AABBCC000001", "shotcover") : "";
                            std::vector<uint8_t> b;
                            if (cover && (art.empty() || !read_file(env("FUNEOS_SHOT_PHONE_ART", ""), b, 1 << 20) ||
                                          !mkdirs(dir_of(art)) || !write_atomic(art, b.data(), b.size()))) {
                                fprintf(stderr, "funeos: shot phone cover %s not written\n", art.c_str());
                                broken = true;
                            } else if (cover) {
                                v.art = "shotcover";
                            }
                            player.play({player.remote().add(RemoteKind::Phone, v)}, 0, PlayIntent::InOrder);
                        }});
        if (has("buffering"))
            acts.push_back({at + 300, [&player](int) { player.shot_buffering(true); }});
#ifndef FD_ALSA
        if (has("toast"))
            acts.push_back({at + 1500, [&app](int t) { app.shot_toast(t, "phone tracks", "headphone jack only"); }});
#endif
        end = at + 1500 + num(1, 500);
    } else if (kind == "kb") {
        std::vector<std::string> fl(f.size() > 2 ? f.begin() + 2 : f.end(), f.end());
        auto flag = [&fl](const char* w) { return std::find(fl.begin(), fl.end(), w) != fl.end(); };
        std::string how = fl.empty() ? "empty" : fl[0];
        app.set_dev_keyboard(true);
        {
            Prefs pr = shot_prefs.get();
            pr.kana_keys = true;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        }
        if (flag("lime") || flag("yellow")) {
            Prefs pr = shot_prefs.get();
            pr.accent_hue = flag("lime") ? 90 : 60;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        }
        int ms = num(1, 500), at = 1600;
        bool pass = how.rfind("pass", 0) == 0;
        if (how == "row" || how == "devecho") {
            int s = knob(1000, 5) + 120;
            key(s, Ev::KnobSelect);
            s += 1800;
            acts.push_back({s, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::KeyboardTest, t); }});
            at = s + 600;
            if (how == "devecho") {
                key(at, Ev::KnobSelect);
                at = type(at + 1000, "Hello there");
                at = flick(at, Keyboard::Done, KbDir::Tap, true) + 600;
            }
            end = at + ms;
        } else {
            KbRequest r;
            bool pin = how == "pinlong";
            r.title = how == "passlong" ? "Apartment 4B Guest Network 5 GHz"
                      : pin             ? "pin for Quillfen Buds X2 (5C)"
                      : pass            ? "network key"
                                        : "keyboard test";
            r.kind = pass ? KbKind::Password : pin ? KbKind::Number : KbKind::Text;
            r.min = pass ? 8 : 1;
            if (pin)
                r.max = 16;
            if (how == "step" && flag("full"))
                r.max = fl[1].size();
            if (how == "kanadel")
                r.initial = "\u304B\u3099\u3063\u3053\u3046\u306E\u30AB\u3099\u30A4\u30C8\u3099";
            else if (how == "kanamark")
                r.initial = "\u304B\u3099\u3063\u3053\u3046\u306E\u3068\u3099";
            if (how == "refused")
                r.validate = [](const std::string& s) { return s == "taken" ? std::string("name taken") : std::string(); };
            acts.push_back({1000, [&app, r](int t) { app.open_keyboard(r, t); }});
            if (how == "text")
                at = type(at, "Hello, funeos 42");
            else if (how == "long")
                at = type(at, "The quick brown fox jumps over the lazy dog 0123456789");
            else if (how == "pass" || how == "passhidden")
                at = type(at, "Correct horse 42");
            else if (how == "passshort")
                at = type(at, "abc");
            if (how == "passhidden")
                at = flick(at, Keyboard::Toggle, KbDir::Tap, true);
            if (how == "shift" || how == "lock")
                at = flick(at, Keyboard::Shift, KbDir::Tap, true);
            if (how == "lock")
                at = flick(at, Keyboard::Shift, KbDir::Tap, true);
            int pg = KbLetters;
            if (how == "symbols" || how == "sympetal" || how == "sym2")
                at = page_to(at, pg, how == "sym2" ? KbSymbols2 : KbSymbols);
            if (how == "kana" || how == "kanapetal") {
                at = page_to(at, pg, KbKana);
                at = flick(at, 8, KbDir::Down, true);
                at = flick(at, 1, KbDir::Tap, true);
                at = flick(at, 3, KbDir::Down, true);
                at = flick(at, 6, KbDir::Left, true);
                at = flick(at, Keyboard::Shift, KbDir::Tap, true);
            }
            if (how == "kanadel")
                at = flick(at, Keyboard::Delete, KbDir::Tap, true);
            if (how == "kanamark") {
                at = page_to(at, pg, KbKana);
                at = flick(at, Keyboard::Shift, KbDir::Tap, true);
            }
            if (how == "petal" || how == "sympetal" || how == "kanapetal") {
                int digit = how == "sympetal" || how == "kanapetal" ? 6 : fl.size() > 1 ? atoi(fl[1].c_str()) : 7;
                std::string dir = how == "sympetal" || how == "kanapetal" ? "left" : fl.size() > 2 ? fl[2] : "tap";
                KbDir d = dir == "left"    ? KbDir::Left
                          : dir == "up"    ? KbDir::Up
                          : dir == "right" ? KbDir::Right
                          : dir == "down"  ? KbDir::Down
                                           : KbDir::Tap;
                at = flick(at, digit, d, false);
            }
            if (how == "press" && fl.size() > 1) {
                int want = KbLetters, code = 0;
                KbDir d = KbDir::Tap;
                if (kb.key_of(fl[1] == "at" ? '@' : (unsigned char)fl[1][0], want, code, d)) {
                    at = page_to(at, pg, want);
                    at = flick(at, code, d, false);
                }
            }
            if (how == "step" && fl.size() > 1) {
                at = type(at, fl[1]);
                for (Ev k : {Ev::TouchDown, Ev::TouchUp})
                    acts.push_back({at + (k == Ev::TouchUp ? 500 : 0), [&app, &kb, k](int t) {
                                        fx x, y;
                                        if (kb.center(Keyboard::Shift, x, y))
                                            app.event(std_event({k, t, x, y}), t);
                                    }});
                at += 600;
                for (int n = fl.size() > 2 ? atoi(fl[2].c_str()) : 0; n > 0; n--)
                    at = flick(at, Keyboard::Shift, KbDir::Tap, true) + 100;
                if (flag("end"))
                    at = flick(at, Keyboard::Space, KbDir::Tap, true);
            }
            if (how == "hold" && fl.size() > 1) {
                int want = KbLetters, code = 0, cell = 0;
                KbDir d = KbDir::Tap;
                char h = fl[1] == "ask" ? '?' : fl[1] == "bang" ? '!' : fl[1][0];
                auto slide = [&](int t0, int dur, int from, int to, Ev k) {
                    int n = std::max(1, dur / kStep);
                    for (int i = 1; i <= n; i++)
                        acts.push_back({t0 + i * dur / n, [&app, &kb, &broken, from, to, i, n, k](int t) {
                                            fx x0, y0, x1, y1;
                                            if (!kb.form_point(from, x0, y0) || !kb.form_point(to, x1, y1)) {
                                                fprintf(stderr, "funeos: shot: the held key shows no cell %d\n", to);
                                                broken = true;
                                                return;
                                            }
                                            fx x = x0 + (x1 - x0) / n * i, y = y0 + (y1 - y0) / n * i;
                                            app.event(std_event({k, t, i < n ? x : x1, i < n ? y : y1}), t);
                                        }});
                    cell = to;
                };
                if (kb.key_of((unsigned char)h, want, code, d)) {
                    at = page_to(at, pg, want);
                    if (h >= 'A' && h <= 'Z')
                        at = flick(at, Keyboard::Shift, KbDir::Tap, true);
                    at = flick(at, code, d, false) + (int)(tok::input_keyHoldMs >> kFxBits) - 60;
                    slide(at + 2 * kStep, 0, 0, 0, Ev::TouchMove);
                    for (size_t i = 2; i < fl.size(); i++)
                        if (int to = atoi(fl[i].c_str()); to > 0) {
                            bool quick = flag("quick");
                            slide(at + (quick ? 2 * kStep : 400), quick ? 0 : 150, cell, to, Ev::TouchMove);
                            at += quick ? 0 : 550;
                        }
                    if (flag("up")) {
                        slide(at + 300, 0, cell, cell, Ev::TouchUp);
                        at += 300;
                    }
                }
            }
            if (how == "knob" || how == "knobpetal")
                at = knob(at, 4);
            if (how == "knobrow2")
                at = knob(at, 10);
            if (how == "knobpetal") {
                key(at, Ev::KnobSelect);
                at = knob(at + 120, 2);
            }
            if (how == "path") {
                if (kb.qwerty())
                    at = page_to(at, pg, KbKana);
                std::string pk = fl.size() > 1 ? fl[1] : "7";
                std::string pc = fl.size() > 2 ? fl[2] : "row";
                int kc = atoi(pk.c_str());
                auto spot = [&kb](int c, KbDir d, bool far, fx& x, fx& y) {
                    if (!kb.fan_point(c, d, x, y))
                        return false;
                    if (far) {
                        x = std::min(x + fx_int(58) + kHalf, canvas_w() - kOne);
                        y = std::min(y + fx_int(6412) / 100, canvas_h() - kOne);
                    }
                    return true;
                };
                auto ev = [&](int dt, Ev k, int c, KbDir d, bool far) {
                    acts.push_back({at + dt, [&app, spot, k, c, d, far](int t) {
                                        fx x, y;
                                        if (spot(c, d, far, x, y))
                                            app.event(std_event({k, t, x, y}), t);
                                    }});
                };
                auto mv = [&](int dt, KbDir a, KbDir d, bool far) {
                    for (int i = 1; i <= 9; i++) {
                        double s = i / 9.0, e = s * (2 - s);
                        acts.push_back({at + dt + i * 150 / 9, [&app, spot, kc, a, d, far, e](int t) {
                                            fx x0, y0, x1, y1;
                                            if (!spot(kc, a, false, x0, y0) || !spot(kc, d, far, x1, y1))
                                                return;
                                            fx x = x0 + (fx)((x1 - x0) * e), y = y0 + (fx)((y1 - y0) * e);
                                            app.event(std_event({Ev::TouchMove, t, x, y}), t);
                                        }});
                    }
                };
                struct Leg {
                    int dt;
                    KbDir d;
                    bool far;
                };
                std::vector<Leg> legs;
                if (pc == "row")
                    legs = {{300, KbDir::Left, false}, {1050, KbDir::Up, false}, {1700, KbDir::Right, false},
                            {2350, KbDir::Down, false}, {3000, KbDir::Left, false}, {3750, KbDir::Left, false}};
                else if (pc == "back")
                    legs = {{300, KbDir::Left, false}, {850, KbDir::Tap, false}, {1500, KbDir::Tap, false}};
                else if (pc == "far")
                    legs = {{300, KbDir::Down, false}, {850, KbDir::Down, true}, {1500, KbDir::Down, true}};
                else if (pc == "swap")
                    legs = {{300, KbDir::Up, false}, {700, KbDir::Down, false}, {1050, KbDir::Down, false}};
                else if (pc == "c")
                    legs = {{300, KbDir::Up, false}, {1050, KbDir::Up, false}};
                if (pk == "shift9") {
                    ev(0, Ev::TouchDown, Keyboard::Shift, KbDir::Tap, false);
                    ev(150, Ev::TouchUp, Keyboard::Shift, KbDir::Tap, false);
                    ev(550, Ev::TouchDown, 9, KbDir::Tap, false);
                    ev(700, Ev::TouchUp, 9, KbDir::Tap, false);
                    at += 700;
                } else if (!legs.empty()) {
                    ev(0, Ev::TouchDown, kc, KbDir::Tap, false);
                    KbDir from = KbDir::Tap;
                    for (size_t i = 0; i + 1 < legs.size(); i++) {
                        mv(legs[i].dt, from, legs[i].d, legs[i].far);
                        from = legs[i].d;
                    }
                    ev(legs.back().dt, Ev::TouchUp, kc, legs.back().d, legs.back().far);
                    at += legs.back().dt;
                }
            }
            if (how == "cycle") {
                if (kb.qwerty())
                    at = page_to(at, pg, KbKana);
                int kc = 2;
                for (int tap = 0; tap < 3; tap++) {
                    int t0 = at + tap * 350;
                    acts.push_back({t0, [&app, &kb, kc](int t) {
                                        fx x, y;
                                        if (kb.center(kc, x, y))
                                            app.event(std_event({Ev::TouchDown, t, x, y}), t);
                                    }});
                    acts.push_back({t0 + 150, [&app, &kb, kc](int t) {
                                        fx x, y;
                                        if (kb.center(kc, x, y))
                                            app.event(std_event({Ev::TouchUp, t, x, y}), t);
                                    }});
                }
                at += 2 * 350 + 150;
            }
            if (how == "discard" || how == "paircode" || how == "usb" || how == "refused")
                at = type(at, how == "refused" ? "taken" : "draft");
            if (how == "discard") {
                key(at, Ev::KnobDouble);
                at += 120;
            } else if (how == "paircode") {
                app.set_bt(&shot_bt_send);
                BtEvent cf;
                cf.type = BtEvent::Confirm;
                cf.token = 7;
                cf.passkey = 42719;
                cf.path = bt_path("AA:BB:CC:00:00:02");
                cf.value = "Pixel 9";
                acts.push_back({at, [&app, cf](int t) { app.bt_event(cf, t); }});
            } else if (how == "usb") {
                app.set_sys(&shot_sys);
                acts.push_back({at, [&app](int t) { app.sys_event({SysEvent::UsbDialog}, t); }});
            } else if (how == "refused") {
                at = flick(at, Keyboard::Done, KbDir::Tap, true);
            } else if (how == "rise") {
                at = 1000;
            } else if (how == "close") {
                key(at, Ev::KnobDouble);
            }
            end = at + ms;
        }
    } else if (kind == "keys" && f.size() > 2 && f[2].compare(0, 3, "txt") == 0) {
        std::string how = f[2];
        acts.push_back({1000, [&app, how](int t) {
                            SvcNote k;
                            k.id = "tidal";
                            k.kind = SvcNoteKind::Keys;
                            k.keys = how == "txtbad"    ? SvcKeysImport::Bad
                                     : how == "txtfail" ? SvcKeysImport::Failed
                                                        : SvcKeysImport::Saved;
                            k.n = how == "txtbad" ? 3 : how == "txtone" ? 1 : 4;
                            app.svc_note(k, t);
                        }});
        end = 1000 + num(1, 500);
    } else if (kind == "webui" && f.size() > 2 && f[2] == "address") {
        std::string w = f.size() > 3 ? f[3] : "";
        WebModel wm;
        if (!shot_web_word(w, wm)) {
            fprintf(stderr, "shot: unknown web ui word %s\n", w.c_str());
            return 2;
        }
        bool usb = w == "usb" || w == "usblong";
        bool page = w != "toast" && w != "unitlowtoast";
        if (usb || (board::kUsbWeb && w == "starting") || w == "toast") {
            shot_sys.web_up = true;
            shot_sys.net_up = w != "starting";
            shot_sys.net_ip = w == "usblong" ? "10.255.255.249" : "10.64.12.5";
            app.set_sys(&shot_sys);
        } else if (w == "starting" || w == "nonetwork") {
            WifiModel nw = shot_wifi(w == "starting" ? "starting" : "none");
            if (w == "nonetwork")
                nw.saved_count = 0;
            app.set_wifi(&shot_wifi_send);
            acts.push_back({100, [&app, nw](int t) { app.wifi_model(nw, t); }});
        } else if (page && wm.address == shot_web(false, 0).address) {
            app.set_wifi(&shot_wifi_send);
            acts.push_back({100, [&app](int t) { app.wifi_model(shot_web_wifi(), t); }});
        }
        app.set_web(&shot_web_send);
        acts.push_back({100, [&app, wm](int t) { app.set_web_model(wm, t); }});
        int at = 100;
        if (w == "unitlowtoast")
            acts.push_back({100, [&app](int t) { app.web_data_low(t); }});
        if (page) {
            acts.push_back({600, [&app](int t) { app.web_open_page(t); }});
            at = usb ? 6000 : w == "pair" ? 3000 : 2400;
        }
        if (w == "nochanges") {
            acts.push_back({at, [&app](int t) {
                                app.web_page().focus_on(SettingsPage::Key::WebChanges, t);
                                app.event({Ev::KnobSelect, t}, t);
                            }});
            at += 1200;
        }
        if (w == "cardlong" || w == "labellong") {
            acts.push_back({at, [&app](int t) { app.web_page().focus_on(SettingsPage::Key::WebChanges, t); }});
            at += 1200;
        }
        end = at + num(1, 0);
    } else if (kind == "firststart") {
        std::string how = f.size() > 3 ? f[3] : "";
        int at = 400;
        if (board::kHasWifi) {
            app.set_wifi(&shot_wifi_send);
            if (how != "nonet")
                acts.push_back({at - 200, [&app](int t) { app.wifi_model(shot_web_wifi(), t); }});
        }
        if (how == "zone")
            app.set_net_time([] { return (int64_t)-1; }, [] { return true; });
        acts.push_back({at, [&app](int) { app.set_first_start(true); }});
        for (int i = num(2, 0); i > 0; i--) {
            at += 1000;
            acts.push_back({at, [&app](int t) { app.shot_first_next(t); }});
        }
        if (how == "pick") {
            at += 1000;
            acts.push_back({at, [&app, row = num(4, 0)](int t) {
                                const std::vector<LedPage::LRow>& r = app.first_page().rows();
                                if (row >= 0 && row < (int)r.size())
                                    app.first_page().focus_on(r[(size_t)row].key, t);
                                app.event({Ev::KnobSelect, t}, t);
                            }});
        } else if (how == "back" || how == "end") {
            at += 1000;
            acts.push_back({at, [&app, how](int t) { how == "back" ? app.back(t) : app.shot_first_end(t); }});
        } else if (!how.empty() && how != "zone" && how != "nonet") {
            broken = true;
        }
        end = at + num(1, 0);
    } else if (kind == "webui") {
        std::string how = f.size() > 2 ? f[2] : "erase";
        bool named = how != "rownolabel" && how != "erasenolabel" && how != "toastnolabel";
        bool row = how == "row" || how == "rownolabel", rise = how == "rise", trash = how == "trash";
        bool held = trash || how == "erasing";
        bool ask = how == "forgetall" || how == "dropaccount" || how == "emptytrash" || how == "trashchanged" ||
                   how == "leave" || how == "pair" || how == "pairreset";
        uint32_t gone = row || ask ? 0 : rise ? 1 : 12;
        WebModel wm = shot_web(row, gone, named);
        if (how == "forgetall")
            wm.browsers = {{1, "Tab 2"}, {2, "Tab 3"}};
        if (how == "dropaccount")
            wm.user = "listener";
        wm.trashed = how == "leave";
        shot_web_send.trash = wm.trash;
        shot_web_send.ids = {1};
        app.set_web(&shot_web_send);
        app.set_wifi(&shot_wifi_send);
        acts.push_back({500, [&app](int t) { app.wifi_model(shot_web_wifi(), t); }});
        acts.push_back({500, [&app, wm](int t) { app.set_web_model(wm, t); }});
        acts.push_back({600, [&app](int t) { app.web_open_page(t); }});
        int at = 2400;
        if (how == "pair" || how == "pairreset") {
            WebModel pm = wm;
            pm.ask.gen = 1;
            pm.ask.label = "Tab 2";
            pm.ask.ip = "192.0.2.30";
            pm.ask.sas = "305218";
            pm.ask.reset = how == "pairreset";
            acts.push_back({at, [&app, pm](int t) { app.set_web_model(pm, t); }});
            at += 800;
        } else if (how == "leave") {
            tap(at, fx_int(40), fx_int(20));
            at += 800;
            if (f.size() > 3 && f[3] == "no") {
                key(at, Ev::KnobSelect);
                at += 1200;
            }
        } else if (ask) {
            SettingsPage::Key k = how == "forgetall"     ? SettingsPage::Key::WebBrowsers
                                  : how == "dropaccount" ? SettingsPage::Key::WebAccount
                                                         : SettingsPage::Key::WebTrash;
            const char* verb = how == "forgetall" ? "forget all" : how == "dropaccount" ? "delete account" : "empty trash";
            acts.push_back({at, [&app, k](int t) {
                                app.web_page().focus_on(k, t);
                                app.event({Ev::KnobSelect, t}, t);
                            }});
            acts.push_back({at + 800, [pick_verb, verb](int t) { pick_verb(verb, t); }});
            at += 1600;
            if (how == "trashchanged") {
                WebModel cm = wm;
                cm.trash.entries = 2;
                cm.trash.files = 3;
                cm.trash.bytes = 300000;
                cm.trash.gen = 2;
                acts.push_back({at, [&app, &shot_web_send, cm](int t) {
                                    shot_web_send.trash = cm.trash;
                                    shot_web_send.ids = {1, 2};
                                    app.set_web_model(cm, t);
                                }});
                at += 2000;
            }
        } else if (how == "toastnolabel") {
            acts.push_back({at, [&app](int t) { app.web_changing("", t); }});
            at += 600;
        } else if (row) {
            acts.push_back({at, [&app](int t) { app.web_page().focus_on(SettingsPage::Key::WebChanges, t); }});
        } else {
            acts.push_back({at, [&app, trash](int t) {
                                app.web_page().focus_on(trash ? SettingsPage::Key::WebTrash
                                                              : SettingsPage::Key::WebChanges,
                                                        t);
                                app.event({Ev::KnobSelect, t}, t);
                            }});
            at += rise ? 100 : 1200;
            for (int g = held ? -1 : (int)gone - 1; g >= 0; g--, at += 100)
                acts.push_back({at, [&app, g, named](int t) {
                                    app.set_web_model(shot_web(false, (uint32_t)g, named), t);
                                }});
        }
        end = at + num(1, 0);
    } else if (kind == "lastfm") {
        std::string how = f.size() > 2 ? f[2] : "pending";
        bool rows = how == "settings" || how == "users" || how == "phone" || how == "held" || how == "paused" ||
                    how == "signing" || how == "lbheld" || how == "lbpaused" || how == "nouser";
        bool lbrow = how == "longsheet" || how == "lbconfirm" || how == "lbagainin";
        bool second = how == "confirm" || how == "lbconfirm" || how == "againin" || how == "againnolink" ||
                      how == "lbagainin";
        bool page = how == "pending" || how == "pendingsec" || how == "starting" || how == "expired" ||
                    how == "done" || how == "donenouser" || how == "failed" || how == "nonet" || how == "cancelled";
        ScrobView base;
        base.pair = true;
        base.online = how != "nolink" && how != "againnolink";
        ScrobRowView& lf = base.svc[kScrobRowLastFm];
        ScrobRowView& lb = base.svc[kScrobRowListenBrainz];
        lf.row = ScrobRow::SignedOut;
        lb.row = kWebUi ? ScrobRow::SignedOut : ScrobRow::Hidden;
        auto put = [](ScrobRowView& r, ScrobRow row, const char* user) {
            r.row = row;
            r.user = user;
        };
        if (how == "users" || how == "sheet" || how == "confirm" || how == "longsheet" || how == "lbconfirm") {
            put(lf, ScrobRow::User, "listener_name15");
            put(lb, ScrobRow::User, "a.listener.with.a.much.longer.name");
        } else if (how == "phone") {
            put(lf, ScrobRow::PhoneUser, "phoneuser");
            put(lb, ScrobRow::PhoneInUse, "deviceuser");
        } else if (how == "held" || how == "paused" || how == "againsheet" || how == "againin" ||
                   how == "againnolink") {
            put(lf, how == "paused" ? ScrobRow::Paused : ScrobRow::Again, "listener");
            put(lb, ScrobRow::Waiting, "brainz");
        } else if (how == "lbheld" || how == "lbpaused" || how == "lbagainin") {
            put(lf, ScrobRow::Waiting, "listener");
            put(lb, how == "lbpaused" ? ScrobRow::Paused : ScrobRow::Again, "brainz");
        } else if (how == "nouser" || how == "nousersheet") {
            put(lf, ScrobRow::User, "");
            put(lb, ScrobRow::User, "");
        } else if (how == "signing") {
            lf.row = ScrobRow::SigningIn;
        }
        auto sent = std::make_shared<std::vector<std::string>>();
        ScrobCalls calls;
        calls.start = [sent] {
            sent->push_back("start");
            return true;
        };
        calls.cancel = [sent] { sent->push_back("cancel"); };
        calls.sign_out = [sent](int s) {
            sent->push_back("sign out " + std::to_string(s));
            return true;
        };
        app.set_scrob_calls(std::move(calls));
        app.set_wifi(&shot_wifi_send);
        if (how == "lbagainin")
            app.set_web(&shot_web_send);
        acts.push_back({500, [&app](int t) { app.wifi_model(shot_web_wifi(), t); }});
        acts.push_back({500, [&app, base](int t) { app.set_scrob_view(base, t); }});
        int at = knob(1000, 5) + 120;
        key(at, Ev::KnobSelect);
        at += 1800;
        SettingsPage::Key row = lbrow ? SettingsPage::Key::ListenBrainz : SettingsPage::Key::LastFm;
        acts.push_back({at, [&app, row](int t) { app.settings_page().focus_on(row, t); }});
        if (!rows) {
            key(at + 20, Ev::KnobSelect);
            at += 1800;
        }
        if (second) {
            key(at + 20, Ev::KnobSelect);
            at += 1800;
        }
        if (page) {
            bool done = how == "done" || how == "donenouser";
            ScrobView v = base;
            v.svc[kScrobRowLastFm].row = ScrobRow::SigningIn;
            SvcLogin& l = v.login;
            l.seq = 1;
            l.status = how == "starting" ? SvcLoginStatus::Starting : SvcLoginStatus::Pending;
            if (how != "starting") {
                l.uri = "https://www.last.fm/api/auth/?api_key=0f1e2d3c4b5a69788796a5b4c3d2e1f0"
                        "&token=Ab3_xY7-Qm2Lp9Rt4Wv6Zc8Nd1Ke5Hs0";
                l.expires_at = at + (how == "expired"      ? 400
                                     : how == "pendingsec" ? kScrobLfmCloseMs + 570000
                                                           : kScrobLfmCloseMs + 3540000);
            }
            acts.push_back({at, [&app, v](int t) { app.set_scrob_view(v, t); }});
            at += 800;
            if (done || how == "failed" || how == "nonet" || how == "cancelled") {
                ScrobView e = base;
                e.login.seq = 2;
                e.login.status = done                ? SvcLoginStatus::Done
                                 : how == "cancelled" ? SvcLoginStatus::Cancelled
                                                      : SvcLoginStatus::Failed;
                if (how == "nonet")
                    e.login.reason = "no network";
                if (done) {
                    e.svc[kScrobRowLastFm].row = ScrobRow::User;
                    e.svc[kScrobRowLastFm].user = how == "done" ? "listener" : "";
                }
                acts.push_back({at, [&app, e](int t) { app.set_scrob_view(e, t); }});
                at += 400;
            }
        }
        acts.push_back({at + num(1, 0), [sent](int) {
                            for (const std::string& s : *sent)
                                fprintf(stderr, "funeos: shot lastfm sent %s\n", s.c_str());
                        }});
        end = at + num(1, 0);
    } else if (kind == "webnp") {
        std::string how = f.size() > 2 ? f[2] : "";
        app.set_web(&shot_web_send);
        uint32_t bare = kNone;
        for (uint32_t k = 0; how == "noart" && snap && k < snap->tracks(); k++) {
            const LibTrack& tr = snap->track(k);
            if (!tr.art_kind && (tr.album >= snap->albums() || !snap->album(tr.album).art_kind) && tr.dur_ms > 1000 &&
                (bare == kNone || tr.dur_ms > snap->track(bare).dur_ms))
                bare = k;
        }
        if (how == "noart" && bare == kNone) {
            fprintf(stderr, "funeos: shot webnp noart: no track without art longer than 1 s in the library\n");
            return 1;
        }
        bool gone = how == "gone" || how == "savergone" || how == "lockgone" || how == "volgone";
        bool paused = how == "paused" || how == "volpaused";
        bool lock = how == "lock" || how == "lockgone" || how == "locknolabel";
        bool unnamed = how == "nolabel" || how == "volnolabel" || how == "pullnolabel" || how == "locknolabel";
        if (lock || how == "nav" || how == "statusvol") {
            Prefs pr = shot_prefs.get();
            pr.screen_lock = pr.screen_lock || lock;
            if (how == "nav") {
                pr.nav_bar = true;
                pr.nav_button = NavButton::Play;
            }
            pr.status_volume = pr.status_volume || how == "statusvol";
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        }
        int at = now_playing(kAlbumPivot, 1) + 1000;
        acts.push_back({at - 700, [&player](int) { player.pause(); }});
        acts.push_back({at - 500, [&app, &favs, &player, &broken, how, bare, gone, paused, unnamed](int t) {
                            WebModel m;
                            m.address = "192.0.2.20";
                            m.ready = m.running = true;
                            m.sessions = 1;
                            std::shared_ptr<const Snapshot> s = app.link_library();
                            uint32_t c = player.track(), i = bare;
                            for (uint32_t k = 0; i == kNone && s && c < s->tracks() && k < s->tracks(); k++) {
                                const LibTrack& tr = s->track(k);
                                if (tr.album != s->track(c).album &&
                                    (tr.art_kind || (tr.album < s->albums() && s->album(tr.album).art_kind)))
                                    i = k;
                            }
                            if (i == kNone) {
                                fprintf(stderr, "funeos: shot webnp: no track with art outside the card's album\n");
                                broken = true;
                                return;
                            }
                            if (how == "line" || how == "linenolabel") {
                                m.browsing = true;
                                m.browser = how == "line" ? "Tab 2" : "";
                            } else if (s && i < s->tracks()) {
                                if (how == "fav")
                                    favs.set(i, true, LogBy::Unit);
                                m.now.gen = m.now.play = m.now.samples = 1;
                                m.now.index = gone ? kNone : i;
                                m.now.track = gone ? ~0ull : s->track(i).id;
                                m.now.dur_ms = s->track(i).dur_ms;
                                m.now.pos_ms = how == "noart" ? 0 : s->track(i).dur_ms / 3;
                                m.now.playing = !paused;
                                m.now.shuffle = m.now.repeat = how == "rings";
                                m.now.volume = how == "vol0" ? 0 : how == "vol100" ? 100 : how == "volnone" ? -1 : 40;
                                m.now.label = how == "long"   ? "PixelEightProWorkProfileTabTwo01"
                                              : how == "wide" ? "WMWMWMWMWMWMWMWMWMWMWMWMWMWMWMWM"
                                              : unnamed       ? ""
                                                              : "Tab 2";
                            }
                            app.set_web_model(m, t);
                        }});
        if (how == "volume" || how == "vol100" || how == "volpaused" || how == "volgone" || how == "volnone" ||
            how == "volnolabel")
            key(at + 600, Ev::VolUp);
        else if (how == "vol0")
            key(at + 600, Ev::VolDown);
        else if (how == "sheet")
            key(at + 600, Ev::PlayHold);
        else if (how == "seek")
            key(at + 600, Ev::NextHold);
        end = at + num(1, 1000);
        if (how == "saver" || how == "savergone") {
            end = at + (int)(tok::settings_saverStart >> kFxBits) * 1000 + (int)(tok::motion_saverFade >> kFxBits) +
                  num(1, 1000);
            acts.push_back({end - 10, [&app, &broken](int t) {
                                if (!app.saver_shown()) {
                                    fprintf(stderr, "funeos: webnp: no saver at %d\n", t);
                                    broken = true;
                                }
                            }});
        }
        if (how == "nav")
            acts.push_back({at + 300, [&app](int t) { app.close_now_playing(t); }});
        if (lock) {
            acts.push_back({at + 300, [&app](int t) { app.screen_off(t); }});
            acts.push_back({at + 800, [&app](int t) { app.wake(t); }});
            end = at + 800 + num(1, 1000);
        }
        if (how == "pull" || how == "pullnolabel") {
            fx x = canvas_w() / 2;
            const fx ys[] = {fx_int(8), fx_int(40), fx_int(90)};
            for (int i = 0; i < 3; i++)
                acts.push_back({at + 600 + i * 20, [&app, x, y = ys[i], i](int t) {
                                    app.event({i ? Ev::TouchMove : Ev::TouchDown, t, x, y}, t);
                                }});
            acts.push_back({at + 660, [&app, x, y = ys[2]](int t) { app.event({Ev::TouchUp, t, x, y}, t); }});
            end = at + 660 + num(1, 1000);
        }
    } else if (kind == "wifi" && f.size() > 2 && f[2].compare(0, 3, "txt") == 0) {
        std::string how = f[2];
        app.set_wifi(&shot_wifi_send);
        acts.push_back({1000, [&app, how](int t) {
                            WifiModel m;
                            m.txt_seq = 1;
                            m.txt = how == "txtbad"    ? WifiImport::Bad
                                    : how == "txtfail" ? WifiImport::Failed
                                                       : WifiImport::Saved;
                            m.txt_n = how == "txtbad" ? 4 : how == "txtone" ? 1 : 3;
                            app.wifi_model(m, t);
                        }});
        end = 1000 + num(1, 500);
    } else if (kind == "wifi") {
        std::string how = f.size() > 2 ? f[2] : "list";
        bool np = how == "np", ask = how == "forgetask";
        if (np) {
            acts.push_back({500, [&player](int) { player.play({0, 1, 2}, 0, PlayIntent::InOrder); }});
            how = "list";
        }
        if (ask)
            how = "forget";
        app.set_wifi(&shot_wifi_send);
        acts.push_back({500, [&app](int t) { app.wifi_model(shot_wifi("starting"), t); }});
        int at = knob(1000, 5) + 120;
        key(at, Ev::KnobSelect);
        at += 1800;
        acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::Wifi, t); }});
        if (how != "row") {
            key(at + 20, Ev::KnobSelect);
            at += 1800;
            std::string base = how == "none"      ? "scanning"
                               : how == "dropped" ? "starting"
                               : how == "info" || how == "sheet" || how == "forget" || how == "kb" || how == "security" ||
                                       how == "other"
                                   ? "list"
                                   : how;
            acts.push_back({at, [&app, base](int t) { app.wifi_model(shot_wifi(base), t); }});
            at += 100;
            if (how == "none") {
                acts.push_back({at, [&app](int t) { app.wifi_model(shot_wifi("none"), t); }});
                at += 100;
            }
            if (how == "dropped") {
                acts.push_back({at, [&app](int) { app.set_wifi(nullptr); }});
                at += 100;
            }
            int row = how == "info" || how == "sheet" ? 1
                      : how == "forget"                 ? 2
                      : how == "kb"                     ? 3
                      : how == "security" || how == "other" ? 9
                                                            : -1;
            if (how == "saved") {
                acts.push_back({at, [&app](int t) { app.wifi_page().switch_pivot(WifiPage::Saved, t); }});
                at += 800;
            }
            if (row >= 0) {
                acts.push_back({at, [&app, row](int t) {
                                    app.wifi_page().invalidate();
                                    for (int i = 0; i < row; i++)
                                        app.event({Ev::KnobCw, t}, t);
                                }});
                at += 600;
                if (how == "sheet" || how == "forget")
                    acts.push_back({at, [&app](int t) { app.open_sheet(t); }});
                else if (how != "other")
                    key(at, Ev::KnobSelect);
                if (how == "info") {
                    at += 800;
                    key(at, Ev::KnobSelect);
                }
                at += 800;
                if (ask) {
                    acts.push_back({at, [pick_verb](int t) { pick_verb("forget", t); }});
                    at += 800;
                }
            }
            if (how == "security") {
                Keyboard& kb = app.keyboard();
                for (char ch : std::string("lab")) {
                    acts.push_back({at, [&app, &kb, ch](int t) {
                                        int page = 0;
                                        int digit = 0;
                                        KbDir d = KbDir::Tap;
                                        fx x, y, o = fx_int(40);
                                        if (!kb.key_of((unsigned char)ch, page, digit, d) || !kb.center(digit, x, y))
                                            return;
                                        fx dx = d == KbDir::Left ? -o : d == KbDir::Right ? o : 0;
                                        fx dy = d == KbDir::Up ? -o : d == KbDir::Down ? o : 0;
                                        app.event(std_event({Ev::TouchDown, t, x, y}), t);
                                        app.event(std_event({Ev::TouchMove, t, x + dx, y + dy}), t);
                                        app.event(std_event({Ev::TouchUp, t, x + dx, y + dy}), t);
                                    }});
                    at += 400;
                }
                acts.push_back({at, [&app, &kb](int t) {
                                    fx x, y;
                                    if (!kb.center(Keyboard::Done, x, y))
                                        return;
                                    app.event(std_event({Ev::TouchDown, t, x, y}), t);
                                    app.event(std_event({Ev::TouchUp, t, x, y}), t);
                                }});
                at += 800;
            }
            if (np) {
                acts.push_back({at, [&app](int t) { app.open_now_playing(t); }});
                at += 1800;
            }
        }
        end = at + num(1, 500);
    } else if (kind == "vol") {
        bool home = f.size() > 2 && f[2] == "home";
        std::string hold = f.size() > 2 ? f[2] : "";
        bool keyhold = hold == "holdkey" || hold == "holdlinger" || hold == "lingervol" || hold == "lingerhold" ||
                       hold == "holdfull" || hold == "holdprev" || hold == "holdrunin";
        int at = home ? 1000 : now_playing(kAlbumPivot, hold == "next" || hold == "holdrunin" ? 4 : 1) + 1000;
#ifndef FD_ALSA
        if (hold == "lines") {
            static const std::map<std::string, std::pair<std::string, std::string>> lines = {
                {"marks", {"〲", "〱"}}, {"markplain", {"Ay", "〱"}}, {"marklatin", {"Åķ", "〱"}},
                {"markstack", {"〲", "Ẫy"}}, {"stack", {"Åķ", "Ẫy"}}, {"caron", {"Åķ", "Ľķ"}},
                {"plain", {"Ay", "Ay"}}, {"cjk", {"漢字", "漢字"}}, {"tallartist", {"〲", "Ay"}},
                {"longmark", {"An Artist Name Long Enough To Clip At The Right Edge", "〱"}},
                {"th", {"ชายฝั่ง", "ภูมิใจ"}},
                {"wraptitle", {"", shot_long("A title", false)}},
                {"wrapartist", {shot_long("An artist name", false), ""}},
                {"wrapboth", {shot_long("An artist name", false), shot_long("A title", false)}},
                {"wrappast", {shot_long("An artist name", true), shot_long("A title", true)}},
                {"kana",
                 {"\u307B\u309A\u3063\u3075\u309A\u3059",
                  "\u304B\u3099\u3063\u3053\u3046\u306E\u30AB\u3099\u30A4\u30C8\u3099"}},
                {"kananfc", {"\u307D\u3063\u3077\u3059", "\u304C\u3063\u3053\u3046\u306E\u30AC\u30A4\u30C9"}}};
            auto it = f.size() > 3 ? lines.find(f[3]) : lines.end();
            if (it == lines.end()) {
                fprintf(stderr, "funeos: vol: lines needs CASE\n");
                broken = true;
            } else {
                app.shot_vol_text(it->second.first, it->second.second);
            }
        }
#endif
        if (f.size() > 2 && f[2] == "full")
            player.set_number(100, 0);
        if (home)
            key(at, Ev::PlayHold);
        if (max30) {
            player.set_volume(0, 0);
            Ev up = board::kCwLouder ? Ev::KnobCw : Ev::KnobCcw;
            for (int i = 0; i < 10; i++)
                acts.push_back({at + 200 + i * 120, [&app, up](int t) { app.event({up, t}, t); }});
            at += 1080;
        } else if (f.size() > 2 && f[2] == "full") {
            Ev up = board::kCwLouder ? Ev::KnobCw : Ev::KnobCcw;
            for (int i = 0; i < 2; i++)
                acts.push_back({at + 200 + i * 120, [&app, up](int t) { app.event({up, t}, t); }});
        }
        Ev loud = board::kCwLouder ? Ev::KnobCw : Ev::KnobCcw;
        auto louder = [&](int from, int n) {
            for (int i = 0; i < n; i++)
                acts.push_back({from + i * 120, [&app, loud](int t) { app.event({loud, t}, t); }});
        };
        if (keyhold || hold == "holdglyph") {
            player.shot_clock([&link_t] { return link_t; }, {377000, 216000});
            player.set_number(40, 0);
        }
        if (hold == "holdglyph")
            louder(at + 200, 2);
        else if (!max30 && !(f.size() > 2 && f[2] == "full") && !keyhold)
            knob(at + 200, 2);
        if (keyhold) {
            bool prev = hold == "holdprev";
            int down = at + 200, up = at + 1200;
            if (hold == "holdfull") {
                louder(at + 200, 2);
                down = at + 600;
            } else if (prev) {
                acts.push_back({at + 100, [&player](int) { player.seek_ms(player.duration_ms() / 2); }});
                up = down + 1500;
            } else if (hold == "holdrunin") {
                acts.push_back(
                    {at + 100, [&player](int) { player.seek_ms(std::max<int64_t>(0, player.duration_ms() - 8000)); }});
                up = down + 3000;
                auto was = std::make_shared<uint32_t>(kNone);
                acts.push_back({down - 50, [&player, &broken, was](int) {
                                    *was = player.track();
                                    if (!player.has_next() || player.duration_ms() != 377000) {
                                        fprintf(stderr, "funeos: vol: holdrunin plays no 6:17 slot with a next\n");
                                        broken = true;
                                    }
                                }});
                acts.push_back({up + 50, [&player, &broken, was](int) {
                                    if (player.track() == *was) {
                                        fprintf(stderr, "funeos: vol: holdrunin ran into no next song\n");
                                        broken = true;
                                    }
                                }});
            }
            key(down, prev ? Ev::PrevHold : Ev::NextHold);
            end = down;
            if (hold != "holdkey" && hold != "holdfull") {
                key(up, prev ? Ev::PrevHoldEnd : Ev::NextHoldEnd);
                end = up + 100;
            }
            if (hold == "lingervol" || hold == "lingerhold") {
                louder(at + 1600, 1);
                end = at + 1600;
            }
            if (hold == "lingerhold") {
                key(at + 1800, Ev::NextHold);
                end = at + 1800;
            }
        } else if (hold == "holdglyph") {
            std_ev(at + 1200, Ev::TouchDown, tok::canvasW / 2 + tok::vol_skipX, tok::vol_ringY);
            end = at + 1200;
        }
#ifndef FD_ALSA
        if (f.size() > 2 && f[2] == "seek")
            acts.push_back({at + 200, [&app](int) { app.shot_vol_seek(3723000, 3723000); }});
#endif
        end = (keyhold || hold == "holdglyph" ? end : at + 200) + num(1, 0);
        if (f.size() > 2 && (f[2] == "next" || f[2] == "close")) {
            bool next = f[2] == "next";
            fx x = tok::canvasW / 2 + (next ? tok::vol_skipX : tok::vol_skipX / 2);
            fx y = next ? tok::vol_ringY : tok::vol_plusY;
            std_tap(at + 900, x, y);
            end = at + 950 + num(1, 0);
            if (next) {
                auto was = std::make_shared<uint32_t>(kNone);
                acts.push_back({at + 850, [&player, was](int) { *was = player.track(); }});
                acts.push_back({at + 1250, [&player, &broken, was](int) {
                                    if (player.track() == *was) {
                                        fprintf(stderr, "funeos: vol: next changed no track\n");
                                        broken = true;
                                    }
                                }});
            }
        }
        if (f.size() > 2 && (f[2] == "plus" || f[2] == "minus" || f[2] == "plusat")) {
            bool at_d = f[2] == "plusat";
            if (at_d && (f.size() < 4 || f[3].empty() || f[3].find_first_not_of("0123456789") != std::string::npos)) {
                fprintf(stderr, "funeos: vol: plusat needs D\n");
                broken = true;
            }
            int d = at_d ? num(3, 900) : 900;
            std_tap(at + d, tok::canvasW / 2, f[2] == "minus" ? tok::vol_minusY : tok::vol_plusY);
            end = at + d + num(1, 0);
        }
        if (f.size() > 4 && (f[2] == "tilt" || f[2] == "tiltup")) {
            fx x = fx_int(num(3, 120)), y = fx_int(num(4, 160));
            acts.push_back({end - 50, [&app, x, y](int t) { app.event(std_event({Ev::TouchDown, t, x, y}), t); }});
            if (f[2] == "tiltup") {
                acts.push_back({end, [&app](int t) { app.touch_lost(t); }});
                end += num(5, 0);
            }
        }
        if (f.size() > 4 && (f[2] == "swipe" || f[2] == "swipelong")) {
            fx x = fx_int(num(3, 164)), y = fx_int(num(4, 160));
            int down = end, n = f[2] == "swipe" ? 18 : 26;
            acts.push_back({down, [&app, &broken, x, y](int t) {
                                if (app.volume_hud().hit(x, y) != VolumeHud::None) {
                                    fprintf(stderr, "funeos: vol: swipe hit a control\n");
                                    broken = true;
                                }
                                app.event(std_event({Ev::TouchDown, t, x, y}), t);
                            }});
            for (int i = 1; i <= 3 * n; i++) {
                fx my = y + fx_int(i <= n ? 5 * i : 10 * n - 5 * i);
                acts.push_back({down + 16 * i, [&app, x, my](int t) {
                                    app.event(std_event({Ev::TouchMove, t, x, my}), t);
                                }});
            }
            acts.push_back({down + 16 * (3 * n + 1), [&app, x, up = y - fx_int(5 * n)](int t) {
                                app.event(std_event({Ev::TouchUp, t, x, up}), t);
                            }});
            end = down + num(5, 0);
        }
#ifndef FD_ALSA
    } else if (kind == "pulldown") {
        std::string how = f.size() > 2 ? f[2] : "rest", item = f.size() > 3 ? f[3] : "";
        bool on_page = how == "page" || how == "pageclose", closes = how == "close" || how == "pageclose";
        if (f.back() == "vol")
            full_strip(false, true, false);
        if (f.back() == "full")
            full_strip(true, true, true);
        if (f.back() == "white" && snap)
            shot_backdrops(art, *snap, env("FUNEOS_SHOT_BACKDROP", ""));
        if (f.back() == "clockoff") {
            Prefs pr = shot_prefs.get();
            pr.clock = ClockMode::Off;
            shot_prefs.set(pr, 0);
            app.set_prefs(&shot_prefs);
        }
        int at = how == "home" || how == "hometap" ? 1000
                 : on_page || how == "guard"       ? 3400
                                                   : now_playing(kAlbumPivot, 1) + 1000;
        if (on_page)
            enter_hub(kArtistPivot);
        if (how == "wrap" || how == "wrappast")
            app.shot_vol_text(shot_long("An artist name", how == "wrappast"), shot_long("A title", how == "wrappast"));
        bool acted = how == "tap" || how == "hometap" || how == "hold" || how == "guard";
        if (acted && item == "bt")
            app.set_bt(&shot_bt_send);
        if (acted && item == "wifi" && board::kHasWifi)
            app.set_wifi(&shot_wifi_send);
        if (how == "guard") {
            acts.push_back({0, [&app](int t) { shot_model(app, {"active"}, t); }});
            bt_row();
        }
        if (how == "wifi" && board::kHasWifi) {
            app.set_wifi(&shot_wifi_send);
            acts.push_back({500, [&app](int t) { app.wifi_model(shot_wifi("list"), t); }});
        }
        if (how == "wifidown") {
            item = "wifi";
            app.set_wifi(&shot_wifi_send);
            acts.push_back({500, [&app](int) { app.set_wifi(nullptr); }});
        }
        std::string left = f.size() > 5 ? f[5] : "";
        bool long_sleep = how == "sleep999" || left == "left999";
        if (how == "sleep" || how == "sleep999" || left == "left" || left == "left999")
            acts.push_back({at - 100, [&app, m = long_sleep ? 999 : 45](int t) { app.start_sleep(m, t); }});
        fx x = canvas_w() / 2;
        const fx ys[] = {fx_int(8), fx_int(40), fx_int(90)};
        for (int i = 0; i < 3; i++)
            acts.push_back({at + i * 20, [&app, x, y = ys[i], i](int t) {
                                app.event({i ? Ev::TouchMove : Ev::TouchDown, t, x, y}, t);
                            }});
        acts.push_back({at + 60, [&app, x, y = ys[2]](int t) { app.event({Ev::TouchUp, t, x, y}, t); }});
        bool series = closes && item == "series";
        at += 60 + (series ? 500 : num(1, 500));
        if (how == "press" || how == "cancel" || acted || how == "wifidown") {
            static const char* const names[] = {"bt",         "wifi", "gain", "sleep", "dim", "bright",
                                                "brightness", "prev", "play", "next",  "track"};
            static_assert(sizeof names / sizeof *names == PullDown::kItems, "a name per pull down item");
            int it = -1;
            for (int i = 0; i < PullDown::kItems; i++)
                if (item == names[i])
                    it = i;
            if (it < 0) {
                fprintf(stderr, "funeos: pulldown item %s unknown\n", item.c_str());
                return 2;
            }
            if ((it == PullDown::Bluetooth && !board::kBtCleared) || (it == PullDown::Wifi && !board::kHasWifi)) {
                fprintf(stderr, "funeos: pulldown item %s is not on this board\n", item.c_str());
                return 2;
            }
            auto touch = [&app, it](Ev k, fx dx) {
                return [&app, it, k, dx](int t) {
                    fx cx = 0, cy = 0;
                    if (app.pulldown().center(it, cx, cy))
                        app.event({k, t, cx + dx, cy}, t);
                };
            };
            acts.push_back({at, touch(Ev::TouchDown, 0)});
            if (how == "cancel") {
                acts.push_back({at + 50, touch(Ev::TouchMove, 2 * tok::touchSlop)});
                at += 50 + (int)(tok::motion_press >> kFxBits) / 2;
            } else if (how == "tap" || how == "hometap") {
                acts.push_back({at + 50, touch(Ev::TouchUp, 0)});
                at += 50 + (int)(tok::motion_touchReturnDelay >> kFxBits) + (int)(tok::motion_press >> kFxBits) / 2 +
                      num(4, 0);
            } else if (how == "hold") {
                int hold = (int)(tok::input_keyHoldMs >> kFxBits);
                acts.push_back({at + hold + 50, touch(Ev::TouchUp, 0)});
                at += hold + 50 + 1500;
            } else if (how == "guard") {
                acts.push_back({at + 50, touch(Ev::TouchUp, 0)});
                at += 50 + 500;
            } else if (how == "wifidown") {
                acts.push_back({at + 50, touch(Ev::TouchUp, 0)});
                at += 50 + panel_close_ms();
            } else
                at += 150;
        }
        if (closes) {
            const fx up[] = {fx_int(200), fx_int(100)};
            acts.push_back({at, [&app, x, y = up[0]](int t) { app.event({Ev::TouchDown, t, x, y}, t); }});
            acts.push_back({at + 16, [&app, x, y = up[1]](int t) { app.event({Ev::TouchMove, t, x, y}, t); }});
            acts.push_back({at + 32, [&app, x, y = up[1]](int t) { app.event({Ev::TouchUp, t, x, y}, t); }});
            at += series ? num(1, 0) : 16 + panel_close_ms() / 2;
        }
        end = at;
#endif
    } else if (kind == "suspendbt") {
        bool phone = f.size() > 2 && f[2] == "phone";
        SleepFacts sf;
        sf.flag = true;
        app.set_sleep_facts(sf);
        if (phone)
            app.force_bt_scope(true);
        std::vector<std::string> bf;
        if (!phone)
            bf.push_back("headphones");
        acts.push_back({300, [&app, bf](int t) { app.bt_model(shot_bt(bf, t), t); }});
        if (!phone) {
            acts.push_back({600, [&player](int) { player.play({0}, 0, PlayIntent::InOrder); }});
            acts.push_back({700, [&app](int) { app.set_bt_sending(true); }});
        }
        acts.push_back({1000, [&app](int t) { app.open_power_menu(t); }});
        acts.push_back({1800, [&app](int t) { app.event({Ev::KnobCw, t}, t); }});
        acts.push_back({2200, [&app](int t) { app.event({Ev::KnobSelect, t}, t); }});
        end = 2800 + num(1, 0);
    } else if (kind == "throughgone" || kind == "throughunread") {
        Prefs pr = shot_prefs.get();
        pr.play_through = PlayThrough::Playlist;
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
        bool fav = kind == "throughunread" && f.size() > 2 && f[2] == "fav";
        marks.set_through(kind == "throughgone" ? "Gone.m3u8" : fav ? kFavoritesFile : "Playlists/too big.m3u8");
        if (fav) {
            favs.reload();
            favs.loaded(-EFBIG, {}, 0);
        }
        if (snap && snap->music_albums())
            acts.push_back({500, [&player, snap](int) {
                                player.play({snap->album_track(snap->album(snap->album_order(0)).first)}, 0,
                                            PlayIntent::InOrder);
                            }});
        end = 500 + num(1, 1500);
        if (kind == "throughunread")
            acts.push_back({end - 50, [toast_check](int) { toast_check("play through"); }});
    } else if (kind == "eqmissing") {
        Prefs pr = shot_prefs.get();
        pr.eq[0] = dirs.data + "/eq/Gone.txt";
        shot_prefs.set(pr, 0);
        app.set_prefs(&shot_prefs);
        player.set_volume(200, 0);
        acts.push_back({600, [&player](int) { player.play({0}, 0, PlayIntent::InOrder); }});
        end = 600 + num(1, 1000);
    } else if (kind == "toast" && f.size() > 2 &&
               (f[2] == "wrap" || f[2] == "wrap3" || f[2] == "line" || f[2] == "shrink" || f[2] == "press3" ||
                f[2] == "intl" || f[2] == "long")) {
#ifndef FD_ALSA
        const std::string& how = f[2];
        std::string artist = "Orchestra and Chorus of the Old Town Hall, with the Children's Choir of the Cathedral";
        std::string title = "Symphony No. 9 in D minor, Op. 125: IV. Presto, Allegro assai, the Ode to Joy in full";
        if (how == "wrap") {
            artist = "update failed";
            title = "a105.upt is signed with an unknown key";
        } else if (how == "intl") {
            artist = "أوركسترا وجوقة قاعة المدينة القديمة مع جوقة أطفال الكاتدرائية في المساء";
            title = "交響曲第9番ニ短調作品125「合唱付き」第4楽章 歓喜の歌 全曲 東京公演のライブ録音";
        } else if (how == "long") {
            artist += " and the Brass Ensemble of the Northern Conservatory";
            title += ", recorded live at the Old Town Hall on the second night of the festival";
        }
        if (how == "line")
            acts.push_back({1000, [&app, title](int t) { app.shot_typed(t, "Can't play " + title + "."); }});
        else if (how == "press3")
            acts.push_back({1000, [&app, artist, title](int t) { app.shot_track_toast(t, artist, title); }});
        else
            acts.push_back({1000, [&app, artist, title](int t) { app.shot_toast(t, artist, title); }});
        end = 1000 + num(1, 0);
        if (how == "shrink")
            acts.push_back({end - 300, [&app](int t) { app.shot_toast(t, "web ui", "changing files"); }});
        if (how == "press3")
            acts.push_back({end - 150, [&app](int t) {
                                app.event({Ev::TouchDown, t, fx_int(120), canvas_h() - fx_int(90)}, t);
                            }});
#endif
    } else if (kind == "toast") {
        enter_hub(kSongPivot);
        int at = knob(2600, 3);
        key(at + 200, Ev::KnobSelect);
        end = at + 200 + num(1, 0);
        if (f.size() > 2 && f[2] == "press")
            acts.push_back({end - 150, [&app](int t) { app.event({Ev::TouchDown, t, fx_int(120), fx_int(30)}, t); }});
    } else if (kind == "jackout") {
        acts.push_back({1000, [&player](int) { player.shot_jack_out(); }});
        acts.push_back({1050, [&player](int) { player.shot_jack_out(); }});
        end = 1000 + num(1, 0);
    } else if (kind == "holdlock") {
        if (f.size() > 2 && f[2] == "menu")
            acts.push_back({200, [&app](int t) { app.open_power_menu(t); }});
        acts.push_back({1000, [&app](int t) { app.event({Ev::HoldLocked, t}, t); }});
        end = 1000 + num(1, 0);
    } else if (kind == "usbdac") {
        std::string how = f.size() > 2 ? f[2] : "host", state = f.size() > 3 ? f[3] : "none";
        app.set_sys(&shot_sys);
        UsbDacState s;
        s.failed = state == "failed";
        s.up = !s.failed;
        s.live = state == "active" || state == "dop";
        s.configured = s.live || state == "connected" || state == "guard" || state == "toast";
        s.dop = state == "dop";
        s.rate = s.dop ? 176400 : num(4, 44100);
        acts.push_back({4000, [&app, s](int) { app.set_usb_dac(s); }});
        int at = knob(1000, 5) + 120;
        key(at, Ev::KnobSelect);
        at += 1800;
        acts.push_back({at, [&app](int t) { app.settings_page().switch_pivot((int)SettingsPage::Pivot::Connect, t); }});
        at += 1200;
        acts.push_back({at, [&app](int t) { app.settings_page().focus_on(SettingsPage::Key::UsbMode, t); }});
        key(at + 20, Ev::KnobSelect);
        at += 600;
        key(at, Ev::KnobCw);
        key(at + 20, Ev::KnobCw);
        if (board::kUsbDac)
            key(at + 40, Ev::KnobCw);
        key(at + 200, Ev::KnobSelect);
        at += 1800;
        if (how == "host" && state == "guard") {
            tap(at, fx_int(40), fx_int(20));
            at += 50;
        } else if (how == "host" && state == "toast") {
            acts.push_back({at, [&app](int t) { app.event({Ev::TouchDown, t, fx_int(120), fx_int(250)}, t); }});
            key(at + 50, Ev::KnobDouble);
            at += 50;
        } else if (how == "pull") {
            if (board::kBtCleared)
                app.set_bt(&shot_bt_send);
            fx x = canvas_w() / 2;
            const fx ys[] = {fx_int(8), fx_int(40), fx_int(90)};
            for (int i = 0; i < 3; i++)
                acts.push_back({at + i * 20, [&app, x, y = ys[i], i](int t) {
                                    app.event({i ? Ev::TouchMove : Ev::TouchDown, t, x, y}, t);
                                }});
            acts.push_back({at + 60, [&app, x, y = ys[2]](int t) { app.event({Ev::TouchUp, t, x, y}, t); }});
            at += 800;
            acts.push_back({at, [&app](int t) {
                                fx cx = 0, cy = 0;
                                if (app.pulldown().center(PullDown::Bluetooth, cx, cy))
                                    app.event({Ev::TouchDown, t, cx, cy}, t);
                            }});
            int hold = (int)(tok::input_keyHoldMs >> kFxBits);
            acts.push_back({at + hold + 50, [&app](int t) {
                                fx cx = 0, cy = 0;
                                if (app.pulldown().center(PullDown::Bluetooth, cx, cy))
                                    app.event({Ev::TouchUp, t, cx, cy}, t);
                            }});
            at += hold + 50;
        } else if (how == "wrap") {
            acts.push_back({at, [&app](int t) {
                                app.usb_dac_page().switch_pivot(app.usb_dac_page().pivots() - 1, t);
                                app.usb_dac_page().land();
                            }});
            at += 1000;
            drag(at, 190, 200, line(190, 200, 70, 200, 4));
        } else if (how == "eq") {
            acts.push_back({at, [&app](int t) { app.usb_dac_page().switch_pivot(UsbDacPage::Eq, t); }});
            at += 1000;
            if (state == "edit")
                at = eq_walk(at, "edit", [&app] { return app.usb_dac_page().eq_pane().output(); });
        } else if (how == "settings") {
            std::string out = f.size() > 4 ? f[4] : "";
            if (state == "output") {
                Prefs pr = shot_prefs.get();
                pr.usb_output = out == "bt" || out == "np" ? UsbOutput::Bluetooth : UsbOutput::Headphones;
                shot_prefs.set(pr, 0);
                app.set_prefs(&shot_prefs);
                if (out == "bt" || out == "sheet2")
                    acts.push_back({at - 500, [&app](int t) { app.bt_model(shot_bt({"headphones"}, t), t); }});
            }
            if (out == "nooutput")
                acts.push_back({at - 300, [&player](int) { player.shot_no_output(true); }});
            acts.push_back({at, [&app](int t) { app.usb_dac_page().switch_pivot(UsbDacPage::Settings, t); }});
            at += 1000;
            if (state == "feedback")
                key(at, Ev::KnobCw);
            if (state == "output")
                acts.push_back({at, [&app](int) { app.usb_dac_page().focus_on(UsbDacPage::Act::Output); }});
            if (state == "gain" || state == "feedback" || out == "sheet" || out == "sheet2") {
                key(at + 300, Ev::KnobSelect);
                at += 300;
            }
        }
        end = at + num(1, 500);
    } else if (kind == "style") {
        if constexpr (!board::kStyleUi) {
            fprintf(stderr, "funeos: shot style needs a board with the Style UI\n");
            return 2;
        } else {
            run = shot_run(f);
            auto moves_at = std::find(f.begin() + 1, f.end(), "moves");
            bool live = std::find(f.begin() + 1, f.end(), "idle") != f.end() ||
                        (moves_at != f.end() && std::find(moves_at, f.end(), "still") == f.end());
            app.shot_style_still(!live);
            if (!live)
                fprintf(stderr, "funeos: shot style idle and bar held at their start pose\n");
            static const std::pair<const char*, style::Screen> screens[] = {
                {"home", style::Screen::Home},          {"music", style::Screen::Music},
                {"albums", style::Screen::Albums},      {"artists", style::Screen::Artists},
                {"songs", style::Screen::Songs},        {"genres", style::Screen::Genres},
                {"folders", style::Screen::Folders},    {"playlists", style::Screen::Playlists},
                {"audiobooks", style::Screen::Audiobooks}, {"album", style::Screen::Album},
                {"np", style::Screen::Np},              {"artist", style::Screen::ArtistAlbums},
                {"genre", style::Screen::GenreAlbums},  {"playlist", style::Screen::Playlist},
            };
            std::string word = f.size() > 1 ? f[1] : "home";
            const auto* hit = std::find_if(std::begin(screens), std::end(screens),
                                           [&word](const auto& s) { return word == s.first; });
            if (hit == std::end(screens)) {
                fprintf(stderr, "funeos: shot style: no screen %s\n", word.c_str());
                return 2;
            }
            uint32_t n = (uint32_t)num(3, 0);
            if (!snap || n >= snap->music_albums()) {
                fprintf(stderr, "funeos: shot style: no album row %u in the library\n", n);
                return 1;
            }
            uint32_t album = snap->album_order(n);
            bool idle = std::find(f.begin() + 1, f.end(), "none") != f.end();
            bool mix = std::find(f.begin() + 1, f.end(), "mix") != f.end();
            style::Card card;
            for (const std::string& w : sf) {
                if (w == "pic" || w == "gone")
                    card.picture = w == "pic" ? kShotCardPicture : kShotCardGone;
                if (w == "text" || w == "long")
                    card.text = w == "text" ? kShotCardText : kShotCardLong;
                if (w == "sub")
                    card.subtext = kShotCardSub;
            }
            app.shot_style_card(card);
            if (!idle)
                acts.push_back({550, [&player](int) {
                                    if (player.duration_ms() > kShotStyleAt)
                                        player.seek_ms(kShotStyleAt);
                                }});
            int recent = -1, ahead = 0;
            for (const std::string& w : f) {
                if (w.size() > 6 && w.compare(0, 6, "recent") == 0 && std::isdigit((unsigned char)w[6]))
                    recent = std::atoi(w.c_str() + 6);
                if (w.size() > 5 && w.compare(0, 5, "ahead") == 0 && std::isdigit((unsigned char)w[5]))
                    ahead = std::atoi(w.c_str() + 5);
            }
            auto played_row = [&marks, snap, n](int k) {
                const LibAlbum& other = snap->album(snap->album_order((n + (uint32_t)k) % snap->music_albums()));
                marks.played(snap->track(snap->album_track(other.first)).id);
            };
            if (std::find(f.begin() + 1, f.end(), "short") != f.end()) {
                played_row(1);
            } else if (recent >= 0) {
                for (int k = recent; k >= 1; k--)
                    played_row(k);
                for (int k = ahead + 1; k >= 2; k--)
                    played_row(k);
            } else if (std::find(f.begin() + 1, f.end(), "empty") == f.end()) {
                seed("full");
            }
            bool playing = std::find(f.begin() + 1, f.end(), "play") != f.end();
            if (!idle)
                acts.push_back({500, [&player, snap, playing, mix, n](int) {
                                    player.play(style_tracks(*snap, n, mix), 0, PlayIntent::InOrder);
                                    if (!playing)
                                        player.pause();
                                }});
            if (std::find(f.begin() + 1, f.end(), "volcap") != f.end()) {
                acts.push_back({500, [&player](int) { player.set_volume(255, 0); }});
                key(1000, Ev::VolUp);
                key(1100, Ev::VolUpRelease);
            }
            if (std::find(f.begin() + 1, f.end(), "sleep999") != f.end())
                acts.push_back({500, [&app](int t) { app.start_sleep(999, t); }});
            if (std::find(f.begin() + 1, f.end(), "phone") != f.end()) {
                app.force_bt_scope(true);
                app.set_bt(&shot_bt_send);
                std::vector<std::string> fl = {"active"};
                if (std::find(f.begin() + 1, f.end(), "art") != f.end())
                    fl.push_back("art");
                acts.push_back({0, [&app, fl](int t) { shot_model(app, fl, t); }});
            }
            if (std::find(f.begin() + 1, f.end(), "web") != f.end()) {
                app.set_web(&shot_web_send);
                acts.push_back({650, [&app](int) { app.web_back(); }});
                acts.push_back({800, [&shot_prefs](int t) {
                                    Prefs pr = shot_prefs.get();
                                    pr.wifi_radio = false;
                                    shot_prefs.set(pr, t);
                                }});
            }
            if (std::find(f.begin() + 1, f.end(), "webidle") != f.end()) {
                app.set_web(&shot_web_send);
                acts.push_back({650, [&app](int) { app.web_back(); }});
            }
            bool rx_stay = std::find(f.begin() + 1, f.end(), "rxstay") != f.end();
            bool rx = rx_stay || std::find(f.begin() + 1, f.end(), "rx") != f.end();
            if (rx || std::find(f.begin() + 1, f.end(), "signin") != f.end()) {
                app.stream_model(shot_stream("", "tidal", "TIDAL"), 0);
                app.set_svc_send(&shot_svc);
                app.svc_model(shot_svc_views("phonelogin", false), 0);
                if (rx)
                    acts.push_back({650, [&app](int t) { app.shot_style_rx(true, t); }});
                if (!rx_stay)
                    acts.push_back({700, [&app](int t) {
                                        app.svc_note(SvcNote{"tidal", SvcLogout::Dropped, false, true,
                                                             SvcNoteKind::PhoneLogin},
                                                     t);
                                        app.svc_model(shot_svc_views("phonelogin", true), t);
                                    }});
                acts.push_back({800, [&app, &shot_prefs, rx, rx_stay](int t) {
                                    if (rx) {
                                        if (!rx_stay)
                                            app.shot_style_rx(false, t);
                                        return;
                                    }
                                    Prefs pr = shot_prefs.get();
                                    pr.streaming = false;
                                    shot_prefs.set(pr, t);
                                }});
                acts.push_back({900, [&shot_svc](int) {
                                    for (const std::string& msg : shot_svc.sent)
                                        fprintf(stderr, "funeos: shot style svc sent %s\n", msg.c_str());
                                }});
            }
            style::Screen which = hit->second;
            bool by_row = which == style::Screen::ArtistAlbums || which == style::Screen::GenreAlbums ||
                          which == style::Screen::Playlist;
            if (which == style::Screen::Playlist && std::find(f.begin() + 1, f.end(), "shrink") != f.end()) {
                acts.push_back({800, [&app, n](int) {
                                    std::shared_ptr<const PlaylistSet> ls = app.link_lists();
                                    if (!ls || n >= ls->lists.size()) {
                                        fprintf(stderr, "funeos: shot style: no playlist row %u to drop\n", n);
                                        return;
                                    }
                                    auto cut = std::make_shared<PlaylistSet>(*ls);
                                    cut->lists.erase(cut->lists.begin() + n);
                                    app.set_playlists(std::move(cut));
                                }});
            }
            auto reload_lib = [&app, &dirs](bool read) {
                std::vector<uint8_t> b;
                LibHeader h;
                std::string file = dirs.data + "/" + kLibFile, pfile = dirs.data + "/" + kPathsFile;
                read = read && read_file(file, b, kLibCap) && b.size() >= sizeof h;
                if (read) {
                    memcpy(&h, b.data(), sizeof h);
                    h.paths_stamp++;
                    memcpy(b.data(), &h, sizeof h);
                }
                int fd = read ? ::open(pfile.c_str(), O_RDONLY | O_CLOEXEC) : -1;
                std::string err;
                std::shared_ptr<const Snapshot> s;
                if (fd >= 0)
                    s = Snapshot::from(std::move(b), fd, &err);
                if (!s) {
                    fprintf(stderr, "funeos: shot style: no reloaded library %s\n", err.c_str());
                    return false;
                }
                app.set_library(s, newest_albums(*s, dirs.data, kNewest), Folders::build(*s, pfile), {},
                                SearchIndex::build(s));
                return true;
            };
            if (which == style::Screen::Playlist && std::find(f.begin() + 1, f.end(), "reload") != f.end()) {
                auto held = std::make_shared<std::shared_ptr<const PlaylistSet>>();
                acts.push_back({800, [&app, reload_lib, held, n](int) {
                                    std::shared_ptr<const PlaylistSet> ls = app.link_lists();
                                    if (reload_lib(ls && n < ls->lists.size()))
                                        *held = ls;
                                }});
                acts.push_back({1200, [&app, held](int) {
                                    if (!*held)
                                        return;
                                    auto next = std::make_shared<PlaylistSet>(**held);
                                    next->stamp = app.hub().library()->head().paths_stamp;
                                    app.set_playlists(std::move(next));
                                }});
            }
            auto tap_hit = [&app, &acts](int at, style::Target want) {
                auto down = std::make_shared<Event>(Event{Ev::TouchUp});
                acts.push_back({at, [&app, want, down](int t) {
                                    Rect r = app.shot_style_rect(want);
                                    if (r.empty()) {
                                        fprintf(stderr, "funeos: shot style: no tap target %d %d on the screen\n",
                                                (int)want.hit, want.n);
                                        return;
                                    }
                                    Event e = std_event({Ev::TouchDown, t, fx_div(fx_int((r.x0 + r.x1) / 2), tok::u),
                                                         fx_div(fx_int((r.y0 + r.y1) / 2), tok::u)});
                                    fprintf(stderr, "funeos: shot style tap %d %d at %d %d\n", (int)want.hit, want.n,
                                            e.px_x >> kFxBits, e.px_y >> kFxBits);
                                    *down = e;
                                    app.event(e, t);
                                }});
                acts.push_back({at + kTapLift, [&app, down](int t) {
                                    if (down->kind != Ev::TouchDown)
                                        return;
                                    Event e = *down;
                                    e.kind = Ev::TouchUp;
                                    e.ms = t;
                                    app.event(e, t);
                                }});
            };
            auto tap_at = std::find(f.begin() + 1, f.end(), "tap");
            if (tap_at != f.end()) {
                static const std::pair<const char*, style::Hit> hits[] = {
                    {"item", style::Hit::Item}, {"hero", style::Hit::Hero},     {"recentnp", style::Hit::Recent},
                    {"row", style::Hit::Row},   {"header", style::Hit::Header},
                };
                std::string what = tap_at + 1 != f.end() ? *(tap_at + 1) : "";
                const auto* h = std::find_if(std::begin(hits), std::end(hits),
                                             [&what](const auto& w) { return what == w.first; });
                if (h == std::end(hits)) {
                    fprintf(stderr, "funeos: shot style: no tap target %s\n", what.c_str());
                    return 2;
                }
                bool one = h->second == style::Hit::Hero || h->second == style::Hit::Header;
                tap_hit(900, {h->second, one ? 0 : num((size_t)(tap_at - f.begin()) + 2, 0)});
            }
#if FD_DEVCTL || !defined(FD_ALSA)
            auto page_at = std::find(f.begin() + 1, f.end(), "pagetap");
            if (page_at != f.end()) {
                auto page_tap = [&app, &broken, &acts](int at, std::string part, std::string arg) {
                    auto down = std::make_shared<Event>(Event{Ev::TouchUp});
                    acts.push_back({at, [&app, &broken, part, arg, down](int t) {
                                        fx x = 0, y = 0;
                                        bool ok = app.shot_page_point(part, arg, x, y);
                                        Event e = std_event({Ev::TouchDown, t, x, y});
                                        fprintf(stderr, "funeos: shot page tap %s %s at %d %d hit %d\n", part.c_str(),
                                                arg.c_str(), e.px_x >> kFxBits, e.px_y >> kFxBits, (int)ok);
                                        if (!ok) {
                                            broken = true;
                                            return;
                                        }
                                        *down = e;
                                        app.event(e, t);
                                    }});
                    acts.push_back({at + kTapLift, [&app, down](int t) {
                                        if (down->kind != Ev::TouchDown)
                                            return;
                                        Event e = *down;
                                        e.kind = Ev::TouchUp;
                                        e.ms = t;
                                        app.event(e, t);
                                    }});
                };
                std::string part = page_at + 1 != f.end() ? *(page_at + 1) : "";
                std::string arg = page_at + 2 != f.end() ? *(page_at + 2) : "";
                if (arg == "wifi") {
                    app.set_wifi(&shot_wifi_send);
                    acts.push_back({500, [&app](int t) { app.wifi_model(shot_wifi("starting"), t); }});
                }
                int at = 2000;
                if (part != "header")
                    for (int k = 0; k < 8; k++, at += 800)
                        page_tap(at, "pivot", part == "pivot" ? arg : arg == "wifi" ? "connect" : "display");
                if (part == "row" || part == "sheet")
                    page_tap(at, "row", part == "row" ? arg : "style");
                if (part == "sheet")
                    page_tap(at += 800, part, arg);
                if (part == "header")
                    page_tap(at, part, arg);
            }
#endif
            if (std::find(f.begin() + 1, f.end(), "prevhold") != f.end()) {
                key(1100, Ev::PrevDown);
                key(1500, Ev::PrevHold);
            }
            if (std::find(f.begin() + 1, f.end(), "nextdown") != f.end())
                key(1100, Ev::NextDown);
            if (std::find(f.begin() + 1, f.end(), "playdown") != f.end())
                key(1100, Ev::PlayDown);
            bool on_albums = std::find(f.begin() + 1, f.end(), "onalbums") != f.end();
            acts.push_back({600, [&app, &f, which, album, by_row, n, on_albums](int) {
                                uint32_t item = which == style::Screen::Album ? album : by_row ? n : kNone;
                                if (which == style::Screen::Folders && f.size() > 4) {
                                    std::string dir = f[4];
                                    std::replace(dir.begin(), dir.end(), '+', '/');
                                    const Folders* fs = app.hub().folders().get();
                                    item = fs ? fs->find(dir) : kNone;
                                    if (item == kNone) {
                                        fprintf(stderr, "funeos: shot style: no folder %s in the library\n",
                                                dir.c_str());
                                        return;
                                    }
                                }
                                if (on_albums)
                                    app.shot_style(style::Screen::Albums, kNone);
                                app.shot_style(which, item);
                            }});
            frame_hook = [&app](int t) { app.shot_style_feed(t); };
            end = 600 + num(2, 1000);
#ifndef FD_ALSA
            auto moves = std::find(f.begin() + 1, f.end(), "moves");
            if (moves != f.end()) {
                const std::vector<MotionCase>& cases = motion_cases();
                std::string name = moves + 1 != f.end() ? *(moves + 1) : "";
                auto m = std::find_if(std::begin(cases), std::end(cases),
                                      [&name](const auto& c) { return name == c.name; });
                if (m == std::end(cases)) {
                    fprintf(stderr, "funeos: shot style: no moves case %s\n", name.c_str());
                    return 2;
                }
                const MotionStart& go = m->start;
                if (go.screen != which || go.row != n || go.play != playing || go.mix != mix ||
                    go.onalbums != on_albums || go.none != idle) {
                    fprintf(stderr, "funeos: %s: start differs from the shot word\n", m->name);
                    return 2;
                }
                end = 1200;
                for (const MotionStep& st : m->steps)
                    motion_inputs(
                        st, end + st.at, [&](int at, style::Target want) { tap_hit(at, want); },
                        [&](int at, Ev e, int x, int y) {
                            std_ev(at, e, fx_div(fx_int(x), tok::u), fx_div(fx_int(y), tok::u));
                        },
                        [&](int at, Ev e) { key(at, e); });
                if (name == "volume")
                    acts.push_back({end, [&player](int) { player.set_volume(160, 0); }});
                if (name == "homeend") {
                    acts.push_back({end, [&player](int) {
                                        if (player.duration_ms() > 1000)
                                            player.seek_ms(player.duration_ms() - 1000);
                                    }});
                    acts.push_back({end + 1000, [&player](int) { player.next(); }});
                }
                if (name == "homeclear" || name == "homeclearlimit")
                    acts.push_back({end + (name == "homeclear" ? 600 : 2600), [&marks](int) { marks.clear(); }});
                if (name == "homerescan")
                    acts.push_back({end + 800, [reload_lib](int) { reload_lib(true); }});
                auto touch_at = [&app, &acts](int at, std::function<bool(fx&, fx&)> where, const char* what) {
                    auto down = std::make_shared<Event>(Event{Ev::TouchUp});
                    acts.push_back({at, [&app, where, what, down](int t) {
                                        fx x = 0, y = 0;
                                        bool ok = where(x, y);
                                        Event e = std_event({Ev::TouchDown, t, x, y});
                                        fprintf(stderr, "funeos: shot style touch %s at %d %d hit %d\n", what,
                                                e.px_x >> kFxBits, e.px_y >> kFxBits, (int)ok);
                                        if (!ok)
                                            return;
                                        *down = e;
                                        app.event(e, t);
                                    }});
                    acts.push_back({at + kTapLift, [&app, down](int t) {
                                        if (down->kind != Ev::TouchDown)
                                            return;
                                        Event e = *down;
                                        e.kind = Ev::TouchUp;
                                        e.ms = t;
                                        app.event(e, t);
                                    }});
                };
                if (name == "sharedband") {
                    auto facts = [&app](const char* when) {
                        return [&app, when](int) {
                            SettingsPage& s = app.settings_page();
                            int n = s.row_count();
                            fprintf(stderr,
                                    "funeos: shot style facts %s settings %d eq %d rows %d first y %d last y %d scroll "
                                    "%lld of %lld\n",
                                    when, (int)app.at_top(PageId::Settings), (int)app.at_top(PageId::Eq), n,
                                    n > 0 ? s.row_px(0) : -1, n > 0 ? s.row_px(n - 1) : -1,
                                    (long long)s.scroll().pos(), (long long)s.scroll().limit());
                            EqPane* q = app.eq_pane();
                            if (!q)
                                return;
                            std::string mode = "none";
                            for (const EqPane::ERow& r : q->rows())
                                if (r.kind == EqPane::ERow::Mode)
                                    mode = r.value;
                            fprintf(stderr,
                                    "funeos: shot style facts %s eq rows %zu mode %s graphic %d visible %d to %d "
                                    "editing %d\n",
                                    when, q->rows().size(), mode.c_str(), (int)app.eq_store().graphic(q->output()),
                                    q->list().first_visible(), q->list().last_visible(), (int)q->editing());
                        };
                    };
                    touch_at(
                        end + 2200,
                        [&app](fx& x, fx& y) {
                            bool ok = app.shot_page_point("row", "first", x, y);
                            x = fx_div(fx_int(660), tok::u);
                            return ok;
                        },
                        "first row");
                    acts.push_back({end + 2800, facts("after row tap")});
                    acts.push_back({end + 2900, facts("before drag")});
                    acts.push_back({end + 4100, facts("after drag")});
                    acts.push_back({end + 4800, facts("after band tap")});
                    acts.push_back({end + 5400, [&app](int t) { app.shot_open_page(PageId::Eq, t); }});
                    acts.push_back({end + 5700, facts("eq opened")});
                    acts.push_back({end + 5800, [&app](int t) {
                                        EqStore& st = app.eq_store();
                                        int o = app.eq_page().eq_pane().output();
                                        if (st.graphic(o)) {
                                            for (int b = 0; b < fa::kEqStageBands; b++)
                                                st.step_gain(o, b, 1, false, t);
                                        } else {
                                            EqSnap s = st.snapshot(o);
                                            s.key = "custom";
                                            st.restore(o, s, t);
                                        }
                                        app.shot_eq_changed(t);
                                    }});
                    acts.push_back({end + 6100, facts("eq set")});
                    touch_at(
                        end + 6200,
                        [&app](fx& x, fx& y) {
                            const EqPane& p = app.eq_page().eq_pane();
                            for (size_t i = 0; i < p.rows().size(); i++) {
                                EqPane::ERow::Kind k = p.rows()[i].kind;
                                if (k != EqPane::ERow::Preamp && k != EqPane::ERow::Gain)
                                    continue;
                                Rect r = p.row_rect((int)i, 0);
                                x = fx_div(fx_int((r.x0 + r.x1) / 2), tok::u);
                                y = fx_div(fx_int((r.y0 + r.y1) / 2), tok::u);
                                return !r.empty();
                            }
                            return false;
                        },
                        "eq edit row");
                    acts.push_back({end + 6700, facts("before last path")});
                    acts.push_back({end + 7600, facts("after last path")});
                }
                if (name == "homeupshared")
                    acts.push_back({end + 2000, [&app](int) { app.shot_style(style::Screen::Albums, kNone); }});
                if (name == "homeupguard")
                    acts.push_back({end + 600, [&app](int t) { app.shot_open_page(PageId::Bt, t); }});
                if (name == "homeswitch") {
                    acts.push_back({end + 600, [&app, &shot_prefs](int t) {
                                        Prefs pr = shot_prefs.get();
                                        pr.ui_style = style::UiStyle::Base;
                                        app.shot_apply_prefs(pr, t);
                                    }});
                    acts.push_back({end + 1800, [&app, &shot_prefs](int t) {
                                        Prefs pr = shot_prefs.get();
                                        pr.ui_style = style::UiStyle::Rail;
                                        app.shot_apply_prefs(pr, t);
                                    }});
                }
                run = m->length * 60 / 1000 + 1;
            }
#endif
        }
    } else {
        fprintf(stderr, "funeos: FUNEOS_SHOT_SCREEN is home[:SEED[:wrapbt|wrapbtpast]], bookhome[:SEED[:off]], qp:MS[:SEED[:N[:play[:homeknob:K]]]], qpx:MS[:SEED[:N[:play[:homeknob:K]]]], qpswipe:MS[:low|band], homeleave:MS[:drag[:X]|fling|rest|pull], heldask:MS:pair|pairmove|usb, hub[:PIVOT[:N[:play[:up]]]|:play]], hub:MS:empty:PIVOT, hub:MS:booksonly, "
                        "keep:MS[:paused|long] and mini:MS[:np][:toast] (pb), usbdialog:MS[:hub][:play][:cancel][:unplug], storage:MS[:leave|poweroff|hold[:mount|:close]|working[:card][:hold]], rescan:MS[:N|end|fail|nocard|rebuild|hold[:close]], mount:MS[:wait|repair|scannew|checkcard[+hold][+vol][:N]|bootknown|bootapply|bootnew], poweroff:MS:update|wait|abandon|holdfmt, note:MS:N, lowbatt:MS, powerusb:MS[:usb], "
                        "settings:MS[:N|edit[:N]|npback|editkey:ROW[:N|parked|hold|wrap|close]|focus:ROW[:earlong|earsplit|earthree|eqone|normal|quiet]|bgpick|led[:N[:sheet[:close]|color|bright]]|playthrough:row|rowlib|pick|long|loading|loaded|nocard|favunread|favunreadoff|favunreadpick|scrobble[:parked[:unfocused]]|autobt|row:btnp|row:eq|rate:RATE:pcm[:unf|swap]|rate:RATE:dop[:unf|swap]|accent|folders|about|clock|type:STATE|bottom|pivot:NAME[:N|bottom][:lyricsmv][:usbmodeweb][:webfailed][:ejected]|pivot:N|update|updated|updatefail:N|fwpick|fwkeep|imagenotice[:16[:scrolled]|long|row] (a30, a40, a50)|format[:confirm|unread|screen|done|fail]|recovery|powermenu|hold[:pick|set|row]|suspend[:jackin]|reboot], "
                        "playlists:MS[:N|sheet|none|make|move|qsheet|qadd|qclear|qcleared|favclear|favcleared|npsheet|npremove|npadd|npadded|play|unread|unreadopen|unreadrow|favunread], pledit:MS:pick|many|new|full|favfull|sheet|delete, plview:MS[:sheet|moved|fav|play|fav:play|favunread|empty|head:ja|ar|th|en|@TITLE (no play)], history:MS[:N[:play]|new[:play]|t5|sheet|empty[:new]|th], eq:MS[:custom|band|edit|file|bands|addband|fullbands|save|saved|delete|t5|graphic|gband|gtop|gpreset|gsave|gnamed|import|importing|imported|peak|peakzero|peakedit], saver:MS[:toast|dialog|photo|cjk|accent|qj|long|cjkalbum|th][:nextMS][:volMS][:voltouchMS][:hideMS], saver:a|b|d|e|f|h|s1|k|p|r|j|l|m|n|q|interlude:MS[:cjk|long|cjkalbum|qm4|3em|CASE[:pPOS][:photo[:light]]][:nextMS][:volMS][:voltouchMS][:hideMS][:runN], saver:gap, lyscene:CASE[:MS][:pPOS][:walk] (CASE lylatin, lycjk, ly4k, ly64k, lyplain, lyfew, lygap, lyrtl, lytrack), added:MS, artist:MS[:WHO[:N[:songs[:play]]|:play]], album:MS[:WHO[:N|0[:play|x[:LIFT|tap:MS]]]][:sheet|addfocus|press0|press1|press2|rowdrag], artistx:MS[:WHO], albumx:MS[:WHO], songdel:MS[:long|:sheet][:unread], "
                        "queue:MS[:N|empty|gone[:tap]|head|count|headclear|removed|removelast|movemid|moveask|moverefused|moved], queuex:MS, queuesheet:MS[:N], sheet:MS[:artist|album|albums|songs|genres|playlists|folders|qp[:history]|qplong], hold:MS, "
                        "folders:MS[:DIR[+DIR...][:N[:play]|:jump]], props:MS:DIR[+DIR...][:row|np], "
                        "find:MS:vol|sheet|title|artist|loading|results|nothing|nonet|cardfull|failed[:DETENTS], "
                        "t5:MS[:PIVOT[:FROM[:N|@ROW|tap]]], t5artist:MS, gswipe:MS[:hub|cancel|clip[:right]|clipback[:right]|clipstop[:right]|edge|edger|np|nppair:@TITLE:@TITLE|npup|npcancel|npjitter|npjitterart|npvert|follow[:play]|followback[:play]|closedrag[:play]|closeback[:play]|closescrolled[:play]|turn[:play]|openscrolled[:play]|artist|artiststop|hubwrap|hubwrapback|settingswrap|settingswrapback|artistwrap|searchwrap|edgeturn], scan:N[:PIVOT], "
                        "nptitle:MS, npswap:MS, npline:MS:artist|album[hold|go|back|key|many], npartist:MS, nphour:MS, npalbum:MS:clear|cut:@ALBUM, npalbum:MS:title|titlenext|titlenav:@TITLE, ringpress:MS:home|np0|np1|np2|npbt0|lymode1|backnp|backalbum|album0|album1|album2|artist0|artist2|pairbt|pairapp:rest|down|held|tap|up[:series], "
                        "rowpress:MS:hubsongs|hubsongsend|hubalbums|hubalbumslong|hubletter|hubletterfocus|artistsongs|artistart|album|queue|playlists|history|favorites|btphone|bthead|btarc|btpulse|wifi|home|quickplay|quickplayr|qpplaying|qpplayingbox|svcgrid|apps|albcol|albcolletter|albcolring|jump|jumpsearch:rest|down|held|tap|up|cancel|pan|capture|np[:series], press:MS:header|pivot|home|setting|eq|dialog|volexit[:down|held|up], lyind:MS[:CASE], lyslide:MS[:CASE[:GAP]], lystick:MS[:CASE], seek:MS[:X], t2:MS, t2n:MS, t4:MS[:settings|N], t4h:MS[:settings|playlists[:in]], t4n:MS, t4nback:MS[:artist|album][:key|in][:qpoff], t3:MS[:settings|N], t3m:MS, t4m:MS, t4mtile:MS, "
                        "t3c:MS[:back], albcol:MS:@ALBUM, t3a:MS[:back], t3aartist:MS[:back], t3zartist:MS[:back], t2settings:MS, ao1:MS, eqrows:MS[:add[:tap][:close]|:remove[:GAP|:two|:five][:tap|:cut|:turn]|:pick:profile|preset|mode], eqrows:MS:save|update|reset[:cut][:top][:press][:key|:kept|:leaving|:entering], fling:PIVOT:MS[:SPEED[:FROM[:GAP[:LAG[:MOVES[:PHASE[:START]]]]]]], t12:MS[:close|edge|thumb], "
                        "t13:MS, t13x:MS, t14:MS[:PIVOT], t14x:MS[:PIVOT], t14p:MS:songs, t14back:MS[:PIVOT], jump:MS[:top|mid|end|exit|search|books|fling|strip|toast|tap], np[:MS[:N[:ring1]]], fav:MS[:tap|broken|off|card|ro|full|unread], bookkeys:MS[:slow|:long|:rings][:speed], bookpage:MS[:long|:six|:names|:kana[:tag]][:rows|:last|:delsheet|:delfile[:ask[:turns|:turnup]]|:delbook|:sheet][:he|:cjk|:ar][:other], bookhist:MS[:sheet[:qpoff][:end|:pin]], t8:MS[:N[:pause|next|nextfade|nextlive|touchback|queue]], t9:MS[:N], "
                        "t8home:MS, t8artist:MS, npopen:MS[:home|hub|back|knob|lift|ring][:padright][:ring][:photo][:late[:turn|:swap|:vol]], play-open:MS:hub-row|album-row|artist-row|artist-ring|sheet|navshuffle[:late][:back][:song][:photo], qpnp:MS[:glyph|:glyphctl][:photo], t8qp:MS[:photo], "
                        "qptile:MS:new|pin|history[:late][:end|:part][:glyph|:glyphctl], qpknob:MS, qpknob2:MS, "
                        "qppin:MS, bdre:MS, qprelease:MS, qpscroll:MS:DY[:glide][:in], homedrag:MS, npone:MS, npstrip:MS, saverwake:MS[:photo][:tap2][:blur][:home], saverbd:MS[:blur|:zune], "
                        "selkey:MS[:HOLD], qppress:MS[:TILE]:down|hold|act|slop|pan, "
                        "vol:MS[:home|seek|full|next|close|plus|minus|plusat:D|lines:CASE|tilt:X:Y|tiltup:X:Y:UP|swipe:X:Y|swipelong:X:Y|holdkey|holdfull|holdglyph|holdprev|holdrunin|holdlinger|lingervol|lingerhold], pulldown:MS[:rest|home|page|wifi|sleep|sleep999|wrap|wrappast|close[:series]|pageclose[:series]|press:ITEM|cancel:ITEM|tap:ITEM[:REST[:left|left999]]|hometap:ITEM[:REST[:left|left999]]|hold:bt|hold:wifi|guard:bt][:full|vol|white|low|clockoff], toast:MS[:press|wrap|wrap3|line|shrink|press3|intl|long], eqmissing:MS, throughgone:MS, throughunread:MS[:fav], jackout:MS, usbdac:MS[:host|pull|eq|wrap|settings[:STATE[:RATE]]], abl:MS[:sheet|one|long|bt|ok|wrong|stale|notfound|refused|busy|timeout|closed|nolink|nolinkok|nolinkstale|nolinkfull|nolinklong|nolinklongok|keys], apk:MS[:photo|photoold|pickonly|bt|shown|posted|refused|busy|timeout|closed|one|multi|artists|asking], kb:MS[:STATE[:ARGS]][:lime|yellow], search:MS[:kb|kblong|kana|artists|albums|songs|empty|long|longalbums|longq|sheet|sheetend|play|playalbums|jumptap:PIVOT|jumptapdone:PIVOT|blank|hits:SUB|toheader[:SUB]|clear|cleared[:cancel]|switch[:none]|switchlate], wifi:MS[:STATE], lastfm:MS[:settings|users|phone|held|paused|signing|lbheld|lbpaused|nouser|sheet|againsheet|nousersheet|longsheet|confirm|lbconfirm|againin|againnolink|lbagainin|nolink|starting|pending|pendingsec|expired|done|donenouser|failed|nonet|cancelled], webui:MS[:row|erase|rise|forgetall|dropaccount|emptytrash|trashchanged|leave[:no]|pair|pairreset|rownolabel|erasenolabel|toastnolabel|erasing|trash], webui:MS:address:starting|failed|stopped|notready|port80busy|usb|usblong|toast|waiting|slowed|playing|unitlow|unitlowtoast|pair|nochanges|cardlong|nonetwork|labellong, webnp:MS[:paused|rings|long|volume|fav|gone|noart|vol0|vol100|wide|saver|savergone|lock|lockgone|locknolabel|nav|volpaused|volgone|volnone|seek|statusvol|nolabel|volnolabel|line|linenolabel|sheet|pull|pullnolabel], nav:MS:home|hub|grid|quickplay|letter|jump|settings|settingsedit|sheet|dialog|eqedit|power|storage|volhold, style:SCREEN[:MS[:N[:DIR[+DIR...]]]][:none|short|empty|recentK[:aheadP]][:play][:mix][:onalbums][:phone[:art]][:web|webidle|rx|rxstay|signin][:shrink|reload][:tap:item|hero|recentnp|row|header[:K]][:idle][:moves:CASE[:still]][:volcap][:sleep999][:prevhold][:nextdown|playdown][:pagetap:header|pivot:NAME|row:style|row:wifi|sheet:K][:runN][:pic|gone][:text|long][:sub][:teal|red] (a board with the Style UI; SCREEN home, music, albums, artists, songs, genres, folders, playlists, audiobooks, album, np, artist, genre or playlist; N the album row played, from 72 s when its track runs longer, the album page's, and the artist, genre or playlist row the page opens; shrink a list set without that playlist swapped in at 800 ms; reload the library swapped at 800 ms for the same one with a new paths stamp, so the list set resets, and the set back at 1200; tap a touch at 900 and its lift at 950 on the centre of Home's item K, its playing hero, Recent cover K (recentnp: its song plays and Now Playing opens), row K or the header (the album and playlist pages' title block); idle the idle bands and the Now Playing bar moving in every frame, where a shot holds them at their start pose; moves:CASE the case's inputs from 1200 ms, with its frames at 60 fps from 1200 ms to the case's end, the idle bands and the bar moving unless still follows (CASE rest: no input, 1000 ms; nav: taps on Music at 600, on Albums at 1800 and on album row 1 at 3100, edge swipes at 4700 and 6400 and the header at 7600, 8600 ms; homenp, from Home with album row 1 playing: a tap on the hero at 600 and an edge swipe at 1800, 3000 ms; homescroll, from Home with album row 1 playing: a slow drag 840 px up at 600, one 840 px down at 2400 and an upward fling at 4200, 6600 ms; homenext, from Home with album row 1 playing: Next at 600, 3000 ms; homeend, from Home with album row 1 playing: the track sought to 1 s before its end at the case's start and Next at 1000, the host's stand in for a song's end, 4000 ms; homeprev, the same start: Next at 600 and Prev at 2400, 4200 ms; homenextmix, from Home with a mixed queue: Next at 600, 3000 ms; homebatch, from a mixed queue: Next at 600, 720 and 840, 3600 ms; hometwo: Next at 600 and 2400, 4200 ms; hometwoback: a tap on item row 0 at 600, an edge swipe at 1800 and Next at 2100 and 2200, 4200 ms; homepull: a drag 120 px down at 600, 3000 ms; edgeright: a tap on Home's Music item at 600 and a right edge swipe from x 716 to 428 at y 640 at 1800, 3400 ms; homeup, from Albums: a tap on album row 1 at 600 and a bottom edge swipe from y 1276 to 988 at x 360 at 1800, 3400 ms; homeupmusic: a tap on Home's Music item at 600 and that swipe at 1800, 3400 ms; homeupnp: a tap on the hero at 600 and that swipe at 1800, 3000 ms; homeupdeep and homeupdeepphone (the latter with phone in the shot word), from Music with album row 1 playing: taps on its Albums row at 600 and album row 1 at 1800, PlayDouble at 3100 and that swipe at 4400, 6000 ms; bandtap, from Albums: a tap at x 660, y 600 at 600, 2400 ms; banddrag: a drag at x 660 from y 900 to 500 at 600, 2400 ms; homeband: a drag 300 px up at 600 and a drag at x 360 from y 1260 to 900 at 1800, 3600 ms; bandfling, from Albums: an upward fling at 600 and a tap at x 360, y 1260 at 900, 3000 ms; sharedband: a tap on Home's Settings item at 600, a tap at x 660 on the Settings page's first row at 2200, a drag at x 660 from y 700 to 400 at 3000, a tap at x 360, y 1260 at 4200, EQ opened at 5400, a custom profile set at 5800 (in graphic mode every band stepped up one), a tap on its first preamp or gain row at 6200 and a right edge swipe at 6800, 8200 ms; homeupshared: a tap on Home's Settings item at 600, Albums opened over it at 2000 and the bottom edge swipe at 3000, 4600 ms; homeupguard, with phone in the shot word: the Bluetooth page opened at 600 and the bottom edge swipe at 1800, 3400 ms; corner, from Albums: a swipe up from x 700, y 1260 at 600, a tap on Home's Music item at 2200 and a swipe left from there at 3600, 5000 ms; hold, from Albums: a key press with hold on at 600, 1400 and 2500, 5000 ms; holdhome, from Home with album row 1 playing: a key press with hold on at 600, a tap on the hero at 3000 and a key press with hold on at 4400, 7000 ms; holdskip, from Albums with album row 1 playing: Next at 600, a key press with hold on at 1000 and Next at 2200, 5200 ms; holdtap, from Albums: a key press with hold on at 600 and a tap at x 404, y 1065 on the hold card at 1400, 3400 ms; scrub, from Songs, and scrubalbums, from Albums: a drag down the right edge at x 716 from y 700 to y 1200 in 50 moves at 600 and one up from y 1200 to y 330 in 60 moves at 2400, 4200 ms; homeclear: the history cleared at 600, 2400 ms; homeclearlimit: a fling at 600 and the history cleared at 2600, 4400 ms; hometapmove, hometaparrive and hometapsplit: Next at 600, a tap on Recent cover 1, 0 or 3 at 860 and an edge swipe at 2600, 4000 ms; homemovemid: Next at 600, a tap on item row 0 at 860 and an edge swipe at 2600, 4000 ms; homeswitch: the base UI at 600 and RAIL again at 1800, 4200 ms; homerescan: Next at 600 and a library reload at 800, 3000 ms; homelimitnext: a fling at 600 and Next at 2600, 4400 ms; homegrowlimit: a fling at 600, a tap on Recent cover 6 at 2600 and an edge swipe at 4000, 5400 ms; homeheroscroll and homeherosmall, from Home paused: a drag 200 or 100 px up at 600, a tap on the hero at 1800 and an edge swipe at 3200, 4600 ms; homebands: a drag 480 px up at 600, a tap on item row 0 at 1800 and an edge swipe at 3200, 4600 ms; homekeyscroll: a drag 300 px up at 600, Next at 1800, a tap on item row 1 at 3400 and an edge swipe at 4600, 6000 ms; idle: from Home playing, Music at 1000, back at 2400 and Next at 11000, 30000 ms; fling, from Albums: an upward fling at 600 and a tap at x 340, y 600 at 2712 that opens the album there, 4200 ms; barnp, from Home with nothing playing: taps on Music at 4200, the header at 5400 and Recent cover 0 at 9200, which plays its song and opens Now Playing, 10300 ms; album, from Albums: taps on album row 1 at 600 and on its track row 1 at 2200, an edge swipe at 3800 and the header at 5410, 6910 ms; keys, from Albums with the mix from row 1 paused: PlayDouble at 0, Next at 1800 and 3300, Prev at 4600, Play at 5900 and 7100, PlayDouble at 8300, Next at 9510, the header at 12310 and 13110, Next at 13910, PlayDown at 15110 and VOL+ at 16310 and 16460, 18260 ms; rapid, on Now Playing with the mix from row 1 paused: Next at 500, 620, 740 and 960 and Prev at 2240 and 2340, 3840 ms; homerapid: rapid's keys on Home, 3840 ms; volume, on Now Playing over Albums with album row 0 paused: VOL+ six times 150 ms apart from 500, VOL- at 1800, VOL- four times 180 ms apart from 3350, PlayDouble at 5590, VOL+ three times 150 ms apart from 6190, PlayDown at 6900 and 8900 with PlayHold 400 ms after each, VOL+ at 10600, 12100 ms; homekey, from Home with album row 1 paused: PlayDouble at 600 and an edge swipe at 1800, 3000 ms; plnp, from playlist N: a tap on its track row 0 at 600 and an edge swipe at 1800, 3000 ms; songsnp, from Songs: a tap on row 1 at 600 and an edge swipe at 1800, 3000 ms; songsoff: songsnp's tap, Next eight times 120 ms apart from 1800 and an edge swipe at 4000, 5500 ms; ringnp, from Albums with album row 1 playing: PlayDouble at 600 and an edge swipe at 1800, 3000 ms; recentnp, from Home: a tap on Recent cover 0 at 600, which plays its song and opens Now Playing, and an edge swipe at 1800 that shrinks it to the hero, 3500 ms; plback, from Playlists: a tap on row 0 at 600 and an edge swipe at 1800, 3470 ms; npnone, from Home with nothing playing: PlayDouble at 600 and an edge swipe at 1800, 3000 ms; settings, from Home: a tap on the Settings row at 600 and an edge swipe at 1800, 3000 ms; homerise, musicrise, musicdeep, artistrise and genrerise: a tap on Home's Music item, the Music list's Albums row, its Folders row, Artists row 0 or Genres row 0 at 600 and an edge swipe at 1800, 3400 ms; ringfall, from Music with album row 0 playing: a tap on the Albums row at 600 and an edge swipe at 1800, 3400 ms; folderrise, from Folders: a tap on folder row 0 at 600 and an edge swipe at 1800, 3400 ms); volcap the volume set to the top at 500 ms and a VOL+ at 1000; sleep999 a 999 min bedtime timer started at 500 ms; prevhold Prev pressed at 1100 and held at 1500; nextdown and playdown Next or Play pressed at 1100 with no hold; pagetap taps on the open Settings page: header its header word at 2000; pivot:NAME eight taps 800 ms apart from 2000, each on the pivot label NAME once it is wholly on screen, else on the last wholly shown label before it; row:style or row:wifi the same steps to the display or connect pivot, then the STYLE or wi-fi row at 8400, wifi with the shots' Wi-Fi model set at 500; sheet:K those, then value sheet row K at 9200; each point taken from the page's own layout, inside the screen and checked against the page's own hit test; mix the first track of each of the 8 album rows from N queued in place of row N's tracks; onalbums Albums under the screen opened; runN N frames at 60 fps from 600 + MS; DIR the folder the folders screen opens; empty no play history; recentK the first tracks of the K album rows after N in the play history, the one right after N played last; aheadP plays rows 2 to P + 1 after N again after them, so the row right after N stands at place P; play keeps it playing; phone a phone's track, art with the phone's art; web, rx and signin a Web UI, receiver or sign in take and its leave, webidle a Web UI take and its idle close after 30 min, rxstay a receiver take that stays, with no sign in; pic, gone, text, long and sub set the nothing playing card: a picture copied into the card's Pictures folder, a picture name not on the card, TEXT, a long TEXT, SUBTEXT); "
                        "a sleepflag field sets the sleep dev flag, a sleeplost field a last sleep that did not wake, a chargeon field CHARGE LIMIT 4.20 V, a speed300 field CHARGE SPEED 300 MA, a holdnone, holdpower, holdmost or holdall field what HOLD locks, a max30 field MAX VOLUME 30, a lineout field JACK OUTPUT LINE OUT (np opens the line out prompt), a saveroff field "
                        "SAVER OFF, an off10 field SCREEN OFF AFTER 10 S, an accentoff field ACCENT OFF, a menuoff field POWER MENU OFF, a black field BACKGROUND BLACK, a collide field SAVER COLLIDE with its report in SHOT.collide.txt, a bgdefault field the board's default BACKGROUND, an accentdefault field the default ACCENT, "
                        "a btoff field the pull down BLUETOOTH OFF, a wifioff field the pull down WI-FI OFF, "
                        "a restlog field the animating term and the next wake logged 400 and 100 ms before the shot, an offlock field SCREEN LOCK on and the screen off 600 ms before the shot, an ASK field an ask opened after the run and an answer field the ask answered by touch at the item or key the app reports, ASK askusb (the USB mode ask, askusbplay and askusbvol with a Play or VolUp key), asknotice, askplayer, askupdate, askgoback, askbuiltin, askimport, askpin, askpinshow, askpair, askweb, askapp, askapperror, askkeys, askvol (a headset volume change), asklock, asklockpin (the PIN entry across the lock), askdiscard (the PIN entry across a dialog), asklockclock (the lock across a minute, answer a track change), asklockvol (VolUp on the lock), askhold (a hold across the USB mode ask), askstorage (USB storage under the AUTO UPDATE notice), askclose, askclosetap, askclosepin or askclosepintap (a PlayDouble or a tap inside the close of the USB mode ask or the PIN entry), askstoretap or askstoredouble (a tap on the leave row of USB storage or a PlayDouble on it), a switchui field the other UI style asked once the ask is up, else at the run's end with an open keyboard's DONE 500 ms later, a switchrx field the same with the receiver page taken first, "
                        "a trackartist field ARTISTS TRACK ARTIST, a trackfirst field a paused track before the shot, an onland field a leave copy unbuilt at a ringpress, rowpress or svcbrowse albumtap touch down, vol's plusat:D a + tap at D (plus taps at 900), MS after it; vol's lines:CASE the overlay's artist and title, CASE marks, markplain, marklatin, markstack, stack, caron, plain, cjk, tallartist, longmark or th; "
                        "N of hub, folders, artist, album and queue is also @ROW, @end, @#NUMBER (on a song list the NUMBER-th song) or @TITLE (_ for a space)\n");
        return 2;
    }
    if (home_missing) {
        fprintf(stderr, "funeos: shot %s goes to the home item %s, which this board does not list\n", asked.c_str(),
                home_missing);
        return 2;
    }
    if ((kind == "hub" || kind == "folders" || kind == "history" || kind == "plview") && f.back() == "play" && !lit) {
        key(end, Ev::KnobSelect);
        end += 1000;
    }
    static const char* const asks[] = {"askusb", "askusbplay", "askusbvol", "asknotice", "askplayer", "askupdate",
                                       "askgoback", "askbuiltin", "askimport", "askpin", "askpinshow", "askpair",
                                       "askweb", "askapp", "askapperror", "askkeys", "askvol", "asklock", "asklockpin",
                                       "askdiscard", "asklockclock", "asklockvol", "askhold", "askstorage", "askclose",
                                       "askclosetap", "askclosepin", "askclosepintap", "askstoretap", "askstoredouble"};
    auto ask_at = std::find_first_of(f.begin() + 1, f.end(), std::begin(asks), std::end(asks));
    bool switch_rx = std::find(f.begin() + 1, f.end(), "switchrx") != f.end();
    bool switch_ui = switch_rx || std::find(f.begin() + 1, f.end(), "switchui") != f.end();
    int switch_at = -1;
    if (ask_at != f.end()) {
        std::string ask = *ask_at, pick;
        bool answer = std::find(f.begin() + 1, f.end(), "answer") != f.end();
        bool lock = ask == "asklock" || ask == "asklockpin" || ask == "asklockclock" || ask == "asklockvol";
        bool store = ask == "askstoretap" || ask == "askstoredouble";
        bool sys_ask = ask == "asknotice" || ask == "askplayer" || ask == "askupdate" || ask == "askgoback" ||
                       ask == "askstorage" || store;
        int at = std::max(end, 1600), up = 1000;
        int hud = (tok::motion_volumeOpenEnd >> kFxBits) + (tok::motion_volumeRestHold >> kFxBits) +
                  (tok::motion_volumeRestSlow >> kFxBits) + (tok::motion_volumeScrimOut >> kFxBits) + 500;
        Prefs pr = shot_prefs.get();
        pr.screen_lock = pr.screen_lock || lock;
        pr.auto_notice = pr.auto_notice && ask != "asknotice" && ask != "askstorage";
        if (pr != shot_prefs.get())
            shot_prefs.set(pr, 0);
        if (sys_ask)
            app.set_sys(&shot_sys);
        auto item = [&](int t0, const std::string& name, int hold) {
            auto y = std::make_shared<fx>(-1);
            acts.push_back({t0, [&app, &broken, name, y](int t) {
                                const std::vector<std::string>& d = app.dialog_items();
                                auto it = std::find(d.begin(), d.end(), name);
                                int i = it == d.end() ? -1 : (int)(it - d.begin());
                                Rect r = i < 0 ? Rect{} : app.menu().row_rect(i);
                                fx cy = fx_div(fx_int((r.y0 + r.y1) / 2), ppu());
                                int hit = app.overlay() != Over::Dialog || r.empty() ? -1 : app.menu().hit(cy);
                                fprintf(stderr, "funeos: shot ask item %s row %d hit %d\n", name.c_str(), i, hit);
                                if (i < 0 || hit != i) {
                                    broken = true;
                                    return;
                                }
                                *y = cy;
                                app.event({Ev::TouchDown, t, canvas_w() / 2, cy}, t);
                            }});
            if (hold >= 0)
                acts.push_back({t0 + hold, [&app, y](int t) {
                                    if (*y >= 0)
                                        app.event({Ev::TouchUp, t, canvas_w() / 2, *y}, t);
                                }});
        };
        auto scrim = [&](int t0, int hold) {
            auto y = std::make_shared<fx>(-1);
            acts.push_back({t0, [&app, &broken, y](int t) {
                                const auto& m = app.menu();
                                fx x = canvas_w() / 2, cy = (fx_div(fx_int(m.bounds().y1), ppu()) + canvas_h()) / 2;
                                bool open = app.overlay() == Over::Dialog && cy < canvas_h();
                                int hit = open ? m.hit(cy) : -1;
                                bool clear =
                                    open && hit < 0 && !m.title_hit(x, cy) && !m.lead_hit(cy) && !m.notes_hit(cy);
                                fprintf(stderr, "funeos: shot ask scrim hit %d clear %d\n", hit, (int)clear);
                                if (!clear) {
                                    broken = true;
                                    return;
                                }
                                *y = cy;
                                app.event({Ev::TouchDown, t, x, cy}, t);
                            }});
            acts.push_back({t0 + hold, [&app, y](int t) {
                                if (*y >= 0)
                                    app.event({Ev::TouchUp, t, canvas_w() / 2, *y}, t);
                            }});
        };
        auto key_tap = [&](int t0, int code) {
            acts.push_back({t0, [&app, &kb, &broken, code](int t) {
                                std::vector<Keyboard::Key> ks = kb.active() ? kb.keys() : std::vector<Keyboard::Key>{};
                                auto k = std::find_if(ks.begin(), ks.end(),
                                                      [code](const Keyboard::Key& c) { return c.code == code; });
                                bool found = k != ks.end();
                                fx x = found ? k->x + k->w / 2 : 0, y = found ? k->y + k->h / 2 : 0;
                                int hit = found ? kb.hit(x, y) : -1;
                                fprintf(stderr, "funeos: shot ask key %d hit %d\n", code, hit);
                                if (!found || hit != code) {
                                    broken = true;
                                    return;
                                }
                                app.event(std_event({Ev::TouchDown, t, x, y}), t);
                                app.event(std_event({Ev::TouchUp, t, x, y}), t);
                            }});
            acts.push_back({t0 + 100, [&kb, &broken, code](int) {
                                const std::string& s = kb.text();
                                fprintf(stderr, "funeos: shot ask key %d text length %zu\n", code, s.size());
                                if (code <= 9 && (s.empty() || s.back() != '0' + code))
                                    broken = true;
                            }});
        };
        auto usb = [&](int t0) { acts.push_back({t0, [&app](int t) { app.sys_event({SysEvent::UsbDialog}, t); }}); };
        auto pair_at = [&](int t0, BtAsk k) {
            acts.push_back({t0, [&app, k](int t) {
                                BtEvent e;
                                e.type = BtEvent::Confirm;
                                e.ask = k;
                                e.token = 1;
                                e.passkey = 123456;
                                e.path = "/org/bluez/hci0/dev_00_00_00_00_00_01";
                                e.window = BtWindow::Receiver;
                                e.value = "phone";
                                app.bt_event(e, t);
                            }});
        };
        auto sys_at = [&](int t0, SysEvent e) { acts.push_back({t0, [&app, e](int t) { app.sys_event(e, t); }}); };
        auto lock_at = [&](int t0) {
            acts.push_back({t0, [&app](int t) { app.screen_off(t); }});
            acts.push_back({t0 + 500, [&app](int t) { app.wake(t); }});
            return t0 + 1000;
        };
        auto unlock_at = [&](int t0) {
            fx x = fx_int(120), y0 = tok::canvasH - fx_int(30), dy = tok::canvasH * 3 / 5;
            std_ev(t0, Ev::TouchDown, x, y0);
            for (int i = 1; i <= 6; i++)
                std_ev(t0 + i * kStep, Ev::TouchMove, x, y0 - dy * i / 6);
            std_ev(t0 + 6 * kStep, Ev::TouchUp, x, y0 - dy);
            return t0 + 6 * kStep + up;
        };
        if (ask == "askusb" || ask == "askusbplay" || ask == "askusbvol" || ask == "askclose" ||
            ask == "askclosetap") {
            usb(at);
            pick = "cancel";
        } else if (ask == "asknotice" || ask == "askstorage") {
            pick = "not now";
        } else if (store) {
            acts.push_back({at, [&shot_sys](int) { shot_sys.exp = true; }});
        } else if (ask == "askplayer") {
            SysEvent e{SysEvent::PlFinished};
            e.pl.kind = PlJob::Ready;
            e.pl.ok = true;
            e.pl.img.package = true;
            e.pl.img.version = "v0.6.1";
            e.pl.img.name = e.pl.img.path = std::string("funeos-player/") + board::kName + "-player-v0.6.1.fnpl";
            sys_at(at, e);
            pick = kNo;
        } else if (ask == "askupdate") {
            SysEvent e{SysEvent::UpdateReady};
            e.upt.name = board::kUpdateFile;
            e.upt.version = "v0.6.0";
            e.upt.sign = UptSign::Signed;
            sys_at(at, e);
            pick = kNo;
        } else if (ask == "askgoback") {
            SysEvent e{SysEvent::FwChecked};
            e.ok = true;
            e.img.back = true;
            e.img.version = "v0.5.0";
            sys_at(at, e);
            pick = kNo;
        } else if (ask == "askbuiltin") {
            acts.push_back({at, [&app](int) { app.shot_builtin_ask(); }});
            pick = kNo;
        } else if (ask == "askimport") {
#ifndef FD_ALSA
            acts.push_back({at, [&app, path = dirs.root + "/settings.backup"](int) { app.shot_backup_ask(path); }});
#endif
            pick = kNo;
        } else if (ask == "askpin" || ask == "askdiscard" || ask == "asklockpin" || ask == "askclosepin" ||
                   ask == "askclosepintap") {
            pair_at(at, BtAsk::Pin);
        } else if (ask == "askpinshow") {
            pair_at(at, BtAsk::Show);
            pick = "cancel";
        } else if (ask == "askpair") {
            pair_at(at, BtAsk::Code);
            pick = kNo;
        } else if (ask == "askweb") {
            app.set_web(&shot_web_send);
            WebModel wm = shot_web(false, 0), pm = wm;
            pm.ask.gen = 1;
            pm.ask.label = "Tab 2";
            pm.ask.ip = "192.0.2.30";
            pm.ask.sas = "305218";
            acts.push_back({at, [&app, wm](int t) {
                                app.set_web_model(wm, t);
                                app.web_back();
                            }});
            acts.push_back({at + 400, [&app, pm](int t) { app.set_web_model(pm, t); }});
            at += 400;
            pick = kNo;
        } else if (ask == "askapp") {
            acts.push_back({at, [&app](int t) { app.apps_model(shot_apps("linkask"), t); }});
            pick = kNo;
        } else if (ask == "askapperror") {
            AppsDone d;
            d.id = "tanks";
            d.name = "TANKS";
            d.word = "fit";
            acts.push_back({at, [&app, d](int t) { app.apps_done(d, t); }});
            pick = "close";
        } else if (ask == "askkeys") {
            acts.push_back({at, [&app](int t) { app.stream_model(shot_keys(""), t); }});
            pick = kNo;
        } else if (ask == "askvol") {
            app.set_bt(&shot_bt_send);
            acts.push_back({0, [&app](int t) { shot_model(app, {"active"}, t); }});
            acts.push_back({at, [&app](int t) {
                                BtEvent e;
                                e.type = BtEvent::Volume;
                                app.bt_event(e, t);
                            }});
        }
        if (lock && ask != "asklockpin")
            at = lock_at(at);
        else
            at += up;
        if (switch_ui) {
            switch_at = at;
            at += up;
        }
        if (ask == "askusbplay" || ask == "askusbvol") {
            Ev k = ask == "askusbplay" ? Ev::Play : Ev::VolUp;
            auto said = [&](int t0, const char* when) {
                acts.push_back({t0, [&app, &player, when](int) {
                                    fprintf(stderr, "funeos: shot ask key %s: playing %d, volume %d, overlay %d\n",
                                            when, (int)player.playing(), player.volume(), (int)app.overlay());
                                }});
            };
            said(at, "before");
            key(at + 20, k);
            said(at + 200, "after");
            at += up;
        } else if (ask == "askclose" || ask == "askclosetap" || ask == "askclosepin" || ask == "askclosepintap") {
            bool pin = ask == "askclosepin" || ask == "askclosepintap";
            bool tap_in = ask == "askclosetap" || ask == "askclosepintap";
            if (pin)
                key_tap(at, Keyboard::Cancel);
            else
                scrim(at, 50);
            int in = at + (pin ? 0 : 50) + app.over_ms(pin ? Over::Keyboard : Over::Dialog, true) / 2;
            acts.push_back({in, [&app, &broken](int) {
                                if (app.overlay_closing())
                                    return;
                                fprintf(stderr, "funeos: shot ask close: no close at the event\n");
                                broken = true;
                            }});
            if (tap_in)
                tap(in, canvas_w() / 2, canvas_h() / 2);
            else
                key(in, Ev::PlayDouble);
            acts.push_back({in + 200, [&app](int) {
                                const char* term = app.animating_term();
                                fprintf(stderr, "funeos: shot ask term %s\n", term ? term : "none");
                            }});
            at = in + up;
        } else if (ask == "asklockpin") {
            at = lock_at(at);
            if (answer)
                at = unlock_at(at);
        } else if (ask == "askdiscard") {
            key_tap(at, 1);
            key_tap(at + 300, Keyboard::Cancel);
            item(at + 300 + up, kNo, 50);
            at += 300 + 2 * up;
            if (answer) {
                usb(at);
                item(at + up, "cancel", 50);
                at += 2 * up;
            }
        } else if (ask == "asklockclock") {
            acts.push_back({at, [&shot_wall](int) { shot_wall += 60; }});
            at += up;
            if (answer) {
                acts.push_back({at, [&player](int) { player.next(); }});
                at += up;
            }
        } else if (ask == "asklockvol") {
            key(at, Ev::VolUp);
            at += answer ? hud : 500;
        } else if (ask == "askvol") {
            at += answer ? hud - up : 500 - up;
        } else if (ask == "askhold") {
            key(at - up, Ev::PrevHold);
            usb(at - up + 300);
            key(at, Ev::PrevHoldEnd);
            pick = "cancel";
            at += up;
            if (answer) {
                item(at, pick, 50);
                at += up;
            }
        } else if (ask == "askstorage") {
            acts.push_back({at, [&shot_sys](int) { shot_sys.exp = true; }});
            item(at + 500, pick, answer ? 500 + up : -1);
            at += 500 + up;
            if (answer)
                at += up;
        } else if (store) {
            auto store_at = [&](int t0) {
                acts.push_back({t0, [&app](int) {
                                    fprintf(stderr, "funeos: shot ask storage shown %d, leave %d\n",
                                            (int)app.storage_shown(), (int)app.confirm_open());
                                }});
            };
            store_at(at);
            if (ask == "askstoretap") {
                auto row_tap = [&app](Ev k, int t) {
                    std::pair<fx, fx> row = app.storage_row();
                    app.event({k, t, canvas_w() / 2, (row.first + row.second) / 2}, t);
                };
                acts.push_back({at, [&app, &broken, row_tap](int t) {
                                    row_tap(Ev::TouchDown, t);
                                    fprintf(stderr, "funeos: shot ask leave row hit %d\n", (int)app.storage_pressed());
                                    if (!app.storage_pressed())
                                        broken = true;
                                }});
                acts.push_back({at + 50, [row_tap](int t) { row_tap(Ev::TouchUp, t); }});
            } else {
                key(at, Ev::PlayDouble);
            }
            store_at(at + 200);
            at += up;
        } else if (ask == "asklock") {
            if (answer)
                at = unlock_at(at);
        } else if (ask == "askpin" && answer) {
            for (int i = 0; i < 4; i++)
                key_tap(at + i * 200, i + 1);
            key_tap(at + 800, Keyboard::Done);
            at += 800 + up;
        } else if (answer && !pick.empty()) {
            item(at, pick, 50);
            at += up;
        }
        end = at;
    }
    if (switch_ui) {
        if (switch_at < 0) {
            if (switch_rx) {
                acts.push_back({end, [&app](int t) { app.shot_style_rx(true, t); }});
                end += 1000;
            }
            switch_at = end;
            acts.push_back({switch_at + 500, [&app, &kb, &broken](int t) {
                                std::vector<Keyboard::Key> ks = kb.active() ? kb.keys() : std::vector<Keyboard::Key>{};
                                auto k = std::find_if(ks.begin(), ks.end(),
                                                      [](const Keyboard::Key& c) { return c.code == Keyboard::Done; });
                                if (k == ks.end())
                                    return;
                                fx x = k->x + k->w / 2, y = k->y + k->h / 2;
                                int hit = kb.hit(x, y);
                                fprintf(stderr, "funeos: shot switch done key hit %d\n", hit);
                                if (hit != Keyboard::Done) {
                                    broken = true;
                                    return;
                                }
                                app.event(std_event({Ev::TouchDown, t, x, y}), t);
                                app.event(std_event({Ev::TouchUp, t, x, y}), t);
                            }});
            end += 2000;
        }
        acts.push_back({switch_at, [&app, &shot_prefs](int t) {
                            Prefs pr = shot_prefs.get();
                            pr.ui_style =
                                pr.ui_style == style::UiStyle::Base ? style::UiStyle::Rail : style::UiStyle::Base;
                            app.shot_apply_prefs(pr, t);
                        }});
    }
    if (std::find(f.begin() + 1, f.end(), "offlock") != f.end()) {
        Prefs pr = shot_prefs.get();
        pr.screen_lock = true;
        shot_prefs.set(pr, 0);
        acts.push_back({end - 600, [&app](int t) { app.screen_off(t); }});
    }
    if (std::find(f.begin() + 1, f.end(), "restlog") != f.end())
        for (int at : {end - 400, end - 100})
            acts.push_back({at, [&app](int t) {
                                const char* term = app.animating_term();
                                int64_t w = app.wake_at();
                                std::string in = w < 0 ? "none" : std::to_string(w - t) + " ms";
                                fprintf(stderr, "funeos: shot rest term %s, wake in %s\n", term ? term : "none",
                                        in.c_str());
                            }});
    std::stable_sort(acts.begin(), acts.end(), [](const auto& a, const auto& b) { return a.at < b.at; });
    size_t next = 0;
    std::string frames = env("FUNEOS_SHOT_FRAMES", "");
    int fps = std::max(1, atoi(env("FUNEOS_SHOT_FPS", "30").c_str()));
    int from = end - atoi(env("FUNEOS_SHOT_FROM", "0").c_str()), idx = 0, warm = INT_MAX, run_k = 0, seen = -1;
    if (run) {
        bool png = path.size() > 4 && path.compare(path.size() - 4, 4, ".png") == 0;
        if (frames.empty())
            frames = png ? path.substr(0, path.size() - 4) : path + ".frames";
        run_k = shot_run_first(end);
        from = shot_run_at(run_k);
        end = shot_run_at(run_k + run - 1);
        warm = from - 2000;
        fps = 60;
    }
    if (!frames.empty() && !mkdirs(frames)) {
        fprintf(stderr, "funeos: frames dir %s not made\n", frames.c_str());
        return 1;
    }
    [[maybe_unused]] bool gone = false;
#ifdef FD_BOARD_PB
    auto host_flat = [](Surface src, Surface dst, fx k) {
        for (int y = 0; y < src.h; y++)
            for (int x = 0; x < src.w; x++) {
                uint32_t v = layer_px(src.at(x, y) & 0xFFFFFF, k), a = v >> 24;
                auto mix = [&](int sh) { return (((v >> sh) & 0xFF) + (255 - a) * 0x80 / 255) << sh; };
                dst.at(x, y) = mix(16) | mix(8) | mix(0);
            }
    };
#endif
    auto frame_png = [&](const std::string& file) {
#ifdef FD_BOARD_PB
        if (kind == "mini") {
            Buffer copy;
            if (gone)
                Canvas(copy.surface()).fill(kScreen, 0x808080);
            else
                host_flat(p.screen(), copy.surface(), app.layer_k());
            return write_png(file, copy.surface());
        }
#endif
        return write_png(file, p.screen());
    };
    auto moving = [&app] {
        Over o = app.overlay();
        return app.overlay_moving() &&
               (o == Over::Sheet || o == Over::Dialog || o == Over::Jump || o == Over::Keyboard);
    };
    int due = -1, waited = 0, step = kStep;
    for (int t = 0;; t = t + kStep >= warm ? std::min(shot_run_next(t), end) : std::min(t + step, end)) {
        step = run || frames.empty() ? kStep : shot_frame_step(from, idx, fps, t, kStep);
        app.drain(t);
        while (next < acts.size() && t >= acts[next].at) {
            bool held = acts[next].wait && moving();
            const char* busy = acts[next].still && !held ? app.animating_term() : nullptr;
            if (held || busy) {
                if (due < 0)
                    due = acts[next].at;
                waited += step;
                if (waited > kShotWaitMs && held) {
                    fprintf(stderr, "funeos: %s: overlay still moving %d ms after a step due at %d\n", path.c_str(),
                            waited, due);
                    return 1;
                }
                if (waited > kShotWaitMs) {
                    fprintf(stderr, "funeos: %s: still animating (%s) %d ms after a step due at %d\n", path.c_str(),
                            busy, waited, due);
                    return 1;
                }
                for (size_t i = next; i < acts.size(); i++)
                    acts[i].at += step;
                end += step;
                if (idx == 0)
                    from += step;
                break;
            }
            due = -1;
            waited = 0;
            link_t = acts[next].at;
            acts[next].fn(acts[next].at);
            next++;
        }
        link_t = t;
        if (!covers_held && tiles.pump())
            app.art_ready();
        app.tick(t);
        if (app.animating() && !app.frame_held(t)) {
            app.frame(t, p);
            p.flip();
            gone = kind == "mini" && app.take_mini_hide();
            if (frame_hook)
                frame_hook(t);
        }
        if (t >= warm)
            shot_run_settle(fonts);
        auto frame_due = [&] {
            return run ? idx < run && shot_run_at(run_k + idx) <= t : from + shot_frame_at(idx, fps) <= t;
        };
        for (; !frames.empty() && frame_due(); idx++) {
            if ((int)app.phase() != seen) {
                seen = (int)app.phase();
                printf("funeos: %s frame %d phase %s\n", screen.c_str(), idx, phase_name(app.phase()));
            }
            char name[32];
            snprintf(name, sizeof name, "/f%04d.png", idx);
            p.flush();
            if (!frame_png(frames + name)) {
                fprintf(stderr, "funeos: cannot write %s%s\n", frames.c_str(), name);
                return 1;
            }
        }
        if (t >= end)
            break;
    }
    if (!frames.empty())
        printf("funeos: %s %d frames at %d fps -> %s\n", screen.c_str(), idx, fps, frames.c_str());
    shot_fit_go = true;
    p.flush();
    if (missed)
        return 2;
    if (broken)
        return 1;
    if (p.diff_misses()) {
        fprintf(stderr, "funeos: %s: %u frames drew outside their dirty rect\n", path.c_str(), p.diff_misses());
        return 1;
    }
    if (g_present_check_fails.load()) {
        fprintf(stderr, "funeos: %s: %u frames showed poison\n", path.c_str(), g_present_check_fails.load());
        return 1;
    }
#ifndef FD_ALSA
    if (int n = app.shot_np_sheets()) {
        fprintf(stderr, "funeos: %s: rects, %d px or pairs of a lyric sheet off\n", path.c_str(), n);
        return 1;
    }
    if (kind == "pulldown" && f.size() > 2 && (f[2] == "close" || f[2] == "pageclose") &&
        !(f.size() > 3 && f[3] == "series") && app.overlay() != Over::PullDown) {
        fprintf(stderr, "funeos: %s: the pull down is gone before its close is half way\n", path.c_str());
        return 1;
    }
    if (kind == "pulldown" && app.overlay() == Over::PullDown) {
        Buffer exact, loose, tight;
        app.pd_reference(exact.surface(), end, 0);
        app.pd_reference(loose.surface(), end, -1);
        app.pd_reference(tight.surface(), end, 1);
        Surface sc = p.screen(), ex = exact.surface(), lo = loose.surface(), ti = tight.surface();
        int shown = 0, outside = 0, clipped = 0;
        for (int y = 0; y < kPortraitH; y++)
            for (int x = 0; x < kPortraitW; x++) {
                shown += sc.at(x, y) != ex.at(x, y);
                outside += ex.at(x, y) != lo.at(x, y);
                clipped += ti.at(x, y) != lo.at(x, y);
            }
        if (shown || outside || (!clipped && app.pulldown().opacity(end) > 0)) {
            fprintf(stderr,
                    "funeos: %s: pull down boxes: %d px off a full compose, %d px of ink outside a box, %d px clipped "
                    "by boxes 1 px smaller\n",
                    path.c_str(), shown, outside, clipped);
            return 1;
        }
    }
#endif
#ifdef FD_BOARD_PB
    if (kind == "mini" && gone)
        Canvas(p.screen()).fill(kScreen, 0x808080);
    else if (kind == "mini")
        host_flat(p.screen(), p.screen(), app.layer_k());
#endif
    if (report.out && !std::exchange(report.out, nullptr)(true)) {
        fprintf(stderr, "funeos: cannot write %s\n", collide.c_str());
        return 1;
    }
    if (!write_png(path, p.screen())) {
        fprintf(stderr, "funeos: cannot write %s\n", path.c_str());
        return 1;
    }
    printf("funeos: %s phase %s overlay %d focus %d tracks %u -> %s\n", screen.c_str(), phase_name(app.phase()),
           (int)app.overlay(), app.focus(), snap ? snap->tracks() : 0, path.c_str());
    if (const FrameScratch& fs = app.frame_scratch(); fs.ground_of)
        printf("funeos: %s ground inked %llu of %llu px\n", screen.c_str(), (unsigned long long)fs.ground_inked,
               (unsigned long long)fs.ground_of);
    if (shot_sys.kept)
        printf("funeos: %s usb keep %d\n", screen.c_str(), shot_sys.kept);
    if (kind == "album" && f.size() > 3 && std::find(f.begin() + 3, f.end(), "rowdrag") != f.end())
        printf("funeos: %s rowdrag walk_settled %d\n", screen.c_str(), app.walk_settled(end) ? 1 : 0);
    return 0;
}

long hwm_kb()
{
    FILE* f = fopen("/proc/self/status", "r");
    if (!f)
        return -1;
    char line[256];
    long kb = -1;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "VmHWM: %ld", &kb) == 1)
            break;
    fclose(f);
    return kb;
}

long file_kb(const std::string& p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0 ? (long)(st.st_size / 1024) : -1;
}

#if FD_NET
bool image_seq_read(uint32_t& out)
{
    std::string s = read_small(FD_DEV_ENV("FUNEOS_SYS_ROOT", "") + "/etc/funeos/seq");
    s = trim(s.substr(0, s.find('\n')));
    if (s.empty() || s.size() > 10 || s.find_first_not_of("0123456789") != std::string::npos ||
        strtoull(s.c_str(), nullptr, 10) > 0xffffffffull)
        return false;
    out = (uint32_t)strtoull(s.c_str(), nullptr, 10);
    return true;
}
#endif

struct RunPorts : SleepPorts {
    Player* player = nullptr;
    PrefStore* prefs = nullptr;
    EqStore* eq = nullptr;
    fa::Engine* engine = nullptr;
    Bt* bt_ = nullptr;
    LinkServer* link = nullptr;
    Markers* mk = nullptr;
    Input* in = nullptr;
    Sys* sys = nullptr;

    void save() override
    {
        player->save_now();
        prefs->flush();
        eq->flush();
    }
    void hold(bool on) override
    {
        if (engine)
            engine->hold_output(on, fa::Hold::Sleep);
    }
    bool sink_open() override { return engine && engine->sink_open(); }
    bool bt() override { return bt_ && bt_->up(); }
    void bt_post(bool suspend) override
    {
        BtCommand c;
        c.type = suspend ? BtCommand::Suspend : BtCommand::Resume;
        bt_->post(c);
    }
    void heartbeat() override { mk->heartbeat(now_ns() / 1000000); }
    void resumed() override
    {
        if (sys)
            sys->usb_resumed();
    }
    bool input_pending() override
    {
        std::vector<pollfd> fds;
        for (int fd : in->fds())
            fds.push_back({fd, POLLIN, 0});
        return !fds.empty() && poll(fds.data(), fds.size(), 0) > 0;
    }
    bool link_pending() override
    {
        std::vector<pollfd> fds;
        if (link)
            for (int fd : link->session_fds())
                fds.push_back({fd, POLLIN, 0});
        return !fds.empty() && poll(fds.data(), fds.size(), 0) > 0;
    }
    int battery() override { return sys ? sys->battery_capacity() : -1; }
    bool woke() override { return on_woke && on_woke(); }
    bool lpa_ready() override { return engine && engine->lpa_ready(); }
    int64_t lpa_remaining_ms() override
    {
        fa::LpaSample s;
        if (!engine || !engine->lpa_sample(s))
            return -1;
        return fa::lpa_remaining_ms(s, fa::Engine::clock_ns(CLOCK_BOOTTIME));
    }
    int64_t lpa_bound_ms() override
    {
        fa::LpaSample s;
        if (!engine || !engine->lpa_sample(s))
            return -1;
        return fa::lpa_bound_ms(s, fa::Engine::clock_ns(CLOCK_BOOTTIME));
    }
    std::string lpa_note() override
    {
        fa::LpaSample s;
        if (!engine || !engine->lpa_sample(s))
            return "";
        return "remaining " + std::to_string(lpa_remaining_ms()) + " steps " + std::to_string(s.steps) + " xruns " +
               std::to_string(engine->xruns());
    }
    bool dirty() override { return player->state_dirty() || prefs->due() >= 0 || eq->due() >= 0; }
#ifdef FD_PREFETCH
    bool prefetching() override { return fa::prefetch::busy(); }
#endif
    std::function<bool()> on_woke;
};

bool card_tree_pass(const std::string& root, const std::atomic<bool>* cancel, TreePass& out, FatTreeOpts o)
{
    MountLine m;
    if (!find_mount(read_small("/proc/mounts"), root, &m) || (m.type != "vfat" && m.type != "exfat")) {
        out.why = "not vfat or exfat";
        return false;
    }
    o.fs = m.type;
    const char* no = m.type == "exfat" ? exfat_tree_why(m.opts, &o.utf8) : nullptr;
    if (no) {
        out.why = no;
        return false;
    }
    out.covered = m.type == "exfat" && exfat_tree_covered(m.opts, read_small("/sys/fs/exfat/version"));
    if (TreeCapture* cap = out.covered ? out.capture : nullptr)
        o.on_list = [cap](const std::string& rel, int fault, std::vector<TreeEnt>& ents) {
            cap->add(rel, fault, ents);
        };
    return fat_tree_mounted(root, m.src, m.opts, cancel, out, o);
}

bool card_flush(const std::string& root, ArtFlush& out)
{
    MountLine m;
    if (!find_mount(read_small("/proc/mounts"), root, &m) || (m.type != "vfat" && m.type != "exfat") ||
        (mount_opts(m.opts).flags & MS_RDONLY))
        return true;
    out.ran = true;
    return fat_flush_mounted(root, m.src, &out.dev_ms, &out.sync_ms, &out.why);
}

int run_scan(int argc, char** argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: funeos --scan ROOT DATA_DIR [RUN_DIR] [--mount] [--confirm] [--touched REL]...\n");
        return 2;
    }
    ScanOptions o{argv[2], argv[3], argc > 4 && argv[4][0] != '-' ? argv[4] : "/tmp", false, ~0ull};
    for (int i = 4; i < argc; i++)
        if (strcmp(argv[i], "--mount") == 0)
            o.require_mount = true;
        else if (strcmp(argv[i], "--confirm") == 0)
            o.confirm = true;
        else if (strcmp(argv[i], "--touched") == 0 && i + 1 < argc) {
            o.partial = true;
            o.touched.push_back(argv[++i]);
        }
    o.tree_pass = [](const std::string& root, const std::atomic<bool>* cancel, TreePass& out) {
        return card_tree_pass(root, cancel, out, {});
    };
    std::string err;
    std::shared_ptr<const Snapshot> old = Snapshot::load(o.data_dir, &err);
    printf("SCAN old library %s, anon %ld kB before scanning\n",
           old ? (std::to_string(old->tracks()) + " tracks").c_str() : err.c_str(), anon_kb());
    for (int pass = 0; pass < 2; pass++) {
        ScanStats st;
        std::atomic<int> found{0};
        rusage ru0 {}, ru1 {};
        getrusage(RUSAGE_SELF, &ru0);
        std::shared_ptr<const Snapshot> s = scan_library(o, old, nullptr, &found, st);
        getrusage(RUSAGE_SELF, &ru1);
        auto cpu_ms = [](const timeval& a, const timeval& b) {
            return (long long)(b.tv_sec - a.tv_sec) * 1000 + (b.tv_usec - a.tv_usec) / 1000;
        };
        printf("SCAN pass %d: %s, %u tracks, %u albums, %u artists, %u books, %u book tracks, %u to split, "
               "%u mp3 walks in %lld ms, "
               "parsed %u, reused %u, removed %u, not read %u, unplayable %u, dirs %u, "
               "raw %lld ms, syncfs %lld ms, changed dirs %u, tree.sum %s%s%s, %lld ms, user %lld ms, sys %lld ms, "
               "peak anon %ld kB, VmHWM %ld kB, library.bin %ld kB, paths.bin %ld kB%s%s%s%s\n",
               pass + 1,
               st.status != ScanStatus::Done ? (st.status == ScanStatus::CardOut ? "card out" : "failed")
               : st.confirmed                ? "unchanged (confirmed)"
               : st.unchanged                ? "unchanged"
                                             : "done",
               st.tracks, s ? s->albums() : 0, s ? s->artists() : 0, s ? s->albums() - s->music_albums() : 0,
               s ? s->tracks() - s->music_tracks() : 0, st.reparse, st.walks, (long long)st.walk_ms, st.parsed,
               st.reused, st.removed,
               not_read_count(st.not_read, st.not_read_held), st.unplayable, st.dirs, (long long)st.raw_ms,
               (long long)st.raw_sync_ms,
               st.changed_dirs, st.sum_written ? "written" : "kept", st.sum_why.empty() ? "" : ": ",
               st.sum_why.c_str(), (long long)st.ms,
               cpu_ms(ru0.ru_utime, ru1.ru_utime), cpu_ms(ru0.ru_stime, ru1.ru_stime), st.peak_anon_kb, hwm_kb(),
               file_kb(o.data_dir + "/" + kLibFile), file_kb(o.data_dir + "/" + kPathsFile),
               st.raw_why.empty() ? "" : st.raw_failed ? ", raw pass failed: " : ", no raw pass: ", st.raw_why.c_str(),
               st.error.empty() ? "" : ", ", st.error.c_str());
        if (!s || !st.error.empty())
            return 1;
        if (board::kCompanionCleared && st.status == ScanStatus::Done) {
            std::atomic<bool> stop{false};
            long anon = anon_kb();
            IdsPass p = ids_pass(*s, o.root, stop, nullptr);
            std::shared_ptr<const Snapshot> ids;
            if (p.ids)
                ids = Snapshot::with_album_cids(*s, std::move(p.cids));
            if (p.ids && !ids)
                fprintf(stderr, "funeos: scan art ids: %u ids not published\n", p.ids);
            if (ids) {
                bool lib = s->head().version != kLibVersion;
                std::string room =
                    lib_room(o.data_dir, lib ? (uint64_t)ids->head().body_bytes + sizeof(LibHeader) : 0);
                if (!room.empty()) {
                    fprintf(stderr, "funeos: scan art ids: %s\n", room.c_str());
                    return 1;
                }
                if (lib && !write_atomic(o.data_dir + "/" + kLibFile, ids->segments(), "", board::kDataMode))
                    return 1;
                if (!ids->write_ids(o.data_dir, board::kDataMode))
                    return 1;
            }
            printf("SCAN pass %d: art ids %u albums, read %u, %llu bytes, carried %u, failed %u, pending %u, %u io "
                   "errors in %lld ms, anon %+ld kB, VmHWM %ld kB, library.bin %ld kB%s\n",
                   pass + 1, p.albums, p.read, (unsigned long long)p.bytes, p.carried, p.failed, p.pending, p.io,
                   p.ms, anon_kb() - anon, hwm_kb(), file_kb(o.data_dir + "/" + kLibFile), ids ? ", written" : "");
            if (ids)
                s = ids;
        }
        if (FILE* cr = fopen("/proc/self/clear_refs", "w")) {
            fputs("5", cr);
            fclose(cr);
        }
        long anon = anon_kb(), rss = rss_kb();
        int64_t at = now_ns();
        std::shared_ptr<const Folders> fs = Folders::build(*s, o.data_dir + "/" + kPathsFile);
        printf("SCAN pass %d: %u folders, folder table %zu kB in %lld ms, anon %+ld kB, VmRSS %ld to %ld kB, VmHWM %ld kB\n",
               pass + 1, fs->count(), fs->bytes() / 1024, (long long)((now_ns() - at) / 1000000), anon_kb() - anon, rss,
               rss_kb(), hwm_kb());
        PlaylistSet set = build_playlists(*s, o.data_dir, o.root, st.playlists, nullptr, st.not_read);
        std::vector<uint8_t> b = playlists_bytes(set);
        if (!write_atomic(o.data_dir + "/" + kPlaylistsFile, b.data(), b.size(), "", board::kDataMode))
            return 1;
        printf("SCAN pass %d: %zu playlists\n", pass + 1, set.lists.size());
        std::string eq;
        for (const std::string& p : st.eq_files)
            eq += (eq.empty() ? "" : "\n") + p;
        printf("SCAN pass %d: %zu eq files, hash %016llx\n", pass + 1, st.eq_files.size(),
               (unsigned long long)hash64(eq));
        old = s;
    }
    return 0;
}

std::string fonts_dir()
{
    std::string font_dir = env("FUNEOS_FONTS", "/usr/share/funeos/fonts");
    if (!getenv("FUNEOS_FONTS") && !is_dir(font_dir))
        font_dir = exe_dir() + "/fonts";
    return font_dir;
}

bool fonts_open(Fonts& fonts, const std::string& font_dir)
{
    std::string fall = paths().fall;
    if (!fonts.open(font_dir, {fall + "/default.otf", fall + "/Korean.ttf"}, ranged_faces(font_dir)))
        return false;
    fonts.set_text_runs(FD_DEV_ENV("FUNEOS_TEXT_RUNS", "1") == "1");
    return true;
}

#ifdef FD_GL
int run_pool()
{
    RasterScratch scratch;
    if (!scratch.ok())
        return 1;
    scratch.bind();
    Fonts fonts;
    if (!fonts_open(fonts, fonts_dir()))
        return 1;
    std::string bad = App::gpu_misfit(fonts);
    if (!bad.empty()) {
        fprintf(stderr, "funeos: gl %s\n", bad.c_str());
        return 1;
    }
    std::vector<GpuSlotSize> cls = App::gpu_classes();
    for (size_t i = 0; i < cls.size(); i++) {
        int w = gpu_alloc_w(cls[i]), h = gpu_alloc_h(cls[i]);
        printf("class %zu %dx%d alloc %dx%d bufs %d buffer %llu\n", i, cls[i].w, cls[i].h, w, h, cls[i].bufs,
               (unsigned long long)gpu_dumb_bytes(w, h));
    }
    printf("targets 3 %dx%d buffer %llu\n", kPortraitW, kPortraitH,
           (unsigned long long)gpu_dumb_bytes(kPortraitW, kPortraitH));
    printf("%s\n", App::home_canvas_line().c_str());
    if constexpr (kGpuWinLayers > 0)
        printf("screen layers %d %dx%d buffer %llu\n", kGpuWinLayers, kPortraitW, kPortraitH,
               (unsigned long long)gpu_dumb_bytes(kPortraitW, kPortraitH));
    if constexpr (kGpuWinDumps > 0)
        printf("readback buffers %d %dx%d buffer %llu\n", kGpuWinDumps, kPortraitW, kPortraitH,
               (unsigned long long)gpu_dumb_bytes(kPortraitW, kPortraitH));
    if constexpr (GpuAlloc::kCpuCopies > 1)
        printf("cpu written buffers count %d copies, the file and its texture\n", GpuAlloc::kCpuCopies);
    if constexpr (board::kGlBufKb > 0) {
        uint64_t fk = gpu_file_bytes(cls) >> 10, dk = (uint64_t)board::kGlBufKb;
        printf("buffer files %llu KiB, two sets %llu KiB, tmpfs %llu KiB\n", (unsigned long long)fk,
               (unsigned long long)(2 * fk), (unsigned long long)dk);
        if (2 * fk > dk) {
            fprintf(stderr, "funeos: gl buffer files %llu KiB, two sets %llu KiB, are over the %llu KiB tmpfs\n",
                    (unsigned long long)fk, (unsigned long long)(2 * fk), (unsigned long long)dk);
            return 1;
        }
    }
    uint64_t kb = gpu_pool_bytes(cls, 3) >> 10, bound = (uint64_t)board::kGpuPoolKb;
    printf("pool %llu KiB bound %llu KiB\n", (unsigned long long)kb, (unsigned long long)bound);
    if (kb <= bound)
        return 0;
    fprintf(stderr, "funeos: gl pool %llu KiB is over its bound %llu KiB\n", (unsigned long long)kb,
            (unsigned long long)bound);
    return 1;
}

#if FD_DEVCTL
void gl_env(const std::string& dev, std::vector<std::string>& env)
{
    int dfd = ::open(dev.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0)
        return;
    struct stat ds, ns, st;
    char b[1025];
    ssize_t n = -1;
    bool dir = fstat(dfd, &ds) == 0 && ds.st_uid == 0 && !(ds.st_mode & 022);
    bool here = fstatat(dfd, "glenv", &ns, AT_SYMLINK_NOFOLLOW) == 0;
    bool ok = dir && here && S_ISREG(ns.st_mode) && ns.st_uid == 0 && !(ns.st_mode & 022) &&
              ns.st_size < (off_t)sizeof b;
    int fd = ok ? openat(dfd, "glenv", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC) : -1;
    if (fd >= 0 && fstat(fd, &st) == 0 && st.st_dev == ns.st_dev && st.st_ino == ns.st_ino &&
        st.st_mode == ns.st_mode && st.st_uid == ns.st_uid && st.st_size < (off_t)sizeof b)
        n = read(fd, b, sizeof b - 1);
    if (fd >= 0)
        ::close(fd);
    bool log_on = faccessat(dfd, "log", F_OK, 0) == 0;
    ::close(dfd);
    if (!here)
        return;
    if (n < 0) {
        fprintf(stderr, "funeos: dev/glenv not read, it takes a root owned file and dir, neither group nor world "
                        "writable\n");
        return;
    }
    const std::string dt = "FUNEOS_GL_DRAWTIME=", ft = "FUNEOS_GL_FRAMETIME=", olog = "FUNEOS_GL_OWNLOG=1";
    std::string text(b, (size_t)n);
    bool draw_on = false, frame_on = false, olog_on = false;
    int ignored = 0;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        std::string line = trim(text.substr(at, end == std::string::npos ? std::string::npos : end - at));
        at = end == std::string::npos ? text.size() : end + 1;
        if (line.empty())
            continue;
        size_t eq = line.find('=');
        std::string key = line.substr(0, eq == std::string::npos ? 0 : eq + 1);
        std::string v = key.empty() ? std::string() : line.substr(key.size());
        int ms = !v.empty() && v.size() <= 4 && v.find_first_not_of("0123456789") == std::string::npos ? atoi(v.c_str())
                                                                                                         : 0;
        if (!draw_on && key == dt && ms >= 1 && ms <= 1000) {
            env.push_back(dt + std::to_string(ms));
            draw_on = true;
        } else if (!frame_on && log_on && key == ft && ms >= 1 && ms <= 1000) {
            env.push_back(ft + std::to_string(ms));
            frame_on = true;
        } else if (!olog_on && log_on && line == olog) {
            env.push_back(olog);
            olog_on = true;
        } else {
            ignored++;
        }
    }
    if (ignored)
        fprintf(stderr,
                "funeos: dev/glenv ignored %d lines, it takes FUNEOS_GL_DRAWTIME=1 to 1000, and with dev/log "
                "FUNEOS_GL_FRAMETIME=1 to 1000 and %s\n",
                ignored, olog.c_str());
}
#endif
#endif

#if FD_DEVCTL
constexpr uint64_t kShotFloor = 64ull << 20;
#endif

struct Secrets {
    int n = 0;
    Rect r[App::kSecrets];
};

void black_secrets(Surface s, const App& app, const Secrets& last, bool whole)
{
    Canvas c(s);
    Secrets at;
    at.n = app.secrets(at.r);
    if (whole) {
        at.n = 1;
        at.r[0] = kScreen;
    }
    const Secrets* all[] = {&last, &at};
    for (const Secrets* q : all)
        for (int k = 0; k < q->n; k++)
            c.fill(q->r[k], tok::color_black);
}

size_t frame_dump(Presenter& p, App& app, const Secrets& last, const std::string& fb, const std::string& state,
                  mode_t mode)
{
    p.flush();
    bool trail = false;
#ifdef FD_GL
    uint32_t seq = 0, after = 0;
    if constexpr (!Presenter::kScanCopy) {
        auto lk = p.scan_lock();
        p.scan_front(&seq);
    }
#endif
    Surface shown = p.screen();
    Buffer copy;
    Surface out = copy.surface();
    for (int y = 0; y < out.h; y++)
        for (int x = 0; x < out.w; x++)
            out.at(x, y) = shown.at(x, y);
#ifdef FD_GL
    if constexpr (!Presenter::kScanCopy) {
        {
            auto lk = p.scan_lock();
            p.scan_front(&after);
        }
        trail = after != seq || seq != p.posted_seq();
        if (trail)
            log_info("funeos: frame dump seq %u%s blacked\n", seq, after == seq ? "" : " torn");
    }
#endif
    black_secrets(out, app, last, trail);
    size_t n = copy.pix.size() * sizeof(Pix);
    std::string line = state_line(app);
    bool ok = write_atomic(fb, copy.pix.data(), n, "", 0600);
    ok = write_atomic(state, line.data(), line.size(), "", mode) && ok;
    return ok ? n : 0;
}

}

static_assert(kLauncherIface == 3);

__attribute__((noinline)) static int player_main(int argc, char** argv)
{
#ifdef FD_GL
    if (argc > 1 && strcmp(argv[1], "--pool") == 0)
        return run_pool();
#endif
    int64_t at_main = clock_ms(CLOCK_BOOTTIME);
    bool safe = argc > 1 && strcmp(argv[1], "--safe") == 0;
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, nullptr, _IOLBF, 0);
#if FD_NET
    const uint32_t svc_chunks = kRemoteChunksMax;
#else
    const uint32_t svc_chunks = 0;
#endif
    fa::ChunkPool stream_pool(board::kStreamPoolChunks, svc_chunks, kPhoneChunks, board::kRtGrant);
    fa::set_chunk_pool(&stream_pool);
    auto debug_log = [] {
        log_flags_refresh();
        fa::Engine::set_debug(log_info_on());
    };
    debug_log();
#ifdef FD_READER
    ReadBase read_base;
    read_exe_hold(read_base);
#endif
    if (paths().inside)
        return 1;
    if (argc > 1 && strcmp(argv[1], "--scan") == 0)
        return run_scan(argc, argv);

    int run_fd = -1;
#ifdef FD_ALSA
    bool early = board::kHosted;
#else
    bool early = board::kHosted && !getenv("FUNEOS_SHOT");
#endif
    if (early) {
        run_fd = run_lock(paths().run);
        if (run_fd < 0) {
            if (errno == EWOULDBLOCK)
                fprintf(stderr, "funeos: %s/funeos.lock is held, another funeos runs\n", paths().run.c_str());
            else
                fprintf(stderr, "funeos: run dir %s: %s\n", paths().run.c_str(), strerror(errno));
            return 1;
        }
        if (!mkdirs(paths().data))
            fprintf(stderr, "funeos: data dir %s: %s\n", paths().data.c_str(), strerror(errno));
    }
#ifdef FD_ALSA
    if constexpr (!crash::kSanitized)
        crash::install("funeos", crash::open_record(paths().data), FUNEOS_VERSION);
#endif
    Presenter p;
    p.set_touch_mark(paths().run + "/funeos.touchoff");
    bool one_page = present_pages(p, paths().dev);
    if (early && !p.open(present_spec("warp+kick"), fb_screen()))
        return 1;
    int64_t at_open = clock_ms(CLOCK_BOOTTIME);
    std::string font_dir = fonts_dir();
    std::string fall = paths().fall;
    RasterScratch scratch;
    if (!scratch.ok())
        return 1;
    scratch.bind();
    Fonts fonts;
    if (!fonts_open(fonts, font_dir))
        return 1;
    int64_t at_fonts = clock_ms(CLOCK_BOOTTIME);

#ifdef FD_BOARD_A105
    if (argc > 1 && strcmp(argv[1], "--recovery") == 0)
        return run_recovery(fonts);
    if (argc > 1 && strcmp(argv[1], "--chargewait") == 0)
        return run_chargewait(fonts);
#endif
    fonts.open_serif(font_dir);
    if constexpr (board::kStyleUi)
        fonts.open_style(font_dir);
#ifndef FD_ALSA
    std::string shot = env("FUNEOS_SHOT", "");
#ifdef FD_READER
    shot_read = &read_base;
#endif
    if (!shot.empty())
        return run_shot(fonts, shot, env("FUNEOS_SHOT_SCREEN", "home"));
#endif

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGHUP);
    sigaddset(&mask, SIGUSR1);
    sigaddset(&mask, SIGUSR2);
    sigaddset(&mask, SIGCHLD);
    sigprocmask(SIG_BLOCK, &mask, nullptr);
    int sfd = signalfd(-1, &mask, SFD_CLOEXEC);
#if FD_NET
    rlimit no_core{0, 0};
    setrlimit(RLIMIT_CORE, &no_core);
#endif

    bool pace = board::kFbTe && !one_page && !FD_DEV_FLAG(paths().dev, "nopace");
    if (!early && !p.open(present_spec(pace ? "warp+te" : "warp+kick"), fb_screen()))
        return 1;
    int64_t at_fb = early ? at_open : clock_ms(CLOCK_BOOTTIME);
    bool up_probe = false;
#ifdef FD_GL
    bool gpu_depth2 = false, gpu_mem = false;
    if constexpr (board::kGlLoss == board::GlLoss::End)
        gpu_mem = !fb_screen();
    if (!gpu_mem) {
        std::string dev = paths().dev;
        gpu_depth2 = FD_DEV_FLAG(dev, "depth2");
        up_probe = FD_DEV_FLAG(dev, "upprobe");
        bool third = gpu_depth2 || gl::depth2_any();
        GlConfig gc;
        gc.exe = access((dev + "/funeos-gl").c_str(), F_OK) == 0 ? dev + "/funeos-gl" : "/usr/bin/funeos-gl";
        if constexpr (board::kPlayerPkg) {
            struct stat ps, es;
            if (lstat("/data/funeos/player/funeos", &ps) == 0) {
                if (stat("/proc/self/exe", &es) != 0) {
                    gc.package = true;
                    gc.no_helper = std::string("/proc/self/exe not read with a player update in place: ") +
                                   strerror(errno);
                } else if (es.st_dev == ps.st_dev && es.st_ino == ps.st_ino) {
                    gc.package = true;
                    gc.exe = "/data/funeos/player/funeos-gl";
                }
            } else if (errno != ENOENT) {
                gc.package = true;
                gc.no_helper = std::string("/data/funeos/player/funeos not read: ") + strerror(errno);
            }
        }
        gc.data_dir = paths().data;
        gc.run_dir = paths().run;
        gc.debug = access((dev + "/log").c_str(), F_OK) == 0;
        gc.slot_read = board::kDisplay == board::Display::Fbdev && FD_DEV_FLAG(dev, "slotdump");
        gc.version = FUNEOS_VERSION;
        gc.writer = true;
        gc.nogpu = FD_DEV_PATH(dev, "nogpu");
#if FD_DEVCTL
        if (access((dev + "/gpusim").c_str(), F_OK) == 0) {
            std::string sim = trim(read_small(dev + "/gpusim"));
            int n = atoi(sim.c_str());
            gc.env.push_back("FUNEOS_GL_SIM=" + std::to_string(n > 0 ? n : 100));
            if (sim.find("fence") != std::string::npos)
                gc.env.push_back("FUNEOS_GL_SIM_FENCE=1");
        }
        gl_env(dev, gc.env);
#endif
        static_assert(JumpGrid::kInkShown <= (int)kGlCells, "the jump grid's cells on a screen fit one draw");
        p.gpu_open(gc, App::gpu_classes(up_probe), FD_DEV_FLAG(dev, "nogpu"), third);
        if constexpr (board::kGlLoss == board::GlLoss::End || board::kPlayerPkg)
            if (crash::ended())
                return 1;
    }
#endif
#ifdef FD_BOARD_A105
    bool restorable = false;
    std::string disk_id;
    int setup = run_setup(fonts, p, up_probe, restorable, disk_id);
    if (setup >= 0)
        return setup;
#endif
    if constexpr (board::kSetupForm == board::SetupForm::Format) {
        int fmt = run_format<Presenter>(fonts, p, up_probe);
        if (fmt >= 0)
            return fmt;
    }
    Input in;
#ifdef FD_BOARD_PB
    in.set_host_touch(HostPresenter::use_wayland(true));
#endif
    in.open_all(FD_DEV_SET("FUNEOS_TOUCHLOG"));
    int64_t at_input = clock_ms(CLOCK_BOOTTIME);
    Markers mk;
    mk.start(paths().run, FD_DEV_PATH(paths().dev, "healthy_s"), paths().data + "/clean");
    mk.stamp("main", at_main);
    mk.stamp("fonts", at_fonts);
    mk.stamp("fb", at_fb);
    mk.stamp("input", at_input);
    MemGate gate;
    gate.start({"/proc/self", paths().run, paths().dev}, board::kMem.gate_total_kb);
    if constexpr (board::kMem.ledger) {
        mem::start_line("/proc/meminfo");
#if FD_DEVCTL
        mem::g_fill = env("FUNEOS_FILLCAPS", "0") == "1";
#endif
    }
    bool mem_estimate = false;
    mem::available_kb("/proc/meminfo", &mem_estimate);
    if (mem_estimate)
        log_info("funeos: mem MemAvailable not in /proc/meminfo, the 3.14 estimate from MemFree, the file pages, "
                 "SReclaimable and the zone low marks is used\n");
    bool gate_exit = false, present_lost = false;

    bool bt_scope = FD_DEV_ENV("FUNEOS_BT_SCOPE", "0") == "1";
    int secs = atoi(FD_DEV_ENV("FUNEOS_SECS", "0").c_str());
    Stats st;
#if FD_DEVCTL
    int cycles = atoi(env("FUNEOS_AUTO", "0").c_str());
    std::vector<Step> script = auto_script(cycles, env("FUNEOS_AUTO_ALBUMS", "0") == "1");
    size_t next_step = 0;
    st.on = cycles > 0 || getenv("FUNEOS_STATS");
#else
    st.on = false;
#endif

    int ep = epoll_create1(EPOLL_CLOEXEC);
    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    int hfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (sfd < 0 || ep < 0 || tfd < 0 || hfd < 0) {
        perror("funeos: event setup");
        return 1;
    }
    auto watch = [&](int fd) {
        epoll_event e{};
        e.events = EPOLLIN;
        e.data.fd = fd;
        epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e);
    };
    watch(sfd);
    watch(tfd);
    watch(hfd);
    if (p.event_fd() >= 0)
        watch(p.event_fd());
#ifdef FD_BOARD_PB
    int wl_fd = p.display_fd();
    bool wl_out = false;
    if (wl_fd >= 0)
        watch(wl_fd);
    if (in.pad_watch() >= 0)
        watch(in.pad_watch());
#endif
    for (int fd : in.fds())
        watch(fd);
    itimerspec hb{};
    hb.it_value.tv_sec = 2;
    hb.it_interval.tv_sec = 2;
    timerfd_settime(hfd, 0, &hb, nullptr);

    Paths dirs = paths();
    remove_tmp(dirs.data, finish_pair(dirs.data));
    LibWatch lib_watch;
    NetClock net_clock;
    Persist persist;
    Ident ident;
    persist.set_card_root(dirs.root);
    if constexpr (board::kHosted)
        persist.set_wrote([&lib_watch, root = dirs.root + "/"](const std::string& f) {
            if (f.compare(0, root.size(), root) == 0)
                lib_watch.wrote(f);
        });
    persist.start();
    PhoneTracks phone_tracks;
    Library library;
    ArtService art;
    TileCache tiles;
    std::string dev_dir = paths().dev;
    if (!FD_DEV_FLAG(dev_dir, "nofontwork")) {
        if (!fonts.start_worker())
            return 1;
        watch(fonts.event_fd());
    }
    fonts.set_ahead_budget(Fonts::kAheadBudgetUs);
    if constexpr (board::kFontDataCopy) {
        fonts.set_copy_need([data = dirs.data](const std::string& d) {
            return card_floor(data, d, kCardFloor, kCardMargin, board::kPlayerPkg);
        });
        fonts.use_copy(fall + "/default.otf", dirs.data + "/fonts", board::kDataMode);
    } else {
        Fonts::drop_old_copy(fall + "/default.otf", dirs.data + "/fonts");
    }
    library.store().drop_cache = [&fonts] { return fonts.drop_copy(); };
    library.store().dev_bin = dev_dir + "/funeos";
    bool sys_on = !board::kHosted && env("FUNEOS_SYS", "0") == "1";
    if (sys_on)
        in.adc_check();
    Readers rd;
    rd.library = &library;
    rd.art = &art;
    rd.persist = &persist;
    rd.chglog = &ident.log();
    rd.mk = &mk;
    rd.prefix = dirs.root + "/";
    rd.pause_file = FD_DEV_PATH(dev_dir, "sd_pause");
    rd.safe = safe;
    static RealOps ops;
    std::unique_ptr<Sys> sys;
    if (sys_on) {
        if (int cardfw_run = cardfw_run_open(); cardfw_run >= 0) {
            int gate = cardfw_lock_gate(cardfw_run, kCardfwLock);
            int data = gate >= 0 ? cardfw_lock_gate(cardfw_run, "funeos-datafw.lock") : -1;
            if (data >= 0)
                cardfw_lock_sweep(cardfw_run);
            for (int g : {data, gate})
                if (g >= 0)
                    ::close(g);
            ::close(cardfw_run);
        }
        sys = std::make_unique<Sys>(FD_DEV_ENV("FUNEOS_SYS_ROOT", ""), dirs.run, dev_dir, dirs.data, ops, rd);
        if (!sys->sd().io().ok()) {
            fprintf(stderr, "funeos: sd io thread not started: %s\n", sys->sd().io().error().c_str());
            return 1;
        }
        if (sys->open())
            watch(sys->fd());
        if (board::kMtp) {
            CardGate* cg = &sys->mtp_gate();
            persist.set_card_gate([cg] { return cg->begin(10000); }, [cg] { cg->end(); });
        }
        rd.hold(HoldKind::Release);
    }
    std::unique_ptr<BatteryRecord> batrec;
    if (sys)
        batrec = std::make_unique<BatteryRecord>(
            FD_DEV_ENV("FUNEOS_SYS_ROOT", "") + board::kBatterySupply,
            [&persist, path = dirs.data + "/battery.log"](std::function<std::string()> line) {
                persist.call([path, line = std::move(line)] {
                    capped_append(path, line(), kBatteryLogCap, board::kDataMode);
                });
            },
            [io = RealSleepIo{}]() mutable { return BatteryClock{io.wall(), io.boot_ms(), io.mono_ms()}; });
    std::optional<HostPower> host_power;
    if constexpr (board::kHosted) {
        host_power.emplace(BatteryPaths::at("", dev_dir));
        host_power->read(now_ns() / 1000000);
        if (host_power->open())
            watch(host_power->fd());
    }
    PrefStore prefs;
    prefs.attach(&persist, dirs.data);
    prefs.load();
    bool first_start = !safe && prefs.first_start();
    ScanOptions so{dirs.root, dirs.data, dirs.run, FD_DEV_ENV("FUNEOS_REQUIRE_MOUNT", "1") != "0", ~0ull};
    so.pkg = board::kPlayerPkg;
    so.books = prefs.get().books;
    so.art_ids = board::kCompanionCleared;
    int64_t mount_at = 0;
    auto watch_library = [&] {
        int64_t t = clock_ms(CLOCK_MONOTONIC);
        if (!lib_watch.start(dirs.root, dirs.data, t))
            return;
        if (lib_watch.fd() >= 0)
            watch(lib_watch.fd());
        log_event("funeos: library watch on %zu dirs in %lld ms%s\n", lib_watch.watches(),
                  (long long)(clock_ms(CLOCK_MONOTONIC) - t), lib_watch.out_of_watches() ? ", out of watches" : "");
    };
    MountWatch mount_watch;
    if constexpr (board::kHosted) {
        so.require_mount = !dirs.mount.empty();
        so.mount_root = dirs.mount;
        mount_watch.start(dirs.mount, is_mount, [&](bool out) {
            persist.hold(out ? dirs.root + "/" : std::string(), HoldKind::Gone);
            if (out) {
                lib_watch.stop();
            } else {
                watch_library();
                library.rescan();
            }
        });
    }
    std::atomic<bool> card_up{false}, mtp_up{false};
    so.card_gen = [&persist, &rd] { return persist.card_writes() + rd.mtp_events.load(); };
    so.card_mtp = [&rd] { return rd.mtp_events.load(); };
    so.card_busy = [&mtp_up] { return mtp_up.load(); };
    if (sys_on) {
        so.writer_mark = dirs.data + "/sd.writer";
        so.tree_pass = [&card_up, &rd](const std::string& root, const std::atomic<bool>* cancel, TreePass& out) {
            if (card_up.load() && rd.raw_ok_.load())
                return card_tree_pass(root, cancel, out, {});
            out.why = card_up.load() ? "read only" : "not mounted";
            return false;
        };
        auto store_pass = [&card_up, &rd, root = dirs.root](const std::string& store, const std::atomic<bool>* cancel,
                                                           TreePass& out) {
            std::string under = root + "/";
            if (store.compare(0, under.size(), under) != 0) {
                out.why = "not on card";
                return false;
            }
            if (!card_up.load() || !rd.raw_ok_.load()) {
                out.why = card_up.load() ? "read only" : "not mounted";
                return false;
            }
            FatTreeOpts o;
            std::string rel = store.substr(under.size());
            o.subs = {rel + "/artist", rel + "/source"};
            o.rule = art_tree_rule;
            return card_tree_pass(root, cancel, out, std::move(o));
        };
        art.set_tree_pass(store_pass, so.writer_mark, dirs.dev);
        art.set_card_flush([root = dirs.root](ArtFlush& out) { return card_flush(root, out); });
    }
    bool scan_now = FD_DEV_ENV("FUNEOS_NO_SCAN", "0") == "0";
    card_up = sys && sys->sd_state() == SdState::Mounted;
    if constexpr (board::kHosted)
        if (!mount_watch.out())
            watch_library();
    ident.log().unit_ready = [&ident, data = dirs.data] {
        eq_finds(ident.log(), data);
        settings_finds(ident.log(), data + "/settings.ini");
    };
    ident.wire(library, persist, dirs.data, &net_clock);
    art.set_log(&ident.log());
    ident.log().lrc_moved = [&art](uint64_t card, const std::vector<std::pair<std::string, std::string>>& m) {
        art.lrc_moved(card, m);
    };
    library.tag_moved = [&art](uint64_t card, std::shared_ptr<const Snapshot> snap, TagMoves m) {
        art.tag_moved(card, std::move(snap), std::move(m));
    };
    ident.log().log_ready = [&art] { art.wake_finds(); };
    if constexpr (board::kRescue)
        library.on_scanned = [&mk] { mk.scanned(); };
    library.boot_hold(true);
    if (sys_on && *board::kUserArea && scan_now) {
        ScanOptions ao{board::kUserArea, dirs.data + "/" + kAreaDir, dirs.run, false, ~0ull};
        ao.pkg = so.pkg;
        ao.books = so.books;
        ao.rel_prefix = kAreaPrefix;
        library.set_area(ao);
    }
    if (library.start(so, &persist, scan_now, sys_on))
        watch(library.event_fd());
    auto mount_poll = [&] { mount_watch.poll(); };
    art.set_artists(board::kBackdropW, board::kBackdropH, (uint32_t)(proto::maxPayload - proto::imgDataReserve),
                    (uint32_t)proto::imgMaxBytes);
    if constexpr (board::kHosted)
        art.set_card(dirs.root, dirs.data + "/card");
    else
        art.set_card(dirs.root);
    if (!getenv("FUNEOS_ART_DIR"))
        dirs.art = art.card_dir() + "/art";
    if (sys)
        art.set_update_floor(sys->link_floor());
    art.enter_nice(true);
    bool art_up = art.start(dirs.art, dirs.data, &persist);
    if (art_up) {
        tiles.set_service(&art, dirs.root);
        watch(art.event_fd());
    }

#if defined(FD_ALSA) && !defined(FD_BOARD_PB)
    std::unique_ptr<fa::Sink> sink;
    std::unique_ptr<fa::AlsaSink> coax;
    std::unique_ptr<fa::RouteSink> wired;
    std::unique_ptr<fa::AlsaSink> usb_dac;
    std::unique_ptr<fa::RouteSink> usb_route;
    std::unique_ptr<fa::BoardMixer> mixer;
#endif
    fa::PipeSink bt_pipe;
    bt_pipe.require(board::kRtGrant);
    std::unique_ptr<fa::RouteSink> route;
#if defined(FD_ALSA) && defined(FD_BOARD_PB)
    std::unique_ptr<fa::NamedSink> named;
    std::unique_ptr<fa::HostVolume> host_vol;
#endif
    std::unique_ptr<fa::Engine> engine;
    std::unique_ptr<fa::NullSink> null_sink;
#if defined(FD_ALSA) && !defined(FD_BOARD_PB)
    if (FD_DEV_ENV("FUNEOS_NO_AUDIO", "0") == "0" && access((paths().dev + "/noaudio").c_str(), F_OK) != 0) {
        if constexpr (board::kAudioAgm)
            sink = fa::agm_sink();
        else
            sink = std::make_unique<fa::AlsaSink>(board::kPcmCard, board::kPcmDevice);
        fa::Sink* dac = sink.get();
        if constexpr (board::kOutputPortCoax >= 0) {
            coax = std::make_unique<fa::AlsaSink>(board::kCoaxCard, board::kCoaxDevice);
            wired = std::make_unique<fa::RouteSink>(sink.get(), coax.get());
            dac = wired.get();
        }
        if constexpr (board::kOutputPortUsb >= 0) {
            usb_dac = std::make_unique<fa::AlsaSink>(fa::kUsbCard, 0);
            usb_route = std::make_unique<fa::RouteSink>(dac, usb_dac.get());
            dac = usb_route.get();
        }
        route = std::make_unique<fa::RouteSink>(dac, &bt_pipe);
        mixer = std::make_unique<fa::BoardMixer>(board::kPcmCard);
        engine = fa::board_engine(route.get(), mixer.get());
        if (engine) {
            engine->set_coax_route(wired.get());
            engine->set_usb_route(usb_route.get());
            engine->set_codec_ramp(board::kCodecSzcParam, board::kCodecPcmMuteMs, board::kCodecRampMuteMs);
            engine->defer_start();
            engine->set_rt_required(board::kRtGrant);
        } else {
            fprintf(stderr, "funeos: no audio output on %s\n", board::kName);
        }
    }
#endif
#if defined(FD_ALSA) && defined(FD_BOARD_PB)
    if (FD_DEV_ENV("FUNEOS_NO_AUDIO", "0") == "0" && access((paths().dev + "/noaudio").c_str(), F_OK) != 0) {
        named = std::make_unique<fa::NamedSink>(board::kPcmName, &fa::kAlsaLibPcm);
        engine = fa::board_engine(named.get(), nullptr);
        if (engine)
            engine->defer_start();
        else
            fprintf(stderr, "funeos: no audio output on %s\n", board::kName);
        host_vol = std::make_unique<fa::HostVolume>(board::kPcmName, &fa::kAlsaLibCtl);
        if (!host_vol->open()) {
            fprintf(stderr, "funeos: host volume %s: %s\n", board::kPcmName, host_vol->error());
            host_vol.reset();
        }
    }
#endif
    if (!engine && access((dev_dir + "/noaudio").c_str(), F_OK) == 0 &&
        access((dev_dir + "/nullsink").c_str(), F_OK) == 0) {
        null_sink = std::make_unique<fa::NullSink>();
        engine = std::make_unique<fa::Engine>(null_sink.get(), nullptr);
        engine->set_rt_required(board::kRtGrant);
        if (engine->start(10))
            log_info("funeos: audio output null sink (dev/nullsink)\n");
        else
            engine.reset();
    }
    if (engine) {
        engine->set_area(board::kUserArea);
        engine->set_out_pace(board::kOutPace);
    }
    if (engine && FD_DEV_FLAG(dev_dir, "nostart")) {
        engine->set_start_pace(false);
        log_info("funeos: decode start pacing off (dev/nostart)\n");
    }
    auto rate_drop = [&] {
        if (!engine || !board::kCodecRampMuteMs)
            return;
        bool on = FD_DEV_FLAG(dev_dir, "ratedrop");
        if (on)
            log_info("funeos: rate change drop on (dev/ratedrop), mute wait %d ms, %d ms at pcm_szc 2, an unread one "
                     "drains, DoP keeps the drain (DSD mute %d ms)\n",
                     board::kCodecPcmMuteMs, board::kCodecRampMuteMs, board::kCodecDsdMuteMs);
        engine->set_rate_drop(on);
    };
    rate_drop();
    auto full_gen = [&] {
        if (!engine)
            return;
        bool on = !FD_DEV_FLAG(dev_dir, "nofullgen");
        if (!on)
            log_info("funeos: decode fullgen check off (dev/nofullgen)\n");
        engine->set_full_gen(on);
    };
    full_gen();
    auto prep_cut = [&] {
        if (!engine)
            return;
        bool on = !FD_DEV_FLAG(dev_dir, "noprepcut");
        if (!on)
            log_info("funeos: output prep cut off (dev/noprepcut)\n");
        engine->set_prep_cut(on);
    };
    prep_cut();
    Player player(engine.get());
#if defined(FD_ALSA) && defined(FD_BOARD_PB)
    if (host_vol) {
        player.set_host([&](int n) {
            uint32_t opens = host_vol->opens();
            fa::HostStep s = host_vol->step(n);
            if (host_vol->opens() != opens && host_vol->fd() >= 0)
                watch(host_vol->fd());
            if (s == fa::HostStep::Moved)
                player.host_volume(host_vol->percent());
            if (s == fa::HostStep::Failed)
                fprintf(stderr, "funeos: host volume %s: %s\n", board::kPcmName, host_vol->error());
            return s == fa::HostStep::Written;
        });
        player.host_volume(host_vol->percent());
        if (host_vol->fd() >= 0)
            watch(host_vol->fd());
    }
#endif
    PlayingMark playing_mark;
    if constexpr (board::kHosted)
        playing_mark.open(dirs.run + "/playing");
    if (engine && engine->event_fd() >= 0)
        watch(engine->event_fd());
    if (player.build_fd() >= 0)
        watch(player.build_fd());
    player.attach(&persist, dirs.data, dirs.root);
    if (sys)
        player.use_cards();
    rd.player = &player;
    rd.loud = player.loud_card();
    rd.engine = engine.get();
    if (sys)
        rd.hold_engine();
    Marks marks;
    marks.attach(&persist, dirs.data);
    marks.set_log(&ident.log());
    if (sys) {
        marks.set_card_root(dirs.root);
        marks.attach_card("");
    } else {
        marks.load();
    }
    PlayLog playlog;
    playlog.attach(&persist, dirs.data + "/" + kPlayLogFile);
    playlog.load();
    art.set_zone(playlog.has_zone(), playlog.zone_s());
    CardLog cardlog;
    cardlog.attach(&persist, dirs.data + "/" + kCardLogFile);
    cardlog.load();
    phone_tracks.attach(&persist, dirs.data);
    phone_tracks.load();
    library.store().removed = [&phone_tracks](const std::string& name) { phone_tracks.card_gone(name); };
    player.set_phone_lookup(
        [&phone_tracks](const std::string& path, TrackView& v) { return phone_tracks.view(path, v); });
    player.set_save_hook([&phone_tracks] { phone_tracks.save(); });
    SwitchStore swstore;
    swstore.attach(dirs.data);
    swstore.load();
    JackWatch jack;
    jack.open(FD_DEV_ENV("FUNEOS_JACK", kJackSource));
    bool style_faces = board::kStyleListed && Fonts::style_present(font_dir);
    {
        Prefs fit = prefs.get();
        bool audio = fit_audio(fit, prefs.read()), priority = fit_priority(fit, prefs.read(), jack.detects());
        bool ground = fit_background(fit, prefs.read()), styled = fit_style(fit, style_faces);
        if (audio || priority || ground || styled)
            prefs.fit(fit);
    }
    bool sw_held = false;
    Overlay sw_ov;
    if constexpr (board::kHasHold) {
        sw_held = (sys && sys->hold()) || in.hold_pos();
        sw_ov = switch_plan(swstore.get(), sw_held, prefs.get()).ov;
    }
    const Prefs boot_prefs = overlay_effective(prefs.get(), sw_ov);
    int jack_fd = -1;
    auto jack_watch = [&] {
        if (jack.fd() == jack_fd)
            return;
        if (jack_fd >= 0)
            epoll_ctl(ep, EPOLL_CTL_DEL, jack_fd, nullptr);
        jack_fd = jack.fd();
        if (jack_fd >= 0)
            watch(jack_fd);
    };
    jack_watch();
    auto jack_used = [&] { return jack.detects() && prefs.get().jack_detect; };
    int jack_sent = -1;
    auto jack_to_engine = [&]() {
        if (!board::kPcmNeedsJack || !engine || null_sink)
            return;
        bool used = jack_used();
        JackState s = used ? jack.state() : JackState::In;
        int sent = used ? int(s) : -2;
        if (sent != jack_sent)
            log_event("funeos: jack %s%s\n", s == JackState::In ? "in" : s == JackState::Out ? "out" : "unknown",
                      used ? "" : " (detect off)");
        jack_sent = sent;
        fd::jack_to_engine(*engine, s);
    };
    jack_to_engine();
    bool jack_open = board::kJackNeedsAwake && jack_used() && jack.state() != JackState::In;
    int64_t jack_open_at = -1;
    player.start_volume(!jack_used() || jack.state() == JackState::In, prefs.get().power_on_volume,
                        prefs.get().max_volume, (int)prefs.get().output_gain);
    player.set_dsd_output(prefs.get().dsd_output);
    player.set_jack_output(prefs.get().jack_output);
    if (!null_sink)
        player.set_dop(true);
    std::string dev_play = engine ? FD_DEV_ENV("FUNEOS_PLAY", "") : std::string();
    if (!dev_play.empty()) {
        if (!player.hosted_volume())
            player.set_volume(std::min(player.volume(), 60), 0);
        log_info("funeos: dev play %s, volume %d\n", dev_play.c_str(), player.volume());
    } else if (!safe) {
        player.restore(prefs.get().resume);
    }
    std::unique_ptr<Bt> bt;
    BtOptions bo;
    bool bt_hosted = board::kHosted && board::kBtCleared && FD_DEV_ENV("FUNEOS_BT", "1") == "1";
    if (((board::kBtCleared || board::kCompanionCleared) && sys_on) || bt_hosted) {
        bo.safe = safe;
        bo.con_seq = sig::running_seq();
        bo.companion_only = !board::kBtCleared;
        const Prefs& pp = boot_prefs;
        bo.settings.role = pp.bt_role;
        bo.settings.receiver_codec = pp.bt_codec;
        bo.settings.headphones_codec = pp.bt_codec_headphones;
        bo.settings.last_phone = bt_path(pp.bt_last_phone);
        bo.settings.last_phone_name = pp.bt_last_phone_name;
        bo.settings.live = bt_scope;
        bo.settings.output_bt =
            boot_output_bt(pp, jack_open || !jack_used() || jack.state() == JackState::In, jack_used());
        bo.settings.last_headset = bt_path(pp.bt_last_headset);
        bo.settings.last_headset_adapter = pp.bt_last_headset_adapter;
        bo.settings.companion = pp.companion;
        bo.settings.companion_phone = bt_path(pp.companion_phone);
        bo.settings.radio = pp.bt_radio;
        bo.settings.volume = pp.bt_role == BtRole::Headphones ? player.headset_start() : player.volume();
        bo.settings.volume_cap = player.volume_cap();
        bo.settings.number = player.percent();
        bo.settings.ldac_sink = board::kLdacSink && !FD_DEV_FLAG(dev_dir, "noldac");
        bo.settings.fast = !FD_DEV_FLAG(dev_dir, "nofastconn");
        bo.settings.report_ready = FD_DEV_FLAG(dev_dir, "btreport");
        bo.settings.rx_a2dp = FD_DEV_FLAG(dev_dir, "rxa2dp");
        for (const std::string& a : pp.bt_phones_a2dp)
            bo.settings.phones_a2dp.push_back(bt_path(a));
        if (bo.companion_only) {
            bo.settings.role = BtRole::Receiver;
            bo.settings.live = false;
        }
        if (bt_hosted) {
            bo.mgmt = false;
            bo.settings = hosted_settings(bo.settings);
        }
        bo.reserve_pipe = [&bt_pipe] {
            if (bt_pipe.ready())
                return true;
            int64_t t0 = now_ns();
            size_t n = bt_pipe.reserve();
            if (!bt_pipe.ready())
                return false;
            log_info("funeos: bluetooth pipe reserved, locked %zu KiB in %lld us\n", n >> 10,
                     (long long)((now_ns() - t0) / 1000));
            return true;
        };
        bt = std::make_unique<Bt>(bo);
    }
#if FD_NET
    std::unique_ptr<NetService> net;
#endif
    std::unique_ptr<Wifi> wifi;
    WifiOptions wo;
    wo.txt = dirs.root + "/wifi.txt";
    wo.blocked = !boot_prefs.wifi_radio;
    char* real_dev = realpath(dev_dir.c_str(), nullptr);
    if (real_dev && exe_path().rfind(std::string(real_dev) + "/", 0) == 0) {
        wo.tool = FD_DEV_ENV("FUNEOS_WIFI_TOOL", wo.tool.c_str());
        wo.txt = FD_DEV_ENV("FUNEOS_WIFI_TXT", wo.txt.c_str());
    }
    free(real_dev);
    net_clock.set_zone(playlog.has_zone(), playlog.zone_s());
#if FD_NET
    NetOptions no;
    no.clock = &net_clock;
    no.netoff = FD_DEV_PATH(dev_dir, "netoff");
    no.nice = kScrobNetNice;
    if (sys_on)
        net = std::make_unique<NetService>(no);
    if (net)
        wo.link = [n = net.get()](const std::string& ip, uint32_t gen) { n->set_link(ip, gen); };
#endif
    if (board::kHasWifi && sys_on) {
        wifi = std::make_unique<Wifi>(wo);
        rd.wifi = wifi.get();
    }
#if FD_NET
    if (net && wifi)
        net->set_wifi(wifi.get());
    uint32_t image_seq = 0;
    bool seq_ok = image_seq_read(image_seq);
    SvcImageDirs svd;
    svd.dev = dev_dir + "/svc";
    svd.data = dirs.data + "/svc";
    svd.board = board::kSvcBoard;
    svd.image_seq = image_seq;
    svd.test_image = sig::test_image();
    SvcBuiltin svc_builtin(svd);
    SvcImage svi;
    svi.board = board::kSvcBoard;
    svi.seq = image_seq;
    svi.dev = sig::test_image();
    svi.owner = geteuid();
    SvcInstalls svc_installs(dirs.data + "/svc", svi);
    svc_installs.set_image_version([&svc_builtin](const std::string& id) {
        for (const SvcListed& l : svc_builtin.list())
            if (l.id == id && l.dev && l.why.empty())
                return (uint32_t)0;
        return svc_builtin.image_version(id);
    });
    SvcAppVerifier svc_verifier(svc_builtin, svc_installs);
    std::unique_ptr<SvcManager> svc;
    bool svc_link = false, svc_radio = true;
    uint32_t svc_link_gen = 0;
    App* svc_app = nullptr;
    BtCover* svc_cover = nullptr;
    std::string svc_path;
    uint32_t svc_qrev = 0, svc_mrev = 0;
    if (sys_on && !seq_ok)
        fprintf(stderr, "funeos: svc: image seq unread, services not started\n");
    if (sys_on && seq_ok && svc_floors(board::kSvcBoard)) {
        SvcOptions svo;
        svo.paths.dir = dirs.data + "/svc";
        svo.paths.run = dirs.run;
        svo.verifier = &svc_verifier;
        svo.installs = &svc_installs;
        svo.dev_auto = svd.test_image && access(svd.dev.c_str(), F_OK) == 0;
        svo.data_floor = [&library]() { return library.store().floor_for(library.card_data_dir()); };
        svo.enabled = prefs.get().services_on();
        svo.apps = prefs.get().apps;
        svo.image = FUNEOS_VERSION;
        svo.image_seq = image_seq;
        svo.board = board::kSvcBoard;
        if (net)
            svo.net_hold = [n = net.get()](bool on) { n->hold(kNetHoldSvc, on); };
        svo.on_tracks = [&player](const std::string&, const std::vector<TrackView>& views) {
            player.remote().add_batch(RemoteKind::Service, views);
            player.remote_changed();
        };
        svo.on_lyrics = [&svc_app](const std::string& id, uint64_t key) {
            if (svc_app)
                svc_app->svc_lyrics_ready(svc_track_path(id, key));
        };
        svo.cover_px = kThumbMax;
        svo.picture_px = board::kBackdropH;
        svo.on_art = [&svc_app, &svc_cover](const std::string& id, const std::string& ref) {
            if (svc_app)
                svc_app->svc_art_ready(id, ref);
            if (svc_cover)
                svc_cover->art_event();
        };
        svo.on_art_end = [&svc_cover] {
            if (svc_cover)
                svc_cover->art_event();
        };
        svo.on_artist = [&art](const std::string& id, const std::string& ref, const std::string& name,
                               std::vector<uint8_t>&& bytes) { art.import(id, ref, name, std::move(bytes)); };
        svc = std::make_unique<SvcManager>(svo);
        svc->set_epoll(ep);
        svc->set_debug(log_info_on());
        rd.svc = svc.get();
        player.set_remote_lookup([&svc](const std::string& path, TrackView&) {
            if (svc)
                svc->track_want(path);
            return false;
        });
    }
#endif
    std::unique_ptr<BtArt> bt_art;
    std::unique_ptr<BtCover> bt_cover;
    if (bt && board::kBtCleared && !board::kHosted) {
        bt_art = std::make_unique<BtArt>();
        bt_cover = std::make_unique<BtCover>();
    }
    bool bt_up = false, bt_off = false, bt_scan = false, wifi_join = false;
    const char* wifi_end = "wifi down";
    BtLink bt_link(bt.get(), engine.get(), &player, route.get(), &bt_pipe, &in);
    std::string uac_path = FD_DEV_ENV("FUNEOS_SYS_ROOT", "") + "/dev/uac_sa";
    RealUacDev uac_dev(uac_path);
    UacRelay relay(uac_dev);
    UacLink uac(relay, engine.get(), &player);
    bool relay_watched = false;
    int64_t relay_log = 0;
    uint32_t relay_frames = 0, null_frames = 0;
    Backlight light;
    if constexpr (!board::kHosted)
        light.open(FD_DEV_ENV("FUNEOS_BACKLIGHT", (std::string(board::kernel().backlight) + "/brightness").c_str()));
    Led led;
    auto led_open = [&] {
        if constexpr (board::kLedKind == board::LedKind::Pwm2)
            led.open(FD_DEV_ENV("FUNEOS_LED", board::kLed), board::kLedRed, board::kLedBlue, board::kLedPwm.data(),
                     board::kLedPwm.size());
        else
            led.open(FD_DEV_ENV("FUNEOS_LED", board::kLed));
    };
    if (!board::kLateStage && !board::kHosted)
        led_open();
    RemoteSw remote_sw;
    if constexpr (!board::kHosted)
        remote_sw.open(FD_DEV_ENV("FUNEOS_REMOTE_SW", board::kRemoteSw));
    light.percent(boot_prefs.brightness);
    std::string battery = env("FUNEOS_BATTERY", (std::string(board::kBatterySupply) + "/capacity").c_str());
    bool dark = sys && sys->pl_dark();
    uint32_t mtp_seen = 0;
    p.sleep(false);
    if (!dark)
        light.on();
    bool lit = true;
    int64_t light_at = -1, log_at = 0;
    if (sys) {
        sys->set_charge_limit(prefs.get().charge_limit);
        sys->set_charge_speed(prefs.get().charge_speed);
        sys->set_usb_start(prefs.get().usb_mode);
        sys->start(now_ns() / 1000000);
        if constexpr (board::kUpdateKind == board::UpdateKind::A105Ab)
            if (env("FUNEOS_DATA_MODE", "normal") != "normal")
                sys->hold_usb_debug();
        sys->set_usb_debug(prefs.get().usb_debug, false);
        sys->set_usb_mode(prefs.get().usb_mode, false);
        sys->set_usb_feedback(prefs.get().usb_feedback);
        sys->set_keep_gate(safe, [&mk] { return mk.healthy(); });
    }

    int64_t t0 = now_ns();
    int64_t start_ms = t0 / 1000000;
    App app(fonts, tiles);
    app.set_presenter(&p);
#ifdef FD_GL
    app.set_prep_late(true);
#else
    app.set_prep_late(board::kFbTe);
#endif
    app.set_player(&player);
#if FD_NET
    svc_app = &app;
    svc_cover = bt_cover.get();
#endif
    app.set_marks(&marks);
    if constexpr (board::kRescue)
        app.set_keepk(fw_own_player(exe_path(), safe), [&mk] { return mk.healthy(); });
    bool pkg = false;
    if constexpr (board::kPlayerPkg) {
        struct stat ps, es;
        std::string slot = dirs.data + "/player/funeos";
        if (lstat(slot.c_str(), &ps) == 0) {
            if (stat("/proc/self/exe", &es) == 0)
                pkg = es.st_dev == ps.st_dev && es.st_ino == ps.st_ino;
            else
                fprintf(stderr, "funeos: /proc/self/exe not read with %s in place: %s\n", slot.c_str(),
                        strerror(errno));
        } else if (errno != ENOENT) {
            fprintf(stderr, "funeos: %s not read: %s\n", slot.c_str(), strerror(errno));
        }
        app.set_package(pkg);
    }
    Favorites favs, dislikes;
    favs.attach(&persist, dirs.root, dirs.data);
    favs.set_log(&ident.log());
    dislikes.attach(&persist, dirs.root, dirs.data, kDislikedFile, "dislikes");
    dislikes.set_log(&ident.log());
    if (sys) {
        favs.attach_card("");
        dislikes.attach_card("");
    }
    app.set_favorites(&favs, &dislikes);
    app.set_lyrics_source(&art);
    app.set_backdrops(&art);
    app.set_update_art(&art);
    app.set_ahead_gate(gate.gate_kb());
    auto mem = [&st](long& anon, long& avail) {
        long swap = 0;
        if (!mem::anon_swap_kb("/proc/self", &anon, &swap))
            return false;
        anon += swap - st.all.held_kb();
        avail = mem::available_kb("/proc/meminfo");
        return avail >= 0;
    };
    app.set_ahead_mem(mem);
    art.set_cover_mem(mem, gate.gate_kb());
#ifdef FD_READER
    read_base.run_dir = paths().run;
    read_base.room.set_mem(mem, gate.gate_kb());
    BookReader books(read_base, paths().run);
    if (books.start()) {
        app.set_reader(&books);
        watch(books.event_fd());
    } else {
        fprintf(stderr, "funeos: read: book eventfds not made, no book opens this run\n");
    }
#endif
    if (FD_DEV_FLAG(dev_dir, "noahead")) {
        app.set_ahead(false);
        log_info("funeos: art ahead off (dev/noahead)\n");
    }
    if (FD_DEV_FLAG(dev_dir, "norowreq")) {
        app.set_row_request(false);
        log_info("funeos: row press request off (dev/norowreq)\n");
    }
    rd.favs = &favs;
    rd.dislikes = &dislikes;
    favs.reread(&art);
    dislikes.reread(&art);
    std::unique_ptr<SysAdapter> link;
    if (sys) {
        link = std::make_unique<SysAdapter>(*sys);
        app.set_sys(link.get());
        sys->set_mtp_hook([&app] { return app.mtp_starting(); });
        app.set_charge(sys->charge_available());
        app.set_speed_ok(sys->speed_ok());
    }
    if (host_power)
        app.set_powered(host_power->powered());
    app.eq_store().attach(&persist, dirs.data, dirs.root);
    app.eq_store().set_log(&ident.log());
    rd.eq = &app.eq_store();
    app.playlist_edits().attach(&persist, dirs.root, dirs.data);
    app.playlist_edits().set_log(&ident.log());
    if (sys)
        app.playlist_edits().attach_card("");
    rd.edits = &app.playlist_edits();
    if (rd.holding)
        app.eq_store().hold(true);
    app.set_jack_detect(jack.detects());
    app.set_jack_send([&] { jack_to_engine(); });
    app.set_style_faces(style_faces);
    app.set_artists_by([&library](bool on) { library.set_artists(on); });
    app.set_books_by([&library](bool on) { library.set_books(on); });
    app.set_prefs(&prefs);
    app.set_first_start(first_start);
    app.set_switch(&swstore);
    if constexpr (board::kHasHold)
        app.switch_pos(sw_held, start_ms);
    app.force_bt_scope(bt_scope);
    app.set_jack_open(jack_open);
    app.jack_edge(jack.state(), start_ms);
    auto jack_settle = [&](int64_t ms) {
        jack_open = false;
        if (jack.state() == JackState::In)
            player.start_jack_in();
        app.set_jack_open(false);
        app.jack_wake(jack.state(), ms);
    };
    auto jack_change = [&](int64_t ms) {
        jack_to_engine();
        if (jack_open)
            jack_settle(ms);
        else
            app.jack_edge(jack.state(), ms);
    };
    app.set_bt(bt.get(), board::kBtCleared);
    app.set_bt_held([&bt_link](const std::string& p) { return bt_link.held(p); });
    app.set_wifi(wifi.get());
    app.set_wifi_dev(wo.iface);
#if FD_NET
    if (net) {
        app.set_net_hold([n = net.get()](bool on) { n->hold(kNetHoldPage, on); });
        app.set_net_page([n = net.get()](bool on) { n->set_page(on); });
    }
#endif
    app.set_about(FUNEOS_VERSION, exe_path(), dirs.root);
    app.set_news(news_read(FD_DEV_ENV("FUNEOS_SYS_ROOT", ""), pkg ? dirs.data : ""));
    if (dark)
        app.start_dark(start_ms);
    app.set_dev_keyboard(FD_DEV_FLAG(dev_dir, "kbd"));
    app.set_step_flag(FD_DEV_FLAG(dev_dir, "stepclock"));
    app.set_movecheck(FD_DEV_FLAG(dev_dir, "movecheck"));
    app.set_warptally(FD_DEV_FLAG(dev_dir, "warptally"));
    st.all.set(FD_DEV_FLAG(dev_dir, "profall"));
    st.all.set_labels(log_info_on() ? FD_DEV_READ(dev_dir, "proflabels") : std::string());
    app.set_leave_warm(!FD_DEV_FLAG(dev_dir, "noleavewarm"));
    if constexpr (board::kStartPostpone) {
        app.set_postpone(!FD_DEV_FLAG(dev_dir, "nopostpone"));
        log_info("funeos: nopostpone %d\n", !app.postpone());
    }
    player.set_head(!FD_DEV_FLAG(dev_dir, "nohead"));
    log_info("funeos: nohead %d\n", !player.head());
    MemRes memres;
    memres.set_on(log_info_on() && FD_DEV_FLAG(dev_dir, "memres"));
    EnterPages enter_pages(paths().data + "/enter.pages");
    if constexpr (board::kStyleUi)
        app.set_key_down([&in](bool on) { in.want_key_down(on); });
    app.set_input_waiting([&in] {
        std::vector<pollfd> fds;
        for (int fd : in.fds())
            fds.push_back({fd, POLLIN, 0});
        if (fds.empty() || poll(fds.data(), fds.size(), 0) <= 0)
            return false;
        for (const pollfd& f : fds)
            if (f.revents & POLLIN)
                return true;
        return false;
    });
    app.set_all_up([&in] { return in.all_up(); });
    app.set_power_since([&in] { return in.power_key_since(); });
    app.set_mem_probe([] { return anon_swap_kb(); });
    app.saver_walk(FD_DEV_FLAG(dev_dir, "saverorder"));
    app.saver_collide(FD_DEV_FLAG(dev_dir, "savercollide"));
#if FD_DEVCTL
    DragFeed drag;
    std::string drag_path = dev_dir + "/drag";
#endif
    uint32_t frames_drawn = 0;
    Secrets hid;
#ifdef FD_GL
    uint32_t ahead_tskips_seen = 0;
    uint64_t carry_up = 0;
    int64_t carry_end = -1;
    std::string carry_ph;
#endif
#if FD_DEVCTL
    if (drag.open_fifo(drag_path))
        watch(drag.fd);
    Walk walk(app, drag, script, next_step, start_ms, dirs.run + "/funeos.walk");
    std::string walk_path = dev_dir + "/walk", shots_path = dev_dir + "/walkshots", film_path = dev_dir + "/walkfilm";
    walk.film(film_path);
    walk.playing = [&player] { return player.playing(); };
    walk.will_play = [&player] { return player.will_play(); };
    walk.book_queue = [&player] { return player.book_queue(); };
    walk.percent = [&player] { return player.percent(); };
    DevCtl devctl(app, in, dirs.run, dev_dir);
    devctl.playing = [&player] { return player.playing(); };
    devctl.volume = [&player] {
        return player.mix_scope() ? std::max(player.volume(), player.phone_level()) : player.volume();
    };
    devctl.period = [&p] { return p.period_ms(); };
    devctl.seams = [&] { return walk.live || drag.live || next_step < script.size() || cycles > 0; };
    devctl.hold = [&app] { return app.hold_lock(app.switch_held()) != 0; };
    if (devctl.flag())
        watch(devctl.fd());
    bool film_was = false;
    int shot_warned = -1;
    walk.shoot = [&](int cycle, int line, const char* verb) {
        auto warn = [&](const std::string& why) {
            if (shot_warned != cycle)
                fprintf(stderr, "funeos: walk shot %s\n", why.c_str());
            shot_warned = cycle;
        };
        int fd = ::open(shots_path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            if (errno != ENOENT)
                warn(shots_path + " did not open: " + strerror(errno));
            return;
        }
        struct stat fs;
        char b[512];
        ssize_t r = fstat(fd, &fs) == 0 && S_ISREG(fs.st_mode) ? read(fd, b, sizeof b) : -1;
        ::close(fd);
        std::string text = r > 0 ? std::string(b, (size_t)r) : std::string();
        std::string dir = trim(text.substr(0, text.find('\n')));
        if (dir.empty() || dir[0] != '/' || dir.back() == '/' || lstat(dir.c_str(), &fs) != 0 ||
            !S_ISDIR(fs.st_mode) || fs.st_uid != geteuid() || (fs.st_mode & 07777) != 0700)
            return warn("dir " + dir + " is not a 0700 directory of this user");
        if (st.on)
            return warn("skipped while frames are measured");
        struct statvfs vs;
        if (statvfs(dir.c_str(), &vs) != 0 || (uint64_t)vs.f_bavail * vs.f_frsize < kShotFloor)
            return warn("dir " + dir + " has under 64 MiB free");
        char name[40];
        snprintf(name, sizeof name, "/shot-%04d-%04d", cycle, line);
        std::string fb = dir + name + ".fb", state = dir + name + ".state";
        if (access(fb.c_str(), F_OK) == 0 || access(state.c_str(), F_OK) == 0) {
            fprintf(stderr, "funeos: walk shot %s exists, not overwritten\n", fb.c_str());
            return;
        }
        int64_t t0 = now_ns();
        size_t n = frame_dump(p, app, hid, fb, state, 0600);
        if (!n) {
            fprintf(stderr, "funeos: walk shot %s not written\n", fb.c_str());
            return;
        }
        log_info("funeos: walk shot %d %d %s %lld %zu\n", cycle, line, verb, (long long)((now_ns() - t0) / 1000000),
                 n);
    };
#endif
#if FD_NET
    SvcStream svc_stream_send;
    svc_stream_send.m = svc.get();
    svc_stream_send.clock = [] { return now_ns() / 1000000; };
    SvcLink link_svc;
    link_svc.m = svc.get();
    link_svc.clock = [] { return now_ns() / 1000000; };
    uint32_t svc_views_rev = 0, svc_prefs_rev = 0, svc_apps_rev = 0;
    AppsIcons apps_icons;
    if (svc) {
        StreamModel sm;
        svc_stream_send.sync(prefs.get().services_on(), prefs.get().apps, sm, start_ms);
        app.set_stream_send(&svc_stream_send);
        app.set_svc_send(&svc_stream_send);
        app.set_svc_art(&svc_stream_send);
        app.set_svc_history(&svc_stream_send);
        app.stream_model(sm, start_ms);
        svc_views_rev = svc_stream_send.rev;
        app.svc_model(svc_views(*svc, svc_stream_send), start_ms);
        app.set_apps_send(&svc_stream_send);
        app.apps_model(svc_apps_model(*svc, apps_icons), start_ms);
        svc_apps_rev = svc->rev();
    }
#endif
    app.set_rescan([&library] { return library.rescan(); });
    app.set_rescan_paths([&library](const std::vector<std::string>& paths) { library.rescan_paths(paths); });
    app.set_rebuild([&library] { return library.rebuild(); });
#ifdef FD_GL
    app.set_up_probe(up_probe);
    if (!gpu_mem)
        app.gpu_attach(&p);
#endif
#ifdef FD_BOARD_A105
    bool restore_req = false, gpt_carded = false;
    std::atomic<bool> gpt_again{false};
    if (restorable)
        app.set_restore([&restore_req] { return restore_req = setup_battery_ok(); });
    BootRequest boot_req([](BootTarget t) { return boot_target(t); });
    app.set_boot_target([&boot_req](BootTarget t) { return boot_req(t); });
#endif
    if (sys) {
        app.set_card_gen([&library] { return library.card_gen(); });
        app.set_mount_seq([&library] { return library.mount_seq(); });
    }
    app.set_persist(&persist);
    app.set_home_record(dirs.data + "/home.bin");
    app.set_log(&ident.log());
    app.set_play_log(&playlog);
    app.set_phone_tracks(&phone_tracks);
    app.set_card_log(&cardlog);
    app.set_clock([] { return (int64_t)time(nullptr); },
                  [](int64_t s) { return !board::kHosted && set_wall(s, "/dev/rtc0", clock_settime, rtc_ioctl); });
    if constexpr (board::kHosted)
        app.set_zone_of(host_zone_s);
    app.set_net_time([&net_clock] { return net_clock.agreed_s(); }, [&net_clock] { return net_clock.agreed_once(); },
                     [&net_clock] { return net_clock.alone_s(); });
    app.zone_boot();
    app.set_battery_source([&] { return sys ? sys->battery_capacity() : read_battery(battery); });
    app.start(start_ms);
    art.enter_nice(app.home_enter_on() && app.screen_on());
    app.start_icons();
    if (app.search_fd() >= 0)
        watch(app.search_fd());
    LinkHello lh;
    lh.board = board::kName;
    lh.version = FUNEOS_VERSION;
    lh.screen_w = (uint16_t)board::kScreenW;
    lh.screen_h = (uint16_t)board::kScreenH;
    lh.backdrop_w = (uint16_t)board::kBackdropW;
    lh.backdrop_h = (uint16_t)board::kBackdropH;
    lh.features = link_features(art_up, sys && sys->card_writer().empty());
    lh.boot_id = link_boot_id(dirs.data + "/bootcount");
    if (sys) {
        lh.image_build = sys->fw_build();
        lh.image_version = sys->fw_version();
    }
    LinkServer companion(app, lh, link_time);
    companion.set_epoll(ep);
    companion.set_late(true);
    companion.set_art(&art);
    if constexpr (board::kLpaSleep)
        companion.set_lpa_fresh([&engine] {
            fa::LpaSample s;
            return engine && engine->lpa_sample(s) && s.on && s.fresh &&
                   fa::Engine::clock_ns(CLOCK_BOOTTIME) - fa::Engine::clock_ns(CLOCK_MONOTONIC) - s.off_ns <=
                       fa::kLpaWakeJumpNs;
        });
    companion.set_pull(FD_DEV_PATH(dev_dir, "pull"));
    companion.set_phone_flag(dev_dir + "/phone");
    companion.set_nophonecard(FD_DEV_PATH(dev_dir, "nophonecard"));
    companion.set_stream_owner([&app] { return app.phone_owner(); });
    app.set_phone_push([&companion](std::vector<std::string> paths) { companion.phone_queue(std::move(paths)); });
    std::shared_ptr<PhoneHub> phone_hub = phone_hub_start(stream_pool);
    if (phone_hub) {
        phone_hub->set_toast([&app](const char* t) { app.host_toast(t, now_ns() / 1000000); });
        watch(phone_hub->fd());
        companion.set_phone(phone_hub.get());
        watch(companion.phone_tag_fd());
        player.set_tag_ask(
            [&companion](const std::string& path, bool current) { companion.phone_tags(path, current); });
        if constexpr (board::kLpaSleep) {
            phone_hub->set_engine(engine.get());
            phone_hub->set_base_flag(FD_DEV_PATH(dev_dir, "phonebase"));
        }
    }
    player.set_queue_hook([&phone_tracks, &companion](const std::string& card, const std::vector<std::string>& paths) {
        phone_tracks.name(card, paths);
        companion.phone_queue(paths);
    });
#if FD_NET
    if (svc)
        companion.set_svc(&link_svc);
    uint32_t ring_scrob = 0, ring_fetch = 0, ring_find = 0;
    std::unique_ptr<Fetch> fetch;
    std::unique_ptr<ScrobSend> scrob;
    std::unique_ptr<ScrobSignIn> sign;
    std::unique_ptr<LyricFind> find;
    std::unique_ptr<ScrobWeb> sign_web;
    if (net) {
        ScrobOptions so;
        so.dir = dirs.data + "/" + kScrobDir;
        so.version = FUNEOS_VERSION;
        so.net = net.get();
        so.persist = &persist;
        so.log = &cardlog;
        so.hosted = board::kHosted;
        if (engine)
            so.raise = [e = engine.get(), &ring_scrob, &ring_fetch, &ring_find](uint32_t ms) {
                ring_scrob = ms;
                e->raise_ring(std::max({ring_scrob, ring_fetch, ring_find}));
            };
        so.hold = [n = net.get()](bool on) { n->hold(kNetHoldScrob, on); };
        so.woke = [&fetch](int64_t at) {
            if (fetch)
                fetch->woke(at);
        };
        scrob = std::make_unique<ScrobSend>(so);
        watch(scrob->event_fd());
        ScrobSignOptions sgo;
        sgo.version = FUNEOS_VERSION;
        sgo.net = net.get();
        sgo.send = scrob.get();
        sgo.hold = [n = net.get()](bool on) { n->hold(kNetHoldSign, on); };
        sign = std::make_unique<ScrobSignIn>(sgo);
        watch(sign->event_fd());
        sign_web = std::make_unique<ScrobWeb>(*scrob, *sign);
        ScrobCalls calls;
        calls.start = [s = sign.get()] { return s->start(false); };
        calls.cancel = [s = sign.get()] { s->cancel(); };
        calls.sign_out = [s = sign.get(), sc = scrob.get()](int svc) {
            if (svc == kScrobLastFm)
                s->cancel();
            return sc->device_logout(svc);
        };
        app.set_scrob_calls(std::move(calls));
        FetchOptions fo;
        fo.net = net.get();
        fo.art = &art;
        fo.scrob = scrob.get();
        fo.persist = &persist;
        fo.dev = dev_dir;
        fo.dir = dirs.data + "/" + kFetchDir;
        if (engine)
            fo.raise = [e = engine.get(), &ring_scrob, &ring_fetch, &ring_find](uint32_t ms) {
                ring_fetch = ms;
                e->raise_ring(std::max({ring_scrob, ring_fetch, ring_find}));
            };
        fo.room = [&app] { return app.gate_room(); };
        fo.names = fetch_names;
        fetch = std::make_unique<Fetch>(fo);
        fetch->add(fetch_lrclib(FUNEOS_VERSION));
        fetch->add(fetch_netease(FUNEOS_VERSION));
        for (std::unique_ptr<FetchSource>& s : fetch_art(FUNEOS_VERSION))
            fetch->add(std::move(s));
        watch(fetch->event_fd());
        FindOptions fio;
        fio.version = FUNEOS_VERSION;
        fio.net = net.get();
        fio.art = &art;
        fio.hold = [n = net.get()](bool on) { n->hold(kNetHoldFind, on); };
        if (engine)
            fio.raise = [e = engine.get(), &ring_scrob, &ring_fetch, &ring_find](uint32_t ms) {
                ring_find = ms;
                e->raise_ring(std::max({ring_scrob, ring_fetch, ring_find}));
            };
        fio.room = [&app] { return app.gate_room(); };
        find = std::make_unique<LyricFind>(fio);
        watch(find->event_fd());
        app.set_find_calls({[l = find.get()](uint32_t t, const std::string& title, const std::string& artist) {
                                l->search(t, title, artist);
                            },
                            [l = find.get()](size_t i) { l->pick(i); }, [l = find.get()] { l->stop(); }});
        companion.set_fetch_done([&fetch, &find](const LrcDone& d) {
            if (find)
                find->lrc_done(d);
            if (fetch)
                fetch->lrc_done(d);
        });
    }
    companion.set_scrob(scrob.get());
    companion.set_scrob_sign(sign_web.get());
    std::unique_ptr<WebHost> web;
    WebModel web_model;
    std::unique_ptr<WebCards> cards;
    bool web_mark = false, web_mark_said = false;
    if (net && kWebUi) {
        cards = std::make_unique<WebCards>(&persist);
        cards->set_card([&sys, &library, root = dirs.root, data = dirs.data] {
            WebCard c;
            if (sys && sys->sd_state() != SdState::Mounted)
                return c;
            c.root = root;
            c.dir = root + "/" + kCardDir;
            c.id = sys ? sys->card_id() : std::string();
            c.cid = sys ? sys->card_cid() : nullptr;
            c.data = library.card_data_dir();
            c.need = [&library, d = c.data] { return library.store().floor_for(d); };
            c.reserve = [data] { return slot_reserve(data, board::kPlayerPkg); };
            return c;
        });
        cards->set_outer([&persist, &rd] { return (uint32_t)persist.card_writes() + rd.mtp_events.load(); });
        rd.set_web(cards.get());
        companion.set_cards(cards.get());
        companion.set_web_rescan([&rd](const std::vector<std::string>& paths, bool all, const std::vector<LogBy>& by) {
            rd.web_paths(paths, all, by);
        });
        companion.set_booked([m = svc.get()] { return m ? m->booked() : 0; });
        cards->set_build(hash64(FUNEOS_VERSION));
        WebHostOptions wo;
        wo.dir = dirs.data + "/web";
        wo.fail = dirs.run + "/funeos.fail";
        wo.persist = &persist;
        wo.uid = (uid_t)board::kWebId;
        wo.gid = (gid_t)board::kWebId;
        wo.epoll = ep;
        wo.hold = [n = net.get()](bool on) { n->hold(kNetHoldWeb, on); };
#if FD_WEB_HOOKS
        web_dev_spawn(dev_dir, wo.exe, wo.root);
        if (access((dev_dir + "/webparts").c_str(), F_OK) == 0) {
            cards->set_jail(kWebDevJail);
            log_info("funeos: web card writes only under %s, the web dir in %s\n", kWebDevJail, kWebDevDir);
        }
#endif
        web = std::make_unique<WebHost>(companion, wo);
        cards->set_streams(web.get());
        app.set_web(web.get());
        web_mark = access((dirs.run + "/funeos.web").c_str(), F_OK) == 0;
        if (web_mark)
            app.web_back();
    }
    auto scrob_dev = [&]() {
        if (!scrob)
            return;
        bool quiet = access((dev_dir + "/noscrob").c_str(), F_OK) == 0;
        bool only = FD_DEV_FLAG(dev_dir, "fetchonly");
        bool form = quiet && FD_DEV_FLAG(dev_dir, "fetchwake");
        scrob->set_quiet(quiet || only);
        if (sign)
            sign->set_quiet(quiet);
        scrob->set_form(form);
        scrob->set_probe(FD_DEV_FLAG(dev_dir, "scrobprobe"));
        scrob->set_hour(atoll(trim(FD_DEV_READ(dev_dir, "scrobhour")).c_str()));
        if (fetch)
            fetch->set_dev(quiet, form);
        if (find)
            find->set_quiet(quiet);
    };
    scrob_dev();
    bool scrob_woke = false, fetch_woke = false, sign_woke = false, find_woke = false, scrob_viewed = false;
    int64_t scrob_next = 0, fetch_next = 0, sign_next = 0, find_next = 0;
    ScrobSignFacts sign_facts;
    auto mtp_moves_end = [&]() {
        std::vector<M3uMove> moves;
        if (rd.safe)
            return;
        if (sys && sys->mtp_moves(moves))
            companion.mtp_moved(moves);
        companion.mtp_end();
    };
#else
    auto mtp_moves_end = [] {};
#endif
    int link_dev = -1;
    if (FD_DEV_FLAG(dev_dir, "linksock")) {
        std::string sp = dirs.run + "/funeos-link.sock";
        link_dev = link_listen(sp);
        if (link_dev >= 0) {
            watch(link_dev);
            printf("funeos: dev link socket %s\n", sp.c_str());
        }
    }
    app.set_link(&companion);
    App::remove_token_file(dirs.data + "/bt/companion.token");
    RealSleepIo sleep_io;
    RunPorts ports;
    std::unique_ptr<Sleeper> sleeper;
    std::unique_ptr<SleepRun> sleep_run;
    std::unique_ptr<SleepLoop> sleep_loop;
    SleepFacts sf;
    std::string sleep_flag = dev_dir + "/sleep";
    int64_t sleep_flag_at = 0;
    if (board::kSleep && sys) {
        ports.player = &player;
        ports.prefs = &prefs;
        ports.eq = &app.eq_store();
        ports.engine = engine.get();
        ports.bt_ = bt.get();
        ports.link = &companion;
        ports.mk = &mk;
        ports.in = &in;
        ports.sys = sys.get();
        ports.on_woke = [&] {
            bool changed = jack.reread();
            if (changed) {
                jack_to_engine();
                if (jack_open)
                    jack_settle(now_ns() / 1000000);
                else
                    app.jack_wake(jack.state(), now_ns() / 1000000);
            }
            jack_watch();
            return changed;
        };
        sleeper = std::make_unique<Sleeper>(SleepPaths::at(FD_DEV_ENV("FUNEOS_SYS_ROOT", ""), dirs.data), sleep_io);
        sleep_run = std::make_unique<SleepRun>(*sleeper, ports);
        sleep_loop = std::make_unique<SleepLoop>(
            app, *sleep_run, *sleeper, in, &companion, [] { return (int64_t)(now_ns() / 1000000); },
            [&] { return sys->cable_now(); });
        if (sleep_run->event_fd() >= 0)
            watch(sleep_run->event_fd());
    }
#ifdef FD_SCREEN_OFF_IDLE
    std::unique_ptr<LowPower> low;
    if (sys) {
        std::string root = FD_DEV_ENV("FUNEOS_SYS_ROOT", "");
        low = std::make_unique<LowPower>(SleepPaths::at(root, dirs.data), sleep_io, root, dirs.run);
        if (low->event_fd() >= 0)
            watch(low->event_fd());
    }
#endif
    printf("funeos: start %s%s, debug log %s\n", kVersion, safe ? ", safe" : "", log_info_on() ? "on" : "off");
    log_info("funeos: present %s, fonts %s, library %s, healthy after %d s\n", p.describe().c_str(), font_dir.c_str(),
             dirs.root.c_str(), mk.healthy_s());

    LateGate late;
    late.start(dirs.run, board::kLateStage && sys_on, kLateWaitMs);
    if (late.fd() >= 0)
        watch(late.fd());
    auto start_audio = [&] {
#if defined(FD_ALSA) && !defined(FD_BOARD_PB)
        if (!engine || !engine->waits())
            return;
        if (!mixer->open() && board::kMixerStrict) {
            fprintf(stderr, "funeos: no audio output on %s\n", board::kName);
            engine->cancel_start();
            return;
        }
        engine->set_mixer(mixer->ok() ? mixer.get() : nullptr);
        if (!engine->start(10)) {
            fprintf(stderr, "funeos: audio engine start failed\n");
            engine->cancel_start();
            return;
        }
        engine->set_run_ahead_ms(board::kRunAheadMs);
        player.audio_up();
        log_event("funeos: audio output %s, locked %zu KiB, rt %zu KiB, mixer %s, mute %s, nos %s, route kept %s\n",
                  engine->rt() ? "SCHED_FIFO 10" : "SCHED_OTHER", engine->locked_bytes() >> 10, engine->rt_bytes() >> 10,
                  mixer->ok() ? "yes" : "no", mixer->hard_mute() ? "codec" : "volume", mixer->has_nos() ? "yes" : "no",
                  engine->route_kept() ? "yes" : "no");
#elif defined(FD_ALSA)
        if (!engine || !engine->waits())
            return;
        if (!engine->start(10)) {
            fprintf(stderr, "funeos: audio engine start failed\n");
            engine->cancel_start();
            return;
        }
        player.audio_up();
        log_event("funeos: audio output %s through %s, locked %zu KiB, rt %zu KiB\n",
                  engine->rt() ? "SCHED_FIFO 10" : "SCHED_OTHER", board::kPcmName, engine->locked_bytes() >> 10,
                  engine->rt_bytes() >> 10);
#endif
    };
    std::string bt_want_id, bt_want_ref;
    uint32_t bt_tile_drops = 0;
    auto bt_cover_row = [&](uint32_t t, bool fetch) {
        BtCoverRow r;
        r.job.track = t;
        std::string id, ref;
        bool svc = remote_track(t) && app.svc_cover_of(t, id, ref);
        if (fetch && !bt_want_id.empty() && (id != bt_want_id || ref != bt_want_ref)) {
            app.link_svc_unwant(bt_want_id, bt_want_ref);
            bt_want_id.clear();
            bt_want_ref.clear();
        }
        if (t == kNone)
            return r;
        if (!remote_track(t)) {
            const Image* tile = nullptr;
            r.ready = tiles.cover(t, std_px(kNpArt), false, tile, r.key) != CoverTile::Wait;
            r.job.snap = player.library();
            return r;
        }
        SvcArtFile f;
        if (!svc)
            return r;
        r.key = hash64("svc\n" + id + "\n" + ref);
        SvcArtState st = fetch ? app.link_svc_want(id, ref, f) : app.link_svc_peek(id, ref, f);
        if (fetch && st == SvcArtState::Wanted) {
            bt_want_id = id;
            bt_want_ref = ref;
        }
        r.ready = st != SvcArtState::Wanted;
        if (st == SvcArtState::Ready) {
            r.job.file = f.path;
            r.job.size = f.size;
            r.job.mtime = f.mtime;
        }
        return r;
    };
    auto start_radios = [&] {
        AicRadio aic = late.aic_radio();
        if (aic.on) {
            log_info("funeos: %s SoC %s, %s radio\n", aic.soc.c_str(), aic.id.c_str(), aic.chip.c_str());
            if (wifi)
                wifi->set_helper_ms(board::kAicWifiHelperMs);
        }
        if (bt) {
            if (bt->start())
                watch(bt->event_fd());
            else
                app.set_bt(nullptr, board::kBtCleared);
        }
        if (wifi) {
            if (wifi->start()) {
                watch(wifi->event_fd());
            } else {
                rd.wifi = nullptr;
                app.set_wifi(nullptr);
#if FD_NET
                if (net)
                    net->set_wifi(nullptr);
#endif
            }
        }
        if (bt_art && bt->up() && bt_art->start())
            watch(bt_art->event_fd());
        if (bt_cover && bt->up() && bt_cover->start())
            watch(bt_cover->event_fd());
        if (board::kLateStage)
            led_open();
    };
    auto after_home = [&]([[maybe_unused]] int64_t now) {
#if FD_NET
        if (net) {
            std::string err;
            if (!net->start(err)) {
                printf("funeos: net not started: %s\n", err.c_str());
                net->set_wifi(nullptr);
            }
        }
        if (svc && !svc->start(now))
            rd.svc = nullptr;
        if (scrob)
            scrob->start(now);
#endif
        if (sleeper && sleeper->check_last(sys->battery_capacity()) == SleepLast::Lost)
            printf("funeos: sleep: last sleep did not return\n");
    };
    bool home_done = false;

    int64_t frame_target = 0, input_ns = -1;
    bool armed = false, first = true, running = true, want_frame = false;
#ifdef FD_BOARD_PB
    std::vector<WlTouch> wl_touch;
    auto nms_now = [] { return now_ns() / 1000000; };
    CtlServer ctl;
    std::string ctl_err;
    int64_t ctl_retry = -1;
    if (ctl.open(dirs.run, ctl_err)) {
        watch(ctl.fd());
    } else {
        fprintf(stderr, "funeos: ctl: %s\n", ctl_err.c_str());
        ctl_retry = nms_now() + kCtlRetryMs;
    }
    KeepMarker keep;
    keep.open(dirs.run);
    keep.remove();
    SwitchGuard guard;
    guard.set_file(env("FUNEOS_SWITCH_FILE", ""));
    uint32_t guard_starts = 0;
    bool bt_was_open = false;
    auto bt_background = [&] {
        if (bt && bt->up())
            bt->post({BtCommand::Background});
    };
    if (p.wayland())
        p.wl().set_layer_focus(FD_DEV_FLAG(dirs.dev, "layerfocus"));
    p.set_layer_k_source([&] { return app.layer_k(); });
    HostHooks hooks;
    hooks.in_front = [&] { return p.activated() && !p.background(); };
    hooks.blanked = [&] { return in.pad_blanked(); };
    hooks.layer_shell = [&] { return p.wayland() && p.wl().layer_shell(); };
    hooks.playing = [&] { return player.playing(); };
    hooks.prompt_up = [&] { return app.keep_up(); };
    hooks.mini_fade = [&] {
        want_frame = true;
        return app.mini_fade(nms_now());
    };
    hooks.layer = [&](bool on) {
        if (on)
            p.wl().show_layer();
        else
            p.wl().hide_layer();
        app.set_mini(on, nms_now());
        want_frame = true;
    };
    hooks.pad_blank = [&](bool on) { in.pad_blank(on, nms_now()); };
    hooks.pad_hide = [&] { in.pad_hide(); };
    hooks.regate = [&](bool on) {
        in.set_gate(p.activated() && !p.background(), on, nms_now());
        p.flush();
    };
    hooks.cancel_touch = [&] {
        if (p.wayland())
            p.wl().cancel_touch();
    };
    hooks.bt_background = bt_background;
    hooks.pause = [&] { player.pause(); };
    hooks.cancel_prompt = [&] { app.keep_cancel(nms_now()); };
    hooks.prompt = [&](const std::string& t, bool playing) { app.keep_prompt(t, playing, nms_now()); };
    hooks.toast = [&](const char* text) { app.host_toast(text, nms_now()); };
    hooks.spawn = leave_spawn;
    HostFlow flow(keep, guard, hooks, env("FUNEOS_LEAVE_CMD", "blockie-session switch {} app"));
#endif
    std::map<std::string, uint32_t> multi;
    std::vector<Event> evs;
    bool powered_off = false, installing = false;
    struct MainPanel : PowerPanel {
        Presenter& p;
        Backlight& light;
        Stats& st;
        MainPanel(Presenter& pr, Backlight& l, Stats& s) : p(pr), light(l), st(s) {}
        void light_on() override { light.on(); }
        void light_off() override { light.off(); }
        void sleep(bool on) override { p.sleep(on); }
        void stop() override
        {
            p.stop();
            PanDone pd;
            while (p.take_done(pd))
                st.done(pd);
        }
    } panel(p, light, st);
    PowerDown pdown(mk, p, panel);
    auto battery_sample = [&] {
        BatterySample s;
        s.capacity = sys->battery_capacity();
        s.charging = sys->charging();
        s.external = sys->external_power();
        s.cable = sys->cable();
        s.screen = app.screen_on();
        s.playing = player.playing();
        s.bt = app.bt_glyph();
#if FD_NET
        s.wifi = net && net->link_up();
#endif
        return s;
    };
    auto power_off = [&]() {
        printf("funeos: power off\n");
        p.flush();
        player.pause();
        player.save_now(true);
        rd.stopped = true;
        relay.stop();
        if (engine)
            engine->stop();
        art.stop();
        library.stop();
        prefs.flush();
        app.eq_store().flush();
        marks.flush();
#if FD_NET
        if (fetch)
            fetch->save_now(now_ns() / 1000000);
        if (svc) {
            app.svc_quit();
            svc->shutdown(1000);
        }
#endif
        sys->mtp_off(1000);
        mtp_moves_end();
        sys->logs_stop();
        if (batrec)
            batrec->mark("off", battery_sample());
        persist.stop();
        ident.log().hold(true);
        rd.pause_at(SdStep::Poweroff);
        mk.stop();
        sync();
#ifdef FD_GL
        if constexpr (board::kGlLoss != board::GlLoss::End)
            gl_write_down(paths().data, "/proc/sys/kernel/random/boot_id");
#endif
        sys->sd().power_release(3000, sys->power_repair(), sys->recovery_wanted());
        pdown.done();
        powered_off = true;
    };
#ifdef FD_GL
    constexpr int kMotionDumpMax = 40, kMotions = (int)App::MotionId::Count;
    constexpr int64_t kMotionLateMs = 100;
    std::string md_flag = FD_DEV_PATH(dev_dir, "motiondump"), md_dir, md_name;
    std::vector<uint32_t> md_px;
    std::vector<int64_t> md_t;
    int64_t md_t0 = 0;
    std::vector<std::string> md_want;
    std::set<std::string> md_done;
    int64_t md_begin[kMotions];
    for (int i = 0; i < kMotions; i++)
        md_begin[i] = app.motion((App::MotionId)i).begin;
    App::MotionId md_id = App::MotionId::Pan;
    int md_n = -1, md_every = 1, md_seen = 0;
    struct Hid {
        uint32_t seq = 0;
        Secrets s;
    } md_hid[4];
    size_t md_hids = 0;
    auto motiondump_done = [&](const PanDone& d) {
        if (md_n < 0 || md_n >= kMotionDumpMax)
            return;
        uint32_t seq = 0;
        Presenter::S s = p.shown(&seq);
        if (!s.px || seq != d.seq || md_seen++ % md_every != 0)
            return;
        md_px.resize((size_t)kPortraitW * kPortraitH);
        for (int y = 0; y < kPortraitH; y++)
            copy_px(&md_px[(size_t)y * kPortraitW], s.row(y), kPortraitW);
        auto hide = [&](const Secrets& q) {
            for (int k = 0; k < q.n; k++) {
                Rect r = q.r[k].intersect(kScreen);
                for (int y = r.y0; y < r.y1; y++)
                    std::fill_n(&md_px[(size_t)y * kPortraitW + (size_t)r.x0], r.x1 - r.x0, tok::color_black);
            }
        };
        Secrets at;
        at.n = app.secrets(at.r);
        hide(at);
        for (const Hid& h : md_hid)
            if ((int32_t)(h.seq - d.seq) >= 0)
                hide(h.s);
        char name[16];
        snprintf(name, sizeof name, "/f%04d.raw", md_n);
        if (!write_atomic(md_dir + name, md_px.data(), md_px.size() * sizeof(uint32_t), "", 0600)) {
            fprintf(stderr, "funeos: motiondump %s%s not written\n", md_dir.c_str(), name);
            md_n = kMotionDumpMax;
            return;
        }
        int64_t ft = app.step_frame_time(d.seq);
        md_t.push_back(ft >= 0 ? ft - md_t0 : -1);
        md_n++;
    };
    auto motiondump_tick = [&] {
        if (md_n < 0) {
            for (int k = 0; k < kMotions && md_n < 0; k++) {
                App::Motion m = app.motion((App::MotionId)k);
                if (m.begin == md_begin[k] || !m.shown)
                    continue;
                md_begin[k] = m.begin;
                if ((k != (int)App::MotionId::Pan && app.time_now() - m.begin > kMotionLateMs) ||
                    access(md_flag.c_str(), F_OK) != 0)
                    continue;
                md_want.clear();
                std::string words = read_small(md_flag);
                for (size_t i = 0; i < words.size();) {
                    size_t j = std::min(words.find_first_of(" \t\n", i), words.size());
                    if (j > i)
                        md_want.push_back(words.substr(i, j - i));
                    i = j + 1;
                }
                if (md_want.empty())
                    md_want = {std::string(App::kPanLabel) + "-in", std::string(App::kPanLabel) + "-out"};
                md_name = m.name();
                if (md_done.count(md_name) || std::find(md_want.begin(), md_want.end(), md_name) == md_want.end())
                    continue;
                md_dir = dirs.run + "/motiondump/" + md_name + "-" + (p.gpu_up() ? "gpu" : "cpu");
                if (!mkdirs(md_dir) || !app.step_motion((App::MotionId)k))
                    continue;
                unlink((md_dir + "/anim.json").c_str());
                for (int i = 0; i < kMotionDumpMax; i++) {
                    char name[16];
                    snprintf(name, sizeof name, "/f%04d.raw", i);
                    unlink((md_dir + name).c_str());
                }
                md_id = (App::MotionId)k;
                md_t0 = m.begin;
                md_t.clear();
                md_every = std::max(1, (m.ms * 60 / 1000 + kMotionDumpMax - 1) / kMotionDumpMax);
                md_seen = 0;
                md_n = 0;
                if constexpr (Presenter::kScanCopy)
                    p.gpu_readback(true);
            }
            return;
        }
        bool pan = md_id == App::MotionId::Pan;
        if (md_n >= kMotionDumpMax || (!app.motion(md_id).shown && (!pan || !app.animating()) && p.ready())) {
            app.motion_dumped();
            char fps[48];
            snprintf(fps, sizeof fps, "{\"fps\": %.3f, \"frames\": [", 60.0 / md_every);
            std::string anim = fps;
            for (int i = 0; i < md_n; i++) {
                char name[24];
                snprintf(name, sizeof name, "%s\"f%04d.png\"", i ? ", " : "", i);
                anim += name;
            }
            anim += "], \"t\": [";
            for (size_t i = 0; i < md_t.size(); i++)
                anim += (i ? ", " : "") + std::to_string(md_t[i]);
            anim += "]}\n";
            write_atomic(md_dir + "/anim.json", anim.data(), anim.size());
            fprintf(stderr, "funeos: motiondump %s: %d frames %dx%d XRGB\n", md_dir.c_str(), md_n, kPortraitW,
                    kPortraitH);
            md_done.insert(md_name);
            md_n = -1;
            if constexpr (Presenter::kScanCopy)
                p.gpu_readback(false);
            if (std::all_of(md_want.begin(), md_want.end(), [&](const std::string& w) { return md_done.count(w) > 0; }))
                fprintf(stderr, "funeos: motiondump done, %s/motiondump\n", dirs.run.c_str());
        }
    };
#endif
#ifdef FD_GL
    auto run_depth = [&] { return gpu_depth2 && app.gpu_frames() ? 2 : app.gpu_depth(); };
#endif
    auto arm = [&](int64_t now) {
        if (armed)
            return;
#ifdef FD_FB_ROTATED
        if (p.first_rested(now))
            p.coming(stats_label(app, now / 1000000) == "home");
#endif
        int64_t t = p.next_tick(now, std::max(frame_target + kFrameNs, now));
#ifdef FD_GL
        if constexpr (!Presenter::kScanCopy) {
            if (app.gpu_frames()) {
                p.gpu_depth(run_depth());
                if (!p.claim()) {
                    want_frame = true;
                    return;
                }
                t = now;
            }
        }
#endif
        itimerspec its{};
        its.it_value.tv_sec = t / 1000000000;
        its.it_value.tv_nsec = t % 1000000000;
        timerfd_settime(tfd, TFD_TIMER_ABSTIME, &its, nullptr);
        frame_target = t;
        armed = true;
    };
    arm(t0);
    Boost boost;
#ifdef FD_ALSA
    if constexpr (board::kCpuBoost) {
        bool up = false;
        for (const char* policy : board::kBoostPolicies)
            up = boost.open(policy, dirs.run) || up;
        if (up && board::kBoostMovesOnly)
            app.set_boost_lead(boost.lead_ms());
        if constexpr (!board::kBoostMotionOnly)
            player.set_start_hook([&] { boost.hold(now_ns() / 1000000, true); });
    }
#endif
    Floor gpu_floor;
#ifdef FD_ALSA
    gpu_floor.open(board::kGpuFloorNode, board::kGpuFloorHz, board::kGpuFloorRestHz);
#endif
    Gamma panel_gamma;
    auto wb_gains = [](int step) {
        int g = 1000 - (1000 - kWbFloor) * std::clamp(step, 0, kWbSteps) / kWbSteps;
        return PanelGains{g, g, 1000};
    };
#ifdef FD_ALSA
    panel_gamma.open(board::kPanelGamma, dirs.run + "/funeos.gamma");
#endif
#if FD_DEVCTL
    panel_gamma.dev(dev_dir + "/panelgain");
#endif
    panel_gamma.user(wb_gains(prefs.get().wb));
    UiSched rt;
    bool radios_up = false, restore_up = false;
#ifdef FD_ALSA
    if constexpr (board::kUiRt) {
        UiRtOpen ro;
        ro.run = dirs.run;
        if (safe)
            ro.off = "safe";
        else if (FD_DEV_FLAG(dev_dir, "nouirt"))
            ro.off = "dev/nouirt";
        ro.present = present_rt(p);
        ro.phase = [&app] { return stats_label(app, now_ns() / 1000000); };
        rt.open(ro);
        art.set_ui_fifo(rt.ui_flag());
        app.set_rt_give([&rt] { rt.give(); });
    }
#endif
    CfsCanary canary;
    if (FD_DEV_FLAG(dev_dir, "cfscanary") && canary.start()) {
        st.ring.win = CfsCanary::window;
        st.ring.win_ctx = &canary;
    }

    uint32_t xruns_seen = 0;
#ifdef FD_GL
    uint32_t gpu_lost_seen = 0;
    bool gl_lit = false;
#endif
#if defined(FD_DRM) || defined(FD_GL)
    int dropped = 0;
    auto blind_now = [&]([[maybe_unused]] int64_t now) {
        p.ready();
        bool blind = p.lost();
#ifdef FD_GL
        blind = blind || crash::ended();
        if (!gl_lit && scan_lit(p)) {
            gl_lit = true;
            if (dropped > 0)
                app.touch_cut(now);
        }
        blind = blind || (p.scan_on() && !p.gpu_off() && (!p.gpu_up() || !gl_lit));
#endif
        return blind;
    };
#endif
    uint32_t late_seen[4] = {};
    uint32_t catchups_seen = 0;
    uint32_t fullgen_seen = 0;
    uint32_t refills_seen = 0;
    uint32_t starts_seen = 0;
    size_t streams_seen = 0;
    static const char* const kThreadNames[4] = {"output", "decode", "mixer", "live"};
    int volume_seen = -1;
    auto prof_on = [&] {
        prof::set(log_info_on());
        prof::g_faults = prof::g_on && FD_DEV_FLAG(dev_dir, "proffault");
        if (!prof::g_on) {
            st.vm.close_freq();
            return;
        }
        st.vm.find_kswapd();
        long zmin = -1, zlow = -1;
        Stats::Waits::zone(read_small("/proc/zoneinfo").c_str(), zmin, zlow);
        log_info("funeos: prof on, thread cpu resolution %lld ns, zone min %ld low %ld\n", (long long)prof::g.res_ns,
                 zmin, zlow);
    };
    auto prof_src = [&](int fd) {
        if (fd == sfd || fd == tfd || fd == hfd)
            return prof::Timer;
        if (fd == library.event_fd())
            return prof::Library;
        if (fd == art.event_fd() || (bt_art && fd == bt_art->event_fd()) || (bt_cover && fd == bt_cover->event_fd()))
            return prof::Art;
        if (bt && fd == bt->event_fd())
            return prof::Bt;
        if (fd == link_dev || companion.owns(fd))
            return prof::Link;
        const std::vector<int>& fds = in.fds();
        return std::find(fds.begin(), fds.end(), fd) != fds.end() ? prof::Input : prof::kSrcs;
    };
    uint32_t t5_gen = 0, t5_seen = 0, t5_lo[2] = {}, t5_hi[2] = {};
    int t5_n = 0;
    int64_t t5_end[2] = {-1, -1};
    auto t5_done = [&](const PanDone& d) {
        const App::T5Probe& t = app.t5_probe();
        for (int k = 0; k < t5_n; k++)
            if (t5_end[k] < 0 && d.seq > t5_lo[k] && d.seq <= t5_hi[k])
                t5_end[k] = d.end_ns;
        if (t5_n == 2 && t5_end[0] >= 0 && t5_end[1] >= 0 && t.gen == t5_gen) {
            log_info("funeos: t5 start commit %lld f0 +%.1f f1 +%.1f hold %d\n", (long long)t.commit,
                     (t5_end[0] - t.commit * 1000000) / 1e6, (t5_end[1] - t.commit * 1000000) / 1e6, (int)t.hold);
            t5_n = 3;
        }
    };
#ifdef FD_SCREEN_OFF_IDLE
    auto idle_facts = [&] {
        IdleFacts f;
        f.screen_on = app.screen_on();
        f.dark = !lit;
        f.boost = boost.on();
        f.radios = bt_up || app.wifi_busy();
        f.keys = in.deadline() >= 0 || app.seek_dir() != 0;
        fa::LpaSample s;
        if (engine && engine->lpa_sample(s)) {
            f.on = s.on;
            f.full = s.full;
            f.steps = s.steps;
            f.remaining_ms = fa::lpa_remaining_ms(s, fa::Engine::clock_ns(CLOCK_BOOTTIME));
            if (s.rate) {
                fa::SinkRequest g = fa::lpa_geometry(s.rate);
                f.ring_ms = int64_t(g.period) * g.count * 1000 / s.rate;
            }
        }
        if (engine && !engine->lpa_idle(f.idle, f.deep))
            f.idle = f.deep = false;
        return f;
    };
#endif
    prof::set_main();
    prof_on();
    bool scan_was = false;
    while (running) {
        if constexpr (board::kHosted)
            playing_mark.set(player.playing());
        if constexpr (std::string_view(board::kName) == "v1" || std::string_view(board::kName) == "r1")
            ident.log().audible(player.playing());
        fonts.set_copy_hold(app.copy_hold());
        in.set_power_immediate(!app.screen_on());
        in.set_power_short(app.lyrics_key());
        in.set_power_wake(!app.prefs().power_menu);
        panel_gamma.user(wb_gains(app.prefs().wb));
        in.set_swap(app.prefs().swap_keys);
        in.set_fourth(app.prefs().fourth_key == FourthKey::Previous);
        in.set_touch_quiet(app.password_up());
        int64_t now = now_ns();
        int64_t nms = now / 1000000;
        if (jack_open && jack_open_at < 0 && engine && engine->port_up())
            jack_open_at = nms + board::kJackDetectMs;
        if (jack_open && jack_open_at >= 0 && nms >= jack_open_at)
            jack_settle(nms);
        app.fonts_ui(nms);
#ifdef FD_BOARD_PB
        in.set_pad_keys(app.pad_keyboard(), nms);
#endif
#if FD_DEVCTL
        bool film = walk.filming();
        if (film != film_was) {
            film_was = film;
            if (!film)
                in.after_wake(nms);
            else if (in.release_all(nms, evs))
                app.touch_cut(nms);
        }
        app.hold_np_return(walk.live || film);
        size_t held = evs.size();
#else
        constexpr bool film = false;
#endif
        if constexpr (board::kHasHold)
            app.switch_pos((sys && sys->hold()) || in.hold_pos(), nms);
        boost.cap(app.cpu_cap(), nms);
        bool hold_cut = in.set_hold(sys && sys->hold(), app.hold_lock(true), app.hold_lock(false), nms, evs);
#if FD_DEVCTL
        if (film)
            walk.film_drop(evs, held);
        else if (hold_cut)
            app.touch_lost(nms);
#else
        if (hold_cut)
            app.touch_lost(nms);
#endif
        int timeout = -1;
        auto limit = [&](int64_t at_ms) {
            int d = (int)std::clamp<int64_t>(at_ms - nms, 0, 60000);
            timeout = timeout < 0 ? d : std::min(timeout, d);
        };
        if (!evs.empty())
            limit(nms);
#if FD_DEVCTL
        if (drag.live)
            limit(nms + std::max(1, p.period_ms()));
        if (walk.live)
            limit(walk.due(nms, std::max(1, p.period_ms())));
        if (film)
            limit(nms + walk.film_left);
#endif
        if (in.deadline() >= 0)
            limit(in.deadline());
#if FD_DEVCTL
        if (next_step < script.size())
            limit(start_ms + script[next_step].at);
        else if (cycles > 0)
            limit(start_ms + script.back().at + 1500);
#endif
        if (secs > 0)
            limit(start_ms + secs * 1000);
        if (app.wake_at() >= 0)
            limit(app.wake_at());
        if (jack_open && jack_open_at >= 0)
            limit(jack_open_at);
        if (host_power)
            limit(host_power->due());
        if (light_at >= 0)
            limit(light_at);
#ifdef FD_FB_ROTATED
        if (board::kFbTe && st.rest_count_owed(p.pans()) && p.rest_at() > now_ns())
            limit(p.rest_at() / 1000000 + 1);
#endif
        if (sys)
            limit(sys->next_at());
#if FD_NET
        if (svc)
            limit(svc->next_at(nms));
        if (scrob && scrob->due(nms) >= 0)
            limit(scrob->due(nms));
        if (sign && sign->due(nms) >= 0)
            limit(sign->due(nms));
        if (fetch && fetch->due(nms) >= 0)
            limit(fetch->due(nms));
        if (find && find->due(nms) >= 0)
            limit(find->due(nms));
        if (web && web->next_at(nms) >= 0)
            limit(web->next_at(nms));
#endif
        if (companion.next_at() >= 0)
            limit(companion.next_at());
        if (bt && bt->up() && bt_link.next_at(nms) >= 0)
            limit(bt_link.next_at(nms));
        if (bt_cover && bt->up() && bt_cover->next_at(nms) >= 0)
            limit(bt_cover->next_at(nms));
        if (late.next_at() >= 0)
            limit(late.next_at());
        if (lib_watch.next_at() >= 0)
            limit(lib_watch.next_at());
#if FD_DEVCTL
        if (devctl.next_at() >= 0)
            limit(devctl.next_at());
#endif
#ifdef FD_BOARD_PB
        if (ctl.next_at() >= 0)
            limit(ctl.next_at());
        if (ctl_retry >= 0)
            limit(ctl_retry);
        if (guard.next_at() >= 0)
            limit(guard.next_at());
        if (flow.next_at() >= 0)
            limit(flow.next_at());
#endif
        if (sleep_loop && sleep_loop->busy())
            limit(nms + 20);
        if constexpr (board::kCpuBoost)
            if (boost.next_at() >= 0)
                limit(boost.next_at());
        if (gpu_floor.next_at() >= 0)
            limit(gpu_floor.next_at());
#ifdef FD_SCREEN_OFF_IDLE
        if (low && low->next_at() >= 0)
            limit(low->next_at());
#endif
#ifdef FD_BOARD_PB
        if (wl_fd >= 0) {
            p.flush();
            if (p.blocked() != wl_out) {
                wl_out = p.blocked();
                epoll_event e{};
                e.events = EPOLLIN | (wl_out ? EPOLLOUT : 0);
                e.data.fd = wl_fd;
                epoll_ctl(ep, EPOLL_CTL_MOD, wl_fd, &e);
            }
        }
#endif
        epoll_event ev[8];
        prof::ev_close();
        if constexpr (board::kUiRt)
            rt.wait_in(now_ns());
        int n = epoll_wait(ep, ev, 8, timeout);
        rt.wait_out();
        now = now_ns();
        nms = now / 1000000;
        app.wake_at(now);
#ifdef FD_SCREEN_OFF_IDLE
        for (int i = 0; low && engine && i < n; i++)
            if (ev[i].data.fd == engine->event_fd()) {
                uint64_t x;
                ssize_t r = read(ev[i].data.fd, &x, sizeof x);
                (void)r;
                low->idle(idle_facts(), nms);
                break;
            }
#endif
        prof::ev_open_at(now);
        bool frame = false, lost = false;
        for (int i = 0; i < n; i++) {
            int fd = ev[i].data.fd;
            prof::Source psrc(prof::g_on ? prof_src(fd) : prof::kSrcs);
            if (fd == sfd) {
                signalfd_siginfo si;
                if (read(sfd, &si, sizeof si) == sizeof si) {
                    if (si.ssi_signo == SIGUSR1) {
                        frame_dump(p, app, hid, dirs.run + "/funeos.fb", dirs.run + "/funeos.state", 0644);
#ifdef FD_GL
                        if constexpr (board::kGlLoss == board::GlLoss::End)
                            if (log_info_on()) {
                                int64_t t0 = now_ns();
                                Buffer scan;
                                Surface so = scan.surface();
                                uint32_t seq = 0, after = 0;
                                int front = 0;
                                bool got = false;
                                for (int k = 0; k < 3 && !(got && after == seq); k++) {
                                    uint32_t sq = 0;
                                    Presenter::S s = p.shown(&sq);
                                    if (!s.px)
                                        break;
                                    for (int y = 0; y < so.h; y++)
                                        copy_px(so.row(y), s.row(y), so.w);
                                    auto lk = p.scan_lock();
                                    front = p.scan_front(&after);
                                    seq = sq;
                                    got = true;
                                }
                                if (got) {
                                    bool trail = after != seq || seq != p.posted_seq();
                                    black_secrets(so, app, hid, trail);
                                    write_atomic(dirs.run + "/funeos.scan", scan.pix.data(),
                                                 scan.pix.size() * sizeof(Pix), "", 0600);
                                    log_info("funeos: scan dump seq %u %s%s%s in %lld ms\n", seq,
                                             front >= 2 ? "gpu" : "cpu", after == seq ? "" : " torn",
                                             trail ? " blacked" : "", (long long)((now_ns() - t0) / 1000000));
                                }
                            }
                        if (log_info_on() && FD_DEV_FLAG(dev_dir, "slotdump"))
                            app.slot_dump(dirs.run);
#endif
                    } else if (si.ssi_signo == SIGHUP) {
#if FD_NET
                        if (net)
                            net->reload();
#endif
                        bool flushed = st.all.hup(debug_log);
#if FD_NET
                        if (svc)
                            svc->set_debug(log_info_on());
                        scrob_dev();
#endif
#if FD_WEB_HOOKS
                        app.web_hooks(read_small(dev_dir + "/web"), nms);
#endif
                        printf("funeos: debug log %s\n", log_info_on() ? "on" : "off");
                        prof_on();
                        if constexpr (board::kUiRt)
                            rt.hup(FD_DEV_FLAG(dev_dir, "rtspin"));
                        rate_drop();
                        full_gen();
                        prep_cut();
#if FD_DEVCTL
                        panel_gamma.dev(dev_dir + "/panelgain");
                        bool step = access((dev_dir + "/stepclock").c_str(), F_OK) == 0;
                        if (step != app.step_flag()) {
                            app.set_step_flag(step);
                            printf("funeos: step clock %s\n", step ? "on" : "off");
                        }
                        bool check = access((dev_dir + "/movecheck").c_str(), F_OK) == 0;
                        if (check != app.movecheck()) {
                            app.set_movecheck(check);
                            printf("funeos: move table check %s\n", check ? "on" : "off");
                        }
                        bool collide = access((dev_dir + "/savercollide").c_str(), F_OK) == 0;
                        if (collide != app.saver_collide()) {
                            app.saver_collide(collide);
                            printf("funeos: saver collide %s\n", collide ? "on" : "off");
                        }
                        bool tally = access((dev_dir + "/warptally").c_str(), F_OK) == 0;
                        if (tally != app.warptally()) {
                            app.set_warptally(tally);
                            log_info("funeos: warp tally %s\n", tally ? "on" : "off");
                        }
                        bool all = access((dev_dir + "/profall").c_str(), F_OK) == 0;
                        std::string labels = log_info_on() ? read_small(dev_dir + "/proflabels") : std::string();
                        if (all != st.all.on) {
                            st.all.set(all);
                            log_info("funeos: prof all %s\n", all ? "on" : "off");
                        }
                        if (st.all.set_labels(labels)) {
                            std::string ls;
                            for (const std::string& w : st.all.labels)
                                ls += (ls.empty() ? "" : " ") + w;
                            log_info("funeos: prof labels %s\n", ls.empty() ? "off" : ls.c_str());
                        }
#endif
                        if (!flushed && st.all.active())
                            log_info("funeos: prof-all flushed 0\n");
#if FD_DEVCTL
                        bool warm = access((dev_dir + "/noleavewarm").c_str(), F_OK) != 0;
                        if (warm != app.leave_warm()) {
                            app.set_leave_warm(warm);
                            log_info("funeos: leave warm %s\n", warm ? "on" : "off");
                        }
                        if constexpr (board::kStartPostpone) {
                            bool on = access((dev_dir + "/nopostpone").c_str(), F_OK) != 0;
                            if (on != app.postpone()) {
                                app.set_postpone(on);
                                log_info("funeos: nopostpone %d\n", !on);
                            }
                        }
                        bool head = access((dev_dir + "/nohead").c_str(), F_OK) != 0;
                        if (head != player.head()) {
                            player.set_head(head);
                            log_info("funeos: nohead %d\n", !head);
                        }
                        bool res = log_info_on() && access((dev_dir + "/memres").c_str(), F_OK) == 0;
                        if (res != memres.on()) {
                            memres.set_on(res);
                            log_info("funeos: memres %s\n", res ? "on" : "off");
                        }
#endif
#if FD_DEVCTL
                        bool want_drag = access(drag_path.c_str(), F_OK) == 0;
                        if (want_drag && drag.fd < 0 && drag.open_fifo(drag_path)) {
                            watch(drag.fd);
                        } else if (!want_drag && drag.fd >= 0) {
                            epoll_ctl(ep, EPOLL_CTL_DEL, drag.fd, nullptr);
                            drag.close_fifo();
                            drag.release();
                        }
                        walk.film(film_path);
                        bool want_walk = access(walk_path.c_str(), F_OK) == 0;
                        if (want_walk && !walk.live && cycles > 0)
                            walk.refuse(0, "a FUNEOS_AUTO script runs");
                        else if (want_walk && !walk.live)
                            walk.start(walk_path, nms);
                        else if (!want_walk && walk.live)
                            walk.stop(nms, "dev/walk removed");
                        if (devctl.flag())
                            watch(devctl.fd());
#endif
                    } else if (si.ssi_signo == SIGUSR2) {
                        memres.ask(nms);
                    } else if (si.ssi_signo == SIGCHLD) {
                        if (sys)
                            sys->on_child();
#if FD_NET
                        if (svc)
                            svc->on_child();
                        if (web)
                            web->on_child(nms);
#endif
                    } else {
                        if (si.ssi_signo == SIGTERM)
                            mk.stop();
                        running = false;
                    }
                }
            } else if (fd == tfd) {
                uint64_t x;
                if (read(tfd, &x, sizeof x) > 0)
                    frame = true;
                armed = false;
#ifdef FD_BOARD_PB
            } else if (fd == wl_fd) {
                if (ev[i].events & (EPOLLIN | EPOLLERR | EPOLLHUP))
                    p.pump();
            } else if (fd == in.pad_watch()) {
                int pad = in.pad_rescan(nms);
                if (pad >= 0)
                    watch(pad);
#endif
            } else if (fd == lib_watch.fd()) {
                lib_watch.read(nms);
#if FD_DEVCTL
            } else if (fd == devctl.fd()) {
                int c = devctl.accept(nms);
                if (c >= 0)
                    watch(c);
            } else if (devctl.owns(fd)) {
                devctl.read(fd, nms);
#endif
#ifdef FD_BOARD_PB
            } else if (fd == ctl.fd()) {
                int c = ctl.accept(nms);
                if (c >= 0)
                    watch(c);
            } else if (ctl.owns(fd)) {
                CtlReq q;
                if (ctl.read(fd, nms, q) && !ctl.reply(fd, flow.ctl(q, nms)))
                    flow.reply_lost();
            } else if (fd == guard.fd()) {
                guard.read(nms);
#endif
            } else if (fd == p.event_fd()) {
                uint64_t x;
                if (read(fd, &x, sizeof x) > 0)
                    want_frame = true;
#ifdef FD_BOARD_PB
                in.pad_frame_done(nms);
#endif
#if defined(FD_ALSA) && defined(FD_BOARD_PB)
            } else if (host_vol && fd == host_vol->fd()) {
                if (host_vol->pump())
                    player.host_volume(host_vol->percent());
#endif
#ifdef FD_SCREEN_OFF_IDLE
            } else if (low && engine && fd == engine->event_fd()) {
                low->idle(idle_facts(), nms);
#endif
            } else if ((engine && fd == engine->event_fd()) || fd == player.build_fd()) {
                uint64_t x;
                ssize_t r = read(fd, &x, sizeof x);
                (void)r;
            } else if (fd == hfd) {
                uint64_t x;
                if (read(hfd, &x, sizeof x) > 0) {
                    mk.heartbeat(nms);
                    app.zone_tick(nms);
                    net_clock.set_zone(playlog.has_zone(), playlog.zone_s());
#if FD_NET
                    if (int64_t ws = net_clock.wall_target((int64_t)time(nullptr)); ws >= 0)
                        app.sntp_clock(ws, playlog.zone_s(), nms);
                    else if (playlog.has_zone() && net_clock.agreed_s() >= 0)
                        app.clock_agreed();
                    if (svc)
                        svc->set_clock(net_clock.tls_now() * 1000, (uint8_t)net_clock.source(),
                                       net_clock.anchor_s());
#endif
                    if constexpr (mem::kChargeCopies)
                        app.copies_beat();
                    if constexpr (board::kMem.ledger)
                        mem::g_rings.store(size_t(stream_pool.mapped()) * fa::kPoolChunk, std::memory_order_relaxed);
                    if (gate.tick(clock_ms(MemGate::kClock), mk.healthy())) {
                        gate_exit = true;
                        running = false;
                    }
                    if constexpr (board::kHosted)
                        if (nms - mount_at >= 60000) {
                            mount_at = nms;
                            mount_poll();
                        }
                    if constexpr (board::kMem.ledger)
                        if (mem::ten_s_beat()) {
                            mem::line(engine ? engine->read_calls() : 0);
                            if (log_info_on() && mem::g_beats % 30 == 0)
                                log_info("funeos: mem sizes %s; glyphs %zu in %zu kB, scaled %zu in %zu kB; "
                                         "searches %zu in %zu kB; %s; remote rows %zu; persist queue %zu\n",
                                         tiles.sizes().c_str(), fonts.plain_count(), fonts.plain_bytes() / 1024,
                                         fonts.scaled_count(), fonts.scaled_bytes() / 1024, app.searches_cached(),
                                         app.search_cache_bytes() / 1024, art.sizes().c_str(),
                                         player.remote().live(), persist.queued());
                        }
                }
                if (bt && bt->up()) {
                    int afd = bt_link.tick();
                    if (afd >= 0)
                        watch(afd);
                }
                if (jack.reread())
                    jack_change(nms);
                jack_watch();
                if (engine && engine->xruns() != xruns_seen) {
                    xruns_seen = engine->xruns();
                    printf("funeos: xruns %u\n", xruns_seen);
                }
                for (int t = 0; engine && t < 4; t++) {
                    uint32_t late = engine->wait_stats(fa::EngineThread(t)).late;
                    if (late != late_seen[t]) {
                        late_seen[t] = late;
                        printf("funeos: engine late wakes %s %u\n", kThreadNames[t], late);
                    }
                }
                if (fa::FullGenProbe fg; engine && log_info_on()) {
                    uint32_t fs = engine->full_gen_probe(fg);
                    if (fs != fullgen_seen) {
                        fullgen_seen = fs;
                        log_info("funeos: decode fullgen old %u cur %u, first %u ms put %u play %u full %d nice %d, "
                                 "last put %u play %u full %d nice %d\n",
                                 fg.old_fails, fg.cur_fails, fg.first_ms, fg.first_put, fg.first_play, fg.first_full,
                                 fg.first_nice, fg.last_put, fg.last_play, fg.last_full, fg.last_nice);
                    }
                }
                if (engine && log_info_on() && engine->catchups() != catchups_seen) {
                    catchups_seen = engine->catchups();
                    uint32_t low = engine->take_catchup_low_ms();
                    if (low != UINT32_MAX)
                        log_info("funeos: decode catch up %u, lowest ring %u ms\n", catchups_seen, low);
                }
                if (uint32_t w = engine ? engine->refills() : 0; log_info_on() && w >> 16 != refills_seen) {
                    refills_seen = w >> 16;
                    log_info("funeos: decode refilled %u, %u ms at -5\n", refills_seen, w & 0xffff);
                }
                if constexpr (board::kUiRt)
                    rt.beat(now);
                if (fa::StartStat st = engine ? engine->start_stat() : fa::StartStat{};
                    log_info_on() && st.count != starts_seen) {
                    starts_seen = st.count;
                    log_info("funeos: decode start %u Hz cost %u.%02u %% unit %u.%u ms, %s\n", st.rate, st.cost / 100,
                             st.cost % 100, st.unit_us / 1000, st.unit_us % 1000 / 100,
                             st.up ? "nice 10 at the high mark" : "nice -5 to a full ring");
                }
                if (engine && log_info_on()) {
                    std::vector<fa::StreamStat> ss = engine->streams();
                    for (; streams_seen < ss.size(); streams_seen++) {
                        const fa::StreamStat& s = ss[streams_seen];
                        log_info("funeos: stream %u Hz %.1f s closed, %u ms open with an empty ring, waits and timeouts "
                                 "output %u %u decode %u %u mixer %u %u live %u %u\n",
                                 s.fmt.rate, s.seconds, s.empty_ms, s.waits[0], s.timeouts[0], s.waits[1], s.timeouts[1],
                                 s.waits[2], s.timeouts[2], s.waits[3], s.timeouts[3]);
                    }
                }
                if (player.volume() != volume_seen) {
                    volume_seen = player.volume();
                    log_event("funeos: volume %d\n", volume_seen);
                }
            } else if (fd == jack.fd()) {
                if (jack.handle())
                    jack_change(nms);
                jack_watch();
            } else if (fd == library.event_fd()) {
                rt.give();
                std::vector<uint32_t> newest;
                std::shared_ptr<const Folders> folders;
                AlbumMoves moves;
                IdMoves ids;
                std::vector<std::string> not_read;
                std::shared_ptr<const SearchIndex> search;
                std::shared_ptr<const KeyTable> ktab;
                std::shared_ptr<const AlbumArtistList> artists;
                CardView cv;
                std::shared_ptr<const Snapshot> snap =
                    library.take(&newest, &folders, &moves, &search, &cv, &ids, &not_read, &ktab, &artists);
                if (snap && cv.gen == cv.latest) {
                    log_event("funeos: library snapshot %u tracks %u albums %u artists%s%s at %lld ms\n", snap->tracks(),
                              snap->albums(), snap->artists(), cv.dir.empty() ? "" : ", ", cv.dir.c_str(),
                              (long long)nms);
                    fonts.set_copy_card(cv.dir);
                    app.set_library(snap, std::move(newest), std::move(folders), moves, std::move(search), cv, ids,
                                    std::move(not_read), std::move(ktab));
                } else if (snap) {
                    log_event("funeos: library snapshot of card %u dropped, card %u requested\n", cv.gen, cv.latest);
                } else if (search) {
                    app.set_search_index(std::move(search));
                }
                if (artists && (!snap || cv.gen == cv.latest))
                    app.set_artist_list(std::move(artists));
                ArtistKeys keys;
                if (library.take_done(keys))
                    art.prune(std::move(keys));
                if (std::shared_ptr<const Snapshot> in = library.take_area())
                    art.area_lib(std::move(in));
                if (std::shared_ptr<const PlaylistSet> pl = library.take_playlists()) {
                    log_event("funeos: %zu playlists\n", pl->lists.size());
                    app.set_playlists(pl);
                }
                if (std::shared_ptr<const std::vector<std::string>> eq = library.take_eq_files())
                    app.eq_store().set_found(*eq);
#ifdef FD_READER
            } else if (fd == books.event_fd()) {
                app.read_news(nms);
#endif
            } else if (fd == app.search_fd()) {
                app.search_poll(nms);
            } else if (fd == fonts.event_fd()) {
                if (fonts.pump())
                    app.fonts_ready();
            } else if (fd == art.event_fd()) {
                if (tiles.pump())
                    app.art_ready();
#if FD_NET
                ImportDone imp;
                while (art.take_import(imp))
                    if (svc && !imp.unit)
                        svc->art_imported(imp.id, imp.ref, imp.code);
                    else if (fetch && imp.unit)
                        fetch->import_done(imp);
#endif
                FileRead fr;
                while (art.take_file(fr))
                    if (fr.path == favs.file())
                        favs.loaded(fr.status, fr.bytes, fr.left);
                    else if (fr.path == dislikes.file())
                        dislikes.loaded(fr.status, fr.bytes, fr.left);
                    else
                        app.file_read(fr);
                if (bt_cover) {
                    bt_cover->art_event();
                    GetDone gd;
                    while (art.take_get(GetOwner::Bt, gd))
                        bt_cover->got(gd, nms);
                }
                companion.art_done(nms);
#if FD_NET
            } else if (svc && svc->owns(fd)) {
            } else if (scrob && fd == scrob->event_fd()) {
                scrob->drain();
                scrob_woke = true;
            } else if (sign && fd == sign->event_fd()) {
                sign->drain();
                sign_woke = true;
            } else if (fetch && fd == fetch->event_fd()) {
                fetch->drain();
                fetch_woke = true;
            } else if (find && fd == find->event_fd()) {
                find->drain();
                find_woke = true;
#endif
            } else if (sys && fd == sys->fd()) {
                sys->on_uevent();
            } else if (host_power && fd == host_power->fd()) {
                if (host_power->drain(nms))
                    app.set_powered(host_power->powered());
            } else if (relay_watched && fd == relay.event_fd()) {
                uac.on_event(nms);
            } else if (wifi && fd == wifi->event_fd()) {
                WifiModel m;
                if (wifi->take(m)) {
                    app.wifi_model(m, nms);
                    wifi_join = (m.starting || m.up) && m.ip.empty();
                    wifi_end = m.ip.empty() ? "wifi down" : "lease";
                }
            } else if (bt && fd == bt->event_fd()) {
                BtModel m;
                bool pos_only = false;
                if (bt->take(m, &pos_only)) {
                    bt_link.on_model(m, nms);
                    if (bt_cover)
                        bt_cover->set_model(m, art);
                    app.bt_model(m, nms, pos_only);
                    if (m.up != bt_up || m.off != bt_off) {
                        bt_up = m.up;
                        bt_off = m.off;
                        log_event("funeos: bluetooth %s, role %s\n", m.off ? "off" : m.up ? "up" : "down",
                                m.role == BtRole::Receiver ? "receiver" : "headphones");
                    }
                }
                BtEvent be;
                while (bt->take(be)) {
                    if (be.type == BtEvent::Suspended && sleep_run)
                        sleep_run->bt_suspended(be.volume != 0);
                    if (companion_route(be, companion, app, nms))
                        continue;
                    if (be.type == BtEvent::Volume)
                        app.volume_sync();
                    bt_link.on_event(be, nms);
                    if (be.type != BtEvent::Volume || bt_link.bt_audio())
                        app.bt_event(be, nms);
                }
            } else if (fd == link_dev) {
                int c = accept4(link_dev, nullptr, nullptr, SOCK_CLOEXEC);
                if (c >= 0 && app.prefs().companion)
                    close(c);
                else if (c >= 0)
                    companion.open(c, kLinkDevDevice, false, nms);
            } else if (companion.owns(fd)) {
                companion.ready(fd);
#if FD_NET
            } else if (web && fd == web->ctl_fd()) {
                web->ctl_read(nms);
#endif
            } else if (sleep_run && fd == sleep_run->event_fd()) {
#ifdef FD_SCREEN_OFF_IDLE
            } else if (low && fd == low->event_fd()) {
                low->drain(nms);
#endif
            } else if (bt_art && fd == bt_art->event_fd()) {
                BtArtEvent ae;
                while (bt_art->take(ae))
                    app.phone_art(std::move(ae));
            } else if (bt_cover && fd == bt_cover->event_fd()) {
                bt_cover->events();
#if FD_DEVCTL
            } else if (drag.fd >= 0 && fd == drag.fd) {
                drag.read_fifo();
#endif
            } else if (late.fd() >= 0 && fd == late.fd()) {
                late.read();
            } else {
#if FD_DEVCTL
                size_t had = evs.size();
#endif
                bool ok = in.read(fd, evs);
#if FD_DEVCTL
                if (film)
                    walk.film_drop(evs, had);
                if (evs.size() > had)
                    walk.input(nms);
#endif
                if (!ok) {
                    epoll_ctl(ep, EPOLL_CTL_DEL, fd, nullptr);
                    if (in.drop(fd) && !film)
                        lost = true;
                    bt_link.dropped(fd);
                }
            }
        }
        if (sys) {
            UsbDacState us;
            us.configured = sys->usb_configured();
            us.up = sys->usb_audio();
            us.failed = sys->usb_failed();
            us.live = uac.live();
            us.feeding = uac.feeding();
            us.dop = uac.dop();
            us.rate = uac.rate();
            app.set_usb_dac(us);
        }
        if (bt && bt->up()) {
            bool ps = prof::src_begin(prof::Bt);
            bt_link.set_wired(app.bt_wired(), nms);
            bt_link.set_transport_blocked(app.dac_held());
            if (bt_cover) {
                bt_cover->set_sink(bt_link.sink());
                if (tiles.dropped() != bt_tile_drops) {
                    bt_tile_drops = tiles.dropped();
                    bt_cover->art_event();
                }
                if (bt_cover->due(player.track(), player.next_track(), nms)) {
                    BtCoverRow cur = bt_cover_row(player.track(), true), next;
                    if (cur.ready)
                        next = bt_cover_row(player.next_track(), false);
                    bt_cover->ask(cur, cur.ready ? &next : nullptr, art, nms);
                }
                bt_link.set_cover(bt_cover->shown());
            }
            bt_link.poll(nms);
            app.set_bt_sending(bt_link.sending());
            app.set_bt_holding(bt_link.holding());
            app.set_bt_headset(bt_link.headset_device());
            app.set_phone_paused(bt_link.paused_at());
            prof::src_end(ps);
        }
#ifdef FD_BOARD_PB
        if (wl_fd >= 0) {
#if FD_DEVCTL
            size_t had = evs.size();
#endif
            bool wl_cut = false;
            if (p.take_touch(wl_touch))
                for (const WlTouch& t : wl_touch)
                    wl_cut = in.host_touch(t, evs) || wl_cut;
#if FD_DEVCTL
            if (film)
                walk.film_drop(evs, had);
            else if (wl_cut)
                app.touch_lost(nms);
            if (evs.size() > had)
                walk.input(nms);
#else
            if (wl_cut)
                app.touch_lost(nms);
#endif
            if (p.background() != app.background()) {
                flow.edge(p.background(), nms);
                app.set_background(p.background(), nms);
                if (!app.background()) {
                    mount_poll();
                    lib_watch.activation(nms);
                    want_frame = true;
                }
            }
            if (flow.overlay_on() && !p.wl().layer_shown())
                flow.mini_hide();
            if (p.lost() || p.closed())
                running = false;
        }
        flow.after_reply(nms);
        flow.pick(app.take_keep(), nms);
        if (app.take_mini_close())
            flow.mini_close(nms);
        if (app.take_mini_hide())
            flow.mini_hide();
        int leave_st = 0;
        pid_t lp = flow.leave_pid();
        if (lp > 0 && waitpid(lp, &leave_st, WNOHANG) == lp)
            flow.child(lp, leave_st);
        flow.reap();
        flow.tick(nms);
        if (flow.exit_wanted())
            running = false;
        if (guard.starts() != guard_starts) {
            guard_starts = guard.starts();
            if (guard.fd() >= 0)
                watch(guard.fd());
        }
        ctl.expire(nms, [&](int cfd) {
            CtlReq q;
            if (ctl.read(cfd, nms, q) && !ctl.reply(cfd, flow.ctl(q, nms)))
                flow.reply_lost();
        });
        if (ctl_retry >= 0 && nms >= ctl_retry) {
            ctl_retry = nms + kCtlRetryMs;
            if (ctl.open(dirs.run, ctl_err)) {
                ctl_retry = -1;
                watch(ctl.fd());
            }
        }
        if (bt_was_open && !app.bt_open())
            bt_background();
        bt_was_open = app.bt_open();
        in.set_gate(p.activated() && !p.background(), flow.overlay_on(), nms);
#endif
#if FD_DEVCTL
        devctl.expire(nms);
#endif
        if (lib_watch.on()) {
            std::vector<std::string> changed;
            bool all = false;
            if (lib_watch.take(changed, all, nms)) {
                rd.mtp_paths(changed, all);
                if constexpr (board::kHosted)
                    if (all)
                        mount_poll();
            }
        }
        app.set_idle_hold(uac.live() || (sys && sys->external_power()));
#if FD_NET
        app.set_download_hold(svc && svc->download_hold(nms));
#endif
        app.set_quiet_hold(uac.live());
        if (sys && sys->mtp_seen() != mtp_seen) {
            mtp_seen = sys->mtp_seen();
            app.quiet_input(nms);
        }
        if (host_power && host_power->poll(nms))
            app.set_powered(host_power->powered());
        if (bt)
            app.set_con_active(bt->con_working(), bt->con_busy());
        in.set_remote(app.prefs().remote);
        remote_sw.set(app.prefs().remote);
        bool ps = prof::src_begin(prof::Input);
#if FD_DEVCTL
        devctl.cut(nms, evs);
#endif
#if FD_DEVCTL
        size_t ticked = evs.size();
#endif
        in.tick(nms, evs);
#if FD_DEVCTL
        if (film)
            walk.film_drop(evs, ticked);
        while (next_step < script.size() && nms >= start_ms + script[next_step].at) {
            size_t at = evs.size();
            apply_step(script[next_step], nms, app, evs);
            if (walk.live && (script[next_step].what == RDown || script[next_step].what == RUp))
                walk.down = script[next_step].what == RDown;
            for (; at < evs.size(); at++)
                evs[at].ns = now;
            if (log_info_on())
                log_info("funeos: auto step %zu kind %d at %d ms, %s\n", next_step, script[next_step].what,
                         script[next_step].at, stats_label(app, nms).c_str());
            next_step++;
        }
        walk.tick(nms);
        Event drag_ev{Ev::TouchMove};
        if (drag.live && drag.take(frames_drawn, nms, p.period_ms(), drag_ev)) {
            drag_ev.ns = now;
            evs.push_back(drag_ev);
        }
#endif
        uint32_t raw_faults = library.scan_raw_faults();
        bool scans = library.scanning();
        if (scan_was && !scans)
            art.memory_freed();
        scan_was = scans;
        app.set_scan(scans, library.found(), library.requested(), library.scan_done(), library.scan_status(),
                     library.scan_ok(), library.scan_not_read(), library.scan_fails(), raw_faults,
                     raw_faults ? library.scan_card() : std::string());
        app.set_join_over(library.join_over());
        if constexpr (board::kPlayerPkg)
            app.set_unit_low(library.store().unit_low(), nms);
        if (sys) {
            player.set_card_ready(sys->sd_state() == SdState::Mounted);
            card_up = sys->sd_state() == SdState::Mounted;
            bool fixing = sys->card_run() && sys->card_run_record().step == RunStep::Repair;
            if (*board::kUserArea && !card_up.load() && (fixing || !sys->card_changing()) && !library.card_gen())
                library.card({});
            mtp_up = sys->usb_mtp_up();
            if constexpr (board::kArtPreload)
                app.set_preload_facts({sys->cable(), mtp_up.load(), uac.live() || sys->usb_audio()});
        }
        app.drain(nms);
#ifdef FD_BOARD_A105
        if (gpt_again.load() && !card_up.load()) {
            gpt_again = false;
            gpt_carded = false;
        }
        if (!gpt_carded && card_up.load() && !disk_id.empty()) {
            gpt_carded = true;
            std::string dst = dirs.root + "/" + kCardDir + "/a105-gpt/" + disk_id;
            persist.call(dst, [&persist, dst, src = dirs.data + "/setup"] {
                std::string kept;
                for (auto& f : setup_files(src)) {
                    std::string at = dst + "/" + f.first;
                    struct stat st;
                    if (stat(at.c_str(), &st) != 0) {
                        if (errno == ENOENT)
                            persist.write(at, std::move(f.second), "", 0644, WriteForm::Synced);
                        else
                            fprintf(stderr, "funeos: %s did not read: %s\n", at.c_str(), strerror(errno));
                        continue;
                    }
                    if (st.st_size == 0) {
                        persist.write(at, std::move(f.second), "", 0644, WriteForm::Synced);
                        continue;
                    }
                    if ((size_t)st.st_size == f.second.size()) {
                        std::vector<uint8_t> have;
                        errno = 0;
                        if (!read_file(at, have, f.second.size())) {
                            const char* why = errno ? strerror(errno) : "changed while read";
                            fprintf(stderr, "funeos: %s did not read: %s\n", at.c_str(), why);
                            continue;
                        }
                        if (have == f.second)
                            continue;
                    }
                    if (f.first == kSetupFiles[2])
                        persist.write(at, std::move(f.second), "", 0644, WriteForm::Synced);
                    else
                        kept += (kept.empty() ? "" : ", ") + f.first;
                }
                if (!kept.empty())
                    fprintf(stderr, "funeos: %s holds another table than the unit's original (%s), left as is\n",
                            dst.c_str(), kept.c_str());
            }, [&gpt_again] { gpt_again = true; });
        }
#endif
#if FD_DEVCTL
        devctl.gate(evs, nms);
#endif
#if defined(FD_DRM) || defined(FD_GL)
        if (!evs.empty() && blind_now(nms)) {
            for (const Event& e : evs)
                if (e.kind == Ev::PowerHold)
                    app.undo_lyrics_hold(e.ms);
#if FD_DEVCTL
            size_t had = evs.size();
#endif
            dropped += drop_presses(evs);
#if FD_DEVCTL
            if (evs.size() < had)
                devctl.blind(nms);
#endif
        }
#endif
        boost_keys(boost, evs, nms);
        bool input_pass = board::kBoostMotionOnly && !evs.empty();
        if constexpr (board::kBoostMovesOnly) {
            int64_t ahead = app.lyric_boost_at(), start = app.saver_boost_at();
            if ((ahead >= 0 && nms >= ahead) || (start >= 0 && nms >= start))
                boost.tick(nms, true);
        }
        for (const Event& e : evs) {
            int64_t t = e.ns >= 0 ? e.ns : e.ms * 1000000;
#if FD_DEVCTL
            if (!devctl.admit(e, nms))
                continue;
            if (e.kind == Ev::TouchUp)
                devctl.hit(false, nms, frames_drawn);
#endif
            bool quiet = false;
            if (e.kind == Ev::MediaPlay || e.kind == Ev::MediaPause) {
                app.media_key(e, nms);
            } else {
                app.event(e, nms);
                quiet = app.input_quiet();
            }
            if (!quiet)
                input_ns = input_ns < 0 ? t : std::min(input_ns, t);
#if FD_DEVCTL
            if (e.kind == Ev::TouchDown)
                devctl.hit(true, nms, frames_drawn);
            devctl.key(e, nms, frames_drawn);
#endif
        }
        evs.clear();
        if (lost)
            app.touch_lost(nms);
#if FD_NET
        if (svc)
            for (const SvcReport& r : svc->take_reports())
                app.svc_report(r.id, r.stream, r.report);
#endif
        prof::src_end(ps);
#if FD_DEVCTL
        if constexpr (board::kMem.ledger) {
            if (mem::g_fill && fill_ready(app, tiles)) {
                mem::g_fill = false;
                mem::g_filling = true;
                mem::g_fill_at = nms;
                CapFill f = fill_caps(app, tiles, fonts);
                log_info("funeos: mem fill %zu tile asks, cover %lld B, %zu glyph runs in %lld ms, %zu searches\n",
                         f.tiles, (long long)f.cover, f.runs, (long long)f.glyph_ms, f.searches);
            }
            if (mem::g_filling && fill_done(app, tiles)) {
                mem::g_filling = false;
                log_info("%s", fill_done_line(nms - mem::g_fill_at, app, tiles, fonts).c_str());
            }
        }
#endif
        ps = prof::src_begin(prof::Timer);
#ifdef FD_SCREEN_OFF_IDLE
        if (input_pass && app.animating() && app.motion_term() && !(low && low->hold()))
            boost.tick(nms, true);
#else
        if (input_pass && app.animating() && app.motion_term())
            boost.tick(nms, true);
#endif
#if FD_DEVCTL
        app.hold_np_return(walk.live || walk.filming());
#endif
        app.tick(nms);
#if FD_DEVCTL
        if (devctl.armed()) {
#if defined(FD_DRM) || defined(FD_GL)
            devctl.pass(nms, frames_drawn, blind_now(nms));
#else
            devctl.pass(nms, frames_drawn, false);
#endif
        }
#endif
        if (!dev_play.empty() && app.play_file(dev_play))
            dev_play.clear();
        if constexpr (board::kArtAskedFirst)
            art.set_screen(app.screen_on());
        prof::src_end(ps);
        ps = prof::src_begin(prof::Link);
        if (phone_hub) {
            phone_hub->set_paused(!player.playing() && !player.buffering(), nms);
            phone_hub->set_screen_off(!app.screen_on());
        }
        if constexpr (board::kRadioNoCoex) {
            bool scan = wifi_join && !player.playing() && !player.buffering();
            if (bt && scan != bt_scan) {
                bt_scan = scan;
                BtCommand c;
                c.type = BtCommand::WifiScan;
                c.n = scan ? 1 : 0;
                c.value = scan ? "" : wifi_join ? "playing" : wifi_end;
                bt->post(c);
            }
        }
#if FD_NET
        if (web) {
            web->tick(app.web_want(), nms);
            web->model(web_model);
            app.set_web_model(web_model, nms);
            if (app.web_mark() != web_mark) {
                std::string f = dirs.run + "/funeos.web";
                if (!web_mark ? write_atomic(f, "", 0) : (unlink(f.c_str()) == 0 || errno == ENOENT)) {
                    web_mark = !web_mark;
                    web_mark_said = false;
                } else if (!web_mark_said) {
                    web_mark_said = true;
                    fprintf(stderr, "funeos: %s not %s\n", f.c_str(), web_mark ? "removed" : "written");
                }
            }
        }
#endif
        companion.poll(nms);
#if FD_NET
        if (scrob && (scrob_woke || nms >= scrob_next)) {
            scrob_woke = false;
            bool ring = !engine || !player.playing() || engine->ring_raised();
            ScrobFacts facts = scrob_facts(app, companion, net.get(), sys.get(), nms, ring);
            facts.fetch = fetch && fetch->wake_wants();
            facts.clock_off = net_clock.sntp_off(facts.wall);
            facts.clock_owed = net_clock.wall_target(facts.wall) >= 0 && !app.sntp_failing();
            scrob->tick(nms, facts);
            int64_t d = scrob->due(nms);
            scrob_next = std::min(d >= 0 ? d : INT64_MAX, nms + kScrobPollMs);
            scrob_viewed = false;
        }
        if (sign) {
            ScrobSignFacts sgf = scrob_sign_facts(app, net.get());
            if (sign_woke || sign->kicked() || nms >= sign_next || sgf != sign_facts) {
                sign_woke = false;
                sign_facts = sgf;
                sign->tick(nms, sgf);
                int64_t d = sign->due(nms);
                sign_next = d >= 0 ? d : INT64_MAX;
                scrob_viewed = false;
            }
        }
        if (scrob && sign && !scrob_viewed) {
            scrob_viewed = true;
            ScrobView sv = scrob_ui_view(*scrob, *sign, sign_facts.up);
            sign_web->note(sv);
            app.set_scrob_view(sv, nms);
            companion.scrob_web(nms);
        }
        if (fetch && (fetch_woke || fetch->kicked() || nms >= fetch_next)) {
            fetch_woke = false;
            bool ring = !engine || !player.playing() || engine->ring_raised();
            fetch->tick(nms, fetch_facts(app, companion, net.get(), sys.get(), nms, ring, player.playing()));
            scrob->set_fetch(fetch->wake_wants());
            int64_t d = fetch->due(nms);
            fetch_next = std::min(d >= 0 ? d : INT64_MAX, nms + kFetchPollMs);
        }
        if (find && (find_woke || find->kicked() || nms >= find_next)) {
            find_woke = false;
            bool ring = !engine || !player.playing() || engine->ring_raised();
            find->tick(nms, find_facts(app, net.get(), nms, ring));
            app.set_find_view(find->view(), nms);
            int64_t d = find->due(nms);
            find_next = d >= 0 ? d : nms + kFetchPollMs;
        }
#endif
        prof::src_end(ps);
        if (nms >= log_at) {
            log_rotate(kLogCap);
            log_at = nms + 5000;
        }
        if (bt_art) {
            ps = prof::src_begin(prof::Art);
            bt_art->want(app.art_target());
            prof::src_end(ps);
        }
        if (sys && engine) {
            uac.tick(sys->usb_audio() && access(uac_path.c_str(), F_OK) == 0, sys->usb_configured(), nms);
            if (!relay_watched && relay.event_fd() >= 0) {
                watch(relay.event_fd());
                relay_watched = true;
            }
            if (relay.running() && nms >= relay_log) {
                if (relay_log)
                    log_info("funeos: usb audio %u frames relayed, sink %u frames peak %d, live drops %u underruns %u "
                           "fill %u\n",
                           relay.frames() - relay_frames, null_sink ? null_sink->frames() - null_frames : 0,
                           null_sink ? null_sink->take_peak() : 0, engine->live_drops(), engine->live_underruns(),
                           engine->live_fill());
                relay_frames = relay.frames();
                null_frames = null_sink ? null_sink->frames() : 0;
                relay_log = nms + 10000;
            }
        }
        if (sys) {
            if (!first && library.booted())
                sys->sd().settle();
            sys->tick(nms);
            if (batrec && batrec->due(nms))
                batrec->tick(nms, battery_sample());
#if FD_NET
            std::vector<M3uMove> moves;
            if (sys->mtp_moves(moves) && !rd.safe)
                companion.mtp_moved(moves);
            app.mtp_moves_wait(companion.moves_waiting() + sys->mtp_moving());
            sys->set_netoff(!net || !net->up() || net->netoff());
            if (svc) {
                svc->card_ready(sys->sd_state() == SdState::Mounted, sys->card_unfinished());
                bool up = net && net->link_up() && !net->netoff();
                if (up != svc_link) {
                    svc_link = up;
                    svc_link_gen++;
                    svc->set_link(up, svc_link_gen);
                }
                bool radio = app.radio_possible();
                if (radio != svc_radio) {
                    svc_radio = radio;
                    svc->set_radio(radio);
                }
                bool starved = svc->starved(svc->bulk());
                if (starved != svc->bulk())
                    svc->set_bulk(starved);
                svc->poll(nms);
                for (const SvcPageReply& r : svc->take_pages())
                    app.svc_page_reply(r, nms);
                for (const SvcFavReply& r : svc->take_favs())
                    app.svc_fav_reply(r, nms);
                for (const SvcActReply& r : svc->take_acts())
                    app.svc_act_reply(r, nms);
                for (const SvcRefresh& r : svc->take_refresh())
                    app.svc_refresh(r);
                for (const SvcNote& n : svc->take_notes())
                    app.svc_note(n, nms);
                bool moved = player.path() != svc_path;
                if (moved) {
                    svc_path = player.path();
                    std::string sid;
                    uint64_t skey = 0;
                    if (svc_track_key(svc_path, sid, skey))
                        svc->track_want(svc_path);
                }
                if (moved || player.queue_rev() != svc_qrev || marks.rev() != svc_mrev) {
                    svc_qrev = player.queue_rev();
                    svc_mrev = marks.rev();
                    svc_keep(*svc, player, marks);
                }
            }
#endif
            SysEvent se;
            while (sys->take(se))
                app.sys_event(se, nms);
            if (sys->poweroff_wanted()) {
#ifdef FD_SCREEN_OFF_IDLE
                if (low)
                    low->stop();
#endif
                if (dark)
                    lit = false;
                pdown.enter(app, sys->recovery_wanted(), nms, lit, light_at);
                power_off();
                int64_t beat = -1;
                for (int wait = 0;; wait = 500) {
                    std::vector<pollfd> pf;
                    for (int fd : in.fds())
                        pf.push_back({fd, POLLIN, 0});
                    poll(pf.data(), pf.size(), wait);
                    std::vector<Event> evs;
                    for (const pollfd& f : pf)
                        if (f.revents && !in.read(f.fd, evs))
                            in.drop(f.fd);
                    int64_t t = now_ns() / 1000000;
                    in.tick(t, evs);
                    if (in.power_lost() || !in.power_key_down() || t - in.power_key_since() >= board::kKeyOffBoundMs)
                        break;
                    if (beat < 0 || t - beat >= 2000) {
                        mk.heartbeat(t);
                        beat = t;
                    }
                }
                if (in.power_lost() || in.power_key_down())
                    unlink(sys->sd().paths().fix_want.c_str());
                running = false;
                break;
            }
        }
#if FD_NET
        StreamModel sm;
        if (svc && svc_stream_send.sync(app.prefs().services_on(), app.prefs().apps, sm, nms))
            app.stream_model(sm, nms);
        if (svc && (svc_stream_send.rev != svc_views_rev || svc_stream_send.prefs_rev != svc_prefs_rev)) {
            svc_views_rev = svc_stream_send.rev;
            svc_prefs_rev = svc_stream_send.prefs_rev;
            app.svc_model(svc_views(*svc, svc_stream_send), nms);
        }
        if (svc)
            for (const AppsDone& d : svc_apps_done(*svc))
                app.apps_done(d, nms);
        if (svc && svc->rev() != svc_apps_rev) {
            svc_apps_rev = svc->rev();
            app.apps_model(svc_apps_model(*svc, apps_icons), nms);
        }
        if (scrob)
            app.set_scrob_parked(scrob->parked(), nms);
#endif
        app.set_led(led.writable());
        LedState ls = app.led_state();
        ls.charging = sys && sys->charging_now();
        ls.usb_live = uac.live();
        ls.usb_rate = uac.rate();
        led.show(led_id(ls));
        if (sys)
            app.set_pass_facts(sys->charging() && sys->cable() && sys->external_power(), uac.live() || sys->usb_audio());
        if (sleep_run && running && !powered_off && !app.power_shown()) {
            if (nms >= sleep_flag_at) {
                sf.flag = access(sleep_flag.c_str(), F_OK) == 0;
                sleep_flag_at = nms + 5000;
            }
            sf.healthy = mk.healthy();
            sf.lost = sleeper->lost();
            sf.disabled = sleep_run->disabled();
            sf.link_hold = bt_link.holding();
            sf.loud_hold = player.loud_hold();
            sf.usb_audio = uac.live() || sys->usb_audio();
            sf.cable = app.screen_on() || sys->cable();
            sf.lpa_on = engine && engine->long_buffer();
            sf.lpa_ready = engine && engine->lpa_ready();
            sf.route_up = engine && engine->port_up();
            sf.jack_in = jack.state() == JackState::In;
            sf.route_kept = engine && engine->route_kept();
            sleep_loop->step(nms, sf, player.playing());
        }
#ifdef FD_BOARD_A105
        if (running && !powered_off && boot_req.take(dirs.run))
            running = false;
#endif
        if (running && !powered_off && !app.power_shown() && app.rescue_wanted()) {
            std::string hand = app.rescue_line().empty() ? "" : app.rescue_line() + "\n", mark = "/funeos.rescue";
            bool install = fw_pl_install(hand);
            constexpr bool pl = board::kUpdateKind == board::UpdateKind::A105Ab ||
                                (board::kPlayerPkg && !board::kRescue);
            if (pl && !(board::kRescueMenu && hand.empty())) {
                mark = "/funeos.player";
                if (hand.compare(0, 7, "player ") == 0)
                    hand = "install " + hand.substr(7);
            }
            if (!write_atomic(dirs.run + mark, hand.data(), hand.size()))
                fprintf(stderr, "funeos: %s%s not written\n", dirs.run.c_str(), mark.c_str());
            else
                installing = install;
            running = false;
        }
        if (running && !powered_off && !app.power_shown() && app.builtin_wanted()) {
            if (!write_atomic(dirs.run + "/funeos.player", "remove\n", 7))
                fprintf(stderr, "funeos: %s/funeos.player not written\n", dirs.run.c_str());
            running = false;
        }
#ifdef FD_BOARD_A105
        if (running && !powered_off && restore_req) {
            write_atomic(dirs.run + "/funeos.restore", "", 0);
            mk.restart();
            running = false;
        }
#endif
#if FD_DEVCTL
        if (cycles > 0 && next_step == script.size() && nms >= start_ms + script.back().at + 1500)
            running = false;
#endif
        if (secs > 0 && nms >= start_ms + secs * 1000)
            running = false;
        if (prof::g_on) {
            PanDone d;
            while (p.take_done(d)) {
                app.pan_done(d.seq);
                prof::pan_returned(d.end_ns);
#ifdef FD_GL
                if (log_info_on())
                    st.gpu_ups(app.gpu_ups(d.seq));
#endif
                st.done(d);
                t5_done(d);
#ifdef FD_GL
                motiondump_done(d);
#endif
            }
        }
        prof::ev_close();
#ifdef FD_GL
        if constexpr (board::kGlLoss == board::GlLoss::End || board::kPlayerPkg)
            if (crash::ended()) {
                present_lost = true;
                running = false;
            }
        if (uint32_t g = p.gpu_lost_gen(); g != gpu_lost_seen) {
            gpu_lost_seen = g;
            app.gpu_lost();
        }
        int depth = run_depth();
        p.gpu_depth(depth);
#endif
#if defined(FD_DRM) || defined(FD_GL)
        if (p.lost()) {
            present_lost = true;
            running = false;
        }
#endif
        if constexpr (board::kUiRt)
            if (rt.on()) {
                UiRtIn ri;
                ri.now = now_ns();
                ri.started = radios_up;
                ri.screen = app.screen_on();
                ri.building = player.building();
                ri.starting = player.starting();
                ri.heavy = app.rt_heavy();
                ri.frames = frames_drawn;
                if (engine) {
                    fa::UiGate g = engine->ui_rt_ok();
                    ri.output_rt = engine->rt();
                    ri.floor = g == fa::UiGate::Floor;
                    ri.restart = g == fa::UiGate::Restart;
                    ri.start = g == fa::UiGate::Queued ? kUiStartQueued : g == fa::UiGate::Opening ? kUiStartTaken : 0;
                    ri.starts = engine->starts_pushed();
                    ri.ring_ms = engine->ring_ms();
                    ri.full_ms = engine->start_full_ms();
                    ri.engine_cpu = engine->rt_cpu();
                    ri.live = engine->live_active();
                }
                ri.live = ri.live || bt_link.receiving() || uac.live() || uac.feeding() || relay.running() ||
                          (sys && sys->usb_audio());
                ri.a2dp = bt_link.sending() || (route && route->alt());
                if (sys && player.restore_open()) {
                    SdState sd = sys->sd_state();
                    ri.restore = sd == SdState::Mounted || sd == SdState::Mounting;
                    if (restore_up && !ri.restore)
                        player.restore_close();
                    restore_up = ri.restore;
                }
                rt.decide(ri);
            }
        bool anim = app.animating(), sliced = app.take_sliced(), entering = app.home_enter_on();
        library.boot_nice(entering ? 19 : anim || app.slices_owed() ? 5 : 0);
        library.boot_hold(entering && app.screen_on());
        art.enter_nice(entering && app.screen_on());
        if (app.enter_waiting())
            enter_pages.begin();
        app.set_enter_reading(enter_pages.reading());
#ifdef FD_SCREEN_OFF_IDLE
        bool still = !anim || app.frame_held(nms) || app.frames_hidden() || (low && low->hold());
        bool wake = app.screen_on() && !lit && !app.frame_held(now_ns() / 1000000) && !(low && low->hold());
#else
        bool still = !anim || app.frame_held(nms) || app.frames_hidden();
        bool wake = app.screen_on() && !lit && !app.frame_held(now_ns() / 1000000);
#endif
        bool drawn = !still && (frame || want_frame);
        const char* term = (board::kBoostMotionOnly && anim) || (kGpuFloorOn && drawn) ? app.motion_term() : nullptr;
#ifdef FD_SCREEN_OFF_IDLE
        if constexpr (board::kCpuBoost)
            boost_frame(boost, now_ns() / 1000000, player.starting() || sliced, drawn, app.move_boost(),
                        term != nullptr && !(low && low->hold()));
#else
        if constexpr (board::kCpuBoost)
            boost_frame(boost, now_ns() / 1000000, player.starting() || sliced, drawn, app.move_boost(),
                        term != nullptr);
#endif
        if constexpr (kGpuFloorOn)
            gpu_floor.tick(now_ns() / 1000000, drawn && !app.frames_cpu() ? term : nullptr);
        bool drew = false;
        auto draw_frame = [&](int64_t target, bool woke) {
            std::string ph = stats_label(app, nms);
            uint8_t np_move = !woke && ph == "nowplaying" ? np_motion_label(app, nms) : kMoveNone;
            if (woke)
                ph += "-wake";
            if (board::kFbTe)
                st.panel(ph, now_ns(), p.pans());
#ifdef FD_FB_ROTATED
            if (board::kFbTe)
                st.scan_start(ph, now_ns(), p.pans(), input_ns);
#endif
            int64_t a = now_ns(), w = p.wait_ns(), at = -1;
            uint32_t q = p.posted_seq();
            bool warm_move = log_frames_on() &&
                             (app.page_moving() || app.overlay() == Over::Jump ||
                              (app.phase() == Phase::Page && app.top() == PageId::Hub && app.hub().pane().moving()));
            bool pf = prof::frame_begin_at(a);
            p.begin_frame(a, target);
#ifdef FD_GL
            GpuStats g0 = app.gpu_stats();
            GpuPaths a0 = app.gpu_paths();
            uint32_t ts0 = app.table_skips();
            if (depth > 1 && app.gpu_frames())
                at = p.gpu_due(a) / 1000000;
#endif
            uint32_t none0 = app.none_ticks();
            int64_t input = input_ns;
            input_ns = -1;
            app.frame(a / 1000000, p, at);
            frames_drawn++;
#ifdef FD_GL
            int64_t fa = now_ns();
            p.flip();
            st.flip(ph, now_ns() - fa);
#else
            p.flip();
#endif
#ifdef FD_GL
            if (app.none_ticks() != none0 || p.posted_seq() != q)
#endif
                hid.n = app.secrets(hid.r);
#ifdef FD_GL
            Hid& mh = md_hid[md_hids % std::size(md_hid)];
            mh.seq = p.posted_seq();
            mh.s = hid;
            md_hids += hid.n > 0;
#endif
            if constexpr (board::kMem.ledger)
                mem::frame();
            int64_t b = now_ns(), work = board::kFbTe ? b - a - (p.wait_ns() - w) : b - a;
#ifdef FD_FB_ROTATED
            if (board::kFbTe)
                st.scan(ph, p.last_due(), p.pans(), b);
#endif
            app.link_present(work / 1000, board::kFrameBudgetUs);
            if (p.frame_presents() > 1)
                multi[ph]++;
            st.add(ph, a, b, p.pan_records() ? p.wait_ns() - w : -1, input);
#ifdef FD_GL
            GpuStats g1 = app.gpu_stats();
            if (g1.skips != g0.skips)
                st.skip(ph);
            int tsk = (app.table_skips() != ts0) + (int)(app.ahead_tskips() - ahead_tskips_seen);
            ahead_tskips_seen = app.ahead_tskips();
            if (tsk)
                st.tskip(ph, tsk);
            st.gpu(ph, g1, p.gpu_fails(), g0.up && g1.frames == g0.frames && p.frame_presents() > 0, app.gpu_paths(), g0,
                   a0);
            if (log_frames_on()) {
                if ((ph != carry_ph || carry_end < 0 || a - carry_end >= Stats::kGapNs) && g0.upload >= carry_up + 1024)
                    log_info("funeos: gl carry %s: %llu kB in the %lld ms since the last drawn frame, the frame's "
                             "own %llu kB\n",
                             ph.c_str(), (unsigned long long)((g0.upload - carry_up) >> 10),
                             carry_end < 0 ? -1LL : (long long)((a - carry_end) / 1000000),
                             (unsigned long long)((g1.upload - g0.upload) >> 10));
                carry_up = g1.upload;
                carry_end = b;
                if (ph != carry_ph)
                    carry_ph = ph;
            }
#if FD_DEVCTL
            if constexpr (board::kStyleUi)
                if (log_frames_on())
                    log_info("funeos: frame %llu %s work %lld us up %llu B gpu %u presents %u gpu up %d\n",
                             (unsigned long long)app.frame_seq(), ph.c_str(), (long long)(work / 1000),
                             (unsigned long long)(g1.upload - g0.upload), g1.frames - g0.frames,
                             p.frame_presents(), (int)g0.up);
#endif
            App::Motion pm = app.motion(App::MotionId::Pan);
            st.motion_begun(pm.label, pm.begin);
#endif
            st.label(q, p.posted_seq(), ph, input);
            {
                const App::T5Probe& t = app.t5_probe();
                if (t.gen != t5_gen) {
                    t5_gen = t.gen;
                    t5_seen = 0;
                    t5_n = 0;
                    t5_end[0] = t5_end[1] = -1;
                }
                if (t.shown != t5_seen) {
                    t5_seen = t.shown;
                    if (t5_n < 2) {
                        t5_lo[t5_n] = q;
                        t5_hi[t5_n] = p.posted_seq();
                        t5_n++;
                    }
                }
            }
            st.scrim(app.frame_scratch().scrim_spans, app.frame_scratch().scrim_gaps);
            st.ground(app.frame_scratch().ground_inked, app.frame_scratch().ground_of);
            const FrameScratch& fsc = app.frame_scratch();
            st.kept(fsc.inplace, fsc.kept_bytes() + fsc.window_bytes(),
                    {fsc.win_held, fsc.win_moved, fsc.win_gained, fsc.win_repainted, fsc.win_dropped},
                    {fsc.mip_inplace, fsc.mip_builds, fsc.mip_redraws, fsc.mip_hits});
            st.frame(ph, work, b, q, p.posted_seq(), p.pan_records(), log_info_on() ? (uint32_t)p.period_us() : 0,
                     app.np_shifts(), app.arrive_misses(), FrameRing::us_of(app.take_leave_band()), np_move,
                     app.none_ticks() != none0, input);
            if (input >= 0 && p.pan_records() && p.posted_seq() == q)
                input_ns = input_ns < 0 ? input : std::min(input_ns, input);
            PaceFrame pace_f;
            if (board::kFbTe && st.on && p.take_pace(pace_f))
                st.pace(ph, pace_f);
            int64_t wp = app.take_warm_now_ns();
            if (pf) {
                prof::Frame f;
                prof::frame_end_at(b, f);
                f.ui_rt = rt.fifo() ? 1 : 0;
                f.ui_rt_sum = rt.share_ms();
                st.vm.read(f, fonts.busy_us(), fonts.boosts(), fonts.nice());
                clockid_t thr_ck[Stats::Waits::kThreads] = {};
                bool thr_up[Stats::Waits::kThreads] = {};
                for (int k = 0; k < 3; k++)
                    thr_up[k] = engine && engine->cpu_clock(fa::Engine::CpuThread(k), thr_ck[k]);
                thr_up[3] = fonts.cpu_clock(thr_ck[3]);
                thr_up[4] = art.cpu_clock(thr_ck[4]);
                thr_up[5] = player.build_clock(thr_ck[5]);
                thr_up[6] = persist.cpu_clock(thr_ck[6]);
                thr_up[7] = st.vm.kswapd_clock(thr_ck[7]);
                thr_up[8] = library.cpu_clock(thr_ck[8]);
                const int thr_tid[] = {engine ? engine->decode_tid() : 0, engine ? engine->output_tid() : 0,
                                       engine ? engine->mixer_tid() : 0, fonts.tid(), art.tid(), 0, 0, 0,
                                       library.tid()};
                static_assert(std::size(thr_tid) == prof::kThreads);
                st.vm.threads(f, thr_ck, thr_up, thr_tid, b);
                if (int dn; engine && engine->decode_nice(dn))
                    f.dec_nice = dn;
                st.prof(ph, f);
                if (st.all.want(ph, app.page_moving()))
                    st.all.push(ph, p.posted_seq(), f);
                fonts.set_trace(log_frames_on());
                Fonts::Jobs fj = fonts.take_jobs();
                Fonts::Rasters fr = fonts.take_rasters();
                if (log_frames_on() && (fr.n || fr.dropped))
                    log_info("funeos: ui rasters %s %u: %u, %u us, evicted %u, never %u, unknown %u, dropped %u; top "
                             "px %d face %d gid %d %u us; churn %zu held %zu bytes %zu\n",
                             ph.c_str(), p.posted_seq(), fr.n, fr.us, fr.evicted, fr.never, fr.unknown, fr.dropped,
                             fr.top_px, fr.top_face, fr.top_gid, fr.top_us, fonts.churn(), fonts.plain_bytes(),
                             fr.bytes);
                RasterUse ru = raster_take();
                if (log_frames_on() && (ru.peak || ru.tails))
                    log_info("funeos: raster peak %s %u: %u B, touch %zu B, range %zu B, tails %u\n", ph.c_str(),
                             p.posted_seq(), ru.peak, board::kRasterTouch, board::kRasterRange, ru.tails);
                uint32_t bd[App::kBandKinds] = {};
                app.take_band_defers(bd);
                bool slow = f.work_ns + f.ev_ns > kPanelNs;
                if (slow && log_frames_on())
                    log_info("funeos: prof-frame %s %u: %s\n", ph.c_str(), p.posted_seq(),
                             Stats::prof_frame(f).c_str());
                uint32_t jn = fj.n[0] + fj.n[1] + fj.n[2] + fj.n[3];
                if (log_frames_on() && (slow || (app.page_moving() && (jn || fj.waits || fj.deferred))))
                    log_info("funeos: font jobs %s %u: hold %u %u us, visible %u %u us, predicted %u %u us, warm %u "
                             "%u us; toast %u %u us, pull %u %u us, np %u %u us, hub %u %u us, vol %u %u us, lock "
                             "%u %u us, hold %u %u us, draw %u %u us, other %u %u us; top px %d; ui waits %u, top %u "
                             "us on key %llx; deferred %u (np %u, leave %u, page %u, home %u, strips %u); nivcsw %ld "
                             "thr.font %.2f fontbusy %.2f\n",
                             ph.c_str(), p.posted_seq(), fj.n[0], fj.us[0], fj.n[1], fj.us[1], fj.n[2], fj.us[2],
                             fj.n[3], fj.us[3], fj.sn[Fonts::SrcToast], fj.sus[Fonts::SrcToast],
                             fj.sn[Fonts::SrcPull], fj.sus[Fonts::SrcPull], fj.sn[Fonts::SrcNp], fj.sus[Fonts::SrcNp],
                             fj.sn[Fonts::SrcHub], fj.sus[Fonts::SrcHub], fj.sn[Fonts::SrcVol], fj.sus[Fonts::SrcVol],
                             fj.sn[Fonts::SrcLock], fj.sus[Fonts::SrcLock], fj.sn[Fonts::SrcHold],
                             fj.sus[Fonts::SrcHold], fj.sn[Fonts::SrcDraw], fj.sus[Fonts::SrcDraw],
                             fj.sn[Fonts::SrcOther], fj.sus[Fonts::SrcOther], fj.px, fj.waits, fj.wait_us,
                             (unsigned long long)fj.wait_key, fj.deferred, bd[App::BandNp], bd[App::BandLeave],
                             bd[App::BandPage], bd[App::BandHome], bd[App::BandStrips], f.nivcsw,
                             (double)f.font_ns / 1e6,
                             (double)f.fontbusy / 1e3);
                size_t wn = app.warm_now_left();
                if (warm_move && (wn || wp))
                    log_info("funeos: warm %s %u: left %zu, pass %lld us\n", ph.c_str(), p.posted_seq(), wn,
                             (long long)(wp / 1000));
                prof::ev_open();
            }
            if (first) {
                mk.first_frame(b / 1000000);
                late.home(b / 1000000);
                first = false;
            }
            return b;
        };
        if (wake) {
            want_frame = false;
            p.sleep(false);
            drew = true;
            light_at = draw_frame(-1, true) / 1000000 + kLightDelayMs;
            lit = true;
        } else if (still) {
            want_frame = false;
            prof::idle();
        } else if ((frame || want_frame) && !p.claim()) {
            want_frame = true;
            prof::ev_open();
        } else if (frame || want_frame) {
            want_frame = false;
            drew = true;
            draw_frame(frame ? frame_target : -1, false);
        } else {
            prof::ev_open();
        }
        light.percent(app.prefs().brightness);
        if (!app.screen_on() && lit && !app.animating() && !app.black_owed()) {
            light.off();
            light_at = -1;
            p.sleep(true);
            lit = false;
            dark = false;
        } else if (!app.screen_on() && lit && !dark && app.black_owed()) {
            light.off();
            light_at = -1;
            dark = true;
        } else if (app.screen_on() && lit && dark) {
            light_at = now_ns() / 1000000 + kLightDelayMs;
            dark = false;
        }
#ifdef FD_SCREEN_OFF_IDLE
        if (low)
            low->tick(idle_facts(), now_ns() / 1000000);
#endif
        if (light_at >= 0 && now_ns() / 1000000 >= light_at) {
            light.on();
            light_at = -1;
        }
        {
            prof::Source lsrc(prof::Link);
            companion.flush(now_ns() / 1000000);
        }
#ifdef FD_GL
        p.gpu_files();
#endif
        PanDone pd;
        while (p.take_done(pd)) {
            app.pan_done(pd.seq);
            prof::pan_returned(pd.end_ns);
            st.done(pd);
#ifdef FD_GL
            motiondump_done(pd);
#endif
        }
        if (late.audio(now_ns() / 1000000))
            start_audio();
        bool entered = !first && (app.phase() != Phase::HomeEnter || !app.screen_on());
        if (entered && !home_done) {
            home_done = true;
            after_home(now_ns() / 1000000);
        }
        if (entered && late.radios(now_ns() / 1000000)) {
            start_radios();
            radios_up = true;
        }
#ifdef FD_GL
        motiondump_tick();
#endif
        if (memres.due()) {
            auto named = [&](std::vector<MemRegion>& v) {
                app.mem_regions(v);
                fonts.mem_regions([&](const std::string& n, const void* p, size_t len) { v.push_back({n, p, len}); });
                art.mem_regions(v);
            };
            for (const std::string& l : memres.pass(app.probe_rest() && in.all_up(), named, now_ns() / 1000000))
                log_info("%s\n", l.c_str());
        }
        if (enter_pages.recording() && !app.home_enter_on() && app.probe_rest() && in.all_up())
            enter_pages.end();
        bool frame_wait = false;
#ifdef FD_BOARD_PB
        frame_wait = p.wayland() && want_frame;
#endif
#ifdef FD_SCREEN_OFF_IDLE
        bool ask = app.animating() && !app.frames_hidden() && !(low && low->hold());
#else
        bool ask = app.animating() && !app.frames_hidden();
#endif
        if (ask && !p.pacing() && !frame_wait)
            arm(now_ns());
        int64_t due = armed ? frame_target : -1;
#ifdef FD_GL
        if (!Presenter::kScanCopy && app.gpu_frames())
            due = -1;
#endif
        app.prep_after(due, drew);
#ifdef FD_FB_ROTATED
        if (board::kFbTe && !drew && p.rest_at() >= 0 && now_ns() > p.rest_at())
            st.rest_count(p.pans());
#endif
        if (!ask && st.owed()) {
            int64_t ims = app.time_now();
            std::string ik = stats_label(app, ims);
            st.idle(ik, ik == "nowplaying" ? np_motion_label(app, ims) : kMoveNone, ims, !in.all_up());
        }
        if (st.log_from >= 0)
            st.log(now_ns());
        if (st.ring.live())
            st.loop_end(now_ns());
    }
#if defined(FD_DRM) || defined(FD_GL)
    if (present_lost)
        fprintf(stderr, "funeos: player ends with no screen, %d inputs dropped\n", dropped);
#endif
    if (sys)
        sys->leave();
    if (sleep_run)
        sleep_run->stop();
#ifdef FD_SCREEN_OFF_IDLE
    if (low)
        low->stop();
#endif
    if constexpr (board::kCpuBoost) {
        player.set_start_hook(nullptr);
        boost.stop();
    }
    gpu_floor.stop(now_ns() / 1000000);
    panel_gamma.stop();
    art.set_ui_fifo(nullptr);
    app.set_rt_give(nullptr);
    rt.stop();
    canary.stop();
#if FD_NET
    if (web)
        web->shutdown(now_ns() / 1000000);
#endif
    companion.bye(installing ? proto::val::BYE_REASON::install : proto::val::BYE_REASON::shutdown, now_ns() / 1000000);
    if (link_dev >= 0) {
        close(link_dev);
        unlink((dirs.run + "/funeos-link.sock").c_str());
    }
    pdown.exit(powered_off, lit && !dark, light_at);
    led.close(0);
#ifdef FD_FB_ROTATED
    if (board::kFbTe && p.rest_at() >= 0 && now_ns() > p.rest_at())
        st.rest_count(p.pans());
#endif
    st.panel_end(p.pans());
    if (st.ring.live())
        st.loop_end(now_ns() + Stats::kGapNs);
    st.print(p, rss_kb(), anon_kb());
    tiles.log_panes();
    for (const auto& m : multi)
        log_info("funeos: %s: %u frames presented more than once\n", m.first.c_str(), m.second);
    if (!powered_off) {
        if (sys) {
            sys->mtp_quit(1000);
            sys->web_quit();
        }
#if FD_NET
        if (fetch)
            fetch->save_now(now_ns() / 1000000);
        if (svc) {
            app.svc_quit();
            svc->shutdown(1000);
        }
#endif
        player.save_now(true);
        if (engine)
            engine->stop();
        art.stop();
        library.stop();
        prefs.flush();
        app.eq_store().flush();
        marks.flush();
        mtp_moves_end();
        if (batrec)
            batrec->mark("exit", battery_sample());
        persist.stop();
    }
#if FD_NET
    if (net) {
        net->set_wifi(nullptr);
        net->stop();
    }
#endif
    printf("funeos: exit, heartbeat %u, art decoded %u, art peak anon %ld kB\n", mk.seq(), art.decoded(),
           art.peak_anon_kb());
#ifdef FD_BOARD_PB
    playing_mark.set(false);
    return host_exit(gate_exit, p.activated(), p.lost());
#endif
    return present_lost ? 1 : gate_exit ? 3 : 0;
}

int main(int argc, char** argv)
{
#ifdef FD_READER
    if (argc == 1 && strcmp(argv[0], kReadName) == 0)
        read_helper_main();
#endif
    return player_main(argc, argv);
}
