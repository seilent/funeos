#include "usbdacpage.h"

#include <algorithm>

#include "../board/board.h"
#include "../lib/util.h"
#include "accent.h"
#include "roles.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms_of(fx t) { return t >> kFxBits; }

constexpr fx kNameBase = tok::page_contentTop + tok::btNameDrop;
fx state_base() { return tok::page_contentTop + sz().btStateDrop; }

}

void UsbDacPage::start()
{
    std::vector<const char*> pv = {"host", "eq"};
    if (board::kUacFeedback)
        pv.push_back("settings");
    chrome_.measure(fonts_, "usb dac", pv);
    eq_.set_stages(true);
    eq_.start();
    mix_.set(kOne);
}

Rect UsbDacPage::content_rect() const { return {0, px(tok::page_contentTop), kPortraitW, px(content_bottom())}; }

void UsbDacPage::open(int64_t now)
{
    pivot_ = Host;
    eq_.open(eqs_, eq_out_, now);
    motion_.end();
    chrome_.set_active(Host);
    focus_ = 0;
    prev_focus_ = -1;
    mix_.set(kOne);
    build(now);
    cancel_touch();
    dirty_ = true;
}

void UsbDacPage::set_eq_output(int out, int64_t now)
{
    if (out == eq_out_)
        return;
    eq_out_ = out;
    if (eqs_ && eq_.output() % kEqOutputs != out) {
        eq_.open(eqs_, out, now);
        rev_++;
        dirty_ = true;
    }
}

bool UsbDacPage::unavailable(int64_t now) const
{
    return s_.failed || (!s_.up && rise_ >= 0 && now - rise_ >= kUsbDacSwitchMs);
}

void UsbDacPage::build(int64_t now)
{
    std::string name = "usb audio", state;
    shown_unavailable_ = unavailable(now);
    if (shown_unavailable_) {
        state = "unavailable";
    } else if (s_.live) {
        name = std::to_string(s_.rate) + (s_.dop ? " dop (muted)" : " pcm");
        state = "playing";
    } else {
        state = s_.configured ? "connected" : "not connected";
    }
    if (name != name_ || state != state_) {
        rev_++;
        dirty_ = true;
    }
    name_ = name;
    state_ = state;
}

void UsbDacPage::set_state(const UsbDacState& s, int64_t rise, int64_t now)
{
    if (s == s_ && rise == rise_ && unavailable(now) == shown_unavailable_)
        return;
    s_ = s;
    rise_ = rise;
    build(now);
}

void UsbDacPage::set_rows(const std::vector<SRow>& rows)
{
    if (rows == rows_)
        return;
    Act keep = focus_act();
    rows_ = rows;
    focus_ = 0;
    for (size_t i = 0; i < rows_.size(); i++)
        if (rows_[i].act == keep)
            focus_ = (int)i;
    prev_focus_ = -1;
    mix_.set(kOne);
    rev_++;
    dirty_ = true;
}

UsbDacPage::Act UsbDacPage::focus_act() const
{
    return focus_ < (int)rows_.size() ? rows_[(size_t)focus_].act : Act::None;
}

bool UsbDacPage::focus_on(Act a)
{
    for (size_t i = 0; i < rows_.size(); i++)
        if (rows_[i].act == a) {
            if ((int)i != focus_) {
                focus_ = (int)i;
                prev_focus_ = -1;
                mix_.set(kOne);
                rev_++;
                dirty_ = true;
            }
            return true;
        }
    return false;
}

void UsbDacPage::unpress_focus(int64_t now)
{
    eq_.list().unpress_focus(now);
    if (was_focus_ < 0)
        return;
    focus_ = was_focus_;
    prev_focus_ = was_prev_;
    was_focus_ = -1;
    mix_.set(kOne);
    dirty_ = true;
}

void UsbDacPage::move_row(int to, int64_t now)
{
    was_focus_ = -1;
    if (to < 0 || to >= (int)rows_.size() || to == focus_)
        return;
    prev_focus_ = focus_;
    focus_ = to;
    mix_.run(now, 0, kOne, ms_of(tok::motion_focusAlpha), Curve::Linear);
    press_dirty_ = true;
    if (key_glow_ && glow_.key() >= 0 && glow_.key() != to) {
        std::swap(glow_, back_glow_);
        back_glow_.fade(now);
        glow_.down(to, now);
        lit_.down(to, now);
    }
}

bool UsbDacPage::row_box(int i, fx& x1, fx& y0, fx& y1) const
{
    lay();
    if (i < 0 || (size_t)i >= rows_.size() || (size_t)i + 1 >= tops_.size())
        return false;
    x1 = canvas_w() - tok::hubEdge;
    y0 = tok::page_contentTop + (i ? tops_[(size_t)i] : 0);
    y1 = tok::page_contentTop + tops_[(size_t)i + 1];
    return true;
}

int UsbDacPage::row_hit(fx x, fx y) const
{
    fx x1, y0, y1;
    for (int i = 0; row_box(i, x1, y0, y1); i++) {
        if (x >= x1 || y < y0)
            return -1;
        if (y < y1)
            return i;
    }
    return -1;
}

void UsbDacPage::lay() const
{
    uint64_t key = stamp_mix({(uint64_t)rev_, (uint64_t)fonts_.faces_ready(), (uint64_t)(uint32_t)ppu()});
    if (laid_ && key == laid_key_)
        return;
    laid_ = true;
    laid_key_ = key;
    heights_.assign(rows_.size(), 0);
    row_lines_.assign(rows_.size(), SettingsLines{});
    for (size_t i = 0; i < rows_.size(); i++)
        heights_[i] = settings_row_h(fonts_, role::pageRowTitle, rows_[i].title, rows_[i].value, rows_[i].words, false,
                                     (size_t)(tok::textLines >> kFxBits), &row_lines_[i]);
    settings_tops(heights_, tops_);
}

void UsbDacPage::land()
{
    motion_.end();
    chrome_.land();
    eq_.land();
    dirty_ = true;
}

void UsbDacPage::key_down(int64_t now)
{
    if (pivot_ == Eq) {
        eq_.key_down(now);
        return;
    }
    if (pivot_ != Settings)
        return;
    lit_.down(focus_, now);
    glow_.down(focus_, now);
    key_glow_ = true;
    press_dirty_ = true;
}

void UsbDacPage::key_up()
{
    key_glow_ = false;
    lit_.up();
    press_dirty_ = glow_.off() || press_dirty_;
    eq_.key_up();
}

void UsbDacPage::cancel_touch()
{
    touch_down_ = false;
    lit_.up();
    press_dirty_ = glow_.off() || press_dirty_;
    press_dirty_ = back_glow_.off() || press_dirty_;
    key_glow_ = false;
    eq_.cancel_touch();
}

bool UsbDacPage::step(int64_t now) { return pivot_ == Eq && eq_.list().step(now); }

bool UsbDacPage::header_pressed() const
{
    if (pivot_ == Eq)
        return eq_.touch_held() && chrome_.header_hit(eq_.touch_x(), eq_.touch_y());
    return touch_down_ && chrome_.header_hit(touch_x_, touch_y_);
}

void UsbDacPage::switch_pivot(int p, int64_t now, int dir)
{
    int n = chrome_.pivots();
    if (n <= 1)
        return;
    p = std::clamp(p, 0, n - 1);
    if (p == pivot_)
        return;
    bool ready = scratch_.px && motion_.prepared(pane_stamp());
    cancel_touch();
    if (pivot_ == Eq)
        eq_.close(now);
    if (p == Eq)
        eq_.open(eqs_, eq_out_, now);
    if (!scratch_.px) {
        pivot_ = p;
        chrome_.set_active(p);
        fade_.show(now);
        dirty_ = true;
        return;
    }
    land();
    if (!ready)
        leave(now);
    else
        from_thumb_ = thumb(now);
    if (dir == 0)
        dir = loop_dir(pivot_, p, n);
    pivot_ = p;
    fade_.show(now);
    chrome_.switch_to(p, now, dir);
    motion_.begin(now, dir);
    dirty_ = true;
}

void UsbDacPage::leave(int64_t now)
{
    Canvas sc(motion_.out());
    Rect area = content_rect();
    sc.set_clip(area);
    page_ground(sc, area, ui_scheme());
    fonts_.begin_frame(-1);
    draw_content(sc, now, false);
    fonts_.begin_frame(kGlyphCap);
    keep_leave(now);
}

void UsbDacPage::keep_leave(int64_t now)
{
    from_thumb_ = thumb(now);
    motion_.prepare(pane_stamp());
}

void UsbDacPage::pivot_prepare(int64_t now)
{
    if (scratch_.px && !motion_.active(now) && !motion_.prepared(pane_stamp()))
        leave(now);
}

uint64_t UsbDacPage::pane_stamp() const
{
    const ListView& l = eq_.list();
    return stamp_mix(
        {rev_, (uint64_t)pivot_, l.gen(), (uint64_t)l.offset(), (uint64_t)(int64_t)focus_, (uint64_t)scheme_gen()});
}

void UsbDacPage::draw_host(Canvas& c, int64_t now)
{
    Rect keep = c.clip();
    Rect clip{px(tok::hubEdge), px(tok::page_contentTop), px(canvas_w() - tok::hubEdge), px(content_bottom())};
    int d = mark_drop(fonts_, role::npArtist.style(), name_, to64(tok::hubEdge), clip, px(kNameBase), clip.y0);
    c.set_clip(clip.intersect(keep));
    int base = px(kNameBase) + std::max(0, d);
    bool ok = c.clip().empty() || fonts_.draw(c, role::npArtist.style(), name_.c_str(), to64(tok::hubEdge), base,
                                              kWhite, alpha256(role::npArtist.alpha));
    ok = ok && d >= 0;
    c.set_clip(keep);
    ok = fonts_.draw(c, sz().listCount.style(), state_.c_str(), to64(tok::hubEdge), px(state_base()), kWhite,
                     alpha256(sz().listCount.alpha)) &&
         ok;
    if (!ok)
        retry_ = true;
}

void UsbDacPage::draw_settings(Canvas& c, int64_t now)
{
    if (rows_.empty())
        return;
    for (int i = 0; i < (int)rows_.size(); i++) {
        if (rest_ && i == hide_whole_)
            continue;
        fx f = focus_mix(i, now);
        int top = row_px(i);
        const SRow& r = rows_[(size_t)i];
        bool lit = rest_ ? i == step_row_ && step_lit_ : lit_.on(i, now);
        if (!rest_ && glow_.key() == i && !lit && !glow_.live(now))
            glow_.clear();
        if (!rest_ && back_glow_.key() == i && !back_glow_.live(now))
            back_glow_.clear();
        PressGlow* g = rest_ ? nullptr : glow_.key() == i ? &glow_ : back_glow_.key() == i ? &back_glow_ : nullptr;
        if (!draw_settings_row(c, fonts_, role::pageRowTitle, r.title, r.value, top, f, r.words, lit, g, now, false,
                               false, heights_[(size_t)i], (size_t)(tok::textLines >> kFxBits),
                               &row_lines_[(size_t)i]))
            retry_ = true;
    }
}

void UsbDacPage::draw_content(Canvas& c, int64_t now, bool hide_focus)
{
    if (pivot_ == Host)
        draw_host(c, now);
    else if (pivot_ == Eq && !eq_.draw_content(c, now, hide_focus))
        retry_ = true;
    else if (pivot_ == Settings)
        draw_settings(c, now);
}

void UsbDacPage::pivot_band(int64_t now)
{
    Rect area = content_rect();
    Rect band = motion_.in_band(area, now, pane_stamp());
    if (!band.empty()) {
        Canvas sc(motion_.in());
        sc.set_clip(band);
        page_ground(sc, band, ui_scheme());
        bool keep = retry_;
        retry_ = false;
        uint32_t owed = fonts_.owed_epoch();
        fonts_.begin_frame(-1);
        draw_content(sc, now, false);
        fonts_.begin_frame(kGlyphCap);
        motion_.band_done(band, area, !retry_ && fonts_.owed_epoch() == owed);
        retry_ = keep || retry_;
    }
}

void UsbDacPage::draw_motion(Canvas& c, int64_t now)
{
    pivot_band(now);
    Rect area = content_rect();
    Rect keep = c.clip();
    c.set_clip(area.intersect(keep));
    page_ground(c, area, ui_scheme());
    Rect rs[PivotMotion::kRows];
    int n = pivot_rows(now, rs, PivotMotion::kRows);
    motion_.compose(c, area, rs, n, now, pivot_ground());
    c.set_clip(keep);
}

int UsbDacPage::pivot_rows(int64_t now, Rect* out, int cap) const
{
    (void)now;
    if (cap < 1)
        return 0;
    out[0] = PivotMotion::row_rect(content_rect(), tok::page_contentTop, canvas_h() - tok::page_contentTop);
    return 1;
}

Thumb UsbDacPage::pivot_tick(int64_t now)
{
    retry_ = false;
    pivot_band(now);
    thumb_ = thumb(now);
    drawn_off_ = list_offset();
    drawn_at_ = now;
    bool content = pivot_ == Eq && eq_.content_dirty();
    eq_.drawn();
    press_dirty_ = false;
    dirty_ = (!motion_.take_serve() && (dirty_ || content)) || retry_;
    return thumb_;
}

uint64_t UsbDacPage::pane_version() const
{
    return stamp_mix({pane_stamp(), (uint64_t)(int64_t)focus_});
}

Thumb UsbDacPage::thumb(int64_t now)
{
    const ListView& l = eq_.list();
    Thumb t = pivot_ == Eq ? eq_.thumb(now) : Thumb{};
    fade_.track(t.on(), pivot_ == Eq && l.moving(), now);
    return motion_.thumb(from_thumb_, t.faded(fade_.at(now)), now);
}

void UsbDacPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus)
{
    bool was = retry_;
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    c.set_clip(kScreen);
    bool moving = motion_.active(now) || chrome_.moving(now);
    c.set_clip(content_rect());
    if (motion_.active(now) && !rest_)
        draw_motion(c, now);
    else
        draw_content(c, now, hide_focus);
    if (twin_) {
        retry_ = was;
        c.set_clip(kScreen);
        return;
    }
    thumb_ = thumb(now);
    draw_thumb(c, thumb_);
    c.set_clip(kScreen);
    drawn_off_ = list_offset();
    drawn_at_ = now;
    eq_.drawn();
    if (pivot_ == Eq)
        eq_.mark(now);
    else if (pivot_ == Settings)
        mark(now);
    press_dirty_ = false;
    dirty_ = retry_ || moving;
}

bool UsbDacPage::shell_busy(int64_t now) const
{
    return dirty_ || retry_ || shell_moving(now) || unavailable(now) != shown_unavailable_;
}

bool UsbDacPage::shell_moving(int64_t now) const { return motion_.active(now) || chrome_.moving(now); }

bool UsbDacPage::press_busy(int64_t now) const
{
    return press_dirty_ || glow_.moving(now) || back_glow_.moving(now) || (pivot_ == Settings && !mix_.done(now));
}

bool UsbDacPage::animating(int64_t now) const
{
    if (shell_busy(now) || press_busy(now))
        return true;
    if (pivot_ == Eq)
        return eq_.animating(now, drawn_at_) || eq_.list().offset() != drawn_off_;
    return false;
}

bool UsbDacPage::rest_busy(int64_t now) const
{
    if (pivot_ == Eq)
        return shell_moving(now) || press_busy(now) || press_busy(drawn_at_) || glow_.live(now) ||
               back_glow_.live(now) || lit_.on(lit_.row, now) ||
               eq_.list().offset() != drawn_off_ || eq_.rest_busy(now, drawn_at_);
    if (pivot_ == Host)
        return in_motion(now) || glow_.moving(drawn_at_) || back_glow_.moving(drawn_at_) || glow_.live(now) ||
               back_glow_.live(now) || lit_.on(lit_.row, now);
    bool press = press_stale(now) || focus_fading(now) || focus_fading(drawn_at_) || glow_.live(now) ||
                 back_glow_.live(now) || lit_.on(lit_.row, now);
    return shell_moving(now) || (press && !press_served(now));
}

bool UsbDacPage::press_served(int64_t now) const
{
    int n = (int)rows_.size();
    for (int r : {focus_, focus_fading(now) ? prev_focus_ : -1, rest_row_, glow_.key(), back_glow_.key(),
                  lit_.on(lit_.row, now) ? lit_.row : -1})
        if (r >= n)
            return false;
    return true;
}

fx UsbDacPage::focus_mix(int row, int64_t now) const
{
    if (rest_)
        return row == step_row_ ? (step_up_ ? kOne : 0) : row == rest_row_ ? kOne : 0;
    fx m = mix_.at(now);
    return row == focus_ ? m : row == prev_focus_ ? kOne - m : 0;
}

int UsbDacPage::row_px(int i) const
{
    lay();
    return px(tok::page_contentTop + tops_[(size_t)std::clamp(i, 0, (int)tops_.size() - 1)]);
}

Rect UsbDacPage::row_rect(int i, int pad) const
{
    if (i < 0 || i >= (int)rows_.size())
        return {};
    return Rect{0, row_px(i) - pad, kPortraitW, row_px(i + 1) + pad}.intersect(kScreen);
}

uint64_t UsbDacPage::row_stamp(int i) const
{
    const SRow& r = rows_[(size_t)i];
    uint64_t h = stamp_mix({hash64(r.title), hash64(r.value), (uint64_t)r.act});
    for (const std::string& w : r.words)
        h = stamp_mix({h, hash64(w)});
    return h;
}

void UsbDacPage::row_parts(int i, int top, SettingsParts& p, const LineBox& box) const
{
    const SRow& r = rows_[(size_t)i];
    int h = row_px(i + 1) - row_px(i);
    p = settings_row_parts(fonts_, role::pageRowTitle, r.title, r.value, top, top + h, r.words, false, false,
                           box, heights_[(size_t)i], (size_t)(tok::textLines >> kFxBits), &row_lines_[(size_t)i]);
}

void UsbDacPage::touch_rows(HeldRows& out, int64_t now) const
{
    int pad = std::max(glow_.reach(), back_glow_.reach());
    for (int r : {focus_, focus_fading(now) ? prev_focus_ : -1, glow_.key(), back_glow_.key(),
                  lit_.on(lit_.row, now) ? lit_.row : -1})
        held_add(out, row_rect(r, pad));
}

void UsbDacPage::mark(int64_t now)
{
    lit_drawn_ = lit_.on(lit_.row, now);
    rows_drawn_.clear();
    touch_rows(rows_drawn_, now);
}

void UsbDacPage::rows_rest(int64_t now)
{
    press_dirty_ = false;
    if (glow_.key() >= 0 && !lit_.on(glow_.key(), now) && !glow_.live(now))
        glow_.clear();
    if (back_glow_.key() >= 0 && !back_glow_.live(now))
        back_glow_.clear();
    glow_.mark_end(now);
    back_glow_.mark_end(now);
    mark(now);
}

void UsbDacPage::press_rows(int64_t now, HeldRows& out) const
{
    HeldRows drawn;
    touch_rows(drawn, now);
    held_owe(rows_drawn_, drawn, content_rect(), out);
}

void UsbDacPage::timed_rows(HeldRows& out, int64_t now) const
{
    int pad = std::max(glow_.reach(), back_glow_.reach());
    if (focus_fading(now))
        for (int r : {focus_, prev_focus_})
            held_add(out, row_rect(r, pad));
    for (const PressGlow* g : {&glow_, &back_glow_})
        if (g->live(now))
            held_add(out, row_rect(g->key(), g->reach()));
    if (lit_.on(lit_.row, now))
        held_add(out, row_rect(lit_.row, 0));
}

bool UsbDacPage::idle(int64_t now) const
{
    return !touch_down_ && !motion_.active(now) && !chrome_.moving(now) &&
           (pivot_ != Eq || (eq_.settled() && !eq_.animating(now, drawn_at_)));
}

bool UsbDacPage::in_motion(int64_t now) const
{
    return motion_.active(now) || chrome_.moving(now) || glow_.moving(now) || back_glow_.moving(now) ||
           (pivot_ == Settings && !mix_.done(now)) ||
           (pivot_ == Eq && (eq_.in_motion(now, drawn_at_) || eq_.list().offset() != drawn_off_));
}

bool UsbDacPage::still(int64_t now) const
{
    return !touch_down_ && !motion_.active(now) && !chrome_.moving(now) &&
           (pivot_ != Eq || (eq_.still(now) && !eq_.animating(now, drawn_at_)));
}

bool UsbDacPage::held(int64_t now, HeldRows* out) const
{
    if (!out || pivot_ != Eq)
        return still(now);
    return !touch_down_ && !motion_.active(now) && !chrome_.moving(now) && eq_.held(now, drawn_at_, *out);
}

int64_t UsbDacPage::wake_at(int64_t now) const
{
    if (s_.up || s_.failed || rise_ < 0 || now >= rise_ + kUsbDacSwitchMs)
        return -1;
    return rise_ + kUsbDacSwitchMs;
}

Rect UsbDacPage::update(Canvas& c, int64_t now)
{
    if (unavailable(now) != shown_unavailable_)
        build(now);
    if (dirty_ || press_dirty_ || motion_.active(now) || chrome_.moving(now) || (pivot_ == Eq && eq_.dirty())) {
        render(c, now, 0, false);
        return kScreen;
    }
    bool grew = pivot_ == Eq && eq_.list().settle_view();
    bool content = grew || animating(now) || animating(drawn_at_);
    Thumb t = thumb(now);
    if (!content && t == thumb_)
        return {};
    retry_ = false;
    Rect area = content ? content_rect() : thumb_column(t, thumb_).intersect(content_rect());
    Rect keep = c.clip();
    c.set_clip(area);
    page_ground(c, area, ui_scheme());
    draw_content(c, now, false);
    draw_thumb(c, t);
    if (content && pivot_ == Eq)
        eq_.mark(now);
    else if (content && pivot_ == Settings)
        mark(now);
    c.set_clip(keep);
    thumb_ = t;
    drawn_at_ = now;
    drawn_off_ = list_offset();
    dirty_ = retry_;
    return area;
}

UsbDacPage::Act UsbDacPage::eq_event(const Event& e, int64_t now)
{
    EqPane::Act a = eq_.event(e, now);
    if (a != EqPane::Act::Tap)
        return a == EqPane::Act::Changed     ? Act::EqChanged
               : a == EqPane::Act::Delete    ? Act::EqDelete
               : a == EqPane::Act::Rename    ? Act::EqRename
               : a == EqPane::Act::Band      ? Act::EqBand
               : a == EqPane::Act::BandAdded ? Act::EqBandAdded
               : a == EqPane::Act::Import    ? Act::EqImport
               : a == EqPane::Act::Pick      ? Act::EqPick
               : a == EqPane::Act::Export    ? Act::EqExport
               : a == EqPane::Act::Update    ? Act::EqUpdate
               : a == EqPane::Act::Reset     ? Act::EqReset
                                             : Act::None;
    fx x = eq_.touch_x(), y = eq_.touch_y();
    if (chrome_.header_hit(x, y))
        return Act::Back;
    int pv = chrome_.pivot_hit(x, y);
    if (pv == pivot_)
        eq_.to_top(now);
    else if (pv >= 0)
        switch_pivot(pv, now, 1);
    return Act::None;
}

UsbDacPage::Act UsbDacPage::event(const Event& e, int64_t now)
{
    if (motion_.lands(e, now))
        land();
    if (motion_.active(now)) {
        touch_down_ = false;
        eq_.drop_touch();
        return Act::None;
    }
    if (pivot_ == Eq)
        return eq_event(e, now);
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        if (pivot_ == Settings)
            move_row(focus_ + (e.kind == Ev::KnobCw ? 1 : -1), now);
        return Act::None;
    case Ev::KnobSelect:
        return pivot_ == Settings ? focus_act() : Act::None;
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        lit_.up();
        press_dirty_ = glow_.off() || press_dirty_;
        was_focus_ = -1;
        if (pivot_ == Settings) {
            int r = row_hit(e.x, e.y);
            if (r >= 0) {
                int was = focus_, prev = prev_focus_;
                move_row(r, now);
                if (focus_ != was) {
                    was_focus_ = was;
                    was_prev_ = prev;
                }
                lit_.down(r, mix_.end());
                glow_.down(r, now);
            }
        }
        return Act::None;
    case Ev::TouchMove:
        if (touch_down_ && !touch_tap(touch_x_, touch_y_, e.x, e.y)) {
            lit_.up();
            press_dirty_ = glow_.off() || press_dirty_;
        }
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        lit_.up();
        if (!touch_tap(touch_x_, touch_y_, e.x, e.y)) {
            press_dirty_ = glow_.off() || press_dirty_;
            return Act::None;
        }
        glow_.idle_up(now);
        fx x = touch_x_, y = touch_y_;
        if (chrome_.header_hit(x, y))
            return Act::Back;
        int pv = chrome_.pivot_hit(x, y);
        if (pv == pivot_ && pivot_ == Settings)
            move_row(0, now);
        else if (pv >= 0)
            switch_pivot(pv, now, 1);
        if (pv >= 0)
            return Act::None;
        int r = pivot_ == Settings ? row_hit(x, y) : -1;
        Act a = r >= 0 ? rows_[(size_t)r].act : Act::None;
        if (a != Act::None)
            dirty_ = glow_.off() || dirty_;
        return a;
    }
    default:
        return Act::None;
    }
}

}
