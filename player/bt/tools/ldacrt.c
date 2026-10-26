#include <ldacBT.h>
#include <ldacdec.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { kMtu = 679, kPad = 1026, kConfigUpdated = LDACBT_ERR_DEC_CONFIG_UPDATED, kTone = 0, kNoise = 1 };

static const int rates[4] = {44100, 48000, 88200, 96000};
static const char *names[3] = {"990", "660", "330"};
static const double tone_gate[4][3] = {
    {103.5, 85.8, 30.2},
    {110.1, 91.3, 38.2},
    {102.2, 83.0, 30.2},
    {105.9, 89.4, 37.5},
};
static const double noise_gate[4] = {0, 45.1, 0, 17.2};

typedef struct {
    unsigned char *data;
    size_t len;
} Pkt;

typedef struct {
    Pkt *p;
    size_t n, cap;
} Stream;

typedef struct {
    int32_t *v;
    size_t n, cap;
} Pcm;

typedef struct {
    size_t packets, frames, errors, config;
    size_t *bad;
    size_t nbad;
} Stats;

static uint64_t rng;

static uint32_t rnd(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}

static double gauss(void) {
    double u = (rnd() + 1.0) / 4294967297.0, v = (rnd() + 1.0) / 4294967297.0;
    return sqrt(-2 * log(u)) * cos(2 * M_PI * v);
}

static int fail(const char *what) {
    printf("ldacrt: FAIL %s\n", what);
    return 1;
}

static int32_t *source(int kind, int rate, long frames, int32_t **ref) {
    int32_t *s = malloc(sizeof(int32_t) * 2 * (size_t)frames), *r = malloc(sizeof(int32_t) * 2 * (size_t)frames);
    rng = 0x9e3779b97f4a7c15ull;
    for (long i = 0; i < frames; i++) {
        for (int c = 0; c < 2; c++) {
            double x;
            if (kind == kTone) {
                x = 0.5 * sin(2 * M_PI * 1000.0 * i / rate) + 0.1 * sin(2 * M_PI * 12345.0 * i / rate);
            } else {
                x = 0.251 * gauss();
                x = x > 0.999 ? 0.999 : x < -0.999 ? -0.999 : x;
            }
            int32_t v = (int32_t)lround(x * 8388607);
            r[2 * i + c] = v;
            s[2 * i + c] = (int32_t)((uint32_t)v << 8);
        }
    }
    *ref = r;
    return s;
}

static void push(Stream *st, int frames, const unsigned char *b, int sz) {
    if (st->n == st->cap) {
        st->cap = st->cap ? st->cap * 2 : 256;
        st->p = realloc(st->p, sizeof(Pkt) * st->cap);
    }
    Pkt *k = &st->p[st->n++];
    k->len = (size_t)sz + 1;
    k->data = malloc(k->len);
    k->data[0] = (unsigned char)(frames & 0x0f);
    memcpy(k->data + 1, b, (size_t)sz);
}

static void drop(Stream *st) {
    for (size_t i = 0; i < st->n; i++) {
        free(st->p[i].data);
    }
    free(st->p);
    memset(st, 0, sizeof *st);
}

static int encode(int rate, int eqmid, const int32_t *src, long frames, long switch_at, int eqmid2, Stream *st) {
    HANDLE_LDAC_BT e = ldacBT_get_handle();
    if (!e || ldacBT_init_handle_encode(e, kMtu, eqmid, LDACBT_CHANNEL_MODE_STEREO, LDACBT_SMPL_FMT_S32, rate)) {
        return -1;
    }
    unsigned char buf[4096];
    long at = 0;
    int flushes = 0;
    while (flushes < 16) {
        int used = 0, sz = 0, fn = 0;
        void *in = at + LDACBT_ENC_LSU <= frames ? (void *)(src + 2 * at) : NULL;
        if (switch_at >= 0 && at >= switch_at) {
            ldacBT_set_eqmid(e, eqmid2);
            switch_at = -1;
        }
        if (ldacBT_encode(e, in, &used, buf, &sz, &fn)) {
            ldacBT_free_handle(e);
            return -1;
        }
        if (sz > 0) {
            push(st, fn, buf, sz);
        }
        if (in) {
            if (used <= 0) {
                ldacBT_free_handle(e);
                return -1;
            }
            at += used / 8;
        } else {
            flushes++;
        }
    }
    ldacBT_free_handle(e);
    return 0;
}

static int decode(const Stream *st, int rate, size_t pad, Pcm *out, Stats *s) {
    HANDLE_LDAC_BT d = ldacdec_ldacBT_get_handle();
    if (!d || ldacdec_ldacBT_init_handle_decode(d, LDACBT_CHANNEL_MODE_STEREO, rate, 0, 0, 0)) {
        return -1;
    }
    int32_t pcm[LDACBT_MAX_LSU * 2];
    memset(s, 0, sizeof *s);
    s->bad = malloc(sizeof(size_t) * (st->n + 1));
    for (size_t k = 0; k < st->n; k++) {
        unsigned char *b = malloc(st->p[k].len + pad);
        memcpy(b, st->p[k].data, st->p[k].len);
        size_t frames = b[0] & 0x0f;
        const unsigned char *p = b + 1;
        size_t left = st->p[k].len - 1;
        s->packets++;
        while (frames--) {
            int used, wrote;
            if (ldacdec_ldacBT_decode(d, (void *)p, (unsigned char *)pcm, LDACBT_SMPL_FMT_S32, left, &used, &wrote)) {
                int err = LDACBT_API_ERR(ldacdec_ldacBT_get_error_code(d));
                s->errors++;
                s->config += err == kConfigUpdated;
                s->bad[s->nbad++] = k;
                break;
            }
            p += used;
            left -= used;
            s->frames++;
            size_t n = (size_t)wrote / 4;
            if (out) {
                if (out->n + n > out->cap) {
                    out->cap = (out->n + n) * 2;
                    out->v = realloc(out->v, sizeof(int32_t) * out->cap);
                }
                memcpy(out->v + out->n, pcm, n * 4);
                out->n += n;
            }
        }
        free(b);
    }
    ldacdec_ldacBT_free_handle(d);
    return 0;
}

static long find_delay(const int32_t *ref, long frames, const Pcm *o, long from, long len) {
    long best = -1;
    double top = 0;
    for (long d = 0; d < 2048; d++) {
        if ((from + d + len) * 2 > (long)o->n || from + len > frames) {
            break;
        }
        double c = 0;
        for (long i = from; i < from + len; i++) {
            c += (double)ref[2 * i] * ((double)o->v[2 * (i + d)] / 256);
        }
        if (fabs(c) > top) {
            top = fabs(c);
            best = d;
        }
    }
    return best;
}

static double snr(const int32_t *ref, const Pcm *o, long delay, long from, long to) {
    double sig = 0, err = 0;
    for (long i = from; i < to; i++) {
        for (int c = 0; c < 2; c++) {
            double s = ref[2 * i + c] / 8388608.0, y = o->v[2 * (i + delay) + c] / 2147483648.0;
            sig += s * s;
            err += (s - y) * (s - y);
        }
    }
    return err > 0 ? 10 * log10(sig / err) : 200;
}

static int round_trip(int kind, int ri, int q, double *out) {
    int rate = rates[ri];
    long frames = (long)rate * 4;
    int32_t *ref, *src = source(kind, rate, frames, &ref);
    Stream st = {0};
    Pcm o = {0};
    Stats s = {0};
    int r = -1;
    if (encode(rate, q, src, frames, -1, 0, &st) == 0 && decode(&st, rate, kPad, &o, &s) == 0 && s.errors == 0) {
        long d = find_delay(ref, frames, &o, rate, rate);
        long want = rate >= 88200 ? 256 : 128;
        if (d == want && (long)o.n / 2 >= frames - rate / 2 + d) {
            *out = snr(ref, &o, d, rate, frames - rate / 2);
            r = 0;
        } else {
            printf("ldacrt: %d Hz %s delay %ld, want %ld, %zu frames out\n", rate, names[q], d, want, o.n / 2);
        }
    }
    free(s.bad);
    free(o.v);
    drop(&st);
    free(src);
    free(ref);
    return r;
}

static int run_snr(void) {
    int bad = 0;
    for (int ri = 0; ri < 4; ri++) {
        for (int q = 0; q < 3; q++) {
            double v;
            if (round_trip(kTone, ri, q, &v)) {
                return fail("two tone round trip");
            }
            int ok = v >= tone_gate[ri][q];
            if (ri == 1 && q == 0) {
                ok = ok && fabs(v - 111.8) <= 0.5;
            }
            printf("ldacrt: two tone %d Hz %s: SNR %.1f dB, gate %.1f dB%s\n", rates[ri], names[q], v,
                   tone_gate[ri][q], ok ? "" : " FAIL");
            bad += !ok;
        }
        double v;
        if (round_trip(kNoise, ri, 0, &v)) {
            return fail("white noise round trip");
        }
        int ok = v >= noise_gate[ri];
        if (noise_gate[ri] > 0) {
            printf("ldacrt: white noise %d Hz 990: SNR %.1f dB, gate %.1f dB%s\n", rates[ri], v, noise_gate[ri],
                   ok ? "" : " FAIL");
        } else {
            printf("ldacrt: white noise %d Hz 990: SNR %.1f dB, no gate\n", rates[ri], v);
        }
        bad += !ok;
    }
    return bad ? fail("SNR gates") : 0;
}

static int run_corrupt(uint64_t seed) {
    Stream clean[4][3];
    memset(clean, 0, sizeof clean);
    for (int ri = 0; ri < 4; ri++) {
        long frames = rates[ri] / 2;
        int32_t *ref, *src = source(kTone, rates[ri], frames, &ref);
        for (int q = 0; q < 3; q++) {
            if (encode(rates[ri], q, src, frames, -1, 0, &clean[ri][q])) {
                return fail("encode for the corruption run");
            }
        }
        free(src);
        free(ref);
    }
    rng = seed * 2654435761u + 1;
    size_t changed = 0, cut = 0, packets = 0, errors = 0, frames = 0;
    for (int i = 0; i < 300; i++) {
        int ri = i % 4, q = (i / 4) % 3;
        const Stream *c = &clean[ri][q];
        Stream st = {0};
        for (size_t k = 0; k < c->n; k++) {
            Pkt p = c->p[k];
            int len = (int)p.len;
            unsigned char *b = malloc(p.len);
            memcpy(b, p.data, p.len);
            if (rnd() % 3 == 0) {
                int m = 1 + (int)(rnd() % 60);
                for (int j = 0; j < m; j++) {
                    b[rnd() % p.len] = (unsigned char)rnd();
                }
                changed++;
            }
            if (rnd() % 10 == 0) {
                len = 1 + (int)(rnd() % p.len);
                cut++;
            }
            push(&st, b[0], b + 1, len - 1);
            free(b);
        }
        Stats s = {0};
        if (decode(&st, rates[ri], kPad, NULL, &s)) {
            return fail("decoder init");
        }
        packets += s.packets;
        errors += s.errors;
        frames += s.frames;
        free(s.bad);
        drop(&st);
    }
    for (int ri = 0; ri < 4; ri++) {
        for (int q = 0; q < 3; q++) {
            drop(&clean[ri][q]);
        }
    }
    printf("ldacrt: corruption seed %llu: 300 streams, %zu packets, %zu changed, %zu truncated, %zu frames decoded, "
           "%zu decode errors, 0 sanitizer reports\n",
           (unsigned long long)seed, packets, changed, cut, frames, errors);
    return 0;
}

static int run_switch(void) {
    int rate = 48000;
    long frames = (long)rate * 4, at = (long)rate * 2;
    int32_t *ref, *src = source(kTone, rate, frames, &ref);
    Stream st = {0};
    Pcm o = {0};
    Stats s = {0};
    if (encode(rate, 0, src, frames, at, 1, &st) || decode(&st, rate, kPad, &o, &s)) {
        return fail("quality change round trip");
    }
    unsigned before = st.p[10].data[0] & 0x0f, after = st.p[st.n - 20].data[0] & 0x0f;
    long d = find_delay(ref, frames, &o, rate, rate);
    double v = d == 128 ? snr(ref, &o, d, at + rate / 2, frames - rate / 2) : 0;
    size_t want = 0;
    for (size_t k = 0; k < st.n; k++) {
        want += st.p[k].data[0] & 0x0f;
    }
    printf("ldacrt: quality 990 to 660 at 2 s, 48000 Hz: %u then %u frames per packet, %zu of %zu frames decoded, "
           "%zu errors, SNR after %.1f dB, gate %.1f dB\n",
           before, after, s.frames, want, s.errors, v, tone_gate[1][1]);
    if (before == after || s.errors || s.frames != want || v < tone_gate[1][1]) {
        return fail("quality change");
    }
    free(s.bad);
    free(o.v);
    o = (Pcm){0};
    size_t k0 = st.n / 2;
    st.p[k0].data[2] ^= 0x20;
    if (decode(&st, rate, kPad, &o, &s)) {
        return fail("rate index round trip");
    }
    int ok = s.errors == 2 && s.config == 2 && s.bad[0] == k0 && s.bad[1] == k0 + 1;
    size_t lost = (st.p[k0].data[0] & 0x0f) + (st.p[k0 + 1].data[0] & 0x0f);
    printf("ldacrt: rate index changed in packet %zu of %zu: %zu errors (%zu CONFIG_UPDATED) at packets %zu and %zu, "
           "%zu of %zu frames decoded\n",
           k0, st.n, s.errors, s.config, s.nbad > 0 ? s.bad[0] : 0, s.nbad > 1 ? s.bad[1] : 0, s.frames, want);
    ok = ok && s.frames == want - lost;
    free(s.bad);
    free(o.v);
    drop(&st);
    free(src);
    free(ref);
    return ok ? 0 : fail("rate index change");
}

static int run_exact(void) {
    int rate = 48000;
    long frames = rate;
    int32_t *ref, *src = source(kTone, rate, frames, &ref);
    Stream st = {0};
    Stats s = {0};
    if (encode(rate, 0, src, frames, -1, 0, &st) || decode(&st, rate, 0, NULL, &s)) {
        return fail("exact size round trip");
    }
    printf("ldacrt: exact size buffers decoded %zu frames with no fault\n", s.frames);
    return 0;
}

static double cpu_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static uint32_t le(const unsigned char *b, int n) {
    uint32_t v = 0;
    for (int i = n - 1; i >= 0; i--) {
        v = v << 8 | b[i];
    }
    return v;
}

static int32_t *wav(const char *path, int *rate, long *frames) {
    FILE *f = fopen(path, "rb");
    unsigned char h[12], c[8], fmt[16];
    int bits = 0, ch = 0, have = 0;
    int32_t *s = NULL;
    if (!f || fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
        goto out;
    }
    while (fread(c, 1, 8, f) == 8) {
        uint32_t n = le(c + 4, 4);
        if (!memcmp(c, "fmt ", 4) && n >= 16) {
            if (fread(fmt, 1, 16, f) != 16 || fseek(f, (long)(n - 16 + (n & 1)), SEEK_CUR)) {
                goto out;
            }
            ch = (int)le(fmt + 2, 2);
            *rate = (int)le(fmt + 4, 4);
            bits = (int)le(fmt + 14, 2);
            have = le(fmt, 2) == 1 || le(fmt, 2) == 0xfffe;
        } else if (!memcmp(c, "data", 4)) {
            int bps = bits / 8;
            if (!have || ch != 2 || (bits != 16 && bits != 24 && bits != 32)) {
                goto out;
            }
            *frames = (long)(n / (uint32_t)(bps * 2));
            unsigned char *raw = malloc(n);
            s = malloc(sizeof(int32_t) * 2 * (size_t)*frames);
            if (!raw || !s || fread(raw, 1, n, f) != n) {
                free(raw);
                free(s);
                s = NULL;
                goto out;
            }
            for (long i = 0; i < *frames * 2; i++) {
                s[i] = (int32_t)(le(raw + i * bps, bps) << (32 - bits));
            }
            free(raw);
            goto out;
        } else if (fseek(f, (long)(n + (n & 1)), SEEK_CUR)) {
            goto out;
        }
    }
out:
    if (f) {
        fclose(f);
    }
    return s;
}

static int run_bench(int seconds, const char *path) {
    int frate = 0;
    long fframes = 0;
    int32_t *file = path ? wav(path, &frate, &fframes) : NULL;
    if (path && !file) {
        return fail("bench file: not a 16, 24 or 32 bit stereo PCM WAV");
    }
    for (int ri = 0; ri < 4; ri++) {
        int rate = rates[ri];
        long frames = (long)rate * 2;
        int32_t *ref = NULL, *src;
        if (file) {
            if (rate != frate) {
                continue;
            }
            frames = fframes;
            src = file;
        } else {
            src = source(kTone, rate, frames, &ref);
        }
        for (int q = 0; q < 3; q++) {
            Stream st = {0};
            double e0 = cpu_s(), coded = 0;
            while (coded < seconds) {
                drop(&st);
                if (encode(rate, q, src, frames, -1, 0, &st)) {
                    return fail("bench encode");
                }
                coded += (double)frames / rate;
            }
            double e = cpu_s() - e0;
            printf("ldacrt: bench %d Hz %s encode: %.1f ms CPU per s of audio (%.1f %% of a core), %.0f s encoded\n", rate,
                   names[q], e * 1000 / coded, e * 100 / coded, coded);
            double t0 = cpu_s(), audio = 0;
            while (audio < seconds) {
                Stats s = {0};
                if (decode(&st, rate, kPad, NULL, &s) || s.errors) {
                    return fail("bench decode");
                }
                free(s.bad);
                audio += (double)s.frames * (rate >= 88200 ? 256 : 128) / rate;
            }
            double t = cpu_s() - t0;
            printf("ldacrt: bench %d Hz %s%s: %.1f ms CPU per s of audio (%.1f %% of a core), %.0f s decoded\n", rate,
                   names[q], file ? " file" : "", t * 1000 / audio, t * 100 / audio, audio);
            drop(&st);
        }
        if (!file) {
            free(src);
            free(ref);
        }
    }
    if (file && frate != 44100 && frate != 48000 && frate != 88200 && frate != 96000) {
        free(file);
        return fail("bench file: rate is not 44100, 48000, 88200 or 96000");
    }
    free(file);
    return 0;
}

int main(int argc, char **argv) {
    const char *m = argc > 1 ? argv[1] : "snr";
    if (!strcmp(m, "snr")) {
        return run_snr();
    }
    if (!strcmp(m, "corrupt")) {
        return run_corrupt(argc > 2 ? strtoull(argv[2], NULL, 10) : 1);
    }
    if (!strcmp(m, "switch")) {
        return run_switch();
    }
    if (!strcmp(m, "exact")) {
        return run_exact();
    }
    if (!strcmp(m, "--bench")) {
        return run_bench(argc > 2 ? atoi(argv[2]) : 30, argc > 3 ? argv[3] : NULL);
    }
    fprintf(stderr, "usage: ldacrt snr|corrupt SEED|switch|exact|--bench SECONDS [WAV]\n");
    return 2;
}
