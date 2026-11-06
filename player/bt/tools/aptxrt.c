#include <math.h>
#include <openaptx.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>

#include "codec-aptx.h"

enum { kRate = 44100 };

typedef struct {
    uint8_t *d;
    size_t n;
} Buf;

typedef struct {
    long first, frames, drops, maxerr;
} Res;

typedef struct {
    const char *name;
    int hd;
    size_t cw, mtu;
} Codec;

static int32_t *ref;
static size_t ref_frames;
static int failed, cases;
static uint64_t rng = 0x9e3779b97f4a7c15ull;

void log_message(int priority, const char *format, ...) {
    (void)priority;
    (void)format;
}

static uint32_t rnd(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}

static double *make_pcm(int kind, size_t frames, size_t silent) {
    double *p = calloc(frames * 2, sizeof(*p));
    for (size_t i = silent; i < frames; i++) {
        double v = kind ? 0.5 * sin(2 * M_PI * 1000 * (double)i / kRate)
                        : 0.3 * sin(2 * M_PI * 220 * (double)i / kRate) + 0.2 * ((double)rnd() / 65536.0 - 0.5);
        p[2 * i] = v;
        p[2 * i + 1] = v * 0.7;
    }
    return p;
}

static Buf encode(const Codec *c, const double *pcm, size_t frames) {
    Buf b = {malloc(frames / 4 * c->cw + c->cw), 0};
    HANDLE_APTX enc = c->hd ? aptxhdenc_init() : aptxenc_init();
    for (size_t f = 0; f + 4 <= frames; f += 4) {
        size_t len = c->cw;
        ssize_t r;
        if (c->hd) {
            int32_t in[8];
            for (int i = 0; i < 8; i++)
                in[i] = (int32_t)(pcm[2 * f + i] * 8388607);
            r = aptxhdenc_encode(enc, in, 8, b.d + b.n, &len);
        } else {
            int16_t in[8];
            for (int i = 0; i < 8; i++)
                in[i] = (int16_t)(pcm[2 * f + i] * 32767);
            r = aptxenc_encode(enc, in, 8, b.d + b.n, &len);
        }
        if (r != 8 || len != c->cw)
            exit(2);
        b.n += c->cw;
    }
    if (c->hd)
        aptxhdenc_destroy(enc);
    else
        aptxenc_destroy(enc);
    struct aptx_context *x = aptx_init(c->hd);
    size_t cap = b.n / c->cw * 24 + 48, w;
    uint8_t *r = malloc(cap);
    if (aptx_decode(x, b.d, b.n, r, cap, &w) != b.n)
        exit(3);
    aptx_finish(x);
    free(ref);
    ref_frames = w / 6;
    ref = malloc(ref_frames * 2 * sizeof(*ref));
    for (size_t i = 0; i < ref_frames * 2; i++) {
        int32_t v = (int32_t)((uint32_t)r[i * 3] | ((uint32_t)r[i * 3 + 1] << 8) | ((uint32_t)r[i * 3 + 2] << 16));
        v = v & 0x800000 ? v - 0x1000000 : v;
        ref[i] = c->hd ? v : (int16_t)(r[i * 3 + 1] | (r[i * 3 + 2] << 8));
    }
    free(r);
    return b;
}

static Buf cut(const Buf *b, size_t at, size_t len) {
    Buf c = {malloc(b->n), b->n - len};
    memcpy(c.d, b->d, at);
    memcpy(c.d + at, b->d + at + len, b->n - at - len);
    return c;
}

static Res run(const Codec *c, const Buf *b, size_t start, long compare_from) {
    Res r = {-1, 0, 0, 0};
    HANDLE_APTX h = c->hd ? aptxhddec_init() : aptxdec_init();
    size_t cap = (c->mtu / c->cw + 1) * 8;
    int32_t *pcm = malloc(cap * sizeof(*pcm));
    int16_t *pcm16 = malloc(cap * sizeof(*pcm16));
    int prev = 0;
    long pk = 0;
    for (size_t p = start; p < b->n; p += c->mtu, pk++) {
        size_t len = b->n - p < c->mtu ? b->n - p : c->mtu, fill = 0;
        const uint8_t *in = b->d + p;
        while (len >= c->cw) {
            size_t decoded = cap - fill;
            ssize_t l = c->hd ? aptxhddec_decode(h, in, len, pcm + fill, &decoded)
                              : aptxdec_decode(h, in, len, pcm16 + fill, &decoded);
            if (l <= 0)
                exit(4);
            if (!c->hd)
                for (size_t i = 0; i < decoded; i++)
                    pcm[fill + i] = pcm16[fill + i];
            long cw = (long)((size_t)(in - b->d) / c->cw);
            if (r.first >= 0 && decoded == 0 && prev)
                r.drops++;
            prev = decoded > 0;
            if (compare_from >= 0 && cw >= compare_from && decoded == 8)
                for (int i = 0; i < 8; i++) {
                    long f = cw * 4 - 90 + i / 2;
                    if (f >= 0 && (size_t)f < ref_frames) {
                        long e = labs((long)pcm[fill + i] - ref[2 * f + i % 2]);
                        if (e > r.maxerr)
                            r.maxerr = e;
                    }
                }
            if (decoded > 0 && r.first < 0)
                r.first = pk;
            fill += decoded;
            in += l;
            len -= (size_t)l;
        }
        r.frames += (long)fill / 2;
    }
    free(pcm);
    free(pcm16);
    if (c->hd)
        aptxhddec_destroy(h);
    else
        aptxdec_destroy(h);
    return r;
}

static void check(int ok, const char *fmt, ...) {
    cases++;
    if (ok)
        return;
    failed++;
    va_list ap;
    va_start(ap, fmt);
    printf("aptxrt: FAIL ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

static void suite(const Codec *c) {
    size_t frames = (size_t)kRate * 4, cw = c->cw, mtu = c->mtu;
    long late_pkts = (long)(kRate / 25 / (mtu / cw * 4));
    long tol = c->hd ? 32 : 1;
    double *quiet = make_pcm(1, frames, frames);
    double *tone = make_pcm(1, frames, 0);
    double *music = make_pcm(0, (size_t)kRate * 30, 0);
    double *late = make_pcm(1, frames, (size_t)kRate * 2);

    Buf b = encode(c, quiet, frames);
    for (size_t pk = 0; pk < 16; pk++) {
        Res r = run(c, &b, pk * mtu, -1);
        check(r.first == 0, "%s silence from packet %zu: first output packet %ld", c->name, pk, r.first);
    }
    for (size_t k = 1; k < cw; k++) {
        Res r = run(c, &b, k, -1);
        check(r.first >= 0 && r.first <= late_pkts, "%s silence at byte %zu: first output packet %ld", c->name, k,
              r.first);
    }
    free(b.d);

    b = encode(c, tone, frames);
    long all = (long)(b.n / cw * 4);
    for (size_t w = 0; w < 16; w++)
        for (size_t k = 0; k < cw; k++) {
            Res r = run(c, &b, cw * w + k, -1);
            check(r.first >= 0 && r.first <= late_pkts, "%s tone at codeword %zu byte %zu: first output packet %ld",
                  c->name, w, k, r.first);
            if (k == 0)
                check(r.drops == 0, "%s tone at codeword %zu: %ld drops after lock", c->name, w, r.drops);
        }
    for (size_t n = 1; n < cw; n++) {
        Buf d = cut(&b, 20000, n);
        Res r = run(c, &d, 0, -1);
        check(r.drops <= 1 && r.frames > all - 3 * (long)mtu, "%s tone with %zu bytes cut: frames %ld drops %ld",
              c->name, n, r.frames, r.drops);
        free(d.d);
    }
    for (size_t n = 1; n < 4; n++) {
        Buf d = cut(&b, 20 * mtu, n * mtu);
        Res r = run(c, &d, 0, -1);
        check(r.drops <= 1 && r.frames > all - (long)((n + 3) * mtu / cw * 4),
              "%s tone with %zu packets lost: frames %ld drops %ld", c->name, n, r.frames, r.drops);
        free(d.d);
    }
    free(b.d);

    b = encode(c, late, frames);
    for (size_t pk = 0; pk < 4; pk++) {
        Res r = run(c, &b, pk * mtu, -1);
        check(r.first == 0, "%s silence then tone from packet %zu: first output packet %ld", c->name, pk, r.first);
    }
    free(b.d);

    b = encode(c, music, (size_t)kRate * 30);
    for (size_t pk = 1000; pk < 1004; pk++) {
        long from = (long)(pk * mtu / cw) + kRate / 4 / 2;
        Res r = run(c, &b, pk * mtu, from);
        check(r.first == 0 && r.drops == 0 && r.maxerr <= tol,
              "%s music from packet %zu: first %ld drops %ld maxerr %ld", c->name, pk, r.first, r.drops, r.maxerr);
    }
    free(b.d);

    Buf z = {calloc(1, frames), frames};
    Res r = run(c, &z, 0, -1);
    check(r.frames == 0, "%s all zero bytes: %ld frames", c->name, r.frames);
    free(z.d);

    free(quiet);
    free(tone);
    free(music);
    free(late);
}

int main(void) {
    static const Codec codecs[] = {
        {"aptx 656", 0, 4, 656},
        {"aptx 1008", 0, 4, 1008},
        {"aptx-hd 648", 1, 6, 648},
        {"aptx-hd 660", 1, 6, 660},
        {"aptx-hd 666", 1, 6, 666},
        {"aptx-hd 1008", 1, 6, 1008},
    };
    clock_t t0 = clock();
    for (size_t i = 0; i < sizeof(codecs) / sizeof(*codecs); i++)
        suite(&codecs[i]);
    free(ref);
    if (failed) {
        printf("aptxrt: %d of %d cases failed\n", failed, cases);
        return 1;
    }
    printf("aptxrt: %d cases passed in %.1f s\n", cases, (double)(clock() - t0) / CLOCKS_PER_SEC);
    return 0;
}
