#include "art.h"

#include <algorithm>
#include <cerrno>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <iterator>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern "C" {
#include "jpeglib.h"
#include "jerror.h"
}
#include "spng.h"

#include "../core/log.h"
#include "persist.h"
#include "util.h"

namespace fd {

namespace {

constexpr char kThumbMagic[8] = {'F', 'D', 'T', 'H', 'U', 'M', 'B', '1'};
constexpr size_t kThumbHead = 40;
constexpr size_t kSrcBuf = 16 * 1024;
constexpr uint32_t kTileBg = tok::color_tile;
#ifdef FD_BOARD_V1
static_assert(kThumbSizes[0] == 116 && kThumbSizes[4] == 53, "thumbnail sizes");
#else
static_assert(kThumbSizes[0] == 174 && kThumbSizes[4] == 80, "thumbnail sizes");
#endif

int64_t mono_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

int64_t timing_ns() { return log_info_on() ? mono_ns() : 0; }

double ms(int64_t ns) { return ns / 1e6; }

struct Stream {
    int fd;
    uint64_t off, len, pos;
    const uint8_t* mem = nullptr;
    int64_t read_ns = 0;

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
            int64_t t0 = timing_ns();
            ssize_t r = pread(fd, dst, n, (off_t)(off + pos));
            if (t0)
                read_ns += mono_ns() - t0;
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0)
                return 0;
            pos += (uint64_t)r;
            return (size_t)r;
        }
    }
};

struct Accum {
    int S = 0, m = 0, x0 = 0, y0 = 0;
    uint32_t* sum = nullptr;
    uint16_t* cx = nullptr;
    uint16_t* cy = nullptr;
    uint32_t* small = nullptr;

    bool init(Arena& a, int w, int h, int target)
    {
        S = target;
        m = std::min(w, h);
        x0 = (w - m) / 2;
        y0 = (h - m) / 2;
        if (m < S) {
            small = (uint32_t*)a.alloc((size_t)m * m * 4);
            return small != nullptr;
        }
        sum = (uint32_t*)a.alloc((size_t)S * S * 3 * 4);
        cx = (uint16_t*)a.alloc((size_t)S * 2);
        cy = (uint16_t*)a.alloc((size_t)S * 2);
        if (!sum || !cx || !cy)
            return false;
        memset(sum, 0, (size_t)S * S * 12);
        memset(cx, 0, (size_t)S * 2);
        memset(cy, 0, (size_t)S * 2);
        for (int x = 0; x < m; x++)
            cx[(int64_t)x * S / m]++;
        return true;
    }

    void row(int y, const uint32_t* px)
    {
        if (y < y0 || y >= y0 + m)
            return;
        if (small) {
            memcpy(small + (size_t)(y - y0) * m, px + x0, (size_t)m * 4);
            return;
        }
        int by = (int)((int64_t)(y - y0) * S / m);
        cy[by]++;
        uint32_t* s = sum + (size_t)by * S * 3;
        for (int x = 0; x < m; x++) {
            uint32_t v = px[x0 + x];
            uint32_t* d = s + (size_t)((int64_t)x * S / m) * 3;
            d[0] += v >> 16 & 0xFF;
            d[1] += v >> 8 & 0xFF;
            d[2] += v & 0xFF;
        }
    }

    uint32_t* finish(Arena& a) const
    {
        if (small) {
            uint32_t* out = (uint32_t*)a.alloc((size_t)S * S * 4);
            if (!out)
                return nullptr;
            for (int y = 0; y < S; y++)
                for (int x = 0; x < S; x++)
                    out[(size_t)y * S + x] = small[(size_t)(y * m / S) * m + x * m / S] & 0xFFFFFF;
            return out;
        }
        uint32_t* out = sum;
        for (int y = 0; y < S; y++)
            for (int x = 0; x < S; x++) {
                size_t i = (size_t)y * S + x;
                uint32_t n = (uint32_t)cx[x] * cy[y];
                uint32_t r = sum[i * 3], g = sum[i * 3 + 1], b = sum[i * 3 + 2];
                out[i] = n ? ((r + n / 2) / n) << 16 | ((g + n / 2) / n) << 8 | ((b + n / 2) / n) : 0;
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

bool build_sizes(Arena& arena, const Accum& acc, Thumbs& out)
{
    int64_t t0 = timing_ns();
    const uint32_t* big = acc.finish(arena);
    int most = 0;
    for (int i = 0; i < kThumbCount; i++)
        if (kThumbSizes[i] != acc.S && (out.want >> i & 1))
            most = std::max(most, kThumbSizes[i]);
    uint32_t* sacc = (uint32_t*)arena.alloc((size_t)most * most * 12);
    uint32_t* sout = (uint32_t*)arena.alloc((size_t)most * most * 4);
    uint16_t* cx = (uint16_t*)arena.alloc((size_t)most * 2);
    uint16_t* cy = (uint16_t*)arena.alloc((size_t)most * 2);
    if (!big || !sacc || !sout || !cx || !cy)
        return false;
    for (int i = 0; i < kThumbCount; i++) {
        if (!(out.want >> i & 1))
            continue;
        out.px[i] = kThumbSizes[i];
        if (kThumbSizes[i] == acc.S) {
            rotate(big, acc.S, out.mem[i]);
        } else {
            downscale(big, acc.S, kThumbSizes[i], sacc, cx, cy, sout);
            rotate(sout, kThumbSizes[i], out.mem[i]);
        }
    }
    out.scale_ns = t0 ? mono_ns() - t0 : 0;
    return true;
}

struct JErr {
    jpeg_error_mgr pub;
    jmp_buf jump;
    bool truncated = false;
    char msg[JMSG_LENGTH_MAX];
};

void j_exit(j_common_ptr c)
{
    JErr* e = (JErr*)c->err;
    (*c->err->format_message)(c, e->msg);
    longjmp(e->jump, 1);
}

void j_emit(j_common_ptr c, int level)
{
    JErr* e = (JErr*)c->err;
    if (level < 0 && c->err->msg_code == JWRN_JPEG_EOF)
        e->truncated = true;
}

void j_output(j_common_ptr) {}

struct JSrc {
    jpeg_source_mgr pub;
    Stream* s;
    JOCTET* buf;
};

void j_init(j_decompress_ptr) {}

boolean j_fill(j_decompress_ptr c)
{
    JSrc* src = (JSrc*)c->src;
    size_t n = src->s->read(src->buf, kSrcBuf);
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

uint64_t coef_bytes(const jpeg_decompress_struct& c)
{
    uint64_t total = 0;
    for (int i = 0; i < c.num_components; i++) {
        const jpeg_component_info& k = c.comp_info[i];
        uint64_t w = (k.width_in_blocks + k.h_samp_factor - 1) / k.h_samp_factor * k.h_samp_factor;
        uint64_t h = (k.height_in_blocks + k.v_samp_factor - 1) / k.v_samp_factor * k.v_samp_factor;
        total += w * h * 128;
    }
    return total;
}

ArtStatus jpeg(Stream& s, Arena& arena, Thumbs& out, std::string* why)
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
        return ArtStatus::Failed;
    }
    jpeg_create_decompress(&c);
    created = true;
    JSrc* src = (JSrc*)(*c.mem->alloc_small)((j_common_ptr)&c, JPOOL_PERMANENT, sizeof(JSrc));
    src->buf = (JOCTET*)(*c.mem->alloc_small)((j_common_ptr)&c, JPOOL_PERMANENT, kSrcBuf);
    src->s = &s;
    src->pub.init_source = j_init;
    src->pub.fill_input_buffer = j_fill;
    src->pub.skip_input_data = j_skip;
    src->pub.resync_to_restart = jpeg_resync_to_restart;
    src->pub.term_source = j_term;
    src->pub.bytes_in_buffer = 0;
    src->pub.next_input_byte = nullptr;
    c.src = &src->pub;
    jpeg_read_header(&c, TRUE);
    if (c.jpeg_color_space != JCS_GRAYSCALE && c.jpeg_color_space != JCS_YCbCr && c.jpeg_color_space != JCS_RGB) {
        if (why)
            *why = "unsupported color space";
        jpeg_destroy_decompress(&c);
        return ArtStatus::Capped;
    }
    if (jpeg_has_multiple_scans(&c) && coef_bytes(c) > kArtCoefCap) {
        if (why)
            *why = "progressive coefficients " + std::to_string(coef_bytes(c)) + " B over the cap";
        jpeg_destroy_decompress(&c);
        return ArtStatus::Capped;
    }
    int target = kThumbSizes[0];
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
    jpeg_start_decompress(&c);
    int w = (int)c.output_width, h = (int)c.output_height;
    Accum acc;
    uint32_t* row = (uint32_t*)arena.alloc((size_t)w * 4);
    if (!row || !acc.init(arena, w, h, target))
        ERREXIT(&c, JERR_OUT_OF_MEMORY);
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
    if (!build_sizes(arena, acc, out)) {
        if (why)
            *why = "arena spent while scaling";
        return ArtStatus::Failed;
    }
    return ArtStatus::Ok;
}

thread_local Arena* t_png_arena = nullptr;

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
        return fail(ArtStatus::Failed, "spng context");
    spng_set_image_limits(ctx, kArtMaxWidth, 1u << 16);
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
    Accum acc;
    if (ih.interlace_method) {
        if ((uint64_t)w * h * 4 > kArtCoefCap)
            return fail(ArtStatus::Capped, "interlaced image over the cap");
        size_t n = (size_t)w * h * 4;
        uint8_t* img = (uint8_t*)arena.alloc(n);
        uint32_t* row = (uint32_t*)arena.alloc(row_bytes);
        if (!img || !row || !acc.init(arena, w, h, kThumbSizes[0]))
            return fail(ArtStatus::Failed, "arena");
        r = spng_decode_image(ctx, img, n, SPNG_FMT_RGBA8, SPNG_DECODE_TRNS);
        if (r)
            return fail(ArtStatus::Failed, spng_strerror(r));
        for (int y = 0; y < h; y++) {
            const uint8_t* p = img + (size_t)y * row_bytes;
            for (int x = 0; x < w; x++)
                row[x] = over_tile(p + x * 4);
            acc.row(y, row);
        }
    } else {
        uint8_t* raw = (uint8_t*)arena.alloc(row_bytes);
        uint32_t* row = (uint32_t*)arena.alloc(row_bytes);
        if (!raw || !row || !acc.init(arena, w, h, kThumbSizes[0]))
            return fail(ArtStatus::Failed, "arena");
        r = spng_decode_image(ctx, nullptr, 0, SPNG_FMT_RGBA8, SPNG_DECODE_PROGRESSIVE | SPNG_DECODE_TRNS);
        if (r)
            return fail(ArtStatus::Failed, spng_strerror(r));
        for (int y = 0;; y++) {
            r = spng_decode_row(ctx, raw, row_bytes);
            if (r && r != SPNG_EOI)
                return fail(ArtStatus::Failed, spng_strerror(r));
            for (int x = 0; x < w; x++)
                row[x] = over_tile(raw + x * 4);
            acc.row(y, row);
            if (r == SPNG_EOI)
                break;
        }
    }
    spng_ctx_free(ctx);
    ctx = nullptr;
    t_png_arena = nullptr;
    if (!build_sizes(arena, acc, out)) {
        if (why)
            *why = "arena spent while scaling";
        return ArtStatus::Failed;
    }
    return ArtStatus::Ok;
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
    if (k == ArtKind::Jpeg)
        st = jpeg(s, arena, out, why);
    else if (k == ArtKind::Png)
        st = png(s, arena, out, why);
    else if (why)
        *why = "unknown image type";
    Arena::unbind();
    out.read_ns = s.read_ns;
    out.anon_kb = anon_kb();
    out.arena_peak = arena.peak();
    arena.reset();
    return st;
}

}

ArtStatus decode_art(int fd, uint64_t off, uint64_t len, ArtKind kind, Arena& arena, Thumbs& out, std::string* why)
{
    if (kind == ArtKind::Ogg) {
        struct stat st;
        std::vector<uint8_t> img;
        int64_t t0 = timing_ns();
        if (fstat(fd, &st) != 0 || !ogg_picture(fd, (uint64_t)st.st_size, img)) {
            if (why)
                *why = "no ogg picture";
            return ArtStatus::Failed;
        }
        int64_t read = t0 ? mono_ns() - t0 : 0;
        ArtStatus r = decode_art_mem(img.data(), img.size(), arena, out, why);
        out.read_ns = read;
        return r;
    }
    Stream s{fd, off, len, 0};
    return decode(s, kind, arena, out, why);
}

ArtStatus decode_art_mem(const uint8_t* p, size_t n, Arena& arena, Thumbs& out, std::string* why)
{
    Stream s{-1, 0, n, 0, p};
    return decode(s, ArtKind::None, arena, out, why);
}

uint64_t art_id(const std::string& path, uint32_t off) { return hash64(path + "|" + std::to_string(off)); }

std::string thumb_path(const std::string& root, int px, uint64_t id)
{
    char name[64];
    snprintf(name, sizeof name, "/%d/%02x/%016llx.raw", px, (unsigned)(id & 0xFF), (unsigned long long)id);
    return root + name;
}

std::vector<uint8_t> thumb_encode(const ArtSource& s, int px, const std::vector<uint32_t>& mem)
{
    std::vector<uint8_t> b(kThumbHead + mem.size() * 4);
    memcpy(b.data(), kThumbMagic, 8);
    put32(b.data() + 8, (uint32_t)px);
    put32(b.data() + 12, (uint32_t)(mem.size() * 4));
    put64(b.data() + 16, s.mtime);
    put64(b.data() + 24, s.size);
    memcpy(b.data() + kThumbHead, mem.data(), mem.size() * 4);
    put32(b.data() + 32, crc32(b.data() + kThumbHead, mem.size() * 4));
    put32(b.data() + 36, (uint32_t)s.off);
    return b;
}

bool thumb_decode(const std::vector<uint8_t>& b, const ArtSource& s, int px, Image& out)
{
    if (b.size() < kThumbHead || memcmp(b.data(), kThumbMagic, 8) != 0)
        return false;
    uint32_t p, len, crc, off;
    int64_t mt, sz;
    memcpy(&p, b.data() + 8, 4);
    memcpy(&len, b.data() + 12, 4);
    memcpy(&mt, b.data() + 16, 8);
    memcpy(&sz, b.data() + 24, 8);
    memcpy(&crc, b.data() + 32, 4);
    memcpy(&off, b.data() + 36, 4);
    if ((int)p != px || len != (uint32_t)px * px * 4 || b.size() != kThumbHead + len || mt != s.mtime ||
        sz != s.size || off != s.off || crc32(b.data() + kThumbHead, len) != crc)
        return false;
    out.w = out.h = px;
    out.mem.resize((size_t)px * px);
    memcpy(out.mem.data(), b.data() + kThumbHead, len);
    return true;
}

ArtService::~ArtService() { stop(); }

bool ArtService::start(const std::string& cache_root, const std::string& data_dir, Persist* persist,
                       const std::atomic<bool>* hold)
{
    root_ = cache_root;
    data_ = data_dir;
    persist_ = persist;
    hold_ = hold;
    efd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd_ < 0 || !arena_.init(kArtArena))
        return false;
    th_ = std::thread([this] { run(); });
    pthread_setname_np(th_.native_handle(), "fd-art");
    return true;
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
    return true;
}

void ArtService::stop()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
    }
    cv_.notify_all();
    if (th_.joinable())
        th_.join();
    if (efd_ >= 0) {
        ::close(efd_);
        efd_ = -1;
    }
}

void ArtService::request(const ArtSource& s, int px)
{
    if (sync_) {
        work({s, px});
        return;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        for (const std::deque<Job>* q : {&jobs_, &deferred_})
            for (const Job& j : *q)
                if (j.src.id == s.id && j.px == px)
                    return;
        jobs_.push_back({s, px});
    }
    cv_.notify_one();
}

void ArtService::clear_requests()
{
    std::lock_guard<std::mutex> l(mu_);
    jobs_.clear();
    deferred_.clear();
}

void ArtService::hold(bool on)
{
    std::unique_lock<std::mutex> l(mu_);
    held_ = on;
    cv_.notify_all();
    if (on)
        cv_.wait(l, [this] { return !busy_; });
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
        reads_.push_back({path, false});
    }
    cv_.notify_one();
}

void ArtService::fetch_lyrics(const std::string& path)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        reads_.push_back({path, true});
    }
    cv_.notify_one();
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
    {
        std::lock_guard<std::mutex> l(mu_);
        done_.push_back(std::move(r));
    }
    uint64_t one = 1;
    ssize_t n = write(efd_, &one, sizeof one);
    (void)n;
}

bool ArtService::is_bad(const ArtSource& s) const
{
    for (const Bad& b : bad_)
        if (b.id == s.id && b.mtime == s.mtime && b.size == s.size)
            return true;
    return false;
}

void ArtService::mark_bad(const ArtSource& s)
{
    if (is_bad(s))
        return;
    bad_.erase(std::remove_if(bad_.begin(), bad_.end(), [&](const Bad& b) { return b.id == s.id; }), bad_.end());
    bad_.push_back({s.id, s.mtime, s.size});
    std::vector<uint8_t> b(bad_.size() * sizeof(Bad));
    memcpy(b.data(), bad_.data(), b.size());
    std::string path = data_ + "/art.bad";
    if (persist_)
        persist_->write(path, std::move(b));
    else
        write_atomic(path, b.data(), b.size());
}

bool ArtService::write_inflight(const ArtSource& s)
{
    Bad b{s.id, s.mtime, s.size};
    return write_atomic(data_ + "/art.inflight", &b, sizeof b);
}

void ArtService::clear_inflight()
{
    unlink((data_ + "/art.inflight").c_str());
    fsync_dir(data_);
}

void ArtService::recover()
{
    std::vector<uint8_t> b;
    if (read_file(data_ + "/art.bad", b, 1 << 20) && b.size() % sizeof(Bad) == 0) {
        bad_.resize(b.size() / sizeof(Bad));
        memcpy(bad_.data(), b.data(), b.size());
    }
    if (read_file(data_ + "/art.inflight", b, 1024) && b.size() == sizeof(Bad)) {
        Bad x;
        memcpy(&x, b.data(), sizeof x);
        fprintf(stderr, "funeos: art %016llx crashed a decode, negative cache\n", (unsigned long long)x.id);
        bad_.erase(std::remove_if(bad_.begin(), bad_.end(), [&](const Bad& o) { return o.id == x.id; }), bad_.end());
        bad_.push_back(x);
        std::vector<uint8_t> all(bad_.size() * sizeof(Bad));
        memcpy(all.data(), bad_.data(), all.size());
        write_atomic(data_ + "/art.bad", all.data(), all.size());
    }
    clear_inflight();
    remove_tmp(root_ + "/tmp");
}

bool ArtService::try_hit(const Job& j, int64_t t0)
{
    ArtResult res;
    res.id = j.src.id;
    res.px = j.px;
    std::vector<uint8_t> b;
    if (!read_file(thumb_path(root_, j.px, j.src.id), b, 1 << 20) || !thumb_decode(b, j.src, j.px, res.img))
        return false;
    if (t0)
        time_job(hits_, t0, {mono_ns() - t0});
    res.ok = true;
    post(std::move(res));
    return true;
}

void ArtService::work(const Job& j)
{
    bool timed = log_info_on();
    auto stamp = [timed] { return timed ? mono_ns() : 0; };
    int64_t t0 = stamp();
    if (try_hit(j, t0))
        return;
    ArtResult res;
    res.id = j.src.id;
    res.px = j.px;
    auto failed = [&] {
        if (timed)
            time_job(fails_, t0, {mono_ns() - t0});
        post(std::move(res));
    };
    if (is_bad(j.src)) {
        failed();
        return;
    }
    int fd = ::open(j.src.path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        failed();
        return;
    }
    int64_t t1 = stamp();
    write_inflight(j.src);
    Thumbs th;
    std::string why;
    uint64_t len = j.src.len ? j.src.len : (uint64_t)j.src.size;
    int64_t t2 = stamp();
    ArtStatus st = decode_art(fd, j.src.off, len, j.src.kind, arena_, th, &why);
    int64_t t3 = stamp();
    if (th.anon_kb > peak_anon_.load())
        peak_anon_ = th.anon_kb;
    posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
    ::close(fd);
    clear_inflight();
    int64_t t4 = stamp();
    decoded_++;
    if (st != ArtStatus::Ok) {
        fprintf(stderr, "funeos: art %s: %s\n", j.src.path.c_str(), why.c_str());
        mark_bad(j.src);
        failed();
        return;
    }
    bool cache = mkdirs(root_ + "/tmp");
    for (int i = 0; i < kThumbCount; i++) {
        if (cache) {
            std::string path = thumb_path(root_, th.px[i], j.src.id);
            if (mkdirs(dir_of(path))) {
                std::vector<uint8_t> enc = thumb_encode(j.src, th.px[i], th.mem[i]);
                std::string tmp = root_ + "/tmp/" + std::to_string(th.px[i]) + "-" + base_of(path) + ".tmp";
                if (persist_)
                    persist_->write(path, std::move(enc), tmp);
                else
                    write_atomic(path, enc.data(), enc.size(), tmp);
            }
        }
        if (th.px[i] == j.px) {
            res.ok = true;
            res.img.w = res.img.h = j.px;
            res.img.mem = th.mem[i];
        }
    }
    if (timed) {
        int64_t t5 = mono_ns();
        time_job(misses_, t0,
                 {t1 - t0, th.read_ns, t3 - t2 - th.read_ns - th.scale_ns, th.scale_ns, t2 - t1 + t4 - t3, t5 - t4,
                  t5 - t0});
    }
    post(std::move(res));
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
    static const char* const kMiss[] = {"lookup", "read", "decode", "scale", "inflight", "write", "total"};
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
    flush(misses_, "misses", kMiss, 7);
    flush(fails_, "failed", kHit, 1);
}

void ArtService::run()
{
    lower_priority(10, true);
    {
        std::unique_lock<std::mutex> l(mu_);
        cv_.wait(l, [this] { return quit_ || !held_; });
        if (quit_)
            return;
        busy_ = true;
    }
    recover();
    for (;;) {
        Job j;
        Read rd;
        bool read = false, scan = false;
        if (hits_.n || misses_.n || fails_.n)
            log_timing(mono_ns(), false);
        {
            std::unique_lock<std::mutex> l(mu_);
            busy_ = false;
            cv_.notify_all();
            auto ready = [this] {
                return quit_ || ((!jobs_.empty() || !reads_.empty() || !deferred_.empty()) && !held_);
            };
            if (hits_.n || misses_.n || fails_.n) {
                if (!cv_.wait_for(l, std::chrono::seconds(1), ready))
                    continue;
            } else
                cv_.wait(l, ready);
            if (quit_)
                break;
            scan = hold_ && hold_->load();
            if (!scan && !deferred_.empty()) {
                jobs_.insert(jobs_.begin(), std::make_move_iterator(deferred_.begin()),
                             std::make_move_iterator(deferred_.end()));
                deferred_.clear();
            }
            if (!reads_.empty()) {
                rd = std::move(reads_.front());
                reads_.pop_front();
                read = true;
            } else if (scan && jobs_.empty()) {
                cv_.wait_for(l, std::chrono::milliseconds(200));
                continue;
            } else {
                j = std::move(jobs_.back());
                jobs_.pop_back();
            }
            busy_ = true;
        }
        if (!read) {
            if (!scan)
                work(j);
            else if (!try_hit(j, log_info_on() ? mono_ns() : 0)) {
                std::lock_guard<std::mutex> l(mu_);
                deferred_.push_back(std::move(j));
            }
            continue;
        }
        FileRead fr;
        fr.path = std::move(rd.path);
        if (rd.lrc) {
            fr.status = read_file(fr.path, fr.bytes, kLrcCap) ? 1 : 0;
            fr.lines = lrc_parse(fr.bytes.data(), fr.bytes.size());
            fr.bytes.clear();
        } else {
            fr.status = read_or_tmp(fr.path, fr.bytes, 1u << 20);
        }
        {
            std::lock_guard<std::mutex> l(mu_);
            read_done_.push_back(std::move(fr));
        }
        uint64_t one = 1;
        ssize_t n = write(efd_, &one, sizeof one);
        (void)n;
    }
    if (hits_.n || misses_.n || fails_.n)
        log_timing(mono_ns(), true);
}

}
