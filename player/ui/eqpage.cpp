#include "eqpage.h"

#include <algorithm>

#include "accent.h"
#include "roles.h"

namespace fd {

namespace {

constexpr int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms_of(fx t) { return t >> kFxBits; }
int px64(pos64 u) { return (int)((((u * tok::u) >> kFxBits) + kHalf) >> kFxBits); }

const char* kFieldTitles[4] = {"type", "frequency", "gain", "q"};

uint64_t row_key(const EqPage::ERow& r) { return (uint64_t)r.kind * 1000 + (uint64_t)(r.band + 1) * 10 + (uint64_t)r.field + 1; }

std::string field_text(const EqBandI& b, EqField f)
{
    switch (f) {
    case EqField::Type:
        return eq_type_text(b.type, false);
    case EqField::Freq:
        return eq_freq_text(b.milli_hz);
    case EqField::Gain:
        return eq_gain_text(b.gain10, true);
    case EqField::Q:
        return eq_q_text(b.q100);
    }
    return "";
}

}

uint64_t EqPage::Rows::key(int row, int) const { return row_key(v[(size_t)row]); }

bool EqPage::Rows::find(uint64_t k, int& row, int& col) const
{
    for (int r = 0; r < count(); r++)
        if (key(r, 0) == k) {
            row = r;
            col = 0;
            return true;
        }
    return false;
}

void EqPage::start()
{
    chrome_.measure(fonts_, "eq", {"headphones", "bluetooth"});
    for (int p = 0; p < kEqOutputs; p++)
        panes_[p].attach(&rows_[p], tok::settingsPitch, tok::contentTop, tok::canvasH);
}

Rect EqPage::content_rect() const { return {0, px(tok::contentTop), kPortraitW, kPortraitH}; }

void EqPage::open(EqStore* store, int pivot, int64_t now)
{
    store_ = store;
    swaps_.clear();
    enter_at_ = -1;
    editing_ = false;
    for (int p = 0; p < kEqOutputs; p++) {
        open_[p] = -1;
        rows_[p].v.clear();
        build(p, now);
        panes_[p].set_focus(0, 0, now, false);
        panes_[p].scroll().set(0);
    }
    pivot_ = std::clamp(pivot, 0, kEqOutputs - 1);
    motion_.end();
    chrome_.set_active(pivot_);
    rev_ = store_ ? store_->rev() : 0;
    cancel_touch();
    dirty_ = true;
}

void EqPage::sync(int64_t now)
{
    if (!store_ || store_->rev() == rev_)
        return;
    rev_ = store_->rev();
    for (int p = 0; p < kEqOutputs; p++)
        build(p, now);
}

void EqPage::build(int p, int64_t now)
{
    std::vector<ERow> out;
    bool graphic = store_ && store_->graphic(p);
    out.push_back({ERow::Mode, -1, EqField::Type, "mode", graphic ? "graphic" : "parametric"});
    if (!graphic)
        out.push_back({ERow::Profile, -1, EqField::Type, "profile", store_ ? store_->profile_text(p) : "off"});
    if (graphic) {
        open_[p] = -1;
        out.push_back({ERow::Preset, -1, EqField::Type, "preset", store_->preset(p)});
        if (store_->preset(p) != "off") {
            const EqProfileI& g = store_->graphic_profile(p);
            out.push_back({ERow::Auto, -1, EqField::Type, "preamp", eq_gain_text(g.preamp10, false)});
            for (int i = 0; i < fa::kEqBands; i++)
                out.push_back({ERow::Gain, i, EqField::Gain, eq_freq_text(g.bands[i].milli_hz),
                               eq_gain_text(store_->gain(p, i), true)});
        }
    } else if (store_ && store_->listed(p)) {
        const EqProfileI& pr = store_->shown(p);
        out.push_back({ERow::Preamp, -1, EqField::Type, "preamp", eq_gain_text(pr.preamp10, false)});
        for (int i = 0; i < fa::kEqBands; i++) {
            out.push_back({ERow::Band, i, EqField::Type, "band " + std::to_string(i + 1), eq_band_text(pr.bands[i])});
            if (i != open_[p])
                continue;
            for (int f = 0; f < 4; f++)
                out.push_back({ERow::Sub, i, (EqField)f, kFieldTitles[f], field_text(pr.bands[i], (EqField)f)});
        }
    } else {
        open_[p] = -1;
    }
    for (const ERow& r : out) {
        uint64_t k = row_key(r) + (uint64_t)p * 100000;
        auto it = std::find_if(swaps_.begin(), swaps_.end(), [&](const auto& s) { return s.first == k; });
        if (it == swaps_.end()) {
            swaps_.push_back({k, {r.value, "", -1}});
        } else if (it->second.at >= 0) {
            it->second.next = r.value;
        } else if (it->second.shown != r.value) {
            it->second.next = r.value;
            it->second.at = now;
        }
    }
    rows_[p].v = std::move(out);
    panes_[p].reset_model(&rows_[p], now);
    if (p == pivot_ && editing_ && pane().focus_key() != edit_key_)
        editing_ = false;
    dirty_ = true;
}

void EqPage::begin_edit()
{
    const ERow& r = rows()[(size_t)pane().focus_row()];
    if (!store_ || r.kind == ERow::Band || r.kind == ERow::Auto)
        return;
    edit_key_ = row_key(r);
    edit_ = store_->snapshot(pivot_);
    editing_ = true;
    dirty_ = true;
}

void EqPage::confirm()
{
    editing_ = false;
    dirty_ = true;
}

bool EqPage::cancel(int64_t now)
{
    if (!editing_)
        return false;
    revert(now);
    return true;
}

void EqPage::revert(int64_t now)
{
    if (!editing_)
        return;
    editing_ = false;
    store_->restore(pivot_, edit_, now);
    rev_ = store_->rev();
    for (int p = 0; p < kEqOutputs; p++)
        build(p, now);
}

bool EqPage::step_value(int delta, bool coarse, int64_t now)
{
    if (!editing_ || !store_)
        return false;
    const ERow r = rows()[(size_t)pane().focus_row()];
    bool ok = false;
    if (r.kind == ERow::Mode)
        ok = !coarse && store_->cycle_mode(pivot_, now);
    else if (r.kind == ERow::Preset)
        ok = !coarse && store_->cycle_preset(pivot_, delta, now);
    else if (r.kind == ERow::Gain)
        ok = store_->step_gain(pivot_, r.band, delta, coarse, now);
    else if (r.kind == ERow::Profile)
        ok = !coarse && store_->cycle_profile(pivot_, delta, now);
    else if (r.kind == ERow::Preamp)
        ok = store_->step_preamp(pivot_, delta, coarse, now);
    else if (r.kind == ERow::Sub)
        ok = store_->step_band(pivot_, r.band, r.field, delta, coarse, now);
    if (!ok)
        return false;
    rev_ = store_->rev();
    bool listed = r.kind == ERow::Preset ? store_->preset(pivot_) != "off" : store_->listed(pivot_);
    int at = pane().focus_row();
    int before = pane().model()->count();
    build(pivot_, now);
    int after = pane().model()->count();
    bool opened = (r.kind == ERow::Profile || r.kind == ERow::Preset) && listed && before == at + 1;
    if ((r.kind == ERow::Mode || opened) && after > at + 1) {
        enter_at_ = now;
        enter_from_ = at + 1;
        enter_to_ = after - 1;
    }
    return true;
}

bool EqPage::coarse(int delta, int64_t now)
{
    if (!editing_)
        return false;
    step_value(delta, true, now);
    return true;
}

void EqPage::activate(int64_t now)
{
    const ERow& r = rows()[(size_t)pane().focus_row()];
    if (r.kind != ERow::Band) {
        begin_edit();
        return;
    }
    int b = r.band;
    if (open_[pivot_] == b) {
        open_[pivot_] = -1;
        build(pivot_, now);
        return;
    }
    open_[pivot_] = b;
    build(pivot_, now);
    int at = pane().focus_row();
    enter_at_ = now;
    enter_from_ = at + 1;
    enter_to_ = at + 4;
    pane().ensure_visible(now);
}

void EqPage::land()
{
    motion_.end();
    chrome_.land();
    dirty_ = true;
}

void EqPage::switch_pivot(int p, int64_t now)
{
    p = std::clamp(p, 0, kEqOutputs - 1);
    if (p == pivot_)
        return;
    editing_ = false;
    open_[pivot_] = -1;
    build(pivot_, now);
    open_[p] = -1;
    build(p, now);
    panes_[p].set_focus(0, 0, now, false);
    panes_[p].scroll().set(0);
    if (!scratch_.px) {
        pivot_ = p;
        chrome_.set_active(p);
        dirty_ = true;
        return;
    }
    land();
    Canvas sc(scratch_);
    Rect area = content_rect();
    sc.set_clip(area);
    sc.vgradient(area, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    fonts_.begin_frame(-1);
    draw_content(sc, now, false);
    fonts_.begin_frame(kGlyphCap);
    from_pivot_ = pivot_;
    int dir = p > pivot_ ? 1 : -1;
    pivot_ = p;
    chrome_.switch_to(p, now);
    motion_.begin(now, dir);
    dirty_ = true;
}

void EqPage::cancel_touch()
{
    touch_list_ = touch_down_ = false;
    for (ListView& l : panes_)
        l.cancel();
}

fx EqPage::enter_of(int p, int row, int64_t now) const
{
    if (p != pivot_ || enter_at_ < 0 || row < enter_from_ || row > enter_to_)
        return kOne;
    int64_t e = now - enter_at_ -
                (int64_t)std::min(row - enter_from_, ms_of(tok::motion_listChangeCap)) * ms_of(tok::motion_listChangeStagger);
    int d = ms_of(tok::motion_listChange);
    if (e <= 0)
        return 0;
    if (e >= d)
        return kOne;
    return curve(Curve::Decel, (fx)(e * kOne / d));
}

fx EqPage::swap_alpha(uint64_t key, int64_t now) const
{
    auto it = std::find_if(swaps_.begin(), swaps_.end(), [&](const auto& s) { return s.first == key; });
    if (it == swaps_.end() || it->second.at < 0)
        return kOne;
    int d = ms_of(tok::motion_valueChange);
    int64_t e = now - it->second.at;
    if (e < d)
        return fx_lerp(kOne, tok::motion_valueDip, (fx)(e * kOne / d));
    if (e < 2 * d)
        return fx_lerp(tok::motion_valueDip, kOne, (fx)((e - d) * kOne / d));
    return kOne;
}

bool EqPage::draw_row(Canvas& c, int p, int i, int top, int64_t now, bool focused)
{
    const ERow& r = rows_[p].v[(size_t)i];
    const ListView& l = panes_[p];
    fx enter = enter_of(p, i, now);
    int shift = enter < kOne ? to64(fx_mul(kOne - enter, tok::motion_listChangeShift)) : 0;
    int h = px(tok::settingsPitch);
    bool sub = r.kind == ERow::Sub;
    TextStyle ts = sub ? role::settingsSub.style() : role::settingsItem.style();
    if (sub)
        ts.tcase = Case::Upper;
    fx mix = l.row_alpha(i, now, kOne, 0);
    fx ta = sub ? fx_lerp(tok::type_settingsSub_alphaDim, tok::type_settingsSub_alpha, mix)
                : fx_lerp(tok::type_settingsItem_alphaDim, tok::type_settingsItem_alpha, mix);
    int asc = fonts_.ascent(ts.px);
    int base = top + (h - asc - fonts_.descent(ts.px)) / 2 + asc;
    int x64 = to64(tok::hubEdge) + shift;
    bool ok = fonts_.draw(c, ts, r.title.c_str(), x64, base, kWhite, alpha256(fx_mul(ta, enter)));
    uint64_t k = row_key(r) + (uint64_t)p * 100000;
    auto it = std::find_if(swaps_.begin(), swaps_.end(), [&](const auto& s) { return s.first == k; });
    const std::string& v = it != swaps_.end() && it->second.at >= 0 ? it->second.shown : r.value;
    if (v.empty())
        return ok;
    TextStyle vs = role::settingsValue.style();
    int slot_x = ((x64 + fonts_.width64(ts, r.title.c_str())) >> 6) + px(tok::eqValueGap);
    int right64 = to64(tok::canvasW - tok::hubEdge) + shift;
    bool edit = editing_ && focused && p == pivot_;
    fx va = fx_lerp(tok::settingsValueDim, tok::settingsValueFocused, mix);
    fx a = fx_mul(fx_mul(edit ? kOne : va, swap_alpha(k, now)), enter);
    Rect keep = c.clip();
    c.set_clip(Rect{slot_x, top, kPortraitW, top + h}.intersect(keep));
    if (!c.clip().empty())
        ok = fonts_.draw(c, vs, v.c_str(), right64 - fonts_.width64(vs, v.c_str()), base, edit ? accent() : kWhite,
                         alpha256(a)) &&
             ok;
    c.set_clip(keep);
    return ok;
}

void EqPage::draw_content(Canvas& c, int64_t now, bool hide_focus)
{
    for (auto& s : swaps_)
        if (s.second.at >= 0 && now - s.second.at >= ms_of(tok::motion_valueChange)) {
            s.second.shown = s.second.next;
            if (now - s.second.at >= 2 * ms_of(tok::motion_valueChange))
                s.second.at = -1;
        }
    if (enter_at_ >= 0 && enter_of(pivot_, enter_to_, now) >= kOne)
        enter_at_ = -1;
    ListView& l = pane();
    int n = l.model()->count();
    if (n == 0)
        return;
    if (!hide_focus)
        draw_focus_bar(c, px64((pos64)l.top() + l.bar_top(now) - l.offset()), l.pitch());
    for (int r = l.first_visible(); r <= l.last_visible(); r++) {
        int top = px64((pos64)l.top() + (pos64)r * l.pitch() - l.offset());
        if (!draw_row(c, pivot_, r, top, now, r == l.focus_row()))
            retry_ = true;
    }
}

void EqPage::draw_motion(Canvas& c, int64_t now)
{
    Rect area = content_rect();
    if (motion_.needs_in(now)) {
        Canvas sc(scratch_);
        sc.set_clip(area);
        sc.vgradient(area, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
        bool keep = retry_;
        retry_ = false;
        fonts_.begin_frame(-1);
        draw_content(sc, now, false);
        fonts_.begin_frame(kGlyphCap);
        if (!retry_)
            motion_.set_in_ready();
        retry_ = keep || retry_;
    }
    Rect keep = c.clip();
    c.set_clip(area.intersect(keep));
    c.vgradient(area, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    const ListView& p = panes_[motion_.entering(now) ? pivot_ : from_pivot_];
    if (p.model() && p.model()->count())
        motion_.compose(scratch_, c, area, p.top(), p.pitch(), p.offset(), p.first_visible(), p.last_visible(), now);
    c.set_clip(keep);
}

void EqPage::render(Canvas& c, int64_t now, fx fly, bool hide_focus)
{
    retry_ = false;
    Rect band = fly ? Rect{0, 0, kPortraitW, px(tok::pivotBottom)} : kScreen;
    c.set_clip(band);
    c.vgradient(band, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    if (!chrome_.draw(c, fonts_, fly, now))
        retry_ = true;
    c.set_clip(kScreen);
    bool moving = !fly && (motion_.active(now) || chrome_.moving(now));
    if (!fly) {
        c.set_clip(content_rect());
        if (motion_.active(now))
            draw_motion(c, now);
        else
            draw_content(c, now, hide_focus);
        c.set_clip(kScreen);
        drawn_off_ = pane().offset();
    }
    drawn_at_ = now;
    dirty_ = retry_ || moving;
}

bool EqPage::animating(int64_t now) const
{
    const ListView& l = pane();
    if (dirty_ || retry_ || l.animating(now) || l.animating(drawn_at_) || l.dragging() || enter_at_ >= 0)
        return true;
    for (const auto& s : swaps_)
        if (s.second.at >= 0)
            return true;
    return false;
}

bool EqPage::idle(int64_t now) const
{
    const ListView& l = pane();
    return !l.moving() && !l.pressed() && !touch_down_ && !motion_.active(now) && !chrome_.moving(now) && !animating(now);
}

Rect EqPage::update(Canvas& c, int64_t now)
{
    if (dirty_) {
        render(c, now, 0, false);
        return kScreen;
    }
    ListView& l = pane();
    if (!animating(now) && !animating(drawn_at_) && l.offset() == drawn_off_)
        return {};
    retry_ = false;
    Rect area = content_rect();
    Rect keep = c.clip();
    c.set_clip(area);
    c.vgradient(area, tok::color_bg, accent(), alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    draw_content(c, now, false);
    c.set_clip(keep);
    drawn_at_ = now;
    drawn_off_ = l.offset();
    return area;
}

EqPage::Act EqPage::event(const Event& e, int64_t now)
{
    if (motion_.active(now)) {
        touch_list_ = touch_down_ = false;
        return Act::None;
    }
    ListView& l = pane();
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw: {
        int d = e.kind == Ev::KnobCw ? 1 : -1;
        if (editing_)
            return step_value(-d, false, now) ? Act::Changed : Act::None;
        l.move(d, now);
        return Act::None;
    }
    case Ev::KnobSelect:
        if (editing_)
            confirm();
        else
            activate(now);
        return Act::None;
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = e.y >= tok::contentTop && !editing_;
        if (touch_list_)
            l.press(e.x, e.y, now);
        return Act::None;
    case Ev::TouchMove:
        if (touch_list_)
            l.move_touch(e.x, e.y, now);
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        int row = -1, col = 0;
        bool tapped = false;
        if (touch_list_) {
            touch_list_ = false;
            tapped = l.release(e.x, e.y, now, row, col);
            if (tapped && row >= 0)
                activate(now);
            return Act::None;
        }
        if (!touch_tap(touch_x_, touch_y_, e.x, e.y))
            return Act::None;
        if (editing_) {
            if (chrome_.header_hit(touch_x_, touch_y_)) {
                revert(now);
                return Act::Changed;
            }
            pos64 y = (pos64)(touch_y_ - tok::contentTop) + l.offset();
            if (touch_y_ >= tok::contentTop && y / l.pitch() == l.focus_row())
                return step_value(touch_x_ < tok::canvasW / 2 ? -1 : 1, false, now) ? Act::Changed : Act::None;
            confirm();
            return Act::None;
        }
        int pv = chrome_.pivot_hit(touch_x_, touch_y_);
        if (pv >= 0) {
            switch_pivot(pv, now);
            return Act::None;
        }
        return chrome_.header_hit(touch_x_, touch_y_) ? Act::Back : Act::None;
    }
    default:
        return Act::None;
    }
}

}
