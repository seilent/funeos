#include "app.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "roles.h"

namespace fd {

namespace {

constexpr int ms(fx t) { return t >> kFxBits; }
constexpr int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int kRasterCap = 24;
constexpr int64_t kSettled = 1 << 30;

fx item_baseline(int i) { return tok::homeFirstBaseline + i * tok::homePitch; }

fx progress(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }

const std::vector<std::string> kPowerItems = {"screen off", "suspend", "power off"};
const std::vector<std::string> kQueueVerbs = {"remove", "play next", "move up", "move down"};

}

const char* phase_name(Phase p)
{
    switch (p) {
    case Phase::HomeEnter:
        return "home-enter";
    case Phase::Home:
        return "home";
    case Phase::HomeExit:
        return "home-exit";
    case Phase::HubEnter:
        return "turnstile-in";
    case Phase::Hub:
        return "hub";
    case Phase::HubExit:
        return "turnstile-out";
    }
    return "?";
}

App::App(Fonts& fonts, TileCache& tiles) : fonts_(fonts), tiles_(tiles), hub_(fonts, tiles), rows_(kMemH), cols_(kMemW)
{
    items_ = {
        {"music", "artists albums songs genres playlists"},
        {"bluetooth", "not connected"},
        {"playlists", "now playing saved"},
        {"history", "recent new"},
        {"settings", "output library display power usb date/time"},
    };
}

void App::start(int64_t now)
{
    now_ = now;
    fonts_.begin_frame(-1);
    TextStyle ts = role::homeItem.style(), ss = role::homeSubtitle.style();
    for (Item& it : items_) {
        it.name_w64 = fonts_.width64(ts, it.name);
        it.sub_w64 = fonts_.width64(ss, it.sub);
    }
    Canvas warm(layer_[0].surface());
    for (Item& it : items_) {
        fonts_.draw(warm, ts, it.name, 0, 100, kWhite, 256);
        fonts_.draw(warm, ss, it.sub, 0, 100, kWhite, 256);
    }
    fonts_.draw(warm, role::watermark.style(), "funeos", 0, 100, kWhite, 256);
    hub_.start();
    for (size_t i = 0; i < items_.size(); i++)
        items_[i].alpha.set(i == (size_t)focus_ ? tok::type_homeItem_alpha : tok::type_homeItem_alphaDim);
    bar_y_.set(item_baseline(focus_) - tok::homeBarTop);
    begin_home_enter(now, ms(tok::motion_homeEnterStagger));
}

void App::set_library(std::shared_ptr<const Snapshot> s) { pending_ = std::move(s); }

void App::begin_home_enter(int64_t now, int stagger)
{
    phase_ = Phase::HomeEnter;
    phase_start_ = now;
    int end = 0;
    for (size_t i = 0; i < items_.size(); i++) {
        items_[i].exit.set(0);
        items_[i].enter.run(now, 0, kOne, ms(tok::motion_homeEnter), Curve::Decel, (int)i * stagger);
        end = std::max(end, (int)i * stagger + ms(tok::motion_homeEnter));
    }
    phase_end_ = now + end;
    full_ = true;
}

int App::exit_span() const { return std::max(focus_, (int)items_.size() - 1 - focus_); }

void App::move_focus(int to, int64_t now)
{
    to = std::clamp(to, 0, (int)items_.size() - 1);
    if (to == focus_)
        return;
    items_[focus_].alpha.retarget(now, tok::type_homeItem_alphaDim, ms(tok::motion_focusAlpha), Curve::Linear);
    items_[to].alpha.retarget(now, tok::type_homeItem_alpha, ms(tok::motion_focusAlpha), Curve::Linear);
    bar_y_.retarget(now, item_baseline(to) - tok::homeBarTop, ms(tok::motion_focusCursor), Curve::Sine);
    focus_ = to;
}

void App::select(int64_t now)
{
    if (phase_ != Phase::Home && phase_ != Phase::HomeEnter)
        return;
    if (focus_ != 0) {
        fprintf(stderr, "funeos: %s has no page yet\n", items_[focus_].name);
        return;
    }
    for (size_t i = 0; i < items_.size(); i++)
        items_[i].exit.run(now, 0, kOne, ms(tok::motion_homeOut), Curve::Linear,
                           std::abs((int)i - focus_) * ms(tok::motion_homeOutStagger));
    phase_ = Phase::HomeExit;
    phase_start_ = now;
    phase_end_ = now + ms(tok::motion_homeOut) + ms(tok::motion_homeOutStagger) * exit_span();
}

void App::back(int64_t now)
{
    if (phase_ != Phase::Hub || over_ != Over::None)
        return;
    phase_ = Phase::HubExit;
    phase_start_ = now;
    phase_end_ = now + ms(tok::motion_turnstileOut);
}

int App::home_hit(fx x, fx y) const
{
    if (x < tok::homeBarX)
        return -1;
    for (size_t i = 0; i < items_.size(); i++) {
        fx top = item_baseline((int)i) - tok::homeBarTop;
        if (y >= top && y < top + tok::homePitch)
            return (int)i;
    }
    return -1;
}

void App::snapshot_page(int64_t now, bool hide_focus)
{
    fonts_.begin_frame(-1);
    Canvas c(layer_[0].surface());
    if (phase_ == Phase::Hub) {
        hub_.render(c, now, 0, hide_focus);
        return;
    }
    std::vector<Rec> recs;
    Rec bar;
    home_recs(now, recs, bar);
    c.set_clip(kScreen);
    render_home(c, recs, bar, !hide_focus);
}

void App::begin_overlay(Over k, int64_t now)
{
    over_ = k;
    over_closing_ = false;
    over_moving_ = true;
    over_start_ = now;
    over_dirty_ = true;
    snapshot_page(now, k == Over::Dialog);
}

void App::open_power(int64_t now)
{
    if (!page_settled() || over_ != Over::None)
        return;
    menu_.open(Menu::Dialog, "power", kPowerItems, now);
    begin_overlay(Over::Dialog, now);
}

void App::open_sheet(int64_t now)
{
    if (phase_ != Phase::Hub || over_ != Over::None)
        return;
    std::string title;
    ListView& pane = hub_.pane();
    const SectionModel* m = hub_.model();
    if (m && m->count() && !m->is_letter(pane.focus_row(), pane.focus_col())) {
        Row& r = pane.slot(pane.focus_row());
        title = r.kind == Row::Grid ? r.cells[pane.focus_col()].title : r.primary;
    }
    menu_.open(Menu::Sheet, title, kQueueVerbs, now);
    begin_overlay(Over::Sheet, now);
}

void App::open_jump(int64_t now)
{
    if (phase_ != Phase::Hub || over_ != Over::None)
        return;
    bool avail[kSectionCount];
    hub_.sections(avail);
    jump_.open(avail, hub_.focus_section());
    begin_overlay(Over::Jump, now);
}

void App::close_overlay(int64_t now)
{
    if (over_ == Over::None || over_closing_)
        return;
    over_closing_ = true;
    over_moving_ = true;
    over_start_ = now;
    if (over_ == Over::Dialog)
        snapshot_page(now, false);
}

void App::accept_menu(int64_t now) { close_overlay(now); }

void App::overlay_event(const Event& e, int64_t now)
{
    if (over_moving_)
        return;
    bool jump = over_ == Over::Jump;
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw: {
        int d = e.kind == Ev::KnobCw ? 1 : -1;
        if (jump ? jump_.step(d) : menu_.list().move(d, now))
            over_dirty_ = true;
        break;
    }
    case Ev::KnobSelect:
        if (!jump) {
            accept_menu(now);
        } else {
            if (jump_.focus() >= 0) {
                hub_.jump(jump_.focus(), now);
                snapshot_page(now, false);
            }
            close_overlay(now);
        }
        break;
    case Ev::Prev:
        close_overlay(now);
        break;
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        break;
    case Ev::TouchUp: {
        if (!touch_down_)
            break;
        touch_down_ = false;
        int64_t dx = e.x - touch_x_, dy = e.y - touch_y_;
        int64_t slop = tok::touchSlop;
        if (dx * dx + dy * dy > slop * slop)
            break;
        if (jump) {
            int h = jump_.hit(touch_x_, touch_y_);
            if (h >= 0) {
                hub_.jump(h, now);
                snapshot_page(now, false);
            }
            if (h >= -1)
                close_overlay(now);
            break;
        }
        int i = menu_.hit(touch_y_);
        if (i >= 0) {
            menu_.list().set_focus(i, 0, now, false);
            accept_menu(now);
        } else if (menu_.form() == Menu::Dialog ? !menu_.title_hit(touch_x_, touch_y_)
                                                 : touch_y_ < fx_div(fx_int(kPortraitH - menu_.panel_h()), tok::u)) {
            close_overlay(now);
        }
        break;
    }
    default:
        break;
    }
}

void App::event(const Event& e, int64_t now)
{
    now_ = now;
    if (over_ != Over::None) {
        overlay_event(e, now);
        return;
    }
    bool home = phase_ == Phase::Home || phase_ == Phase::HomeEnter;
    if (e.kind == Ev::KnobHoldLong) {
        open_power(now);
        return;
    }
    if (phase_ == Phase::Hub) {
        switch (hub_.event(e, now)) {
        case Hub::Act::Back:
            back(now);
            break;
        case Hub::Act::Jump:
            open_jump(now);
            break;
        case Hub::Act::Select:
        case Hub::Act::None:
            break;
        }
        return;
    }
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        if (home)
            move_focus(focus_ + (e.kind == Ev::KnobCw ? 1 : -1), now);
        break;
    case Ev::KnobSelect:
        select(now);
        break;
    case Ev::TouchMove:
        break;
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_item_ = home ? home_hit(e.x, e.y) : -1;
        if (touch_item_ >= 0)
            move_focus(touch_item_, now);
        break;
    case Ev::TouchUp: {
        if (!touch_down_)
            break;
        touch_down_ = false;
        int64_t dx = e.x - touch_x_, dy = e.y - touch_y_;
        int64_t slop = tok::touchSlop;
        if (dx * dx + dy * dy > slop * slop)
            break;
        if (home && touch_item_ >= 0 && home_hit(e.x, e.y) == touch_item_)
            select(now);
        break;
    }
    default:
        fprintf(stderr, "funeos: event %d at %lld unmapped in this build\n", (int)e.kind, (long long)e.ms);
        break;
    }
}

bool App::animating() const
{
    if (over_ != Over::None)
        return over_moving_ || over_dirty_ || (over_ != Over::Jump && menu_.animating(now_));
    if (pending_ && page_settled())
        return true;
    if (phase_ == Phase::Hub)
        return hub_full_ || hub_.animating(now_);
    if (phase_ != Phase::Home || full_ || retry_)
        return true;
    if (bar_y_.end() > drawn_at_)
        return true;
    for (const Item& it : items_)
        if (it.alpha.end() > drawn_at_)
            return true;
    return false;
}

Rect App::item_rect(const Item& it, int x64, int base) const
{
    int ip = text_px(role::homeItem.size), sp = text_px(role::homeSubtitle.size);
    int sub_base = base + px(tok::homeSubtitleDrop + fx_mul(tok::capHeight, role::homeSubtitle.size));
    int x = x64 >> 6;
    int w = std::max(it.name_w64, to64(tok::homeSubtitleX) + it.sub_w64) >> 6;
    return Rect{x, base - fonts_.ascent(ip), x + w, sub_base + fonts_.descent(sp)}.grow(3);
}

void App::home_recs(int64_t now, std::vector<Rec>& recs, Rec& bar)
{
    recs.assign(items_.size(), Rec{});
    for (size_t i = 0; i < items_.size(); i++) {
        const Item& it = items_[i];
        fx enter = it.enter.at(now), exitc = curve(Curve::ExpOut6, it.exit.at(now));
        fx x = tok::homeTextX + fx_mul(tok::motion_homeEnterShift, kOne - enter);
        fx y = item_baseline((int)i) + fx_mul(exitc, tok::motion_homeOutDistance);
        fx v = fx_mul(enter, kOne - exitc);
        Rec& r = recs[i];
        r.x64 = to64(x);
        r.base = fx_round(to_px(y));
        r.a = alpha256(fx_mul(v, it.alpha.at(now)));
        r.v = alpha256(fx_mul(v, role::homeSubtitle.alpha));
        r.r = item_rect(it, r.x64, r.base);
    }
    fx enter = items_[0].enter.at(now);
    fx exitc = curve(Curve::ExpOut6, items_[focus_].exit.at(now));
    bar.base = fx_round(to_px(bar_y_.at(now)));
    bar.a = alpha256(fx_mul(enter, kOne - exitc));
    bar.r = Rect{px(tok::homeBarX), bar.base, px(tok::homeBarX + tok::focus_barWidth), bar.base + px(tok::homeBarH)};
}

void App::render_home(Canvas& c, const std::vector<Rec>& recs, const Rec& bar, bool show_bar)
{
    Rect dmg = c.clip();
    c.fill(dmg, tok::color_bg);
    fonts_.draw(c, role::watermark.style(), "funeos", to64(tok::homeTextX), px(tok::homeWatermarkBaseline), kWhite,
                alpha256(role::watermark.alpha));
    if (show_bar && bar.a > 0)
        c.blend(bar.r, kWhite, bar.a);
    TextStyle ts = role::homeItem.style(), ss = role::homeSubtitle.style();
    int sub_drop = px(tok::homeSubtitleDrop + fx_mul(tok::capHeight, role::homeSubtitle.size));
    for (size_t i = 0; i < items_.size(); i++) {
        const Rec& r = recs[i];
        if (r.r.intersect(dmg).empty())
            continue;
        bool ok = fonts_.draw(c, ts, items_[i].name, r.x64, r.base, kWhite, r.a);
        ok = fonts_.draw(c, ss, items_[i].sub, r.x64 + to64(tok::homeSubtitleX), r.base + sub_drop, kWhite, r.v) && ok;
        if (!ok)
            retry_ = true;
    }
}

void App::draw_home(int64_t now, Presenter& p)
{
    drawn_at_ = now;
    std::vector<Rec> recs;
    Rec bar;
    home_recs(now, recs, bar);
    Rect dmg;
    if (full_ || drawn_.size() != recs.size()) {
        dmg = kScreen;
    } else {
        for (size_t i = 0; i < recs.size(); i++)
            if (!(recs[i] == drawn_[i]))
                dmg = dmg.unite(recs[i].r).unite(drawn_[i].r);
        if (!(bar == bar_drawn_))
            dmg = dmg.unite(bar.r).unite(bar_drawn_.r);
    }
    dmg = dmg.intersect(kScreen);
    retry_ = false;
    if (dmg.empty())
        return;
    Canvas c(p.draw_target());
    c.set_clip(dmg);
    render_home(c, recs, bar, true);
    if (retry_)
        for (Rec& r : recs)
            r.a = -1;
    drawn_ = recs;
    bar_drawn_ = bar;
    full_ = false;
    p.present(dmg);
}

void App::draw_warp(int64_t now, Presenter& p)
{
    int64_t e = now - phase_start_;
    fx angle;
    int a;
    if (phase_ == Phase::HubEnter) {
        fx t = progress(e, ms(tok::motion_turnstileIn));
        angle = fx_lerp(tok::motion_turnstileInAngle, 0, curve(Curve::ExpOut6, t));
        a = e >= ms(tok::motion_turnstileInFade) ? 256 : (int)(e * 256 / ms(tok::motion_turnstileInFade));
    } else {
        fx t = progress(e, ms(tok::motion_turnstileOut));
        angle = fx_lerp(0, tok::motion_turnstileInAngle, curve(Curve::ExpIn6, t));
        a = e < ms(tok::motion_turnstileOutHold) ? 256 : 0;
        fx fly = curve(Curve::ExpOut6, progress(e, ms(tok::motion_headerOut)));
        Canvas hub(layer_[0].surface());
        hub_.render(hub, now, fly, false);
    }
    turnstile_rows(angle, 0, px(tok::motion_perspective), rows_.data());
    warp(layer_[0].surface(), p.warp_target(), rows_.data(), tok::color_bg, a);
    p.present_warp();
    full_ = true;
    hub_full_ = true;
}

void App::draw_hub(int64_t now, Presenter& p)
{
    hub_.step(now);
    Canvas c(p.draw_target());
    if (hub_full_) {
        hub_.render(c, now, 0, false);
        hub_full_ = false;
        p.present(kScreen);
        return;
    }
    Rect d = hub_.update(c, now);
    if (!d.empty())
        p.present(d);
}

void App::compose_overlay(int64_t now, int64_t e, const Surface& dst, bool& done)
{
    Surface page = layer_[0].surface(), layer = layer_[1].surface();
    if (over_dirty_ || (over_ != Over::Jump && menu_.animating(now))) {
        fonts_.begin_frame(-1);
        Canvas lc(layer);
        layer_bounds_ = over_ == Over::Jump ? jump_.render(lc, fonts_) : menu_.render(lc, fonts_, now);
        fonts_.begin_frame(kRasterCap);
        over_dirty_ = false;
    }
    done = false;
    if (over_ == Over::Sheet) {
        int dur = ms(tok::motion_sheet);
        fx t = curve(Curve::Decel, progress(e, dur));
        fx p = over_closing_ ? kOne - t : t;
        done = e >= dur;
        scrim(page, dst, tok::color_bg, alpha256(fx_mul(p, tok::motion_sheetScrim)));
        int h = menu_.panel_h();
        int dy = fx_round(fx_mul(kOne - p, fx_int(h)));
        blend_shifted(layer, dst, {0, kPortraitH - h, kPortraitW, kPortraitH}, dy, alpha256(p));
    } else if (over_ == Over::Dialog) {
        int dur = ms(over_closing_ ? tok::motion_dialogHide : tok::motion_dialog);
        fx t = progress(e, dur);
        fx pop = curve(Curve::Pop, t);
        fx o = over_closing_ ? kOne - pop : pop;
        fx s = over_closing_ ? kOne : fx_lerp(tok::motion_dialogScale, kOne, curve(Curve::BezierPop, t));
        done = e >= dur;
        scrim(page, dst, tok::color_black, alpha256(fx_mul(o, tok::motion_dialogScrim)));
        coverage_scaled(layer, dst, layer_bounds_, s, kPortraitW / 2, kPortraitH / 2, kWhite, alpha256(o));
    } else {
        int dur = ms(over_closing_ ? tok::motion_swivelOut : tok::motion_swivelIn);
        fx t = progress(e, dur);
        fx curved = over_closing_ ? curve(Curve::ExpIn1, t) : curve(Curve::ExpOut6, t);
        fx angle = over_closing_ ? fx_mul(tok::motion_swivelAngle, curved) : -fx_mul(tok::motion_swivelAngle, kOne - curved);
        fx v = over_closing_ ? kOne - curved : curved;
        done = e >= dur;
        fx body = kOne - fx_mul(kOne - tok::motion_swivelDim, v);
        fx base = kOne - fx_mul(body, kOne - v);
        swivel_cols(angle, px(tok::motion_swivelHingeY), px(tok::motion_perspective), cols_.data());
        swivel(page, layer, dst, cols_.data(), tok::color_bg, alpha256(base), alpha256(v));
    }
}

void App::draw_overlay(int64_t now, Presenter& p)
{
    bool done = false;
    if (over_moving_) {
        compose_overlay(now, now - over_start_, p.warp_target(), done);
        p.present_warp();
        if (!done)
            return;
        over_moving_ = false;
        if (over_closing_) {
            over_ = Over::None;
            over_closing_ = false;
            full_ = true;
            hub_full_ = true;
            return;
        }
        over_dirty_ = true;
    }
    if (over_dirty_ || (over_ != Over::Jump && menu_.animating(now))) {
        compose_overlay(now, kSettled, p.draw_target(), done);
        p.present(kScreen);
    }
}

void App::frame(int64_t now, Presenter& p)
{
    now_ = now;
    fonts_.begin_frame(kRasterCap);
    if (pending_ && over_ == Over::None &&
        (phase_ == Phase::Home || (phase_ == Phase::Hub && hub_.idle(now)))) {
        hub_.set_library(pending_, now);
        tiles_.set_library(pending_);
        pending_.reset();
        hub_full_ = true;
    }
    if (over_ != Over::None) {
        draw_overlay(now, p);
        return;
    }
    if (phase_ == Phase::HomeExit && now >= phase_end_) {
        retry_ = false;
        phase_start_ = phase_end_;
        phase_ = Phase::HubEnter;
        phase_end_ = phase_start_ + ms(tok::motion_turnstileIn);
        fonts_.begin_frame(-1);
        Canvas hub(layer_[0].surface());
        hub_.render(hub, now, 0, false);
        fonts_.begin_frame(kRasterCap);
    }
    if (phase_ == Phase::HubExit && now >= phase_end_)
        begin_home_enter(phase_end_, 0);
    switch (phase_) {
    case Phase::HomeEnter:
    case Phase::Home:
    case Phase::HomeExit:
        draw_home(now, p);
        if (phase_ == Phase::HomeEnter && now >= phase_end_)
            phase_ = Phase::Home;
        break;
    case Phase::HubEnter:
        draw_warp(now, p);
        if (now >= phase_end_) {
            phase_ = Phase::Hub;
            hub_full_ = true;
        }
        break;
    case Phase::HubExit:
        draw_warp(now, p);
        break;
    case Phase::Hub:
        draw_hub(now, p);
        break;
    }
}

}
