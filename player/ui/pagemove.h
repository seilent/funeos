#pragma once
#include <climits>
#include <cstdint>
#include <vector>

#include "../core/curves.h"
#include "../core/fx.h"

namespace fd {

enum class MoveKind : uint8_t { T2, T2n, T4h, T4n, T3, T4, T3m, T4m, T7, T8, T3c, T3a, T4a, None };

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
    NpIn,
    NpOut,
    NpLeave,
    NpEdge,
    NpPeek,
    NpMusic,
    NpUnder,
    NpPhoto,
    Count
};

enum class Prop : uint8_t { A, S, X, Y, R, Count };

enum class ContentForm : uint8_t { Zoom, Step, Rest };

enum class WordLeg : uint8_t { HomeOpen, HomeBack, Push, Pop, Grow, Shrink, Hold };

enum class MorphKind : uint8_t { None, Pivot, Row };

enum class NpForm : uint8_t { Page, Front, Ring };

struct Leg {
    Part part = Part::Leave;
    Prop prop = Prop::A;
    fx from = 0, to = 0;
    int delay = 0, dur = 0;
    Curve curve = Curve::Linear;
    int pin = 0;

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
    ContentForm hub_rows = ContentForm::Zoom;
    ContentForm page_rows = ContentForm::Zoom;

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
    MorphKind morph_kind = MorphKind::None;
    bool rows = false;
    bool retarget = false;
    fx row_ascent = 0, row_band = 0, rows_dx = 0;
    bool row_live = false;
    int end_at = 0;
    NpForm np_form = NpForm::Page;
    bool np_cut = false;
    fx np_x = 0, np_y = 0, np_left = 0, np_right = 0, np_back = 0;
    bool col_hold = false, tile_back = false;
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
    void shift(Part p, int ms, int64_t from = INT64_MIN);
    void hold(Part p) { held_ |= 1u << (int)p; }
    bool held(Part p) const { return held_ >> (int)p & 1; }
    int release(Part p, int64_t at);
    int release_words(int64_t at);
    int word_end() const { return word_end_; }
    int word_legs(WordLeg k, const MoveEnds& e, int delay = 0);
    void np_shift(int ms);
    void np_pop(int delay);
    static int np_ink(NpForm form, const MoveForms& f);
    void set(Part p, Prop q, fx v);
    void from(Part p, Prop q, fx v);
    void add(const Leg& l);
    const std::vector<Leg>& legs() const { return legs_; }

private:
    void ramp(Part p, Prop q, fx from, fx to, int delay, int dur, Curve c);
    void step(Part p, Prop q, fx from, fx to, int delay);
    void page_in(const MoveEnds& e, const MoveForms& f);
    void rows_in(const MoveEnds& e, const MoveForms& f);
    void pop_in(const MoveEnds& e, const MoveForms& f);
    void tie(Part p) { tied_ |= 1u << (int)p; }
    fx eval(const Leg& l, int64_t e) const;
    void np_legs(MoveKind k, const MoveEnds& e, const MoveForms& f);
    void finish();
    void col_legs(const MoveEnds& e, const MoveForms& f);
    void art_legs(const MoveEnds& e, const MoveForms& f);
    void art_back_legs(const MoveEnds& e, const MoveForms& f);
    void tile_back(const MoveEnds& e);

    MoveKind kind_ = MoveKind::T3;
    int64_t t0_ = 0;
    int swap_ = 0, end_ = 0;
    int end_at_ = 0, word_end_ = 0;
    uint32_t held_ = 0, tied_ = 0;
    bool live_ = false, reversed_ = false, morph_ = true;
    std::vector<Leg> legs_;
    fx base_[(int)Part::Count][(int)Prop::Count] = {};
};

}
