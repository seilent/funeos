#include "mvlook.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <iterator>

#include "../core/curves.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr uint32_t kStageInk = 0xffffff, kStageDark = 0x2a2935, kStageDeep = 0x78192f, kStageRed = 0xa51934,
                   kStageFrame = 0x661a1e, kStageNavy = 0x262a3e, kStageIndigo = 0x2b284b;
constexpr uint8_t kStageCols = 0, kStageBars = 1, kStageQuiet = 2, kStageMidBar = 3, kStageCall = 4, kStageDiscs = 5,
                  kStageBeads = 6, kStageRing = 7, kStageTail = 8, kStageFlank = 9, kStageRows = 10, kStageBand = 11,
                  kStageDiscRow = 12, kStageQuietRow = 13, kStageRunBand = 14, kStageBubbles = 15;
constexpr fx kStageDiscSize = std::max(tok::mvSub, fx_mul(mv_fr(0.037), tok::canvasH));
constexpr MvPop kStageRingPops[] = {{0, 0, (uint8_t)Curve::Linear},
                                    {185, mv_fr(1.26), (uint8_t)Curve::Linear},
                                    {335, mv_fr(0.88), (uint8_t)Curve::SmoothStep},
                                    {470, mv_fr(1.06), (uint8_t)Curve::SmoothStep},
                                    {605, mv_fr(0.98), (uint8_t)Curve::SmoothStep},
                                    {700, kOne, (uint8_t)Curve::SmoothStep}};

constexpr MvLayout stage_base(MvForm f, MvPart at, fx size)
{
    MvLayout k;
    k.form = f;
    k.part[0] = at;
    k.size = size;
    k.min_size = size;
    k.weight = 1;
    k.halo = 0;
    k.rgb = kStageDark;
    k.rgb_light = kStageInk;
    k.reveal = 1;
    k.in_ms = fx_int(33);
    k.move_ms = fx_int(33);
    k.out_ms = fx_int(83);
    k.apart = true;
    return k;
}

constexpr MvEvent stage_bars(MvEvGroup g, MvMark at, uint8_t layout, uint32_t rgb, fx top, fx bottom, fx side)
{
    MvEvent e{MvEvKind::Bars, g, at};
    e.dur_ms = at == MvMark::TrackStart ? 0 : -1;
    e.layout = layout;
    e.rgb = rgb;
    e.top = top;
    e.bottom = bottom;
    e.side = side;
    e.shown = at == MvMark::LineStart;
    e.cut = at == MvMark::LineStart;
    return e;
}

constexpr std::array<MvLayout, 16> stage_layouts()
{
    std::array<MvLayout, 16> a{};
    MvLayout& cols = a[kStageCols] = stage_base(
        MvForm::Column, {MvPlace::Home, mv_fr(0.86), mv_fr(0.12), mv_anchor(kMvMid, kMvTop)}, fx_int(16));
    cols.mirror = {MvPlace::Home, mv_fr(0.55), mv_fr(0.12), mv_anchor(kMvMid, kMvTop)};
    cols.pitch = mv_fr(1.4);
    cols.step_x = mv_fr(-3.4);
    cols.part_dy = mv_fr(2.0);
    cols.lines = 3;
    cols.kept = true;
    cols.stagger_ms = fx_int(50);
    cols.halo = 192;
    cols.fallback = kStageRows;
    MvLayout& bars = a[kStageBars] = stage_base(
        MvForm::Column, {MvPlace::Home, mv_fr(0.80), mv_fr(0.27), mv_anchor(kMvMid, kMvTop)}, tok::mvSub);
    bars.parts = 3;
    bars.part[1] = {MvPlace::Home, kHalf, mv_fr(0.27), mv_anchor(kMvMid, kMvTop)};
    bars.part[2] = {MvPlace::Home, mv_fr(0.20), mv_fr(0.27), mv_anchor(kMvMid, kMvTop)};
    bars.pitch = mv_fr(1.6);
    bars.lines = 3;
    bars.kept = true;
    bars.move_ms = fx_int(133);
    bars.rgb = kStageInk;
    bars.box = {MvBoxKind::Bar, kStageDeep, mv_fr(1.9), mv_fr(1.6), mv_fr(1.6), 0, 0, mv_fr(0.53)};
    bars.fallback = kStageBand;
    MvLayout& quiet = a[kStageQuiet] =
        stage_base(MvForm::Column, {MvPlace::Home, kHalf, mv_fr(0.24), mv_anchor(kMvMid, kMvTop)}, tok::mvSub);
    quiet.pitch = mv_fr(2.4);
    quiet.stagger_ms = fx_int(66);
    quiet.fallback = kStageQuietRow;
    MvLayout& mid = a[kStageMidBar] = a[kStageBars];
    mid.parts = 1;
    mid.part[0] = {MvPlace::Home, kHalf, mv_fr(0.20), mv_anchor(kMvMid, kMvTop)};
    MvLayout& call = a[kStageCall] =
        stage_base(MvForm::BigRow, {MvPlace::Home, kHalf, mv_fr(0.30), mv_anchor(kMvMid, kMvMid)}, fx_int(60));
    call.min_size = fx_int(30);
    call.pitch = mv_fr(2.4);
    call.halo = 128;
    call.pop = mv_fr(1.6);
    call.pop_ms = fx_int(250);
    call.out_ms = fx_int(167);
    MvLayout& discs = a[kStageDiscs] = stage_base(
        MvForm::Column, {MvPlace::Home, mv_fr(0.38), mv_fr(0.28), mv_anchor(kMvMid, kMvMid)}, kStageDiscSize);
    discs.parts = 2;
    discs.part[1] = {MvPlace::Home, mv_fr(0.62), mv_fr(0.52), mv_anchor(kMvMid, kMvMid)};
    discs.pitch = mv_fr(1.15);
    discs.line_pitch = mv_fr(1.8);
    discs.tall = mv_fr(5.7);
    discs.cols = 4;
    discs.lines = 2;
    discs.kept = true;
    discs.reveal = 3;
    discs.stagger_ms = fx_int(66);
    discs.move_ms = fx_int(167);
    discs.out_ms = fx_int(532);
    discs.pops = kStageRingPops;
    discs.n_pops = (uint8_t)std::size(kStageRingPops);
    discs.pop_ms = fx_int(kStageRingPops[std::size(kStageRingPops) - 1].ms);
    discs.rgb = kStageInk;
    discs.box = {MvBoxKind::Disc, kStageRed, fx_int(10), mv_fr(0.6)};
    discs.fallback = kStageDiscRow;
    MvLayout& beads = a[kStageBeads] = stage_base(
        MvForm::Column, {MvPlace::Home, mv_fr(0.84), mv_fr(0.26), mv_anchor(kMvMid, kMvTop)}, fx_int(16));
    beads.mirror = {MvPlace::Home, kHalf, mv_fr(0.26), mv_anchor(kMvMid, kMvTop)};
    beads.pitch = mv_fr(1.9);
    beads.step_x = mv_fr(-3.4);
    beads.part_dy = kOne;
    beads.lines = 2;
    beads.kept = true;
    beads.stagger_ms = fx_int(50);
    beads.move_ms = fx_int(33);
    beads.rgb = kStageInk;
    beads.box = {MvBoxKind::Beads, kStageDeep};
    beads.stars = 0;
    beads.fallback = kStageBand;
    MvLayout& ring = a[kStageRing] = a[kStageCols];
    ring.part[0] = {MvPlace::Home, mv_fr(0.62), mv_fr(0.16), mv_anchor(kMvMid, kMvTop)};
    ring.mirror = {};
    ring.step_x = mv_fr(-3.0);
    ring.part_dy = mv_fr(1.6);
    ring.lines = 2;
    MvLayout& tail = a[kStageTail] =
        stage_base(MvForm::BigRow, {MvPlace::Home, mv_fr(0.60), mv_fr(0.30), mv_anchor(kMvMid, kMvMid)}, fx_int(24));
    tail.min_size = fx_int(18);
    tail.lines = 2;
    tail.wrap = fx_int(5);
    tail.line_pitch = mv_fr(1.25);
    tail.rgb = kStageInk;
    tail.box = {MvBoxKind::Disc, kStageRed, fx_int(4), mv_fr(0.7)};
    tail.pop = mv_fr(1.6);
    tail.pop_ms = fx_int(300);
    tail.out_ms = fx_int(167);
    MvLayout& flank = a[kStageFlank] = stage_base(
        MvForm::Column, {MvPlace::Home, mv_fr(0.80), mv_fr(0.18), mv_anchor(kMvMid, kMvTop)}, fx_int(16));
    flank.parts = 2;
    flank.part[1] = {MvPlace::Home, mv_fr(0.20), mv_fr(0.30), mv_anchor(kMvMid, kMvTop)};
    flank.pitch = mv_fr(1.5);
    flank.lines = 2;
    flank.kept = true;
    flank.stagger_ms = fx_int(66);
    flank.halo = 192;
    flank.fallback = kStageRows;
    MvLayout& rows = a[kStageRows] =
        stage_base(MvForm::BigRow, {MvPlace::Home, kHalf, mv_fr(0.14), mv_anchor(kMvMid, kMvTop)}, fx_int(16));
    rows.step_y = mv_fr(2.2);
    rows.lines = 2;
    rows.stagger_ms = fx_int(50);
    rows.halo = 192;
    MvLayout& band = a[kStageBand] =
        stage_base(MvForm::BigRow, {MvPlace::Home, kHalf, mv_fr(0.25), mv_anchor(kMvMid, kMvTop)}, tok::mvSub);
    band.step_y = mv_fr(2.8);
    band.lines = 2;
    band.move_ms = fx_int(133);
    band.rgb = kStageInk;
    band.box = {MvBoxKind::Under, kStageDeep, 0, mv_fr(0.7), mv_fr(0.7), mv_fr(-0.35), mv_fr(1.35)};
    band.box.pad = mv_fr(0.31);
    MvLayout& drow = a[kStageDiscRow] = a[kStageDiscs];
    drow.form = MvForm::BigRow;
    drow.pitch = 0;
    drow.line_pitch = mv_fr(1.3);
    drow.tall = 0;
    drow.cols = 0;
    drow.split = true;
    drow.wrap = mv_fr(7.2);
    drow.lines = 4;
    drow.fallback = kMvNone;
    MvLayout& qrow = a[kStageQuietRow] =
        stage_base(MvForm::BigRow, {MvPlace::Home, kHalf, mv_fr(0.30), mv_anchor(kMvMid, kMvMid)}, tok::mvSub);
    qrow.pitch = mv_fr(1.6);
    qrow.latin_track = mv_fr(0.2);
    qrow.step_y = mv_fr(2.6);
    qrow.lines = 3;
    qrow.stagger_ms = fx_int(66);
    a[kStageRunBand] = band;
    a[kStageRunBand].west = kStageBubbles;
    MvLayout& bubbles = a[kStageBubbles] = band;
    bubbles.part[0] = {MvPlace::Home, kHalf, mv_fr(0.26), mv_anchor(kMvMid, kMvTop)};
    bubbles.size = fx_int(16);
    bubbles.min_size = tok::mvSub;
    bubbles.line_pitch = mv_fr(1.9);
    bubbles.step_y = mv_fr(3.8);
    bubbles.lines = 3;
    bubbles.reveal = 3;
    bubbles.stagger_ms = fx_int(50);
    bubbles.move_ms = fx_int(167);
    bubbles.box = {MvBoxKind::Bubble, kStageDeep, 0, mv_fr(0.8), mv_fr(0.8)};
    bubbles.box.gap = mv_fr(0.3);
    bubbles.box.pad = mv_fr(0.45);
    bubbles.stars = 0;
    return a;
}

constexpr std::array<MvLayout, 16> kStageLayouts = stage_layouts();

constexpr uint8_t kStageVerseKana[] = {kStageCols, kStageCols, kStageBars},
                  kStageVerseFlat[] = {kStageRows, kStageRows, kStageBand}, kStageThree[] = {3, 3, 3},
                  kStagePreKana[] = {kStageQuiet, kStageQuiet, kStageMidBar},
                  kStagePreFlat[] = {kStageQuietRow, kStageQuietRow, kStageBand},
                  kStageRunKana[] = {kStageDiscs, kStageDiscs, kStageBeads, kStageRing},
                  kStageRunFlat[] = {kStageDiscRow, kStageDiscRow, kStageRunBand, kStageRows},
                  kStageTwos[] = {2, 2, 2, 2},
                  kStageBridgeKana[] = {kStageFlank}, kStageBridgeFlat[] = {kStageQuietRow}, kStageTwo[] = {2};

constexpr MvDeckSet kStageDecks[] = {
    {MvRole::Verse, {kStageVerseFlat, kStageVerseKana}, kStageThree, 3, MvStep::Block, kMvAny, kMvAny, false, true, 0},
    {MvRole::Pre, {kStagePreFlat, kStagePreKana}, nullptr, 3, MvStep::Line, kMvAny, kMvAny, false, false, 0},
    {MvRole::Chorus, {kStageRunFlat, kStageRunKana}, kStageTwos, 4, MvStep::Block, kMvAny, kMvAny, false, true, 0},
    {MvRole::Bridge, {kStageBridgeFlat, kStageBridgeKana}, kStageTwo, 1, MvStep::Block, kMvAny, kMvAny, false, true,
     0},
};

constexpr MvEvent kStageEvents[] = {
    stage_bars(MvEvGroup::Under, MvMark::LineStart, kStageQuiet, kStageDark, kHalf, kHalf, 0),
    stage_bars(MvEvGroup::Under, MvMark::LineStart, kStageQuietRow, kStageDark, kHalf, kHalf, 0),
    stage_bars(MvEvGroup::Under, MvMark::LineStart, kStageBars, kStageNavy, mv_fr(0.15), mv_fr(0.15), 0),
    stage_bars(MvEvGroup::Under, MvMark::LineStart, kStageFlank, kStageIndigo, mv_fr(0.12), mv_fr(0.12), mv_fr(0.35)),
    stage_bars(MvEvGroup::Over, MvMark::TrackStart, kMvNone, kStageFrame, mv_fr(0.02), mv_fr(0.02), mv_fr(0.026)),
    {MvEvKind::Card, MvEvGroup::Over, MvMark::TrackStart},
};

constexpr MvSprite kStageSprites[] = {{MvShape::Disc, 0, 1, mv_fr(25.6), 0, 0, 0, kStageDeep, 256}};

constexpr MvTone kStageTones[] = {{kStageDeep, false}, {kStageRed, false}, {kStageFrame, false},
                                  {kStageNavy, true}, {kStageIndigo, true}, {kStageDark, true}};

constexpr MvHold kStageHold = {1500, 1200, 1800};
constexpr MvCamMove kStageVerseMv[] = {MvCamMove{}.drifts(0, mv_fr(0.5)).zooms(mv_fr(0.3)),
                                       MvCamMove{}.drifts(0, mv_fr(0.8)).zooms(mv_fr(0.1)),
                                       MvCamMove{}.drifts(0, mv_fr(0.5))};
constexpr MvCamMove kStagePreMv[] = {{}};
constexpr MvCamMove kStageChorusMv[] = {MvCamMove{}.settles(mv_fr(1.61), 150).leans(mv_fr(8.3), 500),
                                        MvCamMove{}.zooms(mv_fr(1.5)).cut_in(4, 0, -450, 200, 1, mv_fr(1.1)),
                                        MvCamMove{}.settles(mv_fr(1.61), 150).leans(mv_fr(-7), 200),
                                        MvCamMove{}.tilts(0, mv_fr(30), 300).settles(mv_fr(0.81), 1450),
                                        {},
                                        MvCamMove{}.tilts(0, mv_fr(-50), 100).cut_in(1, kHalf),
                                        MvCamMove{}.tilts(mv_fr(-47), 0, 150),
                                        MvCamMove{}.settles(mv_fr(1.61), 600).zooms(mv_fr(-1.5)),
                                        MvCamMove{}.settles(mv_fr(1.61), 400)};
constexpr MvCamMove kStageTailMv[] = {{}};
constexpr MvCamMove kStageBridgeMv[] = {{}};
constexpr uint8_t kStageVerseN[] = {3}, kStageOneN[] = {1}, kStageChorusN[] = {9};

constexpr MvCamRow kStageCamRows[] = {
    mv_row(MvCut::Block, 0, 7800, 0, kStageVerseMv, kStageVerseN),
    mv_row(MvCut::Line, 0, 3800, 0, kStagePreMv, kStageOneN),
    mv_row(MvCut::Block, 0, 5100, 0, kStageChorusMv, kStageChorusN),
    mv_row(MvCut::Line, 0, 0, 0, kStageTailMv, kStageOneN),
    mv_row(MvCut::Span, 0, 7200, 0, kStageBridgeMv, kStageOneN),
};

constexpr MvCam stage_cam()
{
    MvCam c;
    c.rows = kStageCamRows;
    c.n_rows = (uint8_t)std::size(kStageCamRows);
    for (MvRole r : {MvRole::Intro, MvRole::Verse, MvRole::Post, MvRole::LastVerse, MvRole::Outro})
        c.map[(int)r] = 0;
    for (MvRole r : {MvRole::Pre, MvRole::PreEnd, MvRole::GapEnd})
        c.map[(int)r] = 1;
    c.map[(int)MvRole::Chorus] = 2;
    c.map[(int)MvRole::Tail] = 3;
    c.map[(int)MvRole::Bridge] = 4;
    c.hold = &kStageHold;
    return c;
}

constexpr MvCam kStageCam = stage_cam();

constexpr MvLook stage_look()
{
    MvLook k;
    k.style = MvStyle::Stage;
    k.word = "stage";
    k.shown = "stage";
    k.layouts = kStageLayouts.data();
    k.n_layouts = (uint8_t)kStageLayouts.size();
    for (auto& r : k.role)
        r[0] = r[1] = kMvNone;
    auto set = [&k](MvRole r, uint8_t flat, uint8_t kana) {
        k.role[(int)r][0] = flat;
        k.role[(int)r][1] = kana;
    };
    set(MvRole::Intro, kStageQuietRow, kStageQuiet);
    set(MvRole::Verse, kStageRows, kStageCols);
    set(MvRole::Pre, kStageQuietRow, kStageQuiet);
    set(MvRole::PreEnd, kStageCall, kStageCall);
    set(MvRole::Post, kStageQuietRow, kStageQuiet);
    set(MvRole::Chorus, kStageDiscRow, kStageDiscs);
    set(MvRole::Tail, kStageTail, kStageTail);
    set(MvRole::Bridge, kStageQuietRow, kStageFlank);
    set(MvRole::LastVerse, kStageRows, kStageCols);
    set(MvRole::GapEnd, kStageQuietRow, kStageQuiet);
    set(MvRole::Outro, kStageQuietRow, kStageQuiet);
    k.decks = kStageDecks;
    k.n_decks = (uint8_t)std::size(kStageDecks);
    k.events = kStageEvents;
    k.n_events = (uint16_t)std::size(kStageEvents);
    k.sprites = kStageSprites;
    k.n_sprites = (uint8_t)std::size(kStageSprites);
    k.tones = kStageTones;
    k.n_tones = (uint8_t)std::size(kStageTones);
    k.engine = true;
    k.cam = &kStageCam;
    k.slots = 4;
    k.gap_ms = 10000;
    k.pre_span_ms = 8000;
    k.pre_end = true;
    k.pre_end_glyphs = 4;
    k.tail = true;
    k.entry_at_marking = true;
    k.end_at_marking = true;
    k.join_sections = 2;
    k.last_span_chorus = true;
    k.gap_end = true;
    k.no_last_verse = true;
    return k;
}

}

constexpr MvLook kMvStage = stage_look();
static_assert(mv_valid(kMvStage), "every id in the look is in range");

}
