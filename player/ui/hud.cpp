#include "hud.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "../core/curves.h"
#include "../core/gesture.h"
#include "../core/log.h"
#include "../core/prof.h"
#include "../gfx/compose.h"
#include "../gfx/fontkey.h"
#include "../gfx/xform.h"
#include "navbar.h"
#include "rows.h"
#include "size.h"
#include "tilt.h"

namespace fd {

namespace {

constexpr int ms(fx t) { return t >> kFxBits; }
constexpr VolLay kVol = vol_lay();

std::string seek_text(int64_t t, int64_t dur)
{
    int64_t s = std::max<int64_t>(0, t / 1000);
    char buf[32];
    if (dur >= 3600000)
        snprintf(buf, sizeof buf, "%lld:%02d:%02d", (long long)(s / 3600), (int)(s / 60 % 60), (int)(s % 60));
    else
        snprintf(buf, sizeof buf, "%lld:%02d", (long long)(s / 60), (int)(s % 60));
    return buf;
}

int to64(fx u) { return (to_px(u) + 512) >> 10; }

}

Surface cov_view(int w, int h)
{
    Surface s;
    s.px = nullptr;
    s.w = w;
    s.h = h;
    s.stride = w;
    return s;
}

namespace {

fx progress(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }

fx back_k(Curve c, fx from, int64_t e, int dur)
{
    if (e >= dur)
        return kOne;
    fx lo = 0, hi = kOne;
    while (hi - lo > 1) {
        fx m = (lo + hi) / 2;
        if (curve(c, m) < from)
            lo = m;
        else
            hi = m;
    }
    return curve(c, std::min<fx>(kOne, hi + progress(e, dur)));
}

int number_back(bool seek) { return ms(seek ? tok::motion_seekNumberBack : tok::motion_volumeNumberBack); }

int cap_mid(int size) { return fx_round(fx_mul(fx_int(size), tok::capHeight / 2)); }

int cap_px(int size) { return fx_round(fx_mul(fx_int(size), tok::capHeight)); }

int mul_a(fx a, fx b) { return alpha256(fx_mul(a, b)); }

const Role& toast_artist() { return sz().toastArtist; }

const Role& toast_title() { return sz().toastTitle; }

const Role& toast_line() { return sz().toastLine; }

const Role& hud_artist() { return role::volArtist; }

const Role& hud_title() { return role::volTitle; }

Rect ascent_box(Fonts& f, const TextStyle& ns, const std::string& num, int x64, int base)
{
    int w = (f.width64(ns, num.c_str()) + 63) >> 6, x0 = x64 >> 6;
    return {x0, base - f.ascent(ns.px), x0 + w + 1, base + f.descent(ns.px)};
}

Rect ink_box(Fonts& f, const TextStyle& st, const std::string& s, int x64, int base)
{
    int l, r, t, b;
    f.ink64(st, s.c_str(), l, r);
    f.ink_rows(st, s.c_str(), t, b);
    return {((x64 + l) >> 6) - 1, base + t, ((x64 + r + 63) >> 6) + 1, base + b};
}

Rect cover_box(const Coverage& cv, int cx, int cy)
{
    Rect r{cv.w, cv.h, 0, 0};
    for (int y = 0; y < cv.h; y++)
        for (int x = 0; x < cv.w; x++)
            if (cv.rot[cv.index(x, y)]) {
                r.x0 = std::min(r.x0, x);
                r.y0 = std::min(r.y0, y);
                r.x1 = std::max(r.x1, x + 1);
                r.y1 = std::max(r.y1, y + 1);
            }
    if (r.empty())
        return {};
    int x0 = cx - cv.w / 2, y0 = cy - cv.h / 2;
    return {x0 + r.x0, y0 + r.y0, x0 + r.x1, y0 + r.y1};
}

void exit_place(Fonts& f, const TextStyle& es, int& x64, int& base)
{
    int l, r;
    f.ink64(es, "exit", l, r);
    x64 = to64(tok::vol_exitX) - (l + r) / 2;
    base = px(tok::vol_exitY) + cap_mid(es.px);
}

constexpr bool kFindWord = board::kHasWifi && !landscape();

void find_place(Fonts& f, const TextStyle& es, int& x64, int& base)
{
    int l, r;
    f.ink64(es, "lyrics", l, r);
    x64 = to64(tok::canvasW - tok::edge) - r;
    base = px(tok::vol_numberY) + cap_mid(es.px);
}

bool line_ink(Fonts& f, const TextStyle& st, const std::string& s, Buffer& buf, std::vector<uint8_t>& m, int& up,
              int& h)
{
    up = std::max(f.ascent(st.px) + f.descent(st.px), (kHudInkTopMille * st.px + 999) / 1000);
    h = up + 3 * f.descent(st.px) + 3;
    m.assign((size_t)buf.w * h, 0);
    if (s.empty())
        return true;
    if (buf.h < h)
        buf = Buffer(buf.w, h);
    Surface v = buf.surface();
    v.h = h;
    Canvas c(v, m.data());
    uint32_t asked = f.owed_epoch(), misses = f.fallback_misses();
    return f.draw(c, st, s.c_str(), to64(tok::vol_textX), up, kWhite, 256) && f.owed_epoch() == asked &&
           f.fallback_misses() == misses;
}

void ink_rows_in(const std::vector<uint8_t>& m, const Surface& v, int x0, int x1, int& top, int& bottom)
{
    top = bottom = -1;
    for (int y = 0; y < v.h; y++)
        for (int x = x0; x < x1; x++)
            if (m[v.index(x, y)]) {
                if (top < 0)
                    top = y;
                bottom = y;
                break;
            }
}

template <class P, class D> void paint_part(P& p, Rect r, uint32_t ver, D draw)
{
    int w = std::max(0, r.x1 - r.x0), h = std::max(0, r.y1 - r.y0);
    if (!w || !h)
        w = h = 0;
    p.w = w;
    p.h = h;
    p.r = w ? r : Rect{};
    p.cov.assign((size_t)w * h, 0);
    p.ver = ver;
    if (!w)
        return;
    Buffer px(w, h);
    Canvas c(px.surface(), p.cov.data());
    draw(c);
}

constexpr int kPlateOrder[] = {VolumeHud::PGlowPrev, VolumeHud::PGlowRing,  VolumeHud::PGlowNext, VolumeHud::PGlowPlus,
                               VolumeHud::PGlowMinus, VolumeHud::PDisc,     VolumeHud::PReadout,  VolumeHud::PSeek,
                               VolumeHud::PPrev,      VolumeHud::PNext,     VolumeHud::PRing,     VolumeHud::PPlay,
                               VolumeHud::PPause,     VolumeHud::PPlus,     VolumeHud::PMinus,    VolumeHud::PLabel,
                               VolumeHud::PNumber};
static_assert(std::size(kPlateOrder) == VolumeHud::kPlateParts + 1, "every plate part and the seek readout draw once");

constexpr bool plate_tilts(int i) { return i != VolumeHud::PNumber && i != VolumeHud::PSeek; }

}

void VolumeHud::show(int64_t now, int percent, bool playing, const std::string& artist, const std::string& title)
{
    Scope scope(Fit::Kept, "vol");
    bool fresh = !visible(now);
    if (fresh) {
        in_at_ = now;
        chg_at_ = close_at_ = back_at_ = cross_at_ = press_up_ = held_at_ = -1;
        cross_swap_ = false;
        press_ = None;
        exit_press_.reset();
        release();
        num_shift_ = 0;
        num_from_ = kOne;
        at_rest_ = false;
        tilt_ = false;
        up_at_ = -1;
        seek_in_ = seek_end_ = seek_out_ = num_cut_ = -1;
        seek_dir_ = 0;
        artist_ = artist;
        title_ = title;
    } else {
        if (closing(now) || (fade_at_ >= 0 && now >= fade_at_))
            revive(now);
        if (percent != percent_ && !seek_dir_) {
            num_from_ = number_k(now);
            chg_at_ = now;
            num_shift_ = 0;
            if (held_ && seek_in_ < 0)
                held_at_ = now;
            num_seek_ = seek_in_ >= 0 || num_cut_ >= 0;
            num_cut_ = -1;
            if (seek_in_ >= 0 && seek_out_ < 0 && seek_end_ >= 0)
                seek_end_ = std::min<int64_t>(seek_end_, now - ms(tok::seekReadoutHold));
            else if (seek_in_ >= 0 && seek_out_ < 0)
                seek_out_ = now;
        }
        set_track(playing, artist, title, now);
    }
    exit_lit_ = exit_lit_ && own_;
    shown_ = true;
    percent_ = percent;
    playing_ = playing;
    rest_from(now);
}

bool VolumeHud::set_track(bool playing, const std::string& artist, const std::string& title, int64_t now)
{
    bool flip = playing != playing_;
    playing_ = playing;
    if (artist == artist_ && title == title_)
        return flip;
    if (now < 0 || !shown_) {
        cross_at_ = -1;
        cross_swap_ = false;
    } else if (cross_at_ < 0 || now - cross_at_ >= ms(tok::motion_volumeTextInAt)) {
        Line in[2] = {{kOne, 0}, {kOne, 0}}, out[2];
        if (cross_at_ >= 0)
            cross_lines(now - cross_at_, in, out);
        out_from_[0] = in[0];
        out_from_[1] = in[1];
        cross_at_ = now;
        cross_swap_ = true;
    }
    artist_ = artist;
    title_ = title;
    return true;
}

void VolumeHud::hide(int64_t now)
{
    if (close_at_ < 0 && shown_) {
        Look l = look(now);
        close_from_ = rest(now);
        close_scrim_ = scrim_k(now);
        close_k_ = l.k;
        close_size_ = l.size;
        close_at_ = now;
    }
    if (press_ != None && press_up_ < 0) {
        press_up_ = now;
        press_end_ = Up::Cancelled;
    }
    tilt_up(now, drag_ == Drag::Tap);
    hold_end(now);
    drop_touch();
}

void VolumeHud::revive(int64_t now)
{
    back_from_ = rest(now);
    scrim_from_ = scrim_k(now);
    back_at_ = now;
    close_at_ = -1;
    at_rest_ = true;
}

fx VolumeHud::rest(int64_t now) const
{
    if (!shown_)
        return 0;
    if (close_at_ >= 0)
        return fx_mul(close_from_, kOne - progress(now - close_at_, ms(tok::motion_volumeTouchClose)));
    int back_ms = ms(tok::motion_volumeNumberBack);
    fx back = back_at_ >= 0 ? back_k(Curve::SmoothStep, back_from_, now - back_at_, back_ms) : kOne;
    if (fade_at_ < 0 || now < fade_at_)
        return back;
    int slow = ms(tok::motion_volumeRestSlow);
    if (now < fade_at_ + slow)
        return fx_lerp(back, tok::motion_volumeRestLevel, progress(now - fade_at_, slow));
    return fx_lerp(tok::motion_volumeRestLevel, 0, progress(now - fade_at_ - slow, ms(tok::motion_volumeRestFast)));
}

fx VolumeHud::scrim_k(int64_t now) const
{
    if (!shown_)
        return 0;
    if (close_at_ >= 0) {
        int64_t e = now - close_at_ + ms(tok::motion_volumeTouchScrimLead);
        return fx_mul(close_scrim_, kOne - curve(Curve::EaseOut, progress(e, ms(tok::motion_volumeTouchScrim))));
    }
    fx in = back_at_ >= 0
                ? back_k(Curve::SmoothStep, scrim_from_, now - back_at_, ms(tok::motion_volumeNumberBack))
                : progress(now - in_at_ + ms(tok::motion_volumeScrimLead), ms(tok::motion_volumeOpen));
    if (fade_at_ < 0)
        return in;
    int64_t out = fade_at_ + ms(tok::motion_volumeRestSlow);
    return now < out ? in : fx_mul(in, kOne - progress(now - out, ms(tok::motion_volumeScrimOut)));
}

fx VolumeHud::number_k(int64_t now) const
{
    if (!shown_)
        return 0;
    int64_t t = held_ && held_at_ >= 0 ? std::min(now, held_at_) : now, h = number_at();
    int fade = ms(tok::motion_volumeNumberFade);
    fx own = t < h ? kOne : kOne - curve(Curve::EaseIn, progress(t - h, fade));
    if (num_cut_ >= 0)
        own = std::min<fx>(own, cut_from_ ? fx_mul(cut_from_, kOne - progress(now - num_cut_, cut_ms()))
                                          : kOne - curve(Curve::EaseIn, progress(now - num_cut_, fade)));
    if (chg_at_ >= 0 && num_from_ < kOne)
        own = std::min<fx>(own, back_k(num_seek_ ? Curve::ExpOut6 : Curve::SmoothStep, num_from_, now - chg_at_,
                                       number_back(num_seek_)));
    return own;
}

fx VolumeHud::seek_k(int64_t now) const
{
    if (seek_in_ < 0)
        return 0;
    int in = ms(tok::motion_seekReadoutIn);
    fx k = progress(now - seek_in_, in);
    if (seek_out_ >= 0)
        k = std::min<fx>(k, kOne - progress(now - seek_out_, in));
    else if (seek_end_ >= 0 && now >= seek_end_ + ms(tok::seekReadoutHold))
        k = std::min<fx>(k, kOne - curve(Curve::EaseIn, progress(now - seek_end_ - ms(tok::seekReadoutHold),
                                                                  ms(tok::motion_volumeNumberFade))));
    return k;
}

VolumeHud::Look VolumeHud::look(int64_t now) const
{
    Look l;
    if (!shown_) {
        l.group = l.number = l.exit = l.text = l.scrim = 0;
        return l;
    }
    fx r = rest(now);
    int64_t e = now - in_at_, lead = ms(tok::motion_volumeGroupLead);
    l.k = at_rest_ ? kOne : curve(Curve::PowOut17, progress(e + lead, ms(tok::motion_volumeGroup)));
    l.size = tok::motion_volumeGroupScale + fx_mul(kOne - tok::motion_volumeGroupScale, l.k);
    int slow = ms(tok::motion_volumeRestSlow);
    if (close_at_ >= 0) {
        l.k = close_k_;
        l.size = close_size_;
    } else if (fade_at_ >= 0 && now >= fade_at_ && now < fade_at_ + slow) {
        l.k = fx_lerp(kOne, tok::motion_volumeCloseSlowK, progress(now - fade_at_, slow));
        l.size = kOne;
    } else if (fade_at_ >= 0 && now >= fade_at_ + slow) {
        fx p = progress(now - fade_at_ - slow, ms(tok::motion_volumeRestFast));
        l.k = fx_lerp(tok::motion_volumeCloseSlowK, tok::motion_volumeCloseK, p);
        l.size = fx_lerp(kOne, tok::motion_volumeCloseSize, p);
    }
    l.group = fx_mul(curve(Curve::CubicOut, progress(e + lead, ms(tok::motion_volumeGroupFade))), r);
    fx num = curve(Curve::PowOut17, progress(e - ms(tok::motion_volumeNumberAt), ms(tok::motion_volumeNumberIn)));
    l.number = fx_mul(fx_mul(num, number_k(now)), r);
    fx exit = curve(Curve::PowOut17, progress(e - ms(tok::motion_volumeExitAt), ms(tok::motion_volumeExitIn)));
    l.exit = fx_mul(exit, r);
    fx text = curve(Curve::EaseOut, progress(e - ms(tok::motion_volumeTextFadeAt), ms(tok::motion_volumeTextFadeIn)));
    l.text = fx_mul(text, r);
    fx slid = curve(Curve::EaseOut, progress(e - ms(tok::motion_volumeTextAt), ms(tok::motion_volumeTextSlide)));
    l.text_dx = fx_mul(tok::motion_volumeTextShift, kOne - slid);
    for (Line& ln : l.line)
        ln = {l.text, l.text_dx};
    if (cross_at_ >= 0) {
        l.cross = true;
        Line in[2], out[2];
        cross_lines(now - cross_at_, in, out);
        for (int i = 0; i < 2; i++) {
            l.line[i] = {fx_mul(in[i].a, l.text), l.text_dx + in[i].dx};
            l.old[i] = {fx_mul(out[i].a, l.text), l.text_dx + out[i].dx};
        }
    }
    l.exit_glow = exit_press_.lit(now);
    l.press = press_k(now);
    l.scrim = scrim_k(now);
    l.seek = fx_mul(seek_k(now), r);
    return l;
}

void VolumeHud::cross_lines(int64_t c, Line* line, Line* old) const
{
    int out = ms(tok::motion_volumeTextOut), at = ms(tok::motion_volumeTextInAt);
    fx gone = progress(c, out), shift = fx_mul(tok::motion_volumeTextOutShift, gone);
    old[0] = {fx_mul(out_from_[0].a, kOne - progress(c, ms(tok::motion_volumeTextOutFade))), out_from_[0].dx - shift};
    old[1] = {fx_mul(out_from_[1].a, kOne - curve(Curve::EaseOut, gone)),
              out_from_[1].dx - fx_mul(shift, tok::motion_volumeTextTitleOut)};
    fx come = c < at ? 0 : progress(c - at, ms(tok::motion_volumeTextIn));
    fx in = c < at ? 0 : progress(c - at, ms(tok::motion_volumeTextInFade));
    fx left = fx_mul(tok::motion_volumeTextInShift, kOne - come);
    line[0] = {in, left};
    line[1] = {in, fx_mul(left, tok::motion_volumeTextTitleIn)};
}

void VolumeHud::drop_touch()
{
    if (tilt_ && up_at_ < 0)
        tilt_ = false;
    held_ = seeking_ = hold_touch_ = false;
    glyph_ = None;
    holding_ = 0;
    glyph_at_ = -1;
    drag_ = Drag::Tap;
    if (own_) {
        own_ = false;
        drop_ = true;
    }
}

void VolumeHud::cancel(int64_t now)
{
    if (!own_)
        return;
    if (press_ != None && press_up_ < 0) {
        press_up_ = now;
        press_end_ = Up::Cancelled;
    }
    tilt_up(now, drag_ == Drag::Tap);
    hold_end(now);
    drop_touch();
    exit_lit_ = false;
    exit_press_.cancel(now, true);
    rest_from(now);
}

void VolumeHud::anchor(int percent)
{
    if (drag_ != Drag::Volume)
        return;
    from_ = to_ = keep_ = percent;
    ay_ = ly_;
}
int VolumeHud::hit(fx x, fx y, fx k, fx size) const
{
    fx r = fx_mul(tok::vol_hit / 2, size), cx = tok::canvasW / 2, ry = kVol.ring_y;
    auto in = [&](fx gx, fx gy, fx h) { return x >= gx - h && x < gx + h && y >= gy - h && y < gy + h; };
    if (in(tok::vol_exitX, tok::vol_exitY, tok::adjustExit / 2))
        return Exit;
    if (find_ && x >= find_left() && y >= tok::vol_numberY - tok::adjustExit / 2 &&
        y < tok::vol_numberY + tok::adjustExit / 2)
        return Find;
    struct Target {
        int hit;
        fx x, y, h;
    };
    const Target parts[] = {{Plus, cx, ry + fx_mul(tok::vol_plusY - ry, k), r},
                          {Minus, cx, ry + fx_mul(tok::vol_minusY - ry, k), r},
                          {Prev, cx - fx_mul(tok::vol_skipX, k), ry, r},
                          {Ring, cx, ry, fx_mul(tok::vol_ring / 2, size)},
                          {Next, cx + fx_mul(tok::vol_skipX, k), ry, r}};
    int best = None;
    int64_t near = 0;
    for (const Target& p : parts)
        if (in(p.x, p.y, p.h)) {
            int64_t d = ((int64_t)x - p.x) * ((int64_t)x - p.x) + ((int64_t)y - p.y) * ((int64_t)y - p.y);
            if (best == None || d < near) {
                best = p.hit;
                near = d;
            }
        }
    return best;
}

VolumeHud::Act VolumeHud::event(const Event& in, int64_t now, int percent, const Pos& at)
{
    Scope scope(Fit::Kept, "vol");
    Event e = scoped(in);
    if (e.kind == Ev::TouchDown) {
        if (!visible(now) || closing(now) || (bottom_band_ && e.y >= canvas_h() - std_u(tok::gesture_bottom)))
            return Act::Pass;
        Look lk = look(now);
        if (fade_at_ >= 0 && now >= fade_at_)
            revive(now);
        own_ = held_ = true;
        drop_ = seeking_ = false;
        fade_at_ = -1;
        drag_ = Drag::Tap;
        hit_ = at_rest_ ? hit(e.x, e.y) : hit(e.x, e.y, lk.k, lk.size);
        at_rest_ = true;
        press_ = hit_ == Exit || hit_ == Find ? None : hit_;
        press_up_ = -1;
        press_end_ = Up::Held;
        glyph_ = hit_ == Prev || hit_ == Next ? hit_ : None;
        glyph_at_ = glyph_ != None ? now : -1;
        held_at_ = glyph_ != None ? -1 : now;
        holding_ = 0;
        hold_touch_ = false;
        exit_lit_ = hit_ == Exit || hit_ == Find;
        if (exit_lit_) {
            word_ = hit_;
            exit_press_.down(now);
        }
        row_ = e.y >= tok::vol_ringY - tok::vol_hit / 2 && e.y < tok::vol_ringY + tok::vol_hit / 2;
        x0_ = e.x;
        y0_ = ly_ = e.y;
        if (press_ != None) {
            tilt_in(now, true);
            tilt_at(e.x, e.y);
        }
        return Act::Draw;
    }
    if (!own_)
        return Act::None;
    if (e.kind == Ev::TouchMove && hold_touch_) {
        if (tilt_)
            tilt_at(e.x, e.y);
        bool far = std::max(std::abs(e.x - drawn_tx_), std::abs(e.y - drawn_ty_)) >= fx_int(1);
        plate_moved_ = tilt_ && far && corners_moved();
        int g = glyph_hit(e.x, e.y), was = holding_, from = glyph_, lit = press_up_ < 0 ? press_ : None;
        if (holding_ && g != (holding_ > 0 ? Next : Prev)) {
            holding_ = 0;
            press_up_ = now;
            press_end_ = Up::Cancelled;
        }
        if (!holding_ && g != glyph_) {
            glyph_ = g;
            glyph_at_ = g != None ? now : -1;
            if (g != None) {
                press_ = g;
                press_up_ = -1;
                press_end_ = Up::Held;
            }
        }
        if (was && !holding_)
            return Act::SeekEnd;
        return plate_moved_ || glyph_ != from || (press_up_ < 0 ? press_ : None) != lit ? Act::Draw : Act::None;
    }
    if (e.kind == Ev::TouchMove) {
        if (glyph_ != None && !touch_tap(x0_, y0_, e.x, e.y)) {
            glyph_ = None;
            glyph_at_ = -1;
            held_at_ = now;
        }
        bool slid = seeking_;
        Act a = slide(e, percent, at);
        if (seeking_ && !slid && !seek_dir_ && seek_in_ >= 0 && seek_out_ < 0)
            seek_out_ = now;
        if (drag_ != Drag::Tap && (!tilt_ || up_at_ >= 0))
            tilt_in(now, false);
        if (tilt_ && up_at_ < 0)
            tilt_at(e.x, e.y);
        bool far = std::max(std::abs(e.x - drawn_tx_), std::abs(e.y - drawn_ty_)) >= fx_int(1);
        plate_moved_ = tilt_ && up_at_ < 0 && far && corners_moved();
        bool lit = exit_lit_, pressed = press_ != None && press_up_ < 0;
        exit_lit_ = lit && drag_ == Drag::Tap;
        if (lit && !exit_lit_)
            exit_press_.slop_cancel(now, true);
        if (pressed && drag_ != Drag::Tap) {
            press_up_ = now;
            press_end_ = Up::Cancelled;
        }
        return a == Act::None && (plate_moved_ || lit != exit_lit_ || (pressed && press_up_ >= 0)) ? Act::Draw : a;
    }
    if (e.kind != Ev::TouchUp)
        return Act::None;
    if (hold_touch_) {
        bool was = holding_ != 0;
        tilt_up(now, touch_tap(x0_, y0_, e.x, e.y));
        hold_end(now);
        if (press_ != None && press_up_ < 0) {
            press_up_ = now;
            press_end_ = Up::Cancelled;
        }
        own_ = held_ = hold_touch_ = false;
        holding_ = 0;
        glyph_ = None;
        glyph_at_ = -1;
        rest_from(now);
        return was ? Act::SeekEnd : Act::Draw;
    }
    glyph_ = None;
    glyph_at_ = -1;
    bool tap = drag_ == Drag::Tap && touch_tap(x0_, y0_, e.x, e.y);
    tilt_up(now, tap);
    hold_end(now);
    if (press_ != None && press_up_ < 0) {
        press_up_ = now;
        press_end_ = tap ? Up::Acted : Up::Idle;
    }
    own_ = held_ = false;
    rest_from(now);
    Drag d = drag_;
    drag_ = Drag::Tap;
    if (d == Drag::Seek) {
        seeking_ = false;
        return Act::Seek;
    }
    if (!tap) {
        if (exit_lit_)
            exit_press_.slop_cancel(now, true);
        exit_lit_ = false;
        return Act::None;
    }
    switch (hit_) {
    case Plus:
        return Act::Plus;
    case Minus:
        return Act::Minus;
    case Prev:
        return Act::Prev;
    case Ring:
        return Act::Ring;
    case Next:
        return Act::Next;
    case Find:
        exit_press_.reset();
        hide(now);
        return Act::Find;
    default:
        exit_press_.reset();
        hide(now);
        return Act::None;
    }
}

int VolumeHud::glyph_hit(fx x, fx y) const
{
    int h = hit(x, y);
    return h == Prev || h == Next ? h : None;
}

int VolumeHud::hold_due(int64_t now)
{
    if (!own_ || holding_ || glyph_ == None || glyph_at_ < 0 || drag_ != Drag::Tap ||
        now < glyph_at_ + ms(tok::seekHoldMs))
        return 0;
    holding_ = glyph_ == Next ? 1 : -1;
    hold_touch_ = true;
    glyph_at_ = -1;
    return holding_;
}

void VolumeHud::seek_text_set(int64_t pos)
{
    int64_t t = std::clamp<int64_t>(pos, 0, std::max<int64_t>(0, seek_dur_));
    seek_left_ = seek_text(t, seek_dur_);
    seek_right_ = "-" + seek_text(seek_dur_ - t, seek_dur_);
}

void VolumeHud::seek_show(int dir, int64_t pos, int64_t dur, int64_t now, bool opened)
{
    if (dir == seek_dir_ && pos == seek_pos_ && dur == seek_dur_)
        return;
    if (!seek_dir_) {
        seek_in_ = now - (int64_t)seek_k(now) * ms(tok::motion_seekReadoutIn) / kOne;
        fx k = number_k(now);
        if (opened) {
            cut_from_ = 0;
            num_cut_ = now - ms(tok::motion_volumeNumberFade);
        } else if (k >= kOne || (chg_at_ >= 0 && num_from_ < kOne && now < chg_at_ + number_back(num_seek_))) {
            double at = std::sqrt((double)(kOne - k) / kOne);
            cut_from_ = at < (double)tok::seekNumberJoin / kOne ? k : 0;
            num_cut_ = cut_from_ ? now : now - std::lround(ms(tok::motion_volumeNumberFade) * at);
        }
        if (held_at_ >= 0) {
            num_shift_ += now - held_at_;
            held_at_ = -1;
        }
        seeking_ = false;
    }
    seek_dir_ = dir;
    seek_end_ = seek_out_ = -1;
    seek_dur_ = dur;
    seek_pos_ = pos;
    seek_text_set(pos);
}

void VolumeHud::seek_final(int64_t now)
{
    if (!seek_dir_)
        return;
    seek_dir_ = 0;
    seek_end_ = now;
}

void VolumeHud::seek_drop(int64_t now)
{
    if (!seek_dir_)
        return;
    seek_dir_ = 0;
    if (seek_in_ >= 0 && seek_out_ < 0)
        seek_out_ = now;
}

bool VolumeHud::seek_count(int64_t pos)
{
    std::string l = seek_left_, r = seek_right_;
    seek_text_set(pos);
    return l != seek_left_ || r != seek_right_;
}

void VolumeHud::key_hold(bool on, int64_t now)
{
    if (on == key_held_)
        return;
    key_held_ = on;
    if (on) {
        if (fade_at_ >= 0 && now >= fade_at_)
            revive(now);
        fade_at_ = -1;
    } else {
        rest_from(now);
    }
}

VolumeHud::Act VolumeHud::slide(const Event& e, int percent, const Pos& at)
{
    fx was = ly_;
    ly_ = e.y;
    if (drag_ == Drag::Tap) {
        if (touch_tap(x0_, y0_, e.x, e.y))
            return Act::None;
        ax_ = e.x;
        ay_ = e.y;
        from_ = to_ = keep_ = percent;
        if (axis_of((int64_t)e.x - x0_, (int64_t)e.y - y0_) == Axis::Vertical) {
            drag_ = Drag::Volume;
            return Act::None;
        }
        drag_ = row_ && at.on ? Drag::Seek : Drag::Off;
        if (drag_ == Drag::Off)
            return Act::None;
        at_ = at;
        at_.ms = std::clamp<int64_t>(at.ms, 0, at.dur);
        seek_to_ = at_.ms;
        seeking_ = true;
        readout_ = seek_text(seek_to_, at_.dur);
        return Act::Draw;
    }
    if (drag_ == Drag::Volume) {
        if (percent != keep_) {
            from_ = to_ = keep_ = percent;
            ay_ = was;
            return Act::None;
        }
        int64_t stride = tok::vol_slideStride, d = ((int64_t)ay_ - e.y) * step_;
        int n = std::clamp(from_ + (int)((d + (d < 0 ? -stride : stride) / 2) / stride), 0, 100);
        if (n == to_)
            return Act::None;
        to_ = n;
        return Act::Volume;
    }
    if (drag_ != Drag::Seek)
        return Act::None;
    int64_t w = 2 * (int64_t)tok::overlayGlyphOffset;
    seek_to_ = std::clamp<int64_t>(at_.ms + ((int64_t)e.x - ax_) * at_.dur / w, 0, at_.dur);
    std::string s = seek_text(seek_to_, at_.dur);
    if (s == readout_)
        return Act::None;
    readout_ = s;
    return Act::Draw;
}


void VolumeHud::tilt_at(fx x, fx y)
{
    TiltPose p = plate_pose((double)(x - canvas_w() / 2), (double)(y - canvas_h() / 2), tok::vol_tiltReach,
                            tok::vol_tilt / 65536.0);
    rx_ = p.rx;
    ry_ = p.ry;
    tx_ = x;
    ty_ = y;
}

void VolumeHud::tilt_in(int64_t now, bool snap)
{
    tilt_from_ = snap ? kOne : tilt_k(now);
    frx_ = rx_;
    fry_ = ry_;
    tilt_ = true;
    up_at_ = -1;
    tilt_down_ = now;
    in_from_ = -1;
}

void VolumeHud::tilt_up(int64_t now, bool tap)
{
    if (!tilt_ || up_at_ >= 0)
        return;
    fx k = tilt_k(now);
    if (tilt_from_ > 0 && tilt_from_ < kOne) {
        double rx, ry;
        pose_at(k, rx, ry);
        rx_ = rx * 65536.0 / k;
        ry_ = ry * 65536.0 / k;
    }
    tilt_from_ = 0;
    tilt_lift_ = k;
    up_at_ = now;
    up_from_ = -1;
    tilt_tap_ = tap;
}

void VolumeHud::pose_at(fx k, double& rx, double& ry) const
{
    double q = k / 65536.0;
    if (tilt_from_ <= 0 || tilt_from_ >= kOne) {
        rx = rx_ * q;
        ry = ry_ * q;
        return;
    }
    double k0 = tilt_from_ / 65536.0, e = (q - k0) / (1 - k0);
    rx = frx_ * k0 * (1 - e) + rx_ * e;
    ry = fry_ * k0 * (1 - e) + ry_ * e;
}

fx VolumeHud::tilt_k(int64_t now) const
{
    if (!tilt_)
        return 0;
    if (up_at_ < 0)
        return fx_lerp(tilt_from_, kOne,
                       curve(Curve::EaseOut, progress(now - (in_from_ >= 0 ? in_from_ : tilt_down_) +
                                                          ms(tok::motion_volumeTiltInLead),
                                                      ms(tok::motion_volumeTiltIn))));
    int64_t from = up_from_ >= 0 ? up_from_ : up_at_;
    fx k = fx_mul(tilt_lift_, kOne - progress(now - from - tilt_hold(), ms(tok::motion_volumeTiltReturn)));
    return tilt_tap_ ? fx_mul(k, tok::motion_volumeTiltTapLevel) : k;
}

void VolumeHud::tilt_frame(int64_t now)
{
    if (tilt_ && up_at_ >= 0 && up_from_ < 0)
        up_from_ = std::max(up_at_, now - tilt_hold());
    if (tilt_ && up_at_ < 0 && in_from_ < 0)
        in_from_ = now;
}

void VolumeHud::tilt(int64_t now, double& rx, double& ry, double& depth) const
{
    pose_at(tilt_k(now), rx, ry);
    depth = 0;
}

double VolumeHud::eye_px()
{
    Scope scope(Fit::Kept, "vol");
    return to_px(fx_mul(tok::motion_volumeTiltEye, tok::canvasW)) / 65536.0;
}

void VolumeHud::plate(fx k, double* h) const
{
    Scope scope(Fit::Kept, "vol");
    double rx, ry;
    pose_at(k, rx, ry);
    tilt_matrix({rx, ry, 0}, 1, kPortraitW / 2.0, kPortraitH / 2.0, eye_px(), h);
}

Rect VolumeHud::box(int i) const
{
    switch (i) {
    case BExit:
        return part_[PExit].r;
    case BFind:
        return find_ ? part_[PFind].r : Rect{};
    case BNumber:
        return seek_in_ >= 0 ? part_[PNumber].r.unite(part_[PSeek].r) : part_[PNumber].r;
    case BPlus:
        return part_[PPlus].r;
    case BRow: {
        Rect r = part_[PPrev].r.unite(part_[PNext].r).unite(part_[PRing].r).unite(part_[playing_ ? PPause : PPlay].r);
        return seeking_ ? r.unite(part_[PReadout].r) : r;
    }
    case BMinus:
        return part_[PMinus].r;
    case BLabel:
        return part_[PLabel].r;
    case BArtist:
        return part_[PArtist].r;
    case BTitle:
        return part_[PTitle].r;
    default:
        return {};
    }
}

void VolumeHud::corners(const double* h, int* out) const
{
    const double flat[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (int i = 0; i < kBoxes; i++) {
        Rect r = box(i);
        const double* m = i == BExit || i == BFind || i == BNumber || i == BArtist || i == BTitle ? flat : h;
        int j = i * 8;
        for (int y : {r.y0, r.y1})
            for (int x : {r.x0, r.x1}) {
                double w = m[6] * x + m[7] * y + m[8];
                out[j++] = (int)std::lround((m[0] * x + m[1] * y + m[2]) / w);
                out[j++] = (int)std::lround((m[3] * x + m[4] * y + m[5]) / w);
            }
    }
}

bool VolumeHud::corners_moved() const
{
    double h[9];
    plate(kOne, h);
    int c[kBoxes * 8];
    corners(h, c);
    return !std::equal(c, c + kBoxes * 8, corner_);
}

int64_t VolumeHud::wake_at(int64_t now) const
{
    int64_t hold = tilt_hold(), w = -1;
    int64_t r = tilt_ && up_at_ >= 0 ? up_at_ + hold : -1;
    int64_t fast = fade_at_ >= 0 ? fade_at_ + ms(tok::motion_volumeRestSlow) : -1;
    int64_t gone = fade_at_ >= 0 ? fast + ms(tok::motion_volumeScrimOut) : -1;
    int64_t cross = cross_at_ >= 0 ? cross_at_ + cross_ms() : -1;
    int64_t glyph = own_ && glyph_at_ >= 0 ? glyph_at_ + ms(tok::seekHoldMs) : -1;
    int64_t linger = seek_end_ >= 0 ? seek_end_ + ms(tok::seekReadoutHold) : -1;
    for (int64_t c : {r, end_at(), shown_ && !held_ ? number_at() : -1, fade_at_, fast, gone, cross, press_end(),
                      exit_press_.due(now), glyph, linger})
        if (c > now && (w <= now || c < w))
            w = c;
    return w;
}

#ifndef FD_ALSA
void VolumeHud::shot_seek(int64_t to, int64_t dur)
{
    seeking_ = true;
    seek_to_ = to;
    readout_ = seek_text(to, dur);
}

void VolumeHud::shot_tilt(double rx, double ry)
{
    tilt_ = true;
    up_at_ = -1;
    tilt_from_ = kOne;
    rx_ = rx;
    ry_ = ry;
}
#endif

fx VolumeHud::opacity(int64_t now) const
{
    Scope scope(Fit::Kept, "vol");
    return look(now).group;
}

void VolumeHud::look_key(const Look& l, int* out) const
{
    const int key[kLookKey] = {alpha256(l.group),
                               alpha256(l.number),
                               alpha256(l.exit),
                               alpha256(l.text),
                               alpha256(l.scrim),
                               (int)(l.k >> 6),
                               (int)(l.size >> 6),
                               fx_round(to_px(l.text_dx)),
                               alpha256(l.line[0].a),
                               fx_round(to_px(l.line[0].dx)),
                               alpha256(l.line[1].a),
                               fx_round(to_px(l.line[1].dx)),
                               l.cross ? alpha256(l.old[0].a) : 0,
                               l.cross ? fx_round(to_px(l.old[0].dx)) : 0,
                               l.cross ? alpha256(l.old[1].a) : 0,
                               l.cross ? fx_round(to_px(l.old[1].dx)) : 0,
                               find_,
                               alpha256(l.exit_glow),
                               alpha256(l.press),
                               alpha256(l.seek)};
    std::copy(key, key + kLookKey, out);
}

bool VolumeHud::moving(int64_t now) const
{
    Scope scope(Fit::Kept, "vol");
    if (!shown_)
        return false;
    int key[kLookKey];
    look_key(look(now), key);
    int64_t out = ms(tok::motion_volumeRestSlow) +
                  std::max(ms(tok::motion_volumeRestFast), ms(tok::motion_volumeScrimOut)),
            back = ms(tok::motion_volumeNumberBack);
    bool legs = (close_at_ >= 0 && now < close_at_ + close_ms()) ||
                (fade_at_ >= 0 && now >= fade_at_ && now < fade_at_ + out) ||
                (!held_ && now >= number_at() && now < number_at() + ms(tok::motion_volumeNumberFade)) ||
                (chg_at_ >= 0 && num_from_ < kOne && now < chg_at_ + number_back(num_seek_)) ||
                (back_at_ >= 0 && now < back_at_ + back) || (press_end_ == Up::Cancelled && now < press_end()) ||
                (num_cut_ >= 0 && now < num_cut_ + cut_ms()) ||
                (seek_in_ >= 0 && seek_k(now) > 0 &&
                 (now < seek_in_ + ms(tok::motion_seekReadoutIn) ||
                  (seek_out_ >= 0 && now < seek_out_ + ms(tok::motion_seekReadoutIn)) ||
                  (seek_end_ >= 0 && now >= seek_end_ + ms(tok::seekReadoutHold))));
    return now < end_at() || legs || !std::equal(key, key + kLookKey, drawn_look_) || !exit_press_.g.done(now) ||
           (cross_at_ >= 0 && now < cross_at_ + cross_ms()) || tilt_k(now) != drawn_k_ ||
           (tilt_ && up_at_ >= 0 && now >= up_at_ + tilt_hold() && drawn_k_ != 0) ||
           (tilt_ && up_at_ < 0 && drawn_k_ != kOne);
}

fx VolumeHud::press_k(int64_t now) const
{
    if (press_ == None)
        return 0;
    if (press_up_ < 0)
        return kOne;
    switch (press_end_) {
    case Up::Acted:
    case Up::Idle:
        return now < press_end() ? kOne : 0;
    case Up::Cancelled:
        return kOne - progress(now - press_up_, ms(tok::motion_volumePressOff));
    default:
        return kOne;
    }
}

int64_t VolumeHud::press_end() const
{
    if (press_ == None || press_up_ < 0)
        return -1;
    return press_up_ + ms(press_end_ == Up::Idle    ? tok::motion_touchReturnDelay
                          : press_end_ == Up::Acted ? tok::motion_volumeTiltTapHold
                                                    : tok::motion_volumePressOff);
}

template <class D> void VolumeHud::build_part(int i, Rect r, D draw)
{
    PartBuf& p = part_[i];
    int w = std::max(0, r.x1 - r.x0), h = std::max(0, r.y1 - r.y0);
    if (!w || !h)
        w = h = 0;
    p.w = w;
    p.h = h;
    p.r = w ? r : Rect{};
    p.cov.assign((size_t)w * h, 0);
    p.ver = ++ver_seq_;
    p.owed = false;
    builds_++;
    if (!w)
        return;
    Buffer px(w, h);
    Canvas c(px.surface(), p.cov.data());
    draw(c);
}

void VolumeHud::build_glyph(int i, const Coverage& cv, int cx, int cy)
{
    Rect r = cover_box(cv, cx, cy).intersect(kScreen);
    build_part(i, r, [&](Canvas& c) { draw_centered(c, cv, cx - r.x0, cy - r.y0, kWhite, 256); });
}

void VolumeHud::build_text(int i, Fonts& f, const TextStyle& st, const std::string& s, int x64, int base, Rect keep)
{
    Rect r = s.empty() ? Rect{} : ink_box(f, st, s, x64, base).intersect(keep);
    bool owed = false;
    uint32_t asked = f.owed_epoch(), misses = f.fallback_misses();
    build_part(i, r, [&](Canvas& c) { owed = !f.draw(c, st, s.c_str(), x64 - r.x0 * 64, base - r.y0, kWhite, 256); });
    part_[i].owed = owed || f.owed_epoch() != asked || f.fallback_misses() != misses;
}

void VolumeHud::build_glow_word(int i, Fonts& f, const char* word, int x64, int base)
{
    TextStyle es = role::volExit.style();
    int grow = px(tok::pressGlow + tok::pressGlowDilate) + 2;
    Rect r = ink_box(f, es, word, x64, base).grow(grow).intersect(kScreen);
    bool owed = false;
    uint32_t misses = f.fallback_misses();
    build_part(i, r, [&](Canvas& c) {
        PressGlow pg;
        pg.follow(0, kOne, true);
        owed = !pg.draw(c, f, {{es, word, x64 - r.x0 * 64, base - r.y0}}, 1, c.clip(), {}, ms(tok::motion_pressGlow));
    });
    part_[i].owed = owed || f.fallback_misses() != misses;
}

void VolumeHud::line_bases(Fonts& f, int& artist, int& title)
{
    artist = text_top(f) + cap_mid(hud_artist().style().px);
    title = artist + px(tok::vol_textPitch);
}

void VolumeHud::place_lines(Fonts& f, int& artist, int& title, int& tpx, Shrink& s, bool& owed) const
{
    TextStyle as = hud_artist().style(), ts = hud_title().style();
    int w = px(tok::canvasW - tok::edge + tok::motion_volumeTextOutShift), x0 = px(tok::vol_textX), x1 = text_right();
    Buffer buf(w, 0);
    std::vector<uint8_t> am, tm;
    std::vector<int> abot(w), ttop(w);
    int au, ah, a0, a1, it, ib, g = px(tok::vol_textClear) - s.down;
    bool late = false;
    owed = !line_ink(f, as, artist_line_, buf, am, au, ah);
    Surface av = cov_view(w, ah);
    ink_rows_in(am, av, x0, x1, a0, a1);
    f.ink_rows(as, artist_line_.c_str(), it, ib);
    auto place = [&](const TextStyle& st) {
        int tu, th;
        late = !line_ink(f, st, title_line_, buf, tm, tu, th);
        Surface tv = cov_view(w, th);
        int t0, t1, low = -1;
        ink_rows_in(tm, tv, x0, x1, t0, t1);
        for (int y = th - 1; low < 0 && y >= 0; y--)
            for (int x = 0; x < w; x++)
                if (tm[tv.index(x, y)]) {
                    low = y;
                    break;
                }
        std::fill(abot.begin(), abot.end(), -1);
        std::fill(ttop.begin(), ttop.end(), -1);
        for (int x = x0; x < x1; x++) {
            for (int y = ah - 1; y >= 0; y--)
                if (am[av.index(x, y)]) {
                    for (int u = std::max(x0, x - g); u <= std::min(x1 - 1, x + g); u++)
                        abot[u] = std::max(abot[u], y);
                    break;
                }
            for (int y = 0; y < th; y++)
                if (tm[tv.index(x, y)]) {
                    ttop[x] = y;
                    break;
                }
        }
        auto shared = [&](int d) {
            if (a0 < 0 || t0 < 0)
                return false;
            for (int y = a0; y <= a1; y++) {
                int ty = y - au + tu - d;
                if (ty >= t0 && ty <= t1)
                    for (int x = x0; x < x1; x++)
                        if (am[av.index(x, y)] && tm[tv.index(x, ty)])
                            return true;
            }
            return false;
        };
        auto clear = [&](int d) {
            if (!g)
                return !shared(d);
            for (int x = x0; x < x1; x++)
                if (ttop[x] >= 0 && abot[x] >= 0 && ttop[x] - tu + d <= abot[x] - au + g)
                    return false;
            return true;
        };
        line_bases(f, artist, title);
        int d = title - artist;
        if (st.px != ts.px || shared(d))
            while (!clear(d))
                d++;
        int drop = low < 0 ? 0 : low - tu + 1, need = low < 0 ? 0 : std::max(0, artist + d + drop - kPortraitH);
        int room = std::max(0, artist + it - part_[PLabel].r.y1 - g);
        if (need <= room) {
            artist -= need;
            title = artist + d;
            return true;
        }
        artist -= room;
        for (int e = 1; e < d && artist + e + drop <= kPortraitH; e++)
            if ((a0 < 0 || (e + t0 - tu > a0 - au && e + t1 - tu > a1 - au)) && clear(e)) {
                title = artist + e;
                return true;
            }
        title = artist + d;
        return false;
    };
    tpx = ts.px;
    if (place(ts) || owed || late) {
        owed = owed || late;
        return;
    }
    TextStyle ss = ts;
    int good, bad, wa = artist, wt = title;
    bool proven = false;
    for (int top = ts.px;; top = ts.px + 1) {
        int lo = std::min(ts.px, fx_round(tok::minTextPx)), hi = ts.px, base, under;
        line_bases(f, base, under);
        int room = std::max(0, base + it - part_[PLabel].r.y1 - g);
        while (hi - lo > 1) {
            int tt, tb;
            ss.px = (lo + hi) / 2;
            f.ink_rows(ss, title_line_.c_str(), tt, tb);
            int over = base + std::max(px(tok::vol_textPitch), ib - tt + g) + tb - kPortraitH;
            if (over <= room)
                lo = ss.px;
            else
                hi = ss.px;
        }
        good = std::max(lo, s.ok), bad = s.cut > good && s.cut < top ? s.cut : top;
        ss.px = good;
        bool whole = place(ss);
        if (late)
            break;
        if (!whole) {
            if (!g)
                break;
            g--;
            s.down++;
            s.cut = 0;
            continue;
        }
        proven = true;
        wa = artist, wt = title;
        while (bad - good > 1) {
            ss.px = (good + bad) / 2;
            whole = place(ss);
            if (late)
                break;
            if (whole) {
                good = ss.px;
                wa = artist, wt = title;
            } else {
                bad = ss.px;
            }
        }
        break;
    }
    if (proven) {
        artist = wa;
        title = wt;
        s.ok = good;
    }
    owed = owed || late;
    tpx = good;
    s.cut = bad;
}

void VolumeHud::build_line(int i, Fonts& f, const std::string& s)
{
    bool artist = i == PArtist;
    Rect keep{0, 0, text_right() + px(tok::motion_volumeTextOutShift), kPortraitH};
    TextStyle st = (artist ? hud_artist() : hud_title()).style();
    if (!artist)
        st.px = title_px_;
    build_text(i, f, st, artist ? artist_line_ : title_line_, to64(tok::vol_textX), artist ? artist_base_ : title_base_,
               keep);
    (artist ? part_artist_ : part_title_) = s;
}

void VolumeHud::build_value(int i, Fonts& f, int value)
{
    std::string num = blank_ ? std::string() : number_text(value);
    TextStyle ns = number_style(f, num);
    int x64, base;
    number_place(f, ns, num, x64, base);
    build_text(i, f, ns, num, x64, base, kScreen);
    part_[i].value = value;
}

void VolumeHud::near_values(int percent, int* out) const
{
    const int k[4] = {-1, 1, -2, 2};
    for (int i = 0; i < 4; i++)
        out[i] = near_[i] < 0 ? std::clamp(percent + k[i] * step_, 0, 100) : near_[i];
}

bool VolumeHud::numbers(Fonts& f, bool spare, bool& owed)
{
    auto ready = [&](int i, int v) { return part_[i].value == v && !part_[i].owed; };
    constexpr int kSlots[] = {PNumber, PNumLo, PNumHi, PNumLo2, PNumHi2};
    int want[5] = {percent_}, n = spare ? 5 : 1;
    near_values(percent_, want + 1);
    for (int s = 0; s < n; s++)
        for (int o = 0; o < 5 && !ready(kSlots[s], want[s]); o++)
            if (o != s && ready(kSlots[o], want[s]) && (o > s || !ready(kSlots[o], want[o]))) {
                std::swap(part_[kSlots[s]], part_[kSlots[o]]);
                part_[kSlots[s]].ver = ++ver_seq_;
                part_[kSlots[o]].ver = ++ver_seq_;
            }
    bool built = false;
    owed = false;
    for (int s = 0; s < n; s++)
        if (!ready(kSlots[s], want[s])) {
            build_value(kSlots[s], f, want[s]);
            built = true;
            owed = owed || part_[kSlots[s]].owed;
        }
    return built;
}

void VolumeHud::build_readout(Fonts& f)
{
    TextStyle rs = role::overlayNumber.style();
    int rb = px(tok::vol_ringY) + fx_round(fx_mul(fx_int(rs.px), tok::adjustNumberDrop));
    build_text(PReadout, f, rs, readout_, kPortraitW / 2 * 64 - f.width64(rs, readout_.c_str()) / 2, rb, kScreen);
    part_readout_ = readout_;
}

void VolumeHud::build_seek(Fonts& f)
{
    TextStyle rs = role::volSeek.style();
    int base = px(tok::vol_plusY + tok::vol_seekDrop) + cap_mid(rs.px);
    int ll, lr, rl, rr;
    f.ink64(rs, seek_left_.c_str(), ll, lr);
    f.ink64(rs, seek_right_.c_str(), rl, rr);
    int lx = to64(tok::vol_seekX) - ll, rx = to64(tok::canvasW - tok::vol_seekRight) - rr;
    Rect r = ink_box(f, rs, seek_left_, lx, base).unite(ink_box(f, rs, seek_right_, rx, base)).intersect(kScreen);
    bool owed = false;
    build_part(PSeek, r, [&](Canvas& c) {
        owed = !f.draw(c, rs, seek_left_.c_str(), lx - r.x0 * 64, base - r.y0, kWhite, 256);
        owed = !f.draw(c, rs, seek_right_.c_str(), rx - r.x0 * 64, base - r.y0, kWhite, 256) || owed;
    });
    part_[PSeek].owed = owed;
    part_seek_l_ = seek_left_;
    part_seek_r_ = seek_right_;
}

void VolumeHud::build_plate(GlyphCache& g, int k)
{
    int cx = kPortraitW / 2, ry = px(tok::vol_ringY);
    int spx = px(tok::vol_skip), gx = px(tok::vol_skipX), rpx = px(tok::vol_ring), stroke = px(tok::vol_ringStroke);
    int d = rpx - 2 * stroke;
    switch (k) {
    case 0:
        build_glyph(PPlus, g.glyph("plus", px(tok::vol_plus)), cx, px(tok::vol_plusY));
        break;
    case 1:
        build_glyph(PMinus, g.glyph("minus", px(tok::vol_minus)), cx, px(tok::vol_minusY));
        break;
    case 2:
        build_glyph(PPrev, g.glyph("skipPrevious", spx), cx - gx, ry);
        break;
    case 3:
        build_glyph(PNext, g.glyph("skipNext", spx), cx + gx, ry);
        break;
    case 4:
        build_glyph(PRing, g.ring(rpx, stroke), cx, ry);
        break;
    case 5:
        build_glyph(PPlay, g.glyph("play", play_px()), cx, ry);
        break;
    case 6:
        build_glyph(PPause, g.glyph("pauseWide", pause_px()), cx, ry);
        break;
    default:
        build_glyph(PDisc, g.ring(d, d / 2), cx, ry);
        break;
    }
}

void VolumeHud::build_glow(GlyphCache& g, int k)
{
    int cx = kPortraitW / 2, ry = px(tok::vol_ringY);
    int spx = px(tok::vol_skip), gx = px(tok::vol_skipX), rpx = px(tok::vol_ring), stroke = px(tok::vol_ringStroke);
    int skip = px(tok::vol_glowSkip);
    Coverage glow;
    switch (k) {
    case 0:
        glow_coverage(g.glyph("skipPrevious", spx), skip, glow);
        build_glyph(PGlowPrev, glow, cx - gx, ry);
        break;
    case 1:
        glow_coverage(g.ring(rpx, stroke), px(tok::vol_glowRing), glow, rpx / 2);
        build_glyph(PGlowRing, glow, cx, ry);
        break;
    case 2:
        glow_coverage(g.glyph("skipNext", spx), skip, glow);
        build_glyph(PGlowNext, glow, cx + gx, ry);
        break;
    case 3:
        glow_coverage(g.glyph("plus", px(tok::vol_plus)), skip, glow);
        build_glyph(PGlowPlus, glow, cx, px(tok::vol_plusY));
        break;
    default:
        glow_coverage(g.glyph("minus", px(tok::vol_minus)), skip, glow);
        build_glyph(PGlowMinus, glow, cx, px(tok::vol_minusY));
        break;
    }
}

bool VolumeHud::build(Fonts& f, GlyphCache& g, bool spare, int groups)
{
    Scope scope(Fit::Kept, "vol");
    static constexpr const char* kIcons[] = {"plate-plus", "plate-minus", "plate-prev", "plate-next",
                                             "plate-ring", "plate-play", "plate-pause", "plate-disc"};
    static constexpr const char* kGlows[] = {"glow-prev", "glow-ring", "glow-next", "glow-plus", "glow-minus"};
    static_assert(std::size(kIcons) == kPlateIcons && std::size(kGlows) == kPlateSteps - kPlateIcons);
    bool lap = groups >= 0 && log_info_on();
    prof::Use u0 = lap ? prof::use_now() : prof::Use{};
    int64_t w0 = lap ? prof::mono_ns() : 0;
    auto done = [&](const char* what, bool owed) {
        if (lap) {
            prof::Use u = prof::use_now();
            int64_t w = prof::mono_ns();
            log_info("funeos: vol-prep %s wall %.2f cpu %.2f minflt %ld majflt %ld%s\n", what, (w - w0) / 1e6,
                     (u.cpu - u0.cpu) / 1e6, u.minflt - u0.minflt, u.majflt - u0.majflt, owed ? " owed" : "");
            u0 = u;
            w0 = w;
        }
        return !owed && groups > 0 && --groups == 0;
    };
    int cx = kPortraitW / 2;
    while (plate_ < kPlateIcons) {
        int k = plate_++;
        build_plate(g, k);
        if (done(kIcons[k], false))
            return true;
    }
    while (plate_ < kPlateSteps) {
        int k = plate_++ - kPlateIcons;
        build_glow(g, k);
        if (done(kGlows[k], false))
            return true;
    }
    bool lw = false;
    if (!part_[PLabel].ver || part_[PLabel].owed) {
        int base;
        TextStyle ls = label_style(base);
        label_px_ = ls.px;
        build_text(PLabel, f, ls, "volume", cx * 64 - f.width64(ls, "volume") / 2, base, kScreen);
        lw = true;
    }
    auto owes = [this](int i) { return !part_[i].ver || part_[i].owed; };
    TextStyle es = role::volExit.style();
    int ex64, ebase;
    if (owes(PExit)) {
        exit_place(f, es, ex64, ebase);
        build_text(PExit, f, es, "exit", ex64, ebase, kScreen);
        lw = true;
    }
    if (kFindWord && owes(PFind)) {
        find_place(f, es, ex64, ebase);
        build_text(PFind, f, es, "lyrics", ex64, ebase, kScreen);
        lw = true;
    }
    if (owes(PExitGlow) || glow_word_ != word_) {
        bool lyrics = word_ == Find;
        if (lyrics)
            find_place(f, es, ex64, ebase);
        else
            exit_place(f, es, ex64, ebase);
        build_glow_word(PExitGlow, f, lyrics ? "lyrics" : "exit", ex64, ebase);
        glow_word_ = word_;
        lw = true;
    }
    if (lw && done("label", part_[PLabel].owed || !words_ready()))
        return true;
    bool nowed = false;
    if (numbers(f, spare, nowed) && done("numbers", nowed))
        return true;
    if (seeking_ && (part_readout_ != readout_ || part_[PReadout].owed))
        build_readout(f);
    if (seek_in_ >= 0 && (part_seek_l_ != seek_left_ || part_seek_r_ != seek_right_ || part_[PSeek].owed))
        build_seek(f);
    if (cross_swap_) {
        std::swap(part_[POldArtist], part_[PArtist]);
        std::swap(part_[POldTitle], part_[PTitle]);
        for (int i : {PArtist, PTitle, POldArtist, POldTitle})
            part_[i].ver = ++ver_seq_;
        part_artist_.clear();
        part_title_.clear();
        cross_swap_ = false;
    }
    return build_lines(f) && done("lines", part_[PArtist].owed || part_[PTitle].owed || !lift_set_);
}

bool VolumeHud::build_lines(Fonts& f)
{
    bool moved = false, ready = f.faces_ready(), work = false;
    bool fresh = title_ != lift_for_ || artist_ != lift_artist_ || ready != lift_ready_;
    if (fresh || (!lift_set_ && !part_[PArtist].owed && !part_[PTitle].owed)) {
        int ab, tb, tp;
        bool owed = false;
        work = true;
        int room64 = text_right() * 64 - to64(tok::vol_textX);
        std::string al = one_line(f, hud_artist().style(), artist_, room64);
        std::string tl = one_line(f, hud_title().style(), title_, room64);
        bool cut = al != artist_line_ || tl != title_line_;
        artist_line_ = std::move(al);
        title_line_ = std::move(tl);
        if (fresh || cut)
            shrink_ = {};
        place_lines(f, ab, tb, tp, shrink_, owed);
        lift_for_ = title_;
        lift_artist_ = artist_;
        lift_set_ = !owed;
        lift_ready_ = ready;
        if (owed) {
            if (cut || part_artist_ != artist_ || part_title_ != title_) {
                part_[PArtist] = PartBuf{};
                part_[PTitle] = PartBuf{};
                part_artist_.clear();
                part_title_.clear();
            }
            return true;
        }
        moved = cut || ab != artist_base_ || tb != title_base_ || tp != title_px_;
        artist_base_ = ab;
        title_base_ = tb;
        title_px_ = tp;
    }
    if (moved || part_artist_ != artist_ || part_[PArtist].owed || (artist_.empty() && !part_[PArtist].r.empty())) {
        build_line(PArtist, f, artist_);
        work = true;
    }
    if (moved || part_title_ != title_ || part_[PTitle].owed || (title_.empty() && !part_[PTitle].r.empty())) {
        build_line(PTitle, f, title_);
        work = true;
    }
    return work;
}

bool VolumeHud::words_ready() const
{
    auto ready = [this](int i) { return part_[i].ver && !part_[i].owed; };
    return ready(PExit) && ready(PExitGlow) && (!kFindWord || ready(PFind));
}

bool VolumeHud::prepared(int percent, const std::string& artist, const std::string& title, bool faces) const
{
    int near[4];
    near_values(percent, near);
    auto ready = [&](int i, int v) { return part_[i].value == v && !part_[i].owed; };
    return plate_ == kPlateSteps && ready(PNumber, percent) && ready(PNumLo, near[0]) && ready(PNumHi, near[1]) &&
           ready(PNumLo2, near[2]) && ready(PNumHi2, near[3]) && part_artist_ == artist && part_title_ == title &&
           !part_[PArtist].owed && !part_[PTitle].owed && part_[PLabel].ver && !part_[PLabel].owed &&
           words_ready() && lift_set_ &&
           lift_for_ == title && lift_artist_ == artist && lift_ready_ == faces;
}

void VolumeHud::prepare(Fonts& f, GlyphCache& g, int percent, bool playing, const std::string& artist,
                        const std::string& title, int64_t now, int groups)
{
    if (visible(now))
        return;
    percent_ = percent;
    playing_ = playing;
    artist_ = artist;
    title_ = title;
    cross_at_ = -1;
    cross_swap_ = false;
    seeking_ = false;
    seek_in_ = seek_end_ = seek_out_ = num_cut_ = -1;
    seek_dir_ = 0;
    release();
    wait_ = !build(f, g, true, groups);
    wait_landed_ = f.landed();
}

void VolumeHud::step(Fonts& f, GlyphCache& g, int64_t now)
{
    Scope scope(Fit::Kept, "vol");
    if (cross_at_ >= 0 && now >= cross_at_ + cross_ms()) {
        cross_at_ = -1;
        cross_swap_ = false;
        release();
    }
    int64_t in = ms(tok::motion_seekReadoutIn), after = ms(tok::seekReadoutHold) + ms(tok::motion_volumeNumberFade);
    if (!seek_dir_ && ((seek_out_ >= 0 && now >= seek_out_ + in) || (seek_end_ >= 0 && now >= seek_end_ + after)))
        seek_in_ = seek_end_ = seek_out_ = -1;
    if (tilt_ && up_from_ >= 0 && !tilt_k(now)) {
        tilt_ = false;
        up_at_ = -1;
    }
    build(f, g, !visible(now) || now >= end_at(), -1);
}

bool VolumeHud::part(int i, Surface& s, const uint8_t*& mask, Rect& r) const
{
    if (i < 0 || i >= kParts || part_[i].r.empty())
        return false;
    s = cov_view(part_[i].w, part_[i].h);
    mask = part_[i].cov.data();
    r = part_[i].r;
    return true;
}

size_t VolumeHud::part_bytes() const
{
    size_t n = 0;
    for (const PartBuf& p : part_)
        n += p.cov.size();
    return n;
}

long VolumeHud::plate_ink() const
{
    long n = 0;
    for (int i = 0; i < kPlateParts; i++)
        for (uint8_t v : part_[i].cov)
            n += v != 0;
    return n;
}

int VolumeHud::part_alpha(int i, const Look& l, fx pk) const
{
    int lit = mul_a(l.group, tok::overlayLit);
    switch (i) {
    case PNumber:
        return mul_a(l.number, tok::overlayLit);
    case PPlay:
        return playing_ ? 0 : lit;
    case PPause:
        return playing_ ? lit : 0;
    case PReadout:
        return seeking_ && !l.seek ? mul_a(l.group, tok::overlayDim) : 0;
    case PSeek:
        return mul_a(l.seek, tok::overlayLit);
    case PGlowPrev:
    case PGlowRing:
    case PGlowNext:
    case PGlowPlus:
    case PGlowMinus: {
        int at = i == PGlowPrev ? Prev : i == PGlowRing ? Ring : i == PGlowNext ? Next : i == PGlowPlus ? Plus : Minus;
        return press_ == at ? mul_a(fx_mul(l.group, pk), tok::overlayLit) : 0;
    }
    case PDisc:
        return press_ == Ring ? mul_a(fx_mul(l.group, pk), tok::vol_discAlpha) : 0;
    case PExit:
        return mul_a(l.exit, tok::overlayLit);
    case PFind:
        return find_ ? mul_a(l.exit, tok::overlayLit) : 0;
    case PExitGlow:
        return glow_word_ == word_ ? mul_a(fx_mul(l.exit, l.exit_glow), tok::overlayLit) : 0;
    case PNumLo:
    case PNumHi:
    case PNumLo2:
    case PNumHi2:
    case PArtist:
    case PTitle:
    case POldArtist:
    case POldTitle:
        return 0;
    default:
        return lit;
    }
}

void VolumeHud::anchor_of(int i, int& ax, int& ay) const
{
    int cx = kPortraitW / 2, ry = px(tok::vol_ringY), sx = px(tok::vol_skipX);
    const Rect& r = part_[i].r;
    ax = cx;
    ay = ry;
    switch (i) {
    case PPrev:
    case PGlowPrev:
        ax = cx - sx;
        break;
    case PNext:
    case PGlowNext:
        ax = cx + sx;
        break;
    case PPlus:
    case PGlowPlus:
        ay = px(tok::vol_plusY);
        break;
    case PMinus:
    case PGlowMinus:
        ay = px(tok::vol_minusY);
        break;
    case PLabel:
        ax = (r.x0 + r.x1) / 2;
        ay = (r.y0 + r.y1) / 2;
        break;
    default:
        break;
    }
}

Xform VolumeHud::flat_xform(int i, const Look& l) const
{
    Xform xf;
    if (i == PNumber || i == PReadout || i >= kPlateParts)
        return xf;
    int ax, ay, cx = kPortraitW / 2, ry = px(tok::vol_ringY);
    anchor_of(i, ax, ay);
    xf.scale = l.size;
    xf.x = fx_int(cx) + fx_mul(fx_int(ax - cx), l.k) - fx_mul(l.size, fx_int(ax));
    xf.y = fx_int(ry) + fx_mul(fx_int(ay - ry), l.k) - fx_mul(l.size, fx_int(ay));
    if (l.size == kOne) {
        xf.x = fx_int(fx_round(xf.x));
        xf.y = fx_int(fx_round(xf.y));
    }
    return xf;
}

Rect VolumeHud::line_clip(const Look& l) const
{
    return {px(l.cross ? tok::vol_textClip : tok::vol_textX), 0, text_right(), kPortraitH};
}

template <class F> void VolumeHud::each_line(const Look& l, F fn) const
{
    auto one = [&](int i, const Line& ln, const Role& r) {
        int a = mul_a(fx_mul(ln.a, tok::overlayLit), r.alpha);
        if (!part_[i].r.empty() && a > 0)
            fn(i, a, fx_int(fx_round(to_px(ln.dx))));
    };
    if (l.cross) {
        one(POldTitle, l.old[1], hud_title());
        one(POldArtist, l.old[0], hud_artist());
    }
    one(PTitle, l.line[1], hud_title());
    one(PArtist, l.line[0], hud_artist());
}

void VolumeHud::drawn(int64_t now)
{
    Scope scope(Fit::Kept, "vol");
    look_key(look(now), drawn_look_);
    fx k = tilt_k(now);
    drawn_k_ = k;
    if (tilt_)
        log_info("funeos: vol tilt at %lld k %d down %lld up %lld from %lld\n", (long long)now, (int)(k >> 8),
                 (long long)tilt_down_, (long long)up_at_, (long long)up_from_);
    if (k == 0)
        return;
    double h[9];
    plate(k, h);
    corners(h, corner_);
    drawn_tx_ = tx_;
    drawn_ty_ = ty_;
}

void VolumeHud::ops(Frame& fr, int64_t now, uint16_t first, bool dims) const { part_ops(&fr, now, first, dims); }

int VolumeHud::op_count(int64_t now) const { return part_ops(nullptr, now, 0, true); }

int VolumeHud::dim(int64_t now) const { return mul_a(look(now).scrim, tok::scrim_overlay_alpha); }

int VolumeHud::part_ops(Frame* fr, int64_t now, uint16_t first, bool dims) const
{
    Scope scope(Fit::Kept, "vol");
    Look l = look(now);
    fx k = tilt_k(now), pk = press_k(now);
    const Hom* hom = nullptr;
    if (k != 0 && fr) {
        double h[9];
        plate(k, h);
        hom = fr->homography(h);
    }
    int n = 1;
    if (fr && dims)
        if (Op* o = fr->add(OpKind::Fill, (uint16_t)(first + 1))) {
            o->src = kScreen;
            o->rgb = tok::color_black;
            o->a = mul_a(l.scrim, tok::scrim_overlay_alpha);
        }
    auto quad = [&](int i, int a, Xform xf, Sample sm, Rect clip) {
        const PartBuf& p = part_[i];
        if (p.r.empty() || a <= 0)
            return;
        n++;
        if (!fr)
            return;
        uint16_t id = (uint16_t)(first + 2 + (i == PPause ? PPlay : i));
        if (Op* o = fr->add(OpKind::Quad, id)) {
            o->layer = id;
            o->version = p.ver;
            o->src = p.r;
            o->xf = xf;
            o->a = a;
            o->rgb = kWhite;
            o->sample = sm;
            o->clip = clip;
            o->rest = !xf.hom;
        }
    };
    for (int i : kPlateOrder) {
        int a = part_alpha(i, l, pk);
        if (hom && plate_tilts(i))
            quad(i, a, Xform::homography(hom), Sample::Linear, kScreen);
        else
            quad(i, a, flat_xform(i, l), Sample::Nearest, kScreen);
    }
    for (int i : {PExitGlow, PExit, PFind})
        quad(i, part_alpha(i, l, pk), Xform{}, Sample::Nearest, kScreen);
    Rect clip = line_clip(l);
    each_line(l, [&](int i, int a, fx dx) { quad(i, a, Xform::at(dx, 0), Sample::Nearest, clip); });
    return n;
}

int VolumeHud::pause_px()
{
    int p = px(tok::vol_pause);
    if ((p - px(tok::vol_ring)) & 1)
        p += to_px(tok::vol_pause) < fx_int(p) ? -1 : 1;
    return p;
}

int VolumeHud::play_px()
{
    fx want = fx_mul(to_px(tok::vol_pause), tok::vol_playScale);
    int p = fx_round(want);
    if ((p - px(tok::vol_ring)) & 1)
        p += want < fx_int(p) ? -1 : 1;
    return p;
}

int VolumeHud::number_room64() const
{
    return part_[PPlus].r.x0 * 64 - to64(tok::vol_numberClear) - to64(tok::vol_numberX);
}

TextStyle VolumeHud::number_style(Fonts& f, const std::string& num) const
{
    TextStyle ns = role::volNumber.style();
    int room = number_room64();
    auto ink = [&] {
        int l, r;
        f.ink64(ns, num.c_str(), l, r);
        return r - l;
    };
    int w = ink();
    if (w > room)
        ns.px = ns.px * room / w;
    while (ns.px > 1 && ink() > room)
        ns.px--;
    return ns;
}

void VolumeHud::number_place(Fonts& f, const TextStyle& ns, const std::string& num, int& x64, int& base)
{
    int l, r;
    f.ink64(ns, num.c_str(), l, r);
    x64 = to64(tok::vol_numberX) - l;
    base = px(tok::vol_numberY) + cap_mid(ns.px);
}

TextStyle VolumeHud::label_style(int& base)
{
    TextStyle ls = role::volLabel.style();
    base = px(tok::vol_labelY) + cap_px(ls.px);
    return ls;
}

int VolumeHud::text_top(Fonts&)
{
    Scope scope(Fit::Kept, "vol");
    int base;
    TextStyle ls = label_style(base);
    int label = base - cap_mid(ls.px);
    return std::max(px(tok::vol_textY), label + px(tok::vol_textGap));
}

int VolumeHud::text_right()
{
    return px(tok::canvasW - tok::edge);
}

void VolumeHud::icons(std::vector<Icon>& out)
{
    Scope scope(Fit::Kept, "vol");
    out.push_back({"plus", px(tok::vol_plus)});
    out.push_back({"minus", px(tok::vol_minus)});
    out.push_back({"skipPrevious", px(tok::vol_skip)});
    out.push_back({"skipNext", px(tok::vol_skip)});
    out.push_back({nullptr, px(tok::vol_ring), px(tok::vol_ringStroke)});
    out.push_back({"play", play_px()});
    out.push_back({"pauseWide", pause_px()});
}

void VolumeHud::warm(const std::string& artist, const std::string& title, std::vector<WarmText>& out)
{
    Scope scope(Fit::Kept, "vol");
    warm_add(out, hud_title().style(), title);
    warm_add(out, hud_artist().style(), artist);
    warm_add(out, role::volNumber.style(), "0123456789");
    warm_add(out, role::volSeek.style(), "0123456789:-");
    warm_add(out, role::volLabel.style(), "volume");
    warm_add(out, role::volExit.style(), "exit");
    if (kFindWord)
        warm_add(out, role::volExit.style(), "lyrics");
}

int AdjustHud::fade_ms() { return (int)VolumeHud::close_ms(); }

void AdjustHud::open(int64_t now, std::vector<Col> cols, const std::string& line1, const std::string& line2)
{
    shown_ = true;
    dirty_ = true;
    hide_at_ = pop_at_[0] = pop_at_[1] = -1;
    drawn_pop_[0] = drawn_pop_[1] = kOne;
    in_at_ = now;
    num_rect_[0] = num_rect_[1] = Rect{};
    press_reset();
    glows_due_ = (1 << kGlows) - 1;
    cols_ = std::move(cols);
    line1_ = line1;
    line2_ = fontkey::case_text(line2, Case::Upper);
}

void AdjustHud::set(std::vector<Col> cols, const std::string& line2, int64_t now)
{
    for (size_t i = 0; i < cols.size() && i < 2; i++)
        if (i >= cols_.size() || cols[i].num != cols_[i].num) {
            pop_from_[i] = pop_at_[i] >= 0 && now < pop_at_[i] + ms(tok::motion_toggle) ? pop((int)i, now)
                                                                                        : tok::motion_toggleScale;
            pop_at_[i] = now;
        }
    dirty_ = dirty_ || cols != cols_;
    cols_ = std::move(cols);
    line2_ = fontkey::case_text(line2, Case::Upper);
}

AdjustHud::Legs AdjustHud::legs(int64_t now) const
{
    Legs l;
    if (!shown_)
        return l;
    int64_t e = now - in_at_;
    l.scrim = progress(e + ms(tok::motion_volumeScrimLead), ms(tok::motion_volumeOpen));
    l.number = curve(Curve::PowOut17, progress(e - ms(tok::motion_volumeNumberAt), ms(tok::motion_volumeNumberIn)));
    l.exit = curve(Curve::PowOut17, progress(e - ms(tok::motion_volumeExitAt), ms(tok::motion_volumeExitIn)));
    l.group = curve(Curve::CubicOut, progress(e + ms(tok::motion_volumeGroupLead), ms(tok::motion_volumeGroupFade)));
    l.text = curve(Curve::EaseOut, progress(e - ms(tok::motion_volumeTextFadeAt), ms(tok::motion_volumeTextFadeIn)));
    fx slid = curve(Curve::EaseOut, progress(e - ms(tok::motion_volumeTextAt), ms(tok::motion_volumeTextSlide)));
    l.text_dx = fx_mul(tok::motion_volumeTextShift, kOne - slid);
    l.sign_glow = press_k(now);
    l.exit_glow = exit_press_.lit(now);
    if (hide_at_ >= 0) {
        int64_t c = now - hide_at_;
        fx part = kOne - progress(c, ms(tok::motion_volumeTouchClose));
        l.number = fx_mul(l.number, part);
        l.exit = fx_mul(l.exit, part);
        l.group = fx_mul(l.group, part);
        l.text = fx_mul(l.text, part);
        l.scrim = fx_mul(l.scrim, kOne - curve(Curve::EaseOut, progress(c + ms(tok::motion_volumeTouchScrimLead),
                                                                          ms(tok::motion_volumeTouchScrim))));
    }
    return l;
}

fx AdjustHud::pop(int i, int64_t now) const
{
    if (pop_at_[i] < 0)
        return kOne;
    return fx_lerp(pop_from_[i], kOne, curve(Curve::BezierPop, progress(now - pop_at_[i], ms(tok::motion_toggle))));
}

bool AdjustHud::opening(int64_t now) const { return shown_ && now < in_at_ + ms(tok::motion_volumeOpenEnd); }

bool AdjustHud::moving(int64_t now) const
{
    if (!shown_)
        return false;
    if (hide_at_ >= 0)
        return now < hide_at_ + fade_ms();
    if (opening(now) || glows_due_ || now < press_end() || !exit_press_.g.done(now) ||
        alpha256(press_k(now)) != drawn_sign_ || alpha256(exit_press_.lit(now)) != drawn_exit_)
        return true;
    for (int i = 0; i < 2; i++)
        if ((pop_at_[i] >= 0 && now < pop_at_[i] + ms(tok::motion_toggle)) || pop(i, now) != drawn_pop_[i])
            return true;
    return false;
}

void AdjustHud::press(int h, int64_t now)
{
    press_reset();
    exit_lit_ = h == Exit;
    if (exit_lit_)
        exit_press_.down(now);
    else if (h >= Up0)
        press_ = h;
}

void AdjustHud::press_cancel(int64_t now)
{
    if (press_ != None && press_up_ < 0) {
        press_up_ = now;
        press_end_ = Up::Cancelled;
    }
    exit_press_.slop_cancel(now, true);
}

void AdjustHud::press_up(bool tap, int64_t now)
{
    if (press_ != None && press_up_ < 0) {
        press_up_ = now;
        press_end_ = tap ? Up::Acted : Up::Idle;
    }
    if (tap)
        exit_press_.reset();
    else
        exit_press_.slop_cancel(now, true);
}

void AdjustHud::press_reset()
{
    exit_lit_ = false;
    press_ = None;
    press_up_ = -1;
    press_end_ = Up::Held;
    exit_press_.reset();
}

fx AdjustHud::press_k(int64_t now) const
{
    if (press_ == None)
        return 0;
    if (press_up_ < 0)
        return kOne;
    if (press_end_ == Up::Cancelled)
        return kOne - progress(now - press_up_, ms(tok::motion_volumePressOff));
    return now < press_end() ? kOne : 0;
}

int64_t AdjustHud::press_end() const
{
    if (press_ == None || press_up_ < 0)
        return -1;
    return press_up_ + ms(press_end_ == Up::Idle    ? tok::motion_touchReturnDelay
                          : press_end_ == Up::Acted ? tok::motion_volumeTiltTapHold
                                                    : tok::motion_volumePressOff);
}

int AdjustHud::col_x(int i) const
{
    if (cols_.size() < 2)
        return kPortraitW / 2;
    return i == 0 ? px(tok::edge + tok::adjustColumn) : px(tok::canvasW - tok::edge - tok::adjustColumn);
}

int AdjustHud::hit(fx x, fx y) const
{
    int hx = px(x), hy = px(y);
    Scope scope(Fit::Kept, "adjust");
    int e = px(tok::adjustExit), r = px(tok::overlayRing) / 2;
    for (int i = 0; i < (int)cols_.size() && i < 2; i++) {
        int cx = col_x(i);
        if (hx < cx - r || hx >= cx + r)
            continue;
        int py = px(tok::overlayPlusY), my = px(tok::overlayMinusY);
        if (hy >= py - r && hy < py + r) {
            if (cols_[(size_t)i].up)
                return Up0 + 2 * i;
            break;
        }
        if (hy >= my - r && hy < my + r)
            return cols_[(size_t)i].down ? Down0 + 2 * i : None;
    }
    if (hx < e && hy < e)
        return Exit;
    return None;
}

void AdjustHud::center(int h, fx& x, fx& y) const
{
    {
        Scope scope(Fit::Kept, "adjust");
        int i = (h - Up0) / 2;
        if (h == Exit) {
            x = y = tok::adjustExit / 2;
        } else {
            x = cols_.size() < 2 ? tok::canvasW / 2 : i == 0 ? tok::edge + tok::adjustColumn : tok::canvasW - tok::edge - tok::adjustColumn;
            y = (h - Up0) % 2 ? tok::overlayMinusY : tok::overlayPlusY;
        }
    }
    x = u_from(x, tok::u);
    y = u_from(y, tok::u);
}

int AdjustHud::number_at(fx x, fx y) const
{
    int hx = px(x), hy = px(y);
    for (int i = 0; i < (int)cols_.size() && i < 2; i++) {
        const Rect& r = num_rect_[i];
        if (hx >= r.x0 && hx < r.x1 && hy >= r.y0 && hy < r.y1)
            return i;
    }
    return -1;
}

void AdjustHud::step(Fonts& f, GlyphCache& g, int64_t now)
{
    Scope scope(Fit::Kept, "adjust");
    if (dirty_)
        step_parts(f, g);
    int lit = press_glow();
    if (lit >= 0 && (parts_[lit].key.empty() || parts_[lit].owed || glows_due_ >> (lit - AGlowPlus) & 1)) {
        step_glow(lit, f, g);
    } else if (glows_due_ && !opening(now)) {
        int i = 0;
        while (!(glows_due_ >> i & 1))
            i++;
        step_glow(AGlowPlus + i, f, g);
    }
}

void AdjustHud::step_glow(int i, Fonts& f, GlyphCache& g)
{
    glows_due_ &= (uint8_t)~(1 << (i - AGlowPlus));
    AdjPart& p = parts_[i];
    if (i == AGlowExit) {
        TextStyle ls = role::overlayLabel.style();
        int x64 = to64(tok::edge), base = px(tok::edge) + f.ascent(ls.px);
        std::string key = std::to_string(x64) + "|" + std::to_string(base) + "|" + std::to_string(ls.px);
        if (p.key == key && !p.owed)
            return;
        p.key = key;
        int grow = px(tok::pressGlow + tok::pressGlowDilate) + 2;
        Rect r = ink_box(f, ls, "exit", x64, base).grow(grow).intersect(kScreen);
        bool miss = false;
        paint_part(p, r, ++ver_seq_, [&](Canvas& c) {
            PressGlow pg;
            pg.follow(0, kOne, true);
            miss = !pg.draw(c, f, {{ls, "exit", x64 - r.x0 * 64, base - r.y0}}, 1, c.clip(), {},
                            ms(tok::motion_pressGlow));
        });
        p.owed = miss;
        return;
    }
    int cx = col_x(0), cy = px(i == AGlowMinus ? tok::overlayMinusY : tok::overlayPlusY), gpx = px(tok::overlayGlyph);
    std::string key = std::to_string(cx) + "|" + std::to_string(cy) + "|" + std::to_string(gpx);
    if (p.key == key)
        return;
    p.key = key;
    Coverage cv;
    glow_coverage(g.glyph(i == AGlowMinus ? "minus" : "plus", gpx), px(tok::vol_glowSkip), cv);
    Rect r = cover_box(cv, cx, cy).intersect(kScreen);
    paint_part(p, r, ++ver_seq_, [&](Canvas& c) { draw_centered(c, cv, cx - r.x0, cy - r.y0, kWhite, 256); });
}

void AdjustHud::step_parts(Fonts& f, GlyphCache& g)
{
    TextStyle ns = role::overlayNumber.style(), ls = role::overlayLabel.style(), ts = role::toastTitle.style(),
              as = role::toastArtist.style();
    int base = px(tok::overlayRingY) + fx_round(fx_mul(fx_int(ns.px), tok::adjustNumberDrop));
    int n = std::min<int>((int)cols_.size(), 2), gpx = px(tok::overlayGlyph);
    bool owed = false;
    auto fresh = [&](int i, const std::string& key) {
        AdjPart& p = parts_[i];
        if (p.key == key && !p.owed)
            return false;
        p.key = key;
        return true;
    };
    auto text_part = [&](int i, const TextStyle& st, const std::string& s, int x64, int b, Rect keep) {
        if (!fresh(i, s + "|" + std::to_string(x64) + "|" + std::to_string(b) + "|" + std::to_string(st.px)))
            return;
        Rect r = s.empty() ? Rect{} : ink_box(f, st, s, x64, b).intersect(keep);
        bool miss = false;
        paint_part(parts_[i], r, ++ver_seq_, [&](Canvas& c) {
            miss = !f.draw(c, st, s.c_str(), x64 - r.x0 * 64, b - r.y0, kWhite, 256);
        });
        parts_[i].owed = miss;
        owed = owed || miss;
    };
    auto glyph_part = [&](int i, const char* name, int cx, int cy) {
        if (!fresh(i, std::string(name) + "|" + std::to_string(cx) + "|" + std::to_string(cy) + "|" +
                          std::to_string(gpx)))
            return;
        const Coverage& cv = g.glyph(name, gpx);
        Rect r = cover_box(cv, cx, cy).intersect(kScreen);
        paint_part(parts_[i], r, ++ver_seq_,
                   [&](Canvas& c) { draw_centered(c, cv, cx - r.x0, cy - r.y0, kWhite, 256); });
    };
    text_part(AExit, ls, "exit", to64(tok::edge), px(tok::edge) + f.ascent(ls.px), kScreen);
    int ltop = px(tok::overlayMinusY + tok::overlayGlyph / 2);
    for (int i = 0; i < 2; i++) {
        int k = i * 4;
        if (i >= n) {
            for (int j = 0; j < 4; j++)
                parts_[APlus0 + k + j] = AdjPart{};
            num_rect_[i] = Rect{};
            continue;
        }
        const Col& col = cols_[(size_t)i];
        int cx = col_x(i);
        glyph_part(APlus0 + k, "plus", cx, px(tok::overlayPlusY));
        glyph_part(AMinus0 + k, "minus", cx, px(tok::overlayMinusY));
        int lw = f.width64(ls, col.label.c_str());
        text_part(ALabel0 + k, ls, col.label, cx * 64 - lw / 2, ltop + px(tok::overlayLabelDrop), kScreen);
        int w64 = f.width64(ns, col.num.c_str());
        int x64 = n < 2 ? to64(tok::edge) : cx * 64 - w64 / 2;
        num_rect_[i] = ascent_box(f, ns, col.num, x64, base).intersect(kScreen);
        text_part(ANum0 + k, ns, col.num, x64, base, kScreen);
    }
    int tb = px(tok::overlayTitleBottom) - f.descent(ts.px);
    Rect clip{px(tok::edge), 0, px(tok::canvasW - tok::edge), kPortraitH};
    text_part(ALine2, ts, line2_, to64(tok::edge), tb, clip);
    text_part(ALine1, as, line1_, to64(tok::edge), tb - px(tok::overlayTextPitch), clip);
    dirty_ = owed;
}

int AdjustHud::alpha_of(int i, const Legs& o) const
{
    int lit = mul_a(o.group, tok::overlayLit), dim = mul_a(o.group, tok::overlayDim);
    if (i == AExit)
        return mul_a(o.exit, tok::overlayLit);
    if (i == ALine1)
        return mul_a(fx_mul(o.text, tok::overlayDim), role::toastArtist.alpha);
    if (i == ALine2)
        return mul_a(fx_mul(o.text, tok::overlayDim), role::toastTitle.alpha);
    if (i == AGlowExit)
        return mul_a(fx_mul(o.exit, o.exit_glow), tok::overlayLit);
    if (i >= AGlowPlus)
        return i == press_glow() ? mul_a(fx_mul(o.group, o.sign_glow), tok::overlayLit) : 0;
    int c = (i - APlus0) / 4, j = (i - APlus0) % 4;
    if (c >= (int)cols_.size())
        return 0;
    const Col& col = cols_[(size_t)c];
    if (j == 3)
        return mul_a(o.number, tok::overlayLit);
    return j == 0 ? (col.up ? lit : dim) : j == 1 ? (col.down ? lit : dim) : dim;
}

bool AdjustHud::part(int i, Surface& s, const uint8_t*& mask, Rect& r) const
{
    if (i < 0 || i >= kAdjParts || parts_[i].r.empty())
        return false;
    s = cov_view(parts_[i].w, parts_[i].h);
    mask = parts_[i].cov.data();
    r = parts_[i].r;
    return true;
}

void AdjustHud::ops(Frame& fr, int64_t now, uint16_t first) const
{
    Scope scope(Fit::Kept, "adjust");
    Legs o = legs(now);
    if (Op* op = fr.add(OpKind::Fill, (uint16_t)(first + 1))) {
        op->src = kScreen;
        op->rgb = tok::color_black;
        op->a = mul_a(o.scrim, tok::scrim_overlay_alpha);
    }
    Rect clip{px(tok::edge), 0, px(tok::canvasW - tok::edge), kPortraitH};
    fx dx = fx_int(fx_round(to_px(o.text_dx)));
    int glow_dx = press_ >= Up1 ? col_x(1) - col_x(0) : 0;
    drawn_sign_ = alpha256(o.sign_glow);
    drawn_exit_ = alpha256(o.exit_glow);
    for (int i = 0; i < kAdjParts; i++) {
        const AdjPart& p = parts_[i];
        int a = alpha_of(i, o);
        if (p.r.empty() || a <= 0)
            continue;
        bool line = i == ALine1 || i == ALine2;
        if (Op* op = fr.add(OpKind::Quad, (uint16_t)(first + 2 + i))) {
            op->layer = (uint16_t)(first + 2 + i);
            op->version = p.ver;
            op->src = p.r;
            op->xf = Xform::at(line ? dx : i == AGlowPlus || i == AGlowMinus ? fx_int(glow_dx) : 0, 0);
            if (i == ANum0 || i == ANum1) {
                int c = i == ANum0 ? 0 : 1;
                fx s = pop(c, now);
                const Rect& nr = num_rect_[c];
                drawn_pop_[c] = s;
                op->xf.scale = s;
                op->xf.x = fx_mul(kOne - s, (fx_int(nr.x0) + fx_int(nr.x1)) / 2);
                op->xf.y = fx_mul(kOne - s, (fx_int(nr.y0) + fx_int(nr.y1)) / 2);
            }
            op->a = a;
            op->rgb = kWhite;
            op->clip = line ? clip : kScreen;
            op->rest = true;
        }
    }
}

namespace {

const Role& toast_role(bool typed, int i) { return i ? toast_title() : typed ? toast_line() : toast_artist(); }

}

Toast::Toast()
{
    size_t n = (size_t)(tok::textLines >> kFxBits);
    for (TextBlock& b : b_)
        block_room(b, n);
    glow_text_room(glow_t_, 2 * n);
}

void Toast::show(int64_t now, const std::string& artist, const std::string& title, bool track, bool typed)
{
    Scope scope(Fit::Page, "toast");
    shows_++;
    Phase p = phase(now);
    typed_ = typed;
    laid_ = false;
    if (p == In || p == Hold) {
        artist_ = artist;
        title_ = title;
        track_ = track;
        if (!track) {
            press_.drop();
            target_ = false;
        }
        changed_ = true;
        if (p == Hold)
            hold_at_ = now;
        return;
    }
    fade_from_ = p == Out ? fade(now) : 0;
    in_from_ = p == Out ? pos(now) : 0;
    in_at_ = now;
    placed_ = p == Out;
    hold_at_ = now + in_ms() * (int64_t)(kOne - in_from_) / kOne;
    artist_ = artist;
    title_ = title;
    track_ = track;
    reset();
    phase_ = In;
}

void Toast::set_place(Place p, int64_t now)
{
    if (placed_ || phase(now) == Hidden)
        return;
    place_ = p;
    placed_ = true;
    in_at_ = now;
    hold_at_ = now + in_ms() * (int64_t)(kOne - in_from_) / kOne;
}

void Toast::to_top(int64_t now)
{
    if (!bottom())
        return;
    if (phase(now) == In) {
        fade_from_ = fade(now);
        in_from_ = std::min<fx>(kOne, in_from_ + progress(now - in_at_, in_ms()));
        in_at_ = now;
        place_ = Top;
        hold_at_ = now + in_ms() * (int64_t)(kOne - in_from_) / kOne;
        return;
    }
    place_ = Top;
}

int Toast::in_ms() const { return ms(tok::motion_toastRise); }

int64_t Toast::hold_end() const { return hold_at_ + ms(tok::motion_toastHold); }

int Toast::out_ms()
{
    return std::max(ms(tok::motion_toastOutAt) + ms(tok::motion_toastOut),
                    ms(tok::motion_toastOutMoveAt) + ms(tok::motion_toastOutMove));
}

fx Toast::surface() const { return nav_ ? NavBar::top() : canvas_h(); }

int Toast::surface_px() const { return nav_ ? NavBar::band().y0 : kPortraitH; }

int Toast::strip_y(fx e) const
{
    if (bottom())
        return surface_px() - height_px() + fx_round(to_px(fx_mul(sz().toastTravel, kOne - e)));
    return fx_round(to_px(fx_mul(-sz().toastTravel, kOne - e)));
}

fx Toast::height() const
{
    return (typed_ ? sz().toastLineHeight : sz().toastHeight) + fx_div(fx_int(more_), ppu());
}

int Toast::height_px() const { return px(typed_ ? sz().toastLineHeight : sz().toastHeight) + more_; }

int Toast::lines_of(int i) const { return std::max(1, (int)b_[i].lines.size()); }

int Toast::first_base(int i) const
{
    if (typed_)
        return px(sz().toastLineBaseline);
    return i ? px(sz().toastTitleBaseline) + (lines_of(0) - 1) * box_[0] : px(sz().toastArtistBaseline);
}

int Toast::x64_of() const { return typed_ ? to64(sz().toastLineX) : to64(tok::edge); }

int Toast::room64_of(int i) const
{
    if (typed_ && i == 0)
        return to64(canvas_w() - sz().toastLineEnd) - to64(sz().toastLineX);
    return to64(canvas_w() - tok::edge) - to64(tok::edge);
}

Toast::Phase Toast::phase(int64_t now) const
{
    if (phase_ == Hidden)
        return Hidden;
    if (!placed_) {
        int64_t life = in_ms() + ms(tok::motion_toastHold) + out_ms();
        return now < in_at_ + life ? In : Hidden;
    }
    int64_t hold_end = hold_at_ + ms(tok::motion_toastHold);
    if (now < hold_at_)
        return In;
    if (now < hold_end)
        return Hold;
    if (now < hold_end + out_ms())
        return Out;
    return Hidden;
}

fx Toast::pos(int64_t now) const
{
    switch (phase(now)) {
    case In:
        return placed_ ? std::min<fx>(kOne, in_from_ + progress(now - in_at_, in_ms())) : 0;
    case Hold:
        return kOne;
    case Out:
        return kOne - progress(now - hold_at_ - ms(tok::motion_toastHold) - ms(tok::motion_toastOutMoveAt),
                               ms(tok::motion_toastOutMove));
    default:
        return 0;
    }
}

fx Toast::fade(int64_t now) const
{
    Phase p = phase(now);
    if (p == In)
        return in_from_ >= kOne ? kOne
                                : fade_from_ + fx_mul(kOne - fade_from_, fx_div(pos(now) - in_from_, kOne - in_from_));
    if (p != Out)
        return pos(now);
    int64_t t = now - hold_at_ - ms(tok::motion_toastHold) - ms(tok::motion_toastOutAt);
    return kOne - curve(Curve::EaseOut, progress(t, ms(tok::motion_toastOut)));
}

bool Toast::moving(int64_t now) const
{
    Scope scope(Fit::Page, "toast");
    return in_motion(now) || (phase(now) != Hidden && changed_);
}

bool Toast::in_motion(int64_t now) const
{
    Scope scope(Fit::Page, "toast");
    Phase p = phase(now);
    return p == In || p == Out || (p != Hidden && (press_.stale(now) || pos(now) != drawn_e_ || fade(now) != drawn_f_));
}

int64_t Toast::wake_at(int64_t now) const
{
    Scope scope(Fit::Page, "toast");
    Phase p = phase(now);
    int64_t w = p == Hold ? hold_at_ + ms(tok::motion_toastHold) : -1, d = press_.due(now);
    return w < 0 ? d : d < 0 ? w : std::min(w, d);
}

bool Toast::hit(int64_t now, fx x, fx y) const
{
    Scope scope(Fit::Page, "toast");
    fx e = pos(now);
    if (e <= 0 || !track())
        return false;
    if (bottom()) {
        fx s = surface(), top = s - height() + fx_mul(sz().toastTravel, kOne - e);
        return x >= 0 && x < canvas_w() && y >= top && y < s;
    }
    fx top = fx_mul(-sz().toastTravel, kOne - e);
    return x >= 0 && x < canvas_w() && y >= top && y < top + height();
}

Rect Toast::rect() const
{
    Scope scope(Fit::Page, "toast");
    if (bottom()) {
        int b = surface_px();
        return {0, b - height_px(), kPortraitW, b};
    }
    return {0, 0, kPortraitW, height_px()};
}

bool Toast::covers(int64_t now) const
{
    Scope scope(Fit::Page, "toast");
    return pos(now) >= kOne && fade(now) >= kOne;
}

void Toast::lay(Fonts& f)
{
    Scope scope(Fit::Page, "toast");
    bool ready = f.faces_ready();
    int n = typed_ ? 1 : 2, sizes[2] = {0, 0}, rooms[2] = {0, 0};
    for (int i = 0; i < n; i++) {
        sizes[i] = toast_role(typed_, i).style().px;
        rooms[i] = room64_of(i);
    }
    if (laid_ && laid_ok_ && laid_ready_ == ready && laid_typed_ == typed_ && laid_px_[0] == sizes[0] &&
        laid_px_[1] == sizes[1] && laid_room_[0] == rooms[0] && laid_room_[1] == rooms[1])
        return;
    size_t most = (size_t)(tok::textLines >> kFxBits);
    bool ok = true;
    more_ = 0;
    for (int i = 0; i < 2; i++) {
        if (i >= n) {
            b_[i].lines.clear();
            b_[i].width64.clear();
            b_[i].runs.clear();
            box_[i] = 0;
            continue;
        }
        wrap_block(f, toast_role(typed_, i).style(), i ? title_ : artist_, rooms[i], {1, most}, b_[i]);
        box_[i] = f.ascent(sizes[i]) + f.descent(sizes[i]);
        more_ += (lines_of(i) - 1) * box_[i];
        ok = ok && b_[i].complete;
    }
    for (int i = 0; i < 2; i++) {
        laid_px_[i] = sizes[i];
        laid_room_[i] = rooms[i];
    }
    laid_ = true;
    laid_ok_ = ok;
    laid_ready_ = ready;
    laid_typed_ = typed_;
    int h = height_px();
    if (laid_h_ >= 0 && h != laid_h_)
        changed_ = true;
    laid_h_ = h;
}

bool Toast::look(Fonts& f, int64_t now, Look& l)
{
    Scope scope(Fit::Page, "toast");
    set_place(place_, now);
    changed_ = false;
    lay(f);
    fx e = pos(now), a = fade(now);
    drawn_e_ = e;
    drawn_f_ = a;
    if (a <= 0 || (e <= 0 && phase(now) != Out))
        return false;
    l.y = strip_y(e);
    l.h = height_px();
    if (e <= 0 && (bottom() ? l.y >= surface_px() : l.y + l.h <= 0))
        return false;
    l.strip = Rect{0, l.y, kPortraitW, l.y + l.h};
    if (bottom())
        l.strip.y1 = std::min(l.strip.y1, surface_px());
    l.scrim = (int)(((int64_t)alpha256(a) * follow_strip_) >> kFxBits);
    if (typed_)
        l.clip = Rect{px(sz().toastLineX), l.y, px(canvas_w() - sz().toastLineEnd), l.strip.y1};
    else
        l.clip = Rect{px(tok::edge), l.y, px(canvas_w() - tok::edge), l.strip.y1};
    l.a = fx_mul(a, follow_text_);
    l.lit = press_.look(now);
    return true;
}

bool Toast::text_at(Canvas& c, Fonts& f, int y, Rect clip, fx a, fx lit)
{
    bool ok = glow_at(c, f, y, clip, a, lit);
    return lines_at(c, f, y, clip, a) && ok;
}

bool Toast::glow_at(Canvas& c, Fonts& f, int y, Rect clip, fx a, fx lit)
{
    Scope scope(Fit::Page, "toast");
    PressGlow* g = glow_.follow(0, fx_mul(lit, a), lit > 0);
    if (!g)
        return true;
    int n = typed_ ? 1 : 2, x64 = x64_of();
    size_t k = 0;
    glow_text_room(glow_t_, b_[0].lines.size() + b_[1].lines.size());
    for (int i = 0; i < n; i++) {
        const std::string& s = i ? title_ : artist_;
        for (size_t j = 0; j < b_[i].lines.size(); j++) {
            const std::pair<size_t, size_t>& r = b_[i].lines[j];
            GlowText& t = glow_t_[k++];
            t.st = toast_role(typed_, i).style();
            glow_line(t, s, r.first, r.second);
            t.x64 = x64;
            t.base = y + first_base(i) + (int)j * box_[i];
        }
    }
    return g->draw(c, f, glow_t_, k, clip, {}, 0);
}

bool Toast::lines_at(Canvas& c, Fonts& f, int y, Rect clip, fx a)
{
    Scope scope(Fit::Page, "toast");
    if (clip.intersect(c.clip()).empty())
        return true;
    int n = typed_ ? 1 : 2, x64 = x64_of();
    bool ok = true;
    for (int i = 0; i < n; i++) {
        const Role& r = toast_role(typed_, i);
        bool drawn = draw_block(c, f, r.style(), i ? title_ : artist_, b_[i], x64, y + first_base(i), box_[i], clip,
                                false, kWhite, mul_a(a, r.alpha));
        ok = drawn && ok;
    }
    return ok;
}

int Toast::height_max()
{
    Scope scope(Fit::Std, "toast max");
    int more = (tok::textLines >> kFxBits) - 1;
    return std::max(px(tok::toastHeight) +
                        more * (face_box(toast_artist().style().px) + face_box(toast_title().style().px)),
                    px(tok::toastLineHeight) + more * face_box(toast_line().style().px));
}

std::string Toast::face_misfit(Fonts& f)
{
    int a = 0, d = 0, u = 0;
    if (f.vmetrics(a, d, u) && a == kFaceAscent && d == kFaceDescent && u == kFaceUpem)
        return {};
    char b[160];
    snprintf(b, sizeof b, "toast: the primary face's hhea ascent %d, descent %d of %d units are not %d, %d of %d", a,
             d, u, kFaceAscent, kFaceDescent, kFaceUpem);
    return b;
}

void Toast::draw(Canvas& c, Fonts& f, int64_t now)
{
    Scope scope(Fit::Page, "toast");
    Look l;
    if (!look(f, now, l))
        return;
    Rect keep = c.clip();
    c.blend(l.strip, tok::color_black, l.scrim);
    text_at(c, f, l.y, l.clip, l.a, l.lit);
    c.set_clip(keep);
}

void Toast::warm(const std::string& artist, const std::string& title, std::vector<WarmText>& out, bool typed)
{
    Scope scope(Fit::Page, "toast");
    if (typed) {
        warm_add(out, toast_line().style(), artist);
        return;
    }
    warm_add(out, toast_artist().style(), artist);
    warm_add(out, toast_title().style(), title);
}

void NavStrip::show(int64_t now)
{
    Phase p = phase(now);
    if (p == Hold) {
        hold_at_ = now;
        return;
    }
    if (p == In)
        return;
    fade_from_ = p == Out ? fade(now) : 0;
    in_from_ = p == Out ? eased(now) : 0;
    in_at_ = now;
    hold_at_ = now + ms(tok::motion_toastRise) * (int64_t)(kOne - in_from_) / kOne;
    out_at_ = -1;
    phase_ = In;
}

void NavStrip::hide(int64_t now)
{
    Phase p = phase(now);
    if (p != In && p != Hold)
        return;
    fade_out_ = fade(now);
    out_from_ = eased(now);
    out_at_ = now;
}


NavStrip::Phase NavStrip::phase(int64_t now) const
{
    if (phase_ == Hidden)
        return Hidden;
    int64_t out = out_at_ >= 0 ? out_at_ : hold_at_ + ms(tok::motion_toastHold);
    if (now < out)
        return now < hold_at_ ? In : Hold;
    if (now < out + Toast::out_ms())
        return Out;
    return Hidden;
}

fx NavStrip::eased(int64_t now) const
{
    switch (phase(now)) {
    case In:
        return std::min<fx>(kOne, in_from_ + progress(now - in_at_, ms(tok::motion_toastRise)));
    case Hold:
        return kOne;
    case Out: {
        int64_t out = out_at_ >= 0 ? out_at_ : hold_at_ + ms(tok::motion_toastHold);
        fx from = out_at_ >= 0 ? out_from_ : kOne;
        return fx_mul(from, kOne - progress(now - out - ms(tok::motion_toastOutMoveAt), ms(tok::motion_toastOutMove)));
    }
    default:
        return 0;
    }
}

fx NavStrip::fade(int64_t now) const
{
    Phase p = phase(now);
    if (p == In)
        return in_from_ >= kOne
                   ? kOne
                   : fade_from_ + fx_mul(kOne - fade_from_, fx_div(eased(now) - in_from_, kOne - in_from_));
    if (p != Out)
        return eased(now);
    int64_t out = out_at_ >= 0 ? out_at_ : hold_at_ + ms(tok::motion_toastHold);
    fx from = out_at_ >= 0 ? fade_out_ : kOne;
    return fx_mul(from, kOne - curve(Curve::EaseOut, progress(now - out - ms(tok::motion_toastOutAt),
                                                               ms(tok::motion_toastOut))));
}

bool NavStrip::moving(int64_t now) const
{
    Phase p = phase(now);
    return p == In || p == Out || (p != Hidden && (eased(now) != drawn_ || fade(now) != drawn_f_));
}

int64_t NavStrip::wake_at(int64_t now) const
{
    Phase p = phase(now);
    if (p == In)
        return hold_at_;
    if (p == Hold)
        return out_at_ >= 0 ? out_at_ : hold_at_ + ms(tok::motion_toastHold);
    return -1;
}

}
