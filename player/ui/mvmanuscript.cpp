#include "mvlook.h"

#include <array>
#include <initializer_list>
#include <iterator>

#include "../core/curves.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr uint32_t kManuInk = 0xdcdde6, kManuDeep = 0x0d4566, kManuGrid = 0xa8b2c8, kManuBar = 0x1f1e1c,
                   kManuStar = 0xf2f8ff, kManuGlow = 0xa8dcff, kManuLine = 0xe4f4ff, kManuTitle = 0xf0f5fc,
                   kManuCredit = 0xfffffb, kManuNight = 0x201f1b, kManuWhite = 0xfcfcfc, kManuAmber = 0xe4c69f,
                   kManuChain = 0xb3d3ec, kManuRim = 0x7aafcb, kManuCore = 0xfdfdff;
constexpr uint8_t kManuHead = 0, kManuRow = 1, kManuPair = 2, kManuCol = 3, kManuBig = 4, kManuMid = 5, kManuGiant = 6,
                  kManuSpaced = 7, kManuPreRow = 8, kManuPreCol = 9, kManuInRow = 10, kManuInCol = 11,
                  kManuBridge = 12, kManuEndRow = 13, kManuEndCol = 14, kManuCard = 15, kManuShut = 16,
                  kManuCredTitle = 17, kManuCred = 18;
constexpr uint8_t kManuCardPage = 0, kManuShutPage = 1, kManuCreditPage = 2;

constexpr fx kManuSwirlPath[][2] = {{mv_fr(-1.4), mv_fr(-0.6)}, {mv_fr(0.6), mv_fr(-1.3)}, {mv_fr(3.0), mv_fr(-1.5)},
                                    {mv_fr(5.6), mv_fr(-1.1)}, {mv_fr(7.2), mv_fr(0.0)}, {mv_fr(7.0), mv_fr(1.6)},
                                    {mv_fr(5.2), mv_fr(2.8)}, {mv_fr(2.6), mv_fr(3.1)}, {mv_fr(0.2), mv_fr(2.7)},
                                    {mv_fr(-1.6), mv_fr(1.6)}, {mv_fr(-1.8), mv_fr(0.2)}, {mv_fr(-0.6), mv_fr(-0.9)},
                                    {mv_fr(1.8), mv_fr(-2.0)}, {mv_fr(5.4), mv_fr(-2.4)}, {mv_fr(8.4), mv_fr(-1.0)},
                                    {mv_fr(9.0), mv_fr(2.2)}, {mv_fr(7.0), mv_fr(4.6)}, {mv_fr(3.6), mv_fr(5.4)}};
constexpr MvCurve kManuSwirl = {kManuSwirlPath, (uint8_t)std::size(kManuSwirlPath), mv_fr(0.035), mv_fr(60),
                                mv_fr(0.01), 250, 1400, kManuLine, true};
constexpr fx kManuArcPath[][2] = {{mv_fr(-1.0), mv_fr(3.0)}, {mv_fr(-0.8), mv_fr(1.4)}, {mv_fr(0.0), mv_fr(0.2)},
                                  {mv_fr(1.2), mv_fr(-0.5)}, {mv_fr(2.6), mv_fr(-0.6)}, {mv_fr(3.6), mv_fr(-0.2)},
                                  {mv_fr(4.2), mv_fr(0.6)}};
constexpr MvCurve kManuArc = {kManuArcPath, (uint8_t)std::size(kManuArcPath), mv_fr(0.012), mv_fr(60), mv_fr(0.01),
                              400, 1600, kManuLine, true};
constexpr MvKey kManuSettle[] = {{0, mv_fr(-0.7), mv_fr(0.6)},     {33, mv_fr(-0.35), mv_fr(0.3)},
                                 {100, mv_fr(-0.19), mv_fr(0.15)}, {233, mv_fr(-0.08), mv_fr(0.06)},
                                 {400, mv_fr(-0.03), mv_fr(0.02)}, {650, 0, 0}};

constexpr fx kManuSideRamp[][2] = {{mv_fr(0.02), mv_fr(0.25)}, {mv_fr(0.10), mv_fr(0.38)}, {mv_fr(0.15), mv_fr(0.45)},
                                   {mv_fr(0.25), kOne},        {mv_fr(0.76), kOne},        {mv_fr(0.84), mv_fr(0.6)},
                                   {mv_fr(0.94), mv_fr(0.45)}, {mv_fr(0.98), mv_fr(0.15)}};
constexpr fx kManuLowRamp[][2] = {{mv_fr(0.02), mv_fr(0.15)}, {mv_fr(0.05), mv_fr(0.25)}, {mv_fr(0.15), mv_fr(0.43)},
                                  {mv_fr(0.35), mv_fr(0.58)}, {mv_fr(0.45), kOne},        {mv_fr(0.58), mv_fr(0.95)},
                                  {mv_fr(0.65), mv_fr(0.62)}, {mv_fr(0.85), mv_fr(0.4)},  {mv_fr(0.95), mv_fr(0.2)},
                                  {mv_fr(0.98), mv_fr(0.1)}};
constexpr MvRamp kManuRamp = {kManuSideRamp, (uint8_t)std::size(kManuSideRamp), kManuLowRamp,
                              (uint8_t)std::size(kManuLowRamp)};

constexpr MvBox manu_grid(fx cell, fx band, fx lengthwise, fx crosswise)
{
    MvBox b;
    b.kind = MvBoxKind::Grid;
    b.rgb = kManuGrid;
    b.w = cell;
    b.min_w = band;
    b.lead = lengthwise;
    b.tail = crosswise;
    b.dash = mv_fr(0.18);
    b.gap = mv_fr(0.12);
    b.ring = mv_fr(0.5);
    return b;
}

constexpr MvLayout manu_glow(MvLayout k, fx em, uint16_t halo)
{
    k.glow = kManuGlow;
    k.glow_em = em;
    k.halo = halo;
    return k;
}

constexpr MvLayout manu_big(MvPart at, fx size, fx least, uint8_t lines)
{
    MvLayout k;
    k.form = MvForm::BigRow;
    k.part[0] = at;
    k.size = size;
    k.min_size = least;
    k.lines = lines;
    k.rgb = kManuStar;
    k.rgb_light = kManuStar;
    return k;
}

constexpr MvLayout manu_card(fx at, fx size, uint32_t ink, fx wait)
{
    MvLayout k;
    k.form = MvForm::Row;
    k.part[0] = {MvPlace::Home, kHalf, at, mv_anchor(kMvMid, kMvMid)};
    k.size = size;
    k.min_size = tok::mvSub;
    k.rgb = ink;
    k.rgb_light = ink;
    k.halo = 0;
    k.at_ms = wait;
    return k;
}

constexpr std::array<MvLayout, 19> manu_layouts()
{
    std::array<MvLayout, 19> a{};
    MvLayout& head = a[kManuHead];
    head.form = MvForm::Row;
    head.part[0] = {MvPlace::Home, kHalf, mv_fr(0.0375), mv_anchor(kMvMid, kMvMid)};
    head.size = tok::mvSub;
    head.latin_track = mv_fr(0.04);
    head.rgb = 0xe9ecff;
    head.rgb_light = 0xe9ecff;
    head.halo = 0;
    head.box = {MvBoxKind::Rules, 0x7c88aa, 0, mv_fr(0.38), mv_fr(0.02), mv_fr(0.24), mv_fr(0.982)};
    head.box.ramp = &kManuRamp;
    MvLayout& row = a[kManuRow];
    row.form = MvForm::Row;
    row.part[0] = {MvPlace::Home, kHalf, mv_fr(0.495), mv_anchor(kMvMid, kMvMid)};
    row.size = tok::mvSub;
    row.pitch = mv_fr(1.18);
    row.line_pitch = mv_fr(2.12);
    row.offset_em = mv_fr(1.3);
    row.sides = 4;
    row.reveal = 1;
    row.stagger_ms = fx_int(42);
    row.in_ms = fx_int(42);
    row.move_ms = fx_int(83);
    row.out_ms = fx_int(667);
    row.leave_em = mv_fr(1.3);
    row.leave_ms = fx_int(125);
    row.rgb = kManuDeep;
    row.rgb_light = kManuInk;
    row.halo = 0;
    row.box = manu_grid(mv_fr(1.47), mv_fr(0.65), mv_fr(1.5), mv_fr(4.6));
    MvLayout& pair = a[kManuPair] = row;
    pair.part[0].ay = mv_fr(0.45);
    pair.step_y = mv_fr(2.12);
    pair.lines = 2;
    MvLayout& col = a[kManuCol] = manu_glow({}, mv_fr(0.12), 110);
    col.form = MvForm::Column;
    col.part[0] = {MvPlace::Home, mv_fr(0.85), mv_fr(0.21), mv_anchor(kMvMid, kMvTop)};
    col.mirror = {MvPlace::Home, mv_fr(0.27), mv_fr(0.21), mv_anchor(kMvMid, kMvTop)};
    col.size = tok::mvSub;
    col.pitch = mv_fr(1.5);
    col.line_pitch = mv_fr(2.12);
    col.step_x = mv_fr(-2.12);
    col.part_dy = mv_fr(3.0);
    col.lines = 2;
    col.offset_em = mv_fr(0.9);
    col.pop = mv_fr(2.4);
    col.in_ms = fx_int(42);
    col.move_ms = fx_int(83);
    col.out_ms = fx_int(125);
    col.rgb = kManuDeep;
    col.rgb_light = kManuInk;
    col.glow = 0xbcd6f4;
    col.box = manu_grid(mv_fr(1.5), mv_fr(0.62), mv_fr(3.0), mv_fr(5.5));
    col.flat = kManuPair;
    MvLayout& big = a[kManuBig] = manu_glow(
        manu_big({MvPlace::Edge, mv_fr(0.08), kHalf, mv_anchor(kMvLeft, kMvMid)}, tok::mvBigMax, fx_int(40), 3),
        mv_fr(0.07), 200);
    big.latin_min = fx_int(30);
    big.kana = mv_fr(0.56);
    big.line_pitch = mv_fr(1.05);
    big.wrap = mv_fr(1.8);
    big.keys = kManuSettle;
    big.n_keys = (uint8_t)std::size(kManuSettle);
    big.key_up = 1;
    big.pop = mv_fr(1.25);
    big.in_ms = 0;
    big.move_ms = fx_int(650);
    big.apart = true;
    big.out_ms = fx_int(42);
    big.curve = &kManuArc;
    MvLayout& mid = a[kManuMid] =
        manu_glow(manu_big({MvPlace::Home, kHalf, mv_fr(0.47), mv_anchor(kMvMid, kMvMid)}, fx_int(30), fx_int(22), 2),
                  mv_fr(0.08), 200);
    mid.kana = mv_fr(0.62);
    mid.line_pitch = mv_fr(1.15);
    mid.offset_em = mv_fr(2.4);
    mid.in_ms = fx_int(167);
    mid.move_ms = fx_int(583);
    mid.out_ms = fx_int(42);
    mid.curve = &kManuSwirl;
    a[kManuBridge] = mid;
    mid.win_dy = mv_fr(-0.095);
    MvLayout& giant = a[kManuGiant] =
        manu_glow(manu_big({MvPlace::Home, mv_fr(0.06), kHalf, mv_anchor(kMvLeft, kMvMid)}, fx_int(96), fx_int(60), 3),
                  mv_fr(0.06), 220);
    giant.latin_min = fx_int(40);
    giant.kana = mv_fr(0.56);
    giant.line_pitch = mv_fr(0.98);
    giant.offset_em = mv_fr(0.3);
    giant.in_ms = fx_int(83);
    giant.move_ms = fx_int(250);
    giant.out_ms = fx_int(42);
    MvLayout& spaced = a[kManuSpaced] =
        manu_glow(manu_big({MvPlace::Home, kHalf, mv_fr(0.52), mv_anchor(kMvMid, kMvMid)}, tok::mvSub, tok::mvSub, 2),
                  mv_fr(0.18), 190);
    spaced.glow = 0xbfe2ff;
    spaced.pitch = mv_fr(1.9);
    spaced.latin_track = mv_fr(0.3);
    spaced.line_pitch = mv_fr(2.4);
    spaced.reveal = 1;
    spaced.stagger_ms = fx_int(1);
    spaced.in_ms = fx_int(833);
    spaced.move_ms = fx_int(833);
    spaced.out_ms = fx_int(167);
    spaced.leave_em = mv_fr(0.9);
    spaced.leave_ms = fx_int(125);
    spaced.rgb = kManuDeep;
    spaced.rgb_light = 0xdff1fe;
    MvLayout& pre_row = a[kManuPreRow];
    pre_row.form = MvForm::Row;
    pre_row.part[0] = {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)};
    pre_row.size = tok::mvSub;
    pre_row.pitch = mv_fr(1.25);
    pre_row.in_ms = fx_int(250);
    pre_row.move_ms = fx_int(250);
    pre_row.out_ms = fx_int(125);
    pre_row.rgb = kManuDeep;
    pre_row.rgb_light = kManuInk;
    pre_row.halo = 0;
    MvLayout& pre_col = a[kManuPreCol];
    pre_col.form = MvForm::Column;
    pre_col.part[0] = {MvPlace::Home, kHalf, mv_fr(0.40), mv_anchor(kMvMid, kMvTop)};
    pre_col.size = tok::mvSub;
    pre_col.pitch = mv_fr(1.15);
    pre_col.line_pitch = mv_fr(1.6);
    pre_col.in_ms = fx_int(125);
    pre_col.move_ms = fx_int(250);
    pre_col.out_ms = fx_int(125);
    pre_col.rgb = kManuDeep;
    pre_col.rgb_light = kManuInk;
    pre_col.halo = 0;
    pre_col.flat = kManuPreRow;
    a[kManuInRow] = a[kManuEndRow] = pre_row;
    a[kManuInRow].own_y = a[kManuEndRow].own_y = true;
    a[kManuInCol] = a[kManuEndCol] = pre_col;
    a[kManuInCol].flat = kManuInRow;
    a[kManuEndCol].flat = kManuEndRow;
    MvLayout& shut = a[kManuShut] = manu_card(mv_fr(0.525), fx_int(23), kManuTitle, fx_int(200));
    shut.min_size = shut.size;
    shut.lines = 2;
    shut.line_pitch = mv_fr(1.2);
    MvLayout& card = a[kManuCard] = shut;
    card.at_ms = fx_int(1100);
    card.reveal = 1;
    card.sweep = true;
    card.in_ms = fx_int(275);
    card.move_ms = fx_int(275);
    MvLayout& cred = a[kManuCred] = manu_card(kHalf, tok::mvSub, kManuCredit, fx_int(1900));
    cred.fade = true;
    cred.in_ms = fx_int(200);
    cred.move_ms = fx_int(200);
    cred.line_pitch = mv_fr(1.9);
    MvLayout& credit = a[kManuCredTitle] = cred;
    credit.part[0].ay = mv_fr(0.238);
    credit.size = credit.min_size = fx_int(18);
    credit.lines = 2;
    credit.line_pitch = mv_fr(1.2);
    return a;
}

constexpr std::array<MvLayout, 19> kManuLayouts = manu_layouts();

constexpr uint8_t kManuOpenFlat[] = {kManuRow, kManuRow, kManuRow, kManuRow,
                                     kManuPair, kManuPair, kManuPair, kManuPair},
                  kManuOpenKana[] = {kManuRow, kManuRow, kManuRow, kManuRow, kManuCol, kManuCol, kManuCol, kManuCol},
                  kManuOpenLines[] = {1, 1, 1, 1, 2, 2, 2, 2}, kManuVerseFlat[] = {kManuPair},
                  kManuVerseKana[] = {kManuCol}, kManuTwo[] = {2},
                  kManuRun[] = {kManuBig, kManuBig, kManuMid, kManuBig}, kManuPreFlat[] = {kManuInRow, kManuPreRow},
                  kManuPreKana[] = {kManuInCol, kManuPreCol};

constexpr MvDeckSet kManuDecks[] = {
    {MvRole::Verse, {kManuOpenFlat, kManuOpenKana}, kManuOpenLines, 8, MvStep::Block, 0, kMvAny, false, true, 0},
    {MvRole::Verse, {kManuVerseFlat, kManuVerseKana}, kManuTwo, 1, MvStep::Block, kMvAny, kMvAny, false, true, 0},
    {MvRole::Chorus, {kManuRun, kManuRun}, nullptr, 4, MvStep::Line, kMvAny, kMvAny, false, true, 0},
    {MvRole::Pre, {kManuPreFlat, kManuPreKana}, nullptr, 2, MvStep::Line, kMvAny, kMvAny, false, false, 0},
};

constexpr MvEvent manu_dots(uint8_t sprite)
{
    MvEvent e{MvEvKind::Sprite, MvEvGroup::Under, MvMark::LineStart};
    e.dur_ms = -1;
    e.sprite = sprite;
    return e;
}

constexpr MvEvent manu_bars(uint8_t layout, fx top, fx bottom, fx side)
{
    MvEvent e{MvEvKind::Bars, MvEvGroup::Under, MvMark::LineStart};
    e.dur_ms = -1;
    e.rgb = kManuBar;
    e.layout = layout;
    e.top = top;
    e.bottom = bottom;
    e.side = side;
    e.each = true;
    e.shown = true;
    return e;
}

constexpr MvEvent manu_flash(MvMark at, int32_t dur_ms, uint32_t rgb, MvRole role, uint8_t layout)
{
    MvEvent e{MvEvKind::Fill, MvEvGroup::Over, at};
    e.dur_ms = dur_ms;
    e.curve = (uint8_t)Curve::EaseIn;
    e.a = kOne;
    e.rgb = rgb;
    e.role = role;
    e.layout = layout;
    e.still = at == MvMark::Entry;
    return e;
}

constexpr MvEvent manu_page(MvEvGroup group, uint8_t layout, int32_t offset_ms, int32_t dur_ms, Curve c, fx a,
                            uint32_t rgb)
{
    MvEvent e{MvEvKind::Fill, group, MvMark::Page};
    e.offset_ms = offset_ms;
    e.dur_ms = dur_ms;
    e.curve = (uint8_t)c;
    e.a = a;
    e.b = kOne;
    e.rgb = rgb;
    e.layout = layout;
    return e;
}

constexpr MvEvent manu_pin(uint8_t sprite, fx chain)
{
    MvEvent e{MvEvKind::Sprite, MvEvGroup::Over, MvMark::Page};
    e.offset_ms = 1100;
    e.dur_ms = -1;
    e.sprite = sprite;
    e.layout = kManuShut;
    e.side = kHalf;
    e.top = mv_fr(0.73);
    e.line = chain;
    e.rgb = kManuChain;
    e.cut = true;
    return e;
}

constexpr MvEvent manu_end()
{
    MvEvent e{MvEvKind::Fill, MvEvGroup::Over, MvMark::TrackEnd, 0, -500, 500, 0, 0, kOne, 0x000000};
    e.hides = 1 << kManuCreditPage;
    return e;
}

constexpr MvEvent manu_pull()
{
    MvEvent e{MvEvKind::Blur, MvEvGroup::Ground, MvMark::LineStart};
    e.dur_ms = 750;
    e.role = MvRole::Chorus;
    e.layout = kManuBig;
    e.sharp = true;
    return e;
}

constexpr MvEvent kManuEvents[] = {
    manu_dots(0),
    manu_dots(1),
    manu_dots(2),
    manu_bars(kManuInRow, mv_fr(0.149), mv_fr(0.108), mv_fr(0.072)),
    manu_bars(kManuInCol, mv_fr(0.149), mv_fr(0.108), mv_fr(0.072)),
    manu_bars(kManuEndRow, mv_fr(0.149), mv_fr(0.108), mv_fr(0.072)),
    manu_bars(kManuEndCol, mv_fr(0.149), mv_fr(0.108), mv_fr(0.072)),
    manu_bars(kManuMid, mv_fr(0.13), mv_fr(0.14), 0),
    manu_pull(),
    {MvEvKind::Card, MvEvGroup::Over, MvMark::TrackStart},
    manu_flash(MvMark::Entry, 750, 0xffffff, MvRole::Count, kMvNone),
    manu_flash(MvMark::LineStart, 600, 0xffffff, MvRole::Count, kManuGiant),
    manu_flash(MvMark::Change, 700, 0xfdeee2, MvRole::Chorus, kMvNone),
    manu_flash(MvMark::TrackStart, 2500, 0x000000, MvRole::Count, kMvNone),
    manu_end(),
    manu_page(MvEvGroup::Under, kManuShut, 0, 200, Curve::Linear, kOne, kManuWhite),
    manu_page(MvEvGroup::Under, kManuShut, 200, 100, Curve::Linear, kOne, kManuAmber),
    manu_page(MvEvGroup::Under, kManuShut, 300, -1, Curve::Linear, kOne, kManuNight),
    manu_pin(3, mv_fr(1.5)),
    manu_pin(4, 0),
    manu_page(MvEvGroup::Under, kManuCredTitle, 0, 1600, Curve::EaseOut, 0, kManuNight),
    manu_page(MvEvGroup::Under, kManuCredTitle, 1600, -1, Curve::Linear, kOne, kManuNight),
};

constexpr MvTitleRow manu_row(MvField field, const char* label, uint8_t layout)
{
    MvTitleRow r;
    r.field = field;
    r.label = label;
    r.joiner = label ? "：" : nullptr;
    r.track = label ? mv_fr(0.05) : 0;
    r.label_align = kMvMid;
    r.name_align = kMvMid;
    r.face = label ? MvFace::Serif : MvFace::Sans;
    r.weight = label ? Weight::Regular : Weight::Light;
    r.layout = layout;
    return r;
}

constexpr MvTitleRow kManuCardRows[] = {manu_row(MvField::Title, nullptr, kManuCard)},
                     kManuShutRows[] = {manu_row(MvField::Title, nullptr, kManuShut)},
                     kManuCreditRows[] = {manu_row(MvField::Title, nullptr, kManuCredTitle),
                                          manu_row(MvField::Artist, "Artist", kManuCred),
                                          manu_row(MvField::Album, "Album", kManuCred)};

constexpr MvPage manu_card_page(const MvTitleRow* rows, MvPageLen len, MvPageLen least, uint8_t drop)
{
    MvPage g;
    g.rows = rows;
    g.n_rows = 1;
    g.len = len;
    g.min = least;
    g.drop = drop;
    g.lead_ms = 300;
    return g;
}

constexpr MvPage manu_credits()
{
    MvPage g;
    g.span = MvPageSpan::Outro;
    g.rows = kManuCreditRows;
    g.n_rows = (uint8_t)std::size(kManuCreditRows);
    g.len = {3400, 0, 9800};
    g.min = {3400, 0, 500};
    g.rest = true;
    g.keep = true;
    g.out = MvPass::Fade;
    g.out_ms = 1300;
    return g;
}

constexpr std::array<MvPage, 3> manu_pages()
{
    std::array<MvPage, 3> g{};
    g[kManuCardPage] = manu_card_page(kManuCardRows, {1100, 275, 7800}, {300, 120, 700}, 1);
    g[kManuShutPage] = manu_card_page(kManuShutRows, {2200, 0, 0}, {2200, 0, 0}, 0);
    g[kManuShutPage].out_ms = 700;
    g[kManuShutPage].slide = mv_fr(0.46);
    g[kManuShutPage].slide_curve = (uint8_t)Curve::ExpIn6;
    g[kManuCreditPage] = manu_credits();
    return g;
}

constexpr std::array<MvPage, 3> kManuPages = manu_pages();

constexpr MvSprite kManuSprites[] = {
    {MvShape::Dot, 3, 1, mv_fr(10), mv_fr(5), mv_fr(-3), 0, 0x3f90cf, 200},
    {MvShape::Dot, 5, 1, mv_fr(7), mv_fr(7), mv_fr(-4), 0, 0x47b8e2, 220},
    {MvShape::Dot, 6, 1, mv_fr(4), mv_fr(9), mv_fr(-5), 0, 0x4c78c0, 200},
    {MvShape::Star, 0, 1, fx_int(72), 0, 0, 0, kManuRim, 256},
    {MvShape::Star, 0, 1, fx_int(58), 0, 0, 0, kManuCore, 256},
};

constexpr MvCamMove kManuIntroMv[] = {{}};
constexpr MvCamMove kManuVerseMv[] = {MvCamMove{}.on(MvBase::Tight).zooms(mv_fr(-1.5)),
                                      MvCamMove{}.on(MvBase::Tight).drifts(0, mv_fr(-1.6))};
constexpr MvCamMove kManuPreMv[] = {MvCamMove{}.zooms(mv_fr(0.8)), MvCamMove{}.drifts(0, mv_fr(1.8)),
                                    MvCamMove{}.settles(mv_fr(1.25), 300), MvCamMove{}.settles(mv_fr(1.12), 700),
                                    MvCamMove{}.zooms(mv_fr(2.5))};
constexpr MvCamMove kManuChorusMv[] = {MvCamMove{}.zooms(mv_fr(-1.2)).rolls(mv_fr(-6)),
                                       MvCamMove{}.zooms(mv_fr(-1.7)),
                                       MvCamMove{}.drifts(0, mv_fr(2.3)).zooms(mv_fr(1.5)),
                                       MvCamMove{}.settles(mv_fr(1.08), 450).rolls(mv_fr(-6)),
                                       {},
                                       MvCamMove{}.zooms(mv_fr(-0.4)),
                                       MvCamMove{}.settles(mv_fr(1.07), 400).zooms(mv_fr(-1.4)).rolls(mv_fr(-6)),
                                       MvCamMove{}.zooms(mv_fr(-2.0)),
                                       MvCamMove{}.drifts(0, mv_fr(2.2)),
                                       MvCamMove{}.settles(mv_fr(1.12), 500).rolls(mv_fr(-6)),
                                       MvCamMove{}.settles(mv_fr(1.07), 400).zooms(mv_fr(-1.4)).rolls(mv_fr(-6)),
                                       MvCamMove{}.zooms(mv_fr(-1.7)),
                                       MvCamMove{}.drifts(0, mv_fr(2.2)).zooms(mv_fr(1.5)),
                                       MvCamMove{}.settles(mv_fr(1.08), 400).rolls(mv_fr(-6)),
                                       {},
                                       MvCamMove{}.zooms(mv_fr(-0.3))};
constexpr MvCamMove kManuBridgeMv[] = {MvCamMove{}.zooms(mv_fr(-1.5)), MvCamMove{}.on(MvBase::Tight).zooms(mv_fr(-1.5)),
                                       MvCamMove{}.on(MvBase::Tight).drifts(0, mv_fr(-1.6)),
                                       MvCamMove{}.zooms(mv_fr(-1.5))};
constexpr MvCamMove kManuLastMv[] = {MvCamMove{}.zooms(mv_fr(-1.7))};
constexpr uint8_t kManuOneN[] = {1}, kManuVerseN[] = {2}, kManuPreN[] = {5}, kManuChorusN[] = {6, 4, 6},
                  kManuBridgeN[] = {4};

constexpr MvCamRow kManuCamRows[] = {
    mv_row(MvCut::Span, 0, 23300, 0, kManuIntroMv, kManuOneN),
    mv_row(MvCut::Block, 0, 10300, 0, kManuVerseMv, kManuVerseN),
    mv_row(MvCut::Line, 0, 8200, 0, kManuPreMv, kManuPreN),
    mv_row(MvCut::Line, 0, 5600, 0, kManuChorusMv, kManuChorusN),
    mv_row(MvCut::Line, 0, 10300, 0, kManuBridgeMv, kManuBridgeN),
    mv_row(MvCut::Span, 0, 17000, 0, kManuLastMv, kManuOneN),
};

constexpr MvCam manu_cam()
{
    MvCam c;
    c.rows = kManuCamRows;
    c.n_rows = (uint8_t)std::size(kManuCamRows);
    c.map[(int)MvRole::Intro] = 0;
    for (MvRole r : {MvRole::Verse, MvRole::Post, MvRole::GapEnd, MvRole::Outro})
        c.map[(int)r] = 1;
    for (MvRole r : {MvRole::Pre, MvRole::PreEnd})
        c.map[(int)r] = 2;
    for (MvRole r : {MvRole::Chorus, MvRole::Tail})
        c.map[(int)r] = 3;
    c.map[(int)MvRole::Bridge] = 4;
    c.map[(int)MvRole::LastVerse] = 5;
    return c;
}

constexpr MvCam kManuCam = manu_cam();

constexpr MvLook manuscript_look()
{
    MvLook k;
    k.style = MvStyle::Manuscript;
    k.word = "manuscript";
    k.shown = "manuscript";
    k.layouts = kManuLayouts.data();
    k.n_layouts = (uint8_t)kManuLayouts.size();
    for (auto& r : k.role)
        r[0] = r[1] = kMvNone;
    auto set = [&k](MvRole r, uint8_t flat, uint8_t kana) {
        k.role[(int)r][0] = flat;
        k.role[(int)r][1] = kana;
    };
    set(MvRole::Intro, kManuRow, kManuRow);
    set(MvRole::Verse, kManuRow, kManuCol);
    set(MvRole::Pre, kManuPreRow, kManuPreCol);
    set(MvRole::PreEnd, kManuEndRow, kManuEndCol);
    set(MvRole::Post, kManuRow, kManuRow);
    set(MvRole::Chorus, kManuBig, kManuBig);
    set(MvRole::Tail, kManuGiant, kManuGiant);
    set(MvRole::Bridge, kManuBridge, kManuBridge);
    set(MvRole::LastVerse, kManuSpaced, kManuSpaced);
    set(MvRole::GapEnd, kManuRow, kManuRow);
    set(MvRole::Outro, kManuSpaced, kManuSpaced);
    k.decks = kManuDecks;
    k.n_decks = (uint8_t)std::size(kManuDecks);
    k.events = kManuEvents;
    k.n_events = (uint16_t)std::size(kManuEvents);
    k.sprites = kManuSprites;
    k.n_sprites = (uint8_t)std::size(kManuSprites);
    k.engine = true;
    k.cam = &kManuCam;
    k.badge = true;
    k.header = kManuHead;
    k.frame_off = true;
    k.pages = kManuPages.data();
    k.n_pages = (uint8_t)kManuPages.size();
    k.slots = 4;
    k.blur_levels = 2;
    k.blur[0] = mv_fr(0.015);
    k.blur[1] = mv_fr(0.045);
    k.entry_at_marking = true;
    k.end_at_marking = true;
    k.join_sections = 2;
    k.pre_end = true;
    k.pre_span_ms = 12000;
    k.tail = true;
    k.tail_glyphs = 6;
    return k;
}

}

constexpr MvLook kMvManuscript = manuscript_look();
static_assert(mv_valid(kMvManuscript), "every id in the look is in range");

}
