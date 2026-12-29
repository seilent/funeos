#include "ape_core.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <type_traits>
#include <utility>
#if defined(__ARM_NEON)
#include "ape_core_neon.h"
#endif

namespace fa {

struct ApeBits {
    const uint8_t* in;
    uint32_t at, end;
    uint32_t v, r, last;
    bool bad;
};

struct ApeTaps {
    uint64_t avg;
    uint32_t pos;
    uint32_t spare;
};

namespace {

constexpr uint32_t kSlide = 256;
constexpr uint32_t kAlign = 64;
constexpr uint32_t kValueBytes = 64;
constexpr uint32_t kFillAt = 1u << 23;
constexpr uint32_t kEscape = 63;
constexpr uint32_t kMaxFilters = 3;

enum class Rule { First, Watched, Second };

constexpr uint16_t kWidths3980[21] = {14824, 13400, 11124, 8507, 6139, 4177, 2755, 1756, 1104, 677, 415,
                                      248,   150,   89,    54,   31,   19,   11,   7,    4,    2};
constexpr uint16_t kWidths3990[18] = {19578, 16582, 12257, 7906, 4576, 2366, 1170, 536, 261,
                                      119,   65,    31,    19,   10,   6,    3,    3,   2};

struct Shares {
    uint16_t w[kEscape + 2];
};

template <size_t N>
constexpr Shares make_shares(const uint16_t (&width)[N])
{
    Shares t{};
    for (uint32_t s = 0; s <= kEscape; s++)
        t.w[s] = s < N ? width[s] : 1;
    t.w[kEscape + 1] = 512;
    return t;
}

constexpr uint32_t shares_sum(const Shares& t)
{
    uint32_t sum = 0;
    for (uint32_t s = 0; s <= kEscape; s++)
        sum += t.w[s];
    return sum;
}

constexpr Shares kShares3980 = make_shares(kWidths3980);
constexpr Shares kShares3990 = make_shares(kWidths3990);
static_assert(shares_sum(kShares3980) == 65536 && shares_sum(kShares3990) == 65536, "symbol widths");

struct CrcTable {
    uint32_t t[4][256];
};

constexpr CrcTable make_crc()
{
    CrcTable c{};
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t v = i;
        for (int k = 0; k < 8; k++)
            v = (v & 1) ? (v >> 1) ^ 0xEDB88320u : v >> 1;
        c.t[0][i] = v;
    }
    for (uint32_t j = 1; j < 4; j++)
        for (uint32_t i = 0; i < 256; i++)
            c.t[j][i] = (c.t[j - 1][i] >> 8) ^ c.t[0][c.t[j - 1][i] & 255];
    return c;
}

constexpr CrcTable kCrc = make_crc();

template <uint32_t B>
uint32_t crc_add(uint32_t crc, uint32_t v)
{
    if constexpr (B < 4)
        v &= (1u << (8 * B)) - 1;
    uint32_t x = crc ^ v, y = 0;
    if constexpr (B < 4)
        y = x >> (8 * B);
    for (uint32_t k = 0; k < B; k++)
        y ^= kCrc.t[B - 1 - k][(x >> (8 * k)) & 255];
    return y;
}

[[gnu::always_inline]] inline uint32_t next_byte(ApeBits& c)
{
    if (__builtin_expect(c.at >= c.end, 0)) {
        c.bad = true;
        return 0;
    }
    return c.in[c.at++ ^ 3];
}

uint32_t next_word(ApeBits& c)
{
    uint32_t v = 0;
    for (int k = 0; k < 4; k++)
        v = v << 8 | next_byte(c);
    return v;
}

void open_bits(ApeBits& c)
{
    next_byte(c);
    c.last = next_byte(c);
    c.v = c.last >> 1;
    c.r = 128;
}

[[gnu::always_inline]] inline void fill(ApeBits& c)
{
    while (c.r <= kFillAt) {
        uint32_t b = next_byte(c);
        c.v = c.v << 8 | (c.last & 1) << 7 | b >> 1;
        c.last = b;
        c.r <<= 8;
    }
}

[[gnu::always_inline]] inline uint32_t symbol(ApeBits& c, const Shares& t)
{
    fill(c);
    const uint32_t unit = c.r >> 16;
    const uint16_t* share = t.w;
    uint32_t rest = c.v, part = unit * *share;
    while (rest >= part) {
        rest -= part;
        part = unit * *++share;
    }
    c.v = rest;
    c.r = part;
    const uint32_t s = uint32_t(share - t.w);
    if (__builtin_expect(s > kEscape, 0))
        c.bad = true;
    return s;
}

[[gnu::always_inline]] inline uint32_t equal_step(ApeBits& c, uint32_t q, uint32_t m)
{
    uint32_t l = c.v / q;
    c.v %= q;
    c.r = q;
    if (__builtin_expect(l >= m, 0)) {
        c.bad = true;
        return 0;
    }
    return l;
}

[[gnu::always_inline]] inline uint32_t read_equal(ApeBits& c, uint32_t m)
{
    fill(c);
    return equal_step(c, c.r / m, m);
}

uint32_t read_bits(ApeBits& c, uint32_t b)
{
    fill(c);
    return equal_step(c, c.r >> b, 1u << b);
}

template <class T, class U>
[[gnu::always_inline]] inline T settle(U u, uint32_t& h)
{
    U half = (u + 1) >> 1;
    h += uint32_t(half) - ((h + 16) >> 5);
    using V = std::make_unsigned_t<T>;
    return T((u & 1) ? V(half) : V(0) - V(half));
}

template <class T>
[[gnu::noinline]] T far_3990(ApeBits& c, uint32_t& h, uint32_t d, uint32_t s)
{
    uint64_t top = s;
    while (s == kEscape && !c.bad) {
        top = uint64_t(read_bits(c, 16)) << 16;
        top |= read_bits(c, 16);
        if (top != 1)
            break;
        d = 32768;
        s = symbol(c, kShares3990);
        top = s;
    }
    uint64_t low;
    if (d <= 65535) {
        low = read_equal(c, d);
    } else {
        uint32_t t = 16 - uint32_t(__builtin_clz(d));
        low = uint64_t(read_equal(c, (d >> t) + 1)) << t;
        low += read_bits(c, t);
    }
    return settle<T>(top * d + low, h);
}

template <class T>
[[gnu::always_inline]] inline T value_3990(ApeBits& c, uint32_t& h)
{
    uint32_t d = std::max(1u, h >> 5);
    uint32_t s = symbol(c, kShares3990);
    if (__builtin_expect(s < kEscape && d <= 65535, 1))
        return settle<T>(s * d + read_equal(c, d), h);
    ApeBits far = c;
    uint32_t far_h = h;
    T e = far_3990<T>(far, far_h, d, s);
    c = far;
    h = far_h;
    return e;
}

constexpr uint32_t k_floor(uint32_t i)
{
    return i ? 1u << (i + 4) : 0;
}

template <class T>
T value_3980(ApeBits& c, uint32_t& h, uint32_t& k)
{
    uint32_t s = symbol(c, kShares3980);
    uint32_t b = k ? k - 1 : 0;
    if (s == kEscape) {
        s = 0;
        b = read_bits(c, 5);
    }
    uint64_t low = read_bits(c, std::min(b, 16u));
    if (b > 16)
        low |= uint64_t(read_bits(c, b - 16)) << 16;
    T e = settle<T>((uint64_t(s) << b) + low, h);
    if (h < k_floor(k))
        k--;
    else if (k < 27 && h >= k_floor(k + 1))
        k++;
    return e;
}

int16_t sat16(int64_t v)
{
    return int16_t(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

int16_t sat16(int32_t v)
{
    return int16_t(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

#if !defined(__ARM_NEON)
using Step = int16_t;
#endif
using Sixteen = std::make_index_sequence<16>;

template <size_t... K>
[[gnu::always_inline]] inline uint32_t dot_part(const int16_t* w, const int16_t* y, uint32_t t,
                                                 std::index_sequence<K...>)
{
    ((t += uint32_t(w[K] * y[K])), ...);
    return t;
}

template <size_t... K>
[[gnu::always_inline]] inline int64_t dot_part(const int32_t* w, const int16_t* y, int64_t t, std::index_sequence<K...>)
{
    ((t += int32_t(uint32_t(w[K]) * uint32_t(int32_t(y[K])))), ...);
    return t;
}

template <class W, size_t... K>
[[gnu::always_inline]] inline void raise_part(W* __restrict w, const Step* __restrict g, std::index_sequence<K...>)
{
    using U = std::make_unsigned_t<W>;
    ((w[K] = W(U(w[K]) + U(g[K]))), ...);
}

template <class W, size_t... K>
[[gnu::always_inline]] inline void lower_part(W* __restrict w, const Step* __restrict g, std::index_sequence<K...>)
{
    using U = std::make_unsigned_t<W>;
    ((w[K] = W(U(w[K]) - U(g[K]))), ...);
}

template <uint32_t L, class W>
[[gnu::always_inline]] inline auto dot(const W* w, const int16_t* y)
{
    static_assert(L % 16 == 0, "taps");
    std::conditional_t<sizeof(W) == 4, int64_t, uint32_t> t = 0;
    for (const W* end = w + L; w != end; w += 16, y += 16)
        t = dot_part(w, y, t, Sixteen());
    return t;
}

template <uint32_t L, class W>
[[gnu::always_inline]] inline void raise(W* w, const Step* g)
{
    for (const W* end = w + L; w != end; w += 16, g += 16)
        raise_part(w, g, Sixteen());
}

template <uint32_t L, class W>
[[gnu::always_inline]] inline void lower(W* w, const Step* g)
{
    for (const W* end = w + L; w != end; w += 16, g += 16)
        lower_part(w, g, Sixteen());
}

template <class W, class T>
[[gnu::noinline]] auto lone_block(W* w, const int16_t* y, const Step* g, uint32_t taps, T i)
{
    std::conditional_t<sizeof(W) == 4, int64_t, uint32_t> t = 0;
    for (uint32_t k = 0; k < taps; k += 16)
        t = dot_part(w + k, y + k, t, Sixteen());
    for (uint32_t k = 0; i > 0 && k < taps; k += 16)
        raise_part(w + k, g + k, Sixteen());
    for (uint32_t k = 0; i < 0 && k < taps; k += 16)
        lower_part(w + k, g + k, Sixteen());
    return t;
}

template <uint32_t S, Rule R>
[[gnu::always_inline]] inline int32_t scaled(uint32_t t, uint32_t& split)
{
    constexpr uint32_t half = 1u << (S - 1);
    if constexpr (R == Rule::Second)
        return int32_t((int64_t(int32_t(t)) + half) >> S);
    if constexpr (R == Rule::Watched)
        split |= (t + half) & ~t;
    return int32_t(t + half) >> S;
}

template <uint32_t S, Rule R>
[[gnu::always_inline]] inline int64_t scaled(int64_t t, uint32_t&)
{
    return (t + (int64_t(1) << (S - 1))) >> S;
}

template <class U>
[[gnu::always_inline]] inline int32_t pace(U m, U& avg)
{
    using S = std::make_signed_t<U>;
    S over = S(m - avg);
    int32_t size = over > S(2 * avg) ? 32 : S(3 * U(over)) > S(avg) ? 16 : m ? 8 : 0;
    avg += U(over / 16);
    return size;
}

template <class T>
using Weight = std::conditional_t<sizeof(T) == 8, int32_t, int16_t>;

size_t taps_bytes(uint32_t taps, bool wide)
{
    size_t n = size_t(taps) * (wide ? 4 : 2) + (sizeof(int16_t) + sizeof(Step)) * (size_t(taps) + kSlide);
    return (n + kAlign - 1) & ~size_t(kAlign - 1);
}

template <uint32_t L, uint32_t S, Rule R, class T>
bool filter(ApeTaps& f, uint8_t* mem, T* x, uint32_t n)
{
    using U = std::make_unsigned_t<T>;
    Weight<T>* w = reinterpret_cast<Weight<T>*>(mem);
    int16_t* y = reinterpret_cast<int16_t*>(w + L);
    Step* g = reinterpret_cast<Step*>(y + L + kSlide);
    U avg = U(f.avg);
    uint32_t pos = f.pos, split = 0;
#if defined(__ARM_NEON)
    [[maybe_unused]] constexpr uint32_t newest = L - 16;
    [[maybe_unused]] uint32_t next_sum = 0;
    [[maybe_unused]] bool ahead = false;
    [[maybe_unused]] Newest held{};
#endif
    for (uint32_t j = 0; j < n; j++) {
        T i = x[j];
#if defined(__ARM_NEON)
        decltype(lone_block(w, y, g, L, i)) sum;
        if constexpr (sizeof(T) == 4) {
            if (ahead) {
                sum = next_sum + held.sum(y + pos + newest);
                held.move(g + pos + newest, i);
                held.store(w + newest);
                ahead = false;
            } else if (j + 1 < n) {
                const uint64_t both = two_blocks<newest>(w, y + pos, g + pos, i, x[j + 1]);
                held.load(w + newest);
                sum = uint32_t(both) + held.sum(y + pos + newest);
                held.move(g + pos + newest, i);
                next_sum = uint32_t(both >> 32);
                ahead = true;
            } else {
                sum = lone_block(w, y + pos, g + pos, L, i);
            }
        } else {
            sum = lone_block(w, y + pos, g + pos, L, i);
        }
        T o = T(U(i) + U(scaled<S, R>(sum, split)));
#else
        T o = T(U(i) + U(scaled<S, R>(dot<L>(w, y + pos), split)));
        if (i > 0)
            raise<L>(w, g + pos);
        else if (i < 0)
            lower<L>(w, g + pos);
#endif
        int32_t size = pace<U>(o < 0 ? U(0) - U(o) : U(o), avg);
        Step* e = g + pos + L;
        e[0] = Step(int32_t(o) < 0 ? -size : size);
        e[-1] = Step(e[-1] >> 1);
        e[-2] = Step(e[-2] >> 1);
        e[-8] = Step(e[-8] >> 1);
        y[pos + L] = sat16(o);
        x[j] = o;
        if (++pos == kSlide) {
            memmove(y, y + kSlide, L * sizeof(int16_t));
            memmove(g, g + kSlide, L * sizeof(Step));
            pos = 0;
        }
    }
    f.avg = avg;
    f.pos = pos;
    return split >> 31;
}

template <Rule R, class T>
bool filters_by(ApeTaps* f, uint8_t* mem, uint32_t level, T* x, uint32_t n)
{
    constexpr bool wide = sizeof(T) == 8;
    if (level == 2000)
        return filter<16, 11, R>(f[0], mem, x, n);
    if (level == 3000)
        return filter<64, 11, R>(f[0], mem, x, n);
    bool split = false;
    if (level == 4000) {
        split |= filter<32, 10, R>(f[0], mem, x, n);
        split |= filter<256, 13, R>(f[1], mem + taps_bytes(32, wide), x, n);
    } else if (level == 5000) {
        split |= filter<16, 11, R>(f[0], mem, x, n);
        mem += taps_bytes(16, wide);
        split |= filter<256, 13, R>(f[1], mem, x, n);
        split |= filter<1280, 15, R>(f[2], mem + taps_bytes(256, wide), x, n);
    }
    return split;
}

struct LevelTaps {
    uint32_t level;
    uint32_t taps[kMaxFilters];
};

constexpr LevelTaps kLevels[5] = {
    {1000, {0, 0, 0}}, {2000, {16, 0, 0}}, {3000, {64, 0, 0}}, {4000, {32, 256, 0}}, {5000, {16, 256, 1280}},
};

const LevelTaps* find_level(uint32_t level)
{
    for (const LevelTaps& l : kLevels)
        if (l.level == level)
            return &l;
    return nullptr;
}

constexpr uint32_t kRun = 32;

using Four = std::make_index_sequence<4>;
using Five = std::make_index_sequence<5>;

template <class T>
struct Predictor {
    T m[4], g[5];
    T c[4], b[4];
    int32_t o, z;
};

template <class T>
struct Trail {
    T c[kRun + 4], b[kRun + 4];

    template <bool Other>
    [[gnu::always_inline]] inline void open(const Predictor<T>& p)
    {
        for (uint32_t k = 0; k < 4; k++) {
            c[k] = p.c[k];
            if constexpr (Other)
                b[k] = p.b[k];
        }
    }

    template <bool Other>
    [[gnu::always_inline]] inline void close(Predictor<T>& p, uint32_t blocks)
    {
        for (uint32_t k = 0; k < 4; k++) {
            p.c[k] = c[blocks + k];
            if constexpr (Other)
                p.b[k] = b[blocks + k];
        }
    }
};

template <class T>
[[gnu::always_inline]] inline T apart(T a, T b)
{
    using U = std::make_unsigned_t<T>;
    return T(U(a) - U(b));
}

template <class T>
[[gnu::always_inline]] inline T leak(int32_t last)
{
    return T(std::make_unsigned_t<T>(T(last)) * 31u) >> 5;
}

template <class W, class T, size_t... K>
[[gnu::always_inline]] inline W weigh(const T* k, const T* v, std::index_sequence<K...>)
{
    return ((W(k[K]) * W(v[K])) + ...);
}

template <bool Up, class T, size_t... K>
[[gnu::always_inline]] inline void lean(T* k, const T* v, std::index_sequence<K...>)
{
    using U = std::make_unsigned_t<T>;
    auto one = [](T a, T by) __attribute__((always_inline))
    {
        const int32_t low = int32_t(by);
        const T down = low >> 31, up = by != 0 && low >= 0;
        return Up ? T(U(a) + U(down) + U(up)) : T(U(a) - U(down) - U(up));
    };
    ((k[K] = one(k[K], v[K])), ...);
}

template <Rule R, class T, class W>
[[gnu::always_inline]] inline std::make_unsigned_t<T> drawn(W own, W cross, uint32_t& split)
{
    using U = std::make_unsigned_t<T>;
    using X = std::make_signed_t<W>;
    const U near = U(T(U(own) + U(T(U(cross)) >> 1)) >> 10);
    if constexpr (R == Rule::First)
        return near;
    const U far = U(X(own + W(X(cross) >> 1)) >> 10);
    if constexpr (R == Rule::Second)
        return far;
    split |= uint32_t(near ^ far);
    return near;
}

template <bool Other, Rule R, class T>
[[gnu::always_inline]] inline int32_t predict(Predictor<T>& p, Trail<T>& t, uint32_t at, T i, int32_t o,
                                              uint32_t& split)
{
    using W = std::conditional_t<R == Rule::First, std::make_unsigned_t<T>, uint64_t>;
    T cross[5] = {};
    W pull = 0;
    if constexpr (Other) {
        const T b0 = apart(T(o), leak<T>(p.o));
        const T b1 = t.b[at + 3], b2 = t.b[at + 2], b3 = t.b[at + 1], b4 = t.b[at];
        p.o = o;
        t.b[at + 4] = b0;
        cross[0] = b0;
        cross[1] = apart(b0, b1);
        cross[2] = apart(b1, b2);
        cross[3] = apart(b2, b3);
        cross[4] = apart(b3, b4);
        pull = weigh<W>(p.g, cross, Five());
    }
    const T c1 = t.c[at + 3], c2 = t.c[at + 2], c3 = t.c[at + 1], c4 = t.c[at];
    const T own[4] = {c1, apart(c1, c2), apart(c2, c3), apart(c3, c4)};
    const T c0 = T(std::make_unsigned_t<T>(i) + drawn<R, T>(weigh<W>(p.m, own, Four()), pull, split));
    t.c[at + 4] = c0;
    p.z = int32_t(uint32_t(c0) + uint32_t(leak<T>(p.z)));
    if (i > 0) {
        lean<true>(p.m, own, Four());
        if constexpr (Other)
            lean<true>(p.g, cross, Five());
    } else if (i < 0) {
        lean<false>(p.m, own, Four());
        if constexpr (Other)
            lean<false>(p.g, cross, Five());
    }
    return p.z;
}

template <Rule R, class T>
bool predict_one(Predictor<T>& state, const T* x, int32_t* out, uint32_t n)
{
    Predictor<T> p = state;
    Trail<T> t;
    uint32_t split = 0;
    for (uint32_t from = 0; from < n; from += kRun) {
        const uint32_t blocks = std::min(kRun, n - from);
        t.template open<false>(p);
        for (uint32_t j = 0; j < blocks; j++)
            out[from + j] = predict<false, R>(p, t, j, x[from + j], 0, split);
        t.template close<false>(p, blocks);
    }
    state = p;
    return split != 0;
}

template <Rule R, class T>
bool predict_pair(Predictor<T>& mid, Predictor<T>& side, T* const* x, int32_t* const* out, uint32_t n)
{
    Predictor<T> a = mid, b = side;
    Trail<T> ta, tb;
    uint32_t split = 0;
    for (uint32_t from = 0; from < n; from += kRun) {
        const uint32_t blocks = std::min(kRun, n - from);
        const T *xa = x[0] + from, *xb = x[1] + from;
        int32_t *oa = out[0] + from, *ob = out[1] + from;
        ta.template open<true>(a);
        tb.template open<true>(b);
        for (uint32_t j = 0; j < blocks; j++) {
            const int32_t v = predict<true, R>(b, tb, j, xb[j], a.z, split);
            oa[j] = predict<true, R>(a, ta, j, xa[j], v, split);
            ob[j] = v;
        }
        ta.template close<true>(a, blocks);
        tb.template close<true>(b, blocks);
    }
    mid = a;
    side = b;
    return split != 0;
}

template <Rule R, class T>
bool predict_all(Predictor<T>* const* p, uint32_t coded, T* const* x, int32_t* const* out, uint32_t n)
{
    if (coded == 2)
        return predict_pair<R>(*p[0], *p[1], x, out, n);
    bool split = false;
    for (uint32_t c = 0; c < coded; c++)
        split |= predict_one<R>(*p[c], x[c], out[c], n);
    return split;
}

void unpair(int32_t* a, int32_t* b, uint32_t n)
{
    for (uint32_t j = 0; j < n; j++) {
        uint32_t first = uint32_t(a[j]) - uint32_t(b[j] / 2);
        a[j] = int32_t(first);
        b[j] = int32_t(first + uint32_t(b[j]));
    }
}

uint32_t le16(const uint8_t* p)
{
    return uint32_t(p[0]) | uint32_t(p[1]) << 8;
}

uint32_t le32(const uint8_t* p)
{
    return le16(p) | le16(p + 2) << 16;
}

bool known_version(uint32_t v)
{
    return (v >= 3980 && v <= 3990) || v == 4110;
}

bool known_shape(uint32_t bits, uint32_t channels)
{
    return (bits == 8 || bits == 16 || bits == 24 || (kApe32 && bits == 32)) && channels >= 1 &&
           channels <= kApeChannels && channels != 7;
}

}

struct ApeCore::State {
    uint32_t left, skip, want, crc;
    uint32_t v, r, last;
    uint8_t begun, bad, silent, equal, second, split, spare[2];
};

struct ApeCore::Channel {
    uint32_t h, k;
    ApeTaps taps[kMaxFilters];
};

bool ape_info(const uint8_t* head, size_t bytes, ApeInfo& out, const char*& why)
{
    out = {};
    auto no = [&why](const char* s) {
        why = s;
        return false;
    };
    if (bytes < 52)
        return no("descriptor cut");
    if (memcmp(head, "MAC ", 4) && memcmp(head, "MACF", 4))
        return no("no APE file");
    out.version = le16(head + 4);
    if (!known_version(out.version))
        return no("file version");
    uint64_t at = std::max(le32(head + 8), 52u);
    uint64_t seek_bytes = le32(head + 16);
    if (at + 24 > bytes)
        return no("header cut");
    const uint8_t* h = head + at;
    out.level = le16(h);
    out.flags = le16(h + 2);
    out.blocks_per_frame = le32(h + 4);
    out.final_blocks = le32(h + 8);
    out.frames = le32(h + 12);
    out.bits = le16(h + 16);
    out.channels = le16(h + 18);
    out.rate = le32(h + 20);
    out.seek_count = uint32_t(seek_bytes / 4);
    out.seek_at = at + std::max(le32(head + 12), 24u);
    out.first_frame = out.seek_at + seek_bytes + le32(head + 20);
    out.audio_bytes = uint64_t(le32(head + 28)) << 32 | le32(head + 24);
    if (!find_level(out.level))
        return no("level");
    if (!known_shape(out.bits, out.channels))
        return no("bits or channels");
    if (!out.rate)
        return no("sample rate");
    if (!out.blocks_per_frame || out.blocks_per_frame > (out.level == 5000 ? 10000000u : 1000000u))
        return no("blocks a frame");
    if (out.frames && (!out.final_blocks || out.final_blocks > out.blocks_per_frame))
        return no("blocks in the last frame");
    if (out.seek_count < out.frames)
        return no("seek table too short");
    if (out.audio_bytes >> 48)
        return no("size of the frame data");
    return true;
}

#if defined(FA_APE_32)
uint32_t ape_float_bits(int32_t v)
{
    uint32_t b = uint32_t(v) ^ 0x3C000000u;
    return (b >> 31) ? b ^ 0x7FFFFFFFu : b;
}
#endif

ApeCore::~ApeCore()
{
    free(raw_);
    free(wide_);
}

bool ApeCore::setup(const ApeInfo& info)
{
    free(raw_);
    free(wide_);
    raw_ = mem_ = nullptr;
    wide_ = nullptr;
    bytes_ = 0;
    const LevelTaps* level = find_level(info.level);
    if (!level || !known_version(info.version) || !known_shape(info.bits, info.channels) || !info.blocks_per_frame)
        return false;
    level_ = info.level;
    bits_ = info.bits;
    channels_ = info.channels;
    max_blocks_ = info.blocks_per_frame;
    old_ = info.version < 3990;
    bool wide = kApe32 && bits_ == 32;
    auto up = [](size_t n) { return (n + kAlign - 1) & ~size_t(kAlign - 1); };
    first_ = up(sizeof(State));
    taps_at_ = up(sizeof(Channel) + (wide ? sizeof(Predictor<int64_t>) : sizeof(Predictor<int32_t>)));
    stride_ = taps_at_;
    for (uint32_t taps : level->taps)
        if (taps)
            stride_ += taps_bytes(taps, wide);
    size_t bytes = first_ + stride_ * channels_;
    raw_ = static_cast<uint8_t*>(calloc(1, bytes + kAlign));
    if (wide)
        wide_ = static_cast<int64_t*>(calloc(size_t(kApeBlocks) * channels_, sizeof(int64_t)));
    if (!raw_ || (wide && !wide_))
        return false;
    mem_ = raw_ + (kAlign - reinterpret_cast<uintptr_t>(raw_) % kAlign) % kAlign;
    bytes_ = bytes;
    return true;
}

size_t ApeCore::state_bytes() const
{
    return bytes_;
}

void* ApeCore::state()
{
    return mem_;
}

const void* ApeCore::state() const
{
    return mem_;
}

ApeCore::Channel& ApeCore::channel(uint32_t c)
{
    return *reinterpret_cast<Channel*>(mem_ + first_ + stride_ * c);
}

bool ApeCore::frame(uint32_t blocks, uint32_t skip, bool second)
{
    if (!bytes_)
        return false;
    memset(mem_, 0, bytes_);
    State& s = *reinterpret_cast<State*>(mem_);
    if (!blocks || blocks > max_blocks_ || skip > 3) {
        s.bad = 1;
        return false;
    }
    s.left = blocks;
    s.skip = skip;
    s.crc = 0xFFFFFFFFu;
    s.second = second && bits_ == 24;
    for (uint32_t c = 0; c < channels_; c++) {
        Channel& ch = channel(c);
        ch.h = 16384;
        ch.k = 10;
        auto first = [](auto& p) {
            p.m[0] = 360;
            p.m[1] = 317;
            p.m[2] = -109;
            p.m[3] = 98;
        };
        if (kApe32 && bits_ == 32)
            first(*reinterpret_cast<Predictor<int64_t>*>(&ch + 1));
        else
            first(*reinterpret_cast<Predictor<int32_t>*>(&ch + 1));
    }
    return true;
}

template <class T>
bool ApeCore::filters(uint32_t c, T* x, uint32_t n)
{
    Channel& ch = channel(c);
    uint8_t* mem = reinterpret_cast<uint8_t*>(&ch) + taps_at_;
    if constexpr (sizeof(T) == 4) {
        if (reinterpret_cast<State*>(mem_)->second)
            return filters_by<Rule::Second>(ch.taps, mem, level_, x, n);
        if (bits_ == 24)
            return filters_by<Rule::Watched>(ch.taps, mem, level_, x, n);
    }
    return filters_by<Rule::First>(ch.taps, mem, level_, x, n);
}

template <class T>
uint32_t ApeCore::run(ApeBits& bits, T* const* x, int32_t* const* out, uint32_t n, uint32_t keep)
{
    State& s = *reinterpret_cast<State*>(mem_);
    uint32_t coded = s.equal ? 1 : channels_;
    uint32_t h[kApeChannels], k[kApeChannels], turn[kApeChannels];
    for (uint32_t c = 0; c < coded; c++) {
        h[c] = channel(c).h;
        k[c] = channel(c).k;
        turn[c] = coded == 2 ? 1 - c : c;
    }
    ApeBits b = bits;
    uint32_t got = 0;
    if (coded == 2 && !old_) {
        T *mid = x[0], *side = x[1];
        uint32_t h0 = h[0], h1 = h[1];
        ApeBits own = b;
        for (; got < n && own.end - own.at >= keep && !own.bad; got++) {
            side[got] = value_3990<T>(own, h1);
            mid[got] = value_3990<T>(own, h0);
        }
        b = own;
        h[0] = h0;
        h[1] = h1;
    }
    for (; got < n && b.end - b.at >= keep && !b.bad; got++) {
        for (uint32_t j = 0; j < coded; j++) {
            uint32_t c = turn[j];
            x[c][got] = old_ ? value_3980<T>(b, h[c], k[c]) : value_3990<T>(b, h[c]);
        }
    }
    bits = b;
    if (b.bad)
        return 0;
    bool split = false;
    for (uint32_t c = 0; c < coded; c++) {
        channel(c).h = h[c];
        channel(c).k = k[c];
        split |= filters(c, x[c], got);
    }
    Predictor<T>* pred[kApeChannels];
    for (uint32_t c = 0; c < coded; c++)
        pred[c] = reinterpret_cast<Predictor<T>*>(&channel(c) + 1);
    if constexpr (sizeof(T) == 4) {
        if (s.second)
            predict_all<Rule::Second>(pred, coded, x, out, got);
        else if (bits_ == 24)
            split |= predict_all<Rule::Watched>(pred, coded, x, out, got);
        else
            predict_all<Rule::First>(pred, coded, x, out, got);
    } else {
        predict_all<Rule::First>(pred, coded, x, out, got);
    }
    s.split |= split;
    if (s.equal)
        memset(out[1], 0, got * sizeof(int32_t));
    return got;
}

bool ApeCore::finish(int32_t* const* out, uint32_t n)
{
    State& s = *reinterpret_cast<State*>(mem_);
    const uint32_t bits = bits_, channels = channels_;
    uint32_t crc = s.crc, over = 0;
    if (bits == 16 && channels == 2) {
        int32_t *a = out[0], *b = out[1];
        for (uint32_t j = 0; j < n; j++) {
            const int32_t y = b[j];
            const uint32_t va = uint32_t(a[j]) - uint32_t(y / 2), vb = va + uint32_t(y);
            const int32_t ca = int16_t(va), cb = int16_t(vb);
            over |= (va ^ uint32_t(ca)) | (vb ^ uint32_t(cb));
            a[j] = ca;
            b[j] = cb;
            crc = crc_add<4>(crc, (va & 0xFFFF) | vb << 16);
        }
        s.crc = crc;
        return !over;
    }
    bool pairs = bits == 16 || bits == 24;
    if (channels == 2 || (pairs && (channels == 4 || channels >= 6)))
        unpair(out[0], out[1], n);
    if (pairs && channels == 4)
        unpair(out[2], out[3], n);
    if (pairs && channels >= 6)
        unpair(out[4], out[5], n);
    if (pairs && channels == 8)
        unpair(out[6], out[7], n);
    for (uint32_t j = 0; j < n; j++) {
        for (uint32_t c = 0; c < channels; c++) {
            int32_t& v = out[c][j];
            const int32_t was = v;
            if (bits == 8) {
                v = int8_t(v);
                crc = crc_add<1>(crc, uint32_t(v) + 128);
            } else if (bits == 16) {
                v = int16_t(was);
                over |= uint32_t(was ^ v);
                crc = crc_add<2>(crc, uint32_t(v));
            } else if (bits == 24) {
                v = int32_t(uint32_t(was) << 8) >> 8;
                over |= uint32_t(was ^ v);
                crc = crc_add<3>(crc, uint32_t(v));
            } else {
                crc = crc_add<4>(crc, uint32_t(v));
            }
        }
    }
    s.crc = crc;
    return !over;
}

int ApeCore::decode(const uint8_t* in, uint32_t avail, uint32_t& used, int32_t* const* out, uint32_t n)
{
    used = 0;
    if (!bytes_)
        return -1;
    State& s = *reinterpret_cast<State*>(mem_);
    if (s.bad)
        return -1;
    n = std::min({n, s.left, kApeBlocks});
    if (!n)
        return 0;
    avail = std::min(avail, 1u << 30);
    ApeBits b{in, s.skip, (avail + 3) & ~3u, s.v, s.r, s.last, false};
    if (b.at > b.end)
        b.at = b.end;
    if (!s.begun) {
        s.begun = 1;
        s.want = next_word(b);
        uint32_t code = (s.want >> 31) ? next_word(b) : 0;
        s.silent = (channels_ == 2 && (code & 3) == 3) || (channels_ == 1 && (code & 1));
        s.equal = channels_ == 2 && !s.silent && (code & 4);
        if (!s.silent)
            open_bits(b);
    }
    uint32_t got = 0;
    if (s.silent) {
        got = n;
        for (uint32_t c = 0; c < channels_; c++)
            memset(out[c], 0, n * sizeof(int32_t));
    } else if (!b.bad) {
        uint32_t keep = avail < kApeMinInput ? 0 : kValueBytes * channels_;
        if (kApe32 && bits_ == 32) {
            int64_t* x[kApeChannels];
            for (uint32_t c = 0; c < channels_; c++)
                x[c] = wide_ + size_t(kApeBlocks) * c;
            got = run<int64_t>(b, x, out, n, keep);
        } else {
            got = run<int32_t>(b, out, out, n, keep);
        }
    }
    if (b.bad || !got || !finish(out, got)) {
        s.bad = 1;
        return -1;
    }
    s.left -= got;
    s.v = b.v;
    s.r = b.r;
    s.last = b.last;
    used = std::min(b.at, avail) & ~3u;
    s.skip = b.at - used;
    return int(got);
}

bool ApeCore::sound() const
{
    if (!bytes_)
        return false;
    const State& s = *reinterpret_cast<const State*>(mem_);
    return s.begun && !s.bad && !s.left && (~s.crc >> 1) == (s.want & 0x7FFFFFFFu);
}

bool ApeCore::split() const
{
    return bytes_ && reinterpret_cast<const State*>(mem_)->split;
}

}
