#pragma once
#include "../core/fx.h"
#include "../gfx/warp.h"
#include "size.h"
#include "tokens.h"

namespace fd {

constexpr int kPanSmallDiv = 8;

struct HomeLay {
    fx text_x, bar_x, ring_x, ring_y, ring_hit_bottom, first, pitch, mark_y;
    fx qp_edge, qp_tile, qp_w, qp_text_x;
    fx peek_x, peek_y, peek_scale, peek_alpha, peek_tap_x, menu_px, menu_py, menu_scale, menu_angle;
    fx qp_lead, qp_swing;
};

constexpr HomeLay home_lay()
{
    const bool land = landscape();
    HomeLay l{};
    fx menu_x = land ? tok::homeMenuXLand : 0;
    l.first = land ? tok::homeFirstBaselineLand : tok::homeFirstBaseline;
    l.pitch = land ? tok::homePitchLand : tok::homePitch;
    l.mark_y = land ? tok::homeWatermarkBaselineLand : tok::homeWatermarkBaseline;
    l.text_x = menu_x + tok::homeTextX;
    l.bar_x = menu_x + tok::homeBarX;
    l.ring_x = menu_x + tok::homeRingX;
    l.ring_y = tok::homeRingY - tok::homeFirstBaseline + l.first;
    l.ring_hit_bottom = tok::homeRingHitBottom - tok::homeFirstBaseline + l.first;
    l.qp_edge = land ? tok::qpEdgeLand : tok::qpEdge;
    l.qp_tile = land ? tok::qpTileLand : tok::qpTile;
    l.qp_w = land ? tok::qpWLand : tok::qpW;
    l.qp_text_x = tok::qpTextX + l.qp_edge - tok::qpEdge;
    l.peek_x = land ? 0 : tok::qpPeekX;
    l.peek_y = land ? 0 : tok::qpPeekY;
    l.peek_scale = land ? kOne : tok::qpPeekScale;
    l.peek_alpha = land ? tok::motion_quickplayAlpha : tok::qpPeekAlpha;
    fx peek_right = l.peek_x + fx_mul(l.qp_w, l.peek_scale);
    l.peek_tap_x = land ? l.qp_edge / 2 : ((l.peek_x > 0 ? l.peek_x : 0) + peek_right) / 2;
    l.menu_px = land ? 0 : tok::motion_quickplayMenuX;
    l.menu_py = land ? 0 : tok::motion_quickplayMenuY;
    l.menu_scale = land ? kOne : tok::motion_quickplayScale;
    l.menu_angle = land ? 0 : tok::motion_quickplayAngle;
    l.qp_lead = land ? 0 : tok::motion_quickplayLead;
    l.qp_swing = land ? 0 : tok::motion_quickplaySwing;
    return l;
}

inline bool pan_tap_small(Rect bounds, Rect busy)
{
    auto area = [](Rect r) { return r.empty() ? 0 : (int64_t)(r.x1 - r.x0) * (r.y1 - r.y0); };
    Rect b = bounds.intersect(kScreen);
    return (area(b) - area(b.intersect(busy))) * kPanSmallDiv <= area(kScreen);
}

inline bool pan_identity(const Projection& p) { return p.x == 0 && p.y == 0 && p.scale == kOne && p.angle == 0; }

inline Projection qp_projection(fx p)
{
    constexpr HomeLay l = home_lay();
    fx s = kOne - p, mid = fx_mul(s, p);
    Projection pr;
    pr.x = std_to_px(fx_mul(s, l.peek_x) + fx_mul(mid, l.qp_swing));
    pr.y = std_to_px(fx_mul(s + fx_mul(mid, l.qp_lead), l.peek_y));
    pr.scale = l.peek_scale + fx_mul(kOne - l.peek_scale, p);
    return pr;
}

inline fx peek_tap_x() { return home_lay().peek_tap_x; }

inline fx peek_tap_y()
{
    constexpr HomeLay l = home_lay();
    return l.peek_y + fx_mul(tok::canvasH, l.peek_scale) / 2;
}

constexpr int qp_rows() { return kPortraitH; }

constexpr int kPlayingPx = std_px(home_lay().qp_w) - std_px(home_lay().qp_edge);

inline Projection menu_projection(fx p)
{
    constexpr HomeLay l = home_lay();
    Projection pr;
    pr.x = std_to_px(fx_mul(p, l.menu_px));
    pr.y = std_to_px(fx_mul(p, l.menu_py));
    pr.scale = kOne + fx_mul(p, l.menu_scale - kOne);
    pr.angle = fx_mul(p, l.menu_angle);
    pr.hinge = fx_floor(kPortraitW * pr.scale);
    pr.d = std_px(tok::motion_perspective);
    return pr;
}

}
