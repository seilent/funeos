#include "mvlook.h"

#include <array>
#include <initializer_list>
#include <iterator>

#include "../core/curves.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr uint32_t kHeadOff = 0xf5f1e8, kHeadInk = 0x0c1121, kHeadLight = 0xf8fdfc, kHeadScript = 0x16141a,
                   kHeadKana = 0x2d2321, kHeadCredit = 0x4b4541;
constexpr uint8_t kHeadIntro = 0, kHeadLow = 1, kHeadHigh = 2, kHeadRuled = 3, kHeadLead = 4, kHeadFlat = 5,
                  kHeadFlank = 6, kHeadDiag = 7, kHeadCols = 8, kHeadWord = 9, kHeadGiant = 10, kHeadPill = 11,
                  kHeadEdgeL = 12, kHeadEdgeR = 13, kHeadEdgeRule = 14, kHeadTitle = 15, kHeadSub = 16,
                  kHeadEndTitle = 17, kHeadRows = 18;

constexpr MvLayout head_base(MvForm f, MvPart at)
{
    MvLayout k;
    k.form = f;
    k.part[0] = at;
    k.size = tok::mvSub;
    k.weight = 1;
    k.rgb = kHeadInk;
    k.rgb_light = kHeadLight;
    k.in_ms = fx_int(83);
    k.move_ms = fx_int(83);
    k.latin_track = tok::mvCardNameTracking;
    return k;
}

constexpr MvLayout head_pop(MvLayout k)
{
    k.offset_em = mv_fr(0.6);
    k.move_ms = fx_int(1500);
    return k;
}

constexpr MvLayout head_lead(MvLayout k)
{
    k.lead = fx_int(60);
    k.lead_gap = mv_fr(0.1);
    k.move_ms = fx_int(167);
    k.out_ms = fx_int(83);
    k.reveal = 1;
    k.stagger_ms = fx_int(167);
    k.fallback = kHeadFlat;
    k.glitch = 6;
    k.bands = 8;
    k.glitch_ms = fx_int(500);
    k.glitch_em = mv_fr(0.5);
    k.arcs = kOne;
    return k;
}

constexpr MvLayout head_page(MvPart at, fx size, uint32_t rgb)
{
    MvLayout k;
    k.part[0] = at;
    k.size = size;
    k.min_size = tok::mvSub;
    k.rgb = rgb;
    k.rgb_light = kHeadLight;
    k.halo = 0;
    return k;
}

constexpr std::array<MvLayout, 19> head_layouts()
{
    std::array<MvLayout, 19> a{};
    MvLayout& intro = a[kHeadIntro] =
        head_pop(head_base(MvForm::Block, {MvPlace::Home, mv_fr(0.160), mv_fr(0.463), mv_anchor(kMvLeft, kMvTop)}));
    intro.pitch = mv_fr(1.96);
    intro.lines = 2;
    intro.step_y = mv_fr(2.5);
    intro.rgb = 0x1d191e;
    intro.box = {MvBoxKind::Rule, 0x787576, 0, mv_fr(2.2), 0, mv_fr(2.2), mv_fr(2.2), 0};
    intro.stars = 0;
    intro.star_x = mv_fr(4.4);
    intro.star_y0 = mv_fr(1.35);
    intro.star_y1 = mv_fr(2.1);
    MvLayout& low = a[kHeadLow] =
        head_pop(head_base(MvForm::Block, {MvPlace::Home, mv_fr(0.101), mv_fr(0.853), mv_anchor(kMvLeft, kMvBottom)}));
    low.pitch = mv_fr(1.8);
    low.step_y = mv_fr(2.85);
    low.lines = 3;
    low.rgb = 0x001939;
    MvLayout& high = a[kHeadHigh] = low;
    high.part[0] = {MvPlace::Home, mv_fr(0.89), mv_fr(0.853), mv_anchor(kMvRight, kMvBottom)};
    MvLayout& ruled = a[kHeadRuled] =
        head_base(MvForm::Column, {MvPlace::Home, kHalf, mv_fr(0.323), mv_anchor(kMvMid, kMvTop)});
    ruled.pitch = mv_fr(2.25);
    ruled.reveal = 2;
    ruled.stagger_ms = fx_int(167);
    ruled.move_ms = fx_int(167);
    ruled.rgb = 0x1e1516;
    ruled.box = {MvBoxKind::Rules, 0x636266, 0, mv_fr(5.95), 0, mv_fr(0.253), mv_fr(0.746), 0};
    ruled.flat = kHeadLow;
    a[kHeadLead] =
        head_lead(head_base(MvForm::Lead, {MvPlace::Home, mv_fr(0.108), mv_fr(0.275), mv_anchor(kMvLeft, kMvTop)}));
    MvLayout& flat = a[kHeadFlat] =
        head_base(MvForm::Row, {MvPlace::Home, mv_fr(0.657), mv_fr(0.485), mv_anchor(kMvLeft, kMvBottom)});
    flat.lead = fx_int(38);
    flat.lead_gap = mv_fr(0.1);
    flat.pitch = mv_fr(2.6);
    flat.step_y = mv_fr(2.85);
    flat.offset_em = fx_int(2);
    flat.sides = 1;
    flat.rgb = 0x111118;
    MvLayout& flank = a[kHeadFlank] = a[kHeadLead];
    flank.part[1] = {MvPlace::Home, mv_fr(0.901), mv_fr(0.269), mv_anchor(kMvRight, kMvTop)};
    flank.part[2] = {MvPlace::Home, mv_fr(0.485), mv_fr(0.385), mv_anchor(kMvMid, kMvTop)};
    flank.parts = 3;
    MvLayout& diag = a[kHeadDiag] = a[kHeadLead];
    diag.part[0] = {MvPlace::Home, mv_fr(0.94), mv_fr(0.15), mv_anchor(kMvRight, kMvTop)};
    diag.part[1] = {MvPlace::Home, mv_fr(0.06), mv_fr(0.95), mv_anchor(kMvLeft, kMvBottom)};
    diag.parts = 2;
    diag.lead = fx_int(80);
    MvLayout& edge_l = a[kHeadEdgeL] = a[kHeadLead];
    edge_l.part[0] = {MvPlace::Edge, 0, 0, mv_anchor(kMvLeft, kMvTop)};
    edge_l.lead = fx_int(84);
    edge_l.size = fx_int(36);
    MvLayout& rule = a[kHeadEdgeRule] = edge_l;
    rule.box = {MvBoxKind::Side, 0x636266, 0, mv_fr(0.2), 0, mv_fr(0.115), mv_fr(0.869)};
    MvLayout& edge_r = a[kHeadEdgeR] = rule;
    edge_r.part[0] = {MvPlace::Edge, kOne, 0, mv_anchor(kMvRight, kMvTop)};
    MvLayout& cols = a[kHeadCols] =
        head_base(MvForm::Column, {MvPlace::Home, mv_fr(0.8), mv_fr(0.25), mv_anchor(kMvMid, kMvTop)});
    cols.mirror = {MvPlace::Home, mv_fr(0.2), mv_fr(0.25), mv_anchor(kMvMid, kMvTop)};
    cols.step_x = mv_fr(-1.1);
    cols.lines = 2;
    cols.move_ms = fx_int(167);
    cols.flat = kHeadFlat;
    MvLayout& word = a[kHeadWord] =
        head_base(MvForm::Column, {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)});
    word.size = fx_int(26);
    word.move_ms = fx_int(83);
    word.reveal = 1;
    word.stagger_ms = fx_int(333);
    word.flat = kHeadFlat;
    MvLayout& giant = a[kHeadGiant] =
        head_lead(head_base(MvForm::Edge, {MvPlace::Edge, kOne, mv_fr(0.3), mv_anchor(kMvMid, kMvTop)}));
    giant.lead = fx_int(93);
    giant.fallback = kMvNone;
    MvLayout& pill = a[kHeadPill] =
        head_base(MvForm::Card, {MvPlace::Home, kHalf, mv_fr(0.808), mv_anchor(kMvMid, kMvMid)});
    pill.pitch = mv_fr(2.25);
    pill.in_ms = fx_int(167);
    pill.move_ms = fx_int(167);
    pill.rgb = 0x131316;
    pill.rgb_light = 0x131316;
    pill.halo = 0;
    pill.box = {MvBoxKind::Pill, kHeadOff, mv_fr(1.94), kOne, 0, 0, 0, mv_fr(0.27), mv_fr(0.6), mv_fr(0.6), mv_fr(0.5)};
    MvLayout& title = a[kHeadTitle] =
        head_page({MvPlace::Home, kHalf, mv_fr(0.481), mv_anchor(kMvMid, kMvMid)}, fx_int(42), kHeadScript);
    title.wrap = mv_fr(173.0 / 42);
    title.reveal = 1;
    title.lines = 2;
    MvLayout& sub = a[kHeadSub] =
        head_page({MvPlace::Home, kHalf, mv_fr(0.606), mv_anchor(kMvMid, kMvMid)}, tok::mvSub, kHeadKana);
    sub.lines = 2;
    MvLayout& end = a[kHeadEndTitle] =
        head_page({MvPlace::Home, kHalf, mv_fr(0.335), mv_anchor(kMvMid, kMvMid)}, fx_int(44), kHeadScript);
    end.wrap = mv_fr(181.0 / 44);
    end.reveal = 1;
    end.lines = 2;
    MvLayout& rows = a[kHeadRows] =
        head_page({MvPlace::Home, kHalf, mv_fr(0.52), mv_anchor(kMvMid, kMvTop)}, tok::mvSub, kHeadCredit);
    rows.line_pitch = mv_fr(2.25);
    rows.lines = 2;
    return a;
}

constexpr std::array<MvLayout, 19> kHeadLayouts = head_layouts();

constexpr uint8_t kHeadVerse0[] = {kHeadLow, kHeadHigh}, kHeadVerse[] = {kHeadHigh, kHeadLow}, kHeadThree[] = {3, 3},
                  kHeadRunKana[] = {kHeadFlank, kHeadEdgeRule, kHeadEdgeR, kHeadDiag, kHeadEdgeL, kHeadDiag},
                  kHeadRunFlat[] = {kHeadFlat, kHeadFlat, kHeadFlat, kHeadFlat, kHeadFlat, kHeadFlat},
                  kHeadRunLines[] = {3, 1, 1, 2, 1, 2}, kHeadEnd[] = {kHeadCols, kHeadCols},
                  kHeadEndLast[] = {kHeadCols, kHeadWord}, kHeadEndFlat[] = {kHeadFlat, kHeadFlat},
                  kHeadTail[] = {kHeadGiant}, kHeadTailFlat[] = {kHeadFlat}, kHeadBridge[] = {kHeadPill},
                  kHeadIntroDeck[] = {kHeadIntro}, kHeadTwo[] = {2};

constexpr MvDeckSet kHeadDecks[] = {
    {MvRole::Intro, {kHeadIntroDeck, kHeadIntroDeck}, kHeadTwo, 1, MvStep::Block, kMvAny, kMvAny, false, true, 0},
    {MvRole::Verse, {kHeadVerse0, kHeadVerse0}, kHeadThree, 2, MvStep::Block, 0, kMvAny, false, false, 0},
    {MvRole::Verse, {kHeadVerse, kHeadVerse}, kHeadThree, 2, MvStep::Block, kMvAny, kMvAny, false, false, 0},
    {MvRole::Chorus, {kHeadRunFlat, kHeadRunKana}, kHeadRunLines, 6, MvStep::Block, kMvAny, kMvAny, false, false, 0},
    {MvRole::Chorus, {kHeadEndFlat, kHeadEnd}, nullptr, 2, MvStep::Line, kMvAny, kMvAny, false, false, 2},
    {MvRole::Chorus, {kHeadEndFlat, kHeadEndLast}, nullptr, 2, MvStep::Line, kMvAny, kMvAny, true, false, 2},
    {MvRole::Tail, {kHeadTailFlat, kHeadTail}, nullptr, 1, MvStep::Line, kMvAny, kMvAny, true, false, 0},
    {MvRole::Bridge, {kHeadBridge, kHeadBridge}, nullptr, 1, MvStep::Line, 2, kMvAny, false, false, 0},
};

constexpr uint32_t kHeadCard = 0xf5f0ea, kHeadDusk = 0x0d1225;

constexpr MvTitleRow kHeadCardRows[] = {
    {MvField::Title, nullptr, nullptr, 0, 0, kMvMid, kMvMid, MvFace::Serif, Weight::Regular, Case::Mixed, kHeadTitle},
    {MvField::Artist, nullptr, nullptr, 0, tok::mvCardNameTracking, kMvMid, kMvMid, MvFace::Serif, Weight::Regular,
     Case::Mixed, kHeadSub},
};

constexpr MvTitleRow kHeadEndRows[] = {
    {MvField::Title, nullptr, nullptr, 0, 0, kMvMid, kMvMid, MvFace::Serif, Weight::Regular, Case::Mixed,
     kHeadEndTitle},
    {MvField::Artist, "Artist", "：", 0, mv_fr(0.2), kMvMid, kMvMid, MvFace::Serif, Weight::Regular, Case::Mixed,
     kHeadRows},
    {MvField::Album, "Album", "：", 0, mv_fr(0.2), kMvMid, kMvMid, MvFace::Serif, Weight::Regular, Case::Mixed,
     kHeadRows},
};

constexpr MvPage head_end()
{
    MvPage g{MvPageSpan::Outro, kHeadEndRows, (uint8_t)std::size(kHeadEndRows), {200, 83, 6000}, {200, 40, 1000}, true,
             true, 0, MvPass::Blur, MvPass::Cut, 900};
    g.zoom_ms = 7350;
    g.zoom_to = mv_fr(0.89);
    g.zoom_y = mv_fr(0.525);
    g.zoom_curve = (uint8_t)Curve::Linear;
    return g;
}

constexpr MvPage kHeadPages[] = {
    {MvPageSpan::Intro, kHeadCardRows, (uint8_t)std::size(kHeadCardRows), {400, 83, 460}, {400, 40, 200}, false, true,
     0, MvPass::Blur, MvPass::Cut, 800},
    head_end(),
};

constexpr MvEvent head_open()
{
    MvEvent e{MvEvKind::Fill, MvEvGroup::Over, MvMark::TrackStart, 0, 0, 1083, 0, kOne, kOne, kHeadCard};
    e.hides = 1;
    return e;
}

constexpr MvEvent head_step()
{
    MvEvent e{MvEvKind::Fill, MvEvGroup::Over, MvMark::Page, 0, 0, 83, 0, mv_fr(0.55), mv_fr(0.55), kHeadDusk};
    e.layout = kHeadTitle;
    e.shown = true;
    return e;
}

constexpr MvEvent kHeadEvents[] = {
    head_open(),
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::Change, 0, -667, 667, 0, kOne, kOne, kHeadCard, MvRole::Chorus},
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::Change, 0, -667, 667, 0, kOne, kOne, kHeadCard, MvRole::Bridge},
    {MvEvKind::Sprite, MvEvGroup::Under, MvMark::LineStart, 0, 0, -1, 0, 0, 0, 0, MvRole::Pre, 0, 0, kMvNone, 2},
    {MvEvKind::Sprite, MvEvGroup::Under, MvMark::LineStart, 0, 0, -1, 0, 0, 0, 0, MvRole::Pre, 0, 0, kMvNone, 3},
    {MvEvKind::Card, MvEvGroup::Over, MvMark::TrackStart},
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::TrackEnd, 0, -4500, 2250, 0, 0, kOne, kHeadDusk},
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::TrackEnd, 0, -2250, 2250, 0, kOne, kOne, kHeadDusk},
    {MvEvKind::Fill, MvEvGroup::Under, MvMark::Page, 0, 0, -1, 0, kOne, kOne, kHeadOff},
    head_step(),
};

constexpr MvSprite kHeadSprites[] = {
    {MvShape::Star, 0, 1, mv_fr(10.9), 0, 0, 0, 0x15131b, 256},
    {MvShape::Lamp, 0, 1, mv_fr(23.3), 0, 0, 0, 0, 256},
    {MvShape::Glow, 2, 1, mv_fr(80), mv_fr(3), 0, 0, 0x7ab8e0, 128},
    {MvShape::Glow, 2, 1, mv_fr(60), mv_fr(3), 0, 0, 0x3050c8, 90},
};

constexpr MvCamMove kHeadIntroMv[] = {MvCamMove{}.zooms(mv_fr(-1.3))};
constexpr MvCamMove kHeadVerseMv[] = {MvCamMove{}.drifts(mv_fr(-0.9), 0),
                                      MvCamMove{}.drifts(mv_fr(-1.2), 0).zooms(mv_fr(-1.2)),
                                      MvCamMove{}.drifts(mv_fr(-1.3), 0).zooms(mv_fr(-1.3)),
                                      MvCamMove{}.drifts(mv_fr(-0.8), 0).zooms(mv_fr(-0.3))};
constexpr MvCamMove kHeadPreMv[] = {MvCamMove{}.zooms(mv_fr(-3.0)), MvCamMove{}.zooms(mv_fr(-2.8)),
                                    MvCamMove{}.zooms(mv_fr(-1.8)), MvCamMove{}.zooms(mv_fr(-0.9))};
constexpr MvCamMove kHeadChorusMv[] = {
    {},
    MvCamMove{}.settles(mv_fr(1.31), 450).tilts(mv_fr(-10), 0, 300),
    MvCamMove{}.settles(mv_fr(1.31), 450).tilts(mv_fr(10), 0, 300),
    MvCamMove{}.settles(mv_fr(1.31), 450).exits(700, mv_fr(1.1)),
    MvCamMove{}.settles(mv_fr(0.87), 450),
    MvCamMove{}.settles(mv_fr(1.31), 450).exits(700, mv_fr(1.1)),
    MvCamMove{}.settles(mv_fr(1.31), 450),
    {},
    MvCamMove{}.settles(mv_fr(1.2), 250).tilts(mv_fr(-10), 0, 300),
    MvCamMove{}.settles(mv_fr(1.4), 300).tilts(mv_fr(12), 0, 300),
    MvCamMove{}.settles(mv_fr(1.2), 300).tilts(mv_fr(-15), 0, 300).leans(mv_fr(1.4), 150),
    MvCamMove{}.settles(mv_fr(1.15), 300).tilts(mv_fr(9), 0, 300),
    MvCamMove{}.settles(mv_fr(1.31), 450).exits(700, mv_fr(1.05)),
    MvCamMove{}.settles(mv_fr(1.31), 450),
    MvCamMove{}.settles(mv_fr(1.3), 450).leans(mv_fr(7.6), 300)};
constexpr MvCamMove kHeadBridgeMv[] = {{},
                                       MvCamMove{}.zooms(mv_fr(-1.9)),
                                       MvCamMove{}.tilts(mv_fr(10), 0, 300),
                                       MvCamMove{}.drifts(mv_fr(-2.0), 0).zooms(mv_fr(-2.0)),
                                       MvCamMove{}.settles(mv_fr(1.09), 300),
                                       MvCamMove{}.drifts(mv_fr(1.0), 0).zooms(mv_fr(-2.0)),
                                       MvCamMove{}.drifts(mv_fr(-1.1), 0).zooms(mv_fr(-0.9))};
constexpr uint8_t kHeadOneN[] = {1}, kHeadVerseN[] = {2, 2}, kHeadPreN[] = {1, 1, 1, 1}, kHeadChorusN[] = {7, 3, 4, 1},
                  kHeadBridgeN[] = {5, 2};

constexpr MvCamRow kHeadCamRows[] = {
    mv_row(MvCut::Span, 0, 9200, 0, kHeadIntroMv, kHeadOneN),
    mv_row(MvCut::Block, 0, 11800, 0, kHeadVerseMv, kHeadVerseN),
    mv_row(MvCut::Span, 0, 10800, 0, kHeadPreMv, kHeadPreN),
    mv_row(MvCut::Block, 0, 5500, 0, kHeadChorusMv, kHeadChorusN),
    MvCamRow{MvCut::Join},
    mv_row(MvCut::Block, 0, 10900, 0, kHeadBridgeMv, kHeadBridgeN),
};

constexpr MvCam head_cam()
{
    MvCam c;
    c.rows = kHeadCamRows;
    c.n_rows = (uint8_t)std::size(kHeadCamRows);
    c.map[(int)MvRole::Intro] = 0;
    for (MvRole r : {MvRole::Verse, MvRole::Post, MvRole::GapEnd, MvRole::LastVerse, MvRole::Outro})
        c.map[(int)r] = 1;
    for (MvRole r : {MvRole::Pre, MvRole::PreEnd})
        c.map[(int)r] = 2;
    c.map[(int)MvRole::Chorus] = 3;
    c.map[(int)MvRole::Tail] = 4;
    c.map[(int)MvRole::Bridge] = 5;
    return c;
}

constexpr MvCam kHeadCam = head_cam();

constexpr MvLook headline_look()
{
    MvLook k;
    k.style = MvStyle::Headline;
    k.word = "headline";
    k.shown = "headline";
    k.layouts = kHeadLayouts.data();
    k.n_layouts = (uint8_t)kHeadLayouts.size();
    for (auto& r : k.role)
        r[0] = r[1] = kMvNone;
    auto set = [&k](MvRole r, uint8_t flat, uint8_t kana) {
        k.role[(int)r][0] = flat;
        k.role[(int)r][1] = kana;
    };
    set(MvRole::Intro, kHeadIntro, kHeadIntro);
    set(MvRole::Verse, kHeadLow, kHeadLow);
    set(MvRole::Pre, kHeadLow, kHeadRuled);
    set(MvRole::PreEnd, kHeadFlat, kHeadLead);
    set(MvRole::Chorus, kHeadFlat, kHeadLead);
    set(MvRole::Tail, kHeadFlat, kHeadWord);
    set(MvRole::Bridge, kHeadFlat, kHeadFlat);
    set(MvRole::Outro, kHeadLow, kHeadLow);
    k.decks = kHeadDecks;
    k.n_decks = (uint8_t)std::size(kHeadDecks);
    k.events = kHeadEvents;
    k.n_events = (uint16_t)std::size(kHeadEvents);
    k.sprites = kHeadSprites;
    k.n_sprites = (uint8_t)std::size(kHeadSprites);
    k.pages = kHeadPages;
    k.n_pages = (uint8_t)std::size(kHeadPages);
    k.engine = true;
    k.cam = &kHeadCam;
    k.badge = true;
    k.lamp = 1;
    k.slots = 4;
    k.gap_ms = 8000;
    k.key_glyphs = 3;
    k.intro_lines = 3;
    k.intro_gap_ms = 4000;
    k.intro_over_chorus = true;
    k.entry_glyphs = 2;
    k.entry_lines = 2;
    k.join_sections = 2;
    k.end_at_marking = true;
    k.tail_call = 2;
    k.twin_entry = true;
    k.pre_run = true;
    k.pre_span_ms = 10800;
    k.pre_end = true;
    k.pre_end_glyphs = 4;
    k.tail = true;
    k.tail_glyphs = 3;
    k.no_last_verse = true;
    k.span_roles[0] = {2, MvRole::Bridge};
    return k;
}

}

constexpr MvLook kMvHeadline = headline_look();
static_assert(mv_valid(kMvHeadline), "every id in the look is in range");

}
