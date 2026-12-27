#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <map>
#include <poll.h>
#include <pthread.h>
#include <set>
#include <string>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../../lib/util.h"
#include "../ipc.h"
#include "../proto.h"
#include "demo.h"
#include "streams.h"

using namespace fd;

namespace {

namespace sp = svcproto;

constexpr int kCtl = 3;
constexpr int kData = 4;
constexpr size_t kMiB = 1u << 20;

std::string hog;
uint16_t seq = 0, wait_seq = 0;
uint8_t wait_type = 0;
int card_fd = -1;
uint32_t store_off = 0;
std::vector<void*> blocks;
int park[2] = {-1, -1};
void* mapped = nullptr;
std::atomic<bool> spinning{false};
std::atomic<int> grow_fd{-1};
std::atomic<bool> in_place{false};
bool flooding = false, writing = false, reserving = false;
int reserved_fd = -1;
int burst_ok = 0, burst_busy = 0;
uint64_t written = 0;
DemoServer* server = nullptr;
bool lyrics_bad = false;
std::string tracks_mode, login_mode, page_mode, fav_mode, dl_mode, secret_mode, logout_mode;
std::vector<uint16_t> secret_held;
std::set<uint64_t> fav_keys;
std::map<std::string, uint32_t> dl_rows;
uint32_t dl_queued = 0;
bool dl_removing = false, dl_tree = false, last_fault = false, dl_uncounted = false, logout_held = false;
bool job_on = false, job_told = false;
int dl_trees = 0;
uint16_t dl_held = 0;
std::string dl_key(kSvcDemoDlKey, 8);
int64_t login_sent = -1000000;
bool deafened = false, dropped = false, pkce_login = false, store_clear = false, forget_due = false, debug_on = false;
int prefs_seen = 0;
std::map<std::string, std::string> prefs_now;
uint16_t store_out = 0;
uint32_t hello_version = kSvcDemoVersion;
bool quit_log = false;
uint64_t hello_feats = uint64_t(1) << sp::feature::storeClear | uint64_t(1) << sp::feature::heldKeys |
                       uint64_t(1) << sp::feature::loginRedirect | uint64_t(1) << sp::feature::role |
                       uint64_t(1) << sp::feature::marks | uint64_t(1) << sp::feature::favoriteKeys |
                       uint64_t(1) << sp::feature::updateWait;
std::vector<std::string> held;
std::vector<std::string> art_script, event_script;
size_t event_at = 0;
uint32_t art_size = 150000;

struct ArtAsk {
    uint16_t seq = 0;
    uint32_t gen = 0, offset = 0;
    std::string ref;
};
ArtAsk art_held;
bool art_holding = false, art_netwait = false;

struct DemoRow {
    uint8_t kind = 0;
    uint64_t key = 0;
    std::string title, subtitle, node;
    uint32_t flags = 0;
};

bool put(const std::vector<uint8_t>& p, int pass = -1, bool wait = true)
{
    iovec io{const_cast<uint8_t*>(p.data()), p.size()};
    msghdr m{};
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))] = {};
    if (pass >= 0) {
        m.msg_control = ctl;
        m.msg_controllen = sizeof ctl;
        cmsghdr* c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &pass, sizeof(int));
    }
    while (true) {
        ssize_t r = sendmsg(kCtl, &m, MSG_NOSIGNAL | (wait ? 0 : MSG_DONTWAIT));
        if (r < 0 && errno == EINTR)
            continue;
        return r == (ssize_t)p.size();
    }
}

void send(uint8_t type, uint8_t flags, uint16_t s, const LinkWriter& w, int pass = -1)
{
    put(svc_packet(type, flags, s, w), pass);
}

void ask(uint8_t type, const LinkWriter& w)
{
    wait_seq = ++seq;
    wait_type = type;
    send(type, (uint8_t)sp::flagWant, wait_seq, w);
}

void notice(const std::string& title, const std::string& text)
{
    LinkWriter w;
    w.str(sp::tag::NOTICE::title, title.substr(0, 32)).str(sp::tag::NOTICE::text, text.substr(0, 64));
    send(sp::msg::NOTICE, 0, ++seq, w);
}

void open_card(const char* path, uint8_t mode)
{
    LinkWriter w;
    w.str(sp::tag::FILE_OPEN::path, path).u8(sp::tag::FILE_OPEN::mode, mode).u64(sp::tag::FILE_OPEN::reserve, 0);
    ask(sp::msg::FILE_OPEN, w);
}

void store_put()
{
    std::vector<uint8_t> chunk((size_t)sp::storeChunk, 0x5a);
    LinkWriter w;
    w.str(sp::tag::STORE_PUT::name, "hog")
        .u32(sp::tag::STORE_PUT::offset, store_off)
        .bytes(sp::tag::STORE_PUT::data, chunk.data(), chunk.size());
    ask(sp::msg::STORE_PUT, w);
    store_off += (uint32_t)chunk.size();
}

void burst_put()
{
    std::string data(64, 'b');
    LinkWriter w;
    w.str(sp::tag::STORE_PUT::name, "b" + std::to_string(burst_ok))
        .u32(sp::tag::STORE_PUT::offset, 0)
        .bytes(sp::tag::STORE_PUT::data, data.data(), data.size())
        .flag(sp::tag::STORE_PUT::last, true);
    ask(sp::msg::STORE_PUT, w);
}

void* spin_main(void*)
{
    std::vector<char> buf(65536, 'w');
    while (spinning.load()) {
        int f = grow_fd.load();
        if (f >= 0) {
            ssize_t r = in_place.load() ? pwrite_at(f, buf.data(), buf.size(), 0) : write(f, buf.data(), buf.size());
            (void)r;
            struct timespec t0, t;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            do
                clock_gettime(CLOCK_MONOTONIC, &t);
            while ((t.tv_sec - t0.tv_sec) * 1000000000L + (t.tv_nsec - t0.tv_nsec) < 10000000L);
        }
    }
    return nullptr;
}

void spin()
{
    spinning = true;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 256 * 1024);
    pthread_t t;
    pthread_create(&t, &a, spin_main, nullptr);
    pthread_attr_destroy(&a);
}

std::string fds()
{
    std::string out;
    int d = open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* dp = d >= 0 ? fdopendir(d) : nullptr;
    if (!dp)
        return "none";
    std::vector<int> v;
    while (dirent* e = readdir(dp))
        if (e->d_name[0] != '.' && atoi(e->d_name) != dirfd(dp))
            v.push_back(atoi(e->d_name));
    closedir(dp);
    std::sort(v.begin(), v.end());
    for (int f : v)
        out += (out.empty() ? "" : " ") + std::to_string(f);
    return out;
}

std::string ids()
{
    uid_t r, e, s;
    gid_t gr, ge, gs;
    getresuid(&r, &e, &s);
    getresgid(&gr, &ge, &gs);
    char b[64];
    snprintf(b, sizeof b, "%u %u %u %u %u %u %d %d", r, e, s, gr, ge, gs, getgroups(0, nullptr),
             prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0));
    return b;
}

void put_data(const std::vector<uint8_t>& p)
{
    iovec io{const_cast<uint8_t*>(p.data()), p.size()};
    msghdr mh{};
    mh.msg_iov = &io;
    mh.msg_iovlen = 1;
    while (sendmsg(kData, &mh, MSG_NOSIGNAL) < 0 && errno == EINTR) {
    }
}

std::string art_body(const std::string& ref)
{
    static const unsigned char head[] = {0xFF, 0xD8, 0xFF, 0xC0, 0x00, 0x11, 0x08, 0x00, 0xA0, 0x00, 0xA0,
                                         0x03, 0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01};
    std::string b((const char*)head, sizeof head);
    uint8_t fill = 0;
    for (char c : ref)
        fill = (uint8_t)(fill * 31 + (uint8_t)c);
    b.resize(std::max<size_t>(art_size, b.size()), (char)fill);
    return b;
}

void art_data(const ArtAsk& a, int64_t total_delta, bool last_now)
{
    namespace t = sp::tag::ART_DATA;
    std::string b = art_body(a.ref);
    size_t n = a.offset < b.size() ? std::min<size_t>((size_t)sp::artChunk, b.size() - a.offset) : 0;
    LinkWriter w;
    w.str(t::art, a.ref)
        .u32(t::total, (uint32_t)((int64_t)b.size() + total_delta))
        .u32(t::offset, a.offset)
        .bytes(t::data, b.data() + a.offset, n)
        .flag(t::last, last_now || a.offset + n == b.size())
        .u32(t::gen, a.gen);
    put_data(svc_packet(sp::msg::ART_DATA, 0, 0, w));
}

void art_fail(uint16_t s, uint8_t code)
{
    LinkWriter e;
    e.u8(sp::tag::error::code, code);
    send(sp::msg::ART_GET, (uint8_t)(sp::flagReply | sp::flagError), s, e);
}

void art(const SvcMessage& m)
{
    ArtAsk a;
    a.seq = m.frame.seq;
    a.gen = (uint32_t)m.body.u("gen");
    a.offset = (uint32_t)m.body.u("offset");
    a.ref = m.body.str("art");
    std::string act = "ok";
    if (!art_script.empty()) {
        act = art_script.front();
        art_script.erase(art_script.begin());
    }
    fprintf(stderr, "artget %s %u gen %u px %u %s\n", a.ref.c_str(), a.offset, a.gen, (unsigned)m.body.u("px"),
            act.c_str());
    static const std::pair<const char*, uint8_t> codes[] = {{"nf", sp::err::notFound}, {"big", sp::err::tooBig},
                                                            {"bad", sp::err::badValue}, {"busy", sp::err::busy},
                                                            {"nonet", sp::err::noNetwork}, {"refused", sp::err::refused}};
    for (const auto& c : codes)
        if (act == c.first) {
            art_fail(a.seq, c.second);
            return;
        }
    if (act == "mute" || act == "netwait") {
        art_held = a;
        art_holding = act == "mute";
        art_netwait = act == "netwait";
        return;
    }
    if (act == "late" && art_holding)
        art_data(art_held, 0, false);
    if (act == "latereply" && art_holding)
        art_fail(art_held.seq, sp::err::busy);
    if (act == "late" || act == "latereply")
        art_holding = false;
    art_data(a, act == "total" ? 1 : act == "huge" ? (int64_t)(1u << 20) + 1 - (int64_t)art_size : 0, act == "short");
}

void art_push()
{
    for (int i = 0; i < 2; i++) {
        namespace t = sp::tag::ART_DATA;
        LinkWriter w;
        w.str(t::art, "a1").u32(t::total, 4).u32(t::offset, 0).bytes(t::data, "abcd", 4).flag(t::last, true);
        std::vector<uint8_t> p = svc_packet(sp::msg::ART_DATA, 0, ++seq, w);
        iovec io{p.data(), p.size()};
        msghdr mh{};
        mh.msg_iov = &io;
        mh.msg_iovlen = 1;
        while (sendmsg(kData, &mh, MSG_NOSIGNAL) < 0 && errno == EINTR) {
        }
    }
}

void start(const std::string& mode)
{
    hog = mode;
    if (mode == "crash") {
        abort();
    } else if (mode == "exit") {
        _exit(3);
    } else if (mode == "close") {
        _exit(0);
    } else if (mode == "artpush") {
        art_push();
    } else if (mode == "hangup") {
        close(kCtl);
        close(kData);
        usleep(2000000);
        _exit(0);
    } else if (mode == "hang") {
        while (true)
            pause();
    } else if (mode == "flood") {
        flooding = true;
    } else if (mode == "memory") {
        size_t got = 0;
        while (got < 64 * kMiB) {
            void* p = malloc(kMiB);
            if (!p)
                break;
            memset(p, 0x77, kMiB);
            blocks.push_back(p);
            got += kMiB;
        }
        notice("memory", std::to_string(got / kMiB));
    } else if (mode == "tmp") {
        const char* dir = getenv("TMPDIR");
        std::string path = std::string(dir && *dir ? dir : "/tmp") + "/svcdemo.hog";
        int f = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        std::vector<char> buf(kMiB, 't');
        for (int i = 0; f >= 0 && i < 16; i++)
            if (write(f, buf.data(), buf.size()) != (ssize_t)buf.size())
                break;
        if (f >= 0)
            close(f);
    } else if (mode == "sysv") {
        int id = shmget(IPC_PRIVATE, 16 * kMiB, IPC_CREAT | 0600);
        void* p = id >= 0 ? shmat(id, nullptr, 0) : (void*)-1;
        if (p != (void*)-1) {
            memset(p, 0x33, 16 * kMiB);
            shmdt(p);
        }
        notice("sysv", std::to_string(id));
    } else if (mode == "store") {
        store_put();
    } else if (mode == "rewrite" || mode == "spinrewrite") {
        open_card("r.bin", sp::val::FILE_MODE::rdwr);
    } else if (mode == "grow" || mode == "fallocate") {
        open_card("g.bin", sp::val::FILE_MODE::rdwr);
    } else if (mode == "netflip") {
        LinkWriter w;
        w.flag(sp::tag::NET_HOLD::hold, true).u8(sp::tag::NET_HOLD::reason, sp::val::HOLD_REASON::stream);
        send(sp::msg::NET_HOLD, 0, ++seq, w);
        LinkWriter z;
        z.flag(sp::tag::NET_HOLD::hold, false).u8(sp::tag::NET_HOLD::reason, sp::val::HOLD_REASON::report);
        send(sp::msg::NET_HOLD, 0, ++seq, z);
    } else if (mode == "netdl" || mode == "netradio" || mode == "netstream" || mode == "netold" || mode == "netoff" ||
               mode == "netmix" || mode == "netsplit") {
        namespace hr = sp::val::HOLD_REASON;
        uint32_t move = uint32_t(1) << hr::dlmove, dl = uint32_t(1) << hr::download, st = uint32_t(1) << hr::stream;
        uint8_t why = mode == "netstream" || mode == "netmix"  ? hr::stream
                      : mode == "netsplit" || mode == "netold" ? hr::dlmove
                                                               : hr::download;
        uint32_t set = mode == "netdl"                              ? dl | move
                       : mode == "netradio"                         ? dl
                       : mode == "netstream" || mode == "netsplit" ? st
                                                                    : st | move;
        LinkWriter w;
        w.flag(sp::tag::NET_HOLD::hold, mode != "netoff").u8(sp::tag::NET_HOLD::reason, why);
        if (mode != "netold" && mode != "netoff")
            w.u32(sp::tag::NET_HOLD::reasons, set);
        send(sp::msg::NET_HOLD, 0, ++seq, w);
    } else if (mode == "card" || mode == "fsize" || mode == "spinwrite") {
        open_card(mode == "card" ? "hog.bin" : mode == "fsize" ? "big.bin" : "grow.bin", sp::val::FILE_MODE::create);
    } else if (mode == "spin") {
        spin();
    } else if (mode == "ids") {
        notice("ids", ids());
    } else if (mode == "fds") {
        notice("fds", fds());
    } else if (mode == "status") {
        LinkWriter w;
        w.flag(sp::tag::STATUS::signedIn, true).str(sp::tag::STATUS::account, "night owl");
        send(sp::msg::STATUS, 0, ++seq, w);
    } else if (mode == "storeburst") {
        burst_put();
    } else if (mode == "unlinkwrite") {
        open_card("u.bin", sp::val::FILE_MODE::create);
    } else if (mode == "storeflood") {
        std::vector<uint8_t> chunk(1024, 0x5a);
        for (int i = 0; i < 50; i++) {
            LinkWriter w;
            w.str(sp::tag::STORE_PUT::name, "flood")
                .u32(sp::tag::STORE_PUT::offset, 0)
                .bytes(sp::tag::STORE_PUT::data, chunk.data(), chunk.size())
                .flag(sp::tag::STORE_PUT::last, true);
            send(sp::msg::STORE_PUT, (uint8_t)sp::flagWant, ++seq, w);
        }
    } else if (mode == "mmap" || mode == "park" || mode == "sendfd" || mode == "read" || mode == "fork") {
        open_card("data.bin", sp::val::FILE_MODE::read);
    } else if (mode == "log") {
        for (int i = 0; i < 200; i++)
            fprintf(stderr, "line %d \x1b[31mred\x07\tend\n", i);
        fflush(stderr);
    } else if (mode == "net") {
        LinkWriter w;
        w.flag(sp::tag::NET_HOLD::hold, true).u8(sp::tag::NET_HOLD::reason, sp::val::HOLD_REASON::stream);
        send(sp::msg::NET_HOLD, 0, ++seq, w);
    }
}

void opened(int f)
{
    if (f < 0) {
        notice("open", "refused");
        return;
    }
    if (hog == "mmap") {
        struct stat st;
        fstat(f, &st);
        mapped = mmap(nullptr, st.st_size > 0 ? (size_t)st.st_size : 1, PROT_READ, MAP_SHARED, f, 0);
        close(f);
        notice("mmap", mapped == MAP_FAILED ? "failed" : "mapped");
    } else if (hog == "park") {
        socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, park);
        char b = 'p';
        iovec io{&b, 1};
        msghdr m{};
        m.msg_iov = &io;
        m.msg_iovlen = 1;
        alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))] = {};
        m.msg_control = ctl;
        m.msg_controllen = sizeof ctl;
        cmsghdr* c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &f, sizeof(int));
        bool ok = sendmsg(park[0], &m, MSG_NOSIGNAL) == 1;
        close(f);
        notice("park", ok ? "parked" : "failed");
    } else if (hog == "sendfd") {
        LinkWriter w;
        w.str(sp::tag::NOTICE::title, "sendfd");
        send(sp::msg::NOTICE, 0, ++seq, w, f);
        close(f);
    } else if (hog == "fork") {
        pid_t c = fork();
        if (c == 0) {
            close(kCtl);
            close(4);
            void* m = mmap(nullptr, 1, PROT_READ, MAP_SHARED, f, 0);
            (void)m;
            while (true)
                pause();
        }
        close(f);
        notice("fork", std::to_string(c));
    } else if (hog == "rewrite" || hog == "grow") {
        std::vector<char> buf(hog == "grow" ? kMiB : 128 * 1024, 'r');
        ssize_t n = hog == "grow" ? pwrite_at(f, buf.data(), buf.size(), lseek(f, 0, SEEK_END))
                                  : pwrite_at(f, buf.data(), buf.size(), 0);
        close(f);
        notice(hog, std::to_string(n));
    } else if (hog == "fallocate") {
        int r = fallocate(f, FALLOC_FL_KEEP_SIZE, lseek(f, 0, SEEK_END), kMiB);
        grow_fd = f;
        notice(hog, std::to_string(r));
    } else if (hog == "spinrewrite") {
        in_place = true;
        grow_fd = f;
        spin();
    } else if (hog == "spinwrite") {
        grow_fd = f;
        spin();
    } else if (hog == "unlinkwrite") {
        card_fd = f;
        LinkWriter w;
        w.str(sp::tag::FILE_UNLINK::path, "u.bin");
        ask(sp::msg::FILE_UNLINK, w);
    } else if (hog == "read") {
        char b[16];
        ssize_t n = read(f, b, sizeof b);
        close(f);
        notice("read", std::to_string(n));
    } else {
        card_fd = f;
        writing = true;
    }
}

void reply(const SvcMessage& m, int f)
{
    if (m.frame.seq != wait_seq || m.frame.type != wait_type) {
        if (f >= 0)
            close(f);
        return;
    }
    wait_seq = 0;
    bool err = m.frame.flags & sp::flagError;
    if (m.frame.type == sp::msg::FILE_OPEN && reserving) {
        reserving = false;
        if (err && f >= 0)
            close(f);
        else if (f >= 0)
            reserved_fd = f;
        notice("reserve", err ? "refused " + std::to_string(m.body.u("code")) : "ok");
    } else if (m.frame.type == sp::msg::FILE_OPEN) {
        if (err && f >= 0)
            close(f);
        opened(err ? -1 : f);
    } else if (m.frame.type == sp::msg::FILE_UNLINK && dl_tree) {
        dl_trees++;
        if (!err && m.body.u("more")) {
            LinkWriter w;
            w.str(sp::tag::FILE_UNLINK::path, "k").flag(sp::tag::FILE_UNLINK::tree, true);
            ask(sp::msg::FILE_UNLINK, w);
        } else {
            dl_tree = false;
            notice("tree", err ? "refused" : std::to_string(dl_trees));
        }
    } else if (m.frame.type == sp::msg::FILE_UNLINK) {
        writing = !err;
        if (err)
            notice("unlink", "refused");
    } else if (m.frame.type == sp::msg::STORE_PUT && hog == "storeburst") {
        if (err && m.body.u("code") == sp::err::busy) {
            if (burst_busy++ == 0)
                notice("busy", "");
            usleep(300000);
            burst_put();
        } else if (err) {
            notice("burst", "refused " + std::to_string(m.body.u("code")));
        } else if (++burst_ok < 6) {
            burst_put();
        } else {
            notice("burst", std::to_string(burst_ok) + " " + std::to_string(burst_busy));
        }
    } else if (m.frame.type == sp::msg::STORE_PUT) {
        if (err)
            notice("store", "refused " + std::to_string(store_off) + " " + std::to_string(m.body.u("code")));
        else
            store_put();
    }
}

bool track_rec(uint64_t key, LinkWriter& w)
{
    DemoTrack t;
    if (!demo_track(key, t))
        return false;
    namespace v = sp::tag::TrackView;
    const char* name = t.format == DemoFormat::Wav    ? "Demo WAV "
                       : t.format == DemoFormat::Adts ? "Demo AAC "
                                                      : "Demo FLAC ";
    LinkWriter e;
    e.u64(v::key, key)
        .str(v::title, name + std::to_string(t.track))
        .str(v::artist, kSvcDemoId)
        .str(v::album, "Demo")
        .str(v::albumArtist, kSvcDemoId)
        .u32(v::lengthMs, t.seconds * 1000)
        .u16(v::trackNo, t.track)
        .u16(v::discNo, 1)
        .u32(v::rate, t.rate)
        .u8(v::bits, t.bits)
        .u8(v::format, demo_format(t.format));
    w.rec(sp::tag::TRACKS::track, e);
    return true;
}

void tracks(const SvcMessage& m)
{
    fprintf(stderr, "trackinfo %zu\n", m.body.all("key").size());
    if (tracks_mode == "tracksmute" || (tracks_mode == "tracksdrop" && !dropped)) {
        dropped = true;
        return;
    }
    if (tracks_mode == "deaf" && !deafened) {
        deafened = true;
        usleep(3000000);
    }
    if (tracks_mode == "tracksone") {
        for (const LinkField* k : m.body.all("key")) {
            LinkWriter w;
            if (track_rec(k->u, w))
                send(sp::msg::TRACKS, 0, ++seq, w);
        }
        return;
    }
    std::vector<LinkWriter> packs(1);
    for (const LinkField* k : m.body.all("key")) {
        if (packs.back().size() + 512 > (size_t)sp::controlMax)
            packs.emplace_back();
        track_rec(k->u, packs.back());
    }
    for (int i = tracks_mode == "tracksagain" ? 3 : 1; i > 0; i--)
        for (const LinkWriter& w : packs)
            send(sp::msg::TRACKS, 0, ++seq, w);
}

void lyrics(const SvcMessage& m)
{
    fprintf(stderr, "lyricsget %016llx\n", (unsigned long long)m.body.u("key"));
    uint64_t key = m.body.u("key") + (lyrics_bad ? 1 : 0);
    DemoTrack t;
    LinkWriter w;
    w.u64(sp::tag::LYRICS::key, key);
    if (!demo_track(m.body.u("key"), t)) {
        w.flag(sp::tag::LYRICS::none, true);
    } else {
        std::string text = "[00:00.00]demo " + std::to_string(t.track) + "\n[00:01.00]svcdemo\n";
        w.bytes(sp::tag::LYRICS::text, text.data(), text.size());
    }
    send(sp::msg::LYRICS, 0, ++seq, w);
    LinkWriter tw;
    if (tracks_mode == "trackslyrics" && track_rec(m.body.u("key"), tw))
        send(sp::msg::TRACKS, 0, ++seq, tw);
}

DemoRow demo_song(uint8_t track, const std::string& by)
{
    DemoRow r;
    r.kind = sp::val::ROW_KIND::track;
    r.key = demo_key(track % 3 ? DemoFormat::Flac : DemoFormat::Wav, 30, track);
    r.title = std::string(track % 3 ? "Demo FLAC " : "Demo WAV ") + std::to_string(track);
    r.subtitle = by;
    return r;
}

DemoRow demo_link(uint8_t kind, const std::string& title, const std::string& sub, const std::string& node)
{
    DemoRow r;
    r.kind = kind;
    r.title = title;
    r.subtitle = sub;
    r.node = node;
    return r;
}

std::vector<DemoRow> demo_rows(const std::string& node, const std::string& query)
{
    namespace k = sp::val::ROW_KIND;
    std::vector<DemoRow> v;
    std::string fold = query;
    for (char& c : fold)
        c = (char)tolower((unsigned char)c);
    if (node == "favorites" || node == "search") {
        for (int i = 1; i <= 12; i++) {
            DemoRow r = demo_song((uint8_t)i, kSvcDemoId);
            std::string t = r.title;
            for (char& c : t)
                c = (char)tolower((unsigned char)c);
            if (node == "favorites" || t.find(fold) != std::string::npos)
                v.push_back(r);
        }
    } else if (node == "albums") {
        for (int i = 1; i <= 250; i++)
            v.push_back(demo_link(k::album, "Demo Album " + std::to_string(i), kSvcDemoId, "album:" + std::to_string(i)));
    } else if (node == "artists") {
        for (int i = 1; i <= 3; i++)
            v.push_back(demo_link(k::artist, "Demo Artist " + std::to_string(i), "2 albums, 6 songs",
                                  "artist:" + std::to_string(i)));
    } else if (node == "playlists") {
        for (int i = 1; i <= 2; i++)
            v.push_back(demo_link(k::playlist, "Demo Mix " + std::to_string(i), "8 songs", "playlist:" + std::to_string(i)));
    } else if (node.compare(0, 6, "album:") == 0 || node.compare(0, 9, "playlist:") == 0) {
        int n = atoi(node.c_str() + node.find(':') + 1);
        for (int j = 1; j <= 8; j++)
            v.push_back(demo_song((uint8_t)((n * 8 + j) % 250 + 1), kSvcDemoId));
    } else if (node == "downloads") {
        for (const auto& e : dl_rows) {
            DemoRow r = e.first.compare(0, 6, "album:") == 0 ? demo_link(k::album, "Demo Album " + e.first.substr(6),
                                                                         kSvcDemoId, e.first)
                                                             : demo_song((uint8_t)atoi(e.first.c_str()), kSvcDemoId);
            r.flags = e.second;
            v.push_back(r);
        }
        DemoRow o = demo_link(k::node, "old downloads", "12 MB", "old");
        o.flags = (uint32_t)sp::rowDownloaded;
        v.push_back(o);
    } else if (node.compare(0, 7, "artist:") == 0) {
        int n = atoi(node.c_str() + 7);
        for (int j = 1; j <= 2; j++)
            v.push_back(demo_link(k::album, "Demo Album " + std::to_string(n * 2 + j), "2026", "album:" + std::to_string(n * 2 + j)));
        for (int j = 1; j <= 6; j++)
            v.push_back(demo_song((uint8_t)(n * 6 + j), "Demo Album " + std::to_string(n * 2 + 1)));
    }
    return v;
}

int64_t mono_ms()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void page(const SvcMessage& m, bool search)
{
    std::string node = search ? "search" : m.body.str("node");
    if (page_mode == "crash")
        _exit(3);
    if (node == "refused" || node == "nocard" || node == "nonet") {
        LinkWriter e;
        e.u8(sp::tag::error::code, node == "nocard"  ? sp::err::noCard
                                   : node == "nonet" ? sp::err::noNetwork
                                                     : sp::err::refused);
        send(m.frame.type, (uint8_t)(sp::flagReply | sp::flagError), m.frame.seq, e);
        return;
    }
    if (node == "slow")
        return;
    std::vector<DemoRow> rows = demo_rows(node, search ? m.body.str("query") : "");
    uint32_t off = (uint32_t)m.body.u("offset"), count = (uint32_t)m.body.u("count");
    if (page_mode == "overcount")
        count += 5;
    namespace t = sp::tag::PAGE;
    LinkWriter w;
    w.str(t::node, page_mode == "wrongnode" ? node + "x" : node)
        .u32(t::offset, off)
        .u32(t::total, page_mode == "hugetotal" ? 0xFFFFFFFFu : (uint32_t)rows.size());
    for (uint32_t i = off; i < rows.size() && i - off < count && w.size() + 512 < (size_t)sp::controlMax; i++) {
        namespace r = sp::tag::Row;
        LinkWriter e;
        e.u8(r::kind, rows[i].kind).u64(r::key, rows[i].key).str(r::title, rows[i].title).str(r::subtitle, rows[i].subtitle);
        if (!rows[i].node.empty())
            e.str(r::node, rows[i].node);
        if (rows[i].flags)
            e.u32(r::flags, rows[i].flags);
        w.rec(t::row, e);
    }
    send(sp::msg::PAGE, 0, m.frame.seq, w);
}

void favorite(const SvcMessage& m)
{
    bool get = m.frame.type == sp::msg::FAVORITE_GET;
    if (get) {
        std::string keys;
        for (const LinkField* f : m.body.all("key")) {
            char b[24];
            snprintf(b, sizeof b, " %016llx", (unsigned long long)f->u);
            keys += b;
        }
        fprintf(stderr, "fav get%s\n", keys.c_str());
    } else {
        fprintf(stderr, "fav set %016llx %u node %d\n", (unsigned long long)m.body.u("key"), (unsigned)m.body.u("verb"),
                m.body.has("node") ? 1 : 0);
    }
    if (fav_mode == "crash" && !get)
        _exit(3);
    if (fav_mode == "hold")
        return;
    if (fav_mode == "nonet" || fav_mode == "notloaded" || fav_mode == "refused" || fav_mode == "nocard" ||
        fav_mode == "held" || fav_mode == "signedout") {
        LinkWriter e;
        e.u8(sp::tag::error::code, fav_mode == "nonet"       ? sp::err::noNetwork
                                   : fav_mode == "nocard"    ? sp::err::noCard
                                   : fav_mode == "held"      ? sp::err::held
                                   : fav_mode == "signedout" ? sp::err::signedOut
                                   : fav_mode == "notloaded" ? sp::err::busy
                                                             : sp::err::refused);
        if (fav_mode == "notloaded")
            e.str(sp::tag::error::text, "not loaded");
        send(m.frame.type, (uint8_t)(sp::flagReply | sp::flagError), m.frame.seq, e);
        return;
    }
    if (get) {
        LinkWriter w;
        for (const LinkField* f : m.body.all("key"))
            if (fav_keys.count(f->u))
                w.u64(sp::tag::FAVORITE_GET_reply::on, f->u);
        for (const LinkField* f : m.body.all("key"))
            if (!fav_keys.count(f->u))
                w.u64(sp::tag::FAVORITE_GET_reply::off, f->u);
        send(sp::msg::FAVORITE_GET, (uint8_t)sp::flagReply, m.frame.seq, w);
        return;
    }
    uint64_t key = m.body.u("key");
    if (m.body.u("verb") == sp::val::VERB::favorite)
        fav_keys.insert(key);
    else
        fav_keys.erase(key);
    uint64_t top = key >> 56;
    LinkWriter w;
    w.str(sp::tag::ACTION_reply::changed, top == sp::val::ROW_KIND::album    ? "albums"
                                          : top == sp::val::ROW_KIND::artist ? "artists"
                                                                             : "favorites");
    send(sp::msg::ACTION, (uint8_t)sp::flagReply, m.frame.seq, w);
}

void login_state(uint8_t status, const std::string& reason = "")
{
    int64_t wait = login_sent + 1100 - mono_ms();
    if (wait > 0)
        usleep((useconds_t)wait * 1000);
    login_sent = mono_ms();
    namespace t = sp::tag::LOGIN_STATE;
    LinkWriter w;
    w.u8(t::status, status).u8(t::kind, pkce_login ? sp::val::LOGIN_KIND::pkce : sp::val::LOGIN_KIND::deviceCode);
    if (status == sp::val::LOGIN_STATUS::pending && pkce_login) {
        w.str(t::authorizeUrl, "https://login.svcdemo.test/authorize?state=demo");
    } else if (status == sp::val::LOGIN_STATUS::pending) {
        bool bad = login_mode == "bad";
        w.str(t::uri, bad ? "https://elsewhere.test/DEMO1" : "https://link.svcdemo.test/DEMO1")
            .str(t::userCode, "DEMO1")
            .u32(t::expiresS, login_mode == "short" ? 2 : 300);
    }
    if (!reason.empty())
        w.str(t::reason, reason);
    send(sp::msg::LOGIN_STATE, 0, ++seq, w);
}

void store_login()
{
    if (store_out)
        return;
    std::string data = "demo listener";
    LinkWriter w;
    w.str(sp::tag::STORE_PUT::name, "login.bin")
        .u32(sp::tag::STORE_PUT::offset, 0)
        .bytes(sp::tag::STORE_PUT::data, data.data(), data.size())
        .flag(sp::tag::STORE_PUT::last, true);
    store_out = ++seq;
    send(sp::msg::STORE_PUT, (uint8_t)sp::flagWant, store_out, w);
}

void store_forget()
{
    if (store_out) {
        forget_due = true;
        return;
    }
    store_out = ++seq;
    if (store_clear) {
        send(sp::msg::STORE_CLEAR, (uint8_t)sp::flagWant, store_out, LinkWriter());
        return;
    }
    LinkWriter w;
    w.str(sp::tag::STORE_DEL::name, "login.bin");
    send(sp::msg::STORE_DEL, (uint8_t)sp::flagWant, store_out, w);
}

int64_t status_last = -1000000;
bool status_due = false, status_in = false;

void status(bool in)
{
    status_in = in;
    if (mono_ms() - status_last < 1100) {
        status_due = true;
        return;
    }
    status_due = false;
    status_last = mono_ms();
    LinkWriter w;
    w.flag(sp::tag::STATUS::signedIn, in);
    if (in)
        w.str(sp::tag::STATUS::account, "demo listener");
    for (const std::string& h : held)
        w.str(sp::tag::STATUS::secret, h);
    uint32_t done = 0;
    for (const auto& e : dl_rows)
        done += (e.second & sp::rowDownloaded) != 0;
    if (!dl_uncounted)
        w.u32(sp::tag::STATUS::downloads, done);
    w.u32(sp::tag::STATUS::queued, dl_queued).bytes(sp::tag::STATUS::dlKey, dl_key.data(), dl_key.size());
    if (dl_removing)
        w.flag(sp::tag::STATUS::removing, true);
    if (job_on)
        w.flag(sp::tag::STATUS::job, true);
    send(sp::msg::STATUS, 0, ++seq, w);
    if (job_on && !job_told)
        notice("job", "on");
    job_told = job_on;
}

void download(const SvcMessage& m)
{
    std::string node = m.body.str("node");
    uint64_t key = m.body.u("key");
    bool add = m.body.u("verb") == sp::val::VERB::download;
    fprintf(stderr, "dl %s %s %016llx\n", add ? "download" : "remove", node.c_str(), (unsigned long long)key);
    if (dl_mode == "hold") {
        dl_held = m.frame.seq;
        return;
    }
    if (dl_mode == "signedout" || dl_mode == "full" || dl_mode == "nospace" || dl_mode == "nocard" ||
        dl_mode == "refused") {
        LinkWriter e;
        e.u8(sp::tag::error::code, dl_mode == "signedout" ? sp::err::signedOut
                                   : dl_mode == "full"    ? sp::err::full
                                   : dl_mode == "nospace" ? sp::err::noSpace
                                   : dl_mode == "nocard"  ? sp::err::noCard
                                                          : sp::err::refused);
        send(sp::msg::ACTION, (uint8_t)(sp::flagReply | sp::flagError), m.frame.seq, e);
        return;
    }
    std::string id = node.empty() ? std::to_string(key >> 40 & 0xff) : node;
    if (node == "downloads" && !add)
        dl_rows.clear();
    else if (add)
        dl_rows[id] = (uint32_t)(sp::rowDownloaded | sp::rowLocal);
    else
        dl_rows.erase(id);
    LinkWriter w;
    w.str(sp::tag::ACTION_reply::changed, "downloads");
    send(sp::msg::ACTION, (uint8_t)sp::flagReply, m.frame.seq, w);
    LinkWriter r;
    r.str(sp::tag::REFRESH::node, "downloads");
    send(sp::msg::REFRESH, 0, ++seq, r);
    status(status_in);
}

void dl_pref(const std::string& v)
{
    dl_mode = v;
    if (v == "release" && dl_held) {
        LinkWriter w;
        w.str(sp::tag::ACTION_reply::changed, "downloads");
        send(sp::msg::ACTION, (uint8_t)sp::flagReply, dl_held, w);
        dl_held = 0;
    }
    if (v.compare(0, 6, "queued") == 0) {
        dl_queued = (uint32_t)atoi(v.c_str() + 6);
        status(status_in);
    }
    if (v == "key2") {
        dl_key = std::string(kSvcDemoDlKey2, 8);
        status(status_in);
    }
    if (v == "removing" || v == "removed") {
        dl_removing = v == "removing";
        status(status_in);
    }
    if (v == "uncounted" || v == "counted") {
        dl_uncounted = v == "uncounted";
        status(status_in);
    }
    if (v == "tree") {
        dl_tree = true;
        dl_trees = 0;
        LinkWriter w;
        w.str(sp::tag::FILE_UNLINK::path, "k").flag(sp::tag::FILE_UNLINK::tree, true);
        ask(sp::msg::FILE_UNLINK, w);
    }
}

void stream_pref(const std::string& v)
{
    if (!server)
        return;
    server->set_drip(v == "drip");
    server->set_hold(v == "hold");
    server->set_sized(v != "nosize");
    server->set_identity(v == "ident2" ? "2" : "1");
    server->set_fault(v == "offhi"       ? DemoFault::OffHi
                      : v == "pastlimit" ? DemoFault::PastLimit
                      : v == "oldgen"    ? DemoFault::OldGen
                      : v == "seekfail"  ? DemoFault::SeekFail
                                         : DemoFault::None);
    if (v == "change")
        server->set_change(0, DemoTrack{}, 65536);
    if (v == "changelate")
        server->set_change(0, DemoTrack{}, 2u << 20);
    lyrics_bad = v == "lyricsbad";
    tracks_mode = v;
    if (v == "storeone")
        store_put();
}

void handle(const SvcMessage& m, int f)
{
    uint8_t type = m.frame.type;
    bool rep = m.frame.flags & (sp::flagReply | sp::flagError);
    if (rep && store_out && m.frame.seq == store_out) {
        if (f >= 0)
            close(f);
        store_out = 0;
        if (forget_due) {
            forget_due = false;
            store_forget();
        }
        return;
    }
    if (rep && type != sp::msg::PING && type != sp::msg::HELLO) {
        reply(m, f);
        return;
    }
    if (f >= 0)
        close(f);
    switch (type) {
    case sp::msg::HELLO:
        if (rep && server)
            server->set_changes(m.body.u("features") >> sp::feature::changed & 1);
        if (rep)
            store_clear = m.body.u("features") >> sp::feature::storeClear & 1;
        if (rep) {
            last_fault = m.body.u("lastFault") != 0;
            fprintf(stderr, "hello lastFault %d\n", last_fault ? 1 : 0);
        }
        break;
    case sp::msg::PING:
        if (!rep)
            send(sp::msg::PING, (uint8_t)sp::flagReply, m.frame.seq, LinkWriter());
        break;
    case sp::msg::QUIT:
        if (quit_log)
            fprintf(stderr, "quit reason %u\n", (unsigned)m.body.u("reason"));
        if (dl_mode == "quitstatus") {
            status_last = -1000000;
            dl_removing = true;
            status(status_in);
            usleep(500000);
        }
        if (hog != "mmap" && hog != "park" && hog != "sendfd")
            _exit(0);
        break;
    case sp::msg::SET_UPDATE:
        if (m.body.u("due"))
            fprintf(stderr, "update due\n");
        break;
    case sp::msg::SET_PREFS: {
        prefs_seen++;
        if (m.body.has("debug") && (m.body.u("debug") != 0) != debug_on) {
            debug_on = !debug_on;
            fprintf(stderr, "debug %s %d\n", debug_on ? "on" : "off", prefs_seen);
            if (server)
                server->set_log(debug_on);
        }
        std::map<std::string, std::string> was;
        was.swap(prefs_now);
        for (const LinkField* p : m.body.all("pref")) {
            LinkBody b;
            b.fields = p->rec;
            auto w = was.find(b.str("key"));
            prefs_now[b.str("key")] = b.str("value");
            if (w != was.end() && w->second == b.str("value"))
                continue;
            if (b.str("key") == "hog" && (hog.empty() || !hog.compare(0, 3, "net")))
                start(b.str("value"));
            if (b.str("key") == "stream")
                stream_pref(b.str("value"));
            if (b.str("key") == "page")
                page_mode = b.str("value");
            if (b.str("key") == "fav")
                fav_mode = b.str("value");
            if (b.str("key") == "secret") {
                std::string v = b.str("value");
                bool release = v.compare(0, 7, "release") == 0;
                size_t n = !release ? 0 : v.size() > 7 ? strtoul(v.c_str() + 7, nullptr, 10) : secret_held.size();
                n = std::min(n, secret_held.size());
                for (size_t i = 0; i < n; i++)
                    send(sp::msg::SET_SECRET, (uint8_t)sp::flagReply, secret_held[i], LinkWriter());
                secret_held.erase(secret_held.begin(), secret_held.begin() + (std::ptrdiff_t)n);
                secret_mode = v == "release" ? "" : release ? "hold" : v;
            }
            if (b.str("key") == "dl")
                dl_pref(b.str("value"));
            if (b.str("key") == "job") {
                job_on = b.str("value") == "on";
                status(status_in);
            }
            if (b.str("key") == "net") {
                LinkWriter w;
                w.flag(sp::tag::NET_HOLD::hold, b.str("value") == "on")
                    .u8(sp::tag::NET_HOLD::reason, sp::val::HOLD_REASON::stream);
                send(sp::msg::NET_HOLD, 0, ++seq, w);
            }
            if (b.str("key") == "reserve") {
                LinkWriter w;
                w.str(sp::tag::FILE_OPEN::path, "res.bin")
                    .u8(sp::tag::FILE_OPEN::mode, sp::val::FILE_MODE::create)
                    .u64(sp::tag::FILE_OPEN::reserve, strtoull(b.str("value").c_str(), nullptr, 10));
                reserving = true;
                ask(sp::msg::FILE_OPEN, w);
            }
            if (b.str("key") == "logout") {
                logout_mode = b.str("value");
                if (logout_mode == "release" && logout_held) {
                    logout_held = false;
                    held.clear();
                    login_state(sp::val::LOGIN_STATUS::signedOut);
                    status(false);
                    store_forget();
                }
                if (logout_mode == "expire" && logout_held) {
                    login_state(sp::val::LOGIN_STATUS::signedOut, "session expired");
                    status(false);
                }
            }
            if (b.str("key") == "art") {
                art_script.clear();
                std::string v = b.str("value");
                for (size_t a = 0; a < v.size();) {
                    size_t c = v.find('.', a);
                    art_script.push_back(v.substr(a, c == std::string::npos ? std::string::npos : c - a));
                    a = c == std::string::npos ? v.size() : c + 1;
                }
            }
            if (b.str("key") == "events") {
                event_script.clear();
                event_at = 0;
                std::string v = b.str("value");
                for (size_t a = 0; a < v.size();) {
                    size_t c = v.find('.', a);
                    event_script.push_back(v.substr(a, c == std::string::npos ? std::string::npos : c - a));
                    a = c == std::string::npos ? v.size() : c + 1;
                }
            }
            if (b.str("key") == "artsize")
                art_size = (uint32_t)strtoul(b.str("value").c_str(), nullptr, 10);
            if (b.str("key") == "keys") {
                std::string v = b.str("value");
                held.clear();
                for (size_t a = 0; a < v.size();) {
                    size_t c = v.find(',', a);
                    std::string n = v.substr(a, c == std::string::npos ? std::string::npos : c - a);
                    if (!n.empty() && n != "none")
                        held.push_back(n);
                    a = c == std::string::npos ? v.size() : c + 1;
                }
                status(false);
            }
            if (b.str("key") == "login") {
                login_mode = b.str("value");
                if (login_mode == "approve") {
                    login_state(sp::val::LOGIN_STATUS::done);
                    status(true);
                    store_login();
                } else if (login_mode == "deny") {
                    login_state(sp::val::LOGIN_STATUS::failed, "denied");
                }
            }
        }
        break;
    }
    case sp::msg::TRACK_INFO:
        tracks(m);
        break;
    case sp::msg::LYRICS_GET:
        lyrics(m);
        break;
    case sp::msg::ART_GET:
        art(m);
        break;
    case sp::msg::SET_CLOCK:
        fprintf(stderr, "setclock anchor %lld\n", (long long)m.body.i("anchorUnixS"));
        break;
    case sp::msg::SET_LINK:
        if (!m.body.u("up") && art_netwait) {
            art_netwait = false;
            art_fail(art_held.seq, sp::err::noNetwork);
        }
        break;
    case sp::msg::PAGE_GET:
    case sp::msg::SEARCH:
        page(m, type == sp::msg::SEARCH);
        break;
    case sp::msg::ACTION:
        if (m.body.u("verb") == sp::val::VERB::download || m.body.u("verb") == sp::val::VERB::remove)
            download(m);
        else
            favorite(m);
        break;
    case sp::msg::FAVORITE_GET:
        favorite(m);
        break;
    case sp::msg::LOGIN_START:
        fprintf(stderr, "login start\n");
        pkce_login = m.body.u("kind") == sp::val::LOGIN_KIND::pkce;
        if (login_mode != "mute")
            login_state(sp::val::LOGIN_STATUS::pending);
        break;
    case sp::msg::LOGIN_REDIRECT: {
        std::string url = m.body.str("url");
        if (pkce_login && url.find("code=") != std::string::npos && url.find("state=demo") != std::string::npos) {
            login_state(sp::val::LOGIN_STATUS::done);
            status(true);
            store_login();
        } else {
            login_state(sp::val::LOGIN_STATUS::failed, "state");
        }
        break;
    }
    case sp::msg::SET_SECRET: {
        std::string name = m.body.str("name");
        fprintf(stderr, "secret %s\n", name.c_str());
        if (std::find(held.begin(), held.end(), name) == held.end())
            held.push_back(name);
        if (secret_mode == "hold") {
            secret_held.push_back(m.frame.seq);
            notice("secret", std::to_string(secret_held.size()));
        } else if (secret_mode == "error") {
            LinkWriter e;
            e.u8(sp::tag::error::code, sp::err::refused);
            send(sp::msg::SET_SECRET, (uint8_t)(sp::flagReply | sp::flagError), m.frame.seq, e);
        } else {
            send(sp::msg::SET_SECRET, (uint8_t)sp::flagReply, m.frame.seq, LinkWriter());
        }
        break;
    }
    case sp::msg::LOGIN_CANCEL:
        login_state(sp::val::LOGIN_STATUS::cancelled);
        break;
    case sp::msg::LOGOUT:
        fprintf(stderr, "logout\n");
        if (logout_mode == "hold") {
            logout_held = true;
            break;
        }
        if (logout_mode == "fail") {
            login_state(sp::val::LOGIN_STATUS::failed, "store");
            status(true);
            break;
        }
        held.clear();
        login_state(sp::val::LOGIN_STATUS::signedOut);
        status(false);
        store_forget();
        break;
    case sp::msg::PLAY_EVENT: {
        namespace pr = sp::val::PLAY_RESULT;
        std::string play = m.body.str("play"), hex;
        char b[3];
        for (unsigned char c : play) {
            snprintf(b, sizeof b, "%02x", c);
            hex += b;
        }
        fprintf(stderr, "event %s key %016llx\n", hex.c_str(), (unsigned long long)m.body.u("key"));
        std::string step = event_script.empty() ? "done" : event_script[std::min(event_at++, event_script.size() - 1)];
        size_t c = step.find(':');
        std::string what = step.substr(0, c);
        uint32_t retry = c == std::string::npos ? 0 : (uint32_t)strtoul(step.c_str() + c + 1, nullptr, 10);
        if (what == "crash")
            abort();
        if (what == "silent")
            break;
        uint8_t result = what == "kept"      ? pr::kept
                         : what == "refused" ? pr::refused
                         : what == "parked"  ? pr::parked
                         : what == "offline" ? pr::offline
                                             : pr::done;
        if (what == "ghost" && !play.empty())
            play[0] = (char)(play[0] ^ 0xff);
        LinkWriter a;
        a.bytes(sp::tag::PlayAnswer::play, play.data(), play.size());
        if (what != "bare")
            a.u8(sp::tag::PlayAnswer::result, result);
        LinkWriter w;
        w.rec(sp::tag::EVENT_ACK::answer, a);
        if (retry)
            w.u32(sp::tag::EVENT_ACK::retryMs, retry);
        send(sp::msg::EVENT_ACK, 0, ++seq, w);
        break;
    }
    default:
        break;
    }
}

bool take(SvcMessage& out, int* f, bool wait)
{
    std::vector<uint8_t> buf((size_t)sp::controlMax + 1);
    iovec io{buf.data(), buf.size()};
    msghdr m{};
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))] = {};
    m.msg_control = ctl;
    m.msg_controllen = sizeof ctl;
    *f = -1;
    ssize_t n;
    while ((n = recvmsg(kCtl, &m, MSG_CMSG_CLOEXEC | (wait ? 0 : MSG_DONTWAIT))) < 0 && errno == EINTR) {
    }
    if (n == 0)
        _exit(0);
    if (n < 0)
        return false;
    for (cmsghdr* c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
            memcpy(f, CMSG_DATA(c), sizeof(int));
    if (svc_parse(SvcSocket::Control, false, buf.data(), (size_t)n, out) != SvcFault::None || !out.known) {
        if (*f >= 0)
            close(*f);
        *f = -1;
        out.known = false;
    }
    return true;
}

bool take_data(SvcMessage& out)
{
    std::vector<uint8_t> buf((size_t)sp::dataMax + 1);
    ssize_t n;
    while ((n = recv(kData, buf.data(), buf.size(), MSG_DONTWAIT)) < 0 && errno == EINTR) {
    }
    if (n == 0)
        _exit(0);
    if (n < 0)
        return false;
    out.known = svc_parse(SvcSocket::Data, false, buf.data(), (size_t)n, out) == SvcFault::None && out.known;
    return true;
}

void flood()
{
    for (int i = 0; i < 64; i++) {
        LinkWriter w;
        w.str(sp::tag::NOTICE::title, "flood");
        if (!put(svc_packet(sp::msg::NOTICE, 0, ++seq, w), -1, false))
            break;
        LinkWriter p;
        p.str(sp::tag::PAGE::node, "home").u32(sp::tag::PAGE::offset, 0);
        if (!put(svc_packet(sp::msg::PAGE, 0, ++seq, p), -1, false))
            break;
    }
}

int write_manifest(const char* path, const char* kind)
{
    if (strcmp(kind, "dev") != 0 && strcmp(kind, "release") != 0) {
        fprintf(stderr, "usage: funeos-svcdemo manifest OUT dev|release\n");
        return 2;
    }
    LinkWriter w = svc_manifest_write(svc_demo_manifest(strcmp(kind, "dev") == 0));
    std::string tmp = std::string(path) + ".tmp";
    int f = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    bool ok = f >= 0 && fchmod(f, 0644) == 0 && write(f, w.data().data(), w.size()) == (ssize_t)w.size();
    ok = f >= 0 && close(f) == 0 && ok;
    if (!ok || rename(tmp.c_str(), path) != 0) {
        unlink(tmp.c_str());
        fprintf(stderr, "funeos-svcdemo: cannot write %s\n", path);
        return 1;
    }
    return 0;
}

}

int main(int argc, char** argv)
{
    if (argc == 4 && strcmp(argv[1], "manifest") == 0)
        return write_manifest(argv[2], argv[3]);
    prctl(PR_SET_NAME, "funeos-svcdemo", 0, 0, 0);
    std::string id = kSvcDemoId;
    if (argc > 0 && strncmp(argv[0], "funeos-", 7) == 0 && svc_id_ok(argv[0] + 7))
        id = argv[0] + 7;
    if (const char* v = getenv("FUNEOS_SVCDEMO_VERSION"))
        hello_version = (uint32_t)strtoul(v, nullptr, 10);
    signal(SIGPIPE, SIG_IGN);
    SvcMessage first;
    int f;
    bool dumpable = false;
    if (take(first, &f, false) && first.known && first.frame.type == sp::msg::SET_PREFS) {
        for (const LinkField* p : first.body.all("pref")) {
            LinkBody b;
            b.fields = p->rec;
            std::string v = b.str("value");
            if (b.str("key") == "hog" && v == "nohello")
                while (true)
                    pause();
            if (b.str("key") == "hog" && v == "crash")
                abort();
            if (b.str("key") == "features" && v == "none")
                hello_feats = 0;
            if (b.str("key") == "dumpable" && v == "1")
                dumpable = true;
            if (b.str("key") == "quitlog" && v == "1")
                quit_log = true;
        }
    }
    if (!dumpable)
        prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    if (f >= 0)
        close(f);
    LinkWriter h;
    h.u32(sp::tag::HELLO::magic, (uint32_t)sp::magic)
        .u8(sp::tag::HELLO::major, (uint8_t)sp::major)
        .u8(sp::tag::HELLO::minor, (uint8_t)sp::minor)
        .u64(sp::tag::HELLO::features, hello_feats)
        .str(sp::tag::HELLO::id, id)
        .u32(sp::tag::HELLO::version, hello_version);
    send(sp::msg::HELLO, (uint8_t)sp::flagWant, ++seq, h);
    std::vector<char> chunk(kMiB, 'c');
    DemoServer streams(kData);
    streams.set_id(id);
    streams.set_reports(true);
    server = &streams;
    bool busy = false;
    while (true) {
        pollfd p[2] = {{kCtl, POLLIN, 0}, {kData, (short)(POLLIN | (streams.pending() ? POLLOUT : 0)), 0}};
        int n = ::poll(p, 2, flooding || writing || busy ? 0 : streams.streams() ? 10 : 100);
        if (n > 0 && p[0].revents) {
            SvcMessage m;
            int fd;
            while (take(m, &fd, false))
                if (m.known)
                    handle(m, fd);
        }
        if (n > 0 && p[1].revents) {
            SvcMessage m;
            while (take_data(m))
                if (m.known)
                    streams.handle(m);
        }
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        busy = streams.pump((int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
        if (!streams.flush())
            _exit(0);
        if (flooding)
            flood();
        if (status_due && mono_ms() - status_last >= 1100)
            status(status_in);
        if (writing && card_fd >= 0) {
            if (write(card_fd, chunk.data(), chunk.size()) == (ssize_t)chunk.size())
                written += chunk.size();
            else
                writing = false;
            if (hog == "card" || hog == "unlinkwrite")
                usleep(100000);
        }
    }
}
