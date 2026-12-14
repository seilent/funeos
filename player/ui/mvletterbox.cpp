#include "mvlook.h"

#include <initializer_list>
#include <iterator>

#include "../core/curves.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr uint32_t kLetterWhite = 0xffffff;
constexpr uint8_t kLetterVerse = 0, kLetterChorus = 1, kLetterHeld = 2;

constexpr MvLayout letter_verse()
{
    MvLayout k;
    k.form = MvForm::BigRow;
    k.parts = 2;
    k.part[0] = {MvPlace::Home, mv_fr(0.1), mv_fr(0.19), mv_anchor(kMvLeft, kMvTop)};
    k.part[1] = {MvPlace::Home, mv_fr(0.9), mv_fr(0.86), mv_anchor(kMvRight, kMvBottom)};
    k.size = fx_int(46);
    k.min_size = fx_int(24);
    k.lines = 2;
    k.rows_h = mv_fr(0.3);
    k.split = true;
    k.kana = mv_fr(0.72);
    k.kana_drop = mv_fr(0.36);
    k.pitch = mv_fr(0.95);
    k.line_pitch = mv_fr(1.38);
    k.indent = mv_fr(0.4);
    k.fade = true;
    k.in_ms = fx_int(1800);
    k.move_ms = fx_int(1800);
    k.rgb = kLetterWhite;
    k.rgb_light = kLetterWhite;
    k.halo = 0;
    return k;
}

constexpr MvLayout letter_chorus()
{
    MvLayout k = letter_verse();
    k.part[0] = {MvPlace::Home, mv_fr(0.1), mv_fr(0.085), mv_anchor(kMvLeft, kMvTop)};
    k.part[1] = {MvPlace::Home, mv_fr(0.9), mv_fr(0.915), mv_anchor(kMvRight, kMvBottom)};
    k.size = fx_int(72);
    k.min_size = fx_int(30);
    k.rows_h = mv_fr(0.42);
    k.kana = mv_fr(0.62);
    k.kana_drop = mv_fr(0.25);
    k.pitch = mv_fr(0.86);
    k.line_pitch = mv_fr(1.25);
    k.in_ms = fx_int(450);
    k.move_ms = fx_int(450);
    return k;
}

constexpr MvLayout letter_held()
{
    MvLayout k = letter_chorus();
    k.part[0].stop = k.part[0].ay;
    k.part[0].ay = mv_fr(0.17);
    k.part[1].stop = k.part[1].ay;
    k.part[1].ay = mv_fr(0.8);
    k.part_mid = mv_fr(0.485);
    return k;
}

constexpr MvLayout kLetterLayouts[] = {letter_verse(), letter_chorus(), letter_held()};

constexpr uint8_t kLetterVerseDeck[] = {kLetterVerse}, kLetterChorusDeck[] = {kLetterChorus}, kLetterPage[] = {2};

constexpr MvDeckSet letter_page(MvRole r, const uint8_t* deck)
{
    return {r, {deck, deck}, kLetterPage, 1, MvStep::Block, kMvAny, kMvAny, false, true, 0};
}

constexpr MvDeckSet kLetterDecks[] = {
    letter_page(MvRole::Intro, kLetterVerseDeck),  letter_page(MvRole::Verse, kLetterVerseDeck),
    letter_page(MvRole::Bridge, kLetterVerseDeck), letter_page(MvRole::LastVerse, kLetterVerseDeck),
    letter_page(MvRole::Outro, kLetterVerseDeck),  letter_page(MvRole::Chorus, kLetterChorusDeck),
};

constexpr MvEvent letter_bars()
{
    MvEvent e{MvEvKind::Bars, MvEvGroup::Under, MvMark::Entry};
    e.dur_ms = -1;
    e.tail_ms = 250;
    e.lead = true;
    e.last_ms = 11900;
    e.held = kLetterHeld;
    e.top = mv_fr(0.129);
    e.bottom = mv_fr(0.129);
    return e;
}

constexpr MvEvent kLetterEvents[] = {
    {MvEvKind::Fill, MvEvGroup::Under, MvMark::Entry, 0, -1150, 1000, (uint8_t)Curve::EaseIn, 0, mv_fr(0.55),
     kLetterWhite},
    letter_bars(),
    {MvEvKind::Blur, MvEvGroup::Ground, MvMark::TrackStart, 0, 0, 600},
    {MvEvKind::Blur, MvEvGroup::Ground, MvMark::Change, 0, 0, 1000, 0, 0, 0, 0, MvRole::Chorus},
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::Entry, 0, -150, 500, (uint8_t)Curve::EaseIn, mv_fr(0.95), 0,
     kLetterWhite},
    {MvEvKind::Card, MvEvGroup::Over, MvMark::TrackStart},
    {MvEvKind::Fill, MvEvGroup::Over, MvMark::TrackEnd, 0, -2000, 2000, 0, 0, kOne, 0x000000},
};

constexpr MvCamMove kLetterTilt = MvCamMove{}.on(MvBase::Tight).tilts(0, mv_fr(80), 120);
constexpr MvCamMove kLetterVerseMv[] = {MvCamMove{}.zooms(mv_fr(0.1)),
                                        MvCamMove{}.steps(mv_fr(1.4)).settles(mv_fr(0.92), 200).zooms(mv_fr(0.5)),
                                        MvCamMove{}.drifts(0, mv_fr(-4.5)).exits(1500, 0, mv_fr(-20)),
                                        MvCamMove{}.settles(mv_fr(1.02), 300),
                                        MvCamMove{}.steps(mv_fr(1.4)).settles(mv_fr(0.92), 300)};
constexpr MvCamMove kLetterPreMv[] = {
    MvCamMove{}.on(MvBase::Tight).tilts(0, mv_fr(30), 270).drifts(0, mv_fr(5)).exits(270, 0, mv_fr(30)),
    {},
    MvCamMove{}.on(MvBase::Tight).tilts(0, mv_fr(22), 200).drifts(0, mv_fr(7)).exits(500, 0, mv_fr(30)),
    {},
    {}};
constexpr MvCamMove kLetterChorusMv[] = {{},
                                         {},
                                         kLetterTilt,
                                         MvCamMove{}.steps(kOne),
                                         MvCamMove{}.settles(mv_fr(1.13), 250),
                                         {},
                                         {},
                                         kLetterTilt,
                                         MvCamMove{}.steps(kOne),
                                         MvCamMove{}.settles(mv_fr(1.12), 150),
                                         {},
                                         {},
                                         MvCamMove{}.steps(mv_fr(1.4)),
                                         kLetterTilt,
                                         MvCamMove{}.steps(kOne),
                                         MvCamMove{}.settles(mv_fr(1.10), 170)};
constexpr MvCamMove kLetterBridgeMv[] = {MvCamMove{}.zooms(mv_fr(-0.2)), MvCamMove{}.settles(mv_fr(1.2), 400),
                                         MvCamMove{}.settles(mv_fr(0.75), 300), {}};
constexpr uint8_t kLetterVerseN[] = {2, 3}, kLetterPreN[] = {2, 2, 1}, kLetterChorusN[] = {5, 5, 6},
                  kLetterBridgeN[] = {4};

constexpr MvCamRow kLetterCamRows[] = {
    mv_row(MvCut::Span, 0, 22800, 0, kLetterVerseMv, kLetterVerseN),
    mv_row(MvCut::Line, 0, 2200, 0, kLetterPreMv, kLetterPreN),
    mv_row(MvCut::Block, 0, 12000, 0, kLetterChorusMv, kLetterChorusN),
    mv_row(MvCut::Span, 0, 13800, 0, kLetterBridgeMv, kLetterBridgeN),
};

constexpr MvCam letter_cam()
{
    MvCam c;
    c.rows = kLetterCamRows;
    c.n_rows = (uint8_t)std::size(kLetterCamRows);
    for (MvRole r : {MvRole::Intro, MvRole::Verse, MvRole::Post, MvRole::GapEnd, MvRole::Outro})
        c.map[(int)r] = 0;
    for (MvRole r : {MvRole::Pre, MvRole::PreEnd})
        c.map[(int)r] = 1;
    for (MvRole r : {MvRole::Chorus, MvRole::Tail})
        c.map[(int)r] = 2;
    for (MvRole r : {MvRole::Bridge, MvRole::LastVerse})
        c.map[(int)r] = 3;
    return c;
}

constexpr MvCam kLetterCam = letter_cam();

constexpr MvLook letterbox_look()
{
    MvLook k;
    k.style = MvStyle::Letterbox;
    k.word = "letterbox";
    k.shown = "letterbox";
    k.layouts = kLetterLayouts;
    k.n_layouts = (uint8_t)std::size(kLetterLayouts);
    for (auto& r : k.role)
        r[0] = r[1] = kLetterVerse;
    k.role[(int)MvRole::Chorus][0] = k.role[(int)MvRole::Chorus][1] = kLetterChorus;
    k.role[(int)MvRole::Tail][0] = k.role[(int)MvRole::Tail][1] = kLetterChorus;
    k.decks = kLetterDecks;
    k.n_decks = (uint8_t)std::size(kLetterDecks);
    k.events = kLetterEvents;
    k.n_events = (uint16_t)std::size(kLetterEvents);
    k.engine = true;
    k.cam = &kLetterCam;
    k.slots = 3;
    k.blur_levels = 2;
    k.blur[0] = mv_fr(0.012);
    k.blur[1] = mv_fr(0.035);
    k.entry_at_marking = true;
    k.end_at_marking = true;
    k.join_sections = 2;
    k.no_last_verse = true;
    return k;
}

}

constexpr MvLook kMvLetterbox = letterbox_look();
static_assert(mv_valid(kMvLetterbox), "every id in the look is in range");

}
