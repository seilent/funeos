#include "nowplaying.h"

#include <algorithm>
#include <cstdio>

#include "../core/curves.h"
#include "accent.h"
#include "detail.h"
#include "roles.h"

namespace fd {

namespace {

constexpr int ms(fx t) { return t >> kFxBits; }
constexpr int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int kTickMs = ms(tok::motion_progress);
constexpr int64_t kHourMs = 3600000;

fx progress(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }

const fx kRingX[3] = {tok::npRingX0, tok::npRingX1, tok::npRingX2};

}

std::string format_time(int64_t t)
{
    int64_t total = std::max<int64_t>(0, t / 1000);
    char buf[32];
    snprintf(buf, sizeof buf, "%lld:%02d", (long long)(total / 60), (int)(total % 60));
    return buf;
}

NowPlaying::Shown NowPlaying::current() const
{
    Shown s;
    if (!player_)
        return s;
    std::shared_ptr<const Snapshot> lib = player_->library();
    uint32_t t = player_->track();
    if (!lib || t == kNone || t >= lib->tracks())
        return s;
    const LibTrack& tr = lib->track(t);
    s.track = t;
    s.album = tr.album < lib->albums() ? tr.album : kNone;
    s.dur = tr.dur_ms;
    s.artist = lib->str(tr.artist);
    s.album_title = s.album != kNone ? lib->str(lib->album(s.album).title) : "";
    s.title = lib->str(tr.title);
    uint32_t n = player_->next_track();
    if (n != kNone && n < lib->tracks())
        s.next = lib->str(lib->track(n).title);
    return s;
}

void NowPlaying::sync(int64_t now)
{
    shown_ = current();
    has_pending_ = false;
    anim_at_ = -1;
    dirty_ = true;
    next_tick_ = now;
}

void NowPlaying::track_changed(int64_t now)
{
    Shown n = current();
    if (n.track == shown_.track && !has_pending_) {
        shown_ = n;
        dirty_ = true;
        return;
    }
    if (anim_at_ >= 0 && now - anim_at_ < ms(tok::motion_trackHide)) {
        pending_ = n;
        has_pending_ = true;
        return;
    }
    from_ = look(now);
    anim_at_ = now;
    pending_ = n;
    has_pending_ = true;
}

NowPlaying::Look NowPlaying::look(int64_t now)
{
    Look l;
    if (anim_at_ < 0)
        return l;
    int64_t e = now - anim_at_;
    int hide = ms(tok::motion_trackHide), show = ms(tok::motion_trackShow);
    if (e < hide) {
        fx p = curve(Curve::EaseOut, progress(e, hide));
        l.shift = fx_lerp(from_.shift, tok::motion_trackShiftOut, p);
        l.alpha = fx_lerp(from_.alpha, 0, p);
        l.art_alpha = fx_lerp(from_.art_alpha, 0, p);
        l.art_scale = from_.art_scale;
        return l;
    }
    if (has_pending_) {
        shown_ = pending_;
        has_pending_ = false;
    }
    if (e >= hide + show) {
        anim_at_ = -1;
        dirty_ = true;
        return l;
    }
    fx p = curve(Curve::EaseIn, progress(e - hide, show));
    l.art_scale = fx_lerp(tok::motion_trackArtScale, kOne, p);
    l.art_alpha = p;
    l.shift = fx_lerp(tok::motion_trackShiftIn, 0, p);
    l.alpha = p;
    return l;
}

void NowPlaying::draw_text(Canvas& c, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip)
{
    Rect keep = c.clip();
    c.set_clip(clip.intersect(keep));
    if (!c.clip().empty() && !fonts_.draw(c, st, s.c_str(), x64, base, kWhite, a))
        dirty_ = true;
    c.set_clip(keep);
}

void NowPlaying::draw_times(Canvas& c, const Look& l, int64_t now)
{
    int64_t pos = player_ ? player_->position_ms() : 0;
    int64_t dur = shown_.dur;
    int dx = fx_round(to_px(l.shift));
    int x0 = px(tok::npTextX) + dx, w = px(tok::npArt);
    int y0 = px(tok::npProgressY), h = px(tok::npProgressThick);
    c.blend({x0, y0, x0 + w, y0 + h}, kWhite, alpha256(fx_mul(l.alpha, tok::alpha_low)));
    int fill = dur > 0 ? (int)(std::clamp<int64_t>(pos, 0, dur) * w / dur) : 0;
    c.blend({x0, y0, x0 + fill, y0 + h}, accent(), alpha256(l.alpha));
    TextStyle ts = role::time.style();
    int a = alpha256(fx_mul(l.alpha, role::time.alpha));
    int base = px(tok::npProgressY + tok::npTimeDrop);
    int sx = to64(tok::npTextX + l.shift);
    draw_text(c, ts, format_time(pos), sx, base, a, kScreen);
    if (dur > 0) {
        std::string rem = "-" + format_time(dur - std::min(pos, dur));
        fx right = dur >= kHourMs ? tok::canvasW - tok::edge : tok::npTextX + tok::npArt;
        draw_text(c, ts, rem, to64(right + l.shift) - fonts_.width64(ts, rem.c_str()), base, a, kScreen);
    }
    next_tick_ = now + kTickMs;
}

bool NowPlaying::swapping(int64_t now) const
{
    for (int64_t at : swap_at_)
        if (now - at < ms(tok::motion_toggle))
            return true;
    return false;
}

void NowPlaying::draw_rings(Canvas& c, int64_t now, bool hide_focus)
{
    int size = px(tok::npRing), cy = px(tok::npRingY);
    bool on[3] = {player_ && player_->shuffle(), player_ && player_->repeat() != fa::Repeat::Off, false};
    const char* names[3] = {"shuffle", player_ && player_->repeat() == fa::Repeat::One ? "repeatOne" : "repeat", "heart"};
    fx idle = idle_alpha(now);
    for (int i = 0; i < 3; i++) {
        if (!glyph_shown_[i].empty() && glyph_shown_[i] != names[i])
            swap_at_[i] = now;
        glyph_shown_[i] = names[i];
        bool focused = !hide_focus && !title_focus_ && ring_ == i;
        fx ra = fx_mul(on[i] ? tok::alpha_full : tok::alpha_mid, focused ? kOne : idle);
        int cx = px(kRingX[i]);
        draw_centered(c, glyphs_.ring(size, px(focused ? tok::ringStrokeFocused : tok::ringStrokeIdle)), cx, cy, kWhite,
                      alpha256(ra));
        int64_t e = now - swap_at_[i];
        fx scale = kOne, ga = kOne;
        if (e < ms(tok::motion_toggle)) {
            scale = fx_lerp(tok::motion_toggleScale, kOne, curve(Curve::BezierPop, progress(e, ms(tok::motion_toggle))));
            ga = progress(e, ms(tok::motion_toggleSwap));
        }
        draw_centered(c, glyphs_.glyph(names[i], fx_round((size / 2) * scale)), cx, cy, kWhite, alpha256(fx_mul(ra, ga)));
    }
}

void NowPlaying::render(Canvas& c, int64_t now, bool hide_focus)
{
    Look l = look(now);
    dirty_ = false;
    c.set_clip(kScreen);
    c.fill(kScreen, tok::color_bg);
    draw_back_ring(c, glyphs_, hide_focus);
    Rect text_clip{px(tok::npTextX), 0, px(tok::canvasW - tok::edge), kPortraitH};
    draw_text(c, role::npArtist.style(), shown_.artist, to64(tok::npTextX), px(tok::npTextTop),
              alpha256(role::npArtist.alpha), text_clip);
    draw_text(c, role::npAlbum.style(), shown_.album_title, to64(tok::npTextX), px(tok::npAlbumBaseline),
              alpha256(role::npAlbum.alpha), text_clip);
    int side = px(tok::npArt), ax = px(tok::npTextX), ay = px(tok::npArtTop);
    int aa = alpha256(l.art_alpha);
    if (aa > 0) {
        int ox = (side * tok::motion_trackArtOriginX) >> kFxBits, oy = (side * tok::motion_trackArtOriginY) >> kFxBits;
        const Image* img = shown_.album != kNone ? tiles_.get(shown_.album, side) : nullptr;
        if (img && img->w == side) {
            if (l.art_scale == kOne && aa >= 256)
                c.blit(*img, ax, ay);
            else
                c.blit_scaled(*img, ax, ay, l.art_scale, ox, oy, aa);
        } else {
            auto sc = [&](int v, int o) { return o + (int)(((int64_t)(v - o) * l.art_scale) >> kFxBits); };
            int cx = ax + ox, cy = ay + oy;
            c.blend({sc(ax, cx), sc(ay, cy), sc(ax + side, cx), sc(ay + side, cy)}, tok::color_tile, aa);
        }
    }
    draw_times(c, l, now);
    int a = alpha256(fx_mul(l.alpha, role::npTitle.alpha));
    int dx = fx_round(to_px(l.shift));
    Rect group_clip{text_clip.x0 + dx, 0, text_clip.x1 + dx, kPortraitH};
    draw_text(c, role::npTitle.style(), shown_.title, to64(tok::npTextX + l.shift), px(tok::npTitleY), a, group_clip);
    draw_text(c, role::npNext.style(), shown_.next, to64(tok::npTextX + tok::npNextIndent + l.shift),
              px(tok::npTitleY + tok::npNextPitch), alpha256(fx_mul(l.alpha, role::npNext.alpha)), group_clip);
    if (title_focus_ && !hide_focus) {
        fx cap = fx_mul(tok::capHeight, tok::type_npTitle_size);
        int bx = px(tok::npTextX - tok::focus_barOffset) + dx, by = px(tok::npTitleY - cap);
        c.blend({bx, by, bx + px(tok::focus_barWidth), by + px(cap)}, kWhite, alpha256(l.alpha));
    }
    draw_rings(c, now, hide_focus);
    PlayState ps = !player_ || player_->empty() ? PlayState::None : player_->playing() ? PlayState::Playing : PlayState::Paused;
    int bat = battery_ ? *battery_ : -1;
    draw_status(c, glyphs_, bat, ps, alpha256(idle_alpha(now)));
    battery_drawn_ = bat;
    if (anim_at_ >= 0 || !idle_fade_.done(now) || swapping(now))
        dirty_ = true;
}

Rect NowPlaying::update(Canvas& c, int64_t now)
{
    if (!idle_ && now - input_at_ >= ms(tok::motion_idle)) {
        idle_ = true;
        idle_fade_.run(now, idle_alpha(now), tok::motion_idleAlpha, ms(tok::motion_idleFade), Curve::Decel);
        dirty_ = true;
    }
    if (battery_ && *battery_ != battery_drawn_)
        dirty_ = true;
    if (dirty_ || anim_at_ >= 0) {
        render(c, now, false);
        return kScreen;
    }
    if (!player_ || !player_->playing() || now < next_tick_)
        return {};
    TextStyle ts = role::time.style();
    Rect band{0, px(tok::npProgressY), kPortraitW, px(tok::npProgressY + tok::npTimeDrop) + fonts_.descent(ts.px) + 1};
    c.set_clip(band);
    c.fill(band, tok::color_bg);
    draw_times(c, Look{}, now);
    c.set_clip(kScreen);
    return band;
}

bool NowPlaying::animating(int64_t now) const
{
    return dirty_ || anim_at_ >= 0 || (player_ && player_->playing() && now >= next_tick_) ||
           (!idle_ && now - input_at_ >= ms(tok::motion_idle)) || (battery_ && *battery_ != battery_drawn_);
}

int64_t NowPlaying::wake_at() const
{
    int64_t idle = idle_ ? -1 : input_at_ + ms(tok::motion_idle);
    int64_t tick = player_ && player_->playing() ? next_tick_ : -1;
    return tick < 0 ? idle : idle < 0 ? tick : std::min(tick, idle);
}

void NowPlaying::touched(int64_t now)
{
    input_at_ = now;
    if (idle_) {
        idle_ = false;
        idle_fade_.run(now, idle_alpha(now), kOne, ms(tok::motion_idleFade), Curve::Decel);
        dirty_ = true;
    }
}

void NowPlaying::reset_focus(int64_t now)
{
    ring_ = 0;
    title_focus_ = false;
    idle_ = false;
    idle_fade_.set(kOne);
    input_at_ = now;
    dirty_ = true;
}

void NowPlaying::toggle_ring(int i, int64_t now)
{
    if (!player_)
        return;
    swap_at_[i] = now;
    if (i == 0)
        player_->toggle_shuffle();
    else if (i == 1)
        player_->cycle_repeat();
    else
        fprintf(stderr, "funeos: rate has no ratings in this build\n");
    glyph_shown_[i].clear();
    shown_.next = current().next;
    dirty_ = true;
}

NowPlaying::Act NowPlaying::event(const Event& e, int64_t now)
{
    if (e.kind == Ev::TouchDown) {
        swallow_ = idle_;
        touched(now);
        if (swallow_)
            return Act::None;
    } else if (e.kind == Ev::TouchMove || e.kind == Ev::TouchUp) {
        if (swallow_) {
            swallow_ = e.kind != Ev::TouchUp;
            return Act::None;
        }
    } else {
        touched(now);
    }
    switch (e.kind) {
    case Ev::KnobCw:
        if (title_focus_)
            title_focus_ = false;
        else if (ring_ < 2)
            ring_++;
        else
            return Act::None;
        dirty_ = true;
        return Act::None;
    case Ev::KnobCcw:
        if (!title_focus_ && ring_ == 0)
            title_focus_ = true;
        else if (!title_focus_)
            ring_--;
        else
            return Act::None;
        dirty_ = true;
        return Act::None;
    case Ev::KnobSelect:
        if (title_focus_)
            return Act::Queue;
        toggle_ring(ring_, now);
        return Act::None;
    case Ev::TouchDown: {
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        fx title_top = tok::npTitleY - fx_mul(tok::capHeight, tok::type_npTitle_size);
        if (e.x >= tok::npTextX && e.x < tok::canvasW - tok::edge && e.y >= title_top &&
            e.y < tok::npTitleY + tok::npNextPitch && !title_focus_) {
            title_focus_ = true;
            dirty_ = true;
        }
        return Act::None;
    }
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        int64_t dx = e.x - touch_x_, dy = e.y - touch_y_;
        int64_t slop = tok::touchSlop;
        if (dx * dx + dy * dy > slop * slop)
            return Act::None;
        fx x = touch_x_, y = touch_y_;
        if (back_ring_hit(x, y))
            return Act::Back;
        fx half_w = (tok::npRingX1 - tok::npRingX0) / 2, half_h = tok::npRingY - (tok::npTitleY + tok::npNextPitch);
        for (int i = 0; i < 3; i++)
            if (x >= kRingX[i] - half_w && x < kRingX[i] + half_w && y >= tok::npRingY - half_h && y < tok::npRingY + half_h) {
                ring_ = i;
                title_focus_ = false;
                toggle_ring(i, now);
                return Act::None;
            }
        fx title_top = tok::npTitleY - fx_mul(tok::capHeight, tok::type_npTitle_size);
        if (x >= tok::npTextX && x < tok::canvasW - tok::edge && y >= title_top && y < tok::npTitleY + tok::npNextPitch)
            return Act::Queue;
        return Act::None;
    }
    default:
        return Act::None;
    }
}

}
