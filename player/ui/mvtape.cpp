#include "mvlook.h"

#include <array>
#include <initializer_list>
#include <iterator>

#include "../core/curves.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr uint32_t kTapeInk = 0xfafefd, kTapeBox = 0x1c2122, kTapeLit = 0x2a3330, kTapeCard = 0x0e0f11,
                   kTapeRed = 0xe86c5a, kTapeTitleInk = 0xf4fdfd, kTapeTitleBox = 0x1a2423;
constexpr uint8_t kTapeCol = 0, kTapeMid = 1, kTapeStep = 2, kTapeLeft = 3, kTapeRight = 4, kTapeIndent = 5,
                  kTapeBig = 6, kTapeZig = 7, kTapeSide = 8, kTapeWide = 9, kTapeLow = 10, kTapeTitle = 11,
                  kTapeArtist = 12, kTapeAlbum = 13, kTapeVerseCol = 14, kTapeIntroMid = 15;
constexpr int32_t kTapeBlack = 2500;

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
    k.box.pad = mv_fr(0.09);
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

constexpr MvLayout tape_typed(MvLayout k, int in_ms)
{
    k.reveal = 1;
    k.stagger_ms = fx_int(50);
    k.in_ms = fx_int(in_ms);
    k.move_ms = fx_int(in_ms);
    k.fade = true;
    return k;
}

constexpr MvLayout tape_faded(MvLayout k)
{
    k.reveal = 1;
    k.stagger_ms = 0;
    k.in_ms = fx_int(125);
    k.move_ms = fx_int(125);
    return k;
}

constexpr MvLayout tape_boxed(MvLayout k)
{
    k = tape_faded(k);
    k.fade = true;
    k.box_fade = true;
    return k;
}

constexpr MvLayout tape_block(fx size, fx pitch)
{
    MvLayout k;
    k.form = MvForm::Block;
    k.part[0] = {MvPlace::Home, mv_fr(0.1), mv_fr(0.418), mv_anchor(kMvLeft, kMvTop)};
    k.size = size;
    k.min_size = tok::mvSub;
    k.line_pitch = pitch;
    k.piece_pitch = mv_fr(1.45);
    k.rgb = kTapeTitleInk;
    k.rgb_light = kTapeTitleInk;
    k.halo = 0;
    return k;
}

constexpr std::array<MvLayout, 16> tape_layouts()
{
    std::array<MvLayout, 16> a{};
    MvLayout& col = a[kTapeCol] =
        tape_typed(tape_base(MvForm::Column, {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)}), 83);
    col.pitch = mv_fr(1.5);
    col.fallback = kTapeMid;
    col.box.lead = col.box.tail = mv_fr(0.12);
    col.box.top = mv_fr(-0.015);
    col.box.bottom = mv_fr(1.015);
    col.box.out = fx_int(83);
    col.box.pad = 0;
    MvLayout& vcol = a[kTapeVerseCol] = tape_boxed(col);
    vcol.bare = kTapeCol;
    MvLayout& mid = a[kTapeMid] =
        tape_faded(tape_base(MvForm::Row, {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)}));
    mid.pitch = mv_fr(1.45);
    mid.kana = mv_fr(0.86);
    mid.latin_track = tok::mvCardNameTracking;
    a[kTapeIntroMid] = tape_typed(mid, 125);
    mid.bare = kTapeIntroMid;
    a[kTapeStep] =
        tape_stack({MvPlace::Home, mv_fr(0.1), mv_fr(0.5), mv_anchor(kMvLeft, kMvTop)}, fx_int(3), mv_fr(1.6), 2);
    a[kTapeLeft] = tape_stack({MvPlace::Home, mv_fr(0.1), mv_fr(0.44), mv_anchor(kMvLeft, kMvTop)}, 0, mv_fr(1.8), 3);
    a[kTapeRight] = tape_stack({MvPlace::Home, mv_fr(0.9), mv_fr(0.53), mv_anchor(kMvRight, kMvTop)}, 0, fx_int(2), 2);
    MvLayout& indent = a[kTapeIndent] =
        tape_stack({MvPlace::Home, mv_fr(0.1), mv_fr(0.47), mv_anchor(kMvLeft, kMvTop)}, mv_fr(1.1), mv_fr(1.85), 2);
    indent.size = fx_int(16);
    MvLayout& big = a[kTapeBig] =
        tape_boxed(tape_base(MvForm::BigRow, {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)}));
    big.size = fx_int(36);
    big.min_size = tok::mvLyric;
    big.lines = 2;
    big.pitch = mv_fr(1.75);
    big.line_pitch = mv_fr(1.6);
    big.zig = mv_fr(0.4);
    big.latin_track = tok::mvCardNameTracking;
    big.box = {MvBoxKind::Cell, kTapeLit, 0, mv_fr(0.06), mv_fr(0.06), mv_fr(0.1), mv_fr(1.04)};
    big.box.pad = mv_fr(0.06);
    MvLayout& zig = a[kTapeZig] =
        tape_faded(tape_base(MvForm::Row, {MvPlace::Home, mv_fr(0.1), mv_fr(0.36), mv_anchor(kMvLeft, kMvTop)}));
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
    MvLayout& title = a[kTapeTitle] = tape_block(fx_mul(tok::mvSub, mv_fr(2.93)), 0);
    title.lines = 2;
    title.box = {MvBoxKind::Under, kTapeTitleBox, 0, mv_fr(0.09), 0, mv_fr(-0.05), mv_fr(1.03)};
    title.box.pad = mv_fr(0.04);
    MvLayout& artist = a[kTapeArtist] = tape_block(tok::mvSub, mv_fr(2.2));
    artist.join = true;
    artist.lines = 2;
    MvLayout& album = a[kTapeAlbum] = artist;
    album.line_pitch = mv_fr(1.45);
    return a;
}

constexpr std::array<MvLayout, 16> kTapeLayouts = tape_layouts();

constexpr uint8_t kTapeVerseFlat[] = {kTapeStep, kTapeLeft, kTapeMid, kTapeMid, kTapeMid, kTapeMid, kTapeRight,
                                      kTapeIndent},
                  kTapeVerseKana[] = {kTapeStep, kTapeLeft, kTapeVerseCol, kTapeVerseCol, kTapeVerseCol, kTapeVerseCol,
                                      kTapeRight, kTapeIndent},
                  kTapeVerseLines[] = {2, 3, 1, 1, 1, 1, 2, 2}, kTapeRun[] = {kTapeBig, kTapeZig, kTapeSide},
                  kTapeRunLines[] = {1, 3, 2}, kTapeOutro[] = {kTapeLow}, kTapeOutroLines[] = {4};

constexpr MvDeckSet kTapeDecks[] = {
    {MvRole::Verse, {kTapeVerseFlat, kTapeVerseKana}, kTapeVerseLines, 8, MvStep::Block, kMvAny, kMvAny, false, true,
     0},
    {MvRole::Chorus, {kTapeRun, kTapeRun}, kTapeRunLines, 3, MvStep::Block, kMvAny, kMvAny, false, true, 0},
    {MvRole::Outro, {kTapeOutro, kTapeOutro}, kTapeOutroLines, 1, MvStep::Block, kMvAny, kMvAny, false, true, 0},
};

constexpr MvEvent tape_card(MvMark at, MvRole role)
{
    MvEvent e{MvEvKind::Fill, MvEvGroup::Under, at};
    e.dur_ms = 1600;
    e.shown = true;
    e.a = kOne;
    e.b = kOne;
    e.rgb = kTapeCard;
    e.role = role;
    e.bare = true;
    return e;
}

constexpr MvEvent tape_bars()
{
    MvEvent e{MvEvKind::Bars, MvEvGroup::Under, MvMark::Entry};
    e.dur_ms = -1;
    e.rgb = 0x000000;
    e.top = mv_fr(0.122);
    e.bottom = mv_fr(0.122);
    e.lead = true;
    e.pre_span = true;
    e.cut = true;
    return e;
}

constexpr MvEvent tape_wash(int32_t offset_ms, int32_t dur_ms, fx a, fx b)
{
    MvEvent e{MvEvKind::Fill, MvEvGroup::Over, MvMark::Page};
    e.offset_ms = offset_ms;
    e.dur_ms = dur_ms;
    e.a = a;
    e.b = b;
    e.rgb = 0xffffff;
    e.layout = kTapeTitle;
    return e;
}

constexpr MvEvent tape_spot(int32_t offset_ms, int32_t dur_ms, fx a, fx b, MvPart from, MvPart to)
{
    MvEvent e{MvEvKind::Spot, MvEvGroup::Under, MvMark::Page};
    e.offset_ms = offset_ms;
    e.dur_ms = dur_ms;
    e.a = a;
    e.b = b;
    e.rgb = 0xffffff;
    e.side = from.ax;
    e.top = from.ay;
    e.side_to = to.ax;
    e.top_to = to.ay;
    e.reach = fx_int(240);
    e.layout = kTapeTitle;
    return e;
}

constexpr MvPart kTapeSpotIn = {MvPlace::Home, mv_fr(0.45), mv_fr(0.35)},
                 kTapeSpotMid = {MvPlace::Home, mv_fr(0.475), mv_fr(0.4)},
                 kTapeSpotOn = {MvPlace::Home, kHalf, mv_fr(0.45)};

constexpr MvEvent kTapeEvents[] = {
    tape_card(MvMark::LineStart, MvRole::Intro),
    tape_card(MvMark::Change, MvRole::Intro),
    tape_card(MvMark::Change, MvRole::Verse),
    tape_card(MvMark::Change, MvRole::Chorus),
    tape_card(MvMark::Change, MvRole::Bridge),
    tape_bars(),
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::Entry, 0, 0, 1250, (uint8_t)Curve::EaseIn, mv_fr(0.8), 0, kTapeRed},
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::Entry, 0, 0, 420, 0, kOne, 0, 0xffffff},
    tape_wash(0, 300, kOne, mv_fr(0.82)),
    tape_wash(300, 100, mv_fr(0.82), mv_fr(0.48)),
    tape_wash(400, 300, mv_fr(0.48), mv_fr(0.2)),
    tape_wash(700, 300, mv_fr(0.2), mv_fr(0.11)),
    tape_wash(1000, 100, mv_fr(0.11), mv_fr(0.03)),
    tape_wash(1100, 200, mv_fr(0.03), 0),
    tape_spot(0, 300, kOne, kOne, kTapeSpotIn, kTapeSpotIn),
    tape_spot(300, 100, kOne, mv_fr(0.71), kTapeSpotIn, kTapeSpotIn),
    tape_spot(400, 100, mv_fr(0.71), mv_fr(0.56), kTapeSpotIn, kTapeSpotMid),
    tape_spot(500, 100, mv_fr(0.56), mv_fr(0.505), kTapeSpotMid, kTapeSpotOn),
    tape_spot(600, 300, mv_fr(0.505), mv_fr(0.34), kTapeSpotOn, kTapeSpotOn),
    tape_spot(900, 100, mv_fr(0.34), mv_fr(0.27), kTapeSpotOn, kTapeSpotOn),
    tape_spot(1000, 100, mv_fr(0.27), mv_fr(0.13), kTapeSpotOn, kTapeSpotOn),
    tape_spot(1100, 200, mv_fr(0.13), 0, kTapeSpotOn, kTapeSpotOn),
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::TrackEnd, 0, -kTapeBlack, kTapeBlack, 0, 0, kOne, 0x000000},
};

constexpr MvTitleRow tape_row(MvField field, const char* label, uint8_t layout)
{
    MvTitleRow r;
    r.field = field;
    r.label = label;
    r.joiner = label ? " - " : nullptr;
    r.track = tok::mvCardNameTracking;
    r.face = MvFace::Serif;
    r.weight = Weight::Regular;
    r.layout = layout;
    return r;
}

constexpr MvTitleRow kTapeRows[] = {tape_row(MvField::Title, nullptr, kTapeTitle),
                                    tape_row(MvField::Artist, "Artist", kTapeArtist),
                                    tape_row(MvField::Album, "Album", kTapeAlbum)};

constexpr MvPage tape_span(MvPageSpan span, int32_t lead_ms)
{
    MvPage g;
    g.span = span;
    g.rows = kTapeRows;
    g.n_rows = (uint8_t)std::size(kTapeRows);
    g.len = {0, 0, 19400};
    g.min = {0, 0, 1000};
    g.rest = true;
    g.keep = true;
    g.lead_ms = lead_ms;
    return g;
}

constexpr MvPage kTapePages[] = {tape_span(MvPageSpan::Intro, 0), tape_span(MvPageSpan::Outro, kTapeBlack)};

constexpr MvCamMove kTapeIntroMv[] = {{}, MvCamMove{}.drifts(mv_fr(-1.4), 0).zooms(mv_fr(-0.3))};
constexpr MvCamMove kTapeVerseMv[] = {MvCamMove{}.on(MvBase::Tight).drifts(0, mv_fr(-2.0)),
                                      MvCamMove{}.on(MvBase::Tight).zooms(mv_fr(-0.1)),
                                      MvCamMove{}.on(MvBase::Tight).drifts(mv_fr(0.3), 0).zooms(mv_fr(-0.2)),
                                      MvCamMove{}.on(MvBase::Tight).drifts(mv_fr(0.2), 0).zooms(mv_fr(-0.1))};
constexpr MvCamMove kTapePreMv[] = {MvCamMove{}.on(MvBase::Tight).drifts(0, mv_fr(-1.3)).zooms(mv_fr(-0.2)),
                                    MvCamMove{}.on(MvBase::Tight).drifts(0, mv_fr(-1.3)).zooms(mv_fr(-0.2)),
                                    MvCamMove{}.on(MvBase::Tight).drifts(mv_fr(0.4), mv_fr(-1.1)),
                                    MvCamMove{}.on(MvBase::Tight).zooms(mv_fr(-1.6)),
                                    MvCamMove{}.steps(mv_fr(0.89)).zooms(mv_fr(-1.6)),
                                    MvCamMove{}.steps(mv_fr(0.89)).zooms(mv_fr(-0.7)),
                                    MvCamMove{}.steps(mv_fr(0.89)).zooms(mv_fr(-0.7))};
constexpr MvCamMove kTapeChorusMv[] = {MvCamMove{}.on(MvBase::Fill)};
constexpr MvCamMove kTapeOutroMv[] = {{}};
constexpr uint8_t kTapeOneN[] = {1}, kTapeIntroN[] = {2}, kTapeVerseN[] = {2, 2}, kTapePreN[] = {3, 4};

constexpr MvCamRow kTapeCamRows[] = {
    mv_row(MvCut::Span, 0, 6200, 1300, kTapeIntroMv, kTapeIntroN),
    mv_row(MvCut::Span, 0, 19100, 0, kTapeVerseMv, kTapeVerseN),
    mv_row(MvCut::Line, 0, 8300, 0, kTapePreMv, kTapePreN),
    mv_row(MvCut::Span, 0, 19000, 0, kTapeChorusMv, kTapeOneN),
    mv_row(MvCut::Span, 0, 19500, 0, kTapeOutroMv, kTapeOneN),
};

constexpr MvCam tape_cam()
{
    MvCam c;
    c.rows = kTapeCamRows;
    c.n_rows = (uint8_t)std::size(kTapeCamRows);
    c.map[(int)MvRole::Intro] = 0;
    for (MvRole r : {MvRole::Verse, MvRole::Post, MvRole::GapEnd, MvRole::Bridge, MvRole::LastVerse})
        c.map[(int)r] = 1;
    for (MvRole r : {MvRole::Pre, MvRole::PreEnd})
        c.map[(int)r] = 2;
    for (MvRole r : {MvRole::Chorus, MvRole::Tail})
        c.map[(int)r] = 3;
    c.map[(int)MvRole::Outro] = 4;
    return c;
}

constexpr MvCam kTapeCam = tape_cam();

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
    set(MvRole::Intro, kTapeMid, kTapeVerseCol);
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
    k.cam = &kTapeCam;
    k.slots = 5;
    k.layers = 5;
    k.pages = kTapePages;
    k.n_pages = (uint8_t)std::size(kTapePages);
    k.gap_ms = 10000;
    k.gap_read = true;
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
static_assert(mv_valid(kMvTape), "every id in the look is in range");

}
