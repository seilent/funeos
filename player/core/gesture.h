#pragma once
#include <cstdint>

#include "fx.h"

namespace fd {

enum class Axis : uint8_t { Vertical, Horizontal };

Axis axis_of(int64_t dx, int64_t dy);
bool touch_tap(fx x0, fx y0, fx x1, fx y1);

enum class Swipe : uint8_t { None, Left, Right, Up, Down };

Swipe swipe_of(int64_t dx, int64_t dy);
bool steep(int64_t dx, int64_t dy);
Swipe swipe_up_of(int64_t dx, int64_t dy);
Swipe swipe_down_of(int64_t dx, int64_t dy);

class DragStart {
public:
    enum class Step : uint8_t { Wait, Aside, Start, Catch, Follow };

    void press(fx x, fx y, int64_t ms, bool caught)
    {
        x0_ = x;
        y0_ = y_ = y;
        ms0_ = ms_ = ms;
        caught_ = caught;
    }
    Step move(fx x, fx y, int64_t ms, bool on);
    void drop() { caught_ = false; }
    bool stops() const { return caught_; }
    fx y() const { return y_; }
    int64_t ms() const { return ms_; }

private:
    fx x0_ = 0, y0_ = 0, y_ = 0;
    int64_t ms0_ = 0, ms_ = 0;
    bool caught_ = false;
};

class Gesture {
public:
    enum class State : uint8_t { Idle, Pending, Vertical, Horizontal, NoCommit };
    enum class Edge : uint8_t { None, Left, Right };

    void reset()
    {
        state_ = State::Idle;
        edge_ = Edge::None;
        vertical_ = down_ = turn_ = turned_ = land_ = kept_ = false;
        start_.drop();
    }
    void caught()
    {
        if (state_ == State::Pending && !turn_)
            start_.press(x0_, y0_, start_.ms(), true);
    }
    bool stops() const { return state_ == State::Vertical && start_.stops(); }
    fx start_y() const { return start_.y(); }
    int64_t start_ms() const { return start_.ms(); }
    void arm(fx x, fx y, Edge edge = Edge::None, bool bottom = false, bool turn = false, int64_t ms = 0);
    void arm_vertical(fx x, fx y, bool down, int64_t ms = 0);
    bool move(fx x, fx y, int64_t ms = 0);
    Swipe up(fx x, fx y, int64_t ms = 0, bool bare = false);
    Swipe lift_commit(fx x, fx y, int64_t ms, bool bare, bool& turned, fx& lift) const;
    fx lift_x() const { return lift_x_; }
    void cancel()
    {
        if (state_ != State::Idle)
            state_ = State::NoCommit;
    }
    State state() const { return state_; }
    Edge edge() const { return edge_; }
    bool turned() const { return turned_; }
    fx origin_x() const { return x0_; }
    fx last_x() const { return last_.x; }
    Swipe commit_at(fx x, fx y) const;
    void keep() { kept_ = true; }

private:
    struct Sample {
        fx x = 0, y = 0;
        int64_t ms = 0;
    };

    bool turn(fx x, fx y);
    bool lift_point(int64_t ms, bool bare, fx& x, fx& y) const;

    State state_ = State::Idle;
    fx x0_ = 0, y0_ = 0, ax_ = 0, ay_ = 0, px_ = 0, py_ = 0, lx_ = 0, ly_ = 0, lift_x_ = 0;
    Sample prev_, last_;
    DragStart start_;
    int samples_ = 0;
    Edge edge_ = Edge::None;
    bool bottom_ = false, vertical_ = false, down_ = false, turn_ = false, turned_ = false, land_ = false;
    bool kept_ = false;
};

}
