#include "mvlook.h"

#include <array>
#include <initializer_list>
#include <iterator>

#include "../core/curves.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr uint32_t kSoftWhite = 0xf8fdfc;
constexpr uint8_t kSoftSmall = 0, kSoftBig = 1, kSoftVert = 2, kSoftMag = 3, kSoftBridge = 4, kSoftRole = 5,
                  kSoftLabel = 6, kSoftWord = 7, kSoftPre = 8, kSoftSide1 = 9, kSoftSide2 = 10, kSoftTitle = 11,
                  kSoftName = 12, kSoftEnd = 13;
constexpr uint8_t kSoftOutro = 4;

constexpr fx kSoftVertPath[][2] = {{mv_fr(-0.26), mv_fr(5.10)}, {mv_fr(-0.90), mv_fr(5.44)},
                                   {mv_fr(-1.50), mv_fr(5.66)}, {mv_fr(-2.10), mv_fr(5.96)},
                                   {mv_fr(-2.90), mv_fr(6.36)}, {mv_fr(-3.60), mv_fr(6.80)},
                                   {mv_fr(-3.96), mv_fr(7.40)}, {mv_fr(-3.90), mv_fr(7.84)},
                                   {mv_fr(-3.30), mv_fr(8.40)}, {mv_fr(-1.90), mv_fr(8.80)},
                                   {mv_fr(-0.30), mv_fr(9.30)}, {mv_fr(1.10), mv_fr(10.40)},
                                   {mv_fr(1.10), mv_fr(11.80)}, {mv_fr(-0.30), mv_fr(13.40)},
                                   {mv_fr(-1.90), mv_fr(14.60)}, {mv_fr(-3.10), mv_fr(16.00)}};
constexpr MvCurve kSoftVertCurve = {kSoftVertPath, (uint8_t)std::size(kSoftVertPath), mv_fr(0.06),
                                   mv_fr(0.28), mv_fr(0.18), 2000, 1250, 0x6acbb1};

constexpr MvEvent soft_bands(MvMark at, MvRole role, int32_t offset_ms, uint32_t rgb, fx from, int32_t slide_ms)
{
    MvEvent e{MvEvKind::Bars, MvEvGroup::Under, at};
    e.offset_ms = offset_ms;
    e.dur_ms = -1;
    e.rgb = rgb;
    e.a = from;
    e.slide_ms = slide_ms;
    e.role = role;
    e.top = mv_fr(0.125);
    e.bottom = mv_fr(0.127);
    return e;
}

constexpr MvEvent soft_word()
{
    MvEvent e{MvEvKind::Fill, MvEvGroup::Over, MvMark::Entry, 0, -1400, 1400, 0, kOne, kOne, 0xfcfefa};
    e.after_ms = 1000;
    e.min_ms = 600;
    e.word = kSoftWord;
    return e;
}

constexpr MvEvent soft_lift(uint8_t layout, int32_t offset_ms, int32_t dur_ms, fx a, fx b, Curve c, bool end = false,
                            uint32_t rgb = 0xffffff)
{
    MvEvent e{MvEvKind::Fill, MvEvGroup::Over, MvMark::Page};
    e.shown = end;
    e.offset_ms = offset_ms;
    e.dur_ms = dur_ms;
    e.curve = (uint8_t)c;
    e.a = a;
    e.b = b;
    e.rgb = rgb;
    e.layout = layout;
    return e;
}

constexpr MvEvent soft_black()
{
    MvEvent e{MvEvKind::Fill, MvEvGroup::Over, MvMark::TrackEnd, 0, -500, 500, 0, 0, kOne, 0x000000};
    e.hides = 1 << kSoftOutro;
    return e;
}

constexpr MvEvent soft_cut(uint8_t layout, int32_t offset_ms, int32_t dur_ms)
{
    MvEvent e{MvEvKind::Blur, MvEvGroup::Ground, MvMark::Page};
    e.offset_ms = offset_ms;
    e.dur_ms = dur_ms;
    e.layout = layout;
    e.sharp = true;
    return e;
}

constexpr MvEvent soft_pull(uint8_t run, int32_t dur_ms)
{
    MvEvent e{MvEvKind::Blur, MvEvGroup::Ground, MvMark::LineStart, run};
    e.dur_ms = dur_ms;
    e.role = MvRole::Chorus;
    e.layout = kSoftSmall;
    e.sharp = true;
    return e;
}

constexpr MvLayout soft_page_layout(fx x, fx y, uint8_t anchor, fx size, uint32_t rgb, int at_ms, int move_ms)
{
    MvLayout l;
    l.form = MvForm::Block;
    l.part[0] = {MvPlace::Home, x, y, anchor};
    l.size = size;
    l.min_size = size;
    l.at_ms = fx_int(at_ms);
    l.move_ms = fx_int(move_ms);
    l.rgb = rgb;
    l.rgb_light = kSoftWhite;
    l.halo = 0;
    return l;
}

constexpr std::array<MvLayout, 14> soft_layouts()
{
    std::array<MvLayout, 14> a{};
    MvLayout& small = a[kSoftSmall];
    small.form = MvForm::Row;
    small.part[0] = {MvPlace::Row, mv_fr(0.495), mv_fr(0.496), mv_anchor(kMvMid, kMvMid)};
    small.size = tok::mvSub;
    small.pitch = mv_fr(1.4);
    small.kana = mv_fr(0.62);
    small.in_ms = fx_int(250);
    small.move_ms = fx_int(250);
    small.out_ms = fx_int(208);
    small.widen = mv_fr(0.17);
    small.widen_long = mv_fr(0.45);
    small.widen_after_ms = fx_int(3000);
    small.widen_ms = fx_int(600);
    small.rgb = 0x1c3f6d;
    small.rgb_light = kSoftWhite;
    MvLayout& big = a[kSoftBig];
    big.form = MvForm::BigRow;
    big.part[0] = {MvPlace::Row, mv_fr(0.515), mv_fr(0.71), mv_anchor(kMvMid, kMvMid)};
    big.size = mv_fr(0.264 * 240);
    big.min_size = mv_fr(0.24 * 240);
    big.latin_min = fx_int(30);
    big.lines = 3;
    big.kana = mv_fr(0.56);
    big.line_pitch = mv_fr(1.1);
    big.move_ms = fx_int(375);
    big.out_ms = fx_int(271);
    big.rgb = kSoftWhite;
    big.rgb_light = kSoftWhite;
    big.halo = 128;
    MvLayout& vert = a[kSoftVert];
    vert.form = MvForm::Column;
    vert.part[0] = {MvPlace::Home, mv_fr(0.853), mv_fr(0.259), mv_anchor(kMvMid, kMvTop)};
    vert.mirror = {MvPlace::Home, mv_fr(0.235), mv_fr(0.259), mv_anchor(kMvMid, kMvTop)};
    vert.size = tok::mvSub;
    vert.pitch = mv_fr(0.92);
    vert.step_x = mv_fr(-2.1);
    vert.step_y = mv_fr(3.0);
    vert.drift_y_em = mv_fr(-1.38);
    vert.drift_ms = fx_int(7000);
    vert.lines = 2;
    vert.offset_em = kOne;
    vert.in_ms = fx_int(250);
    vert.move_ms = fx_int(500);
    vert.out_ms = fx_int(250);
    vert.rgb = 0x505d76;
    vert.rgb_light = kSoftWhite;
    vert.box = {MvBoxKind::Bar, 0xfbffff, mv_fr(0.5), kOne, mv_fr(1.1), 0, 0, 0};
    vert.box.pad = mv_fr(1.05);
    vert.curve = &kSoftVertCurve;
    MvLayout& mag = a[kSoftMag];
    mag.form = MvForm::Row;
    mag.part[0] = {MvPlace::Home, mv_fr(0.139), mv_fr(0.432), mv_anchor(kMvLeft, kMvMid)};
    mag.size = tok::mvSub;
    mag.pitch = kOne;
    mag.kana = mv_fr(0.56);
    mag.step_x = mv_fr(3.4);
    mag.step_y = mv_fr(2.8);
    mag.lines = 2;
    mag.offset_em = kOne;
    mag.in_ms = fx_int(250);
    mag.move_ms = fx_int(583);
    mag.out_ms = fx_int(250);
    mag.drift_em = mv_fr(-1.3);
    mag.drift_ms = fx_int(7000);
    mag.rgb = 0x4d5774;
    mag.rgb_light = kSoftWhite;
    mag.box = {MvBoxKind::Under, 0xfcfcfc, 0, kOne, mv_fr(1.35), mv_fr(0.42), mv_fr(0.93), 0};
    MvLayout& bridge = a[kSoftBridge];
    bridge.form = MvForm::Row;
    bridge.part[0] = {MvPlace::Home, mv_fr(0.147), mv_fr(0.733), mv_anchor(kMvLeft, kMvMid)};
    bridge.mirror = {MvPlace::Home, mv_fr(0.853), mv_fr(0.733), mv_anchor(kMvRight, kMvMid)};
    bridge.size = tok::mvSub;
    bridge.pitch = mv_fr(1.1);
    bridge.offset_em = mv_fr(1.54);
    bridge.sides = 1;
    bridge.drift_em = mv_fr(-1.54);
    bridge.drift_ms = fx_int(3500);
    bridge.in_ms = fx_int(208);
    bridge.move_ms = fx_int(208);
    bridge.out_ms = fx_int(250);
    bridge.rgb = 0x90929a;
    bridge.rgb_light = kSoftWhite;
    a[kSoftLabel] = soft_page_layout(0, 0, 0, tok::mvSub, 0x206399, 0, 0);
    MvLayout& side1 = a[kSoftSide1] =
        soft_page_layout(mv_fr(0.90), kHalf, mv_anchor(kMvRight, kMvMid), fx_int(19), 0x206399, 1792, 0);
    side1.line_pitch = mv_fr(1.8);
    MvLayout& side2 = a[kSoftSide2] = side1;
    side2.part[0] = {MvPlace::Home, mv_fr(0.10), kHalf, mv_anchor(kMvLeft, kMvMid)};
    side2.at_ms = fx_int(42);
    MvLayout& title = a[kSoftTitle] =
        soft_page_layout(kHalf, mv_fr(0.481), mv_anchor(kMvMid, kMvMid), fx_int(24), 0x296793, 459, 417);
    title.form = MvForm::Row;
    title.reveal = 1;
    title.lines = 2;
    title.line_pitch = mv_fr(1.1);
    title.fade = true;
    title.in_ms = fx_int(417);
    MvLayout& end = a[kSoftEnd] = title;
    end.rgb = 0x10315f;
    end.at_ms = 0;
    end.in_ms = end.move_ms = fx_int(481);
    a[kSoftRole] = soft_page_layout(0, 0, 0, tok::mvSub, 0x22618d, 0, 0);
    MvLayout& name = a[kSoftName] =
        soft_page_layout(mv_fr(0.534), kHalf, mv_anchor(kMvMid, kMvMid), tok::mvSub, 0x38678f, 542, 0);
    name.line_pitch = mv_fr(2.19);
    MvLayout& word = a[kSoftWord];
    word.form = MvForm::Column;
    word.part[0] = {MvPlace::Home, kHalf, mv_fr(0.465), mv_anchor(kMvMid, kMvTop)};
    word.size = tok::mvSub;
    word.pitch = mv_fr(1.1);
    word.in_ms = fx_int(292);
    word.stagger_ms = fx_int(375);
    word.rgb = 0xa8ced0;
    word.rgb_light = 0xa8ced0;
    MvLayout& pre = a[kSoftPre] = a[kSoftSmall];
    pre.rgb = 0x536b7f;
    return a;
}

constexpr std::array<MvLayout, 14> kSoftLayouts = soft_layouts();

constexpr uint8_t kSoftVerseFlat[] = {kSoftMag, kSoftMag, kSoftMag}, kSoftVerseKana[] = {kSoftMag, kSoftVert, kSoftMag},
                  kSoftVerseLines[] = {2, 2, 2}, kSoftChorus[] = {kSoftBig, kSoftBig, kSoftSmall},
                  kSoftLast[] = {kSoftBig, kSoftSmall, kSoftBig, kSoftBig, kSoftSmall};

constexpr MvDeckSet kSoftDecks[] = {
    {MvRole::Verse, {kSoftVerseFlat, kSoftVerseKana}, kSoftVerseLines, 3, MvStep::Block, kMvAny, kMvAny, false, false,
     0},
    {MvRole::Chorus, {kSoftChorus, kSoftChorus}, nullptr, 3, MvStep::Line, kMvAny, kMvAny, false, true, 0},
    {MvRole::Chorus, {kSoftLast, kSoftLast}, nullptr, 5, MvStep::Line, kMvAny, kMvAny, true, false, 0},
};

constexpr MvEvent kSoftEvents[] = {
    soft_word(),
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::Entry, 0, 0, 333, 0, kOne, 0, 0xfbeaf3},
    {MvEvKind::Flash, MvEvGroup::Over, MvMark::TrackStart},
    soft_pull(1, 2200),
    soft_pull(2, 1700),
    soft_pull(3, 1700),
    soft_lift(kSoftSide2, 0, 333, mv_fr(0.2), 0, Curve::Linear),
    soft_cut(kSoftSide2, 0, 500),
    soft_lift(kSoftTitle, -167, 208, 0, tok::mvFlash, Curve::EaseIn),
    soft_lift(kSoftTitle, 42, 333, tok::mvFlash, tok::mvFlash, Curve::Linear),
    soft_lift(kSoftTitle, 375, 250, tok::mvFlash, 0, Curve::EaseOut),
    soft_cut(kSoftName, 125, 667),
    soft_lift(kSoftName, -500, 542, 0, tok::mvFlash, Curve::EaseIn, true),
    soft_lift(kSoftName, 42, 83, tok::mvFlash, tok::mvFlash, Curve::Linear, true),
    soft_lift(kSoftName, 125, 125, tok::mvFlash, 0, Curve::EaseOut, true),
    soft_lift(kSoftEnd, -500, 500, 0, kOne, Curve::Linear, true, 0x000000),
    soft_black(),
    {MvEvKind::Wash, MvEvGroup::Under, MvMark::LineStart, 0, 0, -1, 0, 0, 0, 0, MvRole::Bridge},
    soft_bands(MvMark::TrackStart, MvRole::Count, 1917, 0xf2f7fa, mv_fr(1.86), 1000),
    soft_bands(MvMark::LineStart, MvRole::Pre, 0, 0xfcfcfc, mv_fr(1.51), 2250),
    {MvEvKind::Sprite, MvEvGroup::Under, MvMark::TrackStart, 0, 0, -1, 0, 0, 0, 0, MvRole::Count, 0, 0, kMvNone, 0},
    {MvEvKind::Sprite, MvEvGroup::Under, MvMark::LineStart, 0, 0, -1, 0, 0, 0, 0, MvRole::Verse, 0, 0, kMvNone, 0},
    {MvEvKind::Sprite, MvEvGroup::Under, MvMark::LineStart, 0, 0, -1, 0, 0, 0, 0, MvRole::Pre, 0, 0, kMvNone, 0},
    {MvEvKind::Sprite, MvEvGroup::Under, MvMark::LineStart, 0, 0, -1, 0, 0, 0, 0, MvRole::Chorus, 0, 0, kMvNone, 0},
    {MvEvKind::Sprite, MvEvGroup::Under, MvMark::LineStart, 0, 0, -1, 0, 0, 0, 0, MvRole::Bridge, 0, 0, kMvNone, 1},
    {MvEvKind::Sprite, MvEvGroup::Under, MvMark::TrackStart, 0, 0, 0, 0, 0, 0, 0, MvRole::Count, 0, 0, kMvNone, 2},
    {MvEvKind::Prism, MvEvGroup::Under, MvMark::LineStart, 0, 0, 3300, 0, mv_fr(0.3), 0, 0, MvRole::Chorus, 0, 0,
     kSoftSmall, 3},
};

constexpr MvTitleRow soft_row(MvField field, const char* label, uint8_t align, uint8_t label_layout, uint8_t layout)
{
    MvTitleRow r;
    r.field = field;
    r.label = label;
    r.label_align = r.name_align = align;
    r.face = r.label_face = MvFace::Sans;
    r.weight = r.label_weight = Weight::Bold;
    r.layout = layout;
    r.label_layout = label_layout;
    r.stack = true;
    return r;
}

constexpr MvTitleRow soft_title(uint8_t layout)
{
    MvTitleRow r;
    r.name_align = kMvMid;
    r.face = MvFace::Sans;
    r.layout = layout;
    return r;
}

constexpr MvTitleRow soft_credit(MvField field, const char* label)
{
    MvTitleRow r = soft_row(field, label, kMvLeft, kSoftRole, kSoftName);
    r.stack = false;
    r.gap = mv_fr(1.52);
    r.face = MvFace::Serif;
    r.weight = Weight::Regular;
    return r;
}

constexpr MvTitleRow kSoftSide1Rows[] = {soft_row(MvField::Artist, "Artist", kMvRight, kSoftLabel, kSoftSide1)};
constexpr MvTitleRow kSoftSide2Rows[] = {soft_row(MvField::Album, "Album", kMvLeft, kSoftLabel, kSoftSide2)};
constexpr MvTitleRow kSoftTitleRows[] = {soft_title(kSoftTitle)};
constexpr MvTitleRow kSoftEndRows[] = {soft_title(kSoftEnd)};
constexpr MvTitleRow kSoftTableRows[] = {soft_credit(MvField::Artist, "Artist"), soft_credit(MvField::Album, "Album")};

constexpr MvPage kSoftPages[] = {
    {MvPageSpan::Intro, kSoftSide1Rows, (uint8_t)std::size(kSoftSide1Rows), {2125, 0, 3208}, {2125, 0, 1167}, false,
     false, 2, MvPass::Cut, MvPass::Blur, 0, 333},
    {MvPageSpan::Intro, kSoftSide2Rows, (uint8_t)std::size(kSoftSide2Rows), {583, 0, 3042}, {583, 0, 917}, false, false,
     1, MvPass::BlurFade, MvPass::Blur, 333, 208},
    {MvPageSpan::Intro, kSoftTitleRows, (uint8_t)std::size(kSoftTitleRows), {667, 417, 3831}, {667, 150, 1000}, true,
     true, 3, MvPass::Cut, MvPass::Blur, 0, 208},
    {MvPageSpan::Intro, kSoftTableRows, (uint8_t)std::size(kSoftTableRows), {1292, 0, 5666}, {1292, 0, 708}, false,
     false, 0, MvPass::BlurFade, MvPass::Fade, 250, 500, 167},
    {MvPageSpan::Outro, kSoftEndRows, (uint8_t)std::size(kSoftEndRows), {500, 481, 5590}, {500, 150, 1000}, false, true,
     0, MvPass::Cut, MvPass::Cut},
};

static_assert(kSoftPages[kSoftOutro].span == MvPageSpan::Outro, "the track end black hides the outro page");

constexpr uint32_t kSoftHues[] = {0xffc0d8, 0xfff4b0, 0xc0f8c8, 0xb0ecf8};

constexpr MvSprite kSoftSprites[] = {
    {MvShape::Leaf, 7, 16, mv_fr(5.8), mv_fr(8.2), 0, mv_fr(0.5), 0xdcdf8e, 180},
    {MvShape::Petal, 15, 16, mv_fr(8.0), mv_fr(14.9), mv_fr(6.2), 0, 0xacd1f4, 200},
    {MvShape::Glow, 24, 1, mv_fr(0.45), mv_fr(5.3), 0, 0, 0xffffff, 110},
    {MvShape::Arc, 1, 1, mv_fr(8.0), 0, 0, 0, 0xffffff, 256, mv_fr(400)},
};

constexpr MvCamMove kSoftVerseMv[] = {MvCamMove{}.drifts(mv_fr(-1.0), 0).zooms(mv_fr(-0.5)),
                                      MvCamMove{}.drifts(mv_fr(-0.8), 0).zooms(mv_fr(0.5)),
                                      MvCamMove{}.settles(mv_fr(0.8), 300).drifts(0, mv_fr(-7)),
                                      MvCamMove{}.drifts(mv_fr(0.8), 0),
                                      MvCamMove{}.zooms(mv_fr(1.5)),
                                      MvCamMove{}.drifts(mv_fr(-5.0), 0).zooms(mv_fr(1.5))};
constexpr MvCamMove kSoftPreMv[] = {MvCamMove{}.cut_in(4, mv_fr(0.45), 0, 550),
                                    MvCamMove{}.on(MvBase::Tight).tilts(mv_fr(-6), 0, 150),
                                    MvCamMove{}.on(MvBase::Tight).tilts(0, mv_fr(14), 150),
                                    MvCamMove{}.on(MvBase::Tight).tilts(0, mv_fr(-12), 150),
                                    MvCamMove{}.on(MvBase::Tight).tilts(mv_fr(-4), 0, 150),
                                    {},
                                    MvCamMove{}.cut_in(4, mv_fr(0.39), 0, 530),
                                    MvCamMove{}.on(MvBase::Tight).tilts(mv_fr(-6), 0, 150),
                                    MvCamMove{}.on(MvBase::Tight).tilts(0, mv_fr(14), 150),
                                    MvCamMove{}.on(MvBase::Tight).tilts(0, mv_fr(-12), 150),
                                    MvCamMove{}.on(MvBase::Tight).tilts(mv_fr(-4), 0, 150),
                                    {}};
constexpr MvCamMove kSoftChorusMv[] = {MvCamMove{}.settles(mv_fr(1.57), 1700).leans(mv_fr(-8.3), 1500),
                                       MvCamMove{}.faces(),
                                       MvCamMove{}.settles(mv_fr(1.44), 2000),
                                       MvCamMove{}.faces(),
                                       MvCamMove{}.settles(mv_fr(1.5), 1400).leans(mv_fr(7.8), 1900),
                                       MvCamMove{}.faces(),
                                       MvCamMove{}.settles(mv_fr(1.34), 1200),
                                       MvCamMove{}.faces(),
                                       MvCamMove{}.settles(mv_fr(1.28), 800).leans(mv_fr(-5.5), 900),
                                       MvCamMove{}.on(MvBase::Tight).tilts(0, mv_fr(35), 1500),
                                       MvCamMove{}.settles(mv_fr(1.4), 1700),
                                       MvCamMove{}.on(MvBase::Tight).tilts(0, mv_fr(40), 1000)};
constexpr MvCamMove kSoftBridgeMv[] = {MvCamMove{}.tilts(0, mv_fr(12), 1500), MvCamMove{}.tilts(0, mv_fr(19), 2000),
                                       MvCamMove{}.tilts(0, mv_fr(21), 2500), MvCamMove{}.tilts(0, mv_fr(27), 1500)};
constexpr MvCamMove kSoftGapEndMv[] = {{}};
constexpr uint8_t kSoftVerseN[] = {3, 3}, kSoftPreN[] = {6, 6}, kSoftChorusN[] = {4, 4, 4}, kSoftBridgeN[] = {4},
                  kSoftOneN[] = {1};

constexpr MvCamRow kSoftCamRows[] = {
    mv_row(MvCut::Block, 0, 12400, 0, kSoftVerseMv, kSoftVerseN),
    mv_row(MvCut::Line, 400, 0, 0, kSoftPreMv, kSoftPreN),
    mv_row(MvCut::Block, 0, 7800, 0, kSoftChorusMv, kSoftChorusN),
    mv_row(MvCut::Block, 0, 8000, 0, kSoftBridgeMv, kSoftBridgeN),
    mv_row(MvCut::Line, 0, 0, 0, kSoftGapEndMv, kSoftOneN),
};

constexpr MvCam soft_cam()
{
    MvCam c;
    c.rows = kSoftCamRows;
    c.n_rows = (uint8_t)std::size(kSoftCamRows);
    for (MvRole r : {MvRole::Intro, MvRole::Verse, MvRole::Post, MvRole::LastVerse, MvRole::Outro})
        c.map[(int)r] = 0;
    for (MvRole r : {MvRole::Pre, MvRole::PreEnd})
        c.map[(int)r] = 1;
    for (MvRole r : {MvRole::Chorus, MvRole::Tail})
        c.map[(int)r] = 2;
    c.map[(int)MvRole::Bridge] = 3;
    c.map[(int)MvRole::GapEnd] = 4;
    return c;
}

constexpr MvCam kSoftCam = soft_cam();

constexpr MvLook soft_focus_look()
{
    MvLook k;
    k.style = MvStyle::SoftFocus;
    k.word = "softfocus";
    k.shown = "soft focus";
    k.layouts = kSoftLayouts.data();
    k.n_layouts = (uint8_t)kSoftLayouts.size();
    for (auto& r : k.role)
        r[0] = r[1] = kMvNone;
    auto both = [&k](MvRole r, uint8_t id) { k.role[(int)r][0] = k.role[(int)r][1] = id; };
    both(MvRole::Intro, kSoftSmall);
    both(MvRole::Verse, kSoftMag);
    both(MvRole::Pre, kSoftPre);
    both(MvRole::PreEnd, kSoftPre);
    both(MvRole::Chorus, kSoftBig);
    both(MvRole::Bridge, kSoftBridge);
    both(MvRole::GapEnd, kSoftSmall);
    both(MvRole::Outro, kSoftSmall);
    k.decks = kSoftDecks;
    k.n_decks = (uint8_t)std::size(kSoftDecks);
    k.events = kSoftEvents;
    k.n_events = (uint16_t)std::size(kSoftEvents);
    k.sprites = kSoftSprites;
    k.n_sprites = (uint8_t)std::size(kSoftSprites);
    k.hues = kSoftHues;
    k.n_hues = (uint8_t)std::size(kSoftHues);
    k.engine = true;
    k.cam = &kSoftCam;
    k.slots = 3;
    k.blur_levels = 2;
    k.blur[0] = mv_fr(0.0047);
    k.blur[1] = mv_fr(0.0093);
    k.pages = kSoftPages;
    k.n_pages = (uint8_t)std::size(kSoftPages);
    k.gap_ms = 12000;
    k.pre_span_ms = 7400;
    k.entry_at_marking = true;
    k.end_at_marking = true;
    k.join_sections = 2;
    k.last_span_chorus = true;
    k.gap_end = true;
    k.no_last_verse = true;
    return k;
}

}

constexpr MvLook kMvSoftFocus = soft_focus_look();
static_assert(mv_valid(kMvSoftFocus), "every id in the look is in range");

}
