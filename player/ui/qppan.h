#pragma once
#include "../core/fx.h"
#include "../gfx/warp.h"
#include "tokens.h"

namespace fd {

constexpr int kPanSmallDiv = 8;

inline bool pan_tap_small(Rect bounds, Rect busy)
{
    auto area = [](Rect r) { return r.empty() ? 0 : (int64_t)(r.x1 - r.x0) * (r.y1 - r.y0); };
    Rect b = bounds.intersect(kScreen);
    return (area(b) - area(b.intersect(busy))) * kPanSmallDiv <= area(kScreen);
}

inline Projection qp_projection(fx p)
{
    Projection pr;
    pr.x = std_to_px(fx_mul(kOne - p, tok::qpPeekX));
    pr.y = std_to_px(fx_mul(kOne - p, tok::qpPeekY));
    pr.scale = tok::qpPeekScale + fx_mul(kOne - tok::qpPeekScale, p);
    return pr;
}

inline fx peek_tap_x()
{
    fx right = tok::qpPeekX + fx_mul(tok::qpW, tok::qpPeekScale);
    return ((tok::qpPeekX > 0 ? tok::qpPeekX : 0) + right) / 2;
}

inline fx peek_tap_y() { return tok::qpPeekY + fx_mul(tok::canvasH, tok::qpPeekScale) / 2; }

inline Projection menu_projection(fx p)
{
    Projection pr;
    pr.x = std_to_px(fx_mul(p, tok::motion_quickplayMenuX));
    pr.y = std_to_px(fx_mul(p, tok::motion_quickplayMenuY));
    pr.scale = kOne + fx_mul(p, tok::motion_quickplayScale - kOne);
    pr.angle = fx_mul(p, tok::motion_quickplayAngle);
    pr.hinge = fx_floor(kPortraitW * pr.scale);
    pr.d = std_px(tok::motion_perspective);
    return pr;
}

}
