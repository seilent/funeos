#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr unsigned long kIoctl = 30000;
constexpr int kW = 720, kH = 1280, kPx = kW * kH, kStride = kW * 4;
constexpr uint32_t kBytes = kPx * 4, kCmdBytes = 4096, kHead = 32, kTail = 8, kWaitMs = 1000, kClear = 0xFF203040;

enum : uint32_t {
    kQueryChipIdentity = 1,
    kAllocNonPaged = 3,
    kFreeNonPaged = 4,
    kAllocLinear = 8,
    kRelease = 9,
    kLock = 14,
    kUnlock = 15,
    kUserSignal = 17,
    kSignal = 18,
    kCommit = 20,
    kReadRegister = 22,
    kChipInfo = 42,
    kAllocVirtualCmd = 52,
    kFreeVirtualCmd = 53,
    kBottomHalfUnlock = 73,
    kChipOptions = 74,
};

enum : uint32_t { kHw2D = 2, kPoolDefault = 1, kSurfBitmap = 6, kPipe2D = 1, kWherePixel = 4 };
enum : uint32_t { kSignalCreate = 0, kSignalDestroy = 1, kSignalWait = 3 };
enum : int32_t { kStatusTimeout = -15 };
constexpr uint32_t kObjCmdBuf = 'C' | 'M' << 8 | 'D' << 16 | (uint32_t)'B' << 24;

enum : uint32_t {
    kDeSrcAddress = 0x1200,
    kDeSrcStride = 0x1204,
    kDeSrcRotationConfig = 0x1208,
    kDeSrcConfig = 0x120C,
    kDeSrcOrigin = 0x1210,
    kDeSrcSize = 0x1214,
    kDeSrcColorBg = 0x1218,
    kDeSrcColorFg = 0x121C,
    kDeStretchLow = 0x1220,
    kDeStretchHigh = 0x1224,
    kDeDestAddress = 0x1228,
    kDeDestStride = 0x122C,
    kDeDestRotationConfig = 0x1230,
    kDeDestConfig = 0x1234,
    kDeRop = 0x125C,
    kDeClipTopLeft = 0x1260,
    kDeClipBottomRight = 0x1264,
    kDeClearByteMask = 0x1268,
    kDeConfig = 0x126C,
    kDeClearLow = 0x1270,
    kDeClearHigh = 0x1274,
    kDeSrcOriginFraction = 0x1278,
    kDeAlphaControl = 0x127C,
    kDeAlphaModes = 0x1280,
    kDeDestRotationHeight = 0x12B4,
    kDeSrcRotationHeight = 0x12B8,
    kDeRotAngle = 0x12BC,
    kDeClear32 = 0x12C0,
    kDeDestColorKey = 0x12C4,
    kDeGlobalSrcColor = 0x12C8,
    kDeGlobalDestColor = 0x12CC,
    kDeColorMultiply = 0x12D0,
    kDePeTransparency = 0x12D4,
    kDePeControl = 0x12D8,
    kDePeDitherLow = 0x12E8,
    kDePeDitherHigh = 0x12EC,
    kGlSemaphore = 0x3808,
    kGlFlush = 0x380C,
};

enum : uint32_t {
    kFeLoadState = 0x08000000,
    kFeDraw2D = 0x20000000,
    kFeStall = 0x48000000,
    kFmtA8R8G8B8 = 6,
    kCmdClear = 0x0000,
    kCmdBitBlt = 0x2000,
    kRop4 = 0x00300000,
    kBlendOne = 1,
    kBlendInversed = 3,
    kFlushPe2D = 0x8,
    kSyncFeToPe = 1 | 7 << 8,
};

struct Args {
    uint64_t in, in_size, out, out_size;
};

struct Commit {
    uint64_t context, command_buffer, delta, deltas[10], contexts[10], command_buffers[10], queue;
    uint32_t engine, shared, index, count;
    uint64_t stamp;
    uint32_t switched;
};

struct Iface {
    uint32_t command, hw, core;
    int32_t status;
    uint64_t handle;
    uint32_t pid, engine, ignore_tls, commit_mutex;
    union {
        struct {
            int32_t count;
            uint32_t types[10], ids[10];
        } chips;
        struct {
            uint32_t model, revision;
        } ident;
        struct {
            uint32_t profiler, fast_clear, power, mmu, compression, l1, secure;
        } options;
        struct {
            uint32_t bytes, alignment, type, flag, pool, node;
        } alloc;
        struct {
            uint32_t node;
        } release;
        struct {
            uint32_t node, cacheable, address;
            uint64_t memory;
            uint32_t gid;
            uint64_t physical;
        } lock;
        struct {
            uint64_t node;
            uint32_t type, pool, bytes, async;
        } unlock;
        struct {
            uint32_t node, type;
        } bh_unlock;
        struct {
            uint64_t bytes;
            uint32_t physical;
            uint64_t logical;
        } cmd;
        Commit commit;
        struct {
            uint32_t command;
            int32_t id;
            uint32_t manual_reset, wait, state;
        } user_signal;
        struct {
            uint64_t signal, aux, process;
            uint32_t where;
        } signal;
        struct {
            uint32_t address, data;
        } reg;
        uint8_t raw[360];
    } u;
};

struct Queue {
    uint64_t next;
    Iface iface;
};

struct CmdBuf {
    uint32_t type;
    uint64_t commit_count;
    uint32_t entry_pipe, exit_pipe, using2d, using3d, reserved_tail, physical;
    uint64_t logical;
    uint32_t bytes, start, offset, free;
    uint64_t last_reserve;
    uint32_t last_offset;
    uint64_t last_state_ptr;
    uint32_t last_state_address, last_state_count;
    uint64_t patch_head, next_cmdbuf, signal, prev, next, mirrors;
    uint32_t mirror_count;
};

static_assert(sizeof(Args) == 32, "DRIVER_ARGS");
static_assert(offsetof(Iface, u) == 40 && sizeof(Iface) == 400, "gcsHAL_INTERFACE");
static_assert(offsetof(Commit, deltas) == 24 && offsetof(Commit, command_buffers) == 184 &&
                  offsetof(Commit, queue) == 264 && offsetof(Commit, count) == 284 && sizeof(Commit) == 304,
              "gcsHAL_COMMIT");
static_assert(sizeof(Queue) == 408, "gcsQUEUE");
static_assert(offsetof(CmdBuf, reserved_tail) == 32 && offsetof(CmdBuf, logical) == 40 &&
                  offsetof(CmdBuf, offset) == 56 && offsetof(CmdBuf, last_state_ptr) == 80 &&
                  offsetof(CmdBuf, patch_head) == 96 && offsetof(CmdBuf, mirror_count) == 144 && sizeof(CmdBuf) == 152,
              "_gcoCMDBUF");

int dev = -1;

bool call(Iface& f, uint32_t command)
{
    f.command = command;
    f.hw = kHw2D;
    f.core = 0;
    Args a = {(uint64_t)(uintptr_t)&f, sizeof f, (uint64_t)(uintptr_t)&f, sizeof f};
    if (ioctl(dev, kIoctl, &a) != 0) {
        printf("RESULT ioctl command %u: %s\n", command, strerror(errno));
        return false;
    }
    if (f.status != 0 && f.status != kStatusTimeout)
        printf("RESULT command %u status %d\n", command, f.status);
    return f.status == 0;
}

int64_t now_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

uint32_t seed = 0x12345678;

uint32_t rnd()
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

inline uint32_t mul_un8(uint32_t a, uint32_t b)
{
    uint32_t t = a * b + 0x80;
    return (t + (t >> 8)) >> 8;
}

struct Surface {
    uint32_t node = 0, address = 0;
    uint32_t* cpu = nullptr;
};

bool surface(Surface& s, const char* name)
{
    Iface a{};
    a.u.alloc = {kBytes, 64, kSurfBitmap, 0, kPoolDefault, 0};
    if (!call(a, kAllocLinear))
        return false;
    s.node = a.u.alloc.node;
    Iface l{};
    l.u.lock.node = s.node;
    if (!call(l, kLock))
        return false;
    s.address = l.u.lock.address;
    s.cpu = (uint32_t*)(uintptr_t)l.u.lock.memory;
    printf("RESULT surface %s node %u pool %u gpu 0x%08x phys 0x%llx\n", name, s.node, a.u.alloc.pool, s.address,
           (unsigned long long)l.u.lock.physical);
    return s.cpu != nullptr;
}

void free_surface(const Surface& s)
{
    if (!s.node)
        return;
    if (s.cpu) {
        Iface u{};
        u.u.unlock.node = s.node;
        u.u.unlock.type = kSurfBitmap;
        if (call(u, kUnlock) && u.u.unlock.async) {
            Iface b{};
            b.u.bh_unlock = {s.node, kSurfBitmap};
            call(b, kBottomHalfUnlock);
        }
    }
    Iface r{};
    r.u.release.node = s.node;
    call(r, kRelease);
}

enum Op { kOpClear, kOpCopy, kOpOver, kOps };
const char* const kOpName[kOps] = {"clear", "copy", "over"};

struct Stream {
    uint32_t* p;
    uint32_t n;

    void word(uint32_t v) { p[n++] = v; }

    void state(uint32_t reg, uint32_t v)
    {
        word(kFeLoadState | 1 << 16 | reg >> 2);
        word(v);
    }
};

uint32_t build(uint32_t* words, Op op, uint32_t src, uint32_t dst)
{
    bool blit = op != kOpClear, over = op == kOpOver;
    const uint32_t states[][2] = {
        {kDeSrcAddress, blit ? src : 0},
        {kDeSrcStride, blit ? (uint32_t)kStride : 0},
        {kDeSrcRotationConfig, blit ? (uint32_t)kW : 0},
        {kDeSrcConfig, blit ? kFmtA8R8G8B8 << 24 | kFmtA8R8G8B8 : 0},
        {kDeSrcOrigin, 0},
        {kDeSrcSize, blit ? (uint32_t)(kH << 16 | kW) : 0},
        {kDeSrcColorBg, 0},
        {kDeSrcColorFg, 0},
        {kDeStretchLow, 0},
        {kDeStretchHigh, 0},
        {kDeDestAddress, dst},
        {kDeDestStride, kStride},
        {kDeDestRotationConfig, 0},
        {kDeDestConfig, kFmtA8R8G8B8 | (blit ? kCmdBitBlt : kCmdClear)},
        {kDeRop, kRop4 | 0xCC << 8 | 0xCC},
        {kDeClipTopLeft, 0},
        {kDeClipBottomRight, (uint32_t)(kH << 16 | kW)},
        {kDeConfig, 0},
        {kDeSrcOriginFraction, 0},
        {kDeAlphaControl, over ? 1u : 0u},
        {kDeAlphaModes, over ? kBlendOne << 24 | kBlendInversed << 28 : 0},
        {kDeDestRotationHeight, 0},
        {kDeSrcRotationHeight, 0},
        {kDeRotAngle, 0},
        {kDeClear32, kClear},
        {kDeClearByteMask, 0xFF},
        {kDeClearLow, kClear},
        {kDeClearHigh, kClear},
        {kDeDestColorKey, 0},
        {kDeGlobalSrcColor, 0},
        {kDeGlobalDestColor, 0},
        {kDeColorMultiply, 0},
        {kDePeTransparency, 0},
        {kDePeControl, 0},
        {kDePeDitherLow, ~0u},
        {kDePeDitherHigh, ~0u},
    };
    Stream s{words, 0};
    for (const auto& st : states)
        s.state(st[0], st[1]);
    s.word(kFeDraw2D | 1 << 8);
    s.word(0);
    s.word(0);
    s.word((uint32_t)(kH << 16 | kW));
    for (int i = 0; i < 3; i++)
        s.state(4, 0);
    s.state(kGlFlush, kFlushPe2D);
    s.state(kGlSemaphore, kSyncFeToPe);
    s.word(kFeStall);
    s.word(kSyncFeToPe);
    return s.n * 4;
}

struct Gpu {
    uint32_t cmd_physical = 0, cmd_alloc = 0, cmd_free = 0;
    uint8_t* cmd = nullptr;
    int32_t signal = 0;
    Surface src, dst;
};

enum Run { kRunOk, kRunFail, kRunHang };

Run submit(Gpu& g, Op op, int64_t* commit_ns)
{
    uint32_t bytes = build((uint32_t*)(g.cmd + kHead), op, g.src.address, g.dst.address);
    CmdBuf cb{};
    cb.type = kObjCmdBuf;
    cb.entry_pipe = cb.exit_pipe = kPipe2D;
    cb.using2d = 1;
    cb.reserved_tail = kTail;
    cb.physical = g.cmd_physical;
    cb.logical = (uint64_t)(uintptr_t)g.cmd;
    cb.bytes = kCmdBytes;
    cb.offset = kHead + bytes;
    cb.free = kCmdBytes - cb.offset - kTail;
    Queue q{};
    q.iface.command = kSignal;
    q.iface.hw = kHw2D;
    q.iface.u.signal = {(uint64_t)g.signal, 0, (uint64_t)getpid(), kWherePixel};
    Iface c{};
    c.u.commit.command_buffer = c.u.commit.command_buffers[0] = (uint64_t)(uintptr_t)&cb;
    c.u.commit.queue = (uint64_t)(uintptr_t)&q;
    c.u.commit.count = 1;
    __sync_synchronize();
    int64_t t = now_ns();
    if (!call(c, kCommit))
        return kRunFail;
    *commit_ns = now_ns() - t;
    Iface w{};
    w.u.user_signal = {kSignalWait, g.signal, 0, kWaitMs, 0};
    if (call(w, kUserSignal))
        return kRunOk;
    if (w.status != kStatusTimeout)
        return kRunFail;
    Iface r{};
    r.u.reg.address = 0x004;
    call(r, kReadRegister);
    printf("RESULT hang %s no signal in %u ms, idle 0x%08x\n", kOpName[op], kWaitMs, r.u.reg.data);
    return kRunHang;
}

void expect(Op op, const std::vector<uint32_t>& src, const std::vector<uint32_t>& base, bool scale256,
            std::vector<uint32_t>& out)
{
    for (int i = 0; i < kPx; i++) {
        if (op == kOpClear) {
            out[i] = kClear;
        } else if (op == kOpCopy) {
            out[i] = src[i];
        } else {
            uint32_t sp = src[i], dp = base[i], ia = 255 - (sp >> 24), o = 0;
            for (int k = 0; k < 32; k += 8) {
                uint32_t d = dp >> k & 0xFF, m = scale256 ? d * (ia + 1) >> 8 : mul_un8(d, ia);
                o |= std::min(m + (sp >> k & 0xFF), 255u) << k;
            }
            out[i] = o;
        }
    }
}

bool check(Op op, const char* ref, const uint32_t* got, const std::vector<uint32_t>& want)
{
    uint32_t mask = op == kOpOver ? 0xFFFFFF : 0xFFFFFFFF;
    int diff = 0, worst = 0, first = -1;
    for (int i = 0; i < kPx; i++) {
        uint32_t x = got[i] & mask, y = want[i] & mask;
        if (x == y)
            continue;
        if (first < 0)
            first = i;
        diff++;
        for (int k = 0; k < 32; k += 8)
            worst = std::max(worst, std::abs((int)(x >> k & 0xFF) - (int)(y >> k & 0xFF)));
    }
    printf("RESULT match %-5s %-7s diff_px %d max_channel_diff %d", kOpName[op], ref, diff, worst);
    if (first >= 0)
        printf(" first %d,%d got 0x%08x want 0x%08x", first % kW, first / kW, got[first], want[first]);
    printf("\n");
    return op == kOpOver ? worst <= 1 : diff == 0;
}

Run run(Gpu& g, Op op, int runs)
{
    std::vector<uint32_t> src(kPx), base(kPx), want(kPx), want256(kPx);
    for (auto& p : base)
        p = rnd();
    for (auto& p : src) {
        uint32_t v = rnd(), a = v >> 24;
        uint32_t pm = a << 24 | mul_un8(v >> 16 & 0xFF, a) << 16 | mul_un8(v >> 8 & 0xFF, a) << 8 | mul_un8(v & 0xFF, a);
        p = op == kOpOver ? pm : v | 0xFF000000;
    }
    std::copy(src.begin(), src.end(), g.src.cpu);
    std::copy(base.begin(), base.end(), g.dst.cpu);
    expect(op, src, base, false, want);
    expect(op, src, base, true, want256);
    int64_t commit_ns;
    Run r = submit(g, op, &commit_ns);
    if (r != kRunOk)
        return r;
    if (op == kOpOver)
        check(op, "256-a", g.dst.cpu, want256);
    if (!check(op, "cpu", g.dst.cpu, want))
        return kRunFail;
    std::vector<int64_t> total, commit;
    for (int i = 0; i < runs; i++) {
        int64_t t = now_ns();
        r = submit(g, op, &commit_ns);
        if (r != kRunOk)
            return r;
        total.push_back(now_ns() - t);
        commit.push_back(commit_ns);
    }
    if (runs == 0)
        return kRunOk;
    std::sort(total.begin(), total.end());
    std::sort(commit.begin(), commit.end());
    printf("RESULT time %-5s gc520 p50 %7.3f ms  p95 %7.3f ms  min %7.3f ms  max %7.3f ms  commit p50 %7.3f ms  p95 "
           "%7.3f ms\n",
           kOpName[op], total[total.size() / 2] / 1e6, total[total.size() * 95 / 100] / 1e6, total.front() / 1e6,
           total.back() / 1e6, commit[commit.size() / 2] / 1e6, commit[commit.size() * 95 / 100] / 1e6);
    fflush(stdout);
    return kRunOk;
}

bool setup(Gpu& g)
{
    Iface c{};
    if (!call(c, kChipInfo))
        return false;
    bool has2d = false;
    for (int i = 0; i < c.u.chips.count && i < 10; i++)
        has2d |= c.u.chips.types[i] == kHw2D;
    Iface id{};
    if (!has2d || !call(id, kQueryChipIdentity) || id.u.ident.model != 0x520) {
        printf("RESULT no GC520 2D core\n");
        return false;
    }
    Iface o{};
    if (!call(o, kChipOptions))
        return false;
    g.cmd_alloc = o.u.options.mmu ? kAllocVirtualCmd : kAllocNonPaged;
    g.cmd_free = o.u.options.mmu ? kFreeVirtualCmd : kFreeNonPaged;
    printf("RESULT options mmu %u power %u\n", o.u.options.mmu, o.u.options.power);
    Iface a{};
    a.u.cmd.bytes = kCmdBytes;
    if (!call(a, g.cmd_alloc) || a.u.cmd.bytes < kCmdBytes || !a.u.cmd.logical)
        return false;
    g.cmd_physical = a.u.cmd.physical;
    g.cmd = (uint8_t*)(uintptr_t)a.u.cmd.logical;
    memset(g.cmd, 0, kCmdBytes);
    Iface s{};
    s.u.user_signal.command = kSignalCreate;
    if (!call(s, kUserSignal))
        return false;
    g.signal = s.u.user_signal.id;
    return surface(g.src, "src") && surface(g.dst, "dst");
}

void teardown(Gpu& g)
{
    free_surface(g.dst);
    free_surface(g.src);
    if (g.signal) {
        Iface s{};
        s.u.user_signal.command = kSignalDestroy;
        s.u.user_signal.id = g.signal;
        call(s, kUserSignal);
    }
    if (g.cmd) {
        Iface f{};
        f.u.cmd = {kCmdBytes, g.cmd_physical, (uint64_t)(uintptr_t)g.cmd};
        call(f, g.cmd_free);
    }
}

}

int main(int argc, char** argv)
{
    int first = 0, last = kOps - 1, runs = 50;
    if (argc > 1 && strcmp(argv[1], "all") != 0) {
        first = last = -1;
        for (int o = 0; o < kOps; o++)
            if (strcmp(argv[1], kOpName[o]) == 0)
                first = last = o;
    }
    if (argc > 2)
        runs = atoi(argv[2]);
    if (argc > 3 || first < 0 || runs < 0) {
        fprintf(stderr, "usage: funeos-gc2d [clear|copy|over|all] [RUNS]\n");
        return 2;
    }
    dev = open("/dev/galcore", O_RDWR | O_CLOEXEC);
    if (dev < 0) {
        fprintf(stderr, "funeos-gc2d: /dev/galcore: %s\n", strerror(errno));
        return 1;
    }
    printf("gc2d %dx%d A8R8G8B8, %d runs\n", kW, kH, runs);
    Gpu g;
    bool pass = setup(g);
    for (int o = first; pass && o <= last; o++) {
        Run r = run(g, (Op)o, runs);
        if (r == kRunHang) {
            printf("RESULT FAIL hang, nothing freed\n");
            fflush(stdout);
            _exit(3);
        }
        pass = r == kRunOk;
    }
    teardown(g);
    close(dev);
    printf("RESULT %s\n", pass ? "pass" : "FAIL");
    return pass ? 0 : 1;
}
