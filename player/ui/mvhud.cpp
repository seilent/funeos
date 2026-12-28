#include "mvlook.h"

#include <initializer_list>
#include <iterator>

#include "../core/curves.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr uint8_t kHudLeft = 0, kHudRight = 1, kHudSung = 2, kHudCorner = 3, kHudCornerEnd = 4, kHudCornerSide = 5,
                  kHudCount = 6, kHudCountEnd = 7, kHudLoad = 8, kHudTyped = 9, kHudHigh = 10, kHudLow = 11,
                  kHudCredit = 12, kHudPeople = 13, kHudPeopleRole = 14;
constexpr fx kHudTrack = mv_fr(0.1);

constexpr MvKey kHudRise[] = {
    {0, 0, mv_fr(2.2)},    {33, 0, mv_fr(1.84)},  {67, 0, mv_fr(1.0)},   {100, 0, mv_fr(0.08)}, {133, 0, mv_fr(-0.54)},
    {167, 0, mv_fr(-0.6)}, {200, 0, mv_fr(-0.4)}, {233, 0, mv_fr(-0.1)}, {267, 0, mv_fr(0.18)}, {300, 0, mv_fr(0.3)},
    {333, 0, mv_fr(0.29)}, {367, 0, mv_fr(0.22)}, {400, 0, mv_fr(0.14)}, {433, 0, mv_fr(0.08)}, {467, 0, mv_fr(0.03)},
    {500, 0, 0}};

constexpr MvKey kHudRowRise[] = {
    {0, 0, mv_fr(2.2)},     {33, 0, mv_fr(1.84)},   {67, 0, mv_fr(1.0)},    {100, 0, mv_fr(0.08)},
    {133, 0, mv_fr(-0.27)}, {167, 0, mv_fr(-0.3)},  {200, 0, mv_fr(-0.2)},  {233, 0, mv_fr(-0.05)},
    {267, 0, mv_fr(0.09)},  {300, 0, mv_fr(0.15)},  {333, 0, mv_fr(0.145)}, {367, 0, mv_fr(0.11)},
    {400, 0, mv_fr(0.07)},  {433, 0, mv_fr(0.04)},  {467, 0, mv_fr(0.015)}, {500, 0, 0}};
static_assert(std::size(kHudRowRise) == std::size(kHudRise));

constexpr MvKey kHudBounce[] = {
    {0, 0, mv_fr(0.71)},    {33, 0, mv_fr(0.2)},    {67, 0, mv_fr(-0.2)},   {100, 0, mv_fr(-0.4)},
    {133, 0, mv_fr(-0.37)}, {167, 0, mv_fr(-0.27)}, {200, 0, mv_fr(-0.16)}, {233, 0, mv_fr(-0.04)},
    {267, 0, mv_fr(0.07)},  {300, 0, mv_fr(0.18)},  {333, 0, mv_fr(0.27)},  {367, 0, mv_fr(0.3)},
    {400, 0, mv_fr(0.31)},  {433, 0, mv_fr(0.28)},  {467, 0, mv_fr(0.25)},  {500, 0, mv_fr(0.21)},
    {567, 0, mv_fr(0.11)},  {600, 0, mv_fr(0.07)},  {633, 0, mv_fr(0.045)}, {667, 0, mv_fr(0.02)},
    {700, 0, mv_fr(0.008)}, {733, 0, 0}};

constexpr MvLayout hud_log(fx ax, uint8_t anchor, fx dx)
{
    MvLayout k;
    k.form = MvForm::Row;
    k.part[0] = {MvPlace::Home, ax, mv_fr(0.3), anchor};
    k.size = tok::mvSub;
    k.pitch = mv_fr(1.5);
    k.latin_track = mv_fr(0.45);
    k.step_y = mv_fr(2.7);
    k.part_dx = dx;
    k.weight = 1;
    k.kept = true;
    k.flush = true;
    k.keys = kHudRise;
    k.row_keys = kHudRowRise;
    k.n_keys = (uint8_t)std::size(kHudRise);
    k.in_ms = fx_int(33);
    k.move_ms = fx_int(500);
    k.out_ms = fx_int(33);
    k.clear_ms = fx_int(120);
    return k;
}

constexpr MvLayout hud_sung()
{
    MvLayout k;
    k.form = MvForm::BigRow;
    k.part[0] = {MvPlace::Home, kHalf, mv_fr(0.785), mv_anchor(kMvMid, kMvMid)};
    k.size = fx_int(40);
    k.min_size = fx_int(22);
    k.latin_min = fx_int(22);
    k.kana = mv_fr(0.86);
    k.reveal = 1;
    k.keys = kHudBounce;
    k.n_keys = (uint8_t)std::size(kHudBounce);
    k.move_ms = fx_int(733);
    k.out_ms = fx_int(133);
    k.clear_ms = fx_int(120);
    k.blink = 3;
    return k;
}

constexpr uint8_t kHudCentre = mv_anchor(kMvMid, kMvMid);

constexpr MvLayout hud_title(fx ax, fx ay, uint8_t anchor, fx pitch = 0)
{
    MvLayout k;
    k.form = MvForm::Row;
    k.part[0] = {MvPlace::Home, ax, ay, anchor};
    k.size = tok::mvSub;
    k.line_pitch = pitch;
    k.rgb = 0xffffff;
    k.rgb_light = 0xffffff;
    k.halo = 0;
    return k;
}

constexpr MvCount kHudCountIn = {0, 11, fx_int(100), fx_int(200), mv_fr(0.59), mv_fr(1.09), mv_fr(1.9)};
constexpr MvCount kHudCountOut = {84, 11, fx_int(100), fx_int(100), mv_fr(0.59), mv_fr(1.09), mv_fr(1.9)};

constexpr MvLayout hud_count(const MvCount* c)
{
    MvLayout k = hud_title(kHalf, mv_fr(0.473), kHudCentre);
    k.count = c;
    return k;
}

constexpr MvLayout hud_typed()
{
    MvLayout k = hud_title(kHalf, kHalf, kHudCentre);
    k.at_ms = fx_int(200);
    k.typed = true;
    k.reveal = 1;
    k.cursor = "_";
    k.cursor_ms = fx_int(300);
    k.lines = 2;
    return k;
}

constexpr MvLayout hud_shuffle(fx ay, int32_t at_ms, int32_t flicker_ms, int32_t leave_ms)
{
    MvLayout k = hud_title(kHalf, ay, kHudCentre, mv_fr(2.0));
    k.at_ms = fx_int(at_ms);
    k.shuffle = true;
    k.flicker_ms = fx_int(flicker_ms);
    k.leave_ms = fx_int(leave_ms);
    k.lines = 2;
    return k;
}

constexpr MvLayout kHudLayouts[] = {hud_log(mv_fr(0.1), mv_anchor(kMvLeft, kMvTop), mv_fr(3.5)),
                                    hud_log(mv_fr(0.9), mv_anchor(kMvRight, kMvTop), mv_fr(-3.5)),
                                    hud_sung(),
                                    hud_title(0, 0, mv_anchor(kMvLeft, kMvTop)),
                                    hud_title(0, kOne, mv_anchor(kMvLeft, kMvBottom)),
                                    hud_title(mv_fr(0.949), mv_fr(0.81), mv_anchor(kMvRight, kMvBottom)),
                                    hud_count(&kHudCountIn),
                                    hud_count(&kHudCountOut),
                                    hud_title(kHalf, mv_fr(0.473), kHudCentre),
                                    hud_typed(),
                                    hud_title(kHalf, mv_fr(0.09), kHudCentre),
                                    hud_title(kHalf, mv_fr(0.91), kHudCentre),
                                    hud_shuffle(mv_fr(0.495), 200, 0, 33),
                                    hud_shuffle(mv_fr(0.506), 0, 100, 0),
                                    hud_title(kHalf, kHalf, kHudCentre, mv_fr(4.6))};

constexpr MvTitleRow hud_row(MvField f, uint8_t layout, fx track, const char* label = nullptr,
                             MvPageSpan span = MvPageSpan::Both)
{
    MvTitleRow r;
    r.field = f;
    r.label = label;
    r.joiner = label ? "" : f == MvField::Song ? " / " : nullptr;
    r.span = span;
    r.track = track;
    r.label_align = kMvMid;
    r.name_align = kMvMid;
    r.face = MvFace::Sans;
    r.weight = Weight::Regular;
    r.layout = layout;
    return r;
}

constexpr MvTitleRow hud_pair(MvField f, const char* label)
{
    MvTitleRow r = hud_row(f, kHudPeople, 0);
    r.label = label;
    r.stack = true;
    r.label_layout = kHudPeopleRole;
    r.label_face = MvFace::Sans;
    r.label_weight = Weight::Regular;
    r.label_track = kHudTrack;
    return r;
}

constexpr MvTitleRow kHudFrame[] = {hud_row(MvField::Title, kHudCorner, kHudTrack, nullptr, MvPageSpan::Intro),
                                    hud_row(MvField::Title, kHudCornerEnd, kHudTrack, nullptr, MvPageSpan::Outro)};
constexpr MvTitleRow kHudLoadRows[] = {hud_row(MvField::Count, kHudCount, kHudTrack),
                                       hud_row(MvField::Title, kHudLoad, kHudTrack)};
constexpr MvTitleRow kHudArtistRows[] = {hud_row(MvField::Artist, kHudHigh, kHudTrack),
                                         hud_row(MvField::Album, kHudLow, kHudTrack)};
constexpr MvTitleRow kHudTypedRows[] = {hud_row(MvField::Title, kHudTyped, kHudTrack)};
constexpr MvTitleRow kHudCreditRows[] = {hud_row(MvField::Label, kHudCredit, kHudTrack, "Title"),
                                         hud_row(MvField::Song, kHudCredit, 0)};
constexpr MvTitleRow kHudPeopleRows[] = {hud_pair(MvField::Artist, "Artist"), hud_pair(MvField::Album, "Album")};
constexpr MvTitleRow kHudEndRows[] = {hud_row(MvField::Count, kHudCountEnd, kHudTrack),
                                      hud_row(MvField::Title, kHudLoad, kHudTrack)};

constexpr MvPage hud_page(MvPageSpan span, const MvTitleRow* rows, uint8_t n, MvPageLen len, MvPageLen min,
                          uint8_t drop, int32_t out_ms, uint8_t frame = kMvNone)
{
    MvPage g;
    g.span = span;
    g.rows = rows;
    g.n_rows = n;
    g.len = len;
    g.min = min;
    g.keep = drop == kMvNone;
    g.drop = drop == kMvNone ? 0 : drop;
    g.out = out_ms ? MvPass::Blur : MvPass::Cut;
    g.out_ms = out_ms;
    g.frame = frame;
    return g;
}

constexpr MvPage hud_rest(MvPage g)
{
    g.rest = true;
    return g;
}

constexpr MvPage hud_lead(MvPage g, int32_t ms)
{
    g.lead_ms = ms;
    return g;
}

constexpr MvPage kHudPages[] = {
    hud_page(MvPageSpan::Intro, kHudLoadRows, 2, {8500, 0, 1000}, {2500, 0, 700}, kMvNone, 0),
    hud_page(MvPageSpan::Intro, kHudArtistRows, 2, {0, 0, 2400}, {0, 0, 1000}, 0, 0, kHudCornerSide),
    hud_page(MvPageSpan::Outro, kHudTypedRows, 1, {200, 100, 700}, {200, 50, 300}, kMvNone, 0),
    hud_rest(hud_page(MvPageSpan::Outro, kHudCreditRows, 2, {500, 0, 4500}, {200, 0, 1300}, 1, 300)),
    hud_page(MvPageSpan::Outro, kHudPeopleRows, 2, {800, 0, 3800}, {300, 0, 1200}, 0, 200),
    hud_lead(hud_page(MvPageSpan::Outro, kHudEndRows, 2, {1400, 0, 1000}, {700, 0, 700}, 2, 200), 1000)};

constexpr uint8_t kHudBlocks[] = {kHudLeft, kHudRight}, kHudThree[] = {3, 3};

constexpr MvDeckSet hud_deck(MvRole r)
{
    return {r, {kHudBlocks, kHudBlocks}, kHudThree, 2, MvStep::Block, kMvAny, kMvAny, false, true, 0};
}

constexpr MvDeckSet kHudDecks[] = {hud_deck(MvRole::Intro), hud_deck(MvRole::Verse), hud_deck(MvRole::Bridge),
                                   hud_deck(MvRole::Outro)};

constexpr MvEvent hud_rim(MvRole role)
{
    MvEvent e{MvEvKind::Border, MvEvGroup::Under, MvMark::LineStart};
    e.dur_ms = -1;
    e.line = kHalf;
    e.rgb = 0xffffff;
    e.role = role;
    e.top = fx_int(7);
    e.bottom = fx_int(3);
    e.shown = true;
    return e;
}

constexpr MvEvent hud_flash(uint8_t layout, int32_t at, int32_t ms, fx a, fx b, Curve c)
{
    MvEvent e{MvEvKind::Fill, MvEvGroup::Over, MvMark::Page};
    e.offset_ms = at;
    e.dur_ms = ms;
    e.curve = (uint8_t)c;
    e.a = a;
    e.b = b;
    e.rgb = 0xffffff;
    e.layout = layout;
    return e;
}

constexpr MvEvent kHudEvents[] = {
    hud_rim(MvRole::Intro),
    hud_rim(MvRole::Verse),
    hud_rim(MvRole::Bridge),
    hud_rim(MvRole::Outro),
    {MvEvKind::Fill, MvEvGroup::Under, MvMark::Entry, 1, -100, 1500, 0, mv_fr(0.37), 0, 0x000000},
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::Entry, 2, -560, 280, (uint8_t)Curve::SmoothStep, 0, kOne, 0xffffff},
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::Entry, 2, -280, 320, 0, kOne, kOne, 0xffffff},
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::Entry, 2, 40, 200, 0, kOne, 0, 0xffffff},
    {MvEvKind::Card, MvEvGroup::Over, MvMark::TrackStart},
    hud_flash(kHudCount, 0, 200, kOne, kOne, Curve::Linear),
    hud_flash(kHudCount, 200, 900, kOne, 0, Curve::EaseOut),
    hud_flash(kHudTyped, 0, 100, kOne, kOne, Curve::Linear),
    hud_flash(kHudCredit, 0, 300, kOne, mv_fr(0.85), Curve::Linear),
    hud_flash(kHudCredit, 300, 500, mv_fr(0.47), 0, Curve::EaseIn),
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::TrackEnd, 0, -1000, 1000, 0, 0, kOne, 0x000000},
};

constexpr MvCamMove kHudTight = MvCamMove{}.on(MvBase::Tight);
constexpr MvCamMove kHudVerseMv[] = {MvCamMove{}.drifts(mv_fr(1.6), 0).zooms(mv_fr(1.1)),
                                     kHudTight,
                                     {},
                                     {},
                                     {},
                                     {},
                                     kHudTight,
                                     MvCamMove{}.drifts(mv_fr(-2), 0),
                                     MvCamMove{}.settles(mv_fr(1.33), 1300),
                                     {},
                                     kHudTight,
                                     MvCamMove{}.drifts(mv_fr(2.8), 0),
                                     kHudTight,
                                     {},
                                     {},
                                     {},
                                     kHudTight,
                                     {},
                                     MvCamMove{}.settles(mv_fr(1.41), 1250),
                                     {},
                                     kHudTight,
                                     {},
                                     MvCamMove{}.tilts(0, mv_fr(-10), 250),
                                     {},
                                     MvCamMove{}.settles(mv_fr(1.33), 700)};
constexpr MvCamMove kHudPreMv[] = {{}};
constexpr MvCamMove kHudChorusMv[] = {{},
                                      {},
                                      {},
                                      {},
                                      {},
                                      kHudTight.zooms(mv_fr(-2.7)),
                                      kHudTight.zooms(mv_fr(-2.7)),
                                      {},
                                      {},
                                      MvCamMove{}.settles(mv_fr(1.35), 1000),
                                      kHudTight};
constexpr uint8_t kHudVerseN[] = {11, 14}, kHudPreN[] = {1}, kHudChorusN[] = {1, 6, 4};

constexpr MvCamRow kHudCamRows[] = {
    mv_row(MvCut::Block, 400, 7600, 2500, kHudVerseMv, kHudVerseN),
    mv_row(MvCut::Span, 0, 4600, 1500, kHudPreMv, kHudPreN),
    mv_row(MvCut::Line, 0, 4900, 3700, kHudChorusMv, kHudChorusN),
};

constexpr MvCam hud_cam()
{
    MvCam c;
    c.rows = kHudCamRows;
    c.n_rows = (uint8_t)std::size(kHudCamRows);
    for (MvRole r : {MvRole::Intro, MvRole::Verse, MvRole::Post, MvRole::Bridge, MvRole::LastVerse, MvRole::GapEnd,
                     MvRole::Outro})
        c.map[(int)r] = 0;
    for (MvRole r : {MvRole::Pre, MvRole::PreEnd})
        c.map[(int)r] = 1;
    for (MvRole r : {MvRole::Chorus, MvRole::Tail})
        c.map[(int)r] = 2;
    return c;
}

constexpr MvCam kHudCam = hud_cam();

constexpr MvLook hud_look()
{
    MvLook k;
    k.style = MvStyle::Hud;
    k.word = "hud";
    k.shown = "hud";
    k.layouts = kHudLayouts;
    k.n_layouts = (uint8_t)std::size(kHudLayouts);
    for (auto& r : k.role)
        r[0] = r[1] = kMvNone;
    auto both = [&k](MvRole r, uint8_t id) { k.role[(int)r][0] = k.role[(int)r][1] = id; };
    both(MvRole::Intro, kHudLeft);
    both(MvRole::Verse, kHudLeft);
    both(MvRole::Bridge, kHudLeft);
    both(MvRole::Outro, kHudLeft);
    both(MvRole::Chorus, kHudSung);
    both(MvRole::Tail, kHudSung);
    k.decks = kHudDecks;
    k.n_decks = (uint8_t)std::size(kHudDecks);
    k.events = kHudEvents;
    k.n_events = (uint16_t)std::size(kHudEvents);
    k.engine = true;
    k.cam = &kHudCam;
    k.slots = 4;
    k.key_glyphs = 5;
    k.entry_at_marking = true;
    k.end_at_marking = true;
    k.no_last_verse = true;
    k.pages = kHudPages;
    k.n_pages = (uint8_t)std::size(kHudPages);
    k.frame = kHudFrame;
    k.n_frame = (uint8_t)std::size(kHudFrame);
    return k;
}

}

constexpr MvLook kMvHud = hud_look();
static_assert(mv_valid(kMvHud), "every id in the look is in range");

}
