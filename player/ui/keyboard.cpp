#include "keyboard.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <utility>

#include "../core/curves.h"
#include "../gfx/bidi.h"
#include "../lib/kana.h"
#include "../lib/util.h"
#include "accent.h"
#include "frame.h"
#include "hud.h"
#include "letterforms.h"
#include "roles.h"
#include "rows.h"
#include "size.h"
#include "tilt.h"

namespace fd {

namespace {

constexpr int ms(fx t) { return t >> kFxBits; }
fx progress(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }
constexpr int kNoKey = -2, kSlid = -3;
uint32_t keys_next = 0;

struct Slot {
    int code, col, row, rows, cols = 1;
};

const Slot kSlots[] = {{1, 0, 0, 1}, {2, 1, 0, 1}, {3, 2, 0, 1}, {Keyboard::Delete, 3, 0, 1},
                       {4, 0, 1, 1}, {5, 1, 1, 1}, {6, 2, 1, 1}, {Keyboard::Symbols, 3, 1, 1},
                       {7, 0, 2, 1}, {8, 1, 2, 1}, {9, 2, 2, 1}, {Keyboard::Cancel, 3, 2, 1},
                       {Keyboard::Shift, 0, 3, 1}, {0, 1, 3, 1}, {Keyboard::Space, 2, 3, 1}, {Keyboard::Done, 3, 3, 1}};

const char* const kLetters[10] = {"@-_/", ".,?!", "abc", "def", "ghi", "jkl", "mno", "pqrs", "tuv", "wxyz"};
const char* const kSymbols[10] = {"", "\"#$", "%&'", "()*", "+:;", "<=>", "[\\]", "^`{", "|}~", ""};
const char* const kKana[10][5] = {{"わ", "を", "ん", "ー", ""},     {"あ", "い", "う", "え", "お"}, {"か", "き", "く", "け", "こ"},
                                  {"さ", "し", "す", "せ", "そ"}, {"た", "ち", "つ", "て", "と"}, {"な", "に", "ぬ", "ね", "の"},
                                  {"は", "ひ", "ふ", "へ", "ほ"}, {"ま", "み", "む", "め", "も"}, {"や", "", "ゆ", "", "よ"},
                                  {"ら", "り", "る", "れ", "ろ"}};
const char* const kMarks[] = {"あぁ", "いぃ", "うぅゔ", "えぇ", "おぉ", "かが", "きぎ", "くぐ", "けげ", "こご", "さざ",
                              "しじ", "すず", "せぜ", "そぞ", "ただ", "ちぢ", "つっづ", "てで", "とど", "はばぱ", "ひびぴ",
                              "ふぶぷ", "へべぺ", "ほぼぽ", "やゃ", "ゆゅ", "よょ", "わゎ"};

constexpr int kChar = 0x100;

struct QSlot {
    int code, row, at, span;
};

constexpr const char* kQRows[3][3] = {{"qwertyuiop", "asdfghjkl", "zxcvbnm"},
                                      {"1234567890", ".,?!@-_/\"", "#$%&'()"},
                                      {"1234567890", "*+:;<=>[\\", "]^`{|}~"}};
const QSlot kQRow4[] = {{Keyboard::Symbols, 3, 0, 4}, {Keyboard::Cancel, 3, 4, 4}, {Keyboard::Space, 3, 8, 8},
                        {Keyboard::Done, 3, 16, 4}};
const QSlot kQRow4Kana[] = {{Keyboard::Symbols, 3, 0, 3}, {Keyboard::Kana, 3, 3, 3}, {Keyboard::Cancel, 3, 6, 4},
                            {Keyboard::Space, 3, 10, 6}, {Keyboard::Done, 3, 16, 4}};

constexpr size_t qwerty_most()
{
    size_t most = 0;
    for (const auto& set : kQRows) {
        size_t n = 2;
        for (const char* row : set)
            for (int i = 0; row[i]; i++)
                n++;
        most = std::max(most, n);
    }
    return most + std::max(sizeof kQRow4 / sizeof *kQRow4, sizeof kQRow4Kana / sizeof *kQRow4Kana);
}
static_assert(qwerty_most() <= Keyboard::kKeysMax, "the qwerty slots fit the key buffer");

int qwerty_set(int page) { return page == KbSymbols ? 1 : page == KbSymbols2 ? 2 : 0; }

std::vector<QSlot> qwerty_slots(int page, bool kana)
{
    int q = qwerty_set(page);
    std::vector<QSlot> out;
    for (int r = 0; r < 3; r++)
        for (int i = 0; kQRows[q][r][i]; i++) {
            if (r == 2 && i == 0)
                out.push_back({q ? Keyboard::SymPage : Keyboard::Shift, 2, 0, 3});
            out.push_back({kChar + (unsigned char)kQRows[q][r][i], r, (r ? 2 * r - 1 : 0) + 2 * i, 2});
        }
    out.push_back({Keyboard::Delete, 2, 17, 3});
    if (kana)
        out.insert(out.end(), std::begin(kQRow4Kana), std::end(kQRow4Kana));
    else
        out.insert(out.end(), std::begin(kQRow4), std::end(kQRow4));
    return out;
}

bool letter(uint32_t c) { return c >= 'a' && c <= 'z'; }

uint32_t first(const char* s)
{
    const char* end = s + strlen(s);
    return *s ? utf8_next(s, end) : 0;
}

std::string utf8(uint32_t c)
{
    std::string s;
    utf8_put(s, c);
    return s;
}

void border(Canvas& c, Rect t, int bw, uint32_t rgb, int a)
{
    c.blend({t.x0, t.y0, t.x1, t.y0 + bw}, rgb, a);
    c.blend({t.x0, t.y1 - bw, t.x1, t.y1}, rgb, a);
    c.blend({t.x0, t.y0 + bw, t.x0 + bw, t.y1 - bw}, rgb, a);
    c.blend({t.x1 - bw, t.y0 + bw, t.x1, t.y1 - bw}, rgb, a);
}

constexpr int kSlotsMax = 16;
static_assert(sizeof kSlots / sizeof *kSlots <= kSlotsMax, "the letter slots fit the slot buffer");
static_assert(kSlotsMax <= Keyboard::kKeysMax, "every slot fits the key buffer");

int slots_into(bool number, const std::string& extras, Slot* out)
{
    int n = 0;
    if (!number) {
        for (const Slot& s : kSlots)
            out[n++] = s;
        return n;
    }
    int minus = extras.find('-') != std::string::npos, point = extras.find_first_of("./") != std::string::npos;
    const Slot pad[] = {{1, 0, 0, 1}, {2, 1, 0, 1}, {3, 2, 0, 1}, {Keyboard::Delete, 3, 0, 1},
                        {4, 0, 1, 1}, {5, 1, 1, 1}, {6, 2, 1, 1}, {Keyboard::Cancel, 3, 1, 1},
                        {7, 0, 2, 1}, {8, 1, 2, 1}, {9, 2, 2, 1}, {Keyboard::Done, 3, 2, 2}};
    for (const Slot& s : pad)
        out[n++] = s;
    if (minus)
        out[n++] = {Keyboard::Minus, 0, 3, 1};
    out[n++] = {0, minus, 3, 1, 3 - minus - point};
    if (point)
        out[n++] = {Keyboard::Point, 2, 3, 1};
    return n;
}

std::vector<Slot> slots_of(bool number, const std::string& extras)
{
    Slot s[kSlotsMax];
    return std::vector<Slot>(s, s + slots_into(number, extras, s));
}

Rect px_rect(const Keyboard::Key& k) { return {px(k.x), px(k.y), px(k.x + k.w), px(k.y + k.h)}; }

bool inside(const Keyboard::Key& k, fx x, fx y) { return x >= k.x && x < k.x + k.w && y >= k.y && y < k.y + k.h; }

bool centered(Canvas& c, Fonts& f, const TextStyle& ts, const std::string& s, Rect r, uint32_t rgb, int a)
{
    int w = f.width64(ts, s.c_str());
    int base = r.y0 + (r.y1 - r.y0 - f.ascent(ts.px) - f.descent(ts.px)) / 2 + f.ascent(ts.px);
    Rect keep = c.clip();
    c.set_clip(r.intersect(keep));
    bool drawn = f.draw(c, ts, s.c_str(), (r.x0 + r.x1) * 32 - w / 2, base, rgb, a);
    c.set_clip(keep);
    return drawn;
}

constexpr double kFanGrid = 2;

struct FanSeg {
    double ax, ay, bx, by;
};

struct FanBox {
    double x0, y0, x1, y1;
};

struct FanSquare {
    double side, x, y;
};

struct FanArea {
    double w, b, cover;
    const FanBox* cells;
    int n;
};

double dbl(fx v) { return v / 65536.0; }

fx fxd(double v) { return (fx)std::lround(v * 65536.0); }

int cover_rows(const FanSeg& s, double c, int i, int rows)
{
    double xc = (i + 0.5) / kFanGrid, top = rows / kFanGrid;
    auto disk = [&](double cx, double cy) {
        double dx = xc - cx;
        if (dx * dx < c * c)
            top = std::min(top, cy - std::sqrt(c * c - dx * dx));
    };
    disk(s.ax, s.ay);
    disk(s.bx, s.by);
    double dx = s.bx - s.ax, dy = s.by - s.ay, len = std::hypot(dx, dy);
    if (dx != 0) {
        double nx = (dx > 0 ? dy : -dy) / len, ny = -std::fabs(dx) / len, x0 = s.ax + c * nx, x1 = s.bx + c * nx;
        if (xc >= std::min(x0, x1) && xc <= std::max(x0, x1))
            top = std::min(top, s.ay + c * ny + (xc - x0) * dy / dx);
    }
    int n = std::min(rows, (int)std::floor(kFanGrid * top + 0.5));
    double lo = i / kFanGrid - c, hi = (i + 1) / kFanGrid + c, t0 = 0, t1 = 1;
    if (dx != 0) {
        t0 = std::max(0.0, std::min((lo - s.ax) / dx, (hi - s.ax) / dx));
        t1 = std::min(1.0, std::max((lo - s.ax) / dx, (hi - s.ax) / dx));
    } else if (s.ax < lo || s.ax >= hi) {
        t0 = 1;
        t1 = 0;
    }
    if (t0 <= t1)
        n = std::min(n, (int)std::floor(kFanGrid * std::min(s.ay + t0 * dy, s.ay + t1 * dy)));
    return std::max(n, 0);
}

int histo_side(const std::vector<int>& h)
{
    int n = (int)h.size(), best = 0;
    std::vector<int> left(n), st;
    for (int i = 0; i < n; i++) {
        while (!st.empty() && h[st.back()] >= h[i])
            st.pop_back();
        left[i] = st.empty() ? -1 : st.back();
        st.push_back(i);
    }
    st.clear();
    for (int i = n - 1; i >= 0; i--) {
        while (!st.empty() && h[st.back()] >= h[i])
            st.pop_back();
        int right = st.empty() ? n : st.back();
        best = std::max(best, std::min(h[i], right - left[i] - 1));
        st.push_back(i);
    }
    return best;
}

struct FanBest {
    bool on = false;
    double d = 0;
    int y = 0, i = 0;
};

void fan_nearest(const std::vector<int>& h, int r0, int s, double kx, double ky, FanBest& best)
{
    int n = (int)h.size(), head = 0, tail = 0;
    std::vector<int> q(n);
    for (int j = 0; j < n; j++) {
        while (tail > head && h[q[tail - 1]] >= h[j])
            tail--;
        q[tail++] = j;
        int i = j - s + 1;
        if (i < 0)
            continue;
        while (q[head] < i)
            head++;
        int m = h[q[head]];
        if (m < s)
            continue;
        double cx = (i + s / 2.0) / kFanGrid, yt = kFanGrid * ky - s / 2.0;
        for (int y : {(int)std::floor(yt), (int)std::floor(yt) + 1}) {
            int yy = std::clamp(y, r0, r0 + m - s);
            double cy = (yy + s / 2.0) / kFanGrid, d = (cx - kx) * (cx - kx) + (cy - ky) * (cy - ky);
            if (!best.on || d < best.d || (d == best.d && (yy < best.y || (yy == best.y && i < best.i))))
                best = {true, d, yy, i};
        }
    }
}

FanSquare free_square(const FanArea& a, const std::vector<FanSeg>& covers, const FanBox* shut, double kx, double ky)
{
    int gw = (int)std::ceil(a.w * kFanGrid), gh = (int)std::ceil(a.b * kFanGrid);
    double g = dbl(tok::qpGutter);
    std::vector<int> rows(gw, gh), top(gw), low(gw);
    std::vector<uint8_t> boxed(gw, 0);
    for (int i = 0; i < gw; i++)
        for (const FanSeg& s : covers)
            rows[i] = std::min(rows[i], cover_rows(s, a.cover, i, gh));
    if (shut)
        for (int i = std::max(0, (int)(kFanGrid * shut->x0)); i <= std::min(gw - 1, (int)(kFanGrid * shut->x1)); i++)
            rows[i] = 0;
    int b0 = gh, b1 = gh;
    for (int k = 0; k < a.n; k++) {
        const FanBox& c = a.cells[k];
        b0 = (int)(kFanGrid * (c.y0 - g));
        b1 = (int)(kFanGrid * (c.y1 + g));
        for (int i = std::max(0, (int)(kFanGrid * (c.x0 - g))); i <= std::min(gw - 1, (int)(kFanGrid * (c.x1 + g)));
             i++)
            boxed[i] = 1;
    }
    b0 = std::max(b0, 0);
    for (int i = 0; i < gw; i++) {
        top[i] = boxed[i] ? std::min(rows[i], b0) : rows[i];
        low[i] = std::max(0, rows[i] - b1 - 1);
    }
    int s = std::min(std::max(histo_side(top), histo_side(low)), (int)(kFanGrid * (2 * dbl(tok::kb_keyW) + g)));
    FanBest best;
    if (s > 0) {
        fan_nearest(top, 0, s, kx, ky, best);
        fan_nearest(low, b1 + 1, s, kx, ky, best);
    }
    if (!best.on)
        return {0, kx, ky};
    return {s / kFanGrid, (best.i + s / 2.0) / kFanGrid, (best.y + s / 2.0) / kFanGrid};
}

bool finger_on(double x, double y, const FanSquare& q, double b)
{
    double c = dbl(tok::kb_coverHalf + tok::qpGutter), h = q.side / 2, e = 1e-6;
    double x0 = q.x - h, y0 = q.y - h, x1 = q.x + h, y1 = q.y + h;
    double nx = std::clamp(x, x0, x1), ny = std::clamp(y, y0, y1);
    if ((x - nx) * (x - nx) + (y - ny) * (y - ny) < c * c - e)
        return true;
    return x0 < x + c - e && x - c < x1 - e && y0 < b + dbl(tok::qpGutter) - e && y < y1 - e;
}

KbFan::Place place_of(const FanSquare& q) { return {fxd(q.x), fxd(q.y), fxd(q.side)}; }

double fan_row(double kx, double ky, int n, double w, double* xs)
{
    double hh = dbl(tok::kb_fieldH) / 2, reach = dbl(tok::kb_coverHalf + tok::qpGutter) + hh;
    for (int i = 0; i < n; i++)
        xs[i] = kx + (i - (n - 1) / 2.0) * reach;
    double slide = n ? std::max(0.0, hh - xs[0]) - std::max(0.0, xs[n - 1] - (w - hh)) : 0;
    for (int i = 0; i < n; i++)
        xs[i] += slide;
    return std::max(ky - reach, hh);
}

}

KbDir kb_dir(fx dx, fx dy)
{
    int64_t x = dx, y = dy, slop = std_u(tok::touchSlop);
    if (x * x + y * y <= slop * slop)
        return KbDir::Tap;
    if (axis_of(x, y) == Axis::Horizontal)
        return x < 0 ? KbDir::Left : KbDir::Right;
    return y < 0 ? KbDir::Up : KbDir::Down;
}

uint32_t kb_char(int page, int digit, KbDir d)
{
    if (digit < 0 || digit > 9)
        return 0;
    if (page == KbKana)
        return first(kKana[digit][(size_t)d]);
    if (d == KbDir::Down)
        return (uint32_t)('0' + digit);
    const char* s = page == KbSymbols ? kSymbols[digit] : kLetters[digit];
    if (!*s)
        return d == KbDir::Tap ? (uint32_t)('0' + digit) : 0;
    size_t i = (size_t)d;
    return i < strlen(s) ? (uint32_t)(unsigned char)s[i] : 0;
}

bool kb_find(uint32_t c, int& page, int& digit, KbDir& d)
{
    if (c >= 'A' && c <= 'Z')
        c = c - 'A' + 'a';
    for (int pg : {KbLetters, KbSymbols, KbKana})
        for (int k = 0; k < 10; k++)
            for (int i = 0; i < 5; i++)
                if (kb_char(pg, k, (KbDir)i) == c) {
                    page = pg;
                    digit = k;
                    d = (KbDir)i;
                    return true;
                }
    return false;
}

uint32_t kb_mark(uint32_t c)
{
    for (const char* m : kMarks) {
        const char* p = m;
        const char* end = m + strlen(m);
        uint32_t head = utf8_next(p, end), cur = head;
        while (cur != c && p < end)
            cur = utf8_next(p, end);
        if (cur == c)
            return p < end ? utf8_next(p, end) : head;
    }
    return c;
}

KbFan kb_fan(fx x, fx y, int n, fx w, fx bottom, bool cover)
{
    KbFan f;
    f.down_x = x;
    f.down_y = y;
    f.n = n = std::clamp(n, 0, 4);
    double kx = dbl(x), ky = dbl(y), hh = dbl(tok::kb_fieldH) / 2;
    double xs[4] = {}, row = fan_row(kx, ky, n, dbl(w), xs);
    FanBox cells[4] = {};
    for (int i = 0; i < n; i++) {
        cells[i] = {xs[i] - hh, row - hh, xs[i] + hh, row + hh};
        f.x[i] = fxd(xs[i]);
    }
    f.row_y = fxd(row);
    FanArea a{dbl(w), dbl(bottom), dbl(tok::kb_coverHalf + tok::qpGutter), cells, n};
    std::vector<FanSeg> covers;
    for (int i = 0; cover && i < n; i++) {
        covers.push_back({kx, ky, xs[i], row});
        if (i + 1 < n)
            covers.push_back({xs[i], row, xs[i + 1], row});
    }
    FanSquare fixed = free_square(a, covers, nullptr, kx, ky);
    f.place[0] = place_of(fixed);
    fx cap = 2 * tok::kb_keyW + tok::qpGutter;
    if (fx_mul(tok::vol_number, fxd(fixed.side)) >= fx_mul(tok::type_overlayNumber_size, cap))
        return f;
    f.place[0] = {};
    FanSquare sides[2] = {};
    bool used[2] = {};
    for (int i = 0; i < n; i++) {
        std::vector<FanSeg> held{{xs[i], row, xs[i], row}};
        FanBox left{xs[i], 0, a.w, a.b}, right{0, 0, xs[i], a.b};
        f.at[i] = free_square(a, held, &left, kx, ky).side > free_square(a, held, &right, kx, ky).side ? 0 : 1;
        used[f.at[i]] = true;
    }
    for (int s = 0; s < 2; s++) {
        if (!used[s])
            continue;
        std::vector<FanSeg> held;
        double edge = s ? 0 : a.w;
        for (int i = 0; i < n; i++)
            if (f.at[i] == s) {
                held.push_back({xs[i], row, xs[i], row});
                edge = s ? std::max(edge, xs[i]) : std::min(edge, xs[i]);
            }
        FanBox shut = s ? FanBox{0, 0, edge, a.b} : FanBox{edge, 0, a.w, a.b};
        sides[s] = free_square(a, held, &shut, kx, ky);
        f.place[s] = place_of(sides[s]);
    }
    bool clear[2] = {used[0] && !finger_on(kx, ky, sides[0], a.b), used[1] && !finger_on(kx, ky, sides[1], a.b)};
    bool any = clear[0] || clear[1];
    double best = -1;
    for (int s = 0; s < 2; s++) {
        double d = std::hypot(sides[s].x - kx, sides[s].y - ky);
        if (used[s] && (clear[s] || !any) && (best < 0 || d < best)) {
            best = d;
            f.home = (int8_t)s;
        }
    }
    return f;
}

void Keyboard::open(KbRequest r)
{
    Scope scope(Fit::Kept, "kbd");
    wipe();
    if (!canvas_set_) {
        canvas_w_ = canvas_w();
        canvas_h_ = canvas_h();
    }
    req_ = std::move(r);
    if (secret_text())
        text_.reserve(req_.max + 4);
    text_ = req_.initial;
    while (text_.size() > req_.max)
        erase();
    refusal_.clear();
    word_.clear();
    open_ = true;
    hidden_ = false;
    page_ = KbLetters;
    shift_ = 0;
    shift_at_ = -1;
    keys_fresh_ = true;
    reorder(kNoKey);
    cancel_touch();
}

void Keyboard::reorder(int code)
{
    qwerty_rows();
    order_.clear();
    if (password())
        order_.push_back(Toggle);
    for (const Key& k : keys())
        order_.push_back(k.code);
    focus_ = password() ? 1 : 0;
    focus_on(code);
}

void Keyboard::close(bool held)
{
    Scope scope(Fit::Kept, "kbd");
    open_ = false;
    cancel_touch();
    fan_px_ = Buffer(1, 1);
    std::vector<uint8_t>().swap(fan_tmp_);
    if (held)
        return;
    if (secret_text())
        wipe();
    req_.target = KbTarget::DevEcho;
}

void Keyboard::clear()
{
    cancel_touch();
    text_.clear();
    edits_++;
}

void Keyboard::wipe()
{
    std::fill(fades_, fades_ + kFades, KeyFade{});
    for (std::string* s : {&text_, &req_.initial})
        wipe_text(*s);
    focus_ = password() ? 1 : 0;
    edits_++;
}

void Keyboard::set_palette(const KbPalette* p)
{
    pal_on_ = p;
    if (p)
        pal_ = *p;
}

void Keyboard::dress(const KbDress* d, int keys)
{
    if (!d && !dress_on_)
        return;
    Scope scope(Fit::Kept, "kbd");
    dress_on_ = d;
    dress_ = d ? *d : KbDress{};
    keys_top_ = keys;
    lift_ = 0;
    set_palette(d ? &d->pal : nullptr);
    set_canvas(d ? fx_div(fx_int(d->w), ppu()) : canvas_w(), canvas_h());
    canvas_set_ = d;
}

int Keyboard::keys_top() const
{
    Scope scope(Fit::Kept, "kbd");
    return qwerty() ? px(bottom_ - tok::kb_qPanelH) : keys_top_;
}

int Keyboard::row_top(int k) const
{
    if (!k)
        return keys_top();
    Scope scope(Fit::Kept, "kbd");
    Grid g = grid();
    return px(g.y + k * (g.kh + tok::qpGutter) - tok::qpGutter / 2);
}

bool Keyboard::row_joined(int k) const
{
    Scope scope(Fit::Kept, "kbd");
    Grid g = grid();
    fx at = g.y + k * (g.kh + tok::qpGutter) - tok::qpGutter / 2;
    std::vector<Key> ks = keys();
    return k > 0 && std::any_of(ks.begin(), ks.end(), [at](const Key& q) { return q.y < at && q.y + q.h > at; });
}

Rect Keyboard::field_rect() const { return dress_on_ ? dress_.row : px_rect(field_key()); }

KbPalette Keyboard::colors() const
{
    return pal_on_ ? pal_
                   : KbPalette{tok::color_bgElevated, tok::color_tile, tok::color_tilePressed, kWhite, kWhite, kWhite,
                               accent(ui_scheme()), kWhite};
}

void Keyboard::set_canvas(fx w, fx h)
{
    canvas_w_ = w;
    canvas_h_ = h;
    bottom_ = h;
    canvas_set_ = true;
    qwerty_rows();
}

void Keyboard::cancel_touch()
{
    Scope scope(Fit::Kept, "kbd");
    commit_pending();
    drop_touch();
    step_ = false;
}

void Keyboard::drop_touch()
{
    fan_ = FanOff;
    fan_code_ = -1;
    close_at_ = -1;
    down_ = kNoKey;
    rep_at_ = -1;
    reps_ = 0;
    hold_ = HoldOff;
    rest_at_ = -1;
}

bool Keyboard::commit_pending()
{
    bool was = pend_code_ >= 0;
    pend_code_ = -1;
    pend_held_ = false;
    pend_until_ = -1;
    return was;
}

template <class F> void Keyboard::each_key(F&& f) const
{
    if (qwerty() && !kana()) {
        for (int i = 0; i < qkeys_n_; i++)
            f(qkeys_[i]);
        return;
    }
    Grid g = grid();
    auto put = [&](const Slot& sl) {
        f(Key{sl.code, g.x + sl.col * (g.kw + tok::qpGutter), g.y + sl.row * (g.kh + tok::qpGutter),
              sl.cols * g.kw + (sl.cols - 1) * tok::qpGutter, sl.rows * g.kh + (sl.rows - 1) * tok::qpGutter});
    };
    if (!number()) {
        for (const Slot& sl : kSlots)
            put(sl);
        return;
    }
    Slot s[kSlotsMax];
    int ns = slots_into(true, req_.extras, s);
    for (int i = 0; i < ns; i++)
        put(s[i]);
}

std::vector<Keyboard::Key> Keyboard::keys() const
{
    Key k[kKeysMax];
    return std::vector<Key>(k, k + keys_into(k, kKeysMax));
}

int Keyboard::keys_into(Key* out, int cap) const
{
    Scope scope(Fit::Kept, "kbd");
    int n = 0;
    each_key([&](const Key& k) {
        if (n < cap)
            out[n++] = k;
    });
    return n;
}

void Keyboard::qwerty_rows()
{
    qkeys_n_ = 0;
    if (!qwerty_on_ || land() || kana())
        return;
    fx gap = tok::qpGutter, top = bottom_ - tok::kb_qPanelH;
    auto x = [&](int h) { return h * (canvas_w_ + gap) / 20; };
    auto y = [&](int r) { return top + r * (tok::kb_qPanelH + gap) / 4; };
    for (const QSlot& s : qwerty_slots(page_, !page_pair()))
        if (qkeys_n_ < kQKeys)
            qkeys_[qkeys_n_++] = {s.code, x(s.at), y(s.row), x(s.at + s.span) - gap - x(s.at),
                                  y(s.row + 1) - gap - y(s.row)};
}

Keyboard::Grid Keyboard::land_grid(fx bottom) const
{
    fx k = (bottom - 2 * tok::edge - 3 * tok::qpGutter) / 4;
    return {canvas_w_ - tok::edge - 4 * k - 3 * tok::qpGutter, tok::edge, k, k};
}

Keyboard::Grid Keyboard::grid() const
{
    if (land())
        return land_grid(bottom_);
    if (qwerty())
        return {0, bottom_ - tok::kb_qPanelH, (canvas_w_ - 3 * tok::qpGutter) / 4,
                (tok::kb_qPanelH + tok::qpGutter) / 4 - tok::qpGutter};
    if (dress_on_) {
        fx top = fx_div(fx_int(keys_top_), ppu()) + tok::kb_top - tok::kb_fieldTop - tok::kb_fieldH;
        const Rect& r = dress_.row;
        return {fx_div(fx_int(r.x0), ppu()), top, (fx_div(fx_int(r.x1 - r.x0), ppu()) - 3 * tok::qpGutter) / 4,
                std::min<fx>(tok::kb_keyH, (bottom_ - tok::edge - top - 3 * tok::qpGutter) / 4)};
    }
    return {tok::edge, tok::kb_top - lift_, tok::kb_keyW,
            std::min<fx>(tok::kb_keyH, (bottom_ + lift_ - tok::edge - tok::kb_top - 3 * tok::qpGutter) / 4)};
}

Keyboard::Key Keyboard::field_key() const
{
    if (dress_on_) {
        const Rect& r = dress_.row;
        auto u = [](int px) { return fx_div(fx_int(px), ppu()); };
        return {kNoKey, u(r.x0), u(r.y0), u(r.x1 - r.x0), u(r.y1 - r.y0)};
    }
    if (land())
        return {kNoKey, tok::edge, tok::kb_fieldTop,
                land_grid(canvas_h_).x - (tok::kb_top - tok::kb_fieldTop - tok::kb_fieldH) - tok::edge, tok::kb_fieldH};
    return {kNoKey, tok::edge, tok::kb_fieldTop - lift_, canvas_w_ - 2 * tok::edge, tok::kb_fieldH};
}

Keyboard::Key Keyboard::toggle_key() const
{
    Key f = field_key();
    fx w = land() ? tok::kb_toggleLandW : tok::kb_keyW;
    return {Toggle, f.x + f.w - w, f.y, w, f.h};
}

bool Keyboard::center(int code, fx& x, fx& y) const
{
    Scope scope(Fit::Kept, "kbd");
    std::vector<Key> ks = keys();
    if (code == Toggle && password())
        ks.push_back(toggle_key());
    for (const Key& k : ks)
        if (k.code == code) {
            x = k.x + k.w / 2;
            y = k.y + k.h / 2;
            return true;
        }
    return false;
}

bool Keyboard::key_of(uint32_t c, int& page, int& code, KbDir& d) const
{
    if (!qwerty())
        return kb_find(c, page, code, d);
    uint32_t low = c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c;
    d = KbDir::Tap;
    for (int pg : {KbLetters, KbSymbols, KbSymbols2})
        for (const char* row : kQRows[qwerty_set(pg)])
            if (low > ' ' && low < 0x7F && strchr(row, (int)low)) {
                page = pg;
                code = kChar + (int)low;
                return true;
            }
    return kb_find(c, page, code, d) && page == KbKana;
}

int Keyboard::page_key(int from, int to, int& next) const
{
    bool q = qwerty();
    if (q && from == KbLetters && to == KbKana) {
        next = KbKana;
        return Kana;
    }
    if (q && from != KbLetters && from != KbKana && to != KbLetters && to != KbKana) {
        next = to;
        return SymPage;
    }
    next = qwerty() || page_pair() ? (from == KbLetters ? KbSymbols : KbLetters) : (from + 1) % 3;
    return Symbols;
}

bool Keyboard::focus_on(int code)
{
    Scope scope(Fit::Kept, "kbd");
    for (size_t i = 0; i < order_.size(); i++)
        if (order_[i] == code) {
            focus_ = (int)i;
            return true;
        }
    return false;
}

int Keyboard::hit(fx x, fx y) const
{
    fx m = qwerty() ? tok::qpGutter / 2 : 0;
    auto cell = [&](const Key& k) { return inside({k.code, k.x - m, k.y - m, k.w + 2 * m, k.h + 2 * m}, x, y); };
    if (qwerty() && !kana()) {
        for (int i = 0; i < qkeys_n_; i++)
            if (cell(qkeys_[i]))
                return qkeys_[i].code;
    } else {
        Key ks[kKeysMax];
        int n = keys_into(ks, kKeysMax);
        for (int i = 0; i < n; i++)
            if (cell(ks[i]))
                return ks[i].code;
    }
    if (password() && inside(toggle_key(), x, y))
        return Toggle;
    return kNoKey;
}

void Keyboard::type(uint32_t c)
{
    if (text_.size() + utf8(c).size() > req_.max)
        return;
    if (number()) {
        size_t dot = text_.find('.');
        if (c == '-' ? !text_.empty()
                     : c == '/' ? text_.find('/') != std::string::npos
                     : c == '.' ? dot != std::string::npos
                                : dot != std::string::npos && (int)(text_.size() - dot - 1) >= req_.decimals)
            return;
    }
    bool l = letter(c);
    if (shift_ && l)
        c = c - 'a' + 'A';
    if (shift_ == 1 && l)
        shift_ = 0;
    text_ += utf8(c);
    edits_++;
}

bool Keyboard::mark(bool kanas)
{
    const char* p = text_.data();
    const char* end = p + text_.size();
    size_t at = 0, base_at = 0;
    uint32_t last = 0, base = 0;
    while (p < end) {
        base_at = at;
        base = last;
        at = (size_t)(p - text_.data());
        last = utf8_next(p, end);
    }
    if (uint32_t form = kanas ? kana_voiced(base, last) : 0) {
        at = base_at;
        last = form;
    }
    uint32_t to = kanas ? kb_mark(last) : last;
    if (to == last && accents_on_)
        to = next_form(last);
    if (text_.empty() || to == last || at + utf8(to).size() > req_.max)
        return false;
    text_.resize(at);
    utf8_put(text_, to);
    edits_++;
    return true;
}

void Keyboard::erase()
{
    bool more = true;
    while (more && !text_.empty()) {
        size_t at = text_.size() - 1;
        while (at > 0 && ((unsigned char)text_[at] & 0xC0) == 0x80)
            at--;
        const char* p = text_.data() + at;
        more = bidi_mark(utf8_next(p, text_.data() + text_.size()));
        text_.resize(at);
    }
    edits_++;
}

const KbFan& Keyboard::layout_for(int code, fx x, fx y, bool cover)
{
    FanCache& c = cache_[page_][code];
    if (c.on && c.lay.down_x == x && c.lay.down_y == y && c.w == canvas_w_ && c.b == bottom_ && c.cover == cover)
        return c.lay;
    KbDir dirs[4];
    int n = 0;
    for (KbDir d : {KbDir::Left, KbDir::Up, KbDir::Right, KbDir::Down})
        if (kb_char(page_, code, d))
            dirs[n++] = d;
    c.lay = kb_fan(x, y, n, canvas_w_, bottom_, cover);
    std::copy(dirs, dirs + n, c.lay.dir);
    c.w = canvas_w_;
    c.b = bottom_;
    c.cover = cover;
    c.on = true;
    return c.lay;
}

void Keyboard::prepare_fan(int code, fx x, fx y, bool cover)
{
    KbFan lay = layout_for(code, x, y, cover);
    auto cased = [&](uint32_t c) { return shift_ && letter(c) ? c - 'a' + 'A' : c; };
    uint32_t ch[4] = {}, tap = cased(kb_char(page_, code, KbDir::Tap));
    for (int i = 0; i < lay.n; i++)
        ch[i] = cased(kb_char(page_, code, lay.dir[i]));
    bool ringed = fan_ringed();
    bool same = fan_serial_ && !prep_forms_ && cover == prep_cover_ && ringed == prep_ring_ && tap == fan_tap_ &&
                lay.n == lay_.n && lay.place[lay.home].side == lay_.place[lay_.home].side;
    for (int i = 0; same && i < lay.n; i++)
        same = ch[i] == fan_ch_[i] && lay.place[lay.at[i]].side == lay_.place[lay_.at[i]].side;
    lay_ = lay;
    std::copy(ch, ch + 4, fan_ch_);
    fan_tap_ = tap;
    fan_code_ = code;
    prep_cover_ = cover;
    prep_ring_ = ringed;
    prep_forms_ = false;
    if (!same)
        fan_serial_++;
}

void Keyboard::open_fan(Fan by, int64_t now)
{
    fan_ = by;
    knob_ = by == FanKnob;
    pick_ = -1;
    tilt_ = {};
    fan_at_ = now;
    pop_at_ = knob_ ? now : -1;
    close_at_ = -1;
}

int Keyboard::near_pick(fx x, fx y) const
{
    auto d2 = [&](fx ax, fx ay) {
        int64_t dx = x - ax, dy = y - ay;
        return dx * dx + dy * dy;
    };
    int best = -1;
    int64_t near = d2(lay_.down_x, lay_.down_y), reach = tok::kb_coverHalf + tok::qpGutter + tok::kb_fieldH / 2;
    for (int i = 0; i < lay_.n; i++)
        if (int64_t r = d2(lay_.x[i], lay_.row_y); r < near) {
            best = i;
            near = r;
        }
    return near > reach * reach ? -1 : best;
}

void Keyboard::pose_at(int64_t now, double& rx, double& ry) const
{
    fx q = 0;
    if (tilt_.at >= 0 && tilt_.in)
        q = curve(Curve::EaseOut,
                  progress(now - tilt_.at + ms(tok::motion_volumeTiltInLead), ms(tok::motion_volumeTiltIn)));
    else if (tilt_.at >= 0)
        q = progress(now - tilt_.at, ms(tok::motion_volumeTiltReturn));
    rx = tilt_.rx0 + (tilt_.rx1 - tilt_.rx0) * dbl(q);
    ry = tilt_.ry0 + (tilt_.ry1 - tilt_.ry0) * dbl(q);
}

bool Keyboard::set_pick(int i, int64_t now)
{
    if (i == pick_)
        return false;
    Tilt t;
    pose_at(now, t.rx0, t.ry0);
    t.at = now;
    t.in = i >= 0;
    if (t.in) {
        TiltPose p = plate_pose((double)(lay_.x[i] - lay_.down_x), (double)(lay_.row_y - lay_.down_y),
                                tok::vol_tiltReach, dbl(tok::vol_tilt));
        t.rx1 = p.rx;
        t.ry1 = p.ry;
    }
    if (t.in || knob_)
        pop_at_ = now;
    tilt_ = t;
    pick_ = i;
    return true;
}

bool Keyboard::closing(int64_t now) const
{
    int scrim = ms(tok::motion_volumeTouchScrim) - ms(tok::motion_volumeTouchScrimLead);
    return !fan() && close_at_ >= 0 && now < close_at_ + std::max(ms(tok::motion_volumeTouchClose), scrim);
}

KbFanLook Keyboard::fan_look(int64_t now) const
{
    KbFanLook l;
    if (forms_up(now)) {
        bool shut = hold_ == HoldShut;
        int64_t e = (shut ? shut_at_ : now) - forms_at_ + ms(tok::motion_volumeGroupLead);
        l.on = l.forms = true;
        l.k = curve(Curve::PowOut17, progress(e, ms(tok::motion_volumeGroup)));
        l.size = tok::motion_volumeGroupScale + fx_mul(kOne - tok::motion_volumeGroupScale, l.k);
        l.ground = shut ? kOne - progress(now - shut_at_, ms(tok::motion_volumeTouchClose)) : kOne;
        l.parts = fx_mul(curve(Curve::CubicOut, progress(e, ms(tok::motion_volumeGroupFade))), l.ground);
        l.pick = form_;
        l.rest = !fan_moving(now);
        return l;
    }
    bool shut = closing(now);
    if (!fan() && !shut)
        return l;
    int64_t e = now - fan_at_ + ms(tok::motion_volumeGroupLead);
    l.on = true;
    l.k = curve(Curve::PowOut17, progress(e, ms(tok::motion_volumeGroup)));
    l.size = tok::motion_volumeGroupScale + fx_mul(kOne - tok::motion_volumeGroupScale, l.k);
    l.parts = curve(Curve::CubicOut, progress(e, ms(tok::motion_volumeGroupFade)));
    l.ground = kOne;
    l.pick = pick_;
    l.place = pick_ >= 0 ? lay_.at[pick_] : lay_.home;
    fx pop = curve(Curve::BezierPop, progress(now - pop_at_, ms(tok::motion_toggle)));
    l.tap = knob_ && pick_ < 0;
    l.pop = pick_ < 0 && !l.tap ? kOne : tok::motion_toggleScale + fx_mul(kOne - tok::motion_toggleScale, pop);
    pose_at(shut ? close_at_ : now, l.rx, l.ry);
    l.rest = !fan_moving(now);
    if (shut) {
        int64_t c = now - close_at_, lead = ms(tok::motion_volumeTouchScrimLead);
        l.parts = fx_mul(l.parts, kOne - progress(c, ms(tok::motion_volumeTouchClose)));
        l.ground = kOne - curve(Curve::EaseOut, progress(c + lead, ms(tok::motion_volumeTouchScrim)));
        if (close_blank_) {
            l.pick = -1;
            l.tap = false;
        }
    }
    return l;
}

bool Keyboard::fan_moving(int64_t now) const
{
    if (forms_up(now))
        return hold_ == HoldShut || now - forms_at_ + ms(tok::motion_volumeGroupLead) <
                                        std::max(ms(tok::motion_volumeGroup), ms(tok::motion_volumeGroupFade));
    if (closing(now))
        return true;
    if (!fan())
        return false;
    int64_t e = now - fan_at_ + ms(tok::motion_volumeGroupLead);
    int tilt = tilt_.in ? ms(tok::motion_volumeTiltIn) - ms(tok::motion_volumeTiltInLead)
                        : ms(tok::motion_volumeTiltReturn);
    bool pop = (pick_ >= 0 || knob_) && now - pop_at_ < ms(tok::motion_toggle);
    return e < std::max(ms(tok::motion_volumeGroup), ms(tok::motion_volumeGroupFade)) ||
           (tilt_.at >= 0 && now - tilt_.at < tilt) || pop;
}

Keyboard::Act Keyboard::end_fan(bool typed, int64_t now)
{
    KbDir d = pick_ >= 0 && pick_ < lay_.n ? lay_.dir[pick_] : KbDir::Tap;
    uint32_t c = typed && (pick_ >= 0 || knob_) ? kb_char(page_, fan_code_, d) : 0;
    close_at_ = fan() && now > fan_at_ ? now : -1;
    close_blank_ = !typed;
    fan_ = FanOff;
    if (c)
        type(c);
    return Act::Redraw;
}

Keyboard::Act Keyboard::step_fan(int d, int64_t now)
{
    int n = lay_.n + 1;
    set_pick((pick_ + 1 + d % n + n) % n - 1, now);
    return Act::Redraw;
}

void Keyboard::cycle(int code, int64_t now)
{
    if (pend_code_ == code && pend_held_) {
        KbDir d = pend_d_;
        for (int n = 0; n < 5; n++) {
            d = (KbDir)(((int)d + 1) % 5);
            if (kb_char(page_, code, d))
                break;
        }
        uint32_t c = kb_char(page_, code, d);
        size_t was = utf8(kb_char(page_, code, pend_d_)).size();
        if (c && text_.size() - was + utf8(c).size() <= req_.max) {
            erase();
            text_ += utf8(pend_upper_ && letter(c) ? c - 'a' + 'A' : c);
            pend_d_ = d;
        }
        pend_held_ = false;
        pend_until_ = now + ms(tok::input_knobDoubleMs);
        return;
    }
    commit_pending();
    uint32_t c = kb_char(page_, code, KbDir::Tap);
    bool upper = shift_ && letter(c);
    size_t was = text_.size();
    type(c);
    if (text_.size() == was)
        return;
    pend_code_ = code;
    pend_d_ = KbDir::Tap;
    pend_upper_ = upper;
    pend_until_ = now + ms(tok::input_knobDoubleMs);
}

bool Keyboard::fan_point(int code, KbDir d, fx& x, fx& y) const
{
    Scope scope(Fit::Kept, "kbd");
    if (!center(code, x, y))
        return false;
    if (code < 0 || code > 9 || number() || d == KbDir::Tap)
        return d == KbDir::Tap;
    int n = 0, at = -1;
    for (KbDir k : {KbDir::Left, KbDir::Up, KbDir::Right, KbDir::Down})
        if (kb_char(page_, code, k)) {
            if (k == d)
                at = n;
            n++;
        }
    if (at < 0)
        return false;
    KbFan f = kb_fan(x, y, n, canvas_w_, bottom_, true);
    x = f.x[at];
    y = f.row_y;
    return true;
}

Keyboard::Act Keyboard::press(int code, int64_t now)
{
    switch (code) {
    case Shift:
        if (kana()) {
            mark(true);
            return Act::Redraw;
        }
        if (shift_ == 0) {
            shift_ = 1;
            shift_at_ = now;
        } else if (shift_ == 1 && shift_at_ >= 0 && now - shift_at_ <= ms(tok::input_knobDoubleMs)) {
            shift_ = 2;
        } else {
            shift_ = 0;
        }
        return Act::Redraw;
    case Symbols:
        if (qwerty()) {
            int from = page_;
            page_ = page_ == KbLetters ? KbSymbols : KbLetters;
            reorder(from == KbKana ? Kana : Symbols);
            return Act::Redraw;
        }
        page_ = page_pair() ? (page_ == KbLetters ? KbSymbols : KbLetters) : (page_ + 1) % 3;
        return Act::Redraw;
    case SymPage:
        page_ = page_ == KbSymbols ? KbSymbols2 : KbSymbols;
        reorder(SymPage);
        return Act::Redraw;
    case Kana:
        page_ = KbKana;
        reorder(Symbols);
        return Act::Redraw;
    case Delete:
        erase();
        return Act::Redraw;
    case Space:
        type(' ');
        return Act::Redraw;
    case Toggle:
        hidden_ = !hidden_;
        return Act::Redraw;
    case Minus:
        type('-');
        return Act::Redraw;
    case Point:
        type(slash() ? '/' : '.');
        return Act::Redraw;
    case Cancel:
        return Act::Back;
    case Done:
        if (!ready() && !live_done_)
            return Act::None;
        if (req_.validate) {
            refusal_ = req_.validate(text_);
            if (!refusal_.empty())
                return Act::Refused;
        }
        if (!ready()) {
            refusal_ = std::to_string(req_.min) + " to " + std::to_string(req_.max) + " characters";
            return Act::Refused;
        }
        return Act::Done;
    default:
        if (number() && code >= 0 && code <= 9) {
            type((uint32_t)('0' + code));
            return Act::Redraw;
        }
        if (code >= kChar) {
            type((uint32_t)(code - kChar));
            return Act::Redraw;
        }
        return Act::None;
    }
}

Keyboard::Act Keyboard::event(const Event& in, int64_t now)
{
    Scope scope(Fit::Kept, "kbd");
    Event e = scoped(in);
    bool knob = e.kind == Ev::KnobCw || e.kind == Ev::KnobCcw || e.kind == Ev::KnobSelect || e.kind == Ev::KnobDouble;
    if (knob && hold_ == HoldOpen) {
        drop_touch();
        return Act::Redraw;
    }
    if (knob)
        hold_stop();
    if (knob && fan_ == FanTouch)
        return Act::None;
    bool was = knob && commit_pending();
    was = (knob && std::exchange(step_, false)) || was;
    driven_ = driven_ || knob;
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw: {
        int d = e.kind == Ev::KnobCw ? 1 : -1;
        if (fan_ == FanKnob)
            return step_fan(d, now);
        int to = std::clamp(focus_ + d, 0, (int)order_.size() - 1);
        if (to == focus_)
            return was ? Act::Redraw : Act::None;
        focus_ = to;
        return Act::Redraw;
    }
    case Ev::KnobSelect: {
        Act a = accept(now);
        return a == Act::None && was ? Act::Redraw : a;
    }
    case Ev::KnobDouble:
        if (fan_ == FanKnob)
            return end_fan(true, now);
        return Act::Back;
    case Ev::TouchDown: {
        int code = hit(e.x, e.y);
        bool same = pend_code_ >= 0 && code == pend_code_ && now <= pend_until_;
        bool left = !same && commit_pending();
        drop_touch();
        left = (code != Shift && std::exchange(step_, false)) || left;
        driven_ = false;
        down_ = code;
        down_x_ = last_x_ = e.x;
        down_y_ = last_y_ = e.y;
        rest_at_ = hold_key(code) || (code == Shift && step_page()) ? now : -1;
        fade_in(code, now);
        if (down_ >= 0)
            focus_on(down_);
        if (down_ >= 0 && down_ <= 9 && !number()) {
            fan_ = FanArmed;
            prepare_fan(down_, e.x, e.y, true);
            pend_held_ = same;
        } else if (down_ == Delete) {
            rep_at_ = now + ms(tok::input_keyHoldMs);
        }
        return down_ >= 0 || left ? Act::Redraw : Act::None;
    }
    case Ev::TouchMove: {
        last_x_ = e.x;
        last_y_ = e.y;
        if (hold_ == HoldOpen) {
            int to = form_at(e.x, e.y);
            return std::exchange(form_, to) != to ? Act::Redraw : Act::None;
        }
        bool off = kb_dir(e.x - down_x_, e.y - down_y_) != KbDir::Tap;
        if (down_ == Shift && off)
            rest_at_ = -1;
        if (down_ == Delete && off)
            rep_at_ = -1;
        if (down_ >= kChar || down_ == kSlid) {
            int code = hit(e.x, e.y), to = code >= kChar ? code : kSlid;
            if (to == down_)
                return Act::None;
            down_ = to;
            hold_ = HoldOff;
            rest_at_ = hold_key(to) ? now : -1;
            fade_in(to, now);
            focus_on(to);
            return Act::Redraw;
        }
        if (fan_ == FanArmed && off) {
            commit_pending();
            open_fan(FanTouch, now);
            set_pick(near_pick(e.x, e.y), now);
            return Act::Redraw;
        }
        if (fan_ != FanTouch)
            return Act::None;
        return set_pick(near_pick(e.x, e.y), now) ? Act::Redraw : Act::None;
    }
    case Ev::TouchUp: {
        int code = down_;
        bool tap = kb_dir(e.x - down_x_, e.y - down_y_) == KbDir::Tap;
        bool repeated = reps_ > 0;
        Fan held = fan_;
        if (hold_ == HoldOpen) {
            form_ = form_at(e.x, e.y);
            type_form();
            hold_ = HoldShut;
            shut_at_ = now;
        } else {
            hold_ = HoldOff;
        }
        rest_at_ = -1;
        down_ = kNoKey;
        rep_at_ = -1;
        reps_ = 0;
        if (hold_ == HoldShut)
            return Act::Redraw;
        if (held == FanArmed && !tap) {
            commit_pending();
            open_fan(FanTouch, now);
            held = FanTouch;
        }
        if (held == FanTouch) {
            set_pick(near_pick(e.x, e.y), now);
            return end_fan(true, now);
        }
        if (held == FanArmed) {
            fan_ = FanOff;
            fan_code_ = -1;
            cycle(code, now);
            return Act::Redraw;
        }
        if (code < 0)
            return Act::None;
        if ((!tap && code < kChar) || repeated)
            return Act::Redraw;
        if (code == Shift && step_) {
            mark(false);
            return Act::Redraw;
        }
        Act a = press(code, now);
        return a == Act::None ? Act::Redraw : a;
    }
    default:
        return Act::None;
    }
}

Keyboard::Act Keyboard::accept(int64_t now)
{
    if (fan_ == FanKnob)
        return end_fan(true, now);
    int code = focus_code();
    fx x = 0, y = 0;
    if (code >= 0 && code <= 9 && !number() && center(code, x, y)) {
        prepare_fan(code, x, y, false);
        open_fan(FanKnob, now);
        return Act::Redraw;
    }
    if (code == Shift && kana()) {
        mark(true);
        return Act::Redraw;
    }
    if (code == Shift) {
        shift_ = (shift_ + 1) % 3;
        return Act::Redraw;
    }
    return press(code, now);
}

Keyboard::Act Keyboard::pad(KbPad k, bool repeat, int64_t now)
{
    Scope scope(Fit::Kept, "kbd");
    if (!open_ || fan_ == FanTouch)
        return Act::None;
    if (hold_ == HoldOpen) {
        drop_touch();
        return Act::Redraw;
    }
    hold_stop();
    driven_ = true;
    bool dir = k == KbPad::Up || k == KbPad::Down || k == KbPad::Left || k == KbPad::Right;
    bool ended = std::exchange(step_, false);
    Act was = commit_pending() || ended ? Act::Redraw : Act::None;
    if (fan()) {
        if (repeat)
            return was;
        if (k == KbPad::Left || k == KbPad::Right)
            return step_fan(k == KbPad::Right ? 1 : -1, now);
        if (k == KbPad::Accept || k == KbPad::Back)
            return end_fan(k == KbPad::Accept, now);
        return was;
    }
    Act a = Act::Back;
    if (dir)
        a = step_focus(k);
    else if (repeat && k != KbPad::Context)
        a = Act::None;
    else if (k == KbPad::Accept)
        a = accept(now);
    else if (k == KbPad::Context)
        a = press(Delete, now);
    else if (k == KbPad::Start)
        a = press(Done, now);
    return a == Act::None ? was : a;
}

Keyboard::Act Keyboard::qwerty_step(KbPad k)
{
    int code = focus_code();
    Key at = toggle_key();
    for (int i = 0; i < qkeys_n_; i++)
        if (qkeys_[i].code == code)
            at = qkeys_[i];
    if (at.code != code || (code == Toggle && k != KbPad::Down))
        return Act::None;
    bool up = k == KbPad::Up, down = k == KbPad::Down;
    fx row = at.y, ax = at.x + at.w / 2;
    for (int i = 0; i < qkeys_n_; i++) {
        fx y = qkeys_[i].y;
        if ((up && y < at.y && (row == at.y || y > row)) || (down && y > at.y && (row == at.y || y < row)))
            row = y;
    }
    if (row == at.y && (up || down))
        return up && password() && focus_on(Toggle) ? Act::Redraw : Act::None;
    int to = -1;
    fx near = 0;
    for (int i = 0; i < qkeys_n_; i++) {
        const Key& q = qkeys_[i];
        fx d = std::max(q.x + q.w / 2 - ax, ax - q.x - q.w / 2);
        bool take = k == KbPad::Left    ? q.x < at.x && (to < 0 || q.x > qkeys_[to].x)
                    : k == KbPad::Right ? q.x > at.x && (to < 0 || q.x < qkeys_[to].x)
                                        : to < 0 || d < near;
        if (q.y == row && q.code != code && take) {
            to = i;
            near = d;
        }
    }
    return to >= 0 && focus_on(qkeys_[to].code) ? Act::Redraw : Act::None;
}

Keyboard::Act Keyboard::step_focus(KbPad k)
{
    if (qwerty() && !kana())
        return qwerty_step(k);
    int code = focus_code();
    if (code == Toggle) {
        int to = land() ? (k == KbPad::Right || k == KbPad::Down ? 1 : kNoKey) : (k == KbPad::Down ? Delete : kNoKey);
        return to != kNoKey && focus_on(to) ? Act::Redraw : Act::None;
    }
    std::vector<Slot> slots = slots_of(number(), req_.extras);
    const Slot* at = nullptr;
    for (const Slot& sl : slots)
        if (sl.code == code)
            at = &sl;
    if (!at)
        return Act::None;
    int col = k == KbPad::Left ? at->col - 1 : k == KbPad::Right ? at->col + at->cols : at->col;
    int row = k == KbPad::Up ? at->row - 1 : k == KbPad::Down ? at->row + at->rows : at->row;
    for (const Slot& sl : slots)
        if (col >= sl.col && col < sl.col + sl.cols && row >= sl.row && row < sl.row + sl.rows)
            return focus_on(sl.code) ? Act::Redraw : Act::None;
    bool stop = password() && (land() ? k == KbPad::Left && code == 1 : k == KbPad::Up && code == Delete);
    return stop && focus_on(Toggle) ? Act::Redraw : Act::None;
}

bool Keyboard::tick(int64_t now, bool whole)
{
    Scope scope(Fit::Kept, "kbd");
    int code = focus_code();
    fx x = 0, y = 0;
    if (open_ && driven_ && down_ == kNoKey && fan_ == FanOff && !closing(now) && code >= 0 && code <= 9 &&
        !number() && center(code, x, y))
        prepare_fan(code, x, y, false);
    bool due = pend_code_ >= 0 && !pend_held_ && now >= pend_until_ && commit_pending();
    due = hold_tick(now, whole) || due;
    if (rep_at_ < 0 || now < rep_at_)
        return due;
    bool had = !text_.empty();
    erase();
    reps_++;
    rep_at_ = now + ms(tok::input_volumeRepeatMs);
    return had || due;
}

std::string Keyboard::label(int code) const
{
    char b[kLabelMax];
    size_t n = label_into(code, b, sizeof b);
    return std::string(b, n);
}

const std::string* Keyboard::dress_word(int code) const
{
    if (!dress_on_)
        return nullptr;
    return code == Delete             ? &dress_.del
           : code == Cancel           ? &dress_.cancel
           : code == Done             ? &dress_.done
           : code == Space            ? &dress_.space
           : code == Shift && !kana() ? &dress_.shift
                                      : nullptr;
}

size_t Keyboard::label_into(int code, char* out, size_t cap) const
{
    size_t n = 0;
    auto put = [&](char ch) {
        if (n + 1 < cap)
            out[n++] = ch;
    };
    auto add = [&](const char* s) {
        while (*s)
            put(*s++);
    };
    if (const std::string* word = dress_word(code)) {
        add(word->c_str());
    } else if (code >= 0 && code <= 9 && number()) {
        put((char)('0' + code));
    } else if (code >= 0 && code <= 9 && kana()) {
        add(kKana[code][0]);
    } else if (code >= 0 && code <= 9) {
        bool spaced = symbols() || code <= 1;
        for (const char* s = symbols() ? kSymbols[code] : kLetters[code]; *s; s++) {
            if (spaced && n)
                put(' ');
            put(shift_ && !symbols() && letter((unsigned char)*s) ? (char)(*s - 'a' + 'A') : *s);
        }
    } else if (code >= kChar) {
        uint32_t c = (uint32_t)(code - kChar);
        put((char)(shift_ && letter(c) ? c - 'a' + 'A' : c));
    } else if (code == Kana) {
        add("かな");
    } else if (code == SymPage) {
        add(page_ == KbSymbols ? "#+=" : "123");
    } else if (code == Symbols && qwerty()) {
        add(page_ == KbLetters ? "123" : "abc");
    } else if (code == Shift) {
        add(kana() ? "゛゜小" : step_ ? "á" : shift_ ? "SHIFT" : "shift");
    } else if (code == Symbols) {
        add(page_ == KbLetters ? (page_pair() ? "#+=" : "かな") : page_ == KbKana ? "#+=" : "abc");
    } else {
        add(code == Delete  ? "delete"
            : code == Space ? "space"
            : code == Done  ? "done"
            : code == Minus ? "-"
            : code == Point ? (slash() ? "/" : ".")
                            : "cancel");
    }
    if (cap)
        out[n] = 0;
    return n;
}

void Keyboard::draw_key(Canvas& c, Fonts& f, const Key& k, bool bare)
{
    Rect r = px_rect(k);
    KbPalette p = colors();
    bool locked = k.code == Shift && shift_ == 2 && !kana() && !step_, forms = k.code == Shift && !step_ && step_page();
    int lit = locked ? 100 : dress_.fade ? fade_of(k.code) : down_ == k.code ? 100 : 0;
    uint32_t ground = style::mix(p.key_pressed, lit, p.key), ink = p.key_text;
    c.fill(r, ground);
    if (bare)
        return;
    if (dress_on_ && dress_.ink)
        ink = dress_.ink(p.key_text, p.pick_text, fx_int(lit) / 100, ground);
    bool word = qwerty() && k.code >= Shift && k.code < kChar;
    TextStyle ls = word ? role::listCount.style() : role::listPrimary.style();
    if (!word || dress_word(k.code))
        ls.tcase = Case::Mixed;
    if (locked)
        accent_bold(ls);
    int a = alpha256(tok::alpha_full);
    bool inert = k.code == Done && !ready() && !live_done_;
    std::string s = label(k.code);
    if (!s.empty())
        centered(c, f, ls, s, r, locked && !dress_on_ ? p.accent : inert ? p.dim : ink,
                 inert ? alpha256(tok::alpha_low) : a);
    if (forms || (k.code >= 0 && k.code <= 9 && !number() && !kana())) {
        TextStyle ds = role::sectionLabel.style();
        ds.tcase = Case::Mixed;
        std::string d = forms ? "á" : std::string(1, (char)('0' + k.code));
        int w = f.width64(ds, d.c_str());
        Rect keep = c.clip();
        c.set_clip(r.intersect(keep));
        f.draw(c, ds, d.c_str(), (r.x1 - px(tok::letterInsetX)) * 64 - w, r.y1 - px(tok::letterInsetBaseline), ink,
               alpha256(role::sectionLabel.alpha));
        c.set_clip(keep);
    }
    if (focus_code() == k.code && !dress_on_)
        border(c, r, px(tok::focus_border), p.key_text, a);
}

void Keyboard::draw_field(Canvas& c, Fonts& f, bool bare)
{
    Key fk = field_key();
    KbPalette p = colors();
    Rect field = px_rect(fk);
    int x0 = field.x0, x1 = field.x1, y0 = field.y0, y1 = field.y1;
    search_box_frame(c, field, p.field);
    if (bare)
        return;
    Role tr = role::listPrimary;
    tr.size = tok::kb_fieldText;
    TextStyle ts = tr.style();
    ts.tcase = Case::Mixed;
    int pad = px(tok::searchBoxInset);
    int box_top = y0 + (y1 - y0 - f.ascent(ts.px) - f.descent(ts.px)) / 2, base = box_top + f.ascent(ts.px);
    int right = x1 - pad;
    const char* word = password()                       ? (hidden_ ? "show" : "hide")
                       : number() && !req_.unit.empty() ? req_.unit.c_str()
                       : !word_.empty()                 ? word_.c_str()
                                                        : nullptr;
    if (word) {
        Key tk = toggle_key();
        TextStyle hs = role::listCount.style();
        int w = f.width64(hs, word);
        f.draw(c, hs, word, right * 64 - w, base, p.key_text, alpha256(role::listCount.alpha));
        right = std::min(px(tk.x), right - (w + 63) / 64) - pad;
        if (focus_code() == Toggle)
            border(c, px_rect(tk), px(tok::focus_border), p.key_text, alpha256(tok::alpha_full));
    }
    size_t tail = pend_tail();
    std::string shown = shown_text();
    int cw = px(tok::kb_cursorW);
    int w = shown.empty() ? 0 : f.width64(ts, shown.c_str());
    int left = x0 + pad;
    int x64 = std::min(left * 64, (right - cw) * 64 - w);
    Rect clip{left, y0, right, y1};
    const std::string& hint = req_.hint.empty() ? req_.title : req_.hint;
    if (shown.empty())
        draw_clipped(c, f, ts, hint, (left + cw + px(tok::qpGutter)) * 64, base, alpha256(tok::alpha_full), clip, {},
                     p.key_text);
    else
        draw_clipped(c, f, ts, shown, x64, base, alpha256(tok::alpha_full), clip, {}, p.key_text);
    int cx = (x64 + w) / 64, box_bottom = box_top + f.ascent(ts.px) + f.descent(ts.px);
    if (pend_code_ >= 0 && !shown.empty()) {
        size_t head = shown.size() - (text_.size() - tail);
        int under = (x64 + w - f.width64(ts, shown.c_str() + head)) / 64;
        c.fill(Rect{std::max(under, left), box_bottom, cx, box_bottom + cw}.intersect(clip), p.accent);
    }
    c.fill({cx, box_top, cx + cw, box_bottom}, p.accent);
    wipe_text(shown);
}

size_t Keyboard::pend_tail() const
{
    size_t tail = text_.size();
    while (pend_code_ >= 0 && tail > 0 && ((unsigned char)text_[tail - 1] & 0xC0) == 0x80)
        tail--;
    if (pend_code_ >= 0 && tail > 0)
        tail--;
    return tail;
}

std::string Keyboard::shown_text() const
{
    if (!password() || !hidden_)
        return text_;
    std::string dots;
    size_t tail = pend_tail();
    dots.reserve(3 * text_.size() + 4);
    const char* q = text_.data();
    const char* stop = q + tail;
    while (q < stop)
        if (!bidi_mark(utf8_next(q, stop)))
            dots += "\xE2\x80\xA2";
    dots.append(text_, tail, std::string::npos);
    return dots;
}

void Keyboard::draw_row(Canvas& c, Fonts& f)
{
    if (!dress_.line)
        return;
    KbPalette p = colors();
    Rect r = dress_.row;
    TextStyle ts{Weight::StyleMedium, ms(tok::rail_fieldText)}, vs{Weight::StyleRegular, ms(tok::rail_textValue)};
    ts.tcase = vs.tcase = Case::Mixed;
    int base = r.y0 + ms(tok::rail_textBaseline), under = base + f.descent(ts.px), right = r.x1;
    const std::string& word = password() ? (hidden_ ? dress_.show : dress_.hide) : dress_.unit;
    if (!word.empty()) {
        int w = f.width64(vs, word.c_str());
        f.draw(c, vs, word.c_str(), right * 64 - w, base, p.dim, 256);
        right -= (w + 63) / 64 + ms(tok::rail_trackTitleGap);
    }
    std::string shown = shown_text();
    if (!shown.empty()) {
        int x64 = std::min(r.x0 * 64, right * 64 - f.width64(ts, shown.c_str()));
        draw_clipped(c, f, ts, shown, x64, base, 256, Rect{r.x0, r.y0, right, r.y1}, {}, p.field);
    }
    c.fill({r.x0, under, r.x1, under + ms(tok::rail_fieldUnderline)}, p.accent);
    wipe_text(shown);
}

int Keyboard::fade_at(const KeyFade& k, int64_t now) const
{
    auto part = [&](int64_t t) {
        return fx_round(100 * curve(Curve::Soft, progress(std::clamp<int64_t>(t, 0, dress_.fade), dress_.fade)));
    };
    if (k.code < 0)
        return 0;
    return k.out >= 0 && now >= k.out ? 100 - part(now - k.out) : k.from + (100 - k.from) * part(now - k.at) / 100;
}

int Keyboard::fade_of(int code) const
{
    for (const KeyFade& k : fades_)
        if (k.code >= 0 && k.code == code)
            return k.p;
    return 0;
}

void Keyboard::fade_in(int code, int64_t now)
{
    if (code < 0 || !dress_.fade)
        return;
    KeyFade* to = &fades_[0];
    for (KeyFade& k : fades_) {
        if (k.code == code) {
            to = &k;
            break;
        }
        if (to->code >= 0 && (k.code < 0 || k.at < to->at))
            to = &k;
    }
    int from = to->code == code ? fade_at(*to, now) : 0, p = to->code == code ? to->p : 0;
    *to = {code, from, p, now, -1};
}

bool Keyboard::fading() const
{
    for (const KeyFade& k : fades_)
        if (k.code >= 0 && (k.code != down_ || k.p < 100))
            return true;
    return false;
}

bool Keyboard::fade_step(int64_t now, bool whole)
{
    if (!dress_.fade)
        return false;
    if (down_ >= 0 && std::none_of(fades_, fades_ + kFades, [&](const KeyFade& k) { return k.code == down_; }))
        fade_in(down_, now);
    fade_late_ = whole ? -1 : fade_late_ < 0 ? now : fade_late_;
    whole = whole || now - fade_late_ >= dress_.fade;
    for (KeyFade& k : fades_) {
        if (k.code < 0)
            continue;
        if (k.code != down_ && k.out < 0)
            k.out = std::max(now, k.at + dress_.fade);
        if (whole)
            k.p = fade_at(k, now);
        if (whole && k.out >= 0 && now >= k.out + dress_.fade)
            k = KeyFade{};
    }
    return fading();
}

Keyboard::Key Keyboard::press_key(const Key& k, int p) const
{
    double x[1];
    fx hh = tok::kb_fieldH / 2;
    fx y = fxd(fan_row(dbl(k.x + k.w / 2), dbl(k.y - tok::qpGutter / 2), 1, dbl(canvas_w_), x)) - hh;
    return {k.code, fxd(x[0]) - hh, k.y + (fx)((int64_t)(y - k.y) * p / 100), tok::kb_fieldH, tok::kb_fieldH};
}

bool Keyboard::press_cell(int i, PressCell& cell) const
{
    int code = dress_.fade ? fades_[i].code : i ? -1 : down_, p = dress_.fade ? fades_[i].p : 100;
    if (code < kChar || p <= 0)
        return false;
    for (int j = 0; j < qkeys_n_; j++)
        if (const Key& k = qkeys_[j]; k.code == code) {
            fx g = tok::qpGutter;
            Key at = press_key(k, p);
            cell = {code, px_rect(at), px_rect({code, at.x - g, at.y - g, at.w + 2 * g, at.h + 2 * g})};
            if (dress_.fade)
                cell.pad.y1 = std::min(cell.pad.y1, px(k.y));
            return !cell.pad.empty();
        }
    return false;
}

Rect Keyboard::press_box() const
{
    Rect r;
    for (int i = 0; i < kFades; i++)
        if (PressCell cell; press_cell(i, cell))
            r = r.unite(cell.box);
    return r;
}

void Keyboard::draw_press(Canvas& c, Fonts& f)
{
    KbPalette p = colors();
    bool ring = fan_ringed();
    int order[kFades];
    for (int i = 0; i < kFades; i++)
        order[i] = i;
    std::sort(order, order + kFades,
              [&](int a, int b) { return fades_[a].at != fades_[b].at ? fades_[a].at < fades_[b].at : a < b; });
    for (int i : order) {
        PressCell cell;
        if (!press_cell(i, cell))
            continue;
        const Rect& r = cell.box;
        Rect keep = c.clip();
        c.set_clip(cell.pad.intersect(keep));
        c.fill(cell.pad, p.ground);
        c.fill(r, ring ? palette(ui_scheme()).bg : p.accent);
        if (ring)
            border(c, r, px(tok::letterTileBorderFocused), p.key_text, alpha256(tok::alpha_full));
        TextStyle gs = role::letterGlyph.style();
        gs.tcase = Case::Mixed;
        centered(c, f, gs, label(cell.code), r, p.pick_text, alpha256(tok::alpha_full));
        c.set_clip(keep);
    }
}

static_assert(KbForms::kMax == kLetterFormsMax + 1, "a letter and all its forms fit the popup");
static_assert(4 * tok::kb_fieldH + 3 * tok::qpGutter <= 2 * (2 * tok::kb_keyW + tok::qpGutter) &&
                  2 * (3 * tok::kb_fieldH + 2 * tok::qpGutter) <= 3 * (2 * tok::kb_keyW + tok::qpGutter),
              "the popup pictures fit the fan sheet, three rows of four cells at most");

void Keyboard::hold_stop()
{
    rest_at_ = -1;
    if (hold_ == HoldReady)
        hold_ = HoldOff;
}

bool Keyboard::hold_key(int code) const
{
    return accents_on_ && code >= kChar && req_.kind == KbKind::Text && !secret_text() && qwerty() && !kana();
}

bool Keyboard::step_page() const
{
    return accents_on_ && req_.kind == KbKind::Text && !secret_text() && !qwerty() && !land() && page_ == KbLetters;
}

int64_t Keyboard::hold_wake(int64_t now) const
{
    int hold = ms(tok::input_keyHoldMs);
    if (rest_at_ < 0 || hold_ >= HoldOpen)
        return -1;
    return hold_ == HoldReady ? std::max(rest_at_ + hold, now + 1) : rest_at_ + (down_ == Shift ? hold : hold / 2);
}

bool Keyboard::hold_tick(int64_t now, bool whole)
{
    int hold = ms(tok::input_keyHoldMs);
    if (!open_ || rest_at_ < 0 || hold_ >= HoldOpen)
        return false;
    if (down_ == Shift) {
        if (now < rest_at_ + hold)
            return false;
        rest_at_ = -1;
        reps_ = 1;
        step_ = mark(false) || step_;
        return true;
    }
    if (hold_ == HoldOff && now >= rest_at_ + hold / 2) {
        if (prepare_forms())
            hold_ = HoldReady;
        else
            rest_at_ = -1;
    }
    if (hold_ != HoldReady || now < rest_at_ + hold || !whole || fan_owed_ || fan_behind())
        return false;
    hold_ = HoldOpen;
    form_ = 0;
    from_x_ = last_x_;
    from_y_ = last_y_;
    forms_at_ = now;
    return true;
}

bool Keyboard::prepare_forms()
{
    Key key{};
    for (int i = 0; i < qkeys_n_; i++)
        if (qkeys_[i].code == down_)
            key = qkeys_[i];
    if (key.w <= 0)
        return false;
    Key cell = press_key(key, 100);
    uint32_t c = (uint32_t)(down_ - kChar), more[kLetterFormsMax];
    c = shift_ && letter(c) ? c - 'a' + 'A' : c;
    int n = letter_forms(c, more) + 1;
    if (n < 2)
        return false;
    KbForms s;
    s.n = n;
    s.ch[0] = c;
    std::copy(more, more + n - 1, s.ch + 1);
    fx hh = tok::kb_fieldH / 2, g = tok::qpGutter, step = tok::kb_fieldH + g;
    s.dir = key.x + key.w / 2 <= canvas_w_ / 2 + kHalf ? 1 : -1;
    int rows = (n + 3) / 4;
    for (; rows <= 3; rows++) {
        s.cols = (n + rows - 1) / rows;
        fx end = cell.x + hh + s.dir * (s.cols - 1) * step;
        if (s.cols == 1 || (end >= hh && end <= canvas_w_ - hh))
            break;
    }
    if (rows > 3)
        return false;
    Rect r = px_rect(cell);
    int w = r.x1 - r.x0, h = r.y1 - r.y0, gap = px(g);
    for (int i = 0; i < n; i++) {
        int x = px(cell.x + s.dir * (i % s.cols) * step), y = px(cell.y - i / s.cols * step);
        s.cell[i] = {x, y, x + w, y + h};
    }
    s.frame = px_rect({cell.code, cell.x - g, cell.y - g, cell.w + 2 * g, cell.h + 2 * g});
    s.all = s.cell[0].unite(s.cell[std::min(n, s.cols) - 1]).unite(s.cell[n - 1]);
    int full = n / s.cols * s.cols;
    s.ground[0] = s.cell[0].unite(s.cell[full - 1]).grow(gap);
    if (full < n) {
        s.ground[1] = s.cell[full].unite(s.cell[n - 1]).grow(gap);
        s.ground[1].y1 = s.ground[0].y0;
    }
    bool same = prep_forms_ && fan_serial_ && s.n == forms_.n && std::equal(s.ch, s.ch + n, forms_.ch) &&
                std::equal(s.cell, s.cell + n, forms_.cell, same_rect);
    forms_ = s;
    prep_forms_ = true;
    if (!same)
        fan_serial_++;
    return true;
}

bool Keyboard::forms_up(int64_t now) const
{
    return hold_ == HoldOpen || (hold_ == HoldShut && now < shut_at_ + ms(tok::motion_volumeTouchClose));
}

bool Keyboard::form_point(int i, fx& x, fx& y) const
{
    if (hold_ != HoldOpen || i < 0 || i >= forms_.n)
        return false;
    fx step = tok::kb_fieldH + tok::qpGutter;
    x = from_x_ + forms_.dir * (i % forms_.cols) * step;
    y = from_y_ - i / forms_.cols * step;
    return true;
}

int Keyboard::form_at(fx x, fx y) const
{
    int64_t step = tok::kb_fieldH + tok::qpGutter, near = step * step;
    int best = -1;
    for (int i = 0; i < forms_.n; i++) {
        int64_t dx = (int64_t)x - from_x_ - forms_.dir * (i % forms_.cols) * step,
                dy = (int64_t)y - from_y_ + i / forms_.cols * step, d = dx * dx + dy * dy;
        if (d < near || (best < 0 && d == near)) {
            best = i;
            near = d;
        }
    }
    return best;
}

void Keyboard::type_form()
{
    if (form_ < 0 || form_ >= forms_.n)
        return;
    std::string s = utf8(forms_.ch[form_]);
    if (text_.size() + s.size() > req_.max)
        return;
    if (shift_ == 1 && letter((uint32_t)(down_ - kChar)))
        shift_ = 0;
    text_ += s;
    edits_++;
}

Rect Keyboard::form_box(int i) const
{
    int w = forms_.all.x1 - forms_.all.x0 + 2, h = forms_.all.y1 - forms_.all.y0 + 2;
    int cw = forms_.cell[0].x1 - forms_.cell[0].x0 + 2, ch = forms_.cell[0].y1 - forms_.cell[0].y0 + 2;
    if (i < 2)
        return {0, i * h, w, (i + 1) * h};
    return {(i - 2) * cw, 2 * h, (i - 1) * cw, 2 * h + ch};
}

void Keyboard::forms_paint(Fonts& f)
{
    Surface v = fan_view(0);
    std::vector<uint8_t>& out = fan_cov_[0];
    bool fresh = out.size() != (size_t)v.w * v.h;
    if (fresh)
        out.assign((size_t)v.w * v.h, 0);
    int q = fan_slot(0).x1, w = forms_.cell[0].x1 - forms_.cell[0].x0, h = forms_.cell[0].y1 - forms_.cell[0].y0;
    if (fan_px_.w != q || fan_px_.h != q)
        fan_px_ = Buffer(q, q);
    Surface ps = fan_px_.surface();
    std::vector<uint8_t>& cov = fan_tmp_;
    cov.resize((size_t)ps.w * ps.h);
    auto solid = [&](Rect r, uint8_t a) {
        for (int y = r.y0; y < r.y1; y++)
            for (int x = r.x0; x < r.x1; x++)
                out[v.index(x, y)] = a;
    };
    TextStyle gs = role::letterGlyph.style();
    gs.tcase = Case::Mixed;
    uint32_t epoch = f.owed_epoch(), misses = f.fallback_misses();
    bool drawn = true;
    auto glyph = [&](int i, int x0, int y0) {
        std::fill(cov.begin(), cov.end(), 0);
        Canvas c(ps, cov.data());
        drawn = centered(c, f, gs, utf8(forms_.ch[i]), {1, 1, 1 + w, 1 + h}, kWhite, 256) && drawn;
        for (int y = 0; y < h + 2; y++)
            for (int x = 0; x < w + 2; x++)
                out[v.index(x0 + x, y0 + y)] = cov[ps.index(x, y)];
    };
    Rect box[4];
    for (int k = 0; k < 4; k++) {
        box[k] = form_box(k);
        solid(box[k], 0);
    }
    for (int i = 1; i < forms_.n; i++) {
        int x = forms_.cell[i].x0 - forms_.all.x0, y = forms_.cell[i].y0 - forms_.all.y0;
        solid({x + 1, y + 1, x + 1 + w, y + 1 + h}, 255);
        glyph(i, x, box[1].y0 + y);
    }
    solid(box[2].grow(-1), 255);
    solid(box[2].grow(-1 - px(tok::letterTileBorderFocused)), 0);
    glyph(0, box[3].x0, box[3].y0);
    sheet_ = FanSheet{};
    sheet_.serial = fan_serial_;
    fan_owed_ = !drawn || f.owed_epoch() != epoch || f.fallback_misses() != misses;
    if (fresh)
        fan_log_[0].clear();
    else
        fan_log_[0].add(fan_seq_[0], fan_seq_[0] + 1, box, 4);
    fan_seq_[0]++;
}

void Keyboard::forms_ops(Frame& fr, const KbFanLook& l, uint16_t first, uint16_t layer) const
{
    if (sheet_.serial != fan_serial_ || !prep_forms_ || forms_.n < 2)
        return;
    KbPalette p = colors();
    bool ring = fan_ringed();
    bool dressed = dress_on_ && dress_.ink;
    uint32_t lit = ring ? palette(ui_scheme()).bg : dressed ? p.key_pressed : p.accent;
    uint32_t plate = dressed ? p.key : p.key_pressed;
    uint32_t picked = dressed ? dress_.ink(p.key_text, p.pick_text, kOne, lit) : p.pick_text;
    Rect home = forms_.cell[0], plates = form_box(0), frame = form_box(2);
    fx cx = fx_int(home.x0 + home.x1) / 2, cy = fx_int(home.y0 + home.y1) / 2;
    int group = alpha256(l.parts), whole = alpha256(l.ground);
    auto fill = [&](int k, Rect r, uint32_t rgb, int a) {
        if (Op* o = fr.add(OpKind::Fill, (uint16_t)(first + k))) {
            o->src = r;
            o->rgb = rgb;
            o->a = a;
            o->rest = l.rest;
        }
    };
    auto quad = [&](int k, Rect src, int x, int y, fx scale, uint32_t rgb, int a) {
        if (Op* o = fr.add(OpKind::Quad, (uint16_t)(first + k))) {
            o->layer = layer;
            o->version = fan_seq_[0];
            o->src = src;
            o->rgb = rgb;
            o->a = a;
            o->sample = scale == kOne ? Sample::Nearest : Sample::Linear;
            o->rest = l.rest;
            o->xf.scale = scale;
            o->xf.x = cx + fx_mul(fx_int(x) - cx, scale);
            o->xf.y = cy + fx_mul(fx_int(y) - cy, scale);
        }
    };
    auto ex = [&](int x) { return fx_round(cx + fx_mul(fx_int(x) - cx, l.size)); };
    auto ey = [&](int y) { return fx_round(cy + fx_mul(fx_int(y) - cy, l.size)); };
    for (int k = 0; k < 2; k++)
        if (Rect g = forms_.ground[k]; !g.empty())
            fill(k, {ex(g.x0), ey(g.y0), ex(g.x1), ey(g.y1)}, p.ground, group);
    int ox = forms_.all.x0 - 1, oy = forms_.all.y0 - 1;
    auto letters = [&] { quad(5, form_box(1), ox, oy - plates.y1, l.size, p.key_text, group); };
    quad(2, plates, ox, oy, l.size, plate, group);
    if (l.k != kOne)
        fill(6, forms_.frame, p.ground, whole);
    if (dressed)
        letters();
    if (l.pick > 0) {
        Rect c = forms_.cell[l.pick], at = Rect{c.x0 - ox, c.y0 - oy, c.x1 - ox, c.y1 - oy}.grow(1);
        quad(3, at, ox, oy, l.size, lit, group);
        if (dressed)
            quad(4, {at.x0, at.y0 + plates.y1, at.x1, at.y1 + plates.y1}, ox, oy - plates.y1, l.size, picked, group);
        else if (ring)
            quad(4, frame, c.x0 - 1 - frame.x0, c.y0 - 1 - frame.y0, l.size, p.key_text, group);
    }
    if (!dressed)
        letters();
    fill(7, home, l.pick == 0 ? lit : plate, whole);
    if (l.pick == 0 && ring)
        quad(8, frame, home.x0 - 1 - frame.x0, home.y0 - 1 - frame.y0, kOne, p.key_text, whole);
    Rect head = form_box(3);
    quad(9, head, home.x0 - 1 - head.x0, home.y0 - 1 - head.y0, kOne,
         dressed && l.pick != 0 ? p.key_text : picked, whole);
}

Rect Keyboard::fan_slot(int i)
{
    int q = std_px(2 * tok::kb_keyW + tok::qpGutter) + 2, c = std_px(tok::kb_fieldH) + 2;
    if (i < 6)
        return {i % 2 * q, i / 2 * q, i % 2 * q + q, i / 2 * q + q};
    if (i < kFanRing)
        return {(i - 6) * c, 3 * q, (i - 5) * c, 3 * q + c};
    return {(i - kFanRing) * q, 0, (i - kFanRing + 1) * q, q};
}

bool Keyboard::fan_ringed() const { return !pal_on_ && accent_off(); }

Surface Keyboard::fan_view(int k)
{
    Rect big = fan_slot(1), small = fan_slot(kFanRing - 1), ring = fan_slot(kFanParts - 1);
    return k ? cov_view(ring.x1, ring.y1) : cov_view(big.x1, small.y1);
}

void Keyboard::fan_paint(Fonts& f)
{
    Scope scope(Fit::Kept, "kbd");
    if (sheet_.serial == fan_serial_ && !fan_cov_[0].empty() && !fan_owed_)
        return;
    if (prep_forms_) {
        forms_paint(f);
        return;
    }
    bool fresh[2] = {};
    for (int k = 0; k < 1 + prep_ring_; k++) {
        Surface v = fan_view(k);
        fresh[k] = fan_cov_[k].size() != (size_t)v.w * v.h;
        if (fresh[k])
            fan_cov_[k].assign((size_t)v.w * v.h, 0);
    }
    Rect owed[kFanParts];
    FanSheet s;
    s.q = fan_slot(0).x1 - 2;
    s.serial = fan_serial_;
    if (fan_px_.w != s.q + 2 || fan_px_.h != s.q + 2)
        fan_px_ = Buffer(s.q + 2, s.q + 2);
    Surface ps = fan_px_.surface();
    std::vector<uint8_t>& cov = fan_tmp_;
    cov.resize((size_t)ps.w * ps.h);
    uint32_t epoch = f.owed_epoch(), misses = f.fallback_misses();
    bool drawn = true;
    auto part = [&](int i, int side, const TextStyle* ts, uint32_t ch, FanSprite& out, int ring = 0) {
        int k = i >= kFanRing;
        Surface view = fan_view(k);
        Rect slot = fan_slot(i), r{1, 1, 1 + side, 1 + side}, box{0, 0, side + 2, side + 2};
        std::fill(cov.begin(), cov.end(), 0);
        Canvas c(ps, cov.data());
        if (ring) {
            for (Rect e : {Rect{1, 1, 1 + side, 1 + ring}, Rect{1, 1 + side - ring, 1 + side, 1 + side},
                           Rect{1, 1 + ring, 1 + ring, 1 + side - ring},
                           Rect{1 + side - ring, 1 + ring, 1 + side, 1 + side - ring}})
                c.fill(e, kWhite);
        } else if (!ts) {
            c.fill(r, kWhite);
        } else {
            std::string t = utf8(ch);
            drawn = centered(c, f, *ts, t, r, kWhite, 256) && drawn;
            int w = f.width64(*ts, t.c_str()), asc = f.ascent(ts->px);
            int base = r.y0 + (side - asc - f.descent(ts->px)) / 2 + asc;
            Rect b;
            if (f.raster_box(*ts, t.c_str(), (r.x0 + r.x1) * 32 - w / 2, base, 0, b) && !b.empty())
                box = Rect{b.x0 - 1, b.y0 - 1, b.x1 + 1, b.y1 + 1}.intersect(box);
        }
        bool same = true;
        for (int y = 0; y < slot.y1 - slot.y0; y++)
            for (int x = 0; x < slot.x1 - slot.x0; x++) {
                uint8_t v = x < ps.w && y < ps.h ? cov[ps.index(x, y)] : 0;
                uint8_t& d = fan_cov_[k][view.index(slot.x0 + x, slot.y0 + y)];
                same = same && d == v;
                d = v;
            }
        out.box = {slot.x0 + box.x0, slot.y0 + box.y0, slot.x0 + box.x1, slot.y0 + box.y1};
        if (!same)
            owed[i] = fan_box_[i].unite(out.box);
        fan_box_[i] = out.box;
        out.cx = slot.x0 + (r.x0 + r.x1) / 2.0;
        out.cy = slot.y0 + (r.y0 + r.y1) / 2.0;
    };
    fx cap = 2 * tok::kb_keyW + tok::qpGutter;
    auto big = [&](fx side) {
        Role b = role::volNumber;
        b.size = std::max(fx_div(fx_mul(tok::vol_number, side), cap), tok::type_overlayNumber_size);
        TextStyle ts = b.style();
        ts.tcase = Case::Mixed;
        return ts;
    };
    TextStyle gs = role::letterGlyph.style();
    gs.tcase = Case::Mixed;
    part(0, s.q, nullptr, 0, s.square);
    for (int i = 0; i < lay_.n; i++) {
        const KbFan::Place& p = lay_.place[lay_.at[i]];
        TextStyle ts = big(p.side);
        part(1 + i, px(p.side), &ts, fan_ch_[i], s.big[i]);
        part(6 + i, px(tok::kb_fieldH), &gs, fan_ch_[i], s.small[i]);
    }
    if (!prep_cover_) {
        const KbFan::Place& home = lay_.place[lay_.home];
        TextStyle ts = big(home.side);
        part(5, px(home.side), &ts, fan_tap_, s.big[4]);
    }
    for (int p = 0; prep_ring_ && p < 2; p++)
        if (int side = px(lay_.place[p].side); side > 0)
            part(kFanRing + p, side, nullptr, 0, s.ring[p], px(tok::letterTileBorderFocused));
    s.ringed = prep_ring_;
    sheet_ = s;
    fan_owed_ = !drawn || f.owed_epoch() != epoch || f.fallback_misses() != misses;
    for (int k = 0; k < 1 + prep_ring_; k++) {
        Rect* o = owed + (k ? kFanRing : 0);
        int n = 0, all = k ? kFanParts - kFanRing : kFanRing;
        for (int i = 0; i < all; i++)
            if (!o[i].empty())
                o[n++] = o[i];
        if (fresh[k]) {
            fan_seq_[k]++;
            fan_log_[k].clear();
            continue;
        }
        for (int i = 0; i < n; i += DamageLog::kParts) {
            fan_log_[k].add(fan_seq_[k], fan_seq_[k] + 1, o + i, std::min(n - i, DamageLog::kParts));
            fan_seq_[k]++;
        }
    }
}

void Keyboard::fan_ops(Frame& fr, const KbFanLook& l, uint16_t first, uint16_t layer, uint16_t rings) const
{
    Scope scope(Fit::Kept, "kbd");
    if (l.on && l.forms) {
        forms_ops(fr, l, first, layer);
        return;
    }
    if (!l.on || sheet_.serial != fan_serial_ || sheet_.q <= 0)
        return;
    KbPalette p = colors();
    bool ring = sheet_.ringed;
    if (Op* o = fr.add(OpKind::Fill, first)) {
        o->src = {0, 0, px(canvas_w_), px(bottom_)};
        o->rgb = p.ground;
        o->a = alpha256(l.ground);
        o->rest = l.rest;
    }
    auto at = [&](fx rest, fx down) { return to_px(down + fx_mul(rest - down, l.k)); };
    auto quad = [&](int k, int sheet, const FanSprite& s, fx x, fx y, fx scale, uint32_t rgb, fx a) {
        Op* o = fr.add(OpKind::Quad, (uint16_t)(first + k));
        if (!o)
            return o;
        o->layer = sheet ? rings : layer;
        o->version = fan_seq_[sheet];
        o->src = s.box;
        o->rgb = rgb;
        o->a = alpha256(a);
        o->sample = scale == kOne ? Sample::Nearest : Sample::Linear;
        o->rest = l.rest;
        o->xf.scale = scale;
        o->xf.x = x - (fx)std::lround(s.cx * scale);
        o->xf.y = y - (fx)std::lround(s.cy * scale);
        if (scale == kOne) {
            o->xf.x = fx_int(fx_round(o->xf.x));
            o->xf.y = fx_int(fx_round(o->xf.y));
        }
        return o;
    };
    const KbFan::Place& pl = lay_.place[l.place];
    fx x = at(pl.x, lay_.down_x), y = at(pl.y, lay_.down_y);
    if (l.k == kOne) {
        x = fx_int(fx_round(x));
        y = fx_int(fx_round(y));
    }
    bool picked = l.pick >= 0 || l.tap, ringed = picked && ring;
    double side = ringed ? px(pl.side) : dbl(to_px(pl.side));
    uint32_t fill = !picked ? p.key_pressed : ringed ? palette(ui_scheme()).bg : p.accent;
    double eye = VolumeHud::eye_px();
    auto plate = [&](int k, int sheet, const FanSprite& sp, double from, uint32_t rgb) {
        double a = side / from, s = dbl(l.size), t[9], u[9], m[9];
        Op* o = quad(k, sheet, sp, x, y, fxd(a * s), rgb, l.parts);
        if (!o || (l.rx == 0 && l.ry == 0))
            return;
        tilt_matrix({l.rx, l.ry, 0}, 1, 0, 0, eye, t);
        const double fit[9] = {a, 0, -a * sp.cx, 0, a, -a * sp.cy, 0, 0, 1};
        const double out[9] = {s, 0, dbl(x), 0, s, dbl(y), 0, 0, 1};
        mat3_mul(t, fit, u);
        mat3_mul(out, u, m);
        if (const Hom* h = fr.homography(m)) {
            o->xf = Xform::homography(h);
            o->sample = Sample::Linear;
        }
    };
    plate(1, 0, sheet_.square, sheet_.q, fill);
    if (ringed)
        plate(2, 1, sheet_.ring[l.place], px(pl.side), kWhite);
    fx q = fx_int(sheet_.q), g = tok::qpGutter, cell = tok::kb_fieldH;
    for (int i = 0; i < lay_.n; i++) {
        fx cx = at(lay_.x[i], lay_.down_x), cy = at(lay_.row_y, lay_.down_y);
        fx lit = l.pick == i || l.pick < 0 ? tok::overlayLit : tok::overlayDim;
        quad(3 + 3 * i, 0, sheet_.square, cx, cy, fx_div(fx_mul(to_px(cell + 2 * g), l.size), q), p.ground, l.parts);
        quad(4 + 3 * i, 0, sheet_.square, cx, cy, fx_div(fx_mul(to_px(cell), l.size), q), p.key_pressed, l.parts);
        quad(5 + 3 * i, 0, sheet_.small[i], cx, cy, l.size, p.key_text, fx_mul(l.parts, lit));
    }
    if (picked) {
        const FanSprite& b = sheet_.big[l.tap ? 4 : l.pick];
        fx bx = x, by = y;
        if (l.k == kOne) {
            bx = fx_int(fx_round(x - fxd(b.cx))) + fxd(b.cx);
            by = fx_int(fx_round(y - fxd(b.cy))) + fxd(b.cy);
        }
        quad(15, 0, b, bx, by, fx_mul(l.pop, l.size), p.pick_text, l.parts);
    }
}

void Keyboard::render(Canvas& c, Fonts& f, bool under, bool toast)
{
    Scope scope(Fit::Kept, "kbd");
    c.set_clip(kScreen);
    Rect clip = c.clip();
    c.fill(kScreen, colors().ground);
    if (dress_on_)
        draw_row(c, f);
    else
        draw_field(c, f, under || toast);
    for (const Key& k : keys())
        if (!px_rect(k).intersect(clip).empty())
            draw_key(c, f, k, under);
    if (!under)
        draw_press(c, f);
}

void Keyboard::keys_step(bool toast)
{
    Scope scope(Fit::Kept, "kbd");
    KeysLook n;
    int focus = focus_code();
    each_key([&](const Key& k) {
        Rect r = px_rect(k);
        n.keys = n.keys.unite(r);
        n.down = k.code == down_ ? r : n.down;
        n.focus = k.code == focus ? r : n.focus;
        n.done = k.code == Done ? r : n.done;
        n.mark = k.code == Shift ? r : n.mark;
        for (int i = 0; dress_.fade && i < kFades; i++)
            if (fades_[i].code >= 0 && fades_[i].code == k.code) {
                n.fade[i] = r;
                n.fade_p[i] = fades_[i].p;
            }
    });
    n.field = dress_on_ && !dress_.line ? Rect{} : field_rect();
    for (int i = 0; i < kFades; i++)
        if (PressCell cell; press_cell(i, cell))
            n.press[i] = cell.pad;
    if (focus == Toggle)
        n.focus = px_rect(toggle_key());
    n.pal = colors();
    bool word = keys_look_.word != word_;
    n.edits = edits_;
    n.gen = scheme_gen();
    n.shift = shift_;
    n.step = step_;
    n.page = page_;
    n.pend = pend_code_;
    n.hidden = hidden_;
    n.toast = toast;
    n.ready = ready() || live_done_;
    n.qwerty = qwerty();
    n.off = accent_off();
    const KeysLook& o = keys_look_;
    const KbPalette &p = o.pal, &q = n.pal;
    bool pal = p.ground == q.ground && p.key == q.key && p.key_pressed == q.key_pressed && p.key_text == q.key_text &&
               p.dim == q.dim && p.field == q.field && p.accent == q.accent && p.pick_text == q.pick_text;
    bool whole = keys_fresh_ || !pal || o.gen != n.gen || o.off != n.off || o.qwerty != n.qwerty ||
                 !same_rect(o.field, n.field) || !same_rect(o.keys, n.keys);
    Rect parts[8 + 4 * kFades];
    int np = 0;
    auto add = [&](Rect r) {
        if (!r.empty())
            parts[np++] = r;
    };
    auto moved = [&](Rect a, Rect b) {
        if (!same_rect(a, b)) {
            add(a);
            add(b);
        }
    };
    if (o.edits != n.edits || word || o.pend != n.pend || o.hidden != n.hidden || o.toast != n.toast)
        add(n.field);
    if (o.shift != n.shift || o.page != n.page)
        add(n.keys);
    if (o.step != n.step)
        add(n.mark);
    if (o.ready != n.ready)
        add(n.done);
    moved(o.down, n.down);
    for (int i = 0; i < kFades; i++)
        moved(o.press[i], n.press[i]);
    moved(o.focus, n.focus);
    for (int i = 0; i < kFades; i++)
        if (o.fade_p[i] != n.fade_p[i] || !same_rect(o.fade[i], n.fade[i])) {
            add(o.fade[i]);
            if (!same_rect(o.fade[i], n.fade[i]))
                add(n.fade[i]);
        }
    n.word = word ? word_ : std::move(keys_look_.word);
    keys_look_ = std::move(n);
    if (whole) {
        keys_fresh_ = false;
        keys_was_ = keys_seq_;
        keys_seq_ = ++keys_next;
        keys_log_.clear();
    } else if (np) {
        uint32_t v = ++keys_next;
        keys_log_.add(keys_seq_, v, parts, np);
        keys_was_ = keys_seq_;
        keys_seq_ = v;
    }
}

void Keyboard::keys_take(const Keyboard& k)
{
    keys_look_ = k.keys_look_;
    keys_look_.edits = edits_;
    keys_log_ = k.keys_log_;
    keys_seq_ = k.keys_seq_;
    keys_fresh_ = k.keys_fresh_;
}

void Keyboard::set_bottom(fx b, fx at)
{
    fx inset = (at == ppu() ? canvas_h() : fx_div(fx_int(kPortraitH), at)) - b;
    Scope scope(Fit::Kept, "kbd");
    bottom_ = u_from(b, at);
    lift_ = std::max<fx>(0, tok::canvasH - inset - bottom_);
    qwerty_rows();
}

bool Keyboard::secret(Rect& r) const
{
    Scope scope(Fit::Kept, "kbd");
    r = secret_text() && (!hidden_ || pend_code_ >= 0) ? field_rect() : Rect{};
    if (secret_text())
        r = r.unite(press_box());
    return !r.empty();
}

bool Keyboard::secret_parts(Rect& row, Rect& press) const
{
    Scope scope(Fit::Kept, "kbd");
    row = field_rect();
    press = press_box();
    return secret_text();
}

int Keyboard::secret_keys(Rect out[2]) const
{
    Scope scope(Fit::Kept, "kbd");
    int n = 0;
    if (!secret_text())
        return n;
    int focus = focus_code();
    for (const Key& k : keys())
        if (n < 2 && (k.code == down_ || k.code == focus))
            out[n++] = px_rect(k);
    return n;
}

int Keyboard::field_px() const
{
    if (dress_on_)
        return ms(tok::rail_fieldText);
    Scope scope(Fit::Kept, "kbd");
    Role tr = role::listPrimary;
    tr.size = tok::kb_fieldText;
    return tr.style().px;
}

}
