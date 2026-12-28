#include "flow.h"

#include <algorithm>
#include <climits>
#include <cstring>

#include "../core/fx.h"
#include "../core/prof.h"
#include "../lib/util.h"
#include "wrap.h"

namespace fd {

namespace {

bool breaks(uint32_t a, uint32_t b)
{
    return a == 0x200B ||
           (!sticks(b) && !opens(a) && !(word_cp(a) && word_cp(b)) && !bidi_ignorable(a) && !bidi_ignorable(b) &&
            !(b >= 0x300 && b <= 0x36F) && !(b >= 0xFE00 && b <= 0xFE0F) && !(b >= 0xE0100 && b <= 0xE01EF));
}

bool pct_of(const BlobStyle& s, int bit) { return (s.pct >> bit & 1) != 0; }

int len_px(int v, bool pct, int px, int base)
{
    return pct ? (int)((int64_t)base * v / (100 * kPctQ)) : (int)((int64_t)px * v / kEmQ);
}

VertTurn turn_of(const BlobStyle& s)
{
    return s.orient == (uint8_t)ReadOrient::Upright    ? VertTurn::None
           : s.orient == (uint8_t)ReadOrient::Sideways ? VertTurn::All
                                                        : VertTurn::Latin;
}

bool span_before(uint32_t v, const BlobSpan& s) { return v < s.start; }

bool ruby_after(const BlobRuby& q, uint32_t v) { return q.base < v; }

}

bool flow_vertical(const ItemRuns& r, ReadMode book)
{
    uint8_t m = r.blocks ? r.style[r.block[0].style].mode : r.styles ? r.style[0].mode : 0;
    return m == (uint8_t)ReadMode::Vertical || (m == (uint8_t)ReadMode::Unset && book == ReadMode::Vertical);
}

bool flow_rtl(ReadDir dir, bool vertical) { return dir == ReadDir::Rtl || (dir == ReadDir::Default && vertical); }

bool flow_laid(Arena& a, FlowLaid& out)
{
    out = FlowLaid{};
    out.g = (FlowGlyph*)a.alloc(sizeof(FlowGlyph) * kPageGlyphs);
    out.cap = out.g ? kPageGlyphs : 0;
    return out.g != nullptr;
}

bool Flow::begin(const ItemRuns& r, const FlowLook& look, Arena& a, ReadVec<FlowPage>& index,
                 std::function<void()> give)
{
    r_ = &r;
    look_ = look;
    arena_ = &a;
    index_ = &index;
    give_ = std::move(give);
    first_ = end_ = index.n;
    lay_page_ = UINT32_MAX;
    lay_out_ = nullptr;
    min_px_ = std::max(1, fx_round(tok::minTextPx));
    look_.body = std::clamp(look.body, 1, std::max(1, std::min(look.w, look.h) / kFlowBoxEm));
    look_.pitch_q = std::clamp(look.pitch_q, kLineMin, kLineMax);
    lead_ = !r.blocks || r.block[0].text > 0;
    serif_ = lead_;
    ahead_ = 0;
    for (uint32_t i = 0; i < r.styles && !serif_; i++)
        serif_ = r.style[i].family == (uint8_t)ReadFamily::Serif;
    part_ = ReadPart::None;
    done_ = look.w <= 0 || look.h <= 0 || (index.cap < kPagesMax && !index.exact(a, kPagesMax));
    if (done_) {
        part_ = ReadPart::Size;
        return false;
    }
    for (Run* x : {&pag_, &lay_}) {
        x->u.reserve(kFlowPiece);
        x->g.reserve(kFlowPiece);
        x->ruby.reserve(kFlowPiece / 2);
        if (!look_.vertical)
            x->pre.reserve(kFlowPiece + 1);
    }
    if (look_.vertical) {
        v_.g.reserve(kFlowPiece);
        vu_.reserve(kFlowPiece);
    }
    find_pics();
    start(pag_, FlowPage{});
    pag_.pic = 0;
    return true;
}

bool Flow::reopen(const ItemRuns& r, const FlowLook& look, Arena& a, ReadVec<FlowPage>& index, uint32_t first,
                  uint32_t end, std::function<void()> give)
{
    if (!begin(r, look, a, index, std::move(give)))
        return false;
    if (first > end || end > index.n) {
        part_ = ReadPart::Size;
        done_ = true;
        return false;
    }
    first_ = first;
    end_ = end;
    done_ = true;
    return true;
}

uint32_t Flow::block_start(uint32_t i) const { return lead_ && i == 0 ? 0 : r_->block[i - (lead_ ? 1 : 0)].text; }

uint32_t Flow::block_end(uint32_t i) const { return i + 1 < blocks() ? block_start(i + 1) : r_->text_n; }

uint32_t Flow::block_of(uint32_t t) const
{
    const BlobBlock* b = r_->block;
    uint32_t k = (uint32_t)(std::upper_bound(b, b + r_->blocks, t,
                                             [](uint32_t v, const BlobBlock& x) { return v < x.text; }) -
                            b);
    return lead_ ? k : k ? k - 1 : 0;
}

const BlobStyle& Flow::block_style(uint32_t i) const
{
    static const BlobStyle kPlain{};
    return lead_ && i == 0 ? kPlain : r_->style[r_->block[i - (lead_ ? 1 : 0)].style];
}

const BlobStyle& Flow::style_at(uint32_t t, uint32_t block) const
{
    const BlobSpan* s = r_->span;
    const BlobSpan* x = std::upper_bound(s, s + r_->spans, t, span_before);
    return x != s && t < x[-1].end ? r_->style[x[-1].style] : block_style(block);
}

uint32_t Flow::run_end(uint32_t t, uint32_t to) const
{
    const BlobSpan* s = r_->span;
    const BlobSpan* e = s + r_->spans;
    const BlobSpan* x = std::upper_bound(s, e, t, span_before);
    if (x == s || t >= x[-1].end)
        return x == e ? to : std::min(to, x->start);
    uint32_t end = x[-1].end, style = x[-1].style;
    for (; x != e && x->start == end && x->style == style && end < to; x++)
        end = x->end;
    return std::min(to, end);
}

uint32_t Flow::src_at(uint32_t t) const
{
    const BlobSpan* s = r_->span;
    const BlobSpan* x = std::upper_bound(s, s + r_->spans, t, span_before);
    if (x != s && t < x[-1].end) {
        uint32_t src = x[-1].src + (t - x[-1].start);
        return x == s + r_->spans ? src : std::min(src, x->src);
    }
    uint32_t b = block_of(t);
    return lead_ && b == 0 ? 0 : r_->block[b - (lead_ ? 1 : 0)].src;
}

uint32_t Flow::place(const BlobAnchor& a) const
{
    for (const Alone& x : alone_)
        if (const BlobPic& p = r_->pic[x.pic]; p.src >= a.src) {
            if (p.text <= a.text)
                return p.src;
            break;
        }
    return a.text < r_->text_n ? src_at(a.text) : kXhtmlMax;
}

int Flow::px_of(const BlobStyle& s) const
{
    return std::max(min_px_, look_.body * std::clamp((int)s.size, kFontMin, kFontMax) / kEmQ);
}

TextStyle Flow::text_style(const BlobStyle& s) const
{
    TextStyle st;
    st.px = px_of(s);
    st.weight = s.weight == (uint8_t)ReadWeight::Bold ? Weight::Bold : Weight::Regular;
    st.serif = s.family == (uint8_t)ReadFamily::Serif;
    st.track64 = std::clamp((int)s.spacing, kSpacingMin, kSpacingMax) * st.px;
    return st;
}

int Flow::edge(uint32_t block, int side) const
{
    const BlobStyle& s = block_style(block);
    int px = px_of(s), room = look_.vertical ? look_.h : look_.w;
    bool mp = pct_of(s, kLenMargin0 + side), pp = pct_of(s, kLenPadding0 + side);
    int m = std::clamp((int)s.margin[side], mp ? kPctMin : kMarginMin, mp ? kPctMax : kMarginMax);
    int p = std::clamp((int)s.padding[side], 0, pp ? kPctMax : kPaddingMax);
    return std::max(0, len_px(m, mp, px, room)) + std::max(0, len_px(p, pp, px, room));
}

Flow::Inset Flow::inset(uint32_t block) const
{
    const BlobStyle& s = block_style(block);
    int px = px_of(s), room = look_.vertical ? look_.h : look_.w;
    int spare = room - std::min(room, kFlowBoxEm * look_.body);
    Inset in;
    in.s0 = std::min(edge(block, 2), spare);
    in.len = room - in.s0 - std::min(edge(block, 3), spare - in.s0);
    bool ip = pct_of(s, kLenIndent);
    int indent = len_px(std::clamp((int)s.indent, ip ? kPctMin : kIndentMin, ip ? kPctMax : kIndentMax), ip, px, room);
    in.indent = std::clamp(indent, -in.s0, std::max(0, in.len - px));
    return in;
}

bool Flow::ruby_in(uint32_t t) const
{
    const BlobRuby* y = r_->ruby;
    const BlobRuby* x =
        std::upper_bound(y, y + r_->rubies, t, [](uint32_t v, const BlobRuby& q) { return v < q.base; });
    return x != y && x[-1].base < t && t < x[-1].base_end;
}

uint32_t Flow::cut_at(uint32_t from, uint32_t seg) const
{
    const BlobRuby* y = r_->ruby;
    const BlobRuby* e = y + r_->rubies;
    uint32_t hi = seg - from <= kFlowPiece ? seg : from + kFlowPiece, extra = 0;
    for (const BlobRuby* x = std::lower_bound(y, e, from, ruby_after); x != e && x->base < hi; x++) {
        extra += x->ruby_end - x->ruby;
        uint32_t most = from + kFlowPiece - std::min(extra, kFlowPiece);
        if (most <= x->base) {
            hi = x->base;
            break;
        }
        hi = std::min(hi, most);
    }
    if (hi >= seg)
        return seg;
    const char* t = r_->text;
    while (hi > from + 1 && ((uint8_t)t[hi] & 0xC0) == 0x80)
        hi--;
    for (uint32_t k = hi; k > from;) {
        uint32_t q = k - 1;
        while (q > from && ((uint8_t)t[q] & 0xC0) == 0x80)
            q--;
        const char* p = t + q;
        uint32_t a = utf8_next(p, t + k);
        p = t + k;
        uint32_t b = utf8_next(p, t + seg);
        if (breaks(a, b) && !ruby_in(k))
            return k;
        k = q;
    }
    const BlobRuby* rb = std::upper_bound(y, e, hi, [](uint32_t v, const BlobRuby& q) { return v < q.base; });
    return rb != y && from < rb[-1].base && hi < rb[-1].base_end ? rb[-1].base : hi;
}

uint32_t Flow::unit_at(const Run& r, uint32_t t) const
{
    return (uint32_t)(std::lower_bound(r.u.begin(), r.u.end(), t, [](const Unit& x, uint32_t v) { return x.b < v; }) -
                      r.u.begin());
}

void Flow::piece(Run& r)
{
    const char* t = r_->text;
    uint32_t end = block_end(r.block);
    const void* nl = memchr(t + r.at, '\n', std::min<size_t>(end - r.at, kFlowPiece + 1));
    r.seg = nl ? (uint32_t)((const char*)nl - t) : end;
    if (r.pic < alone_.size() && alone_[r.pic].block == r.block)
        r.seg = std::min(r.seg, std::max(r.at + 1, r_->pic[alone_[r.pic].pic].text));
    r.pb = r.at;
    r.pe = cut_at(r.at, r.seg);
    r.laid = r.whole = true;
    r.u.clear();
    r.g.clear();
    r.ruby.clear();
    r.pre.clear();
    r.rows.clear();
    for (uint32_t a = r.pb; a < r.pe;) {
        uint32_t b = std::max(a + 1, run_end(a, r.pe));
        const BlobStyle& s = style_at(a, r.block);
        if (look_.vertical)
            lay_vertical(r, a, b, s);
        else
            lay_horizontal(r, a, b, s);
        a = b;
    }
    for (size_t k = 0; k < r.u.size(); k++) {
        Unit& x = r.u[k];
        bool zw = x.b >= 3 && memcmp(t + x.b - 3, "\xE2\x80\x8B", 3) == 0;
        x.hold = k > 0 && (x.hold || (!zw && !breaks(r.u[k - 1].c1, x.c0)) || ruby_in(x.b));
        x.hang = x.c0 == x.c1 && (x.c0 == 0x3001 || x.c0 == 0x3002);
    }
    rubies(r);
    if (!look_.vertical)
        rows(r);
}

void Flow::lay_vertical(Run& r, uint32_t a, uint32_t b, const BlobStyle& s)
{
    TextStyle st = text_style(s);
    fonts_.vertical_units(st, std::string_view(r_->text + a, b - a), turn_of(s), v_, vu_);
    r.whole = r.whole && v_.complete;
    uint32_t g0 = (uint32_t)r.g.size();
    for (const VerticalLine::G& q : v_.g)
        r.g.push_back({q.gid, q.face, q.angle, q.x64, q.y64, 0});
    Inset in = inset(r.block);
    int64_t room = (int64_t)(in.len - std::max(0, in.indent)) * 64;
    const char* t = r_->text;
    auto last_cp = [t](uint32_t from, uint32_t to) {
        const char* p = t + from;
        uint32_t c = 0;
        while (p < t + to)
            c = utf8_next(p, t + to);
        return c;
    };
    for (const VerticalUnit& x : vu_) {
        Unit k;
        k.b = a + x.b;
        k.e = a + x.e;
        k.c0 = x.c0;
        k.c1 = x.c1;
        k.g0 = g0 + (uint32_t)x.g0;
        k.g1 = g0 + (uint32_t)x.g1;
        k.len = x.len;
        k.adv = std::max(x.len + st.track64, kAdvanceMinPx * 64);
        k.px = (uint16_t)st.px;
        k.space = x.blank && x.c0 == ' ';
        bool split = k.len > room;
        for (size_t j = x.g0 + 1; split && j < x.g1; j++)
            split = v_.g[j].byte >= v_.g[j - 1].byte;
        if (!split) {
            r.u.push_back(k);
            continue;
        }
        Unit p = k;
        int32_t at = 0, y0 = v_.g[x.g0].y64;
        for (size_t j = x.g0; j < x.g1; j++) {
            int32_t sj = v_.g[j].y64 - y0;
            if (j > x.g0 && v_.g[j].byte > v_.g[j - 1].byte && sj > at) {
                p.e = a + v_.g[j].byte;
                p.g1 = g0 + (uint32_t)j;
                p.len = p.adv = sj - at;
                p.c1 = last_cp(p.b, p.e);
                r.u.push_back(p);
                const char* q = t + p.e;
                p.c0 = utf8_next(q, t + k.e);
                p.b = p.e;
                p.g0 = p.g1;
                p.hold = true;
                at = sj;
            }
            r.g[g0 + j].y64 -= at;
        }
        p.e = k.e;
        p.g1 = k.g1;
        p.c1 = k.c1;
        p.len = std::max(k.len - at, 0);
        p.adv = std::max(p.len + st.track64, kAdvanceMinPx * 64);
        r.u.push_back(p);
    }
}

void Flow::lay_horizontal(Run& r, uint32_t a, uint32_t b, const BlobStyle& s)
{
    TextStyle st = text_style(s);
    std::shared_ptr<const TextLayout> l = fonts_.layout(st, std::string_view(r_->text + a, b - a), Dir::Ltr, 0);
    fonts_.run_into(gr_, st, *l, 0, l->text.size());
    const GlyphRun& run = gr_;
    r.whole = r.whole && l->complete && run.complete;
    size_t u0 = r.u.size(), n = run.g.size();
    for (size_t k = 0; k < n;) {
        size_t j = k + 1;
        while (j < n && run.g[j].byte == run.g[k].byte)
            j++;
        Unit x;
        x.b = a + run.g[k].byte;
        x.g0 = (uint32_t)r.g.size();
        for (size_t q = k; q < j; q++) {
            const GlyphRun::G& o = run.g[q];
            r.g.push_back({o.gid, o.face, 0, o.x64 + o.dx64 - run.g[k].x64, o.dy64, 0});
        }
        x.g1 = (uint32_t)r.g.size();
        x.len = (j < n ? run.g[j].x64 : run.width64) - run.g[k].x64;
        x.adv = std::max(x.len, kAdvanceMinPx * 64);
        x.px = (uint16_t)st.px;
        r.u.push_back(x);
        k = j;
    }
    std::sort(r.u.begin() + (long)u0, r.u.end(),
              [](const Unit& p, const Unit& q) { return p.b != q.b ? p.b < q.b : p.g0 < q.g0; });
    const char* t = r_->text;
    for (size_t k = u0; k < r.u.size(); k++) {
        Unit& x = r.u[k];
        x.e = k + 1 < r.u.size() ? r.u[k + 1].b : b;
        const char* p = t + x.b;
        if (x.e > x.b)
            x.c0 = x.c1 = utf8_next(p, t + x.e);
        while (p < t + x.e)
            x.c1 = utf8_next(p, t + x.e);
        x.space = x.c0 == ' ';
    }
}

void Flow::rubies(Run& r)
{
    const BlobRuby* y = r_->ruby;
    const BlobRuby* end = y + r_->rubies;
    const BlobRuby* x = std::lower_bound(y, end, r.pb, ruby_after);
    int64_t room = (int64_t)inset(r.block).len * 64;
    for (; x != end && x->base < r.pe; x++) {
        if (x->base_end > r.pe)
            continue;
        uint32_t u0 = unit_at(r, x->base), u1 = unit_at(r, x->base_end);
        if (u0 >= u1)
            continue;
        const BlobStyle& s = style_at(x->base, r.block);
        Ruby q;
        q.u0 = u0;
        q.u1 = u1;
        q.px = r.u[u0].px;
        q.rpx = (uint16_t)ruby_size(q.px);
        q.g0 = (uint32_t)r.g.size();
        TextStyle rs = text_style(s);
        rs.px = q.rpx;
        rs.track64 = 0;
        std::string_view text(r_->pool + x->ruby, x->ruby_end - x->ruby);
        if (look_.vertical) {
            fonts_.vertical_units(rs, text, turn_of(s), v_, vu_);
            r.whole = r.whole && v_.complete;
            int pen = 0;
            for (const VerticalUnit& k : vu_) {
                for (size_t i = k.g0; i < k.g1; i++) {
                    const VerticalLine::G& o = v_.g[i];
                    r.g.push_back({o.gid, o.face, o.angle, o.x64, o.y64 + pen, pen + k.len});
                }
                pen += k.len;
            }
            q.len = pen;
        } else {
            std::shared_ptr<const TextLayout> l = fonts_.layout(rs, text, Dir::Ltr, 0);
            fonts_.run_into(gr_, rs, *l, 0, l->text.size());
            const GlyphRun& run = gr_;
            r.whole = r.whole && l->complete && run.complete;
            for (size_t k = 0; k < run.g.size(); k++) {
                const GlyphRun::G& o = run.g[k];
                r.g.push_back({o.gid, o.face, 0, o.x64 + o.dx64, o.dy64,
                               k + 1 < run.g.size() ? run.g[k + 1].x64 : run.width64});
            }
            q.len = run.width64;
        }
        q.g1 = (uint32_t)r.g.size();
        int64_t base = 0;
        for (uint32_t k = u0; k < u1; k++)
            base += r.u[k].adv;
        if (q.len > base && q.len <= room && x->base_end - x->base <= kRubySpread) {
            int64_t extra = q.len - base, n = u1 - u0;
            for (uint32_t k = u0; k < u1; k++) {
                r.u[k].spread = (int)(extra / n + (k + 1 == u1 ? extra % n : 0));
                r.u[k].adv += r.u[k].spread;
            }
        }
        r.ruby.push_back(q);
    }
}

void Flow::rows(Run& r)
{
    size_t n = r.u.size();
    r.pre.assign(n + 1, 0);
    for (size_t k = 0; k < n; k++)
        r.pre[k + 1] = r.pre[k] + r.u[k].adv;
    Inset in = inset(r.block);
    struct Rows {
        const Flow& f;
        const Run& r;
        size_t n;
        uint32_t pb;
        int indent;
        bool top;
        size_t at(size_t v) const { return f.unit_at(r, pb + (uint32_t)v); }
    };
    Rows c{*this, r, n, r.pb, in.indent, r.pb == block_start(r.block)};
    auto width = [&c](size_t b, size_t e) {
        size_t i = c.at(b), j = c.at(e);
        if (j - i > kLineUnits)
            return INT_MAX;
        int64_t w = c.r.pre[j] - c.r.pre[i];
        if (j > i && c.r.u[j - 1].hang)
            w -= c.r.u[j - 1].adv;
        if (b == 0 && c.top)
            w += (int64_t)c.indent * 64;
        return (int)std::min<int64_t>(w, INT_MAX);
    };
    auto step = [&c](size_t p, size_t e) {
        size_t j = c.at(p + 1);
        return j < c.n ? std::max(p + 1, std::min(e, (size_t)(c.r.u[j].b - c.pb))) : e;
    };
    auto cuts = [&c](size_t q) {
        size_t j = c.at(q);
        return j >= c.n || c.r.u[j].b != c.pb + q || !c.r.u[j].hold;
    };
    wrap_ranges(r.rows, std::string_view(r_->text + r.pb, r.pe - r.pb), in.len * 64, SIZE_MAX, width, step, false,
                false, cuts);
}

uint32_t Flow::column(const Run& r, uint32_t a, int64_t room64) const
{
    uint32_t n = (uint32_t)r.u.size(), cut = a;
    int64_t pen = 0;
    for (uint32_t k = a; k < n; k++) {
        const Unit& x = r.u[k];
        if (k > a && !x.hold)
            cut = k;
        if (k - a >= kLineUnits)
            return k;
        if (k > a && pen + x.len + x.spread > room64) {
            if ((x.hang && (k + 1 == n || !r.u[k + 1].hold)) || x.space)
                return k + 1;
            return cut > a ? cut : k;
        }
        pen += x.adv;
    }
    return n;
}

bool Flow::line(Run& r, Line& ln)
{
    const char* t = r_->text;
    uint32_t bs = block_start(r.block), end = block_end(r.block);
    ln = Line{};
    ln.b = r.at;
    if (t[r.at] == '\n') {
        ln.px = px_of(block_style(r.block));
        ln.pitch = pitch_of(block_style(r.block), ln.px);
        ln.next = r.at + 1;
        return true;
    }
    if (!r.laid || r.at < r.pb || r.at >= r.pe)
        piece(r);
    if (!r.whole) {
        r.laid = false;
        return false;
    }
    uint32_t n = (uint32_t)r.u.size();
    uint32_t after = r.pe < r.seg ? r.pe : r.seg + (r.seg < end && t[r.seg] == '\n' ? 1 : 0);
    if (look_.vertical) {
        uint32_t a = unit_at(r, r.at);
        bool lead = r.at == bs || t[r.at - 1] == '\n';
        while (!lead && a < n && r.u[a].space)
            a++;
        if (a >= n) {
            r.at = after;
            return false;
        }
        Inset in = inset(r.block);
        uint32_t e = column(r, a, (int64_t)(in.len - (r.u[a].b == bs ? in.indent : 0)) * 64);
        if (e == n && r.pe < r.seg && r.u[a].b > r.pb) {
            r.at = r.u[a].b;
            r.laid = false;
            return false;
        }
        ln.u0 = a;
        ln.u1 = e;
        ln.b = r.u[a].b;
        ln.next = e < n ? r.u[e].b : after;
    } else {
        size_t i = (size_t)(std::lower_bound(r.rows.begin(), r.rows.end(), (size_t)(r.at - r.pb),
                                             [](const std::pair<size_t, size_t>& q, size_t v) { return q.first < v; }) -
                            r.rows.begin());
        if (i >= r.rows.size()) {
            r.at = after;
            return false;
        }
        bool last = i + 1 == r.rows.size();
        if (last && r.pe < r.seg && i > 0) {
            r.at = r.pb + (uint32_t)r.rows[i].first;
            r.laid = false;
            return false;
        }
        ln.b = r.pb + (uint32_t)r.rows[i].first;
        ln.u0 = unit_at(r, ln.b);
        ln.u1 = unit_at(r, r.pb + (uint32_t)r.rows[i].second);
        ln.next = last ? after : r.pb + (uint32_t)r.rows[i + 1].first;
    }
    for (uint32_t k = ln.u0; k < ln.u1; k++)
        ln.px = std::max(ln.px, (int)r.u[k].px);
    if (!ln.px)
        ln.px = px_of(block_style(r.block));
    ln.pitch = pitch_of(block_style(r.block), ln.px);
    return true;
}

uint32_t Flow::line_glyphs(const Run& r, const Line& ln) const
{
    uint32_t n = 0;
    for (uint32_t k = ln.u0; k < ln.u1; k++)
        n += r.u[k].g1 - r.u[k].g0;
    auto at = std::lower_bound(r.ruby.begin(), r.ruby.end(), ln.u0, [](const Ruby& q, uint32_t v) { return q.u0 < v; });
    for (; at != r.ruby.end() && at->u0 < ln.u1; at++)
        n += at->g1 - at->g0;
    return n;
}

void Flow::find_pics()
{
    alone_.clear();
    const BlobBlock* bk = r_->block;
    for (uint32_t i = 0; i < r_->pics; i++) {
        const BlobPic& p = r_->pic[i];
        uint64_t area = (uint64_t)p.w * p.h;
        if (!area || area > kIllustrationPxMax)
            continue;
        uint32_t k = (uint32_t)(std::upper_bound(bk, bk + r_->blocks, p.src,
                                                 [](uint32_t v, const BlobBlock& x) { return v < x.src; }) -
                                bk);
        Alone a;
        a.pic = i;
        a.block = lead_ ? k : k ? k - 1 : 0;
        uint32_t t = block_start(a.block), e = block_end(a.block);
        while (t < e && (memchr(" \t\n", r_->text[t], 3) || (t + 2 <= e && memcmp(r_->text + t, "\xC2\xA0", 2) == 0)))
            t += r_->text[t] == '\xC2' ? 2 : 1;
        const BlobStyle& s = r_->style[p.style];
        const BlobStyle& text = block_style(a.block);
        int px = px_of(s);
        int64_t box[4];
        for (int d = 0; d < 4; d++)
            box[d] = len_px(s.box[d], pct_of(s, kLenBox0 + d), px, d & 1 ? look_.h : look_.w);
        int64_t w = std::max<int64_t>(1, ((int64_t)p.w * look_.unit + kHalf) >> kFxBits);
        int64_t h = std::max<int64_t>(1, ((int64_t)p.h * look_.unit + kHalf) >> kFxBits);
        auto wide = [&](int64_t to) {
            h = std::max<int64_t>(1, h * to / w);
            w = to;
        };
        auto tall = [&](int64_t to) {
            w = std::max<int64_t>(1, w * to / h);
            h = to;
        };
        if (box[1] > 0)
            tall(box[1]);
        if (box[0] > 0 && (box[1] <= 0 || w > box[0]))
            wide(box[0]);
        for (int64_t to : {box[2], (int64_t)look_.w})
            if (to > 0 && w > to)
                wide(to);
        for (int64_t to : {box[3], (int64_t)look_.h})
            if (to > 0 && h > to)
                tall(to);
        if (t < e && (look_.vertical ? w : h) <= pitch_of(text, px_of(text)))
            continue;
        a.w = (int)w;
        a.h = (int)h;
        alone_.push_back(a);
    }
}

Flow::Next Flow::picture(Run& r, FlowLaid* out)
{
    const Alone& a = alone_[r.pic];
    int run = look_.vertical ? a.w : a.h, room = look_.vertical ? look_.w : look_.h, gap = look_.body / 2;
    int at = r.open ? r.used + std::max({r.gap, r.rim, gap}) : 0;
    if (r.open && (at + run > room || r.pics >= kPagePics))
        return Next::Page;
    if (out && out->pics < kPagePics)
        out->pic[out->pics++] = {r_->pic[a.pic].entry,
                                 (int16_t)(look_.vertical ? look_.w - at - a.w : (look_.w - a.w) / 2),
                                 (int16_t)(look_.vertical ? (look_.h - a.h) / 2 : at), (int16_t)a.w, (int16_t)a.h};
    bool opened = !r.open;
    if (opened) {
        r.top = r_->pic[a.pic].text;
        r.head = a.pic;
    }
    r.used = at + run;
    r.gap = 0;
    r.rim = gap;
    r.pics++;
    r.pic++;
    r.open = true;
    return opened ? Next::Open : Next::Line;
}

Flow::Next Flow::next(Run& r, FlowLaid* out)
{
    if (r.pic < alone_.size() && r.block >= alone_[r.pic].block && r_->pic[alone_[r.pic].pic].text <= r.at)
        return picture(r, out);
    if (r.at >= block_end(r.block)) {
        if (r.block + 1 >= blocks())
            return Next::End;
        uint32_t was = r.block++;
        r.at = block_start(r.block);
        r.laid = false;
        r.gap = std::max(edge(was, 1), edge(r.block, 0));
        if (r.open && (block_style(was).after == (uint8_t)ReadBreak::Page ||
                       block_style(r.block).before == (uint8_t)ReadBreak::Page))
            return Next::Page;
        return Next::Step;
    }
    if (!r.open && r_->text[r.at] == '\n') {
        r.at++;
        return Next::Step;
    }
    if (!r.open)
        r.top = r.at;
    Line ln;
    if (!line(r, ln))
        return r.whole ? Next::Step : Next::Wait;
    uint32_t n = ln.u1 - ln.u0, glyphs = line_glyphs(r, ln);
    int at = r.open ? r.used + std::max(r.gap, r.rim) : 0, room = look_.vertical ? look_.w : look_.h;
    if (r.open && (at + ln.pitch > room || r.units + n > kPageUnits || r.glyphs + glyphs > kPageGlyphs))
        return Next::Page;
    if (out)
        emit(r, ln, at, *out);
    bool opened = !r.open;
    r.used = at + ln.pitch;
    r.gap = r.rim = 0;
    r.units += n;
    r.glyphs += glyphs;
    r.open = true;
    r.at = ln.next;
    return opened ? Next::Open : Next::Line;
}

void Flow::emit(const Run& r, const Line& ln, int at, FlowLaid& out)
{
    Inset in = inset(r.block);
    const BlobStyle& s = block_style(r.block);
    int64_t first = ln.b == block_start(r.block) ? (int64_t)in.indent * 64 : 0, len = 0, keep = 0;
    for (uint32_t k = ln.u0; k < ln.u1; k++) {
        len += r.u[k].adv;
        if (!r.u[k].space && !r.u[k].hang)
            keep = len;
    }
    int64_t pen = (int64_t)in.s0 * 64 + first, slack = std::max<int64_t>(0, (int64_t)in.len * 64 - first - keep);
    if (s.align == (uint8_t)ReadAlign::Center)
        pen += slack / 2;
    else if (s.align == (uint8_t)ReadAlign::End || s.align == (uint8_t)ReadAlign::Right)
        pen += slack;
    int64_t axis = look_.vertical ? (int64_t)(look_.w - at - ln.pitch) * 64 + ln.px * 32
                                  : (int64_t)(at + ln.pitch) * 64 - ln.px * 32;
    auto base = [&](int64_t mid, int px) {
        int a = fonts_.ascent(px), d = fonts_.descent(px);
        return mid - px * 32 + (a + d > 0 ? (int64_t)px * 64 * a / (a + d) : (int64_t)px * 64);
    };
    int64_t line_base = look_.vertical ? 0 : base(axis, ln.px);
    auto put = [&](const Mark& m, int64_t x64, int64_t y64, int px) {
        int64_t x = (x64 + 32) >> 6, y = (y64 + 32) >> 6;
        if (out.n >= out.cap || x < INT16_MIN || x > INT16_MAX || y < INT16_MIN || y > INT16_MAX)
            return;
        out.g[out.n++] = {m.gid, m.face, (uint16_t)px, (int16_t)x, (int16_t)y, m.angle, 0};
    };
    size_t ri = (size_t)(std::lower_bound(r.ruby.begin(), r.ruby.end(), ln.u0,
                                          [](const Ruby& q, uint32_t v) { return q.u0 < v; }) -
                         r.ruby.begin());
    for (uint32_t k = ln.u0; k < ln.u1; k++) {
        const Unit& x = r.u[k];
        for (; ri < r.ruby.size() && r.ruby[ri].u0 == k; ri++) {
            const Ruby& q = r.ruby[ri];
            int64_t span = 0;
            for (uint32_t j = q.u0; j < std::min(q.u1, ln.u1); j++)
                span += r.u[j].adv;
            int64_t from = pen + std::max<int64_t>(0, (span - q.len) / 2);
            int64_t off = (int64_t)ruby_off(q.px, q.rpx) * 64, ruby_base = look_.vertical ? 0 : base(axis - off, q.rpx);
            for (uint32_t j = q.g0; j < q.g1; j++) {
                const Mark& m = r.g[j];
                if (q.len > span && m.end64 > span)
                    continue;
                if (look_.vertical)
                    put(m, axis + off + m.x64, from + m.y64, q.rpx);
                else
                    put(m, from + m.x64, ruby_base + m.y64, q.rpx);
            }
        }
        for (uint32_t j = x.g0; j < x.g1; j++) {
            const Mark& m = r.g[j];
            if (look_.vertical)
                put(m, axis + m.x64, pen + x.spread / 2 + m.y64, x.px);
            else
                put(m, pen + x.spread / 2 + m.x64, line_base + m.y64, x.px);
        }
        pen += x.adv;
    }
}

void Flow::start(Run& r, const FlowPage& p)
{
    r.block = block_of(p.text);
    r.at = r.top = p.text;
    close(r);
    r.pic = 0;
    while (r.pic < alone_.size()) {
        const BlobPic& q = r_->pic[alone_[r.pic].pic];
        if (p.src & kPagePic ? q.src >= p.at() : q.text > p.text)
            break;
        r.pic++;
    }
    if (p.src & kPagePic && r.pic < alone_.size())
        r.block = std::min(alone_[r.pic].block, blocks() ? blocks() - 1 : 0);
}

void Flow::close(Run& r)
{
    r.open = r.laid = false;
    r.used = r.gap = r.rim = 0;
    r.units = r.glyphs = r.pics = 0;
    r.head = UINT32_MAX;
}

bool Flow::faces_ready()
{
    if (serif_ && !fonts_.serif_ready())
        return false;
    if (ahead_ >= r_->text_n)
        return true;
    uint32_t e = std::min(r_->text_n - ahead_, kAheadBytes) + ahead_;
    while (e < r_->text_n && (r_->text[e] & 0xC0) == 0x80)
        e++;
    if (fonts_.text_ahead(std::string_view(r_->text + ahead_, e - ahead_)))
        return false;
    ahead_ = e;
    return e == r_->text_n;
}

FlowStep Flow::paginate()
{
    if (done_)
        return part_ == ReadPart::None ? FlowStep::Done : FlowStep::Refused;
    if (!faces_ready())
        return FlowStep::More;
    if (give_)
        give_();
    int64_t until = prof::mono_ns() + kWarmPassNs;
    for (;;) {
        Next k = next(pag_, nullptr);
        if (k == Next::Open) {
            uint32_t src = pag_.head == UINT32_MAX ? src_at(pag_.top) : r_->pic[pag_.head].src | kPagePic;
            if (index_->n >= kPagesMax || !index_->push(*arena_, {src, pag_.top})) {
                part_ = index_->n >= kPagesMax ? ReadPart::Pages : ReadPart::Size;
                end_ = index_->n;
                done_ = true;
                return FlowStep::Refused;
            }
        } else if (k == Next::Page) {
            close(pag_);
        } else if (k == Next::Wait) {
            part_ = ReadPart::Size;
            end_ = index_->n;
            done_ = true;
            return FlowStep::Refused;
        } else if (k == Next::End) {
            end_ = index_->n;
            done_ = true;
            return FlowStep::Done;
        }
        if (prof::mono_ns() >= until)
            return FlowStep::More;
    }
}

FlowStep Flow::lay(uint32_t page, FlowLaid& out)
{
    if (page >= pages() || !out.g || out.cap < kPageGlyphs || (lay_page_ == page && lay_out_ != &out))
        return FlowStep::Refused;
    if (!faces_ready())
        return FlowStep::More;
    if (give_)
        give_();
    if (lay_page_ != page) {
        const FlowPage& p = (*index_)[first_ + page];
        start(lay_, p);
        out.n = out.pics = 0;
        lay_out_ = &out;
        lay_page_ = page;
        prime_ = UINT32_MAX;
    }
    int64_t until = prof::mono_ns() + kWarmPassNs;
    while (prime_ == UINT32_MAX) {
        Next k = next(lay_, &out);
        if (k == Next::Page || k == Next::End) {
            if (!out.n && out.pics == 1) {
                out.pic[0].x = (int16_t)((look_.w - out.pic[0].w) / 2);
                out.pic[0].y = (int16_t)((look_.h - out.pic[0].h) / 2);
            }
            prime_ = 0;
            break;
        }
        if (k == Next::Wait) {
            part_ = ReadPart::Size;
            lay_out_ = nullptr;
            lay_page_ = UINT32_MAX;
            return FlowStep::Refused;
        }
        if (prof::mono_ns() >= until)
            return FlowStep::More;
    }
    while (prime_ < out.n) {
        const FlowGlyph& q = out.g[prime_++];
        fonts_.prime_glyph(q.face, q.px, (int)q.gid, q.angle);
        if (prime_ < out.n && prof::mono_ns() >= until)
            return FlowStep::More;
    }
    lay_out_ = nullptr;
    lay_page_ = UINT32_MAX;
    return FlowStep::Done;
}

void Flow::paint(Canvas& c, const FlowLaid& l, int x, int y, uint32_t rgb)
{
    if (give_)
        give_();
    for (uint32_t at = 0; at < l.n; at++) {
        const FlowGlyph& q = l.g[at];
        int reach = 2 * q.px + 2, gx = x + q.x, gy = y + q.y;
        if (c.clip().intersect(Rect{gx - reach, gy - reach, gx + reach, gy + reach}).empty())
            continue;
        fonts_.put_glyph(c, q.face, q.px, (int)q.gid, q.angle, gx, gy, rgb);
    }
}

}
