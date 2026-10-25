#pragma once
#include <cstdint>

#include "fx.h"

namespace fd {

enum class Axis : uint8_t { Vertical, Horizontal };

Axis axis_of(int64_t dx, int64_t dy);
bool touch_tap(fx x0, fx y0, fx x1, fx y1);

enum class Swipe : uint8_t { None, Left, Right, Up, Down };

Swipe swipe_of(int64_t dx, int64_t dy);
Swipe swipe_up_of(int64_t dx, int64_t dy);
Swipe swipe_down_of(int64_t dx, int64_t dy);

class Gesture {
public:
    enum class State : uint8_t { Idle, Pending, Vertical, Horizontal, NoCommit };
    enum class Edge : uint8_t { None, Left, Right };

    void reset()
    {
        state_ = State::Idle;
        edge_ = Edge::None;
        vertical_ = down_ = turn_ = turned_ = land_ = false;
    }
    void arm(fx x, fx y, Edge edge = Edge::None, bool bottom = false, bool turn = false);
    void arm_vertical(fx x, fx y, bool down);
    bool move(fx x, fx y);
    Swipe up(fx x, fx y);
    void cancel()
    {
        if (state_ != State::Idle)
            state_ = State::NoCommit;
    }
    State state() const { return state_; }
    Edge edge() const { return edge_; }
    bool turned() const { return turned_; }
    fx origin_x() const { return x0_; }
    Swipe commit_at(fx x, fx y) const;
    void keep() { turn_ = false; }

private:
    bool turn(fx x, fx y);

    State state_ = State::Idle;
    fx x0_ = 0, y0_ = 0, ax_ = 0, ay_ = 0, px_ = 0, py_ = 0, lx_ = 0, ly_ = 0;
    Edge edge_ = Edge::None;
    bool bottom_ = false, vertical_ = false, down_ = false, turn_ = false, turned_ = false, land_ = false;
};

}
