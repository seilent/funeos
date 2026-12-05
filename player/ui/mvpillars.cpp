#include "mvlook.h"

#include <array>
#include <iterator>

#include "tokens.h"

namespace fd {

namespace {

constexpr uint32_t kPillarInk = 0x0b0b0b, kPillarLight = 0xffffff;
constexpr uint8_t kPillarStack = 0, kPillarLow = 1, kPillarMid = 2, kPillarSpaced = 3, kPillarEdge = 4,
                  kPillarBand = 5, kPillarCol = 6, kPillarSideL = 7, kPillarSideR = 8, kPillarCredits = 9;

constexpr MvLayout pillar_base(MvForm f, MvPart at, fx size, fx pitch)
{
    MvLayout k;
    k.form = f;
    k.part[0] = at;
    k.size = size;
    k.pitch = pitch;
    k.reveal = 1;
    k.out_ms = fx_int(250);
    k.rgb = kPillarInk;
    k.rgb_light = kPillarLight;
    k.halo = 0;
    return k;
}

constexpr MvLayout pillar_fade(MvLayout k, int in_ms)
{
    k.fade = true;
    k.stagger_ms = fx_int(42);
    k.in_ms = fx_int(in_ms);
    k.move_ms = fx_int(in_ms);
    return k;
}

constexpr std::array<MvLayout, 10> pillar_layouts()
{
    std::array<MvLayout, 10> a{};
    MvLayout& corner = a[kPillarStack] = pillar_fade(
        pillar_base(MvForm::Row, {MvPlace::Home, mv_fr(0.06), mv_fr(0.56), mv_anchor(kMvLeft, kMvTop)}, tok::mvSub,
                    mv_fr(1.45)),
        250);
    corner.part[1] = {MvPlace::Home, mv_fr(0.94), mv_fr(0.10), mv_anchor(kMvRight, kMvTop)};
    corner.parts = 2;
    corner.stack = true;
    corner.kept = true;
    corner.step_y = mv_fr(1.65);
    corner.latin_track = mv_fr(0.12);
    MvLayout& low = a[kPillarLow] = pillar_base(
        MvForm::Row, {MvPlace::Home, kHalf, mv_fr(0.955), mv_anchor(kMvMid, kMvBottom)}, tok::mvSub, mv_fr(1.65));
    low.in_ms = fx_int(42);
    low.move_ms = fx_int(42);
    low.out_ms = fx_int(42);
    low.latin_track = mv_fr(0.12);
    MvLayout& mid = a[kPillarMid] = pillar_base(
        MvForm::Row, {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)}, tok::mvSub, mv_fr(1.5));
    mid.in_ms = fx_int(250);
    mid.move_ms = fx_int(250);
    mid.latin_track = mv_fr(0.12);
    MvLayout& spaced = a[kPillarSpaced] = pillar_base(
        MvForm::BigRow, {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)}, fx_int(20), mv_fr(1.4));
    spaced.min_size = tok::mvSub;
    spaced.lines = 2;
    spaced.line_pitch = mv_fr(1.6);
    spaced.stagger_ms = fx_int(42);
    spaced.in_ms = fx_int(333);
    spaced.move_ms = fx_int(333);
    spaced.latin_track = mv_fr(0.12);
    MvLayout& edge = a[kPillarEdge] = pillar_fade(
        pillar_base(MvForm::Column, {MvPlace::Edge, kOne, 0, mv_anchor(kMvRight, kMvTop)}, fx_int(36), mv_fr(1.17)),
        333);
    edge.part[1] = {MvPlace::Edge, 0, 0, mv_anchor(kMvLeft, kMvTop)};
    edge.parts = 2;
    edge.kept = true;
    edge.min_size = fx_int(24);
    edge.line_pitch = mv_fr(1.48);
    edge.fallback = kPillarBand;
    MvLayout& band = a[kPillarBand] = pillar_fade(
        pillar_base(MvForm::BigRow, {MvPlace::Edge, mv_fr(0.02), 0, mv_anchor(kMvLeft, kMvTop)},
                    fx_int(36), mv_fr(1.45)),
        333);
    band.part[1] = {MvPlace::Edge, mv_fr(0.98), kOne, mv_anchor(kMvRight, kMvBottom)};
    band.parts = 2;
    band.kept = true;
    band.min_size = fx_int(22);
    band.latin_min = fx_int(22);
    band.lines = 2;
    band.line_pitch = mv_fr(1.1);
    band.latin_track = mv_fr(0.04);
    MvLayout& col = a[kPillarCol] = pillar_base(
        MvForm::Column, {MvPlace::Home, kHalf, mv_fr(0.16), mv_anchor(kMvMid, kMvTop)}, fx_int(20), mv_fr(1.33));
    col.min_size = tok::mvSub;
    col.line_pitch = mv_fr(1.5);
    col.in_ms = fx_int(300);
    col.move_ms = fx_int(300);
    col.fallback = kPillarMid;
    MvLayout& side = a[kPillarSideL] = pillar_base(
        MvForm::Row, {MvPlace::Home, mv_fr(0.185), mv_fr(0.66), mv_anchor(kMvLeft, kMvMid)}, tok::mvSub, mv_fr(1.15));
    side.in_ms = fx_int(42);
    side.move_ms = fx_int(42);
    side.latin_track = mv_fr(0.03);
    MvLayout& right = a[kPillarSideR] = a[kPillarSideL];
    right.part[0] = {MvPlace::Home, mv_fr(0.906), mv_fr(0.66), mv_anchor(kMvRight, kMvMid)};
    MvLayout& credits = a[kPillarCredits];
    credits.form = MvForm::Block;
    credits.part[0] = {MvPlace::Home, kHalf, mv_fr(0.6), mv_anchor(kMvMid, kMvMid)};
    credits.size = tok::mvSub;
    credits.line_pitch = mv_fr(2.9);
    credits.step_x = fx_int(6);
    credits.rgb = kPillarInk;
    credits.rgb_light = kPillarLight;
    credits.plain = true;
    return a;
}

constexpr std::array<MvLayout, 10> kPillarLayouts = pillar_layouts();

constexpr uint8_t kPillarIntro[] = {kPillarStack}, kPillarSix[] = {6}, kPillarFlat[] = {kPillarBand},
                  kPillarKana[] = {kPillarEdge}, kPillarTwo[] = {2}, kPillarSides[] = {kPillarSideL, kPillarSideR};

constexpr MvDeckSet kPillarDecks[] = {
    {MvRole::Intro, {kPillarIntro, kPillarIntro}, kPillarSix, 1, MvStep::Block, kMvAny, kMvAny, false, true, 0},
    {MvRole::Chorus, {kPillarFlat, kPillarKana}, kPillarTwo, 1, MvStep::Block, kMvAny, kMvAny, false, true, 0},
    {MvRole::LastVerse, {kPillarSides, kPillarSides}, nullptr, 2, MvStep::Line, kMvAny, kMvAny, false, true, 0},
};

constexpr MvEvent kPillarEvents[] = {
    {MvEvKind::Flash, MvEvGroup::Over, MvMark::TrackStart},
    {MvEvKind::Blur, MvEvGroup::Ground, MvMark::Entry, 0, -350, 500},
    {MvEvKind::Card, MvEvGroup::Over, MvMark::TrackStart},
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::TrackEnd, 0, -500, 500, 0, 0, kOne, 0x000000},
    {MvEvKind::Sprite, MvEvGroup::Under, MvMark::LineStart, 0, 0, -1, 0, 0, 0, 0, MvRole::Chorus, 0, 0, kMvNone, 0},
    {MvEvKind::Sprite, MvEvGroup::Under, MvMark::LineStart, 0, 0, -1, 0, 0, 0, 0, MvRole::Chorus, 0, 0, kMvNone, 1},
    {MvEvKind::Sprite, MvEvGroup::Under, MvMark::LineStart, 0, 0, -1, 0, 0, 0, 0, MvRole::Bridge, 0, 0, kMvNone, 0},
};

constexpr MvSprite kPillarSprites[] = {
    {MvShape::Star, 9, 4, fx_int(9), fx_int(4), 0, 0, 0xffffff, 230},
    {MvShape::Star, 6, 4, fx_int(8), fx_int(3), 0, 0, 0x262626, 200},
};

constexpr MvLook pillars_look()
{
    MvLook k;
    k.style = MvStyle::Pillars;
    k.word = "pillars";
    k.shown = "pillars";
    k.layouts = kPillarLayouts.data();
    k.n_layouts = (uint8_t)kPillarLayouts.size();
    for (auto& r : k.role)
        r[0] = r[1] = kMvNone;
    auto set = [&k](MvRole r, uint8_t flat, uint8_t kana) {
        k.role[(int)r][0] = flat;
        k.role[(int)r][1] = kana;
    };
    set(MvRole::Intro, kPillarStack, kPillarStack);
    set(MvRole::Verse, kPillarLow, kPillarLow);
    set(MvRole::Pre, kPillarSpaced, kPillarSpaced);
    set(MvRole::Post, kPillarMid, kPillarCol);
    set(MvRole::Chorus, kPillarBand, kPillarEdge);
    set(MvRole::Bridge, kPillarMid, kPillarCol);
    set(MvRole::LastVerse, kPillarSideL, kPillarSideL);
    set(MvRole::Outro, kPillarMid, kPillarMid);
    k.decks = kPillarDecks;
    k.n_decks = (uint8_t)std::size(kPillarDecks);
    k.events = kPillarEvents;
    k.n_events = (uint16_t)std::size(kPillarEvents);
    k.sprites = kPillarSprites;
    k.n_sprites = (uint8_t)std::size(kPillarSprites);
    k.engine = true;
    k.slots = 6;
    k.layers = 1;
    k.blur_levels = 2;
    k.blur[0] = mv_fr(0.012);
    k.blur[1] = mv_fr(0.035);
    k.credits = kPillarCredits;
    k.gap_ms = 8000;
    k.intro_gap_ms = 5000;
    k.intro_cap = 6;
    k.intro_over_chorus = true;
    k.entry_at_marking = true;
    k.end_at_marking = true;
    k.join_sections = 2;
    k.pre_span_ms = 6000;
    k.post = true;
    k.post_span_ms = 6000;
    return k;
}

}

constexpr MvLook kMvPillars = pillars_look();
static_assert(mv_valid(kMvPillars), "every id in the look is in range and no keep page has a lead_ms");

}
