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
constexpr int kTimeDrop = px_of(tok::rail_homeCover);
constexpr TextStyle kLine{Weight::StyleBold, 40};
constexpr TextStyle kSmall{Weight::StyleRegular, 26};
constexpr TextStyle kWord{Weight::StyleSemiBold, px_of(tok::rail_artTitle)};
constexpr int kHeldBase = 74, kHeldGap = 16;
constexpr double kDim = 0.4;
constexpr const char* kLooks = "Looking for lyrics";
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

std::string offset_shown(int32_t ms)
{
    int32_t tenths = std::abs(ms) / 100;
    if (!tenths)
        return "0 s";
    std::string s = std::to_string(tenths / 10);
    if (tenths % 10)
        s += "." + std::to_string(tenths % 10);
    return s + (ms < 0 ? " s later" : " s earlier");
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
        if (k % kTRowsSlot < kTRowsWords ? k / kTRowsSlot != line_slot_ : !lyric_devs() || k / kTRowsSlot >= kDevHot)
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

void Style::lyric_pay(int64_t now)
{
    lyr_.pays = true;
    lyr_.arm = -1;
    for (LyrCell& c : lyr_.cell)
        if (lyr_.out && c.text == lyr_.cur && std::exchange(c.lean, false))
            c.rail = lyr_.out_at < 0 || c.at < 0 ? kRail : outof((double)(now - lyric_lean_at(c)));
    if (lyric_share(now) > 0) {
        LyrAt row[2 * kLyrSeen];
        int n = lyric_seen(now, row, kLyrSeen);
        if (lyr_.out)
            n = lyric_set(lyr_.cur ^ 1, lyr_.old_ref, lyr_.old_y, row, n, 2 * kLyrSeen);
        for (int i = 0; i < n; i++)
            if (int k = lyric_cell(row[i].text, row[i].line, row[i].row); k >= 0)
                lyr_.cell[k].rail = std::max(lyr_.cell[k].rail, lyric_bend(row[i], now) * kRail);
    }
    if (Rect r = np_words(line_slot_); !t_owns(line_slot_, r))
        for (int k = r.y0 / kTRowH; k < r.y1 / kTRowH; k++)
            lyr_.cell[k] = LyrCell{};
    lyric_own(line_slot_);
    if (std::exchange(lyr_.times, false))
        bump_times(line_slot_);
    if (Rect r = np_words(line_slot_); t_owns(line_slot_, r) && !t_area_[line_slot_].owed.empty())
        t_bump(line_slot_, std::exchange(t_area_[line_slot_].owed, Rect{}));
    if (!hero_due_.empty()) {
        bump(pl_[kPlText2], std::exchange(hero_due_, Rect{}));
        wt_.text = pl_[kPlText2].ver;
    }
}

void Style::lyric_return(int64_t now)
{
    bool any = false;
    for (LyrCell& c : lyr_.cell) {
        double d = std::exchange(c.rail, 0);
        if (d <= 0 || c.text != lyr_.cur)
            continue;
        int t = 0;
        while (t < kMoveMs && outof(t) > d)
            t++;
        c.lean = any = true;
        c.at = now - t + (d >= kRail ? kInRank * c.rank : 0);
    }
    if (!any || lyr_.out)
        return;
    lyr_.out = true;
    lyr_.gone = false;
    lyr_.old_ref = 0;
    lyr_.out_at = now - kMoveMs - kInLines - kInRank * kLyrSeen;
    seq_++;
}

void Style::lyric_down(const Target& t, int64_t now)
{
    lyr_.arm = -1;
    if (lyr_.hold >= 0 || !lyr_.on || lyr_.out || !lyf_.holds || t.hit != Hit::Row || !lyr_.text[lyr_.cur].timed ||
        !tap_ok_)
        return;
    lyr_.arm = now + ms_of(tok::input_keyHoldMs);
}

void Style::lyric_hold(int64_t now)
{
    if (lyr_.arm >= 0 && now >= lyr_.arm) {
        lyr_.arm = -1;
        int line = down_hit_ && down_t_.hit == Hit::Row ? down_t_.n : -1;
        if (down_ && line >= 0 && !busy() && !pr_.on && !lyr_.out && line < (int)lyr_.text[lyr_.cur].lines.size()) {
            lyr_.y = lyric_place(now);
            lyr_.at = -1;
            lyr_.far = false;
            lyr_.hold = line;
            lyr_.hold_at = lyr_.hold_last = now;
            lyr_.hold_out = -1;
            tap_ok_ = false;
            drag_.reset();
            edge_.reset();
            scroll_.stop();
            lyric_lay(lyr_.ref, lyr_.y - kLyrOpen);
            lyric_offset();
            seq_++;
            log_info("funeos: style lyric line %d held at %lld\n", line, (long long)now);
        }
    }
    if (lyr_.hold < 0)
        return;
    seq_ += lyr_.hold_out >= 0 || runs(lyr_.hold_at, now, kMoveMs + 20);
    if (down_ || bar_open())
        lyr_.hold_last = now;
    if (lyr_.hold_out < 0 && (!lyf_.holds || lyr_.out || now - lyr_.hold_last >= kBackMs))
        lyric_shut(now);
    if (lyr_.hold_out >= 0 && now >= lyr_.hold_out + kMoveMs)
        lyric_unhold();
    else if (lyr_.hold_ms != lyf_.offset && !bar_open())
        lyric_offset();
}

void Style::lyric_shut(int64_t now)
{
    lyr_.arm = -1;
    if (lyr_.hold < 0 || lyr_.hold_out >= 0)
        return;
    lyr_.hold_g0 = lyric_grown(now);
    lyr_.hold_out = now;
    seq_++;
}

bool Style::lyric_close(int64_t now)
{
    if (!lyric_opened())
        return false;
    lyric_shut(now);
    return true;
}

void Style::lyric_unhold()
{
    for (LyrCell& c : lyr_.cell)
        c = c.text == kLyrHeld ? LyrCell{} : c;
    lyr_.text[kLyrHeld] = LyrText{};
    lyr_.hold = -1;
    lyr_.arm = lyr_.hold_at = lyr_.hold_out = -1;
    seq_++;
}

void Style::lyric_offset()
{
    LyrText& t = lyr_.text[kLyrHeld];
    for (LyrCell& c : lyr_.cell)
        c = c.text == kLyrHeld && (c.row > 0 || t.lines.empty()) ? LyrCell{} : c;
    t = LyrText{};
    t.look = true;
    t.lines.resize(1);
    LyrLine& l = t.lines[0];
    lyr_.hold_ms = lyf_.offset;
    int x = kX0;
    auto add = [&](const TextStyle& st, const std::string& s, bool small) {
        for (GlyphRun& g : wrap_runs(fonts_, st, s, Dir::Auto, (kX1 - x) * 64, 1)) {
            LyrRow r;
            r.w = (std::max(g.width64, g.ink_right64) + 63) / 64;
            r.x = x;
            r.y = small ? kBase - kSmallBase : 0;
            r.small = small;
            r.run = std::move(g);
            x += r.w + kHeldGap;
            l.rows.push_back(std::move(r));
        }
    };
    add(kWord, "Offset", false);
    add(kSmall, offset_shown(lyf_.offset), true);
    l.main = 1;
    l.laid = l.whole = true;
    std::bitset<kTRows> used, cells;
    for (int k = 0; k < kTRows; k++)
        used.set((size_t)k, lyr_.cell[k].text >= 0);
    for (int i = 0; i < (int)l.rows.size(); i++) {
        if (lyric_cell(kLyrHeld, 0, i) >= 0)
            continue;
        int k = lyric_spare(used);
        if (k < 0)
            break;
        used.set((size_t)k);
        LyrCell& cell = lyr_.cell[k];
        cell = LyrCell{};
        cell.text = kLyrHeld;
        cell.row = i;
        cell.miss = true;
        lyr_.last = k;
        cells.set((size_t)k);
    }
    lyric_bump(cells);
    for (int k = 0; k < kTRows; k++)
        if (cells[(size_t)k])
            lyr_.cell[k].ver = pl_[pl_of(kStyT)].ver;
}

double Style::lyric_grown(int64_t now) const
{
    if (lyr_.hold < 0)
        return 0;
    if (lyr_.hold_out >= 0)
        return lyr_.hold_g0 * (1 - eased(Curve::Arrive, (double)(now - lyr_.hold_out), kMoveMs));
    return eased(Curve::Arrive, (double)(now - lyr_.hold_at), kMoveMs);
}

int Style::lyric_cut(int64_t now) const
{
    if (lyr_.hold < 0)
        return 0;
    const LyrLine& l = lyr_.text[lyr_.cur].lines[(size_t)lyr_.hold];
    int low = px(lyric_place(now) + lyric_way(lyr_.ref, lyr_.hold)) + l.h + kLyrOpen - kLast;
    return px(std::max(0, low) * lyric_grown(now));
}

int Style::lyric_shift(int line, int64_t now) const
{
    if (lyr_.hold < 0)
        return 0;
    return (line > lyr_.hold ? px(kLyrOpen * lyric_grown(now)) : 0) - lyric_cut(now);
}

Rect Style::lyric_held(int64_t now) const
{
    if (lyr_.hold < 0)
        return {};
    const LyrLine& l = lyr_.text[lyr_.cur].lines[(size_t)lyr_.hold];
    int y = px(lyric_place(now) + lyric_way(lyr_.ref, lyr_.hold)) + l.h - lyric_cut(now);
    return {kScreen.x0, y, kRail, y + px(kLyrOpen * lyric_grown(now))};
}

bool Style::lyric_devs() const
{
    return busy() && !wipes() && (dev_side(sides_[move_.from]) || dev_side(sides_[move_.to]));
}

void Style::lyric_lend(int64_t now)
{
    LyrAt row[kLyrSeen];
    int n = lyric_seen(now, row, kLyrSeen);
    std::stable_sort(row, row + n, [](const LyrAt& a, const LyrAt& b) {
        return std::abs(a.y - kSung) < std::abs(b.y - kSung);
    });
    auto hot = [](int k) { return k / kTRowsSlot < kDevHot && k % kTRowsSlot >= kTRowsWords; };
    std::bitset<kTRows> used;
    for (int i = 0; i < n; i++)
        if (int k = lyric_cell(row[i].text, row[i].line, row[i].row); k >= 0 && !hot(k))
            used.set((size_t)k);
    std::bitset<kTRows> cells;
    for (int i = 0; i < n; i++) {
        int from = lyric_cell(row[i].text, row[i].line, row[i].row), to = 0;
        while (from >= 0 && hot(from) && to < kTRows && (hot(to) || used[(size_t)to]))
            to++;
        if (from < 0 || !hot(from) || to == kTRows)
            continue;
        used.set((size_t)to);
        lyr_.cell[to] = lyr_.cell[from];
        lyr_.cell[from] = LyrCell{};
        lyr_.cell[to].in = -1;
        t_own_[(size_t)to] = kTLyr;
        cells.set((size_t)to);
    }
    for (int k = 0; k < kTRows; k++)
        if (hot(k)) {
            lyr_.cell[k] = LyrCell{};
            t_own_[(size_t)k] = (uint8_t)(kTHot + k / kTRowsSlot);
            cells.set((size_t)k);
        }
    for (int i = 0; i < kDevHot; i++)
        t_area_[kTHot + i].owed = {};
    lyric_bump(cells);
    for (int k = 0; k < kTRows; k++)
        if (cells[(size_t)k] && lyr_.cell[k].text >= 0)
            lyr_.cell[k].ver = pl_[pl_of(kStyT)].ver;
}

void Style::lyric_own(int keep)
{
    for (int k = 0; k < kDevHot * kTRowsSlot && !lyric_devs(); k++)
        if (k % kTRowsSlot >= kTRowsWords)
            t_own_[(size_t)k] = kTLyr;
    for (int s = 0; s < kNpSlots; s++) {
        uint8_t* own = &t_own_[(size_t)(s * kTRowsSlot)];
        const LyrCell* cell = &lyr_.cell[s * kTRowsSlot];
        if (s != keep) {
            std::fill(own, own + kTRowsWords, (uint8_t)kTLyr);
        } else if (own[0] != s && std::all_of(cell, cell + kTRowsWords, [](const LyrCell& c) { return c.text < 0; })) {
            std::fill(own, own + kTRowsWords, (uint8_t)s);
            t_area_[s].owed = np_words(s);
        }
    }
}

int64_t Style::lyric_lean_at(const LyrCell& c) const
{
    return std::max(lyr_.out_at + kInLines + kInRank * c.rank, c.at);
}

bool Style::lyric_begun(int64_t now, bool still) const
{
    return lyr_.out && lyr_.out_at >= 0 &&
           std::any_of(std::begin(lyr_.cell), std::end(lyr_.cell), [&](const LyrCell& c) {
               int64_t at = lyric_lean_at(c);
               return c.text == lyr_.cur && c.lean && c.at >= 0 && now > at && (!still || now < at + kMoveMs);
           });
}

void Style::lyric_swap(int64_t now)
{
    bool again = lyr_.out && !lyric_begun(now, false);
    if (lyr_.hold >= 0)
        lyric_unhold();
    if (again) {
        for (LyrCell& c : lyr_.cell)
            c = c.text == lyr_.cur ? LyrCell{} : c;
    } else {
        if (lyr_.out)
            lyric_end();
        lyr_.old_ref = lyr_.ref;
        lyr_.old_y = lyric_place(now);
        lyr_.old_lit = lyr_.lit;
        lyr_.old_into = lyr_.into;
        lyr_.cur ^= 1;
        lyr_.out_at = -1;
        lyr_.gone = false;
    }
    lyr_.text[lyr_.cur] = LyrText{};
    for (LyrLight& i : lyr_.light)
        i = LyrLight{};
    lyr_.ref = 0;
    lyr_.y = kSung;
    lyr_.lit = lyr_.goal = lyr_.tap = -1;
    lyr_.at = lyr_.tap_at = lyr_.look_at = -1;
    lyr_.far = lyr_.hand = lyr_.done = lyr_.quit = lyr_.tired = false;
    lyr_.out = lyr_.fills = lyr_.pair = true;
    lyr_.pair_at = -1;
    scroll_.stop();
    seq_++;
    if (lyric_lies(now))
        lyric_end();
    log_info("funeos: style lyrics leave%s at %lld\n", again ? " again" : "", (long long)now);
}

void Style::lyric_end()
{
    int old = lyr_.cur ^ 1;
    lyr_.text[old] = LyrText{};
    for (LyrCell& c : lyr_.cell) {
        c = c.text == old ? LyrCell{} : c;
        c.lean = false;
    }
    lyr_.out = lyr_.fills = false;
    seq_++;
}

void Style::lyric_turn(int64_t now)
{
    if (!lyr_.out)
        return;
    if (lyric_turns())
        seq_++;
    if (lyr_.out_at < 0) {
        if ((tm_.to >= 0 && tm_.at < 0) || (tm_.at != now && !lyric_even(now)))
            return;
        lyr_.out_at = now;
        seq_++;
    }
    int old = lyr_.cur ^ 1;
    LyrAt row[kLyrSeen];
    int n = lyric_set(old, lyr_.old_ref, lyr_.old_y, row, 0, kLyrSeen);
    lyric_ranks(row, n);
    bool gone = true;
    std::bitset<kTRows> up;
    for (int i = 0; i < n; i++) {
        int k = lyric_cell(old, row[i].line, row[i].row);
        bool in = now - lyr_.out_at >= kOutRank * row[i].rank + kMoveMs;
        gone = gone && in;
        if (k >= 0 && !in)
            up.set((size_t)k);
    }
    lyr_.gone = gone;
    bool ends = gone && !lyr_.fills;
    for (int k = 0; k < kTRows; k++) {
        LyrCell& c = lyr_.cell[k];
        if (c.text == old && !up[(size_t)k])
            c = LyrCell{};
        ends = ends && (!c.lean || (c.at >= 0 && now - lyric_lean_at(c) > kMoveMs));
    }
    if (ends || (gone && lyr_.quit))
        lyric_end();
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

double Style::lyric_lean(const LyrAt& at, int64_t now) const
{
    int k = lyric_cell(at.text, at.line, at.row);
    if (k >= 0 && lyr_.cell[k].rail > 0)
        return lyr_.cell[k].rail;
    if (!lyr_.out)
        return 0;
    if (at.text != lyr_.cur)
        return lyr_.out_at < 0 ? 0 : into((double)(now - lyr_.out_at - kOutRank * at.rank));
    if (k < 0 || !lyr_.cell[k].lean)
        return 0;
    const LyrCell& c = lyr_.cell[k];
    if (lyr_.out_at < 0 || c.at < 0)
        return kRail;
    return outof((double)(now - lyric_lean_at(c)));
}

double Style::lyric_share(int64_t now) const
{
    if (menu_run())
        return (double)menu_g(now) / kOne;
    if (!pr_.on || lk_.on || running())
        return 0;
    return std::clamp((double)(kRail - pull_edge(now)) / (kRail - kPullX0), 0.0, 1.0);
}

double Style::lyric_bend(const LyrAt& at, int64_t now) const
{
    constexpr double kMost = 2.5;
    const LyrLine& l = lyr_.text[at.text].lines[(size_t)at.line];
    const board::KeySpan& key = board::kKeySpans[(size_t)span_of(board::kKeyPlay)];
    int y = at.y - l.rows[(size_t)at.row].y, from = menu_run() ? (key.top + key.bottom) / 2 : pr_.line;
    double share = lyric_share(now);
    return share > 0 ? std::pow(share, std::min(pull_pow(y, y + l.h, from), kMost)) : 0;
}

bool Style::lyric_hides(int64_t now) const
{
    return dark_ || !(lk_.on ? up_ : drawn_) || lyric_share(now) >= 1;
}

void Style::lyric_look(int64_t now)
{
    LyrText& t = lyr_.text[lyr_.cur];
    t = LyrText{};
    t.track = lyf_.text->track;
    t.rev = lyf_.rev;
    t.look = true;
    t.lines.resize(1);
    LyrLine& l = t.lines[0];
    for (GlyphRun& g : wrap_runs(fonts_, kLine, kLooks, Dir::Auto, (kX1 - kX0) * 64, 1)) {
        LyrRow r;
        r.w = (std::max(g.width64, g.ink_right64) + 63) / 64;
        r.x = kX0;
        r.run = std::move(g);
        l.rows.push_back(std::move(r));
    }
    l.main = (int)l.rows.size();
    l.laid = l.whole = true;
    lyr_.ref = 0;
    lyr_.y = kSung;
    lyr_.look_at = now;
    lyr_.done = true;
}

bool Style::lyric_quits(int64_t now) const
{
    return lyr_.on && lyr_.quit && lyric_side(sides_[front_]) && !busy() && !down_ && drawn_ != dark_ && !lk_.on &&
           !pr_.on && !menu_up(now) && !fold_.on && tm_.to < 0 && rv_.to < 0 && !lyr_.out && !viewing();
}

void Style::lyric_quit(int64_t now)
{
    if (!lyric_quits(now))
        return;
    constexpr uint32_t kAnySong = kNone - 1;
    uint32_t song = lyf_.can ? lyf_.text->track : kAnySong;
    log_info("funeos: style lyrics close at %lld\n", (long long)now);
    leave(now);
    lyr_wish_ = song;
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
            int base = small ? kSmallBase : kBase, up = 0, down = 0;
            if (g.ink_top64 > base * 64 && fonts_.ink_rows(g, up, down))
                r.low = std::clamp(-up - base, 0, std::max(0, kTRowH - base - down));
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
        double dim = 1;
        if (text == lyr_.cur && lyr_.hold >= 0) {
            y += lyric_shift(k, frame_now_);
            dim = k == lyr_.hold ? 1 : 1 - kDim * lyric_grown(frame_now_) * (1 - lyric_lit(k, frame_now_));
        }
        for (int r = 0; r < (int)l.rows.size() && l.laid; r++) {
            const LyrRow& w = l.rows[(size_t)r];
            int h = l.main < 3 ? l.h : w.small ? kSmallH : kTRowH, top = y + w.y, from = l.main < 3 ? y : top;
            bool known = !rests && text == lyr_.cur && lyr_.tick > 0 && w.tick == lyr_.tick;
            double a = dim * std::min(rests ? 1 : seen(from, h),
                                      known ? soft(w.edge * kLightMs, kLightMs) : rest(from, h));
            if (a > 0 && n < most)
                out[n++] = {text, k, r, top, a, 0};
        }
    };
    int first = ref, y = px(at), top = y;
    int more = text == lyr_.cur && lyr_.hold >= 0 ? kLyrOpen : 0;
    while (first > 0 && top > kGone)
        top -= lyric_step_of(v[(size_t)--first]);
    for (int k = first; k < (int)v.size() && top < kOut + more; k++) {
        put(k, top);
        top += lyric_step_of(v[(size_t)k]);
    }
    return n;
}

void Style::lyric_edges(int64_t now)
{
    std::vector<LyrLine>& v = lyr_.text[lyr_.cur].lines;
    bool still = lyr_.edge_at < 0 || lyric_lies(now);
    double step = still ? 1 : (double)(now - lyr_.edge_at) / kLightMs;
    int n = (int)v.size(), last = lyr_.tick, more = lyr_.hold >= 0 ? kLyrOpen : 0;
    lyr_.tick = last + 1;
    lyr_.edge_at = now;
    lyr_.edges = false;
    bool moved = false;
    auto walk = [&](int ref, double at) {
        int k = ref, y = px(at);
        while (k > 0 && y > kGone)
            y -= lyric_step_of(v[(size_t)--k]);
        for (; k < n && y < kOut + more; y += lyric_step_of(v[(size_t)k++])) {
            LyrLine& l = v[(size_t)k];
            int top = y + lyric_shift(k, now);
            for (LyrRow& r : l.rows) {
                if (r.tick == lyr_.tick)
                    continue;
                double to = l.main < 3 ? rest(top, l.h) : rest(top + r.y, r.small ? kSmallH : kTRowH);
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
    int keep = lyric_slot();
    for (bool hot : {false, true})
        for (int i = 1; i <= kTRows; i++) {
            int k = (lyr_.last + i) % kTRows, slot = k / kTRowsSlot;
            bool words = k % kTRowsSlot < kTRowsWords, dev = slot < kDevHot && !words;
            if (dev == hot && t_own_[(size_t)k] == kTLyr && !used[(size_t)k] && !(words && slot == keep))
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
    bool timed = lyr_.text[lyr_.cur].timed;
    bool moves = lyr_.at >= 0 || scroll_.moving() || down_ || (lyr_.out && lyr_.out_at >= 0);
    int left = 0;
    lyric_ranks(row, shown);
    bool full = false, old = false;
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
    for (int k = 0; k < kTRows; k++)
        if (lyr_.cell[k].text == kLyrHeld) {
            used.set((size_t)k);
        } else if (lyr_.cell[k].text == (lyr_.cur ^ 1)) {
            used.set((size_t)k);
            old = true;
        }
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
        if (c < 0) {
            full = true;
            break;
        }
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
        cell.rank = row[i].rank;
        cell.lean = lyr_.out && lyr_.fills && i < shown;
        cell.miss = !all && i < shown && !cell.lean;
        got[given++] = &cell;
        used.set((size_t)c);
        lyr_.last = c;
    }
    for (int i = 0; i < shown; i++)
        left += lyric_cell(row[i].text, row[i].line, row[i].row) < 0;
    if (!left || (full && !old))
        lyr_.fills = false;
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
            c.at = now;
            seq_++;
            continue;
        }
        for (int i = 0; i < n && !c.miss; i++)
            c.miss = !c.lean && row[i].text == c.text && row[i].line == c.line && row[i].row == c.row;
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
        const LyrText& t = lyr_.text[c.text];
        if (c.text == lyr_.cur && !l.whole && !t.look && lyric_own_text()) {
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
        fonts_.draw(c, r.run, r.x * 64, s.y0 + r.low + (r.small ? kSmallBase : kBase), roles_.light, 256);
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
    lyr_sure_ = false;
    if (!lyf_.can)
        return;
    if (!lyric_have()) {
        if (!lyf_.read) {
            lyr_ask_ = now;
            return;
        }
        lyr_look_ = lyf_.looks ? now : -1;
        lyr_find_ = !lyf_.looks && lyf_.finds;
        if (!lyr_find_)
            notice(lyf_.looks ? kLooks : "No lyrics", now);
        return;
    }
    if (!lyr_.on)
        lyric_press(now);
    if (!lyr_.on) {
        lyr_ask_ = now;
        return;
    }
    notice_out(kLooks, now);
    push_move(Screen::Lyrics, kNone, now, np_art(), false);
    move_.cell = kCellNp;
    lyr_.pressed = false;
    lyr_wish_ = kNone;
}

void Style::lyric_wait(int64_t now)
{
    bool np = np_side(sides_[front_]) && stack_.back().screen == Screen::Np && drawn_;
    if ((!np && !busy() && !viewing()) || !lyf_.can)
        lyr_ask_ = lyr_look_ = -1;
    if (viewing() && lyr_look_ >= 0 && now - lyr_look_ > kLookMs)
        lyr_look_ = -1;
    if (Screen top = stack_.back().screen; top != Screen::Np && top != Screen::Lyrics && !busy())
        lyr_wish_ = kNone;
    if (!np || !lyf_.can || busy() || viewing() || (lyr_ask_ < 0 && lyr_look_ < 0 && lyr_wish_ == kNone))
        return;
    if (lyr_ask_ >= 0) {
        if (lyf_.read || now - lyr_ask_ > kMoveWaitMs) {
            lyf_.read = true;
            lyric_open(now);
        }
        return;
    }
    bool calm = !down_ && !pr_.on && !menu_up(now) && !fold_.on && !lk_.on && tm_.to < 0 && rv_.to < 0 && !dark_;
    bool wish = lyr_wish_ != kNone && lyf_.text && lyf_.text->track != lyr_wish_;
    if (lyr_wish_ != kNone && lyf_.read && !lyric_have())
        lyr_wish_ = lyf_.text->track;
    if (lyric_have() && calm && (wish || lyr_look_ >= 0)) {
        lyric_open(now);
    } else if (bool none = lyf_.read && !lyf_.looks && !lyr_sure_ && !lyric_have();
               lyr_look_ >= 0 && (none || now - lyr_look_ > kLookMs)) {
        lyr_look_ = -1;
        lyr_sure_ = false;
        notice("No lyrics", now);
    }
}

bool Style::lyric_even(int64_t now)
{
    if (!lyr_.pair)
        return true;
    if (down_ || lyric_hides(now) || (lyr_.out && lyr_.out_at >= 0)) {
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
    if (!lyr_.on && !running() && (comes || (here && !busy()))) {
        lyric_claim();
        if (lyric_have())
            lyric_load(now);
    }
    if (!lyr_.on || !lyf_.text)
        return;
    if (here && !busy())
        lyric_return(now);
    bool song = lyf_.can && lyf_.text->track == lyr_.text[lyr_.cur].track, waits = lyric_begun(now, true);
    if (here && !busy() && !waits && lyr_.text[lyr_.cur].track != kNone &&
        (!song || (lyf_.read && lyr_.text[lyr_.cur].rev != lyf_.rev)))
        lyric_swap(now);
    if (!waits && lyr_.text[lyr_.cur].look && ((lyf_.read && !lyf_.looks) || now - lyr_.look_at > kLookMs)) {
        lyric_swap(now);
        lyr_.tired = true;
    }
    if (here && !busy() && lyr_.text[lyr_.cur].track == kNone && (!lyf_.can || lyf_.read)) {
        lyr_.quit = !lyric_have() && (!lyf_.looks || lyr_.tired || !lyf_.can);
        if (lyric_have())
            lyric_load(now);
        else if (!lyr_.quit)
            lyric_look(now);
    }
    LyrText& t = lyr_.text[lyr_.cur];
    bool own = lyric_own_text(), hides = lyric_hides(now);
    if (own && t.offset != lyf_.text->offset_ms)
        lyric_times();
    lyric_turn(now);
    if (lyr_.at >= 0 && now >= lyr_.at + lyr_.ms) {
        lyr_.at = -1;
        lyr_.far = false;
        seq_++;
    }
    if (own && t.timed)
        lyric_follow(now);
    int64_t due = INT64_MAX;
    uint64_t words = lyric_words(due);
    if (!lyric_lies(now) && (words != lyr_.words || (!busy() && lyric_runs(now))))
        seq_++;
    lyr_.words = words;
    if (here)
        lyric_hold(now);
    if (lyr_.hand)
        lyric_scroll(now);
    lyric_edges(now);
    t_pair_ = here && !busy();
    if (t_pair_ && !down_)
        lyr_.pays = false;
    if (here && !running() && lyric_devs() && t_own_[kTRowsWords] == kTLyr)
        lyric_lend(now);
    if (here && !busy())
        lyric_own(lyric_slot());
    bool shows = std::exchange(lyr_.under, hides) && !hides, all = lyr_.pressed || comes || shows;
    if ((!own && !t.look) || running() || (hides && !comes))
        return;
    if (here && !busy() && !shows && (lyric_share(now) > 0 || !lyric_even(now)))
        return;
    if (all || (here && !busy()))
        lyric_paint(now, all);
    if (!here || busy() || lyr_.at >= 0 || lyr_.out || down_ || !own)
        return;
    if (!lyr_.done)
        lyric_rest();
    int slot = line_slot_;
    if (tm_.to < 0 && t_owns(slot, np_words(slot)) && !t_area_[slot].owed.empty())
        t_bump(slot, std::exchange(t_area_[slot].owed, Rect{}));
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
    bool still = lyric_lies(now);
    lyric_light(cur >= 0 && v[(size_t)cur].gap ? -1 : cur, still ? now - kLightMs : now);
    lyr_.into = lyr_.lit >= 0 ? sung - v[(size_t)lyr_.lit].ms : 0;
    if (lyr_.hand || (lyr_.hold >= 0 && lyr_.hold_out < 0))
        return;
    int to = lyric_next(sung);
    if (to < 0 || to == lyr_.ref)
        return;
    if (still) {
        lyr_.ref = to;
        lyr_.y = kSung;
        lyr_.at = -1;
        lyr_.far = false;
        lyric_lay(to, kSung);
        return;
    }
    int64_t left = v[(size_t)to].ms - sung;
    bool on = left > 0 && lyric_after(lyr_.ref) == to;
    lyric_go(to, kSung, on ? (int)std::min<int64_t>(left, kMoveMs) : kMoveMs, now);
}

void Style::lyric_grab(int64_t now)
{
    LyrText& t = lyr_.text[lyr_.cur];
    if (!lyr_.on || t.lines.empty() || t.look || scroll_.moving())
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
    lyric_shut(now);
    if (!lyr_.on || lyr_.hand || lyr_.out || lyr_.text[lyr_.cur].look || lyr_.text[lyr_.cur].lines.empty())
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
    if (down_ || scroll_.moving() || (lyr_.hold >= 0 && lyr_.hold_out < 0)) {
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
    if (lyr_.hold >= 0) {
        if (t.hit == Hit::Verb && lyr_.hold_out < 0)
            return Act::Offset;
        lyric_shut(now);
        return Act::None;
    }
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
    int y = px(lyric_place(frame_now_) + lyric_way(lyr_.ref, line)) + lyric_shift(line, frame_now_);
    if (l.gap || (l.main < 3 && rest(y, l.h) <= 0))
        return {};
    return Rect{kScreen.x0, y - kGap / 2, kRail, y + l.h + kGap - kGap / 2}.intersect(
        {kScreen.x0, kFirst - kGap / 2, kRail, kScreen.y1});
}

bool Style::lyric_turns() const
{
    return lyr_.out && lyr_.out_at >= 0 && !(lyr_.gone && lyr_.text[lyr_.cur].lines.empty());
}

bool Style::lyric_moves(int64_t now) const
{
    return lyr_.on && lyric_side(sides_[front_]) && !lyr_.under &&
           (lyric_turns() ||
            (lyr_.hold >= 0 && (lyr_.hold_out >= 0 || runs(lyr_.hold_at, now, kMoveMs))) ||
            (lyr_.at >= 0 && now < lyr_.at + lyr_.ms));
}

bool Style::lyric_runs(int64_t now) const
{
    constexpr int kTail = kLightMs + 20;
    if (!lyr_.on || !lyric_side(sides_[front_]))
        return false;
    return lyr_.at >= 0 || lyr_.edges || lyric_turns() || runs(lyr_.tap_at, now, kTapMs) ||
           std::any_of(std::begin(lyr_.light), std::end(lyr_.light),
                       [&](const LyrLight& i) { return i.line >= 0 && runs(i.at, now, kTail); }) ||
           std::any_of(std::begin(lyr_.cell), std::end(lyr_.cell),
                       [&](const LyrCell& c) { return c.text >= 0 && c.in > 0 && runs(c.in, now, kTail); });
}

int64_t Style::lyric_wake(int64_t now) const
{
    int64_t w = -1;
    auto take = [&](int64_t at) { w = w < 0 ? at : std::min(w, at); };
    bool waits = drawn_ && !busy() && !viewing();
    if (waits && lyr_ask_ >= 0)
        take(std::max(now + 1, lyr_ask_ + kMoveWaitMs + 1));
    if (waits && lyr_look_ >= 0)
        take(std::max(now + 1, lyr_look_ + kLookMs + 1));
    if (lyric_presses() && !lyr_.paid)
        take(now + 1);
    if (!lyr_.on || lyr_.under || dark_ || !lyric_side(sides_[front_]) || busy())
        return w;
    if (lyr_.look_at >= 0)
        take(std::max(now + 1, lyr_.look_at + kLookMs + 1));
    if (lyric_quits(now))
        take(now + 1);
    if (lyr_.arm >= 0)
        take(std::max(now + 1, lyr_.arm));
    if (lyr_.hold >= 0)
        take(lyr_.hold_out >= 0 || runs(lyr_.hold_at, now, kMoveMs + 20) ? now + 1
                                                                      : std::max(now + 1, lyr_.hold_last + kBackMs));
    const LyrText& t = lyr_.text[lyr_.cur];
    bool late = std::any_of(std::begin(lyr_.cell), std::end(lyr_.cell),
                            [](const LyrCell& c) { return c.text >= 0 && c.in < 0; });
    bool lies = lyric_lies(now);
    bool lays = !lyr_.done && !down_ && !lyr_.out && lyr_.at < 0 && lyric_own_text();
    bool pairs = lyr_.pair && !down_ && (lyric_own_text() || t.look);
    if (late || lays || pairs || (!lies && lyric_runs(now)))
        take(now + 1);
    if (!t.timed)
        return w;
    if (lyr_.hand && !down_ && !scroll_.moving())
        take(std::max(now + 1, lyr_.still + kBackMs));
    if (!lyf_.playing)
        return w;
    if (int k = lyric_after(lyr_.ref); k >= 0 && !lyr_.hand && lyr_.hold < 0)
        take(std::max(now + 1, now + t.lines[(size_t)k].ms - kMoveMs - lyf_.sung));
    if (lies)
        return w;
    int64_t due = INT64_MAX;
    lyric_words(due);
    if (due < INT64_MAX)
        take(std::max(now + 1, now + due));
    int k = std::max(lrc_at(lyf_.text->lines, lyf_.sung), -1) + 1;
    if (k < (int)t.lines.size())
        take(std::max(now + 1, now + t.lines[(size_t)k].ms - lyf_.sung));
    return w;
}

int Style::lyric_top(const LyrAt& at) const
{
    return at.y - lyr_.text[at.text].lines[(size_t)at.line].rows[(size_t)at.row].low;
}

void Style::lyric_op(Frame& f, uint16_t& id, const LyrAt& at, Rect clip, int64_t now) const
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
    int a = px(256 * at.a * in);
    Rect src{std::max(0, r.x - kInk), k * kTRowH, std::min(kRail, r.x + r.w + kInk), (k + 1) * kTRowH};
    int top = at.y - r.low;
    clip = clip.intersect({src.x0, top, src.x1, top + kTRowH});
    if (a <= 0 || clip.empty())
        return;
    bool cur = at.text == lyr_.cur;
    double lit = cur ? lyric_lit(at.line, now) : at.text != kLyrHeld && at.line == lyr_.old_lit ? 1 : 0;
    double tap = cur && at.line == lyr_.tap ? lyric_tapped(now) : 0;
    auto put = [&](int x0, int x1, double light) {
        Rect cut = clip.intersect({x0, clip.y0, x1, clip.y1});
        if (Op* o = cut.empty() ? nullptr : f.add(OpKind::Quad, id++)) {
            o->layer = kStyT;
            o->version = p.ver;
            o->stand = p.stand();
            o->src = {std::max(src.x0, x0), src.y0, std::min(src.x1, x1), src.y1};
            o->xf = Xform::at(0, fx_int(top - src.y0));
            o->clip = cut;
            o->cut = true;
            o->a = a;
            uint32_t rgb = key_mix(roles_.text2, roles_.light, (fx)std::lround(light * kOne));
            bool grey = r.small || (t.look && at.text != kLyrHeld);
            o->rgb = grey ? roles_.text2 : t.timed ? rgb : roles_.light;
            if (tap > 0 && !r.small)
                o->rgb = key_mix(o->rgb, roles_.key, (fx)std::lround(tap * kOne));
        }
    };
    if (r.stops.empty() || lit <= 0) {
        put(src.x0, src.x1, lit);
        return;
    }
    int64_t into = !cur                ? lyr_.old_into
                   : lyric_own_text() ? lyf_.sung - t.lines[(size_t)at.line].ms
                                      : lyr_.into;
    lit = cur && at.line == lyr_.lit ? 1 : lit;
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

void Style::lyric_ops(Frame& f, uint16_t first, int page) const
{
    const Pl& p = pl_[page];
    if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpTop))) {
        o->layer = (uint16_t)(kStyP0 + page);
        o->version = p.ver;
        o->stand = p.stand();
        o->src = {kScreen.x0, kScreen.y0, kScreen.x1, kHead};
        o->blend = Blend::Ground;
    }
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpUnder))) {
        o->src = {kScreen.x0, kHead, kScreen.x1, kScreen.y1};
        o->rgb = roles_.dark;
    }
}

void Style::lyric_head(Frame& f, uint16_t first, int side, int64_t now) const
{
    PullPose pose = pull_pose(side, now);
    HomePose hp = home_pose(pose);
    Rect h = hero_slot(line_slot_), art = square(hero_art().x0, hero_art().y0, hp.hero);
    Rect view{kScreen.x0, kHead, kRail, kScreen.y1};
    const Pl& t = pl_[kPlText2];
    int top = hero_art().y0;
    if (Op* o = tm_.at < 0 ? f.add(OpKind::Quad, (uint16_t)(first + kOpText)) : nullptr) {
        o->layer = kStyText2;
        o->version = t.ver;
        o->stand = t.stand();
        o->src = {h.x0, h.y0, h.x1, h.y0 + kHeadEnd - top};
        o->xf = Xform::at(fx_int(hp.x - h.x0), fx_int(top + hp.dy - h.y0));
        o->clip = Rect{hp.x, top + hp.dy, hp.x + h.x1 - h.x0, kHeadEnd + hp.dy}.intersect(view);
    }
    bool times = tm_.at < 0 && !menu_d(now);
    if (times && pushes_ && !seek_runs(now) && !wt_.shown && t_owns(line_slot_, np_words(line_slot_)) &&
        t_area_[line_slot_].owed.empty()) {
        const Pl& p = pl_[pl_of(kStyT)];
        int x0 = np_times_x(slots_[line_slot_]) + px_of(tok::rail_timesGap), tx = px_of(tok::rail_homeTextX);
        int y0 = np_split(1), sy = np_slot(line_slot_).y0 - kNpLinesTop;
        int dy = kLyrTimeBase - px_of(tok::rail_npAlbumBaseline);
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpTimes))) {
            o->layer = kStyT;
            o->version = p.ver;
            o->stand = p.stand();
            o->src = {x0, y0 + sy, kX1, y0 + sy + kTextSlotH};
            o->xf = Xform::at(fx_int(tx - x0), fx_int(dy - sy));
            o->clip = {tx, y0 + dy, tx + kX1 - x0, y0 + dy + kTextSlotH};
            o->cut = true;
            o->rgb = roles_.text2;
        }
    } else if (times && f.add(OpKind::Group, (uint16_t)(first + kOpTimes))) {
        Count c = seek_runs(now) ? Count{line_slot_, line_slot_, sk_.from, counting(now).p}
                                 : Count{line_slot_, line_slot_, slots_[line_slot_].second, kOne};
        line_times(f, first, false, c, 0, view, roles_.text2);
        f.add(OpKind::End, 0);
    }
    if (!flown(side, hero_art())) {
        cell_ops(f, (uint16_t)(first + kOpCover), tm_.to >= 0 ? tm_.hero_from : hero_cell_[0], art, view, 256);
        if (int a = veil(now))
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpVeil))) {
                o->src = veil_box(art, a);
                o->rgb = roles_.dark;
                o->a = fx_round(fx_mul(fx_int(256), tok::rail_veilA));
                o->clip = view;
                o->veil = true;
            }
    }
}

void Style::lyric_lines(Frame& f, uint16_t first, int64_t now) const
{
    double share = lyric_share(now);
    if (!lyr_.on || share >= 1 || !f.add(OpKind::Group, (uint16_t)(first + kOpLines)))
        return;
    int edge = open_left(now);
    Rect view{kScreen.x0, kHead, kRail, kScreen.y1}, cut{kScreen.x0, kHead, edge, kScreen.y1};
    uint16_t id = first;
    auto rows = [&](LyrAt* row, int n) {
        lyric_ranks(row, n);
        for (int i = 0; i < n; i++) {
            double d = std::max(lyric_lean(row[i], now), lyric_bend(row[i], now) * edge);
            int n0 = f.n;
            if (d >= edge)
                continue;
            lyric_op(f, id, row[i], view, now);
            lean_ops(f, n0, px(d), cut);
        }
    };
    LyrAt row[2 * kLyrSeen];
    if (lyr_.out)
        rows(row, lyric_set(lyr_.cur ^ 1, lyr_.old_ref, lyr_.old_y, row, 0, 2 * kLyrSeen));
    rows(row, lyric_seen(now, row, 2 * kLyrSeen));
    if (Rect r = lyric_held(now); !r.empty() && share <= 0)
        for (int i = 0; i < (int)lyr_.text[kLyrHeld].lines[0].rows.size(); i++) {
            int y = r.y0 + kHeldBase - kBase + lyr_.text[kLyrHeld].lines[0].rows[(size_t)i].y;
            double a = lyric_grown(now) * (i ? 1 - (double)bar_g(now) / kOne : 1);
            lyric_op(f, id, {kLyrHeld, 0, i, y, a, 0}, view.intersect(r), now);
        }
    f.add(OpKind::End, 0);
}

double Style::lyric_clock(int64_t now) const
{
    return sw_.on ? swipe_d(now) / swipe_span() * kLyrOutMs : (double)(now - move_.at);
}

int Style::lyric_in_ms(int64_t now) const
{
    LyrAt row[kLyrSeen];
    return kInLines + kMoveMs + kInRank * lyric_ranks(row, lyric_seen(now, row, kLyrSeen));
}

void Style::lyric_loads(Frame& f, uint16_t id, int x, int y, Rect view) const
{
    const Pl& p = pl_[kPlText2];
    Rect s = hero_slot(line_slot_);
    int base = px_of(tok::rail_homeTimeBaseline) + s.y0 - px_of(tok::rail_homeCoverY);
    if (Op* o = f.add(OpKind::Quad, id)) {
        o->layer = kStyText2;
        o->version = p.ver;
        o->stand = p.stand();
        o->src = line_box(s.x0, s.x0 + wt_.w, base, px_of(tok::rail_npTime), 0);
        o->xf = Xform::at(fx_int(x - s.x0), fx_int(y - base));
        o->clip = line_box(x, x + wt_.w, y, px_of(tok::rail_npTime), 0).intersect(view);
    }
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
        auto rows = [&](LyrAt* row, int n) {
            lyric_ranks(row, n);
            for (int i = 0, k = 0; i < n; i++) {
                k += i && row[i].line != row[i - 1].line;
                double d = in ? outof(t - kInLines - kInRank * row[i].rank) : into(t - kOutRank * k);
                double from = lyric_lean(row[i], now);
                int n0 = f.n;
                d = from + d * (kRail - from) / kRail;
                if (d >= kRail)
                    continue;
                lyric_op(f, id, row[i], view, now);
                lean_ops(f, n0, px(d), view);
            }
        };
        LyrAt row[2 * kLyrSeen];
        if (lyr_.out)
            rows(row, lyric_set(lyr_.cur ^ 1, lyr_.old_ref, lyr_.old_y, row, 0, 2 * kLyrSeen));
        rows(row, lyric_seen(now, row, 2 * kLyrSeen));
        f.add(OpKind::End, 0);
    }
    int page = ms_of(tok::rail_pageMs);
    double c = in ? eased(Curve::Lift, t, page) : 1 - eased(Curve::Lift, t - kOutCover, page);
    double up = in ? soft(t - kInWords, kInWordsMs) : 1 - soft(t - kOutWords, kLightMs);
    if (f.add(OpKind::Group, (uint16_t)(first + kOpTimes))) {
        uint16_t id = first;
        std::string s = lyric_time();
        int w = wt_.shown ? wt_.w : (times_w64(s) + 63) / 64, tx = px_of(tok::rail_homeTextX);
        int base = px_of(tok::rail_npAlbumBaseline);
        double x = kX1 - w + (tx - kX1 + w) * c, y = base + (kLyrTimeBase + kTimeDrop - base) * c;
        y -= c > 0 ? kTimeDrop * up : 0;
        if (!wt_.shown)
            count_ops(f, id, s, px(x), px(y), false, view, roles_.text2, 256);
        else if (pl_[kPlText2].whole >= wt_.text)
            lyric_loads(f, id, px(x), px(y), view);
        f.add(OpKind::End, 0);
    }
    head_fly(f, first, c, up, both ? move_.words : 0, view, now);
}

}
