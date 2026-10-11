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
constexpr int kActivePivot = 0;

const char* kPivots[] = {"artists", "albums", "songs", "genres", "playlists"};

fx item_baseline(int i) { return tok::homeFirstBaseline + i * tok::homePitch; }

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

App::App(Fonts& fonts) : fonts_(fonts), rows_(kMemH)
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
    fonts_.begin_frame(-1);
    TextStyle ts = role::homeItem.style(), ss = role::homeSubtitle.style();
    for (Item& it : items_) {
        it.name_w64 = fonts_.width64(ts, it.name);
        it.sub_w64 = fonts_.width64(ss, it.sub);
    }
    Canvas warm(hub_.surface());
    for (Item& it : items_) {
        fonts_.draw(warm, ts, it.name, 0, 100, kWhite, 256);
        fonts_.draw(warm, ss, it.sub, 0, 100, kWhite, 256);
    }
    fonts_.draw(warm, role::watermark.style(), "funeos", 0, 100, kWhite, 256);
    header_w64_ = fonts_.width64(role::hubHeader.style(), "music");
    int x = 0;
    pivot_x64_.clear();
    for (int i = 0; i < 5; i++) {
        pivot_x64_.push_back(x);
        const Role& r = i == kActivePivot ? role::pivotActive : role::pivotInactive;
        x += fonts_.width64(r.style(), kPivots[i]) + to64(i == kActivePivot - 1 ? tok::pivotLeadGap : tok::pivotGap);
    }
    Canvas hub(hub_.surface());
    render_hub(hub, 0);
    for (size_t i = 0; i < items_.size(); i++)
        items_[i].alpha.set(i == (size_t)focus_ ? tok::type_homeItem_alpha : tok::type_homeItem_alphaDim);
    bar_y_.set(item_baseline(focus_) - tok::homeBarTop);
    begin_home_enter(now, ms(tok::motion_homeEnterStagger));
}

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
    if (phase_ != Phase::Hub)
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

void App::event(const Event& e, int64_t now)
{
    bool home = phase_ == Phase::Home || phase_ == Phase::HomeEnter;
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        if (home)
            move_focus(focus_ + (e.kind == Ev::KnobCw ? 1 : -1), now);
        break;
    case Ev::KnobSelect:
        select(now);
        break;
    case Ev::Prev:
        back(now);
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
        else if (phase_ == Phase::Hub && touch_y_ < tok::headerBand && touch_x_ >= tok::hubEdge &&
                 to_px(touch_x_ - tok::hubEdge) < (int64_t)header_w64_ << 10)
            back(now);
        break;
    }
    default:
        fprintf(stderr, "funeos: event %d at %lld unmapped in this build\n", (int)e.kind, (long long)e.ms);
        break;
    }
}

bool App::animating() const
{
    if (phase_ == Phase::Hub)
        return false;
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

void App::draw_home(int64_t now, Presenter& p)
{
    drawn_at_ = now;
    std::vector<Rec> recs(items_.size());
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
    Rec bar;
    {
        fx enter = items_[0].enter.at(now);
        fx exitc = curve(Curve::ExpOut6, items_[focus_].exit.at(now));
        bar.base = fx_round(to_px(bar_y_.at(now)));
        bar.a = alpha256(fx_mul(enter, kOne - exitc));
        bar.r = Rect{px(tok::homeBarX), bar.base, px(tok::homeBarX + tok::focus_barWidth), bar.base + px(tok::homeBarH)};
    }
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
    c.fill(dmg, tok::color_bg);
    TextStyle wm = role::watermark.style();
    fonts_.draw(c, wm, "funeos", to64(tok::homeTextX), px(tok::homeWatermarkBaseline), kWhite,
                alpha256(role::watermark.alpha));
    if (bar.a > 0)
        c.blend(bar.r, kWhite, bar.a);
    TextStyle ts = role::homeItem.style(), ss = role::homeSubtitle.style();
    int sub_drop = px(tok::homeSubtitleDrop + fx_mul(tok::capHeight, role::homeSubtitle.size));
    for (size_t i = 0; i < items_.size(); i++) {
        Rec& r = recs[i];
        if (r.r.intersect(dmg).empty())
            continue;
        bool ok = fonts_.draw(c, ts, items_[i].name, r.x64, r.base, kWhite, r.a);
        ok = fonts_.draw(c, ss, items_[i].sub, r.x64 + to64(tok::homeSubtitleX), r.base + sub_drop, kWhite, r.v) && ok;
        if (!ok) {
            r.a = -1;
            retry_ = true;
        }
    }
    drawn_ = recs;
    bar_drawn_ = bar;
    full_ = false;
    p.present(dmg);
}

void App::render_hub(Canvas& c, fx fly)
{
    Rect band = fly ? Rect{0, 0, kPortraitW, px(tok::pivotBottom)} : kScreen;
    c.set_clip(band);
    c.vgradient(band, tok::color_bg, tok::accent_default, alpha256(tok::pageSurface_alphaTop), 0, 0, kPortraitH);
    int fy = fx_round(to_px(fx_mul(fly, tok::motion_headerOutDistance)));
    int keep = alpha256(kOne - fly);
    c.set_clip(Rect{0, fy, kPortraitW, fy + px(tok::headerBand)}.intersect(band));
    fonts_.draw(c, role::hubHeader.style(), "music", to64(tok::hubEdge), px(tok::headerXHeightBottom) + fy, kWhite,
                alpha256(role::hubHeader.alpha) * keep >> 8);
    c.set_clip(band);
    for (int i = 0; i < 5; i++) {
        const Role& r = i == kActivePivot ? role::pivotActive : role::pivotInactive;
        fonts_.draw(c, r.style(), kPivots[i], to64(tok::hubEdge) + pivot_x64_[i], px(tok::pivotBaseline) + fy, kWhite,
                    alpha256(r.alpha) * keep >> 8);
    }
    c.set_clip(kScreen);
}

void App::draw_warp(int64_t now, Presenter& p)
{
    int64_t e = now - phase_start_;
    fx angle;
    int a;
    if (phase_ == Phase::HubEnter) {
        fx t = (fx)std::min<int64_t>(kOne, e * kOne / ms(tok::motion_turnstileIn));
        angle = fx_lerp(tok::motion_turnstileInAngle, 0, curve(Curve::ExpOut6, t));
        a = e >= ms(tok::motion_turnstileInFade) ? 256 : (int)(e * 256 / ms(tok::motion_turnstileInFade));
    } else {
        fx t = (fx)std::min<int64_t>(kOne, e * kOne / ms(tok::motion_turnstileOut));
        angle = fx_lerp(0, tok::motion_turnstileInAngle, curve(Curve::ExpIn6, t));
        a = e < ms(tok::motion_turnstileOutHold) ? 256 : 0;
        fx fly = curve(Curve::ExpOut6, (fx)std::min<int64_t>(kOne, e * kOne / ms(tok::motion_headerOut)));
        Canvas hub(hub_.surface());
        render_hub(hub, fly);
    }
    turnstile_rows(angle, 0, px(tok::motion_perspective), rows_.data());
    warp(hub_.surface(), p.warp_target(), rows_.data(), tok::color_bg, a);
    p.present_warp();
    full_ = true;
}

void App::frame(int64_t now, Presenter& p)
{
    fonts_.begin_frame(kRasterCap);
    if (phase_ == Phase::HomeExit && now >= phase_end_) {
        retry_ = false;
        phase_start_ = phase_end_;
        phase_ = Phase::HubEnter;
        phase_end_ = phase_start_ + ms(tok::motion_turnstileIn);
    }
    if (phase_ == Phase::HubExit && now >= phase_end_) {
        fonts_.begin_frame(-1);
        Canvas hub(hub_.surface());
        render_hub(hub, 0);
        begin_home_enter(phase_end_, 0);
        fonts_.begin_frame(kRasterCap);
    }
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
            full_ = false;
        }
        break;
    case Phase::HubExit:
        draw_warp(now, p);
        break;
    case Phase::Hub:
        break;
    }
}

}
