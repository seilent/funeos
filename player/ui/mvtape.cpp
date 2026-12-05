#include "mvlook.h"

#include <array>
#include <iterator>

#include "../core/curves.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr uint32_t kTapeInk = 0xfafefd, kTapeBox = 0x1c2122, kTapeLit = 0x2a3330, kTapeCard = 0x0e0f11,
                   kTapeRed = 0xe86c5a;
constexpr uint8_t kTapeCol = 0, kTapeMid = 1, kTapeStep = 2, kTapeLeft = 3, kTapeRight = 4, kTapeIndent = 5,
                  kTapeBig = 6, kTapeZig = 7, kTapeSide = 8, kTapeWide = 9, kTapeLow = 10, kTapeCredits = 11;

constexpr MvLayout tape_base(MvForm f, MvPart at)
{
    MvLayout k;
    k.form = f;
    k.part[0] = at;
    k.size = tok::mvSub;
    k.rgb = kTapeInk;
    k.rgb_light = kTapeInk;
    k.halo = 0;
    k.in_ms = fx_int(42);
    k.move_ms = fx_int(42);
    k.out_ms = fx_int(42);
    k.apart = true;
    k.box = {MvBoxKind::Under, kTapeBox, 0, mv_fr(0.15), mv_fr(0.2), mv_fr(-0.08), mv_fr(1.12)};
    return k;
}

constexpr MvLayout tape_stack(MvPart at, fx step_x, fx step_y, uint8_t lines)
{
    MvLayout k = tape_base(MvForm::Row, at);
    k.wipe = true;
    k.in_ms = fx_int(83);
    k.move_ms = fx_int(83);
    k.kana = mv_fr(0.86);
    k.pitch = mv_fr(1.08);
    k.step_x = step_x;
    k.step_y = step_y;
    k.lines = lines;
    k.restack = true;
    k.flush = true;
    return k;
}

constexpr MvLayout tape_cut(MvLayout k)
{
    k.reveal = 1;
    k.stagger_ms = 0;
    return k;
}

constexpr std::array<MvLayout, 12> tape_layouts()
{
    std::array<MvLayout, 12> a{};
    MvLayout& col = a[kTapeCol] =
        tape_cut(tape_base(MvForm::Column, {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)}));
    col.pitch = mv_fr(1.5);
    col.fallback = kTapeMid;
    col.box.lead = col.box.tail = mv_fr(0.12);
    col.box.top = mv_fr(-0.015);
    col.box.bottom = mv_fr(1.015);
    col.box.out = fx_int(83);
    MvLayout& mid = a[kTapeMid] =
        tape_cut(tape_base(MvForm::Row, {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)}));
    mid.pitch = mv_fr(1.45);
    mid.kana = mv_fr(0.86);
    mid.latin_track = tok::mvCardNameTracking;
    a[kTapeStep] =
        tape_stack({MvPlace::Home, mv_fr(0.1), mv_fr(0.5), mv_anchor(kMvLeft, kMvTop)}, fx_int(3), mv_fr(1.6), 2);
    a[kTapeLeft] = tape_stack({MvPlace::Home, mv_fr(0.1), mv_fr(0.44), mv_anchor(kMvLeft, kMvTop)}, 0, mv_fr(1.8), 3);
    a[kTapeRight] = tape_stack({MvPlace::Home, mv_fr(0.9), mv_fr(0.53), mv_anchor(kMvRight, kMvTop)}, 0, fx_int(2), 2);
    MvLayout& indent = a[kTapeIndent] =
        tape_stack({MvPlace::Home, mv_fr(0.1), mv_fr(0.47), mv_anchor(kMvLeft, kMvTop)}, mv_fr(1.1), mv_fr(1.85), 2);
    indent.size = fx_int(16);
    MvLayout& big = a[kTapeBig] =
        tape_cut(tape_base(MvForm::BigRow, {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)}));
    big.size = fx_int(36);
    big.min_size = tok::mvLyric;
    big.lines = 2;
    big.pitch = mv_fr(1.75);
    big.line_pitch = mv_fr(1.6);
    big.zig = mv_fr(0.4);
    big.latin_track = tok::mvCardNameTracking;
    big.box = {MvBoxKind::Cell, kTapeLit, 0, mv_fr(0.06), mv_fr(0.06), mv_fr(0.1), mv_fr(1.04)};
    MvLayout& zig = a[kTapeZig] =
        tape_base(MvForm::Row, {MvPlace::Home, mv_fr(0.1), mv_fr(0.36), mv_anchor(kMvLeft, kMvTop)});
    zig.size = fx_int(16);
    zig.pitch = mv_fr(1.5);
    zig.kana = mv_fr(0.86);
    zig.latin_track = tok::mvCardNameTracking;
    zig.step_x = mv_fr(1.6);
    zig.step_y = fx_int(3);
    zig.lines = 3;
    zig.restack = true;
    zig.flush = true;
    zig.box.rgb = kTapeLit;
    MvLayout& side = a[kTapeSide] = a[kTapeZig];
    side.part[0] = {MvPlace::Home, mv_fr(0.82), mv_fr(0.56), mv_anchor(kMvRight, kMvTop)};
    side.step_x = mv_fr(1.8);
    side.step_y = mv_fr(2.2);
    side.lines = 2;
    MvLayout& wide = a[kTapeWide] = tape_base(MvForm::BigRow, {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)});
    wide.wipe = true;
    wide.in_ms = fx_int(83);
    wide.move_ms = fx_int(83);
    wide.size = fx_int(20);
    wide.min_size = tok::mvSub;
    wide.lines = 2;
    wide.pitch = mv_fr(1.5);
    wide.kana = mv_fr(0.86);
    wide.line_pitch = mv_fr(1.9);
    wide.latin_track = tok::mvCardNameTracking;
    wide.box.rgb = kTapeLit;
    a[kTapeLow] = tape_stack({MvPlace::Home, mv_fr(0.1), mv_fr(0.36), mv_anchor(kMvLeft, kMvTop)}, 0, mv_fr(2.05), 4);
    MvLayout& credits = a[kTapeCredits];
    credits.form = MvForm::Block;
    credits.part[0] = {MvPlace::Home, mv_fr(0.1), kHalf, mv_anchor(kMvLeft, kMvMid)};
    credits.size = tok::mvSub;
    credits.line_pitch = mv_fr(1.9);
    credits.step_x = mv_fr(6.4);
    credits.rgb = kTapeInk;
    credits.rgb_light = kTapeInk;
    credits.box = {MvBoxKind::Under, kTapeBox, 0, mv_fr(0.25), mv_fr(0.25), mv_fr(-0.1), mv_fr(1.1)};
    return a;
}

constexpr std::array<MvLayout, 12> kTapeLayouts = tape_layouts();

constexpr uint8_t kTapeVerseFlat[] = {kTapeStep, kTapeLeft, kTapeMid, kTapeMid, kTapeMid, kTapeMid, kTapeRight,
                                      kTapeIndent},
                  kTapeVerseKana[] = {kTapeStep, kTapeLeft, kTapeCol, kTapeCol, kTapeCol, kTapeCol, kTapeRight,
                                      kTapeIndent},
                  kTapeVerseLines[] = {2, 3, 1, 1, 1, 1, 2, 2}, kTapeRun[] = {kTapeBig, kTapeZig, kTapeSide},
                  kTapeRunLines[] = {1, 3, 2}, kTapeOutro[] = {kTapeLow}, kTapeOutroLines[] = {4};

constexpr MvDeckSet kTapeDecks[] = {
    {MvRole::Verse, {kTapeVerseFlat, kTapeVerseKana}, kTapeVerseLines, 8, MvStep::Block, kMvAny, kMvAny, false, true,
     0},
    {MvRole::Chorus, {kTapeRun, kTapeRun}, kTapeRunLines, 3, MvStep::Block, kMvAny, kMvAny, false, true, 0},
    {MvRole::Outro, {kTapeOutro, kTapeOutro}, kTapeOutroLines, 1, MvStep::Block, kMvAny, kMvAny, false, true, 0},
};

constexpr MvEvent tape_card(MvMark at, MvRole role, int32_t dur_ms)
{
    MvEvent e{MvEvKind::Fill, MvEvGroup::Under, at};
    e.dur_ms = dur_ms;
    e.a = kOne;
    e.b = kOne;
    e.rgb = kTapeCard;
    e.role = role;
    e.bare = true;
    return e;
}

constexpr MvEvent tape_bars(MvMark at)
{
    MvEvent e{MvEvKind::Bars, MvEvGroup::Under, at};
    e.dur_ms = -1;
    e.rgb = 0x000000;
    e.role = MvRole::Chorus;
    e.top = mv_fr(0.122);
    e.bottom = mv_fr(0.122);
    return e;
}

constexpr MvEvent kTapeEvents[] = {
    tape_card(MvMark::LineStart, MvRole::Intro, 420),
    tape_card(MvMark::Change, MvRole::Intro, 600),
    tape_card(MvMark::Change, MvRole::Verse, 600),
    tape_card(MvMark::Change, MvRole::Chorus, 600),
    tape_card(MvMark::Change, MvRole::Bridge, 600),
    tape_bars(MvMark::TrackStart),
    tape_bars(MvMark::Change),
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::Entry, 0, 0, 1250, (uint8_t)Curve::EaseIn, mv_fr(0.8), 0, kTapeRed},
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::Entry, 0, 0, 420, 0, kOne, 0, 0xffffff},
    {MvEvKind::Card, MvEvGroup::Over, MvMark::TrackStart},
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::TrackEnd, 0, -2500, 2500, 0, 0, kOne, 0x000000},
};

constexpr MvLook tape_look()
{
    MvLook k;
    k.style = MvStyle::Tape;
    k.word = "tape";
    k.shown = "tape";
    k.layouts = kTapeLayouts.data();
    k.n_layouts = (uint8_t)kTapeLayouts.size();
    for (auto& r : k.role)
        r[0] = r[1] = kMvNone;
    auto set = [&k](MvRole r, uint8_t flat, uint8_t kana) {
        k.role[(int)r][0] = flat;
        k.role[(int)r][1] = kana;
    };
    set(MvRole::Intro, kTapeMid, kTapeCol);
    set(MvRole::Verse, kTapeLeft, kTapeLeft);
    set(MvRole::Pre, kTapeMid, kTapeMid);
    set(MvRole::PreEnd, kTapeMid, kTapeMid);
    set(MvRole::Chorus, kTapeBig, kTapeBig);
    set(MvRole::Tail, kTapeWide, kTapeWide);
    set(MvRole::Bridge, kTapeIndent, kTapeIndent);
    set(MvRole::LastVerse, kTapeLeft, kTapeLeft);
    set(MvRole::Outro, kTapeLow, kTapeLow);
    k.decks = kTapeDecks;
    k.n_decks = (uint8_t)std::size(kTapeDecks);
    k.events = kTapeEvents;
    k.n_events = (uint16_t)std::size(kTapeEvents);
    k.engine = true;
    k.slots = 5;
    k.layers = 5;
    k.credits = kTapeCredits;
    k.gap_ms = 10000;
    k.pre_span_ms = 10000;
    k.entry_at_marking = true;
    k.end_at_marking = true;
    k.join_sections = 2;
    k.tail = true;
    k.no_last_verse = true;
    return k;
}

}

constexpr MvLook kMvTape = tape_look();
static_assert(mv_valid(kMvTape), "every id in the look is in range and no keep page has a lead_ms");

}
