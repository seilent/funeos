#pragma once
#include <cstdint>
#include <vector>

#include "../core/curves.h"
#include "../core/fx.h"

namespace fd {

enum class MoveKind : uint8_t { T2, T2n, T4h, T4n, T3, T4, T3m, T4m };

enum class Part : uint8_t {
    Leave,
    LeaveHeader,
    LeavePivots,
    LeaveGround,
    LeaveWord,
    Content,
    Header,
    Zoom,
    Pivots,
    Ground,
    Word,
    Look,
    Home,
    Sub,
    Peek,
    Tile,
    Count
};

enum class Prop : uint8_t { A, S, X, Y, R, Count };

enum class ContentForm : uint8_t { Zoom, Step, Rest };

struct Leg {
    Part part = Part::Leave;
    Prop prop = Prop::A;
    fx from = 0, to = 0;
    int delay = 0, dur = 0;
    Curve curve = Curve::Linear;

    fx at(int64_t e) const;
    int64_t end() const { return (int64_t)delay + dur; }
};

struct MoveForms {
    bool leave_fade = true;
    ContentForm content = ContentForm::Zoom;
    bool chrome_slide = true;
    bool header_zoom = true;
    bool t3m_fade = true;
    bool word_morph = true;

    static MoveForms board();
};

struct MoveEnds {
    fx pivot_x = 0, pivot_y = 0;
    fx word_s0 = kOne, word_s1 = kOne, word_x0 = 0, word_x1 = 0, word_y0 = 0, word_y1 = 0;
    fx tile_s0 = kOne, tile_s1 = kOne, tile_x0 = 0, tile_x1 = 0, tile_y0 = 0, tile_y1 = 0;
    fx peek0 = 0, peek1 = 0, sub = kOne;
    fx morph_s0 = kOne, morph_s1 = kOne, morph_x0 = 0, morph_x1 = 0, morph_y0 = 0, morph_y1 = 0;
    bool morph = false, morph_header_in = false, morph_header_out = false;
    bool grounds = false;
    bool zoom = true;
    bool pivots = true;
    bool word = false;
};

class PageMove {
public:
    void start(MoveKind k, int64_t t0, const MoveEnds& e, const MoveForms& f);
    void stop() { live_ = false; }
    bool live() const { return live_; }
    MoveKind kind() const { return kind_; }
    int64_t t0() const { return t0_; }
    int64_t swap_at() const { return t0_ + swap_; }
    int64_t end_at() const { return t0_ + end_; }
    bool reversed() const { return reversed_; }
    fx at(Part p, Prop q, int64_t t) const;
    bool has(Part p, Prop q) const { return leg(p, q) != nullptr; }
    const Leg* leg(Part p, Prop q) const;
    bool moving(Part p, int64_t t) const;
    int64_t part_end(Part p) const;
    void reverse(int64_t now);
    void shift(Part p, int ms);
    void set(Part p, Prop q, fx v);
    void from(Part p, Prop q, fx v);
    void add(const Leg& l);
    const std::vector<Leg>& legs() const { return legs_; }

private:
    void ramp(Part p, Prop q, fx from, fx to, int delay, int dur, Curve c);
    void step(Part p, Prop q, fx from, fx to, int delay);
    void page_in(const MoveEnds& e, const MoveForms& f);
    void finish();

    MoveKind kind_ = MoveKind::T3;
    int64_t t0_ = 0;
    int swap_ = 0, end_ = 0;
    bool live_ = false, reversed_ = false;
    std::vector<Leg> legs_;
    fx base_[(int)Part::Count][(int)Prop::Count] = {};
};

}
