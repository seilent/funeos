#include "menuframe.h"

#include <algorithm>

#include "../gfx/compose.h"
#include "roles.h"
#include "tokens.h"

namespace fd {

void MenuFrame::toast_step(int64_t now)
{
    toast_on_ = toast_.visible(now) && toast_.look(fonts_, now, toast_look_);
    if (!toast_on_)
        return;
    std::string text = toast_.line(0) + "\n" + toast_.line(1);
    if (text != toast_text_ || toast_look_.h != toast_h_) {
        toast_gen_++;
        toast_ver_++;
        toast_text_ = std::move(text);
        toast_h_ = toast_look_.h;
    }
}

void MenuFrame::ops(Frame& f, const MenuLook& l)
{
    f.reset(l.ground, l.frame, 0, l.over, 0);
    auto quad = [&f](uint16_t id, uint16_t lay, Rect src, Xform xf, int a, uint32_t ver) {
        Op* o = f.add(OpKind::Quad, id);
        if (o) {
            o->layer = lay;
            o->src = src;
            o->xf = xf;
            o->a = a;
            o->version = ver;
        }
        return o;
    };
    auto fill = [&f](uint16_t id, Rect r, uint32_t rgb, int a) {
        Op* o = f.add(OpKind::Fill, id);
        if (o) {
            o->src = r;
            o->rgb = rgb;
            o->a = a;
        }
        return o;
    };
    panel_rect_ = l.kind == MenuLook::Kind::None ? Rect{} : l.panel_src.intersect(kScreen);
    panel_cover_ = l.kind == MenuLook::Kind::Dialog;
    if (!panel_rect_.empty() && !same_rect(panel_rect_, panel_at_)) {
        panel_log_.add(panel_ver_, panel_ver_ + 1, panel_rect_);
        panel_ver_++;
        panel_at_ = panel_rect_;
    }
    quad(kSetupOpPage, kSetupPage, kScreen, Xform{}, 256, page_ver_);
    if (l.kind == MenuLook::Kind::Sheet) {
        fill(kSetupOpScrim, kScreen, l.scrim_rgb, l.scrim_a);
        quad(kSetupOpPanel, kSetupPanel, l.panel_src, l.panel_xf, l.panel_a, panel_ver_);
    } else if (l.kind == MenuLook::Kind::Dialog) {
        fill(kSetupOpScrim, kScreen, l.scrim_rgb, l.scrim_a);
        if (Op* q = quad(kSetupOpPanel, kSetupPanel, l.panel_src, l.panel_xf, l.panel_a, panel_ver_)) {
            q->rgb = kWhite;
            q->rest = l.rest;
        }
    }
    if (!toast_on_)
        return;
    const Toast::Look& t = toast_look_;
    if (Op* o = fill(kSetupOpToastScrim, t.strip, tok::color_black, t.scrim))
        o->clip = kNoClip;
    if (Op* o = quad(kSetupOpToast, kTailToast, {0, 0, kPortraitW, t.h}, Xform::at(0, fx_int(t.y)), alpha256(t.a),
                     toast_ver_)) {
        o->rgb = kWhite;
        o->clip = t.strip;
    }
}

void MenuFrame::take(Buffer& dst, DamageLog& log, uint32_t& ver)
{
    Surface fresh = scratch.surface(), to = dst.surface();
    std::vector<Rect> rs;
    np_diff(fresh, nullptr, to, nullptr, 0, kScreen, rs);
    std::vector<Rect> bands = diff_bands(rs);
    if (bands.empty())
        return;
    for (const Rect& r : bands)
        for (int y = r.y0; y < r.y1; y++)
            std::copy(fresh.row(y) + r.x0, fresh.row(y) + r.x1, to.row(y) + r.x0);
    log.add(ver, ver + 1, bands.data(), (int)bands.size());
    ver++;
}

bool MenuFrame::Src::layer(uint16_t id, LayerRef& r) const
{
    if (id != kSetupPage && id != kSetupPanel)
        return false;
    bool pg = id == kSetupPage;
    if (!pg && frame->panel_rect_.empty())
        return false;
    r.key = tok::key_layer;
    r.keyed = false;
    r.bind = LayerBind::Live;
    r.gen = pg ? frame->page_ver_ : frame->panel_ver_;
    if (pg) {
        r.s = frame->page_.surface();
        r.ox = r.oy = 0;
        r.fmt = LayerFmt::Opaque;
        r.stale_ok = true;
        return true;
    }
    r.s = frame->layer_.surface().view(frame->panel_rect_);
    r.ox = frame->panel_rect_.x0;
    r.oy = frame->panel_rect_.y0;
    r.fmt = frame->panel_cover_ ? LayerFmt::Cover : LayerFmt::Opaque;
    return true;
}

bool MenuFrame::Src::damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const
{
    return id == kSetupPage ? frame->page_log_.span(v0, v1, r) : id == kSetupPanel && frame->panel_log_.span(v0, v1, r);
}

bool MenuFrame::Src::extent(uint16_t id, PaintedExt& e) const
{
    if (id != kTailToast || !frame->toast_on_)
        return false;
    e.r = {0, 0, kPortraitW, frame->toast_look_.h};
    e.version = frame->toast_ver_;
    e.gen = frame->toast_gen_;
    return true;
}

Painted MenuFrame::Src::content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const
{
    if (id != kTailToast || !frame->toast_on_ || v != frame->toast_ver_)
        return Painted::Gone;
    const Toast::Look& l = frame->toast_look_;
    Rect clip{l.clip.x0 + ox, oy, l.clip.x1 + ox, l.h + oy};
    fx fa = a >= 256 ? kOne : (fx)((int64_t)a * kOne / 256);
    return frame->toast_.lines_at(c, frame->fonts_, oy, clip, fa) ? Painted::Done : Painted::Owed;
}

}
