#include "usbdacpage.h"

#include <algorithm>

#include "../board/board.h"
#include "accent.h"
#include "roles.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms_of(fx t) { return t >> kFxBits; }

constexpr fx kNameBase = tok::page_contentTop + tok::btNameDrop;
fx state_base() { return tok::page_contentTop + sz().btStateDrop; }
fx name_cap_top() { return kNameBase - fx_mul(tok::capHeight, tok::type_npArtist_size); }

}

void UsbDacPage::start()
{
    std::vector<const char*> pv = {"host", "eq"};
    if (board::kUacFeedback)
        pv.push_back("settings");
    chrome_.measure(fonts_, "usb dac", pv);
    eq_.set_stages(true);
    eq_.start();
    bar_y_.set(0);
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
    bar_y_.set(0);
    mix_.set(kOne);
    state_swap_ = Swap{};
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
        dirty_ = true;
    }
}

bool UsbDacPage::unavailable(int64_t now) const
{
    return s_.failed || (!s_.up && rise_ >= 0 && now - rise_ >= kUsbDacSwitchMs);
}

void UsbDacPage::swap(const std::string& v, int64_t now)
{
    Swap& s = state_swap_;
    if (s.at < 0 && s.shown.empty() && s.next.empty()) {
        s.next = s.shown = v;
    } else if (s.at >= 0) {
        s.next = v;
    } else if (s.next != v) {
        s.shown = s.next;
        s.next = v;
        s.at = now;
    }
}

fx UsbDacPage::swap_alpha(int64_t now) const
{
    const Swap& s = state_swap_;
    if (s.at < 0)
        return kOne;
    int d = ms_of(tok::motion_valueChange);
    int64_t e = now - s.at;
    if (e < d)
        return fx_lerp(kOne, tok::motion_valueDip, (fx)(e * kOne / d));
    if (e < 2 * d)
        return fx_lerp(tok::motion_valueDip, kOne, (fx)((e - d) * kOne / d));
    return kOne;
}

void UsbDacPage::settle_swap(int64_t now)
{
    Swap& s = state_swap_;
    if (s.at < 0)
        return;
    if (now - s.at >= ms_of(tok::motion_valueChange))
        s.shown = s.next;
    if (now - s.at >= 2 * ms_of(tok::motion_valueChange))
        s.at = -1;
}

void UsbDacPage::build(int64_t now)
{
    std::string name = "usb audio", state;
    shown_unavailable_ = unavailable(now);
    if (shown_unavailable_) {
        state = "unavailable";
    } else if (s_.live) {
        name = std::to_string(s_.rate) + (s_.dop ? " dop (muted)" : " pcm");
        state = "audio active";
    } else {
        state = s_.configured ? "connected" : "disconnected";
    }
    if (name != name_ || state != state_)
        dirty_ = true;
    name_ = name;
    state_ = state;
    swap(state_, now);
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
    bar_y_.set(fx_mul(sz().settingsPitch, fx_int(focus_)));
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
                bar_y_.set(fx_mul(sz().settingsPitch, fx_int(focus_)));
                dirty_ = true;
            }
            return true;
        }
    return false;
}

void UsbDacPage::move_row(int to, int64_t now)
{
    if (to < 0 || to >= (int)rows_.size() || to == focus_)
        return;
    prev_focus_ = focus_;
    focus_ = to;
    mix_.run(now, 0, kOne, ms_of(tok::motion_focusAlpha), Curve::Linear);
    bar_y_.retarget(now, fx_mul(sz().settingsPitch, fx_int(focus_)), ms_of(tok::motion_focusCursor), Curve::Sine);
    dirty_ = true;
}

int UsbDacPage::row_hit(fx x, fx y) const
{
    if (x < tok::hubEdge - tok::focus_barOffset || x >= canvas_w() - tok::hubEdge || y < tok::page_contentTop)
        return -1;
    int r = (int)((y - tok::page_contentTop) / sz().settingsPitch);
    return r < (int)rows_.size() ? r : -1;
}

void UsbDacPage::land()
{
    motion_.end();
    chrome_.land();
    eq_.land();
    dirty_ = true;
}

void UsbDacPage::cancel_touch()
{
    touch_down_ = false;
    lit_.up();
    dirty_ = glow_.off() || dirty_;
    eq_.cancel_touch();
}

bool UsbDacPage::step(int64_t now) { return pivot_ == Eq && eq_.list().step(now); }

bool UsbDacPage::header_pressed() const
{
    if (pivot_ == Eq)
        return eq_.touch_held() && chrome_.header_hit(eq_.touch_x(), eq_.touch_y());
    return touch_down_ && chrome_.header_hit(touch_x_, touch_y_);
}

void UsbDacPage::switch_pivot(int p, int64_t now)
{
    p = std::clamp(p, 0, chrome_.pivots() - 1);
    if (p == pivot_)
        return;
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
    Canvas sc(scratch_);
    Rect area = content_rect();
    sc.set_clip(area);
    page_ground(sc, area);
    fonts_.begin_frame(-1);
    draw_content(sc, now, false);
    fonts_.begin_frame(kGlyphCap);
    from_thumb_ = thumb(now);
    int dir = p > pivot_ ? 1 : -1;
    pivot_ = p;
    fade_.show(now);
    chrome_.switch_to(p, now, dir);
    motion_.begin(now, dir);
    dirty_ = true;
}

void UsbDacPage::draw_host(Canvas& c, int64_t now, bool hide_focus)
{
    Rect keep = c.clip();
    Rect clip{px(tok::hubEdge), px(tok::page_contentTop), px(canvas_w() - tok::hubEdge), px(content_bottom())};
    c.set_clip(clip.intersect(keep));
    bool ok = c.clip().empty() || fonts_.draw(c, role::npArtist.style(), name_.c_str(), to64(tok::hubEdge), px(kNameBase),
                                              kWhite, alpha256(role::npArtist.alpha));
    c.set_clip(keep);
    const std::string& st = state_swap_.at >= 0 ? state_swap_.shown : state_swap_.next;
    ok = fonts_.draw(c, sz().listCount.style(), st.c_str(), to64(tok::hubEdge), px(state_base()), kWhite,
                     alpha256(fx_mul(sz().listCount.alpha, swap_alpha(now)))) &&
         ok;
    if (!hide_focus) {
        int x = px(tok::hubEdge - tok::focus_barOffset), y = px(name_cap_top());
        c.fill({x, y, x + px(tok::focus_barWidth), y + px(state_base() - name_cap_top())}, kWhite);
    }
    if (!ok)
        retry_ = true;
}

void UsbDacPage::draw_settings(Canvas& c, int64_t now, bool hide_focus)
{
    if (rows_.empty())
        return;
    if (!hide_focus)
        draw_focus_bar(c, px(tok::page_contentTop + bar_y_.at(now)), sz().settingsPitch);
    fx m = mix_.at(now);
    for (int i = 0; i < (int)rows_.size(); i++) {
        fx f = i == focus_ ? m : i == prev_focus_ ? kOne - m : 0;
        int top = px(tok::page_contentTop + fx_mul(sz().settingsPitch, fx_int(i)));
        const SRow& r = rows_[(size_t)i];
        if (glow_.key() == i && !lit_.on(i, now))
            glow_.clear();
        if (!draw_settings_row(c, fonts_, role::pageRowTitle, r.title, r.value, top, f, r.words, lit_.on(i, now),
                               glow_.key() == i ? &glow_ : nullptr, now))
            retry_ = true;
    }
}

void UsbDacPage::draw_content(Canvas& c, int64_t now, bool hide_focus)
{
    settle_swap(now);
    if (pivot_ == Host)
        draw_host(c, now, hide_focus);
    else if (pivot_ == Eq && !eq_.draw_content(c, now, hide_focus))
        retry_ = true;
    else if (pivot_ == Settings)
        draw_settings(c, now, hide_focus);
}

void UsbDacPage::draw_motion(Canvas& c, int64_t now)
{
    Rect area = content_rect();
    if (motion_.needs_in(now)) {
        Canvas sc(scratch_);
        sc.set_clip(area);
        page_ground(sc, area);
        bool keep = retry_;
        retry_ = false;
        uint32_t owed = fonts_.owed_epoch();
        fonts_.begin_frame(-1);
        draw_content(sc, now, false);
        fonts_.begin_frame(kGlyphCap);
        if (!retry_ && fonts_.owed_epoch() == owed)
            motion_.set_in_ready();
        retry_ = keep || retry_;
    }
    Rect keep = c.clip();
    c.set_clip(area.intersect(keep));
    page_ground(c, area);
    motion_.compose(scratch_, c, area, tok::page_contentTop, canvas_h() - tok::page_contentTop, 0, 0, 0, now);
    c.set_clip(keep);
}

Thumb UsbDacPage::thumb(int64_t now)
{
    const ListView& l = eq_.list();
    Thumb t = pivot_ == Eq ? thumb_of(l) : Thumb{};
    fade_.track(t.on(), pivot_ == Eq && l.moving(), now);
    return motion_.thumb(from_thumb_, t.faded(fade_.at(now)), now);
}

void UsbDacPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus)
{
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen);
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    c.set_clip(kScreen);
    bool moving = motion_.active(now) || chrome_.moving(now);
    c.set_clip(content_rect());
    if (motion_.active(now))
        draw_motion(c, now);
    else
        draw_content(c, now, hide_focus);
    thumb_ = thumb(now);
    draw_thumb(c, thumb_);
    c.set_clip(kScreen);
    drawn_off_ = list_offset();
    drawn_at_ = now;
    eq_.drawn();
    dirty_ = retry_ || moving;
}

bool UsbDacPage::animating(int64_t now) const
{
    if (dirty_ || retry_ || motion_.active(now) || chrome_.moving(now) || state_swap_.at >= 0 || glow_.moving(now))
        return true;
    if (unavailable(now) != shown_unavailable_)
        return true;
    if (pivot_ == Settings && (!bar_y_.done(now) || !mix_.done(now)))
        return true;
    if (pivot_ == Eq)
        return eq_.animating(now, drawn_at_) || eq_.list().offset() != drawn_off_;
    return false;
}

bool UsbDacPage::idle(int64_t now) const
{
    return !touch_down_ && !motion_.active(now) && !chrome_.moving(now) &&
           (pivot_ != Eq || (eq_.settled() && !eq_.animating(now, drawn_at_)));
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
    if (dirty_ || motion_.active(now) || chrome_.moving(now) || (pivot_ == Eq && eq_.dirty())) {
        render(c, now, 0, false);
        return kScreen;
    }
    bool content = animating(now) || animating(drawn_at_);
    Thumb t = thumb(now);
    if (!content && t == thumb_)
        return {};
    retry_ = false;
    Rect area = content ? content_rect() : thumb_column(t, thumb_).intersect(content_rect());
    Rect keep = c.clip();
    c.set_clip(area);
    page_ground(c, area);
    draw_content(c, now, false);
    draw_thumb(c, t);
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
                                             : Act::None;
    fx x = eq_.touch_x(), y = eq_.touch_y();
    if (chrome_.header_hit(x, y))
        return Act::Back;
    int pv = chrome_.pivot_hit(x, y);
    if (pv == pivot_)
        eq_.to_top(now);
    else if (pv >= 0)
        switch_pivot(pv, now);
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
        dirty_ = glow_.off() || dirty_;
        if (pivot_ == Settings) {
            int r = row_hit(e.x, e.y);
            if (r >= 0) {
                move_row(r, now);
                lit_.down(r, mix_.end());
                glow_.down(r, now);
            }
        }
        return Act::None;
    case Ev::TouchMove:
        if (touch_down_ && !touch_tap(touch_x_, touch_y_, e.x, e.y)) {
            lit_.up();
            dirty_ = glow_.off() || dirty_;
        }
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        lit_.up();
        if (!touch_tap(touch_x_, touch_y_, e.x, e.y))
            return Act::None;
        fx x = touch_x_, y = touch_y_;
        if (chrome_.header_hit(x, y))
            return Act::Back;
        int pv = chrome_.pivot_hit(x, y);
        if (pv == pivot_ && pivot_ == Settings)
            move_row(0, now);
        else if (pv >= 0)
            switch_pivot(pv, now);
        if (pv >= 0)
            return Act::None;
        int r = pivot_ == Settings ? row_hit(x, y) : -1;
        return r >= 0 ? rows_[(size_t)r].act : Act::None;
    }
    default:
        return Act::None;
    }
}

}
