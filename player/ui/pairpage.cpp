#include "pairpage.h"

#include "../board/board.h"
#include "../gfx/wrap.h"
#include "../lib/util.h"
#include "accent.h"
#include "btstate.h"
#include "roles.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms_of(fx t) { return t >> kFxBits; }

std::string word_of(const std::string& s) { return s.substr(0, s.find(' ')); }

}

fx pulse_scale(int64_t at, int64_t now)
{
    const int t[5] = {0, ms_of(tok::motion_pulse_t1), ms_of(tok::motion_pulse_t2), ms_of(tok::motion_pulse_t3),
                      ms_of(tok::motion_pulse_t4)};
    const fx s[5] = {kOne, tok::motion_pulse_s1, tok::motion_pulse_s2, tok::motion_pulse_s3, tok::motion_pulse_s4};
    int64_t e = now - at;
    if (e < 0 || e >= t[4])
        return kOne;
    for (int i = 0; i < 4; i++)
        if (e < t[i + 1]) {
            if (t[i + 1] == t[i])
                continue;
            fx p = (fx)((e - t[i]) * kOne / (t[i + 1] - t[i]));
            return fx_lerp(s[i], s[i + 1], curve(Curve::Sine, p));
        }
    return kOne;
}

std::string bt_own_name(const BtModel& m) { return m.alias.empty() ? board::kDeviceName : m.alias; }

bool PairingDraw::ring_hit(fx x, fx y) const
{
    fx half = tok::backRing / 2, cy = kPairRingY + fx_div(fx_int(ring_dy()), ppu());
    return x >= canvas_w() / 2 - half && x < canvas_w() / 2 + half && y >= cy - half && y < cy + half;
}

RingAt PairingDraw::press_ring() const
{
    RingAt at;
    at.d = px(tok::backRing);
    at.stroke = px(tok::ringStrokeFocused);
    at.cx = px(canvas_w() / 2);
    at.cy = px(kPairRingY) + ring_dy();
    at.clip = kScreen;
    return at;
}

Rect PairingDraw::ring_rect() const
{
    int base = px(tok::backRing), r = fx_round((base / 2 + ring_halo(base) + 1) * tok::motion_pulse_s2);
    int cx = px(canvas_w() / 2), cy = px(kPairRingY) + ring_dy();
    return Rect{cx - r, cy - r, cx + r, cy + r}.intersect(kScreen);
}

const Coverage& PairingDraw::arc_of(int sweep)
{
    if (!arc_have_ || sweep != arc_sweep_) {
        arc_coverage(px(tok::backRing), px(tok::ringStrokeFocused), tok::ringArcStart >> kFxBits, sweep, arc_);
        arc_sweep_ = sweep;
        arc_have_ = true;
    }
    return arc_;
}

void PairingDraw::ring_picture(Canvas& c, GlyphCache& glyphs, int sweep, int cx, int cy)
{
    int d = px(tok::backRing), stroke = px(tok::ringStrokeFocused);
    draw_centered(c, glyphs.ring(d, stroke), cx, cy, kWhite,
                  sweep > 0 && accent_off() ? alpha256(tok::overlayDim) : 256);
    draw_centered(c, glyphs.glyph("bluetooth", d / 2), cx, cy, kWhite, 256);
    if (sweep > 0)
        draw_centered(c, arc_of(sweep), cx, cy, accent(ui_scheme()), 256);
}

bool PairingDraw::draw(Canvas& c, Fonts& fonts, GlyphCache& glyphs, const std::string& name, const std::string& state,
                       const std::string& h, int sweep, fx scale, fx lit)
{
    Rect clip{px(tok::hubEdge), px(tok::page_contentTop), px(canvas_w() - tok::hubEdge), px(content_bottom())};
    std::string line = one_line(fonts, role::npArtist.style(), name, clip.x1 * 64 - to64(tok::hubEdge));
    int drop = mark_drop(fonts, role::npArtist.style(), line, to64(tok::hubEdge), clip, px(kPairNameBase), clip.y0);
    int nb = px(kPairNameBase) + std::max(0, drop);
    auto text = [&](const TextStyle& st, const std::string& s, int x64, int base, int a) {
        Rect keep = c.clip();
        c.set_clip(clip.intersect(keep));
        bool ok = c.clip().empty() || fonts.draw(c, st, s.c_str(), x64, base, kWhite, a);
        c.set_clip(keep);
        return ok;
    };
    PageInk title(c, InkRole::Plane, kPgTitle);
    bool ok = text(role::npArtist.style(), line, to64(tok::hubEdge), nb, alpha256(role::npArtist.alpha)) && drop >= 0;
    PageInk under(c, InkRole::Sub, kPgSub);
    int sb = px(tok::page_contentTop + sz().btStateDrop);
    if (!state.empty())
        ok = text(sz().listCount.style(), state, to64(tok::hubEdge), sb, alpha256(sz().listCount.alpha)) && ok;
    int base = px(tok::backRing), stroke = px(tok::ringStrokeFocused);
    int d = fx_round(base * scale);
    int cx = px(canvas_w() / 2), cy = px(kPairRingY);
    int above = state.empty() ? nb + fonts.descent(role::npArtist.style().px)
                              : sb + fonts.descent(sz().listCount.style().px);
    TextStyle st = role::listCount.style();
    auto line_base = [&](size_t i) { return px(kPairHintBase + (fx)i * tok::qpHintPitch); };
    if (h != hint_for_) {
        hint_for_ = h;
        hint_lines_ = pair_hint_lines(fonts, st, h);
    }
    int last = line_base(std::max<size_t>(1, hint_lines_.size()) - 1) + fonts.descent(st.px);
    lift_ = hint_lines_.empty() ? 0 : std::clamp(last - px(content_bottom()), 0, std::max(0, cy - base / 2 - above));
    cy -= lift_;
    int ring_a = sweep > 0 && accent_off() ? alpha256(tok::overlayDim) : 256;
    PageInk ring(c, InkRole::Plane, kPgRing);
    if (scale == kOne) {
        draw_ring_press(c, glyphs, d, stroke, cx, cy, lit);
    } else if (scale > 0 && lit > 0) {
        const Coverage& h = glyphs.halo(base, stroke, ring_halo(base));
        Coverage hc;
        scale_coverage(h, (int)((int64_t)h.w * d / base), hc);
        draw_centered(c, hc, cx, cy, kWhite, alpha256(lit));
        int in = base - 2 * stroke;
        if (in > 0) {
            Coverage dc;
            scale_coverage(glyphs.ring(in, in / 2), (int)((int64_t)in * d / base), dc);
            draw_centered(c, dc, cx, cy, kWhite, alpha256(fx_mul(lit, tok::vol_discAlpha)));
        }
    }
    if (scale == kOne) {
        ring_picture(c, glyphs, sweep, cx, cy);
    } else if (scale > 0) {
        Coverage rc, gc;
        scale_coverage(glyphs.ring(base, stroke), d, rc);
        scale_coverage(glyphs.glyph("bluetooth", base / 2), d / 2, gc);
        draw_centered(c, rc, cx, cy, kWhite, ring_a);
        draw_centered(c, gc, cx, cy, kWhite, 256);
        if (sweep > 0) {
            Coverage a;
            scale_coverage(arc_of(sweep), d, a);
            draw_centered(c, a, cx, cy, accent(ui_scheme()), 256);
        }
    }
    PageInk hints(c, InkRole::Sub, kPgStatus);
    int center64 = to64(canvas_w() / 2);
    for (size_t i = 0; i < hint_lines_.size(); i++) {
        int w = fonts.width64(st, hint_lines_[i].c_str());
        int x64 = std::max(to64(tok::hubEdge), center64 - w / 2);
        ok = text(st, hint_lines_[i], x64, line_base(i) - lift_, alpha256(role::listCount.alpha)) && ok;
    }
    return ok;
}

std::vector<std::string> pair_hint_lines(Fonts& fonts, const TextStyle& st, const std::string& h, bool* whole)
{
    std::vector<std::string> lines;
    TextBlock b;
    int w64 = to64(canvas_w() - 2 * tok::hubEdge);
    WrapSpec w{1, (size_t)(tok::textLines >> kFxBits), Break::Even, w64};
    w.gt = w.pack = true;
    wrap_block(fonts, st, h, w64, w, b);
    for (const std::pair<size_t, size_t>& r : b.lines)
        lines.push_back(h.substr(r.first, r.second - r.first));
    if (whole)
        *whole = b.complete;
    return lines;
}

void PairPage::start()
{
    chrome_.measure(fonts_, "phone app", {});
    chrome_.set_header_look(tok::page_headerX, tok::page_settingsHeaderAlpha);
}

void PairPage::set_model(const BtModel& m, bool present, bool lost, int64_t now)
{
    std::string was = word_of(count()), said = hint();
    now_ = now;
    lost_ = lost;
    bool shut = m_.window == BtWindow::Companion && m.window != BtWindow::Companion;
    m_ = m;
    present_ = present;
    down_ = bt_down(m_, present_, lost);
    if (blocked())
        press_.reset();
    if (shut && m_.companion_phone.empty())
        paired_ = connected_ = false;
    if (word_of(count()) != was || hint() != said)
        dirty_ = true;
    refresh_count(now);
}

void PairPage::refresh_count(int64_t now)
{
    std::string v = count();
    if (v == shown_count_)
        return;
    if (word_of(v) != word_of(shown_count_)) {
        if (!shown_count_.empty())
            count_at_ = now;
        dirty_ = true;
    }
    shown_count_ = v;
}

void PairPage::open(int64_t now, bool ask)
{
    paired_ = connected_ = false;
    bound_.clear();
    ring_pulse_ = -1000000;
    count_at_ = -1;
    now_ = now;
    shown_count_ = count();
    touch_down_ = false;
    press_.reset();
    dirty_ = true;
    if (ask)
        ask_pair();
}

void PairPage::close() { post(BtCommand::CompanionPair, 0); }

void PairPage::bound(int64_t now, const std::string& path)
{
    paired_ = true;
    connected_ = false;
    bound_ = path;
    ring_pulse_ = now;
    set_model(m_, present_, lost_, now);
    dirty_ = true;
}

void PairPage::unbind(int64_t now)
{
    paired_ = connected_ = false;
    bound_.clear();
    set_model(m_, present_, lost_, now);
    dirty_ = true;
}

void PairPage::hello(int64_t now)
{
    paired_ = connected_ = true;
    set_model(m_, present_, lost_, now);
    dirty_ = true;
}

std::string PairPage::count() const
{
    if (down_)
        return "unavailable";
    if (m_.window == BtWindow::Companion)
        return m_.approved.empty() ? "pairing " + std::to_string(bt_seconds(m_, now_)) : "pairing";
    if (connected_)
        return "connected";
    if (paired_)
        return "paired";
    return m_.code_late ? "timed out" : "";
}

std::string PairPage::hint(bool ring) const
{
    if (down_)
        return "bluetooth unavailable";
    if (m_.window == BtWindow::Companion && !m_.approved.empty())
        return "";
    if (m_.window == BtWindow::Companion)
        return ring ? "pair from your phone, tap phone app to stop" : "pair from your phone, go back to stop";
    if (paired_ && !connected_)
        return "open the app on your phone";
    return ring ? "tap the ring so devices can find this player" : "tap the name so devices can find this player";
}

void PairPage::post(BtCommand::Type t, int n)
{
    if (!send_)
        return;
    BtCommand c;
    c.type = t;
    c.n = n;
    send_->post(c);
}

PairPage::Act PairPage::ring_action()
{
    if (down_) {
        post(BtCommand::Page, 0);
        return Act::None;
    }
    if (starting() || window_open())
        return Act::None;
    return Act::Open;
}

PairPage::Act PairPage::header_action()
{
    if (window_open()) {
        post(BtCommand::CompanionPair, 0);
        return Act::None;
    }
    return Act::Back;
}

Rect PairPage::content_rect() const { return {0, px(tok::page_contentTop), canvas_px(), px(content_bottom())}; }

void PairPage::draw_count(Canvas& c)
{
    if (shown_count_.empty())
        return;
    PageInk ink(c, InkRole::Sub, kPgNumber);
    if (!fonts_.draw(c, role::listCount.style(), shown_count_.c_str(), to64(tok::hubEdge), px(tok::page_countBaseline),
                     kWhite, alpha256(role::listCount.alpha)))
        retry_ = true;
}

int PairPage::sweep(int64_t now) const
{
    return m_.window == BtWindow::Companion && m_.approved.empty()
               ? 360 * bt_seconds(m_, now) / (tok::bt_pairingS >> kFxBits)
               : 0;
}

void PairPage::draw_content(Canvas& c, int64_t now)
{
    if (!pairing_.draw(c, fonts_, glyphs_, bt_own_name(m_), "", hint(), sweep(now),
                       !rest_         ? ring_scale(now)
                       : ring_hidden_ ? 0
                                      : kOne,
                       rest_ ? 0 : press_.look(now)))
        retry_ = true;
}

void PairPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus)
{
    (void)hide_focus;
    now_ = now;
    if (!twin_)
        refresh_count(now);
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    draw_count(c);
    c.set_clip(kScreen);
    c.set_clip(content_rect());
    draw_content(c, now);
    c.set_clip(kScreen);
    drawn_secs_ = bt_seconds(m_, now);
    dirty_ = retry_ || chrome_.repaints(now);
}

Rect PairPage::count_rect() const
{
    TextStyle st = role::listCount.style();
    int base = px(tok::page_countBaseline);
    return {0, base - fonts_.ascent(st.px), canvas_px(), base + fonts_.descent(st.px)};
}

Rect PairPage::update(Canvas& c, int64_t now)
{
    if (!dirty_ && !animating(now))
        return {};
    if (dirty_ || retry_ || chrome_.repaints(now) || chrome_.repaints(now_) || word_of(count()) != word_of(shown_count_)) {
        render(c, now, 0, false);
        return kScreen;
    }
    Rect area = seconds_rect(), bound = c.bound(), keep = c.clip();
    c.set_bound(area.intersect(bound));
    render(c, now, 0, false);
    c.set_bound(bound);
    c.set_clip(keep);
    return area;
}

bool PairPage::animating(int64_t now) const
{
    if (dirty_ || retry_ || ring_hidden_ || chrome_.moving(now) || ring_pulses(now) || press_.stale(now))
        return true;
    return m_.window != BtWindow::None && bt_seconds(m_, now) != drawn_secs_;
}

bool PairPage::content_due(int64_t now) const
{
    return dirty_ || retry_ || (m_.window != BtWindow::None && bt_seconds(m_, now) != drawn_secs_);
}

bool PairPage::ring_pulses(int64_t now) const { return now - ring_pulse_ < ms_of(tok::motion_pulse_t4); }

int PairPage::press_ring(int64_t now, RingAt& at, fx& lit) const
{
    lit = press_.lit(now);
    if (lit <= 0)
        return 0;
    at = pairing_.press_ring();
    at.clip = at.clip.intersect(content_rect());
    at.arc = sweep(now);
    return 1;
}

bool PairPage::in_motion(int64_t now) const
{
    return chrome_.moving(now) || now - ring_pulse_ < ms_of(tok::motion_pulse_t4) || press_.stale(now);
}

uint32_t PairPage::text_rev() const
{
    return (uint32_t)stamp_mix({hash64(word_of(count())), hash64(hint()), hash64(bt_own_name(m_))});
}

int PairPage::seconds_left(int64_t now) const { return m_.window != BtWindow::None ? bt_seconds(m_, now) : -1; }

int64_t PairPage::wake_at(int64_t now) const
{
    if (m_.window == BtWindow::None)
        return -1;
    int64_t left = m_.window_end - now;
    if (left <= 0)
        return -1;
    return now + (left % 1000 == 0 ? 1000 : left % 1000);
}

PairPage::Act PairPage::event(const Event& e, int64_t now)
{
    switch (e.kind) {
    case Ev::KnobSelect:
        return ring_action();
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        if (!blocked() && pairing_.ring_hit(e.x, e.y))
            press_.down(now);
        return Act::None;
    case Ev::TouchMove:
        if (touch_down_ && !touch_tap(touch_x_, touch_y_, e.x, e.y))
            press_.slop_cancel(now);
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        if (!touch_tap(touch_x_, touch_y_, e.x, e.y)) {
            press_.slop_cancel(now);
            return Act::None;
        }
        Act a = chrome_.header_hit(touch_x_, touch_y_)  ? header_action()
                : pairing_.ring_hit(touch_x_, touch_y_) ? ring_action()
                                                        : Act::None;
        press_.tap(now, a != Act::None);
        return a;
    }
    default:
        return Act::None;
    }
}

}
