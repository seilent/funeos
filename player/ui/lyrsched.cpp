#include "lyrsched.h"

#include <algorithm>
#include <cmath>

#include "../core/fx.h"
#include "../gfx/bidi.h"
#include "../lib/util.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr double kRoot2 = 1.41421356237309505;
constexpr double kWalk = 0.6180340;
constexpr double kSmaller = 1.0 / 3.0;
constexpr int64_t kHeldMs = 4000;
constexpr double kHeldRate = 2.5;
constexpr int64_t kPunchyMs = 2000;
constexpr uint32_t kPunchyGlyphs = 12;
constexpr int64_t kAheadMs = 5000;
constexpr int64_t kPassMs = 6000;
constexpr int64_t kSplitWindowMs = 3000;
constexpr int kRowsMax = 3;
constexpr int kSmallMax = 4;
constexpr int kDecideLines = 4;
constexpr int kSplitParts = 2;
constexpr double kGiantUpTop = 120;
constexpr double kGiantDiagHead = 142;

double num(fx v) { return v / 65536.0; }
int64_t ms_of(fx v) { return (int64_t)std::llround(v / 65536.0); }
int64_t secs_of(fx v) { return (int64_t)std::llround(v / 65536.0 * 1000); }
double frac(double x) { return x - std::floor(x); }
double walk(int k) { return frac(0.5 + kWalk * k); }

int64_t pass_end(const std::vector<LyrSched::Section>& secs, int section, int64_t end, int64_t whoosh, int64_t gap)
{
    int64_t out = end + kPassMs;
    if ((size_t)section + 1 < secs.size())
        out = std::min(out, std::max(end, secs[(size_t)section + 1].lead - whoosh - gap));
    return out;
}

uint64_t mix(uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

bool cjk(uint32_t c)
{
    return (c >= 0x1100 && c <= 0x11FF) || (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF) ||
           (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF) || (c >= 0x20000 && c <= 0x3FFFF);
}

bool space(uint32_t c) { return c == ' ' || c == '\t' || c == 0x3000; }

bool phrase(uint32_t c)
{
    return c == ',' || c == ';' || c == 0x3001 || c == 0xFF0C || c == 0x3002 || c == 0xFF01 || c == 0xFF1F;
}

bool tail_break(uint32_t c) { return c == ',' || c == 0x3001 || c == 0xFF0C || c == ' '; }

struct Cp {
    uint32_t c = 0, byte = 0, next = 0;
};

std::vector<Cp> points(const std::string& s, uint32_t b0, uint32_t b1)
{
    std::vector<Cp> v;
    const char* p = s.data() + b0;
    const char* e = s.data() + b1;
    while (p < e) {
        Cp cp;
        cp.byte = (uint32_t)(p - s.data());
        cp.c = utf8_next(p, e);
        cp.next = (uint32_t)(p - s.data());
        v.push_back(cp);
    }
    return v;
}

uint32_t glyphs(const std::vector<Cp>& v)
{
    uint32_t n = 0;
    for (const Cp& c : v)
        n += !space(c.c);
    return n;
}

}

LyrSched::Config LyrSched::Config::board(double hr)
{
    Config c;
    double ppu = num(tok::u);
    auto px = [&](fx u) { return num(u) * ppu / hr; };
    c.size[(int)Cls::Giant] = num(tok::saverGiant);
    c.size[(int)Cls::Large] = num(tok::saverLarge);
    c.size[(int)Cls::Row] = num(tok::saverRow);
    c.size[(int)Cls::Small] = num(tok::saverSmall);
    c.size_cjk[(int)Cls::Giant] = num(tok::saverGiantCjk);
    c.size_cjk[(int)Cls::Large] = num(tok::saverLargeCjk);
    c.size_cjk[(int)Cls::Row] = num(tok::saverRow);
    c.size_cjk[(int)Cls::Small] = num(tok::saverSmall);
    c.diag[(int)Cls::Giant] = {px(tok::motion_saverLyrPoolGiantDiagLo), px(tok::motion_saverLyrPoolGiantDiagHi)};
    c.up[(int)Cls::Giant] = {px(tok::motion_saverLyrPoolGiantUpLo), px(tok::motion_saverLyrPoolGiantUpHi)};
    c.diag[(int)Cls::Row] = {px(tok::motion_saverLyrPoolRowDiagLo), px(tok::motion_saverLyrPoolRowDiagHi)};
    c.up[(int)Cls::Row] = {px(tok::motion_saverLyrPoolRowUpLo), px(tok::motion_saverLyrPoolRowUpHi)};
    c.diag[(int)Cls::Large] = c.up[(int)Cls::Large] = {px(tok::motion_saverLyrPoolLargeLo),
                                                       px(tok::motion_saverLyrPoolLargeHi)};
    c.diag[(int)Cls::Small] = c.up[(int)Cls::Small] = {px(tok::motion_saverLyrPoolSmallLo),
                                                       px(tok::motion_saverLyrPoolSmallHi)};
    c.speed_min = px(tok::motion_saverLyrSpeedMin);
    c.speed_max = px(tok::motion_saverLyrSpeedMax);
    c.slide = px(tok::motion_saverLyrSlide);
    c.gap = px(tok::saverLyrGap);
    c.size_sum = num(tok::saverLyrSizeSum);
    c.size_sum_up = num(tok::saverLyrSizeSumUp);
    c.dim = num(tok::type_npNext_alpha);
    c.lead = ms_of(tok::motion_saverLyrLead);
    c.look = ms_of(tok::motion_saverLyrLook);
    c.read = ms_of(tok::motion_saverLyrRead);
    c.slide_min = ms_of(tok::motion_saverLyrSlideMin);
    c.brk = ms_of(tok::motion_saverLyrBreak);
    c.scene = ms_of(tok::motion_saverLyrScene);
    c.section_min = secs_of(tok::motion_saverLyrSectionMin);
    c.section_max = secs_of(tok::motion_saverLyrSectionMax);
    c.whoosh = ms_of(tok::motion_saverWhoosh);
    c.gap_max = c.gap_next = ms_of(tok::motion_saverGapMax);
    c.lit = ms_of(tok::motion_lyricSlide);
    c.k1 = {px(tok::saverK1Shift), ms_of(tok::motion_saverK1Entry)};
    c.a1 = {px(tok::saverA1Shift), ms_of(tok::motion_saverA1Entry)};
    c.e1 = {px(tok::saverE1Shift), ms_of(tok::motion_saverE1Entry)};
    return c;
}

LyrSched::Span LyrSched::span(int angle, double d1, double d2) const
{
    if (angle == 0)
        return {-w_ds_ / 2, w_ds_ / 2};
    double rw = kRoot2 * w_ds_ / 2, rh = kRoot2 * h_ds_ / 2;
    if (angle > 0)
        return {std::max(d2 - rw, -d1 - rh), std::min(d1 + rw, -d2 + rh)};
    return {std::max(-d1 - rw, d2 - rh), std::min(-d2 + rw, d1 + rh)};
}

void LyrSched::set(const std::vector<LrcLine>& lines, uint32_t crc, int w, int h, double hr, const Config& c,
                   Measure m)
{
    text_.clear();
    lines_.clear();
    parts_.clear();
    sections_.clear();
    groups_.clear();
    giants_.clear();
    cfg_ = c;
    measure_ = std::move(m);
    crc_ = crc;
    w_ds_ = w / hr;
    h_ds_ = h / hr;
    measures_ = released_ = 0;
    measure_at_ = decide_at_ = drop_at_ = 0;
    split_ = Split();
    for (const LrcLine& src : lines) {
        std::vector<Cp> cps = points(src.text, 0, (uint32_t)src.text.size());
        if (!glyphs(cps)) {
            if (!lines_.empty() && (lines_.back().end < 0 || lines_.back().end > src.ms))
                lines_.back().end = src.ms;
            continue;
        }
        Line l;
        l.byte0 = (uint32_t)text_.size();
        text_ += src.text;
        l.byte1 = (uint32_t)text_.size();
        l.t = src.ms;
        l.end = src.end_ms >= 0 ? src.ms + src.end_ms : -1;
        for (LrcWord wd : src.words) {
            wd.byte += l.byte0;
            l.words.push_back(wd);
        }
        std::vector<Cp> v = points(text_, l.byte0, l.byte1);
        uint32_t n = 0, k = 0;
        for (const Cp& p : v)
            if (!space(p.c)) {
                n++;
                k += cjk(p.c);
            }
        l.cjk = 2 * k > n;
        l.glyphs = n;
        lines_.push_back(std::move(l));
    }
    kinds();
    build_sections();
}

void LyrSched::kinds()
{
    size_t n = lines_.size();
    auto same = [&](size_t i, size_t j) {
        const Line& a = lines_[i];
        const Line& b = lines_[j];
        return a.byte1 - a.byte0 == b.byte1 - b.byte0 &&
               text_.compare(a.byte0, a.byte1 - a.byte0, text_, b.byte0, b.byte1 - b.byte0) == 0;
    };
    for (size_t j = 0; j < n; j++) {
        Line& l = lines_[j];
        l.walk = (int)j;
        l.kind = Kind::Normal;
        for (size_t i = 0; i < j; i++) {
            if (!same(i, j))
                continue;
            bool run = (j + 1 < n && i + 1 < j && same(i + 1, j + 1)) || (i > 0 && same(i - 1, j - 1));
            if (run) {
                l.kind = Kind::Chorus;
                l.walk = lines_[i].walk;
                break;
            }
        }
        if (l.kind == Kind::Chorus)
            continue;
        int64_t window = window_of(j);
        int64_t sung = l.end >= 0 ? l.end - l.t : window;
        if (sung >= kHeldMs && l.glyphs * 1000.0 / (double)sung < kHeldRate)
            l.kind = Kind::Held;
        else if (window < kPunchyMs && l.glyphs <= kPunchyGlyphs)
            l.kind = Kind::Punchy;
    }
}

int64_t LyrSched::window_of(size_t j) const
{
    if (j + 1 < lines_.size())
        return lines_[j + 1].t - lines_[j].t;
    return cfg_.read;
}

int64_t LyrSched::entry_max() const { return std::max({cfg_.k1.ms, cfg_.a1.ms, cfg_.e1.ms}); }

int64_t LyrSched::read_end(size_t j) const
{
    const Line& l = lines_[j];
    int64_t a = l.t - cfg_.lead, e = a + cfg_.read;
    if (j + 1 < lines_.size())
        e = std::min(e, lines_[j + 1].t - cfg_.lead);
    if (l.end >= 0)
        e = std::min(e, std::max(a, (int64_t)l.end));
    return e;
}

void LyrSched::build_sections()
{
    size_t n = lines_.size();
    if (!n)
        return;
    std::vector<size_t> starts{0};
    std::vector<Break> gaps;
    for (size_t j = 0; j + 1 < n; j++) {
        int64_t gap = lines_[j + 1].t - cfg_.lead - entry_max() - read_end(j);
        if (gap < cfg_.brk)
            continue;
        starts.push_back(j + 1);
        gaps.push_back(gap - cfg_.brk - 2 * cfg_.whoosh - 2 * cfg_.gap_max >= cfg_.scene ? Break::Long : Break::Short);
    }
    gaps.push_back(Break::None);
    std::vector<size_t> cut;
    std::vector<Break> ends;
    for (size_t k = 0; k < starts.size(); k++) {
        size_t a = starts[k], b = k + 1 < starts.size() ? starts[k + 1] - 1 : n - 1;
        while (true) {
            cut.push_back(a);
            int64_t t0 = lines_[a].t - cfg_.lead;
            if (read_end(b) - t0 <= cfg_.section_max)
                break;
            size_t best = 0;
            int64_t most = 0;
            for (size_t j = a; j < b; j++) {
                int64_t at = lines_[j + 1].t - cfg_.lead - t0, w = lines_[j + 1].t - lines_[j].t;
                if (at >= cfg_.section_min && at <= cfg_.section_max && w >= kSplitWindowMs && w > most) {
                    most = w;
                    best = j + 1;
                }
            }
            if (!best)
                break;
            ends.push_back(Break::Short);
            a = best;
        }
        ends.push_back(gaps[k]);
    }
    int prev = -1;
    static constexpr int kAngles[] = {45, -45, 0};
    for (size_t k = 0; k < cut.size(); k++) {
        Section s;
        s.first = (uint32_t)cut[k];
        s.last = (uint32_t)(k + 1 < cut.size() ? cut[k + 1] - 1 : n - 1);
        uint64_t h = mix(((uint64_t)crc_ << 32) ^ (uint64_t)k);
        int pick;
        if (prev < 0) {
            pick = (int)(h % 3);
        } else {
            int other[2], m = 0;
            for (int i = 0; i < 3; i++)
                if (i != prev)
                    other[m++] = i;
            pick = other[h % 2];
        }
        prev = pick;
        s.angle = kAngles[pick];
        s.lead = lines_[s.first].t - cfg_.lead - entry_max();
        s.end = read_end(s.last);
        s.gap = ends[k];
        for (uint32_t j = s.first; j <= s.last; j++)
            lines_[j].section = (int)k;
        sections_.push_back(s);
    }
}

double LyrSched::row_len(const Line& l, Cls c, uint32_t b0, uint32_t b1) const
{
    const Run& r = l.run[(int)c];
    double x0 = 0, x1 = 0;
    bool any = false;
    for (const Glyph& g : r.g) {
        if (g.byte < b0 || g.byte >= b1 || g.x1 <= g.x0)
            continue;
        if (!any) {
            x0 = g.x0;
            x1 = g.x1;
            any = true;
        } else {
            x0 = std::min(x0, g.x0);
            x1 = std::max(x1, g.x1);
        }
    }
    return any ? x1 - x0 : 0;
}

std::vector<uint32_t> LyrSched::breaks(uint32_t b0, uint32_t b1, int level) const
{
    std::vector<uint32_t> v;
    std::vector<Cp> cps = points(text_, b0, b1);
    bool pending = false;
    for (size_t i = 1; i < cps.size(); i++) {
        const Cp& p = cps[i - 1];
        const Cp& q = cps[i];
        pending = pending || phrase(p.c) || (level >= 1 && space(p.c)) || (level >= 2 && (cjk(p.c) || cjk(q.c)));
        if (pending && !space(q.c)) {
            v.push_back(q.byte);
            pending = false;
        }
    }
    return v;
}

bool LyrSched::wrap(const Line& l, uint32_t b0, uint32_t b1, Cls c, int rows, std::vector<Row>& out) const
{
    out.clear();
    std::vector<uint32_t> at{b0};
    if (rows > 1) {
        std::vector<uint32_t> br = breaks(b0, b1, 2);
        if ((int)br.size() < rows - 1)
            return false;
        std::vector<uint32_t> before;
        std::vector<Cp> cps = points(text_, b0, b1);
        uint32_t n = 0;
        size_t ci = 0;
        for (uint32_t x : br) {
            while (ci < cps.size() && cps[ci].byte < x)
                n += !space(cps[ci++].c);
            before.push_back(n);
        }
        while (ci < cps.size())
            n += !space(cps[ci++].c);
        size_t from = 0;
        for (int k = 1; k < rows; k++) {
            uint32_t want = n * (uint32_t)k / (uint32_t)rows;
            size_t best = from;
            for (size_t i = from; i + (size_t)(rows - k) <= br.size(); i++) {
                uint32_t d = before[i] > want ? before[i] - want : want - before[i];
                uint32_t e = before[best] > want ? before[best] - want : want - before[best];
                if (d < e)
                    best = i;
            }
            at.push_back(br[best]);
            from = best + 1;
        }
    }
    at.push_back(b1);
    for (size_t i = 0; i + 1 < at.size(); i++) {
        Row r;
        r.byte0 = at[i];
        r.byte1 = at[i + 1];
        r.cls = c;
        r.len = row_len(l, c, r.byte0, r.byte1);
        r.thick = l.run[(int)c].thick;
        if (r.len <= 0)
            return false;
        out.push_back(r);
    }
    return true;
}

bool LyrSched::rows_of(const Part& p, const Cand& c, std::vector<Row>& out) const
{
    const Line& l = lines_[p.line];
    if (!c.mixed)
        return wrap(l, p.byte0, p.byte1, c.cls, c.rows, out);
    std::vector<Cp> cps = points(text_, p.byte0, p.byte1);
    uint32_t cut = 0;
    for (size_t i = cps.size(); i-- > 1;)
        if (tail_break(cps[i - 1].c)) {
            cut = cps[i].byte;
            break;
        }
    if (!cut || cut >= p.byte1)
        return false;
    std::vector<Row> head;
    if (!wrap(l, p.byte0, cut, Cls::Row, c.rows, head))
        return false;
    std::vector<Row> tail;
    if (!wrap(l, cut, p.byte1, Cls::Large, 1, tail))
        return false;
    out = head;
    out.push_back(tail[0]);
    return true;
}

double LyrSched::size_of(const Row& r) const
{
    return r.cjk ? cfg_.size_cjk[(int)r.cls] : cfg_.size[(int)r.cls];
}

LyrSched::Pool LyrSched::pool(Cls c, int angle) const
{
    Pool p = angle == 0 ? cfg_.up[(int)c] : cfg_.diag[(int)c];
    p.hi = std::min(p.hi, cfg_.speed_max);
    p.lo = std::min(p.lo, p.hi);
    return p;
}

double LyrSched::speed(Kind k, Cls c, int angle, int walk_k, double cap) const
{
    Pool p = pool(c, angle);
    double v;
    switch (k) {
    case Kind::Chorus:
        v = p.lo + (p.hi - p.lo) * (0.5 + 0.5 * walk(walk_k));
        break;
    case Kind::Held:
        v = p.lo;
        break;
    case Kind::Punchy:
        v = p.hi;
        break;
    default:
        v = p.lo + (p.hi - p.lo) * walk(walk_k);
        break;
    }
    return std::max(std::min(v, cap), cfg_.speed_min);
}

std::vector<const LyrSched::Group*> LyrSched::live(int section, int64_t from, int64_t to) const
{
    std::vector<const Group*> v;
    for (const Group& g : groups_)
        if (g.section == section && g.s < to && g.out + cfg_.whoosh > from)
            v.push_back(&g);
    return v;
}

bool LyrSched::giant_live(int section, int64_t from, int64_t to) const
{
    const Giant* gi = giant(section);
    return gi && gi->live && gi->s < to && gi->out + cfg_.whoosh > from;
}

bool LyrSched::place(Group& g, const std::vector<const Group*>& near, bool with_giant, double r_s) const
{
    double thick = 0;
    for (const Row& r : g.rows)
        thick += r.thick;
    struct Band {
        double lo, hi;
    };
    std::vector<Band> taken;
    for (const Group* o : near)
        taken.push_back({o->lo, o->hi});
    if (with_giant) {
        const Giant* gi = giant(g.section);
        taken.push_back({gi->across - gi->thick / 2, gi->across + gi->thick / 2});
    }
    std::vector<double> at{0};
    for (const Band& b : taken) {
        at.push_back(b.hi + cfg_.gap + thick / 2);
        at.push_back(b.lo - cfg_.gap - thick / 2);
    }
    int prefer = 1;
    const Group* last = nullptr;
    for (const Group* o : near)
        if (!last || o->first > last->first)
            last = o;
    if (last)
        prefer = (last->lo + last->hi) / 2 > 0 ? -1 : 1;
    if (g.kind == Kind::Chorus)
        prefer = lines_[parts_[g.first].line].walk % 2 ? -1 : 1;
    std::sort(at.begin(), at.end(), [&](double x, double y) {
        double ax = std::round(std::fabs(x) * 100), ay = std::round(std::fabs(y) * 100);
        if (ax != ay)
            return ax < ay;
        return (x * prefer > 0) > (y * prefer > 0);
    });
    for (double c : at) {
        double lo = c - thick / 2, hi = c + thick / 2;
        if (g.angle == 0 && (lo < -h_ds_ / 2 || hi > h_ds_ / 2))
            continue;
        bool hit = false;
        for (const Band& b : taken)
            hit = hit || (lo < b.hi + cfg_.gap - 1e-9 && hi > b.lo - cfg_.gap + 1e-9);
        if (hit)
            continue;
        double y = lo, cap = 1e18;
        bool fits = true;
        for (Row& r : g.rows) {
            r.across = y + r.thick / 2;
            Span sp = span(g.angle, y, y + r.thick);
            double ch = sp.hi - sp.lo;
            if (r.len + cfg_.speed_min * r_s > ch) {
                fits = false;
                break;
            }
            cap = std::min(cap, (ch - r.len) / r_s);
            y += r.thick;
        }
        if (!fits)
            continue;
        g.lo = lo;
        g.hi = hi;
        g.v = cap;
        return true;
    }
    return false;
}

std::vector<LyrSched::Part> LyrSched::make_parts(uint32_t j, const std::vector<uint32_t>& cuts) const
{
    const Line& l = lines_[j];
    int64_t a0 = l.t - cfg_.lead, rend = read_end(j), rlen = std::max<int64_t>(rend - a0, 1);
    std::vector<Part> v;
    std::vector<uint32_t> at{l.byte0};
    at.insert(at.end(), cuts.begin(), cuts.end());
    at.push_back(l.byte1);
    uint32_t before = 0;
    for (size_t k = 0; k + 1 < at.size(); k++) {
        Part p;
        p.line = j;
        p.byte0 = at[k];
        p.byte1 = at[k + 1];
        p.glyphs = glyphs(points(text_, p.byte0, p.byte1));
        p.t = l.t + (l.glyphs ? rlen * before / l.glyphs : 0);
        if (k > 0)
            for (const LrcWord& wd : l.words)
                if (wd.byte >= p.byte0 && wd.byte < p.byte1) {
                    p.t = l.t + std::clamp<int64_t>(wd.ms, 0, rlen - 1);
                    break;
                }
        if (!v.empty())
            p.t = std::max(p.t, v.back().t);
        before += p.glyphs;
        p.a = p.t - cfg_.lead;
        p.section = l.section;
        p.cjk = l.cjk;
        v.push_back(p);
    }
    for (size_t k = 0; k < v.size(); k++)
        v[k].end = std::max(v[k].a + 1, std::min({k + 1 < v.size() ? v[k + 1].a : rend, v[k].a + cfg_.read, rend}));
    return v;
}

std::vector<uint32_t> LyrSched::cut_at(uint32_t j, size_t parts) const
{
    std::vector<uint32_t> cuts;
    size_t from = 0;
    for (size_t k = 1; k < parts; k++) {
        uint32_t want = (uint32_t)((uint64_t)lines_[j].glyphs * k / parts);
        size_t best = from;
        for (size_t i = from; i + (parts - k) <= split_.br.size(); i++) {
            uint32_t d = split_.before[i] > want ? split_.before[i] - want : want - split_.before[i];
            uint32_t e = split_.before[best] > want ? split_.before[best] - want : want - split_.before[best];
            if (d < e)
                best = i;
        }
        cuts.push_back(split_.br[best]);
        from = best + 1;
    }
    return cuts;
}

bool LyrSched::take_parts(uint32_t j, const std::vector<Part>& v)
{
    Line& l = lines_[j];
    l.part0 = (uint32_t)parts_.size();
    l.parts = (uint32_t)v.size();
    for (Part p : v) {
        p.walk = l.walk;
        p.kind = l.kind;
        parts_.push_back(p);
    }
    split_ = Split();
    return true;
}

void LyrSched::probe(uint32_t j, Probe kind, const std::vector<uint32_t>& cuts)
{
    split_.probe = make_parts(j, cuts);
    split_.probe_i = 0;
    split_.probe_bad = false;
    split_.kind = kind;
}

void LyrSched::next_probe(uint32_t j)
{
    const Line& l = lines_[j];
    while (split_.level <= 2) {
        if (!split_.ready) {
            split_.br = breaks(l.byte0, l.byte1, split_.level);
            split_.before.clear();
            std::vector<Cp> cps = points(text_, l.byte0, l.byte1);
            uint32_t n = 0;
            size_t ci = 0;
            for (uint32_t x : split_.br) {
                while (ci < cps.size() && cps[ci].byte < x)
                    n += !space(cps[ci++].c);
                split_.before.push_back(n);
            }
            split_.lo = 2;
            split_.hi = split_.br.size() + 1;
            split_.top = false;
            split_.ready = true;
            if (split_.hi < split_.lo) {
                split_.level++;
                split_.ready = false;
                continue;
            }
        }
        if (!split_.top) {
            split_.top = true;
            probe(j, Probe::Top, cut_at(j, split_.hi));
            return;
        }
        if (split_.lo < split_.hi) {
            split_.mid = (split_.lo + split_.hi) / 2;
            probe(j, Probe::Mid, cut_at(j, split_.mid));
            return;
        }
        split_.kind = Probe::Done;
        return;
    }
    split_.kind = Probe::Fail;
}

bool LyrSched::split(uint32_t j)
{
    if (split_.line != j) {
        split_ = Split();
        split_.line = j;
        probe(j, Probe::One, {});
    }
    for (int n = 0; n < kSplitParts && split_.probe_i < split_.probe.size(); n++)
        if (!fits_alone(split_.probe[split_.probe_i++])) {
            split_.probe_bad = true;
            split_.probe_i = split_.probe.size();
        }
    if (split_.probe_i < split_.probe.size())
        return false;
    bool fit = !split_.probe_bad;
    switch (split_.kind) {
    case Probe::One:
        if (fit)
            return take_parts(j, split_.probe);
        split_.last = split_.probe;
        break;
    case Probe::Top:
        split_.last = split_.probe;
        if (fit) {
            split_.found = split_.probe;
        } else {
            split_.level++;
            split_.ready = false;
        }
        break;
    case Probe::Mid:
        if (fit) {
            split_.found = split_.probe;
            split_.hi = split_.mid;
        } else {
            split_.lo = split_.mid + 1;
        }
        break;
    default:
        break;
    }
    next_probe(j);
    if (split_.kind == Probe::Done)
        return take_parts(j, split_.found);
    if (split_.kind == Probe::Fail)
        return take_parts(j, split_.last);
    return false;
}

bool LyrSched::fits_alone(const Part& p) const
{
    int angle = sections_[p.section].angle;
    double r_s = std::max<int64_t>(p.end - p.a, 1) / 1000.0;
    for (const Cand& c : kOrder) {
        Group g;
        g.angle = angle;
        g.section = p.section;
        if (!rows_of(p, c, g.rows))
            continue;
        if (place(g, {}, false, r_s))
            return true;
    }
    return false;
}

int64_t LyrSched::tick(int64_t s, int64_t budget_us)
{
    int64_t spent = 0;
    face_wait_ = false;
    while (measure_at_ < lines_.size() && lines_[measure_at_].t - cfg_.lead - cfg_.look - entry_max() <= s + kAheadMs &&
           spent < budget_us) {
        Line& l = lines_[measure_at_];
        bool all = true;
        for (int c = 0; c < kClasses && spent < budget_us; c++) {
            if (l.measured[c])
                continue;
            Run r;
            r.ready = true;
            std::string_view line = std::string_view(text_).substr(l.byte0, l.byte1 - l.byte0);
            double x = 0;
            for (std::string_view piece : bidi_pieces(line)) {
                Run q;
                spent += measure_(piece, (Cls)c, l.cjk, q);
                double end = x;
                for (Glyph g : q.g) {
                    g.byte += l.byte0 + (uint32_t)(piece.data() - line.data());
                    g.x0 += x;
                    g.x1 += x;
                    end = std::max(end, g.x1);
                    r.g.push_back(g);
                }
                r.thick = std::max(r.thick, q.thick);
                r.ready = r.ready && q.ready;
                if (!r.ready)
                    break;
                x = end;
            }
            measures_++;
            if (r.ready) {
                l.run[c] = std::move(r);
                l.measured[c] = true;
            } else {
                all = false;
                face_wait_ = true;
                break;
            }
        }
        for (int c = 0; c < kClasses; c++)
            all = all && l.measured[c];
        if (!all)
            break;
        if (l.parts == 0 && !split(measure_at_))
            break;
        measure_at_++;
    }
    for (int n = 0; decide_at_ < measure_at_ && n < kDecideLines; n++) {
        const Line& l = lines_[decide_at_];
        for (uint32_t k = 0; k < l.parts; k++)
            decide(l.part0 + k, s);
        decide_at_++;
    }
    drop_measures(s);
    return spent;
}

void LyrSched::decide(uint32_t i, int64_t now)
{
    const Part& p = parts_[i];
    const Section& sec = sections_[p.section];
    bool first = !giant(p.section);
    int angle = sec.angle;
    bool last_part = p.line == sec.last && i + 1 == lines_[p.line].part0 + lines_[p.line].parts;
    int64_t a = p.a, end = p.end;
    if (!groups_.empty() && groups_.back().section == p.section && released_ < groups_.size() && join(i, end))
        return;
    Entry entry = Entry::Ease;
    Shape shape = angle == 0 ? cfg_.k1 : cfg_.a1;
    if (p.kind == Kind::Held)
        shape = cfg_.e1;
    if (p.kind == Kind::Chorus || p.kind == Kind::Punchy)
        entry = Entry::Slide;
    if (entry == Entry::Ease && live(p.section, a - shape.ms, a).size() >= 2)
        entry = Entry::Slide;
    Span full = span(angle, 0, 0);
    int64_t slide = std::max<int64_t>(cfg_.slide_min, (int64_t)std::ceil((full.hi - full.lo) / cfg_.slide * 1000));
    int64_t start = entry == Entry::Ease ? a - shape.ms : a - slide;
    bool late = start - cfg_.look < now;
    if (late && start < now) {
        entry = Entry::Slide;
        start = a - slide;
    }
    if (first)
        make_giant(p, angle, start);
    bool smaller = p.kind == Kind::Normal && walk(p.walk) < kSmaller;
    auto search = [&](const std::vector<const Group*>& near, bool gl, Group& pick) {
        bool found = false, big = std::any_of(near.begin(), near.end(), [](const Group* o) {
            return o->rows[0].cls == Cls::Giant;
        });
        for (const Cand& c : kOrder) {
            if (c.cls == Cls::Giant && (gl || big))
                continue;
            Group g;
            g.first = g.last = i;
            g.section = p.section;
            g.angle = angle;
            g.kind = p.kind;
            if (!rows_of(p, c, g.rows))
                continue;
            for (Row& r : g.rows) {
                r.part = i;
                r.cjk = p.cjk;
                r.lit = a;
            }
            double r_s = std::max<int64_t>(end - a, 1) / 1000.0;
            if (!place(g, near, gl, r_s) || !size_ok(g, near, p.section, start, end, gl))
                continue;
            pick = g;
            if (found || !smaller)
                return true;
            found = true;
        }
        return found;
    };
    std::vector<const Group*> near = live(p.section, start, end);
    bool gl = giant_live(p.section, start, end);
    Group pick;
    bool ok = search(near, gl, pick);
    if (!ok && gl && search(near, false, pick)) {
        for (Giant& gi : giants_)
            if (gi.section == p.section)
                gi.out = std::max(gi.s, start - cfg_.whoosh);
        gl = false;
        ok = true;
    }
    if (!ok) {
        std::vector<const Group*> kept;
        bool safe = true;
        for (const Group* o : near) {
            if ((size_t)(o - groups_.data()) < released_)
                kept.push_back(o);
            else if (o->a + cfg_.slide_min > start - cfg_.whoosh)
                safe = false;
        }
        bool cut = safe && kept.size() < near.size();
        if (cut && search(kept, gl, pick)) {
            ok = true;
        } else if (cut && gl && search(kept, false, pick)) {
            for (Giant& gi : giants_)
                if (gi.section == p.section)
                    gi.out = std::max(gi.s, start - cfg_.whoosh);
            gl = false;
            ok = true;
        }
        if (ok) {
            for (size_t k = released_; k < groups_.size(); k++)
                if (groups_[k].section == p.section && groups_[k].out + cfg_.whoosh > start)
                    groups_[k].out = std::max(groups_[k].a + cfg_.slide_min, start - cfg_.whoosh);
            near = kept;
        }
    }
    int64_t after = -1;
    if (!ok && search({}, false, pick)) {
        for (const Group* o : near)
            after = std::max(after, o->out + cfg_.whoosh);
        if (gl)
            for (Giant& gi : giants_)
                if (gi.section == p.section)
                    gi.out = std::max(gi.s, std::max(after, start) - cfg_.whoosh);
        near.clear();
        gl = false;
        entry = Entry::Slide;
        ok = true;
    }
    if (!ok)
        return;
    Group& g = pick;
    double cap = g.v;
    g.v = speed(p.kind, g.rows[0].cls, angle, p.walk, cap);
    g.size = 0;
    for (const Row& r : g.rows)
        g.size += size_of(r);
    const Group* next = nullptr;
    for (const Group* o : near)
        if (!next || std::fabs((o->lo + o->hi) / 2 - (g.lo + g.hi) / 2) <
                         std::fabs((next->lo + next->hi) / 2 - (g.lo + g.hi) / 2))
            next = o;
    if (next)
        g.sign = -next->sign;
    else if (gl)
        g.sign = -giant(p.section)->sign;
    else if (angle == 0)
        g.sign = -1;
    else
        g.sign = mix(((uint64_t)crc_ << 32) ^ (0x80000000ull | i)) & 1 ? 1 : -1;
    g.entry = entry;
    g.a = a;
    g.end = end;
    align(g);
    entry_times(g, shape);
    g.s = g.a - g.shift_t;
    g.d = g.s - cfg_.look;
    int64_t from = std::max(after, late ? now : -1);
    if (from > g.s) {
        g.entry = Entry::Slide;
        g.s = from;
        g.d = std::min(g.d, from);
        g.a = std::max(a, from + g.shift_t);
        if (end - g.a < cfg_.slide_min + cfg_.whoosh)
            return;
        align(g);
        entry_times(g, shape);
        g.a = std::max(g.a, g.s + g.shift_t);
        g.late = g.a > a;
    }
    if (g.d < now)
        g.d = now;
    g.exit = last_part || p.kind == Kind::Held ? Exit::Pass : Exit::Whoosh;
    g.out = exit_at(i, g.exit, end);
    for (Giant& gi : giants_)
        if (gi.section == p.section && gi.live && gi.out > g.s && clash(g, gi))
            gi.out = std::max(gi.s, g.s - cfg_.whoosh);
    groups_.push_back(g);
}

void LyrSched::entry_times(Group& g, const Shape& shape) const
{
    if (g.entry == Entry::Slide) {
        double far = 0;
        for (const Row& r : g.rows)
            far = std::max(far, r.shift);
        int64_t te = std::max<int64_t>(cfg_.slide_min, (int64_t)std::ceil(far / cfg_.slide * 1000));
        g.shift_t = g.fade_t = te;
        g.shift = 0;
    } else {
        g.shift = shape.shift;
        g.shift_t = shape.ms;
        g.fade_t = 0;
    }
}

bool LyrSched::join(uint32_t i, int64_t end)
{
    const Part& p = parts_[i];
    Group& g = groups_.back();
    const Part& q = parts_[g.last];
    Cls c = g.rows[0].cls;
    int cap = c == Cls::Small ? kSmallMax : kRowsMax;
    if (c == Cls::Giant || (int)g.rows.size() >= cap || p.t - q.t >= cfg_.slide_min + cfg_.whoosh)
        return false;
    std::vector<Row> add;
    if (!wrap(lines_[p.line], p.byte0, p.byte1, c, 1, add))
        return false;
    Row r = add[0];
    r.part = i;
    r.cjk = p.cjk;
    r.dim = true;
    r.lit = p.a;
    r.across = g.hi + r.thick / 2;
    double hi = g.hi + r.thick;
    if (g.angle == 0 && hi > h_ds_ / 2)
        return false;
    double r_s = std::max<int64_t>(end - g.a, 1) / 1000.0;
    std::vector<Row> rows = g.rows;
    rows.push_back(r);
    for (const Row& x : rows) {
        Span sp = span(g.angle, x.across - x.thick / 2, x.across + x.thick / 2);
        if (x.len + g.v * r_s > sp.hi - sp.lo + 1e-9)
            return false;
    }
    std::vector<const Group*> near;
    for (const Group* o : live(p.section, g.s, end))
        if (o != &g)
            near.push_back(o);
    for (const Group* o : near)
        if (g.lo < o->hi + cfg_.gap && hi > o->lo - cfg_.gap)
            return false;
    const Giant* gi = giant(p.section);
    if (gi && giant_live(p.section, g.s, end) && g.lo < gi->across + gi->thick / 2 + cfg_.gap &&
        hi > gi->across - gi->thick / 2 - cfg_.gap)
        return false;
    Group h = g;
    h.rows = rows;
    h.hi = hi;
    if (!size_ok(h, near, p.section, g.s, end, true))
        return false;
    const Section& sec = sections_[(size_t)p.section];
    bool last = p.line == sec.last && i + 1 == lines_[p.line].part0 + lines_[p.line].parts;
    h.last = i;
    h.end = end;
    h.size = 0;
    for (const Row& x : h.rows)
        h.size += size_of(x);
    h.exit = last || p.kind == Kind::Held ? Exit::Pass : Exit::Whoosh;
    h.out = exit_at(i, h.exit, end);
    align(h);
    if (h.entry == Entry::Slide)
        for (Row& x : h.rows)
            x.shift = std::min(x.shift, cfg_.slide * h.shift_t / 1000.0);
    g = h;
    return true;
}

bool LyrSched::clash(const Group& g, const Giant& gi) const
{
    double lo = gi.across - gi.thick / 2, hi = gi.across + gi.thick / 2;
    return g.lo < hi + cfg_.gap && g.hi > lo - cfg_.gap;
}

bool LyrSched::size_ok(const Group& g, const std::vector<const Group*>& near, int section, int64_t from,
                       int64_t to, bool gl) const
{
    double sum = 0;
    for (const Row& r : g.rows)
        sum += size_of(r);
    for (const Group* o : near)
        sum += o->size;
    if (gl && giant_live(section, from, to))
        sum += giant(section)->size;
    return sum <= (g.angle == 0 ? cfg_.size_sum_up : cfg_.size_sum) + 1e-9;
}

void LyrSched::align(Group& g) const
{
    double r_s = std::max<int64_t>(g.end - g.a, 1) / 1000.0;
    for (Row& r : g.rows) {
        Span sp = span(g.angle, r.across - r.thick / 2, r.across + r.thick / 2);
        double slack = std::max(0.0, sp.hi - sp.lo - r.len - g.v * r_s);
        r.at = g.sign > 0 ? sp.lo + slack / 2 : sp.hi - slack / 2 - r.len;
        r.shift = r.len + slack / 2;
    }
}

int64_t LyrSched::exit_at(uint32_t i, Exit e, int64_t end) const
{
    const Part& p = parts_[i];
    if (e == Exit::Whoosh) {
        const Line& l = lines_[p.line];
        if (i + 1 < l.part0 + l.parts)
            return parts_[i + 1].a;
        if (p.line + 1 < lines_.size())
            return lines_[p.line + 1].t - cfg_.lead;
        return end;
    }
    return pass_end(sections_, p.section, end, cfg_.whoosh, cfg_.gap_next);
}

void LyrSched::make_giant(const Part& p, int angle, int64_t start)
{
    const Line& l = lines_[p.line];
    std::vector<Cp> cps = points(text_, l.byte0, l.byte1);
    Giant gi;
    gi.section = p.section;
    for (const Cp& c : cps)
        if (!space(c.c)) {
            gi.byte0 = c.byte;
            gi.byte1 = c.next;
            gi.cjk = cjk(c.c);
            break;
        }
    gi.len = row_len(l, Cls::Giant, gi.byte0, gi.byte1);
    gi.thick = l.run[(int)Cls::Giant].thick;
    gi.size = gi.cjk ? cfg_.size_cjk[(int)Cls::Giant] : cfg_.size[(int)Cls::Giant];
    gi.angle = angle;
    gi.sign = angle == 0 ? -1 : 1;
    gi.across = (angle == 0 ? kGiantUpTop : kGiantDiagHead) + gi.thick / 2;
    Pool pl = pool(Cls::Giant, angle);
    gi.v = pl.lo + (pl.hi - pl.lo) * walk(p.walk);
    Shape shape = angle == 0 ? cfg_.k1 : cfg_.a1;
    gi.shift = shape.shift;
    gi.shift_t = shape.ms;
    gi.s = start;
    gi.d = start - cfg_.look;
    gi.a = start + shape.ms;
    Span sp = span(angle, gi.across - gi.thick / 2, gi.across - gi.thick / 2);
    gi.at = gi.sign > 0 ? sp.lo : sp.hi - gi.len;
    gi.out = gi.a + (int64_t)std::ceil(std::max(sp.hi - sp.lo, 0.0) / std::max(gi.v, 1e-6) * 1000);
    gi.out = std::min(gi.out, std::max(gi.a, sections_[p.section].end));
    gi.live = gi.len > 0;
    giants_.push_back(gi);
}

const LyrSched::Cand LyrSched::kOrder[12] = {
    {Cls::Giant, 1, false}, {Cls::Large, 1, false}, {Cls::Row, 1, true},    {Cls::Row, 1, false},
    {Cls::Row, 2, true},    {Cls::Row, 2, false},   {Cls::Row, 3, true},    {Cls::Row, 3, false},
    {Cls::Small, 1, false}, {Cls::Small, 2, false}, {Cls::Small, 3, false}, {Cls::Small, 4, false}};

const LyrSched::Giant* LyrSched::giant(int section) const
{
    for (const Giant& g : giants_)
        if (g.section == section)
            return &g;
    return nullptr;
}

std::vector<LyrSched::Group> LyrSched::due(int64_t s) { return due(s, -1); }

std::vector<LyrSched::Group> LyrSched::due(int64_t s, int section)
{
    std::vector<Group> v;
    while (released_ < groups_.size() && groups_[released_].d <= s) {
        const Group& g = groups_[released_];
        if (section >= 0 && g.section < section) {
            released_++;
            continue;
        }
        if ((section >= 0 && g.section > section) || held(released_))
            break;
        v.push_back(g);
        released_++;
    }
    return v;
}

bool LyrSched::held(size_t k) const
{
    if (k + 1 != groups_.size())
        return false;
    const Group& g = groups_[k];
    const Part& q = parts_[g.last];
    const Line& l = lines_[q.line];
    uint32_t next = q.line + 1;
    return g.last + 1 == l.part0 + l.parts && next < lines_.size() && lines_[next].section == g.section &&
           lines_[next].t - q.t < cfg_.slide_min + cfg_.whoosh && decide_at_ <= next;
}

void LyrSched::set_gap(int64_t ms)
{
    cfg_.gap_next = ms;
    for (size_t k = released_; k < groups_.size(); k++) {
        Group& g = groups_[k];
        if (g.exit != Exit::Pass)
            continue;
        const Line& l = lines_[parts_[g.last].line];
        bool tail = parts_[g.last].line == sections_[(size_t)g.section].last && g.last + 1 == l.part0 + l.parts;
        int64_t out = exit_at(g.last, Exit::Pass, g.end);
        g.out = tail ? out : std::min(g.out, out);
    }
}

int64_t LyrSched::wake_at(int64_t s, int section) const
{
    if (split_.line != UINT32_MAX || decide_at_ < measure_at_)
        return s + 1;
    int64_t w = -1;
    auto take = [&](int64_t t) {
        t = std::max<int64_t>(s + 1, t);
        if (w < 0 || t < w)
            w = t;
    };
    if (measure_at_ < lines_.size() && !face_wait_)
        take(lines_[measure_at_].t - cfg_.lead - cfg_.look - entry_max() - kAheadMs);
    size_t k = released_;
    while (k < groups_.size() && section >= 0 && groups_[k].section < section)
        k++;
    if (k < groups_.size() && (section < 0 || groups_[k].section == section) && !held(k))
        take(groups_[k].d);
    return w;
}

int LyrSched::section_at(int64_t s) const
{
    int k = -1;
    for (size_t i = 0; i < sections_.size(); i++)
        if (sections_[i].lead <= s)
            k = (int)i;
    return k;
}

int64_t LyrSched::section_out(int section) const
{
    if (section < 0 || (size_t)section >= sections_.size())
        return -1;
    const Section& sec = sections_[(size_t)section];
    if (decide_at_ <= sec.last)
        return -1;
    int64_t out = -1;
    bool tail = false;
    for (const Group& g : groups_)
        if (g.section == section) {
            out = std::max(out, g.out);
            tail = tail || parts_[g.last].line == sec.last;
        }
    return tail ? out : pass_end(sections_, section, sec.end, cfg_.whoosh, cfg_.gap_next);
}

void LyrSched::resync(int64_t s)
{
    int k = std::max(0, section_at(s));
    if (sections_.empty())
        return;
    const Section& sec = sections_[(size_t)k];
    uint32_t j = sec.first;
    for (uint32_t i = sec.first; i <= sec.last; i++)
        if (lines_[i].t - cfg_.lead <= s)
            j = i;
    groups_.erase(std::remove_if(groups_.begin(), groups_.end(), [&](const Group& g) { return g.section >= k; }),
                  groups_.end());
    giants_.erase(std::remove_if(giants_.begin(), giants_.end(), [&](const Giant& g) { return g.section >= k; }),
                  giants_.end());
    released_ = (uint32_t)groups_.size();
    for (uint32_t k = drop_at_; k < j; k++)
        for (int c = 0; c < kClasses; c++) {
            lines_[k].run[c] = Run();
            lines_[k].measured[c] = false;
        }
    split_ = Split();
    measure_at_ = decide_at_ = drop_at_ = j;
}

void LyrSched::drop_measures(int64_t now)
{
    while (drop_at_ < decide_at_ && read_end(drop_at_) + kPassMs + cfg_.whoosh < now) {
        for (int c = 0; c < kClasses; c++) {
            lines_[drop_at_].run[c] = Run();
            lines_[drop_at_].measured[c] = false;
        }
        drop_at_++;
    }
}

size_t LyrSched::measured_bytes() const
{
    size_t n = 0;
    for (const Line& l : lines_)
        for (int c = 0; c < kClasses; c++)
            n += l.run[c].g.capacity() * sizeof(Glyph);
    return n;
}

}
