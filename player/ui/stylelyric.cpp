#include "style.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <iterator>
#include <string>

#include "../core/curves.h"
#include "../core/log.h"
#include "../core/prof.h"
#include "../gfx/wrap.h"
#include "../lib/lrc.h"
#include "nowplaying.h"

namespace fd::style {

namespace {

constexpr uint16_t kOpTop = 0, kOpText = 1, kOpCover = 2, kOpVeil = 6, kOpLines = 60, kOpTimes = 61, kOpUnder = 90;
constexpr int kX0 = px_of(tok::rail_contentX0), kX1 = px_of(tok::rail_contentX1), kRail = px_of(tok::rail_x0),
              kHead = px_of(tok::rail_statusH), kHeadEnd = 336;
constexpr int kSung = 588, kFirst = 424, kGone = 384, kLast = 1268, kOut = 1276, kRoom = kLast - kFirst;
constexpr int kBase = 40, kSmallH = 38, kSmallBase = 26, kGap = 28, kSmallMost = 3, kSmallWrap = 2, kInk = 2;
constexpr int kMoveMs = ms_of(tok::rail_panelMs), kLightMs = ms_of(tok::rail_answerMs), kBackMs = 4000,
              kPairMs = 300, kLookMs = 10000;
constexpr int kInRows = 40, kInLines = 320, kInRank = 30, kInWords = 294, kInWordsMs = 126;
constexpr int kOutRank = 20, kOutWords = 80, kOutCover = 240, kOutRows = 420, kOutPitch = 50;
constexpr int kTimeBase = 364, kTimeDrop = px_of(tok::rail_homeCover);
constexpr TextStyle kLine{Weight::StyleBold, 40};
constexpr TextStyle kSmall{Weight::StyleRegular, 26};
constexpr LrcRoleKind kRoles[] = {LrcRoleKind::Translit, LrcRoleKind::Translation, LrcRoleKind::Background};

double eased(Curve c, double t, int ms)
{
    int64_t at = std::clamp<int64_t>(std::llround(t * kOne / ms), 0, kOne);
    return std::clamp((double)curve(c, (fx)at) / kOne, 0.0, 1.0);
}

double soft(double t, int ms) { return eased(Curve::Soft, t, ms); }

int px(double v) { return (int)std::lround(v); }

double into(double t) { return kRail * soft(t, kMoveMs); }

double outof(double t) { return kRail - into(t); }

double seen(int y, int h)
{
    double top = (double)(y - kGone) / (kFirst - kGone), low = (double)(kOut - y - h) / (kOut - kLast);
    return std::clamp(std::min(top, low), 0.0, 1.0);
}

double rest(int y, int h) { return y + 1 >= kFirst && y + h <= kLast + 1 ? 1 : 0; }

}

bool Style::lyric_have() const
{
    const LyrFeed& l = lyf_;
    if (!l.can || !l.read || l.hidden || !l.text)
        return false;
    const std::vector<LrcLine>& v = l.text->lines;
    if (v.empty())
        return !l.text->plain.empty();
    return std::any_of(v.begin(), v.end(), [](const LrcLine& i) { return !i.text.empty() || !i.roles.empty(); });
}

bool Style::lyric_own_text() const
{
    const LyrText& t = lyr_.text[lyr_.cur];
    if (!lyric_have() || lyf_.text->track != t.track || lyf_.rev != t.rev)
        return false;
    return t.lines.size() == (t.timed ? lyf_.text->lines.size() : lyf_.text->plain.size());
}

bool Style::lyric_pair() const
{
    int a = sides_[move_.from].screen, b = (int)dest().screen;
    return busy() && ((a == (int)Screen::Np && b == (int)Screen::Lyrics) ||
                      (a == (int)Screen::Lyrics && b == (int)Screen::Np));
}

void Style::lyric_claim()
{
    lyr_ = LyrRun{};
    lyr_.on = true;
    for (int k = 0; k < kTRows; k++)
        if (k / kTRowsSlot != line_slot_ || k % kTRowsSlot >= kTRowsWords)
            t_own_[(size_t)k] = kTLyr;
    next_.done &= ~kSlotNp;
}

void Style::lyric_give()
{
    lyr_ = LyrRun{};
    t_own_ = t_rows();
    t_pair_ = false;
    next_.done &= ~kSlotNp;
    for (int i = 0; i < kTAreas; i++) {
        Rect r = std::exchange(t_area_[i].owed, Rect{});
        if (i >= kTHot)
            dev_hot_[i - kTHot].clear();
        else if (slot_live(i) && i != next_.slot && !r.empty())
            t_bump(i, r);
    }
}

void Style::lyric_yield()
{
    if (lyr_.on && !lyric_side(sides_[front_]) && !(busy() && lyric_side(sides_[move_.to])))
        lyric_give();
}

void Style::lyric_pay()
{
    lyr_.pays = true;
    if (std::exchange(lyr_.times, false))
        bump_times(line_slot_);
    if (!hero_due_.empty()) {
        bump(pl_[kPlText2], std::exchange(hero_due_, Rect{}));
        wt_.text = pl_[kPlText2].ver;
    }
}

bool Style::lyric_rests() const
{
    return lyr_.on && !lyr_.pays && !wt_.shown && !busy() && !lk_.on && lyric_side(sides_[front_]);
}

bool Style::lyric_keeps() const
{
    size_t n = stack_.size();
    return n >= 2 && lyric_side(sides_[front_]) && stack_[n - 1].screen == Screen::Lyrics &&
           stack_[n - 2].screen == Screen::Np && np_side(sides_[1 - front_]);
}

int Style::lyric_kept() const { return !busy() && narrow_ < 0 && !pic_.on && lyric_keeps() ? 1 - front_ : -1; }

std::string Style::lyric_time() const
{
    const Slot& sl = slots_[line_slot_];
    return format_time(sl.second * 1000) + " / " + format_time(sl.now.dur_ms);
}

void Style::lyric_load(int64_t now)
{
    LyrText& t = lyr_.text[lyr_.cur];
    const Lyrics& l = *lyf_.text;
    t = LyrText{};
    t.track = l.track;
    t.rev = lyf_.rev;
    t.timed = !l.lines.empty();
    t.lines.resize(t.timed ? l.lines.size() : l.plain.size());
    lyric_times();
    for (LyrCell& c : lyr_.cell)
        if (c.text == lyr_.cur)
            c = LyrCell{};
    lyr_.at = -1;
    lyr_.hand = lyr_.far = false;
    lyr_.goal = -1;
    for (LyrLight& i : lyr_.light)
        i = LyrLight{};
    lyr_.lit = -1;
    lyr_.ref = t.timed ? std::max(lyric_next(lyf_.sung), 0) : 0;
    lyr_.y = t.timed ? kSung : kFirst;
    if (int k = t.timed ? lrc_at(l.lines, lyf_.sung) : -1; k >= 0 && !t.lines[(size_t)k].gap) {
        lyr_.lit = k;
        lyr_.light[0] = {k, 1, now, true};
    }
    lyric_lay(lyr_.ref, lyr_.y);
    log_info("funeos: style lyrics %u lines, timed %d, at line %d\n", (unsigned)t.lines.size(), (int)t.timed,
             lyr_.ref);
}

void Style::lyric_times()
{
    LyrText& t = lyr_.text[lyr_.cur];
    const Lyrics& l = *lyf_.text;
    t.offset = l.offset_ms;
    for (size_t k = 0; k < t.lines.size(); k++) {
        t.lines[k].ms = t.timed ? l.lines[k].ms : 0;
        t.lines[k].gap = t.timed ? l.lines[k].text.empty() && l.lines[k].roles.empty() : false;
    }
}

void Style::lyric_line(int k)
{
    LyrLine& l = lyr_.text[lyr_.cur].lines[(size_t)k];
    if (l.laid || l.gap || !lyric_own_text())
        return;
    const Lyrics& text = *lyf_.text;
    bool timed = lyr_.text[lyr_.cur].timed;
    int y = 0;
    l.rows.clear();
    auto add = [&](const std::string& s, bool small, size_t most, bool turns) {
        if (s.empty())
            return;
        Dir d = lyric_line_dir(s, lyf_.dir);
        const TextStyle& st = small ? kSmall : kLine;
        for (GlyphRun& g : wrap_runs(fonts_, st, s, d, (kX1 - kX0) * 64, most, turns ? INT_MAX : 1)) {
            LyrRow r;
            r.w = (std::max(g.width64, g.ink_right64) + 63) / 64;
            r.x = d == Dir::Rtl ? kX1 - (g.width64 + 63) / 64 : kX0;
            r.y = y;
            r.small = small;
            l.whole = l.whole && g.complete;
            r.run = std::move(g);
            if (!small && timed)
                lyric_stops(k, r);
            l.rows.push_back(std::move(r));
            y += small ? kSmallH : kTRowH;
        }
    };
    l.whole = true;
    add(timed ? text.lines[(size_t)k].text : text.plain[(size_t)k], false, SIZE_MAX,
        !timed || text.lines[(size_t)k].words.empty());
    l.main = (int)l.rows.size();
    static const std::vector<LrcRole> kPlain;
    const std::vector<LrcRole>& roles = timed ? text.lines[(size_t)k].roles : kPlain;
    for (LrcRoleKind kind : kRoles)
        for (const LrcRole& r : roles)
            if (size_t n = l.rows.size() - (size_t)l.main; r.kind == kind && !r.text.empty() && n < kSmallMost) {
                add(r.text, true, std::min<size_t>(r.line || kind == LrcRoleKind::Translation ? kSmallMost
                                                                                              : kSmallWrap,
                                                   kSmallMost - n),
                    r.words.empty());
                break;
            }
    l.h = y;
    l.laid = true;
}

void Style::lyric_stops(int k, LyrRow& r)
{
    const std::vector<LrcLine>& all = lyf_.text->lines;
    const LrcLine& l = all[(size_t)k];
    if (l.words.empty())
        return;
    int64_t next = (size_t)k + 1 < all.size() ? all[(size_t)k + 1].ms - l.ms : INT32_MAX;
    std::vector<LetterBox> boxes;
    std::vector<LetterSpan> letters;
    row_letters(fonts_, r.run, boxes, letters);
    for (size_t i = 0; i < l.words.size(); i++) {
        uint32_t from = l.words[i].byte, to = UINT32_MAX;
        for (const LrcWord& w : l.words)
            to = w.byte > from ? std::min<uint32_t>(to, w.byte) : to;
        LyrStop s;
        s.at = l.words[i].ms;
        s.end = std::max(s.at + 1, (int32_t)std::min<int64_t>(lrc_word_end(l, l.words, i, next, false), INT32_MAX));
        uint32_t first = 0, last = 0;
        bool any = false;
        for (const LetterSpan& t : letters) {
            if (t.byte < from || t.byte >= to)
                continue;
            int x0 = r.x + t.x0 / 64, x1 = r.x + (t.x1 + 63) / 64;
            first = any ? first : t.byte;
            last = t.byte;
            s.x0 = any ? std::min(s.x0, x0) : x0;
            s.x1 = any ? std::max(s.x1, x1) : x1;
            any = true;
        }
        s.left = last != first ? last < first : r.x > kX0;
        if (any && s.x1 > s.x0)
            r.stops.push_back(s);
    }
    std::stable_sort(r.stops.begin(), r.stops.end(), [](const LyrStop& a, const LyrStop& b) { return a.at < b.at; });
    LyrSpan span[kLyrSeen];
    for (const LyrStop& s : r.stops)
        r.whole = r.whole || lyric_pieces(r, span, lyric_spans(r, (s.at + s.end) / 2, span, kLyrSeen)) > kLyrPieces;
}

int Style::lyric_spans(const LyrRow& r, int64_t into, LyrSpan* out, int most)
{
    constexpr int kNear = 2;
    int n = 0;
    for (const LyrStop& s : r.stops) {
        if (into <= s.at || n == most)
            continue;
        double p = std::clamp((double)(into - s.at) / (s.end - s.at), 0.0, 1.0);
        int way = px((s.x1 - s.x0) * p);
        if (way > 0)
            out[n++] = s.left ? LyrSpan{s.x1 - way, s.x1} : LyrSpan{s.x0, s.x0 + way};
    }
    std::sort(out, out + n, [](const LyrSpan& a, const LyrSpan& b) { return a.x0 < b.x0; });
    int k = 0;
    for (int i = 1; i < n; i++)
        if (out[i].x0 <= out[k].x1 + kNear)
            out[k].x1 = std::max(out[k].x1, out[i].x1);
        else
            out[++k] = out[i];
    return n ? k + 1 : 0;
}

int Style::lyric_pieces(const LyrRow& r, const LyrSpan* s, int n)
{
    if (!n)
        return 1;
    return 2 * n - 1 + (s[0].x0 > r.x + kInk) + (s[n - 1].x1 < r.x + r.w - kInk);
}

uint64_t Style::lyric_words(int64_t& due) const
{
    uint64_t key = 0;
    const LyrText& t = lyr_.text[lyr_.cur];
    if (!t.timed || lyr_.lit < 0)
        return key;
    const LyrLine& l = t.lines[(size_t)lyr_.lit];
    int64_t into = lyf_.sung - l.ms;
    for (const LyrRow& r : l.rows)
        for (const LyrStop& s : r.stops) {
            int64_t wide = std::max(1, s.x1 - s.x0), len = s.end - s.at;
            int64_t done = into <= s.at ? 0 : std::min(wide, (into - s.at) * wide / len);
            key = key * 31 + (uint64_t)done;
            int64_t at = done >= wide ? INT64_MAX : s.at + std::max<int64_t>(1, ((done + 1) * len + wide - 1) / wide);
            due = std::min(due, at == INT64_MAX ? at : at - into);
        }
    return key;
}

int Style::lyric_step_of(const LyrLine& l) { return l.gap ? 0 : l.h + kGap; }

void Style::lyric_lay(int ref, double at)
{
    std::vector<LyrLine>& v = lyr_.text[lyr_.cur].lines;
    int n = (int)v.size();
    double y = at;
    for (int k = ref; k < n && y < kOut; k++) {
        lyric_line(k);
        y += lyric_step_of(v[(size_t)k]);
    }
    y = at;
    for (int k = ref - 1; k >= 0 && y > kGone; k--) {
        lyric_line(k);
        y -= lyric_step_of(v[(size_t)k]);
    }
}

double Style::lyric_way(int from, int to) const
{
    const std::vector<LyrLine>& v = lyr_.text[lyr_.cur].lines;
    double way = 0;
    for (int k = std::min(from, to); k < std::max(from, to); k++)
        way += lyric_step_of(v[(size_t)k]);
    return to < from ? -way : way;
}

double Style::lyric_place(int64_t now) const
{
    if (lyr_.at < 0)
        return lyr_.y;
    double q = soft((double)(now - lyr_.at), lyr_.ms);
    return lyr_.from + (lyr_.y - lyr_.from) * q;
}

void Style::lyric_go(int ref, double y, int ms, int64_t now)
{
    double was = lyric_place(now);
    lyric_lay(lyr_.ref, was);
    lyric_lay(ref, y);
    double top = was + lyric_way(lyr_.ref, ref);
    lyr_.far = std::abs(top - y) > kRoom;
    lyr_.was_ref = lyr_.ref;
    lyr_.was_y = was;
    lyr_.from = !lyr_.far ? top : top > y ? y + kRoom : y - kRoom;
    lyr_.ref = ref;
    lyr_.y = y;
    lyr_.at = now;
    lyr_.ms = std::max(1, ms);
    seq_++;
}

int Style::lyric_next(int64_t sung) const
{
    const std::vector<LyrLine>& v = lyr_.text[lyr_.cur].lines;
    int out = -1;
    int64_t was = INT64_MIN / 2;
    for (int k = 0; k < (int)v.size(); k++) {
        if (v[(size_t)k].gap)
            continue;
        int64_t at = v[(size_t)k].ms, m = std::min<int64_t>(kMoveMs, at - was);
        if (out >= 0 && at - m > sung)
            break;
        out = k;
        was = at;
    }
    return out;
}

int Style::lyric_after(int k) const
{
    const std::vector<LyrLine>& v = lyr_.text[lyr_.cur].lines;
    for (k++; k < (int)v.size(); k++)
        if (!v[(size_t)k].gap)
            return k;
    return -1;
}

double Style::lyric_lit(int line, int64_t now) const
{
    for (const LyrLight& i : lyr_.light)
        if (i.line == line) {
            double q = soft((double)(now - i.at), kLightMs);
            return i.from + ((i.on ? 1 : 0) - i.from) * q;
        }
    return 0;
}

void Style::lyric_light(int line, int64_t now)
{
    if (line == lyr_.lit)
        return;
    for (LyrLight& i : lyr_.light)
        if (i.on) {
            i.from = lyric_lit(i.line, now);
            i.at = now;
            i.on = false;
        }
    lyr_.lit = line;
    seq_++;
    if (line < 0)
        return;
    LyrLight* to = &lyr_.light[0];
    for (LyrLight& i : lyr_.light)
        if (i.line == line || (to->line != line && i.at < to->at))
            to = &i;
    *to = {line, to->line == line ? lyric_lit(line, now) : 0, now, true};
}

int Style::lyric_set(int text, int ref, double at, LyrAt* out, int n, int most, bool rests) const
{
    const std::vector<LyrLine>& v = lyr_.text[text].lines;
    auto put = [&](int k, int y) {
        const LyrLine& l = v[(size_t)k];
        for (int r = 0; r < (int)l.rows.size() && l.laid; r++) {
            const LyrRow& w = l.rows[(size_t)r];
            int h = l.main < 3 ? l.h : w.small ? kSmallH : kTRowH, top = y + w.y, from = l.main < 3 ? y : top;
            bool known = !rests && text == lyr_.cur && lyr_.tick > 0 && w.tick == lyr_.tick;
            double a = std::min(rests ? 1 : seen(from, h),
                                known ? soft(w.edge * kLightMs, kLightMs) : rest(from, h));
            if (a > 0 && n < most)
                out[n++] = {text, k, r, top, a};
        }
    };
    int first = ref, y = px(at), top = y;
    while (first > 0 && top > kGone)
        top -= lyric_step_of(v[(size_t)--first]);
    for (int k = first; k < (int)v.size() && top < kOut; k++) {
        put(k, top);
        top += lyric_step_of(v[(size_t)k]);
    }
    return n;
}

void Style::lyric_edges(int64_t now)
{
    std::vector<LyrLine>& v = lyr_.text[lyr_.cur].lines;
    bool still = lyr_.edge_at < 0;
    double step = still ? 1 : (double)(now - lyr_.edge_at) / kLightMs;
    int n = (int)v.size(), last = lyr_.tick;
    lyr_.tick = last + 1;
    lyr_.edge_at = now;
    lyr_.edges = false;
    bool moved = false;
    auto walk = [&](int ref, double at) {
        int k = ref, y = px(at);
        while (k > 0 && y > kGone)
            y -= lyric_step_of(v[(size_t)--k]);
        for (; k < n && y < kOut; y += lyric_step_of(v[(size_t)k++])) {
            LyrLine& l = v[(size_t)k];
            for (LyrRow& r : l.rows) {
                if (r.tick == lyr_.tick)
                    continue;
                double to = l.main < 3 ? rest(y, l.h) : rest(y + r.y, r.small ? kSmallH : kTRowH);
                double was = r.edge;
                bool known = last > 0 && r.tick == last;
                r.edge = !known ? to : to > r.edge ? std::min(to, r.edge + step) : std::max(to, r.edge - step);
                r.tick = lyr_.tick;
                lyr_.edges = lyr_.edges || r.edge != to;
                moved = moved || (known && r.edge != was);
            }
        }
    };
    double y = lyric_place(now);
    if (lyr_.far && lyr_.at >= 0 && now < lyr_.at + lyr_.ms)
        walk(lyr_.was_ref, lyr_.was_y + y - lyr_.from);
    walk(lyr_.ref, y);
    seq_ += moved;
}

int Style::lyric_seen(int64_t now, LyrAt* out, int most) const
{
    double y = lyric_place(now);
    int n = 0;
    if (lyr_.far && lyr_.at >= 0 && now < lyr_.at + lyr_.ms)
        n = lyric_set(lyr_.cur, lyr_.was_ref, lyr_.was_y + y - lyr_.from, out, n, most);
    return lyric_set(lyr_.cur, lyr_.ref, y, out, n, most);
}

int Style::lyric_cell(int text, int line, int row) const
{
    for (int k = 0; k < kTRows; k++)
        if (const LyrCell& c = lyr_.cell[k]; c.text == text && c.line == line && c.row == row)
            return k;
    return -1;
}

int Style::lyric_spare(const std::bitset<kTRows>& used) const
{
    for (bool hot : {false, true})
        for (int i = 1; i <= kTRows; i++) {
            int k = (lyr_.last + i) % kTRows;
            bool dev = k / kTRowsSlot < kDevHot && k % kTRowsSlot >= kTRowsWords;
            if (dev == hot && t_own_[(size_t)k] == kTLyr && !used[(size_t)k])
                return k;
        }
    return -1;
}

void Style::lyric_paint(int64_t now, bool all)
{
    constexpr int kMost = 3 * kLyrSeen;
    LyrAt row[kMost];
    std::bitset<kTRows> used;
    int shown = lyric_seen(now, row, kLyrSeen), n = shown, next = -1;
    bool timed = lyr_.text[lyr_.cur].timed, moves = lyr_.at >= 0 || scroll_.moving() || down_;
    if (lyr_.at >= 0)
        n = lyric_set(lyr_.cur, lyr_.ref, lyr_.y, row, n, 2 * kLyrSeen, true);
    if (timed && !lyr_.hand)
        next = lyric_after(lyr_.ref);
    if (next >= 0) {
        lyric_lay(next, kSung);
        n = lyric_set(lyr_.cur, next, kSung, row, n, kMost, true);
    }
    for (int i = 0; i < n; i++)
        if (int c = lyric_cell(row[i].text, row[i].line, row[i].row); c >= 0)
            used.set((size_t)c);
    std::stable_sort(row, row + shown, [](const LyrAt& a, const LyrAt& b) {
        return std::abs(a.y - kSung) < std::abs(b.y - kSung);
    });
    Rect part[DamageLog::kParts];
    int parts = 0, given = 0, most = all ? kTRows : moves ? 1 : kTRowsWords;
    LyrCell* got[kTRows];
    for (int i = 0; i < n && given < most; i++) {
        if (lyric_cell(row[i].text, row[i].line, row[i].row) >= 0)
            continue;
        int c = lyric_spare(used);
        if (c < 0)
            break;
        Rect r{0, c * kTRowH, kPortraitW, (c + 1) * kTRowH};
        if (parts && part[parts - 1].y1 == r.y0)
            part[parts - 1].y1 = r.y1;
        else if (parts < DamageLog::kParts)
            part[parts++] = r;
        else
            break;
        LyrCell& cell = lyr_.cell[c];
        cell = LyrCell{};
        cell.text = row[i].text;
        cell.line = row[i].line;
        cell.row = row[i].row;
        cell.miss = !all && i < shown;
        got[given++] = &cell;
        used.set((size_t)c);
        lyr_.last = c;
    }
    if (!given)
        return;
    lyr_.paid = false;
    lyr_.pair = all;
    Pl& p = pl_[pl_of(kStyT)];
    bump_parts(p, part, parts);
    for (int i = 0; i < given; i++)
        got[i]->ver = p.ver;
}

void Style::lyric_whole(int64_t now)
{
    uint32_t whole = pl_[pl_of(kStyT)].whole;
    LyrAt row[kLyrSeen];
    int n = lyric_side(sides_[front_]) && !busy() ? lyric_seen(now, row, kLyrSeen) : 0;
    for (LyrCell& c : lyr_.cell) {
        if (c.text < 0 || c.in >= 0)
            continue;
        if (whole && c.ver <= whole) {
            c.in = c.miss ? now : 0;
            seq_++;
            continue;
        }
        for (int i = 0; i < n && !c.miss; i++)
            c.miss = row[i].text == c.text && row[i].line == c.line && row[i].row == c.row;
    }
}

bool Style::lyric_ready() const
{
    if (waited(move_.asked))
        return true;
    const Pl& p = pl_[pl_of(kStyT)];
    Rect box;
    for (int k = 0; k < kTRows; k++)
        if (lyr_.cell[k].text >= 0)
            box = box.unite({0, k * kTRowH, kPortraitW, (k + 1) * kTRowH});
    if (box.empty() || !copied_ || copied_(kStyT, box))
        return true;
    if (near_)
        near_(kStyT, p.ver, true);
    return false;
}

void Style::lyric_late(Rect box, bool owed)
{
    for (int k = 0; k < kTRows; k++) {
        LyrCell& c = lyr_.cell[k];
        Rect r = box.intersect({0, k * kTRowH, kPortraitW, (k + 1) * kTRowH});
        if (c.text >= 0 && t_own_[(size_t)k] == kTLyr && !r.empty())
            c.late = owed || (c.late && r.y1 - r.y0 < kTRowH);
    }
}

bool Style::lyric_lates() const
{
    return std::any_of(std::begin(lyr_.cell), std::end(lyr_.cell), [](const LyrCell& c) { return c.late; });
}

void Style::lyric_bump(const std::bitset<kTRows>& cells)
{
    Rect part[DamageLog::kParts];
    int n = 0;
    for (int k = 0; k < kTRows; k++) {
        if (!cells[(size_t)k])
            continue;
        Rect r{0, k * kTRowH, kPortraitW, (k + 1) * kTRowH};
        if (n && (part[n - 1].y1 == r.y0 || n == DamageLog::kParts))
            part[n - 1].y1 = r.y1;
        else
            part[n++] = r;
    }
    bump_parts(pl_[pl_of(kStyT)], part, n);
}

void Style::lyric_again()
{
    std::bitset<kTRows> cells;
    for (int k = 0; k < kTRows; k++) {
        LyrCell& c = lyr_.cell[k];
        if (!std::exchange(c.late, false))
            continue;
        LyrLine& l = lyr_.text[c.text].lines[(size_t)c.line];
        if (c.text == lyr_.cur && !l.whole && lyf_.text && lyf_.rev == lyr_.text[c.text].rev) {
            l.laid = false;
            lyric_line(c.line);
        }
        cells.set((size_t)k);
    }
    lyric_bump(cells);
}

void Style::paint_lyric(Canvas& c) const
{
    for (int k = 0; k < kTRows; k++) {
        const LyrCell& at = lyr_.cell[k];
        Rect s{0, k * kTRowH, kPortraitW, (k + 1) * kTRowH};
        if (at.text < 0 || t_own_[(size_t)k] != kTLyr || c.clip().intersect(s).empty())
            continue;
        const std::vector<LyrRow>& rows = lyr_.text[at.text].lines[(size_t)at.line].rows;
        if (at.row >= (int)rows.size())
            continue;
        const LyrRow& r = rows[(size_t)at.row];
        Rect was = c.clip();
        c.set_clip(was.intersect(s));
        fonts_.draw(c, r.run, r.x * 64, s.y0 + (r.small ? kSmallBase : kBase), roles_.light, 256);
        c.set_clip(was);
    }
}

void Style::lyric_press(int64_t now)
{
    if (!lyric_have() || busy() || tm_.to >= 0 || rv_.to >= 0 || pr_.on || menu_up(now))
        return;
    lyric_claim();
    lyr_.pressed = true;
    lyric_load(now);
    lyric_paint(now, true);
}

void Style::lyric_open(int64_t now)
{
    lyr_look_ = lyr_ask_ = -1;
    if (!lyf_.can)
        return;
    if (!lyric_have()) {
        if (!lyf_.read) {
            lyr_ask_ = now;
            return;
        }
        lyr_look_ = lyf_.looks ? now : -1;
        notice(lyf_.looks ? "Looking for lyrics" : "No lyrics", now);
        return;
    }
    if (!lyr_.on)
        lyric_press(now);
    if (!lyr_.on) {
        lyr_ask_ = now;
        return;
    }
    push_move(Screen::Lyrics, kNone, now, np_art(), false);
    move_.cell = kCellNp;
    lyr_.pressed = false;
}

void Style::lyric_wait(int64_t now)
{
    if (lyr_ask_ < 0 && lyr_look_ < 0)
        return;
    bool np = np_side(sides_[front_]) && stack_.back().screen == Screen::Np && drawn_;
    if (!np || !lyf_.can) {
        lyr_ask_ = lyr_look_ = -1;
        return;
    }
    if (busy())
        return;
    if (lyr_ask_ >= 0) {
        if (lyf_.read || now - lyr_ask_ > kMoveWaitMs) {
            lyf_.read = true;
            lyric_open(now);
        }
        return;
    }
    bool calm = !down_ && !pr_.on && !menu_up(now) && !fold_.on && !lk_.on && tm_.to < 0 && rv_.to < 0;
    if (lyric_have() && calm) {
        lyric_open(now);
    } else if (now - lyr_look_ > kLookMs || (lyf_.read && !lyf_.looks && !lyric_have())) {
        lyr_look_ = -1;
        notice("No lyrics", now);
    }
}

bool Style::lyric_even(int64_t now)
{
    if (!lyr_.pair)
        return true;
    if (down_) {
        lyr_.pair_at = -1;
        return true;
    }
    lyr_.pair_at = lyr_.pair_at < 0 ? now : lyr_.pair_at;
    uint32_t v = pl_[pl_of(kStyT)].ver;
    bool even = whole_(kStyT, v) && (!even_ || even_(kStyT, v)) && (!near_ || near_(kStyT, v, true));
    if (even || now - lyr_.pair_at >= kPairMs) {
        lyr_.pair = false;
        lyr_.pair_at = -1;
        return true;
    }
    seq_++;
    return false;
}

void Style::lyric_step(int64_t now)
{
    if (uint32_t v = pl_[pl_of(kStyT)].ver; lyric_presses())
        lyr_.paid = whole_(kStyT, v) && (!near_ || near_(kStyT, v, true));
    bool here = lyric_side(sides_[front_]), comes = busy() && lyric_side(sides_[move_.to]);
    if (lyr_.on && !here && !comes && (!lyr_.pressed || !down_) && !busy())
        lyric_give();
    if (comes && !lyr_.on && lyric_have() && !running()) {
        lyric_claim();
        lyric_load(now);
        lyric_paint(now, true);
    }
    if (!lyr_.on || !lyf_.text)
        return;
    LyrText& t = lyr_.text[lyr_.cur];
    bool own = lyric_have() && lyf_.text->track == t.track;
    if (own && t.rev != lyf_.rev && !busy()) {
        lyric_load(now);
        seq_++;
    } else if (own && t.rev == lyf_.rev && t.offset != lyf_.text->offset_ms) {
        lyric_times();
    }
    own = own && t.rev == lyf_.rev;
    if (lyr_.at >= 0 && now >= lyr_.at + lyr_.ms) {
        lyr_.at = -1;
        lyr_.far = false;
        seq_++;
    }
    if (own && t.timed)
        lyric_follow(now);
    int64_t due = INT64_MAX;
    uint64_t words = lyric_words(due);
    if (words != std::exchange(lyr_.words, words) || (!busy() && lyric_runs(now)))
        seq_++;
    if (lyr_.hand)
        lyric_scroll(now);
    lyric_edges(now);
    t_pair_ = here && !busy();
    if (t_pair_ && !down_)
        lyr_.pays = false;
    if (!own || running())
        return;
    if (here && !busy() && !lyric_even(now))
        return;
    if (lyr_.pressed || comes || (here && !busy()))
        lyric_paint(now, lyr_.pressed || comes);
    if (here && !busy() && !lyr_.done && lyr_.at < 0)
        lyric_rest();
}

void Style::lyric_rest()
{
    constexpr int64_t kSliceNs = 2000000;
    std::vector<LyrLine>& v = lyr_.text[lyr_.cur].lines;
    int64_t t0 = prof::mono_ns();
    size_t k = 0;
    while (k < v.size() && prof::mono_ns() - t0 < kSliceNs)
        lyric_line((int)k++);
    lyr_.done = k == v.size();
}

void Style::lyric_follow(int64_t now)
{
    const std::vector<LyrLine>& v = lyr_.text[lyr_.cur].lines;
    const std::vector<LrcLine>& l = lyf_.text->lines;
    int64_t sung = lyf_.sung;
    int cur = lrc_at(l, sung);
    lyr_.away = lyr_.away || cur != lyr_.goal;
    if (lyr_.goal >= 0 && ((cur == lyr_.goal && lyr_.away) || now - lyr_.goal_at > kGoalMs || !lyf_.playing))
        lyr_.goal = -1;
    if (lyr_.goal >= 0)
        return;
    lyric_light(cur >= 0 && v[(size_t)cur].gap ? -1 : cur, now);
    if (lyr_.hand)
        return;
    int to = lyric_next(sung);
    if (to < 0 || to == lyr_.ref)
        return;
    int64_t left = v[(size_t)to].ms - sung;
    bool on = left > 0 && lyric_after(lyr_.ref) == to;
    lyric_go(to, kSung, on ? (int)std::min<int64_t>(left, kMoveMs) : kMoveMs, now);
}

void Style::lyric_grab(int64_t now)
{
    LyrText& t = lyr_.text[lyr_.cur];
    if (!lyr_.on || t.lines.empty() || scroll_.moving())
        return;
    for (int k = 0; k < (int)t.lines.size(); k++)
        lyric_line(k);
    lyr_.done = true;
    int start = t.timed ? kSung : kFirst, n = (int)t.lines.size(), last = n - 1;
    while (t.timed && last > 0 && t.lines[(size_t)last].gap)
        last--;
    double at = start - lyric_place(now) + lyric_way(0, lyr_.ref);
    int low = t.timed ? px(lyric_way(0, last)) : std::max(0, px(lyric_way(0, n)) - kGap - kRoom);
    scroll_.set_limit(px_pos(low));
    scroll_.set(std::clamp<pos64>(px_pos(px(at)), 0, px_pos(low)));
    sides_[front_].scroll = scroll_.pos();
}

void Style::lyric_drag(int64_t now)
{
    if (!lyr_.on || lyr_.hand)
        return;
    lyric_grab(now);
    lyr_.hand = true;
    lyr_.at = -1;
    lyr_.far = false;
    lyr_.goal = -1;
}

void Style::lyric_scroll(int64_t now)
{
    LyrText& t = lyr_.text[lyr_.cur];
    int start = t.timed ? kSung : kFirst;
    double top = start - (double)scroll_.pos() * ppu() / kOne / kOne, y = top;
    int k = 0, n = (int)t.lines.size();
    while (k + 1 < n && y + lyric_step_of(t.lines[(size_t)k]) <= kGone)
        y += lyric_step_of(t.lines[(size_t)k++]);
    lyr_.ref = k;
    lyr_.y = y;
    if (down_ || scroll_.moving()) {
        lyr_.still = now;
        return;
    }
    if (!t.timed || now - lyr_.still < kBackMs)
        return;
    lyr_.hand = false;
    if (int to = lyric_next(lyf_.sung); to >= 0)
        lyric_go(to, kSung, kMoveMs, now);
}

Act Style::lyric_tap(const Target& t, int64_t now)
{
    if (t.hit == Hit::Hero) {
        left_ = leave(now);
        return Act::Left;
    }
    const LyrText& x = lyr_.text[lyr_.cur];
    if (t.hit != Hit::Row || !x.timed || t.n < 0 || t.n >= (int)x.lines.size() || !now_.seekable || now_.seek)
        return Act::None;
    int64_t at = x.lines[(size_t)t.n].ms;
    lyr_.hand = false;
    lyr_.tap = t.n;
    lyr_.tap_at = now;
    lyr_.goal = lyf_.playing ? t.n : -1;
    lyr_.goal_at = now;
    lyr_.away = false;
    scroll_.stop();
    lyric_go(t.n, kSung, kMoveMs, now);
    seek_to_ = std::max<int64_t>(0, lyf_.playing ? at - kMoveMs : at);
    seek_of_ = slots_[line_slot_].now.track;
    log_info("funeos: style lyric line %d tapped at %lld, to %lld\n", t.n, (long long)now, (long long)seek_to_);
    return Act::Seek;
}

Rect Style::lyric_rect(int line) const
{
    if (!lyr_.on || line < 0 || line >= (int)lyr_.text[lyr_.cur].lines.size())
        return {};
    const LyrLine& l = lyr_.text[lyr_.cur].lines[(size_t)line];
    int y = px(lyric_place(frame_now_) + lyric_way(lyr_.ref, line));
    if (l.gap || (l.main < 3 && rest(y, l.h) <= 0))
        return {};
    return Rect{kScreen.x0, y - kGap / 2, kRail, y + l.h + kGap - kGap / 2}.intersect(
        {kScreen.x0, kFirst - kGap / 2, kRail, kScreen.y1});
}

bool Style::lyric_moves(int64_t now) const
{
    return lyr_.on && lyric_side(sides_[front_]) && lyr_.at >= 0 && now < lyr_.at + lyr_.ms;
}

bool Style::lyric_runs(int64_t now) const
{
    constexpr int kTail = kLightMs + 20;
    if (!lyr_.on || !lyric_side(sides_[front_]))
        return false;
    return lyr_.at >= 0 || lyr_.edges || runs(lyr_.tap_at, now, kTapMs) ||
           std::any_of(std::begin(lyr_.light), std::end(lyr_.light),
                       [&](const LyrLight& i) { return i.line >= 0 && runs(i.at, now, kTail); }) ||
           std::any_of(std::begin(lyr_.cell), std::end(lyr_.cell),
                       [&](const LyrCell& c) { return c.text >= 0 && c.in > 0 && runs(c.in, now, kTail); });
}

int64_t Style::lyric_wake(int64_t now) const
{
    int64_t w = -1;
    auto take = [&](int64_t at) { w = w < 0 ? at : std::min(w, at); };
    if (lyr_ask_ >= 0)
        take(std::max(now + 1, lyr_ask_ + kMoveWaitMs + 1));
    if (lyr_look_ >= 0)
        take(std::max(now + 1, lyr_look_ + kLookMs + 1));
    if (lyric_presses() && !lyr_.paid)
        take(now + 1);
    if (!lyr_.on || lk_.on || dark_ || !lyric_side(sides_[front_]) || busy())
        return w;
    bool late = std::any_of(std::begin(lyr_.cell), std::end(lyr_.cell),
                            [](const LyrCell& c) { return c.text >= 0 && c.in < 0; });
    if (late || lyric_runs(now) || (lyr_.pair && !down_) || !lyr_.done)
        take(now + 1);
    const LyrText& t = lyr_.text[lyr_.cur];
    if (!t.timed)
        return w;
    if (lyr_.hand && !down_ && !scroll_.moving())
        take(std::max(now + 1, lyr_.still + kBackMs));
    if (!lyf_.playing)
        return w;
    if (int k = lyric_after(lyr_.ref); k >= 0 && !lyr_.hand)
        take(std::max(now + 1, now + t.lines[(size_t)k].ms - kMoveMs - lyf_.sung));
    int64_t due = INT64_MAX;
    lyric_words(due);
    if (due < INT64_MAX)
        take(std::max(now + 1, now + due));
    int k = std::max(lrc_at(lyf_.text->lines, lyf_.sung), -1) + 1;
    if (k < (int)t.lines.size())
        take(std::max(now + 1, now + t.lines[(size_t)k].ms - lyf_.sung));
    return w;
}

void Style::lyric_op(Frame& f, uint16_t& id, const LyrAt& at, Rect clip, double part, int64_t now) const
{
    int k = lyric_cell(at.text, at.line, at.row);
    const Pl& p = pl_[pl_of(kStyT)];
    uint32_t have = p.stand() ? p.stand() : p.ver;
    if (k < 0 || lyr_.cell[k].in < 0 || lyr_.cell[k].ver > have)
        return;
    const LyrText& t = lyr_.text[at.text];
    const LyrRow& r = t.lines[(size_t)at.line].rows[(size_t)at.row];
    const LyrCell& c = lyr_.cell[k];
    double in = c.in > 0 ? soft((double)(now - c.in), kLightMs) : 1;
    int a = px(256 * at.a * in * part);
    Rect src{std::max(0, r.x - kInk), k * kTRowH, std::min(kRail, r.x + r.w + kInk), (k + 1) * kTRowH};
    clip = clip.intersect({src.x0, at.y, src.x1, at.y + kTRowH});
    if (a <= 0 || clip.empty())
        return;
    double lit = at.text == lyr_.cur ? lyric_lit(at.line, now) : 0, tap = at.line == lyr_.tap ? lyric_tapped(now) : 0;
    auto put = [&](int x0, int x1, double light) {
        Rect cut = clip.intersect({x0, clip.y0, x1, clip.y1});
        if (Op* o = cut.empty() ? nullptr : f.add(OpKind::Quad, id++)) {
            o->layer = kStyT;
            o->version = p.ver;
            o->stand = p.stand();
            o->src = {std::max(src.x0, x0), src.y0, std::min(src.x1, x1), src.y1};
            o->xf = Xform::at(0, fx_int(at.y - src.y0));
            o->clip = cut;
            o->cut = true;
            o->a = a;
            o->rgb = !t.timed  ? roles_.light
                     : r.small ? roles_.text2
                               : key_mix(roles_.text2, roles_.light, (fx)std::lround(light * kOne));
            if (tap > 0 && !r.small)
                o->rgb = key_mix(o->rgb, roles_.key, (fx)std::lround(tap * kOne));
        }
    };
    if (r.stops.empty() || lit <= 0) {
        put(src.x0, src.x1, lit);
        return;
    }
    int64_t into = at.text == lyr_.cur ? lyf_.sung - t.lines[(size_t)at.line].ms : INT64_MAX / 2;
    lit = at.line == lyr_.lit ? 1 : lit;
    if (r.whole) {
        put(src.x0, src.x1, into > r.stops.front().at ? lit : 0);
        return;
    }
    LyrSpan span[kLyrSeen];
    int x = src.x0;
    for (int i = 0, n = lyric_spans(r, into, span, kLyrSeen); i < n; i++) {
        int x0 = span[i].x0 <= r.x + kInk ? src.x0 : span[i].x0;
        int x1 = span[i].x1 >= r.x + r.w - kInk ? src.x1 : span[i].x1;
        put(x, x0, 0);
        put(x0, x1, lit);
        x = x1;
    }
    put(x, src.x1, 0);
}

double Style::lyric_tapped(int64_t now) const
{
    if (lyr_.tap_at < 0)
        return 0;
    double t = (double)(now - lyr_.tap_at);
    return soft(t, kTapInMs) * (1 - soft(t - kMoveMs, kLightMs));
}

void Style::lyric_ops(Frame& f, uint16_t first, int side, int64_t now) const
{
    Rect h = hero_slot(line_slot_), art = hero_art(), view{kScreen.x0, kHead, kRail, kScreen.y1};
    const Pl &p = pl_[side], &t = pl_[kPlText2];
    if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpTop))) {
        o->layer = (uint16_t)(kStyP0 + side);
        o->version = p.ver;
        o->stand = p.stand();
        o->src = {kScreen.x0, kScreen.y0, kScreen.x1, kHead};
        o->blend = Blend::Ground;
    }
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpUnder))) {
        o->src = {kScreen.x0, kHead, kScreen.x1, kScreen.y1};
        o->rgb = roles_.dark;
    }
    if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpText))) {
        int tx = px_of(tok::rail_homeTextX), top = art.y0;
        o->layer = kStyText2;
        o->version = t.ver;
        o->stand = t.stand();
        o->src = {h.x0, h.y0, h.x1, h.y0 + kHeadEnd - top};
        o->xf = Xform::at(fx_int(tx - h.x0), fx_int(top - h.y0));
        o->clip = {tx, top, tx + h.x1 - h.x0, kHeadEnd};
    }
    if (f.add(OpKind::Group, (uint16_t)(first + kOpTimes))) {
        uint16_t id = first;
        count_ops(f, id, lyric_time(), px_of(tok::rail_homeTextX), kTimeBase, false, view, roles_.text2, 256);
        f.add(OpKind::End, 0);
    }
    cell_ops(f, (uint16_t)(first + kOpCover), hero_cell_[0], art, view, 256);
    if (int a = veil(now))
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpVeil))) {
            o->src = veil_box(art, a);
            o->rgb = roles_.dark;
            o->a = fx_round(fx_mul(fx_int(256), tok::rail_veilA));
            o->clip = view;
        }
    if (f.add(OpKind::Group, (uint16_t)(first + kOpLines))) {
        LyrAt row[2 * kLyrSeen];
        uint16_t id = first;
        for (int i = 0, n = lyric_seen(now, row, 2 * kLyrSeen); i < n; i++)
            lyric_op(f, id, row[i], view, 1, now);
        f.add(OpKind::End, 0);
    }
}

double Style::lyric_clock(int64_t now) const
{
    return sw_.on ? swipe_d(now) / swipe_span() * kLyrOutMs : (double)(now - move_.at);
}

int Style::lyric_ranks(LyrAt* row, int n) const
{
    int near = 0, most = 0;
    for (int i = 0; i < n; i++) {
        row[i].rank = i ? row[i - 1].rank + (row[i].line != row[i - 1].line) : 0;
        near = std::abs(row[i].y - kSung) < std::abs(row[near].y - kSung) ? i : near;
    }
    for (int i = 0, at = n ? row[near].rank : 0; i < n; i++) {
        row[i].rank = std::abs(row[i].rank - at);
        most = std::max(most, row[i].rank);
    }
    return most;
}

int Style::lyric_in_ms(int64_t now) const
{
    LyrAt row[kLyrSeen];
    return kInLines + kMoveMs + kInRank * lyric_ranks(row, lyric_seen(now, row, kLyrSeen));
}

void Style::lyric_run_ops(Frame& f, uint16_t first, int64_t now) const
{
    bool in = lyric_side(sides_[move_.to]), both = in || sw_.seen;
    int ns = in ? move_.from : move_.to;
    double t = lyric_clock(now);
    const Slot& sl = slots_[line_slot_];
    Rect view{kScreen.x0, kHead, kRail, kScreen.y1};
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpUnder))) {
        o->src = kScreen;
        o->rgb = roles_.dark;
    }
    if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpTop))) {
        const Pl& p = pl_[move_.from];
        o->layer = (uint16_t)(kStyP0 + move_.from);
        o->version = p.ver;
        o->stand = p.stand();
        o->src = o->clip = {kScreen.x0, kScreen.y0, kScreen.x1, kHead};
    }
    if (f.add(OpKind::Group, (uint16_t)(first + kOpLines))) {
        uint16_t id = first;
        for (int k = 0, n = std::min(set_rows(sl.now), kNextRest); both && k < n; k++) {
            int y = next_row(k).y0, n0 = f.n;
            double d = in ? into(t - kInRows * k) : outof(t - kOutRows - kOutPitch * (kNextRest - 1 - k));
            Rect row = Rect{kScreen.x0, y, kRail, y + kNextRowH}.intersect(view);
            if (d >= kRail)
                continue;
            next_row_ops(f, id, (uint16_t)(kStyL0 + ns), line_slot_, k, y, row, false);
            next_row_ops(f, id, (uint16_t)(kStyL0 + ns), line_slot_, k, y, row, true);
            lean_ops(f, n0, px(d), view);
        }
        LyrAt row[2 * kLyrSeen];
        int n = lyric_seen(now, row, 2 * kLyrSeen);
        lyric_ranks(row, n);
        for (int i = 0, k = 0; i < n; i++) {
            k += i && row[i].line != row[i - 1].line;
            double d = in ? outof(t - kInLines - kInRank * row[i].rank) : into(t - kOutRank * k);
            int n0 = f.n;
            if (d >= kRail)
                continue;
            lyric_op(f, id, row[i], view, 1, now);
            lean_ops(f, n0, px(d), view);
        }
        f.add(OpKind::End, 0);
    }
    int page = ms_of(tok::rail_pageMs);
    double c = in ? eased(Curve::Lift, t, page) : 1 - eased(Curve::Lift, t - kOutCover, page);
    double up = in ? soft(t - kInWords, kInWordsMs) : 1 - soft(t - kOutWords, kLightMs);
    if (f.add(OpKind::Group, (uint16_t)(first + kOpTimes))) {
        uint16_t id = first;
        std::string s = lyric_time();
        int w = (times_w64(s) + 63) / 64, tx = px_of(tok::rail_homeTextX), base = px_of(tok::rail_npAlbumBaseline);
        double x = kX1 - w + (tx - kX1 + w) * c, y = base + (kTimeBase + kTimeDrop - base) * c;
        y -= c > 0 ? kTimeDrop * up : 0;
        count_ops(f, id, s, px(x), px(y), false, view, roles_.text2, 256);
        f.add(OpKind::End, 0);
    }
    head_fly(f, first, c, up, both ? move_.words : 0, view, now);
}

}
