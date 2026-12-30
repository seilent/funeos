#include "owner.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <elf.h>
#include <fcntl.h>
#include <linux/seccomp.h>
#include <string_view>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"
#include "../svc/spawn.h"
#include "../svc/sweep.h"
#include "helper.h"

namespace fd {

namespace {

constexpr uint64_t kHashSpan = 64u << 10;
constexpr int kLogLines = 50;
constexpr size_t kLogLine = 512;
#ifndef FD_ALSA
constexpr uint64_t kReadHostCpuS = 60;
constexpr uint64_t kReadHostAsSlack = 64ull << 20;
constexpr bool kIdsFree = true;
#else
constexpr bool kIdsFree = board::kReadIdsFree;
#endif

const char* role_name(ReadRole r) { return r == ReadRole::Open ? "open" : "shelf"; }

const char* kind_name(ReadKind k)
{
    return k == ReadKind::Open ? "open" : k == ReadKind::Item ? "item" : k == ReadKind::Image ? "image" : "shelf";
}

int payload_make(const std::string& run_dir, const char* role, uint32_t n, uint32_t size)
{
    int fd = -1;
    auto fail = [&](const char* step) {
        int e = errno;
        if (fd >= 0)
            ::close(fd);
        fprintf(stderr, "funeos: read: %s payload %s: %s\n", role, step, strerror(e));
        errno = e;
        return -1;
    };
    if constexpr (board::kMemfd) {
        fd = (int)syscall(SYS_memfd_create, "funeos-read", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (fd < 0)
            return fail("memfd_create");
        if (ftruncate(fd, (off_t)size) != 0)
            return fail("size");
        if (fcntl(fd, F_ADD_SEALS, F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) != 0)
            return fail("seals");
        return fd;
    } else {
        if (run_dir.empty()) {
            errno = EINVAL;
            return fail("run dir");
        }
        std::string path = run_dir + "/read-" + role + "-" + std::to_string(getpid()) + "-" + std::to_string(n);
        fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0)
            return fail("open");
        if (unlink(path.c_str()) != 0)
            return fail("unlink");
#ifdef FD_ALSA
        constexpr unsigned long kTmpfs = 0x01021994;
        struct statfs fs {};
        if (fstatfs(fd, &fs) != 0)
            return fail("fstatfs");
        if ((unsigned long)fs.f_type != kTmpfs) {
            fprintf(stderr, "funeos: read: %s is type 0x%lx, not a tmpfs\n", run_dir.c_str(), (unsigned long)fs.f_type);
            errno = EINVAL;
            return fail("filesystem");
        }
#endif
        int r;
        do
            r = fallocate(fd, 0, 0, (off_t)size);
        while (r != 0 && errno == EINTR);
        if (r != 0)
            return fail("fallocate");
        return fd;
    }
}

int64_t budget_ns(ReadKind k)
{
    switch (k) {
    case ReadKind::Open:
        return kOpenBudgetNs;
    case ReadKind::Item:
        return kItemBudgetNs;
    case ReadKind::Image:
        return kImageBudgetNs;
    case ReadKind::Shelf:
        return kShelfBudgetNs;
    default:
        return 0;
    }
}

int64_t wall_ms(int64_t budget) { return 4 * (budget / 1000000) + 2000; }

uint64_t ru_ns(const rusage& ru)
{
    return (uint64_t)ru.ru_utime.tv_sec * 1000000000ull + (uint64_t)ru.ru_utime.tv_usec * 1000ull +
           (uint64_t)ru.ru_stime.tv_sec * 1000000000ull + (uint64_t)ru.ru_stime.tv_usec * 1000ull;
}

bool hash_range(int fd, uint64_t at, uint64_t n, uint64_t& h)
{
    char b[4096];
    while (n) {
        size_t want = n < sizeof b ? (size_t)n : sizeof b;
        ssize_t r = pread(fd, b, want, (off_t)at);
        if (r < 0 && errno == EINTR)
            continue;
        if (r != (ssize_t)want)
            return false;
        h = hash64(std::string_view(b, want), h);
        at += want;
        n -= want;
    }
    return true;
}

bool identity(int fd, uint64_t size, uint64_t& h)
{
    h = size;
    uint64_t head = std::min<uint64_t>(size, kHashSpan), tail = size > kHashSpan ? kHashSpan : 0;
    return hash_range(fd, 0, head, h) && (!tail || hash_range(fd, size - tail, tail, h));
}

char proc_state(pid_t pid)
{
    std::string s = read_small("/proc/" + std::to_string(pid) + "/stat");
    size_t at = s.rfind(')');
    return at != std::string::npos && at + 2 < s.size() ? s[at + 2] : 0;
}

bool filter_ready()
{
    errno = 0;
    bool has = prctl(PR_GET_SECCOMP, 0, 0, 0, 0) >= 0 || errno != EINVAL;
    if (has && prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, nullptr, 0, 0) != 0 && errno == EFAULT)
        return true;
    fprintf(stderr, "funeos: read: the kernel has %s, no book helper this run\n",
            has ? "seccomp but no seccomp filter" : "no seccomp");
    return false;
}

bool exe_map(int fd, uint64_t& span, uint64_t& rw, uint64_t& ro)
{
#if __SIZEOF_POINTER__ == 8
    using Ehdr = Elf64_Ehdr;
    using Phdr = Elf64_Phdr;
    constexpr unsigned char kClass = ELFCLASS64;
#else
    using Ehdr = Elf32_Ehdr;
    using Phdr = Elf32_Phdr;
    constexpr unsigned char kClass = ELFCLASS32;
#endif
    Ehdr e;
    if (pread(fd, &e, sizeof e, 0) != (ssize_t)sizeof e || memcmp(e.e_ident, ELFMAG, SELFMAG) != 0 ||
        e.e_ident[EI_CLASS] != kClass || e.e_phentsize != sizeof(Phdr) || !e.e_phnum || e.e_phnum > 64)
        return false;
    Phdr ph[64];
    size_t n = (size_t)e.e_phnum * sizeof(Phdr);
    if (pread(fd, ph, n, (off_t)e.e_phoff) != (ssize_t)n)
        return false;
    uint64_t page = (uint64_t)sysconf(_SC_PAGESIZE), lo = UINT64_MAX, hi = 0, w = 0, r = 0;
    bool fixed = e.e_type == ET_EXEC;
    for (unsigned i = 0; i < e.e_phnum; i++) {
        fixed = fixed && ph[i].p_type != PT_INTERP;
        if (ph[i].p_type == PT_GNU_RELRO) {
            uint64_t a = (uint64_t)ph[i].p_vaddr & ~(page - 1);
            uint64_t z = ((uint64_t)ph[i].p_vaddr + ph[i].p_memsz) & ~(page - 1);
            r = z > a ? z - a : 0;
        }
        if (ph[i].p_type != PT_LOAD)
            continue;
        uint64_t a = (uint64_t)ph[i].p_vaddr & ~(page - 1);
        uint64_t z = ((uint64_t)ph[i].p_vaddr + ph[i].p_memsz + page - 1) & ~(page - 1);
        lo = std::min(lo, a);
        hi = std::max(hi, z);
        if (ph[i].p_flags & PF_W)
            w += z - a;
    }
    if (hi <= lo)
        return false;
    span = hi - lo;
    rw = w;
    ro = fixed ? std::min(r, w) : 0;
    return true;
}

#ifdef FD_ALSA
uint64_t backstop_s(ReadRole r)
{
    int64_t most = r == ReadRole::Open ? std::max(kOpenBudgetNs, kItemBudgetNs) : kShelfBudgetNs;
    return (uint64_t)((most + 2000000000 + 999999999) / 1000000000);
}

bool dir_empty(int d)
{
    DIR* dd = fdopendir(d);
    if (!dd) {
        ::close(d);
        return false;
    }
    bool empty = true;
    while (dirent* e = readdir(dd))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            empty = false;
    closedir(dd);
    return empty;
}

void sweep_id(uid_t id)
{
    uid_kill("/proc", id);
    for (const SvcIpcObj& o : uid_ipc("/proc/sysvipc", id))
        ipc_drop(o);
}
#endif

int book_again(const ReadBook& b)
{
    std::string p = "/proc/self/fd/" + std::to_string(b.fd);
    int f = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (f >= 0 && (fstat(f, &st) != 0 || st.st_dev != b.dev || st.st_ino != b.ino)) {
        ::close(f);
        errno = ESTALE;
        return -1;
    }
    return f;
}

}

const char* read_class_name(ReadClass c)
{
    switch (c) {
    case ReadClass::None:
        return "none";
    case ReadClass::Run:
        return "run";
    case ReadClass::Time:
        return "time";
    case ReadClass::Book:
        return "book";
    }
    return "?";
}

void ReadRoom::set_mem(std::function<bool(long&, long&)> mem, long gate_kb)
{
    std::lock_guard<std::mutex> l(mu_);
    mem_ = std::move(mem);
    gate_ = gate_kb;
}

bool ReadRoom::take(long player_kb, long helper_kb, long resident_kb, ReadRole role, bool grow)
{
    std::lock_guard<std::mutex> l(mu_);
    long anon = -1, avail = -1, held = held_ > resident_kb ? held_ - resident_kb : 0;
    bool ok = mem_ && mem_(anon, avail) && anon >= 0 && avail >= 0 &&
              anon + player_kb <= gate_ - board::kAheadMarginKb &&
              avail - player_kb - helper_kb - held >= board::kAheadFloorKb;
    bool shelf = role == ReadRole::Shelf;
    if (grow) {
        log_info("funeos: read more memory %s, avail %ld kB anon %ld kB need %ld kB held %ld kB\n",
                 ok ? "given" : "not given", avail, anon, player_kb, held);
        held_ += ok ? player_kb : 0;
        return ok;
    }
    if (ok || !held_said_[shelf])
        (shelf ? log_info : log_event)(
            "funeos: read %s %s, avail %ld kB anon %ld kB need %ld + %ld kB held %ld kB\n", role_name(role),
            ok ? "admitted" : "held", avail, anon, player_kb, helper_kb, held);
    held_said_[shelf] = !ok;
    if (ok) {
        held_ += player_kb + helper_kb;
        shelf_live_ = shelf_live_ || shelf;
    }
    return ok;
}

void ReadRoom::give(long kb)
{
    std::lock_guard<std::mutex> l(mu_);
    held_ = held_ > kb ? held_ - kb : 0;
}

void ReadRoom::shelf_gone()
{
    std::lock_guard<std::mutex> l(mu_);
    shelf_live_ = false;
}

bool ReadRoom::open_wait()
{
    std::lock_guard<std::mutex> l(mu_);
    open_waits_ = true;
    return shelf_live_;
}

void ReadRoom::open_done()
{
    std::lock_guard<std::mutex> l(mu_);
    open_waits_ = false;
}

bool ReadSpace::open()
{
    if (!held_)
        return false;
    arena_ = std::make_unique<Arena>();
    if (arena_->init((size_t)kKb << 10))
        return true;
    close();
    return false;
}

void ReadSpace::close()
{
    arena_.reset();
    if (held_)
        room_.give(held_);
    held_ = 0;
    want_ = kFirstKb;
}

bool ReadSpace::grow(long helper_kb)
{
    if (!arena_ || held_ >= kKb ||
        !room_.take(kKb - held_, 0, (long)((arena_->used() + 1023) >> 10) + helper_kb, ReadRole::Open, true))
        return false;
    held_ = want_ = kKb;
    return true;
}

bool read_exe_hold(ReadBase& b)
{
    if constexpr (!kIdsFree)
        return false;
    b.exe = ::open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    if (b.exe < 0) {
        fprintf(stderr, "funeos: read: /proc/self/exe not opened: %s, no book helper this run\n", strerror(errno));
        return false;
    }
    if (!exe_map(b.exe, b.map, b.map_rw, b.map_ro)) {
        fprintf(stderr, "funeos: read: /proc/self/exe load headers not read, no book helper this run\n");
        ::close(b.exe);
        b.exe = -1;
        return false;
    }
    b.posture = filter_ready();
    return b.posture;
}

#ifdef FD_ALSA
void read_start(ReadBase& b, const std::string& run_dir)
{
    if constexpr (!board::kReadIdsFree)
        return;
    std::lock_guard<std::mutex> l(b.start_mu);
    if (b.started)
        return;
    b.started = true;
    sweep_id(read_id(ReadRole::Open));
    sweep_id(read_id(ReadRole::Shelf));
    b.root_dir = run_dir + "/read.root";
    bool made = mkdir(b.root_dir.c_str(), 0111) == 0;
    if (!made && errno != EEXIST) {
        fprintf(stderr, "funeos: read: %s not made: %s, no book helper this run\n", b.root_dir.c_str(),
                strerror(errno));
        return;
    }
    int d = ::open(b.root_dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    bool ok = d >= 0 && (!made || fchmod(d, 0111) == 0) && fstat(d, &st) == 0 && S_ISDIR(st.st_mode) &&
              st.st_uid == 0 && (st.st_mode & 07777) == 0111;
    if (d >= 0)
        ok = dir_empty(d) && ok;
    b.root = ok;
    if (!ok)
        fprintf(stderr, "funeos: read: %s is no empty root owned 0111 directory, no book helper this run\n",
                b.root_dir.c_str());
}
#endif

bool read_usable(const ReadBase& b)
{
#ifdef FD_ALSA
    if (!b.root)
        return false;
#endif
    return b.exe >= 0 && b.map && b.posture && kIdsFree;
}

ReadOpen read_book_open(const std::string& path, uint64_t size, int64_t mtime, ReadBook& out, ReadWhy& why)
{
    out = ReadBook{};
    why = ReadWhy::None;
    int f = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (f < 0) {
        why = errno == ELOOP ? ReadWhy::Link : ReadWhy::None;
        return errno == ENOENT ? ReadOpen::Absent : errno == ELOOP ? ReadOpen::Refused : ReadOpen::Io;
    }
    struct stat st;
    ReadOpen r = ReadOpen::Ok;
    int fl = -1;
    if (fstat(f, &st) != 0)
        r = ReadOpen::Io;
    else if (!S_ISREG(st.st_mode) || (uint64_t)st.st_size > kBookFileMax)
        r = ReadOpen::Refused;
    else if ((uint64_t)st.st_size != size || (int64_t)st.st_mtime != mtime)
        r = ReadOpen::Changed;
    else if ((fl = fcntl(f, F_GETFL)) < 0 || fcntl(f, F_SETFL, fl & ~O_NONBLOCK) != 0)
        r = ReadOpen::Io;
    if (r == ReadOpen::Refused)
        why = S_ISREG(st.st_mode) ? ReadWhy::Big : ReadWhy::Type;
    uint64_t h = 0;
    if (r == ReadOpen::Ok && !identity(f, size, h))
        r = ReadOpen::Io;
    if (r != ReadOpen::Ok) {
        ::close(f);
        return r;
    }
    out.fd = f;
    out.size = size;
    out.hash = h;
    out.mtime = mtime;
    out.dev = st.st_dev;
    out.ino = st.st_ino;
    return r;
}

void read_book_close(ReadBook& b)
{
    if (b.fd >= 0)
        ::close(b.fd);
    b.fd = -1;
}

ReadOwner::ReadOwner(ReadRole role, ReadBase& base) : role_(role), base_(base) {}

ReadOwner::~ReadOwner()
{
    end();
    for (int i = 0; i < 20 && pid_ > 0; i++) {
        reap_now();
        if (pid_ > 0)
            usleep(5000);
    }
    if (pid_ <= 0)
        return;
    gone();
#ifdef FD_ALSA
    if constexpr (board::kReadIdsFree)
        sweep_id(read_id(role_));
#endif
}

uint64_t ReadOwner::as_bytes() const
{
    return base_.map + read_book_bytes(role_, full_) + read_work_bytes(role_, full_) + read_heap_bytes(role_) +
           kReadStackBytes + ((uint64_t)kReadAsSlackKb << 10);
}

long ReadOwner::need_kb() const
{
    uint64_t b = base_.map_rw - base_.map_ro + read_book_bytes(role_, full_) + read_work_bytes(role_, full_) +
                 read_heap_bytes(role_) + kReadStackBytes + ((uint64_t)kReadTouchKb << 10) + read_payload_bytes(role_);
    return (long)((b + 1023) >> 10);
}

long ReadOwner::touched_kb() const
{
    unsigned long size = 0, resident = 0, shared = 0;
    std::string s = pid_ > 0 ? read_small("/proc/" + std::to_string(pid_) + "/statm") : std::string();
    if (sscanf(s.c_str(), "%lu %lu %lu", &size, &resident, &shared) != 3 || resident <= shared)
        return 0;
    struct stat st;
    long payload = memfd_ >= 0 && fstat(memfd_, &st) == 0 ? (long)(st.st_blocks / 2) : 0;
    return std::min((long)((uint64_t)(resident - shared) * (uint64_t)sysconf(_SC_PAGESIZE) >> 10) + payload, held_kb_);
}

ReadClass ReadOwner::spawn(const ReadBook& b, ReadSpace* space, int64_t now, bool full, bool wait)
{
    no_room_ = false;
    if (pid_ > 0 || has_due_ || b.fd < 0 || !read_usable(base_) || (space && &space->room_ != &base_.room))
        return ReadClass::Run;
    if (role_ == ReadRole::Shelf && base_.room.open_waits()) {
        no_room_ = true;
        return ReadClass::Run;
    }
    if (room_at_ >= 0 && now < room_at_)
        return ReadClass::Run;
    room_at_ = -1;
    full_ = full && role_ == ReadRole::Open;
    bool respawn = space && space->held_;
    long need = need_kb(), player_kb = space ? space->want_ - space->held_ : 0;
    long resident = respawn && space->arena_ ? (long)((space->arena_->used() + 1023) >> 10) : 0;
    if (!base_.room.take(player_kb, need, resident, role_)) {
        no_room_ = true;
        if (role_ == ReadRole::Shelf)
            return ReadClass::Run;
        bool ending = base_.room.open_wait();
        int64_t most = respawn && wait ? wall_ms(kItemBudgetNs) : kReadYieldMs;
        if (room_from_ < 0)
            room_from_ = now;
        bool soon = ending || now - room_from_ < kReadYieldMs;
        if (now < room_from_ + most)
            room_at_ = std::min(now + (soon ? kReadYieldStepMs : kReadRoomMs), room_from_ + most);
        else
            room_over();
        return ReadClass::Run;
    }
    if (role_ == ReadRole::Open)
        room_over();
    uint32_t size = (uint32_t)read_payload_bytes(role_);
    int mfd = payload_make(base_.run_dir, role_name(role_), payloads_++, size);
    int cs[2] = {-1, -1}, lp[2] = {-1, -1}, data = -1, fl = -1;
    bool ok = mfd >= 0 && socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, cs) == 0 &&
              (fl = fcntl(cs[0], F_GETFL)) >= 0 && fcntl(cs[0], F_SETFL, fl | O_NONBLOCK) == 0 &&
              pipe2(lp, O_CLOEXEC | O_NONBLOCK) == 0 && (data = book_again(b)) >= 0;
    int e = errno;
    pid_t pid = -1;
    if (ok) {
        SvcSpawn s;
        s.exe = base_.exe;
        s.ctl = cs[1];
        s.data = data;
        s.log = lp[1];
        s.payload = mfd;
        s.drop = false;
        s.pdeath = true;
        s.name = kReadName;
        s.nice = role_ == ReadRole::Open ? kReadOpenNice : kReadShelfNice;
        s.oom = kReadOom;
        s.env = {std::string(kReadRoleEnv) + "=" + (full_ ? kReadFullRole : role_name(role_)),
                 std::string(kReadParentEnv) + "=" + std::to_string(getpid())};
#ifdef FD_ALSA
        s.root = base_.root_dir;
        s.limits = {{RLIMIT_NOFILE, 0},
                    {RLIMIT_NPROC, 1},
                    {RLIMIT_AS, as_bytes()},
                    {RLIMIT_FSIZE, size},
                    {RLIMIT_CPU, backstop_s(role_)},
                    {RLIMIT_MEMLOCK, 0},
                    {RLIMIT_MSGQUEUE, 0},
                    {RLIMIT_CORE, 0},
                    {RLIMIT_STACK, kReadStackBytes}};
#else
        s.limits = {{RLIMIT_NPROC, 1},
#ifndef __SANITIZE_ADDRESS__
                    {RLIMIT_AS, as_bytes() + kReadHostAsSlack},
#endif
                    {RLIMIT_FSIZE, size},
                    {RLIMIT_CPU, kReadHostCpuS},
                    {RLIMIT_MEMLOCK, 0},
                    {RLIMIT_MSGQUEUE, 0},
                    {RLIMIT_CORE, 0},
                    {RLIMIT_STACK, kReadStackBytes}};
#endif
        pid = svc_spawn(s);
        e = errno;
    }
    for (int f : {cs[1], lp[1], data})
        if (f >= 0)
            ::close(f);
    if (pid <= 0) {
        for (int f : {cs[0], lp[0], mfd})
            if (f >= 0)
                ::close(f);
        base_.room.give(player_kb + need);
        if (role_ == ReadRole::Shelf)
            base_.room.shelf_gone();
        fprintf(stderr, "funeos: read: %s helper not started: %s\n", role_name(role_), strerror(e));
        return ReadClass::Run;
    }
    pid_ = pid;
    spawns_++;
    ctl_ = cs[0];
    log_ = lp[0];
    memfd_ = mfd;
    memfd_size_ = size;
    held_kb_ = need;
    if (space)
        space->held_ += player_kb;
    size_ = b.size;
    book_fd_ = b.fd;
    book_hash_ = b.hash;
    state_ = State::Starting;
    end_ = End::None;
    end_status_ = -1;
    seq_ = 0;
    cpu_ask_ = hard_s_ = 0;
    ready_seen_ = pending_ = killed_ = wall_slept_ = false;
    ready_by_ = now + kReadReadyMs;
    (role_ == ReadRole::Shelf ? log_info : log_event)("funeos: read %s helper %d started, need %ld kB\n",
                                                      role_name(role_), (int)pid, need);
    return ReadClass::None;
}

int ReadOwner::cpu_limit(int64_t budget)
{
    clockid_t c;
    timespec t{};
    if (int e = clock_getcpuclockid(pid_, &c))
        return e;
    if (clock_gettime(c, &t) != 0)
        return errno;
    uint64_t used = (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
    uint64_t soft = (used + (uint64_t)budget + 999999999ull) / 1000000000ull;
    uint64_t v[2] = {soft, soft + 1};
#ifndef FD_ALSA
    v[1] = kReadHostCpuS;
    v[0] = std::min(v[0], v[1]);
#endif
    if (syscall(SYS_prlimit64, (long)pid_, (long)RLIMIT_CPU, v, nullptr) != 0)
        return errno;
    cpu_ask_ = used;
    hard_s_ = v[1];
    return 0;
}

bool ReadOwner::ask(ReadKind kind, uint32_t index, uint32_t cap, int64_t now)
{
    if (state_ != State::Ready || !read_serves(role_, kind))
        return false;
    int64_t b = budget_ns(kind);
    if (int e = cpu_limit(b)) {
        fprintf(stderr, "funeos: read: %s helper %d cpu limit not set: %s\n", role_name(role_), (int)pid_,
                strerror(e));
        end_with(End::Run);
        return false;
    }
    ReadAsk a;
    a.kind = (uint16_t)kind;
    a.seq = seq_ + 1;
    a.index = index;
    a.size = size_;
    a.cap = std::min(cap, kind == ReadKind::Open ? std::min(memfd_size_, kOpenBlobMax) : memfd_size_);
    a.budget_ms = (uint32_t)(b / 1000000);
    ssize_t n = ::send(ctl_, &a, sizeof a, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (n != (ssize_t)sizeof a) {
        reap_now();
        end_with(End::Run);
        return false;
    }
    seq_ = a.seq;
    kind_ = kind;
    cap_ = a.cap;
    budget_ = b;
    pending_ = true;
    state_ = State::Busy;
    wall_by_ = now + wall_ms(b);
    return true;
}

int ReadOwner::take(ReadReply& r)
{
    iovec v{&r, sizeof r};
    msghdr m{};
    m.msg_iov = &v;
    m.msg_iovlen = 1;
    ssize_t n = recvmsg(ctl_, &m, MSG_DONTWAIT);
    if (n < 0)
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? -1 : 0;
    if (n == 0)
        return 0;
    return n == (ssize_t)sizeof r && !(m.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) ? 1 : 2;
}

bool ReadOwner::reply(const ReadReply& r, bool whole, int64_t now, ReadResult& out)
{
    bool fixed = whole && r.magic == kReadMagic && r.wire == kReadWire && r.role == (uint8_t)role_ &&
                 r.part < (uint8_t)ReadPart::Count && r.why < (uint8_t)ReadWhy::Count;
    if (state_ == State::Starting) {
        if (fixed && r.kind == (uint16_t)ReadKind::Ready && r.seq == 0 && r.status == (uint8_t)ReadStatus::Ok &&
            !r.part && !r.why && !r.length) {
            state_ = State::Ready;
            ready_seen_ = true;
            idle_at_ = now;
            log_info("funeos: read %s helper %d ready %lld ms after its spawn\n", role_name(role_), (int)pid_,
                     (long long)(now - ready_by_ + kReadReadyMs));
            out = ReadResult{};
            out.spawn = spawns_;
            return true;
        }
        end_with(End::Run);
        return false;
    }
    out = ReadResult{};
    out.kind = kind_;
    out.reply = r;
    out.spawn = spawns_;
    if (state_ != State::Busy) {
        out.cls = ReadClass::Book;
        end_with(End::Book);
        return true;
    }
    pending_ = false;
    bool ok = r.status == (uint8_t)ReadStatus::Ok, refused = r.status == (uint8_t)ReadStatus::Refused;
    bool time = r.status == (uint8_t)ReadStatus::Time, io = r.status == (uint8_t)ReadStatus::Io;
    bool good = fixed && r.kind == (uint16_t)kind_ && r.seq == seq_ && (ok || refused || time || io) &&
                (ok ? r.length >= 1 && r.length <= cap_ && r.length <= memfd_size_ && !r.part && !r.why
                    : r.length == 0) &&
                (!refused || r.part != (uint8_t)ReadPart::None) && ((!time && !io) || (!r.part && !r.why));
    if (good && ok) {
        state_ = State::Ready;
        idle_at_ = now;
        log_info("funeos: read %s helper %d %s reply %lld ms after its ask\n", role_name(role_), (int)pid_,
                 kind_name(kind_), (long long)(now - wall_by_ + wall_ms(budget_)));
        return true;
    }
    out.cls = !good || refused || (io && book_clean()) ? ReadClass::Book : time ? ReadClass::Time : ReadClass::Run;
    end_with(out.cls == ReadClass::Book ? End::Book : time ? End::Owner : End::Run);
    return true;
}

bool ReadOwner::book_clean() const
{
    uint64_t h = 0;
    return book_fd_ >= 0 && posix_fadvise(book_fd_, 0, (off_t)size_, POSIX_FADV_DONTNEED) == 0 &&
           identity(book_fd_, size_, h) && h == book_hash_;
}

void ReadOwner::drain(bool flush)
{
    char b[4096];
    for (int i = 0; log_ >= 0 && i < 4; i++) {
        ssize_t n = ::read(log_, b, sizeof b);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            break;
        if (n == 0) {
            ::close(log_);
            log_ = -1;
        }
        for (ssize_t k = 0; k < n; k++) {
            unsigned char c = (unsigned char)b[k];
            if (c == '\n')
                log_line();
            else if (log_part_.size() < kLogLine)
                log_part_ += c == '\t' ? ' ' : (c < 0x20 || c >= 0x7f) ? '?' : (char)c;
        }
    }
    if (!flush)
        return;
    if (!log_part_.empty())
        log_line();
    if (log_dropped_)
        fprintf(stderr, "funeos: read %s helper %d: %d lines dropped\n", role_name(role_), (int)pid_, log_dropped_);
    log_lines_ = log_dropped_ = 0;
}

void ReadOwner::log_line()
{
    if (!ready_seen_ && log_lines_ < kLogLines) {
        log_lines_++;
        fprintf(stderr, "funeos: read %s helper %d: %s\n", role_name(role_), (int)pid_, log_part_.c_str());
    } else if (!ready_seen_) {
        log_dropped_++;
    }
    log_part_.clear();
}

bool ReadOwner::poll(int64_t now, ReadResult& out)
{
    if (has_due_) {
        out = due_;
        has_due_ = false;
        return true;
    }
    if (pid_ <= 0)
        return false;
    drain(false);
    while (state_ != State::Ending && ctl_ >= 0) {
        ReadReply r;
        int got = take(r);
        if (got < 0)
            break;
        if (got == 0) {
            ::close(ctl_);
            ctl_ = -1;
            break;
        }
        if (reply(r, got == 1, now, out))
            return true;
    }
    if (pid_ > 0)
        reap_now();
    if (role_ == ReadRole::Shelf && pid_ > 0 && state_ != State::Ending && base_.room.open_waits()) {
        no_room_ = true;
        end_with(End::Owner);
    }
    if (pid_ > 0 && state_ == State::Starting && now >= ready_by_) {
        end_with(End::Run);
    } else if (pid_ > 0 && state_ == State::Busy && now >= wall_by_) {
        wall_slept_ = proc_state(pid_) == 'S';
        end_with(End::Wall);
    } else if (pid_ > 0 && state_ == State::Ready && role_ == ReadRole::Open && now - idle_at_ >= kReadIdleMs) {
        end_with(End::Owner);
    }
    if (!has_due_)
        return false;
    out = due_;
    has_due_ = false;
    return true;
}

void ReadOwner::end()
{
    if (role_ == ReadRole::Open)
        room_over();
    end_with(End::Owner);
}

void ReadOwner::room_over()
{
    room_at_ = room_from_ = -1;
    base_.room.open_done();
}

void ReadOwner::fail() { end_with(End::Book); }

void ReadOwner::end_with(End why)
{
    if (pid_ <= 0 || state_ == State::Ending)
        return;
    end_ = why;
    state_ = State::Ending;
    if (ctl_ >= 0) {
        ::close(ctl_);
        ctl_ = -1;
    }
    reap_now();
}

void ReadOwner::reap_now()
{
    int st = 0;
    rusage ru{};
    pid_t r;
    while ((r = wait4(pid_, &st, WNOHANG, &ru)) < 0 && errno == EINTR) {
    }
    if (r == 0) {
        if (state_ == State::Ending && !killed_) {
            ::kill(pid_, SIGKILL);
            killed_ = true;
        } else if (killed_ && reap_waits_ + 1 < kReadReapSteps) {
            reap_waits_++;
        }
        return;
    }
    if (r == pid_ && ready_seen_ && !pending_ && end_ == End::None && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL)
        end_ = End::Owner;
    end_status_ = r == pid_ ? st : -1;
    ReadClass cls = end_class(end_status_, ru);
    if (pending_ || !ready_seen_ || (end_ == End::None && cls != ReadClass::None)) {
        due_ = ReadResult{};
        due_.kind = pending_ ? kind_ : ReadKind::Ready;
        due_.cls = cls;
        due_.spawn = spawns_;
        has_due_ = true;
    }
    if (!ready_seen_ && end_ != End::Owner) {
        if (r != pid_)
            fprintf(stderr, "funeos: read %s helper %d ended before ready, status not read\n", role_name(role_),
                    (int)pid_);
        else if (WIFSIGNALED(st))
            fprintf(stderr, "funeos: read %s helper %d ended before ready, signal %d\n", role_name(role_), (int)pid_,
                    WTERMSIG(st));
        else
            fprintf(stderr, "funeos: read %s helper %d ended before ready, exit %d\n", role_name(role_), (int)pid_,
                    WEXITSTATUS(st));
    } else if (r == pid_ && WIFEXITED(st) && WEXITSTATUS(st) == kReadAskExit) {
        fprintf(stderr, "funeos: read %s helper %d refused an ask\n", role_name(role_), (int)pid_);
    }
    (role_ == ReadRole::Shelf ? log_info : log_event)("funeos: read %s helper %d ended, %s\n", role_name(role_),
                                                      (int)pid_, read_class_name(cls));
    gone();
}

ReadClass ReadOwner::end_class(int st, const rusage& ru) const
{
    if (!ready_seen_ || end_ == End::Owner || end_ == End::Run)
        return ReadClass::Run;
    if (end_ == End::Book)
        return ReadClass::Book;
    uint64_t cpu = ru_ns(ru);
    if (end_ == End::Wall)
        return cpu >= cpu_ask_ + (uint64_t)budget_ ? ReadClass::Time : wall_slept_ ? ReadClass::Book : ReadClass::Run;
    if (st < 0)
        return ReadClass::Run;
    if (WIFSIGNALED(st)) {
        int sig = WTERMSIG(st);
        if (sig == SIGXCPU)
            return ReadClass::Time;
        if (sig == SIGKILL)
            return hard_s_ && cpu >= hard_s_ * 1000000000ull ? ReadClass::Time : ReadClass::Run;
        return ReadClass::Book;
    }
    if (WIFEXITED(st) && WEXITSTATUS(st) == kReadAskExit)
        return ReadClass::Run;
    if (WIFEXITED(st))
        return WEXITSTATUS(st) != 0 || pending_ ? ReadClass::Book : ReadClass::None;
    return ReadClass::Run;
}

void ReadOwner::gone()
{
    drain(true);
    for (int* f : {&ctl_, &log_, &memfd_})
        if (*f >= 0) {
            ::close(*f);
            *f = -1;
        }
    base_.room.give(held_kb_);
    held_kb_ = 0;
    if (role_ == ReadRole::Shelf)
        base_.room.shelf_gone();
    pid_ = -1;
    book_fd_ = -1;
    memfd_size_ = 0;
    state_ = State::Idle;
    end_ = End::None;
    ready_seen_ = pending_ = killed_ = wall_slept_ = false;
    reap_waits_ = 0;
}

int64_t ReadOwner::next_at(int64_t now) const
{
    if (has_due_)
        return now;
    switch (state_) {
    case State::Starting:
        return ready_by_;
    case State::Busy:
        return wall_by_;
    case State::Ready:
        return role_ == ReadRole::Open ? idle_at_ + kReadIdleMs : -1;
    case State::Ending:
        return now + kReadReapMs[reap_waits_];
    case State::Idle:
        return room_at_;
    }
    return -1;
}

}
