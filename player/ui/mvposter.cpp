#include "mvlook.h"

#include <array>
#include <iterator>

#include "tokens.h"

namespace fd {

namespace {

constexpr uint32_t kPosterField = 0xe92996, kPosterWhite = 0xffffff;
constexpr uint8_t kPosterCol = 0, kPosterRows = 1, kPosterBig = 2, kPosterCall = 3, kPosterSmall = 4, kPosterOpen = 5,
                  kPosterOpenRows = 6, kPosterCredits = 7;

constexpr MvLayout poster_cut(MvForm f, MvPart at, fx size)
{
    MvLayout k;
    k.form = f;
    k.part[0] = at;
    k.size = size;
    k.halo = 0;
    return k;
}

constexpr MvEvent poster_fill(MvMark at, MvRole role, int32_t offset_ms, int32_t dur_ms, MvEvGroup group, bool rim)
{
    MvEvent e{MvEvKind::Fill, group, at};
    e.offset_ms = offset_ms;
    e.dur_ms = dur_ms;
    e.a = e.b = kOne;
    e.role = role;
    e.rim = rim;
    e.sung = true;
    return e;
}

constexpr MvLayout poster_typed(MvLayout k)
{
    k.reveal = 1;
    k.stagger_ms = fx_int(40);
    k.in_ms = fx_int(125);
    k.move_ms = fx_int(125);
    k.fade = true;
    return k;
}

constexpr std::array<MvLayout, 8> poster_layouts()
{
    std::array<MvLayout, 8> a{};
    MvLayout& col = a[kPosterCol] =
        poster_cut(MvForm::Column, {MvPlace::Home, mv_fr(0.9), mv_fr(0.08), mv_anchor(kMvRight, kMvTop)}, tok::mvSub);
    col.pitch = mv_fr(1.1);
    col.line_pitch = mv_fr(1.2);
    col.step_x = mv_fr(-2.45);
    col.flow = true;
    col.fill = 44;
    col.reveal = 1;
    col.fallback = kPosterRows;
    MvLayout& rows = a[kPosterRows] =
        poster_cut(MvForm::Row, {MvPlace::Home, mv_fr(0.9), mv_fr(0.08), mv_anchor(kMvRight, kMvTop)}, tok::mvSub);
    rows.line_pitch = mv_fr(1.2);
    rows.step_y = mv_fr(2.65);
    rows.flow = true;
    rows.fill = 120;
    MvLayout& big =
        a[kPosterBig] = poster_cut(MvForm::BigRow, {MvPlace::Edge, 0, kHalf, mv_anchor(kMvLeft, kMvMid)}, fx_int(90));
    big.min_size = fx_int(36);
    big.lines = 3;
    big.kana = mv_fr(0.62);
    big.kana_low = mv_fr(0.36);
    big.line_pitch = mv_fr(0.95);
    big.fill = 26;
    big.ahead = true;
    big.share = true;
    big.reveal = 1;
    MvLayout& call = a[kPosterCall] =
        poster_cut(MvForm::Row, {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)}, fx_int(20));
    call.rim = true;
    MvLayout& small = a[kPosterSmall] =
        poster_cut(MvForm::Row, {MvPlace::Home, kHalf, kHalf, mv_anchor(kMvMid, kMvMid)}, tok::mvSub);
    small.pitch = mv_fr(1.17);
    small.latin_track = mv_fr(0.17);
    small.rim = true;
    MvLayout& open = a[kPosterOpen] = col;
    open.fallback = kPosterOpenRows;
    open.rim = true;
    MvLayout& open_rows = a[kPosterOpenRows] = rows;
    open_rows.rim = true;
    col = poster_typed(col);
    rows = poster_typed(rows);
    big = poster_typed(big);
    MvLayout& credits = a[kPosterCredits] =
        poster_cut(MvForm::Block, {MvPlace::Home, mv_fr(0.72), mv_fr(0.3), mv_anchor(kMvMid, kMvMid)}, tok::mvSub);
    credits.line_pitch = mv_fr(2.4);
    credits.rgb = kPosterField;
    credits.rgb_light = kPosterWhite;
    for (MvLayout& x : a)
        x.apart = true;
    return a;
}

constexpr std::array<MvLayout, 8> kPosterLayouts = poster_layouts();

constexpr MvEvent kPosterEvents[] = {
    poster_fill(MvMark::LineStart, MvRole::Intro, -1000, -1, MvEvGroup::Under, true),
    poster_fill(MvMark::LineStart, MvRole::PreEnd, 0, -1, MvEvGroup::Under, true),
    poster_fill(MvMark::GapStart, MvRole::Chorus, 0, 700, MvEvGroup::Under, true),
    poster_fill(MvMark::GapEnd, MvRole::Chorus, -400, 400, MvEvGroup::Under, true),
    poster_fill(MvMark::LineStart, MvRole::Outro, 0, -1, MvEvGroup::Under, true),
    {MvEvKind::Card, MvEvGroup::Over, MvMark::TrackStart},
    poster_fill(MvMark::GapStart, MvRole::Intro, 0, 1000, MvEvGroup::Over, false),
    poster_fill(MvMark::TrackEnd, MvRole::Count, -2000, 2000, MvEvGroup::Over, false),
};

constexpr MvCamMove kPosterTrackMv[] = {{}};
constexpr uint8_t kPosterTrackN[] = {1};

constexpr MvCamRow kPosterCamRows[] = {mv_row(MvCut::Pair, 0, 0, 0, kPosterTrackMv, kPosterTrackN)};

constexpr MvCam poster_cam()
{
    MvCam c;
    c.rows = kPosterCamRows;
    c.n_rows = (uint8_t)std::size(kPosterCamRows);
    for (uint8_t& r : c.map)
        r = 0;
    c.track = true;
    return c;
}

constexpr MvCam kPosterCam = poster_cam();

constexpr MvLook poster_look()
{
    MvLook k;
    k.style = MvStyle::Poster;
    k.word = "poster";
    k.shown = "poster";
    k.layouts = kPosterLayouts.data();
    k.n_layouts = (uint8_t)kPosterLayouts.size();
    for (auto& r : k.role)
        r[0] = r[1] = kMvNone;
    auto set = [&k](MvRole r, uint8_t flat, uint8_t kana) {
        k.role[(int)r][0] = flat;
        k.role[(int)r][1] = kana;
    };
    set(MvRole::Intro, kPosterOpenRows, kPosterOpen);
    set(MvRole::Verse, kPosterRows, kPosterCol);
    set(MvRole::Pre, kPosterRows, kPosterCol);
    set(MvRole::PreEnd, kPosterCall, kPosterCall);
    set(MvRole::Chorus, kPosterBig, kPosterBig);
    set(MvRole::Tail, kPosterBig, kPosterBig);
    set(MvRole::Outro, kPosterSmall, kPosterSmall);
    k.events = kPosterEvents;
    k.n_events = (uint16_t)std::size(kPosterEvents);
    k.engine = true;
    k.cam = &kPosterCam;
    k.slots = kMvSlotMax;
    k.credits = kPosterCredits;
    k.gap_ms = 7000;
    k.intro_gap_ms = 10000;
    k.intro_over_chorus = true;
    k.entry_glyphs = 5;
    k.pre_run = true;
    k.pre_end = true;
    k.pre_span_ms = 10800;
    k.pre_end_glyphs = 6;
    k.last_line_outro = true;
    return k;
}

}

constexpr MvLook kMvPoster = poster_look();
static_assert(mv_valid(kMvPoster), "every id in the look is in range");

}
