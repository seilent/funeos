#pragma once
#include <algorithm>
#include <cstdint>

#include "../board/board.h"
#include "curves.h"

namespace fd {

using pos64 = int64_t;

constexpr pos64 pos_u(fx u) { return (pos64)u; }
constexpr pos64 pos_int(int64_t u) { return u << kFxBits; }
inline int px64(pos64 u) { return (int)((((u * ppu()) >> kFxBits) + kHalf) >> kFxBits); }
inline pos64 px_pos(int64_t y) { return y * ((pos64)1 << 32) / ppu(); }

class Velocity {
public:
    void clear() { n_ = 0; }
    void add(int64_t ms, fx y);
    int64_t per_s() const;
    int64_t moved_at() const { return n_ ? s_[moved()].ms : 0; }
    int64_t last_at() const { return n_ ? s_[n_ - 1].ms : 0; }
    bool stilled() const { return moved() < n_ - 2; }

private:
    struct S {
        int64_t ms;
        fx y;
    };
    int moved() const;
    static constexpr int kCap = 32;
    S s_[kCap];
    int n_ = 0;
};

class Follow {
public:
    static constexpr int kPeriod = board::kTouchReportMs;

    void start(int64_t ms, fx v)
    {
        s_[0] = {ms, v};
        n_ = 1;
    }
    void add(int64_t ms, fx v);
    fx at(int64_t now) const;
    fx newest() const { return s_[n_ - 1].v; }
    int64_t end() const { return s_[n_ - 1].ms + kPeriod; }

private:
    struct S {
        int64_t ms = 0;
        fx v = 0;
    };
    void push(S s);
    S s_[3];
    int n_ = 1;
};

enum class ScrollKind : uint8_t { List, Quickplay, Grid, Rail };
enum class ScrollEdge : uint8_t { Follow, Lead };

class Scroll {
public:
    explicit Scroll(ScrollKind k, ScrollEdge e = ScrollEdge::Follow) : kind_(k), edge_(e) {}

    ScrollKind kind() const { return kind_; }
    void set_limit(pos64 limit);
    void recede(pos64 limit, int64_t now);
    void recede(pos64 limit, int64_t now, int ms, Curve c);
    pos64 limit() const { return limit_; }
    pos64 base() const { return base_; }
    pos64 rests() const { return home_ ? 0 : base_; }
    pos64 pos() const { return pos_; }
    pos64 pos_in() const { return pos_ < 0 ? 0 : pos_ > limit_ ? limit_ : pos_; }
    void set(pos64 p);
    void fit(pos64 limit, pos64 lo, pos64 hi);
    bool shift(pos64 by);
    void carry(pos64 by, pos64 aim, pos64 reach);
    void bound(pos64 lo, pos64 hi)
    {
        lo_ = lo;
        hi_ = hi;
    }
    bool held_back() const { return short_; }

    void begin(fx finger, int64_t at);
    void drag(fx finger, int64_t at, int64_t v_finger = 0);
    void begin_map(fx finger, int64_t at, pos64 room, pos64 track, pos64 floor = 0);
    void remap(pos64 room, pos64 track);
    void aside(bool on) { aside_ = on; }
    void again()
    {
        if (map_held() && !line_)
            follow(at_finger_);
    }
    bool mapped() const { return track_ > 0; }
    bool map_held() const { return mapped() && held_; }
    pos64 map_aim() const { return std::clamp<pos64>(place(at_finger_), std::max<pos64>(floor_, 0), limit_); }
    bool late() const { return late_ >= 0; }
    void catch_up()
    {
        late_ = std::min(late_, limit_);
        pos_ = std::max(std::min(late_, hi_), std::max<pos64>(lo_, 0));
        late_ = pos_ == late_ ? -1 : late_;
    }
    pos64 late_by() const { return late() ? late_ - pos_ : 0; }
    void give_up() { late_ = -1; }
    void end_drag();
    void release(int64_t now, int64_t v_finger);
    void release(int64_t now, const Velocity& v);
    void animate(int64_t now, pos64 to, int ms, Curve c);
    bool hold(int64_t now);
    void later(int64_t ms);
    int anim_ms() const { return anim_ms_; }
    uint32_t anims() const { return anims_; }
    void lift(int64_t now, pos64 by, int ms, Curve c, bool home = false);
    void drop(int64_t now, int ms, Curve c);
    bool step(int64_t now);
    void stop();
    void freeze() { halt(); }
    bool grab(int64_t at);
    bool land();
    void park();
    void unpark(bool shown, int64_t now);
    bool parked() const { return parked_; }
    bool owes() const { return owes_; }

    bool flinging() const { return fling_; }
    bool following() const { return line_; }
    bool animating() const { return anim_; }
    bool returning() const { return back_; }
    bool moving() const { return fling_ || anim_ || back_ || line_; }
    bool to_end() const { return dropping_ && drop_end_; }
    int64_t velocity() const { return v_; }
    pos64 aim() const;
    pos64 target() const { return anim_ || owes_ ? to_ : back_ ? end() : pos_; }
    pos64 rest() const { return fling_ ? (glide_to_ < 0 ? 0 : glide_to_ > limit_ ? limit_ : glide_to_) : target(); }

private:
    bool write(pos64 p);
    bool settle();
    void unlift();
    bool ends() const;
    pos64 end() const { return (back_ && kind_ == ScrollKind::List ? sink_ : pos_) < 0 ? 0 : limit_; }
    pos64 outside() const;
    pos64 room_past() const;
    pos64 drag_room() const;
    pos64 glide_end() const;
    void halt();
    void drop_line() { line_ = let_ = false; }
    void unmap()
    {
        track_ = 0;
        aside_ = false;
    }
    bool let_out() const { return kind_ == ScrollKind::List && let_ && outside(); }
    pos64 place(fx finger) const
    {
        pos64 by = (pos64)finger - start_finger_;
        return !track_  ? start_pos_ - by
               : aside_ ? from_pos_
                        : start_pos_ + by * (room_map_ / track_) + by * (room_map_ % track_) / track_;
    }
    void follow(fx finger);
    void release(int64_t now, int64_t v_finger, int64_t clock);
    void lift_off(int64_t now, int64_t v_finger, pos64 owed = 0);
    void let_go();
    void start_back(pos64 depth, int64_t at, int64_t in);
    bool step_back(int64_t now);
    bool step_tail(int64_t now, int64_t span, bool pay);
    bool cross(int64_t now, int64_t v, pos64 p, int64_t since);

    ScrollKind kind_;
    ScrollEdge edge_;
    bool back_ = false, held_ = false, past_ = false, short_ = false, parked_ = false, owes_ = false;
    pos64 lo_ = INT64_MIN, hi_ = INT64_MAX;
    pos64 pos_ = 0, limit_ = 0, base_ = 0, reach_ = 0, rest_ = 0, fit_at_ = -1;
    bool dropping_ = false, drop_end_ = false, home_ = false, outside_ = false;
    pos64 sink_ = 0, rem_ = 0, pull_ = -1, room_ = 0;
    int64_t back_at_ = 0, sink_in_ = 0;
    pos64 start_pos_ = 0;
    fx start_finger_ = 0, at_finger_ = 0, from_finger_ = 0;
    pos64 room_map_ = 0, track_ = 0, from_pos_ = 0, floor_ = 0, late_ = -1;
    bool aside_ = false;
    Follow finger_;
    int64_t finger_v_ = 0;
    bool line_ = false, let_ = false;
    bool fling_ = false, anim_ = false, from_move_ = false, wait_ = false, owed_wait_ = false;
    uint32_t anims_ = 0;
    int64_t v_ = 0, last_ = 0;
    pos64 owed_ = 0;
    int coast_ms_ = 0, ease_ms_ = 0;
    int tail_steps_ = 0, tail_left_ = 0;
    int64_t tail_mark_ = 0;
    pos64 from_ = 0, to_ = 0, glide_to_ = 0;
    int64_t anim_start_ = 0;
    int anim_ms_ = 0;
    fx anim_c_ = 0;
    Curve curve_ = Curve::Linear;
};

int64_t fling_velocity(int64_t v_finger);
bool glide_running(int64_t now);

}
