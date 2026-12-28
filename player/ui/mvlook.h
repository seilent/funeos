#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "../core/fx.h"
#include "../gfx/font.h"
#include "tokens.h"

namespace fd {

enum class MvStyle : uint8_t { Classic, SoftFocus, Headline, Pillars, Letterbox, Manuscript, Grayscale, Stage, Tape,
                               Poster, Hud, Count };
enum class MvRole : uint8_t { Intro, Verse, Pre, PreEnd, Post, Chorus, Tail, Bridge, LastVerse, GapEnd, Outro, Count };
enum class MvForm : uint8_t { Column, Row, Lead, BigRow, Block, Card, Edge };
enum class MvPlace : uint8_t { Band, Row, Home, Edge };
enum class MvEvKind : uint8_t { Fill, Wash, Flash, Blur, Bars, Sprite, Card, Prism, Mono, Border, Spot };
enum class MvEvGroup : uint8_t { Ground, Under, Over };
enum class MvMark : uint8_t { TrackStart, TrackEnd, Entry, LineStart, Change, GapStart, GapEnd, Page };
enum class MvBoxKind : uint8_t { None, Bar, Under, Pill, Rules, Rule, Grid, Disc, Beads, Bubble, Cell, Side, Hair };
enum class MvShape : uint8_t { Leaf, Petal, Star, Lamp, Glow, Arc, Dot, Disc };
enum class MvStep : uint8_t { Line, Block };
enum class MvField : uint8_t { Title, Artist, Album, Header, Label, Count, Song };
enum class MvFace : uint8_t { Lyric, Serif, Sans };
enum class MvPageSpan : uint8_t { Intro, Outro, Both };
enum class MvPass : uint8_t { Cut, Fade, Blur, BlurFade };

inline constexpr uint8_t kMvAny = 0xFF, kMvNone = 0xFF, kMvSlotMax = 6, kMvPageMax = 12, kMvToneMax = 8;
inline constexpr uint8_t kMvLeft = 0, kMvMid = 1, kMvRight = 2, kMvTop = 0, kMvBottom = 2;
inline constexpr const char* kMvRandom = "random";

constexpr uint8_t mv_anchor(uint8_t x, uint8_t y) { return (uint8_t)(x + 3 * y); }
constexpr fx mv_fr(double v) { return (fx)(v * kOne + (v < 0 ? -0.5 : 0.5)); }

struct MvPart {
    MvPlace place = MvPlace::Band;
    fx ax = 0, ay = 0;
    uint8_t anchor = 0;
    fx stop = 0;
};

struct MvCurve {
    const fx (*pts)[2] = nullptr;
    uint8_t n = 0;
    fx width = 0, dash = 0, gap = 0;
    int32_t at_ms = 0, ms = 0;
    uint32_t rgb = 0;
    bool keep = false;
};

struct MvRamp {
    const fx (*side)[2] = nullptr;
    uint8_t n_side = 0;
    const fx (*low)[2] = nullptr;
    uint8_t n_low = 0;
};

struct MvBox {
    MvBoxKind kind = MvBoxKind::None;
    uint32_t rgb = 0;
    fx w = 0, lead = 0, tail = 0, top = 0, bottom = 0, min_w = 0, ring = 0, dash = 0, gap = 0;
    const MvRamp* ramp = nullptr;
    bool hollow = false;
    fx line = 0;
    fx pad = 0;
};

struct MvKey {
    int32_t ms = 0;
    fx dx = 0, dy = 0;
};

struct MvPop {
    int32_t ms = 0;
    fx z = kOne;
    uint8_t curve = 0;
};

struct MvCount {
    uint8_t from = 0, squares = 0;
    fx tick_ms = 0, gap_ms = 0, size = 0, pitch = 0, drop = 0;
};

struct MvSprite {
    MvShape shape = MvShape::Leaf;
    uint8_t count = 0, turns = 1;
    fx size = 0, speed = 0, fall = 0, spin = 0;
    uint32_t rgb = 0;
    uint16_t alpha = 256;
    fx tall = 0;
};

struct MvTone {
    uint32_t rgb = 0;
    bool panel = false;
};

enum class MvTurned : uint8_t { None, Steps, Word };

struct MvLayout {
    MvForm form = MvForm::Row;
    MvPart part[3] = {};
    uint8_t parts = 1;
    fx size = 0, min_size = 0, kana = 0, lead = 0, pitch = 0, line_pitch = 0, step_x = 0, step_y = 0;
    uint8_t fallback = kMvNone, reveal = 0, lines = 1;
    int8_t bare = -1;
    fx in_ms = 0, move_ms = 0, out_ms = 0, stagger_ms = 0, offset_em = 0;
    MvPart mirror = {};
    uint32_t rgb = 0, rgb_light = 0;
    uint16_t halo = 256;
    uint8_t weight = 0, sides = 7;
    bool rules = false, fade = false, stack = false, wipe = false, apart = false, plain = false, restack = false,
         flush = false;
    fx widen = 0, widen_long = 0, widen_ms = 0, widen_after_ms = 0, drift_em = 0, drift_ms = 0, lead_gap = 0;
    fx drift_y_em = 0;
    MvBox box = {};
    uint8_t stars = kMvNone;
    fx star_x = 0, star_y0 = 0, star_y1 = 0;
    uint8_t glitch = 0, bands = 0;
    fx glitch_ms = 0, glitch_em = 0, arcs = 0, at_ms = 0;
    const MvCurve* curve = nullptr;
    fx latin_min = 0, latin_track = 0, zig = 0;
    fx indent = 0, kana_drop = 0, kana_low = 0;
    bool split = false, single = false;
    uint32_t glow = 0;
    fx glow_em = 0, pop = 0, leave_em = 0, leave_ms = 0;
    fx margin = 0, clear_ms = 0;
    fx part_dy = 0, tall = 0, pop_ms = 0, rows_h = 0;
    uint8_t fill = 0;
    bool flow = false, balance = false, rim = false;
    const MvKey *keys = nullptr, *row_keys = nullptr;
    uint8_t n_keys = 0, blink = 0, key_up = 0;
    const MvPop* pops = nullptr;
    uint8_t n_pops = 0;
    bool kept = false;
    fx part_dx = 0, wrap = 0, piece_pitch = 0;
    uint8_t cols = 0;
    const MvCount* count = nullptr;
    const char* cursor = nullptr;
    fx cursor_ms = 0, flicker_ms = 0;
    bool typed = false, shuffle = false, join = false, sweep = false;
    fx spread = 0, spread_gap = 0, spread_ms = 0;
    int8_t turn = 0;
    fx part_mid = 0;
    uint8_t flat = kMvNone;
    bool own_y = false;
    fx win_dy = 0;
    bool box_fade = false, shaded = false;
    MvTurned turned = MvTurned::None;
    uint8_t alone = kMvNone, west = kMvNone;
};

struct MvEvent {
    MvEvKind kind = MvEvKind::Fill;
    MvEvGroup group = MvEvGroup::Over;
    MvMark at = MvMark::TrackStart;
    uint8_t run = 0;
    int32_t offset_ms = 0, dur_ms = 0;
    uint8_t curve = 0;
    fx a = 0, b = 0;
    uint32_t rgb = 0;
    MvRole role = MvRole::Count;
    int32_t after_ms = 0, min_ms = 0;
    uint8_t layout = kMvNone, sprite = 0;
    fx top = 0, bottom = 0, side = 0, line = 0;
    int32_t slide_ms = 0, tail_ms = 0;
    bool sharp = false, bare = false, rim = false, sung = false, each = false, shown = false, cut = false,
         reveal = false;
    uint8_t word = kMvNone;
    uint16_t hides = 0;
    fx side_to = 0, top_to = 0, reach = 0;
    bool lead = false, still = false;
    int32_t last_ms = 0;
    uint8_t held = kMvNone;
    bool pre_span = false;
};

struct MvTitleRow {
    MvField field = MvField::Title;
    const char *label = nullptr, *joiner = nullptr;
    fx gap = 0, track = 0;
    uint8_t label_align = kMvLeft, name_align = kMvLeft;
    MvFace face = MvFace::Lyric;
    Weight weight = Weight::Light;
    Case tcase = Case::Mixed;
    uint8_t layout = kMvNone;
    MvPageSpan span = MvPageSpan::Both;
    uint8_t label_layout = kMvNone;
    MvFace label_face = MvFace::Lyric;
    Weight label_weight = Weight::Light;
    fx label_track = 0;
    bool stack = false;
};

struct MvPageLen {
    int32_t fixed_ms = 0, glyph_ms = 0, hold_ms = 0;
};

struct MvPageKey {
    int32_t ms = 0;
    fx z = kOne, dx = 0, dy = 0;
    int8_t turn = 0;
    uint8_t curve = 0;
};

struct MvPage {
    MvPageSpan span = MvPageSpan::Intro;
    const MvTitleRow* rows = nullptr;
    uint8_t n_rows = 0;
    MvPageLen len, min;
    bool rest = false, keep = false;
    uint8_t drop = 0;
    MvPass in = MvPass::Cut, out = MvPass::Cut;
    int32_t in_ms = 0, out_ms = 0, lead_ms = 0, zoom_ms = 0;
    fx zoom_to = kOne, zoom_x = kHalf, zoom_y = kHalf, slide = 0;
    uint8_t zoom_curve = 0, frame = kMvNone, slide_curve = 0;
    const MvPageKey* keys = nullptr;
    uint8_t n_keys = 0;
    bool from_reveal = false, zoom_box = false;
    int32_t late_ms = 0;
    bool under_card = false;
    uint8_t instead = kMvNone;
};

struct MvDeckSet {
    MvRole role = MvRole::Verse;
    const uint8_t* deck[2] = {};
    const uint8_t* lines = nullptr;
    uint8_t n = 0;
    MvStep step = MvStep::Line;
    uint8_t span = kMvAny, run = kMvAny;
    bool last_run = false, cycle = false;
    uint8_t end = 0;
};

struct MvSpanRole {
    uint8_t span = kMvNone;
    MvRole role = MvRole::Count;
};

enum class MvCut : uint8_t { Pair, Line, Block, Span, Join };
enum class MvBase : uint8_t { Rest, Tight, Fill };

struct MvHold {
    int32_t ms = 0, least_ms = 0, fill_ms = 0;
};

struct MvCamMove {
    fx step = 0;
    uint8_t cuts = 0, part = kMvAny;
    fx at = 0, cut_step = 0;
    int32_t at_ms = 0, every_ms = 0;
    MvBase base = MvBase::Rest;
    fx zoom = 0, from = 0, x = 0, y = 0, tilt_x = 0, tilt_y = 0, roll = 0, lean = 0, out_zoom = 0, out_y = 0;
    int32_t tau_ms = 0, tilt_ms = 0, lean_ms = 0, out_ms = 0;
    bool face = false, lean_main = false, once = false;
    constexpr MvCamMove on(MvBase b) const
    {
        MvCamMove m = *this;
        m.base = b;
        return m;
    }
    constexpr MvCamMove zooms(fx rate) const
    {
        MvCamMove m = *this;
        m.zoom = rate;
        return m;
    }
    constexpr MvCamMove drifts(fx dx, fx dy) const
    {
        MvCamMove m = *this;
        m.x = dx;
        m.y = dy;
        return m;
    }
    constexpr MvCamMove settles(fx start, int32_t tau) const
    {
        MvCamMove m = *this;
        m.from = start;
        m.tau_ms = tau;
        return m;
    }
    constexpr MvCamMove tilts(fx dx, fx dy, int32_t tau) const
    {
        MvCamMove m = *this;
        m.tilt_x = dx;
        m.tilt_y = dy;
        m.tilt_ms = tau;
        return m;
    }
    constexpr MvCamMove faces() const
    {
        MvCamMove m = *this;
        m.face = true;
        return m;
    }
    constexpr MvCamMove rolls(fx deg) const
    {
        MvCamMove m = *this;
        m.roll = deg;
        return m;
    }
    constexpr MvCamMove leans(fx deg, int32_t tau) const
    {
        MvCamMove m = *this;
        m.lean = deg;
        m.lean_ms = tau;
        return m;
    }
    constexpr MvCamMove leans_main(fx deg) const
    {
        MvCamMove m = *this;
        m.lean = deg;
        m.lean_main = true;
        return m;
    }
    constexpr MvCamMove exits(int32_t ms, fx to, fx dy = 0) const
    {
        MvCamMove m = *this;
        m.out_ms = ms;
        m.out_zoom = to;
        m.out_y = dy;
        return m;
    }
    constexpr MvCamMove first() const
    {
        MvCamMove m = *this;
        m.once = true;
        return m;
    }
    constexpr MvCamMove steps(fx by) const
    {
        MvCamMove m = *this;
        m.step = by;
        return m;
    }
    constexpr MvCamMove cut_in(uint8_t n, fx share, int32_t off_ms = 0, int32_t apart_ms = 0, uint8_t deck = kMvAny,
                               fx by = 0) const
    {
        MvCamMove m = *this;
        m.cuts = n;
        m.at = share;
        m.at_ms = off_ms;
        m.every_ms = apart_ms;
        m.part = deck;
        m.cut_step = by;
        return m;
    }
};

struct MvCamRow {
    MvCut cut = MvCut::Pair;
    int32_t least_ms = 0, most_ms = 0, reframe_ms = 0;
    const MvCamMove* moves = nullptr;
    const uint8_t* cycle = nullptr;
    uint8_t n_moves = 0, n_cycles = 0;
};

template <size_t M, size_t C>
constexpr MvCamRow mv_row(MvCut cut, int32_t least_ms, int32_t most_ms, int32_t reframe_ms, const MvCamMove (&moves)[M],
                          const uint8_t (&cycle)[C])
{
    MvCamRow r;
    r.cut = cut;
    r.least_ms = least_ms;
    r.most_ms = most_ms;
    r.reframe_ms = reframe_ms;
    r.moves = moves;
    r.cycle = cycle;
    r.n_moves = (uint8_t)M;
    r.n_cycles = (uint8_t)C;
    return r;
}

static_assert((int)MvRole::Count == 11, "every line role has a camera row");

struct MvCam {
    const MvCamRow* rows = nullptr;
    uint8_t n_rows = 0;
    uint8_t map[(int)MvRole::Count] = {kMvNone, kMvNone, kMvNone, kMvNone, kMvNone, kMvNone,
                                       kMvNone, kMvNone, kMvNone, kMvNone, kMvNone};
    bool track = false;
    const MvHold* hold = nullptr;
};

constexpr bool mv_cam_valid(const MvCam& c, fx rest, fx reframe, fx roll)
{
    if (c.hold && (c.hold->least_ms <= 0 || c.hold->least_ms > c.hold->ms || c.hold->fill_ms < 0))
        return false;
    double z = rest / 65536.0, tight = z * (reframe / 65536.0), eps = 1e-3;
    auto inside = [&](double s) { return s >= 1 - eps && s <= tight + eps; };
    for (uint8_t i = 0; i < c.n_rows; i++)
        for (uint8_t j = 0; j < c.rows[i].n_moves; j++) {
            const MvCamMove& m = c.rows[i].moves[j];
            double base = m.base == MvBase::Tight ? tight : m.base == MvBase::Fill ? 1 : z,
                   deg = roll / 65536.0 + eps, l = m.lean / 65536.0, r = m.roll / 65536.0;
            if (m.from < 0 || m.tau_ms < 0 || m.tilt_ms < 0 || m.lean_ms < 0 || m.out_ms < 0 || m.out_zoom < 0 ||
                (m.from && !m.tau_ms) || ((m.tilt_x || m.tilt_y) && !m.tilt_ms) ||
                (m.lean && !m.lean_main && !m.lean_ms) || (m.lean_ms && !m.lean) || (m.lean_main && !m.lean) ||
                ((m.out_zoom || m.out_y) && !m.out_ms) || (m.out_ms && !m.out_zoom && !m.out_y))
                return false;
            if ((r < 0 ? -r : r) + (l < 0 ? -l : l) > deg || (m.face && (m.from || m.zoom || m.roll || m.lean)))
                return false;
            if ((m.step && !inside(z * (m.step / 65536.0))) || (m.cut_step && !inside(z * (m.cut_step / 65536.0))))
                return false;
            if (!m.step && m.from && (m.base == MvBase::Tight || !inside(base * (m.from / 65536.0))))
                return false;
            if (!m.step && m.out_zoom && !inside(base * (m.out_zoom / 65536.0)))
                return false;
            if (m.base == MvBase::Fill && (m.zoom < 0 || (m.out_zoom && m.out_zoom < kOne)))
                return false;
        }
    return true;
}

struct MvLook {
    MvStyle style = MvStyle::Classic;
    const char *word = "", *shown = "";
    const MvLayout* layouts = nullptr;
    uint8_t n_layouts = 0;
    uint8_t role[(int)MvRole::Count][2] = {};
    const MvDeckSet* decks = nullptr;
    uint8_t n_decks = 0;
    const MvEvent* events = nullptr;
    uint16_t n_events = 0;
    const MvSprite* sprites = nullptr;
    uint8_t n_sprites = 0;
    const MvTone* tones = nullptr;
    uint8_t n_tones = 0;
    const uint32_t* hues = nullptr;
    uint8_t n_hues = 0;
    uint8_t blur_levels = 0, slots = 3;
    bool exact_repeat = false, engine = false, badge = false;
    uint8_t layers = 0, credits = kMvNone, lamp = kMvNone, header = kMvNone;
    fx blur[2] = {};
    uint8_t key_glyphs = 6, entry_glyphs = 0, join_sections = 0, call_glyphs = 5, intro_cap = 5;
    uint8_t pre_end_glyphs = 0, tail_glyphs = 0, tail_call = 0, intro_lines = 0, entry_lines = 0;
    bool intro_over_chorus = false, last_span_chorus = false, no_last_verse = false, last_line_outro = false;
    bool entry_at_marking = false, pre_run = false, pre_end = false, post = false, gap_end = false, tail = false;
    bool end_at_marking = false, twin_entry = false;
    MvSpanRole span_roles[4] = {};
    int32_t intro_gap_ms = 0, pre_span_ms = 0, post_span_ms = 0;
    int32_t call_ms = 2500, gap_ms = 0;
    bool gap_read = false, cut_at_line = false;
    const MvPage* pages = nullptr;
    uint8_t n_pages = 0;
    const MvTitleRow* frame = nullptr;
    uint8_t n_frame = 0;
    bool frame_off = false;
    const MvCam* cam = nullptr;
};

constexpr bool mv_cam_ok(const MvCam& c)
{
    if (!c.rows || !c.n_rows)
        return false;
    for (uint8_t r : c.map)
        if (r >= c.n_rows)
            return false;
    for (uint8_t i = 0; i < c.n_rows; i++) {
        const MvCamRow& w = c.rows[i];
        int sum = 0;
        for (uint8_t j = 0; j < w.n_cycles; j++) {
            if (!w.cycle || !w.cycle[j])
                return false;
            sum += w.cycle[j];
        }
        if (sum != w.n_moves || (w.n_moves && !w.moves) || (w.cut == MvCut::Join) != !w.n_cycles)
            return false;
        if (w.least_ms < 0 || w.reframe_ms < 0 || w.most_ms < 0 || (w.most_ms && w.most_ms < w.least_ms) ||
            ((w.cut == MvCut::Block || w.cut == MvCut::Span) && !w.most_ms))
            return false;
        for (uint8_t j = 0; j < w.n_moves; j++) {
            const MvCamMove& m = w.moves[j];
            if (m.step < 0 || m.cut_step < 0 || m.every_ms < 0 || (m.cuts && (m.at < 0 || m.at >= kOne)))
                return false;
        }
    }
    return true;
}

constexpr bool mv_holds(const MvLook& k) { return k.cam && k.cam->hold; }

constexpr bool mv_valid(const MvLook& k)
{
    auto id = [&k](uint8_t i) { return i == kMvNone || i < k.n_layouts; };
    auto sprite = [&k](uint8_t i) { return i == kMvNone || i < k.n_sprites; };
    auto angle = [](int t) {
        return t == 45 || t == -45 || t == 90 || t == -90 || (t >= -kGlyphTiltMax && t <= kGlyphTiltMax);
    };
    if (!k.layouts || !k.n_layouts || k.slots < 1 || k.slots > kMvSlotMax || !id(k.credits) || !id(k.header) ||
        !sprite(k.lamp))
        return false;
    for (const auto& r : k.role)
        if (!id(r[0]) || !id(r[1]))
            return false;
    for (uint8_t i = 0; i < k.n_layouts; i++) {
        const MvLayout& l = k.layouts[i];
        if (!id(l.west) || (l.west != kMvNone && k.layouts[l.west].west != kMvNone) ||
            (l.turned == MvTurned::Word && l.alone == kMvNone) ||
            (l.turned != MvTurned::None && (k.engine || l.form != MvForm::Row || !id(l.alone))) ||
            (l.box.kind == MvBoxKind::Bubble && (!k.engine || l.form != MvForm::BigRow || l.stars == kMvNone)))
            return false;
        if (l.parts < 1 || l.parts > 3 || !id(l.fallback) || !sprite(l.stars) || (l.curve && l.curve->n < 2) ||
            ((l.widen || l.widen_long) && (l.box.kind != MvBoxKind::None || l.curve)) ||
            (l.count && l.count->tick_ms <= 0) || !angle(l.turn) || l.part_mid < 0 || l.part_mid > kOne ||
            !id(l.flat))
            return false;
        if (l.cols && (l.form != MvForm::Column || l.cols > 8))
            return false;
        if (l.flat != kMvNone &&
            (l.form != MvForm::Column || l.fallback != kMvNone || k.layouts[l.flat].form == MvForm::Column))
            return false;
        for (uint8_t j = 0; j < l.parts; j++) {
            const MvPart& q = l.part[j];
            int ky = q.anchor / 3;
            if (q.stop && (!l.part_mid || l.mirror.place >= MvPlace::Home || (ky != kMvTop && ky != kMvBottom) ||
                           (ky == kMvTop ? q.stop > q.ay : q.stop < q.ay)))
                return false;
        }
        if (l.box.pad < 0 || l.win_dy <= -kHalf || l.win_dy >= kHalf || (l.rules && mv_holds(k)))
            return false;
        if (l.balance && (l.lines > 3 || l.line_pitch <= 0 || l.rows_h || (l.kana && !l.kana_low)))
            return false;
        if (l.box_fade && (l.form == MvForm::Row || l.form == MvForm::Block || l.form == MvForm::Card) &&
            l.offset_em <= 0 && !l.fade && !l.wipe && !l.n_keys)
            return false;
        if (l.bare >= 0 && (l.bare >= k.n_layouts || k.layouts[l.bare].form != l.form ||
                            k.layouts[l.bare].box.kind != l.box.kind))
            return false;
        bool named = false;
        for (uint16_t e = 0; e < k.n_events && !named; e++)
            named = k.events[e].kind == MvEvKind::Bars && k.events[e].group == MvEvGroup::Under &&
                    k.events[e].layout == i;
        if ((l.own_y || l.win_dy) && !named)
            return false;
        for (uint8_t j = 1; j < l.n_keys; j++)
            if (l.keys[j].ms < l.keys[j - 1].ms || (l.row_keys && l.row_keys[j].ms != l.keys[j].ms))
                return false;
        if (l.key_up && !l.n_keys)
            return false;
        if (l.n_pops && (!l.pops || l.box.kind != MvBoxKind::Disc || l.pops[0].ms || l.pops[0].z ||
                         l.pops[l.n_pops - 1].z != kOne || l.pops[l.n_pops - 1].ms != (l.pop_ms >> kFxBits) ||
                         (l.out_ms >> kFxBits) <= 0))
            return false;
        for (uint8_t j = 0; j < l.n_pops; j++)
            if (l.pops[j].z < 0 || (j && l.pops[j].ms <= l.pops[j - 1].ms))
                return false;
    }
    for (uint8_t d = 0; d < k.n_decks; d++) {
        const MvDeckSet& s = k.decks[d];
        if (!s.n || s.end > s.n)
            return false;
        for (uint8_t i = 0; i < s.n; i++)
            if ((s.deck[0] && s.deck[0][i] >= k.n_layouts) || (s.deck[1] && s.deck[1][i] >= k.n_layouts) ||
                (s.lines && s.lines[i] < 1))
                return false;
    }
    for (uint8_t i = 0; i < k.n_sprites; i++)
        if (k.sprites[i].tall && k.sprites[i].shape != MvShape::Arc && k.sprites[i].shape != MvShape::Glow)
            return false;
    if (k.n_tones > kMvToneMax || (k.n_tones && !k.tones))
        return false;
    for (uint8_t i = 0; i < k.n_tones; i++)
        for (uint8_t j = 0; j < i; j++)
            if (k.tones[i].rgb == k.tones[j].rgb)
                return false;
    for (uint16_t e = 0; e < k.n_events; e++) {
        const MvEvent& v = k.events[e];
        if ((v.pre_span && !v.lead) || (v.shown && v.at == MvMark::Change && v.dur_ms <= 0) ||
            (k.cut_at_line && v.kind == MvEvKind::Flash))
            return false;
        if (!id(v.layout) || !id(v.word) ||
            ((v.kind == MvEvKind::Sprite || v.kind == MvEvKind::Prism) && v.sprite >= k.n_sprites) ||
            (k.n_pages < 16 && (v.hides >> k.n_pages) != 0) || (v.lead && v.at != MvMark::Entry) ||
            v.last_ms < 0 || (v.last_ms && !v.lead) || !id(v.held) || (v.held != kMvNone && !v.last_ms) ||
            (v.still && (v.dur_ms <= 0 || v.at != MvMark::Entry)))
            return false;
    }
    if (k.n_pages > 16 || (k.n_pages && !k.pages) || (k.n_frame && !k.frame))
        return false;
    if (k.engine != (k.cam != nullptr) || (k.cam && !mv_cam_ok(*k.cam)))
        return false;
    if (k.cam && !mv_cam_valid(*k.cam, tok::mvZoom, tok::mvReframe, tok::mvRoll))
        return false;
    if (mv_holds(k) && k.exact_repeat)
        return false;
    for (uint8_t i = 0; i < k.n_pages; i++) {
        const MvPage& g = k.pages[i];
        if (!g.n_rows || !g.rows || g.span == MvPageSpan::Both || !id(g.frame) || g.late_ms < 0 ||
            (g.under_card && g.span != MvPageSpan::Intro) ||
            (g.n_keys && (g.n_keys < 2 || !g.keys || g.zoom_ms > 0)))
            return false;
        for (uint8_t j = 0; g.under_card && j < i; j++)
            if (k.pages[j].span == g.span)
                return false;
        if (g.instead != kMvNone && (g.instead >= k.n_pages || g.instead == i || k.pages[g.instead].span != g.span ||
                                     k.pages[g.instead].instead != kMvNone))
            return false;
        for (uint8_t j = 0; j < g.n_keys; j++)
            if ((j && g.keys[j].ms < g.keys[j - 1].ms) || !angle(g.keys[j].turn))
                return false;
        for (uint8_t r = 0; r < g.n_rows; r++) {
            const MvTitleRow& w = g.rows[r];
            if (w.layout >= k.n_layouts || !id(w.label_layout) ||
                (w.field == MvField::Count && (!k.layouts[w.layout].count || w.label || w.joiner)) ||
                k.layouts[w.layout].box.kind == MvBoxKind::Hair)
                return false;
            int t = k.layouts[w.layout].turn;
            for (uint8_t j = 0; j < g.n_keys; j++)
                if (!angle(t + g.keys[j].turn) || ((t == 90 || t == -90) && !angle(90 + g.keys[j].turn)))
                    return false;
        }
    }
    for (uint8_t r = 0; r < k.n_frame; r++)
        if (k.frame[r].layout >= k.n_layouts || !id(k.frame[r].label_layout) || k.frame[r].field == MvField::Count)
            return false;
    for (MvPageSpan span : {MvPageSpan::Intro, MvPageSpan::Outro}) {
        int groups = 0;
        for (uint8_t i = 0; i < k.n_pages; i++)
            for (uint8_t a0 = 0, a1 = 1; k.pages[i].span == span && a0 < k.pages[i].n_rows; a0 = a1++, groups++) {
                const MvTitleRow* w = k.pages[i].rows;
                while (a1 < k.pages[i].n_rows && (w[a1].layout == w[a0].layout || k.layouts[w[a1].layout].join) &&
                       w[a1].field != MvField::Count && w[a0].field != MvField::Count)
                    a1++;
            }
        if (groups > kMvPageMax / 2)
            return false;
    }
    return true;
}

extern const MvLook kMvSoftFocus;
extern const MvLook kMvHeadline;
extern const MvLook kMvPillars;
extern const MvLook kMvLetterbox;
extern const MvLook kMvManuscript;
extern const MvLook kMvGrayscale;
extern const MvLook kMvStage;
extern const MvLook kMvTape;
extern const MvLook kMvPoster;
extern const MvLook kMvHud;

const MvLook& mv_look(MvStyle s);
const char* mv_style_word(MvStyle s);
const char* mv_style_shown(MvStyle s);
inline constexpr const char* kMvRandomShown = "random";
bool mv_style_of(std::string_view word, MvStyle& s);
const MvLayout& mv_layout(const MvLook& k, uint8_t id);
uint8_t mv_role_layout(const MvLook& k, MvRole r, bool kana);
int32_t mv_gap_ms(const MvLook& k);

struct MvRoleLine {
    int64_t ms = 0;
    std::string key;
    int lglyphs = 0;
    MvRole role = MvRole::Count;
    int run = 0, sec = 0, span = -1;
    bool forced = false;
};

std::string mv_chorus_key(std::string_view norm);
bool mark_cp(uint32_t c);
int mv_units(std::string_view s);
std::vector<std::vector<int>> mv_roles(std::vector<MvRoleLine>& lines, const MvLook& k);

}
