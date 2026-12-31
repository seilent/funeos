#include "client.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/hex.h"
#include "../lib/util.h"
#include "../svc/spawn.h"

namespace fd {

static_assert(fa::kFxPortBlock == kFxBlock && fa::kFxPortDeep == kFxFrames, "the engine and the helper count alike");

namespace {

bool read_whole(const std::string& path, void* to, size_t n)
{
    int f = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (f < 0)
        return false;
    struct stat st;
    bool ok = fstat(f, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == (off_t)n;
    for (size_t at = 0; ok && at < n;) {
        ssize_t r = ::read(f, static_cast<char*>(to) + at, n - at);
        if (r < 0 && errno == EINTR)
            continue;
        ok = r > 0;
        at += ok ? (size_t)r : 0;
    }
    ::close(f);
    return ok;
}

bool vinyl_whole(size_t w)
{
    static constexpr struct {
        uint16_t from, to;
    } kWhole[] = {{0, 62}, {204, 205}, {211, 222}, {272, 352}, {494, 503}, {505, 601}, {833, 894}};
    for (const auto& r : kWhole)
        if (w >= r.from && w < r.to)
            return true;
    return false;
}

}

std::string fx_lib_build(const std::string& path)
{
    alignas(8) uint8_t head[4096];
    int f = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (f < 0)
        return "";
    ssize_t got;
    do
        got = pread(f, head, sizeof head, 0);
    while (got < 0 && errno == EINTR);
    ::close(f);
    const size_t n = got > 0 ? (size_t)got : 0;
    ElfW(Ehdr) e;
    if (n < sizeof e)
        return "";
    memcpy(&e, head, sizeof e);
    if (memcmp(e.e_ident, ELFMAG, SELFMAG) != 0 || e.e_phentsize != sizeof(ElfW(Phdr)) || e.e_phoff > n ||
        e.e_phnum > (n - e.e_phoff) / sizeof(ElfW(Phdr)))
        return "";
    for (size_t i = 0; i < e.e_phnum; i++) {
        ElfW(Phdr) p;
        memcpy(&p, head + e.e_phoff + i * sizeof p, sizeof p);
        if (p.p_type != PT_NOTE || p.p_offset > n || p.p_filesz > n - p.p_offset)
            continue;
        size_t at = p.p_offset;
        const size_t end = at + p.p_filesz;
        ElfW(Nhdr) h;
        while (end - at >= sizeof h) {
            memcpy(&h, head + at, sizeof h);
            at += sizeof h;
            const size_t name = ((size_t)h.n_namesz + 3) & ~(size_t)3, desc = ((size_t)h.n_descsz + 3) & ~(size_t)3;
            if (name > end - at || desc > end - at - name)
                return "";
            if (h.n_type == NT_GNU_BUILD_ID && h.n_namesz == 4 && h.n_descsz <= 32 &&
                !memcmp(head + at, "GNU", 4))
                return hex_str(head + at + name, h.n_descsz);
            at += name + desc;
        }
    }
    return "";
}

bool FxClient::fail(const char* step)
{
    why_ = step;
    int e = errno, st = 0;
    if (pid_ > 0) {
        pid_t r = waitpid(pid_, &st, WNOHANG);
        if (r == pid_) {
            why_ += WIFSIGNALED(st) ? ", signal " + std::to_string(WTERMSIG(st))
                                    : ", exit " + std::to_string(WEXITSTATUS(st));
            pid_ = -1;
        }
    } else if (e) {
        why_ += std::string(", ") + strerror(e);
    }
    stop();
    return false;
}

bool FxClient::area_open()
{
    if (area_)
        return true;
    int f = -1;
    if constexpr (board::kMemfd) {
        f = (int)syscall(SYS_memfd_create, kFxName, MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (f >= 0 && (ftruncate(f, sizeof(FxArea)) != 0 ||
                       fcntl(f, F_ADD_SEALS, F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) != 0)) {
            ::close(f);
            return false;
        }
    } else {
        std::string path = p_.run_dir + "/fx-" + std::to_string(getpid());
        f = ::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (f >= 0 && (unlink(path.c_str()) != 0 || fallocate(f, 0, 0, sizeof(FxArea)) != 0)) {
            ::close(f);
            return false;
        }
    }
    if (f < 0)
        return false;
    void* m = mmap(nullptr, sizeof(FxArea), PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
    if (m == MAP_FAILED) {
        ::close(f);
        return false;
    }
    area_ = static_cast<FxArea*>(m);
    area_fd_ = f;
    return true;
}

bool FxClient::tables_read()
{
    return read_whole(p_.tables + ".bin", area_->table, sizeof area_->table) &&
           read_whole(p_.tables + ".dcfg", area_->words, sizeof area_->words);
}

bool FxClient::vinyl_read(uint32_t type)
{
    if (vinyl_ == type)
        return true;
    std::vector<uint8_t> t;
    if (!read_file(p_.vinyl, t, 1 << 18, O_NOFOLLOW))
        return false;
    t.push_back(0);
    auto *at = reinterpret_cast<const char*>(t.data()), *last = at + t.size() - 1;
    std::string head = std::to_string(type);
    while (at < last) {
        const char* end = static_cast<const char*>(memchr(at, '\n', (size_t)(last - at)));
        end = end ? end : last;
        const char* cell = static_cast<const char*>(memchr(at, ',', (size_t)(end - at)));
        std::string name(at, cell ? cell : at);
        name.erase(name.find_last_not_of(' ') + 1);
        if (name != head) {
            at = end + 1;
            continue;
        }
        for (size_t w = 0; w < kFxVinylWords; w++) {
            if (!cell)
                return false;
            const char* from = cell + 1;
            char* to;
            if (vinyl_whole(w)) {
                area_->vinyl[w] = (uint32_t)strtoll(from, &to, 10);
            } else {
                float v = strtof(from, &to);
                memcpy(&area_->vinyl[w], &v, sizeof v);
            }
            if (to == from || to > end)
                return false;
            cell = static_cast<const char*>(memchr(to, ',', (size_t)(end - to)));
        }
        vinyl_ = type;
        return true;
    }
    return false;
}

bool FxClient::start(int nice)
{
    stop();
    errno = 0;
    why_.clear();
    if (!area_open())
        return fail("no shared memory");
    if (!tables_read())
        return fail("its tables were not read");
    int exe = ::open(p_.exe.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    int lib = ::open(p_.lib.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    int sv[2] = {-1, -1};
    struct stat st;
    const char* step = nullptr;
    if (exe < 0 || fstat(exe, &st) != 0)
        step = "its program was not opened";
    else if (!S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & (S_IWGRP | S_IWOTH)))
        step = "its program is not root's alone";
    else if (lib < 0)
        step = "Sony's library was not opened";
    else if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0)
        step = "no socket";
    if (!step) {
        SvcSpawn s;
        s.exe = exe;
        s.ctl = sv[1];
        s.data = lib;
        s.payload = area_fd_;
        s.log = 2;
        s.uid = (uid_t)p_.id;
        s.gid = (gid_t)p_.id;
        s.pdeath = s.strict = true;
        s.root = p_.root;
        if constexpr (!board::kExecveat)
            s.path = std::string("/") + kFxName;
        s.name = kFxName;
        s.limits = {{RLIMIT_AS, kFxAs}, {RLIMIT_NPROC, 1}, {RLIMIT_CORE, 0}, {RLIMIT_FSIZE, sizeof(FxArea)}};
        s.nice = nice;
        s.oom = 500;
        pid_ = svc_spawn(s);
        nice_ = nice;
        if (pid_ <= 0)
            step = "it was not forked";
    }
    int e = errno;
    for (int f : {exe, lib, sv[1]})
        if (f >= 0)
            ::close(f);
    ctl_ = sv[0];
    errno = e;
    if (step)
        return fail(step);
    log_event("funeos: sound effects helper %d started\n", (int)pid_);
    return true;
}

void FxClient::stop()
{
    if (ctl_ >= 0)
        ::close(ctl_);
    ctl_ = -1;
    if (pid_ > 0) {
        kill(pid_, SIGKILL);
        while (waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {
        }
    }
    pid_ = -1;
    if (area_)
        area_->cut = 0;
    seq_ = frames_ = vinyl_ = 0;
    ready_ = due_ = false;
}

bool FxClient::ask(FxAsk& a)
{
    if (ctl_ < 0 || due_)
        return fail("asked out of turn");
    a.seq = ++seq_;
    op_ = a.op;
    ssize_t n;
    do
        n = send(ctl_, &a, sizeof a, MSG_NOSIGNAL | MSG_DONTWAIT);
    while (n < 0 && errno == EINTR);
    if (n != (ssize_t)sizeof a)
        return fail("it takes no more");
    due_ = true;
    return true;
}

bool FxClient::set(const fa::FxFacts& f)
{
    errno = 0;
    if (f.vinyl && !vinyl_read(f.vinyl))
        return fail("its vinyl table was not read");
    FxAsk a;
    a.op = FxOp::Set;
    a.rate = f.rate;
    a.codec = f.codec;
    a.kbps = f.kbps;
    a.dsee = f.dsee;
    a.dc = f.dc;
    a.vinyl = f.vinyl;
    set_ = a;
    return ask(a);
}

bool FxClient::run(uint32_t frames)
{
    FxAsk a;
    a.op = FxOp::Run;
    a.frames = frames_ = frames;
    return ask(a);
}

void FxClient::cut()
{
    if (due_ && op_ == FxOp::Run)
        __atomic_store_n(&area_->cut, seq_, __ATOMIC_RELAXED);
}

fa::FxAnswer FxClient::take()
{
    fa::FxAnswer out;
    for (;;) {
        FxReply r;
        ssize_t n = ctl_ < 0 ? 0 : recv(ctl_, &r, sizeof r, MSG_DONTWAIT);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && errno == EAGAIN)
            return out;
        out.got = fa::FxGot::Failed;
        if (n != (ssize_t)sizeof r || r.magic != kFxMagic) {
            errno = 0;
            fail("it ended");
            return out;
        }
        if (!ready_ && r.op == FxOp::Ready && r.seq == 0) {
            ready_ = true;
            out.got = fa::FxGot::Wait;
            continue;
        }
        if (!ready_ || !due_ || r.op != op_ || r.seq != seq_ || r.status ||
            (op_ == FxOp::Run && r.frames != frames_)) {
            fail(r.status ? ("the library answered " + std::to_string(r.status)).c_str() : "its answer does not fit");
            return out;
        }
        due_ = false;
        out.got = op_ == FxOp::Set ? fa::FxGot::Set : fa::FxGot::Ran;
        out.frames = r.frames;
        out.delay = r.delay;
        if (op_ == FxOp::Set)
            log_info("funeos: sound effects set to %u Hz, codec %d, %d kbps, delay %u, dsee hx %u, dc phase %u, vinyl %u\n",
                     set_.rate, set_.codec, set_.kbps, r.delay, set_.dsee, set_.dc, set_.vinyl);
        return out;
    }
}

void FxClient::nice(int n)
{
    if (pid_ > 0 && n != nice_ && setpriority(PRIO_PROCESS, (id_t)pid_, n) == 0)
        nice_ = n;
}

}
