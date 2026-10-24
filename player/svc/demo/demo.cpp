#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pthread.h>
#include <string>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../ipc.h"
#include "../proto.h"
#include "demo.h"

using namespace fd;

namespace {

namespace sp = svcproto;

constexpr int kCtl = 3;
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
bool flooding = false, writing = false;
int burst_ok = 0, burst_busy = 0;
uint64_t written = 0;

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
            ssize_t r = write(f, buf.data(), buf.size());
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

void start(const std::string& mode)
{
    hog = mode;
    if (mode == "crash") {
        abort();
    } else if (mode == "exit") {
        _exit(3);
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
    } else if (mode == "card" || mode == "fsize" || mode == "spinwrite") {
        open_card(mode == "card" ? "hog.bin" : mode == "fsize" ? "big.bin" : "grow.bin", sp::val::FILE_MODE::create);
    } else if (mode == "spin") {
        spin();
    } else if (mode == "ids") {
        notice("ids", ids());
    } else if (mode == "fds") {
        notice("fds", fds());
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
    if (m.frame.type == sp::msg::FILE_OPEN) {
        if (err && f >= 0)
            close(f);
        opened(err ? -1 : f);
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

void handle(const SvcMessage& m, int f)
{
    uint8_t type = m.frame.type;
    bool rep = m.frame.flags & (sp::flagReply | sp::flagError);
    if (rep && type != sp::msg::PING && type != sp::msg::HELLO) {
        reply(m, f);
        return;
    }
    if (f >= 0)
        close(f);
    switch (type) {
    case sp::msg::PING:
        if (!rep)
            send(sp::msg::PING, (uint8_t)sp::flagReply, m.frame.seq, LinkWriter());
        break;
    case sp::msg::QUIT:
        if (hog != "mmap" && hog != "park" && hog != "sendfd")
            _exit(0);
        break;
    case sp::msg::SET_PREFS:
        for (const LinkField* p : m.body.all("pref")) {
            LinkBody b;
            b.fields = p->rec;
            if (b.str("key") == "hog" && hog.empty())
                start(b.str("value"));
        }
        break;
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

}

int main()
{
    prctl(PR_SET_NAME, "funeos-svcdemo", 0, 0, 0);
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    signal(SIGPIPE, SIG_IGN);
    SvcMessage first;
    int f;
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
        }
    }
    if (f >= 0)
        close(f);
    LinkWriter h;
    h.u32(sp::tag::HELLO::magic, (uint32_t)sp::magic)
        .u8(sp::tag::HELLO::major, (uint8_t)sp::major)
        .u8(sp::tag::HELLO::minor, (uint8_t)sp::minor)
        .u64(sp::tag::HELLO::features, 0)
        .str(sp::tag::HELLO::id, kSvcDemoId)
        .u32(sp::tag::HELLO::version, kSvcDemoVersion);
    send(sp::msg::HELLO, (uint8_t)sp::flagWant, ++seq, h);
    std::vector<char> chunk(kMiB, 'c');
    while (true) {
        pollfd p{kCtl, POLLIN, 0};
        int n = ::poll(&p, 1, flooding || writing ? 0 : 100);
        if (n > 0) {
            SvcMessage m;
            int fd;
            while (take(m, &fd, false))
                if (m.known)
                    handle(m, fd);
        }
        if (flooding)
            flood();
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
