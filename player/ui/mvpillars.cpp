#include "mvlook.h"

#include <array>
#include <initializer_list>
#include <iterator>

#include "tokens.h"

namespace fd {

namespace {

constexpr uint32_t kPillarInk = 0x0b0b0b, kPillarLight = 0xffffff, kPillarTitleInk = 0x171717, kPillarEndInk = 0xececec,
                   kPillarDusk = 0x1a1a1a;
constexpr uint8_t kPillarStack = 0, kPillarLow = 1, kPillarMid = 2, kPillarSpaced = 3, kPillarEdge = 4,
                  kPillarBand = 5, kPillarCol = 6, kPillarSideL = 7, kPillarSideR = 8, kPillarTitle = 9,
                  kPillarEndTitle = 10, kPillarRows = 11;
constexpr uint8_t kPillarOutro = 1;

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

constexpr MvLayout pillar_title(fx y, uint32_t rgb, uint32_t light, fx spread, int spread_ms)
{
    MvLayout k;
    k.part[0] = {MvPlace::Home, kHalf, y, mv_anchor(kMvMid, kMvMid)};
    k.size = fx_int(65);
    k.min_size = fx_int(28);
    k.lines = 2;
    k.piece_pitch = mv_fr(1.2);
    k.rgb = rgb;
    k.rgb_light = light;
    k.spread = spread;
    k.spread_ms = fx_int(spread_ms);
    return k;
}

constexpr std::array<MvLayout, 12> pillar_layouts()
{
    std::array<MvLayout, 12> a{};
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
    MvLayout& low = a[kPillarLow] = pillar_fade(
        pillar_base(MvForm::Row, {MvPlace::Home, kHalf, mv_fr(0.955), mv_anchor(kMvMid, kMvBottom)}, tok::mvSub,
                    mv_fr(1.65)),
        250);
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
    MvLayout& side = a[kPillarSideL] = pillar_fade(
        pillar_base(MvForm::Row, {MvPlace::Home, mv_fr(0.185), mv_fr(0.66), mv_anchor(kMvLeft, kMvMid)}, tok::mvSub,
                    mv_fr(1.15)),
        250);
    side.latin_track = mv_fr(0.03);
    MvLayout& right = a[kPillarSideR] = a[kPillarSideL];
    right.part[0] = {MvPlace::Home, mv_fr(0.906), mv_fr(0.66), mv_anchor(kMvRight, kMvMid)};
    a[kPillarTitle] = pillar_title(kHalf, kPillarTitleInk, kPillarLight, mv_fr(0.069), 300);
    MvLayout& end = a[kPillarEndTitle] = pillar_title(mv_fr(0.3), kPillarEndInk, kPillarEndInk, mv_fr(0.147), 500);
    end.size = fx_int(62);
    end.glow = kPillarEndInk;
    end.glow_em = mv_fr(0.34);
    end.halo = 133;
    MvLayout& rows = a[kPillarRows];
    rows.part[0] = {MvPlace::Home, kHalf, mv_fr(0.428), mv_anchor(kMvMid, kMvTop)};
    rows.size = tok::mvSub;
    rows.min_size = tok::mvSub;
    rows.line_pitch = mv_fr(2.5);
    rows.rgb = kPillarEndInk;
    rows.rgb_light = kPillarEndInk;
    rows.halo = 0;
    rows.spread_gap = kOne;
    rows.spread_ms = fx_int(500);
    return a;
}

constexpr std::array<MvLayout, 12> kPillarLayouts = pillar_layouts();

constexpr uint8_t kPillarIntro[] = {kPillarStack}, kPillarSix[] = {6}, kPillarFlat[] = {kPillarBand},
                  kPillarKana[] = {kPillarEdge}, kPillarTwo[] = {2}, kPillarSides[] = {kPillarSideL, kPillarSideR};

constexpr MvDeckSet kPillarDecks[] = {
    {MvRole::Intro, {kPillarIntro, kPillarIntro}, kPillarSix, 1, MvStep::Block, kMvAny, kMvAny, false, true, 0},
    {MvRole::Chorus, {kPillarFlat, kPillarKana}, kPillarTwo, 1, MvStep::Block, kMvAny, kMvAny, false, true, 0},
    {MvRole::LastVerse, {kPillarSides, kPillarSides}, nullptr, 2, MvStep::Line, kMvAny, kMvAny, false, true, 0},
};

constexpr MvEvent pillar_black()
{
    MvEvent e{MvEvKind::Fill, MvEvGroup::Over, MvMark::TrackEnd, 0, -500, 500, 0, 0, kOne, 0x000000};
    e.hides = 1 << kPillarOutro;
    return e;
}

constexpr MvEvent pillar_card(MvEvGroup group, int32_t offset_ms, int32_t dur_ms, fx a, fx b, uint32_t rgb, bool end)
{
    MvEvent e{MvEvKind::Fill, group, MvMark::Page, 0, offset_ms, dur_ms, 0, a, b, rgb};
    e.layout = kPillarEndTitle;
    e.shown = end;
    return e;
}

constexpr MvEvent pillar_stars(MvRole role, uint8_t sprite)
{
    MvEvent e{MvEvKind::Sprite, MvEvGroup::Under, MvMark::LineStart, 0, 0, -1, 0, 0, 0, 0, role, 0, 0, kMvNone, sprite};
    e.hides = 1 << kPillarOutro;
    return e;
}

constexpr MvEvent kPillarEvents[] = {
    {MvEvKind::Flash, MvEvGroup::Over, MvMark::TrackStart},
    {MvEvKind::Blur, MvEvGroup::Ground, MvMark::Entry, 0, -350, 500},
    pillar_black(),
    pillar_card(MvEvGroup::Under, 0, -1, kOne, kOne, kPillarDusk, false),
    pillar_card(MvEvGroup::Over, -2800, 1400, 0, kOne, 0x000000, true),
    pillar_card(MvEvGroup::Over, -1400, 1400, kOne, kOne, 0x000000, true),
    pillar_stars(MvRole::Chorus, 0),
    pillar_stars(MvRole::Chorus, 1),
    pillar_stars(MvRole::Bridge, 0),
};

constexpr MvTitleRow pillar_name(MvField field, const char* label, uint8_t layout)
{
    MvTitleRow r;
    r.field = field;
    r.label = label;
    r.name_align = field == MvField::Title ? kMvMid : kMvRight;
    r.face = r.label_face = MvFace::Serif;
    r.weight = r.label_weight = Weight::Regular;
    r.layout = layout;
    if (label) {
        r.gap = fx_int(2);
        r.track = mv_fr(0.05);
    }
    return r;
}

constexpr MvTitleRow kPillarIntroRows[] = {pillar_name(MvField::Title, nullptr, kPillarTitle)};
constexpr MvTitleRow kPillarEndRows[] = {pillar_name(MvField::Title, nullptr, kPillarEndTitle),
                                         pillar_name(MvField::Artist, "Artist", kPillarRows),
                                         pillar_name(MvField::Album, "Album", kPillarRows)};

constexpr MvPage pillar_intro()
{
    MvPage g{MvPageSpan::Intro, kPillarIntroRows, (uint8_t)std::size(kPillarIntroRows), {0, 0, 1400}, {0, 0, 1000},
             true, true};
    g.under_card = true;
    return g;
}

constexpr MvPage kPillarPages[] = {
    pillar_intro(),
    {MvPageSpan::Outro, kPillarEndRows, (uint8_t)std::size(kPillarEndRows), {2800, 0, 5650}, {2800, 0, 1500}, true,
     true},
};

static_assert(kPillarPages[kPillarOutro].span == MvPageSpan::Outro, "the track end black hides the outro page");

constexpr MvSprite kPillarSprites[] = {
    {MvShape::Star, 9, 4, fx_int(9), fx_int(4), 0, 0, 0xffffff, 230},
    {MvShape::Star, 6, 4, fx_int(8), fx_int(3), 0, 0, 0x262626, 200},
};

constexpr MvCamMove kPillarVerseMv[] = {MvCamMove{}.first(),
                                        MvCamMove{}.steps(kOne).first(),
                                        MvCamMove{}.steps(kOne).first(),
                                        MvCamMove{}.settles(mv_fr(0.78), 500).exits(700, mv_fr(0.90)),
                                        {},
                                        MvCamMove{}.zooms(mv_fr(9)).exits(500, mv_fr(1.15)),
                                        MvCamMove{}.settles(mv_fr(0.80), 500),
                                        {},
                                        MvCamMove{}.tilts(0, mv_fr(8), 300).exits(900, mv_fr(0.92)),
                                        MvCamMove{}.zooms(mv_fr(1.0)),
                                        MvCamMove{}.zooms(mv_fr(4.5)),
                                        {},
                                        {}};
constexpr MvCamMove kPillarPreMv[] = {MvCamMove{}.zooms(mv_fr(3.0)).exits(500, mv_fr(1.6)),
                                      MvCamMove{}.zooms(mv_fr(-0.5)).exits(1000, mv_fr(0.9)),
                                      MvCamMove{}.zooms(mv_fr(7.0)),
                                      MvCamMove{}.zooms(mv_fr(12)),
                                      MvCamMove{}.settles(mv_fr(1.1), 500).exits(600, mv_fr(1.07)),
                                      MvCamMove{}.tilts(0, mv_fr(50), 250).settles(mv_fr(0.741), 250),
                                      {}};
constexpr MvCamMove kPillarChorusMv[] = {MvCamMove{}.zooms(mv_fr(1.3)).exits(1100, mv_fr(1.2)),
                                         MvCamMove{}.zooms(mv_fr(5)),
                                         MvCamMove{}.zooms(mv_fr(1.3)).exits(1100, mv_fr(1.2))};
constexpr MvCamMove kPillarTailMv[] = {MvCamMove{}.settles(mv_fr(0.741), 450), MvCamMove{}.settles(mv_fr(0.741), 600)};
constexpr MvCamMove kPillarPostMv[] = {{}};
constexpr MvCamMove kPillarBridgeMv[] = {{}, MvCamMove{}.zooms(mv_fr(-2.5))};
constexpr uint8_t kPillarVerseN[] = {9, 4}, kPillarPreN[] = {7}, kPillarChorusN[] = {1, 2}, kPillarTailN[] = {1, 1},
                  kPillarOneN[] = {1}, kPillarBridgeN[] = {2};

constexpr MvCamRow kPillarCamRows[] = {
    mv_row(MvCut::Line, 0, 9800, 0, kPillarVerseMv, kPillarVerseN),
    mv_row(MvCut::Line, 0, 5000, 0, kPillarPreMv, kPillarPreN),
    mv_row(MvCut::Span, 0, 5100, 0, kPillarChorusMv, kPillarChorusN),
    mv_row(MvCut::Line, 0, 0, 0, kPillarTailMv, kPillarTailN),
    mv_row(MvCut::Line, 0, 0, 0, kPillarPostMv, kPillarOneN),
    mv_row(MvCut::Line, 0, 4500, 0, kPillarBridgeMv, kPillarBridgeN),
};

constexpr MvCam pillar_cam()
{
    MvCam c;
    c.rows = kPillarCamRows;
    c.n_rows = (uint8_t)std::size(kPillarCamRows);
    for (MvRole r : {MvRole::Intro, MvRole::Verse, MvRole::GapEnd, MvRole::LastVerse, MvRole::Outro})
        c.map[(int)r] = 0;
    for (MvRole r : {MvRole::Pre, MvRole::PreEnd})
        c.map[(int)r] = 1;
    c.map[(int)MvRole::Chorus] = 2;
    c.map[(int)MvRole::Tail] = 3;
    c.map[(int)MvRole::Post] = 4;
    c.map[(int)MvRole::Bridge] = 5;
    return c;
}

constexpr MvCam kPillarCam = pillar_cam();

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
    k.cam = &kPillarCam;
    k.slots = 6;
    k.layers = 1;
    k.blur_levels = 2;
    k.blur[0] = mv_fr(0.012);
    k.blur[1] = mv_fr(0.035);
    k.pages = kPillarPages;
    k.n_pages = (uint8_t)std::size(kPillarPages);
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
static_assert(mv_valid(kMvPillars), "every id in the look is in range");

}
