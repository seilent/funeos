#pragma once
#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <string>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "crashpath.h"
#include "fiber.h"

extern "C" char __etext[];

namespace fd::crash {

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kSanitized = true;
#else
constexpr bool kSanitized = false;
#endif

#if defined(__SANITIZE_THREAD__)
constexpr bool kTsan = true;
#else
constexpr bool kTsan = false;
#endif

inline constexpr int kSigs[] = {SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGILL, SIGTRAP, SIGSYS};
constexpr size_t kAltStack = 32768;
constexpr size_t kRecCap = 16384;
constexpr size_t kScan = 16384;
constexpr size_t kChunk = 4096;
constexpr int kMaxHits = 32;
constexpr int kMaxImages = 8;
constexpr int kMaxThreads = 64;
constexpr int kThreadHits = 6;
constexpr size_t kThreadBytes = 5000;
constexpr int kThreadMs = 20;
constexpr size_t kHelperCopy = 4096;
constexpr size_t kHungCap = 1024;
constexpr size_t kGoneCap = 1792;
constexpr size_t kEndCap = 256;
constexpr size_t kHelperCap = 4096 + kHungCap + kGoneCap + kEndCap;
static_assert(kHelperCap + 8192 <= kRecCap && kRecCap == 16384, "the launcher copies 16384 bytes of crash.rec");

struct Image {
    uintptr_t base = 0;
    size_t span = 0;
    char name[64] = {};
};

inline int g_fd = -1;
inline int g_pipe[2] = {-1, -1};
inline std::atomic<const char*> g_mark{nullptr};
inline std::atomic<uint32_t> g_beat{0};
inline std::atomic<int> g_claim{0};
inline std::atomic<void (*)()> g_first{nullptr};
inline std::atomic<void (*)()> g_restore{nullptr};
inline char g_prog[16] = "none";
inline char g_version[64] = "none";
inline uintptr_t g_base = 0, g_text0 = 0, g_text1 = 0;
inline Image g_img[kMaxImages];
inline std::atomic<int> g_nimg{0};
inline char g_head[4096];
inline char g_tail[1024];
inline char g_copy[kChunk];
inline char g_line[256];
inline size_t g_line_n = 0;
inline std::atomic<bool> g_asking{false};
inline std::atomic<int> g_ask{0};
inline std::atomic<bool> g_told{false};

inline char clean_byte(char c)
{
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')
        return c;
    if (c >= 'A' && c <= 'Z')
        return (char)(c - 'A' + 'a');
    return '_';
}

inline void clean(char* out, size_t cap, const char* in)
{
    if (!in || !*in)
        in = "none";
    size_t n = 0;
    for (; in[n] && n + 1 < cap; n++)
        out[n] = clean_byte(in[n]);
    out[n] = 0;
}

inline size_t hex(char* out, uint64_t v)
{
    char t[16];
    int n = 0;
    do {
        t[n++] = "0123456789abcdef"[v & 15];
        v >>= 4;
    } while (v);
    size_t k = 0;
    out[k++] = '0';
    out[k++] = 'x';
    while (n)
        out[k++] = t[--n];
    out[k] = 0;
    return k;
}

struct Out {
    char* p;
    char* end;
    void put(const char* s)
    {
        while (*s && p < end)
            *p++ = *s++;
    }
    void num(uint64_t v)
    {
        char b[20];
        size_t n = hex(b, v);
        for (size_t i = 0; i < n && p < end; i++)
            *p++ = b[i];
    }
    void key(const char* k, uint64_t v)
    {
        put(k);
        put(" ");
        num(v);
    }
    void name(const char* s)
    {
        char b[64];
        clean(b, sizeof b, s);
        put(b);
    }
    void text(const char* s, size_t cap)
    {
        for (size_t i = 0; i < cap && s[i] && p < end; i++)
            *p++ = (unsigned char)s[i] < 0x20 || s[i] == 0x7f ? '_' : s[i];
    }
    void reg(char c, int i, uint64_t v)
    {
        char k[4] = {c, (char)('0' + i / 10), (char)('0' + i % 10), 0};
        put(i % 4 ? " " : "");
        key(k, v);
        if (i % 4 == 3)
            put("\n");
    }
};

inline void write_all(int fd, const char* b, size_t n)
{
    while (n) {
        ssize_t w = write(fd, b, n);
        if (w <= 0)
            return;
        b += w;
        n -= (size_t)w;
    }
}

inline bool hit(uintptr_t v)
{
    if (v >= g_text0 && v < g_text1)
        return true;
    int n = g_nimg.load(std::memory_order_acquire);
    for (int i = 0; i < n; i++)
        if (v >= g_img[i].base && v - g_img[i].base < g_img[i].span)
            return true;
    return false;
}

inline int scan(uintptr_t sp, uintptr_t* hits, int max)
{
    if (g_pipe[0] < 0)
        return 0;
    int n = 0;
    uintptr_t a = sp & ~(uintptr_t)(sizeof(uintptr_t) - 1), stop = a + kScan;
    while (a < stop && n < max) {
        size_t len = kChunk - (a & (kChunk - 1));
        if (len > stop - a)
            len = stop - a;
        ssize_t w = write(g_pipe[1], (const void*)a, len);
        if (w <= 0)
            break;
        size_t got = 0;
        while (got < (size_t)w) {
            ssize_t r = read(g_pipe[0], g_copy + got, (size_t)w - got);
            if (r <= 0)
                return n;
            got += (size_t)r;
        }
        for (size_t o = 0; o + sizeof(uintptr_t) <= got && n < max; o += sizeof(uintptr_t)) {
            uintptr_t v;
            memcpy(&v, g_copy + o, sizeof v);
            if (hit(v))
                hits[n++] = v;
        }
        if ((size_t)w < len)
            break;
        a += len;
    }
    return n;
}

inline bool regs(Out& o, void* ucv, uint64_t& sp)
{
    const ucontext_t* uc = (const ucontext_t*)ucv;
#if defined(__aarch64__)
    const auto& m = uc->uc_mcontext;
    sp = m.sp;
    o.key("pc", m.pc);
    o.put(" ");
    o.key("sp", m.sp);
    o.put(" ");
    o.key("lr", m.regs[30]);
    o.put("\n");
    for (int i = 0; i < 31; i++)
        o.reg('x', i, m.regs[i]);
    o.put("\n");
    o.key("pstate", m.pstate);
    o.put("\n");
    return true;
#elif defined(__mips__)
    const auto& m = uc->uc_mcontext;
    sp = m.gregs[29];
    o.key("pc", m.pc);
    o.put(" ");
    o.key("sp", m.gregs[29]);
    o.put(" ");
    o.key("lr", m.gregs[31]);
    o.put("\n");
    for (int i = 0; i < 32; i++)
        o.reg('r', i, m.gregs[i]);
    return true;
#elif defined(__arm__)
    const auto& m = uc->uc_mcontext;
    sp = m.arm_sp;
    o.key("pc", m.arm_pc);
    o.put(" ");
    o.key("sp", m.arm_sp);
    o.put(" ");
    o.key("lr", m.arm_lr);
    o.put("\n");
    const unsigned long rs[] = {m.arm_r0, m.arm_r1, m.arm_r2, m.arm_r3, m.arm_r4, m.arm_r5, m.arm_r6,
                                m.arm_r7, m.arm_r8, m.arm_r9, m.arm_r10, m.arm_fp, m.arm_ip};
    for (int i = 0; i < 13; i++)
        o.reg('r', i, rs[i]);
    o.put("\n");
    o.key("cpsr", m.arm_cpsr);
    o.put("\n");
    return true;
#elif defined(__x86_64__)
    const greg_t* g = uc->uc_mcontext.gregs;
    sp = (uint64_t)g[REG_RSP];
    o.key("pc", (uint64_t)g[REG_RIP]);
    o.put(" ");
    o.key("sp", (uint64_t)g[REG_RSP]);
    o.put("\n");
    const struct {
        const char* name;
        int at;
    } rs[] = {{"rax", REG_RAX}, {"rbx", REG_RBX}, {"rcx", REG_RCX}, {"rdx", REG_RDX}, {"rsi", REG_RSI},
              {"rdi", REG_RDI}, {"rbp", REG_RBP}, {"r08", REG_R8},  {"r09", REG_R9},  {"r10", REG_R10},
              {"r11", REG_R11}, {"r12", REG_R12}, {"r13", REG_R13}, {"r14", REG_R14}, {"r15", REG_R15},
              {"eflags", REG_EFL}};
    int i = 0;
    for (const auto& r : rs) {
        o.put(i % 4 ? " " : "");
        o.key(r.name, (uint64_t)g[r.at]);
        if (++i % 4 == 0)
            o.put("\n");
    }
    return true;
#else
    (void)o;
    (void)uc;
    (void)sp;
    return false;
#endif
}

inline void where(void* ucv, uint64_t& pc, uint64_t& lr, uint64_t& sp)
{
    const ucontext_t* uc = (const ucontext_t*)ucv;
#if defined(__aarch64__)
    pc = uc->uc_mcontext.pc;
    lr = uc->uc_mcontext.regs[30];
    sp = uc->uc_mcontext.sp;
#elif defined(__mips__)
    pc = uc->uc_mcontext.pc;
    lr = uc->uc_mcontext.gregs[31];
    sp = uc->uc_mcontext.gregs[29];
#elif defined(__arm__)
    pc = uc->uc_mcontext.arm_pc;
    lr = uc->uc_mcontext.arm_lr;
    sp = uc->uc_mcontext.arm_sp;
#elif defined(__x86_64__)
    pc = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
    sp = (uint64_t)uc->uc_mcontext.gregs[REG_RSP];
    (void)lr;
#else
    (void)uc;
    (void)pc;
    (void)lr;
    (void)sp;
#endif
}

inline void tell(int tid, void* uc)
{
    int want = tid;
    if (!g_ask.compare_exchange_strong(want, 0))
        return;
    uint64_t pc = 0, lr = 0, sp = 0;
    where(uc, pc, lr, sp);
    char name[17] = {};
    prctl(PR_GET_NAME, name, 0, 0, 0);
    Out o{g_line, g_line + sizeof g_line - 1};
    o.key("thr", (uint64_t)tid);
    o.put(" ");
    o.name(name);
    o.put(" ");
    o.key("pc", pc);
    o.put(" ");
    o.key("lr", lr);
    o.put(" ret");
    uintptr_t hits[kThreadHits];
    int n = sp ? scan(Fiber::past_guard((uintptr_t)sp), hits, kThreadHits) : 0;
    for (int i = 0; i < n; i++) {
        o.put(" ");
        o.num(hits[i]);
    }
    *o.p++ = '\n';
    g_line_n = (size_t)(o.p - g_line);
    g_told.store(true, std::memory_order_release);
}

inline bool ask(int pid, int tid, size_t& wrote)
{
    g_told.store(false);
    g_ask.store(tid);
    bool sent = syscall(SYS_tgkill, pid, tid, SIGTRAP) == 0;
    timespec ms{0, 1000000};
    for (int i = 0; sent && i < kThreadMs && !g_told.load(std::memory_order_acquire); i++)
        nanosleep(&ms, nullptr);
    int want = tid;
    bool taken = !g_ask.compare_exchange_strong(want, 0);
    for (int i = 0; taken && i < kThreadMs && !g_told.load(std::memory_order_acquire); i++)
        nanosleep(&ms, nullptr);
    if (g_told.load(std::memory_order_acquire)) {
        write_all(g_fd, g_line, g_line_n);
        wrote += g_line_n;
        return true;
    }
    Out o{g_tail, g_tail + sizeof g_tail};
    o.key("thr", (uint64_t)tid);
    o.put(" silent\n");
    write_all(g_fd, g_tail, (size_t)(o.p - g_tail));
    wrote += (size_t)(o.p - g_tail);
    return !taken;
}

inline void others()
{
    int dir = open("/proc/self/task", O_RDONLY | O_DIRECTORY | O_CLOEXEC), pid = getpid();
    if (dir < 0)
        return;
    int self = (int)syscall(SYS_gettid), left = kMaxThreads;
    g_asking.store(true);
    alignas(8) char b[2048];
    size_t wrote = 0;
    long n;
    while (left > 0 && (n = syscall(SYS_getdents64, dir, b, sizeof b)) > 0)
        for (long at = 0; at < n && left > 0;) {
            uint16_t len;
            memcpy(&len, b + at + 16, sizeof len);
            int tid = 0;
            for (const char* c = b + at + 19; *c >= '0' && *c <= '9'; c++)
                tid = tid * 10 + (*c - '0');
            at += len;
            if (tid <= 0 || tid == self)
                continue;
            left = wrote < kThreadBytes && ask(pid, tid, wrote) ? left - 1 : 0;
        }
    close(dir);
}

inline void record(int sig, siginfo_t* si, void* uc)
{
    Out o{g_head, g_head + sizeof g_head};
    char thr[17] = {};
    prctl(PR_GET_NAME, thr, 0, 0, 0);
    o.put("crash 1 ");
    o.put(g_prog);
    o.put("\n");
    o.key("pid", (uint64_t)getpid());
    o.put(" ");
    o.key("tid", (uint64_t)syscall(SYS_gettid));
    o.put(" thread ");
    o.name(thr);
    o.put("\n");
    o.key("sig", (uint64_t)sig);
    o.put(" ");
    o.key("code", (uint32_t)si->si_code);
    o.put(" ");
    if (si->si_code > 0)
        o.key("addr", (uintptr_t)si->si_addr);
    else
        o.key("from", (uint32_t)si->si_pid);
    o.put("\nversion ");
    o.put(g_version);
    timespec ts{};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    o.put("\n");
    o.key("boot_ms", (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000);
    o.put("\nmark ");
    const char* m = g_mark.load(std::memory_order_acquire);
    o.name(m);
    o.put(" ");
    o.key("hb", g_beat.load(std::memory_order_relaxed));
    o.put("\n");
    if (tl_path[0]) {
        o.put("path ");
        o.text(tl_path, kPathCap);
        o.put("\n");
    }
    o.key("base", g_base);
    o.put(" text ");
    o.num(g_text0);
    o.put("-");
    o.num(g_text1);
    o.put("\n");
    uint64_t sp = 0;
    bool has = regs(o, uc, sp);
    if (has && Fiber::on_side((uintptr_t)sp))
        o.put("side saver-lay\n");
    int ni = g_nimg.load(std::memory_order_acquire);
    for (int i = 0; i < ni; i++) {
        o.put("img ");
        o.put(g_img[i].name);
        o.put(" ");
        o.num(g_img[i].base);
        o.put(" ");
        o.num(g_img[i].span);
        o.put("\n");
    }
    write_all(g_fd, g_head, (size_t)(o.p - g_head));
    Out t{g_tail, g_tail + sizeof g_tail};
    t.put("ret");
    uintptr_t hits[kMaxHits];
    int n = has ? scan(Fiber::past_guard((uintptr_t)sp), hits, kMaxHits) : 0;
    for (int i = 0; i < n; i++) {
        t.put(" ");
        t.num(hits[i]);
    }
    t.put("\n");
    write_all(g_fd, g_tail, (size_t)(t.p - g_tail));
    if (si->si_code <= 0 && si->si_pid != getpid())
        others();
    write_all(g_fd, "end\n", 4);
    fdatasync(g_fd);
}

inline void dfl(int sig)
{
    struct sigaction sa {};
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, nullptr);
}

inline void on_fault(int sig, siginfo_t* si, void* uc)
{
    if (sig == SIGTRAP && si->si_code == SI_TKILL && g_asking.load() && si->si_pid == getpid()) {
        tell((int)syscall(SYS_gettid), uc);
        return;
    }
    int no = 0;
    if (!g_claim.compare_exchange_strong(no, 1)) {
        timespec t{1, 0};
        nanosleep(&t, nullptr);
        dfl(sig);
        if (si->si_code <= 0)
            raise(sig);
        return;
    }
    if (void (*f)() = g_first.load())
        f();
    record(sig, si, uc);
    if (void (*f)() = g_restore.load())
        f();
    dfl(sig);
    raise(sig);
}

inline void fault_mask(sigset_t* s)
{
    for (int g : kSigs)
        sigdelset(s, g);
}

inline int open_record(const std::string& dir)
{
    std::string p = dir + "/crash.rec";
    int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    struct stat st {};
    if (fd >= 0 && (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))) {
        ::close(fd);
        return -1;
    }
    if (fd >= 0 && st.st_size > (off_t)kRecCap && ftruncate(fd, 0) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

inline int record_fd() { return g_fd; }

inline void mark(const char* name) { g_mark.store(name, std::memory_order_release); }

inline void beat(uint32_t seq) { g_beat.store(seq, std::memory_order_relaxed); }

inline void at_fault(void (*f)()) { g_restore.store(f); }

inline void before_record(void (*f)()) { g_first.store(f); }

inline std::atomic<bool> g_end{false};

inline void note(const std::string& why)
{
    std::string line = "funeos: " + why + "\n";
    write_all(2, line.data(), line.size());
    if (g_fd < 0 || g_fd == 2)
        return;
    write_all(g_fd, line.data() + 8, line.size() - 8);
    fdatasync(g_fd);
}

inline void lines(const std::string& s, bool keep)
{
    std::string all;
    for (size_t at = 0; at < s.size();) {
        size_t e = std::min(s.find('\n', at), s.size());
        all += "funeos: " + s.substr(at, e - at) + "\n";
        at = e + 1;
    }
    write_all(2, all.data(), all.size());
    if (!keep || g_fd < 0 || g_fd == 2)
        return;
    write_all(g_fd, s.data(), s.size());
    fdatasync(g_fd);
}

inline void end(const std::string& why)
{
    if (!g_end.exchange(true))
        note(why);
}

inline bool ended() { return g_end.load(); }

inline void add_image(const char* name, const void* base, size_t span)
{
    int n = g_nimg.load(std::memory_order_relaxed);
    if (n >= kMaxImages)
        return;
    clean(g_img[n].name, sizeof g_img[n].name, name);
    g_img[n].base = (uintptr_t)base;
    g_img[n].span = span;
    g_nimg.store(n + 1, std::memory_order_release);
}

inline void install(const char* prog, int fd, const char* version)
{
    if constexpr (kSanitized) {
        (void)prog;
        (void)fd;
        (void)version;
        return;
    }
    g_fd = fd >= 0 ? fd : 2;
    clean(g_prog, sizeof g_prog, prog);
    clean(g_version, sizeof g_version, version);
    if (pipe2(g_pipe, O_CLOEXEC) != 0)
        g_pipe[0] = g_pipe[1] = -1;
    dl_iterate_phdr(
        [](dl_phdr_info* i, size_t, void*) {
            g_base = (uintptr_t)i->dlpi_addr;
            for (int k = 0; k < i->dlpi_phnum; k++) {
                const auto& ph = i->dlpi_phdr[k];
                if (ph.p_type != PT_LOAD || !(ph.p_flags & PF_X))
                    continue;
                g_text0 = g_base + ph.p_vaddr;
                g_text1 = (uintptr_t)__etext > g_text0 ? (uintptr_t)__etext : g_text0 + ph.p_memsz;
                break;
            }
            return 1;
        },
        nullptr);
    void* alt = mmap(nullptr, kAltStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (alt != MAP_FAILED) {
        stack_t ss{};
        ss.ss_sp = alt;
        ss.ss_size = kAltStack;
        if (sigaltstack(&ss, nullptr) != 0)
            munmap(alt, kAltStack);
    }
    struct sigaction sa {};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    for (int g : kSigs)
        sigaddset(&sa.sa_mask, g);
    for (int g : kSigs)
        sigaction(g, &sa, nullptr);
}

class ThreadStack {
public:
    ThreadStack()
    {
        sigset_t s;
        sigemptyset(&s);
        for (int g : kSigs)
            sigaddset(&s, g);
        pthread_sigmask(SIG_UNBLOCK, &s, nullptr);
        if constexpr (kSanitized)
            return;
        void* p = mmap(nullptr, kAltStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED)
            return;
        stack_t ss{};
        ss.ss_sp = p;
        ss.ss_size = kAltStack;
        if (sigaltstack(&ss, nullptr) != 0) {
            munmap(p, kAltStack);
            return;
        }
        mem_ = p;
    }
    ~ThreadStack()
    {
        if (!mem_)
            return;
        stack_t ss{};
        ss.ss_flags = SS_DISABLE;
        sigaltstack(&ss, nullptr);
        munmap(mem_, kAltStack);
    }
    ThreadStack(const ThreadStack&) = delete;
    ThreadStack& operator=(const ThreadStack&) = delete;

private:
    void* mem_ = nullptr;
};

inline bool rec_line(const char* s, size_t n)
{
    if (n == 0 || s[0] == ' ' || s[n - 1] == ' ')
        return false;
    bool first = true;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == ' ') {
            if (s[i - 1] == ' ')
                return false;
            first = false;
            continue;
        }
        bool word = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (!word && (first || (c != '.' && c != '_' && c != '-')))
            return false;
    }
    return true;
}

inline void copy_helper(const std::string& log, int out)
{
    if (out < 0)
        return;
    int f = ::open(log.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (f < 0)
        return;
    std::string s;
    char b[4096];
    ssize_t r;
    while (s.size() < (1u << 20) && (r = read(f, b, sizeof b)) > 0)
        s.append(b, (size_t)r);
    ::close(f);
    const std::string head = "crash 1 funeos-gl\n";
    size_t at = std::string::npos;
    if (s.compare(0, head.size(), head) == 0)
        at = 0;
    size_t k = s.rfind("\n" + head);
    if (k != std::string::npos)
        at = k + 1;
    if (at == std::string::npos)
        return;
    s = s.substr(at, kHelperCopy);
    std::string keep;
    for (size_t i = 0; i < s.size();) {
        size_t e = s.find('\n', i);
        if (e == std::string::npos)
            break;
        if (rec_line(s.data() + i, e - i) && (i == 0 || s.compare(i, 6, "crash ") != 0))
            keep.append(s, i, e - i + 1);
        i = e + 1;
    }
    struct stat st {};
    if (fstat(out, &st) != 0 || (size_t)st.st_size + keep.size() > kHelperCap)
        return;
    write_all(out, keep.data(), keep.size());
}

}
