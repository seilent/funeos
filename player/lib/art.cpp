#include "art.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cinttypes>
#include <cmath>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <iterator>
#include <pthread.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "spng.h"

#include "../board/board.h"
#include "../board/thumbkeep.h"
#include "../core/crashpath.h"
#include "../core/ifaces.h"
#include "../core/jpeg.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/memledger.h"
#include "../sys/a105update.h"
#include "../sys/abdata.h"
#include "../sys/fwid.h"
#include "../sys/initupt.h"
#include "../sys/update.h"
#include "../ui/luma.h"
#include "arttake.h"
#include "bootlogo.h"
#include "cards.h"
#include "chglog.h"
#include "index.h"
#include "inflate.h"
#include "jpegio.h"
#include "library.h"
#include "lrcform.h"
#include "md5.h"
#include "persist.h"
#include "render.h"
#include "util.h"

namespace fd {

namespace {

constexpr uint32_t kJpegSpaces = 1u << JCS_GRAYSCALE | 1u << JCS_YCbCr | 1u << JCS_RGB;
constexpr uint32_t kArtMaxHeight = 1u << 16;
constexpr int kBandMost = 8;
constexpr int kBandForm = 2;
constexpr int64_t kBandMs = 20000;
constexpr size_t kWideMost = 4;
constexpr size_t kWideOver = 64;
constexpr int kWideStops = 2;
constexpr int kWideFails = 3;
constexpr int64_t kWideHeldNs = 60000000000, kWideHeldMost = 960000000000;
constexpr int kWidePx = 512;
constexpr int kWideQuality = 95;
constexpr unsigned kBandRim = 3;
constexpr size_t kTryParts = 4;
constexpr uint64_t cap_mix(uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001b3ull; }
constexpr uint64_t kDecoders = (uint64_t)LIBJPEG_TURBO_VERSION_NUMBER << 24 | SPNG_VERSION_MAJOR << 16 |
                               SPNG_VERSION_MINOR << 8 | SPNG_VERSION_PATCH;
constexpr uint64_t kCapKey = cap_mix(
    cap_mix(cap_mix(cap_mix(cap_mix(cap_mix(0xcbf29ce484222325ull, kArtArena), kArtMaxWidth), kArtMaxHeight),
                    kJpegSpaces),
            (uint64_t)(kBandMost << 8 | kBandForm)),
    kDecoders);
constexpr size_t kSameMax = 16384;

bool jpeg_space(J_COLOR_SPACE s) { return kJpegSpaces >> s & 1u; }

constexpr int64_t kWalkEveryNs = 200000000;
constexpr int64_t kLateNs = 500000000;
constexpr int64_t kSlowJobNs = 300000000;
constexpr int64_t kArtBatchMs = 2000;
constexpr int64_t kPngTurnPixels = 2000000;
constexpr uint64_t kArtBatchBytes = 1u << 20;
constexpr uint32_t kArtBatchFiles = 64;
constexpr size_t kThumbHead = 40;
constexpr size_t thumb_bytes(int px) { return (size_t)px * px * sizeof(Pix); }
constexpr size_t kWideHead = 28;
constexpr char kWideMagic[] = "FDGET001";
constexpr size_t kSrcBuf = 16 * 1024;

bool area_file(const std::string& path) { return *board::kUserArea && in_dir(board::kUserArea, path); }

bool area_push(const PushJob& j) { return j.area; }

template <class T> bool area_read(const T& r) { return area_file(r.path); }

template <class T> bool area_track(const T& a)
{
    PathRec pr;
    return *board::kUserArea && a.snap && a.snap->path(a.track, pr) && area_rel(pr.path);
}

bool area_ask(const DecodeAsk& a) { return !a.bytes.empty() || area_file(a.src.path) || area_track(a); }

bool area_get(const GetJob& j) { return j.file.empty() && area_track(j); }

bool area_lyrics(const LrcJob& j)
{
    if (*board::kUserArea && j.in)
        return j.in->area;
    if (!*board::kUserArea || !j.rel.empty() || !j.snap || !area_rel(j.snap->prefix()))
        return false;
    if (j.fetch)
        return j.card == kFetchArea;
    return !j.tracks.empty() &&
           (j.kind == LrcJob::Put || j.kind == LrcJob::Del || j.kind == LrcJob::Probe || j.kind == LrcJob::Get);
}

uint64_t block_key(uint64_t artist, uint32_t crc, uint32_t size)
{
    char b[16];
    for (int i = 0; i < 8; i++)
        b[i] = (char)(artist >> (8 * i));
    for (int i = 0; i < 4; i++) {
        b[8 + i] = (char)(crc >> (8 * i));
        b[12 + i] = (char)(size >> (8 * i));
    }
    return hash64(std::string_view(b, sizeof b));
}

std::string block_value(uint32_t crc, uint32_t size, uint8_t tier)
{
    std::string v(9, '\0');
    for (int i = 0; i < 4; i++) {
        v[i] = (char)(crc >> (8 * i));
        v[4 + i] = (char)(size >> (8 * i));
    }
    v[8] = (char)tier;
    return v;
}
constexpr uint32_t kTileBg = tok::color_tile;
constexpr size_t kFillMax = 64;
constexpr size_t kThumbWriteMax = 2;
constexpr size_t kPhotoPrune = 16;
constexpr size_t kParkFills = 8, kParkTold = 32;
constexpr int64_t kParkNs = 1000000000, kRestNs = 2000000000;
constexpr long kArenaAskKb = 256;
static_assert(!board::kArtPin.art || (kArtArena == board::kArtPin.art && kBtArtArena == board::kArtPin.bt_art),
              "art arenas");
static_assert((int)(sizeof board::kThumbPx / sizeof board::kThumbPx[0]) == kThumbCount, "thumbnail sizes");

constexpr bool own_thumbs()
{
    for (int i = 0; i < kThumbCount; i++)
        if (board::kThumbPx[i] != kThumbSizes[i])
            return false;
    return true;
}
static_assert(own_thumbs(), "thumbnail sizes");

bool live_size(int px)
{
    return std::find(std::begin(kThumbKeep), std::end(kThumbKeep), px) != std::end(kThumbKeep) ||
           std::find(std::begin(kThumbSizes), std::end(kThumbSizes), px) != std::end(kThumbSizes);
}

int size_dir(const char* name)
{
    int px = 0, n = 0;
    for (; name[n]; n++) {
        if (name[n] < '0' || name[n] > '9' || n >= 5)
            return 0;
        px = px * 10 + (name[n] - '0');
    }
    return px;
}

bool stale_size_dir(const char* name)
{
    int px = size_dir(name);
    return px > 0 && !live_size(px);
}

constexpr size_t kAreaThumbMost = 512u << 10;

constexpr uint32_t area_thumbs()
{
    size_t np = (size_t)kThumbSizes[2] * kThumbSizes[2] * 4;
    return 1u << 1 | 1u << 4 | 1u << 5 | (np <= kAreaThumbMost ? 1u << 2 : 0);
}
constexpr uint32_t kAreaThumbs = area_thumbs();
constexpr uint32_t kBookThumbs = 1u << 0 | 1u << 4 | 1u << 5;
constexpr uint64_t kAreaThumbCap = 256u << 20;
constexpr int kept_from(bool area) { return area ? kThumbSizes[0] : kThumbMax; }
static_assert(kThumbSizes[0] >= kThumbSizes[4] && kThumbSizes[0] >= kThumbSizes[5],
              "the smaller book covers come from the largest one kept");
constexpr uint32_t kAreaSweepStep = 64;

bool area_px(int px)
{
    for (int i = 0; i < kThumbCount; i++)
        if ((kAreaThumbs >> i & 1) && kThumbSizes[i] == px)
            return true;
    return false;
}

bool keeps_free(const struct statvfs& v)
{
    uint64_t total = (uint64_t)v.f_blocks * v.f_frsize, free = (uint64_t)v.f_bavail * v.f_frsize;
    return !(v.f_flag & ST_RDONLY) &&
           free >= std::min<uint64_t>(total * kFetchFreePct / 100, (uint64_t)kFetchFreeMiB << 20);
}

void thumb_used(const std::string& path)
{
    struct stat st;
    timespec ts[2] = {{0, UTIME_OMIT}, {0, UTIME_NOW}};
    int64_t now = (int64_t)time(nullptr);
    if (stat(path.c_str(), &st) == 0 && (st.st_mtime > now || now - (int64_t)st.st_mtime > 86400))
        utimensat(AT_FDCWD, path.c_str(), ts, 0);
}

bool thumb_file(const char* name)
{
    for (int i = 0; i < 16; i++)
        if (!isxdigit((unsigned char)name[i]))
            return false;
    return strcmp(name + 16, ".raw") == 0 || strcmp(name + 16, ".565") == 0;
}

int64_t mono_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

int64_t timing_ns() { return log_info_on() ? mono_ns() : 0; }

double ms(int64_t ns) { return ns / 1e6; }

bool paged(const std::string& path)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st;
    bool all = false;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        size_t n = (size_t)st.st_size, page = (size_t)sysconf(_SC_PAGESIZE);
        void* m = mmap(nullptr, n, PROT_READ, MAP_SHARED, fd, 0);
        if (m != MAP_FAILED) {
            std::vector<unsigned char> res((n + page - 1) / page);
            all = mincore(m, n, res.data()) == 0 &&
                  std::all_of(res.begin(), res.end(), [](unsigned char c) { return (c & 1) != 0; });
            munmap(m, n);
        }
    }
    ::close(fd);
    return all;
}

bool mounted(const std::string& dir)
{
    struct stat a, b;
    if (stat(dir.c_str(), &a) != 0 || stat(dir_of(dir).c_str(), &b) != 0)
        return false;
    return a.st_dev != b.st_dev;
}

bool io_errno(int e) { return e == EIO || e == ENODEV || e == ENXIO || e == ESTALE; }

struct Stream {
    int fd;
    uint64_t off, len, pos;
    const uint8_t* mem = nullptr;
    int64_t read_ns = 0;
    int err = 0;
    const std::atomic<bool>* stop = nullptr;
    const std::function<void()>* on_read = nullptr;

    size_t read(void* dst, size_t n)
    {
        if (pos >= len)
            return 0;
        n = (size_t)std::min<uint64_t>(n, len - pos);
        if (mem) {
            memcpy(dst, mem + pos, n);
            pos += n;
            return n;
        }
        for (;;) {
            if (stop && stop->load()) {
                err = ECANCELED;
                if (on_read && *on_read)
                    (*on_read)();
                return 0;
            }
            int64_t t0 = timing_ns();
            ssize_t r = pread(fd, dst, n, (off_t)(off + pos));
            if (t0)
                read_ns += mono_ns() - t0;
            if (r < 0 && errno == EINTR)
                continue;
            if (r < 0 && !err)
                err = errno;
            if (r <= 0)
                return 0;
            pos += (uint64_t)r;
            if (on_read && *on_read)
                (*on_read)();
            return (size_t)r;
        }
    }
};

void lin_axis(int src, int dst, int i, int& a, int& b, int& f)
{
    int64_t pos = ((int64_t)(2 * i + 1) * src * 256) / (2 * dst) - 128;
    pos = std::clamp<int64_t>(pos, 0, (int64_t)(src - 1) * 256);
    a = (int)(pos >> 8);
    b = std::min(a + 1, src - 1);
    f = (int)(pos & 255);
}

inline uint32_t mix4(uint32_t a, uint32_t b, uint32_t c, uint32_t d, int wx, int wy)
{
    uint32_t v = 0;
    for (int s = 16; s >= 0; s -= 8) {
        int top = (int)(a >> s & 0xFF) * (256 - wx) + (int)(b >> s & 0xFF) * wx;
        int bot = (int)(c >> s & 0xFF) * (256 - wx) + (int)(d >> s & 0xFF) * wx;
        v |= (uint32_t)((top * (256 - wy) + bot * wy + 32768) >> 16) << s;
    }
    return v;
}

void crop_of(int w, int h, int W, int H, int& cw, int& ch)
{
    if ((int64_t)w * H >= (int64_t)h * W) {
        ch = h;
        cw = (int)((int64_t)h * W / H);
    } else {
        cw = w;
        ch = (int)((int64_t)w * H / W);
    }
}

struct Accum {
    int S = 0, T = 0, m = 0, n = 0, x0 = 0, y0 = 0;
    uint32_t* sum = nullptr;
    uint16_t *cx = nullptr, *cy = nullptr;
    uint32_t* small = nullptr;
    int* xs = nullptr;

    bool init(Arena& a, int w, int h, int target, int tall = 0)
    {
        S = target;
        T = tall ? tall : target;
        crop_of(w, h, S, T, m, n);
        x0 = (w - m) / 2;
        y0 = (h - n) / 2;
        if (m < S) {
            small = S == T ? (uint32_t*)a.alloc((size_t)m * m * 4) : nullptr;
            xs = (int*)a.alloc((size_t)S * 3 * sizeof(int));
            for (int x = 0; x < S && xs; x++)
                lin_axis(m, S, x, xs[x * 3], xs[x * 3 + 1], xs[x * 3 + 2]);
            return small && xs;
        }
        sum = (uint32_t*)a.alloc((size_t)S * T * 3 * 4);
        cx = (uint16_t*)a.alloc((size_t)S * 2);
        cy = S == T ? cx : (uint16_t*)a.alloc((size_t)T * 2);
        if (!sum || !cx || !cy || n < T)
            return false;
        memset(sum, 0, (size_t)S * T * 12);
        memset(cx, 0, (size_t)S * 2);
        for (int x = 0; x < m; x++)
            cx[(int64_t)x * S / m]++;
        if (cy == cx)
            return true;
        memset(cy, 0, (size_t)T * 2);
        for (int y = 0; y < n; y++)
            cy[(int64_t)y * T / n]++;
        return true;
    }

    void row(int y, const uint32_t* px, int first = 0, int step = 1)
    {
        if (y < y0 || y >= y0 + n)
            return;
        int x = first < x0 ? first + (x0 - first + step - 1) / step * step : first;
        if (small) {
            uint32_t* d = small + (size_t)(y - y0) * m;
            if (step == 1) {
                memcpy(d, px + x0, (size_t)m * 4);
                return;
            }
            for (; x < x0 + m; x += step)
                d[x - x0] = px[x];
            return;
        }
        uint32_t* s = sum + (size_t)((int64_t)(y - y0) * T / n) * S * 3;
        for (; x < x0 + m; x += step) {
            uint32_t v = px[x];
            uint32_t* d = s + (size_t)((int64_t)(x - x0) * S / m) * 3;
            d[0] += v >> 16 & 0xFF;
            d[1] += v >> 8 & 0xFF;
            d[2] += v & 0xFF;
        }
    }

    uint32_t* finish(uint32_t* out) const
    {
        if (small && !out)
            return nullptr;
        if (small) {
            for (int y = 0; y < S; y++) {
                int up, low, wy;
                lin_axis(m, S, y, up, low, wy);
                const uint32_t *p = small + (size_t)up * m, *q = small + (size_t)low * m;
                for (int x = 0; x < S; x++) {
                    const int* i = xs + x * 3;
                    out[(size_t)y * S + x] = mix4(p[i[0]], p[i[1]], q[i[0]], q[i[1]], i[2], wy);
                }
            }
            return out;
        }
        out = sum;
        for (int y = 0; y < T; y++)
            for (int x = 0; x < S; x++) {
                size_t i = (size_t)y * S + x;
                uint32_t k = (uint32_t)cx[x] * cy[y];
                uint32_t r = sum[i * 3], g = sum[i * 3 + 1], b = sum[i * 3 + 2];
                out[i] = k ? ((r + k / 2) / k) << 16 | ((g + k / 2) / k) << 8 | ((b + k / 2) / k) : 0;
            }
        return out;
    }
};

void downscale(const uint32_t* src, int S, int s, uint32_t* acc, uint16_t* cx, uint16_t* cy, uint32_t* out)
{
    memset(acc, 0, (size_t)s * s * 12);
    memset(cx, 0, (size_t)s * 2);
    memset(cy, 0, (size_t)s * 2);
    for (int x = 0; x < S; x++)
        cx[x * s / S]++;
    for (int y = 0; y < S; y++) {
        int by = y * s / S;
        cy[by]++;
        for (int x = 0; x < S; x++) {
            uint32_t v = src[(size_t)y * S + x];
            uint32_t* d = acc + ((size_t)by * s + x * s / S) * 3;
            d[0] += v >> 16 & 0xFF;
            d[1] += v >> 8 & 0xFF;
            d[2] += v & 0xFF;
        }
    }
    for (int y = 0; y < s; y++)
        for (int x = 0; x < s; x++) {
            uint32_t n = (uint32_t)cx[x] * cy[y];
            const uint32_t* a = acc + ((size_t)y * s + x) * 3;
            out[(size_t)y * s + x] = (a[0] + n / 2) / n << 16 | (a[1] + n / 2) / n << 8 | (a[2] + n / 2) / n;
        }
}

void rotate(const uint32_t* rgb, int s, std::vector<uint32_t>& mem)
{
    mem.resize((size_t)s * s);
    for (int k = 0; k < s; k++)
        for (int j = 0; j < s; j++)
            mem[(size_t)k * s + j] = rgb[(size_t)j * s + (s - 1 - k)];
}

struct Sizes {
    uint32_t* big = nullptr;
    uint32_t* sacc = nullptr;
    uint32_t* sout = nullptr;
    uint16_t* cx = nullptr;
    uint16_t* cy = nullptr;

    bool init(Arena& a, const Accum& acc, uint32_t want)
    {
        int most = 0;
        for (int i = 0; i < kThumbCount; i++)
            if (kThumbSizes[i] != acc.S && (want >> i & 1))
                most = std::max(most, kThumbSizes[i]);
        big = acc.small ? (uint32_t*)a.alloc((size_t)acc.S * acc.S * 4) : nullptr;
        sacc = (uint32_t*)a.alloc((size_t)most * most * 12);
        sout = (uint32_t*)a.alloc((size_t)most * most * 4);
        cx = (uint16_t*)a.alloc((size_t)most * 2);
        cy = (uint16_t*)a.alloc((size_t)most * 2);
        return (big || !acc.small) && sacc && sout && cx && cy;
    }
};

bool build_sizes(const Accum& acc, const Sizes& z, Thumbs& out)
{
    int64_t t0 = timing_ns();
    const uint32_t* big = acc.finish(z.big);
    for (int i = 0; i < kThumbCount; i++) {
        if (!(out.want >> i & 1))
            continue;
        if (out.on_size)
            out.on_size();
        if (out.stop && out.stop->load())
            return false;
        out.px[i] = kThumbSizes[i];
        if (kThumbSizes[i] == acc.S) {
            rotate(big, acc.S, out.mem[i]);
        } else {
            downscale(big, acc.S, kThumbSizes[i], z.sacc, z.cx, z.cy, z.sout);
            rotate(z.sout, kThumbSizes[i], out.mem[i]);
        }
    }
    out.scale_ns = t0 ? mono_ns() - t0 : 0;
    return true;
}

constexpr size_t kScanHead = 24;
constexpr size_t kScanHeads = 1024;
constexpr int kSmoothCoefs = 10;

struct ScanDrop {
    int n = 0;
    uint8_t id[MAX_COMPONENTS] = {}, at[MAX_COMPONENTS] = {};
};

struct ScanCut {
    enum class At : uint8_t { Data, Mark, Len, Seg, Head };
    const ScanDrop* drop = nullptr;
    At at = At::Data;
    bool off = false;
    unsigned got = 0, left = 0;
    uint8_t head[kScanHead];
    uint8_t sent[MAX_COMPONENTS][kSmoothCoefs] = {};

    void tell(j_decompress_ptr c) const
    {
        for (int i = 0; drop && c->coef_bits && i < drop->n; i++)
            for (int k = 1; k < kSmoothCoefs; k++)
                if (sent[i][k])
                    c->coef_bits[drop->at[i]][k] = sent[i][k] - 1;
    }

    size_t run(const uint8_t* in, size_t n, uint8_t* out)
    {
        uint8_t* o = out;
        const uint8_t* const end = in + n;
        auto put = [&](const uint8_t* p, size_t k) {
            if (!off)
                memmove(o, p, k);
            o += off ? 0 : k;
        };
        while (in < end) {
            const uint8_t b = *in;
            switch (at) {
            case At::Data: {
                const void* ff = memchr(in, 0xFF, (size_t)(end - in));
                const uint8_t* to = ff ? (const uint8_t*)ff : end;
                put(in, (size_t)(to - in));
                in = to + (ff != nullptr);
                at = ff ? At::Mark : At::Data;
                continue;
            }
            case At::Mark:
                if (b >= 0xC0 && b != 0xFF && (b < 0xD0 || b > 0xD7))
                    off = false;
                head[0] = 0xFF;
                head[1] = b;
                got = 2;
                if (b == 0xFF)
                    put(head, 1);
                else if (b != 0xDA)
                    put(head, 2);
                at = b == 0xFF                               ? At::Mark
                     : b < 0xC0 || (b >= 0xD0 && b <= 0xD9) ? At::Data
                     : b == 0xDA                            ? At::Head
                                                            : At::Len;
                break;
            case At::Len:
                put(in, 1);
                head[got++] = b;
                if (got == 4) {
                    left = std::max(head[2] << 8 | head[3], 2) - 2;
                    at = left ? At::Seg : At::Data;
                }
                break;
            case At::Seg: {
                const size_t k = std::min((size_t)(end - in), (size_t)left);
                put(in, k);
                in += k;
                left -= (unsigned)k;
                at = left ? At::Seg : At::Data;
                continue;
            }
            case At::Head: {
                head[got++] = b;
                const unsigned len = got < 4 ? 0 : head[2] << 8 | head[3];
                if (got < 4 || (len >= 3 && len + 2 <= kScanHead && got < len + 2))
                    break;
                const bool whole = len + 2 == got;
                const void* of = whole && len == 8 && head[4] == 1 && head[7] > 0
                                     ? memchr(drop->id, head[5], (size_t)drop->n)
                                     : nullptr;
                off = of != nullptr;
                for (int k = head[7]; of && k <= std::min<int>(head[8], kSmoothCoefs - 1); k++)
                    sent[(const uint8_t*)of - drop->id][k] = (uint8_t)((head[9] & 15) + 1);
                put(head, got);
                left = whole ? 0 : std::max(len, 2u) - 2;
                at = left ? At::Seg : At::Data;
                break;
            }
            }
            in++;
        }
        return (size_t)(o - out);
    }
};

struct JSrc {
    jpeg_source_mgr pub;
    Stream* s;
    JOCTET* buf;
    ScanCut cut;
};

void j_init(j_decompress_ptr) {}

boolean j_fill(j_decompress_ptr c)
{
    JSrc* src = (JSrc*)c->src;
    size_t n = 0;
    if (!src->cut.drop)
        n = src->s->read(src->buf, kSrcBuf);
    else
        while (n == 0) {
            JOCTET* in = src->buf + kScanHead;
            const size_t got = src->s->read(in, c->coef_bits ? kSrcBuf - kScanHead : kScanHeads);
            if (got == 0)
                break;
            n = src->cut.run(in, got, src->buf);
            src->cut.tell(c);
        }
    if (n == 0) {
        WARNMS(c, JWRN_JPEG_EOF);
        src->buf[0] = 0xFF;
        src->buf[1] = JPEG_EOI;
        n = 2;
    }
    src->pub.next_input_byte = src->buf;
    src->pub.bytes_in_buffer = n;
    return TRUE;
}

void j_skip(j_decompress_ptr c, long n)
{
    JSrc* src = (JSrc*)c->src;
    if (n <= 0)
        return;
    while (n > (long)src->pub.bytes_in_buffer) {
        n -= (long)src->pub.bytes_in_buffer;
        j_fill(c);
    }
    src->pub.next_input_byte += n;
    src->pub.bytes_in_buffer -= (size_t)n;
}

void j_term(j_decompress_ptr) {}

void j_source(jpeg_decompress_struct& c, Stream& s, const ScanDrop* drop = nullptr)
{
    JSrc* src = (JSrc*)(*c.mem->alloc_small)((j_common_ptr)&c, JPOOL_PERMANENT, sizeof(JSrc));
    src->buf = (JOCTET*)(*c.mem->alloc_small)((j_common_ptr)&c, JPOOL_PERMANENT, kSrcBuf);
    src->s = &s;
    src->cut = {};
    src->cut.drop = drop && drop->n ? drop : nullptr;
    src->pub.init_source = j_init;
    src->pub.fill_input_buffer = j_fill;
    src->pub.skip_input_data = j_skip;
    src->pub.resync_to_restart = jpeg_resync_to_restart;
    src->pub.term_source = j_term;
    src->pub.bytes_in_buffer = 0;
    src->pub.next_input_byte = nullptr;
    c.src = &src->pub;
}

bool memory_error(const JErr& err)
{
    return err.pub.msg_code == JERR_OUT_OF_MEMORY || err.pub.msg_code == JERR_NO_BACKING_STORE;
}

bool over_cap(const JErr& err)
{
    return err.pub.msg_code == JERR_TFILE_CREATE || err.pub.msg_code == JERR_TFILE_WRITE ||
           (err.pub.msg_code == JERR_OUT_OF_MEMORY && fd_jstore_open());
}

constexpr int kArtScans = 100;

int64_t thread_ms()
{
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

struct JStop {
    jpeg_progress_mgr pub;
    const std::atomic<bool>* stop = nullptr;
    const std::atomic<bool>* halt = nullptr;
    const std::function<void()>* on_row = nullptr;
    int64_t until = 0;
    volatile bool hit = false, halted = false, late = false;
};

void j_progress(j_common_ptr c)
{
    JStop* p = (JStop*)c->progress;
    if (p->on_row && *p->on_row)
        (*p->on_row)();
    if (p->stop && p->stop->load())
        p->hit = true;
    else if (p->halt && p->halt->load())
        p->halted = true;
    else if (p->until && thread_ms() >= p->until)
        p->late = true;
    if (p->hit || p->halted || p->late)
        ERREXIT(c, JERR_OUT_OF_MEMORY);
    if (((j_decompress_ptr)c)->input_scan_number > kArtScans)
        ERREXIT(c, JERR_NOTIMPL);
}

int thumb_top(uint32_t want)
{
    int top = 0;
    for (int i = 0; i < kThumbCount; i++)
        if (want >> i & 1)
            top = std::max(top, kThumbSizes[i]);
    return board::kArtAskedFirst && top ? top : kThumbMax;
}

size_t box_bytes(int w, int h, int W, int H)
{
    size_t m = (size_t)std::min(w, h);
    return W == H && m < (size_t)W ? m * m * 4 : (size_t)W * H * 12 + (size_t)(W == H ? W : W + H) * 2;
}

size_t coef_bytes(jpeg_decompress_struct& c)
{
    if (!jpeg_has_multiple_scans(&c))
        return 0;
    uint64_t n = 0;
    auto whole = [](uint64_t blocks, uint64_t samp) { return (blocks + samp - 1) / samp * samp; };
    for (int i = 0; i < c.num_components; i++) {
        const jpeg_component_info& p = c.comp_info[i];
        n += whole(p.width_in_blocks, (uint64_t)p.h_samp_factor) *
             whole(p.height_in_blocks, (uint64_t)p.v_samp_factor) * sizeof(JBLOCK);
    }
    return (size_t)std::min<uint64_t>(n, SIZE_MAX);
}

ScanDrop unread_scans(const jpeg_decompress_struct& c)
{
    ScanDrop d;
    if (!c.progressive_mode)
        return d;
    for (int i = 0; i < c.num_components; i++) {
        const int id = c.comp_info[i].component_id;
        for (int k = 0; k < i; k++)
            if (c.comp_info[k].component_id == id)
                return {};
        if (c.comp_info[i].DCT_scaled_size == 1)
            d.id[d.n] = (uint8_t)id, d.at[d.n++] = (uint8_t)i;
    }
    return d;
}

struct BandJob {
    bool over = false, fancy = true, slow = false;
    ScanDrop drop;
    unsigned num = 0;
    int64_t t0 = 0;
    int w = 0, h = 0, W = 0, H = 0;
    size_t base = 0, more = 0;
    J_DCT_METHOD dct = JDCT_ISLOW;
    JStop* prog = nullptr;
    BandKeep* keep = nullptr;
};

struct BandPass {
    unsigned from = 0, to = 0, total = 0;
    size_t fixed = 0, room = 0;
};

}

struct BandKeep {
    bool on = false;
    BandJob job;
    BandPass at;
    std::vector<unsigned> load;
    size_t room = 0;
    int64_t pass = 0, spent = 0;
    int ran = 0, n = 0, row = -1;
    uint32_t rows = 0;
    std::vector<uint32_t> sum;
};

namespace {

template <class F>
ArtStatus band_pass(Stream& s, const BandJob& j, BandPass& p, std::vector<unsigned>& load, uint32_t* px, F&& row,
                    std::string* why)
{
    jpeg_decompress_struct c;
    JErr err;
    memset(&c, 0, sizeof c);
    c.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = j_exit;
    err.pub.emit_message = j_emit;
    err.pub.output_message = j_output;
    volatile bool created = false;
    s.pos = 0;
    if (setjmp(err.jump)) {
        const bool cut = j.prog->hit || j.prog->halted, capped = !cut && !j.prog->late && over_cap(err);
        if (created)
            jpeg_destroy_decompress(&c);
        fd_jstore_band(0, 0, 0);
        if (why)
            *why = cut ? "stopped" : capped ? "progressive coefficients over the cap" : err.msg;
        return j.prog->hit         ? ArtStatus::Stopped
               : j.prog->halted    ? ArtStatus::Failed
               : j.prog->late      ? ArtStatus::Ok
               : capped            ? ArtStatus::Capped
               : memory_error(err) ? ArtStatus::Memory
                                   : ArtStatus::Failed;
    }
    jpeg_create_decompress(&c);
    created = true;
    c.progress = &j.prog->pub;
    j_source(c, s, &j.drop);
    jpeg_read_header(&c, TRUE);
    c.out_color_space = JCS_EXT_BGRX;
    c.dct_method = j.dct;
    c.do_fancy_upsampling = j.fancy;
    c.scale_denom = 8;
    c.scale_num = j.num;
    jpeg_calc_output_dimensions(&c);
    p.total = c.total_iMCU_rows;
    const unsigned high = (unsigned)(c.max_v_samp_factor * c.min_DCT_scaled_size);
    const bool count = !p.to;
    fd_jstore_band(1, p.from > kBandRim ? p.from - kBandRim : 0, count ? 0 : p.to + kBandRim);
    jpeg_start_decompress(&c);
    const unsigned y0 = count ? 1 : p.from * high,
                   y1 = count ? 1 : p.to >= p.total ? c.output_height : std::min(p.to * high, c.output_height);
    while (c.output_scanline < y1) {
        const unsigned y = c.output_scanline;
        JSAMPROW rows[1] = {(JSAMPROW)px};
        jpeg_read_scanlines(&c, rows, 1);
        if (y >= y0)
            row((int)y, px);
    }
    if (count) {
        load.assign(p.total, 0);
        p.fixed = fd_jstore_load(load.data(), p.total);
        p.room = fd_jstore_room();
    } else if (y1 == c.output_height) {
        jpeg_finish_decompress(&c);
    }
    jpeg_destroy_decompress(&c);
    created = false;
    fd_jstore_band(0, 0, 0);
    if (err.truncated) {
        if (why)
            *why = "truncated";
        return ArtStatus::Failed;
    }
    return ArtStatus::Ok;
}

template <class I, class F, class K>
ArtStatus jpeg_bands(Stream& s, Arena& arena, BandJob& j, I&& init, F&& row, K&& keep, std::string* why)
{
    BandKeep* const k = j.keep;
    const bool on = k && k->on;
    arena.rewind(0);
    uint32_t* px = (uint32_t*)arena.alloc((size_t)j.w * 4);
    if (!px || !init()) {
        if (why)
            *why = "no memory for the rows";
        return ArtStatus::Memory;
    }
    const size_t mark = arena.used();
    std::vector<unsigned> load;
    BandPass p;
    auto held = [&] {
        if (why)
            *why = "no memory room";
        return ArtStatus::Held;
    };
    auto slow = [&](const std::string& what) {
        j.slow = true;
        if (why)
            *why = "progressive coefficients over the cap, " + what + " over " + std::to_string(kBandMs) + " ms";
        return ArtStatus::Capped;
    };
    if (!arena.holds())
        return held();
    const int64_t t0 = thread_ms();
    ArtStatus st = ArtStatus::Ok;
    if (on) {
        p = k->at;
        load = k->load;
        j.t0 = t0 - k->spent;
        keep(*k, false);
    } else {
        j.prog->until = j.t0 + kBandMs / 2;
        st = band_pass(s, j, p, load, px, row, why);
        arena.rewind(mark);
        if (j.prog->late)
            return slow("the first pass");
        if (st != ArtStatus::Ok)
            return st;
    }
    j.prog->until = j.t0 + kBandMs;
    const int64_t pass = on ? k->pass : thread_ms() - t0;
    size_t room = on ? k->room : p.room / 4 * 3;
    auto next = [&](unsigned from) {
        unsigned to = from, at = from > kBandRim ? from - kBandRim : 0;
        size_t sum = p.fixed;
        while (to < p.total) {
            for (; at < std::min(to + 1 + kBandRim, p.total); at++)
                sum += load[at];
            if (sum > room)
                break;
            to++;
        }
        return to;
    };
    auto bands = [&](unsigned from) {
        int n = 0;
        for (unsigned to; from < p.total && n <= kBandMost; from = to, n++)
            if (to = next(from); to == from)
                return kBandMost + 1;
        return n;
    };
    int n = on ? k->n : bands(0), ran = on ? k->ran : 0;
    auto save = [&] {
        if (!k)
            return;
        k->at = p;
        k->room = room;
        k->pass = pass;
        k->ran = ran;
        k->n = n;
        k->spent = thread_ms() - j.t0;
        keep(*k, true);
        k->on = true;
    };
    if (!on) {
        p.from = 0;
        if (k) {
            k->job = j;
            k->load = load;
        }
        save();
    }
    while (p.from < p.total) {
        if (n > kBandMost) {
            if (why)
                *why = "progressive coefficients over the cap, more than " + std::to_string(kBandMost) + " bands";
            return ArtStatus::Capped;
        }
        if (thread_ms() + (n - ran) * pass > j.prog->until)
            return slow(std::to_string(n) + " bands of " + std::to_string(pass) + " ms");
        if (!arena.holds())
            return held();
        p.to = next(p.from);
        st = band_pass(s, j, p, load, px, row, why);
        arena.rewind(mark);
        ran++;
        if (j.prog->late)
            return slow("band " + std::to_string(ran) + " of " + std::to_string(n));
        if (st == ArtStatus::Capped) {
            room = room / 4 * 3;
            n = ran + bands(p.from);
            if (k) {
                k->room = room;
                k->n = n;
                k->ran = ran;
                k->spent = thread_ms() - j.t0;
            }
            continue;
        }
        if (st != ArtStatus::Ok)
            return st;
        p.from = p.to;
        save();
    }
    log_info("funeos: art progressive cover in %d bands, a pass %lld ms, all %lld ms, %zu KiB of marks, room %zu KiB\n",
             ran, (long long)pass, (long long)(thread_ms() - j.t0), p.fixed >> 10, p.room >> 10);
    return ArtStatus::Ok;
}

ArtStatus jpeg(Stream& s, Arena& arena, Thumbs& out, std::string* why, BandJob& job)
{
    jpeg_decompress_struct c;
    JErr err;
    memset(&c, 0, sizeof c);
    c.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = j_exit;
    err.pub.emit_message = j_emit;
    err.pub.output_message = j_output;
    volatile bool created = false;
    JStop prog{};
    prog.pub.progress_monitor = j_progress;
    prog.stop = out.stop;
    prog.on_row = &out.on_row;
    prog.halt = out.halt;
    if (setjmp(err.jump)) {
        const bool cut = prog.hit || prog.halted;
        bool capped = !cut && over_cap(err), ours = !cut && !capped && memory_error(err);
        bool pressed = arena.pressed() && (capped || ours);
        job.over = capped && job.num;
        out.halted = prog.halted;
        if (why)
            *why = cut ? "stopped" : pressed ? "no memory room"
                   : capped ? "progressive coefficients over the cap" : err.msg;
        if (created)
            jpeg_destroy_decompress(&c);
        return prog.hit ? ArtStatus::Stopped
               : pressed ? ArtStatus::Held
               : capped ? ArtStatus::Capped
               : ours   ? ArtStatus::Memory
                        : ArtStatus::Failed;
    }
    jpeg_create_decompress(&c);
    created = true;
    if (out.stop || out.halt)
        c.progress = &prog.pub;
    j_source(c, s);
    jpeg_read_header(&c, TRUE);
    if (!jpeg_space(c.jpeg_color_space)) {
        if (why)
            *why = "unsupported color space";
        jpeg_destroy_decompress(&c);
        return ArtStatus::Capped;
    }
    int target = thumb_top(out.want);
    c.out_color_space = JCS_EXT_BGRX;
    c.dct_method = JDCT_IFAST;
    c.do_fancy_upsampling = FALSE;
    c.scale_denom = 8;
    for (int num = 1; num <= 8; num++) {
        c.scale_num = (unsigned)num;
        jpeg_calc_output_dimensions(&c);
        if ((int)std::min(c.output_width, c.output_height) >= target || num == 8)
            break;
    }
    int w = (int)c.output_width, h = (int)c.output_height;
    if (!arena.admit((size_t)w * 4 + thumb_work(target), coef_bytes(c)))
        ERREXIT(&c, JERR_OUT_OF_MEMORY);
    job.num = c.scale_num;
    job.drop = unread_scans(c);
    job.w = w;
    job.h = h;
    if (job.drop.n && coef_bytes(c) / kTryParts > arena.cap()) {
        jpeg_destroy_decompress(&c);
        job.over = true;
        return ArtStatus::Capped;
    }
    Accum acc;
    Sizes z;
    uint32_t* row = (uint32_t*)arena.alloc((size_t)w * 4);
    if (!row || !acc.init(arena, w, h, target) || !z.init(arena, acc, out.want))
        ERREXIT(&c, JERR_OUT_OF_MEMORY);
    jpeg_start_decompress(&c);
    while (c.output_scanline < c.output_height) {
        int y = (int)c.output_scanline;
        JSAMPROW rows[1] = {(JSAMPROW)row};
        jpeg_read_scanlines(&c, rows, 1);
        acc.row(y, row);
    }
    jpeg_finish_decompress(&c);
    jpeg_destroy_decompress(&c);
    created = false;
    if (err.truncated) {
        if (why)
            *why = "truncated";
        return ArtStatus::Failed;
    }
    return build_sizes(acc, z, out) ? ArtStatus::Ok : ArtStatus::Stopped;
}

ArtStatus jpeg_wide(Stream& s, Arena& arena, Thumbs& out, std::string* why, BandJob& job)
{
    Accum acc;
    Sizes z;
    JStop prog{};
    prog.pub.progress_monitor = j_progress;
    prog.stop = out.stop;
    prog.halt = out.halt;
    prog.on_row = &out.on_row;
    job.prog = &prog;
    job.dct = JDCT_IFAST;
    job.fancy = false;
    ArtStatus st = jpeg_bands(
        s, arena, job,
        [&] { return acc.init(arena, job.w, job.h, thumb_top(out.want)) && z.init(arena, acc, out.want); },
        [&](int y, const uint32_t* px) { acc.row(y, px); }, [](BandKeep&, bool) {}, why);
    const bool wait = arena.pressed() && (st == ArtStatus::Capped || st == ArtStatus::Memory);
    st = wait ? ArtStatus::Held : st;
    out.slow = job.slow && !wait;
    out.halted = prog.halted;
    return st != ArtStatus::Ok ? st : build_sizes(acc, z, out) ? ArtStatus::Ok : ArtStatus::Stopped;
}

template <class L> ArtStatus jpeg_full(Stream& s, int w, int h, ImageT<X888, L>& out, std::string* why)
{
    jpeg_decompress_struct c;
    JErr err;
    std::vector<uint32_t> row((size_t)std::max(w, 1));
    memset(&c, 0, sizeof c);
    c.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = j_exit;
    err.pub.emit_message = j_emit;
    err.pub.output_message = j_output;
    volatile bool created = false;
    if (setjmp(err.jump)) {
        if (why)
            *why = err.msg;
        if (created)
            jpeg_destroy_decompress(&c);
        return memory_error(err) ? ArtStatus::Capped : ArtStatus::Failed;
    }
    jpeg_create_decompress(&c);
    created = true;
    j_source(c, s);
    jpeg_read_header(&c, TRUE);
    if (jpeg_has_multiple_scans(&c) || (int)c.image_width != w || (int)c.image_height != h ||
        !jpeg_space(c.jpeg_color_space)) {
        if (why)
            *why = "not a baseline " + std::to_string(w) + "x" + std::to_string(h) + " image";
        jpeg_destroy_decompress(&c);
        return ArtStatus::Failed;
    }
    c.out_color_space = JCS_EXT_BGRX;
    jpeg_start_decompress(&c);
    out.w = w;
    out.h = h;
    out.mem.assign((size_t)w * h, 0);
    while (c.output_scanline < c.output_height) {
        int y = (int)c.output_scanline;
        JSAMPROW rows[1] = {(JSAMPROW)row.data()};
        jpeg_read_scanlines(&c, rows, 1);
        uint32_t* r = out.mem.data() + (size_t)y * w;
        for (int x = 0; x < w; x++)
            r[x] = row[(size_t)x] & 0xFFFFFF;
    }
    jpeg_finish_decompress(&c);
    jpeg_destroy_decompress(&c);
    created = false;
    if (err.truncated) {
        if (why)
            *why = "truncated";
        return ArtStatus::Failed;
    }
    return ArtStatus::Ok;
}

enum class JRows { Ok, Misfit, Failed, Cut, Capped };

template <class F> JRows jpeg_rows(Stream& s, int w, int h, F&& row, std::string* why)
{
    jpeg_decompress_struct c;
    JErr err;
    memset(&c, 0, sizeof c);
    c.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = j_exit;
    err.pub.emit_message = j_emit;
    err.pub.output_message = j_output;
    volatile bool created = false;
    if (setjmp(err.jump)) {
        if (why)
            *why = err.msg;
        if (created)
            jpeg_destroy_decompress(&c);
        return memory_error(err) ? JRows::Capped : JRows::Failed;
    }
    jpeg_create_decompress(&c);
    created = true;
    j_source(c, s);
    jpeg_read_header(&c, TRUE);
    if (jpeg_has_multiple_scans(&c) || (int)c.image_width != w || (int)c.image_height != h ||
        !jpeg_space(c.jpeg_color_space)) {
        jpeg_destroy_decompress(&c);
        return JRows::Misfit;
    }
    c.out_color_space = JCS_EXT_BGRX;
    jpeg_start_decompress(&c);
    JSAMPARRAY buf = (*c.mem->alloc_sarray)((j_common_ptr)&c, JPOOL_IMAGE, (JDIMENSION)w * 4, 1);
    bool cut = false;
    while (c.output_scanline < c.output_height) {
        int y = (int)c.output_scanline;
        jpeg_read_scanlines(&c, buf, 1);
        uint32_t* r = (uint32_t*)buf[0];
        for (int x = 0; x < w; x++)
            r[x] &= 0xFFFFFF;
        if (!row(y, r)) {
            cut = true;
            break;
        }
    }
    if (cut) {
        jpeg_destroy_decompress(&c);
        return JRows::Cut;
    }
    jpeg_finish_decompress(&c);
    jpeg_destroy_decompress(&c);
    created = false;
    if (err.truncated) {
        if (why)
            *why = "truncated";
        return JRows::Failed;
    }
    return JRows::Ok;
}

thread_local Arena* t_png_arena = nullptr;
constexpr int kAdam7X[7] = {0, 4, 0, 2, 0, 1, 0};
constexpr int kAdam7Dx[7] = {8, 8, 4, 4, 2, 2, 1};

void* p_malloc(size_t n) { return t_png_arena->alloc(n); }
void* p_realloc(void* p, size_t n) { return t_png_arena->realloc(p, n); }
void* p_calloc(size_t a, size_t b)
{
    if (b && a > (size_t)-1 / b)
        return nullptr;
    void* p = t_png_arena->alloc(a * b);
    if (p)
        memset(p, 0, a * b);
    return p;
}
void p_free(void*) {}

int p_read(spng_ctx*, void* user, void* dst, size_t n)
{
    Stream* s = (Stream*)user;
    uint8_t* d = (uint8_t*)dst;
    while (n > 0) {
        size_t got = s->read(d, n);
        if (got == 0)
            return SPNG_IO_EOF;
        d += got;
        n -= got;
    }
    return 0;
}

uint32_t over_tile(const uint8_t* p)
{
    uint32_t a = p[3];
    auto ch = [&](int v, int bg) { return (uint32_t)((v * a + bg * (255 - a) + 127) / 255); };
    return ch(p[0], kTileBg >> 16 & 0xFF) << 16 | ch(p[1], kTileBg >> 8 & 0xFF) << 8 | ch(p[2], kTileBg & 0xFF);
}

ArtStatus png(Stream& s, Arena& arena, Thumbs& out, std::string* why)
{
    t_png_arena = &arena;
    spng_alloc alloc{p_malloc, p_realloc, p_calloc, p_free};
    spng_ctx* ctx = spng_ctx_new2(&alloc, 0);
    auto fail = [&](ArtStatus st, const std::string& m) {
        if (why)
            *why = m;
        if (ctx)
            spng_ctx_free(ctx);
        t_png_arena = nullptr;
        return st;
    };
    if (!ctx)
        return fail(ArtStatus::Memory, "spng context");
    spng_set_image_limits(ctx, kArtMaxWidth, kArtMaxHeight);
    spng_set_png_stream(ctx, p_read, &s);
    spng_ihdr ih;
    int r = spng_get_ihdr(ctx, &ih);
    if (r)
        return fail(r == SPNG_EWIDTH || r == SPNG_EHEIGHT || r == SPNG_EUSER_WIDTH || r == SPNG_EUSER_HEIGHT
                        ? ArtStatus::Capped
                        : ArtStatus::Failed,
                    spng_strerror(r));
    int w = (int)ih.width, h = (int)ih.height;
    size_t row_bytes = (size_t)w * 4;
    int top = thumb_top(out.want);
    if (!arena.admit(row_bytes * 2 + thumb_work(top), 0))
        return fail(ArtStatus::Held, "no memory room");
    const bool turn = out.turn && (int64_t)w * h > kPngTurnPixels;
    Accum acc;
    Sizes z;
    uint8_t* raw = (uint8_t*)arena.alloc(row_bytes);
    uint32_t* row = (uint32_t*)arena.alloc(row_bytes);
    if (!raw || !row || !acc.init(arena, w, h, top) || !z.init(arena, acc, out.want))
        return fail(ArtStatus::Memory, "arena");
    r = spng_decode_image(ctx, nullptr, 0, SPNG_FMT_RGBA8, SPNG_DECODE_PROGRESSIVE | SPNG_DECODE_TRNS);
    if (r)
        return fail(r == SPNG_EMEM ? ArtStatus::Memory : ArtStatus::Failed, spng_strerror(r));
    for (;;) {
        if (out.on_row)
            out.on_row();
        if ((out.stop && out.stop->load()) || (turn && out.turn->load()))
            return fail(ArtStatus::Stopped, "stopped");
        spng_row_info ri;
        if (spng_get_row_info(ctx, &ri))
            break;
        r = spng_decode_row(ctx, raw, row_bytes);
        if (r && r != SPNG_EOI)
            return fail(r == SPNG_EMEM ? ArtStatus::Memory : ArtStatus::Failed, spng_strerror(r));
        int first = ih.interlace_method ? kAdam7X[ri.pass] : 0, step = ih.interlace_method ? kAdam7Dx[ri.pass] : 1;
        for (int x = first; x < w; x += step)
            row[x] = over_tile(raw + x * 4);
        acc.row((int)ri.row_num, row, first, step);
        if (r == SPNG_EOI)
            break;
    }
    spng_ctx_free(ctx);
    ctx = nullptr;
    t_png_arena = nullptr;
    return build_sizes(acc, z, out) ? ArtStatus::Ok : ArtStatus::Stopped;
}

void put32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
void put64(uint8_t* p, int64_t v) { memcpy(p, &v, 8); }

ArtStatus decode(Stream& s, ArtKind kind, Arena& arena, Thumbs& out, std::string* why)
{
    uint8_t head[8];
    size_t n = s.read(head, sizeof head);
    s.pos = 0;
    ArtKind k = art_kind_of(head, n);
    if (k == ArtKind::None)
        k = kind;
    arena.bind();
    ArtStatus st = ArtStatus::Failed;
    BandJob job;
    job.t0 = thread_ms();
    if (k == ArtKind::Jpeg) {
        st = jpeg(s, arena, out, why, job);
        if (job.over)
            st = jpeg_wide(s, arena, out, why, job);
    } else if (k == ArtKind::Png)
        st = png(s, arena, out, why);
    else if (why)
        *why = "unknown image type";
    Arena::unbind();
    out.read_ns = s.read_ns;
    out.anon_kb = out.read_anon ? anon_kb() : -1;
    out.arena_peak = arena.peak();
    out.need = arena.want();
    arena.reset();
    out.err = io_errno(s.err) ? s.err : 0;
    if (s.err == ECANCELED) {
        if (why)
            *why = "stopped";
        st = ArtStatus::Stopped;
    }
    if (st != ArtStatus::Ok && st != ArtStatus::Stopped && out.err) {
        if (why)
            *why = strerror(out.err);
        st = ArtStatus::Io;
    }
    return st;
}

enum class Try { Ok, NoArt, Memory, Stop };

static_assert(std::is_same_v<JSAMPLE, unsigned char>, "a sink row is 8 bit samples");

struct Cover {
    int w = 0, h = 0, quality = kArtGetQuality;
    CoverCode code = CoverCode::Ok;
};

struct SinkOut {
    int w = 0, h = 0, adam7 = 0;
    const PixSink* sink = nullptr;
    ArtStatus status = ArtStatus::Ok;
    BandJob job;
};

bool crop_fits(int w, int h, int W, int H)
{
    int cw, ch;
    crop_of(w, h, W, H, cw, ch);
    return cw >= W && ch >= H;
}

bool sink_size(int iw, int ih, const SinkOut& to, int& W, int& H)
{
    int cw, ch;
    crop_of(iw, ih, to.w, to.h, cw, ch);
    bool fits = cw >= to.w && ch >= to.h;
    W = fits ? to.w : cw;
    H = fits ? to.h : ch;
    return W > 0 && H > 0;
}

struct RowOut {
    int W = 0, H = 0, cw = 0, ch = 0, x0 = 0, y0 = 0, cur = -1;
    uint32_t n = 0;
    uint32_t* sum = nullptr;
    uint16_t* cx = nullptr;
    JSAMPLE* line = nullptr;
    jpeg_compress_struct* enc = nullptr;
    const PixSink* sink = nullptr;

    bool init(Arena& a, int w, int h, int ow, int oh, jpeg_compress_struct* e, const PixSink* out = nullptr)
    {
        W = ow;
        H = oh;
        crop_of(w, h, W, H, cw, ch);
        x0 = (w - cw) / 2;
        y0 = (h - ch) / 2;
        enc = e;
        sink = out;
        sum = (uint32_t*)a.alloc((size_t)W * 12);
        cx = (uint16_t*)a.alloc((size_t)W * 2);
        line = (JSAMPLE*)a.alloc((size_t)W * 3);
        if (!sum || !cx || !line)
            return false;
        memset(cx, 0, (size_t)W * 2);
        for (int x = 0; x < cw; x++)
            cx[(int64_t)x * W / cw]++;
        return true;
    }

    void flush()
    {
        for (int x = 0; x < W; x++) {
            uint32_t k = (uint32_t)cx[x] * n;
            for (int c = 0; c < 3; c++)
                line[x * 3 + c] = (JSAMPLE)((sum[x * 3 + c] + k / 2) / k);
        }
        if (sink) {
            sink->put(sink->ctx, cur, line);
            return;
        }
        JSAMPROW r[1] = {line};
        jpeg_write_scanlines(enc, r, 1);
    }

    void row(int y, const uint32_t* px)
    {
        if (y < y0 || y >= y0 + ch)
            return;
        int by = (int)((int64_t)(y - y0) * H / ch);
        if (by != cur) {
            if (cur >= 0)
                flush();
            cur = by;
            n = 0;
            memset(sum, 0, (size_t)W * 12);
        }
        n++;
        for (int x = 0; x < cw; x++) {
            uint32_t v = px[x0 + x];
            uint32_t* d = sum + (size_t)((int64_t)x * W / cw) * 3;
            d[0] += v >> 16 & 0xFF;
            d[1] += v >> 8 & 0xFF;
            d[2] += v & 0xFF;
        }
    }

    void finish()
    {
        if (cur >= 0)
            flush();
    }

    void keep(BandKeep& k, bool save)
    {
        if (save) {
            k.row = cur;
            k.rows = n;
            k.sum.assign(sum, sum + (size_t)W * 3);
            return;
        }
        cur = k.row;
        n = k.rows;
        std::copy(k.sum.begin(), k.sum.end(), sum);
    }
};

struct Grid {
    int w = 0, h = 0;
    uint32_t* px = nullptr;
    PixSink sink;

    bool init(Arena& a, int gw, int gh)
    {
        w = gw;
        h = gh;
        px = (uint32_t*)a.alloc((size_t)gw * gh * 4);
        sink = {put, this};
        return px != nullptr;
    }

    uint32_t operator()(int x, int y) const { return px[(size_t)y * w + x]; }

    static void put(void* p, int y, const JSAMPLE* rgb)
    {
        Grid& g = *(Grid*)p;
        uint32_t* r = g.px + (size_t)y * g.w;
        for (int x = 0; x < g.w; x++)
            r[x] = (uint32_t)rgb[x * 3] << 16 | (uint32_t)rgb[x * 3 + 1] << 8 | rgb[x * 3 + 2];
    }
};

void put_backdrop(void* p, int y, const JSAMPLE* rgb)
{
    Backdrop& b = *(Backdrop*)p;
    if (b.mem.empty())
        b.mem.assign((size_t)b.w * b.h, 0);
    for (int x = 0; x < b.w; x++)
        b.mem[b.index(x, y)] = (uint32_t)rgb[x * 3] << 16 | (uint32_t)rgb[x * 3 + 1] << 8 | rgb[x * 3 + 2];
}

template <class S> bool bilinear(Arena& ar, const S& src, int sw, int sh, int W, int H, PixSink& out)
{
    JSAMPLE* line = (JSAMPLE*)ar.alloc((size_t)W * 3);
    int* xs = (int*)ar.alloc((size_t)W * 3 * sizeof(int));
    if (!line || !xs || sw <= 0 || sh <= 0)
        return false;
    for (int x = 0; x < W; x++)
        lin_axis(sw, W, x, xs[x * 3], xs[x * 3 + 1], xs[x * 3 + 2]);
    for (int y = 0; y < H; y++) {
        int y0, y1, wy;
        lin_axis(sh, H, y, y0, y1, wy);
        for (int x = 0; x < W; x++) {
            int x0 = xs[x * 3], x1 = xs[x * 3 + 1], wx = xs[x * 3 + 2];
            uint32_t v = mix4(src(x0, y0), src(x1, y0), src(x0, y1), src(x1, y1), wx, wy);
            for (int k = 0; k < 3; k++)
                line[x * 3 + k] = (JSAMPLE)(v >> (16 - 8 * k));
        }
        out.put(out.ctx, y, line);
    }
    return true;
}

void box_pass(uint32_t* p, int n, ptrdiff_t step, int r, uint32_t* tmp)
{
    for (int i = 0; i < n; i++)
        tmp[i] = p[i * step];
    int w = 2 * r + 1, sum[3] = {};
    auto add = [&](int i, int sign) {
        uint32_t v = tmp[std::clamp(i, 0, n - 1)];
        for (int k = 0; k < 3; k++)
            sum[k] += sign * (int)(v >> (16 - 8 * k) & 0xFF);
    };
    for (int i = -r; i <= r; i++)
        add(i, 1);
    for (int i = 0; i < n; i++) {
        uint32_t o = 0;
        for (int k = 0; k < 3; k++)
            o = o << 8 | (uint32_t)((sum[k] + w / 2) / w);
        p[i * step] = o;
        add(i + r + 1, 1);
        add(i - r, -1);
    }
}

bool blur(Grid& g, int r, Arena& ar)
{
    uint32_t* tmp = (uint32_t*)ar.alloc((size_t)std::max(g.w, g.h) * 4);
    if (!tmp)
        return false;
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < g.h; y++)
            box_pass(g.px + (size_t)y * g.w, g.w, 1, r, tmp);
        for (int x = 0; x < g.w; x++)
            box_pass(g.px + x, g.h, g.w, r, tmp);
    }
    return true;
}

template <class R, class D>
bool build_blur(Arena& ar, const R& at, int sw, int sh, int W, int H, D reduced, PixSink& out)
{
    int cw, ch;
    crop_of(sw, sh, W, H, cw, ch);
    int x0 = (sw - cw) / 2, y0 = (sh - ch) / 2;
    auto crop = [&](int x, int y) { return at(x0 + x, y0 + y); };
    Grid g;
    bool ok = g.init(ar, (int)(((int64_t)W * tok::backdrop_coverGrid) >> kFxBits),
                     (int)(((int64_t)H * tok::backdrop_coverGrid) >> kFxBits));
    if (ok && crop_fits(sw, sh, g.w, g.h)) {
        RowOut ro;
        uint32_t* row = (uint32_t*)ar.alloc((size_t)sw * 4);
        ok = row && ro.init(ar, sw, sh, g.w, g.h, nullptr, &g.sink);
        for (int y = 0; ok && y < sh; y++) {
            for (int x = 0; x < sw; x++)
                row[x] = at(x, y);
            ro.row(y, row);
        }
        if (ok)
            ro.finish();
    } else if (ok) {
        ok = bilinear(ar, crop, cw, ch, g.w, g.h, g.sink);
    }
    reduced();
    return ok && blur(g, cover_radius(), ar) && bilinear(ar, g, g.w, g.h, W, H, out);
}

template <class F> bool build_blur_rows(Arena& ar, F&& feed, int sw, int sh, int W, int H, PixSink& out)
{
    Grid g;
    bool ok = g.init(ar, (int)(((int64_t)W * tok::backdrop_coverGrid) >> kFxBits),
                     (int)(((int64_t)H * tok::backdrop_coverGrid) >> kFxBits));
    if (!ok || !crop_fits(sw, sh, g.w, g.h))
        return false;
    RowOut ro;
    ok = ro.init(ar, sw, sh, g.w, g.h, nullptr, &g.sink) && feed([&ro](int y, const uint32_t* row) {
        ro.row(y, row);
        return true;
    });
    if (ok)
        ro.finish();
    return ok && blur(g, cover_radius(), ar) && bilinear(ar, g, g.w, g.h, W, H, out);
}

struct GroundSink {
    Image* img;
    const int* shade;
    uint32_t bg;

    static void put(void* p, int y, const JSAMPLE* rgb)
    {
        GroundSink& s = *(GroundSink*)p;
        Image& f = *s.img;
        if (f.mem.empty())
            f.mem.resize((size_t)f.w * f.h);
        int a = s.shade[y];
        for (int x = 0; x < f.w; x++) {
            uint32_t v = (uint32_t)rgb[x * 3] << 16 | (uint32_t)rgb[x * 3 + 1] << 8 | rgb[x * 3 + 2];
            f.mem[f.index(x, y)] = shade_px<LiveF>(v, s.bg, a, x, y);
        }
    }
};

struct SaverSink {
    static bool start(void* p, int w, int h)
    {
        Image& m = *(Image*)p;
        m.w = w;
        m.h = h;
        m.mem.assign((size_t)w * h, LiveF::pack(0));
        return true;
    }

    static void put(void* p, int y, const JSAMPLE* rgb)
    {
        Image& m = *(Image*)p;
        for (int x = 0; x < m.w; x++)
            m.mem[m.index(x, y)] =
                LiveF::pack((uint32_t)rgb[x * 3] << 16 | (uint32_t)rgb[x * 3 + 1] << 8 | rgb[x * 3 + 2]);
    }
};

constexpr int accum_side(size_t bytes)
{
    int s = 1;
    while ((size_t)(s + 1) * (s + 1) * 12 + (size_t)(s + 1) * 2 <= bytes)
        s++;
    return s;
}

constexpr size_t kMvAdam7Room = 8 * (size_t)kArtMaxWidth + 51 * (size_t)kPortraitH + (256u << 10);
constexpr int kMvAdam7 = std::min(board::kMvGroundMax, accum_side(kArtArena - kMvAdam7Room));

constexpr double kMvPlain = 2.3;

std::vector<uint32_t> mv_aims(const std::vector<uint32_t>& tint)
{
    constexpr int n = kMvGrid, all = n * n;
    std::vector<MvLabC> lab((size_t)all);
    std::vector<int> rim;
    for (int k = 0; k < all; k++) {
        const uint32_t* t = &tint[(size_t)k * 4];
        double c = std::max(1u, t[3]);
        lab[(size_t)k] = mv_to_lab(srgb_lin(t[0] / c), srgb_lin(t[1] / c), srgb_lin(t[2] / c));
        if (k < n || k >= all - n || k % n == 0 || k % n == n - 1)
            rim.push_back(k);
    }
    auto apart = [](const MvLabC& a, const MvLabC& b) {
        return std::sqrt((a.L - b.L) * (a.L - b.L) + (a.a - b.a) * (a.a - b.a) + (a.b - b.b) * (a.b - b.b));
    };
    std::vector<double> v(rim.size());
    auto rank = [&](size_t at, auto&& of) {
        std::transform(rim.begin(), rim.end(), v.begin(), [&](int k) { return of(lab[(size_t)k]); });
        std::nth_element(v.begin(), v.begin() + (ptrdiff_t)at, v.end());
        return v[at];
    };
    const size_t half = v.size() / 2;
    const MvLabC mid{rank(half, [](const MvLabC& c) { return c.L; }), rank(half, [](const MvLabC& c) { return c.a; }),
                     rank(half, [](const MvLabC& c) { return c.b; })};
    if (rank(v.size() * 9 / 10, [&](const MvLabC& c) { return apart(c, mid); }) < kMvPlain)
        return {};
    std::vector<double> way((size_t)all, 1e9);
    for (int k = 0; k < all; k++)
        if (std::min({k % n, k / n, n - 1 - k % n, n - 1 - k / n}) < 2)
            way[(size_t)k] = 0;
    for (bool more = true; more;) {
        more = false;
        for (int s = 0; s < 2 * all; s++) {
            int k = s < all ? s : 2 * all - 1 - s, x = k % n;
            for (int u : {x > 0 ? k - 1 : -1, x < n - 1 ? k + 1 : -1, k - n, k + n}) {
                if (u < 0 || u >= all)
                    continue;
                double w = way[(size_t)u] + apart(lab[(size_t)u], lab[(size_t)k]);
                if (w < way[(size_t)k] - 1e-9) {
                    way[(size_t)k] = w;
                    more = true;
                }
            }
        }
    }
    std::vector<uint32_t> out((size_t)all);
    std::transform(way.begin(), way.end(), out.begin(), [](double w) { return (uint32_t)std::lround(w * 256); });
    return out;
}

struct MvSink {
    Image* img = nullptr;
    std::vector<uint32_t>* map = nullptr;
    std::vector<uint32_t> tint;
    std::vector<int> luma;
    int side = 0, ask_vw = 0, ask_vh = 0, src_w = 0, src_h = 0, vx = 0, vy = 0, vw = 1, vh = 1, rows = 0;
    Arena* arena = nullptr;
    RowScale up;
    bool scaled = false;
    void (*poll)(void* ctx) = nullptr;
    void (*calm)(void* ctx) = nullptr;
    void* ctx = nullptr;

    static void again(void* p)
    {
        MvSink& s = *(MvSink*)p;
        if (s.calm)
            s.calm(s.ctx);
    }

    static void source(void* p, int w, int h)
    {
        MvSink& s = *(MvSink*)p;
        s.src_w = w;
        s.src_h = h;
    }

    static bool start(void* p, int w, int h)
    {
        MvSink& s = *(MvSink*)p;
        Image& m = *s.img;
        int g = std::clamp(w, std::min(kPortraitH, s.side), s.side);
        m.w = m.h = g;
        m.mem.resize((size_t)g * g);
        s.luma.resize((size_t)g);
        s.vw = std::clamp((int)((int64_t)s.ask_vw * g / s.side), 1, g);
        s.vh = std::clamp((int)((int64_t)s.ask_vh * g / s.side), 1, g);
        s.vx = (g - s.vw) / 2;
        s.vy = (g - s.vh) / 2;
        s.rows = h;
        s.scaled = w != g || h != g;
        return !s.scaled || s.up.init(*s.arena, w, h, g, g, out, p);
    }

    static void out(void* p, int y, const JSAMPLE* rgb)
    {
        MvSink& s = *(MvSink*)p;
        Image& m = *s.img;
        bool in_y = y >= s.vy && y < s.vy + s.vh;
        size_t row = in_y ? (size_t)((y - s.vy) * kMvGrid / s.vh) * kMvGrid : 0;
        for (int x = 0; x < m.w; x++) {
            const JSAMPLE* c = rgb + x * 3;
            m.mem[m.index(x, y)] = LiveF::pack((uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2]);
            int l = (c[0] * 2 + c[1] * 5 + c[2]) >> 3;
            if (in_y && x >= s.vx && x < s.vx + s.vw) {
                size_t i = row + (size_t)((x - s.vx) * kMvGrid / s.vw);
                (*s.map)[i] += (uint32_t)((x > 0 ? std::abs(l - s.luma[(size_t)x - 1]) : 0) +
                                          (y > 0 ? std::abs(l - s.luma[(size_t)x]) : 0));
                uint32_t* t = &s.tint[i * 4];
                t[0] += c[0];
                t[1] += c[1];
                t[2] += c[2];
                t[3]++;
            }
            s.luma[(size_t)x] = l;
        }
    }

    static void put(void* p, int y, const JSAMPLE* rgb)
    {
        MvSink& s = *(MvSink*)p;
        if (s.poll && (y & 15) == 0)
            s.poll(s.ctx);
        if (!s.scaled) {
            out(p, y, rgb);
            return;
        }
        s.up.push(y, rgb);
        if (y == s.rows - 1)
            s.up.finish();
    }
};

struct FanSink {
    PixSink to[4];
    int n = 0;

    static void put(void* p, int y, const JSAMPLE* rgb)
    {
        FanSink& s = *(FanSink*)p;
        for (int i = 0; i < s.n; i++)
            s.to[i].put(s.to[i].ctx, y, rgb);
    }
};

void shade_frame(const Backdrop& s, Image& out, const int* shade, uint32_t bg)
{
    out.w = s.w;
    out.h = s.h;
    out.mem.resize((size_t)s.w * s.h);
    for (int y = 0; y < s.h; y++) {
        int a = shade[y];
        for (int x = 0; x < s.w; x++)
            out.mem[out.index(x, y)] = shade_px<LiveF>(s.mem[s.index(x, y)], bg, a, x, y);
    }
}

void enc_start(jpeg_compress_struct& e, JDst& dst, std::vector<uint8_t>& out, int w, int h, int quality)
{
    jpeg_create_compress(&e);
    d_attach(e, dst, out);
    e.image_width = (JDIMENSION)w;
    e.image_height = (JDIMENSION)h;
    e.input_components = 3;
    e.in_color_space = JCS_RGB;
    jpeg_set_defaults(&e);
    jpeg_set_quality(&e, quality, TRUE);
    jpeg_start_compress(&e, TRUE);
}

Try jpeg_get(Stream& s, int want, Arena& arena, std::vector<uint8_t>& out, int& side,
             const std::atomic<bool>* stop, std::string* why, Cover* cover = nullptr, SinkOut* to = nullptr,
             bool* over = nullptr)
{
    jpeg_decompress_struct c;
    jpeg_compress_struct e;
    JDst dst;
    JErr err;
    memset(&c, 0, sizeof c);
    memset(&e, 0, sizeof e);
    c.err = e.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = j_exit;
    err.pub.emit_message = j_emit;
    err.pub.output_message = j_output;
    volatile bool created = false, encoding = false, stopped = false;
    JStop prog{};
    prog.pub.progress_monitor = j_progress;
    prog.stop = stop;
    if (setjmp(err.jump)) {
        bool halted = stopped || prog.hit;
        bool pressed = !halted && arena.pressed() && (over_cap(err) || memory_error(err)), held = halted || pressed;
        bool capped = !held && over_cap(err);
        if (to)
            to->job.over = capped && to->job.num;
        if (over)
            *over = capped;
        if (why)
            *why = pressed ? "no memory room" : capped ? "progressive coefficients over the cap" : err.msg;
        if (cover)
            cover->code = held ? CoverCode::Stopped : capped ? CoverCode::Capped
                          : memory_error(err)                ? CoverCode::Memory
                                                             : CoverCode::Bad;
        if (to)
            to->status = pressed ? ArtStatus::Held : held ? ArtStatus::Stopped : capped ? ArtStatus::Capped
                         : memory_error(err)                ? ArtStatus::Memory
                                                            : ArtStatus::Failed;
        if (encoding)
            jpeg_destroy_compress(&e);
        if (created)
            jpeg_destroy_decompress(&c);
        return held ? Try::Stop : capped ? Try::NoArt : memory_error(err) ? Try::Memory : Try::NoArt;
    }
    jpeg_create_decompress(&c);
    created = true;
    if (stop)
        c.progress = &prog.pub;
    j_source(c, s);
    jpeg_read_header(&c, TRUE);
    if (!jpeg_space(c.jpeg_color_space)) {
        if (why)
            *why = "unsupported color space";
        if (cover)
            cover->code = CoverCode::ColorSpace;
        if (to)
            to->status = ArtStatus::Capped;
        jpeg_destroy_decompress(&c);
        return Try::NoArt;
    }
    int W, H;
    if (to) {
        if (to->sink->source)
            to->sink->source(to->sink->ctx, (int)c.image_width, (int)c.image_height);
        if (!sink_size((int)c.image_width, (int)c.image_height, *to, W, H)) {
            if (why)
                *why = "picture too small";
            to->status = ArtStatus::Failed;
            jpeg_destroy_decompress(&c);
            return Try::NoArt;
        }
    } else if (cover) {
        int iw = (int)c.image_width, ih = (int)c.image_height;
        CoverCode refuse = iw > kArtMaxWidth || ih > kArtMaxWidth      ? CoverCode::TooLarge
                           : !crop_fits(iw, ih, cover->w, cover->h) ? CoverCode::TooSmall
                                                                     : CoverCode::Ok;
        if (refuse != CoverCode::Ok) {
            if (why)
                *why = refuse == CoverCode::TooLarge ? "too large in pixels" : "picture too small";
            cover->code = refuse;
            jpeg_destroy_decompress(&c);
            return Try::NoArt;
        }
        W = cover->w;
        H = cover->h;
    } else {
        side = std::min(want, (int)std::min(c.image_width, c.image_height));
        W = H = side;
    }
    c.out_color_space = JCS_EXT_BGRX;
    c.dct_method = JDCT_ISLOW;
    c.scale_denom = 8;
    for (int num = 1; num <= 8; num++) {
        c.scale_num = (unsigned)num;
        jpeg_calc_output_dimensions(&c);
        bool fits = cover || to ? crop_fits((int)c.output_width, (int)c.output_height, W, H)
                                : (int)std::min(c.output_width, c.output_height) >= side;
        if (fits || num == 8)
            break;
    }
    int w = (int)c.output_width, h = (int)c.output_height;
    const size_t base = (size_t)w * 4 + (size_t)W * 17, more = coef_bytes(c);
    if (!arena.admit(base, more))
        ERREXIT(&c, JERR_OUT_OF_MEMORY);
    if (to) {
        to->job.base = base;
        to->job.more = more;
        to->job.num = c.scale_num;
        to->job.drop = unread_scans(c);
        to->job.w = w;
        to->job.h = h;
        to->job.W = W;
        to->job.H = H;
    }
    uint32_t* row = (uint32_t*)arena.alloc((size_t)w * 4);
    if (!to) {
        encoding = true;
        enc_start(e, dst, out, W, H, cover ? cover->quality : kArtGetQuality);
    }
    RowOut ro;
    if (!row || !ro.init(arena, w, h, W, H, to ? nullptr : &e, to ? to->sink : nullptr) ||
        (to && to->sink->start && !to->sink->start(to->sink->ctx, W, H)))
        ERREXIT(&c, JERR_OUT_OF_MEMORY);
    jpeg_start_decompress(&c);
    while (c.output_scanline < c.output_height) {
        int y = (int)c.output_scanline;
        if (stop && (y & 31) == 0 && stop->load()) {
            stopped = true;
            ERREXIT(&c, JERR_OUT_OF_MEMORY);
        }
        JSAMPROW rows[1] = {(JSAMPROW)row};
        jpeg_read_scanlines(&c, rows, 1);
        ro.row(y, row);
    }
    ro.finish();
    jpeg_finish_decompress(&c);
    jpeg_destroy_decompress(&c);
    created = false;
    if (encoding) {
        jpeg_finish_compress(&e);
        jpeg_destroy_compress(&e);
        encoding = false;
    }
    if (err.truncated) {
        if (why)
            *why = "truncated";
        if (cover)
            cover->code = CoverCode::Bad;
        if (to)
            to->status = ArtStatus::Failed;
        return Try::NoArt;
    }
    return Try::Ok;
}

Try png_get(Stream& s, int want, Arena& arena, std::vector<uint8_t>& out, int& side, const std::atomic<bool>* stop,
            std::string* why, Cover* cover = nullptr, SinkOut* to = nullptr)
{
    t_png_arena = &arena;
    spng_alloc alloc{p_malloc, p_realloc, p_calloc, p_free};
    spng_ctx* ctx = spng_ctx_new2(&alloc, 0);
    jpeg_compress_struct e;
    JDst dst;
    JErr err;
    memset(&e, 0, sizeof e);
    e.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = j_exit;
    err.pub.emit_message = j_emit;
    err.pub.output_message = j_output;
    volatile bool encoding = false;
    auto fail = [&](Try t, const std::string& m) {
        if (why)
            *why = m;
        if (cover && cover->code == CoverCode::Ok)
            cover->code = t == Try::Stop ? CoverCode::Stopped : t == Try::Memory ? CoverCode::Memory : CoverCode::Bad;
        if (to && to->status == ArtStatus::Ok)
            to->status = t == Try::Stop ? ArtStatus::Stopped : t == Try::Memory ? ArtStatus::Memory : ArtStatus::Failed;
        if (encoding)
            jpeg_destroy_compress(&e);
        if (ctx)
            spng_ctx_free(ctx);
        t_png_arena = nullptr;
        return t;
    };
    if (setjmp(err.jump))
        return fail(memory_error(err) ? Try::Memory : Try::NoArt, err.msg);
    if (!ctx)
        return fail(Try::Memory, "spng context");
    spng_set_image_limits(ctx, cover ? 1u << 16 : kArtMaxWidth, 1u << 16);
    spng_set_png_stream(ctx, p_read, &s);
    spng_ihdr ih;
    int r = spng_get_ihdr(ctx, &ih);
    if (r && to && (r == SPNG_EWIDTH || r == SPNG_EHEIGHT || r == SPNG_EUSER_WIDTH || r == SPNG_EUSER_HEIGHT))
        to->status = ArtStatus::Capped;
    if (r)
        return fail(Try::NoArt, spng_strerror(r));
    int w = (int)ih.width, h = (int)ih.height, W, H;
    if (to) {
        if (to->sink->source)
            to->sink->source(to->sink->ctx, w, h);
        if (!sink_size(w, h, *to, W, H))
            return fail(Try::NoArt, "picture too small");
        if (ih.interlace_method && to->adam7 > 0 && W == H)
            W = H = std::min(W, to->adam7);
        side = W;
    } else if (cover) {
        CoverCode refuse = w > kArtMaxWidth || h > kArtMaxWidth   ? CoverCode::TooLarge
                           : !crop_fits(w, h, cover->w, cover->h) ? CoverCode::TooSmall
                                                                  : CoverCode::Ok;
        if (refuse != CoverCode::Ok) {
            cover->code = refuse;
            return fail(Try::NoArt, refuse == CoverCode::TooLarge ? "too large in pixels" : "picture too small");
        }
        W = cover->w;
        H = cover->h;
    } else {
        side = std::min(want, std::min(w, h));
        W = H = side;
    }
    size_t row_bytes = (size_t)w * 4;
    if (!arena.admit(row_bytes * 2 + (ih.interlace_method ? box_bytes(w, h, W, H) : (size_t)W * 17), 0)) {
        if (to)
            to->status = ArtStatus::Held;
        return fail(Try::Stop, "no memory room");
    }
    uint8_t* raw = (uint8_t*)arena.alloc(row_bytes);
    uint32_t* row = (uint32_t*)arena.alloc(row_bytes);
    if (!raw || !row)
        return fail(Try::Memory, "arena");
    if (!to) {
        encoding = true;
        enc_start(e, dst, out, W, H, cover ? cover->quality : kArtGetQuality);
    }
    RowOut ro;
    Accum acc;
    if (ih.interlace_method ? !acc.init(arena, w, h, W, H)
                            : !ro.init(arena, w, h, W, H, to ? nullptr : &e, to ? to->sink : nullptr))
        return fail(Try::Memory, "arena");
    if (to && to->sink->start && !to->sink->start(to->sink->ctx, W, H))
        return fail(Try::Memory, "no memory for the rows");
    r = spng_decode_image(ctx, nullptr, 0, SPNG_FMT_RGBA8, SPNG_DECODE_PROGRESSIVE | SPNG_DECODE_TRNS);
    if (r)
        return fail(r == SPNG_EMEM ? Try::Memory : Try::NoArt, spng_strerror(r));
    for (int n = 0;; n++) {
        if (stop && (n & 31) == 0 && stop->load())
            return fail(Try::Stop, "held");
        spng_row_info ri;
        if (spng_get_row_info(ctx, &ri))
            break;
        r = spng_decode_row(ctx, raw, row_bytes);
        if (r && r != SPNG_EOI)
            return fail(r == SPNG_EMEM ? Try::Memory : Try::NoArt, spng_strerror(r));
        int first = ih.interlace_method ? kAdam7X[ri.pass] : 0, step = ih.interlace_method ? kAdam7Dx[ri.pass] : 1;
        for (int x = first; x < w; x += step)
            row[x] = over_tile(raw + x * 4);
        if (ih.interlace_method)
            acc.row((int)ri.row_num, row, first, step);
        else
            ro.row((int)ri.row_num, row);
        if (r == SPNG_EOI)
            break;
    }
    if (ih.interlace_method) {
        const uint32_t* px = acc.finish(nullptr);
        if (!px)
            return fail(Try::NoArt, "no box sums");
        JSAMPLE* line = (JSAMPLE*)raw;
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                uint32_t v = px[(size_t)y * W + x];
                line[x * 3] = (JSAMPLE)(v >> 16 & 0xFF);
                line[x * 3 + 1] = (JSAMPLE)(v >> 8 & 0xFF);
                line[x * 3 + 2] = (JSAMPLE)(v & 0xFF);
            }
            if (to) {
                to->sink->put(to->sink->ctx, y, line);
                continue;
            }
            JSAMPROW rows[1] = {line};
            jpeg_write_scanlines(&e, rows, 1);
        }
    }
    ro.finish();
    if (encoding) {
        jpeg_finish_compress(&e);
        jpeg_destroy_compress(&e);
        encoding = false;
    }
    spng_ctx_free(ctx);
    ctx = nullptr;
    t_png_arena = nullptr;
    return Try::Ok;
}

ArtStatus sink_bands(Stream& s, Arena& arena, SinkOut& to, const std::atomic<bool>* stop, std::string* why)
{
    RowOut ro;
    JStop prog{};
    prog.pub.progress_monitor = j_progress;
    prog.stop = stop;
    BandJob& j = to.job;
    j.prog = &prog;
    j.keep = to.sink->keep;
    const bool on = j.keep && j.keep->on;
    if (to.sink->again)
        to.sink->again(to.sink->ctx);
    arena.made((size_t)j.W * j.H * to.sink->each);
    ArtStatus st = jpeg_bands(
        s, arena, j,
        [&] {
            return ro.init(arena, j.w, j.h, j.W, j.H, nullptr, to.sink) &&
                   (on || !to.sink->start || to.sink->start(to.sink->ctx, j.W, j.H));
        },
        [&](int y, const uint32_t* px) { ro.row(y, px); }, [&](BandKeep& k, bool save) { ro.keep(k, save); }, why);
    if (to.sink->slow)
        *to.sink->slow = j.slow;
    if (st == ArtStatus::Ok)
        ro.finish();
    return st;
}

ArtStatus sink_rows(Stream& s, ArtKind kind, int w, int h, int adam7, Arena& arena, const PixSink& sink,
                    const std::atomic<bool>* stop, std::string* why)
{
    uint8_t head[8];
    size_t n = s.read(head, sizeof head);
    s.pos = 0;
    ArtKind k = art_kind_of(head, n);
    if (k == ArtKind::None)
        k = kind;
    SinkOut to;
    to.w = w;
    to.h = h;
    to.adam7 = adam7;
    to.sink = &sink;
    std::vector<uint8_t> none;
    int side = 0;
    arena.bind();
    if (w <= 0 || h <= 0 || !sink.put) {
        if (why)
            *why = "no output size";
        to.status = ArtStatus::Failed;
    } else if (k == ArtKind::Jpeg && sink.keep && sink.keep->on) {
        to.job = sink.keep->job;
        if (!arena.admit(to.job.base, to.job.more) || arena.pressed()) {
            if (why)
                *why = "no memory room";
            to.status = ArtStatus::Held;
        } else {
            to.status = sink_bands(s, arena, to, stop, why);
        }
    } else if (k == ArtKind::Jpeg) {
        to.job.t0 = thread_ms();
        jpeg_get(s, 0, arena, none, side, stop, why, nullptr, &to);
        if (to.job.over && sink.parts)
            to.status = sink_bands(s, arena, to, stop, why);
    } else if (k == ArtKind::Png) {
        png_get(s, 0, arena, none, side, stop, why, nullptr, &to);
    } else {
        if (why)
            *why = "unknown image type";
        to.status = ArtStatus::Failed;
    }
    Arena::unbind();
    int err = io_errno(s.err) ? s.err : 0;
    if (s.err == ECANCELED) {
        if (why)
            *why = "stopped";
        return ArtStatus::Stopped;
    }
    if (to.status != ArtStatus::Ok && to.status != ArtStatus::Stopped && err) {
        if (why)
            *why = strerror(err);
        return ArtStatus::Io;
    }
    return to.status;
}

bool same_picture(const ArtSource& a, const ArtSource& b, const std::atomic<bool>* stop)
{
    if (a.kind == ArtKind::None || b.kind != a.kind || !a.len || b.len != a.len)
        return false;
    int fa = ::open(a.path.c_str(), O_RDONLY | O_CLOEXEC), fb = ::open(b.path.c_str(), O_RDONLY | O_CLOEXEC);
    uint8_t x[64], y[64];
    size_t n = std::min<size_t>(sizeof x, a.len);
    bool same = fa >= 0 && fb >= 0;
    for (uint32_t k = 1; same && k <= 3; k++) {
        off_t at = (off_t)((a.len - n) * k / 4);
        same = !(stop && stop->load()) && pread(fa, x, n, a.off + at) == (ssize_t)n &&
               !(stop && stop->load()) && pread(fb, y, n, b.off + at) == (ssize_t)n && memcmp(x, y, n) == 0;
    }
    if (fa >= 0)
        ::close(fa);
    if (fb >= 0)
        ::close(fb);
    return same;
}

}

ArtStatus decode_art(int fd, uint64_t off, uint64_t len, ArtKind kind, Arena& arena, Thumbs& out, std::string* why,
                     uint64_t file_size)
{
    if (kind == ArtKind::Ogg) {
        struct stat st {};
        std::vector<uint8_t> img;
        int64_t t0 = timing_ns();
        int err = 0;
        bool halted = false;
        if ((!file_size && fstat(fd, &st) != 0) ||
            !ogg_picture(fd, file_size ? file_size : (uint64_t)st.st_size, img, &err, out.stop, &halted)) {
            if (halted) {
                if (why)
                    *why = "stopped";
                return ArtStatus::Stopped;
            }
            out.err = io_errno(err) ? err : 0;
            if (why)
                *why = out.err ? strerror(out.err) : "no ogg picture";
            return out.err ? ArtStatus::Io : ArtStatus::Failed;
        }
        int64_t read = t0 ? mono_ns() - t0 : 0;
        ArtStatus r = decode_art_mem(img.data(), img.size(), arena, out, why);
        out.read_ns = read;
        out.need += img.size();
        return r;
    }
    Stream s{fd, off, len, 0};
    s.stop = out.stop;
    s.on_read = &out.on_read;
    return decode(s, kind, arena, out, why);
}

ArtStatus decode_art_mem(const uint8_t* p, size_t n, Arena& arena, Thumbs& out, std::string* why)
{
    Stream s{-1, 0, n, 0, p};
    return decode(s, ArtKind::None, arena, out, why);
}

namespace {

GetCode encode_from(const Stream& from, int px, Arena& arena, ArtJpeg& out, const std::atomic<bool>* stop,
                    std::string* why, bool* over)
{
    for (int want : {px, 256, kThumbMax}) {
        if (want > px || (out.side && want >= out.side))
            continue;
        Stream s = from;
        uint8_t head[8];
        size_t n = s.read(head, sizeof head);
        s.pos = 0;
        ArtKind k = art_kind_of(head, n);
        int side = 0;
        arena.bind();
        Try t = k == ArtKind::Jpeg ? jpeg_get(s, want, arena, out.bytes, side, stop, why, nullptr, nullptr, over)
                : k == ArtKind::Png ? png_get(s, want, arena, out.bytes, side, stop, why)
                                    : Try::NoArt;
        Arena::unbind();
        out.arena_peak = std::max(out.arena_peak, arena.peak());
        arena.reset();
        if (t == Try::Ok) {
            out.side = side;
            out.crc = crc32(out.bytes.data(), out.bytes.size());
            return GetCode::Ok;
        }
        out.bytes.clear();
        if (t == Try::Stop)
            return GetCode::Busy;
        if (t == Try::NoArt)
            return GetCode::NotFound;
        out.side = side ? side : want;
    }
    return GetCode::NotFound;
}

}

GetCode encode_art(int fd, uint64_t off, uint64_t len, ArtKind kind, int px, Arena& arena, ArtJpeg& out,
                   const std::atomic<bool>* stop, std::string* why, bool* over)
{
    if (kind != ArtKind::Ogg)
        return encode_from(Stream{fd, off, len, 0}, px, arena, out, stop, why, over);
    std::vector<uint8_t> mem;
    struct stat st;
    if (fstat(fd, &st) != 0 || !ogg_picture(fd, (uint64_t)st.st_size, mem)) {
        if (why)
            *why = "no ogg picture";
        return GetCode::NotFound;
    }
    return encode_from(Stream{-1, 0, mem.size(), 0, mem.data()}, px, arena, out, stop, why, over);
}

GetCode encode_art_mem(const uint8_t* p, size_t n, int px, Arena& arena, ArtJpeg& out, const std::atomic<bool>* stop,
                       std::string* why)
{
    return encode_from(Stream{-1, 0, n, 0, p}, px, arena, out, stop, why, nullptr);
}

namespace {

struct WidePx {
    int w = 0, h = 0;
    std::vector<uint8_t> px;

    static bool start(void* p, int w, int h)
    {
        WidePx& s = *(WidePx*)p;
        s.w = w;
        s.h = h;
        s.px.assign((size_t)w * h * 3, 0);
        return true;
    }

    static void put(void* p, int y, const JSAMPLE* rgb)
    {
        WidePx& s = *(WidePx*)p;
        memcpy(s.px.data() + (size_t)y * s.w * 3, rgb, (size_t)s.w * 3);
    }
};

bool jpeg_of(WidePx& p, Arena& arena, std::vector<uint8_t>& out, std::string* why)
{
    jpeg_compress_struct e;
    JDst dst;
    JErr err;
    memset(&e, 0, sizeof e);
    e.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = j_exit;
    err.pub.emit_message = j_emit;
    err.pub.output_message = j_output;
    arena.bind();
    if (setjmp(err.jump)) {
        if (why)
            *why = err.msg;
        jpeg_destroy_compress(&e);
        Arena::unbind();
        return false;
    }
    enc_start(e, dst, out, p.w, p.h, kWideQuality);
    while (e.next_scanline < e.image_height) {
        JSAMPROW r[1] = {p.px.data() + (size_t)e.next_scanline * p.w * 3};
        jpeg_write_scanlines(&e, r, 1);
    }
    jpeg_finish_compress(&e);
    jpeg_destroy_compress(&e);
    Arena::unbind();
    return true;
}

}

struct ArtService::WidePart {
    WidePx px;
    BandKeep keep;
};

CoverCode encode_cover(int fd, int w, int h, int quality, Arena& arena, std::vector<uint8_t>& out,
                       const std::atomic<bool>* stop, std::string* why)
{
    out.clear();
    struct stat st;
    Stream s{fd, 0, fstat(fd, &st) == 0 ? (uint64_t)st.st_size : 0, 0};
    uint8_t head[8];
    size_t n = s.read(head, sizeof head);
    s.pos = 0;
    ArtKind k = art_kind_of(head, n);
    if (k != ArtKind::Jpeg && k != ArtKind::Png) {
        if (why)
            *why = "not a JPEG or PNG";
        return CoverCode::NotPicture;
    }
    Cover c;
    c.w = w;
    c.h = h;
    c.quality = quality;
    int side = 0;
    arena.bind();
    Try t = k == ArtKind::Jpeg ? jpeg_get(s, 0, arena, out, side, stop, why, &c)
                               : png_get(s, 0, arena, out, side, stop, why, &c);
    Arena::unbind();
    arena.reset();
    if (t == Try::Ok)
        return CoverCode::Ok;
    out.clear();
    if (c.code == CoverCode::Ok)
        c.code = t == Try::Stop ? CoverCode::Stopped : t == Try::Memory ? CoverCode::Memory : CoverCode::Bad;
    return c.code;
}

ArtStatus decode_rows(int fd, uint64_t off, uint64_t len, ArtKind kind, int w, int h, Arena& arena,
                      const PixSink& sink, const std::atomic<bool>* stop, std::string* why, int adam7)
{
    if (kind == ArtKind::Ogg) {
        struct stat st {};
        std::vector<uint8_t> img;
        int err = 0;
        bool halted = false;
        if (fstat(fd, &st) != 0 || !ogg_picture(fd, (uint64_t)st.st_size, img, &err, stop, &halted)) {
            if (halted) {
                if (why)
                    *why = "stopped";
                return ArtStatus::Stopped;
            }
            err = io_errno(err) ? err : 0;
            if (why)
                *why = err ? strerror(err) : "no ogg picture";
            return err ? ArtStatus::Io : ArtStatus::Failed;
        }
        ArtStatus r = decode_rows_mem(img.data(), img.size(), w, h, arena, sink, stop, why, adam7);
        arena.want_more(img.size());
        return r;
    }
    Stream s{fd, off, len, 0};
    s.stop = stop;
    return sink_rows(s, kind, w, h, adam7, arena, sink, stop, why);
}

ArtStatus decode_rows_mem(const uint8_t* p, size_t n, int w, int h, Arena& arena, const PixSink& sink,
                          const std::atomic<bool>* stop, std::string* why, int adam7)
{
    Stream s{-1, 0, n, 0, p};
    return sink_rows(s, ArtKind::None, w, h, adam7, arena, sink, stop, why);
}

template <class L>
ArtStatus decode_backdrop(const uint8_t* p, size_t n, int w, int h, Arena& arena, ImageT<X888, L>& out,
                          std::string* why)
{
    Stream s{-1, 0, n, 0, p};
    arena.bind();
    ArtStatus st = jpeg_full(s, w, h, out, why);
    Arena::unbind();
    arena.reset();
    if (st != ArtStatus::Ok)
        out = ImageT<X888, L>{};
    return st;
}

template ArtStatus decode_backdrop(const uint8_t*, size_t, int, int, Arena&, ImageT<X888, Rows>&, std::string*);

static void rgb_row(const unsigned char* rgb, std::vector<uint32_t>& px)
{
    for (uint32_t& v : px) {
        v = (uint32_t)rgb[0] << 16 | (uint32_t)rgb[1] << 8 | rgb[2];
        rgb += 3;
    }
}

constexpr double kSideGrey = 119;
constexpr double kSideReach = 0.6;
constexpr double kTextFall = 0.3;

namespace {

double side_ease(double t)
{
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

double side_grey(double l) { return 255 * (l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055); }

float side_luma(uint32_t rgb)
{
    static const std::array<float, 256> lin = [] {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; i++)
            t[(size_t)i] = (float)srgb_lin(i);
        return t;
    }();
    return 0.2126729f * lin[rgb >> 16 & 255] + 0.7151522f * lin[rgb >> 8 & 255] + 0.0721750f * lin[rgb & 255];
}

}

SideShade::SideShade(const SideSlots& s, int w, int h, uint32_t g)
    : gen(g), x0(w), text(s.text.intersect(Rect{0, 0, w, h}))
{
    const double r = s.d * 0.5 + s.stroke, to = s.x[3] - r, reach = kSideReach * w;
    const double top = s.y[s.side ? 0 : 3] - r, low = s.y[3] + r;
    for (int i = s.side ? 0 : 3; i < 4; i++) {
        const int e = s.d / 2;
        Rect b = Rect{s.x[i] - e, s.y[i] - e, s.x[i] + e, s.y[i] + e}.intersect(Rect{0, 0, w, h});
        if (!b.empty())
            box.push_back(b);
    }
    kx.resize((size_t)w);
    ky.resize((size_t)h);
    ty.resize((size_t)h);
    for (int x = w - 1; x >= 0; x--) {
        kx[(size_t)x] = (uint16_t)std::lround(side_ease((x - to + reach) / reach) * 256);
        if (kx[(size_t)x])
            x0 = x;
    }
    for (int y = 0; y < h; y++) {
        ky[(size_t)y] = (uint16_t)std::lround(
            (y < top ? side_ease(y / top) : y > low && h - low > 0.25 * h ? side_ease((h - y) / (h - low)) : 1) * 256);
        if (!text.empty())
            ty[(size_t)y] = (uint16_t)std::lround((y < text.y0   ? side_ease((double)y / text.y0)
                                                   : y > text.y1 ? side_ease(1 - (y - text.y1) / (kTextFall * h))
                                                                 : 1) *
                                                  256);
    }
}

class SideMeter {
public:
    SideMeter(std::shared_ptr<const SideShade> s, const int* shade, uint32_t bg)
        : s_(std::move(s)), shade_(shade), bg_(bg)
    {
    }

    uint32_t gen() const { return s_ ? s_->gen : 0; }

    template <class Px> void row(int y, const Px& px)
    {
        if (!s_ || !shade_)
            return;
        if (!y)
            start();
        if (const Rect& r = s_->text; y >= r.y0 && y < r.y1 && !(y & 1))
            for (int x = r.x0; x < r.x1; x += 2)
                text_.push_back(side_luma(blend_px(px(x), bg_, shade_[y])));
        for (size_t i = 0; i < s_->box.size(); i++) {
            const Rect& r = s_->box[i];
            if (y < r.y0 || y >= r.y1)
                continue;
            for (int x = r.x0; x < r.x1; x++)
                lum_[i].push_back(side_luma(blend_px(px(x), bg_, shade_[y])));
        }
    }

    static void put(void* p, int y, const JSAMPLE* rgb)
    {
        ((SideMeter*)p)->row(y, [rgb](int x) {
            return (uint32_t)rgb[x * 3] << 16 | (uint32_t)rgb[x * 3 + 1] << 8 | rgb[x * 3 + 2];
        });
    }

    void finish()
    {
        double most = 0;
        for (std::vector<float>& l : lum_)
            most = std::max(most, need(l));
        k_ = (int)std::lround(most * 256);
        t_ = (int)std::lround(need(text_) * 256);
    }

    template <class F, class L> void darken(ImageT<F, L>& f) const
    {
        if ((!k_ && !t_) || (size_t)f.w != s_->kx.size() || (size_t)f.h != s_->ky.size() ||
            f.mem.size() != (size_t)f.w * f.h)
            return;
        for (int y = 0; y < f.h; y++) {
            const int ky = k_ * s_->ky[(size_t)y], ty = t_ * s_->ty[(size_t)y] * 256;
            for (int x = ty ? 0 : s_->x0; (ky || ty) && x < f.w; x++)
                if (int m = (std::max(ky * s_->kx[(size_t)x], ty) + (1 << 15)) >> 16) {
                    typename F::T& p = f.mem[f.index(x, y)];
                    p = shade_px<F>(F::unpack(p), bg_, m, x, y);
                }
        }
    }

private:
    void start()
    {
        for (std::vector<float>& l : lum_)
            l.clear();
        text_.clear();
    }

    double need(std::vector<float>& l) const
    {
        if (l.empty())
            return 0;
        auto at = l.begin() + (std::ptrdiff_t)(l.size() * 9 / 10);
        std::nth_element(l.begin(), at, l.end());
        const double v = side_grey(*at);
        return v > kSideGrey ? std::min((v - kSideGrey) / (v - side_grey(side_luma(bg_))), 1.0) : 0;
    }

    std::shared_ptr<const SideShade> s_;
    const int* shade_;
    uint32_t bg_;
    int k_ = 0, t_ = 0;
    std::vector<float> text_;
    std::array<std::vector<float>, 4> lum_;
};

std::shared_ptr<const SideShade> ArtService::side_now()
{
    std::lock_guard<std::mutex> l(mu_);
    return side_;
}

void ArtService::bd_start(Backdrop* img, Image* rows)
{
    const size_t n = (size_t)bd_w_ * bd_h_;
    auto size = [&](auto& i) {
        i.w = bd_w_;
        i.h = bd_h_;
        i.mem.assign(n, 0);
    };
    if (!rows) {
        size(*img);
        return;
    }
    size(*rows);
    if (row_fold_ && row_folded_)
        size(*row_folded_);
}

void ArtService::bd_row(Backdrop* img, Image* rows, int y, const uint32_t* px)
{
    const int w = bd_w_;
    if (!rows) {
        for (int x = 0; x < w; x++)
            img->mem[img->index(x, y)] = px[x];
        return;
    }
    if (row_meter_)
        row_meter_->row(y, [px](int x) { return px[x]; });
    const int a = row_shade_[y];
    for (int x = 0; x < w; x++)
        rows->mem[rows->index(x, y)] = shade_px<LiveF>(px[x], row_bg_, a, x, y);
    if (row_fold_ && row_folded_)
        for (int x = 0; x < w; x++)
            row_folded_->mem[row_folded_->index(x, y)] = shade_px<LiveF>(px[x], row_bg_, row_fold_[y], x, y);
}

ArtStatus ArtService::decode_bd(const std::vector<uint8_t>& b, Backdrop* img, Image* rows, std::string* why)
{
    if (!rows)
        return decode_backdrop(b.data(), b.size(), bd_w_, bd_h_, arena_, *img, why);
    if (!row_shade_)
        return ArtStatus::Failed;
    Stream s{-1, 0, b.size(), 0, b.data()};
    int w = bd_w_;
    bd_start(img, rows);
    Image* folded = row_fold_ ? row_folded_ : nullptr;
    arena_.bind();
    JRows r = jpeg_rows(
        s, w, bd_h_,
        [&](int y, const uint32_t* px) {
            bd_row(img, rows, y, px);
            return true;
        },
        why);
    Arena::unbind();
    arena_.reset();
    if (r == JRows::Ok)
        return ArtStatus::Ok;
    if (r == JRows::Misfit && why)
        *why = "not a baseline " + std::to_string(w) + "x" + std::to_string(bd_h_) + " image";
    *rows = Image{};
    if (folded)
        *folded = Image{};
    return r == JRows::Capped ? ArtStatus::Capped : ArtStatus::Failed;
}

uint64_t art_id(const std::string& path, uint32_t off) { return hash64(path + "|" + std::to_string(off)); }

uint64_t store_art_id(const std::string& path, int64_t mtime, int64_t size)
{
    return hash64(path + "|" + std::to_string(mtime) + "|" + std::to_string(size));
}

namespace {

std::string thumb_name(const std::string& root, int px, uint64_t id, const char* ext)
{
    char name[64];
    snprintf(name, sizeof name, "/%d/%02x/%016llx.%s", px, (unsigned)(id & 0xFF), (unsigned long long)id, ext);
    return root + name;
}

bool unlink_thumb(const std::string& root, int px, uint64_t id)
{
    bool gone = unlink(thumb_name(root, px, id, "raw").c_str()) == 0;
    return unlink(thumb_name(root, px, id, "565").c_str()) == 0 || gone;
}

[[maybe_unused]] bool absent(const std::string& path) { return access(path.c_str(), F_OK) != 0 && errno == ENOENT; }

std::string thumb_held(const std::string& root, int px, uint64_t id)
{
    std::string path = thumb_path(root, px, id);
    return kPix16 && absent(path) ? thumb_name(root, px, id, "raw") : path;
}

template <class Fill>
std::vector<uint8_t> thumb_file_of(const char* magic, const ArtSource& s, int px, size_t len, Fill fill)
{
    std::vector<uint8_t> b(kThumbHead + len);
    memcpy(b.data(), magic, 8);
    put32(b.data() + 8, (uint32_t)px);
    put32(b.data() + 12, (uint32_t)len);
    put64(b.data() + 16, s.mtime);
    put64(b.data() + 24, s.size);
    fill(b.data() + kThumbHead);
    put32(b.data() + 32, crc32(b.data() + kThumbHead, len));
    put32(b.data() + 36, (uint32_t)s.off);
    return b;
}

bool thumb_whole(const std::vector<uint8_t>& b, const char* magic, const ArtSource& s, int px, size_t bytes)
{
    if (b.size() < kThumbHead || memcmp(b.data(), magic, 8) != 0)
        return false;
    uint32_t p, len, crc, off;
    int64_t mt, sz;
    memcpy(&p, b.data() + 8, 4);
    memcpy(&len, b.data() + 12, 4);
    memcpy(&mt, b.data() + 16, 8);
    memcpy(&sz, b.data() + 24, 8);
    memcpy(&crc, b.data() + 32, 4);
    memcpy(&off, b.data() + 36, 4);
    return (int)p == px && len == bytes && b.size() == kThumbHead + len && mt == s.mtime && sz == s.size &&
           off == s.off && crc32(b.data() + kThumbHead, len) == crc;
}

std::vector<uint8_t> thumb_encode16(const ArtSource& s, const Image& img)
{
    size_t len = img.mem.size() * sizeof(Pix);
    return thumb_file_of(kArtThumb565Magic, s, img.w, len, [&](uint8_t* o) { memcpy(o, img.mem.data(), len); });
}

[[maybe_unused]] bool thumb_decode16(const std::vector<uint8_t>& b, const ArtSource& s, int px, Image& out)
{
    if (!thumb_whole(b, kArtThumb565Magic, s, px, thumb_bytes(px)))
        return false;
    out.w = out.h = px;
    out.mem.reserve(thumb_pixels(px));
    out.mem.resize((size_t)px * px);
    memcpy(out.mem.data(), b.data() + kThumbHead, thumb_bytes(px));
    return true;
}

}

std::string thumb_path(const std::string& root, int px, uint64_t id)
{
    return thumb_name(root, px, id, kPix16 ? "565" : "raw");
}

std::vector<uint8_t> thumb_encode(const ArtSource& s, int px, const std::vector<uint32_t>& mem)
{
    if constexpr (kPix16) {
        Image img;
        thumb_image(mem.data(), px, img);
        return thumb_encode16(s, img);
    }
    size_t len = mem.size() * 4;
    return thumb_file_of(kArtThumbMagic, s, px, len, [&](uint8_t* o) { memcpy(o, mem.data(), len); });
}

template <class F, class L> void thumb_image(const void* rot, int px, ImageT<F, L>& out)
{
    const uint8_t* src = (const uint8_t*)rot;
    out.w = out.h = px;
    out.mem.reserve(thumb_pixels(px));
    out.mem.resize((size_t)px * px);
    for (int k = 0; k < px; k++) {
        const uint8_t* line = src + (size_t)k * px * 4;
        int x = px - 1 - k;
        for (int y = 0; y < px; y++) {
            uint32_t c;
            memcpy(&c, line + (size_t)y * 4, 4);
            out.mem[out.index(x, y)] = F::pack(c);
        }
    }
}

template <class F, class L>
bool thumb_decode(const std::vector<uint8_t>& b, const ArtSource& s, int px, ImageT<F, L>& out)
{
    if (!thumb_whole(b, kArtThumbMagic, s, px, (size_t)px * px * 4))
        return false;
    thumb_image(b.data() + kThumbHead, px, out);
    return true;
}

namespace {

bool thumb_kept(const std::string& root, int px, const ArtSource& s, bool raw = !kPix16)
{
    uint8_t b[kThumbHead] = {};
    size_t bytes = raw ? (size_t)px * px * 4 : thumb_bytes(px);
    int fd = ::open(thumb_name(root, px, s.id, raw ? "raw" : "565").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && st.st_size == (off_t)(kThumbHead + bytes) &&
              ::pread(fd, b, sizeof b, 0) == (ssize_t)sizeof b;
    ::close(fd);
    uint32_t off;
    int64_t mt, sz;
    memcpy(&mt, b + 16, 8);
    memcpy(&sz, b + 24, 8);
    memcpy(&off, b + 36, 4);
    return ok && memcmp(b, raw ? kArtThumbMagic : kArtThumb565Magic, 8) == 0 && mt == s.mtime && sz == s.size &&
           off == s.off;
}

}

template void thumb_image(const void*, int, ImageT<X888, Rows>&);
template void thumb_image(const void*, int, ImageT<R565, Rows>&);
template bool thumb_decode(const std::vector<uint8_t>&, const ArtSource&, int, ImageT<X888, Rows>&);
template bool thumb_decode(const std::vector<uint8_t>&, const ArtSource&, int, ImageT<R565, Rows>&);

bool thumb_read(const std::string& root, int px, const ArtSource& s, Image& out, bool* old)
{
    std::vector<uint8_t> b;
    if constexpr (kPix16) {
        std::string path = thumb_path(root, px, s.id);
        if (read_file(path, b, kThumbHead + thumb_bytes(px)))
            return thumb_decode16(b, s, px, out);
        if (!absent(path))
            return false;
    }
    bool ok = read_file(thumb_name(root, px, s.id, "raw"), b, kThumbHead + (size_t)px * px * 4) &&
              thumb_decode(b, s, px, out);
    if (old)
        *old = kPix16 && ok;
    return ok;
}

namespace {

bool thumb_rgb(const std::string& root, int px, const ArtSource& s, std::vector<uint8_t> b, ImageT<X888, Rows>& out)
{
    if constexpr (kPix16) {
        Image kept;
        if (b.empty() ? !thumb_read(root, px, s, kept) : !thumb_decode16(b, s, px, kept))
            return false;
        out.w = out.h = px;
        out.mem.resize(kept.mem.size());
        std::transform(kept.mem.begin(), kept.mem.end(), out.mem.begin(), [](Pix p) { return LiveF::unpack(p); });
        return true;
    }
    return (!b.empty() || read_file(thumb_path(root, px, s.id), b, kThumbHead + (size_t)px * px * 4)) &&
           thumb_decode(b, s, px, out);
}

}

ArtService::~ArtService() { stop(); }

bool ArtService::start(const std::string& cache_root, const std::string& data_dir, Persist* persist)
{
    root_ = cache_root;
    data_ = data_dir;
    persist_ = persist;
    if (artists_)
        store_.open(root_, bd_w_, bd_h_, chunk_, max_bytes_);
    if (artists_ && *board::kUserArea) {
        area_art_ = std::make_unique<ArtistStore>();
        area_art_->open(area_dir_ + "/art", bd_w_, bd_h_, chunk_, max_bytes_);
    }
    efd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd_ < 0 || !arena_.init(kArtArena)) {
        fprintf(stderr, "funeos: art service not started, no %s: %s\n", efd_ < 0 ? "event fd" : "memory",
                strerror(errno));
        return false;
    }
    arena_span_ = {arena_.base(), arena_.mapped()};
    arena_.set_room([this] {
        long over = 0;
        size_t left = gate_left(room_first_, &over);
        mem::g_cover_kb = std::max(mem::g_cover_kb.load(), (int)std::min(over, (long)(kArtArena >> 10)));
        return left;
    });
    arena_.set_made([this](size_t n) { pledge_ -= std::min(pledge_, n); });
    th_ = std::thread([this] { run(); });
    pthread_setname_np(th_.native_handle(), "fd-art");
    return true;
}

bool ArtService::cpu_clock(clockid_t& id)
{
    return th_.joinable() && pthread_getcpuclockid(th_.native_handle(), &id) == 0;
}

bool ArtService::start_sync(const std::string& cache_root, const std::string& data_dir)
{
    root_ = cache_root;
    data_ = data_dir;
    efd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd_ < 0 || !arena_.init(kArtArena))
        return false;
    sync_ = true;
    recover();
    if (artists_) {
        store_.open(root_, bd_w_, bd_h_, chunk_, max_bytes_);
        store_.reset();
        publish_keys();
    }
    return true;
}

void ArtService::stop()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
        holding_ = true;
        enter_hold_ = false;
        for (std::atomic<bool>& d : decode_stop_)
            d = true;
        wide_drop_locked();
    }
    cv_.notify_all();
    if (th_.joinable())
        th_.join();
    if (sync_)
        flush_same();
    if (flush_ && persist_) {
        if (artists_)
            store_.take_changes(batch_);
        if (batch_at_ || batch_.any() || batch_left_->failed.load())
            batch_flush();
    }
    if (efd_ >= 0) {
        ::close(efd_);
        efd_ = -1;
    }
}

bool ArtService::queue(const ArtSource& s, int px, const ArtSource* alt, bool first, bool pane)
{
    for (ArtResult& r : done_)
        if (!r.stopped && r.id == s.id && r.px == px) {
            if (r.preload)
                wake();
            if (r.ahead) {
                r.ahead = false;
                if (ahead_run_ && run_id_ == s.id && run_px_ == px)
                    run_first_ = run_first_ || first;
            }
            return false;
        }
    if (sync_)
        return true;
    if (ahead_run_ && !run_posted_ && !held_ && run_id_ == s.id && run_px_ == px) {
        run_promoted_ = true;
        run_first_ = run_first_ || first;
        ahead_stop_ = false;
        return false;
    }
    visible_locked();
    if (first_on_ && first_.src.id == s.id && first_.px == px)
        return false;
    if (fly_px_ == px && fly_id_ == s.id && !fly_pre_) {
        fly_list_ = fly_list_ && pane;
        fly_stop_ = work_stop_ = false;
        work_first_ = work_first_ || first;
        work_drop_ = false;
        return false;
    }
    auto same = [&](const Job& j) { return j.src.id == s.id && j.px == px; };
    auto w = std::find_if(parked_.begin(), parked_.end(), [&](const Parked& p) { return !p.fill && same(p.job); });
    if (w != parked_.end()) {
        w->first = w->first || first;
        w->job.pane = w->job.pane || pane;
        w->job.list = w->job.list && pane;
        return false;
    }
    auto it = std::find_if(jobs_.begin(), jobs_.end(), same);
    if (it != jobs_.end()) {
        it->pane = it->pane || pane;
        it->list = it->list && pane;
        if (first) {
            promote_locked(s.id, px);
        } else if (it + 1 != jobs_.end()) {
            Job j = std::move(*it);
            jobs_.erase(it);
            jobs_.push_back(std::move(j));
        }
        return false;
    }
    for (auto p = preloads_.begin(); p != preloads_.end(); ++p)
        if (p->src.id == s.id && p->px == px) {
            preloads_.erase(p);
            if (preloads_.empty())
                wake();
            break;
        }
    Job job{s, px, alt ? *alt : ArtSource()};
    auto a = std::find_if(ahead_.begin(), ahead_.end(), same);
    if (a != ahead_.end()) {
        job = std::move(*a);
        ahead_.erase(a);
    }
    job.pane = job.list = pane;
    if (first) {
        if (first_on_)
            jobs_.insert(jobs_.begin(), std::move(first_));
        first_ = std::move(job);
        first_on_ = true;
        soft_id_ = soft_id_ == first_.src.id ? soft_id_ : 0;
    } else {
        jobs_.push_back(std::move(job));
    }
    return true;
}

void ArtService::request(const ArtSource& s, int px, const ArtSource* alt, bool first)
{
    bool go;
    {
        std::lock_guard<std::mutex> l(mu_);
        go = queue(s, px, alt, first, false);
    }
    if (go && sync_ && sync_hold_)
        sync_park({s, px, alt ? *alt : ArtSource()});
    else if (go && sync_)
        work({s, px, alt ? *alt : ArtSource()});
    else if (go)
        cv_.notify_one();
}

void ArtService::sync_park(const Job& j)
{
    for (const Job& h : sync_held_)
        if (h.src.id == j.src.id && h.px == j.px)
            return;
    sync_held_.push_back(j);
}

void ArtService::request(const std::pair<const ArtSource*, int>* asks, size_t n)
{
    if (sync_) {
        for (const auto* a = asks; a != asks + n; a++) {
            bool go;
            {
                std::lock_guard<std::mutex> l(mu_);
                go = queue(*a->first, a->second, nullptr, false, true);
            }
            Job j{*a->first, a->second, ArtSource()};
            j.pane = j.list = true;
            if (go && sync_hold_)
                sync_park(j);
            else if (go)
                work(j);
        }
        return;
    }
    bool go = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        for (const auto* a = asks; a != asks + n; a++)
            go = queue(*a->first, a->second, nullptr, false, true) || go;
    }
    if (go)
        cv_.notify_one();
}

void ArtService::reserve_jobs(size_t n)
{
    std::lock_guard<std::mutex> l(mu_);
    jobs_.reserve(n);
    park_max_ = n + kParkFills;
    parked_.reserve(park_max_ + 1);
}

bool ArtService::cancel(uint64_t id, int px)
{
    std::lock_guard<std::mutex> l(mu_);
    for (auto it = jobs_.begin(); it != jobs_.end(); ++it)
        if (it->src.id == id && it->px == px) {
            jobs_.erase(it);
            if (!busy_)
                visible_idle_ = !visible_queued_locked();
            return true;
        }
    for (auto it = parked_.begin(); it != parked_.end(); ++it)
        if (!it->fill && it->job.src.id == id && it->job.px == px) {
            parked_.erase(it);
            return true;
        }
    if (fly_px_ == px && fly_id_ == id && fly_list_)
        fly_stop_ = true;
    return false;
}

bool ArtService::visible_queued_locked() const
{
    bool reads = *board::kUserArea && held_ ? std::any_of(reads_.begin(), reads_.end(), area_read<Read>)
                                            : !reads_.empty();
    return !jobs_.empty() || first_on_ || !thumb_writes_.empty() || reads || bd_pending_ || cover_pending_ ||
           ground_pending_ || lay_pending_ || fold_pending_ || decode_any() || !lrcs_.empty() ||
           !gets_.empty() || !upds_.empty() || !pushes_.empty() || !boots_.empty();
}

void ArtService::settled_wake(bool edge)
{
    bool rose;
    {
        std::lock_guard<std::mutex> l(mu_);
        bool now = !visible_queued_locked();
        rose = now && !visible_idle_.load();
        visible_idle_ = now;
    }
    if (!edge || rose)
        wake();
}

void ArtService::stop_ahead_locked()
{
    if (!ahead_run_ || run_promoted_ || ahead_stop_)
        return;
    stop_at_ = mono_ns();
    ahead_stop_ = true;
}

void ArtService::drop_ahead_locked()
{
    if (!ahead_off_ && !ahead_.empty()) {
        for (const Job& j : ahead_) {
            ArtResult r;
            r.id = j.src.id;
            r.px = j.px;
            r.ahead = r.stopped = true;
            done_.push_back(std::move(r));
        }
        wake();
    }
    ahead_.clear();
    stop_ahead_locked();
}

void ArtService::visible_locked()
{
    if (!run_dark_)
        stop_ahead_locked();
    wide_drop_locked();
    visible_idle_ = false;
}

void ArtService::wide_drop_locked()
{
    wide_stop_ = wide_dropped_ = true;
    wide_left_.part.reset();
    for (WideGet& w : wide_) {
        w.stops += w.part != nullptr;
        w.part.reset();
    }
}

bool ArtService::queued_locked(uint64_t id, int px) const
{
    auto same = [&](const Job& j) { return j.src.id == id && j.px == px; };
    if ((ahead_run_ && run_id_ == id && run_px_ == px) || (first_on_ && same(first_)))
        return true;
    for (const ArtResult& r : done_)
        if (!r.stopped && r.id == id && r.px == px)
            return true;
    return std::any_of(jobs_.begin(), jobs_.end(), same) || std::any_of(ahead_.begin(), ahead_.end(), same) ||
           std::any_of(parked_.begin(), parked_.end(), [&](const Parked& p) { return !p.fill && same(p.job); });
}

bool ArtService::in_ahead_set(const Job& j) const
{
    return std::find(ahead_set_.begin(), ahead_set_.end(), std::make_pair(j.src.id, j.px)) != ahead_set_.end();
}

void ArtService::ahead(const std::vector<AheadJob>& set)
{
    auto job = [](const AheadJob& a) {
        Job j{a.src, a.px, a.alt};
        j.dark = a.dark;
        return j;
    };
    if (sync_) {
        for (const AheadJob& a : set)
            work(job(a), false, false, true);
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        ahead_set_.clear();
        for (const AheadJob& a : set)
            ahead_set_.push_back({a.src.id, a.px});
        ahead_.erase(std::remove_if(ahead_.begin(), ahead_.end(), [&](const Job& j) { return !in_ahead_set(j); }),
                     ahead_.end());
        for (const AheadJob& a : set)
            if (!queued_locked(a.src.id, a.px))
                ahead_.push_back(job(a));
    }
    cv_.notify_one();
}

void ArtService::hold_decodes(bool on)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        decode_hold_ = on;
        if (on)
            wide_drop_locked();
        parked_at_ = on ? parked_at_ : 0;
    }
    cv_.notify_all();
}

void ArtService::hold_sync(bool on)
{
    sync_hold_ = sync_ && on;
    if (on || !sync_)
        return;
    std::deque<Job> held;
    held.swap(sync_held_);
    for (const Job& j : held)
        work(j);
    uint64_t key = sync_bd_;
    sync_bd_ = 0;
    if (key)
        decode_backdrop_job(key, sync_bd_crc_);
    if (sync_lay_.dst) {
        LayAsk a = std::move(sync_lay_);
        sync_lay_ = LayAsk{};
        lay_job(a);
    }
}

void ArtService::ahead_suspend(bool on)
{
    std::lock_guard<std::mutex> l(mu_);
    ahead_off_ = on;
    if (!on)
        return;
    ahead_.clear();
    ahead_set_.clear();
    done_.erase(std::remove_if(done_.begin(), done_.end(), [](const ArtResult& r) { return r.ahead; }), done_.end());
    stop_ahead_locked();
}

void ArtService::dark_end()
{
    std::lock_guard<std::mutex> l(mu_);
    run_dark_ = false;
    for (Job& j : ahead_)
        j.dark = false;
}

void ArtService::promote(uint64_t id, int px)
{
    if (sync_)
        return;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!promote_locked(id, px))
            return;
    }
    cv_.notify_one();
}

bool ArtService::promote_locked(uint64_t id, int px)
{
    if (first_on_ && first_.src.id == id && first_.px == px)
        return false;
    work_first_ = work_first_ || (work_px_ == px && work_id_ == id);
    for (Parked& p : parked_)
        if (!p.fill && p.job.src.id == id && p.job.px == px)
            p.first = true;
    auto it = std::find_if(jobs_.begin(), jobs_.end(), [&](const Job& j) { return j.src.id == id && j.px == px; });
    if (it == jobs_.end())
        return false;
    Job j = std::move(*it);
    jobs_.erase(it);
    if (first_on_)
        jobs_.insert(jobs_.begin(), std::move(first_));
    first_ = std::move(j);
    first_on_ = true;
    return true;
}

void ArtService::drop(uint64_t id, int px)
{
    std::lock_guard<std::mutex> l(mu_);
    work_drop_ = work_drop_ || (work_px_ == px && work_id_ == id);
    work_stop_ = work_stop_ || work_drop_;
    if (first_on_ && first_.src.id == id && first_.px == px) {
        first_on_ = false;
    } else {
        auto same = [&](const Job& j) { return j.src.id == id && j.px == px; };
        jobs_.erase(std::remove_if(jobs_.begin(), jobs_.end(), same), jobs_.end());
        auto waits = [&](const Parked& p) { return !p.fill && same(p.job); };
        parked_.erase(std::remove_if(parked_.begin(), parked_.end(), waits), parked_.end());
    }
    if (!busy_)
        visible_idle_ = !visible_queued_locked();
}

std::string ArtService::sizes()
{
    std::lock_guard<std::mutex> l(mu_);
    char b[160];
    snprintf(b, sizeof b, "art jobs %zu fills %zu kept %zu preloads %zu done %zu, backdrops decoded %u", jobs_.size(),
             fills_.size(), kept_.size(), preloads_.size(), done_.size(), bd_decoded_.load());
    return b;
}

void ArtService::clear_requests()
{
    std::lock_guard<std::mutex> l(mu_);
    jobs_.clear();
    parked_.erase(std::remove_if(parked_.begin(), parked_.end(), [](const Parked& p) { return !p.fill; }),
                  parked_.end());
    work_drop_ = work_px_ >= 0;
    first_on_ = false;
    thumb_writes_.erase(std::remove_if(thumb_writes_.begin(), thumb_writes_.end(),
                                       [](const ThumbWrite& w) { return !w.src.kept; }),
                        thumb_writes_.end());
    drop_ahead_locked();
    if (!busy_)
        visible_idle_ = !visible_queued_locked();
    preloads_.clear();
    pre_back_ = kNoPos;
    done_.erase(std::remove_if(done_.begin(), done_.end(), [](const ArtResult& r) { return r.preload; }), done_.end());
}

bool ArtService::preload(const ArtSource& s, int px, uint64_t key, uint32_t gen, uint32_t pos)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (sync_ || !preload_ok_ || held_ || (fly_px_ == px && fly_id_ == s.id))
            return false;
        auto same = [&](const Job& j) { return j.src.id == s.id && j.px == px; };
        if ((first_on_ && same(first_)) || std::any_of(jobs_.begin(), jobs_.end(), same) ||
            std::any_of(preloads_.begin(), preloads_.end(), same))
            return false;
        for (const ArtResult& r : done_)
            if (r.id == s.id && r.px == px)
                return false;
        Job j{s, px, ArtSource()};
        j.key = key;
        j.gen = gen;
        j.pos = pos;
        j.pre = true;
        preloads_.push_back(std::move(j));
    }
    cv_.notify_one();
    return true;
}

uint32_t ArtService::set_preload(bool on, int gap_ms, bool fill)
{
    uint32_t back;
    {
        std::lock_guard<std::mutex> l(mu_);
        back = std::exchange(pre_back_, kNoPos);
        pre_gap_ns_ = (int64_t)gap_ms * 1000000;
        preload_ok_ = on;
        pre_fill_ = on && fill;
        while (pre_fill_ && !pre_missed_.empty() && fills_.size() < kFillMax) {
            fills_.push_back(std::move(pre_missed_.front()));
            pre_missed_.pop_front();
        }
        if (!on) {
            for (const Job& j : preloads_)
                back = std::min(back, j.pos);
            preloads_.clear();
            if (!done_.empty())
                wake();
            return back;
        }
    }
    cv_.notify_all();
    return back;
}

void ArtService::set_writable(bool on)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        mount_++;
        if (on == writable_)
            return;
        writable_ = on;
        if (!on) {
            std::deque<ThumbWrite> own;
            for (ThumbWrite& w : thumb_writes_)
                if (area_file(w.src.path))
                    own.push_back(std::move(w));
                else if (!w.src.kept)
                    kept_.push_back(std::move(w.job));
            thumb_writes_.swap(own);
            while (kept_.size() > kFillMax)
                kept_.pop_front();
            return;
        }
        parked_at_ = 0;
        if (kept_.empty() && parked_.empty())
            return;
        fills_.insert(fills_.end(), std::make_move_iterator(kept_.begin()), std::make_move_iterator(kept_.end()));
        kept_.clear();
    }
    cv_.notify_all();
}

void ArtService::set_screen(bool on)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (on == screen_)
            return;
        screen_ = on;
        parked_at_ = on ? 0 : parked_at_;
        if (!on || (fills_.empty() && parked_.empty()))
            return;
    }
    cv_.notify_all();
}

void ArtService::set_away(bool on)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        away_ = on;
    }
    cv_.notify_all();
}

void ArtService::set_card(const std::string& root)
{
    std::string r = root;
    while (r.size() > 1 && r.back() == '/')
        r.pop_back();
    set_card(r, r + "/" + kCardDir);
}

void ArtService::set_card(const std::string& root, const std::string& dir)
{
    std::lock_guard<std::mutex> l(mu_);
    card_root_ = root;
    while (card_root_.size() > 1 && card_root_.back() == '/')
        card_root_.pop_back();
    card_dir_ = dir;
    mount_++;
}

std::string ArtService::card_dir()
{
    std::lock_guard<std::mutex> l(mu_);
    return card_dir_;
}

void ArtService::reindex()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        reindex_ = artists_;
    }
    cv_.notify_all();
}

void ArtService::unsettle()
{
    std::lock_guard<std::mutex> l(mu_);
    unsettled_ = true;
}

void ArtService::hold(bool on, HoldKind kind, bool left, bool same)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        held_ = on;
        holding_ = on || quit_;
        if (on)
            boot_stop_ = true;
        if (on)
            for (std::atomic<bool>& d : decode_stop_)
                d = true;
        if (on)
            wide_drop_locked();
        if (!on) {
            if (left) {
                reindex_ = artists_;
                clear_ = artists_ && !same;
                store_old_ = store_old_ || !same;
                rerun_ = incomplete_logged_ = false;
                if (!same) {
                    prune_due_ = false;
                    prune_ = ArtistKeys{};
                    cover_news_.clear();
                    cover_reset_ = true;
                    wake();
                }
            } else if (rerun_) {
                reindex_ = artists_;
                rerun_ = false;
            }
            stat_due_ = upd_sweep_ = thumb_sweep_ = true;
        } else {
            gen_++;
            mount_++;
            for (const std::deque<Job>* q : {&preloads_, &pre_missed_, &fills_, &kept_})
                for (const Job& j : *q)
                    pre_back_ = std::min(pre_back_, j.pos);
            for (const Parked& p : parked_)
                pre_back_ = std::min(pre_back_, p.job.pos);
            pre_back_ = std::min(pre_back_, fill_pos_);
            kept_.clear();
            fills_.clear();
            parked_.erase(std::remove_if(parked_.begin(), parked_.end(), [](const Parked& p) { return p.fill; }),
                          parked_.end());
            pre_missed_.clear();
            thumb_writes_.clear();
            drop_ahead_locked();
            preloads_.clear();
            gone_ = kind == HoldKind::Gone;
            if (!th_.joinable() || sync_) {
                bool posted = settle();
                if (artists_) {
                    if (sync_ && !gone_) {
                        store_.flush_origins();
                        store_.flush_index();
                    }
                    store_.close();
                }
                if (gone_) {
                    cover_news_.clear();
                    cover_reset_ = true;
                    wake();
                }
                fetch_close(!gone_);
                active_push_ = 0;
                pushing_ = false;
                ack_ = gen_.load();
                if (posted)
                    wake();
            }
        }
    }
    cv_.notify_all();
}

bool ArtService::settle()
{
    bool posted = false;
    for (auto it = boots_.begin(); it != boots_.end();) {
        if (!it->card()) {
            ++it;
            continue;
        }
        BootDone d;
        d.kind = it->kind;
        d.busy = true;
        d.path = it->path;
        boot_done_.push_back(std::move(d));
        posted = true;
        it = boots_.erase(it);
    }
    if (!lrcs_.empty() || !gets_.empty() || !bt_gets_.empty() || !upds_.empty()) {
        for (const LrcJob& j : lrcs_)
            lrc_busy(j);
        lrcs_.clear();
        for (const GetJob& j : gets_)
            get_busy(j);
        gets_.clear();
        for (const GetJob& j : bt_gets_)
            get_busy(j);
        bt_gets_.clear();
        std::deque<UpdJob> drops;
        for (UpdJob& j : upds_) {
            if (j.kind == UpdJob::Drop || held_job(j)) {
                drops.push_back(std::move(j));
                continue;
            }
            backlog_ -= link_bytes(j);
            upd_busy(j);
        }
        upds_.swap(drops);
        posted = true;
    }
    for (bool pkg : {false, true})
        if ((pkg ? pkg_ : upd_).active && (pkg || !upd_in(upd_.from))) {
            UpdJob a;
            a.kind = UpdJob::Data;
            a.from = (pkg ? pkg_ : upd_).from;
            a.pkg = pkg;
            upd_busy(a);
            posted = true;
        }
    if (book_.active && !book_area_) {
        UpdJob a;
        a.kind = UpdJob::Data;
        a.book = true;
        upd_busy(a);
        posted = true;
    }
    if (!artists_)
        return posted;
    posted = posted || !pushes_.empty() || store_.pushing();
    std::deque<PushJob> keep;
    for (PushJob& j : pushes_) {
        if (j.kind == PushJob::Block || j.kind == PushJob::SvcClear)
            keep.push_back(std::move(j));
        else if (j.kind != PushJob::Data)
            push_busy(j);
    }
    pushes_.swap(keep);
    size_t left = 0;
    for (const UpdJob& j : upds_)
        left += link_bytes(j);
    backlog_ = left;
    if (store_.pushing() && active_push_) {
        PushJob a;
        a.kind = PushJob::Data;
        a.push = active_push_;
        push_busy(a);
    }
    return posted;
}

bool ArtService::take(ArtResult& r)
{
    std::lock_guard<std::mutex> l(mu_);
    if (done_.empty()) {
        uint64_t v;
        ssize_t n = read(efd_, &v, sizeof v);
        (void)n;
        return false;
    }
    r = std::move(done_.front());
    done_.pop_front();
    return true;
}

void ArtService::fetch(const std::string& path)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        visible_locked();
        reads_.push_back({path, false});
        reads_.back().at = mono_ns();
    }
    cv_.notify_one();
}

void ArtService::fetch_lyrics(const std::string& path, std::shared_ptr<const Snapshot> snap, uint32_t track)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        visible_locked();
        reads_.push_back({path, true, std::move(snap), track});
        reads_.back().at = mono_ns();
    }
    cv_.notify_one();
}

void ArtService::fetch_lyrics(const TrackView& v)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        visible_locked();
        reads_.push_back({v.path, true, nullptr, ~0u, std::make_shared<const TrackView>(v)});
        reads_.back().at = mono_ns();
    }
    cv_.notify_one();
}

void ArtService::lyrics(LrcJob j)
{
    lyric_jobs_++;
    if (sync_) {
        lrc_job(j);
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!held_ || area_lyrics(j)) {
            visible_locked();
            j.at = mono_ns();
            lrcs_.push_back(std::move(j));
            cv_.notify_one();
            return;
        }
        lrc_busy(j);
    }
    wake();
}

bool ArtService::take_lyrics(LrcDone& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (lrc_done_.empty())
        return false;
    out = std::move(lrc_done_.front());
    lrc_done_.pop_front();
    return true;
}

void ArtService::lrc_busy(const LrcJob& j)
{
    if (j.in) {
        j.in->took.held = true;
        j.in->took.done = true;
        lyric_done_++;
        return;
    }
    LrcDone d;
    d.kind = j.kind;
    d.id = j.id;
    d.code = LrcCode::Busy;
    d.fetch = j.fetch;
    if (!j.rel.empty())
        d.asked.push_back(hash64(j.rel));
    if (j.snap)
        for (uint32_t t : j.tracks)
            if (t < j.snap->tracks())
                d.asked.push_back(j.snap->track(t).id);
    lrc_done_.push_back(std::move(d));
    lyric_done_++;
}

void ArtService::update(UpdJob j)
{
    if (sync_) {
        upd_job(j);
        fly_set();
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!held_ || (held_job(j) && !quit_)) {
            visible_locked();
            backlog_ += link_bytes(j);
            upds_.push_back(std::move(j));
            cv_.notify_one();
            return;
        }
        if (j.kind == UpdJob::Drop) {
            upds_.push_back(std::move(j));
            return;
        }
        upd_busy(j);
    }
    wake();
}

bool ArtService::stage_due() const
{
    return kHeldJobs && (stage_copy() || std::any_of(upds_.begin(), upds_.end(), held_job));
}

bool ArtService::stage_step(std::unique_lock<std::mutex>& l)
{
    if constexpr (!kHeldJobs)
        return false;
    auto it = std::find_if(upds_.begin(), upds_.end(), held_job);
    bool copy = it == upds_.end();
    if (copy && !stage_copy())
        return false;
    if (copy && copy_.to == &book_) {
        AreaTask t = area_pick();
        if (t != AreaTask::None && t != AreaTask::Index && t != AreaTask::Ahead && t != AreaTask::Sweep &&
            t != AreaTask::Wide)
            return false;
    }
    UpdJob j;
    if (!copy) {
        j = std::move(*it);
        upds_.erase(it);
        backlog_ -= link_bytes(j);
    }
    l.unlock();
    if (copy) {
        copy_step();
    } else {
        upd_job(j);
        fly_set();
        link_done_++;
    }
    settled_wake();
    l.lock();
    return true;
}

bool ArtService::take_update(UpdDone& out, UpdFrom from)
{
    std::lock_guard<std::mutex> l(mu_);
    std::deque<UpdDone>& q = upd_done_[(size_t)from];
    if (q.empty())
        return false;
    out = std::move(q.front());
    q.pop_front();
    return true;
}

uint32_t ArtService::set_update_hold(bool on)
{
    upd_hold_ = on;
    if (!on)
        return upd_ack_.load();
    UpdJob j;
    j.kind = UpdJob::Hold;
    j.id = ++upd_mark_;
    uint32_t mark = j.id;
    update(std::move(j));
    return mark;
}

bool ArtService::pkg_flight(std::string& version, uint32_t& seq)
{
    std::lock_guard<std::mutex> l(mu_);
    version = fly_version_;
    seq = fly_seq_;
    return !version.empty();
}

void ArtService::fly_set()
{
    uint32_t seq = pkg_fly_ ? pkg_.pl.seq : 0;
    if (seq == fly_seq_ && (!pkg_fly_ || pkg_.pl.version == fly_version_))
        return;
    std::lock_guard<std::mutex> l(mu_);
    fly_version_ = pkg_fly_ ? pkg_.pl.version : "";
    fly_seq_ = seq;
}

void ArtService::upd_acked(uint32_t mark)
{
    uint32_t a = upd_ack_.load();
    while (a < mark && !upd_ack_.compare_exchange_weak(a, mark)) {
    }
}

void ArtService::upd_busy(const UpdJob& j)
{
    if (j.kind == UpdJob::Hold) {
        upd_acked(j.id);
        return;
    }
    Upd& u = upd_of(j);
    if (j.kind == UpdJob::Leave) {
        if (u.from == j.from)
            u.active = false;
        return;
    }
    if (j.kind == UpdJob::Data && (!u.active || u.from != j.from))
        return;
    UpdDone d;
    d.kind = j.kind;
    d.from = j.from;
    d.id = j.id;
    d.offset = j.kind == UpdJob::Data ? u.len : j.offset;
    d.code = UpdCode::Busy;
    d.pkg = j.pkg;
    d.book = j.book;
    d.area = j.area;
    if (j.kind == UpdJob::Data)
        u.active = false;
    upd_done_[(size_t)d.from].push_back(d);
}

bool ArtService::upd_taken(UpdFrom from) const
{
    int64_t now = mono_ns();
    for (const Upd* u : {&upd_, &pkg_, &book_})
        if (u->active && u->from != from && now - u->used < kUpdOwnNs)
            return true;
    return false;
}

void ArtService::parts_sweep(const std::string& dir, int64_t age)
{
    int64_t now = (int64_t)time(nullptr);
    DIR* d = opendir(dir.c_str());
    if (!d)
        return;
    while (dirent* e = readdir(d)) {
        std::string fn = e->d_name, p = dir + "/" + fn;
        struct stat st;
        bool ours = fn.size() > 5 &&
                    (fn.compare(fn.size() - 5, 5, ".part") == 0 || fn.compare(fn.size() - 4, 4, ".inf") == 0);
        if (ours && stat(p.c_str(), &st) == 0 && std::min<int64_t>((int64_t)st.st_mtime, now) < now - age)
            unlink(p.c_str());
    }
    closedir(d);
}

void ArtService::ck_sweep(const std::string& ck, int64_t age)
{
    int64_t now = (int64_t)time(nullptr);
    struct stat st;
    unlink((ck + ".tmp").c_str());
    if (stat(ck.c_str(), &st) == 0 && std::min<int64_t>((int64_t)st.st_mtime, now) < now - age)
        unlink(ck.c_str());
}

void ArtService::inside_sweep()
{
    std::string dir = upd_dir(UpdFrom::Net);
    parts_sweep(dir, kUpdStaleS);
    ck_sweep((board::net_inside(board::kUpdateKind) ? dir : data_) + "/upd.ck", kUpdStaleS);
}

void ArtService::upd_sweep()
{
    if (card_root_.empty())
        return;
    for (const std::string& dir : {upd_dir(UpdFrom::Phone), pkg_dir()})
        parts_sweep(dir, kUpdStaleS);
    parts_sweep(card_dir_ + "/books", kBookStaleS);
    ck_sweep(data_ + "/upd.ck", kUpdStaleS);
    ck_sweep(upd_ck_path(pkg_), kUpdStaleS);
    ck_sweep(upd_ck_path(book_), kBookStaleS);
    if constexpr (board::net_inside(board::kUpdateKind))
        inside_sweep();
}

bool ArtService::thumb_sweep_step()
{
    struct stat st;
    if (thumb_bucket_ < 0) {
        thumb_stale_.clear();
        if (DIR* d = opendir(root_.c_str())) {
            while (dirent* e = readdir(d))
                if (stale_size_dir(e->d_name) && lstat((root_ + "/" + e->d_name).c_str(), &st) == 0 &&
                    S_ISDIR(st.st_mode))
                    thumb_stale_.push_back(e->d_name);
            closedir(d);
        }
        thumb_bucket_ = 0;
    }
    if (thumb_stale_.empty()) {
        thumb_bucket_ = -1;
        return false;
    }
    std::string dir = root_ + "/" + thumb_stale_.back();
    if (thumb_bucket_ > 0xFF) {
        if (rmdir(dir.c_str()) == 0)
            log_info("funeos: art %s px thumbnails removed\n", thumb_stale_.back().c_str());
        else if (errno == ENOTEMPTY || errno == EEXIST)
            fprintf(stderr, "funeos: art %s px dir kept, it holds other names\n", thumb_stale_.back().c_str());
        thumb_stale_.pop_back();
        thumb_bucket_ = 0;
        return true;
    }
    char b[16];
    snprintf(b, sizeof b, "%02x", (unsigned)thumb_bucket_++);
    std::string sub = dir + "/" + b;
    if (lstat(sub.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
        return true;
    std::vector<std::string> names;
    if (DIR* d = opendir(sub.c_str())) {
        while (dirent* e = readdir(d))
            if (thumb_file(e->d_name))
                names.push_back(e->d_name);
        closedir(d);
    }
    for (const std::string& n : names)
        unlink((sub + "/" + n).c_str());
    rmdir(sub.c_str());
    return true;
}

namespace {

constexpr const char* kNoSum = "-";

std::string hex_of(const uint8_t* p, size_t n)
{
    static const char* d = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

std::string statement_hash(const std::string& sig)
{
    uint8_t h[sig::kShaLen];
    sig::sha256(sig.data(), sig.size(), h);
    return hex_of(h, sizeof h);
}

bool same_part(const std::string& a, const std::string& b)
{
    size_t a1 = a.find(' '), b1 = b.find(' ');
    size_t a2 = a1 == std::string::npos ? a1 : a.find(' ', a1 + 1);
    size_t b2 = b1 == std::string::npos ? b1 : b.find(' ', b1 + 1);
    if (a2 == std::string::npos || b2 == std::string::npos)
        return false;
    std::string am = a.substr(a1 + 1, a2 - a1 - 1), bm = b.substr(b1 + 1, b2 - b1 - 1);
    return a.compare(0, a1, b, 0, b1) == 0 && a.compare(a2, std::string::npos, b, b2, std::string::npos) == 0 &&
           (am == bm || am == kNoSum || bm == kNoSum);
}

bool lower_hex32(const std::string& s)
{
    return s.size() == 32 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

bool k_file(const std::string& root)
{
    const std::string bn = board::kName;
    struct stat st;
    return (bn == "v1" || bn == "r1") && lstat((root + "/" + board::kUpdateFile + ".k").c_str(), &st) == 0;
}

std::string sent_record(const std::string& root)
{
    return root + "/funeos-firmware/." + board::kName + ".sent";
}

bool sent_read(const std::string& root, std::string& name, std::string& md5)
{
    std::vector<uint8_t> b;
    if (!read_file(sent_record(root), b, 255, O_NOFOLLOW | O_NONBLOCK))
        return false;
    std::string t(b.begin(), b.end()), pre = std::string(board::kName) + "-";
    size_t sp = t.find(' ');
    if (t.empty() || t.find('\n') != t.size() - 1 || sp == std::string::npos)
        return false;
    name = t.substr(0, sp);
    md5 = t.substr(sp + 1, t.size() - sp - 2);
    return name.size() > pre.size() + 4 && name.compare(0, pre.size(), pre) == 0 &&
           name.compare(name.size() - 4, 4, ".upt") == 0 && fw_name_ok(name) && lower_hex32(md5);
}

bool same_file(const struct stat& a, const struct stat& b)
{
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size && a.st_mtime == b.st_mtime;
}

bool name_taken(const std::string& p)
{
    struct stat st;
    return lstat(p.c_str(), &st) == 0 || lstat((p + ".sig").c_str(), &st) == 0 ||
           lstat((p + ".sig.bad").c_str(), &st) == 0;
}

bool firmware_dir(const std::string& root, const std::string& dir, const std::string& name)
{
    struct stat st;
    if (lstat(dir.c_str(), &st) != 0)
        return (mkdir(dir.c_str(), 0755) == 0 || errno == EEXIST) && fsync_dir(root);
    if (S_ISDIR(st.st_mode))
        return true;
    fprintf(stderr, "funeos: %s is not a folder, %s not stored\n", dir.c_str(), name.c_str());
    errno = ENOTDIR;
    return false;
}

bool sig_over(const std::string& path, const uint8_t* sha, off_t size)
{
    std::vector<uint8_t> held;
    sig::FwStatement s;
    return read_file(path, held, sig::kFwStatementMax, O_NOFOLLOW | O_NONBLOCK) &&
           sig::parse_fw(held.data(), held.size(), s) &&
           sig::check_fw(s, board::kName, (uint64_t)size) == sig::FwCheck::Ok &&
           memcmp(s.sha, sha, sig::kShaLen) == 0 && sig::verify_fw(s) == sig::FwCheck::Ok;
}

bool root_moved(const std::string& root, const std::string& from, const std::string& to, const uint8_t* sha,
                const struct stat& was)
{
    struct stat st;
    std::string dir = dir_of(to), sigf = from + ".sig";
    if (!firmware_dir(root, dir, base_of(to)))
        return false;
    bool signed_to = lstat(sigf.c_str(), &st) == 0;
    if (lstat(from.c_str(), &st) != 0 || !same_file(was, st) ||
        (signed_to ? name_taken(to) : lstat(to.c_str(), &st) == 0)) {
        fprintf(stderr, "funeos: %s changed or %s taken, not moved\n", from.c_str(), to.c_str());
        errno = EEXIST;
        return false;
    }
    std::string sigd = to + (signed_to && !sig_over(sigf, sha, was.st_size) ? ".sig.bad" : ".sig");
    if (signed_to && (rename_sync(sigf.c_str(), sigd.c_str()) != 0 || !fsync_dir(dir) || !fsync_dir(root)))
        return false;
    if (rename_sync(from.c_str(), to.c_str()) != 0 || !fsync_dir(dir) || !fsync_dir(root))
        return false;
    log_event("funeos: %s moved to funeos-firmware/%s\n", base_of(from).c_str(), base_of(to).c_str());
    return true;
}

}

bool ArtService::upd_other() const
{
    for (const std::string& n : recovery_pick(card_root_))
        if (n != board::kUpdateFile)
            return true;
    return false;
}

std::string ArtService::upd_dst(const std::string& version, const std::string& sig) const
{
    if (upd_in(upd_.from))
        return upd_dir() + "/" + board::kUpdateFile;
    if (!k_file(card_root_))
        return card_root_ + "/" + board::kUpdateFile;
    std::string dir = card_root_ + "/funeos-firmware", name, sum;
    std::string own = std::string(board::kName) + "-" + version + ".upt";
    if (!fw_name_ok(own))
        return "";
    std::vector<uint8_t> held;
    if (!sig.empty() && sent_read(card_root_, name, sum) &&
        read_file(dir + "/" + name + ".sig", held, sig::kFwStatementMax, O_NOFOLLOW | O_NONBLOCK) &&
        std::string(held.begin(), held.end()) == sig)
        return dir + "/" + name;
    return dir + "/" + own;
}

void ArtService::sent_clean()
{
    sent_due_ = false;
    std::string name, sum, dir = card_root_ + "/funeos-firmware";
    if (!board::kRescue || card_root_.empty())
        return;
    if (upd_hold_.load() || upd_.active || copy_.on) {
        sent_due_ = true;
        return;
    }
    if (!sent_read(card_root_, name, sum))
        return;
    static const std::string run = trim(read_small("/etc/funeos/build"));
    std::string f = dir + "/" + name, got;
    struct stat fs, now;
    bool have = lstat(f.c_str(), &fs) == 0;
    if (!have && errno != ENOENT) {
        sent_due_ = true;
        return;
    }
    if (have) {
        FwImage m = fw_identify(f, board::kName, 0);
        uint8_t sha[sig::kShaLen];
        UpdCode r = m.id && !run.empty() && m.build == run ? upd_sums(f, got, sha) : UpdCode::BadValue;
        if (r == UpdCode::Busy)
            sent_due_ = true;
        if (r != UpdCode::Ok || got != sum)
            return;
    }
    bool lock = cardfw_counts();
    if (lock && !card_lock()) {
        sent_due_ = true;
        return;
    }
    cardfw_hold(true);
    bool same = have ? lstat(f.c_str(), &now) == 0 && same_file(fs, now)
                     : lstat(f.c_str(), &now) != 0 && errno == ENOENT;
    bool done = same &&
                (!have || ((unlink((f + ".sig").c_str()) == 0 || errno == ENOENT) && fsync_dir(dir) &&
                           unlink(f.c_str()) == 0 && fsync_dir(dir))) &&
                unlink(sent_record(card_root_).c_str()) == 0 && fsync_dir(dir);
    int err = errno;
    cardfw_hold(false);
    if (lock)
        card_unlock();
    if (done)
        log_event("funeos: funeos-firmware/%s %s, its record removed\n", name.c_str(), have ? "runs, removed" : "gone");
    else if (same)
        fprintf(stderr, "funeos: funeos-firmware/%s not removed: %s\n", name.c_str(), strerror(err));
}

void ArtService::upd_spoil(Upd& u)
{
    if (&u == &pkg_)
        pkg_fly_ = false;
    if (u.stored.empty())
        upd_drop(u);
    else
        u.bad = statement_hash(u.sig);
}

void ArtService::part_keep(Upd& u)
{
    Upd::Kept& k = u.kept;
    k.on = true;
    k.ck = u.ck;
    k.size = u.size;
    k.len = u.len;
    k.mount = u.mount;
    k.md5 = u.md5;
    k.sha = u.sha;
    k.sig = u.sig;
    k.h = std::move(u.h);
    u.ck = false;
}

void ArtService::part_back(Upd& u, uint32_t mount)
{
    Upd::Kept& k = u.kept;
    if (k.on && k.mount != mount)
        k = Upd::Kept{};
    if (u.stored.empty() || !k.on)
        return;
    u.ck = k.ck;
    u.size = k.size;
    u.len = k.len;
    u.mount = k.mount;
    u.md5 = k.md5;
    u.sha = k.sha;
    u.sig = k.sig;
    u.h = std::move(k.h);
    u.stored.clear();
    k.on = false;
}

std::string ArtService::upd_base(const Upd& u) const
{
    return &u == &pkg_    ? pkg_dir() + "/" + board::kPlayerFile
           : &u == &book_ ? book_dir() + "/book"
                          : upd_dir() + "/" + board::kUpdateFile + (own_dir(u) ? ".net" : "");
}

void ArtService::upd_drop(const Upd& u)
{
    if (&u == &pkg_)
        pkg_fly_ = false;
    std::string base = upd_base(u), ck = upd_ck_path(u);
    unlink((base + ".part").c_str());
    unlink((base + ".inf").c_str());
    unlink((base + ".sig.part").c_str());
    unlink((base + ".new.part").c_str());
    unlink(ck.c_str());
    unlink((ck + ".tmp").c_str());
}

bool ArtService::upd_ck(Upd& u, int fd)
{
    std::string ck = upd_ck_path(u);
    uint8_t h[sig::kShaLen];
    u.h->peek(h);
    std::string line = "ok " + std::to_string(u.len) + " " + hex_of(h, sizeof h) + " " + statement_hash(u.sig) + "\n";
    if (fd >= 0 && fdatasync(fd) != 0) {
        int e = errno;
        fprintf(stderr, "funeos: %s.part not synced: %s, dropped\n", upd_base(u).c_str(), strerror(e));
        return false;
    }
    if (!write_atomic(ck, line.data(), line.size(), "", board::kDataMode))
        fprintf(stderr, "funeos: %s not written\n", ck.c_str());
    return true;
}

uint64_t ArtService::card_room(uint64_t& reserve)
{
    struct statvfs v {};
    uint64_t free_b = statvfs(card_root_.c_str(), &v) == 0 ? (uint64_t)v.f_bavail * v.f_frsize : 0;
    std::lock_guard<std::mutex> l(mu_);
    reserve = upd_reserve_;
    return upd_free_ >= 0 ? (uint64_t)upd_free_ : free_b;
}

uint64_t ArtService::upd_room(const Upd& u, uint64_t& reserve)
{
    if (&u == &book_ && book_area_) {
        struct statvfs a {};
        reserve = book_reserve_;
        return statvfs(board::kUserArea, &a) == 0 ? (uint64_t)a.f_bavail * a.f_frsize : 0;
    }
    if (!upd_in(upd_.from) || &u != &upd_)
        return card_room(reserve);
    struct statvfs v {};
    bool read = statvfs(upd_dir().c_str(), &v) == 0;
    reserve = own_dir(u) ? std::max<uint64_t>(kUpdReserve, (uint64_t)v.f_blocks * v.f_frsize / 20)
                         : stage_reserve(data_, board::kPlayerPkg);
    return read ? (uint64_t)v.f_bavail * v.f_frsize : 0;
}

int ArtService::stage_open(const Upd& u, const std::string& path, int flags)
{
    if (!upd_in(upd_.from) || &u != &upd_)
        return ::open(path.c_str(), flags | O_CLOEXEC);
    int fd = ::open(path.c_str(), flags | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (fd >= 0 && (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_uid != geteuid())) {
        ::close(fd);
        errno = EPERM;
        return -1;
    }
    return fd;
}

bool ArtService::stage_ok()
{
    std::string dir = upd_dir();
    struct stat st;
    if (own_dir(upd_)) {
        if (!mkdirs(dir, dir_mode(board::kDataMode)) || lstat(dir.c_str(), &st) != 0)
            return false;
        if (S_ISDIR(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 022))
            return true;
        fprintf(stderr, "funeos: %s is not a folder only this user can write, no image stored\n", dir.c_str());
        errno = EPERM;
        return false;
    }
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST)
        return false;
    if (lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || !stage_dir_ok(st)) {
        fprintf(stderr, "funeos: %s is not a 700 folder of this user, no image stored\n", dir.c_str());
        errno = EPERM;
        return false;
    }
    return true;
}

bool ArtService::copy_start(Upd& u, const std::string& want, const std::string& hash, uint32_t size, uint32_t mount)
{
    std::string base = upd_base(u), part = base + ".part", tmp = base + ".new.part";
    std::vector<uint8_t> have, ck;
    if (!read_file(base + ".inf", have, 256, O_NOFOLLOW | O_NONBLOCK) ||
        !(std::string(have.begin(), have.end()) == want ||
          (&u == &upd_ && same_part(std::string(have.begin(), have.end()), want))) ||
        !read_file(upd_ck_path(u), ck, 256, O_NOFOLLOW | O_NONBLOCK))
        return false;
    std::string t(ck.begin(), ck.end());
    size_t a = t.find(' '), b = a == std::string::npos ? a : t.find(' ', a + 1);
    size_t c = b == std::string::npos ? b : t.find(' ', b + 1);
    if (c == std::string::npos || t.compare(0, a, "ok") != 0 || t.back() != '\n' ||
        t.compare(c + 1, std::string::npos, hash + "\n") != 0)
        return false;
    std::string n = t.substr(a + 1, b - a - 1);
    if (n.empty() || n.size() > 10 || n.find_first_not_of("0123456789") != std::string::npos)
        return false;
    uint64_t len = std::stoull(n), reserve = 0;
    struct stat st;
    if (!len || len > size || lstat(part.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || (uint64_t)st.st_size < len)
        return false;
    uint64_t room = upd_room(u, reserve);
    if (room < std::max<uint64_t>(len, size - len) + reserve)
        return false;
    int in = ::open(part.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    int out = in >= 0 ? ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, upd_mode(u)) : -1;
    if (out < 0) {
        if (in >= 0)
            ::close(in);
        return false;
    }
    copy_.on = true;
    copy_.to = &u;
    copy_.in = in;
    copy_.out = out;
    copy_.at = 0;
    copy_.len = (uint32_t)len;
    copy_.mount = mount;
    copy_.want = want;
    copy_.sum = t.substr(b + 1, c - b - 1);
    copy_.buf.resize(kUpdCopyChunk);
    copy_.h = std::make_unique<sig::Sha256>();
    copy_.from = mono_ns();
    copy_stamp(copy_.from);
    log_event("funeos: %s copying %u bytes\n", part.c_str(), copy_.len);
    return true;
}

void ArtService::copy_stamp(int64_t at)
{
    std::lock_guard<std::mutex> l(copy_mu_);
    copy_at_ = at;
}

bool ArtService::copying() const
{
    int64_t now = mono_ns();
    std::lock_guard<std::mutex> l(copy_mu_);
    return copy_at_ >= 0 && now - copy_at_ < kUpdCopyStallNs;
}

void ArtService::copy_step()
{
    if ((holding_.load() && !stage_copy()) || upd_hold_.load()) {
        copy_end(true, 0);
        return;
    }
    UpdCopy& c = copy_;
    errno = 0;
    ssize_t r = pread(c.in, c.buf.data(), std::min<size_t>(c.buf.size(), c.len - c.at), (off_t)c.at);
    if (r < 0 && errno == EINTR)
        return;
    if (r <= 0) {
        copy_end(false, r < 0 ? errno : -1);
        return;
    }
    c.h->add(c.buf.data(), (size_t)r);
    errno = 0;
    if (pwrite_at(c.out, c.buf.data(), (size_t)r, (off_t)c.at) != r) {
        copy_end(false, errno ? errno : EIO);
        return;
    }
    uint32_t was = c.at;
    c.at += (uint32_t)r;
    if (c.at / kUpdCkStep != was / kUpdCkStep && fdatasync(c.out) != 0) {
        copy_end(false, errno ? errno : EIO);
        return;
    }
    copy_stamp(mono_ns());
    if (c.at < c.len)
        return;
    uint8_t sum[sig::kShaLen];
    c.h->peek(sum);
    if (hex_of(sum, sizeof sum) != c.sum) {
        copy_end(false, 0);
        return;
    }
    Upd& u = *c.to;
    std::string base = upd_base(u), part = base + ".part";
    copy_stamp(mono_ns());
    errno = 0;
    bool ok = fsync(c.out) == 0;
    ok = ::close(c.out) == 0 && ok;
    c.out = -1;
    ok = ok && rename_sync((base + ".new.part").c_str(), part.c_str()) == 0 && fsync_dir(dir_of(part));
    if (!ok) {
        copy_end(false, errno ? errno : EIO);
        return;
    }
    ::close(c.in);
    c.in = -1;
    c.on = false;
    copy_stamp(-1);
    std::vector<uint8_t>().swap(c.buf);
    u.len = c.len;
    u.mount = c.mount;
    u.ck = true;
    u.h = std::move(c.h);
    upd_ck(u, -1);
    log_event("funeos: %s copied %u bytes in %.1f ms\n", part.c_str(), c.len, ms(mono_ns() - c.from));
}

void ArtService::copy_end(bool held, int err)
{
    UpdCopy& c = copy_;
    Upd& u = *c.to;
    std::string tmp = upd_base(u) + ".new.part";
    if (c.out >= 0)
        ::close(c.out);
    if (c.in >= 0)
        ::close(c.in);
    c.in = c.out = -1;
    c.on = false;
    copy_stamp(-1);
    std::vector<uint8_t>().swap(c.buf);
    c.h.reset();
    if (err != EROFS)
        unlink(tmp.c_str());
    if (held)
        return;
    unlink(upd_ck_path(u).c_str());
    fprintf(stderr, "funeos: %s not copied: %s\n", tmp.c_str(),
            err > 0 ? strerror(err) : err < 0 ? "short read" : "sum differs");
}

UpdCode ArtService::upd_begin(const UpdJob& j, UpdDone& d)
{
    const bool stage = upd_in(j.from);
    uint32_t mount = stage ? 0 : mount_.load();
    part_back(upd_, mount);
    bool same = upd_.mount == mount && upd_.stored.empty();
    upd_.active = false;
    upd_.stored.clear();
    bool hold = upd_hold_.load();
    std::string hash = statement_hash(j.sig);
    std::string want = std::to_string(j.size) + " " + (j.md5.empty() ? kNoSum : j.md5) + " " + hash + "\n";
    if (hold || copy_.on) {
        d.copy = !hold && copy_.to == &upd_ && stage == upd_in(upd_.from) && same_part(copy_.want, want) && copying();
        return UpdCode::Busy;
    }
    upd_.from = j.from;
    if (stage ? !stage_ok() : card_root_.empty())
        return UpdCode::WriteError;
    if (!stage && upd_other())
        return UpdCode::Other;
    sig::FwStatement st;
    if (!sig::parse_fw((const uint8_t*)j.sig.data(), j.sig.size(), st) ||
        sig::check_fw(st, board::kName, j.size) != sig::FwCheck::Ok)
        return UpdCode::Signature;
    if (hash != upd_verified_) {
        upd_verifies_++;
        if (sig::verify_fw(st) != sig::FwCheck::Ok)
            return UpdCode::Signature;
        upd_verified_ = hash;
    }
    uint32_t floor = upd_floor_.load();
#if FD_DEVCTL
    if (j.from == UpdFrom::Net && j.min_seq)
        floor = j.min_seq;
#endif
    if (sig::check_seq(st, floor) != sig::FwCheck::Ok)
        return UpdCode::Older;
    std::string base = upd_base(upd_), dst = upd_dst(st.version, j.sig);
    if (dst.empty())
        return UpdCode::Signature;
    std::string part = base + ".part", inf = base + ".inf", sigp = base + ".sig.part";
    std::vector<uint8_t> held;
    struct stat st_part;
    if (hash != upd_.bad && lstat(dst.c_str(), &st_part) == 0 && S_ISREG(st_part.st_mode) &&
        (uint64_t)st_part.st_size == j.size &&
        read_file(dst + ".sig", held, sig::kFwStatementMax, O_NOFOLLOW | O_NONBLOCK) &&
        std::string(held.begin(), held.end()) == j.sig) {
        if (same)
            part_keep(upd_);
        upd_.active = true;
        upd_.stored = dst;
        upd_.size = upd_.len = j.size;
        upd_.md5 = j.md5;
        upd_.sig = j.sig;
        upd_.st = st;
        d.offset = j.size;
        return UpdCode::Ok;
    }
    held.clear();
    bool here = same && (stage || mount_.load() == mount) && upd_.size == j.size &&
                (upd_.md5 == j.md5 || upd_.md5.empty() || j.md5.empty()) && statement_hash(upd_.sig) == hash &&
                lstat(part.c_str(), &st_part) == 0 &&
                S_ISREG(st_part.st_mode) && (uint64_t)st_part.st_size == upd_.len;
    AppendKind a = append_.load();
    if (!here)
        unlink((base + ".new.part").c_str());
    if (!here && (stage || a != AppendKind::Restart) && copy_start(upd_, want, hash, j.size, mount)) {
        upd_.size = j.size;
        upd_.len = 0;
        upd_.md5 = j.md5;
        upd_.sig = j.sig;
        upd_.st = st;
        d.copy = copying();
        return UpdCode::Busy;
    }
    uint32_t len = here ? (uint32_t)st_part.st_size : 0;
    errno = 0;
    if (!here) {
        bool dir = stage || mkdirs(upd_dir());
        if (stage)
            unlink(part.c_str());
        int make = O_WRONLY | O_CREAT | (stage ? O_EXCL : O_TRUNC) | O_NOFOLLOW | O_CLOEXEC;
        int fd = dir ? ::open(part.c_str(), make, upd_mode(upd_)) : -1;
        if (fd >= 0)
            unlink(upd_ck_path(upd_).c_str());
        bool ok = fd >= 0 && ::close(fd) == 0 && write_atomic(sigp, j.sig.data(), j.sig.size()) &&
                  write_atomic(inf, want.data(), want.size());
        if (!ok)
            return errno == EROFS ? UpdCode::ReadOnly : errno == ENOSPC ? UpdCode::NoSpace : UpdCode::WriteError;
    } else if (!(read_file(sigp, held, sig::kFwStatementMax, O_NOFOLLOW | O_NONBLOCK) &&
                 std::string(held.begin(), held.end()) == j.sig) &&
               !write_atomic(sigp, j.sig.data(), j.sig.size())) {
        return errno == EROFS ? UpdCode::ReadOnly : errno == ENOSPC ? UpdCode::NoSpace : UpdCode::WriteError;
    }
    if (here && !write_atomic(inf, want.data(), want.size()))
        log_event("funeos: %s not written\n", inf.c_str());
    uint64_t reserve = 0;
    uint64_t free_b = upd_room(upd_, reserve);
    if ((uint64_t)(j.size - len) + reserve > free_b) {
        d.need = (uint64_t)(j.size - len) + reserve;
        if (!here)
            upd_drop(upd_);
        if (stage)
            d.word = "no space, " + std::to_string(((uint64_t)(j.size - len) + reserve + (1u << 20) - 1) >> 20) +
                     " MB needed";
        return UpdCode::NoSpace;
    }
    upd_.active = true;
    upd_.size = j.size;
    upd_.len = len;
    upd_.mount = mount;
    upd_.md5 = j.md5;
    upd_.sig = j.sig;
    upd_.st = st;
    if (!here) {
        upd_.ck = true;
        upd_.h.reset(new sig::Sha256);
    }
    d.offset = len;
    return UpdCode::Ok;
}

UpdCode ArtService::upd_sums(const std::string& path, std::string& md5, uint8_t* sha, bool in,
                             std::atomic<uint32_t>* count)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return UpdCode::WriteError;
    Md5 sum;
    sig::Sha256 h;
    std::vector<uint8_t> buf(64u << 10);
    UpdCode code = UpdCode::Ok;
    if (count)
        *count = 0;
    for (off_t at = 0;;) {
        if (in ? quit_ || (holding_.load() && ack_.load() != gen_.load()) : holding_.load()) {
            code = UpdCode::Busy;
            break;
        }
        ssize_t r = pread(fd, buf.data(), buf.size(), at);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            code = UpdCode::WriteError;
        if (r <= 0)
            break;
        sum.update(buf.data(), (size_t)r);
        h.add(buf.data(), (size_t)r);
        at += r;
        if (count)
            *count = (uint32_t)at;
    }
    ::close(fd);
    if (code == UpdCode::Ok) {
        md5 = sum.hex();
        h.end(sha);
    }
    return code;
}

UpdCode ArtService::root_keep(const std::string& from, const std::string& md5, std::string& to, uint8_t* sha)
{
    struct stat st, ks;
    std::string sum, got;
    uint8_t other[sig::kShaLen];
    to.clear();
    if (!board::kRescue || lstat(from.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return UpdCode::Ok;
    UpdCode r = upd_sums(from, sum, sha);
    if (r == UpdCode::Busy || (r == UpdCode::Ok && sum == md5))
        return r;
    if (r != UpdCode::Ok) {
        fprintf(stderr, "funeos: %s not read, not moved aside\n", from.c_str());
        return UpdCode::Ok;
    }
    FwImage m = fw_identify(from, board::kName, 0);
    std::string stem = card_root_ + "/funeos-firmware/" + board::kName + "-" + fw_name(m.version, m.build, sum);
    for (int n = 1; n < 100; n++) {
        std::string p = stem + (n == 1 ? "" : "-" + std::to_string(n)) + ".upt";
        bool there = lstat(p.c_str(), &ks) == 0;
        if (!name_taken(p) ||
            (!there && lstat((from + ".sig").c_str(), &ks) != 0 && sig_over(p + ".sig", sha, st.st_size))) {
            to = p;
            return UpdCode::Ok;
        }
        if (!there || !S_ISREG(ks.st_mode) || ks.st_size != st.st_size)
            continue;
        r = upd_sums(p, got, other);
        if (r == UpdCode::Busy)
            return r;
        if (r == UpdCode::Ok && got == sum)
            return UpdCode::Ok;
    }
    fprintf(stderr, "funeos: no free name for %s in funeos-firmware\n", base_of(from).c_str());
    return UpdCode::WriteError;
}

UpdCode ArtService::upd_store(const std::string& sig, const std::string& md5, std::string& dst)
{
    if (dst.empty())
        return UpdCode::Signature;
    std::string base = upd_base(upd_), part = base + ".part";
    errno = 0;
    int fd = stage_open(upd_, part, O_WRONLY);
    bool ok = fd >= 0 && fsync(fd) == 0;
    ok = fd >= 0 && ::close(fd) == 0 && ok;
    if (!ok) {
        UpdCode code = errno == EROFS ? UpdCode::ReadOnly : UpdCode::WriteError;
        upd_drop(upd_);
        upd_.size = 0;
        return code;
    }
    if (ok && upd_hold_.load())
        return UpdCode::Busy;
    if (upd_in(upd_.from)) {
        const char* kept = nullptr;
        if constexpr (board::kUpdateKind == board::UpdateKind::InitUpt) {
            struct stat hs;
            std::string rec = upd_dir() + "/" + kInitApply, res = upd_dir() + "/" + kInitResult;
            if (lstat(rec.c_str(), &hs) == 0 || errno != ENOENT)
                kept = "the install record is there";
            else if (lstat(res.c_str(), &hs) == 0 || errno != ENOENT)
                kept = "an install result is not yet read";
        } else if constexpr (board::staged_image(board::kUpdateKind)) {
            uint8_t s[kMiscSector];
            UpdRecord r;
            std::string misc = upd_env().misc;
            if (misc.empty())
                kept = "misc not found";
            else if (sector_read(misc, s) != AbError::Ok)
                kept = "misc not read";
            else if (rec_decode(s, r) == RecRead::Mine && r.file == board::kUpdateFile)
                kept = "misc holds an install record for it";
            else if (bcb_result(s) == "ok")
                kept = "misc holds an ok result not yet read";
        }
        if (kept) {
            fprintf(stderr, "funeos: %s kept, %s\n", dst.c_str(), kept);
            return UpdCode::Busy;
        }
        std::string sigd = dst + ".sig";
        ok = (unlink(sigd.c_str()) == 0 || errno == ENOENT) && rename_sync(part.c_str(), dst.c_str()) == 0 &&
             fsync_dir(upd_dir()) &&
             write_atomic(sigd, sig.data(), sig.size(), "", own_dir(upd_) ? (mode_t)board::kDataMode : 0600);
        if (!ok)
            return errno == ENOSPC ? UpdCode::NoSpace : UpdCode::WriteError;
        unlink((base + ".inf").c_str());
        unlink((base + ".sig.part").c_str());
        unlink(upd_ck_path(upd_).c_str());
        if (!fsync_dir(upd_dir()))
            fprintf(stderr, "funeos: %s not synced\n", upd_dir().c_str());
        return UpdCode::Ok;
    }
    std::string dir = dir_of(dst), was, sum, old;
    bool slot = dir != card_root_;
    struct stat os, ds, ks = {};
    std::string keep;
    uint8_t ksha[sig::kShaLen] = {};
    if (!slot && lstat(dst.c_str(), &ks) == 0) {
        UpdCode r = root_keep(dst, md5, keep, ksha);
        if (r != UpdCode::Ok)
            return r;
    }
    if (slot && sent_read(card_root_, was, sum) && lstat((dir + "/" + was).c_str(), &os) == 0 &&
        S_ISREG(os.st_mode)) {
        std::string got;
        uint8_t sha[sig::kShaLen];
        UpdCode r = upd_sums(dir + "/" + was, got, sha);
        if (r == UpdCode::Busy)
            return r;
        if (r == UpdCode::Ok && got == sum)
            old = dir + "/" + was;
    }
    bool lock = board::kRescue && cardfw_counts();
    if (upd_hold_.load() || (lock && !card_lock()))
        return UpdCode::Busy;
    if (!slot && k_file(card_root_)) {
        if (lock)
            card_unlock();
        return UpdCode::Busy;
    }
    if (board::kRescue)
        cardfw_hold(true);
    if (slot)
        ok = firmware_dir(card_root_, dir, base_of(dst));
    else if (!keep.empty())
        ok = root_moved(card_root_, dst, keep, ksha, ks);
    if (ok && !old.empty() && lstat(old.c_str(), &ds) == 0 && same_file(os, ds))
        ok = (unlink((old + ".sig").c_str()) == 0 || errno == ENOENT) && fsync_dir(dir) && unlink(old.c_str()) == 0 &&
             fsync_dir(dir);
    std::string stem = dst.substr(0, dst.size() - 4);
    for (int n = 2; ok && slot && name_taken(dst); n++) {
        if (n == 100) {
            fprintf(stderr, "funeos: no free name for %s in funeos-firmware\n", base_of(stem).c_str());
            ok = false;
        }
        dst = stem + "-" + std::to_string(n) + ".upt";
    }
    std::string line = base_of(dst) + " " + md5 + "\n", sigd = dst + ".sig";
    ok = ok && (!slot || write_atomic(sent_record(card_root_), line.data(), line.size()));
    ok = ok && (unlink(sigd.c_str()) == 0 || errno == ENOENT) && fsync_dir(dir);
    ok = ok && rename_sync(part.c_str(), dst.c_str()) == 0;
    if (ok && !fsync_dir(dir))
        fprintf(stderr, "funeos: %s not synced\n", dir.c_str());
    ok = ok && write_atomic(sigd, sig.data(), sig.size());
    int err = errno;
    if (!ok && !keep.empty() && lstat(dst.c_str(), &ds) != 0 && lstat(keep.c_str(), &ds) == 0 &&
        rename_sync(keep.c_str(), dst.c_str()) == 0)
        log_event("funeos: %s put back from funeos-firmware\n", base_of(dst).c_str());
    errno = err;
    UpdCode code = ok ? UpdCode::Ok : errno == EROFS ? UpdCode::ReadOnly : UpdCode::WriteError;
    if (board::kRescue)
        cardfw_hold(false);
    if (lock)
        card_unlock();
    if (ok) {
        unlink((base + ".inf").c_str());
        unlink((base + ".sig.part").c_str());
        unlink(upd_ck_path(upd_).c_str());
        if (!fsync_dir(card_root_))
            fprintf(stderr, "funeos: %s not synced\n", card_root_.c_str());
        if (!fsync_dir(upd_dir()))
            fprintf(stderr, "funeos: %s not synced\n", upd_dir().c_str());
        stat_card();
    }
    return code;
}

void ArtService::upd_recover()
{
    if (board::no_image_install(board::kUpdateKind) || board::kImageInstallSeq == UINT32_MAX || card_root_.empty() ||
        upd_.active || upd_hold_.load() || copy_.on || upd_other())
        return;
    upd_.from = UpdFrom::Phone;
    if (board::card_stage(board::kUpdateKind) && !stage_ok())
        return;
    std::string base = upd_dir() + "/" + board::kUpdateFile;
    std::vector<uint8_t> inf, sigb;
    struct stat st_part;
    if (!read_file(base + ".inf", inf, 256) || stat((base + ".part").c_str(), &st_part) != 0)
        return;
    std::string text(inf.begin(), inf.end());
    size_t a = text.find(' '), b = a == std::string::npos ? a : text.find(' ', a + 1);
    if (b == std::string::npos || text.empty() || text.back() != '\n')
        return;
    std::string size = text.substr(0, a), md5 = text.substr(a + 1, b - a - 1), hash = text.substr(b + 1);
    hash.pop_back();
    if (size.empty() || size.size() > 10 || size.find_first_not_of("0123456789") != std::string::npos ||
        std::stoull(size) != (uint64_t)st_part.st_size)
        return;
    sig::FwStatement st;
    std::string sig;
    if (read_file(base + ".sig.part", sigb, sig::kFwStatementMax))
        sig.assign(sigb.begin(), sigb.end());
    uint8_t sha[sig::kShaLen];
    std::string sum;
    UpdCode r = upd_sums(base + ".part", sum, sha);
    if (r == UpdCode::Busy)
        return;
    bool good = r == UpdCode::Ok && !sig.empty() && statement_hash(sig) == hash && (sum == md5 || md5 == kNoSum) &&
                sig::parse_fw((const uint8_t*)sig.data(), sig.size(), st) &&
                sig::check_fw(st, board::kName, (uint64_t)st_part.st_size) == sig::FwCheck::Ok &&
                (upd_verifies_++, sig::verify_fw(st) == sig::FwCheck::Ok) && memcmp(st.sha, sha, sizeof sha) == 0 &&
                sig::check_seq(st, upd_floor_.load()) == sig::FwCheck::Ok;
    std::string dst = good ? upd_dst(st.version, "") : "";
    if (dst.empty()) {
        fprintf(stderr, "funeos: update part at full length fails its check, dropped\n");
        upd_drop(upd_);
        return;
    }
    if (upd_store(sig, sum, dst) == UpdCode::Ok)
        log_event("funeos: update part at full length checked and stored\n");
}

static_assert(kPlslotIface == 4);

constexpr bool kPkgGl = board::kBackend == board::BackendKind::Gl;

UpdCode ArtService::pkg_begin(const UpdJob& j, UpdDone& d)
{
    uint32_t mount = mount_.load();
    bool hold = upd_hold_.load();
    if (hold || copy_.on) {
        std::string want = std::to_string(j.size) + " " + hex_of((const uint8_t*)j.sha.data(), j.sha.size()) + " " +
                           statement_hash(j.sig) + "\n";
        d.copy = !hold && copy_.to == &pkg_ && copy_.want == want && copying();
        return UpdCode::Busy;
    }
    if (card_root_.empty())
        return UpdCode::WriteError;
    struct stat fs;
    if (lstat((data_ + "/dev/funeos").c_str(), &fs) == 0 || errno != ENOENT) {
        d.word = "dev";
        return UpdCode::BadValue;
    }
    sig::PlStatement st;
    uint64_t tail = j.sig.size() + sig::kFwTrailerTail;
    sig::PlCheck c = sig::PlCheck::Signature;
    if (sig::parse_pl((const uint8_t*)j.sig.data(), j.sig.size(), st))
        c = j.size < tail + st.notes_size + st.helper_size
                ? sig::PlCheck::Size
                : sig::check_pl(st, board::kName, kPkgGl, j.size - tail - st.notes_size - st.helper_size);
    std::string hash = statement_hash(j.sig);
    if (c == sig::PlCheck::Ok && hash != pkg_verified_) {
        upd_verifies_++;
        c = sig::verify_pl(st);
        if (c == sig::PlCheck::Ok)
            pkg_verified_ = hash;
    }
    if (c == sig::PlCheck::Ok && !fw_name_ok(st.version))
        c = sig::PlCheck::Signature;
    if (c != sig::PlCheck::Ok) {
        d.word = sig::pl_reason(c);
        return UpdCode::Signature;
    }
    if (hex_of(st.pin, sig::kPinLen) != j.build) {
        d.word = "pin";
        d.pin_version = st.pin_version;
        return UpdCode::Signature;
    }
    if (st.seq < sig::running_seq()) {
        d.word = "older";
        return UpdCode::Older;
    }
    if (j.minor && j.refused_seq && st.seq <= j.refused_seq) {
        d.word = j.refused;
        d.pin_version = st.pin_version;
        return j.refused == "space" ? UpdCode::NoSpace : UpdCode::Signature;
    }
    if (st.seq < j.min_seq) {
        d.word = "older";
        return UpdCode::Older;
    }
    int fit = pl_fit(st.size + st.helper_size, cards_need(data_), &holding_);
    if (holding_.load())
        return UpdCode::Busy;
    if (fit == 12) {
        d.word = "space";
        return UpdCode::NoSpace;
    }
    if (pkg_fly_ && hash != statement_hash(pkg_.sig))
        pkg_fly_ = false;
    part_back(pkg_, mount);
    bool same = pkg_.mount == mount && mount_.load() == mount && pkg_.stored.empty();
    pkg_.active = false;
    pkg_.stored.clear();
    std::string dst = card_root_ + "/funeos-player/" + board::kName + "-player-" + st.version + ".fnpl";
    sig::PlStatement have_st;
    uint64_t have_elf = 0;
    int sfd = hash != pkg_.bad ? ::open(dst.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC) : -1;
    bool stored = sfd >= 0 && fstat(sfd, &fs) == 0 && S_ISREG(fs.st_mode) && (uint64_t)fs.st_size == j.size &&
                  sig::pl_read(sfd, j.size, board::kName, kPkgGl, have_st, have_elf) == sig::PlCheck::Ok &&
                  have_st.body == st.body && memcmp(have_st.sig, st.sig, sizeof st.sig) == 0;
    if (sfd >= 0)
        ::close(sfd);
    if (stored) {
        if (same)
            part_keep(pkg_);
        pkg_.active = pkg_fly_ = true;
        pkg_.stored = dst;
        pkg_.size = pkg_.len = j.size;
        pkg_.sha = j.sha;
        pkg_.sig = j.sig;
        pkg_.pl = st;
        d.offset = j.size;
        return UpdCode::Ok;
    }
    std::string base = pkg_dir() + "/" + board::kPlayerFile;
    std::string part = base + ".part", inf = base + ".inf", sigp = base + ".sig.part";
    std::string want =
        std::to_string(j.size) + " " + hex_of((const uint8_t*)j.sha.data(), j.sha.size()) + " " + hash + "\n";
    std::vector<uint8_t> held;
    bool here = same && pkg_.size == j.size && pkg_.sha == j.sha && statement_hash(pkg_.sig) == hash &&
                stat(part.c_str(), &fs) == 0 && (uint64_t)fs.st_size == pkg_.len;
    AppendKind a = append_.load();
    if (!here)
        unlink((base + ".new.part").c_str());
    if (!here && a != AppendKind::Restart && j.copy_ok && copy_start(pkg_, want, hash, j.size, mount)) {
        pkg_fly_ = true;
        pkg_.size = j.size;
        pkg_.len = 0;
        pkg_.sha = j.sha;
        pkg_.sig = j.sig;
        pkg_.pl = st;
        d.copy = copying();
        return UpdCode::Busy;
    }
    uint32_t len = here ? (uint32_t)fs.st_size : 0;
    errno = 0;
    if (!here) {
        int fd = mkdirs(pkg_dir()) ? ::open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644) : -1;
        if (fd >= 0)
            unlink(upd_ck_path(pkg_).c_str());
        bool ok = fd >= 0 && ::close(fd) == 0 && write_atomic(sigp, j.sig.data(), j.sig.size()) &&
                  write_atomic(inf, want.data(), want.size());
        if (!ok)
            return errno == EROFS ? UpdCode::ReadOnly : errno == ENOSPC ? UpdCode::NoSpace : UpdCode::WriteError;
    } else if (!(read_file(sigp, held, sig::kPlStatementMax) && std::string(held.begin(), held.end()) == j.sig) &&
               !write_atomic(sigp, j.sig.data(), j.sig.size())) {
        return errno == EROFS ? UpdCode::ReadOnly : errno == ENOSPC ? UpdCode::NoSpace : UpdCode::WriteError;
    }
    if (here && !write_atomic(inf, want.data(), want.size()))
        log_event("funeos: %s not written\n", inf.c_str());
    uint64_t reserve = 0;
    uint64_t free_b = card_room(reserve);
    if ((uint64_t)(j.size - len) + reserve > free_b) {
        if (!here)
            upd_drop(pkg_);
        return UpdCode::NoSpace;
    }
    pkg_.active = pkg_fly_ = true;
    pkg_.size = j.size;
    pkg_.len = len;
    pkg_.mount = mount;
    pkg_.sha = j.sha;
    pkg_.sig = j.sig;
    pkg_.pl = st;
    if (!here) {
        pkg_.ck = true;
        pkg_.h.reset(new sig::Sha256);
    }
    d.offset = len;
    return UpdCode::Ok;
}

UpdCode ArtService::pkg_sums(const std::string& path, uint8_t* sha, uint8_t* elf, bool& tail)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return UpdCode::WriteError;
    sig::Sha256 h, e, g;
    std::vector<uint8_t> buf(64u << 10);
    std::string notes;
    uint64_t lo = pkg_.pl.size, hi = lo + pkg_.pl.notes_size, top = hi + pkg_.pl.helper_size;
    UpdCode code = UpdCode::Ok;
    for (off_t at = 0;;) {
        if (holding_.load()) {
            code = UpdCode::Busy;
            break;
        }
        ssize_t r = pread(fd, buf.data(), buf.size(), at);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            code = UpdCode::WriteError;
        if (r <= 0)
            break;
        h.add(buf.data(), (size_t)r);
        if ((uint64_t)at < pkg_.pl.size)
            e.add(buf.data(), (size_t)std::min<uint64_t>((uint64_t)r, pkg_.pl.size - (uint64_t)at));
        uint64_t a = std::max<uint64_t>((uint64_t)at, lo), b = std::min<uint64_t>((uint64_t)at + (uint64_t)r, hi);
        if (a < b)
            notes.append((const char*)buf.data() + (a - (uint64_t)at), (size_t)(b - a));
        a = std::max<uint64_t>((uint64_t)at, hi);
        b = std::min<uint64_t>((uint64_t)at + (uint64_t)r, top);
        if (a < b)
            g.add(buf.data() + (a - (uint64_t)at), (size_t)(b - a));
        at += r;
    }
    sig::PlStatement st;
    uint64_t n = 0;
    uint8_t ns[sig::kShaLen], hs[sig::kShaLen];
    sig::sha256(notes.data(), notes.size(), ns);
    g.end(hs);
    tail = code == UpdCode::Ok && sig::pl_read(fd, pkg_.size, board::kName, kPkgGl, st, n) == sig::PlCheck::Ok &&
           st.body == pkg_.pl.body && memcmp(st.sig, pkg_.pl.sig, sizeof st.sig) == 0 &&
           notes.size() == pkg_.pl.notes_size && memcmp(ns, pkg_.pl.notes_sha, sizeof ns) == 0 &&
           sig::changes_problem(notes.data(), notes.size(), pkg_.pl.version).empty() &&
           (pkg_.pl.helper_size == 0 || memcmp(hs, pkg_.pl.helper_sha, sizeof hs) == 0);
    ::close(fd);
    if (code == UpdCode::Ok) {
        h.end(sha);
        e.end(elf);
    }
    return code;
}

UpdCode ArtService::pkg_store(UpdDone& d, uint32_t min_seq)
{
    std::string base = pkg_dir() + "/" + board::kPlayerFile, part = base + ".part";
    std::string dir = card_root_ + "/funeos-player", name = std::string(board::kName) + "-player-" + pkg_.pl.version;
    std::string dst = dir + "/" + name + ".fnpl";
    errno = 0;
    int fd = ::open(part.c_str(), O_WRONLY | O_CLOEXEC);
    bool ok = fd >= 0 && fsync(fd) == 0;
    ok = fd >= 0 && ::close(fd) == 0 && ok;
    if (!ok) {
        UpdCode code = errno == EROFS ? UpdCode::ReadOnly : UpdCode::WriteError;
        upd_drop(pkg_);
        pkg_.size = 0;
        return code;
    }
    if (ok && upd_hold_.load())
        return UpdCode::Busy;
    ok = ok && mkdirs(dir) && rename_sync(part.c_str(), dst.c_str()) == 0;
    UpdCode code = ok ? UpdCode::Ok : errno == EROFS ? UpdCode::ReadOnly : UpdCode::WriteError;
    if (ok) {
        unlink((base + ".inf").c_str());
        unlink((base + ".sig.part").c_str());
        unlink(upd_ck_path(pkg_).c_str());
        if (!fsync_dir(dir))
            fprintf(stderr, "funeos: %s not synced\n", dir.c_str());
        code = pkg_mark(d, "funeos-player/" + name + ".fnpl", min_seq);
        if (!fsync_dir(pkg_dir()))
            fprintf(stderr, "funeos: %s not synced\n", pkg_dir().c_str());
        stat_card();
    }
    return code;
}

UpdCode ArtService::pkg_mark(UpdDone& d, const std::string& name, uint32_t min_seq)
{
    d.name = name;
    d.sha = statement_hash(pkg_.sig);
    d.version = pkg_.pl.version;
    d.seq = pkg_.pl.seq;
    std::string armed = data_ + "/player.armed", go = data_ + "/player.go", path = d.go ? go : armed;
    std::string rec = d.name + " " + d.sha + " " + std::to_string(d.seq) + "\n";
    if (!d.go && !minor_.load())
        return UpdCode::Ok;
    if (d.seq < min_seq) {
        log_event("funeos: %s not armed, seq %u under %u\n", d.name.c_str(), d.seq, min_seq);
        if (d.go)
            d.word = "older";
        return d.go ? UpdCode::Older : UpdCode::Ok;
    }
    if (!write_atomic(path, rec.data(), rec.size(), "", 0600)) {
        log_event("funeos: %s not written\n", path.c_str());
        return d.go ? UpdCode::WriteError : UpdCode::Ok;
    }
    if (d.go)
        return UpdCode::Ok;
    std::string g = read_mark(go), seq = g.substr(g.rfind(' ') + 1);
    if (!g.empty() && (g.compare(0, d.name.size() + 1, d.name + " ") == 0 ||
                       (!seq.empty() && seq.size() <= 10 && seq.find_first_not_of("0123456789") == std::string::npos &&
                        std::stoull(seq) < d.seq)))
        unlink(go.c_str());
    return UpdCode::Ok;
}

std::string ArtService::book_rel(const std::string& name) const
{
    return (book_area_ ? kAreaPrefix : "") + book_folder_ + "/" + name;
}

std::string ArtService::book_folder() const
{
    std::string root = book_root(), hit;
    if (DIR* d = opendir(root.c_str())) {
        while (dirent* e = readdir(d)) {
            struct stat st;
            bool same = !strcmp(e->d_name, kBookDir);
            if ((same || (hit.empty() && !strcasecmp(e->d_name, kBookDir))) &&
                fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode))
                hit = e->d_name;
            if (same)
                break;
        }
        closedir(d);
    }
    return hit.empty() ? kBookDir : hit;
}

void ArtService::book_drop()
{
    upd_drop(book_);
    book_.size = book_.len = 0;
    book_.h.reset();
}

UpdCode ArtService::book_begin(const UpdJob& j, UpdDone& d)
{
    auto failed = [] {
        return errno == EROFS ? UpdCode::ReadOnly : errno == ENOSPC ? UpdCode::NoSpace : UpdCode::WriteError;
    };
    uint32_t mount = j.area ? 0 : mount_.load();
    bool hold = upd_hold_.load();
    std::string hash = statement_hash(j.name);
    std::string want =
        std::to_string(j.size) + " " + hex_of((const uint8_t*)j.sha.data(), j.sha.size()) + " " + hash + "\n";
    if (!hold && !j.size) {
        if (copy_.on && copy_.to == &book_)
            copy_end(true, 0);
        book_.active = false;
        for (bool area : {true, false}) {
            book_area_ = area;
            if (area ? *board::kUserArea != 0 : !j.area && !card_root_.empty())
                book_drop();
        }
        return UpdCode::Ok;
    }
    if (hold || copy_.on) {
        d.copy = !hold && copy_.to == &book_ && book_area_ == j.area && copy_.want == want && copying();
        return UpdCode::Busy;
    }
    if (!j.area && card_root_.empty())
        return UpdCode::WriteError;
    book_.active = false;
    if (book_area_ != j.area) {
        book_area_ = j.area;
        book_.size = 0;
        book_.h.reset();
    }
    book_reserve_ = j.reserve;
    book_folder_ = book_folder();
    std::string dst = book_path(j.name), base = upd_base(book_), part = base + ".part", inf = base + ".inf";
    struct stat fs;
    bool there = lstat(dst.c_str(), &fs) == 0;
    if (there && S_ISREG(fs.st_mode) && !fs.st_size) {
        if (unlink(dst.c_str()) != 0)
            return failed();
        there = false;
        errno = ENOENT;
    }
    if (there) {
        const BookKept& k = book_kept_;
        if (k.name != j.name || k.sha != j.sha || k.mount != mount || !same_file(k.st, fs) ||
            (uint64_t)fs.st_size != j.size)
            return UpdCode::Exists;
        book_.active = true;
        book_.stored = dst;
        book_.size = book_.len = j.size;
        book_.sha = j.sha;
        d.offset = j.size;
        return UpdCode::Ok;
    }
    if (errno != ENOENT)
        return failed();
    bool here = book_.mount == mount && book_.stored.empty() && book_.h && book_.size == j.size &&
                book_.sha == j.sha && book_.sig == j.name && lstat(part.c_str(), &fs) == 0 && S_ISREG(fs.st_mode) &&
                (uint64_t)fs.st_size == book_.len;
    book_.stored.clear();
    if (!here) {
        unlink((base + ".new.part").c_str());
        book_.size = j.size;
        book_.len = 0;
        book_.h.reset();
        book_.sha = j.sha;
        book_.sig = j.name;
        if ((j.area || append_.load() != AppendKind::Restart) && copy_start(book_, want, hash, j.size, mount)) {
            d.copy = copying();
            return UpdCode::Busy;
        }
        upd_drop(book_);
    }
    uint64_t reserve = 0, free_b = upd_room(book_, reserve);
    if ((uint64_t)(j.size - book_.len) + reserve > free_b) {
        book_drop();
        return UpdCode::NoSpace;
    }
    if (!here) {
        errno = 0;
        int fd = mkdirs(book_dir())
                     ? ::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644)
                     : -1;
        if (fd < 0 || ::close(fd) != 0 || !write_atomic(inf, want.data(), want.size())) {
            UpdCode code = failed();
            book_drop();
            return code;
        }
        book_.h = std::make_unique<sig::Sha256>();
        book_.ck = true;
    }
    book_.active = true;
    book_.mount = mount;
    d.offset = book_.len;
    return UpdCode::Ok;
}

UpdCode ArtService::book_end(const UpdJob& j, UpdDone& d)
{
    if (!book_.active || book_.len != book_.size)
        return UpdCode::BadValue;
    if (upd_hold_.load() || (!book_area_ && book_.mount != mount_.load()))
        return UpdCode::Busy;
    d.offset = book_.size;
    if (!book_.stored.empty()) {
        d.name = book_rel(base_of(book_.stored));
        d.copy = true;
        return j.sha == book_.sha ? UpdCode::Ok : UpdCode::Md5;
    }
    uint8_t sha[sig::kShaLen];
    book_.h->peek(sha);
    if (j.sha != book_.sha || std::string((const char*)sha, sizeof sha) != book_.sha) {
        book_drop();
        return UpdCode::Md5;
    }
    return book_store(d);
}

UpdCode ArtService::book_store(UpdDone& d)
{
    auto failed = [] {
        return errno == EROFS ? UpdCode::ReadOnly : errno == ENOSPC ? UpdCode::NoSpace : UpdCode::WriteError;
    };
    std::string base = upd_base(book_), part = base + ".part", dst = book_path(book_.sig), dir = dir_of(dst);
    char head[4] = {};
    errno = 0;
    int fd = ::open(part.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    bool zip = fd >= 0 && pread(fd, head, sizeof head, 0) == (ssize_t)sizeof head && !memcmp(head, "PK\3\4", 4);
    bool own = !book_area_ || (fd >= 0 && fchown(fd, 0, (gid_t)board::kMtpId) == 0 && fchmod(fd, 0664) == 0);
    struct stat fs;
    bool ok = fd >= 0 && own && fsync(fd) == 0 && fstat(fd, &fs) == 0;
    if (ok && (uint64_t)fs.st_size != book_.size) {
        errno = EIO;
        ok = false;
    }
    int err = errno;
    ok = fd >= 0 && ::close(fd) == 0 && ok;
    if (!ok || !zip) {
        errno = err;
        UpdCode code = ok ? UpdCode::BadValue : failed();
        d.word = ok ? "not a book" : "";
        book_drop();
        return code;
    }
    if (upd_hold_.load())
        return UpdCode::Busy;
    if (book_area_ && mkdir(dir.c_str(), 0775) == 0 &&
        (chown(dir.c_str(), 0, (gid_t)board::kMtpId) != 0 || chmod(dir.c_str(), 02775) != 0)) {
        UpdCode code = failed();
        rmdir(dir.c_str());
        return code;
    }
    int name = mkdirs(dir) ? ::open(dst.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644) : -1;
    if (name < 0)
        return errno == EEXIST ? UpdCode::Exists : failed();
    ::close(name);
    errno = 0;
    if (rename_sync(part.c_str(), dst.c_str()) != 0) {
        UpdCode code = failed();
        unlink(dst.c_str());
        return code;
    }
    if (!fsync_dir(dir))
        fprintf(stderr, "funeos: %s not synced\n", dir.c_str());
    unlink((base + ".inf").c_str());
    unlink(upd_ck_path(book_).c_str());
    book_kept_ = BookKept{};
    if (lstat(dst.c_str(), &book_kept_.st) == 0) {
        book_kept_.name = book_.sig;
        book_kept_.sha = book_.sha;
        book_kept_.mount = book_.mount;
    }
    d.name = book_rel(book_.sig);
    book_.size = 0;
    book_.h.reset();
    if (!book_area_)
        stat_card();
    return UpdCode::Ok;
}

void ArtService::go_drop(const std::string& name)
{
    std::string go = data_ + "/player.go";
    if (name.empty() || read_mark(go).compare(0, name.size() + 1, name + " ") == 0)
        unlink(go.c_str());
}

void ArtService::upd_job(UpdJob& j)
{
    if (j.kind == UpdJob::Hold) {
        upd_acked(j.id);
        return;
    }
    if (j.kind == UpdJob::Drop) {
        go_drop(j.name);
        return;
    }
    if (j.kind == UpdJob::Leave) {
        if (upd_.from == j.from)
            upd_.active = false;
        return;
    }
    UpdDone d;
    d.kind = j.kind;
    d.from = j.from;
    d.id = j.id;
    d.pkg = j.pkg;
    d.book = j.book;
    d.area = j.area;
    d.go = j.go;
#ifdef FD_IMAGE_NOTICE
    if (j.kind == UpdJob::Notice) {
        d.code = sig::verify_fw(j.notice.st) == sig::FwCheck::Ok ? UpdCode::Ok : UpdCode::Signature;
        d.notice = std::move(j.notice);
        std::lock_guard<std::mutex> l(mu_);
        upd_done_[(size_t)j.from].push_back(std::move(d));
        return;
    }
#endif
    if (!j.pkg && !j.book && board::kUpdateKind == board::UpdateKind::None) {
        if (j.kind == UpdJob::Data)
            return;
        d.code = UpdCode::BadValue;
        std::lock_guard<std::mutex> l(mu_);
        upd_done_[(size_t)j.from].push_back(d);
        return;
    }
    Upd& u = upd_of(j);
    if (j.kind == UpdJob::Begin ? (!j.book || j.size) && upd_taken(j.from) : u.active && u.from != j.from) {
        d.code = UpdCode::Busy;
        d.taken = true;
        d.offset = j.offset;
        std::lock_guard<std::mutex> l(mu_);
        upd_done_[(size_t)j.from].push_back(d);
        return;
    }
    std::string part = upd_base(u) + ".part";
    if (j.kind == UpdJob::Begin) {
        d.code = j.book ? book_begin(j, d) : j.pkg ? pkg_begin(j, d) : upd_begin(j, d);
        u.used = mono_ns();
        upd_read_ = 0;
    } else if (j.kind == UpdJob::Data) {
        if (!u.active)
            return;
        u.used = mono_ns();
        d.offset = u.len;
        if (upd_hold_.load() || (j.book && !book_area_ && book_.mount != mount_.load())) {
            d.code = UpdCode::Busy;
        } else if (j.offset != u.len) {
            d.code = UpdCode::Offset;
        } else if ((uint64_t)j.offset + j.bytes.size() > u.size) {
            d.code = UpdCode::BadValue;
        } else {
            errno = 0;
            int fd = stage_open(u, part, O_WRONLY);
            bool ok = fd >= 0 &&
                      pwrite_at(fd, j.bytes.data(), j.bytes.size(), (off_t)j.offset) == (ssize_t)j.bytes.size();
            int err = errno;
            bool synced = true;
            if (ok) {
                uint32_t was = u.len;
                u.len += (uint32_t)j.bytes.size();
                if (u.ck) {
                    u.h->add(j.bytes.data(), j.bytes.size());
                    if (u.len / kUpdCkStep != was / kUpdCkStep)
                        synced = upd_ck(u, fd);
                }
            }
            if (fd >= 0)
                ::close(fd);
            if (ok && synced)
                return;
            if (ok) {
                upd_drop(u);
                u.size = 0;
            }
            d.code = ok || err != ENOSPC ? UpdCode::WriteError : UpdCode::NoSpace;
            if (j.book && d.code == UpdCode::NoSpace)
                book_drop();
        }
        u.active = false;
    } else if (j.book) {
        d.code = book_end(j, d);
        book_.active = false;
    } else if (j.pkg) {
        uint8_t sha[sig::kShaLen], elf[sig::kShaLen];
        bool tail = false;
        UpdCode read = UpdCode::Ok;
        if (!pkg_.active || pkg_.len != pkg_.size) {
            d.code = UpdCode::BadValue;
        } else if (upd_hold_.load()) {
            d.code = UpdCode::Busy;
        } else if ((read = pkg_sums(pkg_.stored.empty() ? part : pkg_.stored, sha, elf, tail)) != UpdCode::Ok) {
            d.code = read;
        } else if (j.sha != pkg_.sha || std::string((const char*)sha, sizeof sha) != pkg_.sha) {
            d.code = UpdCode::Md5;
            upd_spoil(pkg_);
        } else if (!tail || memcmp(elf, pkg_.pl.sha, sizeof elf) != 0) {
            d.code = UpdCode::Signature;
            d.word = "signature";
            upd_spoil(pkg_);
        } else if (!pkg_.stored.empty()) {
            log_event("funeos: %s already stored, confirmed\n", pkg_.stored.c_str());
            d.code = pkg_mark(d, pkg_.stored.substr(card_root_.size() + 1), j.min_seq);
        } else {
            d.code = pkg_store(d, j.min_seq);
            if (d.code == UpdCode::Ok || !d.name.empty())
                pkg_.bad.clear();
        }
        pkg_.active = false;
        if (!d.name.empty())
            pkg_fly_ = false;
    } else {
        std::string sum;
        uint8_t sha[sig::kShaLen];
        UpdCode read = UpdCode::Ok;
        const bool in = upd_in(upd_.from);
        if (!upd_.active || upd_.len != upd_.size) {
            d.code = UpdCode::BadValue;
        } else if (upd_hold_.load()) {
            d.code = UpdCode::Busy;
        } else if (!in && upd_other()) {
            d.code = UpdCode::Other;
        } else if ((read = upd_sums(upd_.stored.empty() ? part : upd_.stored, sum, sha, in, &upd_read_)) !=
                   UpdCode::Ok) {
            d.code = read;
        } else if (j.from == UpdFrom::Phone && (sum != upd_.md5 || j.md5 != upd_.md5)) {
            d.code = UpdCode::Md5;
            upd_spoil(upd_);
        } else if (memcmp(sha, upd_.st.sha, sizeof sha) != 0) {
            d.code = UpdCode::Signature;
            upd_spoil(upd_);
        } else if (!upd_.stored.empty()) {
            log_event("funeos: %s already stored, confirmed\n", upd_.stored.c_str());
            d.name = upd_name(upd_.stored);
        } else {
            std::string dst = upd_dst(upd_.st.version, "");
            d.code = upd_store(upd_.sig, sum, dst);
            if (d.code == UpdCode::Ok) {
                d.name = upd_name(dst);
                upd_.bad.clear();
            }
        }
        if (in && read == UpdCode::Busy && !quit_) {
            std::lock_guard<std::mutex> l(mu_);
            upds_.push_front(std::move(j));
            return;
        }
        if (d.code == UpdCode::Ok) {
            d.version = upd_.st.version;
            d.seq = upd_.st.seq;
            d.statement = statement_hash(upd_.sig);
        }
        upd_.active = false;
    }
    std::lock_guard<std::mutex> l(mu_);
    upd_done_[(size_t)j.from].push_back(d);
}

void ArtService::art_get(GetJob j)
{
    if (sync_) {
        get_job(j);
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        const std::string who = wide_names_.empty() ? std::string() : wide_who(j);
        auto name = std::find_if(wide_names_.begin(), wide_names_.end(),
                                 [&](const WideName& n) { return n.who == who && n.px == j.px; });
        const bool soon = !who.empty() && name != wide_names_.end();
        if (soon)
            wide_queue_locked(*name);
        if (!soon && (!held_ || area_get(j))) {
            bool bt = j.owner == GetOwner::Bt;
            wide_stop_ = true;
            if (!bt) {
                stop_ahead_locked();
                visible_idle_ = false;
            }
            j.at = mono_ns();
            (bt ? bt_gets_ : gets_).push_back(std::move(j));
            cv_.notify_one();
            return;
        }
        get_busy(j, soon);
    }
    wake();
}

bool ArtService::art_drop(uint32_t id, GetOwner owner)
{
    std::lock_guard<std::mutex> l(mu_);
    std::deque<GetJob>& q = owner == GetOwner::Bt ? bt_gets_ : gets_;
    auto it = std::find_if(q.begin(), q.end(), [&](const GetJob& j) { return j.id == id; });
    if (it == q.end())
        return false;
    q.erase(it);
    return true;
}

void ArtService::card_put(CardPut j)
{
    if (sync_) {
        put_job(j);
        return;
    }
    std::lock_guard<std::mutex> l(mu_);
    if (held_)
        return;
    puts_.push_back(std::move(j));
    cv_.notify_one();
}

void ArtService::put_job(CardPut& j)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (held_ || !writable_)
            return;
    }
    struct statvfs v {};
    uint64_t free_b = !card_root_.empty() && statvfs(card_root_.c_str(), &v) == 0 ? (uint64_t)v.f_bavail * v.f_frsize : 0;
    if (free_b < j.bytes.size() + kCardPutMargin || !j.put || !j.put(j.path, j.bytes))
        return;
    card_puts_++;
}

bool ArtService::take_started(uint32_t& id)
{
    std::lock_guard<std::mutex> l(mu_);
    if (gets_started_.empty())
        return false;
    id = gets_started_.front();
    gets_started_.pop_front();
    return true;
}

bool ArtService::take_get(GetOwner owner, GetDone& out)
{
    std::lock_guard<std::mutex> l(mu_);
    auto it = std::find_if(get_done_.begin(), get_done_.end(), [&](const GetDone& d) { return d.owner == owner; });
    if (it == get_done_.end())
        return false;
    out = std::move(*it);
    get_done_.erase(it);
    return true;
}

void ArtService::boot_logo(BootJob j)
{
    if (j.kind == BootJob::Convert)
        boot_stop_ = false;
    if (sync_) {
        boot_job(j);
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!held_ || !j.card()) {
            visible_locked();
            boots_.push_back(std::move(j));
            cv_.notify_one();
            return;
        }
        BootDone d;
        d.kind = j.kind;
        d.busy = true;
        d.path = j.path;
        boot_done_.push_back(std::move(d));
    }
    wake();
}

bool ArtService::take_boot(BootDone& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (boot_done_.empty())
        return false;
    out = std::move(boot_done_.front());
    boot_done_.pop_front();
    return true;
}

void ArtService::boot_job(BootJob& j)
{
    BootDone d;
    d.kind = j.kind;
    d.path = j.path;
    if (!j.card()) {
        d.ok = true;
        if (j.kind == BootJob::Keep)
            d.ok = bootlogo_keep(data_);
        else if (j.kind == BootJob::Drop)
            bootlogo_drop(data_);
        else if (j.kind == BootJob::Clear)
            bootlogo_clear(data_);
        else if (j.kind == BootJob::State)
            unlink((data_ + "/bootlogo.stock.tmp").c_str());
        d.st = bootlogo_state(data_);
    } else if (j.kind == BootJob::List) {
        std::string dir = card_root_ + "/Pictures";
        if (DIR* dp = opendir(dir.c_str())) {
            while (dirent* e = readdir(dp)) {
                std::string n = e->d_name;
                size_t dot = n.rfind('.');
                std::string ext = dot == std::string::npos ? "" : n.substr(dot + 1);
                for (char& ch : ext)
                    ch = (char)tolower((unsigned char)ch);
                struct stat st;
                if (n[0] == '.' || (ext != "jpg" && ext != "jpeg" && ext != "png") ||
                    stat((dir + "/" + n).c_str(), &st) != 0 || !S_ISREG(st.st_mode))
                    continue;
                d.names.push_back(n);
            }
            closedir(dp);
        }
        std::sort(d.names.begin(), d.names.end(), [](const std::string& a, const std::string& b) {
            return strcasecmp(a.c_str(), b.c_str()) < 0;
        });
        if (d.names.size() > kBootListMax)
            d.names.resize(kBootListMax);
    } else {
        int fd = ::open((card_root_ + "/Pictures/" + j.path).c_str(), O_RDONLY | O_CLOEXEC);
        BootLogoMade m;
        if (fd < 0)
            m.code = CoverCode::Bad;
        else if (!arena_ready())
            m.code = CoverCode::Memory;
        else
            m = bootlogo_convert(fd, data_, j.w, j.h, arena_, &boot_stop_);
        if (fd >= 0)
            ::close(fd);
        d.code = m.code;
        d.why = m.why;
        d.busy = m.code == CoverCode::Stopped && holding_.load();
        d.room = m.code == CoverCode::Stopped && !d.busy && !boot_stop_.load();
        if (m.code == CoverCode::Ok && !m.written)
            d.code = CoverCode::Bad;
        std::vector<uint8_t> b;
        ImageT<X888, Rows> dec;
        if (d.code == CoverCode::Ok) {
            if (read_file(data_ + "/bootlogo.jpg.tmp", b, 4u << 20) && arena_ready() &&
                decode_backdrop(b.data(), b.size(), j.w, j.h, arena_, dec, &d.why) == ArtStatus::Ok)
                d.img = Image::from_portrait(dec.mem.data(), dec.w, dec.h);
            else
                d.code = arena_.cap() ? CoverCode::Bad : CoverCode::Memory;
        }
        log_event("funeos: boot logo %s: %s%s%s\n", j.path.c_str(), d.code == CoverCode::Ok ? "converted" : "refused",
                  d.why.empty() ? "" : ", ", d.why.c_str());
    }
    std::lock_guard<std::mutex> l(mu_);
    boot_done_.push_back(std::move(d));
}

void ArtService::get_busy(const GetJob& j, bool soon)
{
    GetDone d;
    d.owner = j.owner;
    d.id = j.id;
    d.code = GetCode::Busy;
    d.soon = soon;
    d.px = j.px;
    if (j.snap && j.track < j.snap->tracks())
        d.track = j.snap->track(j.track).id;
    get_done_.push_back(std::move(d));
}

static ArtSource keyed(ArtSource s)
{
    s.id = s.id ? s.id : hash64(s.path + " " + std::to_string(s.off) + " " + std::to_string(s.len));
    return s;
}

std::vector<ArtSource> ArtService::track_sources(const Snapshot* s, uint32_t track, uint64_t* id)
{
    std::vector<ArtSource> srcs;
    if (!s || track >= s->tracks())
        return srcs;
    const LibTrack& t = s->track(track);
    if (id)
        *id = t.id;
    srcs = art_sources(*s, track, card_root_, board::kUserArea);
    if (t.album < s->albums()) {
        const LibAlbum& al = s->album(t.album);
        uint64_t key = al.art_kind ? 0 : album_key(*s, t.album);
        bool area = key && album_in_area(*s, t.album);
        uint32_t size = 0, mtime = 0;
        std::string path = key ? cover_store_path(store_dir(area), key) : std::string();
        bool found = key && stores(area).cover.meta_of(key, size, mtime);
        struct stat st;
        if (key && !found && !stores(area).cover.ready() && (area || !apart_) && stat(path.c_str(), &st) == 0) {
            size = (uint32_t)st.st_size;
            mtime = (uint32_t)st.st_mtime;
            found = size > 0;
        }
        if (found) {
            ArtSource a;
            a.path = std::move(path);
            a.len = size;
            a.kind = ArtKind::Jpeg;
            a.mtime = mtime;
            a.size = size;
            a.cid = store_art_id(a.path, a.mtime, a.size);
            srcs.push_back(a);
        }
    }
    return srcs;
}

void ArtService::get_job(GetJob& j)
{
    if (j.photo) {
        get_photo(j);
        return;
    }
    if (!j.file.empty() && j.owner == GetOwner::Link) {
        GetDone d;
        d.id = j.id;
        d.px = j.px;
        d.code = GetCode::NotFound;
        ArtSource a;
        a.path = j.file;
        a.size = j.size;
        a.mtime = j.mtime;
        int fd = j.size > 0 && j.size <= kGetFileMax ? ::open(a.path.c_str(), O_RDONLY | O_CLOEXEC) : -1;
        if (fd >= 0 && !stale(fd, a)) {
            d.jpg.bytes.resize((size_t)j.size);
            size_t got = 0;
            while (got < d.jpg.bytes.size()) {
                ssize_t r = ::pread(fd, d.jpg.bytes.data() + got, d.jpg.bytes.size() - got, (off_t)got);
                if (r <= 0 && !(r < 0 && errno == EINTR))
                    break;
                if (r > 0)
                    got += (size_t)r;
            }
            if (got == d.jpg.bytes.size()) {
                d.jpg.side = j.px;
                d.jpg.crc = crc32(d.jpg.bytes.data(), d.jpg.bytes.size());
                d.code = GetCode::Ok;
            } else {
                d.jpg = ArtJpeg();
            }
        }
        if (fd >= 0)
            ::close(fd);
        std::lock_guard<std::mutex> l(mu_);
        get_done_.push_back(std::move(d));
        return;
    }
    if (!arena_ready()) {
        std::lock_guard<std::mutex> l(mu_);
        get_busy(j);
        return;
    }
    GetDone d;
    d.owner = j.owner;
    d.id = j.id;
    d.px = j.px;
    d.code = GetCode::NotFound;
    std::vector<ArtSource> srcs;
    if (j.file.empty()) {
        srcs = track_sources(j.snap.get(), j.track, &d.track);
    } else {
        ArtSource a;
        a.path = j.file;
        a.len = (uint32_t)j.size;
        a.kind = ArtKind::Jpeg;
        a.size = j.size;
        a.mtime = j.mtime;
        srcs.push_back(a);
    }
    int64_t t0 = timing_ns();
    for (const ArtSource& a : srcs) {
        if (apart_ && !area_file(a.path))
            continue;
        int fd = ::open(a.path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            continue;
        if (stale(fd, a)) {
            ::close(fd);
            log_info("funeos: art get %016llx from %s: changed since the index\n", (unsigned long long)d.track,
                     a.path.c_str());
            continue;
        }
        uint64_t len = a.len;
        if (!len) {
            struct stat st;
            len = fstat(fd, &st) == 0 ? (uint64_t)st.st_size : 0;
        }
        std::string why;
        const ArtSource w = keyed(a);
        std::vector<uint8_t> made;
        d.jpg = ArtJpeg();
        if (wide_read(w, made)) {
            d.code = encode_art_mem(made.data(), made.size(), j.px, arena_, d.jpg, apart_ ? &quit_ : &holding_, &why);
        } else {
            bool over = std::any_of(wide_over_.begin(), wide_over_.end(), [&](const WideOver& o) {
                return o.of.id == w.id && o.of.mtime == w.mtime && o.of.size == w.size && o.px == j.px;
            });
            if (!over)
                d.code = encode_art(fd, a.off, len, a.kind, j.px, arena_, d.jpg, apart_ ? &quit_ : &holding_, &why,
                                    &over);
            encoded_++;
            if (over)
                wide_over(w, j.px);
            if (over && capped(w, CapFor::Get)) {
                d.code = GetCode::NotFound;
                why = "on the refused list";
            } else if (over) {
                wide_ask(w, j);
                d.code = GetCode::Busy;
                d.soon = true;
            }
        }
        d.cid = d.code == GetCode::Ok ? a.cid : 0;
        ::close(fd);
        if (d.code == GetCode::Ok)
            log_info("funeos: art get %016llx %d px from %s: %d px, %zu bytes, arena peak %zu KiB in %.1f ms\n",
                     (unsigned long long)d.track, j.px, a.path.c_str(), d.jpg.side, d.jpg.bytes.size(),
                     d.jpg.arena_peak >> 10, t0 ? ms(mono_ns() - t0) : 0.0);
        else
            log_info("funeos: art get %016llx from %s: %s\n", (unsigned long long)d.track, a.path.c_str(),
                     d.soon ? "made in parts later" : d.code == GetCode::Busy ? "held" : why.c_str());
        if (d.code != GetCode::NotFound)
            break;
    }
    std::lock_guard<std::mutex> l(mu_);
    if (d.code == GetCode::NotFound && !arena_.cap())
        get_busy(j);
    else
        get_done_.push_back(std::move(d));
}

std::string ArtService::wide_who(const GetJob& j)
{
    std::string of = j.file.empty() ? "" : j.file;
    if (of.empty() && j.snap && j.track < j.snap->tracks())
        of = std::to_string(j.snap->track(j.track).id);
    return of;
}

void ArtService::wide_queue_locked(const WideName& n)
{
    auto same = [&](const WideGet& w) { return w.src.id == n.src.id; };
    if (wide_fly_ == n.src.id || wide_.size() >= kWideMost || mono_ns() < n.at ||
        std::any_of(wide_.begin(), wide_.end(), same))
        return;
    const ArtSource& l = wide_left_.src;
    if (wide_left_.part && l.id == n.src.id && l.mtime == n.src.mtime && l.size == n.src.size) {
        wide_.push_front(std::move(wide_left_));
        wide_left_ = WideGet();
    } else {
        wide_.push_back({n.src, 0, -1, nullptr});
    }
    cv_.notify_one();
}

void ArtService::wide_over(const ArtSource& s, int px)
{
    auto at = [&](const WideOver& o) {
        return o.of.id == s.id && o.of.mtime == s.mtime && o.of.size == s.size && o.px == px;
    };
    if (std::none_of(wide_over_.begin(), wide_over_.end(), at))
        wide_over_.push_back({{s.id, s.mtime, s.size}, px});
    if (wide_over_.size() > kWideOver)
        wide_over_.pop_front();
}

void ArtService::wide_ask(const ArtSource& s, const GetJob& j)
{
    int64_t at = 0;
    for (const WideOver& o : wide_over_)
        at = o.of.id == s.id ? std::max(at, o.at) : at;
    std::lock_guard<std::mutex> l(mu_);
    wide_names_.push_back({wide_who(j), j.px, s, at});
    wide_queue_locked(wide_names_.back());
    if (wide_names_.size() > kWideOver)
        wide_names_.pop_front();
}

static std::string wide_path(const std::string& root, uint64_t id)
{
    char name[48];
    snprintf(name, sizeof name, "/get/%02x/%016llx.jpg", (unsigned)(id & 0xFF), (unsigned long long)id);
    return root + name;
}

bool ArtService::wide_read(const ArtSource& s, std::vector<uint8_t>& jpg) const
{
    for (const WideKept& k : wide_kept_)
        if (k.of.id == s.id && k.of.mtime == s.mtime && k.of.size == s.size) {
            jpg = k.jpg;
            return true;
        }
    std::vector<uint8_t> b;
    int64_t of[2];
    uint32_t crc;
    if (!read_file(wide_path(thumb_root(s), s.id), b, 1 << 20) || b.size() <= kWideHead ||
        memcmp(b.data(), kWideMagic, 8) != 0)
        return false;
    memcpy(of, b.data() + 8, sizeof of);
    memcpy(&crc, b.data() + 24, 4);
    if (of[0] != s.mtime || of[1] != s.size || crc != crc32(b.data() + kWideHead, b.size() - kWideHead))
        return false;
    jpg.assign(b.begin() + kWideHead, b.end());
    return true;
}

void ArtService::wide_write(const ArtSource& s, const std::vector<uint8_t>& jpg)
{
    const std::string &root = thumb_root(s), path = wide_path(root, s.id), tmp = root + "/tmp/get-" + base_of(path);
    const bool area = area_file(s.path);
    bool on = area && area_room();
    if (!area) {
        std::lock_guard<std::mutex> l(mu_);
        on = writable_ && !held_;
    }
    if (!on || !mkdirs(root + "/tmp") || !mkdirs(dir_of(path)))
        return;
    const int64_t of[2] = {s.mtime, s.size};
    const uint32_t crc = crc32(jpg.data(), jpg.size());
    std::vector<uint8_t> b(kWideHead + jpg.size());
    memcpy(b.data(), kWideMagic, 8);
    memcpy(b.data() + 8, of, sizeof of);
    memcpy(b.data() + 24, &crc, 4);
    memcpy(b.data() + kWideHead, jpg.data(), jpg.size());
    if (area)
        area_bytes_ += b.size();
    else
        batch_.wrote(b.size());
    if (persist_)
        persist_->write(path, std::move(b), tmp + ".tmp", 0644);
    else
        write_atomic(path, b.data(), b.size(), tmp + ".tmp", 0644);
    if (!area)
        batch_turn();
}

ArtService::WideGet ArtService::wide_take(bool area)
{
    auto fits = [&](const WideGet& w) { return !area || area_file(w.src.path); };
    auto it = std::find_if(wide_.begin(), wide_.end(), fits);
    WideGet w = std::move(*it);
    wide_.erase(it);
    wide_fly_ = w.src.id;
    wide_stop_ = wide_dropped_ = false;
    wide_left_.part.reset();
    for (WideGet& o : wide_)
        o.part.reset();
    if (!w.part)
        w.part = std::make_shared<WidePart>();
    return w;
}

void ArtService::wide_job(WideGet& w)
{
    WidePx& p = w.part->px;
    std::vector<uint8_t> jpg;
    std::string why;
    bool slow = false, read = false, done = true;
    ArtStatus st = ArtStatus::Io;
    int fd = arena_ready() ? ::open(w.src.path.c_str(), O_RDONLY | O_CLOEXEC) : -1;
    if (fd >= 0 && !stale(fd, w.src)) {
        struct stat fs;
        uint64_t len = w.src.len ? w.src.len : fstat(fd, &fs) == 0 ? (uint64_t)fs.st_size : 0;
        PixSink to{WidePx::put, &p, WidePx::start, nullptr, nullptr, &slow, 3, &w.part->keep};
        read = true;
        pledge_ = w.part->keep.on ? 0 : (size_t)kWidePx * kWidePx * to.each;
        st = decode_rows(fd, w.src.off, len, w.src.kind, kWidePx, kWidePx, arena_, to, &wide_stop_, &why);
        pledge_ = 0;
        arena_.reset();
        if (st == ArtStatus::Capped || st == ArtStatus::Failed)
            mark_capped(w.src, CapFor::Get, slow);
        else if (st == ArtStatus::Ok && !jpeg_of(p, arena_, jpg, &why))
            st = ArtStatus::Memory;
        arena_.reset();
    }
    if (fd >= 0)
        ::close(fd);
    if (st == ArtStatus::Ok) {
        wide_write(w.src, jpg);
        wide_kept_.push_back({{w.src.id, w.src.mtime, w.src.size}, std::move(jpg)});
        if (wide_kept_.size() > kWideMost)
            wide_kept_.pop_front();
    } else if (st == ArtStatus::Stopped || st == ArtStatus::Held) {
        done = false;
    } else if (read && (st == ArtStatus::Io || st == ArtStatus::Memory)) {
        int fails = 0;
        for (WideOver& o : wide_over_)
            fails = o.of.id == w.src.id ? std::max(fails, ++o.fails) : fails;
        done = fails >= kWideFails;
        if (done)
            slow_[(int)CapFor::Get].push_back({w.src.id, w.src.mtime, w.src.size});
    }
    int64_t at = 0;
    if (st == ArtStatus::Held) {
        int64_t wait = kWideHeldNs;
        for (const WideOver& o : wide_over_)
            wait = o.of.id == w.src.id ? std::max(wait, o.wait) : wait;
        at = mono_ns() + wait;
        for (WideOver& o : wide_over_)
            if (o.of.id == w.src.id) {
                o.at = at;
                o.wait = std::min(wait * 2, kWideHeldMost);
            }
    }
    if (st != ArtStatus::Stopped)
        log_event("funeos: art get %s, in parts: %s\n", w.src.path.c_str(),
                  st == ArtStatus::Ok ? "made" : why.empty() ? "not read" : why.c_str());
    std::lock_guard<std::mutex> l(mu_);
    wide_fly_ = 0;
    auto of = [&](const WideName& n) { return n.src.id == w.src.id; };
    if (done)
        wide_names_.erase(std::remove_if(wide_names_.begin(), wide_names_.end(), of), wide_names_.end());
    for (WideName& n : wide_names_)
        if (of(n) && st == ArtStatus::Held)
            n.at = at;
    if (st != ArtStatus::Stopped || quit_) {
        w.part.reset();
        return;
    }
    const BandKeep& k = w.part->keep;
    const bool gained = !wide_dropped_ && k.on && k.ran > w.ran;
    w.stops = gained ? 0 : w.stops + 1;
    if (wide_dropped_ || !k.on) {
        w.part.reset();
    } else {
        w.ran = std::max(w.ran, k.ran);
        log_info("funeos: art get %s, in parts: waits, %d of %d made\n", w.src.path.c_str(), k.ran, k.n);
    }
    if (w.stops <= kWideStops) {
        wide_.push_front(std::move(w));
        return;
    }
    w.stops = 0;
    wide_left_ = std::move(w);
}

static_assert(kTagLyricCap == kLrcCap);

void ArtService::lrc_cut_log(uint64_t id)
{
    if (lrc_cut_ids_.insert(id).second)
        fprintf(stderr, "funeos: lyrics %016llx pass the parse cap, the lines past it are dropped\n",
                (unsigned long long)id);
}

LyricsFound ArtService::lyrics_for(const Snapshot& s, uint32_t t, const std::string& beside, bool walk)
{
    LyricsFound found;
    uint64_t id = t < s.tracks() ? s.track(t).id : 0;
    auto take = [this, &found, id](const uint8_t* p, size_t n, LrcSource src) {
        std::vector<std::string> plain;
        bool cut = false;
        std::vector<LrcLine> lines = lrc_parse(p, n, &plain, &cut);
        if (cut)
            lrc_cut_log(id);
        if (!lines.empty()) {
            found = {std::move(lines), {}, src};
            return true;
        }
        if (found.source == LrcSource::None && !plain.empty())
            found = {{}, std::move(plain), src};
        return false;
    };
    std::vector<uint8_t> b;
    auto prov = [&found, &b] {
        lrc_prov(b.data(), b.size(), found.from, found.want);
        found.credit = lrc_credit(b.data(), b.size());
    };
    PathRec pr;
    if (t < s.tracks() && track_sub(s.track(t))) {
        const LibTrack& tr = s.track(t);
        LyricsBeside own = lyrics_beside(beside, walk, id);
        if (own.cut)
            lrc_cut_log(id);
        if (std::any_of(own.lines.begin(), own.lines.end(), [&tr](const LrcLine& l) {
                return l.ms >= tr.begin_ms && (tr.end_ms == 0 || l.ms < tr.end_ms);
            }))
            return {std::move(own.lines), {}, LrcSource::Beside, true};
        if (!own.plain.empty())
            found = {{}, std::move(own.plain), LrcSource::Beside, true};
        if (s.path(t, pr) &&
            read_file(lrc_store_path(store_dir(area_rel(pr.path)), track_key(pr.path, track_sub(tr))), b, kLrcCap))
            take(b.data(), b.size(), LrcSource::Store);
        if (found.source == LrcSource::Store)
            prov();
        return found;
    }
    LyricsBeside own = lyrics_beside(beside, walk, id);
    if (own.cut)
        lrc_cut_log(id);
    if (!own.lines.empty() || !own.plain.empty())
        found = {std::move(own.lines), std::move(own.plain), LrcSource::Beside};
    if (own.words || (walk && !found.lines.empty()))
        return found;
    if (t >= s.tracks() || !s.path(t, pr))
        return found;
    StoreIndex& ix = stores(area_rel(pr.path)).lrc;
    std::string kept = lrc_store_path(store_dir(area_rel(pr.path)), pr.path);
    uint64_t key = walk ? lrc_store_key(pr.path) : 0;
    bool known = walk && ix.ready(), has = !known || ix.has(key);
    if (known && has) {
        LyricsFound was = found;
        if (read_file(kept, b, kLrcCap) && take(b.data(), b.size(), LrcSource::Store)) {
            prov();
            if (found.from != FetchSrc::Netease || !unsearched(key))
                return found;
        }
        found = std::move(was);
    }
    std::string audio = media_path(card_root_, board::kUserArea, pr.path);
    int fd = ::open(audio.c_str(), O_RDONLY | O_CLOEXEC);
    struct stat st;
    std::vector<std::string> values;
    std::string isrc;
    if (fd >= 0 && walk)
        posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM);
    int err = EIO;
    if (fd >= 0 && fstat(fd, &st) == 0)
        values = read_lyrics(fd, (uint64_t)st.st_size, format_of(audio.c_str()), &isrc, &err);
    if (fd >= 0 && walk)
        posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
    if (fd >= 0)
        ::close(fd);
    bool hit = !found.lines.empty(), words = false;
    for (size_t i = 0; i < values.size() && !words; i++) {
        LyricsFound was = std::move(found);
        found = {{}, was.plain, was.source};
        bool lines = take((const uint8_t*)values[i].data(), values[i].size(), LrcSource::Tag);
        words = lines && lyric_words(found.lines);
        if (hit && !words)
            found = std::move(was);
        hit = hit || lines;
    }
    if (!hit && has && read_file(kept, b, kLrcCap))
        take(b.data(), b.size(), LrcSource::Store);
    if (found.source == LrcSource::Store)
        prov();
    found.isrc = std::move(isrc);
    found.unread = err != 0 && (found.source != LrcSource::Beside || found.lines.empty());
    return found;
}

LyricsFound ArtService::lyrics_for(const TrackView& v, bool* sink)
{
    LyricsFound found;
    if (sink)
        *sink = false;
    auto take = [&found](const std::string& path, bool own, bool* had) {
        std::vector<uint8_t> b;
        if (!read_file(path, b, kLrcCap))
            return false;
        if (had)
            *had = true;
        std::vector<std::string> plain;
        std::vector<LrcLine> lines = lrc_parse(b.data(), b.size(), &plain);
        bool timed = !lines.empty();
        if (!timed && (found.source != LrcSource::None || plain.empty()))
            return false;
        found = {std::move(lines), std::move(plain), LrcSource::Store};
        if (own)
            found.credit = lrc_credit(b.data(), b.size());
        return timed;
    };
    if (v.path.empty() || card_dir_.empty() || take(lrc_store_path(card_dir_, v.path), true, nullptr) ||
        v.service.empty())
        return found;
    take(lrc_store_path(card_dir_ + "/svcsink/" + v.service, v.path), false, sink);
    return found;
}

namespace {

std::vector<uint32_t> play_tracks(const Snapshot& s, const std::vector<uint64_t>& ids)
{
    std::unordered_map<uint64_t, uint32_t> at;
    at.reserve(ids.size());
    for (uint64_t id : ids)
        at.emplace(id, kNone);
    for (uint32_t i = 0; i < s.tracks(); i++) {
        auto it = at.find(s.track(i).id);
        if (it != at.end() && it->second == kNone)
            it->second = i;
    }
    std::vector<uint32_t> out;
    out.reserve(ids.size());
    for (uint64_t id : ids)
        out.push_back(at[id]);
    return out;
}

bool hand_copy(const std::string& path)
{
    std::vector<uint8_t> b;
    FetchSrc src = FetchSrc::None;
    bool ro = false;
    return read_file(path, b, kLrcCap) && lrc_prov(b.data(), b.size(), src, ro) && src == FetchSrc::Hand;
}

}

void ArtService::lrc_job(LrcJob& j)
{
    LrcDone d;
    d.kind = j.kind;
    d.id = j.id;
    d.by = j.by;
    d.fetch = j.fetch;
    if (!apart_ && ix_due())
        ix_step();
    take_plays();
    tag_take();
    if (j.wall) {
        today_ = fetch_day(j.wall);
        tabs().set_guess(j.guess);
    }
#if FD_SYNC
    if (j.in) {
        if (apart_) {
            stat_area();
            if (!tabs().on)
                tabs().open(area_dir_);
        }
        take_in(*j.in);
        j.in->took.done = true;
        lyric_done_++;
        wake();
        return;
    }
#endif
    if (j.kind == LrcJob::Skip) {
        skip_job(j, d);
        std::lock_guard<std::mutex> l(mu_);
        lrc_done_.push_back(std::move(d));
        lyric_done_++;
        return;
    }
    bool stale = j.fetch && !card_is(j.card);
    if (stale)
        d.code = LrcCode::Stale;
    if (apart_ && !stale && (j.fetch || j.kind == LrcJob::Put || j.kind == LrcJob::Del)) {
        stat_area();
        if (!tabs().on)
            tabs().open(area_dir_);
    }
    if (stale || ((j.kind == LrcJob::Read || j.kind == LrcJob::Mark) && !fetch_job(j, d))) {
        if (tabs().read_only())
            fetch_st_[apart_].ro = true;
        note_fill();
        std::lock_guard<std::mutex> l(mu_);
        lrc_done_.push_back(std::move(d));
        lyric_done_++;
        return;
    }
    if (j.kind == LrcJob::CoverPut) {
        d.code = cover_put(j);
        if (!apart_ && d.code == LrcCode::Ok)
            stat_card();
        note_fill();
        std::lock_guard<std::mutex> l(mu_);
        lrc_done_.push_back(std::move(d));
        lyric_done_++;
        return;
    }
    LrcCode doc = LrcCode::Ok;
    if (j.doc) {
        std::string raw(j.raw, '\0');
        if (!inflate_exact((const uint8_t*)j.data.data(), j.data.size(), (uint8_t*)raw.data(), raw.size()))
            doc = LrcCode::BadValue;
        else if (crc32(raw.data(), raw.size()) != j.crc)
            doc = LrcCode::Crc;
        else
            j.text = std::move(raw);
    }
    if (j.kind == LrcJob::Put) {
        lrc_prov_strip(j.text);
        if (j.src != FetchSrc::None && !j.text.empty())
            j.text = lrc_prov_line(j.src, false) + j.text;
        if (doc == LrcCode::Ok && j.text.size() > kLrcCap)
            doc = LrcCode::TooBig;
    }
    if (!j.rel.empty()) {
        bool area = area_rel(j.rel);
        std::string dir = store_dir(area);
        std::string path = lrc_store_path(dir, j.rel);
        uint64_t key = lrc_store_key(j.rel), was = 0;
        std::vector<uint8_t> b;
        d.asked.push_back(hash64(j.rel));
        d.offsets.push_back(0);
        if (j.kind == LrcJob::Put && doc != LrcCode::Ok) {
            d.code = doc;
        } else if (j.kind == LrcJob::Put) {
            d.same = read_file(path, b, kLrcCap) && b.size() == j.text.size() &&
                     std::equal(b.begin(), b.end(), j.text.begin(), [](uint8_t x, char y) { return x == (uint8_t)y; });
            bool landed = false;
            d.code = lrc_store_write(dir, j.rel, j.text, &was, nullptr, &landed);
            if (d.code == LrcCode::Ok || landed)
                phone_put(key, was, j.text.size(), kStoreNoTrack, j.snap.get(), area);
        } else if (j.kind == LrcJob::Del) {
            if (j.check && read_file(path, b, kLrcCap)) {
                std::vector<std::string> p;
                std::vector<LrcLine> l = lrc_parse(b.data(), b.size(), &p);
                if (lyrics_crc(l, p) != j.crc)
                    d.code = LrcCode::Crc;
            }
            if (d.code == LrcCode::Ok)
                d.code = lrc_store_del(dir, j.rel, &was);
            if (d.code == LrcCode::Ok)
                phone_del(key, was, area);
        }
        std::vector<std::string> plain;
        std::vector<LrcLine> lines;
        bool had = d.code == LrcCode::Ok && read_file(path, b, kLrcCap);
        if (had)
            lines = lrc_parse(b.data(), b.size(), &plain);
        d.flags.push_back({d.asked[0], lrc_have(lines, plain), had ? (int)lrc_level(lines) : -1, ""});
        if (j.kind == LrcJob::Get) {
            d.lines = std::move(lines);
            d.plain = std::move(plain);
            if (had)
                d.credit = lrc_credit(b.data(), b.size());
        }
    }
    const Snapshot* s = j.snap.get();
    LogProv lprov;
    lprov.by_kind = j.by;
    lprov.by = j.install;
    lprov.source = j.source;
    lprov.credit = j.credit;
    if (j.fetch && j.kind == LrcJob::Probe && s && !j.ids.empty())
        for (uint32_t t : play_tracks(*s, j.ids))
            if (t != kNone)
                d.hist.push_back(t);
    bool late = false, walk = j.looks > 0 && j.fetch && j.kind == LrcJob::Probe;
    if (walk) {
        seen_.open(j.seen, today_, mono_ns());
        if (j.forget)
            seen_.clear();
    }
    for (size_t i = 0; i < j.tracks.size(); i++) {
        if (walk && !late && walk_stop(j, d.flags.size()))
            break;
        d.went = i + 1;
        uint32_t t = j.tracks[i];
        if (!s || t >= s->tracks())
            continue;
        uint64_t id = s->track(t).id;
        int32_t off = i < j.offsets.size() ? j.offsets[i] : 0;
        d.asked.push_back(id);
        d.offsets.push_back(off);
        if (late)
            continue;
        PathRec pr;
        const LibTrack& tr = s->track(t);
        bool write = j.kind == LrcJob::Put || j.kind == LrcJob::Del || j.kind == LrcJob::PutIfAbsent;
        if (!s->path(t, pr)) {
            d.code = LrcCode::BadValue;
            continue;
        }
        if (j.kind == LrcJob::Put && doc != LrcCode::Ok) {
            d.code = doc;
            continue;
        }
        std::string rel = track_key(pr.path, track_sub(tr));
        uint64_t key = lrc_store_key(rel), was = 0;
        tag_now(key, d);
        if (j.kind == LrcJob::Probe && tag_late(j, key)) {
            late = true;
            continue;
        }
        if ((j.kind == LrcJob::Put || j.kind == LrcJob::PutIfAbsent) && tag_late(j, key)) {
            d.code = LrcCode::Stale;
            continue;
        }
        std::string beside = lrc_path(media_path(card_root_, board::kUserArea, pr.path));
        StoreIndex& ix = stores(area_rel(rel)).lrc;
        bool keep = walk && ix.ready();
        uint32_t seen = keep ? LrcSeen::hash(pr, id, ix.size_of(key)) : 0;
        if (keep && seen_skip(seen, key, beside, j.guess))
            continue;
        LyricsFound f;
        auto cut = [&f, &tr](int64_t ms) {
            std::vector<LrcLine> l = lyrics_shift(f.lines, ms);
            return f.span ? lyrics_span(l, tr.begin_ms, tr.end_ms) : l;
        };
        if (j.kind == LrcJob::Del && j.check) {
            f = lyrics_for(*s, t, lrc_path(media_path(card_root_, board::kUserArea, pr.path)));
            if (f.source == LrcSource::Beside || f.source == LrcSource::Tag)
                d.code = LrcCode::Own;
            else if (f.source == LrcSource::Store && lyrics_crc(cut(off), f.plain) != j.crc)
                d.code = LrcCode::Crc;
        }
        bool area = area_rel(rel);
        std::string dir = store_dir(area);
        if (j.kind == LrcJob::Put) {
            std::vector<uint8_t> had;
            d.same = read_file(lrc_store_path(dir, rel), had, kLrcCap) && had.size() == j.text.size() &&
                     std::equal(had.begin(), had.end(), j.text.begin(),
                                [](uint8_t a, char b) { return a == (uint8_t)b; });
            bool landed = false;
            d.code = lrc_store_write(dir, rel, j.text, &was, nullptr, &landed);
            if (d.code == LrcCode::Ok || landed)
                phone_put(key, was, j.text.size(), t, s, area);
            if ((d.code == LrcCode::Ok || landed) && !d.same)
                lrc_put(rel, j.text, lprov);
        } else if (j.kind == LrcJob::Del && d.code == LrcCode::Ok) {
            d.code = lrc_store_del(dir, rel, &was);
            if (d.code == LrcCode::Ok)
                phone_del(key, was, area);
            uint64_t card = log_card(area), lk = lrc_store_key(log_rel(rel));
            LogRec cur;
            LogEntry le;
            if (d.code == LrcCode::Ok && card &&
                (was || (log_->find(card, LogKind::Lyric, lk, cur) && !cur.tomb && log_parse(cur.entry, le) &&
                         !(le.item.flags & kLogGone)))) {
                LogItem it;
                it.flags = kLogGone;
                it.name = log_rel(rel);
                log_->change(card, LogKind::Lyric, lk, it, lprov);
            }
        } else if (j.kind == LrcJob::PutIfAbsent) {
            d.code = unit_put(j, *s, t, pr);
        }
        if (write && d.code != LrcCode::Ok)
            continue;
        f = lyrics_for(*s, t, beside, walk);
        std::vector<LrcLine> base = cut(0);
        LrcHave have = lrc_have(base, f.plain);
        bool again = j.fetch && have == LrcHave::Synced && f.source == LrcSource::Store &&
                     f.from == FetchSrc::Netease && unsearched(key);
        if (keep && !f.unread)
            seen_.put(seen, lrc_wanted(have, f.from, again)  ? LrcSeenAs::Open
                            : f.source == LrcSource::Beside ? LrcSeenAs::Beside
                                                             : LrcSeenAs::Own);
        bool sums = !j.fetch && have != LrcHave::None;
        d.flags.push_back({id, have, f.source == LrcSource::Store ? (int)lrc_level(f.lines) : -1, f.isrc, f.from,
                           f.want, again, sums ? lyrics_crc(base, f.plain) : 0,
                           sums ? lyrics_crc_full(base, f.plain) : 0});
        if (j.fetch && j.kind == LrcJob::Probe && (!walk || lrc_wanted(have, f.from, again)))
            fetch_recs((uint8_t)FetchKind::Lyrics, key, (uint32_t)d.flags.size() - 1, d);
        if (j.fetch && j.kind == LrcJob::Probe && j.namer)
            j.namer->name(*s, t, d.flags.back());
        if (j.kind == LrcJob::Get) {
            d.lines = off ? cut(off) : std::move(base);
            d.plain = std::move(f.plain);
            d.credit = std::move(f.credit);
        }
    }
    bool walked = walk && !late && j.walk_end && d.went == j.tracks.size();
    if (walk && !late && (walked || seen_.due(mono_ns())))
        seen_.save(walked && j.walk_whole, today_, mono_ns());
    if (late) {
        d.code = LrcCode::Stale;
        d.flags.clear();
        d.recs.clear();
        d.of.clear();
    }
    for (size_t i = 0; !late && j.fetch && j.kind == LrcJob::Probe && i < j.asks.size(); i++)
        ask_state(j.asks[i], (uint32_t)(d.flags.size() + i), d);
    if (!apart_ && (j.kind == LrcJob::Put || j.kind == LrcJob::PutIfAbsent) && d.code == LrcCode::Ok)
        stat_card();
    note_fill();
    std::lock_guard<std::mutex> l(mu_);
    lrc_done_.push_back(std::move(d));
    lyric_done_++;
}

bool ArtService::fetch_job(LrcJob& j, LrcDone& d)
{
    const Snapshot* s = j.snap.get();
    bool lyr = j.item == FetchKind::Lyrics;
    uint64_t key = !lyr ? j.key : s && !j.tracks.empty() ? track_store_key(*s, j.tracks[0]) : 0;
    uint8_t lk = (uint8_t)j.item;
    if (!key || !tabs().on) {
        d.code = LrcCode::Busy;
        return false;
    }
    if (lyr)
        tag_now(key, d);
    bool rec = today_ >= 0 && !fetch_stopped(apart_) && (!apart_ || fetch_room(true) == FetchRoom::Room);
    if (j.kind == LrcJob::Mark) {
        FetchRec m;
        if (j.again) {
            FetchRec row;
            if (rec && tabs().kept.get(lk, key, 0, row) && !(row.flags & kKeptSearched)) {
                row.flags |= kKeptSearched;
                tabs().kept.put(row, today_);
            }
            return false;
        }
        bool had = tabs().marks.get(lk, key, 0, m), miss = had && (m.flags & kMarkMiss);
        uint8_t step = miss && !j.sure ? (uint8_t)std::min<int>(m.step + 1, kFetchStepLast) : 0;
        uint8_t kept = !had ? 0 : (uint8_t)(j.sure ? m.flags & ~kMarkMiss : m.flags);
        if (rec)
            tabs().marks.put(
                {key, 0, lk, 0, (uint8_t)(kept | (j.sure ? kMarkSure : kMarkMiss)), step, (uint16_t)today_}, today_);
        return false;
    }
    std::string text;
    bool ro = false;
    d.read = j.reader ? j.reader->read(j.status, j.data, text, ro) : FetchVerdict::Empty;
    std::string().swap(j.data);
    if (d.read == FetchVerdict::Text && lyr) {
        j.kind = d.kind = LrcJob::PutIfAbsent;
        j.text = std::move(text);
        j.ro = ro;
        return true;
    }
    uint8_t flags = d.read == FetchVerdict::Empty          ? kReqEmpty
                    : d.read == FetchVerdict::Instrumental ? kReqEmpty | kReqInstrumental
                    : d.read == FetchVerdict::Rejected     ? kReqRejected
                                                           : 0;
    if (flags && j.req && rec)
        tabs().reqs.put({key, j.req, lk, (uint8_t)j.src, flags, 0, (uint16_t)today_}, today_);
    return false;
}

void ArtService::fetch_recs(uint8_t lk, uint64_t key, uint32_t at, LrcDone& d)
{
    if (!tabs().on)
        return;
    FetchRec m;
    if (tabs().marks.get(lk, key, 0, m)) {
        d.recs.push_back(m);
        d.of.push_back(at);
    }
    std::vector<FetchRec> got;
    tabs().reqs.range(lk, key, got);
    for (const FetchRec& r : got)
        if (!tabs().reqs.expired(r, today_)) {
            d.recs.push_back(r);
            d.of.push_back(at);
        }
}

bool ArtService::unit_unsure(uint64_t key)
{
    const ArtistEntry *src = art().source(key), *art = art_entry(key);
    FetchRec m;
    std::string deezer = std::string("unit:") + fetch_src_name(FetchSrc::Deezer);
    auto loose = [&](const ArtistEntry* e) {
        return !e || (unit_source(e->source) && (e->mbid.empty() || e->source == deezer));
    };
    return tabs().on && (art || src) && loose(art) && loose(src) &&
           !(tabs().marks.get((uint8_t)FetchKind::Artist, key, 0, m) && (m.flags & kMarkSure));
}

bool ArtService::unsearched(uint64_t key)
{
    FetchRec row;
    return tabs().kept.get((uint8_t)FetchKind::Lyrics, key, 0, row) && !(row.flags & kKeptSearched);
}

bool ArtService::walk_stop(const LrcJob& j, size_t looks)
{
    bool cut = apart_ ? quit_.load() || !holding_.load() || ack_.load() != gen_.load() : holding_.load();
    return looks >= j.looks || cut || (j.walk_lit && !lit_.load());
}

bool ArtService::seen_skip(uint32_t h, uint64_t key, const std::string& beside, bool guess)
{
    LrcSeenAs as = seen_.get(h);
    struct stat st;
    if (as == LrcSeenAs::Beside) {
        for (int k = 0; k < kLyricExts; k++)
            if (stat(lyric_path(beside, k).c_str(), &st) == 0 && st.st_size > 0)
                return true;
        return false;
    }
    FetchRec m;
    return as == LrcSeenAs::Own ||
           (as == LrcSeenAs::Open && tabs().on && tabs().marks.get((uint8_t)FetchKind::Lyrics, key, 0, m) &&
            fetch_mark_live(m, today_, guess, true, false));
}

void ArtService::ask_state(const FetchRec& a, uint32_t at, LrcDone& d)
{
    int8_t h = 0;
    if (a.kind == (uint8_t)FetchKind::Cover) {
        bool has = (!apart_ && st_[0].cover.has(a.key)) || (sets() > 1 && st_[1].cover.has(a.key));
        h = !covers_ready() ? -1 : has ? 1 : 0;
    } else {
        PushCode g = artists_ ? walk_gate() : PushCode::Failed;
        int ub = g == PushCode::Ok ? art().unit_block(a.key) : 0;
        int sb = g == PushCode::Ok ? art().svc_block(a.key) : 0;
        if (g == PushCode::Ok)
            publish_read();
        if (g != PushCode::Ok)
            h = g == PushCode::Busy ? -1 : 1;
        else if (art().drawn(a.key).key || art().source(a.key) || sb > 0 || ub > 0)
            h = !sb && !ub && unit_unsure(a.key) ? 2 : 1;
        else
            h = ub < 0 || sb < 0 ? -1 : 0;
    }
    d.holds.push_back(h);
    if (!h)
        fetch_recs(a.kind, a.key, at, d);
}

uint64_t ArtService::track_store_key(const Snapshot& s, uint32_t t, bool* area)
{
    PathRec pr;
    if (t >= s.tracks() || !s.path(t, pr))
        return 0;
    if (area)
        *area = area_rel(pr.path);
    return lrc_store_key(track_key(pr.path, track_sub(s.track(t))));
}

bool ArtService::card_is(const std::string& key)
{
    if (apart_)
        return key == kFetchArea;
    std::lock_guard<std::mutex> l(mu_);
    return !key.empty() && key == fetch_card_;
}

LrcCode ArtService::unit_put(const LrcJob& j, const Snapshot& s, uint32_t t, const PathRec& pr)
{
    if (!card_is(j.card) || !tabs().on)
        return LrcCode::Stale;
    if (fetch_stopped(apart_) || tabs().read_only())
        return LrcCode::ReadOnly;
    bool area = area_rel(pr.path);
    if (!stores_ready(area))
        return LrcCode::Busy;
    if (fetch_room(area) != FetchRoom::Room)
        return LrcCode::NoSpace;
    std::string body = j.text;
    lrc_prov_strip(body);
    std::vector<std::string> plain;
    bool cut = false;
    std::vector<LrcLine> lines = lrc_parse((const uint8_t*)body.data(), body.size(), &plain, &cut);
    if (!cut && lines.empty() && plain.empty())
        return LrcCode::BadValue;
    const LibTrack& tr = s.track(t);
    Stores& ss = stores(area);
    std::string dir = store_dir(area);
    std::string rel = track_key(pr.path, track_sub(tr)), path = lrc_store_path(dir, rel);
    uint64_t key = lrc_store_key(rel);
    uint8_t lk = (uint8_t)FetchKind::Lyrics;
    if (cut) {
        if (today_ >= 0)
            tabs().reqs.put({key, j.req, lk, (uint8_t)j.src, kReqRejected, 0, (uint16_t)today_}, today_);
        return LrcCode::TooBig;
    }
    LyricsFound f = lyrics_for(s, t, lrc_path(media_path(card_root_, board::kUserArea, pr.path)));
    LrcHave have = lrc_have(f.lines, f.plain);
    FetchRec row;
    bool mine = f.source == LrcSource::Store && tabs().kept.get(lk, key, 0, row) &&
                (!apart_ || row.src == (uint8_t)f.from);
    bool again = have == LrcHave::Synced && f.from == FetchSrc::Netease && j.src == FetchSrc::Lrclib &&
                 !(row.flags & kKeptSearched);
    if (have != LrcHave::None && !((have == LrcHave::Plain || again) && mine && !lines.empty()))
        return LrcCode::Synced;
    std::string text = lrc_prov_line(j.src, j.ro) + body;
    struct stat st;
    uint64_t was = stat(path.c_str(), &st) == 0 ? (uint64_t)st.st_size : 0;
    uint64_t cap = lrc_cap(area), add = text.size() > was ? text.size() - was : 0;
    if (apart_ ? ss.lrc.bytes() + add > cap : !store_room(ss.lrc, ss.lrc_cut, cap, key, add, &s))
        return LrcCode::NoSpace;
    bool landed = false;
    LrcCode c = lrc_store_write(dir, rel, text, &was, nullptr, &landed);
    uint16_t day = (uint16_t)std::max(today_, 0);
    bool logged = c == LrcCode::Ok || landed;
    if (logged)
        ss.lrc.add(key, was, text.size(), t);
    if (c == LrcCode::Ok) {
        FetchRec got;
        uint8_t flags = (uint8_t)((j.ro ? kKeptRo : 0) | (j.searched ? kKeptSearched : 0));
        if (!tabs().kept.put({key, j.req, lk, (uint8_t)j.src, flags, 0, day}, today_) &&
            !tabs().kept.get(lk, key, 0, got)) {
            if (unlink(path.c_str()) == 0 || errno == ENOENT) {
                ss.lrc.remove(key, text.size());
                logged = false;
            } else if (errno == EROFS) {
                fetch_st_[apart_].ro = true;
            }
            c = tabs().read_only() ? LrcCode::ReadOnly : LrcCode::WriteError;
        } else {
            tabs().marks.drop(lk, key, 0);
            if (!apart_ && plays_snap_ && j.snap != plays_snap_)
                rename_all();
        }
    } else if (c == LrcCode::TooBig && today_ >= 0) {
        tabs().reqs.put({key, j.req, lk, (uint8_t)j.src, kReqRejected, 0, day}, today_);
    } else if (c == LrcCode::ReadOnly) {
        fetch_st_[apart_].ro = true;
    }
    if (logged) {
        LogProv pv;
        pv.by_kind = LogBy::Service;
        pv.source = fetch_src_name(j.src);
        lrc_put(rel, text, pv);
    }
    if (tabs().read_only())
        fetch_st_[apart_].ro = true;
    return c;
}

void ArtService::phone_put(uint64_t key, uint64_t was, uint64_t now, uint32_t t, const Snapshot* s, bool area)
{
    uint8_t lk = (uint8_t)FetchKind::Lyrics;
    Stores& ss = stores(area);
    ss.lrc.add(key, was, now, t);
    FetchRec row;
    if (tabs().kept.get(lk, key, 0, row))
        tabs().kept.drop(lk, key, 0);
    if (ss.lrc.ready())
        store_room(ss.lrc, ss.lrc_cut, lrc_cap(area), key, 0, s);
}

void ArtService::phone_del(uint64_t key, uint64_t was, bool area)
{
    uint8_t lk = (uint8_t)FetchKind::Lyrics;
    stores(area).lrc.remove(key, was);
    FetchRec row;
    if (!tabs().kept.get(lk, key, 0, row)) {
        if (area && was && tabs().on && today_ >= 0)
            tabs().marks.put({key, 0, lk, 0, kMarkMiss, kFetchStepLast, (uint16_t)today_}, today_);
        return;
    }
    tabs().kept.drop(lk, key, 0);
    if (today_ >= 0)
        tabs().reqs.put({key, row.req, lk, row.src, kReqRejected, 0, (uint16_t)today_}, today_);
}

LrcCode ArtService::cover_put(LrcJob& j)
{
    const Snapshot* s = j.snap.get();
    if (!card_is(j.card) || !tabs().on)
        return LrcCode::Stale;
    if (!s || j.album >= s->albums() || j.data.empty())
        return LrcCode::BadValue;
    if (fetch_stopped(apart_) || tabs().read_only())
        return LrcCode::ReadOnly;
    bool area = album_in_area(*s, j.album);
    if (!stores_ready(area) || !arena_ready())
        return LrcCode::Busy;
    if (fetch_room(area) != FetchRoom::Room)
        return LrcCode::NoSpace;
    Stores& ss = stores(area);
    uint64_t key = album_key(*s, j.album), size = j.data.size();
    if (s->album(j.album).art_kind || ss.cover.has(key))
        return LrcCode::Synced;
    uint8_t ck = (uint8_t)FetchKind::Cover;
    auto reject = [&] {
        if (today_ >= 0)
            tabs().reqs.put({key, j.req, ck, (uint8_t)j.src, kReqRejected, 0, (uint16_t)today_}, today_);
    };
    if (size > kCoverMaxBytes) {
        reject();
        return LrcCode::TooBig;
    }
    JpegInfo info;
    if (!jpeg_check((const uint8_t*)j.data.data(), j.data.size(), arena_, info)) {
        reject();
        return LrcCode::BadValue;
    }
    uint64_t cap = cover_cap(area);
    if (apart_ ? ss.cover.bytes() + size > cap : !store_room(ss.cover, ss.cover_cut, cap, key, size, s))
        return LrcCode::NoSpace;
    std::string path = cover_store_path(store_dir(area), key);
    uint32_t crc = info.crc, mtime = 0;
    if (LrcCode c = cover_write(path, j.data, crc, mtime); c != LrcCode::Ok)
        return c;
    std::string().swap(j.data);
    ss.cover.add(key, 0, size, j.album, mtime);
    FetchRec got;
    if (!tabs().kept.put({key, j.req, ck, (uint8_t)j.src, 0, 0, (uint16_t)std::max(today_, 0)}, today_) &&
        !tabs().kept.get(ck, key, 0, got)) {
        if (unlink(path.c_str()) == 0 || errno == ENOENT)
            ss.cover.remove(key, size);
        else if (errno == EROFS)
            fetch_st_[apart_].ro = true;
        return tabs().read_only() ? LrcCode::ReadOnly : LrcCode::WriteError;
    }
    tabs().marks.drop(ck, key, 0);
    if (tabs().read_only())
        fetch_st_[apart_].ro = true;
    if (!apart_ && plays_snap_ && j.snap != plays_snap_)
        rename_all();
    if (uint64_t card = log_card(area))
        log_cover(card, log_rel(album_name(*s, j.album)), size, mtime, crc, fetch_src_name(j.src));
    cover_note(key, (uint32_t)size, mtime, area);
    return LrcCode::Ok;
}

LrcCode ArtService::cover_write(const std::string& path, const std::string& bytes, uint32_t crc, uint32_t& mtime)
{
    const std::string part = path + ".part";
    errno = 0;
    if (!mkdirs(dir_of(path)) || !write_atomic(part, bytes.data(), bytes.size())) {
        int err = errno;
        unlink(part.c_str());
        if (err == EROFS)
            fetch_st_[apart_].ro = true;
        return err == EROFS ? LrcCode::ReadOnly : err == ENOSPC ? LrcCode::NoSpace : LrcCode::WriteError;
    }
    struct stat st;
    timespec at[2] = {{time(nullptr) & ~(time_t)1, 0}, {}};
    at[0].tv_sec += (uint32_t)at[0].tv_sec == mtime ? 2 : 0;
    at[1] = at[0];
    int fd = ::open(part.c_str(), O_RDONLY | O_CLOEXEC);
    JpegInfo info;
    bool opened = fd >= 0 && futimens(fd, at) == 0 && fstat(fd, &st) == 0;
    bool same = opened && jpeg_check(fd, 0, 0, arena_, info) && info.size == bytes.size() && info.crc == crc &&
                fsync(fd) == 0;
    if (fd >= 0)
        ::close(fd);
    if (!same || rename_sync(part.c_str(), path.c_str()) != 0) {
        unlink(part.c_str());
        return LrcCode::WriteError;
    }
    fsync_dir(dir_of(path));
    mtime = (uint32_t)st.st_mtime;
    return LrcCode::Ok;
}

void ArtService::cover_forget(const std::string& path, uint32_t mtime, uint32_t size, bool area)
{
    uint64_t id = store_art_id(path, mtime, size);
    for (int px : kThumbSizes)
        if (const std::string& at = area ? area_thumbs_ : root_; unlink_thumb(at, px, id))
            fsync_dir(dir_of(thumb_path(at, px, id)));
}

bool ArtService::store_room(StoreIndex& ix, StoreCut& c, uint64_t cap, uint64_t keep, uint64_t add, const Snapshot* s)
{
    if (add > cap)
        return false;
    while (ix.bytes() + add > cap)
        if (!evict_one(ix, c, keep, s))
            return false;
    return true;
}

bool ArtService::evict_one(StoreIndex& ix, StoreCut& c, uint64_t keep, const Snapshot* js)
{
    uint64_t key = 0;
    while (named_ok_ && ix.orphan(c.at, key)) {
        if (key != keep && !(c.kind == FetchKind::Lyrics && key == playing_lrc_) && evict_key(ix, c.kind, key))
            return true;
        c.at++;
    }
    const Snapshot* sp = plays_snap_ ? plays_snap_.get() : js;
    if (!sp)
        return false;
    const Snapshot& s = *sp;
    bool albums = c.kind == FetchKind::Cover;
    uint32_t n = albums ? s.albums() : s.tracks();
    if (!c.ok) {
        std::vector<uint64_t> ids = plays_;
        ids.push_back(playing_);
        std::vector<uint32_t> at = play_tracks(s, ids);
        auto ord = [&](uint32_t t) { return albums && t != kNone ? s.track(t).album : t; };
        c.playing = ord(at.back());
        c.hist.clear();
        for (size_t i = 0; i + 1 < at.size(); i++)
            if (at[i] != kNone)
                c.hist.push_back({ord(at[i]), (uint32_t)i});
        std::sort(c.hist.begin(), c.hist.end());
        c.ok = true;
    }
    auto pos = [&c](uint32_t t) {
        auto it = std::lower_bound(c.hist.begin(), c.hist.end(), std::make_pair(t, 0u));
        return it != c.hist.end() && it->first == t ? (int64_t)it->second : (int64_t)-1;
    };
    for (int64_t* cur : {&c.t, &c.h}) {
        bool hist = cur == &c.h;
        while (*cur > 0) {
            int64_t best = -1;
            size_t bi = 0;
            for (size_t i = 0; i < ix.files(); i++) {
                uint32_t t = ix.track(i);
                if (t >= n)
                    continue;
                int64_t v = hist ? pos(t) : (int64_t)t;
                if (v >= *cur || v <= best || (!hist && pos(t) >= 0))
                    continue;
                best = v;
                bi = i;
            }
            *cur = std::max<int64_t>(best, 0);
            if (best < 0)
                break;
            uint64_t k = ix.key(bi);
            if (k != keep && ix.track(bi) != c.playing && evict_key(ix, c.kind, k))
                return true;
        }
    }
    return false;
}

bool ArtService::evict_key(StoreIndex& ix, FetchKind kind, uint64_t key, bool evicted)
{
    std::string path = ix.path(key);
    struct stat st;
    uint32_t size = 0, mtime = 0;
    bool meta = ix.meta_of(key, size, mtime);
    uint64_t was = meta ? size : (stat(path.c_str(), &st) == 0 ? (uint64_t)st.st_size : 0);
    if (unlink(path.c_str()) != 0 && errno != ENOENT) {
        if (errno == EROFS)
            fetch_st_[apart_].ro = true;
        return false;
    }
    if (!evicted)
        fsync_dir(dir_of(path));
    bool area = &ix == &st_[1].lrc || &ix == &st_[1].cover;
    if (kind == FetchKind::Cover) {
        cover_forget(path, mtime, size, area);
        cover_note(key, 0, 0, area);
    }
    if (uint64_t card = log_card(area))
        if (uint64_t lk = store_log_key(ix, kind, key, card, area))
            log_->here(card, kind == FetchKind::Lyrics ? LogKind::Lyric : LogKind::Cover, lk, false);
    ix.remove(key, was);
    uint8_t k = (uint8_t)kind;
    FetchRec row, m;
    if (!tabs().kept.get(k, key, 0, row))
        return true;
    tabs().kept.drop(k, key, 0);
    if (!evicted)
        return true;
    bool had = tabs().marks.get(k, key, 0, m);
    uint16_t day = had ? m.day : (uint16_t)std::max(today_, 0);
    tabs().marks.put({key, 0, k, 0, (uint8_t)((had ? m.flags : 0) | kMarkEvicted), had ? m.step : (uint8_t)0, day},
                     today_);
    return true;
}

void ArtService::skip_job(const LrcJob& j, LrcDone& d)
{
    const Snapshot* s = j.snap.get();
    if (!j.card.empty() && !card_is(j.card)) {
        d.code = LrcCode::Stale;
        return;
    }
    if (!tabs().on || !s) {
        d.code = LrcCode::Busy;
        return;
    }
    uint8_t lk = (uint8_t)FetchKind::Lyrics;
    auto key_of = [&](const FetchRec& r) { return r.kind == lk ? track_store_key(*s, (uint32_t)r.key) : r.key; };
    for (const FetchRec& g : j.gives) {
        if (today_ < 0 || fetch_stopped())
            break;
        FetchRec r = g;
        r.key = key_of(g);
        r.flags = kReqEmpty | kReqPhone;
        if (!r.key)
            continue;
        FetchRec had;
        bool own = tabs().reqs.get(r.kind, r.key, r.req, had) && (had.flags & kReqInstrumental) &&
                   !tabs().reqs.expired(had, today_);
        if (!own && !tabs().reqs.put(r, today_))
            break;
        d.taken++;
    }
    if (today_ < 0)
        return;
    auto on_card = [](const std::string& path) {
        struct stat st;
        return stat(path.c_str(), &st) == 0 || errno != ENOENT;
    };
    auto stored = [&](const FetchRec& a, uint64_t key) {
        if (a.kind == (uint8_t)FetchKind::Cover)
            return on_card(cover_store_path(store_dir(false), key)) ||
                   (sets() > 1 && on_card(cover_store_path(store_dir(true), key)));
        if (a.kind != lk)
            return true;
        uint32_t t = (uint32_t)a.key;
        PathRec pr;
        return t < s->tracks() && s->path(t, pr) &&
               on_card(lrc_store_path(store_dir(area_rel(pr.path)), track_key(pr.path, track_sub(s->track(t)))));
    };
    std::vector<FetchRec> got;
    for (size_t i = 0; i < j.asks.size(); i++) {
        uint64_t k = key_of(j.asks[i]);
        if (!k)
            continue;
        uint8_t kind = j.asks[i].kind;
        if (kind == lk)
            tag_now(k, d);
        tabs().reqs.range(kind, k, got);
        for (const FetchRec& r : got) {
            bool shared = (r.flags & kReqEmpty) && !(r.flags & (kReqPhone | kReqRejected));
            if (shared && !tabs().reqs.expired(r, today_)) {
                d.recs.push_back(r);
                d.of.push_back((uint32_t)i);
            }
        }
        FetchRec row;
        if (tabs().kept.get(kind, k, 0, row) && !(row.flags & kKeptRo) && today_ - (int)row.day < kFetchSkipDays &&
            stored(j.asks[i], k)) {
            d.recs.push_back(row);
            d.of.push_back((uint32_t)i);
        }
    }
}

void ArtService::take_plays()
{
    std::shared_ptr<const Snapshot> snap;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!plays_new_)
            return;
        plays_new_ = false;
        plays_.swap(plays_in_);
        plays_in_.clear();
        playing_ = playing_in_;
        playing_lrc_ = playing_lrc_in_;
        snap = std::move(plays_snap_in_);
    }
    if (snap != plays_snap_) {
        plays_snap_ = std::move(snap);
        rename_all();
        naming_ = plays_snap_ && all_ready();
        note_fill();
    }
    for (int i = 0; i < sets(); i++) {
        for (StoreCut* c : {&st_[i].lrc_cut, &st_[i].cover_cut}) {
            c->ok = false;
            c->at = 0;
            c->h = (int64_t)plays_.size();
        }
        st_[i].lrc_cut.t = plays_snap_ ? (int64_t)plays_snap_->tracks() : 0;
        st_[i].cover_cut.t = plays_snap_ ? (int64_t)plays_snap_->albums() : 0;
    }
}

void ArtService::rename_all()
{
    naming_ = true;
    named_ok_ = false;
    name_at_ = 0;
    for (int i = 0; i < sets(); i++) {
        st_[i].lrc.unname();
        st_[i].cover.unname();
    }
}

bool ArtService::album_in_area(const Snapshot& s, uint32_t album)
{
    return *board::kUserArea && album_area(s, album);
}

bool ArtService::ix_walking() const
{
    for (int i = 0; i < sets(); i++)
        if (st_[i].lrc.walking() || st_[i].cover.walking())
            return true;
    return false;
}

bool ArtService::shown_asked_locked() const
{
    bool dec = !decode_hold_.load() &&
               (!jobs_.empty() || first_on_ || bd_pending_ || cover_pending_ || ground_pending_ || lay_pending_ ||
                fold_pending_ || decode_any());
    return dec || !reads_.empty() || !lrcs_.empty();
}

bool ArtService::lrc_list()
{
    StoreIndex& ix = st_[0].lrc;
    std::vector<StoreFile> files;
    TreePass p;
    bool asked = false;
    auto each = [&files](const std::string& path, uint64_t size) {
        uint64_t key = 0;
        if (size && store_key(path, ".lrc", key))
            files.push_back({key, (uint32_t)size});
    };
    auto stop = [this, &asked] {
        if (!asked) {
            std::lock_guard<std::mutex> l(mu_);
            asked = shown_asked_locked();
        }
        return asked || holding_.load();
    };
    bool writer = !writer_.empty() && access(writer_.c_str(), F_OK) == 0;
    if (!writer && stop() && !holding_.load())
        return true;
    bool ok = !writer && !holding_.load() && list_(lrc_store_dir(card_dir_), each, stop, p) && !holding_.load();
    if (!ok && asked && !holding_.load() && ++lrc_cuts_ < kLrcCuts)
        return true;
    if (!ok) {
        log_event("funeos: lyrics listed through the driver, no raw listing: %s\n",
                  writer ? "writer" : holding_.load() ? "held" : asked ? "covers" : p.why.c_str());
        ix.fall();
        return ix.walking();
    }
    ix.load(files);
    log_event("funeos: lyrics listed: %zu files, %zu dirs, %llu kB read, %d stops, raw %lld ms, sync %lld ms\n",
              ix.files(), p.dirs.size(), (unsigned long long)(p.read_bytes >> 10), lrc_cuts_, (long long)p.ms,
              (long long)p.sync_ms);
    return false;
}

void ArtService::stores_start(int i)
{
    st_[i].due = false;
    if (i || !list_ || card_dir_.empty()) {
        st_[i].lrc.start(lrc_store_dir(set_dir(i)), ".lrc");
    } else {
        lrc_cuts_ = 0;
        st_[i].lrc.await(lrc_store_dir(card_dir_), ".lrc");
    }
    st_[i].cover.start(cover_store_dir(set_dir(i)), ".jpg", true);
}

void ArtService::area_index()
{
    Stores& ss = st_[1];
    bool cover = ss.due || ss.cover.walking();
    if (!cover && !ss.lrc.walking()) {
        area_photos();
        return;
    }
    if (ss.due)
        stores_start(1);
    else if (cover)
        ss.cover.step(kStoreWalkStep);
    else
        ss.lrc.step(kStoreWalkStep);
    if (cover && ss.cover.ready())
        post_covers();
    if (!ss.cover.walking() && !ss.lrc.walking()) {
        note_fill();
        wake();
    }
}

bool ArtService::photos_due() const
{
    return away_ && area_art_ &&
           (art_due_ || area_art_->walking() || (photo_lib_ && !area_art_->walk_failed()));
}

void ArtService::area_photos()
{
    ArtistStore& s = *area_art_;
    if (art_due_) {
        art_due_ = false;
        art_read_ = true;
        s.clear();
        if (s.load_index()) {
            publish_keys();
            wake();
        }
        s.start_walk(nullptr);
        return;
    }
    if (!s.walking()) {
        photo_prune();
        return;
    }
    if (s.walk_step(nullptr, nullptr))
        return;
    if (s.walk_end(nullptr) == Rebuild::Complete)
        log_event("funeos: art internal walk done: %zu images\n", s.entries().size());
    else
        fprintf(stderr, "funeos: art internal walk failed: %s\n", s.error().c_str());
    publish_keys();
    area_flush();
    wake();
}

void ArtService::area_load()
{
    if (area_art_ && !std::exchange(art_read_, true))
        area_art_->load_index();
}

void ArtService::area_keys(std::vector<std::pair<uint64_t, uint32_t>>& keys, std::vector<ArtPhoto>& photos)
{
    const std::vector<std::pair<uint64_t, uint32_t>> more = area_art_->keys();
    if (more.empty() || store_.unit_block(0) < 0 || store_.svc_block(0) < 0)
        return;
    const std::vector<ArtBan> bans = store_.bans();
    for (const auto& m : more) {
        if (store_.drawn(m.first).key || store_.unit_block(m.first) || store_.svc_block(m.first))
            continue;
        ArtistEntry e = area_art_->drawn(m.first);
        if (std::any_of(bans.begin(), bans.end(),
                        [&](const ArtBan& b) { return b.key == e.key && b.crc == e.crc && b.size == e.size; }) ||
            std::any_of(area_gone_.begin(), area_gone_.end(),
                        [&](const AreaGone& g) { return g.leave && g.key == e.key; }))
            continue;
        keys.push_back(m);
        if constexpr (board::kStyleUi)
            photos.push_back({e.key, photo_id(e)});
    }
    std::sort(keys.begin(), keys.end());
    std::sort(photos.begin(), photos.end(), [](const ArtPhoto& a, const ArtPhoto& b) { return a.artist < b.artist; });
}

bool ArtService::area_leave(uint64_t key, bool block)
{
    ArtistEntry e = !apart_ && area_art_ ? area_art_->drawn(key) : ArtistEntry{};
    if (e.key)
        area_gone_.push_back({e.key, e.name, true, block, {}});
    return e.key != 0;
}

void ArtService::area_drop()
{
    if (area_gone_.empty() || store_.pushing())
        return;
    bool leave = false, note = false;
    for (const AreaGone& g : area_gone_) {
        if (g.leave)
            area_art_->remove(g.name, nullptr, g.block);
        (g.leave ? leave : note) = true;
    }
    if (leave) {
        area_art_->flush_index();
        art_due_ = true;
    }
    if (note) {
        stat_area();
        note = !fetch_stopped(true) && fetch_room(true) == FetchRoom::Room && area_art_->unit_block(0) >= 0;
    }
    std::vector<ArtBan> bans;
    for (const AreaGone& g : area_gone_) {
        PushCode c = PushCode::Ok;
        if (g.leave || !note)
            continue;
        if (g.ban.key)
            bans.push_back(g.ban);
        else if (!area_art_->unit_block(g.key))
            area_art_->block(g.key, c, true);
    }
    if (!bans.empty())
        area_art_->note_bans(bans);
    area_gone_.clear();
}

void ArtService::photo_prune()
{
    ArtistStore& s = *area_art_;
    std::vector<uint64_t> keep, left;
    for (uint32_t i = 0; i < photo_lib_->artists(); i++)
        keep.push_back(artist_key(photo_lib_->str(photo_lib_->artist(i).name)));
    std::sort(keep.begin(), keep.end());
    for (const ArtistEntry& e : s.entries())
        if (left.size() < kPhotoPrune && unit_source(e.source) && !(s.origin(e.key) & kOriginPhone) &&
            !std::binary_search(keep.begin(), keep.end(), e.key))
            left.push_back(e.key);
    uint64_t bytes = 0;
    uint32_t n = keep.empty() || left.empty() ? 0 : s.prune(std::move(keep), left, left, bytes);
    if (!n) {
        photo_lib_.reset();
        return;
    }
    log_event("funeos: art internal prune %u images, %llu kB\n", n, (unsigned long long)(bytes / 1024));
    publish_keys();
    area_mark();
    wake();
}

void ArtService::area_mark()
{
    bool due = tabs_[1].dirty() || (area_art_ && (area_art_->origins_due() || area_art_->index_due()));
    area_tabs_at_ = !due ? -1 : area_tabs_at_ < 0 ? mono_ns() : area_tabs_at_;
}

void ArtService::area_flush()
{
    stat_area();
    bool room = fetch_room(true) == FetchRoom::Room;
    if (room) {
        tabs_[1].flush(today_);
        tabs_[1].squeeze(today_);
        if (area_art_) {
            area_art_->flush_origins();
            area_art_->flush_index();
        }
    }
    area_tabs_at_ = -1;
    if (room)
        area_mark();
    note_fill();
}

void ArtService::area_close()
{
    fetch_st_[1].ro = false;
    photo_lib_.reset();
    area_drop();
    if (area_art_) {
        art_due_ = art_due_ || area_art_->walking() || area_art_->walk_failed();
        area_art_->walk_stop();
    }
    if (tabs_[1].on)
        seen_.save(false, today_, mono_ns());
    else if (!area_art_ || (!area_art_->origins_due() && !area_art_->index_due()))
        return;
    area_flush();
    tabs_[1].close();
    area_tabs_at_ = -1;
}

void ArtService::ix_step()
{
    take_plays();
    std::vector<LrcMove> moves;
    if (!ix_due()) {
        std::lock_guard<std::mutex> l(mu_);
        moves.swap(lrc_moves_);
    }
    bool moved = false;
    for (const LrcMove& m : moves) {
        bool area = area_rel(m.from);
        uint64_t card = log_card(area);
        std::string dir = store_dir(area);
        uint64_t ok = lrc_store_key(m.from), nk = lrc_store_key(m.to);
        std::string from = lrc_store_path(dir, m.from), to = lrc_store_path(dir, m.to);
        struct stat st, nst;
        if (!card || m.card != card || dir.empty() || area != area_rel(m.to) || lstat(from.c_str(), &st) != 0 ||
            lstat(to.c_str(), &nst) == 0 || errno != ENOENT || !mkdirs(dir_of(to)) ||
            ::rename(from.c_str(), to.c_str()) != 0)
            continue;
        if (!fsync_file(AT_FDCWD, to))
            fprintf(stderr, "funeos: lyric %s moved, not synced: %s\n", m.to.c_str(), strerror(errno));
        if (!fsync_dir(dir_of(to)))
            fprintf(stderr, "funeos: %s not synced\n", dir_of(to).c_str());
        if (!fsync_dir(dir_of(from)))
            fprintf(stderr, "funeos: %s not synced\n", dir_of(from).c_str());
        uint64_t n = (uint64_t)st.st_size;
        uint8_t lk = (uint8_t)FetchKind::Lyrics;
        FetchRec row;
        stores(area).lrc.remove(ok, n);
        stores(area).lrc.add(nk, 0, n, kStoreNoTrack);
        if (tabs().on && tabs().kept.get(lk, ok, 0, row)) {
            tabs().kept.drop(lk, ok, 0);
            row.key = nk;
            tabs().kept.put(row, today_);
        }
        const std::string shared = log_rel(m.to);
        log_->rekey(card, LogKind::Lyric, lrc_store_key(log_rel(m.from)), lrc_store_key(shared), shared);
        moved = true;
    }
    if (moved && plays_snap_ && all_ready()) {
        rename_all();
        note_fill();
    }
    if (ix_due()) {
        bool card_due = st_[0].due;
        if (card_due) {
            fetch_st_[0].ro = false;
            tabs().close();
            area_close();
        }
        size_t files = 0;
        for (int i = 0; i < sets(); i++) {
            Stores& ss = st_[i];
            if (ss.due) {
                stores_start(i);
            }
            files += ss.lrc.files() + ss.cover.files();
        }
        if (card_due && !card_dir_.empty()) {
            tabs().open(card_dir_);
            for (const auto& m : tag_marks_)
                tabs().marks.drop((uint8_t)m.first, m.second, 0);
            tag_marks_.clear();
        }
        naming_ = named_ok_ = false;
        if (!ix_walking() && !files)
            named_ok_ = true;
        else if (!ix_walking() && plays_snap_)
            rename_all();
        if (covers_ready())
            post_covers();
        note_fill();
        return;
    }
    if (ix_walking()) {
        StoreIndex* ix = nullptr;
        bool covers = st_[0].cover.walking() || (sets() > 1 && st_[1].cover.walking());
        for (int i = 0; !ix && i < sets(); i++)
            ix = st_[i].lrc.walking() && !(st_[i].lrc.raw() && covers) ? &st_[i].lrc
                 : st_[i].cover.walking()                              ? &st_[i].cover
                                                                       : nullptr;
        if (!(ix->raw() ? lrc_list() : ix->step(kStoreWalkStep))) {
            if (ix == &st_[0].cover || ix == &st_[1].cover)
                post_covers();
            note_fill();
        }
        if (!ix_walking() && plays_snap_) {
            rename_all();
            note_fill();
        }
        return;
    }
    if (!naming_ || !plays_snap_)
        return;
    const Snapshot& s = *plays_snap_;
    uint32_t all = s.tracks() + s.albums();
    for (uint32_t n = 0; n < kStoreWalkStep && name_at_ < all; n++, name_at_++)
        if (name_at_ >= s.tracks()) {
            uint32_t a = name_at_ - s.tracks();
            if (!s.album(a).art_kind)
                stores(album_in_area(s, a)).cover.name(album_key(s, a), a);
        } else {
            bool area = false;
            if (uint64_t k = track_store_key(s, name_at_, &area))
                stores(area).lrc.name(k, name_at_);
        }
    if (name_at_ >= all) {
        naming_ = false;
        named_ok_ = true;
        note_fill();
        lrc_finds();
    }
}

void ArtService::note_fill()
{
    bool lrc[2] = {}, cover[2] = {};
    for (int i = apart_; i < sets(); i++) {
        const Stores& ss = st_[i];
        lrc[i] = ss.lrc.ready() && ss.lrc.bytes() * 100 >= lrc_cap(i == 1) * (uint64_t)kFetchFillPct;
        cover[i] = ss.cover.ready() && ss.cover.bytes() * 100 >= cover_cap(i == 1) * (uint64_t)kFetchFillPct;
    }
    if (!apart_) {
        FetchState& f = fetch_st_[0];
        f.lrc = lrc[0] || lrc[1];
        f.marks = tabs_[0].on && tabs_[0].marks.full();
        f.ready = tabs_[0].on && all_ready() && !naming_;
        f.cover = cover[0] || cover[1];
    }
    if (sets() < 2)
        return;
    FetchState& f = fetch_st_[1];
    f.lrc = lrc[1];
    f.marks = tabs_[1].on && tabs_[1].marks.full();
    f.ready = set_ready(1);
    f.cover = cover[1];
}

void ArtService::fetch_close(bool flush)
{
    seen_.save(false, today_, mono_ns());
    if (flush && tabs().on)
        tabs().flush(today_);
    tabs().close();
    st_[0].lrc.reset();
    st_[0].cover.reset();
    naming_ = named_ok_ = false;
    FetchState& f = fetch_st_[0];
    f.lrc = f.marks = f.ready = f.cover = false;
    st_[0].due = true;
}

void ArtService::set_plays(std::vector<uint64_t> history, uint64_t playing, std::shared_ptr<const Snapshot> snap,
                           uint64_t lyric)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        plays_in_ = std::move(history);
        playing_in_ = playing;
        playing_lrc_in_ = lyric;
        plays_snap_in_ = std::move(snap);
        plays_new_ = true;
    }
    cv_.notify_one();
}

FetchRoom ArtService::fetch_room(bool area)
{
    std::lock_guard<std::mutex> l(mu_);
    bool on = area && *board::kUserArea;
    if (!(on ? area_known_ : card_known_))
        return FetchRoom::Unknown;
    uint32_t total = on ? area_total_ : card_total_, free = on ? area_free_ : card_free_;
    uint32_t floor = std::min<uint32_t>((uint32_t)((uint64_t)total * kFetchFreePct / 100), kFetchFreeMiB);
    return free < floor ? FetchRoom::Full : FetchRoom::Room;
}

bool ArtService::fetch_stopped(bool area)
{
    if (area)
        return fetch_st_[1].ro.load();
    std::lock_guard<std::mutex> l(mu_);
    return !writable_ || fetch_st_[0].ro.load();
}

uint64_t ArtService::lrc_cap(bool area)
{
    std::lock_guard<std::mutex> l(mu_);
    if (area && *board::kUserArea)
        return lrc_store_cap(area_known_ ? area_total_ : 0);
    return lrc_store_cap(card_known_ ? card_total_ : 0);
}

uint64_t ArtService::cover_cap(bool area)
{
    std::lock_guard<std::mutex> l(mu_);
    if (area && *board::kUserArea)
        return cover_store_cap(area_known_ ? area_total_ : 0);
    return cover_store_cap(card_known_ ? card_total_ : 0);
}

void ArtService::cover_note(uint64_t key, uint32_t size, uint32_t mtime, bool area)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        cover_news_.push_back({key, size, mtime, area && *board::kUserArea});
    }
    wake();
}

void ArtService::post_covers()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        cover_news_.clear();
        cover_reset_ = true;
        for (int s = 0; s < sets(); s++) {
            const StoreIndex& ix = st_[s].cover;
            for (size_t i = 0; ix.ready() && i < ix.files(); i++)
                cover_news_.push_back({ix.key(i), ix.size(i), ix.mtime(i), s == 1});
        }
    }
    wake();
}

bool ArtService::take_covers(std::vector<CoverNote>& out, bool& reset)
{
    std::lock_guard<std::mutex> l(mu_);
    if (cover_news_.empty() && !cover_reset_)
        return false;
    out.swap(cover_news_);
    cover_news_.clear();
    reset = cover_reset_;
    cover_reset_ = false;
    return true;
}

bool ArtService::take_file(FileRead& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (read_done_.empty())
        return false;
    out = std::move(read_done_.front());
    read_done_.pop_front();
    return true;
}

void ArtService::post(ArtResult r)
{
    bool more = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (fly_id_ == r.id && fly_px_ == r.px)
            fly_px_ = -1;
        if (ahead_run_ && !r.stopped && r.id == run_id_ && r.px == run_px_)
            run_posted_ = true;
        if (r.ahead && run_promoted_)
            r.ahead = false;
        if (r.ahead && ahead_off_)
            return;
        more = r.preload && preload_ok_ && !preloads_.empty() && jobs_.empty() && !first_on_;
        done_.push_back(std::move(r));
    }
    if (more)
        return;
    uint64_t one = 1;
    ssize_t n = write(efd_, &one, sizeof one);
    (void)n;
}

void ArtService::wake()
{
    uint64_t one = 1;
    ssize_t n = write(efd_, &one, sizeof one);
    (void)n;
}

void ArtService::set_artists(int w, int h, uint32_t chunk, uint32_t max_bytes)
{
    bd_w_ = w;
    bd_h_ = h;
    chunk_ = chunk;
    max_bytes_ = max_bytes;
    artists_ = true;
}

void ArtService::publish_keys()
{
    std::vector<std::pair<uint64_t, uint32_t>> k = art().keys();
    std::vector<ArtPhoto> p;
    if constexpr (board::kStyleUi)
        p = art().photos();
    if (!apart_ && area_art_)
        area_keys(k, p);
    {
        std::lock_guard<std::mutex> l(mu_);
        keys_[apart_] = std::move(k);
        keys_new_ = true;
        photos_[apart_] = std::move(p);
        photos_new_[apart_] = board::kStyleUi;
    }
    if constexpr (board::kStyleUi)
        wake();
    publish_blocks();
    publish_entry(bd_key_);
}

void ArtService::art_moved()
{
    if (!apart_)
        art_rev_++;
    publish_keys();
}

void ArtService::publish_entry(uint64_t key)
{
    bd_key_ = key;
    ArtistEntry e;
    if (key)
        e = art_of(key).drawn(key);
    std::lock_guard<std::mutex> l(mu_);
    bd_entry_ = std::move(e);
}

void ArtService::push_busy(const PushJob& j)
{
    if (j.kind == PushJob::Import || j.kind == PushJob::UnitImport) {
        bool unit = j.kind == PushJob::UnitImport;
        import_done_.push_back({unit ? j.head.source : j.head.source.substr(4), j.ref, PushCode::Busy, unit});
        return;
    }
    if (j.kind == PushJob::Ban || j.kind == PushJob::Block) {
        ban_done_.push_back({j.name, PushCode::Busy});
        return;
    }
    if (j.kind == PushJob::SvcClear)
        return;
    if (j.kind == PushJob::Data && (j.push != active_push_ || !active_push_))
        return;
    PushDone d;
    d.kind = j.kind;
    d.id = j.id;
    d.push = j.push;
    d.code = PushCode::Busy;
    push_done_.push_back(std::move(d));
    if (j.kind == PushJob::Data)
        active_push_ = 0;
}

void ArtService::prune(ArtistKeys k)
{
    if (sync_) {
        if (artists_)
            prune_job(std::move(k));
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!artists_)
            return;
        if (prune_due_) {
            std::vector<uint64_t> left;
            std::set_union(prune_.left.begin(), prune_.left.end(), k.left.begin(), k.left.end(),
                           std::back_inserter(left));
            k.left = std::move(left);
        }
        prune_ = std::move(k);
        prune_due_ = true;
        if (held_)
            return;
    }
    cv_.notify_one();
}

void ArtService::prune_job(ArtistKeys k)
{
    size_t m = store_.entries().size(), left = k.left.size();
    uint64_t bytes = 0;
    std::vector<uint64_t> gone;
    uint32_t n = store_.prune(std::move(k.keep), k.old, k.left, bytes, &gone);
    log_away(gone);
    log_event("funeos: art prune %u of %zu images, %llu kB, %zu left\n", n, m, (unsigned long long)(bytes / 1024), left);
    if (!n)
        return;
    art_rev_++;
    publish_keys();
    stat_card();
}

void ArtService::push(PushJob j)
{
    if (sync_) {
        push_job(j);
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        bool kept = artists_ && (j.kind == PushJob::Block || j.kind == PushJob::SvcClear);
        j.area = held_ && away_ && area_art_ &&
                 (j.kind == PushJob::Block || j.kind == PushJob::Ban ||
                  (j.kind == PushJob::UnitImport && j.card == kFetchArea));
        if ((held_ || !artists_) && !kept && !j.area) {
            push_busy(j);
        } else {
            if (j.kind == PushJob::Begin) {
                for (auto it = pushes_.begin(); it != pushes_.end();) {
                    if (it->kind == PushJob::Data) {
                        backlog_ -= it->bytes.size();
                        it = pushes_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            if (j.kind == PushJob::Data)
                backlog_ += j.bytes.size();
            visible_locked();
            j.at = mono_ns();
            pushes_.push_back(std::move(j));
            cv_.notify_one();
            return;
        }
    }
    wake();
}

bool ArtService::take_push(PushDone& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (push_done_.empty())
        return false;
    out = std::move(push_done_.front());
    push_done_.pop_front();
    return true;
}

void ArtService::import(const std::string& id, const std::string& ref, const std::string& name,
                        std::vector<uint8_t>&& bytes)
{
    PushJob j;
    j.kind = PushJob::Import;
    j.ref = ref;
    j.head.name = name;
    j.head.source = "svc:" + id;
    j.bytes = std::move(bytes);
    push(std::move(j));
}

void ArtService::import_unit(const std::string& source, const std::string& ref, const std::string& name,
                             const std::string& mbid, const std::string& credit, const std::string& card,
                             std::vector<uint8_t>&& bytes, std::vector<std::string> deny, bool over)
{
    PushJob j;
    j.kind = PushJob::UnitImport;
    j.ref = ref;
    j.card = card;
    j.head.name = name;
    j.head.mbid = mbid;
    j.head.source = source;
    j.head.credit = credit;
    j.bytes = std::move(bytes);
    j.deny = std::move(deny);
    j.over = over;
    push(std::move(j));
}

bool ArtService::take_import(ImportDone& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (import_done_.empty())
        return false;
    out = std::move(import_done_.front());
    import_done_.pop_front();
    return true;
}

bool ArtService::block_svc(const std::string& name)
{
    if (!artists_)
        return false;
    PushJob j;
    j.kind = PushJob::Block;
    j.name = name;
    push(std::move(j));
    return true;
}

bool ArtService::block_phone(const std::string& name, uint32_t crc)
{
    if (!artists_)
        return false;
    PushJob j;
    j.kind = PushJob::Ban;
    j.name = name;
    j.crc = crc;
    push(std::move(j));
    return true;
}

bool ArtService::take_ban(BanDone& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (ban_done_.empty())
        return false;
    out = std::move(ban_done_.front());
    ban_done_.pop_front();
    return true;
}

void ArtService::clear_svc(const std::string& id)
{
    PushJob j;
    j.kind = PushJob::SvcClear;
    j.head.source = "svc:" + id;
    push(std::move(j));
}

void ArtService::publish_blocks()
{
    if (apart_)
        return;
    std::vector<uint64_t> b = store_.blocks();
    bool read = store_.svc_read();
    std::sort(b.begin(), b.end());
    std::lock_guard<std::mutex> l(mu_);
    blocked_ = std::move(b);
    if (read && !blocks_read_) {
        blocks_gen_++;
        keys_new_ = true;
    }
    blocks_read_ = read;
}

void ArtService::publish_read()
{
    if (apart_)
        return;
    bool was;
    {
        std::lock_guard<std::mutex> l(mu_);
        was = blocks_read_;
    }
    if (was != store_.svc_read())
        publish_blocks();
}

void ArtService::recheck_blocks()
{
    if (sync_) {
        if (artists_)
            publish_blocks();
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        if (blocks_read_ || recheck_due_)
            return;
        recheck_due_ = true;
    }
    cv_.notify_one();
}

bool unit_fits(int w, int h, int bw, int bh)
{
    int64_t fw = std::min(bw, kUnitFloorW), fh = std::min(bh, kUnitFloorH);
    if (w <= 0 || h <= 0 || fw <= 0 || fh <= 0)
        return false;
    bool wide = (int64_t)w * fh > (int64_t)h * fw;
    int64_t cw = wide ? std::max<int64_t>(1, (int64_t)h * fw / fh) : w;
    int64_t ch = wide ? h : std::max<int64_t>(1, (int64_t)w * fh / fw);
    return cw >= fw && ch >= fh;
}

PushCode ArtService::import_job(PushJob& j)
{
    imports_++;
    bool unit = j.kind == PushJob::UnitImport;
    if (unit && !card_is(j.card))
        return PushCode::Busy;
    if (apart_) {
        stat_area();
        if (fetch_stopped(true) || fetch_room(true) != FetchRoom::Room)
            return PushCode::Busy;
    }
    if (unit && j.bytes.size() > kSrcMaxBytes)
        return PushCode::TooBig;
    auto clean = [](const std::string& s) { return cap_meta(text_plain(s)); };
    j.head.source = clean(j.head.source);
    j.head.credit = clean(j.head.credit);
    int w = 0, h = 0;
    bool progressive = false;
    if (trim(j.head.name).empty() || j.head.name.size() > kArtMetaBytes ||
        !(unit ? unit_source(j.head.source) : svc_source(j.head.source)) ||
        !jpeg_info(j.bytes.data(), j.bytes.size(), w, h, progressive))
        return PushCode::BadValue;
    if (unit && !unit_fits(w, h, bd_w_, bd_h_))
        return PushCode::BadValue;
    if (!j.deny.empty()) {
        uint8_t sum[sig::kShaLen];
        sig::sha256(j.bytes.data(), j.bytes.size(), sum);
        if (std::find(j.deny.begin(), j.deny.end(), hex_of(sum, sizeof sum)) != j.deny.end())
            return PushCode::BadValue;
    }
    uint64_t key = artist_key(j.head.name);
    ArtistStore& st = art();
    const ArtistEntry* src = st.source(key);
    auto art = std::find_if(st.entries().begin(), st.entries().end(),
                            [&](const ArtistEntry& e) { return e.key == key; });
    auto holds = [&](const std::string& s) { return s != j.head.source && ((unit && !j.over) || !unit_source(s)); };
    int ub = unit ? st.unit_block(key) : 0;
    int sb = st.svc_block(key);
    publish_read();
    if ((src && holds(src->source)) || (art != st.entries().end() && holds(art->source)) || sb > 0 || ub > 0)
        return PushCode::Refused;
    if (sb < 0 && !unit)
        return PushCode::Failed;
    if (ub < 0 || sb < 0 || active_push_ || st.pushing())
        return PushCode::Busy;
    if (!arena_ready())
        return PushCode::Busy;
    std::vector<uint8_t> out;
    std::string why;
    RenderPoll poll;
    Render r = render_backdrop_mem(j.bytes.data(), j.bytes.size(), bd_w_, bd_h_, kSvcPictureMaxSide, arena_, poll,
                                   out, nullptr, &why);
    std::vector<uint8_t>().swap(j.bytes);
    if (r == Render::Held)
        return PushCode::Busy;
    if (r != Render::Ok) {
        log_event("funeos: art import %s: %s\n", j.head.name.c_str(), why.c_str());
        return PushCode::BadValue;
    }
    ImgHead head;
    head.name = j.head.name;
    head.mbid = j.head.mbid;
    head.source = j.head.source;
    head.credit = j.head.credit;
    head.origin = unit ? kOriginLibrary : 0;
    head.total = (uint32_t)out.size();
    head.crc = crc32(out.data(), out.size());
    head.w = bd_w_;
    head.h = bd_h_;
    uint32_t offset = 0, prefix = 0;
    PushCode c = st.begin(head, offset, prefix);
    if (c == PushCode::Ok && offset < head.total) {
        c = st.data(0, out.data(), out.size());
        if (c == PushCode::Ok)
            c = st.end(head.crc);
    }
    st.close();
    if (apart_ && (c == PushCode::WriteError || c == PushCode::Busy) && !fetch_st_[1].ro.exchange(true))
        fprintf(stderr, "funeos: art internal photo %016llx not written, fetching stopped\n", (unsigned long long)key);
    return c;
}

const ArtistEntry* ArtService::art_entry(uint64_t key) const
{
    const std::vector<ArtistEntry>& v = art().entries();
    auto it = std::lower_bound(v.begin(), v.end(), key, [](const ArtistEntry& e, uint64_t k) { return e.key < k; });
    return it != v.end() && it->key == key ? &*it : nullptr;
}

LogItem ArtService::photo_item(const ArtistEntry& e, bool src)
{
    LogItem it;
    it.name = e.name;
    it.size = e.size;
    it.crc = e.crc;
    it.mtime = e.mtime;
    std::string& v = it.value;
    auto put16 = [&v](uint32_t n) {
        v.push_back((char)(n & 0xFF));
        v.push_back((char)(n >> 8 & 0xFF));
    };
    v.push_back((char)store_.origin(e.key));
    v.push_back(e.wrong ? 1 : 0);
    put16((uint32_t)e.mbid.size());
    v += e.mbid;
    if (src) {
        put16(e.fx);
        put16(e.fy);
    }
    return it;
}

void ArtService::log_photo(uint64_t key, const LogProv& prov)
{
    uint64_t card = log_ && !apart_ ? log_->card() : 0;
    if (!card)
        return;
    for (bool src : {false, true}) {
        LogKind kind = src ? LogKind::Source : LogKind::Artist;
        const ArtistEntry* e = src ? store_.source(key) : art_entry(key);
        LogRec cur;
        LogEntry le;
        bool live = log_->find(card, kind, key, cur) && !cur.tomb && log_parse(cur.entry, le) &&
                    !(le.item.flags & kLogGone);
        LogProv pv = prov;
        LogItem it;
        if (e) {
            it = photo_item(*e, src);
            if (live && le.item.size == it.size && le.item.crc == it.crc && le.item.name == it.name &&
                le.item.value == it.value && le.prov.source == e->source && le.prov.credit == e->credit)
                continue;
            pv.source = e->source;
            pv.credit = e->credit;
        } else if (live) {
            it.flags = kLogGone;
            it.name = le.item.name;
        } else {
            continue;
        }
        LogPut r = log_->change(card, kind, key, it, pv);
        if (r == LogPut::NotReady || r == LogPut::Full)
            finds_owed_ = true;
    }
}

void ArtService::log_away(const std::vector<uint64_t>& keys)
{
    uint64_t card = log_ && !apart_ ? log_->card() : 0;
    for (uint64_t key : keys) {
        if (card && !art_entry(key))
            log_->here(card, LogKind::Artist, key, false);
        if (card && !store_.source(key))
            log_->here(card, LogKind::Source, key, false);
    }
}

void ArtService::log_bans(const std::string& name, const std::vector<ArtBan>& added,
                          const std::vector<ArtBan>& dropped)
{
    uint64_t card = log_ && !apart_ ? log_->card() : 0;
    if (!card)
        return;
    LogProv pv;
    pv.by_kind = LogBy::Unit;
    for (const ArtBan& b : added) {
        LogItem it;
        it.name = name;
        it.size = b.size;
        it.crc = b.crc;
        it.value = block_value(b.crc, b.size, b.tier);
        log_->change(card, LogKind::ArtBlock, block_key(b.key, b.crc, b.size), it, pv);
    }
    for (const ArtBan& b : dropped)
        log_->here(card, LogKind::ArtBlock, block_key(b.key, b.crc, b.size), false);
}

void ArtService::photo_finds()
{
    take_again();
    uint64_t card = log_ ? log_->card() : 0;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (store_old_ || held_)
            return;
    }
    if (card && log_->playing()) {
        finds_owed_ = true;
        return;
    }
    if (!card || !log_->findable(card) || !store_.settled() || store_.walking())
        return;
    finds_at_ = log_->opened();
    bool clean = true;
    auto note = [&clean](LogPut p) {
        if (p == LogPut::Full || p == LogPut::NotReady)
            clean = false;
    };
    auto same = [](const LogRec& x, const LogItem& it, const ArtistEntry& e) {
        LogEntry le;
        return !x.tomb && log_parse(x.entry, le) && !(le.item.flags & kLogGone) && le.item.size == it.size &&
               le.item.crc == it.crc && le.item.name == it.name && le.item.value == it.value &&
               le.prov.source == e.source && le.prov.credit == e.credit;
    };
    for (bool src : {false, true}) {
        LogKind kind = src ? LogKind::Source : LogKind::Artist;
        const std::vector<ArtistEntry>& have = src ? store_.sources() : store_.entries();
        auto at_of = [&](const ArtistEntry& e) -> int64_t {
            if (src)
                return e.made >= kTouchFrom ? e.made * 1000 : 0;
            std::string jpg = store_.image_path(e.key);
            struct stat st;
            return stat((jpg.substr(0, jpg.size() - 4) + ".inf").c_str(), &st) == 0 ? (int64_t)st.st_mtime * 1000 : 0;
        };
        std::vector<uint64_t> logged;
        bool ok = log_->scan(card, kind, [&](const LogRec& x) {
            logged.push_back(x.key);
            auto it = std::lower_bound(have.begin(), have.end(), x.key,
                                       [](const ArtistEntry& e, uint64_t k) { return e.key < k; });
            LogItem item;
            LogProv pv;
            if (it != have.end() && it->key == x.key) {
                item = photo_item(*it, src);
                if (same(x, item, *it)) {
                    if (!x.here)
                        log_->here(card, kind, x.key, true);
                    return true;
                }
                pv.source = it->source;
                pv.credit = it->credit;
                pv.at = at_of(*it);
            } else {
                item.flags = kLogGone;
            }
            note(log_->found(card, kind, x.key, item, pv, &x));
            return true;
        });
        if (!ok)
            return;
        std::sort(logged.begin(), logged.end());
        for (const ArtistEntry& e : have) {
            if (std::binary_search(logged.begin(), logged.end(), e.key))
                continue;
            LogItem item = photo_item(e, src);
            item.flags = log_->seeding(card, kind) ? kLogSeed : kLogFound;
            LogProv pv;
            pv.source = e.source;
            pv.credit = e.credit;
            pv.at = at_of(e);
            note(log_->change(card, kind, e.key, item, pv));
        }
        if (clean)
            log_->walked(card, kind);
        clean = true;
    }
    std::vector<ArtBan> bans = store_.bans();
    std::vector<std::pair<uint64_t, size_t>> keys;
    for (size_t i = 0; i < bans.size(); i++)
        keys.push_back({block_key(bans[i].key, bans[i].crc, bans[i].size), i});
    std::sort(keys.begin(), keys.end());
    auto ban_of = [&keys](uint64_t k) {
        auto it = std::lower_bound(keys.begin(), keys.end(), std::make_pair(k, (size_t)0));
        return it != keys.end() && it->first == k;
    };
    auto put_ban = [&](uint64_t k, const ArtBan& b, std::string name, uint8_t tier) {
        LogItem it;
        it.name = std::move(name);
        it.size = b.size;
        it.crc = b.crc;
        it.value = block_value(b.crc, b.size, tier);
        it.flags = log_->seeding(card, LogKind::ArtBlock) ? kLogSeed : kLogFound;
        note(log_->change(card, LogKind::ArtBlock, k, it, LogProv{}));
    };
    std::vector<uint64_t> logged;
    bool ok = log_->scan(card, LogKind::ArtBlock, [&](const LogRec& x) {
        if (!x.tomb)
            logged.push_back(x.key);
        LogEntry e;
        bool live = !x.tomb && log_parse(x.entry, e) && !(e.item.flags & kLogGone), has = ban_of(x.key);
        if (live && x.here != has) {
            log_->here(card, LogKind::ArtBlock, x.key, has);
        } else if (!live && has && !x.tomb) {
            auto it = std::lower_bound(keys.begin(), keys.end(), std::make_pair(x.key, (size_t)0));
            const ArtBan& b = bans[it->second];
            uint8_t tier = e.item.value.size() >= 9 ? (uint8_t)e.item.value[8] : 0;
            put_ban(x.key, b, e.item.name, tier);
        }
        return true;
    });
    if (!ok)
        return;
    std::sort(logged.begin(), logged.end());
    for (const auto& k : keys) {
        if (std::binary_search(logged.begin(), logged.end(), k.first))
            continue;
        const ArtBan& b = bans[k.second];
        LogRec cur;
        LogEntry e;
        uint8_t tier = 0;
        std::string name;
        if (log_->find(card, LogKind::Source, b.key, cur) && !cur.tomb && log_parse(cur.entry, e)) {
            name = e.item.name;
            tier = e.item.crc == b.crc && e.item.size == b.size ? 1 : 0;
        }
        if (name.empty() && log_->find(card, LogKind::Artist, b.key, cur) && !cur.tomb && log_parse(cur.entry, e))
            name = e.item.name;
        if (!name.empty())
            put_ban(k.first, b, name, tier);
    }
    if (clean)
        log_->walked(card, LogKind::ArtBlock);
}

void ArtService::lrc_put(const std::string& rel, const std::string& text, const LogProv& prov)
{
    bool area = area_rel(rel);
    uint64_t card = log_card(area);
    if (!card)
        return;
    LogItem it;
    it.name = log_rel(rel);
    it.size = text.size();
    it.crc = crc32(text.data(), text.size());
    struct stat st;
    if (stat(lrc_store_path(store_dir(area), rel).c_str(), &st) == 0)
        it.mtime = st.st_mtime;
    log_->change(card, LogKind::Lyric, lrc_store_key(it.name), it, prov);
}

uint64_t ArtService::log_card(bool area) const { return !log_ ? 0 : area ? log_->area() : log_->card(); }

void ArtService::lrc_finds()
{
    if (!log_)
        return;
    take_again();
    uint32_t open = log_->opened();
    for (int i = 0; i < sets(); i++)
        if (bool lyrics = lrc_finds(i == 1), covers = cover_finds(i == 1); lyrics && covers)
            lfinds_at_[i] = open;
}

bool ArtService::finds_late() const
{
    uint32_t open = log_ ? log_->opened() : 0;
    return log_ && (lfinds_at_[0] != open || (sets() > 1 && lfinds_at_[1] != open));
}

bool ArtService::songs_in(bool area) const
{
    const Snapshot& s = *plays_snap_;
    PathRec pr;
    return s.tracks() && s.path(area ? s.tracks() - 1 : 0, pr) && area_rel(pr.path) == area;
}

bool ArtService::lrc_finds(bool area)
{
    uint64_t card = log_card(area);
    StoreIndex& ix = st_[area].lrc;
    if (card && plays_snap_ && ix.ready() && log_->playing()) {
        finds_owed_ = true;
        return false;
    }
    if (!card || log_->shut(card))
        return true;
    if (!plays_snap_ || !ix.ready() || !log_->findable(card))
        return false;
    const Snapshot& s = *plays_snap_;
    bool clean = true;
    auto put = [&](uint64_t k, const std::string& rel, const LogItem* was, bool logged) {
        std::vector<uint8_t> b;
        struct stat st;
        std::string path = ix.path(k);
        if (rel.empty())
            return;
        if (tag_due(k) || stat(path.c_str(), &st) != 0 || !read_file(path, b, kLrcCap)) {
            clean = false;
            return;
        }
        if (was && was->size == b.size() && was->crc == crc32(b.data(), b.size()))
            return;
        LogItem it;
        it.name = rel;
        it.size = b.size();
        it.crc = crc32(b.data(), b.size());
        it.mtime = st.st_mtime;
        it.flags = !logged && log_->seeding(card, LogKind::Lyric) ? kLogSeed : kLogFound;
        LogProv pv;
        pv.at = (int64_t)st.st_mtime * 1000;
        LogPut r = log_->change(card, LogKind::Lyric, lrc_store_key(rel), it, pv);
        if (r == LogPut::Full || r == LogPut::NotReady)
            clean = false;
    };
    std::vector<uint64_t> logged;
    bool ok = log_->scan(card, LogKind::Lyric, [&](const LogRec& x) {
        if (!x.tomb)
            logged.push_back(x.key);
        LogEntry e;
        bool live = !x.tomb && log_parse(x.entry, e) && !(e.item.flags & kLogGone);
        uint64_t k = area && !x.tomb ? lrc_store_key(log_view(e.item.name)) : x.key;
        bool has = ix.has(k);
        if (live && x.here != has)
            log_->here(card, LogKind::Lyric, x.key, has);
        if (live && has && ix.size_of(k) != e.item.size)
            put(k, e.item.name, &e.item, true);
        else if (!live && has && !x.tomb)
            put(k, e.item.name, nullptr, true);
        return true;
    });
    if (!ok)
        return log_->findable(card);
    std::sort(logged.begin(), logged.end());
    PathRec pr;
    for (size_t i = 0; i < ix.files(); i++) {
        uint64_t k = ix.key(i);
        uint32_t t = ix.track(i);
        if ((!area && std::binary_search(logged.begin(), logged.end(), k)) || t >= s.tracks() || !s.path(t, pr))
            continue;
        std::string name = log_rel(track_key(pr.path, track_sub(s.track(t))));
        if (!area || !std::binary_search(logged.begin(), logged.end(), lrc_store_key(name)))
            put(k, name, nullptr, false);
    }
    if (clean && songs_in(area))
        log_->walked(card, LogKind::Lyric);
    else if (clean)
        log_->skipped(card, LogKind::Lyric);
    return true;
}

constexpr int64_t kZoneSteps = 900 / 2;

uint64_t ArtService::store_log_key(const StoreIndex& ix, FetchKind kind, uint64_t key, uint64_t card, bool area) const
{
    if (!area)
        return key;
    const Snapshot* s = plays_snap_.get();
    PathRec pr;
    for (size_t i = 0; s && i < ix.files(); i++) {
        uint32_t t = ix.track(i);
        if (ix.key(i) != key)
            continue;
        if (kind == FetchKind::Cover && t < s->albums())
            return hash64(log_rel(album_name(*s, t)));
        if (kind == FetchKind::Lyrics && t < s->tracks() && s->path(t, pr))
            return lrc_store_key(log_rel(track_key(pr.path, track_sub(s->track(t)))));
        break;
    }
    uint64_t lk = 0;
    log_->scan(card, kind == FetchKind::Lyrics ? LogKind::Lyric : LogKind::Cover, [&](const LogRec& x) {
        LogEntry e;
        if (x.tomb || !log_parse(x.entry, e))
            return true;
        const std::string& name = e.item.name;
        if (kind == FetchKind::Lyrics ? lrc_store_key(log_view(name)) == key
                                      : hash64(name) == key || hash64(log_view_album(name)) == key)
            lk = x.key;
        return !lk;
    });
    return lk;
}

void ArtService::log_cover(uint64_t card, const std::string& name, uint64_t size, int64_t mtime, uint32_t crc,
                           const char* source)
{
    LogItem it;
    it.name = name;
    it.size = size;
    it.mtime = mtime;
    it.crc = crc;
    LogProv pv;
    pv.by_kind = LogBy::Service;
    pv.source = source;
    log_->change(card, LogKind::Cover, hash64(name), it, pv);
}

bool ArtService::cover_finds(bool area)
{
    uint64_t card = log_card(area);
    StoreIndex& ix = st_[area].cover;
    if (card && plays_snap_ && ix.ready() && log_->playing()) {
        finds_owed_ = true;
        return false;
    }
    if (!card || log_->shut(card))
        return true;
    if (!plays_snap_ || !ix.ready() || !log_->findable(card))
        return false;
    const Snapshot& s = *plays_snap_;
    bool clean = true;
    auto put = [&](uint64_t k, const std::string& name, bool logged, uint32_t crc = 0) {
        uint32_t size = 0, mtime = 0;
        struct stat st;
        if (!ix.meta_of(k, size, mtime)) {
            if (stat(ix.path(k).c_str(), &st) != 0) {
                clean = false;
                return;
            }
            size = (uint32_t)st.st_size;
            mtime = (uint32_t)st.st_mtime;
        }
        LogItem it;
        it.name = name;
        it.size = size;
        it.mtime = mtime;
        it.crc = crc;
        it.flags = !logged && log_->seeding(card, LogKind::Cover) ? kLogSeed : kLogFound;
        LogProv pv;
        pv.at = (int64_t)mtime * 1000;
        FetchRec row;
        for (FetchTabs* t : {&tabs_[area], &tabs_[!area]})
            if (t->on && t->kept.get((uint8_t)FetchKind::Cover, k, 0, row)) {
                pv.by_kind = LogBy::Service;
                pv.source = fetch_src_name((FetchSrc)row.src);
                break;
            }
        LogPut r = log_->change(card, LogKind::Cover, hash64(name), it, pv);
        if (r == LogPut::Full || r == LogPut::NotReady)
            clean = false;
    };
    struct Look {
        uint64_t key;
        std::string name;
        int64_t mtime;
        uint32_t crc;
    };
    std::vector<Look> looks;
    std::vector<uint64_t> logged;
    bool ok = log_->scan(card, LogKind::Cover, [&](const LogRec& x) {
        LogEntry e;
        if (x.tomb || !log_parse(x.entry, e))
            return true;
        logged.push_back(x.key);
        bool live = !(e.item.flags & kLogGone);
        uint64_t k = x.key;
        if (area && !ix.has(k))
            k = hash64(log_view_album(e.item.name));
        bool has = ix.has(k);
        if (live && x.here != has)
            log_->here(card, LogKind::Cover, x.key, has);
        if (has && (!live || ix.size_of(k) != e.item.size))
            put(k, e.item.name, true);
        else if (uint32_t size = 0, mtime = 0; has && e.item.crc && ix.meta_of(k, size, mtime) &&
                                               (mtime / 2 - e.item.mtime / 2) % kZoneSteps != 0)
            looks.push_back({k, e.item.name, e.item.mtime, e.item.crc});
        return true;
    });
    if (!ok)
        return log_->findable(card);
    for (const Look& l : looks) {
        if (holding_.load() || quit_.load() || log_->playing()) {
            finds_owed_ = true;
            return false;
        }
        const std::string path = ix.path(l.key);
        std::vector<uint8_t> b;
        uint32_t size = 0, mtime = 0;
        if (!ix.meta_of(l.key, size, mtime) || !read_file(path, b, kCoverMaxBytes))
            continue;
        if (uint32_t crc = crc32(b.data(), b.size()); crc != l.crc) {
            put(l.key, l.name, true, crc);
            continue;
        }
        timespec at[2] = {{(time_t)l.mtime, 0}, {(time_t)l.mtime, 0}};
        struct stat st;
        if (utimensat(AT_FDCWD, path.c_str(), at, 0) != 0 || stat(path.c_str(), &st) != 0)
            continue;
        cover_forget(path, mtime, size, area);
        ix.stamp(l.key, (uint32_t)st.st_mtime);
        cover_note(l.key, size, (uint32_t)st.st_mtime, area);
    }
    std::sort(logged.begin(), logged.end());
    for (size_t i = 0; i < ix.files(); i++) {
        uint32_t a = ix.track(i);
        if (a >= s.albums())
            continue;
        std::string name = log_rel(album_name(s, a));
        if (!std::binary_search(logged.begin(), logged.end(), hash64(name)))
            put(ix.key(i), name, false);
    }
    if (clean && songs_in(area))
        log_->walked(card, LogKind::Cover);
    else if (clean)
        log_->skipped(card, LogKind::Cover);
    return true;
}

void ArtService::lrc_moved(uint64_t card, const std::vector<std::pair<std::string, std::string>>& moves)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        bool area = log_ && card == log_->area();
        for (const auto& m : moves)
            lrc_moves_.push_back({card, area ? log_view(m.first) : m.first, area ? log_view(m.second) : m.second});
    }
    cv_.notify_one();
}

void ArtService::tag_moved(uint64_t card, std::shared_ptr<const Snapshot> snap, TagMoves moves)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (tag_new_ && tag_card_in_ == card)
            for (TagMove& m : moves)
                tag_in_.push_back(std::move(m));
        else
            tag_in_.swap(moves);
        tag_card_in_ = card;
        tag_snap_in_.swap(snap);
        tag_new_ = true;
    }
    cv_.notify_one();
}

void ArtService::tag_take()
{
    uint64_t card;
    std::shared_ptr<const Snapshot> snap;
    TagMoves in;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!tag_new_ || (apart_ && tag_card_in_ != kTagsArea))
            return;
        tag_new_ = false;
        card = tag_card_in_;
        snap.swap(tag_snap_in_);
        in.swap(tag_in_);
    }
    if (card != tag_card_ || !snap)
        tag_drop();
    else if (plays_snap_ && plays_snap_->gen() >= tag_gen_)
        tag_keys_.clear();
    if (!snap)
        return;
    tag_work_.erase(tag_work_.begin(), tag_work_.begin() + (std::ptrdiff_t)tag_at_);
    tag_at_ = 0;
    for (TagMove& m : in)
        tag_work_.push_back(std::move(m));
    tag_card_ = card;
    tag_gen_ = snap->gen();
    tag_snap_ = std::move(snap);
    std::vector<uint64_t> ids;
    ids.reserve(tag_work_.size());
    for (const TagMove& m : tag_work_)
        ids.push_back(m.id);
    std::vector<uint32_t> at = play_tracks(*tag_snap_, ids);
    std::vector<std::string> paths;
    std::vector<uint8_t> ok;
    tag_snap_->paths(at, paths, ok);
    tag_cur_.assign(tag_work_.size(), 0);
    tag_left_.clear();
    for (size_t i = 0; i < tag_work_.size(); i++) {
        TagMove& m = tag_work_[i];
        m.track = at[i];
        if (ok[i])
            tag_cur_[i] = lrc_store_key(track_key(paths[i], track_sub(tag_snap_->track(at[i]))));
        if (!(m.kind & kTagLyric))
            continue;
        for (uint64_t k : {tag_cur_[i], m.key, m.old_key})
            if (k) {
                tag_keys_.push_back(k);
                tag_left_.push_back({k, (uint32_t)i});
            }
    }
    std::sort(tag_keys_.begin(), tag_keys_.end());
    tag_keys_.erase(std::unique(tag_keys_.begin(), tag_keys_.end()), tag_keys_.end());
    std::sort(tag_left_.begin(), tag_left_.end());
    if (tag_work_.empty())
        tag_snap_.reset();
}

void ArtService::tag_one(size_t i, LrcDone& d)
{
    TagMove& m = tag_work_[i];
    if (!m.kind)
        return;
    if (m.kind & kTagLyric) {
        uint64_t keys[] = {tag_cur_[i], m.key, m.old_key};
        bool had = false, gone = false, shown = false;
        PathRec tp;
        StoreIndex& ix = stores(tag_snap_->path(m.track, tp) && area_rel(tp.path)).lrc;
        for (size_t k = 0; k < 3; k++) {
            if (!keys[k] || std::find(keys, keys + k, keys[k]) != keys + k)
                continue;
            struct stat st;
            PathRec pr;
            if (stat(ix.path(keys[k]).c_str(), &st) == 0 && !hand_copy(ix.path(keys[k]))) {
                if (!had && tag_snap_->path(m.track, pr)) {
                    LrcSource src =
                        lyrics_for(*tag_snap_, m.track, lrc_path(media_path(card_root_, board::kUserArea, pr.path)))
                            .source;
                    shown = src != LrcSource::Beside && src != LrcSource::Tag;
                }
                had = true;
                if (!evict_key(ix, FetchKind::Lyrics, keys[k], false)) {
                    fprintf(stderr, "funeos: art lyric %016llx not removed: %s\n", (unsigned long long)keys[k],
                            strerror(errno));
                    continue;
                }
                gone = true;
            }
            tag_unmark(FetchKind::Lyrics, keys[k]);
        }
        if (gone)
            d.gone.push_back({m.id, shown});
    }
    for (TagArtist& a : m.artists) {
        tag_unmark(FetchKind::Artist, a.key);
        tag_arts_.push_back(std::move(a));
    }
    m.kind = 0;
}

void ArtService::tag_unmark(FetchKind kind, uint64_t key)
{
    tabs().marks.drop((uint8_t)kind, key, 0);
    if (apart_)
        tag_marks_.push_back({kind, key});
}

bool ArtService::tags_due() const
{
    if (tag_new_ && tag_card_in_ == kTagsArea)
        return true;
    if (tag_card_ != kTagsArea)
        return false;
    return tag_at_ < tag_work_.size() ||
           (!tag_arts_.empty() && (!area_art_ || (area_art_->settled() && !area_art_->walk_failed())));
}

void ArtService::tag_stores()
{
    if (!apart_) {
        if (ix_due())
            ix_step();
        return;
    }
    if (st_[1].due)
        stores_start(1);
    if (!tabs().on)
        tabs().open(area_dir_);
}

bool ArtService::tag_live()
{
    if (tag_card_ == kTagsArea)
        return *board::kUserArea && !fetch_stopped(apart_);
    return tag_card_ && log_ && log_->card() == tag_card_ && !card_dir_.empty() && tabs().on && !fetch_stopped() &&
           !tabs().read_only();
}

void ArtService::tag_drop()
{
    tag_work_.clear();
    tag_cur_.clear();
    tag_left_.clear();
    tag_keys_.clear();
    if (!tag_arts_.empty())
        fprintf(stderr, "funeos: art %zu artist id moves dropped, the tag work stopped\n", tag_arts_.size());
    tag_arts_.clear();
    tag_arts_held_ = false;
    tag_snap_.reset();
    tag_at_ = 0;
    tag_gen_ = 0;
    tag_card_ = 0;
}

void ArtService::tag_step(LrcDone& d)
{
    tag_take();
    if (apart_ && tag_card_ != kTagsArea)
        return;
    tag_art();
    if (tag_at_ >= tag_work_.size())
        return;
    tag_stores();
    if (!tag_live()) {
        tag_drop();
        return;
    }
    for (int64_t t0 = mono_ns();
         tag_at_ < tag_work_.size() && mono_ns() - t0 < kWalkEveryNs && !fetch_stopped(apart_); tag_at_++)
        tag_one(tag_at_, d);
    if (tag_at_ >= tag_work_.size()) {
        tag_work_.clear();
        tag_cur_.clear();
        tag_left_.clear();
        tag_snap_.reset();
        tag_at_ = 0;
    }
    note_fill();
    tag_art();
}

void ArtService::tag_now(uint64_t key, LrcDone& d)
{
    if (apart_ && tag_card_ != kTagsArea)
        return;
    auto it = std::lower_bound(tag_left_.begin(), tag_left_.end(), std::make_pair(key, (uint32_t)0));
    if (it == tag_left_.end() || it->first != key)
        return;
    tag_stores();
    if (!tag_live()) {
        tag_drop();
        return;
    }
    for (; it != tag_left_.end() && it->first == key; ++it)
        tag_one(it->second, d);
    note_fill();
}

bool ArtService::tag_due(uint64_t key) const
{
    auto it = std::lower_bound(tag_left_.begin(), tag_left_.end(), std::make_pair(key, (uint32_t)0));
    for (; it != tag_left_.end() && it->first == key; ++it)
        if (tag_work_[it->second].kind)
            return true;
    return false;
}

void ArtService::tag_idle(const Snapshot* s, uint32_t t)
{
    LrcDone d;
    d.kind = LrcJob::Probe;
    if (s) {
        tag_take();
        if (!tag_left_.empty())
            tag_now(track_store_key(*s, t), d);
    } else {
        tag_step(d);
    }
    if (d.gone.empty())
        return;
    std::lock_guard<std::mutex> l(mu_);
    lrc_done_.push_back(std::move(d));
}

bool ArtService::tag_late(const LrcJob& j, uint64_t key)
{
    return tag_gen_ && j.snap && j.snap->gen() < tag_gen_ &&
           std::binary_search(tag_keys_.begin(), tag_keys_.end(), key) &&
           (tag_card_ == kTagsArea || (!apart_ && log_ && log_->card() == tag_card_));
}

void ArtService::tag_art()
{
    if (tag_arts_.empty())
        return;
    std::stable_sort(tag_arts_.begin(), tag_arts_.end(),
                     [](const TagArtist& a, const TagArtist& b) { return a.key < b.key; });
    size_t w = 0;
    for (size_t r = 0; r < tag_arts_.size(); r++)
        if (w && tag_arts_[w - 1].key == tag_arts_[r].key)
            tag_arts_[w - 1].now = std::move(tag_arts_[r].now);
        else if (w++ != r)
            tag_arts_[w - 1] = std::move(tag_arts_[r]);
    tag_arts_.erase(tag_arts_.begin() + (std::ptrdiff_t)w, tag_arts_.end());
    if (!artists_ || (apart_ && !area_art_)) {
        tag_arts_.clear();
        tag_arts_held_ = false;
        return;
    }
    bool same = apart_ ? tag_card_ == kTagsArea : log_ && log_->card() == tag_card_;
    if (!same || fetch_stopped(apart_)) {
        fprintf(stderr, "funeos: art %zu artist id moves dropped, %s\n", tag_arts_.size(),
                fetch_stopped(apart_) ? "fetching stopped" : "the card changed");
        tag_arts_.clear();
        tag_arts_held_ = false;
        return;
    }
    PushCode g = walk_gate();
    if (g == PushCode::Busy)
        return;
    if (g != PushCode::Ok) {
        if (!tag_arts_held_)
            fprintf(stderr, "funeos: art %zu artist id moves wait, %s\n", tag_arts_.size(),
                    g == PushCode::NoSpace    ? "the art store has no space"
                    : g == PushCode::ReadOnly ? "the art store is read only"
                                              : "the art store walk failed");
        tag_arts_held_ = true;
        return;
    }
    tag_arts_held_ = false;
    std::vector<TagArtist> arts;
    arts.swap(tag_arts_);
    bool gone = false;
    for (const TagArtist& a : arts) {
        if (!apart_ && area_art_ && a.was != a.now && !a.was.empty() && area_art_->drawn(a.key).mbid == a.was)
            gone = area_leave(a.key, false) || gone;
        const ArtistEntry* e = art_entry(a.key);
        if (a.was == a.now || !e || e->mbid.empty() || e->mbid != a.was || !unit_source(e->source) ||
            art().source(a.key))
            continue;
        std::string name = e->name;
        if (!art().remove(name, nullptr, false))
            continue;
        log_away({a.key});
        std::lock_guard<std::mutex> l(mu_);
        renders_.erase(std::remove(renders_.begin(), renders_.end(), a.key), renders_.end());
        gone = true;
    }
    area_drop();
    if (gone) {
        art_moved();
        if (apart_)
            stat_area();
        else
            stat_card();
    }
}

void ArtService::wake_finds()
{
    uint32_t open = log_ ? log_->opened() : 0;
    bool fresh = woke_open_.exchange(open) != open;
    if (!fresh && !finds_owed_.exchange(false))
        return;
    {
        std::lock_guard<std::mutex> l(mu_);
        finds_due_ = true;
    }
    cv_.notify_one();
}

void ArtService::push_job(PushJob& j)
{
    if (j.area && !apart_) {
        std::lock_guard<std::mutex> l(mu_);
        push_busy(j);
        return;
    }
    PushDone d;
    d.kind = j.kind;
    d.id = j.id;
    d.push = j.push;
    BanDone ban;
    bool post = true, keys = false, twin = false;
    PushGate gate = [this] { return full_gate(); };
    LogProv prov;
    prov.by_kind = j.by;
    prov.by = j.install;
    LogProv here;
    here.by_kind = LogBy::Unit;
    switch (j.kind) {
    case PushJob::Begin: {
        d.code = j.head.full ? walk_gate() : PushCode::Ok;
        if (d.code != PushCode::Ok) {
            active_push_ = 0;
            break;
        }
        uint64_t key = artist_key(j.head.name);
        ArtistEntry was = store_.drawn(key);
        d.code = store_.begin(j.head, d.offset, d.crc, &gate);
        active_push_ = d.code == PushCode::Ok && d.offset < j.head.total ? j.push : 0;
        if (active_push_) {
            push_prov_ = prov;
            push_name_ = j.head.name;
        } else if (d.code == PushCode::Ok) {
            log_photo(key, prov);
        }
        ArtistEntry now = store_.drawn(key);
        keys = d.code == PushCode::Ok &&
               (now.crc != was.crc || now.full != was.full || now.fx != was.fx || now.fy != was.fy);
        if (d.code == PushCode::Ok && !keys)
            publish_entry(bd_key_);
        break;
    }
    case PushJob::Data:
        if (j.push != active_push_ || !active_push_) {
            post = false;
            break;
        }
        if (store_.pushing_full() && bt_play_.load()) {
            store_.close();
            d.code = PushCode::Busy;
            d.offset = j.offset;
            active_push_ = 0;
            failed_push_ = j.push;
            failed_code_ = d.code;
            break;
        }
        d.code = store_.data(j.offset, j.bytes.data(), j.bytes.size());
        d.offset = j.offset;
        post = d.code != PushCode::Ok;
        if (post) {
            active_push_ = 0;
            failed_push_ = j.push;
            failed_code_ = d.code;
        }
        break;
    case PushJob::End: {
        if (j.push != active_push_ || !active_push_) {
            d.code = j.push && j.push == failed_push_ ? failed_code_ : PushCode::Refused;
            break;
        }
        active_push_ = 0;
        uint64_t key = artist_key(push_name_);
        ArtistEntry was = store_.drawn(key);
        d.code = store_.end(j.crc, made_now());
        publish_read();
        ArtistEntry now = store_.drawn(key);
        bool moved = now.crc != was.crc || now.full != was.full || now.fx != was.fx || now.fy != was.fy;
        keys = d.code == PushCode::Ok || ((d.code == PushCode::NoSpace || d.code == PushCode::WriteError) && moved);
        if (keys)
            log_photo(key, push_prov_);
        break;
    }
    case PushJob::List:
        d.code = walk_gate();
        if (d.code != PushCode::Ok)
            break;
        d.entries = store_.listed();
        d.entries.erase(std::remove_if(d.entries.begin(), d.entries.end(),
                                       [](const ArtistEntry& e) { return svc_source(e.source); }),
                        d.entries.end());
        d.bytes = store_.bytes() - store_.svc_bytes();
        d.src_bytes = store_.src_bytes();
        d.free = art_free();
        d.cap = d.bytes + (d.free > 0 ? (uint64_t)d.free : 0);
        break;
    case PushJob::Del: {
        d.code = walk_gate();
        if (d.code != PushCode::Ok)
            break;
        uint64_t key = artist_key(j.name);
        if (j.hide && unit_source(store_.drawn(key).source)) {
            d.code = PushCode::NotFound;
            break;
        }
        const ArtistEntry* had = art_entry(key);
        bool unit = had && unit_source(had->source);
        twin = area_leave(key, unit || !store_.drawn(key).key);
        keys = store_.remove(j.name, &d.code);
        if (area_art_ && !twin && unit && d.code == PushCode::Ok)
            area_gone_.push_back({key, j.name, false, true, {}});
        if (keys)
            log_photo(key, prov);
        std::lock_guard<std::mutex> l(mu_);
        renders_.erase(std::remove(renders_.begin(), renders_.end(), key), renders_.end());
        break;
    }
    case PushJob::Tag: {
        d.code = walk_gate();
        if (d.code != PushCode::Ok)
            break;
        uint64_t key = artist_key(j.name);
        if (j.hide && unit_source(store_.drawn(key).source)) {
            d.code = PushCode::NotFound;
            break;
        }
        uint8_t had = store_.origin(key);
        d.code = store_.tag(j.name, j.head.origin) ? PushCode::Ok : PushCode::NotFound;
        if (store_.origin(key) != had)
            art_rev_++;
        if (d.code == PushCode::Ok)
            log_photo(key, prov);
        break;
    }
    case PushJob::Import:
    case PushJob::UnitImport: {
        post = false;
        bool unit = j.kind == PushJob::UnitImport;
        ImportDone done{unit ? j.head.source : j.head.source.substr(4), j.ref, import_job(j), unit};
        keys = done.code == PushCode::Ok || done.code == PushCode::NoSpace || done.code == PushCode::WriteError;
        if (keys) {
            LogProv svc;
            svc.by_kind = LogBy::Service;
            log_photo(artist_key(j.head.name), svc);
        }
        std::lock_guard<std::mutex> l(mu_);
        import_done_.push_back(std::move(done));
        break;
    }
    case PushJob::Block: {
        post = false;
        uint64_t key = artist_key(j.name);
        PushCode c = PushCode::Ok;
        ArtistEntry was = art().drawn(key);
        twin = area_leave(key, true);
        keys = art().block(key, c, twin && !was.key);
        if (!apart_ && area_art_ && !twin && c == PushCode::Ok && unit_source(was.source))
            area_gone_.push_back({key, j.name, false, true, {}});
        ban = {j.name, c, c == PushCode::WriteError ? errno : 0};
        if (keys)
            log_photo(key, here);
        publish_blocks();
        std::lock_guard<std::mutex> l(mu_);
        renders_.erase(std::remove(renders_.begin(), renders_.end(), key), renders_.end());
        break;
    }
    case PushJob::SvcClear: {
        post = false;
        std::vector<uint64_t> gone;
        keys = store_.drop_svc(j.head.source, &gone) > 0;
        log_away(gone);
        publish_blocks();
        break;
    }
    case PushJob::Ban: {
        post = false;
        std::vector<ArtBan> added, dropped;
        PushCode c = art().ban(j.name, j.crc, &added, &dropped);
        int err = c == PushCode::WriteError ? errno : 0;
        ban = {j.name, c, err};
        keys = c == PushCode::Ok;
        uint64_t key = artist_key(j.name);
        if (keys) {
            log_photo(key, here);
            log_bans(j.name, added, dropped);
        }
        for (const ArtBan& b : !apart_ && area_art_ ? added : std::vector<ArtBan>()) {
            ArtistEntry e = area_art_->drawn(key);
            if (e.crc == b.crc && e.size == b.size)
                twin = area_leave(key, false) || twin;
            area_gone_.push_back({key, j.name, false, false, b});
        }
        std::lock_guard<std::mutex> l(mu_);
        if (keys)
            renders_.erase(std::remove(renders_.begin(), renders_.end(), key), renders_.end());
        break;
    }
    }
    pushing_ = active_push_ || store_.pushing();
    if (sync_ && artists_ && store_.origins_due())
        store_.flush_origins();
    uint64_t sk = store_.take_stored();
    if (sk && store_.shows_source(sk)) {
        {
            std::lock_guard<std::mutex> l(mu_);
            made_for_ = made_for_ == sk ? 0 : made_for_;
        }
        queue_render(sk);
    }
    area_drop();
    if (keys || twin) {
        art_moved();
        if (apart_)
            stat_area();
        else
            stat_card();
    }
    std::lock_guard<std::mutex> l(mu_);
    if (post)
        push_done_.push_back(std::move(d));
    if (j.kind == PushJob::Ban || j.kind == PushJob::Block)
        ban_done_.push_back(std::move(ban));
}

PushCode ArtService::walk_gate()
{
    std::lock_guard<std::mutex> l(mu_);
    const ArtistStore& st = art();
    if (st.walk_failed()) {
        int e = st.fail_err();
        return e == ENOSPC ? PushCode::NoSpace : e == EROFS ? PushCode::ReadOnly : PushCode::Failed;
    }
    return (apart_ || !unsettled_) && st.settled() ? PushCode::Ok : PushCode::Busy;
}

int64_t ArtService::art_free()
{
    std::string card;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (art_free_ >= 0)
            return art_free_;
        card = card_root_;
    }
    if (root_.empty())
        return -1;
    bool inside = !card.empty() && (root_ == card || root_.compare(0, card.size() + 1, card + "/") == 0);
    if (inside && !(opts_.card_mount ? opts_.card_mount(card) : mounted(card)))
        return -1;
    std::string p = root_;
    struct statvfs v {};
    for (;;) {
        int e = opts_.fs_stat ? opts_.fs_stat(p, v) : statvfs(p.c_str(), &v) == 0 ? 0 : errno;
        if (!e)
            break;
        std::string up = dir_of(p);
        if ((e != ENOENT && e != ENOTDIR) || up == p || (inside && p == card))
            return -1;
        p = up;
    }
    return (int64_t)((uint64_t)v.f_bavail * v.f_frsize);
}

PushCode ArtService::full_gate()
{
    return bt_play_.load() || art_free() < 0 ? PushCode::Busy : PushCode::Ok;
}

int64_t ArtService::made_now()
{
    std::lock_guard<std::mutex> l(mu_);
    int64_t t = zone_known_ ? ((int64_t)time(nullptr) - zone_) & ~(int64_t)1 : 0;
    return t >= kTouchFrom && t <= INT32_MAX ? t : 0;
}

void ArtService::queue_render(uint64_t key)
{
    if (sync_) {
        if (draw_backdrop(key, false, nullptr) != Draw::Cut)
            renders_done_++;
        if (rendered_ && key == bd_key_)
            decode_backdrop_job(key, store_.drawn(key).crc);
        return;
    }
    std::lock_guard<std::mutex> l(mu_);
    renders_.erase(std::remove(renders_.begin(), renders_.end(), key), renders_.end());
    renders_.push_back(key);
}

bool ArtService::render_cut(void* p)
{
    RenderCtx& c = *(RenderCtx*)p;
    ArtService& s = *c.svc;
    if (s.opts_.on_render)
        s.opts_.on_render();
    if (s.apart_ ? s.quit_.load() || !s.holding_.load() || s.ack_.load() != s.gen_.load() : s.holding_.load()) {
        c.why = CutWhy::Hold;
        return true;
    }
    if (board::kUiRt && c.first && !s.bd_raised_ && !s.sync_ && c.key == c.want && !c.ahead && s.ui_fifo()) {
        s.bd_raised_ = true;
        s.art_nice(0);
    }
    if (s.sync_ || ++c.n % 8)
        return false;
    std::unique_lock<std::mutex> l(s.mu_, std::try_to_lock);
    if (!l.owns_lock())
        return false;
    if (s.held_ && !s.apart_) {
        c.why = CutWhy::Hold;
        return true;
    }
    if (c.first && s.bd_want_ != c.want) {
        c.why = CutWhy::Want;
        return true;
    }
    if (s.apart_)
        return false;
    const uint64_t soft = c.first ? s.soft_id_ : 0;
    auto waits = [&](const Job& j) { return !soft || j.src.id != soft; };
    if (std::any_of(s.jobs_.begin(), s.jobs_.end(), waits) || (s.first_on_ && !s.turned() && waits(s.first_)) ||
        !s.reads_.empty() || !s.gets_.empty() ||
        (!c.first && (s.bd_pending_ || s.cover_pending_ || s.ground_pending_ || s.lay_pending_ || s.fold_pending_ ||
                      s.decode_any() || !s.bt_gets_.empty()))) {
        c.why = CutWhy::Arena;
        return true;
    }
    if (s.pushes_.empty())
        return false;
    PushJob::Kind k = s.pushes_.front().kind;
    if (s.store_.walking() && !(k == PushJob::List || k == PushJob::Tag))
        return false;
    if (k == PushJob::Import || k == PushJob::UnitImport) {
        c.why = CutWhy::Arena;
        return true;
    }
    PushJob pj = std::move(s.pushes_.front());
    s.pushes_.pop_front();
    if (pj.kind == PushJob::Data)
        s.backlog_ -= pj.bytes.size();
    l.unlock();
    if (s.bd_raised_)
        s.art_nice(10);
    s.push_job(pj);
    if (s.bd_raised_)
        s.art_nice(0);
    s.link_done_++;
    s.wake();
    ArtistEntry now = s.art_of(c.key).drawn(c.key);
    if (now.crc != c.crc || now.fx != c.fx || now.fy != c.fy) {
        c.why = CutWhy::Key;
        return true;
    }
    return false;
}

bool ArtService::source_failed(const char* kind, uint64_t key, const ArtistEntry& dr, const std::string& path,
                               const char* what, const std::string& why, bool data)
{
    uint64_t id = photo_id(dr);
    if (&art_of(key) != &store_ && std::exchange(art_said_, id) == id)
        return false;
    bool mine = data && dr.full, drop = mine && !holding_.load() && access(dir_of(path).c_str(), F_OK) == 0;
    fprintf(stderr, "funeos: %s %016llx %s: %s%s\n", kind, (unsigned long long)key, what, why.c_str(),
            drop ? ", source dropped" : mine ? ", card going" : "");
    if (drop) {
        art().drop_full(key);
        art_moved();
    }
    return drop;
}

constexpr size_t kPhotoHead = 4u << 20;
constexpr int kPhotoLarge = 1 << 15;

namespace {

ssize_t photo_head(int fd, int& w, int& h, bool& read)
{
    std::vector<uint8_t> b;
    ssize_t got = 0;
    bool progressive = false;
    for (size_t most = 64u << 10; !read && most <= kPhotoHead; most *= 4) {
        b.resize(most);
        got = pread(fd, b.data(), b.size(), 0);
        read = got > 0 && jpeg_info(b.data(), (size_t)got, w, h, progressive);
        if (got < (ssize_t)most)
            break;
    }
    return got;
}

}

void ArtService::get_photo(const GetJob& j)
{
    GetDone d;
    d.owner = j.owner;
    d.id = j.id;
    d.code = GetCode::NotFound;
    std::string path, root = card_root_ + "/";
    d.photo = store_.drawn(j.photo, &path);
    bool in = d.photo.key && d.photo.size <= kSrcMaxBytes && path.compare(0, root.size(), root) == 0, read = false;
    int fd = in ? ::open(path.c_str(), O_RDONLY | O_CLOEXEC) : -1;
    struct stat st {};
    if (fd >= 0 && fstat(fd, &st) == 0 && st.st_size == (off_t)d.photo.size)
        photo_head(fd, d.w, d.h, read);
    if (fd >= 0)
        ::close(fd);
    if (read) {
        d.code = GetCode::Ok;
        d.file = path.substr(root.size());
    } else if (holding_.load()) {
        d.code = GetCode::Busy;
    }
    std::lock_guard<std::mutex> l(mu_);
    get_done_.push_back(std::move(d));
}

void ArtService::photo_side(const ArtSource& s)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (sides_.count(s.id))
            return;
    }
    std::string path;
    ArtistEntry dr = art_of(s.photo).drawn(s.photo, &path);
    if (!dr.key || photo_id(dr) != s.id)
        return;
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC), w = 0, h = 0;
    if (fd < 0)
        return;
    bool read = false;
    ssize_t got = photo_head(fd, w, h, read);
    ::close(fd);
    if (got <= 0)
        return;
    int side = read ? std::min(w, h) : got < (ssize_t)kPhotoHead ? 0 : kPhotoLarge;
    std::lock_guard<std::mutex> l(mu_);
    sides_[s.id] = sides_new_[s.id] = side;
}

bool ArtService::take_sides(std::unordered_map<uint64_t, int>& out)
{
    std::lock_guard<std::mutex> l(mu_);
    for (const auto& s : sides_new_)
        out[s.first] = s.second;
    return !std::exchange(sides_new_, {}).empty();
}

ArtStatus ArtService::photo_jpeg(const ArtSource& s, int side, std::vector<uint8_t>& jpg, std::string* why,
                                 size_t& need, std::atomic<bool>* stop)
{
    std::string path;
    ArtistStore& st = art_of(s.photo);
    ArtistEntry dr = st.drawn(s.photo, &path);
    if (!dr.key || photo_id(dr) != s.id)
        return ArtStatus::Stopped;
    crash::PathScope at(path.c_str());
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        bool gone = errno == ENOENT;
        *why = strerror(errno);
        if (!gone || dr.full) {
            source_failed("photo tile", s.photo, dr, path, "not read", *why, gone);
        } else if (st.drop(s.photo)) {
            art_due_ = art_due_ || (!apart_ && &st != &store_);
            art_moved();
        }
        return ArtStatus::Io;
    }
    RenderPoll poll;
    if (stop)
        poll = {[](void* p) { return ((std::atomic<bool>*)p)->load(); }, stop};
    RenderStats stats;
    Render r = render_backdrop(fd, side, side, dr.fx, dr.fy, arena_, poll, jpg, &stats, why);
    ::close(fd);
    need = stats.want;
    if (r == Render::Ok)
        return ArtStatus::Ok;
    if (stop && stop->load())
        return ArtStatus::Stopped;
    if (r == Render::Held)
        return ArtStatus::Held;
    bool data = r == Render::Refused || r == Render::Failed;
    source_failed("photo tile", s.photo, dr, path, "not rendered", *why, data);
    return data ? ArtStatus::Failed : r == Render::Io ? ArtStatus::Io : ArtStatus::Capped;
}

ArtStatus ArtService::decode_photo(const ArtSource& s, Thumbs& out, std::string* why)
{
    std::vector<uint8_t> jpg;
    ArtStatus st = photo_jpeg(s, thumb_top(out.want), jpg, why, out.need);
    return st == ArtStatus::Ok ? decode_art_mem(jpg.data(), jpg.size(), arena_, out, why) : st;
}

ArtService::Draw ArtService::draw_backdrop(uint64_t key, bool first, Backdrop* img, Image* rows)
{
    cut_why_ = CutWhy::None;
    rendered_ = false;
    if (!arena_ready())
        return Draw::None;
    uint64_t want = 0;
    bool ahead = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        want = bd_want_;
        ahead = bd_want_ahead_;
    }
    for (int round = 0; round < 2; round++) {
        std::string path, why;
        ArtistStore& from = art_of(key);
        ArtistEntry dr = from.drawn(key, &path);
        if (!dr.key)
            return Draw::None;
        ArtSource photo;
        photo.id = photo_id(dr);
        std::string rp = from.render_path(dr);
        if (bad_status(photo) != ArtStatus::Ok)
            return img || rows ? Draw::None : Draw::Ok;
        auto same = [&](const ArtistEntry& m) {
            return m.key == dr.key && m.crc == dr.crc && m.fx == dr.fx && m.fy == dr.fy;
        };
        if (!img && !rows && (access(rp.c_str(), F_OK) == 0 || (same(bd_mem_e_) && !bd_mem_.empty())))
            return Draw::Ok;
        auto failed = [&](const char* what, bool data) {
            return source_failed("backdrop", key, dr, path, what, why, data);
        };
        int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            if (errno != ENOENT) {
                why = strerror(errno);
                failed("not read", false);
                return Draw::None;
            }
            if (dr.full) {
                why = "source missing";
                if (failed("not read", true))
                    continue;
                return Draw::None;
            }
            if (from.drop(key)) {
                art_due_ = art_due_ || (!apart_ && &from != &store_);
                art_moved();
            }
            return Draw::None;
        }
        struct stat st {};
        fstat(fd, &st);
        std::vector<uint8_t> b(std::min<size_t>((size_t)st.st_size, 256u << 10));
        ssize_t got = pread(fd, b.data(), b.size(), 0);
        int fw = 0, fh = 0;
        bool fast = got > 0 && jpeg_frame(b.data(), (size_t)got, fw, fh) && fw == bd_w_ && fh == bd_h_;
        if (fast) {
            ::close(fd);
            if (!img && !rows)
                return Draw::Ok;
            if ((size_t)got != (size_t)st.st_size && !read_file(path, b, std::max<size_t>(kArtArena, max_bytes_))) {
                why = strerror(errno ? errno : EIO);
                failed("not read", false);
                return Draw::None;
            }
            bd_decoded_++;
            ArtStatus ds = decode_bd(b, img, rows, &why);
            if (ds == ArtStatus::Ok)
                return Draw::Ok;
            if (failed("not decoded", ds == ArtStatus::Failed))
                continue;
            return Draw::None;
        }
        if (img || rows) {
            std::vector<uint8_t> rb;
            bool have = read_file(rp, rb, kArtArena);
            if (!have && same(bd_mem_e_) && !bd_mem_.empty()) {
                rb = bd_mem_;
                have = true;
            }
            if (have) {
                bd_decoded_++;
                if (decode_bd(rb, img, rows, &why) == ArtStatus::Ok) {
                    ::close(fd);
                    return Draw::Ok;
                }
                if (unlink(rp.c_str()) == 0)
                    fsync_dir(dir_of(rp));
            }
        }
        RenderCtx ctx{this, key, want, dr.crc, dr.fx, dr.fy, first, ahead, 0, CutWhy::None};
        RenderPoll poll{render_cut, &ctx};
        std::vector<uint8_t> out;
        std::vector<uint8_t>().swap(b);
        struct Shown {
            ArtService* s;
            Backdrop* img;
            Image* rows;
            std::vector<uint32_t> px;
        } shown{this, img, rows, std::vector<uint32_t>(img || rows ? (size_t)bd_w_ : 0)};
        RenderRows also;
        if (img || (rows && row_shade_)) {
            bd_start(img, rows);
            also.ctx = &shown;
            also.put = [](void* p, int y, const unsigned char* rgb) {
                Shown& d = *(Shown*)p;
                rgb_row(rgb, d.px);
                d.s->bd_row(d.img, d.rows, y, d.px.data());
            };
        }
        Render r = render_backdrop(fd, bd_w_, bd_h_, dr.fx, dr.fy, arena_, poll, out, nullptr, &why, also);
        ::close(fd);
        if (r == Render::Cut) {
            cut_why_ = ctx.why == CutWhy::None ? CutWhy::Hold : ctx.why;
            return Draw::Cut;
        }
        if (r != Render::Ok) {
            bool data = r == Render::Refused || r == Render::Failed;
            if (failed("not rendered", data))
                continue;
            if (data && !dr.full && !holding_.load())
                mark_bad(photo);
            return Draw::None;
        }
        rendered_ = true;
        bd_late_e_ = dr;
        bd_late_card_ = &from == &store_;
        bd_late_ = std::move(out);
        if (!also.put)
            bd_late_write();
        else
            bd_decoded_++;
        return Draw::Ok;
    }
    return Draw::None;
}

void ArtService::bd_late_write()
{
    if (bd_late_.empty())
        return;
    std::vector<uint8_t> b = std::exchange(bd_late_, {});
    bool keep = writable_ && bd_late_card_, kept = keep && store_.write_render(bd_late_e_, b);
    if (keep && !kept)
        fprintf(stderr, "funeos: backdrop %016llx render not written: %s\n", (unsigned long long)bd_late_e_.key,
                strerror(errno ? errno : EIO));
    if (!kept) {
        bd_mem_e_ = bd_late_e_;
        bd_mem_ = std::move(b);
    }
}

void ArtService::photo_make(uint64_t key)
{
    if (!sync_) {
        std::lock_guard<std::mutex> l(mu_);
        renders_.erase(std::remove(renders_.begin(), renders_.end(), std::exchange(made_for_, 0)), renders_.end());
        made_for_ = std::find(renders_.begin(), renders_.end(), key) == renders_.end() ? key : 0;
    }
    if (key)
        queue_render(key);
    cv_.notify_one();
}

void ArtService::backdrop(uint64_t key, uint32_t crc, uint64_t keep, bool ahead, long fold_kb)
{
    ahead = ahead && key;
    {
        std::lock_guard<std::mutex> l(mu_);
        bd_fold_ = {key, ahead ? -1 : fold_kb};
    }
    if (sync_ && sync_hold_ && key) {
        if (ahead) {
            BackdropDone d;
            d.key = key;
            d.crc = crc;
            d.ahead = true;
            std::lock_guard<std::mutex> l(mu_);
            bd_done_.push_back(std::move(d));
            return;
        }
        sync_bd_ = key;
        sync_bd_crc_ = crc;
        return;
    }
    if (sync_) {
        sync_bd_ = 0;
        decode_backdrop_job(key, crc, ahead);
        if (!key && keep)
            publish_entry(keep);
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        if (key && !ahead)
            visible_locked();
        bd_want_ = key;
        bd_want_crc_ = crc;
        bd_want_ahead_ = ahead;
        bd_pending_ = key != 0;
        photo_due_ = key && !ahead;
        if (!ahead)
            bd_keep_ = key ? 0 : keep;
    }
    cv_.notify_one();
}

void ArtService::art_nice(int n)
{
    std::lock_guard<std::mutex> l(nice_mu_);
    nice_want_ = n;
    if (enter_on_)
        return;
    if (opts_.set_nice)
        opts_.set_nice(n);
    else
        lower_priority(n, false);
}

void ArtService::enter_nice(bool on)
{
    bool flip = false;
    {
        std::lock_guard<std::mutex> l(nice_mu_);
        flip = on != enter_ask_;
        enter_ask_ = on;
        pid_t t = tid_.load();
        if (t && on != enter_on_) {
            enter_on_ = on;
            int n = on ? 19 : nice_want_;
            int rc = plat::set_nice(t, n);
            if (log_info_on())
                log_info("funeos: art enter nice %d rc %d reads %d at %lld ms\n", n, rc,
                         ::getpriority(PRIO_PROCESS, (id_t)t), (long long)(mono_ns() / 1000000));
        }
    }
    if (!flip)
        return;
    {
        std::lock_guard<std::mutex> l(mu_);
        enter_hold_ = on;
    }
    cv_.notify_all();
}

void ArtService::enter_wait(std::unique_lock<std::mutex>& l)
{
    int64_t t0 = mono_ns();
    cv_.wait(l, [this] { return quit_ || !enter_hold_ || (held_ && ack_.load() != gen_.load()); });
    int64_t t1 = mono_ns();
    if (log_info_on())
        log_info("funeos: art enter held %lld ms, free at %lld ms\n", (long long)((t1 - t0) / 1000000),
                 (long long)(t1 / 1000000));
}

void ArtService::decode_backdrop_job(uint64_t key, uint32_t crc, bool ahead)
{
    BackdropDone d;
    d.key = key;
    d.crc = crc;
    d.ahead = ahead;
    int64_t t0 = timing_ns();
    if (artists_ && key) {
        const int* shade;
        const int* fold;
        uint32_t bg;
        long fold_kb;
        {
            std::lock_guard<std::mutex> l(mu_);
            shade = shade_;
            fold = fold_shade_;
            bg = shade_bg_;
            fold_kb = !ahead && bd_fold_.first == key ? bd_fold_.second : -1;
            bd_raised_ = board::kUiRt && ui_fifo() && key == bd_want_ && !ahead;
        }
        if (bd_raised_)
            art_nice(0);
        bool rows = board::kBackdropRows && shade;
        std::shared_ptr<Image> plain = shade ? std::make_shared<Image>() : nullptr;
        std::shared_ptr<Image> folded;
        if (rows && fold && fold_kb >= 0 && cover_room("fold", key ^ (uint64_t)crc << 32, fold_kb))
            folded = std::make_shared<Image>();
        size_t px = (size_t)bd_w_ * bd_h_;
        fly_bytes_ =
            (rows ? 0 : px * sizeof(X888::T)) + (plain ? px * sizeof(Pix) : 0) + (folded ? px * sizeof(Pix) : 0);
        row_shade_ = shade;
        row_fold_ = folded ? fold : nullptr;
        row_folded_ = folded.get();
        row_bg_ = bg;
        SideMeter meter(side_now(), shade, bg);
        d.side = meter.gen();
        row_meter_ = rows ? &meter : nullptr;
        Draw r = draw_backdrop(key, true, rows ? nullptr : &d.img, rows ? plain.get() : nullptr);
        row_shade_ = row_fold_ = nullptr;
        row_folded_ = nullptr;
        row_meter_ = nullptr;
        if (r == Draw::Ok && plain) {
            for (int y = 0; y < d.img.h && !rows; y++)
                meter.row(y, [&](int x) { return d.img.mem[d.img.index(x, y)]; });
            meter.finish();
            if (rows) {
                meter.darken(*plain);
            } else {
                meter.darken(d.img);
                shade_frame(d.img, *plain, shade, bg);
            }
            if (folded)
                meter.darken(*folded);
        }
        if (bd_raised_)
            art_nice(10);
        bd_raised_ = false;
        fly_bytes_ = 0;
        if (r == Draw::Cut) {
            std::lock_guard<std::mutex> l(mu_);
            if (cut_why_ != CutWhy::Want && bd_want_ == key && !bd_pending_) {
                bd_pending_ = true;
                bd_yield_ = cut_why_ == CutWhy::Arena;
            }
            return;
        }
        d.ok = r == Draw::Ok;
        if (d.ok) {
            d.plain = std::move(plain);
            d.folded = std::move(folded);
        } else {
            d.img = Backdrop{};
        }
    }
    if (d.ok && !apart_)
        store_.touch(key, (int64_t)time(nullptr));
    if (key && !ahead)
        publish_entry(key);
    if (t0)
        log_info("funeos: backdrop %016llx %s in %.1f ms%s%s%s\n", (unsigned long long)key,
                 d.ok ? "decoded" : "failed", ms(mono_ns() - t0), ahead ? ", ahead" : "", d.folded ? ", folded" : "",
                 bd_late_.empty() ? "" : ", made");
    {
        std::lock_guard<std::mutex> l(mu_);
        bd_done_.push_back(std::move(d));
    }
    if (!bd_late_.empty()) {
        wake();
        bd_late_write();
    }
}

void ArtService::done_parts(std::vector<std::pair<const void*, size_t>>& out)
{
    std::lock_guard<std::mutex> l(mu_);
    for (const LayDone& d : lay_done_)
        if (d.dst)
            out.push_back({d.dst->mem.data(), d.dst->mem.size() * sizeof(Pix)});
    auto frame = [&out](const std::shared_ptr<Image>& f) {
        if (f)
            out.push_back({f->mem.data(), f->mem.size() * sizeof(Pix)});
    };
    for (const BackdropDone& d : bd_done_) {
        out.push_back({d.img.mem.data(), d.img.mem.size() * sizeof(X888::T)});
        frame(d.plain);
        frame(d.folded);
    }
    for (const CoverDone& d : cover_done_) {
        out.push_back({d.img.mem.data(), d.img.mem.size() * sizeof(X888::T)});
        frame(d.plain);
        frame(d.folded);
    }
    for (const GroundDone& d : ground_done_)
        if (d.frame)
            out.push_back({d.frame->mem.data(), d.frame->mem.size() * sizeof(Pix)});
    for (const FoldDone& d : fold_done_)
        frame(d.frame);
    for (const DecodeSlot& s : decodes_)
        for (const DecodeDone& d : s.done)
            if (d.img)
                out.push_back({d.img->mem.data(), d.img->mem.size() * sizeof(Pix)});
}

size_t ArtService::done_bytes(const void* skip)
{
    std::lock_guard<std::mutex> l(mu_);
    size_t n = 0;
    for (const LayDone& d : lay_done_)
        n += d.dst && d.dst->mem.data() != skip ? d.dst->mem.size() * sizeof(Pix) : 0;
    auto frame = [](const std::shared_ptr<Image>& f) { return f ? f->mem.size() * sizeof(Pix) : 0; };
    for (const BackdropDone& d : bd_done_)
        n += d.img.mem.size() * sizeof(X888::T) + frame(d.plain) + frame(d.folded);
    for (const CoverDone& d : cover_done_)
        n += d.img.mem.size() * sizeof(X888::T) + frame(d.plain) + frame(d.folded);
    for (const GroundDone& d : ground_done_)
        n += d.frame ? d.frame->mem.size() * sizeof(Pix) : 0;
    for (const FoldDone& d : fold_done_)
        n += frame(d.frame);
    for (const DecodeSlot& s : decodes_)
        for (const DecodeDone& d : s.done)
            n += d.img ? d.img->mem.size() * sizeof(Pix) : 0;
    return n;
}

bool ArtService::take_backdrop(BackdropDone& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (bd_done_.empty())
        return false;
    out = std::move(bd_done_.back());
    bd_done_.clear();
    return true;
}

long cover_need_kb(int w, int h)
{
    uint64_t px = (uint64_t)w * h;
    if constexpr (board::kBackdropRows)
        return (long)(256 + ((px * 2 * sizeof(Pix) + px) >> 10));
    return (long)(256 + ((px * 4 + px * sizeof(Pix) + px) >> 10));
}

long ground_need_kb(int w, int h, bool frame)
{
    return 256 + (frame ? (long)(((uint64_t)w * h * sizeof(Pix)) >> 10) : 0);
}

long mv_need_kb(int w, int h) { return ground_need_kb(w, h, true) + (long)(((uint64_t)w * h) >> 11); }

long backdrop_need_kb(int w, int h)
{
    if constexpr (board::kBackdropRows)
        return 256 + (long)(((uint64_t)w * h * sizeof(Pix)) >> 10);
    return 256 + (long)(((uint64_t)w * h * (sizeof(X888::T) + sizeof(Pix))) >> 10);
}

long fold_need_kb(int w, int h)
{
    uint64_t px = (uint64_t)w * h;
    return (long)(256 + ((px * sizeof(Pix) + px) >> 10));
}

int cover_radius()
{
    double s = (tok::backdrop_coverSigma / 65536.0) * (tok::u / 65536.0) * (tok::backdrop_coverGrid / 65536.0);
    double q = std::sqrt(4 * s * s + 1);
    int lo = std::max(1, (int)std::floor((q - 1) / 2) * 2 + 1), hi = lo + 2;
    return ((q - lo <= hi - q) ? lo : hi) / 2;
}

void ArtService::cover(CoverAsk a)
{
    if (sync_) {
        {
            std::lock_guard<std::mutex> l(mu_);
            cover_want_ = a.id;
            cover_done_.clear();
        }
        if (a.id)
            cover_job(a);
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        if (a.id)
            visible_locked();
        cover_want_ = a.id;
        cover_pending_ = a.id != 0;
        cover_ask_ = a.id ? std::move(a) : CoverAsk{};
        cover_done_.clear();
    }
    cv_.notify_one();
}

bool ArtService::take_cover(CoverDone& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (cover_done_.empty())
        return false;
    out = std::move(cover_done_.back());
    cover_done_.clear();
    return true;
}

size_t ArtService::gate_left(bool first, long* over)
{
    std::function<bool(long&, long&)> mem;
    long gate;
    {
        std::lock_guard<std::mutex> l(mu_);
        mem = cover_mem_;
        gate = cover_gate_kb_;
    }
    long anon = -1, avail = -1;
    if (!mem || gate <= 0 || !mem(anon, avail) || anon < 0)
        return ~(size_t)0;
    long left = gate - board::kAheadMarginKb - anon;
    if constexpr (board::kRoomByFree)
        if (avail >= 0)
            left = std::min(left, avail - board::kAheadFloorKb);
    left = std::max(left, 0L);
    long more = first && board::kMemFloorKb > 0 && !board::kRoomByFree ? avail - board::kAheadFloorKb - left : 0;
    if (more > 0)
        left += more;
    if (over)
        *over = std::max(more, 0L);
    size_t n = (size_t)left << 10;
    return n > pledge_ ? n - pledge_ : 0;
}

bool ArtService::parked_may(const Parked& p) const
{
    return (!held_ || area_src(p.job.src)) && (!p.fill || (writable_ && (!board::kArtAskedFirst || screen_)));
}

bool ArtService::parked_any() const
{
    return std::any_of(parked_.begin(), parked_.end(), [this](const Parked& p) { return parked_may(p); });
}

bool ArtService::parked_due() const { return parked_any() && mono_ns() >= parked_at_; }

ArtService::Parked ArtService::parked_take()
{
    auto best = parked_.end();
    auto before = [this](const Parked& a, const Parked& b) {
        return a.first != b.first ? a.first != parked_turn_ : a.need < b.need;
    };
    for (auto it = parked_.begin(); it != parked_.end(); ++it)
        if (parked_may(*it) && (best == parked_.end() || before(*it, *best)))
            best = it;
    parked_turn_ = best->first;
    Parked p = std::move(*best);
    parked_.erase(best);
    return p;
}

void ArtService::work_mark(const Job& j)
{
    work_id_ = j.src.id;
    work_px_ = j.px;
    work_first_ = work_drop_ = false;
    work_stop_ = false;
}

void ArtService::park(Job j, bool fill, bool first, size_t need)
{
    bool again = std::exchange(j.waited, true), shed = false, tell = false;
    uint64_t id = j.src.id;
    auto post_stopped = [this](const Parked& p) {
        if (p.fill)
            return false;
        ArtResult r;
        r.id = p.job.src.id;
        r.px = p.job.px;
        r.stopped = true;
        done_.push_back(std::move(r));
        return true;
    };
    {
        std::lock_guard<std::mutex> l(mu_);
        auto same = [&](const Job& q) { return q.src.id == j.src.id && q.px == j.px; };
        if (fill ? held_ : work_drop_ || (first_on_ && same(first_)) || std::any_of(jobs_.begin(), jobs_.end(), same))
            return;
        first = first || (!fill && work_first_);
        Parked p{std::move(j), fill, first, need};
        if (fly_stop_ && p.job.list) {
            shed = post_stopped(p);
        } else {
            if (parked_.empty() || again)
                parked_at_ = mono_ns() + kParkNs;
            parked_.push_back(std::move(p));
            tell = std::find(park_told_.begin(), park_told_.end(), id) == park_told_.end();
            if (tell && park_told_.size() >= kParkTold)
                park_told_.erase(park_told_.begin());
            if (tell)
                park_told_.push_back(id);
            if (parked_.size() > park_max_) {
                auto old = std::find_if(parked_.begin(), parked_.end(), [](const Parked& k) { return k.fill; });
                if (old == parked_.end())
                    old = std::find_if(parked_.begin(), parked_.end(), [](const Parked& k) { return !k.first; });
                if (old == parked_.end())
                    old = parked_.begin();
                shed = post_stopped(*old);
                parked_.erase(old);
            }
        }
    }
    if (shed)
        wake();
    if (tell)
        log_event("funeos: art %016llx waits for memory, needs %zu kB of %zu kB left\n", (unsigned long long)id,
                  need >> 10, gate_left(first) >> 10);
}

void ArtService::memory_freed()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        park_told_.clear();
        if (parked_.empty())
            return;
        parked_at_ = 0;
    }
    cv_.notify_one();
}

namespace {

void not_built(const char* what, uint64_t id, size_t peak)
{
    fprintf(stderr, "funeos: %s %016llx not built, arena peak %zu KiB\n", what, (unsigned long long)id, peak >> 10);
}

}

bool ArtService::cover_room(const char* what, uint64_t id, long need, long* seen, bool dev)
{
    std::function<bool(long&, long&)> mem;
    long gate;
    {
        std::lock_guard<std::mutex> l(mu_);
        mem = cover_mem_;
        gate = cover_gate_kb_;
    }
    if (!mem)
        return true;
    long anon = -1, avail = -1;
    bool ok = mem(anon, avail) && anon >= 0 && avail >= 0 && avail - need >= board::kAheadFloorKb &&
              anon + need <= gate - board::kAheadMarginKb;
    if (seen)
        *seen = avail;
    (dev && ok ? log_info : log_event)("funeos: %s %016llx %s, avail %ld kB anon %ld kB need %ld kB\n", what,
                                       (unsigned long long)id, ok ? "admitted" : "held", avail, anon, need);
    return ok;
}

bool ArtService::tile_cover(const Image& t, int w, int h, Backdrop* x888, Image* plain, Image* folded, size_t& peak,
                            uint32_t& side)
{
    if (t.w <= 0 || t.h <= 0 || t.mem.size() != (size_t)t.w * t.h || w < 4 || h < 4 || !arena_ready())
        return false;
    const int* shade;
    const int* fold;
    uint32_t bg;
    {
        std::lock_guard<std::mutex> l(mu_);
        shade = shade_;
        fold = fold_shade_;
        bg = shade_bg_;
    }
    if ((plain && !shade) || (folded && !fold))
        return false;
    GroundSink gp{plain, shade, bg}, gf{folded, fold, bg};
    FanSink fan;
    if (x888) {
        x888->w = w;
        x888->h = h;
        fan.to[fan.n++] = PixSink{put_backdrop, x888};
    }
    if (plain) {
        plain->w = w;
        plain->h = h;
        fan.to[fan.n++] = PixSink{GroundSink::put, &gp};
    }
    if (folded) {
        folded->w = w;
        folded->h = h;
        fan.to[fan.n++] = PixSink{GroundSink::put, &gf};
    }
    SideMeter meter(side_now(), shade, bg);
    side = meter.gen();
    fan.to[fan.n++] = PixSink{SideMeter::put, &meter};
    PixSink sink{FanSink::put, &fan};
    bool ok = build_blur(
        arena_, [&](int x, int y) { return LiveF::unpack(t.at(x, y)) & 0xFFFFFF; }, t.w, t.h, w, h, [] {}, sink);
    peak = arena_.peak();
    arena_.reset();
    if (ok) {
        meter.finish();
        if (x888)
            meter.darken(*x888);
        for (Image* f : {plain, folded})
            if (f)
                meter.darken(*f);
    }
    return ok;
}

void ArtService::cover_job(CoverAsk& a)
{
    if (opts_.on_cover)
        opts_.on_cover();
    int64_t t0 = timing_ns();
    size_t peak = 0;
    CoverDone d;
    d.id = a.id;
    d.none = a.px > 0 && !stored_rows(a.src, a.alt, a.px, false, nullptr, a.tile);
    d.held = !d.none && !cover_room("cover", a.id, a.need);
    bool shaded, fold;
    {
        std::lock_guard<std::mutex> l(mu_);
        shaded = shade_ != nullptr;
        fold = shaded && a.fold && fold_shade_;
    }
    bool keep = !board::kBackdropRows || !shaded;
    std::shared_ptr<Image> plain = shaded ? std::make_shared<Image>() : nullptr;
    std::shared_ptr<Image> folded = fold ? std::make_shared<Image>() : nullptr;
    d.ok = !d.none && !d.held && tile_cover(a.tile, a.w, a.h, keep ? &d.img : nullptr, plain.get(), folded.get(), peak,
                                            d.side);
    if (d.ok) {
        d.plain = std::move(plain);
        d.folded = std::move(folded);
    } else {
        d.img = Backdrop{};
        if (!d.held && !d.none)
            not_built("cover", a.id, peak);
    }
    if (t0 && d.ok)
        log_info("funeos: cover %016llx built in %.1f ms, arena peak %zu KiB\n", (unsigned long long)a.id,
                 ms(mono_ns() - t0), peak >> 10);
    std::lock_guard<std::mutex> l(mu_);
    if (d.ok)
        covers_built_++;
    if (cover_want_ == a.id)
        cover_done_.push_back(std::move(d));
}

void ArtService::decode(DecodeAsk a)
{
    size_t k = (size_t)a.kind;
    a.at = timing_ns();
    if (sync_) {
        {
            std::lock_guard<std::mutex> l(mu_);
            decodes_[k].want = a.id;
            decodes_[k].done.clear();
        }
        if (a.id)
            decode_job(a);
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        DecodeSlot& d = decodes_[k];
        if (a.id && a.kind >= DecodeFor::Stand && ahead_run_ && run_id_ == a.src.id)
            visible_idle_ = false;
        else if (a.id)
            visible_locked();
        if (d.fly && d.fly != a.id)
            decode_stop_[k] = true;
        d.want = a.id;
        d.done.clear();
        if (a.id && (quit_ || !th_.joinable())) {
            DecodeDone s;
            s.kind = a.kind;
            s.id = a.id;
            s.status = ArtStatus::Failed;
            s.why = "the art service is stopped";
            d.done.push_back(std::move(s));
            a = DecodeAsk{};
        }
        d.pending = a.id != 0;
        d.ask = a.id ? std::move(a) : DecodeAsk{};
    }
    cv_.notify_one();
}

void ArtService::rush(DecodeFor kind, uint64_t id)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        size_t k = (size_t)kind;
        DecodeSlot& d = decodes_[k];
        if (id && d.fly == id)
            decode_rushed_[k] = true;
        if (!id || !d.pending || d.ask.id != id)
            return;
        d.ask.urgent = true;
    }
    cv_.notify_one();
}

bool ArtService::take_decode(DecodeDone& out)
{
    std::lock_guard<std::mutex> l(mu_);
    DecodeSlot& d = decodes_[(size_t)out.kind];
    if (d.done.empty())
        return false;
    out = std::move(d.done.back());
    d.done.clear();
    return true;
}

DecodeAsk ArtService::decode_take(int k)
{
    DecodeSlot& d = decodes_[k];
    DecodeAsk a = std::exchange(d.ask, DecodeAsk{});
    d.pending = false;
    d.fly = a.id;
    decode_stop_[k] = false;
    decode_rushed_[k] = false;
    return a;
}

int ArtService::decode_pick(bool urgent, bool area) const
{
    static constexpr DecodeFor kOrder[2][kDecodeKinds] = {
        {DecodeFor::StandSmall, DecodeFor::Stand, DecodeFor::Saver, DecodeFor::Cover, DecodeFor::Book, DecodeFor::Mv},
        {DecodeFor::StandSmall, DecodeFor::Stand, DecodeFor::Mv, DecodeFor::Book, DecodeFor::Saver, DecodeFor::Cover}};
    for (DecodeFor k : kOrder[urgent ? 1 : 0]) {
        const DecodeSlot& d = decodes_[(size_t)k];
        if (d.pending && (!urgent || d.ask.urgent) && (!area || area_ask(d.ask) || area_src(d.ask.src)))
            return (int)k;
    }
    return -1;
}

void ArtService::decode_job(DecodeAsk& a)
{
    size_t k = (size_t)a.kind;
    DecodeDone d;
    d.kind = a.kind;
    d.id = a.id;
    if (a.kind == DecodeFor::Mv)
        mv_rows(a, d);
    else if (a.kind == DecodeFor::Book)
        book_rows(a, d);
    else if (a.kind >= DecodeFor::Stand)
        stand_rows(a, d);
    else
        saver_rows(a, d);
    {
        std::lock_guard<std::mutex> l(mu_);
        DecodeSlot& s = decodes_[k];
        s.fly = 0;
        if (a.kind >= DecodeFor::Stand && (d.ok || soft_id_ == a.src.id))
            soft_id_ = d.ok ? a.src.id : 0;
        if (s.want != a.id)
            return;
        if (s.pending && s.ask.id == a.id) {
            if (d.status == ArtStatus::Stopped)
                return;
            s.pending = false;
            s.ask = DecodeAsk{};
        }
        s.done.push_back(std::move(d));
    }
    wake();
}

void ArtService::saver_rows(DecodeAsk& a, DecodeDone& d)
{
    size_t k = (size_t)a.kind;
    const char* what = a.kind == DecodeFor::Cover ? "style cover" : "saver art";
    int64_t t0 = timing_ns();
    long need = a.need;
    {
        std::lock_guard<std::mutex> l(mu_);
        need += (ground_pending_ ? ground_ask_.need : 0) + (lay_pending_ ? lay_ask_.need : 0) +
                (fold_pending_ ? fold_ask_.need : 0) + (cover_pending_ ? cover_ask_.need : 0);
    }
    std::string why;
    bool same = false;
    auto img = std::make_shared<Image>();
    if (!cover_room(what, a.id, need)) {
        d.room = true;
        why = "no memory room";
    } else if (!arena_ready()) {
        d.status = ArtStatus::Failed;
        why = "arena not mapped";
    } else {
        pledge_ = (size_t)std::max(need - kArenaAskKb, 0L) << 10;
        PixSink sink{SaverSink::put, img.get(), SaverSink::start};
        size_t asked = 0;
        ArtStatus st = a.bytes.empty() ? bad_status(a.src) : ArtStatus::Ok;
        if (!a.bytes.empty()) {
            st = decode_rows_mem(a.bytes.data(), a.bytes.size(), a.w, a.h, arena_, sink, &decode_stop_[k], &why,
                                 kSaverLaneMax);
        } else if (st != ArtStatus::Ok) {
            why = "on the refused list";
        } else if (a.src.photo) {
            std::vector<uint8_t> jpg;
            st = photo_jpeg(a.src, a.w, jpg, &why, asked, &decode_stop_[k]);
            if (st == ArtStatus::Ok)
                st = decode_rows_mem(jpg.data(), jpg.size(), a.w, a.h, arena_, sink, &decode_stop_[k], &why,
                                     kSaverLaneMax);
        } else {
            int fd = ::open(a.src.path.c_str(), O_RDONLY | O_CLOEXEC);
            uint64_t len = a.src.len ? a.src.len : (uint64_t)a.src.size;
            struct stat fs;
            if (fd < 0) {
                d.none = a.unindexed && errno == ENOENT;
                st = ArtStatus::Io;
                why = a.src.path + ": " + strerror(errno);
            } else if (a.unindexed && (opts_.file_stat ? opts_.file_stat(fd, fs) : fstat(fd, &fs)) != 0) {
                st = ArtStatus::Io;
                why = a.src.path + ": " + strerror(errno);
            } else if (!a.unindexed && stale(fd, a.src)) {
                st = ArtStatus::Io;
                why = a.src.path + " changed since the index";
            } else {
                if (a.unindexed) {
                    len = (uint64_t)fs.st_size;
                    d.mtime = (int64_t)fs.st_mtime;
                    d.size = (int64_t)fs.st_size;
                    same = a.failed && d.mtime == a.src.mtime && d.size == a.src.size;
                }
                if (same) {
                    st = ArtStatus::Failed;
                    why = a.src.path + " unchanged since its failure";
                } else {
                    crash::PathScope at(a.src.path.c_str());
                    st = decode_rows(fd, a.src.off, len, a.src.kind, a.w, a.h, arena_, sink, &decode_stop_[k], &why,
                                     kSaverLaneMax);
                }
            }
            if (fd >= 0)
                ::close(fd);
        }
        d.arena_peak = arena_.peak();
        d.room = st == ArtStatus::Held;
        d.need = d.room ? a.need - kArenaAskKb + (long)((std::max(arena_.want(), asked) + 1023) >> 10) : 0;
        arena_.reset();
        pledge_ = 0;
        d.status = st;
        d.ok = st == ArtStatus::Ok;
        d.held = st == ArtStatus::Stopped;
    }
    if (d.ok)
        d.img = std::move(img);
    else
        d.why = why;
    if (!d.ok && !d.held && !d.room && !d.none && !same)
        fprintf(stderr, "funeos: %s %016llx failed: %s\n", what, (unsigned long long)a.id, why.c_str());
    if (t0 && d.ok)
        log_info("funeos: %s %016llx %dx%d built in %.1f ms, arena peak %zu KiB\n", what, (unsigned long long)a.id,
                 d.img->w, d.img->h, ms(mono_ns() - t0), d.arena_peak >> 10);
}

int ArtService::stored_rows(const ArtSource& src, const ArtSource& alt, int w, bool other,
                            const std::atomic<bool>* stop, Image& from)
{
    std::array<int, kThumbCount> order = kThumbSizes;
    std::sort(order.begin(), order.end(), [&](int x, int y) {
        bool up = x >= w, over = y >= w;
        return up != over ? up : up ? x < y : x > y;
    });
    for (const ArtSource* s : {&src, &alt}) {
        if (s->kind == ArtKind::None || (apart_ && !area_file(s->path)) ||
            (s == &alt && !same_picture(src, alt, stop)))
            continue;
        if (s == &alt)
            mark_same(src, alt);
        const std::string& root = thumb_root(*s);
        if (other && thumb_kept(root, w, *s))
            return 0;
        for (int p : order)
            if (thumb_read(root, p, *s, from))
                return p;
    }
    return 0;
}

void ArtService::stand_rows(DecodeAsk& a, DecodeDone& d)
{
    int64_t t0 = timing_ns();
    Image from;
    int px = stored_rows(a.src, a.alt, a.w, true, &decode_stop_[(size_t)a.kind], from);
    d.none = !px;
    if (!px || !arena_ready())
        return;
    auto img = std::make_shared<Image>();
    SaverSink::start(img.get(), a.w, a.h);
    PixSink sink{SaverSink::put, img.get()};
    d.ok = bilinear(
        arena_, [&](int x, int y) { return LiveF::unpack(from.at(x, y)) & 0xFFFFFF; }, from.w, from.h, a.w, a.h, sink);
    arena_.reset();
    if (!d.ok)
        return;
    d.img = std::move(img);
    if (t0)
        log_info("funeos: cover %016llx stands in at %d px from %d px in %.1f ms\n", (unsigned long long)a.src.id, a.w,
                 px, ms(mono_ns() - t0));
}

void ArtService::mv_lift(void* p)
{
    MvLift& m = *(MvLift*)p;
    ArtService& s = *m.svc;
    if (m.raised || m.calm || s.sync_ || !board::kUiRt || !s.ui_fifo() || !(m.urgent || s.decode_rushed_[m.k].load()))
        return;
    s.art_nice(0);
    m.raised = true;
}

void ArtService::mv_calm(void* p)
{
    MvLift& m = *(MvLift*)p;
    if (m.raised)
        m.svc->art_nice(10);
    m.raised = false;
    m.calm = true;
}

void ArtService::mv_rows(DecodeAsk& a, DecodeDone& d)
{
    size_t k = (size_t)a.kind;
    int64_t t0 = timing_ns();
    long mem[3][2] = {{-1, -1}, {-1, -1}, {-1, -1}}, nice[2] = {0, 0};
    long long cpu[2][2] = {{0, 0}, {0, 0}};
    double dec = 0;
    long seen = -1;
    auto task = [&](int i) {
        char p[64];
        snprintf(p, sizeof p, "/proc/self/task/%d/stat", (int)self_tid());
        FILE* f = fopen(p, "re");
        char buf[512] = {};
        size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
        if (f)
            fclose(f);
        const char* e = n ? strrchr(buf, ')') : nullptr;
        e = e ? strchr(e + 2, ' ') : nullptr;
        long long v[16] = {};
        for (int j = 0; e && j < 16; j++)
            if (sscanf(e + 1, "%lld", &v[j]) != 1 || !(e = strchr(e + 1, ' ')))
                e = nullptr;
        cpu[i][0] = v[10];
        cpu[i][1] = v[11];
        nice[i] = (long)v[15];
    };
    auto room = [&](int i) {
        mem[i][0] = mem::meminfo_kb("/proc/meminfo", "SwapFree:");
        mem[i][1] = mem::available_kb("/proc/meminfo");
    };
    if (t0) {
        task(0);
        room(0);
    }
    bool tried = false;
    std::string gone;
    MvLift lift{this, k, a.urgent, false};
    mv_lift(&lift);
    MvSink sink;
    if (!cover_room("mv", a.id, a.need, &seen)) {
        d.room = true;
        d.why = "no memory room for the ground";
    } else if (!arena_ready()) {
        d.held = true;
    } else {
        auto img = std::make_shared<Image>();
        std::vector<uint32_t> map((size_t)kMvGrid * kMvGrid);
        sink.img = img.get();
        sink.map = &map;
        sink.side = a.w;
        sink.ask_vw = a.vw;
        sink.ask_vh = a.vh;
        sink.arena = &arena_;
        sink.poll = mv_lift;
        sink.calm = mv_calm;
        sink.ctx = &lift;
        for (const ArtSource& s : track_sources(a.snap.get(), a.track, nullptr)) {
            if (apart_ && !area_file(s.path))
                continue;
            lift.calm = false;
            int fd = ::open(s.path.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0 && errno == ENOENT) {
                gone = s.path + ": " + strerror(ENOENT);
                continue;
            }
            if (fd < 0) {
                d.io = errno != EACCES;
                d.why = s.path + ": " + strerror(errno);
                break;
            }
            if (stale(fd, s)) {
                ::close(fd);
                gone = s.path + ": changed since the scan";
                continue;
            }
            if (capped(keyed(s), CapFor::Mv)) {
                ::close(fd);
                tried = true;
                d.why = s.path + ": on the refused list";
                continue;
            }
            uint64_t len = s.len;
            if (!len) {
                struct stat st;
                len = fstat(fd, &st) == 0 ? (uint64_t)st.st_size : 0;
            }
            std::fill(map.begin(), map.end(), 0);
            sink.tint.assign(map.size() * 4, 0);
            std::string why;
            mv_lift(&lift);
            int64_t p0 = t0 ? mono_ns() : 0;
            bool slow = false;
            PixSink to{MvSink::put, &sink, MvSink::start, MvSink::source, MvSink::again, &slow};
            pledge_ = (size_t)std::max(a.need - kArenaAskKb, 0L) << 10;
            d.status = decode_rows(fd, s.off, len, s.kind, a.w, a.h, arena_, to, &decode_stop_[k], &why, kMvAdam7);
            pledge_ = 0;
            ::close(fd);
            d.arena_peak = std::max(d.arena_peak, arena_.peak());
            d.need = d.status == ArtStatus::Held ? a.need - kArenaAskKb + (long)((arena_.want() + 1023) >> 10) : 0;
            arena_.reset();
            if (t0) {
                dec += ms(mono_ns() - p0);
                room(1);
            }
            d.ok = d.status == ArtStatus::Ok;
            d.held = d.status == ArtStatus::Stopped;
            d.room = d.status == ArtStatus::Held;
            if (d.ok) {
                d.img = std::move(img);
                d.map = {std::move(map), mv_aims(sink.tint)};
            }
            if (d.ok || d.held || d.room)
                break;
            if (d.status == ArtStatus::Capped)
                mark_capped(keyed(s), CapFor::Mv, slow);
            d.io = d.io || d.status == ArtStatus::Io;
            tried = tried || !why.empty();
            d.why = why.empty() ? d.why : why;
        }
    }
    if (lift.raised)
        art_nice(10);
    d.gone = !d.ok && !d.held && !d.room && !gone.empty();
    if (d.gone)
        d.why = d.why.empty() ? gone : gone + ", " + d.why;
    d.none = !d.ok && !d.held && !d.room && !tried && d.why.empty();
    if (t0 && d.ok)
        log_info("funeos: mv ground %016llx %dx%d built in %.1f ms\n", (unsigned long long)a.id, d.img->w, d.img->h,
                 ms(mono_ns() - t0));
    if (t0) {
        task(1);
        room(2);
        log_info("funeos: mv ground %016llx %dx%d phases wait %.1f decode %.1f total %.1f ms ok %d nice %ld %ld utime "
                 "%lld %lld stime %lld %lld swapfree %ld %ld %ld memavail %ld %ld %ld kB arena peak %zu kB need %ld "
                 "avail %ld kB source %dx%d ground %d\n",
                 (unsigned long long)a.id, a.w, a.h, a.at ? ms(t0 - a.at) : -1.0, dec, ms(mono_ns() - t0), (int)d.ok,
                 nice[0], nice[1], cpu[0][0], cpu[1][0], cpu[0][1], cpu[1][1], mem[0][0], mem[1][0], mem[2][0],
                 mem[0][1], mem[1][1], mem[2][1], d.arena_peak >> 10, a.need, seen, sink.src_w, sink.src_h,
                 d.ok ? d.img->w : 0);
    }
}

void ArtService::book_rows(DecodeAsk& a, DecodeDone& d)
{
    size_t k = (size_t)a.kind;
    int64_t t0 = timing_ns();
    if (!cover_room("book picture", a.id, a.need, nullptr, true)) {
        d.room = true;
        d.why = "no memory room";
        return;
    }
    if (!arena_ready()) {
        d.held = true;
        return;
    }
    auto img = std::make_shared<Image>();
    PixSink to{SaverSink::put, img.get(), SaverSink::start};
    to.parts = false;
    pledge_ = (size_t)std::max(a.need - kArenaAskKb, 0L) << 10;
    if (!a.bytes.empty()) {
        d.status = decode_rows_mem(a.bytes.data(), a.bytes.size(), a.w, a.h, arena_, to, &decode_stop_[k], &d.why);
    } else {
        int fd = ::open(a.src.path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0 || stale(fd, a.src)) {
            d.status = ArtStatus::Io;
            d.why = fd < 0 ? strerror(errno) : "changed";
        } else {
            d.status = decode_rows(fd, a.src.off, a.src.len, a.src.kind, a.w, a.h, arena_, to, &decode_stop_[k],
                                   &d.why);
        }
        if (fd >= 0)
            ::close(fd);
    }
    d.arena_peak = arena_.peak();
    arena_.reset();
    pledge_ = 0;
    d.ok = d.status == ArtStatus::Ok;
    d.held = d.status == ArtStatus::Stopped;
    d.room = d.status == ArtStatus::Held;
    if (d.ok)
        d.img = std::move(img);
    if (t0 && d.ok)
        log_info("funeos: book picture %016llx %dx%d built in %.1f ms\n", (unsigned long long)a.id, d.img->w,
                 d.img->h, ms(mono_ns() - t0));
}

void ArtService::ground(GroundAsk a)
{
    if (sync_) {
        {
            std::lock_guard<std::mutex> l(mu_);
            ground_want_ = a.id;
            ground_done_.clear();
        }
        if (a.id)
            ground_job(a);
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        if (a.id)
            visible_locked();
        ground_want_ = a.id;
        ground_pending_ = a.id != 0;
        ground_ask_ = a.id ? std::move(a) : GroundAsk{};
        ground_done_.clear();
    }
    cv_.notify_one();
}

bool ArtService::take_ground(GroundDone& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (ground_done_.empty())
        return false;
    out = std::move(ground_done_.back());
    ground_done_.clear();
    return true;
}

bool ArtService::tile_ground(GroundAsk& a, std::shared_ptr<const Image>& out, size_t& peak)
{
    const Backdrop* s = a.src.get();
    if (!s && a.key && a.shade && arena_ready()) {
        auto img = std::make_shared<Image>();
        img->w = kPortraitW;
        img->h = kPortraitH;
        GroundSink g{img.get(), a.shade, a.bg};
        PixSink sink{GroundSink::put, &g};
        size_t heap = 0;
        SideMeter meter(side_now(), a.shade, a.bg);
        fly_bytes_ = (size_t)kPortraitW * kPortraitH * sizeof(Pix);
        bool ok = build_blur_rows(
            arena_,
            [&](const auto& put) {
                return photo_rows(
                           "ground", a.key, a.crc,
                           [&](int y, const uint32_t* px) {
                               meter.row(y, [px](int x) { return px[x]; });
                               return put(y, px);
                           },
                           false, heap) == RowCode::Ok;
            },
            bd_w_, bd_h_, kPortraitW, kPortraitH, sink);
        if (ok) {
            meter.finish();
            meter.darken(*img);
        }
        peak = arena_.peak();
        arena_.reset();
        fly_bytes_ = 0;
        if (ok)
            out = std::move(img);
        return ok;
    }
    if (!s || s->w != kPortraitW || s->h != kPortraitH || s->mem.size() != (size_t)s->w * s->h || !a.shade ||
        !arena_ready())
        return false;
    auto img = std::make_shared<Image>();
    img->w = s->w;
    img->h = s->h;
    GroundSink g{img.get(), a.shade, a.bg};
    PixSink sink{GroundSink::put, &g};
    bool ok = build_blur(
        arena_, [s](int x, int y) { return s->at(x, y) & 0xFFFFFF; }, s->w, s->h, s->w, s->h, [&a] { a.src.reset(); },
        sink);
    peak = arena_.peak();
    arena_.reset();
    if (ok)
        out = std::move(img);
    return ok;
}

void ArtService::ground_job(GroundAsk& a)
{
    if (opts_.on_ground)
        opts_.on_ground();
    int64_t t0 = timing_ns();
    size_t peak = 0;
    GroundDone d;
    d.id = a.id;
    if (std::shared_ptr<const SideShade> side = side_now())
        d.side = side->gen;
    d.held = !cover_room("ground", a.id, a.need);
    d.ok = !d.held && !(opts_.fail_ground && opts_.fail_ground()) && tile_ground(a, d.frame, peak);
    a.src.reset();
    if (!d.ok)
        d.frame.reset();
    if (!d.ok && !d.held)
        not_built("ground", a.id, peak);
    if (t0 && d.ok)
        log_info("funeos: ground %016llx built in %.1f ms, arena peak %zu KiB\n", (unsigned long long)a.id,
                 ms(mono_ns() - t0), peak >> 10);
    GroundAsk gone;
    std::lock_guard<std::mutex> l(mu_);
    if (d.ok)
        grounds_built_++;
    if (ground_want_ == a.id) {
        if (ground_pending_) {
            if (!d.ok)
                return;
            ground_pending_ = false;
            gone = std::move(ground_ask_);
            ground_ask_ = GroundAsk{};
        }
        ground_done_.push_back(std::move(d));
    }
}

void ArtService::fold(FoldAsk a)
{
    if (sync_) {
        {
            std::lock_guard<std::mutex> l(mu_);
            fold_want_ = a.id;
            fold_done_.clear();
        }
        if (a.id)
            fold_job(a);
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        if (a.id)
            visible_locked();
        fold_want_ = a.id;
        fold_pending_ = a.id != 0;
        fold_ask_ = a.id ? std::move(a) : FoldAsk{};
        fold_done_.clear();
    }
    cv_.notify_one();
}

bool ArtService::take_fold(FoldDone& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (fold_done_.empty())
        return false;
    out = std::move(fold_done_.back());
    fold_done_.clear();
    return true;
}

void ArtService::fold_job(FoldAsk& a)
{
    if (opts_.on_fold)
        opts_.on_fold();
    int64_t t0 = timing_ns();
    const int *shade, *fold;
    uint32_t bg;
    {
        std::lock_guard<std::mutex> l(mu_);
        shade = shade_;
        fold = fold_shade_;
        bg = shade_bg_;
    }
    SideMeter meter(side_now(), shade, bg);
    FoldDone d;
    d.id = a.id;
    d.side = meter.gen();
    d.held = !cover_room("fold", a.id, a.need);
    if (!d.held && fold && !arena_ready())
        not_built("fold", a.id, 0);
    if (!d.held && fold && arena_ready()) {
        auto f = std::make_shared<Image>();
        size_t peak = 0;
        fly_bytes_ = (size_t)bd_w_ * bd_h_ * sizeof(Pix);
        if (a.src) {
            d.ok = a.src->mem.size() == (size_t)a.src->w * a.src->h;
            if (d.ok)
                shade_frame(*a.src, *f, fold, bg);
        } else if (!a.tile.mem.empty()) {
            d.ok = tile_cover(a.tile, kPortraitW, kPortraitH, nullptr, nullptr, f.get(), peak, d.side);
        } else if (a.key) {
            int w = bd_w_;
            f->w = w;
            f->h = bd_h_;
            f->mem.assign((size_t)w * bd_h_, 0);
            size_t heap = 0;
            RowCode r = photo_rows(
                "fold", a.key, a.crc,
                [&](int y, const uint32_t* px) {
                    meter.row(y, [px](int x) { return px[x]; });
                    int k = fold[y];
                    for (int x = 0; x < w; x++)
                        f->mem[f->index(x, y)] = shade_px<LiveF>(px[x], bg, k, x, y);
                    return true;
                },
                false, heap);
            peak = arena_.peak();
            arena_.reset();
            d.ok = r == RowCode::Ok;
            if (d.ok) {
                meter.finish();
                meter.darken(*f);
            }
        }
        fly_bytes_ = 0;
        if (d.ok)
            d.frame = std::move(f);
        else
            not_built("fold", a.id, peak);
        if (t0 && d.ok)
            log_info("funeos: fold %016llx built in %.1f ms, arena peak %zu KiB\n", (unsigned long long)a.id,
                     ms(mono_ns() - t0), peak >> 10);
    }
    a.src.reset();
    FoldAsk gone;
    std::lock_guard<std::mutex> l(mu_);
    if (d.ok)
        folds_built_++;
    if (fold_want_ == a.id) {
        if (fold_pending_) {
            if (!d.ok)
                return;
            fold_pending_ = false;
            gone = std::move(fold_ask_);
            fold_ask_ = FoldAsk{};
        }
        fold_done_.push_back(std::move(d));
    }
}

long lay_need_kb() { return 96; }

long lay_cover_kb()
{
    uint64_t gw = ((int64_t)kPortraitW * tok::backdrop_coverGrid) >> kFxBits;
    uint64_t gh = ((int64_t)kPortraitH * tok::backdrop_coverGrid) >> kFxBits;
    return (long)((gw * gh * 4) >> 10) + 16;
}

long ArtService::lay_render_kb() const { return 256 + 520; }

bool ArtService::lay_render_cut(void* p)
{
    ArtService& s = *(ArtService*)p;
    if (s.opts_.on_render)
        s.opts_.on_render();
    if (s.holding_.load() || s.lay_cut_.load())
        return true;
    if (s.sync_ || ++s.lay_polls_ % 8)
        return false;
    std::unique_lock<std::mutex> l(s.mu_, std::try_to_lock);
    if (!l.owns_lock())
        return false;
    return !s.jobs_.empty() || s.first_on_ || !s.reads_.empty() || !s.gets_.empty();
}

ArtService::RowCode ArtService::photo_rows(const char* kind, uint64_t key, uint32_t crc,
                                           const std::function<bool(int, const uint32_t*)>& row, bool render,
                                           size_t& heap)
{
    if (!arena_ready())
        return RowCode::Failed;
    std::string path, why;
    ArtistEntry dr = store_.drawn(key, &path);
    if (!dr.key || dr.crc != crc)
        return RowCode::None;
    int io = 0;
    auto run = [&](int fd, const uint8_t* p, size_t n) {
        Stream in{fd, 0, n, 0, p};
        arena_.bind();
        JRows r = jpeg_rows(in, bd_w_, bd_h_, row, &why);
        Arena::unbind();
        io = in.err;
        return r;
    };
    auto code = [](JRows r) {
        return r == JRows::Ok ? RowCode::Ok : r == JRows::Cut ? RowCode::Cut : RowCode::Failed;
    };
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return RowCode::None;
    struct stat st {};
    fstat(fd, &st);
    JRows r = run(fd, nullptr, (size_t)st.st_size);
    std::string rp = store_.render_path(dr);
    heap = path.capacity() + rp.capacity();
    if (r != JRows::Misfit) {
        ::close(fd);
        if (r == JRows::Failed || r == JRows::Capped)
            source_failed(kind, key, dr, path, "not decoded", io ? strerror(io) : why, r == JRows::Failed && !io);
        return code(r);
    }
    int rfd = ::open(rp.c_str(), O_RDONLY | O_CLOEXEC);
    if (rfd >= 0) {
        struct stat rs {};
        fstat(rfd, &rs);
        r = run(rfd, nullptr, (size_t)rs.st_size);
        ::close(rfd);
        if (r == JRows::Ok || r == JRows::Cut) {
            ::close(fd);
            return code(r);
        }
        if (unlink(rp.c_str()) == 0)
            fsync_dir(dir_of(rp));
    }
    bool mem = bd_mem_e_.key == dr.key && bd_mem_e_.crc == dr.crc && bd_mem_e_.fx == dr.fx && bd_mem_e_.fy == dr.fy &&
               !bd_mem_.empty();
    if (mem) {
        r = run(-1, bd_mem_.data(), bd_mem_.size());
        if (r != JRows::Misfit) {
            ::close(fd);
            return code(r);
        }
    }
    if (!render) {
        ::close(fd);
        return RowCode::None;
    }
    arena_.reset();
    lay_short_ = lay_render_kb();
    if (!cover_room("lay render", key, lay_short_)) {
        ::close(fd);
        return RowCode::Held;
    }
    RenderPoll poll{lay_render_cut, this};
    std::vector<uint8_t> out;
    RenderStats stats;
    struct Shown {
        const std::function<bool(int, const uint32_t*)>& row;
        std::vector<uint32_t> px;
        bool cut;
    } shown{row, std::vector<uint32_t>((size_t)bd_w_), false};
    RenderRows also;
    also.ctx = &shown;
    also.put = [](void* p, int y, const unsigned char* rgb) {
        Shown& d = *(Shown*)p;
        rgb_row(rgb, d.px);
        d.cut = d.cut || !d.row(y, d.px.data());
    };
    Render rr = render_backdrop(fd, bd_w_, bd_h_, dr.fx, dr.fy, arena_, poll, out, &stats, &why, also);
    ::close(fd);
    if (rr == Render::Cut)
        return lay_cut_.load() ? RowCode::Cut : RowCode::Held;
    if (rr == Render::Held) {
        lay_short_ = std::max(lay_short_, (long)(stats.want >> 10));
        return RowCode::Held;
    }
    if (rr != Render::Ok) {
        source_failed(kind, key, dr, path, "not rendered", why, rr == Render::Refused || rr == Render::Failed);
        return RowCode::Failed;
    }
    lay_render_peak_ = stats.peak;
    lay_render_bytes_ = out.size();
    fly_bytes_ = out.size();
    log_info("funeos: lay %016llx render arena peak %zu KiB, %zu B\n", (unsigned long long)key, stats.peak >> 10,
             out.size());
    bd_late_e_ = dr;
    bd_late_card_ = true;
    bd_late_ = std::move(out);
    return shown.cut ? RowCode::Cut : RowCode::Ok;
}

void ArtService::lay_post(LayDone d)
{
    std::lock_guard<std::mutex> l(mu_);
    if (d.ok)
        lays_++;
    lay_fly_ = nullptr;
    lay_done_.push_back(std::move(d));
}

void ArtService::lay_job(LayAsk& a)
{
    if (opts_.on_lay)
        opts_.on_lay();
    int64_t t0 = timing_ns();
    LayDone d;
    d.key = a.key;
    d.crc = a.crc;
    Image* img = a.dst.get();
    if (!img || !a.shade || img->w != kPortraitW || img->h != kPortraitH ||
        img->mem.size() != (size_t)kPortraitW * kPortraitH) {
        d.dst = std::move(a.dst);
        lay_post(std::move(d));
        return;
    }
    SideMeter meter(side_now(), a.shade, a.bg);
    d.side = meter.gen();
    d.held = !cover_room("lay", a.key, a.need);
    if (!d.held && a.tw > 0) {
        size_t n = (size_t)a.tw * a.th;
        bool ok = a.th > 0 && n <= img->mem.size() && arena_ready();
        if (ok) {
            const Pix* t = img->mem.data() + (img->mem.size() - n);
            GroundSink g{img, a.shade, a.bg};
            FanSink fan{{PixSink{SideMeter::put, &meter}, PixSink{GroundSink::put, &g}}, 2};
            PixSink sink{FanSink::put, &fan};
            auto tile = [t, &a](int x, int y) { return LiveF::unpack(t[LiveL::index(a.tw, a.th, x, y)]) & 0xFFFFFF; };
            ok = build_blur(arena_, tile, a.tw, a.th, kPortraitW, kPortraitH, [] {}, sink);
        }
        size_t peak = arena_.peak();
        arena_.reset();
        lay_peak_ = peak;
        d.cancelled = lay_cut_.load();
        d.ok = ok && !d.cancelled;
        if (d.ok) {
            meter.finish();
            meter.darken(*img);
        }
        if (!ok && !d.cancelled)
            not_built("lay cover", a.key, peak);
        if (t0)
            log_info("funeos: lay %016llx cover rows in %.1f ms, arena peak %zu KiB\n", (unsigned long long)a.key,
                     ms(mono_ns() - t0), peak >> 10);
    } else if (!d.held) {
        size_t heap = 0;
        RowCode r = photo_rows(
            "lay", a.key, a.crc,
            [&](int y, const uint32_t* px) {
                if (lay_cut_.load(std::memory_order_relaxed))
                    return false;
                meter.row(y, [px](int x) { return px[x]; });
                int sh = a.shade[y];
                for (int x = 0; x < kPortraitW; x++)
                    img->mem[img->index(x, y)] = shade_px<LiveF>(px[x], a.bg, sh, x, y);
                return true;
            },
            true, heap);
        size_t peak = std::max(arena_.peak(), bd_late_.empty() ? (size_t)0 : lay_render_peak_.load());
        arena_.reset();
        lay_peak_ = peak + heap;
        d.ok = r == RowCode::Ok;
        if (d.ok) {
            meter.finish();
            meter.darken(*img);
        }
        d.none = r == RowCode::None;
        d.held = r == RowCode::Held;
        d.need = d.held ? lay_short_ : 0;
        d.cancelled = r == RowCode::Cut;
        if (t0)
            log_info("funeos: lay %016llx rows in %.1f ms, arena peak %zu KiB, heap %zu B\n",
                     (unsigned long long)a.key, ms(mono_ns() - t0), peak >> 10, heap);
    }
    d.dst = std::move(a.dst);
    lay_post(std::move(d));
    if (!bd_late_.empty()) {
        wake();
        bd_late_write();
        fly_bytes_ = 0;
    }
}

void ArtService::lay(LayAsk a)
{
    bool go = a.key && a.dst;
    if (sync_) {
        if (sync_lay_.dst) {
            LayDone c;
            c.key = sync_lay_.key;
            c.crc = sync_lay_.crc;
            c.cancelled = true;
            c.dst = std::move(sync_lay_.dst);
            sync_lay_ = LayAsk{};
            lay_post(std::move(c));
        }
        if (!go)
            return;
        if (sync_hold_) {
            sync_lay_ = std::move(a);
            return;
        }
        lay_job(a);
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        if (lay_pending_) {
            LayDone c;
            c.key = lay_ask_.key;
            c.crc = lay_ask_.crc;
            c.cancelled = true;
            c.dst = std::move(lay_ask_.dst);
            lay_done_.push_back(std::move(c));
            lay_ask_ = LayAsk{};
            lay_pending_ = false;
        }
        if (lay_fly_)
            lay_cut_ = true;
        if (go) {
            visible_locked();
            lay_ask_ = std::move(a);
            lay_pending_ = true;
        }
    }
    cv_.notify_one();
}

bool ArtService::take_lay(LayDone& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (lay_done_.empty())
        return false;
    out = std::move(lay_done_.front());
    lay_done_.pop_front();
    return true;
}

bool ArtService::lay_busy(const Image* dst)
{
    std::lock_guard<std::mutex> l(mu_);
    if (!dst)
        return lay_pending_ || lay_fly_ || sync_lay_.dst;
    return (lay_pending_ && lay_ask_.dst.get() == dst) || lay_fly_ == dst || sync_lay_.dst.get() == dst;
}

void ArtService::card_stat()
{
    if (sync_) {
        stat_card();
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        stat_due_ = true;
    }
    cv_.notify_one();
}

void ArtService::set_card_id(const std::string& id, const std::string& sum)
{
    std::lock_guard<std::mutex> l(mu_);
    sum_path_ = sum;
    fetch_card_ = id.empty() ? std::string() : base_of(dir_of(sum));
    if (!id.empty() && id == card_id_)
        return;
    card_id_ = id;
    card_id_gen_++;
    card_known_ = false;
    renders_.clear();
}

bool ArtService::card(uint32_t& free_mib, uint32_t& total_mib)
{
    std::lock_guard<std::mutex> l(mu_);
    free_mib = card_free_;
    total_mib = card_total_;
    return card_known_;
}

void ArtService::mem_regions(std::vector<MemRegion>& out)
{
    if (arena_span_.p)
        out.push_back({"arena", arena_span_.p, arena_span_.n});
    std::lock_guard<std::mutex> l(mu_);
    for (const BackdropDone& d : bd_done_) {
        mem_region(out, "art.backdrop", d.img.mem);
        for (const std::shared_ptr<Image>& f : {d.plain, d.folded})
            if (f)
                mem_region(out, "art.backdrop", f->mem);
    }
    for (const CoverDone& d : cover_done_) {
        mem_region(out, "art.cover", d.img.mem);
        for (const std::shared_ptr<Image>& f : {d.plain, d.folded})
            if (f)
                mem_region(out, "art.cover", f->mem);
    }
    for (const FoldDone& d : fold_done_)
        if (d.frame)
            mem_region(out, "art.fold", d.frame->mem);
    for (const GroundDone& d : ground_done_)
        if (d.frame)
            mem_region(out, "art.ground", d.frame->mem);
    for (const LayDone& d : lay_done_)
        if (d.dst)
            mem_region(out, "art.lay", d.dst->mem);
}

void ArtService::stat_card()
{
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> l(mu_);
        gen = card_id_gen_;
    }
    if (opts_.on_stat)
        opts_.on_stat();
    struct statvfs v {};
    bool ok = !card_root_.empty() &&
              (opts_.card_fs_stat ? opts_.card_fs_stat(card_root_, v) : statvfs(card_root_.c_str(), &v)) == 0;
    stat_area();
    std::lock_guard<std::mutex> l(mu_);
    if (gen != card_id_gen_)
        return;
    card_known_ = ok;
    if (ok) {
        card_free_ = (uint32_t)((uint64_t)v.f_bavail * v.f_frsize >> 20);
        card_total_ = (uint32_t)((uint64_t)v.f_blocks * v.f_frsize >> 20);
    }
}

void ArtService::stat_area()
{
    struct statvfs a {};
    bool area = *board::kUserArea && statvfs(board::kUserArea, &a) == 0;
    std::lock_guard<std::mutex> l(mu_);
    area_known_ = area;
    if (area) {
        area_free_ = (uint32_t)((uint64_t)a.f_bavail * a.f_frsize >> 20);
        area_total_ = (uint32_t)((uint64_t)a.f_blocks * a.f_frsize >> 20);
    }
}

bool ArtService::take_keys(std::vector<std::pair<uint64_t, uint32_t>> (&out)[2])
{
    std::lock_guard<std::mutex> l(mu_);
    if (!keys_new_)
        return false;
    std::copy(std::begin(keys_), std::end(keys_), out);
    keys_new_ = false;
    return true;
}

bool ArtService::take_photos(std::vector<ArtPhoto> (&out)[2])
{
    std::lock_guard<std::mutex> l(mu_);
    bool any = false;
    for (int i = 0; i < 2; i++)
        if (std::exchange(photos_new_[i], false)) {
            out[i] = std::move(photos_[i]);
            any = true;
        }
    return any;
}

ArtStatus ArtService::bad_status(const ArtSource& s) const
{
    auto at = [&](const Bad& b) { return b.id == s.id && b.mtime == s.mtime && b.size == s.size; };
    if (std::any_of(bad_.begin(), bad_.end(), at))
        return ArtStatus::Failed;
    return capped(s, CapFor::List) ? ArtStatus::Capped : ArtStatus::Ok;
}

uint64_t ArtService::cap_key(CapFor use, int starts) const
{
    const uint64_t key = use == CapFor::List ? kCapKey : cap_mix(kCapKey, (uint64_t)use);
    return starts ? cap_mix(cap_mix(key, build_), (uint64_t)starts) : key;
}

bool ArtService::capped(const ArtSource& s, CapFor use) const
{
    auto at = [&](const auto& b) { return b.id == s.id && b.mtime == s.mtime && b.size == s.size; };
    const std::vector<Bad>& slow = slow_[(int)use];
    return std::any_of(slow.begin(), slow.end(), at) ||
           std::any_of(capped_.begin(), capped_.end(), [&](const Capped& b) {
               return at(b) && (b.key == cap_key(use, 0) || b.key == cap_key(use, 2));
           });
}

std::vector<uint8_t> ArtService::bad_bytes() const
{
    Bad head{kArtBadMagic, kArtBadFormat, (int64_t)kDecoders};
    std::vector<uint8_t> b((bad_.size() + 1) * sizeof(Bad));
    memcpy(b.data(), &head, sizeof head);
    if (!bad_.empty())
        memcpy(b.data() + sizeof head, bad_.data(), bad_.size() * sizeof(Bad));
    return b;
}

void ArtService::write_list(const char* name, std::vector<uint8_t> b)
{
    std::string path = data_ + "/" + name;
    if (persist_)
        persist_->write(path, std::move(b), "", board::kDataMode);
    else
        write_atomic(path, b.data(), b.size(), "", board::kDataMode);
}

void ArtService::mark_capped(const ArtSource& s, CapFor use, bool slow)
{
    if (capped(s, use))
        return;
    if (slow || apart_)
        slow_[(int)use].push_back({s.id, s.mtime, s.size});
    if (apart_)
        return;
    auto of = [&](const Capped& b, CapFor u) {
        return b.key == cap_key(u, 0) || b.key == cap_key(u, 1) || b.key == cap_key(u, 2);
    };
    auto ours = [&](const Capped& b) { return of(b, CapFor::List) || of(b, CapFor::Mv) || of(b, CapFor::Get); };
    const bool twice = slow && std::any_of(capped_.begin(), capped_.end(), [&](const Capped& b) {
        return b.id == s.id && b.mtime == s.mtime && b.size == s.size && b.key == cap_key(use, 1);
    });
    if (slow)
        log_event("funeos: art %s: over the time in %s\n", s.path.c_str(),
                  twice ? "two starts, not tried again by this build" : "this start");
    capped_.erase(std::remove_if(capped_.begin(), capped_.end(),
                                 [&](const Capped& b) {
                                     return !ours(b) || (b.id == s.id && of(b, use));
                                 }),
                  capped_.end());
    capped_.push_back({s.id, s.mtime, s.size, cap_key(use, slow ? 1 + twice : 0)});
    std::vector<uint8_t> b(capped_.size() * sizeof(Capped));
    memcpy(b.data(), capped_.data(), b.size());
    write_list("art.capped", std::move(b));
}

bool ArtService::same_as(const ArtSource& track, const ArtSource& album)
{
    std::lock_guard<std::mutex> l(mu_);
    auto it = same_.find(track.id);
    if (it == same_.end())
        return false;
    const Same& m = it->second;
    return m.track.mtime == track.mtime && m.track.size == track.size && m.album.id == album.id &&
           m.album.mtime == album.mtime && m.album.size == album.size;
}

void ArtService::mark_same(const ArtSource& track, const ArtSource& album)
{
    if (same_as(track, album))
        return;
    std::lock_guard<std::mutex> l(mu_);
    if (same_.size() >= kSameMax && !same_.count(track.id))
        same_.erase(same_.begin());
    same_[track.id] = {{track.id, track.mtime, track.size}, {album.id, album.mtime, album.size}};
    same_dirty_ = true;
}

void ArtService::flush_same()
{
    std::vector<uint8_t> b;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!same_dirty_)
            return;
        same_dirty_ = false;
        b.reserve(same_.size() * sizeof(Same));
        for (const auto& m : same_) {
            const uint8_t* p = (const uint8_t*)&m.second;
            b.insert(b.end(), p, p + sizeof(Same));
        }
    }
    write_list("art.same", std::move(b));
}

void ArtService::mark_bad(const ArtSource& s)
{
    if (bad_status(s) != ArtStatus::Ok)
        return;
    bad_.erase(std::remove_if(bad_.begin(), bad_.end(), [&](const Bad& b) { return b.id == s.id; }), bad_.end());
    bad_.push_back({s.id, s.mtime, s.size});
    write_list("art.refused", bad_bytes());
}

bool ArtService::arena_ready() { return arena_.cap() || arena_.init(kArtArena); }

void ArtService::recover()
{
    std::vector<uint8_t> b;
    if (read_file(data_ + "/art.refused", b, 1 << 20) && b.size() % sizeof(Bad) == 0 && !b.empty()) {
        Bad head;
        memcpy(&head, b.data(), sizeof head);
        if (head.id == kArtBadMagic && head.mtime == kArtBadFormat && head.size == (int64_t)kDecoders) {
            bad_.resize(b.size() / sizeof(Bad) - 1);
            if (!bad_.empty())
                memcpy(bad_.data(), b.data() + sizeof head, b.size() - sizeof head);
        } else {
            log_info("funeos: art.refused of another build or decoder set dropped\n");
            bad_.clear();
            std::vector<uint8_t> nb = bad_bytes();
            write_atomic(data_ + "/art.refused", nb.data(), nb.size(), "", board::kDataMode);
        }
    }
    if (read_file(data_ + "/art.capped", b, 1 << 20) && b.size() % sizeof(Capped) == 0) {
        capped_.resize(b.size() / sizeof(Capped));
        if (!b.empty())
            memcpy(capped_.data(), b.data(), b.size());
    }
    if (read_file(data_ + "/art.same", b, kSameMax * sizeof(Same)) && b.size() % sizeof(Same) == 0) {
        std::lock_guard<std::mutex> l(mu_);
        same_.clear();
        for (size_t i = 0; i + sizeof(Same) <= b.size(); i += sizeof(Same)) {
            Same m;
            memcpy(&m, b.data() + i, sizeof m);
            same_[m.track.id] = m;
        }
    }
    unlink((data_ + "/art.bad").c_str());
    unlink((data_ + "/art.inflight").c_str());
    unlink((data_ + "/art.suspect").c_str());
    unlink((data_ + "/art.crashed").c_str());
    if (remove_tmp(root_ + "/tmp"))
        fsync_dir(root_ + "/tmp");
}

bool ArtService::derive_row(const ArtSource& s, const Job& j, bool show, bool ahead, ArtPath path)
{
    constexpr int from = kThumbSizes[5], to = kThumbSizes[4];
    if (j.px != to)
        return false;
    ImageT<X888, Rows> big;
    if (!thumb_rgb(thumb_root(s), from, s, {}, big))
        return false;
    std::vector<uint32_t> acc((size_t)to * to * 3), small((size_t)to * to);
    std::vector<uint16_t> cx(to), cy(to);
    downscale(big.mem.data(), from, to, acc.data(), cx.data(), cy.data(), small.data());
    Thumbs th;
    th.want = 1u << 4;
    th.px[4] = to;
    rotate(small.data(), to, th.mem[4]);
    bool area = in_area(s), writable = area && area_room();
    if (!area) {
        std::lock_guard<std::mutex> l(mu_);
        writable = writable_;
    }
    if (writable)
        write_thumbs(s, th, false, nullptr);
    if (!show)
        return true;
    ArtResult res;
    res.id = j.src.id;
    res.key = j.key;
    res.px = j.px;
    res.ahead = ahead;
    res.gen = j.gen;
    res.preload = j.pre;
    res.path = path;
    res.ok = true;
    thumb_image(th.mem[4].data(), to, res.img);
    post(std::move(res));
    return true;
}

bool ArtService::kept_size(const ArtSource& s, const Job& j, bool show, bool ahead)
{
    ImageT<X888, Rows> big;
    std::vector<uint8_t> b;
    int from = kept_from(area_file(s.path));
    {
        std::lock_guard<std::mutex> l(kept_writes_->mu);
        for (const KeptWrites::Row& r : kept_writes_->rows)
            if (r.id == s.id)
                b = r.data;
    }
    if (j.px > from || !thumb_rgb(thumb_root(s), from, s, std::move(b), big))
        return false;
    if (!show)
        return true;
    std::vector<uint32_t> acc((size_t)j.px * j.px * 3), small((size_t)j.px * j.px), rot;
    std::vector<uint16_t> cx(j.px), cy(j.px);
    if (j.px == from)
        std::copy(big.mem.begin(), big.mem.end(), small.begin());
    else
        downscale(big.mem.data(), from, j.px, acc.data(), cx.data(), cy.data(), small.data());
    rotate(small.data(), j.px, rot);
    ArtResult res;
    res.id = j.src.id;
    res.key = j.key;
    res.px = j.px;
    res.ahead = ahead;
    res.gen = j.gen;
    res.preload = j.pre;
    res.path = ArtPath::Card;
    res.ok = true;
    thumb_image(rot.data(), j.px, res.img);
    post(std::move(res));
    return true;
}

bool ArtService::keeps(bool area)
{
    if (area)
        return area_room();
    std::lock_guard<std::mutex> l(mu_);
    return writable_;
}

bool ArtService::keep(ArtSource s, const uint32_t* px)
{
    bool area = area_file(s.path), room = area && area_room();
    ThumbWrite w;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (holding_ || thumb_writes_.size() >= kThumbWriteMax)
            return false;
        if (area ? !room : !writable_)
            return true;
        w.gen = gen_.load();
        w.root = thumb_root(s);
    }
    w.th.want = area ? kBookThumbs : ~thumbs_unused();
    for (int i = 0; i < kThumbCount; i++) {
        int side = kThumbSizes[i];
        if (side == kept_from(area))
            w.th.want |= 1u << i;
        if (!(w.th.want >> i & 1))
            continue;
        w.th.px[i] = side;
        w.th.mem[i].resize((size_t)side * side);
        if (side == kThumbMax) {
            std::copy(px, px + (size_t)side * side, w.th.mem[i].begin());
            continue;
        }
        std::vector<uint32_t> acc((size_t)side * side * 3);
        std::vector<uint16_t> cx(side), cy(side);
        downscale(px, kThumbMax, side, acc.data(), cx.data(), cy.data(), w.th.mem[i].data());
    }
    s.kept = true;
    w.src = std::move(s);
    if (sync_) {
        run_write(w);
        return true;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        thumb_writes_.push_back(std::move(w));
    }
    cv_.notify_one();
    return true;
}

void ArtService::set_shelf(std::shared_ptr<const ShelfList> s)
{
    std::lock_guard<std::mutex> l(mu_);
    shelf_ = std::move(s);
}

bool ArtService::try_hit(const ArtSource& s, const Job& j, int64_t t0, bool show, bool ahead, ArtPath path)
{
    ArtResult res;
    res.id = j.src.id;
    res.key = j.key;
    res.px = j.px;
    res.ahead = ahead;
    res.gen = j.gen;
    res.preload = j.pre;
    res.path = path;
    const std::string& root = thumb_root(s);
    bool old = false;
    if (!thumb_read(root, j.px, s, res.img, &old))
        return false;
    Image kept;
    if (old && rewrites(s))
        kept = res.img;
    if (in_area(s))
        thumb_used(thumb_path(root, j.px, s.id));
    if (show) {
        if (t0)
            time_job(hits_, t0, {mono_ns() - t0});
        res.ok = true;
        post(std::move(res));
    }
    if (kept.w)
        rewrite_thumb(s, kept);
    return true;
}

bool ArtService::stale(int fd, const ArtSource& s) const
{
    struct stat st;
    int e = opts_.file_stat ? opts_.file_stat(fd, st) : fstat(fd, &st);
    return e != 0 || (int64_t)st.st_mtime != s.mtime || (int64_t)st.st_size != s.size;
}

bool ArtService::stopped(const Job& j)
{
    std::lock_guard<std::mutex> l(mu_);
    if (!run_promoted_) {
        ahead_run_ = false;
        return false;
    }
    if (run_first_) {
        if (first_on_)
            jobs_.insert(jobs_.begin(), std::move(first_));
        first_ = j;
        first_on_ = true;
    } else {
        jobs_.push_back(j);
    }
    return true;
}

bool ArtService::photo_turn(const Job& j)
{
    std::lock_guard<std::mutex> l(mu_);
    if (work_drop_)
        return false;
    if (first_on_)
        jobs_.insert(jobs_.begin(), j);
    else
        first_ = j;
    first_on_ = photo_first_ = true;
    turned_ = j.src.id;
    return true;
}

void ArtService::work(const Job& j, bool fill, bool first, bool ahead)
{
    room_first_ = first && !fill;
    struct RoomEnd {
        bool& on;
        ~RoomEnd()
        {
            on = false;
            mem::g_cover_kb = 0;
        }
    } room_end{room_first_};
    bool timed = log_info_on() && !fill && !ahead, clocked = log_info_on(), thumbs = j.src.thumbs;
    if constexpr (board::kStyleUi)
        if (j.src.photo)
            photo_side(j.src);
    auto probe = [&](const ArtSource& s) {
        bool page = timed && thumbs && s.kind != ArtKind::None && (!apart_ || in_area(s)) &&
                    paged(thumb_held(thumb_root(s), j.px, s.id));
        return page ? ArtPath::Page : ArtPath::Card;
    };
    ArtPath own = probe(j.src), other = probe(j.alt);
    auto stamp = [clocked] { return clocked ? mono_ns() : 0; };
    int64_t t0 = stamp(), a0 = ahead && log_info_on() ? mono_ns() : 0;
    if (a0)
        log_info("funeos: art ahead %016llx start\n", (unsigned long long)j.src.id);
    auto since_stop = [&] {
        std::lock_guard<std::mutex> l(mu_);
        return ms(mono_ns() - stop_at_);
    };
    auto leave = [&](bool kept) {
        if (stopped(j))
            return;
        ArtResult r;
        r.id = j.src.id;
        r.px = j.px;
        r.ahead = r.stopped = true;
        r.kept = kept;
        post(std::move(r));
    };
    auto stop = [&] {
        if (a0)
            log_info("funeos: art ahead %016llx stopped %.1f ms after the ask, %.1f ms in\n",
                     (unsigned long long)j.src.id, since_stop(), ms(mono_ns() - a0));
        leave(false);
    };
    auto stored = [&](const ArtSource& s) {
        int px = area_file(s.path) ? std_px(kQpTile) : j.px;
        if (!ahead || !j.dark || !thumb_kept(thumb_root(s), px, s))
            return false;
        if (a0)
            log_info("funeos: art ahead %016llx is stored\n", (unsigned long long)j.src.id);
        leave(true);
        return true;
    };
    auto posted = [&] {
        if (a0)
            log_info("funeos: art ahead %016llx posted in %.1f ms\n", (unsigned long long)j.src.id, ms(mono_ns() - a0));
    };
    size_t queued = clocked && persist_ ? persist_->queued() : 0;
    const char* what = fill              ? "fill"
                       : ahead && j.dark ? "dark"
                       : ahead           ? "ahead"
                       : j.pre           ? "preload"
                       : j.list          ? "list"
                                         : "pinned";
    auto slow_hit = [&](const ArtSource& s) {
        int64_t ns = clocked ? mono_ns() - t0 : 0;
        if (ns > kSlowJobNs)
            log_info("funeos: art slow %s hit %lld ms, persist queue %zu, %s (%lld B, art at %u + %lld)\n", what,
                     (long long)(ns / 1000000), queued, s.path.c_str(), (long long)s.size, s.off,
                     (long long)(s.len ? s.len : s.size));
    };
    if (ahead && ahead_stop_.load()) {
        stop();
        return;
    }
    if (thumbs && stored(j.src))
        return;
    if (thumbs && try_hit(j.src, j, timed ? t0 : 0, !fill, ahead, own)) {
        posted();
        slow_hit(j.src);
        return;
    }
    bool alt = thumbs && (!apart_ || area_file(j.alt.path)) &&
               same_picture(j.src, j.alt, ahead ? &ahead_stop_ : nullptr);
    if (alt)
        mark_same(j.src, j.alt);
    const ArtSource& src = alt ? j.alt : j.src;
    if (alt && stored(src))
        return;
    if (alt && try_hit(src, j, timed ? t0 : 0, !fill, ahead, other)) {
        posted();
        slow_hit(src);
        return;
    }
    if (thumbs && derive_row(src, j, !fill, ahead, alt ? other : own)) {
        posted();
        return;
    }
    if (thumbs && serve_write(src, j, fill, first, ahead)) {
        posted();
        slow_hit(src);
        return;
    }
    if (src.kept && kept_size(src, j, !fill, ahead)) {
        posted();
        return;
    }
    ArtResult res;
    res.id = j.src.id;
    res.px = j.px;
    res.ahead = ahead;
    auto failed = [&] {
        if (fill)
            return;
        if (timed)
            time_job(fails_, t0, {mono_ns() - t0});
        post(std::move(res));
        posted();
    };
    if (src.kept) {
        res.status = ArtStatus::Failed;
        failed();
        return;
    }
    ArtStatus marked = bad_status(src);
    if (marked != ArtStatus::Ok) {
        res.status = marked;
        failed();
        return;
    }
    int fd = src.photo ? -1 : ::open(src.path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0 && !src.photo) {
        fprintf(stderr, "funeos: art %s: %s, read error\n", src.path.c_str(), strerror(errno));
        res.status = ArtStatus::Io;
        failed();
        return;
    }
    if (!src.photo && stale(fd, src)) {
        ::close(fd);
        log_info("funeos: art %s changed since the index\n", src.path.c_str());
        res.status = ArtStatus::Io;
        failed();
        return;
    }
    bool area = in_area(src), began = area && area_room();
    uint32_t gen;
    {
        std::lock_guard<std::mutex> l(mu_);
        began = area ? began : writable_;
        gen = gen_.load();
    }
    if (!arena_ready()) {
        if (fd >= 0)
            ::close(fd);
        fprintf(stderr, "funeos: art %s: arena not mapped\n", src.path.c_str());
        res.status = ArtStatus::Io;
        failed();
        return;
    }
    int64_t t1 = stamp();
    bool asked = board::kArtAskedFirst && j.list && !fill;
    Thumbs th;
    th.want = began && thumbs && !asked ? src.want & ~thumbs_unused() & (area ? kAreaThumbs : ~0u) : 0;
    for (int i = 0; area && i < kThumbCount; i++)
        if ((th.want >> i & 1) && thumb_kept(area_thumbs_, kThumbSizes[i], src))
            th.want &= ~(1u << i);
    th.stop = ahead ? &ahead_stop_ : fill ? nullptr : first ? &work_stop_ : j.list ? &fly_stop_ : nullptr;
    th.turn = first && !ahead && j.src.id != turned_ ? &photo_due_ : nullptr;
    th.halt = apart_ ? &quit_ : &holding_;
    th.on_size = opts_.on_size;
    for (int i = 0; i < kThumbCount; i++)
        if (kThumbSizes[i] == j.px)
            th.want |= 1u << i;
    std::string why;
    uint64_t len = src.len ? src.len : (uint64_t)src.size;
    int64_t t2 = stamp();
    uint64_t size = opts_.file_size ? opts_.file_size(src.path) : 0;
    ArtStatus st;
    if (src.photo) {
        st = decode_photo(src, th, &why);
    } else {
        crash::PathScope at(src.path.c_str());
        st = decode_art(fd, src.off, len, src.kind, arena_, th, &why, size);
    }
    int64_t t3 = stamp();
    if (th.anon_kb > peak_anon_.load())
        peak_anon_ = th.anon_kb;
    auto release = [&](bool keep) {
        if (fd < 0)
            return;
        bool range = board::kMem.prefetch > 0;
        if (!keep)
            posix_fadvise(fd, range ? (off_t)src.off : 0, range ? (off_t)len : 0, POSIX_FADV_DONTNEED);
        ::close(fd);
    };
    bool cached = asked && st == ArtStatus::Ok;
    if (!cached)
        release(false);
    auto slow = [&](bool stopped) {
        int64_t ns = clocked ? mono_ns() - t0 : 0;
        if (ns > kSlowJobNs)
            log_info("funeos: art slow %s %s %lld ms: lookup %lld read %lld decode %lld scale %lld ms, persist queue "
                     "%zu, %s (%lld B, art at %u + %llu)\n",
                     what, stopped ? "stopped job" : "job", (long long)(ns / 1000000), (long long)((t1 - t0) / 1000000),
                     (long long)(th.read_ns / 1000000), (long long)((t3 - t2 - th.read_ns - th.scale_ns) / 1000000),
                     (long long)(th.scale_ns / 1000000), queued, src.path.c_str(), (long long)src.size, src.off,
                     (unsigned long long)len);
    };
    if (st == ArtStatus::Stopped && ahead) {
        slow(true);
        stop();
        return;
    }
    if (st == ArtStatus::Stopped && (th.turn || th.stop == &work_stop_) && !(th.stop && th.stop->load()) &&
        photo_turn(j)) {
        slow(true);
        return;
    }
    if (st == ArtStatus::Held) {
        if (ahead)
            stop();
        else
            park(j, fill, first, th.need);
        return;
    }
    log_info("funeos: art %016llx decoded %d px, arena peak %zu KiB, anon %ld kB\n", (unsigned long long)src.id, j.px,
             th.arena_peak >> 10, th.anon_kb);
    if (st != ArtStatus::Stopped)
        decoded_++;
    if (opts_.on_decode)
        opts_.on_decode();
    if (st == ArtStatus::Stopped) {
        res.stopped = true;
        slow(true);
        post(std::move(res));
        return;
    }
    if (st != ArtStatus::Ok && src.photo) {
        res.status = st;
        slow(false);
        failed();
        return;
    }
    if (st != ArtStatus::Ok) {
        bool cut = st == ArtStatus::Io || st == ArtStatus::Memory || th.halted || (holding_.load() && !apart_) ||
                   access(src.path.c_str(), F_OK) != 0;
        fprintf(stderr, "funeos: art %s: %s%s\n", src.path.c_str(), why.c_str(),
                st == ArtStatus::Io       ? ", read error"
                : st == ArtStatus::Memory ? ", our arena"
                : cut                     ? ", card going"
                                          : "");
        if (!cut && thumbs && st == ArtStatus::Capped && (!apart_ || th.slow))
            mark_capped(src, CapFor::List, th.slow);
        else if (!cut && thumbs && !apart_)
            mark_bad(src);
        res.bad = !cut;
        res.status = cut && st != ArtStatus::Memory ? ArtStatus::Io : st;
        slow(false);
        failed();
        return;
    }
    if (ahead) {
        bool cut;
        {
            std::lock_guard<std::mutex> l(mu_);
            cut = ahead_stop_ && !run_promoted_;
        }
        if (cut) {
            slow(true);
            stop();
            return;
        }
    }
    bool writable, filling = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        writable = began && (area || writable_) && thumbs;
        auto same = [&](const Job& k) { return k.src.id == j.src.id; };
        uint32_t back = j.pos;
        for (const std::deque<Job>* q : {&fills_, &kept_, &pre_missed_})
            for (const Job& k : *q)
                if (same(k))
                    back = std::min(back, k.pos);
        fill_pos_ = std::min(fill_pos_, back);
        fills_.erase(std::remove_if(fills_.begin(), fills_.end(), same), fills_.end());
        kept_.erase(std::remove_if(kept_.begin(), kept_.end(), same), kept_.end());
        pre_missed_.erase(std::remove_if(pre_missed_.begin(), pre_missed_.end(), same), pre_missed_.end());
        uint32_t rest = src.want & ~thumbs_unused() & ~th.want & ((1u << kThumbCount) - 1);
        if (!writable && thumbs && !area && gen == gen_.load()) {
            std::deque<Job>& q = writable_ ? fills_ : kept_;
            q.push_back(j);
            q.back().pos = back;
            if (q.size() > kFillMax)
                q.pop_front();
        } else if (asked && writable && rest) {
            Job f = j;
            f.pos = back;
            f.pane = f.list = false;
            f.px = thumb_top(rest);
            (alt ? f.alt : f.src).want = rest;
            fills_.push_back(std::move(f));
            if (fills_.size() > kFillMax)
                fills_.pop_front();
            filling = true;
        }
    }
    if (cached)
        release(filling);
    for (int i = 0; i < kThumbCount; i++)
        if ((th.want >> i & 1) && th.px[i] == j.px) {
            res.ok = true;
            thumb_image(th.mem[i].data(), j.px, res.img);
        }
    if (!res.ok && !fill)
        fprintf(stderr, "funeos: art %016llx has no %d px thumb\n", (unsigned long long)j.src.id, j.px);
    int64_t t5 = stamp(), read_ns = th.read_ns, scale_ns = th.scale_ns;
    slow(false);
    if (!fill) {
        post(std::move(res));
        posted();
    }
    bool held = first;
    if (ahead) {
        std::lock_guard<std::mutex> l(mu_);
        held = run_first_;
    }
    if (held && writable && !apart_) {
        std::lock_guard<std::mutex> l(mu_);
        if (gen == gen_.load() && (area || writable_)) {
            auto same = [&](const ThumbWrite& w) { return w.src.id == src.id; };
            thumb_writes_.erase(std::remove_if(thumb_writes_.begin(), thumb_writes_.end(), same), thumb_writes_.end());
            thumb_writes_.push_back({src, j, std::move(th), gen, thumb_root(src)});
            auto old = std::find_if(thumb_writes_.begin(), thumb_writes_.end(),
                                    [](const ThumbWrite& w) { return !w.src.kept; });
            if (thumb_writes_.size() > kThumbWriteMax && old != thumb_writes_.end())
                thumb_writes_.erase(old);
            writable = false;
        }
    }
    int left = writable ? write_thumbs(src, th, false, ahead ? &ahead_stop_ : nullptr) : -1;
    if (left >= 0) {
        if (a0)
            log_info("funeos: art ahead %016llx write out stopped %.1f ms after the ask, %d sizes left\n",
                     (unsigned long long)j.src.id, since_stop(), __builtin_popcount(th.want >> left));
        std::lock_guard<std::mutex> l(mu_);
        if (gen == gen_.load() && !area) {
            std::deque<Job>& q = writable_ ? fills_ : kept_;
            q.push_back({j.src, th.px[left], j.alt});
            if (q.size() > kFillMax)
                q.pop_front();
        }
    }
    if (timed)
        time_job(misses_, t0,
                 {t1 - t0, read_ns, t3 - t2 - read_ns - scale_ns, scale_ns, mono_ns() - t5, t5 - t0});
}

bool ArtService::serve_write(const ArtSource& src, const Job& j, bool fill, bool first, bool ahead)
{
    ThumbWrite w;
    {
        std::lock_guard<std::mutex> l(mu_);
        auto it = std::find_if(thumb_writes_.begin(), thumb_writes_.end(), [&](const ThumbWrite& x) {
            return x.src.id == src.id && x.src.mtime == src.mtime && x.src.size == src.size;
        });
        if (it == thumb_writes_.end())
            return false;
        w = std::move(*it);
        thumb_writes_.erase(it);
    }
    bool served = false;
    for (int i = 0; !served && i < kThumbCount; i++)
        if ((w.th.want >> i & 1) && w.th.px[i] == j.px) {
            served = true;
            if (fill)
                break;
            ArtResult res;
            res.id = j.src.id;
            res.px = j.px;
            res.ok = true;
            res.ahead = ahead;
            thumb_image(w.th.mem[i].data(), j.px, res.img);
            post(std::move(res));
        }
    if (first) {
        std::lock_guard<std::mutex> l(mu_);
        thumb_writes_.push_back(std::move(w));
        return served;
    }
    run_write(w);
    return served;
}

void ArtService::run_write(ThumbWrite& w)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (w.gen != gen_.load() || w.root != thumb_root(w.src))
            return;
        if (!writable_ && !area_file(w.src.path)) {
            if (w.src.kept)
                return;
            kept_.push_back(std::move(w.job));
            if (kept_.size() > kFillMax)
                kept_.pop_front();
            return;
        }
    }
    int64_t t = log_info_on() ? mono_ns() : 0;
    write_thumbs(w.src, w.th, !w.src.kept);
    if (t)
        log_info("funeos: art %016llx held thumbnails written in %.1f ms\n", (unsigned long long)w.src.id,
                 ms(mono_ns() - t));
}

bool ArtService::rewrites(const ArtSource& src)
{
    if (persist_ && persist_->queued() >= kRewriteQueue)
        return false;
    if (in_area(src))
        return true;
    std::lock_guard<std::mutex> l(mu_);
    return writable_;
}

void ArtService::rewrite_thumb(const ArtSource& src, const Image& img)
{
    const std::string& root = thumb_root(src);
    bool area = in_area(src);
    if (!(area ? area_room() : rewrite_room()) || !mkdirs(root + "/tmp"))
        return;
    put_thumb(root, img.w, src.id, thumb_encode16(src, img), area);
    if (!area)
        batch_turn();
    log_info("funeos: art %016llx %d px rewritten 16 bit\n", (unsigned long long)src.id, img.w);
}

void ArtService::put_thumb(const std::string& root, int px, uint64_t id, std::vector<uint8_t> enc, bool area,
                           bool kept)
{
    std::string path = thumb_path(root, px, id);
    if (!mkdirs(dir_of(path)))
        return;
    std::string tmp = root + "/tmp/" + std::to_string(px) + "-" + base_of(path) + ".tmp";
    if (area)
        area_bytes_ += enc.size();
    else
        batch_.wrote(enc.size());
    bool hold = persist_ && kept;
    uint64_t n = 0;
    if (hold) {
        std::lock_guard<std::mutex> l(kept_writes_->mu);
        n = ++kept_writes_->next;
        kept_writes_->rows.push_back({id, n, enc});
    }
    if (persist_)
        persist_->write(path, std::move(enc), tmp, 0644, WriteForm::Fresh);
    else
        write_atomic(path, enc.data(), enc.size(), tmp, 0644, WriteForm::Fresh);
    if (hold)
        persist_->call([k = kept_writes_, n] {
            std::lock_guard<std::mutex> l(k->mu);
            k->rows.erase(std::remove_if(k->rows.begin(), k->rows.end(),
                                         [n](const KeptWrites::Row& r) { return r.n == n; }),
                          k->rows.end());
        });
}

int ArtService::write_thumbs(const ArtSource& src, const Thumbs& th, bool skip, const std::atomic<bool>* stop)
{
    const std::string& root = thumb_root(src);
    bool area = in_area(src);
    if (!mkdirs(root + "/tmp"))
        return -1;
    if (opts_.on_write)
        opts_.on_write();
    bool copies = !kPix16 || area || rewrite_room();
    for (int i = 0; i < kThumbCount; i++) {
        if (!(th.want >> i & 1) || (area && !src.kept && !(kAreaThumbs >> i & 1)))
            continue;
        if (stop && stop->load())
            return i;
        if (skip && !area && access(thumb_path(root, th.px[i], src.id).c_str(), F_OK) == 0)
            continue;
        if (!copies && absent(thumb_path(root, th.px[i], src.id)) && thumb_kept(root, th.px[i], src, true))
            continue;
        put_thumb(root, th.px[i], src.id, thumb_encode(src, th.px[i], th.mem[i]), area,
                  src.kept && th.px[i] == kept_from(area));
    }
    uint64_t cap = 0;
    if (!area)
        batch_turn();
    else if (area_room(&cap) && area_bytes_ > cap)
        area_over_ = true;
    return -1;
}

bool ArtService::in_area(const ArtSource& s) const { return area_file(s.path) || (s.photo && apart_); }

bool ArtService::area_src(const ArtSource& s) const { return area_file(s.path) || (s.photo && away_); }

const std::string& ArtService::thumb_root(const ArtSource& s) const
{
    return in_area(s) ? area_thumbs_ : root_;
}

bool ArtService::area_room(uint64_t* cap)
{
    struct statvfs v {};
    if (!*board::kUserArea || statvfs(board::kUserArea, &v) != 0)
        return false;
    if (cap)
        *cap = std::min(kAreaThumbCap, (uint64_t)v.f_blocks * v.f_frsize / 100);
    return keeps_free(v);
}

bool ArtService::rewrite_room()
{
    struct statvfs v {};
    int e = opts_.fs_stat ? opts_.fs_stat(root_, v) : statvfs(root_.c_str(), &v);
    return e == 0 && keeps_free(v);
}

void ArtService::area_lib(std::shared_ptr<const Snapshot> s)
{
    if (sync_)
        return;
    {
        std::lock_guard<std::mutex> l(mu_);
        area_lib_in_ = std::move(s);
        stat_due_ = stat_due_ || held_;
    }
    cv_.notify_one();
}

bool ArtService::area_sweep_due() const
{
    return *board::kUserArea && (area_sweep_.on || area_over_ || (area_lib_in_ && st_[1].cover.ready()));
}

void ArtService::area_sweep_step()
{
    AreaSweep& w = area_sweep_;
    std::shared_ptr<const Snapshot> lib;
    if (st_[1].cover.ready()) {
        std::lock_guard<std::mutex> l(mu_);
        lib = std::exchange(area_lib_in_, nullptr);
    }
    if (!w.on || lib) {
        w = AreaSweep{};
        w.on = true;
        if constexpr (board::kReader)
            if (!book_.active)
                parts_sweep(area_dir_ + "/books", kBookStaleS);
        std::shared_ptr<const ShelfList> shelf;
        {
            std::lock_guard<std::mutex> l(mu_);
            shelf = shelf_;
        }
        for (size_t i = 0; shelf && i < shelf->books.size(); i++)
            if (shelf->books[i].art && area_file(shelf->books[i].path))
                w.books.push_back(shelf->books[i].art);
        std::sort(w.books.begin(), w.books.end());
        w.from = (int64_t)time(nullptr);
        if (apart_ && area_art_ && lib) {
            photo_lib_ = lib;
            art_due_ = art_due_ || area_art_->walk_failed();
        }
        w.lib = std::move(lib);
        w.named = w.lib != nullptr;
        area_over_ = false;
        if (DIR* d = opendir(area_thumbs_.c_str())) {
            while (dirent* e = readdir(d))
                if (int px = size_dir(e->d_name))
                    w.px.push_back(px);
            closedir(d);
        }
        if (w.px.empty()) {
            area_bytes_ = 0;
            w = AreaSweep{};
        }
        return;
    }
    if (w.named && w.track < w.lib->tracks()) {
        for (uint32_t n = 0; n < kAreaSweepStep && w.track < w.lib->tracks(); n++, w.track++)
            for (const ArtSource& a : art_sources(*w.lib, w.track, card_root_, board::kUserArea)) {
                std::string rel;
                if (media_rel(card_root_, board::kUserArea, a.path, rel))
                    w.live.push_back(art_id(rel, a.off));
            }
        if (w.track < w.lib->tracks())
            return;
        const StoreIndex& ix = st_[1].cover;
        for (size_t i = 0; i < ix.files(); i++)
            w.live.push_back(store_art_id(ix.path(ix.key(i)), ix.mtime(i), ix.size(i)));
        for (const ArtPhoto& p : area_art_ ? area_art_->photos() : std::vector<ArtPhoto>())
            w.live.push_back(p.id);
        std::sort(w.live.begin(), w.live.end());
        w.live.erase(std::unique(w.live.begin(), w.live.end()), w.live.end());
        return;
    }
    if (!w.px.empty()) {
        int px = w.px.back();
        char b[24];
        snprintf(b, sizeof b, "/%d/%02x", px, (unsigned)w.bucket);
        std::string sub = area_thumbs_ + b;
        if (DIR* d = opendir(sub.c_str())) {
            while (dirent* e = readdir(d)) {
                struct stat st;
                uint64_t id = 0;
                if (!thumb_file(e->d_name) || sscanf(e->d_name, "%16" SCNx64, &id) != 1 ||
                    fstatat(dirfd(d), e->d_name, &st, 0) != 0)
                    continue;
                bool fresh = st.st_mtime >= w.from && st.st_mtime <= time(nullptr);
                bool book = std::binary_search(w.books.begin(), w.books.end(), id);
                bool keep = book || ((area_px(px) || fresh) && (!w.named || fresh ||
                                                                std::binary_search(w.live.begin(), w.live.end(), id)));
                if (keep)
                    w.files.push_back({id, (int64_t)st.st_mtime, (uint32_t)st.st_size, px});
                else
                    w.drop.push_back({id, 0, (uint32_t)st.st_size, px});
            }
            closedir(d);
        }
        if (++w.bucket > 0xFF) {
            w.bucket = 0;
            w.px.pop_back();
        }
        return;
    }
    if (!w.ranked) {
        w.ranked = true;
        std::unordered_map<uint64_t, int64_t> used;
        uint64_t total = 0, cap = 0;
        for (const AreaThumb& f : w.files) {
            int64_t& at = used[f.id];
            at = std::max(at, f.used);
            total += f.size;
        }
        area_room(&cap);
        if (cap && total > cap) {
            const int np = std_px(kNpArt);
            std::sort(w.files.begin(), w.files.end(), [&](const AreaThumb& a, const AreaThumb& b) {
                return std::make_tuple(a.px != np, used[a.id], a.id) < std::make_tuple(b.px != np, used[b.id], b.id);
            });
            for (size_t i = 0; i < w.files.size() && total > cap / 10 * 9; i++) {
                total -= w.files[i].size;
                w.drop.push_back(w.files[i]);
            }
        }
        area_bytes_ = total;
        if (!w.drop.empty())
            log_event("funeos: art internal covers %zu files removed, %llu kB left\n", w.drop.size(),
                      (unsigned long long)(total / 1024));
        w.files = {};
        return;
    }
    for (uint32_t n = 0; n < kAreaSweepStep && !w.drop.empty(); n++) {
        unlink_thumb(area_thumbs_, w.drop.back().px, w.drop.back().id);
        w.drop.pop_back();
    }
    if (w.drop.empty())
        w = AreaSweep{};
}

void ArtService::time_job(Timing& t, int64_t start, std::initializer_list<int64_t> parts)
{
    if (!t.n)
        t.from = start;
    t.n++;
    int i = 0;
    for (int64_t v : parts) {
        t.sum[i] += v;
        t.max[i] = std::max(t.max[i], v);
        i++;
    }
}

void ArtService::log_timing(int64_t now, bool all)
{
    static const char* const kHit[] = {"total"};
    static const char* const kMiss[] = {"lookup", "read", "decode", "scale", "write", "post"};
    auto flush = [&](Timing& t, const char* what, const char* const* names, int count) {
        if (!t.n || (!all && now - t.from < 1000000000))
            return;
        std::string parts;
        char b[64];
        for (int i = 0; i < count; i++) {
            snprintf(b, sizeof b, " %s avg %.1f max %.1f", names[i], ms(t.sum[i] / t.n), ms(t.max[i]));
            parts += b;
        }
        log_info("funeos: art %u %s in %lld ms:%s ms\n", t.n, what, (long long)((now - t.from) / 1000000),
                 parts.c_str());
        t = Timing{};
    };
    flush(hits_, "hits", kHit, 1);
    flush(misses_, "misses", kMiss, 6);
    flush(fails_, "failed", kHit, 1);
}

void ArtService::walk_line(bool done, size_t walked, size_t dirs, bool sum, bool failed)
{
    log_event("funeos: art walk %s: %zu images, %zu sources, %zu of %zu buckets in %lld ms, raw %lld ms, sync %lld ms, "
              "index %s%s%s%s\n",
              done ? "done" : "cut", store_.entries().size(), store_.sources().size(), walked, dirs,
              (long long)((mono_ns() - walk_t0_) / 1000000), (long long)raw_ms_, (long long)sync_ms_,
              !done || store_.walk_kept() ? "kept" : failed ? "write failed" : "written", sum ? ", sum written" : "",
              pass_why_.empty() ? "" : ", no raw pass: ", pass_why_.c_str());
}

bool ArtService::pass_a()
{
    TreePass a;
    if (!pass_(root_, &holding_, a) && a.why.empty())
        a.why = "failed";
    if (a.failed)
        fprintf(stderr, "funeos: art raw pass failed: %s\n", a.why.c_str());
    raw_ms_ += a.ms;
    sync_ms_ += a.sync_ms;
    if (holding_.load() || store_.plan(a, pass_why_) != ArtWalk::Confirmed)
        return false;
    store_.confirm();
    log_event("funeos: art index confirmed: %zu images, %zu sources, %zu dirs, raw %lld ms, sync %lld ms\n",
              store_.entries().size(), store_.sources().size(), a.dirs.size(), (long long)raw_ms_,
              (long long)sync_ms_);
#if FD_DEVCTL
    if (!dev_.empty() && access((dev_ + "/artmtime").c_str(), F_OK) == 0)
        store_.refresh_mtimes();
#endif
    {
        std::lock_guard<std::mutex> l(mu_);
        walk_rush_ = false;
    }
    publish_keys();
    if (opts_.on_walk)
        opts_.on_walk();
    return true;
}

void ArtService::batch_turn(bool idle)
{
    if (artists_)
        store_.take_changes(batch_);
    if (!flush_ || !persist_) {
        batch_ = ArtChanges{};
        return;
    }
    int64_t now = mono_ns();
    if (!batch_at_ && batch_.any())
        batch_at_ = now;
    if (batch_at_ && !holding_.load() &&
        (idle || now - batch_at_ >= kArtBatchMs * 1000000 || batch_.bytes >= kArtBatchBytes ||
         batch_.files >= kArtBatchFiles))
        batch_flush();
}

void ArtService::batch_flush()
{
    ArtFlushFn fn = flush_;
    std::shared_ptr<ArtFlushLeft> left = batch_left_;
    left->failed = false;
    uint32_t files = batch_.files;
    uint64_t bytes = batch_.bytes;
    batch_ = ArtChanges{};
    batch_at_ = 0;
    auto job = [fn, left, files, bytes] {
        ArtFlush f;
        if (!fn(f)) {
            left->failed = true;
            if (!left->said.exchange(true))
                fprintf(stderr, "funeos: art batch flush failed: %s\n", f.why.c_str());
            return;
        }
        left->said = false;
        if (f.ran)
            log_info("funeos: art batch %u files %llu bytes, device %lld ms, syncfs %lld ms\n", files,
                     (unsigned long long)bytes, (long long)f.dev_ms, (long long)f.sync_ms);
    };
    auto dropped = [left] { left->failed = true; };
    persist_->call(root_, std::move(job), std::move(dropped), false);
}

void ArtService::read_job(Read& rd)
{
    FileRead fr;
    fr.path = std::move(rd.path);
    if (rd.lrc && rd.view) {
        LyricsFound l = lyrics_for(*rd.view, &fr.sink);
        fr.lines = std::move(l.lines);
        fr.plain = std::move(l.plain);
        fr.source = l.source;
        fr.credit = std::move(l.credit);
        fr.status = fr.lines.empty() && fr.plain.empty() ? 0 : 1;
    } else if (rd.lrc && rd.snap) {
        LyricsFound l = lyrics_for(*rd.snap, rd.track, fr.path);
        fr.lines = std::move(l.lines);
        fr.plain = std::move(l.plain);
        fr.source = l.source;
        fr.isrc = std::move(l.isrc);
        fr.credit = std::move(l.credit);
        fr.from = l.from;
        fr.want = l.want;
        fr.span = l.span;
        if (rd.track < rd.snap->tracks())
            fr.track = rd.snap->track(rd.track).id;
        fr.status = fr.lines.empty() ? 0 : 1;
    } else if (rd.lrc) {
        LyricsBeside own = lyrics_beside(fr.path, false, 0);
        fr.lines = std::move(own.lines);
        fr.plain = std::move(own.plain);
        fr.status = fr.lines.empty() && fr.plain.empty() ? 0 : 1;
        fr.source = fr.status ? LrcSource::Beside : LrcSource::None;
    } else {
        fr.status = read_or_tmp(fr.path, fr.bytes, kListReadMax);
        if (fr.status > 0)
            fr.left = (uint8_t)leftovers(fr.path);
    }
    std::lock_guard<std::mutex> l(mu_);
    read_done_.push_back(std::move(fr));
}

ArtService::AreaTask ArtService::area_pick() const
{
    if (!*board::kUserArea)
        return AreaTask::None;
    if (std::any_of(reads_.begin(), reads_.end(), area_read<Read>))
        return AreaTask::Read;
    if (std::any_of(lrcs_.begin(), lrcs_.end(), area_lyrics))
        return AreaTask::Lyrics;
    bool dec = !decode_hold_.load();
    auto mine = [this](const Job& j) { return area_src(j.src); };
    if (dec && decode_pick(true, true) >= 0)
        return AreaTask::Decode;
    if (dec && away_ && area_art_ && bd_pending_ && !bd_want_ahead_ && turned())
        return AreaTask::Backdrop;
    if (dec && cover_pending_ && soft_id_ && cover_ask_.src.id == soft_id_)
        return AreaTask::Cover;
    if (dec && first_on_ && mine(first_))
        return AreaTask::First;
    if (dec && std::any_of(jobs_.begin(), jobs_.end(), mine))
        return AreaTask::Job;
    if (dec && held_ && parked_due())
        return AreaTask::Parked;
    if (dec && cover_pending_)
        return AreaTask::Cover;
    if (dec && ground_pending_ && ground_ask_.src)
        return AreaTask::Ground;
    if (dec && fold_pending_ && (fold_ask_.src || !fold_ask_.tile.mem.empty()))
        return AreaTask::Fold;
    if (dec && away_ && area_art_ && (bd_pending_ || bd_keep_))
        return AreaTask::Backdrop;
    if (dec && decode_pick(false, true) >= 0)
        return AreaTask::Decode;
    if (dec && (std::any_of(gets_.begin(), gets_.end(), area_get) ||
                std::any_of(bt_gets_.begin(), bt_gets_.end(), area_get)))
        return AreaTask::Get;
    if (dec && area_art_ && !art_due_ && !area_art_->walking() &&
        std::any_of(pushes_.begin(), pushes_.end(), area_push))
        return AreaTask::Push;
    if (tags_due())
        return AreaTask::Tags;
    if (stat_due_)
        return AreaTask::Stat;
    if (dec && std::any_of(wide_.begin(), wide_.end(), [](const WideGet& w) { return area_file(w.src.path); }))
        return AreaTask::Wide;
    if (st_[1].due || st_[1].cover.walking() || st_[1].lrc.walking() || photos_due())
        return AreaTask::Index;
    if (dec && !ahead_off_ && std::any_of(ahead_.begin(), ahead_.end(), mine))
        return AreaTask::Ahead;
    if (area_sweep_due())
        return AreaTask::Sweep;
    if (area_tabs_at_ >= 0 && mono_ns() - area_tabs_at_ >= kFetchFlushNs)
        return AreaTask::Flush;
    return AreaTask::None;
}

bool ArtService::area_step(std::unique_lock<std::mutex>& l)
{
    AreaTask t = area_pick();
    if (t == AreaTask::None)
        return false;
    Read rd;
    Job j;
    DecodeAsk da;
    CoverAsk ca;
    GroundAsk ga;
    FoldAsk fa;
    GetJob gj;
    LrcJob lj;
    PushJob pj;
    uint64_t bk = 0;
    uint32_t bc = 0;
    bool ba = false, bd = false;
    auto mine = [this](const Job& x) { return area_src(x.src); };
    bool fill = false, first = t == AreaTask::First;
    size_t waited = 0;
    WideGet wg;
    fly_stop_ = false;
    if (t == AreaTask::Read) {
        auto it = std::find_if(reads_.begin(), reads_.end(), area_read<Read>);
        rd = std::move(*it);
        reads_.erase(it);
    } else if (t == AreaTask::Decode) {
        int k = decode_pick(true, true);
        da = decode_take(k >= 0 ? k : decode_pick(false, true));
    } else if (t == AreaTask::First) {
        if (first_.src.id == soft_id_)
            soft_id_ = 0;
        j = std::move(first_);
        first_on_ = photo_first_ = false;
        fly_id_ = j.src.id;
        fly_px_ = j.px;
        fly_list_ = false;
        work_mark(j);
    } else if (t == AreaTask::Job) {
        auto it = std::find_if(jobs_.rbegin(), jobs_.rend(), mine);
        j = std::move(*it);
        jobs_.erase(std::next(it).base());
        fly_id_ = j.src.id;
        fly_px_ = j.px;
        fly_list_ = j.list;
        work_mark(j);
    } else if (t == AreaTask::Parked) {
        Parked p = parked_take();
        j = std::move(p.job);
        fill = p.fill;
        first = p.first;
        waited = p.need;
        if (!fill) {
            fly_id_ = j.src.id;
            fly_px_ = j.px;
            fly_list_ = j.list;
            work_mark(j);
        }
    } else if (t == AreaTask::Cover) {
        ca = std::exchange(cover_ask_, CoverAsk{});
        cover_pending_ = false;
    } else if (t == AreaTask::Ground) {
        ga = std::exchange(ground_ask_, GroundAsk{});
        ground_pending_ = false;
    } else if (t == AreaTask::Fold) {
        fa = std::exchange(fold_ask_, FoldAsk{});
        fold_pending_ = false;
    } else if (t == AreaTask::Backdrop) {
        bd = bd_pending_;
        bk = bd ? bd_want_ : bd_keep_;
        bc = bd_want_crc_;
        ba = bd_want_ahead_;
        if (bd)
            bd_pending_ = bd_yield_ = photo_due_ = false;
        else
            bd_keep_ = 0;
    } else if (t == AreaTask::Push) {
        auto it = std::find_if(pushes_.begin(), pushes_.end(), area_push);
        pj = std::move(*it);
        pushes_.erase(it);
    } else if (t == AreaTask::Get) {
        auto it = std::find_if(gets_.begin(), gets_.end(), area_get);
        bool link = it != gets_.end();
        if (!link)
            it = std::find_if(bt_gets_.begin(), bt_gets_.end(), area_get);
        gj = std::move(*it);
        (link ? gets_ : bt_gets_).erase(it);
        if (link)
            gets_started_.push_back(gj.id);
    } else if (t == AreaTask::Lyrics) {
        auto it = std::find_if(lrcs_.begin(), lrcs_.end(), area_lyrics);
        lj = std::move(*it);
        lrcs_.erase(it);
    } else if (t == AreaTask::Stat) {
        stat_due_ = false;
    } else if (t == AreaTask::Ahead) {
        auto it = std::find_if(ahead_.begin(), ahead_.end(), mine);
        j = std::move(*it);
        ahead_.erase(it);
        run_id_ = j.src.id;
        run_px_ = j.px;
        run_dark_ = j.dark;
        run_promoted_ = run_first_ = run_posted_ = false;
        ahead_stop_ = false;
        ahead_run_ = true;
    } else if (t == AreaTask::Wide) {
        wg = wide_take(true);
    }
    busy_ = true;
    l.unlock();
    apart_ = true;
    if (t == AreaTask::Read && rd.lrc && rd.snap)
        tag_idle(rd.snap.get(), rd.track);
    if (t == AreaTask::Read)
        read_job(rd);
    else if (t == AreaTask::Decode)
        decode_job(da);
    else if (t == AreaTask::Cover)
        cover_job(ca);
    else if (t == AreaTask::Ground)
        ground_job(ga);
    else if (t == AreaTask::Fold)
        fold_job(fa);
    else if (t == AreaTask::Backdrop && bd)
        decode_backdrop_job(bk, bc, ba);
    else if (t == AreaTask::Backdrop)
        publish_entry(bk);
    else if (t == AreaTask::Get)
        get_job(gj);
    else if (t == AreaTask::Push)
        push_job(pj);
    else if (t == AreaTask::Tags)
        tag_idle();
    else if (t == AreaTask::Lyrics)
        lrc_job(lj);
    else if (t == AreaTask::Stat)
        stat_area();
    else if (t == AreaTask::Index)
        area_index();
    else if (t == AreaTask::Sweep)
        area_sweep_step();
    else if (t == AreaTask::Flush)
        area_flush();
    else if (t == AreaTask::Wide)
        wide_job(wg);
    else if (waited && waited > gate_left(first))
        park(std::move(j), fill, first, waited);
    else
        work(j, fill, first, t == AreaTask::Ahead);
    if (t == AreaTask::Lyrics || t == AreaTask::Read || t == AreaTask::Push || t == AreaTask::Tags)
        area_mark();
    apart_ = false;
    settled_wake(t == AreaTask::First || t == AreaTask::Job || t == AreaTask::Parked || t == AreaTask::Ahead ||
                 t == AreaTask::Index || t == AreaTask::Sweep || t == AreaTask::Flush);
    l.lock();
    if (t == AreaTask::Ahead) {
        ahead_run_ = false;
        run_promoted_ = run_first_ = run_posted_ = false;
    }
    busy_ = false;
    fly_px_ = work_px_ = -1;
    fly_list_ = work_first_ = work_drop_ = false;
    return true;
}

void ArtService::run()
{
    tid_ = self_tid();
    lower_priority(10, true);
    if constexpr (upd_in(UpdFrom::Net))
        inside_sweep();
    if (*board::kUserArea)
        remove_tmp(area_thumbs_ + "/tmp");
    {
        std::unique_lock<std::mutex> l(mu_);
        for (;;) {
            if (held_)
                ack_ = gen_.load();
            if (quit_) {
                l.unlock();
                area_close();
                return;
            }
            if (!held_) {
                if (enter_hold_) {
                    enter_wait(l);
                    continue;
                }
                break;
            }
            if (boot_file()) {
                if (enter_hold_) {
                    enter_wait(l);
                    continue;
                }
                BootJob bj = std::move(boots_.front());
                boots_.pop_front();
                l.unlock();
                boot_job(bj);
                wake();
                l.lock();
                continue;
            }
            if (stage_step(l))
                continue;
            if (area_pick() != AreaTask::None) {
                if (enter_hold_)
                    enter_wait(l);
                else
                    area_step(l);
                continue;
            }
            waiting_ = *board::kUserArea;
            if (waiting_ && idle_ask_.exchange(false))
                wake();
            auto up = [this] {
                return quit_ || !held_ || ack_.load() != gen_.load() || boot_file() || stage_due() ||
                       area_pick() != AreaTask::None;
            };
            int64_t end = parked_any() && !decode_hold_.load() ? parked_at_ : INT64_MAX;
            if (area_tabs_at_ >= 0)
                end = std::min(end, area_tabs_at_ + kFetchFlushNs);
            if (end != INT64_MAX)
                cv_.wait_for(l, std::chrono::nanoseconds(std::max<int64_t>(end - mono_ns(), 0)), up);
            else
                cv_.wait(l, up);
            waiting_ = false;
        }
        busy_ = true;
    }
    recover();
    {
        std::lock_guard<std::mutex> l(mu_);
        reindex_ = reindex_ || artists_;
        clear_ = clear_ || artists_;
        sweep_due_ = artists_;
    }
    int64_t mark = 0, rest_at = 0;
    for (;;) {
        if (opts_.on_turn)
            opts_.on_turn();
        if (mark) {
            work_ns_ += mono_ns() - mark;
            mark = 0;
        }
        Job j;
        Read rd;
        PushJob pj;
        LrcJob lj;
        GetJob gj;
        CardPut cp;
        UpdJob uj;
        BootJob bj;
        ThumbWrite tw;
        CoverAsk ca;
        GroundAsk ga;
        LayAsk la;
        FoldAsk fa;
        DecodeAsk da;
        bool sweep = false;
        uint64_t bk = 0, rk = 0, rf = 0;
        uint32_t bc = 0;
        bool ba = false;
        WideGet wg;
        size_t waited = 0;
        int task = 0, low = 0;
        bool read = false, fill = false, clear = false, first = false, ahead = false, pre = false, emptied = false;
        ArtistKeys pk;
        if (hits_.n || misses_.n || fails_.n)
            log_timing(mono_ns(), false);
        batch_turn();
        int64_t tabs_now = mono_ns();
        tabs_at_ = !tabs().dirty() ? -1 : tabs_at_ < 0 ? tabs_now : tabs_at_;
        bool stale = tabs_at_ >= 0 && tabs_now - tabs_at_ >= kFetchFlushNs;
        bool due = (artists_ && (store_.origins_due() || store_.index_due())) || stale || tabs().squeeze_due(today_);
        bool walking = artists_ && store_.walking();
        {
            std::unique_lock<std::mutex> l(mu_);
            due = due || same_dirty_ || batch_at_ != 0;
            if (!due || held_)
                rest_at = 0;
            busy_ = false;
            fly_px_ = work_px_ = -1;
            fly_pre_ = fly_list_ = work_first_ = work_drop_ = false;
            fill_pos_ = kNoPos;
            fly_stop_ = false;
            visible_idle_ = !visible_queued_locked();
            cv_.notify_all();
            if (enter_hold_ && !quit_ && !(held_ && ack_.load() != gen_.load()))
                enter_wait(l);
            auto pushes = [this] {
                PushJob::Kind k = pushes_.empty() ? PushJob::Begin : pushes_.front().kind;
                return !pushes_.empty() && !(decode_hold_.load() && (k == PushJob::Import || k == PushJob::UnitImport));
            };
            auto decodes = [this] {
                return !decode_hold_.load() &&
                       (!jobs_.empty() || first_on_ || parked_due() || (!ahead_.empty() && !ahead_off_) || fills_due() ||
                        bd_pending_ || cover_pending_ || ground_pending_ || lay_pending_ || fold_pending_ ||
                        decode_any() || !boots_.empty() ||
                        !gets_.empty() || !bt_gets_.empty() || fill_owed_ || !wide_.empty() ||
                        (writable_ && !renders_.empty()) ||
                        (preload_ok_ && !preloads_.empty() && mono_ns() >= pre_next_));
            };
            auto ready = [this, &decodes, &pushes] {
                return quit_ || (held_ && ack_.load() != gen_.load()) || (held_ && stage_due()) ||
                       (held_ && area_pick() != AreaTask::None) ||
                       (boot_file() && !decode_hold_.load()) ||
                       ((decodes() || !thumb_writes_.empty() || !reads_.empty() || pushes() || bd_keep_ ||
                         reindex_ || prune_due_ || stat_due_ || !lrcs_.empty() || !upds_.empty() || !puts_.empty() ||
                         upd_sweep_ || copy_.on || ix_work() || plays_new_ || finds_due_ || recheck_due_ ||
                         (artists_ && store_.walking()) || (writable_ && (sweep_due_ || thumb_sweep_)) ||
                         area_sweep_due()) &&
                        !held_);
            };
            auto paced = [this] {
                return preload_ok_ && !preloads_.empty() && !held_ && !decode_hold_.load();
            };
            auto up = [&ready, &paced] { return ready() || paced(); };
            bool idle = false;
            waiting_ = !ready();
            if (waiting_ && idle_ask_.exchange(false))
                wake();
            if (paced() && !ready()) {
                cv_.wait_for(l, std::chrono::nanoseconds(pre_next_ - mono_ns()), ready);
            } else if (due && !held_) {
                int64_t t = mono_ns();
                rest_at = rest_at ? rest_at : t + kRestNs;
                int64_t end = parked_any() && !decode_hold_.load() ? std::min(rest_at, parked_at_) : rest_at;
                bool woke = cv_.wait_for(l, std::chrono::nanoseconds(std::max<int64_t>(end - t, 0)), up);
                idle = !woke && mono_ns() >= rest_at;
            } else if (hits_.n || misses_.n || fails_.n) {
                if (!cv_.wait_for(l, std::chrono::seconds(1), up))
                    continue;
            } else if (parked_any() && !decode_hold_.load()) {
                if (!cv_.wait_for(l, std::chrono::nanoseconds(std::max<int64_t>(parked_at_ - mono_ns(), 0)), up))
                    continue;
            } else if ((held_ ? area_tabs_at_ : tabs_at_) >= 0) {
                int64_t end = (held_ ? area_tabs_at_ : tabs_at_) + kFetchFlushNs;
                if (!cv_.wait_for(l, std::chrono::nanoseconds(end - tabs_now), up))
                    continue;
            } else {
                cv_.wait(l, up);
            }
            if (paced() && !ready())
                continue;
            waiting_ = false;
            if (quit_)
                break;
            if (enter_hold_ && !(held_ && ack_.load() != gen_.load()))
                continue;
            if (held_ && ack_.load() != gen_.load()) {
                uint32_t g = gen_.load();
                bool release = !gone_;
                bool posted = settle();
                busy_ = true;
                l.unlock();
                if (posted)
                    wake();
                if (copy_.on && !stage_copy())
                    copy_end(true, 0);
                if (release)
                    flush_same();
                bool cut = false;
                if (artists_) {
                    if (release) {
                        store_.flush_origins();
                        store_.flush_index();
                    }
                    cut = store_.walking();
                    if (cut)
                        walk_line(false, store_.walk_at(), store_.walk_dirs());
                    store_.walk_stop();
                    store_.close();
                    area_drop();
                }
                fetch_close(release);
                if (!release) {
                    if (artists_)
                        store_.take_changes(batch_);
                    batch_ = ArtChanges{};
                    batch_at_ = 0;
                    batch_left_ = std::make_shared<ArtFlushLeft>();
                    post_covers();
                }
                l.lock();
                if (cut)
                    rerun_ = true;
                walk_rush_ = false;
                active_push_ = 0;
                thumb_bucket_ = -1;
                pushing_ = false;
                ack_ = g;
                continue;
            }
            if (idle && !held_) {
                rest_at = 0;
                busy_ = true;
                l.unlock();
                flush_same();
                if (artists_) {
                    if (store_.origins_due())
                        store_.flush_origins();
                    if (store_.index_failed())
                        store_.flush_sum();
                    else
                        store_.flush_index();
                }
                if (stale)
                    tabs().flush(today_);
                tabs().squeeze(today_);
                note_fill();
                batch_turn(true);
                continue;
            }
            auto blocked = [this] {
                if (pushes_.empty())
                    return false;
                PushJob::Kind k = pushes_.front().kind;
                return !(k == PushJob::List || k == PushJob::Tag);
            };
            if (walking && (prune_due_ || blocked()))
                walk_rush_ = true;
            bool dec = !decode_hold_.load();
            bool others = (dec && (!jobs_.empty() || first_on_ || !gets_.empty() || !bt_gets_.empty() || bd_pending_ ||
                                   cover_pending_ || ground_pending_ || lay_pending_ || fold_pending_ ||
                                   decode_any() || parked_due())) ||
                          !thumb_writes_.empty() || !reads_.empty() || !lrcs_.empty() || !upds_.empty() || !puts_.empty() ||
                          bd_keep_ || copy_.on ||
                          (pushes() && !blocked());
            bool tiles = dec && std::any_of(jobs_.begin(), jobs_.end(), [](const Job& x) { return x.pane; });
            int64_t now = mono_ns();
            auto aged = [&](int64_t at) { return !tiles || now - at >= kLateNs; };
            while (!bt_gets_.empty() && now - bt_gets_.front().at >= kBtArtWaitMs * 1000000) {
                get_busy(bt_gets_.front());
                bt_gets_.pop_front();
                wake();
            }
            auto refill = [this] {
                if (pre_fill_ && !pre_missed_.empty() && fills_.size() < kFillMax) {
                    fills_.push_back(std::move(pre_missed_.front()));
                    pre_missed_.pop_front();
                }
            };
            if (fill_owed_ && bt_gets_.empty()) {
                fill_owed_ = false;
                refill();
            }
            bool rush = pushes() && blocked() && aged(pushes_.front().at);
            int urgent = dec && !held_ ? decode_pick(true) : -1, normal = dec && !held_ ? decode_pick(false) : -1;
            auto take_decode_ask = [&](int k) {
                da = decode_take(k);
                task = 19;
            };
            bool bd_up = dec && bd_pending_ && !tiles && !(bd_yield_ && (!jobs_.empty() || !reads_.empty()));
            const bool photo_up = turned() && !bd_want_ahead_ &&
                                  (bd_up || (dec && bd_pending_ && !tiles && jobs_.empty()));
            bool soft = first_on_ && soft_id_ && first_.src.id == soft_id_ && !bd_yield_ &&
                        ((bd_up && !bd_want_ahead_) || (dec && cover_pending_ && !tiles && reads_.empty()));
            auto take_backdrop_ask = [&] {
                bk = bd_want_;
                bc = bd_want_crc_;
                ba = bd_want_ahead_;
                bd_pending_ = bd_yield_ = false;
                photo_due_ = false;
                task = 3;
            };
            if (urgent >= 0) {
                take_decode_ask(urgent);
            } else if (dec && !boots_.empty() && (!held_ || boot_file())) {
                bj = std::move(boots_.front());
                boots_.pop_front();
                task = 11;
            } else if (held_) {
                if (!stage_step(l))
                    area_step(l);
                continue;
            } else if (reindex_) {
                reindex_ = false;
                clear = clear_;
                clear_ = false;
                unsettled_ = false;
                store_old_ = false;
                task = 1;
            } else if (walking && (!tiles || rush) && (walk_rush_ || !others || work_ns_ >= kWalkEveryNs)) {
                task = 10;
            } else if (prune_due_ && !walking && !tiles) {
                pk = std::move(prune_);
                prune_ = ArtistKeys{};
                prune_due_ = false;
                task = 9;
            } else if ((ix_work() || plays_new_) && !held_ && !tiles && (!others || work_ns_ >= kWalkEveryNs)) {
                task = 21;
            } else if (finds_due_ && !held_) {
                finds_due_ = false;
                task = 22;
            } else if (stat_due_ || upd_sweep_) {
                sweep = upd_sweep_;
                stat_due_ = upd_sweep_ = false;
                task = 4;
            } else if (recheck_due_) {
                recheck_due_ = false;
                task = 23;
            } else if (!upds_.empty()) {
                uj = std::move(upds_.front());
                upds_.pop_front();
                backlog_ -= link_bytes(uj);
                task = 7;
            } else if (!puts_.empty()) {
                cp = std::move(puts_.front());
                puts_.pop_front();
                task = 17;
            } else if (!lrcs_.empty() && aged(lrcs_.front().at)) {
                lj = std::move(lrcs_.front());
                lrcs_.pop_front();
                task = 5;
            } else if (pushes() && aged(pushes_.front().at) && !(walking && blocked())) {
                pj = std::move(pushes_.front());
                pushes_.pop_front();
                if (pj.kind == PushJob::Data)
                    backlog_ -= pj.bytes.size();
                task = 2;
            } else if (dec && !gets_.empty() && aged(gets_.front().at)) {
                gj = std::move(gets_.front());
                gets_.pop_front();
                gets_started_.push_back(gj.id);
                task = 6;
            } else if (dec && first_on_ && !photo_up && !soft) {
                if (first_.src.id == soft_id_)
                    soft_id_ = 0;
                j = std::move(first_);
                first_on_ = photo_first_ = false;
                first = true;
                fly_id_ = j.src.id;
                fly_px_ = j.px;
                fly_list_ = false;
                work_mark(j);
            } else if (bd_up && !bd_want_ahead_) {
                take_backdrop_ask();
            } else if (dec && lay_pending_ && !tiles) {
                la = std::move(lay_ask_);
                lay_ask_ = LayAsk{};
                lay_pending_ = false;
                lay_fly_ = la.dst.get();
                lay_cut_ = false;
                task = 15;
            } else if (dec && cover_pending_ && !tiles && reads_.empty()) {
                ca = std::move(cover_ask_);
                cover_ask_ = CoverAsk{};
                cover_pending_ = false;
                task = 13;
            } else if (dec && ground_pending_ && !tiles && reads_.empty()) {
                ga = std::move(ground_ask_);
                ground_ask_ = GroundAsk{};
                ground_pending_ = false;
                task = 14;
            } else if (dec && fold_pending_ && !tiles && reads_.empty()) {
                fa = std::move(fold_ask_);
                fold_ask_ = FoldAsk{};
                fold_pending_ = false;
                task = 16;
            } else if (normal >= 0 && !tiles && reads_.empty()) {
                take_decode_ask(normal);
            } else if (bd_keep_ && !tiles) {
                bk = bd_keep_;
                bd_keep_ = 0;
                task = 8;
            } else if (bd_up && reads_.empty()) {
                take_backdrop_ask();
            } else if (!thumb_writes_.empty() &&
                       (!(bd_pending_ || cover_pending_ || ground_pending_ || lay_pending_ || fold_pending_ ||
                          decode_any()) ||
                        !dec)) {
                tw = std::move(thumb_writes_.front());
                thumb_writes_.pop_front();
                task = 12;
            }
            busy_ = true;
            if (!task && !first) {
                if (!reads_.empty() && aged(reads_.front().at)) {
                    rd = std::move(reads_.front());
                    reads_.pop_front();
                    read = true;
                } else if (dec && !jobs_.empty()) {
                    j = std::move(jobs_.back());
                    jobs_.pop_back();
                    fly_id_ = j.src.id;
                    fly_px_ = j.px;
                    fly_list_ = j.list;
                    work_mark(j);
                } else if (dec && parked_due()) {
                    Parked p = parked_take();
                    j = std::move(p.job);
                    fill = p.fill;
                    first = p.first;
                    waited = p.need;
                    if (fill) {
                        fill_pos_ = j.pos;
                    } else {
                        fly_id_ = j.src.id;
                        fly_px_ = j.px;
                        fly_list_ = j.list;
                        work_mark(j);
                    }
                } else if (copy_.on) {
                    low = 4;
                } else if (dec && !ahead_.empty() && !ahead_off_) {
                    j = std::move(ahead_.front());
                    ahead_.pop_front();
                    ahead = true;
                    run_id_ = j.src.id;
                    run_px_ = j.px;
                    run_dark_ = j.dark;
                    run_promoted_ = run_first_ = run_posted_ = false;
                    ahead_stop_ = false;
                    ahead_run_ = true;
                } else if (dec && fills_due()) {
                    j = std::move(fills_.front());
                    fills_.pop_front();
                    fill = true;
                    fill_pos_ = j.pos;
                    if (bt_gets_.empty())
                        refill();
                    else
                        fill_owed_ = true;
                } else if (dec && !bt_gets_.empty() && !visible_queued_locked() && (ahead_.empty() || ahead_off_) &&
                           !fills_due()) {
                    gj = std::move(bt_gets_.front());
                    bt_gets_.pop_front();
                    task = 18;
                } else if (dec && !wide_.empty()) {
                    wg = wide_take(false);
                    task = 24;
                } else if (dec && writable_ && !renders_.empty()) {
                    rk = renders_.front();
                    rf = made_for_;
                    renders_.pop_front();
                    low = 1;
                } else if (writable_ && sweep_due_) {
                    low = 3;
                } else if (area_sweep_due()) {
                    low = 5;
                } else if (writable_ && thumb_sweep_) {
                    low = 2;
                } else if (dec && preload_ok_ && !preloads_.empty() && now >= pre_next_) {
                    j = std::move(preloads_.front());
                    preloads_.pop_front();
                    fly_id_ = j.src.id;
                    fly_px_ = j.px;
                    fly_pre_ = pre = true;
                    emptied = preloads_.empty();
                } else {
                    continue;
                }
            }
        }
        if (task != 10)
            mark = mono_ns();
        int64_t rest = std::exchange(rest_at, 0);
        if (task == 1) {
            work_ns_ = 0;
            walk_t0_ = mono_ns();
            raw_ms_ = sync_ms_ = 0;
            pass_due_ = false;
            pass_why_.clear();
            area_load();
            if (clear) {
                if (st_[1].cover.ready())
                    post_covers();
                bool had = !store_.entries().empty();
                store_.clear();
                bool loaded = store_.load_index();
                if (loaded || had || area_art_)
                    publish_keys();
                std::string sum;
                {
                    std::lock_guard<std::mutex> l(mu_);
                    sum = sum_path_;
                }
                store_.set_sum(sum);
                if (pass_) {
                    if (!loaded)
                        pass_why_ = "no index";
                    else if (sum.empty())
                        pass_why_ = "no card id";
                    else if (!writer_.empty() && access(writer_.c_str(), F_OK) == 0)
                        pass_why_ = "writer";
#if FD_DEVCTL
                    else if (!dev_.empty() && access((dev_ + "/artwalk").c_str(), F_OK) == 0)
                        pass_why_ = "dev/artwalk";
#endif
                    else
                        pass_due_ = true;
                }
            } else if (area_art_) {
                publish_keys();
            }
            if (!store_.start_walk(&holding_)) {
                pass_due_ = false;
                walk_line(false, 0, store_.walk_dirs());
                store_.walk_stop();
                std::lock_guard<std::mutex> l(mu_);
                if (!held_ && !quit_)
                    reindex_ = true;
                else
                    rerun_ = true;
            }
        } else if (task == 10) {
            work_ns_ = 0;
            bool done = false;
            if (pass_due_) {
                pass_due_ = false;
                done = pass_a();
                if (!done && !holding_.load())
                    continue;
            }
            if (!done) {
                if (store_.walk_step(&holding_, &opts_))
                    continue;
                size_t walked = store_.walk_at(), dirs = store_.walk_dirs();
                Rebuild r = store_.walk_end(&holding_);
                bool sum = false, failed = false;
                if (r == Rebuild::Complete && store_.passed()) {
                    failed = !store_.flush_index(false);
                    TreePass b;
                    if (!pass_(root_, &holding_, b) && b.why.empty())
                        b.why = "failed";
                    if (b.failed)
                        fprintf(stderr, "funeos: art raw pass failed: %s\n", b.why.c_str());
                    raw_ms_ += b.ms;
                    sync_ms_ += b.sync_ms;
                    sum = !holding_.load() && store_.pass_sum(b);
                }
                if (r == Rebuild::Failed)
                    fprintf(stderr, "funeos: art walk failed: %s\n", store_.error().c_str());
                else if (r != Rebuild::Incomplete)
                    walk_line(r == Rebuild::Complete, walked, dirs, sum, failed);
                {
                    std::lock_guard<std::mutex> l(mu_);
                    walk_rush_ = false;
                }
                if (r == Rebuild::Complete) {
                    if (store_.walk_moved())
                        art_rev_++;
                    publish_keys();
                    photo_finds();
                    if (opts_.on_walk)
                        opts_.on_walk();
                } else {
                    std::lock_guard<std::mutex> l(mu_);
                    if (r == Rebuild::Cut && !held_ && !quit_)
                        reindex_ = true;
                    else if (r != Rebuild::Failed)
                        rerun_ = true;
                    if (r == Rebuild::Incomplete && !incomplete_logged_) {
                        incomplete_logged_ = true;
                        fprintf(stderr, "funeos: art index incomplete: %s\n", store_.error().c_str());
                    }
                }
            }
        } else if (task == 2) {
            push_job(pj);
            link_done_++;
        } else if (task == 3) {
            decode_backdrop_job(bk, bc, ba);
        } else if (task == 13) {
            cover_job(ca);
        } else if (task == 14) {
            ground_job(ga);
        } else if (task == 16) {
            fold_job(fa);
        } else if (task == 19) {
            decode_job(da);
        } else if (task == 15) {
            lay_job(la);
        } else if (task == 8) {
            publish_entry(bk);
        } else if (task == 9) {
            prune_job(std::move(pk));
        } else if (task == 4) {
            if (sweep) {
                upd_sweep();
                upd_recover();
            }
            if (sweep || sent_due_)
                sent_clean();
            stat_card();
        } else if (task == 7) {
            upd_job(uj);
            fly_set();
            link_done_++;
        } else if (task == 5) {
            lrc_job(lj);
        } else if (task == 21) {
            work_ns_ = 0;
            ix_step();
            tag_idle();
        } else if (task == 22) {
            photo_finds();
            if (named_ok_ && !naming_)
                lrc_finds();
        } else if (task == 23) {
            if (artists_)
                publish_blocks();
        } else if (task == 6) {
            wake();
            get_job(gj);
        } else if (task == 18) {
            get_job(gj);
        } else if (task == 24) {
            wide_job(wg);
        } else if (task == 17) {
            put_job(cp);
        } else if (task == 11) {
            boot_job(bj);
        } else if (task == 12) {
            run_write(tw);
        }
        if (task && log_ && log_->opened() != finds_at_)
            photo_finds();
        if (task && finds_late() && named_ok_ && !naming_)
            lrc_finds();
        if (task) {
            settled_wake();
            continue;
        }
        if (low == 1) {
            Draw r = draw_backdrop(rk, false, nullptr);
            {
                std::lock_guard<std::mutex> l(mu_);
                if (r == Draw::Cut) {
                    if (cut_why_ != CutWhy::Key && (rk != rf || rk == made_for_))
                        renders_.push_back(rk);
                } else {
                    renders_done_++;
                    if (rendered_ && rk == bd_want_)
                        bd_pending_ = true;
                }
            }
            wake();
            continue;
        }
        if (low == 3) {
            bool more = store_.sweep_step();
            std::lock_guard<std::mutex> l(mu_);
            sweep_due_ = more;
            continue;
        }
        if (low == 2) {
            bool more = thumb_sweep_step();
            std::lock_guard<std::mutex> l(mu_);
            thumb_sweep_ = more;
            continue;
        }
        if (low == 5) {
            area_sweep_step();
            continue;
        }
        if (low == 4) {
            copy_step();
            continue;
        }
        if (pre) {
            if (emptied)
                wake();
            bool hit = try_hit(j.src, j, 0);
            std::lock_guard<std::mutex> l(mu_);
            bool direct = pre_fill_ && writable_ && (!board::kArtAskedFirst || screen_) && fills_.size() < kFillMax;
            std::deque<Job>& q = direct ? fills_ : pre_missed_;
            Job* was = nullptr;
            for (std::deque<Job>* d : {&fills_, &pre_missed_})
                for (Job& f : *d)
                    if (f.src.id == j.src.id)
                        was = &f;
            if (!hit && held_) {
                pre_back_ = std::min(pre_back_, j.pos);
            } else if (!hit && was) {
                was->pos = std::min(was->pos, j.pos);
            } else if (!hit && j.src.thumbs && q.size() < kFillMax) {
                q.push_back({j.src, j.px, j.alt});
                q.back().pos = j.pos;
            }
            pre_next_ = mono_ns() + pre_gap_ns_;
            continue;
        }
        if (waited && waited > gate_left(first)) {
            rest_at = rest;
            park(std::move(j), fill, first, waited);
            continue;
        }
        if (!read) {
            if (opts_.on_job)
                opts_.on_job();
            work(j, fill, first, ahead);
            if (ahead) {
                std::lock_guard<std::mutex> l(mu_);
                ahead_run_ = false;
                run_promoted_ = run_first_ = run_posted_ = false;
            } else if (!fill) {
                settled_wake(true);
            }
            continue;
        }
        if (rd.lrc && rd.snap)
            tag_idle(rd.snap.get(), rd.track);
        read_job(rd);
        settled_wake();
    }
    if (hits_.n || misses_.n || fails_.n)
        log_timing(mono_ns(), true);
    bool held;
    {
        std::lock_guard<std::mutex> l(mu_);
        held = held_;
    }
    if (!held)
        flush_same();
    if (artists_ && !held) {
        store_.flush_origins();
        store_.flush_index();
    }
    store_.close();
    fetch_close(!held);
    area_close();
}

}
