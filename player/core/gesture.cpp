#include "gesture.h"

namespace fd {

namespace {

int64_t mag(int64_t v) { return v < 0 ? -v : v; }

}

Axis axis_of(int64_t dx, int64_t dy) { return mag(dy) < mag(dx) ? Axis::Horizontal : Axis::Vertical; }

bool touch_tap(fx x0, fx y0, fx x1, fx y1)
{
    int64_t dx = (int64_t)x1 - x0, dy = (int64_t)y1 - y0;
    int64_t slop = tok::touchSlop;
    return dx * dx + dy * dy <= slop * slop;
}

Swipe swipe_of(int64_t dx, int64_t dy)
{
    if (mag(dx) <= tok::gesture_swipe || mag(dx) * 10 <= mag(dy) * 14)
        return Swipe::None;
    return dx < 0 ? Swipe::Left : Swipe::Right;
}

void Gesture::arm(fx x, fx y, bool edge)
{
    state_ = State::Pending;
    x0_ = x;
    y0_ = y;
    edge_ = edge;
}

bool Gesture::move(fx x, fx y)
{
    if (state_ != State::Pending || touch_tap(x0_, y0_, x, y))
        return false;
    state_ = axis_of((int64_t)x - x0_, (int64_t)y - y0_) == Axis::Horizontal ? State::Horizontal : State::Vertical;
    return true;
}

Swipe Gesture::up(fx x, fx y)
{
    State s = state_;
    state_ = State::Idle;
    if (s != State::Pending && s != State::Horizontal)
        return Swipe::None;
    return swipe_of((int64_t)x - x0_, (int64_t)y - y0_);
}

}
