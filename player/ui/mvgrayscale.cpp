#include "mvlook.h"

#include <array>
#include <iterator>

#include "../core/curves.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr uint32_t kGrayInk = 0xffffff, kGrayBar = 0x000000, kGrayGlow = 0xf2f7ff;
constexpr uint8_t kGraySub = 0, kGrayRight = 1, kGrayLeft = 2, kGrayRow = 3;

constexpr MvLayout gray_column(MvPart at)
{
    MvLayout k;
    k.form = MvForm::Column;
    k.part[0] = at;
    k.size = fx_int(53);
    k.min_size = fx_int(36);
    k.single = true;
    k.line_pitch = mv_fr(1.37);
    k.fallback = kGrayRow;
    k.move_ms = fx_int(167);
    k.out_ms = fx_int(250);
    k.rgb = kGrayInk;
    k.rgb_light = kGrayInk;
    k.halo = 150;
    k.glow = kGrayGlow;
    k.glow_em = mv_fr(0.12);
    return k;
}

constexpr std::array<MvLayout, 4> gray_layouts()
{
    std::array<MvLayout, 4> a{};
    MvLayout& sub = a[kGraySub];
    sub.form = MvForm::Row;
    sub.part[0] = {MvPlace::Home, kHalf, mv_fr(0.943), mv_anchor(kMvMid, kMvMid)};
    sub.size = tok::mvSub;
    sub.in_ms = fx_int(167);
    sub.move_ms = fx_int(167);
    sub.out_ms = fx_int(167);
    sub.clear_ms = fx_int(167);
    sub.margin = fx_int(4);
    sub.rgb = kGrayInk;
    sub.rgb_light = kGrayInk;
    sub.halo = 0;
    a[kGrayRight] = gray_column({MvPlace::Home, mv_fr(0.92), mv_fr(0.12), mv_anchor(kMvRight, kMvTop)});
    a[kGrayLeft] = gray_column({MvPlace::Home, mv_fr(0.08), mv_fr(0.12), mv_anchor(kMvLeft, kMvTop)});
    MvLayout& row = a[kGrayRow];
    row.form = MvForm::BigRow;
    row.part[0] = {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)};
    row.size = fx_int(38);
    row.min_size = fx_int(16);
    row.lines = 1;
    row.kana = mv_fr(0.8);
    row.pitch = mv_fr(1.2);
    row.offset_em = mv_fr(0.35);
    row.sides = 12;
    row.in_ms = fx_int(167);
    row.move_ms = fx_int(500);
    row.out_ms = fx_int(250);
    row.rgb = kGrayInk;
    row.rgb_light = kGrayInk;
    row.halo = 150;
    row.glow = kGrayGlow;
    row.glow_em = mv_fr(0.12);
    return a;
}

constexpr std::array<MvLayout, 4> kGrayLayouts = gray_layouts();

constexpr uint8_t kGrayLastFlat[] = {kGrayRow, kGrayRow, kGrayRow, kGrayRow},
                  kGrayLastKana[] = {kGrayRight, kGrayRow, kGrayRight, kGrayLeft};

constexpr MvDeckSet kGrayDecks[] = {
    {MvRole::Chorus, {kGrayLastFlat, kGrayLastKana}, nullptr, 4, MvStep::Line, kMvAny, kMvAny, true, true, 0},
};

constexpr MvEvent gray_span(MvEvKind kind, MvEvGroup group, MvMark at, MvRole role, int32_t offset_ms,
                              int32_t tail_ms)
{
    MvEvent e{kind, group, at};
    e.offset_ms = offset_ms;
    e.dur_ms = -1;
    e.a = kOne;
    e.rgb = kGrayBar;
    e.role = role;
    e.top = mv_fr(0.114);
    e.bottom = mv_fr(0.114);
    e.tail_ms = tail_ms;
    return e;
}

constexpr MvEvent gray_dip(MvMark at, MvRole role, int32_t offset_ms, int32_t dur_ms, fx a, fx b, Curve c)
{
    MvEvent e{MvEvKind::Fill, MvEvGroup::Under, at};
    e.offset_ms = offset_ms;
    e.dur_ms = dur_ms;
    e.curve = (uint8_t)c;
    e.a = a;
    e.b = b;
    e.rgb = kGrayBar;
    e.role = role;
    return e;
}

constexpr MvEvent gray_pull()
{
    MvEvent e{MvEvKind::Blur, MvEvGroup::Ground, MvMark::Entry};
    e.offset_ms = 750;
    e.dur_ms = 350;
    e.sharp = true;
    return e;
}

constexpr MvEvent kGrayEvents[] = {
    gray_span(MvEvKind::Mono, MvEvGroup::Ground, MvMark::TrackStart, MvRole::Count, 0, 700),
    gray_span(MvEvKind::Mono, MvEvGroup::Ground, MvMark::LineStart, MvRole::Verse, -600, 700),
    gray_span(MvEvKind::Wash, MvEvGroup::Under, MvMark::TrackStart, MvRole::Count, 0, 0),
    gray_span(MvEvKind::Wash, MvEvGroup::Under, MvMark::LineStart, MvRole::Verse, -250, 700),
    gray_span(MvEvKind::Bars, MvEvGroup::Under, MvMark::TrackStart, MvRole::Count, 0, 700),
    gray_span(MvEvKind::Bars, MvEvGroup::Under, MvMark::LineStart, MvRole::Verse, -600, 700),
    gray_dip(MvMark::Entry, MvRole::Count, 150, 200, 0, kOne, Curve::EaseIn),
    gray_dip(MvMark::Entry, MvRole::Count, 350, 400, kOne, kOne, Curve::Linear),
    gray_dip(MvMark::Entry, MvRole::Count, 750, 100, kOne, 0, Curve::Linear),
    gray_dip(MvMark::Change, MvRole::Chorus, -1180, 600, 0, kOne, Curve::EaseIn),
    gray_dip(MvMark::Change, MvRole::Chorus, -580, 240, kOne, kOne, Curve::Linear),
    gray_dip(MvMark::Change, MvRole::Chorus, -340, 67, kOne, 0, Curve::Linear),
    gray_pull(),
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::TrackEnd, 0, -1000, 1000, 0, 0, kOne, kGrayBar},
};

constexpr MvLook grayscale_look()
{
    MvLook k;
    k.style = MvStyle::Grayscale;
    k.word = "grayscale";
    k.shown = "grayscale";
    k.layouts = kGrayLayouts.data();
    k.n_layouts = (uint8_t)kGrayLayouts.size();
    for (auto& r : k.role)
        r[0] = r[1] = kMvNone;
    k.role[(int)MvRole::Verse][0] = k.role[(int)MvRole::Verse][1] = kGraySub;
    k.decks = kGrayDecks;
    k.n_decks = (uint8_t)std::size(kGrayDecks);
    k.events = kGrayEvents;
    k.n_events = (uint16_t)std::size(kGrayEvents);
    k.engine = true;
    k.slots = 3;
    k.blur_levels = 2;
    k.blur[0] = mv_fr(0.012);
    k.blur[1] = mv_fr(0.03);
    k.join_sections = 2;
    k.split_lines = 3;
    k.entry_at_marking = true;
    k.end_at_marking = true;
    k.no_last_verse = true;
    return k;
}

}

constexpr MvLook kMvGrayscale = grayscale_look();
static_assert(mv_valid(kMvGrayscale), "every id in the look is in range and no keep page has a lead_ms");

}
