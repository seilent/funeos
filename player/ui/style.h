#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <array>
#include <bitset>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../board/board.h"
#include "../core/event.h"
#include "../core/gesture.h"
#include "../core/scroll.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/shape.h"
#include "../lib/index.h"
#include "../lib/search.h"
#include "../lib/section.h"
#include "../lib/shelf.h"
#include "frame.h"
#include "pageid.h"
#include "palette.h"
#include "qr.h"
#include "schemes.h"
#include "stylesize.h"

namespace fd {

struct Lyrics;

class TileCache;
class Folders;
enum class PowerSign : uint8_t;
struct KbDress;
struct PlaylistSet;
struct GenreList;
struct AlbumArtistList;

namespace style {

constexpr uint16_t kStyP0 = 349, kStyP1 = 350, kStyL0 = 351, kStyL1 = 352, kStyT = 353, kStyRingFrom = 354,
                   kStyArt = 355, kStyMark = 356, kStyText2 = 357, kStyRing = 358, kStyD = 359,
                   kStyGlass = 360;
constexpr uint16_t kStyIds = 12;
constexpr int kStyRest = 6, kStyDrag = 9;

constexpr int px_of(fx t) { return t >> kFxBits; }
constexpr int ms_of(fx t) { return px_of(t); }
constexpr int fill_px(int64_t pos, int64_t len, int span) { return len > 0 ? (int)((span * pos + len / 2) / len) : 0; }
constexpr int kHomeSpan = px_of(tok::rail_contentX1) - px_of(tok::rail_homeTextX);
constexpr int kMenuX0 = px_of(tok::rail_x0) - px_of(tok::rail_menuShift),
              kNarrowX1 = kMenuX0 - (px_of(tok::rail_x0) - px_of(tok::rail_contentX1));
constexpr int kMenuCx = (kMenuX0 + 2 * px_of(tok::rail_x0) - px_of(tok::rail_contentX1)) / 2;
static_assert(kMenuX0 == px_of(tok::rail_volTabX0), "the open play menu rail is the volume tab's width");
constexpr int kRailTiles = 10;
constexpr int kPullX0 = px_of(tok::rail_pullX0), kPullX1 = kPullX0 - (px_of(tok::rail_x0) - px_of(tok::rail_contentX1)),
              kPullY1 = (kPortraitH + 2) / 3, kSwipeStart = 12, kFirstMs = 16, kRowInk = 8, kPressRest = 200,
              kFindRest = 500, kFindArt = 100, kCopyRest = 12;
static_assert(kPullX0 < kMenuX0 && kPullX1 > px_of(tok::rail_contentX0) && kPullY1 * 3 >= kPortraitH,
              "the pull's first stop lies left of the play menu's edge with a column left of it, and its band holds "
              "the screen's top third");

constexpr Rect square(int x, int y, int side) { return {x, y, x + side, y + side}; }

constexpr int span_of(int key)
{
    for (size_t i = 0; i < board::kKeySpans.size(); i++)
        if (board::kKeySpans[i].key == key)
            return (int)i;
    return -1;
}

constexpr int skip_bit(int key) { return key == board::kKeyNext ? 2 : 1; }

constexpr board::Span vol_span(int n)
{
    if (!board::kKnobSpan.empty())
        return board::kKnobSpan[0];
    const board::KeySpan& k = board::kKeySpans[(size_t)n];
    return {k.top, k.bottom};
}

constexpr Rect tab_rect(const board::Span& s, int wide)
{
    return {px_of(tok::rail_x0) - wide, s.top, px_of(tok::rail_x0), s.bottom};
}

constexpr bool vol_tab_at_keys()
{
    int wide = px_of(tok::rail_x0) - px_of(tok::rail_volTabX0);
    auto on = [&](int n, int top, int bottom) {
        Rect r = tab_rect(vol_span(n), wide);
        return r.y0 == top && r.y1 == bottom && r.x1 == px_of(tok::rail_x0);
    };
    for (const board::Span& s : board::kKnobSpan)
        if (!on(0, s.top, s.bottom))
            return false;
    for (size_t i = 0; board::kKnobSpan.empty() && i < board::kKeySpans.size(); i++) {
        const board::KeySpan& k = board::kKeySpans[i];
        if ((k.key == board::kKeyVolUp || k.key == board::kKeyVolDown) && !on((int)i, k.top, k.bottom))
            return false;
    }
    return true;
}

static_assert(vol_tab_at_keys(), "the volume tab covers its key or the knob exactly, top to bottom");

constexpr int kNpSide = px_of(tok::rail_npCover), kHeroSide = px_of(tok::rail_homeCover),
              kRecentSide = px_of(tok::rail_recentCover), kRowSide = px_of(tok::rail_artCover),
              kPickSide = px_of(tok::rail_pickTile), kNextSide = px_of(tok::rail_nextCover);

constexpr Rect np_art() { return square(px_of(tok::rail_contentX0), px_of(tok::rail_npCoverY), kNpSide); }
constexpr Rect hero_art() { return square(px_of(tok::rail_contentX0), px_of(tok::rail_homeCoverY), kHeroSide); }
constexpr int kLowGap = 28, kLowBase = hero_art().y1 + kLowGap, kLowRise = 24, kLineIn = 80, kRiseIn = 120;
constexpr int kPhotoRise = px_of(tok::rail_npArtistBaseline) - np_art().y1 - kLowGap;
static_assert(kLowBase + px_of(tok::rail_homeSubLine) + px_of(tok::rail_homeSub) / 3 <=
                  px_of(tok::rail_trackTop) + kLowRise,
              "a page's two lines under its cover end over the rows' cut");
constexpr int kRecentAcross = 3;
constexpr Rect recent_rect(int end, int i)
{
    int c = i % kRecentAcross;
    return square(px_of(c == 0 ? tok::rail_recent0X : c == 1 ? tok::rail_recent1X : tok::rail_recent2X),
                  end + px_of(tok::rail_recentDrop) + i / kRecentAcross * px_of(tok::rail_recentPitch), kRecentSide);
}
constexpr int kNpCells = 3, kHeroCells = 3, kRecentCells = 9, kRecentOwn = 15, kPickLent = 18,
              kRecentPool = kRecentOwn + kPickLent, kRecentStrip = 6, kRecentDraws = 13, kRecentFaces = 4,
              kRowCells = 18, kRowCellsAcross = 4, kPickAcross = 3, kPickCells = 21, kPickStrip = 9, kNextCells = 15,
              kNextStrip = 7, kNextBeside = 4, kNextStack = 2;
constexpr int kHeardRows = 5, kHeardCells = kHeardRows * kRecentAcross;
static_assert(2 * kRecentCells + kHeardCells <= kRecentPool,
              "Home's pins, its last played and Music's most played covers stand in the pool at once");
constexpr int kCellNp = 0, kCellHero = kCellNp + kNpCells, kCellAlbum = kCellHero + kHeroCells,
              kCellRecent = kCellAlbum + 1, kCellPick = kCellRecent + kRecentOwn, kCellPool = kCellRecent + kRecentPool,
              kCellRow = kCellPick + kPickCells, kCellNext = kCellRow + kRowCells, kCells = kCellNext + kNextCells;
static_assert(kCellPool == kCellPick + kPickLent && kPickLent < kPickCells &&
                  (!board::kStyleUi || kPickSide >= kRecentSide),
              "Home's cover pool ends with the cells the picture pick lends, each whole for a cover");

constexpr int kCopyMost = 380;

constexpr int pick_slot(int item) { return (item + kPickLent) % kPickCells; }

constexpr Rect cell_rect(int i)
{
    if (i < kCellHero)
        return square(i == 1 ? kNpSide : 0, i == 2 ? kNpSide : 0, kNpSide);
    if (i < kCellAlbum)
        return square(2 * kNpSide + (i == kCellHero + 1 ? kHeroSide : 0), i == kCellHero + 2 ? kHeroSide : 0,
                      kHeroSide);
    if (i == kCellAlbum)
        return square(2 * kNpSide + kHeroSide, kHeroSide, kHeroSide);
    if (i < kCellPick) {
        int k = i - kCellRecent;
        return k < kRecentStrip
                   ? square(kPickAcross * kPickSide + k * kRecentSide, 2 * kNpSide + kPickSide, kRecentSide)
                   : square((k - kRecentStrip) * kRecentSide, kArtH - kRecentSide, kRecentSide);
    }
    if (i < kCellRow) {
        int k = i - kCellPick;
        if (k < kPickStrip)
            return square(kNpSide + k % kPickAcross * kPickSide, kNpSide + k / kPickAcross * kPickSide, kPickSide);
        k -= kPickStrip;
        return square(k % kPickStrip * kPickSide, 2 * kNpSide + k / kPickStrip * kPickSide, kPickSide);
    }
    int x = 2 * kNpSide, y = 2 * kHeroSide, rows = kRowCells / kRowCellsAcross;
    if (i < kCellNext)
        return square(x + (i - kCellRow) % kRowCellsAcross * kRowSide, y + (i - kCellRow) / kRowCellsAcross * kRowSide,
                      kRowSide);
    int k = i - kCellNext;
    if (k < kNextStrip)
        return square(x + k * kNextSide, y + (rows + 1) * kRowSide, kNextSide);
    k -= kNextStrip;
    if (k < kNextBeside)
        return square(x + kRowCells % kRowCellsAcross * kRowSide + k * kNextSide, y + rows * kRowSide, kNextSide);
    k -= kNextBeside;
    if (k < kNextStack)
        return square(kPickAcross * kPickSide + kRecentStrip * kRecentSide, 2 * kNpSide + kPickSide + k * kNextSide,
                      kNextSide);
    return square((kRecentOwn - kRecentStrip) * kRecentSide, kArtH - kRecentSide + (k - kNextStack) * kNextSide,
                  kNextSide);
}

constexpr int kMarkSide = px_of(tok::rail_glyphH), kMarkPitch = 24, kMarkRoll = 2 * kMarkSide;
constexpr int kMarkPrev = 0, kMarkNext = 1, kMarkPlay = 2, kMarkPause = 3, kMarks = 4;

constexpr Rect mark_rect(int i) { return square(i * kMarkPitch, 0, kMarkSide); }

constexpr int kDigitX = 96, kDigitW = 54, kDigitCells = 10, kDigitH = 64;

constexpr Rect digit_rect(int d) { return {kDigitX + d * kDigitW, 0, kDigitX + (d + 1) * kDigitW, kDigitH}; }

constexpr int kIconSide = px_of(tok::rail_menuIcon), kOnSide = px_of(tok::rail_menuOn), kIconY = kDigitH,
              kIconsX1 = 560;
constexpr int kIconShuffle = 0, kIconRepeat = 1, kIconPin = 2, kIconAlbum = 3, kIconPlay = 4, kIconOne = 5,
              kIconOnShuffle = 6, kIconOnRepeat = 7, kIconOnOne = 8, kIconOnPin = 9, kIconCells = 10,
              kIconHeart = kIconCells, kIconHearted = kIconHeart + 1, kIconPerson = kIconHearted + 1;

constexpr Rect icon_rect(int i)
{
    return i < kIconOne ? square(i * kIconSide, kIconY, kIconSide)
                        : square(kIconOne * kIconSide + (i - kIconOne) * kOnSide, kIconY, kOnSide);
}

constexpr Rect kPersonCell = square(0, (kMarkSide + kIconY - kIconSide) / 2, kIconSide);

constexpr int kLetterX = 640, kLetterSide = 32, kLetterRow = 19;

constexpr Rect letter_rect(int i)
{
    return square(kLetterX + (i % kLetterRow) * kLetterSide, (i / kLetterRow) * kLetterSide, kLetterSide);
}

constexpr int kWordCell = 224, kWordCells = 2, kWordHold = 0, kWordFree = 1;

constexpr Rect word_rect(int i)
{
    return {kMarkW - (kWordCells - i) * kWordCell, kIconY, kMarkW - (kWordCells - 1 - i) * kWordCell, kIconY + kDigitH};
}

constexpr const char* kHomeWord[] = {"Pinned", "Recent", "Most played"};
constexpr int kHomeWords = 2, kHomePinned = 0, kHomeRecent = 1, kHomePlayed = 2, kMarkWords = 3,
              kHomeWordW = 112, kHomeWordH = 40;
static_assert(sizeof kHomeWord / sizeof kHomeWord[0] == (size_t)kMarkWords && kHomePlayed == kHomeWords,
              "each cover label has its StyMark cell, Home's first, Pinned before Recent");

constexpr Rect home_word_rect(int i)
{
    if (i == kHomePlayed)
        return {0, kIconY + kIconSide, kIconOne * kIconSide, kIconY + kOnSide};
    return {kIconsX1 + i * kHomeWordW, kIconY, kIconsX1 + (i + 1) * kHomeWordW, kIconY + kHomeWordH};
}

constexpr int kBatteryCellW = ((px_of(tok::rail_batteryW) + px_of(tok::rail_batteryNubW)) * 3 + 1) / 2,
              kBatteryCellH = px_of(tok::rail_batteryH) * 3 / 2;
constexpr Rect kBatteryCell{kIconsX1, kIconY + kHomeWordH, kIconsX1 + kBatteryCellW,
                            kIconY + kHomeWordH + kBatteryCellH};
constexpr int kPowerCellW = 21, kPowerGap = 6, kPowerStep = (kPowerCellW + kPowerGap) * 2 / 3;
constexpr const char* power_glyph(bool plug) { return plug ? "plug" : "bolt"; }
constexpr Rect power_cell(bool plug)
{
    int x = kBatteryCell.x1 + (plug ? 159 : 5);
    return {x, kBatteryCell.y0, x + kPowerCellW, kBatteryCell.y1};
}

enum class PullRow : uint8_t { Bluetooth, Shuffle, Bedtime, Speed };
constexpr int kPullRows = 3, kPullWords = kPullRows + 1, kPullBright = kPullRows;
constexpr int kPullPhone = 101, kPullMusic = kPullPhone + 1;
constexpr const char* kMixHint = "Hold Play to mix";
enum class PowerRow : uint8_t { ScreenOff, Suspend, PowerOff, Usb, Recovery, Restart };
constexpr const char* kPowerItem[] = {"screen off", "sleep", "power off", "usb", "recovery", "reboot"};
constexpr int kPowerRows = sizeof kPowerItem / sizeof kPowerItem[0], kPowerWords = kPowerRows + 1;
static_assert(kPowerRows == (int)PowerRow::Restart + 1, "each of the power menu's items has its row");
constexpr const char* power_item(PowerRow r) { return kPowerItem[(int)r]; }
constexpr int power_row(std::string_view item)
{
    for (int i = 0; i < kPowerRows; i++)
        if (item == kPowerItem[i])
            return i;
    return -1;
}
constexpr int kPullOn = 0, kPullOff = 1, kPullEnd = 2, kPullMin = 3, kPullStates = 4, kPullSpeed = 4, kPullPcts = 19,
              kPullTens = 3, kPullSpeeds = 6;
constexpr int kPullWordH = 40, kPullStateH = 32, kPullPctH = 32, kPullY = kIconY + kOnSide;
constexpr int kPullStateY = kPullY + kPullWordH, kPullPctY = kPullStateY + kPullStateH,
              kPullMarkY1 = kPullPctY + kPullPctH, kPullCellRound = 16;

constexpr Rect kSolidInk{kIconsX1 + 88, kIconY + kHomeWordH, kIconsX1 + 216, kIconY + kHomeWordH + 24};
constexpr Rect kSolid{kSolidInk.x0 + 1, kSolidInk.y0 + 1, kSolidInk.x1 - 1, kSolidInk.y1 - 1};
static_assert(kSolidInk.x0 >= power_cell(false).x1 && kSolidInk.x1 <= power_cell(true).x0 &&
                  kSolidInk.y0 >= home_word_rect(0).y1 && kSolidInk.y1 <= kPullY &&
                  kSolidInk.x1 <= word_rect(0).x0,
              "the plain ink a tilted fill is cut from lies under Home's labels, between the quick menu's charging signs");

constexpr int kNumberW = 40, kNumberH = 48, kNumberY = kPullMarkY1;

constexpr Rect number_rect(int d) { return {d * kNumberW, kNumberY, (d + 1) * kNumberW, kNumberY + kNumberH}; }

constexpr int kTimeSlash = 10, kTimePairs = 11, kTimeCells = kTimePairs + 10, kTimeX = 10 * kNumberW,
              kTimeW = 24, kTimeWide = 48, kTimeH = 40, kTimeBase = 30, kTimePad = 4, kTimePairW = 32,
              kTimePairBase = 24;

constexpr Rect time_rect(int i)
{
    if (i >= kTimePairs) {
        int x = kMarkW - (kTimeCells - i) * kTimePairW;
        return {x, kPullStateY, x + kTimePairW, kPullStateY + kPullStateH};
    }
    int x = kTimeX + i * kTimeW;
    return {x, kNumberY, x + (i < kTimeSlash ? kTimeW : kTimeWide), kNumberY + kTimeH};
}

constexpr int time_base(int i) { return i < kTimePairs ? kTimeBase : kTimePairBase; }

constexpr int kHeroSlots = 3, kHeroSlotW = px_of(tok::rail_contentX1) - px_of(tok::rail_homeTextX), kHeroSlotH = 300;

constexpr Rect hero_slot(int i) { return {0, i * kHeroSlotH, kHeroSlotW, (i + 1) * kHeroSlotH}; }

constexpr int kFormSlotH = 96,
              kToastSlotW = px_of(tok::rail_toastW) - px_of(tok::rail_toastInset) - px_of(tok::rail_toastEllipsis);
constexpr int kFormSlots = 3, kMenuRows = 6;
constexpr int64_t kMoveWaitMs = 300;
constexpr int kPushFree = 24, kSwipeLead = 40;
constexpr int kTabH = px_of(tok::rail_toastMinH), kTabPad = 40, kTabWord = 32, kNoticeRoom = 600;
static_assert(!board::kStyleUi || px_of(tok::rail_x0) - kNoticeRoom - kTabPad == px_of(tok::rail_contentX0),
              "a notice at its widest begins on the page's margin, where a cover does");
static_assert(px_of(tok::rail_tabSongW) - kTabPad == kToastSlotW, "a song's tab holds the lines the card holds");

constexpr Rect form_slot(int i)
{
    int y = kHeroSlots * kHeroSlotH + i * kFormSlotH;
    return {0, y, i < 2 ? px_of(tok::rail_contentX1) - px_of(tok::rail_contentX0) : kToastSlotW, y + kFormSlotH};
}

constexpr int kArtSlots = 15, kArtSlotH = 80, kArtSlotDy = 36, kTextSlots = 25, kTextSlotH = 48, kTextSlotDy = 24;
constexpr int kArtAbove = 3, kTextAbove = 6;

constexpr Rect kPressSlot{0, form_slot(kFormSlots - 1).y1, kText2W, form_slot(kFormSlots - 1).y1 + kArtSlotH};
constexpr int kTabSlots = 2, kTabSlotW = kText2W - kHeroSlotW;

constexpr Rect tab_slot(int i) { return {kHeroSlotW, i * kDigitH, kText2W, (i + 1) * kDigitH}; }

constexpr Rect kSignSlot{kHeroSlotW, tab_slot(kTabSlots - 1).y1, kText2W, tab_slot(kTabSlots - 1).y1 + kTextSlotH};
constexpr int kSignSide = px_of(tok::rail_signCard), kSignY = px_of(tok::rail_signCardY), kSignLines = 4;
constexpr int kSignGap = px_of(tok::rail_x0) - px_of(tok::rail_contentX1), kSignNarrowX1 = kNarrowX1 - kSignGap;

constexpr int kColSlots = 2;

constexpr Rect col_slot(int i)
{
    return {kHeroSlotW, kSignSlot.y1 + i * kTextSlotH, kText2W, kSignSlot.y1 + (i + 1) * kTextSlotH};
}

constexpr Rect scrub_slot(int i)
{
    int w = px_of(tok::rail_menuShift), x = kHeroSlotW + i * w;
    return {x, kSignSlot.y0, x + w, kSignSlot.y0 + px_of(tok::rail_menuTile)};
}
static_assert(!board::kStyleUi || (scrub_slot(1).x1 <= kText2W && scrub_slot(1).y1 <= col_slot(kColSlots - 1).y1),
              "a sweep's large letter and the one before it take the sign in word's and the EQ values' slots, which no "
              "swept list shows");

constexpr int kColRowsTop = px_of(tok::rail_eqY1) + 2 * px_of(tok::rail_eqGap), kColFoot = kColRowsTop + kTextSlotDy;

constexpr Rect art_slot(int i) { return {0, i * kArtSlotH, kPortraitW, (i + 1) * kArtSlotH}; }
constexpr Rect text_slot(int i) { return {0, i * kTextSlotH, kPortraitW, (i + 1) * kTextSlotH}; }

constexpr int kNextRows = 5, kNextRest = 3, kNextFed = kNextRows + 1, kNextTop = px_of(tok::rail_nextTop),
              kNextRowH = px_of(tok::rail_nextRowH);
constexpr int kNextFoot = kNextTop + kNextRest * kNextRowH, kNarrowRowsY = 200, kPullNextY = 120;
static_assert(kNextCells >= 3 * kNextRows, "each slot's up next rows have their own cover cells");
constexpr int kNextDy = px_of(tok::rail_nextTitleBaseline) - (px_of(tok::rail_artTitleBaseline) - kArtSlotDy);

constexpr Rect next_slot(int set, int row) { return art_slot(1 + set * kNextRows + row); }
constexpr Rect next_row(int k)
{
    return {0, kNextTop + k * kNextRowH, px_of(tok::rail_x0), kNextTop + (k + 1) * kNextRowH};
}
constexpr Rect narrow_rows(int region)
{
    return region ? Rect{0, kNarrowRowsY, kPortraitW, kNarrowRowsY + kNextRest * kNextRowH}
                  : Rect{0, kNextTop, kPortraitW, kNextFoot};
}
constexpr Rect kPullNext{0, kPullNextY, kPortraitW, kPullNextY + kNextRows * kNextRowH};

constexpr int rows_fit(fx top, fx pitch) { return (kPortraitH - px_of(top) + px_of(pitch) - 1) / px_of(pitch); }
constexpr int kArtRowsFit = rows_fit(tok::rail_artTop, tok::rail_artPitch);
constexpr int kTextRowsFit = rows_fit(tok::rail_textTop, tok::rail_textPitch);
constexpr int kPullSlots = 24, kPullAbove = 5, kDevSlots = kPullSlots - 1;
constexpr Rect kPickSlot = text_slot(kDevSlots);
static_assert(!board::kStyleUi ||
                  (kDevSlots >= kTextRowsFit + 1 + 2 * kPullAbove &&
                   text_slot(kPullSlots).y1 <= kPortraitH),
              "the pull's device rows keep a ring above the pressed row's slot and its status head's slots");

constexpr int kNpSlots = 3, kNpSlotH = 416;
constexpr int kUpWay = 1004;
constexpr Rect kLockWords{0, 0, kPortraitW, 200};
constexpr int kNpLinesTop = px_of(tok::rail_npTitleBaseline) - px_of(tok::rail_npTitleLine);
constexpr int kFaceEnd = kNextTop - px_of(tok::rail_recentDrop);
constexpr int kFaceBase = px_of(tok::rail_textBaseline) - kTextSlotDy, kFaceCovers = 10;
static_assert(!board::kStyleUi ||
                  (rows_fit(tok::rail_statusH, tok::rail_textPitch) + 1 <= kArtSlots &&
                   2 * (rows_fit(tok::rail_statusH, tok::rail_artPitch) + 1) + kArtAbove <= kTextSlots &&
                   rows_fit(tok::rail_statusH, tok::rail_artPitch) + 1 <= kFaceCovers),
              "an artist's page has a slot for every line it shows and for lines ahead of them");
constexpr int kNpBoxes = 6, kNpLines = 3;
enum LineRole { kLineTitle, kLineArtist, kLineAlbum, kLineRoles };
constexpr int kIdleBands = 4;

constexpr Rect np_slot(int i) { return {0, i * kNpSlotH, kPortraitW, (i + 1) * kNpSlotH}; }

constexpr int kTRowH = 52, kTRowsSlot = kNpSlotH / kTRowH, kTRows = kNpSlots * kTRowsSlot, kTRowsWords = 4;
constexpr Rect np_words(int i)
{
    int y = np_slot(i).y0;
    return {0, y, kPortraitW, y + kTRowsWords * kTRowH};
}
static_assert(kNpSlotH % kTRowH == 0, "a StyT slot is a whole number of rows");
static_assert(!board::kStyleUi || kNpLinesTop + kTRowsWords * kTRowH >=
                                      px_of(tok::rail_npAlbumBaseline) + px_of(tok::rail_npAlbum) / 3,
              "a track's lines stand in the first rows of their StyT slot");

constexpr int kBands = kPortraitH / px_of(tok::rail_bandH);
constexpr int bands_ms()
{
    return (kBands - 1) * ms_of(tok::rail_bandGap) + ms_of(tok::rail_bandLead) + ms_of(tok::rail_bandMs);
}

constexpr bool all_inside(Rect (*at)(int), int n, int w, int h)
{
    for (int i = 0; i < n; i++) {
        Rect r = at(i);
        if (r.x0 < 0 || r.y0 < 0 || r.x1 > w || r.y1 > h)
            return false;
    }
    return true;
}

constexpr bool all_apart(Rect (*at)(int), int n)
{
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++) {
            Rect a = at(i), b = at(j);
            if (a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1)
                return false;
        }
    return true;
}

static_assert(all_inside(cell_rect, kCells, kArtW, kArtH), "every cover cell sits inside the StyArt extent");
static_assert(all_apart(cell_rect, kCells), "no two cover cells overlap");
constexpr int kGlassW = 81, kGlassH = 96, kGlassGap = 2, kGlassTiles = 4,
              kGlassSheetH = kGlassTiles * (kGlassH + kGlassGap) - kGlassGap, kGlassShift = glass_px(380),
              kGlassRise = glass_px(128), kGlassMs = 620;
constexpr Rect glass_rect(int i)
{
    int y = i * (kGlassH + kGlassGap);
    return {0, y, kGlassW, y + kGlassH};
}

static_assert(all_inside(glass_rect, kGlassTiles, kGlassW, kGlassSheetH) && all_apart(glass_rect, kGlassTiles),
              "the ground's tiles lie apart in the StyGlass extent");
static_assert(all_inside(mark_rect, kMarks, kMarkW, kMarkH), "every rail glyph cell sits inside the StyMark extent");
static_assert(all_inside(digit_rect, kDigitCells, kMarkW, kMarkH),
              "every volume digit cell sits inside the StyMark extent");
static_assert(kDigitX >= kMarks * kMarkPitch, "the volume digits sit after the rail glyph cells");
static_assert(all_inside(letter_rect, kSectionCount, kMarkW, kMarkH) &&
                  letter_rect(0).x0 >= digit_rect(kDigitCells - 1).x1,
              "every scrub letter cell sits inside the StyMark extent, after the volume digits");
static_assert(all_inside(icon_rect, kIconCells, kMarkW, kMarkH) && all_apart(icon_rect, kIconCells) &&
                  icon_rect(kIconCells - 1).x1 <= kIconsX1 && kIconY >= kMarkSide &&
                  letter_rect(kSectionCount - 1).y1 <= kIconY,
              "every play menu icon cell sits inside the StyMark extent, apart, from x 0 to 560, under the glyph, "
              "digit and letter row");
static_assert(kOnSide >= kIconSide && kOnSide <= px_of(tok::rail_menuTile),
              "an on square holds its icon and fits its tile");
static_assert(all_inside(word_rect, kWordCells, kMarkW, kMarkH) && all_apart(word_rect, kWordCells) &&
                  word_rect(kWordCells - 1).x1 == kMarkW && word_rect(0).x0 >= kIconsX1 &&
                  word_rect(0).y0 >= digit_rect(0).y1 && word_rect(0).y0 >= letter_rect(kSectionCount - 1).y1,
              "the hold words' cells sit inside the StyMark extent from its right end, apart, past the play menu "
              "icons and under the glyph, digit and letter row");
static_assert(all_inside(home_word_rect, kMarkWords, kMarkW, kMarkH) && all_apart(home_word_rect, kMarkWords) &&
                  home_word_rect(0).x0 >= icon_rect(kIconCells - 1).x1 &&
                  home_word_rect(kHomeWords - 1).x1 <= word_rect(0).x0 && home_word_rect(0).y1 <= kPullY,
              "Home's two label cells sit in StyMark between the play menu icons and the hold words, above the pull's "
              "words, Music's one under the small icons");
static_assert(all_inside(hero_slot, kHeroSlots, kText2W, kText2H), "every hero slot sits inside the StyText2 extent");
static_assert(all_inside(form_slot, kFormSlots, kText2W, kText2H),
              "the toast, notice and hold slots sit inside the StyText2 extent");
static_assert(all_apart(form_slot, kFormSlots) && form_slot(0).y0 >= hero_slot(kHeroSlots - 1).y1,
              "the toast, notice and hold slots sit below the hero slots and apart");
static_assert(!board::kStyleUi ||
                  (kPressSlot.y1 == kText2H &&
                   kPressSlot.x1 - kPressSlot.x0 >= kPortraitW - 2 * px_of(tok::rail_contentX0)),
              "the press slot sits below the form slots, ends the StyText2 extent and holds a row's lines");
static_assert(all_inside(tab_slot, kTabSlots, kText2W, kText2H) && all_apart(tab_slot, kTabSlots) &&
                  tab_slot(0).x0 >= hero_slot(0).x1 && tab_slot(kTabSlots - 1).y1 <= form_slot(0).y0,
              "the volume tab's value slots sit inside the StyText2 extent, apart, right of the hero slots and above "
              "the form slots");
static_assert(!board::kStyleUi || (kSignSlot.x1 <= kText2W && kSignSlot.y1 <= form_slot(0).y0),
              "the sign in page's state word has its slot in StyText2, under the volume tab's value slots and above "
              "the form slots");
static_assert(!board::kStyleUi || col_slot(kColSlots - 1).y1 <= form_slot(0).y0,
              "the chosen EQ column's gain lines sit under the sign in word's slot and above the form slots");
static_assert(!board::kStyleUi || (kSignSide <= kSignNarrowX1 - px_of(tok::rail_contentX0) &&
                                   kSignY + kSignSide < px_of(tok::rail_signStepsTop) &&
                                   px_of(tok::rail_signStepsTop) + kSignLines * px_of(tok::rail_homeSubLine) <=
                                       kPortraitH - px_of(tok::rail_textPitch)),
              "the sign in card is whole in the narrow column too, above its steps, and they end above Cancel's row");
static_assert(tok::rail_dateText == tok::rail_volNumber,
              "the field editor's digits are the volume number's digit cells, one face and size");
static_assert(all_inside(np_slot, kNpSlots, kPortraitW, kNpSlots * kNpSlotH),
              "every Now Playing slot sits inside the StyT extent");
static_assert(!board::kStyleUi ||
                  (next_slot(0, 0).y0 >= text_slot(0).y1 &&
                   next_slot(kNpSlots - 1, kNextRows - 1).y1 <= kPortraitH &&
                   px_of(tok::rail_nextSubBaseline) - kNextDy == px_of(tok::rail_artSubBaseline) - kArtSlotDy &&
                   kNextDy >= 0 && px_of(tok::rail_nextEndBaseline) - kNextDy < kArtSlotH),
              "every Now Playing slot's row set sits in StyL's art slots, past the phone name's slot, the last on the "
              "header word's, which Now Playing has not, each row's lines on the art rows' baselines");
static_assert(!board::kStyleUi ||
                  (narrow_rows(1).y0 >= text_slot(0).y1 && narrow_rows(1).y1 <= kNpLinesTop &&
                   narrow_rows(0).y0 >= kNpLinesTop && narrow_rows(0).y1 <= kPortraitH && kNextFoot <= kPortraitH),
              "the narrow side's two rows regions lie apart, past the phone name's slot, the second above its block");
static_assert(!board::kStyleUi || (kPullNext.y0 >= text_slot(0).y1 && kPullNext.y1 <= kNpLinesTop),
              "the pull's narrow side holds its rows in one region above its block");
static_assert(px_of(tok::rail_glyphX1) - px_of(tok::rail_glyphX0) == kMarkSide, "a rail glyph cell is square");

enum class Screen : uint8_t {
    Home,
    Music,
    Albums,
    Artists,
    Songs,
    Genres,
    Folders,
    Playlists,
    Audiobooks,
    Album,
    Np,
    Shared,
    ArtistAlbums,
    GenreAlbums,
    Playlist,
    Queue,
    Search,
    Lyrics,
    View
};

inline constexpr Screen kHomeScreens[] = {Screen::Music, Screen::Playlists, Screen::Audiobooks};

enum class Move : uint8_t { Rest, Entering, Leaving };

struct Entry {
    Screen screen = Screen::Home;
    uint32_t item = kNone;
    uint64_t key = 0;
    PageId page = PageId::Hub;
    bool shared = false;
    Move move = Move::Rest;
    pos64 scroll = 0;
};

struct QueueRow {
    uint32_t key = 0, track = kNone, album = kNone;
    std::string title, artist;
    int64_t ms = 0;
    bool operator==(const QueueRow& o) const
    {
        return key == o.key && track == o.track && album == o.album && title == o.title && artist == o.artist &&
               ms == o.ms;
    }
};

struct QueueMark {
    uint64_t rev = 0;
    int n = 0, at = 0, next = -1;
    bool book = false, save = false, shuffle = false;
    uint32_t sets = 0;
    bool order(const QueueMark& o) const { return shuffle == o.shuffle && sets == o.sets; }
    bool operator==(const QueueMark& o) const
    {
        return rev == o.rev && n == o.n && at == o.at && next == o.next && book == o.book && save == o.save && order(o);
    }
};

struct QueueSet {
    QueueMark mark;
    int lo = 0;
    QueueRow head;
    std::vector<QueueRow> rows;
    bool same(const QueueSet& o) const
    {
        return mark.n == o.mark.n && mark.at == o.mark.at && mark.next == o.mark.next && mark.book == o.mark.book &&
               mark.order(o.mark) && lo == o.lo && head == o.head && rows == o.rows;
    }
};
constexpr int kQueueTiles = 8, kQueueCopy = 128;
constexpr uint32_t kQueueItem = 0;
constexpr uint64_t kQueueKey = 1;

struct Lib {
    std::shared_ptr<const Snapshot> snap;
    std::shared_ptr<const AlbumArtistList> artists;
    std::shared_ptr<const Folders> folders;
    std::shared_ptr<const PlaylistSet> lists;
    std::shared_ptr<const GenreList> genres;
    std::shared_ptr<const BookGrid> books;
    std::shared_ptr<const BookToc> toc;

    const ShelfBook* epub(uint32_t item) const { return books && books->shelf ? books->shelf->of(item) : nullptr; }
    const BookToc* toc_of(uint32_t item) const
    {
        const ShelfBook* b = epub(item);
        return b && toc && toc->key == b->key ? toc.get() : nullptr;
    }
    std::shared_ptr<const QueueSet> queue;
};

struct Found {
    std::string text, of;
    std::shared_ptr<const Snapshot> snap;
    std::shared_ptr<const SearchHits> hits;
    bool keys = false;
    bool operator==(const Found& o) const
    {
        return text == o.text && of == o.of && snap == o.snap && hits == o.hits && keys == o.keys;
    }
};

enum class FindAct : uint8_t { Open, Type, Clear, Shut };

struct NextRow {
    uint32_t track = kNone;
    std::string title, artist;
    int64_t offset = 0;
    bool timed = false;
    bool operator==(const NextRow& o) const
    {
        return track == o.track && title == o.title && artist == o.artist && offset == o.offset && timed == o.timed;
    }
};

struct LyrFeed {
    const Lyrics* text = nullptr;
    uint32_t rev = 0;
    Dir dir = Dir::Ltr;
    bool can = false, read = false, hidden = false, looks = false, playing = false, holds = false, finds = false;
    int32_t offset = 0;
    int64_t sung = 0;
};

struct Now {
    bool valid = false, due = false;
    uint32_t track = kNone, album = kNone, prev = kNone, next = kNone;
    std::string title, artist, album_title, count;
    NextRow ahead[kNextFed];
    int next_n = 0, heard_n = 0;
    int64_t pos_ms = 0, dur_ms = 0, at = 0;
    bool playing = false, seek = false, next_end = false, next_timed = false, seekable = false;
    int seek_key = -1, speed = 100;
    bool phone = false;
    std::string phone_name;
    uint64_t phone_key = 0, phone_song = 0;
    uint32_t phone_no = 0;
    const Image* phone_art = nullptr;
    bool other_song(const Now& o) const { return track != o.track || phone_song != o.phone_song; }
};

struct Status {
    std::string clock;
    int battery = -1;
    bool percent = false, charging = false;
    PowerSign power{};
};

enum class Thing : uint8_t { None, Album, Artist, Song, Folder, Genre, List, Book, Chapter, Station };

struct HomeArt {
    Thing thing = Thing::None;
    uint32_t id = kNone, art = kNone, album = kNone, top = kNone;
    uint64_t photo = 0;
    bool track() const { return thing == Thing::Song; }
    uint32_t pic() const { return thing == Thing::Artist && !photo ? art : id; }
    bool operator==(const HomeArt& o) const
    {
        return thing == o.thing && id == o.id && art == o.art && album == o.album && photo == o.photo;
    }
};

inline bool same_cell(const HomeArt& a, const HomeArt& b)
{
    return a.album != kNone || b.album != kNone ? a.album == b.album : a.thing == b.thing && a.id == b.id;
}

inline bool same_pic(const HomeArt& a, const HomeArt& b)
{
    return a.pic() == b.pic() && a.track() == b.track() && a.photo == b.photo;
}

using Songs = std::array<HomeArt, kHeardCells>;

inline int place_of(const Songs& s, const HomeArt& h)
{
    for (int i = 0; i < (int)s.size(); i++)
        if (same_cell(s[(size_t)i], h))
            return i;
    return -1;
}

struct Home {
    std::string music;
    Songs songs, pins, heard;
    bool lists = true, books = true, radio = false;
};
constexpr int kListsRow = 1, kBooksRow = 2, kRadioRow = 3;

struct Card {
    std::string picture, text, subtext;
};

enum class MenuRow : uint8_t { Shuffle, Repeat, Pin, Album, Library, Play, PageShuffle, Heart, Artist };
enum class MenuValue : uint8_t { None, On, Off, All, One, Dim };

struct Menu {
    int n = 0;
    MenuRow row[kMenuRows] = {};
    MenuValue value[kMenuRows] = {};
};

inline constexpr const char* kPullPair = "pair";
inline constexpr const char* kPullRx = "receiver";
inline constexpr const char* kPullYes = "yes";
inline constexpr const char* kPullNo = "no";
inline constexpr const char* kPullAnswer = "answer";
inline constexpr const char* kPullSearch = "search";
inline constexpr const char* kPullWay = "way";
inline constexpr const char* kPullForget = "forget";

enum class PullMode : uint8_t { List, Pair, Ask, Held };
enum class PullKind : uint8_t { Row, Small, Both, Head, Foot };

struct PullDev {
    std::string path, name, state;
    PullKind kind = PullKind::Row;
    bool taps = true, holds = false;
    bool operator==(const PullDev& o) const
    {
        return path == o.path && name == o.name && state == o.state && kind == o.kind && taps == o.taps &&
               holds == o.holds;
    }
};

struct PullHead {
    int percent = -1;
    bool wifi = false;
    std::string out, codec, net;
    bool same_out(const PullHead& o) const { return out == o.out && codec == o.codec; }
    bool same_net(const PullHead& o) const { return wifi == o.wifi && net == o.net; }
    bool operator==(const PullHead& o) const { return percent == o.percent && same_out(o) && same_net(o); }
};

struct PullMix {
    bool phone = false, music = false, hint = false;
    int pct[2] = {};
    std::string name;
};

struct PullFeed {
    PullHead head;
    PullMix mix;
    int n = 0;
    PullRow row[kPullRows] = {};
    bool on[kPullRows] = {};
    int sleep = -1, bright = -1, speed = 0, powers = 0;
    PowerRow power[kPowerRows] = {};
    bool sleep_end = false;
    std::vector<PullDev> dev;
    PullMode mode = PullMode::List;
    std::string head_word, line, keep;
    bool operator==(const PullFeed& o) const
    {
        return n == o.n && std::equal(row, row + n, o.row) && std::equal(on, on + n, o.on) && sleep == o.sleep &&
               bright == o.bright && speed == o.speed && sleep_end == o.sleep_end && powers == o.powers &&
               std::equal(power, power + powers, o.power);
    }
};

constexpr int kSharedRows = 32;

struct SharedRows {
    PageId page = PageId::Hub;
    int n = 0;
    Rect band[kSharedRows], value[kSharedRows], ink[kSharedRows];
};

struct BandRows {
    PageId page = PageId::Hub;
    int n = 0;
    uint32_t ver = 0;
    Rect band[kSharedRows];
};

struct BookPlace {
    uint32_t album = kNone, track = kNone, chapter = 0, ms = 0;
    bool operator==(const BookPlace& o) const
    {
        return album == o.album && track == o.track && chapter == o.chapter && ms == o.ms;
    }
};

struct SetRow {
    enum Part : uint8_t { Whole, Lead, Tail };
    std::string title, value, svc;
    int key = 0;
    bool acts = false, title_given = false, value_given = false, value_cut = false, line = false, opens = false;
    int verb = -1;
    bool toggle = false;
    int pos = -1, n = 0, zero = 0, base = 0;
    bool picks = false, fact = false;
    std::string room, pair;
    Part part = Whole;
    bool under = false, now = false, folds = false;
    int value_keep = 0;
    bool operator==(const SetRow& o) const
    {
        return title == o.title && value == o.value && svc == o.svc && key == o.key && acts == o.acts &&
               title_given == o.title_given && value_given == o.value_given && value_cut == o.value_cut &&
               line == o.line && opens == o.opens && verb == o.verb && toggle == o.toggle && pos == o.pos &&
               n == o.n && zero == o.zero && picks == o.picks && fact == o.fact && part == o.part &&
               pair == o.pair && under == o.under && value_keep == o.value_keep && now == o.now && folds == o.folds;
    }
};

uint64_t row_id(const SetRow& r);

struct DevTile {
    std::string path, name, state, song, artist;
    bool on = false, played = false;
    std::vector<std::string> verbs;
    bool operator==(const DevTile& o) const
    {
        return path == o.path && name == o.name && state == o.state && on == o.on && played == o.played &&
               song == o.song && artist == o.artist && verbs == o.verbs;
    }
};
constexpr int kMenuNoX = 352, kMenuHalf = kMenuNoX - px_of(tok::rail_contentX0) + px_of(tok::rail_focusX);
constexpr int kDevSubs = 3, kDevSongSlot = 3, kDevVerbSlot = 4;
constexpr int kDevTiles = 10, kDevSlot = kTextSlots - 2 * kDevTiles, kDevHot = 2, kDevKey = -20;
constexpr int kDevLow = px_of(tok::rail_textPitch), kDevHigh = 168, kDevGap = 16, kDevIn = 24;
constexpr const char* kDevIdle = "Not connected";
static_assert(!board::kStyleUi || kDevVerbSlot < kDevSlot, "a device tile's song and verbs keep lines of their own");
constexpr Rect dev_hot_rect(int i, bool thin)
{
    int y = np_slot(i).y1 - (thin ? 2 : 4) * kTextSlotH;
    return {0, y, kPortraitW, y + 2 * kTextSlotH};
}
constexpr Rect dev_hot_rows(int i) { return {0, dev_hot_rect(i, false).y0, kPortraitW, np_slot(i).y1}; }
constexpr int kLyrTimeBase = 364;
constexpr int kTAreas = kNpSlots + kDevHot, kTHot = kNpSlots, kTLyr = kTAreas + 1;
static_assert(kTAreas <= DamageLog::kParts, "every owner of StyT rows has its own part of a change");
static_assert(!board::kStyleUi || dev_hot_rows(0).y0 >= np_words(0).y1,
              "a filled device tile's words stand past the StyT rows of a track's lines");
static_assert(!board::kStyleUi || (kDevHot <= kNpSlots && kNpLinesTop + kNpSlotH - 4 * kTextSlotH >= kNextTop),
              "a filled device tile's words stand under a track's lines in StyT, once per page width");

struct SetModel {
    std::vector<int> pivots;
    std::vector<std::string> words, states;
    std::vector<std::vector<SetRow>> rows;
    std::vector<DevTile> tiles;
    uint32_t gen = 0;
    std::string title, count, svc, name;
    int key = 0, counted = -1, fill = -1;
    bool busy = false, count_given = false;
    uint32_t sheet = 0;
    int64_t start = 0;
    bool same(const SetModel& o) const
    {
        return pivots == o.pivots && words == o.words && states == o.states && rows == o.rows &&
               title == o.title && count == o.count && tiles == o.tiles && svc == o.svc &&
               name == o.name && key == o.key && counted == o.counted && fill == o.fill && busy == o.busy &&
               count_given == o.count_given && sheet == o.sheet && start == o.start;
    }
};

constexpr int kRowVerb = -2, kRowLine = -3, kRowHead = -4, kViewKey = 1 << 20, kWifiKey = 1 << 19;
constexpr int kDacLeaveKey = 3;
constexpr int kSetBlock = 88, kSetReach = 264, kSetStub = px_of(tok::rail_eqGap), kSetWide = 16,
              kSetHeadH = px_of(tok::rail_recentDrop);
constexpr int kTwoLine = 42, kTwoLead = 70, kTwoTail = px_of(tok::rail_textPitch) + kTwoLine - kTwoLead,
              kTwoDy = kTextSlotDy + kTwoLine - kTwoLead, kTwoPress = 8;
constexpr int kTurnWords = 3;
constexpr Rect turn_cell(int i)
{
    int w = (kPressSlot.x1 - kPressSlot.x0) / kTurnWords, x = kPressSlot.x0 + i * w;
    return {x, kPressSlot.y0, x + w, kPressSlot.y0 + kTextSlotH};
}
constexpr int kSetHeadDy = kTextSlotDy - px_of(tok::rail_textBaseline) + px_of(tok::rail_recentLabelDrop);
static_assert(!board::kStyleUi || (kSetHeadDy >= 0 && kSetHeadDy + kTextSlotH <= kSetHeadH),
              "a Settings section's name keeps its slot inside its head");
constexpr int kFactLine = 40, kFactRowH = px_of(tok::rail_textBaseline) + 8,
              kFactDy = kTextSlotDy + kFactLine - kFactRowH, kFactLines = 5, kFactAbove = 2;
static_assert(!board::kStyleUi || (kScreen.y1 - px_of(tok::rail_textTop)) * (kFactLines + 1) <
                                      (kTextSlots - kFactAbove) * (2 * kFactRowH + (kFactLines - 1) * kFactLine),
              "a page of wrapped facts shows no more rows than the row ring holds");
constexpr uint32_t kRxEqPivot = 1, kRxFindPivot = 3;
inline constexpr PageId kListPages[] = {PageId::Wifi, PageId::Web, PageId::CompanionPair, PageId::Rescan,
                                        PageId::Eq,   PageId::Bt,  PageId::System,        PageId::Stats,
                                        PageId::Sync, PageId::UsbDac, PageId::Radio};
constexpr int kListPageCount = 11;
static_assert(std::size(kListPages) == kListPageCount, "each list page has its own model");

constexpr int page_slot(PageId id)
{
    for (int i = 0; i < kListPageCount; i++)
        if (kListPages[i] == id)
            return i;
    return -1;
}

struct EqColumn {
    std::string freq, gain;
    int gain10 = 0;
    bool operator==(const EqColumn& o) const { return freq == o.freq && gain == o.gain && gain10 == o.gain10; }
};

struct ColModel {
    uint32_t gen = 0;
    int pick = -1, gain_min = 0, gain_max = 0;
    bool drag = false;
    std::vector<EqColumn> cols;
    bool same(const ColModel& o) const
    {
        return pick == o.pick && gain_min == o.gain_min && gain_max == o.gain_max && drag == o.drag && cols == o.cols;
    }
};

constexpr int kColPre = -2;

constexpr int kCurveN = 313, kCurveUnit = 10000, kCurveTiles = 4, kCurveGraph = 99, kCurveTile = 100,
              kCurveKey = -9001;
constexpr int kCurveMax = 12, kCurveLow = -12, kCurveDeep = -24;

enum class CurveField : uint8_t { Type, Freq, Gain, Q };

struct CurveBand {
    int u = 0, y100 = 0, gain10 = 0;
    std::string word[kCurveTiles];
    bool operator==(const CurveBand& o) const
    {
        return u == o.u && y100 == o.y100 && gain10 == o.gain10 && std::equal(word, word + kCurveTiles, o.word);
    }
};

struct CurveModel {
    uint32_t gen = 0;
    bool on = false, heard = false;
    int band = -1, edit = 0, pre10 = 0;
    std::string names[kCurveTiles];
    std::vector<CurveBand> bands;
    std::array<int16_t, kCurveN> sum{}, own{};
    bool same(const CurveModel& o) const
    {
        return on == o.on && heard == o.heard && band == o.band && edit == o.edit && pre10 == o.pre10 &&
               bands == o.bands && sum == o.sum && own == o.own && std::equal(names, names + kCurveTiles, o.names);
    }
};

struct ColAct {
    int col = -1, gain10 = 0;
    bool drag = false, lift = false, first = false;
    int u = 0;
};

struct View {
    uint32_t seq = 0;
    bool open = false, closing = false, title_given = false, sub_given = false;
    int64_t start = 0;
    std::string title, svc, code;
    std::vector<std::string> words, values, parts, subs, notes;
    std::vector<bool> lines, given, value_given, note_gaps, changed, off;
    std::vector<int> part_item;
    int lead = 0, mark = -1, key = 0, fields = 0, field_row = 0, edit = -1, level = 0, ask = -1, pin = 0, aim = -1, bar = -1;
    bool kb = false, fold = false, pick = false, rail = false, steps = false, scale = false, typed = false,
         acts = false, choice = false, page_name = false, form = false;
    std::vector<SetRow> sets;
    std::vector<int> tops;
    std::vector<bool> tight;
    uint32_t under = 0, after = 0;
    int from = -1;
    bool facts = false;
};

struct KeysFeed {
    uint32_t ver = 0;
    int top = 0, pick = -1, rows[4] = {};
    bool joined[4] = {};
    Rect press[4];
    bool ready = false, moving = false, fan = false, fades = false;
    bool operator==(const KeysFeed& o) const
    {
        return ver == o.ver && top == o.top && ready == o.ready && moving == o.moving && fan == o.fan &&
               pick == o.pick;
    }
};

using KeysDraw = std::function<void(Frame&, uint16_t, Rect, int, int, bool)>;

struct SignModel {
    uint32_t gen = 0;
    int state = 0, key = 0;
    std::string title, word, address, hint, svc;
    std::vector<std::string> codes;
    bool title_given = false, hint_given = false, pending = false, code = false, acts = false, cancel = false,
         secret = false;
    QrGrid qr;
    std::vector<std::string> parts, steps[2];
    bool same(const SignModel& o) const
    {
        return state == o.state && key == o.key && title == o.title && address == o.address && hint == o.hint &&
               svc == o.svc && codes == o.codes && title_given == o.title_given && hint_given == o.hint_given &&
               pending == o.pending && code == o.code && acts == o.acts && cancel == o.cancel;
    }
};

struct Bar {
    int key = 0, pos = 0, n = 0;
    bool on = false;
    std::string low;
};

struct Answer {
    uint32_t seq = 0;
    int row = -1;
    std::string text;
    int ask = -1;
};

struct SetPress {
    int key = 0;
    std::string svc;
    int line = 0;
};

constexpr int kKeyFadeMs = ms_of(tok::rail_keyFade);

struct KeyLab {
    double l = 0, a = 0, b = 0;
};

bool key_pick(const Image& img, KeyLab& out);
Roles key_fit(const KeyLab& pick, ColorScheme c, bool black);
uint32_t key_mix(uint32_t from, uint32_t to, fx t);
std::string cased(const std::string& s);
std::string offset_shown(int32_t ms);
std::string_view name_shown(std::string_view s);
std::string text_shown(const std::string& s, bool given);
uint32_t key_hex(const KeyLab& p);
double key_contrast(uint32_t a, uint32_t b);
uint32_t key_ink(uint32_t from, uint32_t to, fx t, uint32_t ground);

enum class Act : uint8_t {
    None,
    Ctl,
    Play,
    Read,
    Left,
    Settings,
    Radio,
    Home,
    Menu,
    Back,
    Answer,
    Press,
    Accept,
    Verb,
    Seek,
    Next,
    Queue,
    Pull,
    PullRow,
    PullStep,
    Sign,
    Type,
    Column,
    Find,
    Offset
};
enum class Band : uint8_t { None, Pending, Swipe, Page };
enum class Hit : uint8_t {
    None,
    Item,
    Hero,
    Recent,
    Row,
    Header,
    Menu,
    Field,
    Verb,
    Next,
    Column,
    Tile,
    Pin,
    Choice,
    Heard,
    Device,
    Nine
};

constexpr bool home_cover(Hit h) { return h == Hit::Recent || h == Hit::Pin || h == Hit::Heard; }

struct Target {
    Hit hit = Hit::None;
    int n = -1;
    uint32_t song = kNone;
    HomeArt art{};
};

enum class DevDid : uint8_t { None, Down, Tap, Hold, Drag };
enum class DevZone : uint8_t {
    None,
    Page,
    Scroll,
    Shared,
    Keys,
    ChoiceRail,
    PullTile,
    PullBar,
    PullRow,
    PullCard,
    PullOut,
    PullDrag,
    PullBand,
    Ask,
    AskOut,
    Tab,
    Value,
    Pre,
    Seek,
    Letters,
    Map,
    Left,
    Right,
    Low,
    Lock,
    Out
};

#if FD_DEVCTL
struct DevSpot {
    DevZone zone = DevZone::None;
    Hit hit = Hit::None;
    int n = -1, sheet = -1, x = 0, y = 0;
    uint64_t key = 0;
    Rect rect, whole;
    uint16_t cls = 0;
    bool press = false, turns = false, cut = false, off = false, under = false;
};

struct DevTook {
    uint32_t n = 0;
    DevDid did = DevDid::None;
    DevZone by = DevZone::None;
    DevSpot spot;
    int64_t at = -1;
};

using DevSee = std::function<void(const DevSpot&)>;
#endif

enum class Verb : uint8_t { Play, Next, Add, Shuffle, Over, Album, Artist, Pin, Unpin, Heart, Remove, Up, Down, More };
constexpr int kVerbRows = 5, kVerbLines = 2, kVerbY = kMarkH - kVerbLines * kTextSlotH;
constexpr uint16_t kOpVerbs = 32;
static_assert(kVerbY >= kIconY + kOnSide && kVerbY >= word_rect(0).y1,
              "the action icons' two rows sit in StyMark under the icon and word row");
static_assert(kPullY >= word_rect(0).y1 && kPullY >= kIconY + kOnSide && kPullMarkY1 <= kVerbY &&
                  kPullMarkY1 - kPullY == 104,
              "the pull's three word rows sit in StyMark under the icon and word row and above the action icons, "
              "kMarkH grown by their 104 px");
static_assert(all_inside(number_rect, kDigitCells, kMarkW, kMarkH) && all_apart(number_rect, kDigitCells) &&
                  number_rect(0).y0 >= kPullMarkY1 && number_rect(0).y1 <= kVerbY,
              "the open rail's volume digits sit in StyMark in one row under the pull's word rows and above the action "
              "word rows");
static_assert(all_inside(time_rect, kTimeCells, kMarkW, kMarkH) && all_apart(time_rect, kTimeCells) &&
                  time_rect(0).x0 >= number_rect(kDigitCells - 1).x1 && time_rect(0).y1 <= kVerbY &&
                  tok::rail_npTime == tok::rail_homeTime &&
                  (!board::kStyleUi || px_of(tok::rail_npTime) <= kTimePairBase),
              "a running time's digits and slash sit in StyMark right of the open rail's volume digits, each "
              "digit with its colon at the end of the pull's state row, one size for Now Playing's and Home's times");
static_assert(!board::kStyleUi || (kBatteryCell.y1 <= kPullY && power_cell(true).x1 <= word_rect(0).x0 &&
                                   kBatteryCell.y0 >= home_word_rect(0).y1),
              "the quick menu's battery sits in StyMark under Home's labels, above the pull's words");
static_assert(kNumberY + kPullWordH <= kVerbY && time_rect(kTimeSlash).x1 < kMarkW,
              "the power set's last words sit in StyMark right of a running time's cells, above the action icons");

constexpr int kCtlPlay = 0, kCtlShuffle = 1, kCtlNext = 2, kCtlAdd = 3, kCtlMore = 4, kCtls = 5, kCtlPause = 5,
              kCtlUp = 6, kCtlDown = 7, kCtlRemove = 8, kCtlHeart = 9, kCtlHearted = 10, kCtlCells = 11, kCtlSide = 32,
              kCtlHeartSide = 38, kCtlH = px_of(tok::rail_textPitch), kCtlX = kMarkW - kCtlCells * kCtlSide,
              kCtlY = kVerbY + (kVerbLines - 1) * kTextSlotH;

constexpr Rect ctl_rect(int i) { return square(kCtlX + i * kCtlSide, kCtlY + (kTextSlotH - kCtlSide) / 2, kCtlSide); }

constexpr int kQueueShuffle = 0, kQueueSave = 1, kQueueClear = 2, kQueueCtls = 3;
constexpr int kQueueWay = kNextTop - px_of(tok::rail_trackTop) - kCtlH;
constexpr int kSignSave = 0, kSignClear = 1, kSignCells = 2;
constexpr Rect sign_rect(int i)
{
    return square(kMarkW - (kSignCells - i) * kCtlSide, kVerbY + (kTextSlotH - kCtlSide) / 2, kCtlSide);
}
static_assert(!board::kStyleUi || (all_inside(sign_rect, kSignCells, kMarkW, kMarkH) && sign_rect(0).y1 <= kCtlY),
              "the queue page's own two signs sit in StyMark over the last cells of the actions' icons");

constexpr int kSpeedX = 160;
constexpr Rect kHeartOff = square(0, kVerbY, kIconSide), kHeartOn = square(kIconSide, kVerbY, kOnSide);
constexpr Rect kSpeedCells{kSpeedX, kVerbY, kCtlX, kVerbY + kPullWordH + kPullStateH};
static_assert(kHeartOn.x1 <= kSpeedX && kSpeedCells.y1 <= kMarkH && kHeartOn.y1 <= kMarkH,
              "the hearts and the quick menu's speeds sit in StyMark left of the action icons");

constexpr int kMarkParts = 24;
constexpr Rect mark_part(int i)
{
    constexpr Rect kPart[] = {
        {mark_rect(0).x0, 0, mark_rect(kMarks - 1).x1, kMarkSide},
        {digit_rect(0).x0, 0, digit_rect(kDigitCells - 1).x1, kDigitH},
        {kLetterX, 0, kLetterX + kLetterRow * kLetterSide, letter_rect(kSectionCount - 1).y1},
        {0, kIconY, kIconOne * kIconSide, kIconY + kIconSide},
        {icon_rect(kIconOne).x0, kIconY, icon_rect(kIconCells - 1).x1, kIconY + kOnSide},
        {home_word_rect(0).x0, kIconY, home_word_rect(kHomeWords - 1).x1, kIconY + kHomeWordH},
        home_word_rect(kHomePlayed),
        kBatteryCell,
        power_cell(false),
        power_cell(true),
        {word_rect(0).x0, kIconY, kMarkW, kIconY + kDigitH},
        {0, kPullY, kMarkW, kPullY + kPullWordH},
        {0, kPullStateY, time_rect(kTimePairs).x0, kPullStateY + kPullStateH},
        {time_rect(kTimePairs).x0, kPullStateY, kMarkW, kPullStateY + kPullStateH},
        {0, kPullPctY, kMarkW, kPullPctY + kPullPctH},
        {0, kNumberY, number_rect(kDigitCells - 1).x1, kNumberY + kNumberH},
        {time_rect(0).x0, kNumberY, time_rect(kTimeSlash).x1, kNumberY + kTimeH},
        {time_rect(kTimeSlash).x1, kNumberY, kMarkW, kNumberY + kPullWordH},
        {kCtlX, kCtlY, kMarkW, kMarkH},
        {sign_rect(0).x0, kVerbY, kMarkW, kCtlY},
        kHeartOff,
        kHeartOn,
        kPersonCell,
        kSpeedCells,
    };
    static_assert(sizeof kPart / sizeof kPart[0] == (size_t)kMarkParts, "every part of StyMark is listed");
    return kPart[i];
}
static_assert(!board::kStyleUi || (all_inside(mark_part, kMarkParts, kMarkW, kMarkH) &&
                                   all_apart(mark_part, kMarkParts)),
              "StyMark's parts lie apart: the rail glyphs, the volume digits, the scrub letters, the play menu's "
              "icons and on squares, Home's labels, the quick menu's battery and its signs, the hold words, its words "
              "with the power set's first ones, its states, the running values' digits, a time's digits with their colon, its "
              "brightness steps, the open rail's digits, the running times, the power set's last words, the "
              "icons of a page's and a row's actions, the queue page's own two and the play menu's artist sign");
static_assert(!board::kStyleUi || px_of(tok::rail_menuNumber) <= kNumberW,
              "an open rail volume digit's cell is as wide as its size");

struct Verbs {
    Screen screen = Screen::Home;
    Thing thing = Thing::None;
    uint32_t id = kNone, item = kNone;
    Target held;
    Lib lib;
    Rect drawn;
    int side = -1;
    pos64 scroll = 0;
    int n = 0;
    Verb verb[kVerbRows] = {};
    bool pins = false, pinned = false, heart = false;
    std::string svc;
};

struct SetRef {
    Thing thing = Thing::None;
    uint64_t key = 0;
    bool operator==(const SetRef& o) const { return thing == o.thing && key == o.key; }
};

struct CtlFeed {
    SetRef from;
    bool library = false, shuffle = false, playing = false;
    int row = -1;
    bool operator==(const CtlFeed& o) const
    {
        return from == o.from && library == o.library && shuffle == o.shuffle && playing == o.playing && row == o.row;
    }
};

struct PlayAsk {
    Screen screen = Screen::Home;
    uint32_t item = kNone, row = 0;
    bool shuffle = false;
    Thing thing = Thing::None;
    uint32_t id = kNone;
    bool pin = false, heard = false;
};

class Style {
public:
    Style(Fonts& fonts, TileCache& tiles);
    ~Style();
    Style(const Style&) = delete;
    Style& operator=(const Style&) = delete;
    bool on() const { return style_ != UiStyle::Base; }
    void choose(UiStyle s, ColorScheme c, bool black);
    bool make_ahead();
    void screen_out(uint32_t ground, int64_t now);
    void screen_in(uint32_t ground, int64_t now);
    bool out_done(int64_t now) const { return move_.kind == Kind::Out && now >= move_.end; }
    bool out_on() const { return move_.kind == Kind::Out; }
    int64_t in_at() const { return move_.kind == Kind::In ? move_.at : -1; }
    std::vector<uint32_t> artist_tracks(uint32_t row, uint32_t& start) const;
    const std::string& in_held() const { return in_by_; }
    void land(int64_t now);
    void set_scheme(ColorScheme c, bool black);
    void set_dynamic(bool on);
    void set_kasumi(bool on) { kasumi_ = on; }
    void set_ground_gpu(bool on) { ground_gpu_ = on; }
    void set_ground_made(std::function<bool(bool two)> made) { ground_made_ = std::move(made); }
    bool glass_wanted() const { return board::kStyleUi && on() && kasumi_ && black_ && ground_gpu_ && !dark_; }
    bool glass_on() const { return black_ && glass_.shown >= 0 && (glass_.level > 0 || glass_.level_at >= 0); }
    ColorScheme scheme() const { return scheme_; }
    bool black() const { return black_; }
    uint32_t ground() const { return roles_.dark; }
    void set_lib(const Lib& l)
    {
        if (l.snap != lib_.snap) {
            lib_gen_++;
            recent_end();
            pins_end();
            down_t_ = Target{};
            down_id_ = down_hit_ ? ~0ull : 0;
            home_src_ = HomeArt{};
            for (Cell& c : cells_)
                c.failed = c.bare = false;
            for (int c = kCellRecent; c < kCellPool; c++)
                if (!cells_[c].card)
                    cells_[c] = Cell{};
            for (int c = kCellNext; c < kCells; c++)
                cells_[c] = Cell{};
        }
        std::shared_ptr<const QueueSet> queue = std::move(lib_.queue);
        lib_ = l;
        lib_.queue = std::move(queue);
    }
    void set_dark(bool on, int64_t now)
    {
        lit_at_ = on ? -1 : dark_ ? now : lit_at_;
        if (on != dark_) {
            woke_at_ = on ? -1 : now;
            seen_at_ = on ? -1 : seen_at_;
            first_ = !on;
            art_owed_ = true;
        }
        if (dark_ && !on && wt_.on)
            wait_again(now);
        dark_ = on;
    }
    void set_light(int64_t at) { seen_at_ = at; }
    void set_status(const Status& s) { status_ = s; }
    void set_scan(bool on) { scan_ = on; }
    void set_home(const Home& h) { home_ = h; }
    void set_now(const Now& n) { now_ = n; }
    void set_after(const Now& n) { after_ = n; }
    void set_card(const Card& c) { card_ = c; }
    void set_menu(const Menu& m) { menu_ = m; }
    void set_ctl(const CtlFeed& c);
    int ctl_act() const { return ctl_act_; }
    int ctl_lit() const { return ctl_lit(sides_[front_]); }
    void set_queue(const QueueMark& q);
    void set_queue_read(std::function<std::shared_ptr<const QueueSet>(int, int)> f) { queue_read_ = std::move(f); }
    const QueueSet* queue_held() const;
    const QueueRow& queue_tap() const { return queue_tap_; }
    pos64 queue_rest() const { return queue_open(queue_); }
    void set_shared(const SharedRows& s);
    void set_books(std::vector<BookPlace> b);
    void set_pages(std::shared_ptr<const TocPages> p);
    bool books_held() const;
    bool bands_owed() const;
    void set_settings(const SetModel& m) { feed_page(PageId::Settings, m); }
    void feed_page(PageId id, const SetModel& m);
    bool rows_held(PageId id) const;
    void keep_press(bool on, int64_t now);
    void lift_press(int64_t now)
    {
        if (dip_.side >= 0 && dip_.out < 0) {
            Target t = dip_.t;
            dip_end(now);
            if (t.hit == Hit::Row || t.hit == Hit::Item || t.hit == Hit::Next)
                press_start(t.n, now);
        }
        if (press_.wait >= 0)
            press_start(press_.wait, now);
        if (press_.row >= 0 && press_.out < 0 && press_.lift < 0) {
            press_.at = std::min(press_.at, now);
            press_.lift = now;
        }
    }
    bool take_sheet_due() { return std::exchange(sheet_late_, false); }
    bool take_find() { return std::exchange(lyr_find_, false); }
    void lyrics_come(int64_t now)
    {
        lyr_look_ = now;
        lyr_sure_ = true;
    }
    void set_view(const View& v);
    void set_bar(const Bar& b) { bar_ = b; }
    void set_found(std::shared_ptr<const Found> f)
    {
        if (f == find_)
            return;
        find_ = std::move(f);
        seq_++;
    }
    bool finds() const
    {
        return std::any_of(stack_.begin(), stack_.end(), [](const Entry& e) { return e.screen == Screen::Search; });
    }
    FindAct find_act() const { return find_act_; }
    bool find_tops() const { return page() == Screen::Search && top_move() != Move::Leaving; }
    bool find_rests() const { return find_tops() && !busy() && search_side(sides_[front_]); }
    bool take_find_shut() { return std::exchange(find_shut_, false); }
    static bool find_row(int row);
    std::vector<uint32_t> find_tracks(uint32_t row, uint32_t& start) const;
    void set_sign(const SignModel& m);
    void set_cols(const ColModel& m);
    void set_curve(const CurveModel& m);
    const ColAct& col_act() const { return col_act_; }
    void aim(int key, const std::string& svc, int64_t now);
    bool rail_fits(const View& v) const;
    bool valuing() const { return pr_.on && pr_.ask && qu_.value; }
    bool value_key(int key, int64_t now);
    bool value_took(int key) { return std::exchange(value_keys_, value_keys_ & ~skip_bit(key)) & skip_bit(key); }
    void key_fresh(int key)
    {
        value_took(key);
        menu_took(key);
    }
    bool value_vol(int up, int64_t now);
    int value_live() const;
    bool value_typed(int x, int y) const;
    void value_play(int64_t now);
    bool value_close(int64_t now);
    bool lyric_close(int64_t now);
    bool value_due(int64_t now) const;
    bool value_same() const
    {
        return (qu_.quiet || qu_.pick < 0) && (!value_marked() || qu_.to + qu_.v.lead == qu_.v.mark);
    }
    Answer value_answer() const
    {
        int item = qu_.v.lead + qu_.to, lead = view_.open && view_.seq == qu_.seq ? view_.lead : qu_.v.lead;
        return {qu_.seq, lead + qu_.to, item < (int)qu_.v.words.size() ? qu_.v.words[(size_t)item] : std::string(), -1};
    }
    Rect value_number() const;
    bool bar_due(int64_t now) const;
    bool pre_follow(int64_t now);
    bool sign_cancel() const { return sign_cancel_; }
    bool sign_clear(int64_t now) const
    {
        return !busy() && !viewing() && !menu_up(now) && narrow_ < 0 && !sides_[front_].narrow;
    }
    Rect sign_secret() const;
    void set_keys(const KeysFeed& k)
    {
        seq_ += !(k == keys_) || k.moving || k.fades;
        keys_ = k;
    }
    void set_keys_draw(const FrameSources* s, KeysDraw d)
    {
        keys_src_ = s;
        keys_draw_ = std::move(d);
    }
    void kb_dress(KbDress& d, int& keys, bool hint) const;
    bool keys_up() const
    {
        return kb_.on || (view_.open && view_.kb) || (viewing() && vshow_.kb) || find_keys() || kb_side(sides_[0]) ||
               kb_side(sides_[1]);
    }
    bool keys_rest(int64_t now) const
    {
        const Side& sd = sides_[front_];
        return (viewing() ? vshow_.kb && vent_.move == Move::Rest : search_side(sd)) && !busy() && kb_side(sd) &&
               kb_.in && !kb_moving(now);
    }
    bool keys_at(int x, int y) const
    {
        return y >= keys_.top && x >= kScreen.x0 && x < px_of(tok::rail_x0);
    }
    void rush(int64_t now) { rush_at_ = rush_at_ < 0 && busy() ? now : rush_at_; }
    int keys_drawn() const { return std::max(kb_built_, kb_posted_); }
    Rect code_secret() const;
    bool bar_typed(int x, int y) const;
    int set_key_at(int x, int y) const;
    int view_item_at(int x, int y) const;
    int row_of(int key) const { return key_row(sides_[front_], key); }
    int verb_at(int i) const
    {
        const std::vector<SetRow>* r = rows_at(sides_[front_]);
        for (int k = 0; r && i >= 0 && k < (int)r->size(); k++)
            if ((*r)[(size_t)k].verb == i)
                return k;
        return -1;
    }
    int view_at(int item) const { return view_row(sides_[front_], item); }
    Rect quest_rect(int item) const;
    Rect map_spot(int key) const;
    int set_place(int key) const;
    bool take_held_set(SetPress& out)
    {
        if (!std::exchange(held_set_on_, false))
            return false;
        out = held_set_;
        return true;
    }
    bool viewing() const { return vent_.screen == Screen::View; }
    bool view_pulls() const { return viewing() ? vent_.move == Move::Rest && !vshow_.kb : !kb_find_; }
    uint32_t take_view_in() { return std::exchange(view_in_, 0u); }
    uint32_t take_view_out() { return std::exchange(view_out_, 0u); }
    const Answer& answer() const { return answer_; }
    const SetPress& set_press() const { return set_press_; }
    bool back_head() const { return back_head_; }
    int act_row() const { return act_row_; }
    void rise_row(int row);
    const Now& now() const { return now_; }
    void art_ready()
    {
        art_owed_ = true;
        for (Cell& c : cells_)
            c.bare = false;
    }
    void art_wake(int64_t now);
    void set_shown(bool shown, int64_t)
    {
        up_ = shown;
        drawn_ = shown && !lk_.on;
        posted_ = posted_ && shown;
        if (!shown) {
            tab_drop();
            pull_drop();
            if (form_.kind != Form::Menu && form_next_.kind != Form::Menu)
                narrow_drop();
        }
    }
    void set_lock(bool on, const std::string& clock, const std::string& date, int64_t now);
    void lock_touch(const Event& e, int64_t now);
    void lock_open();
    bool locked() const { return lk_.on; }
    bool lock_moves() const { return lk_.on && (lk_.hold || lk_.at >= 0 || lk_.d > 0); }
    bool lock_goes() const { return lk_.on && (lk_.due || lk_.gone); }
    bool take_unlocked() { return std::exchange(unlocked_, false); }
    void prepare(int64_t now);
    void prepare_cut(int64_t now);
    bool unready() const { return busy() || pl_owed_; }
#ifndef FD_ALSA
    bool side_next(uint16_t id) const
    {
        return busy() && (id == kStyP0 + move_.to || id == kStyL0 + move_.to);
    }
#endif
    void ops(Frame& f, uint16_t first, int64_t now, bool live) const;
    void glass(Frame& f, uint16_t first, uint16_t ground, int64_t now) const;
    const FrameSources& src() const { return src_; }
    void set_whole(std::function<bool(uint16_t, uint32_t)> w) { whole_ = std::move(w); }
    void set_held(std::function<uint32_t(uint16_t, uint32_t)> h) { held_ = std::move(h); }
    void set_copied(std::function<bool(uint16_t, Rect)> c) { copied_ = std::move(c); }
    void set_copy_rows(std::function<int(uint16_t)> n) { copy_rows_ = std::move(n); }
    void set_copy_ask(std::function<bool(uint16_t, uint32_t, Rect)> a) { copy_ask_ = std::move(a); }
    void set_near(std::function<bool(uint16_t, uint32_t, bool)> n) { near_ = std::move(n); }
    void set_keys_near(std::function<bool()> n) { keys_near_ = std::move(n); }
    bool keys_come() const
    {
        return keys_.ready && ((busy() && !wipes() && kb_side(sides_[move_.to])) || (kb_.on && kb_.in && kb_.at < 0));
    }
    void set_even(std::function<bool(uint16_t, uint32_t)> e) { even_ = std::move(e); }
    bool covers_left() const { return !left_box().empty(); }
    bool covers_next() const;
    void set_page_paint(std::function<void(Canvas&, PageId, int)> p) { page_paint_ = std::move(p); }
    void bump_page();
    int rest_ids(uint16_t* out) const;
    int move_ids(uint16_t* out) const;
    int drag_ids(uint16_t* out) const;
    int copies(uint16_t* out, int cap) const;
    bool swipe_waits() const { return sw_.on && sw_.goal >= 0 && !sw_.seen; }
    bool swipe_leads(int64_t now) const { return swipe_waits() && !sw_.tried && runs(move_.asked, now, kSwipeLead); }
    bool in_sweep() const { return sweeps(); }
    bool sweep_due(int64_t now) const
    {
        bool fresh = due() && seq_ != tried_seq_;
        return swipe_waits() ? fresh || swipe_eases(now) : fresh && scrub_on_ && rows_wait(now);
    }
    bool swipe_eases(int64_t now) const;
    void tried()
    {
        sw_.tried = true;
        tried_seq_ = seq_;
    }
    bool page_waits() const
    {
        return busy() ? (sw_.on ? swipe_waits() : move_.at < 0) : (tm_.to >= 0 && tm_.at < 0) || part_waits();
    }
    bool part_waits() const;
    bool rows_wait(int64_t now) const;
    bool copies_wait() const { return copies_at_ >= 0 && copies_at_ == frame_now_; }
    bool scrub_waits(int64_t now);
    void glyphs_ask();
    bool scrub_turn();
    bool covers_wait() const;
    bool wait_ids(uint16_t* out, int& n) const;
    bool keys_wait() const { return kb_.on && kb_.at < 0; }
    bool view_asks() const { return sw_.on && sw_.asked >= 0; }
    void go(Screen s, uint32_t item, pos64 scroll = 0)
    {
        stack_.push_back({s, item, key_of(s, item), PageId::Hub, false, Move::Rest, scroll});
    }
    void open(Screen s, uint32_t item, int64_t now);
    void open_play(uint32_t id, int64_t now, uint32_t track = kNone);
    bool hold_due(int64_t now) const { return hold_at_ >= 0 && now >= hold_at_; }
    bool hold_take(bool live, int64_t now, Verbs& out);
    void fold_open(const Verbs& v, int64_t now);
    void fold_close(int64_t now);
    void fold_key(int64_t now);
    bool fold_turn(int by, int64_t now);
    bool fold_pick(int64_t now);
    bool fold_hand() const { return fold_keyed() && verb_.n >= 0 && verb_.out < 0; }
    void fold_leads();
    void fold_back();
    void fold_heart(bool on);
    const Verbs& verbs() const { return fold_.v; }
    int verb_lit() const;
    int verb_row() const { return verb_act_; }
    void rows_hand(uint32_t track) { row_hand_ = track; }
    void queue_hand(uint32_t key) { queue_hand_ = key; }
    void verb_album(uint32_t album, int64_t now);
    void verb_artist(uint32_t artist, int64_t now);
    void press(int key, int64_t now);
    void release(int key, int64_t now);
    bool keys_lit() const;
    void keys_sync(int down, int64_t now);
    void play_want(int64_t until, int64_t now);
    void play_drop();
    void volume(int dir, int pct, int64_t now);
    void tab_value(int dir, const std::string& text, int64_t now);
    bool toast(const std::string& title, const std::string& artist, int key, int64_t now);
    void notice(const std::string& line, int64_t now);
    void notice_until(int64_t at);
    bool notice_ready(int64_t now) const { return drawn_ && !quiet(now); }
    bool notice_waits(const std::string& line) const
    {
        const TabAsk& a = asks_[(size_t)Tab::Notice];
        return a.at >= 0 && a.is.a == line;
    }
    bool notice_up(const std::string& line) const;
    void notice_out(const std::string& line, int64_t now);
    std::string notice_fit(const std::string& pre, const std::string& name, const std::string& post) const;
    bool hold(const std::string& title, const std::string& artist, int64_t now);
    bool hold_ready(int64_t now) const
    {
        return up_ && !pr_.on && !quiet(now) && asks_[(size_t)Tab::Hold].at < 0 && !tab_stays(Tab::Hold);
    }
    void hold_tab(bool locked, int64_t now);
    bool play_menu(int64_t now);
    void menu_out(int64_t now);
    bool menu_up(int64_t now) const;
    bool menu_keys(int64_t now) const;
    bool menu_full(int64_t now) const { return menu_run() && menu_g(now) >= kOne; }
    int menu_row() const { return menu_act_; }
    const Now& menu_now() const;
    bool next_due(int64_t now) const;
    Target next_tap();
    void next_out(int64_t now);
    int64_t seek_target() const { return seek_to_; }
    uint32_t seek_track() const { return seek_of_; }
    void seek_refused(int64_t now);
    bool menu_turn(int key, int64_t now);
    bool menu_took(int key);
    bool menu_down(int64_t now);
    int menu_play(int64_t now);
    bool menu_hold(int64_t now);
    void set_pull(const PullFeed& p) { pull_ = p; }
    bool pull_up() const { return pr_.on; }
    bool pull_due() const { return pr_.on || pr_.arm; }
    bool quest_due() const { return quest_next() || quest_unread(); }
    bool pull_stop() const
    {
        return pr_.on && pr_.stop == 2 && pr_.close < 0 && pr_.set < 0 && (!pr_.drag || pr_.f <= 0);
    }
    bool drawn() const { return up_; }
    bool power_free(int64_t now) const { return (pr_.on && !pr_.ask) || pull_free(now); }
    bool asking() const { return pr_.ask; }
    void ask_refused();
    bool power_waits(int64_t now) const
    {
        if (valuing())
            return true;
        return !pr_.on && (!up_ || (pull_.n > 0 &&
                                         (busy() || sheet_on() || bar_open() || col_open() || menu_up(now) ||
                                          fold_.on || sw_.on)));
    }
    bool power_set() const { return pr_.power; }
    bool pull_mixes() const { return !lk_.on && pr_.stop == 1 && !pr_.back && !pr_.power && pr_.charge < 0; }
    bool power_down(int64_t at, int64_t now);
    void power_up(int64_t now);
    bool power_full(int64_t now);
    const PullDev& pull_dev() const { return pull_dev_; }
    bool pull_full() const { return pr_.on && !pr_.ask && pr_.stop == 2 && pr_.close < 0; }
    PullMode pull_mode() const { return pr_.mode; }
    bool take_pull_hold() { return std::exchange(pull_long_, false); }
    std::string take_pull_held() { return std::exchange(pull_held_, {}); }
    bool take_pull_reset() { return std::exchange(pull_reset_, false); }
    bool pull_reset(int64_t now);
    void pull_let(int64_t now);
    void pull_open(int64_t now);
    bool pull_back(int key, int64_t now);
    bool pull_band_at(const Event& e, int64_t now) const { return pull_band(e, now); }
    std::vector<Event> take_replay()
    {
        replay_at_ = replay_.empty() ? -1 : replay_.front().ms;
        return std::exchange(replay_, {});
    }
    void pull_key(int64_t now)
    {
        if (pr_.on)
            pr_.last = now;
    }
    bool pull_keys(int64_t now) const;
    bool pull_rest(int64_t now) const;
    int pull_row() const { return pull_act_; }
    int pull_level() const { return pull_lv_; }
    bool pull_turn(int key, int64_t now);
    bool pull_took(int key) { return menu_took(key); }
    bool pull_down(int64_t now);
    bool pull_play(int64_t now);
    bool pull_hold(int64_t now);
    void pull_bright(int dir, int pct, int64_t now);
    void pull_close(int64_t now);
    void pull_drop();
    void pull_away(int64_t now);
    void tabs_off();
    void go_album(uint32_t album, int64_t now);
    void go_artist(uint32_t artist, int64_t now);
    bool keys_shown(int64_t now) const;
    void form_out(int64_t now);
    void take_out(int64_t now);
    bool form_up(int64_t now) const;
    bool form_showing(int64_t now) const;
    bool form_waits(int64_t now) const;
    int64_t form_hold_end(int64_t now) const;
    int64_t form_wake(int64_t now) const;
    bool form_at(const Event& e, int64_t now) const;
    void set_loading(bool on) { loads_ = on; }
    void set_lyrics(const LyrFeed& l) { lyf_ = l; }
    bool lyrics_front() const { return page() == Screen::Lyrics && !dark_ && !lk_.on; }
    void set_swap(bool on)
    {
        seq_ += swap_ != on;
        swap_ = on;
    }
    void play_failed(uint32_t id)
    {
        prov_cut_ = prov_cut_ || (prov_on_ && id == prov_id_);
        prov_on_ = prov_on_ && id != prov_id_;
    }
    std::vector<PageId> leave(int64_t now);
    std::vector<PageId> leave_all(int64_t now);
    uint32_t artist_at(uint32_t row) const;
    Act event(const Event& e, int64_t now);
    std::vector<PageId> take_left() { return std::exchange(left_, {}); }
    const PlayAsk& play_ask() const { return play_ask_; }
    void ask_play(const PlayAsk& a) { play_ask_ = a; }
    const Lib& shown_lib() const { return sides_[front_].lib; }
    SetRef set_ref(Thing t, uint32_t id) const;
    Target hit(int x, int y) const;
    Rect target_rect(Target t) const;
#if FD_DEVCTL
    void dev_spots(bool off, int64_t now, const DevSee& see) const;
    DevSpot dev_spot_at(int x, int y, int64_t now) const;
    int dev_first() const;
    const DevTook& dev_took() const { return dev_took_; }
#endif
    std::vector<PageId> home(bool keep = false);
    std::vector<PageId> up_home(int64_t now);
    std::vector<PageId> erase_from(PageId id);
    std::vector<PageId> remove(PageId id);
    void push_shared(PageId id, int64_t now = -1);
    std::vector<PageId> replace_shared(PageId id, int64_t now);
    void push_pivot(int p, int64_t now);
    void replace_pivot(int p, int64_t now);
    void enter_pivot(int p);
    bool holds(PageId id) const { return depth_of(id) < depth(); }
    bool holds(Screen s) const;
    bool holds(Screen s, uint64_t key) const;
    uint32_t epub_held() const;
    Rect page_box() const;
    Rect page_text() const;
    uint32_t page_ink() const;
    void set_read(const std::string& word, const std::string& count);
    void push_read(int row, bool play, int64_t now);
    bool head_at(const Event& e) const;
    bool tops(PageId id) const { return stack_.back().shared && stack_.back().page == id; }
    PageId page_top() const { return stack_.back().page; }
    uint64_t page_key() const { return stack_.back().key; }
    bool row_menu() const { return fold_.on; }
    bool page_rest() const { return fed_entry(stack_.back()) && top_rest() && !viewing(); }
    void set_bands(bool on) { bands_ = on; }
    void set_soft(bool back, bool home)
    {
        soft_back_ = back;
        soft_home_ = home;
    }
    bool swipe_takes(const Event& e) const
    {
        return e.kind == Ev::TouchDown ? swipe_grabs(e)
                                       : sw_.hold && (e.kind == Ev::TouchMove || e.kind == Ev::TouchUp);
    }
    bool edge_down(const Event& e) const;
    bool edge_drag(const Event& down, const Event& e) const;
    Band band() const;
    int depth() const { return (int)stack_.size(); }
    int depth_of(PageId id) const;
    Screen page() const { return stack_.back().screen; }
    uint32_t page_item() const { return stack_.back().item; }
    Move top_move() const { return stack_.back().move; }
    bool top_rest() const { return top_move() == Move::Rest; }
    bool list() const;
    bool due() const { return seq_ != posted_seq_; }
    void posted()
    {
        posted_ = up_;
        posted_seq_ = seq_;
        if (!swas_.shown)
            scrub_since_ = -1;
        if (!swas_.shown && !scrub_on_ && swas_.ok)
            swas_ = ScrubWas{};
        if (!swas_.shown && scrub_on_ && scrub_to_ >= 0 && scrub_to_ != scrub_at_ && front_ == scrub_side_ && !busy())
            seq_++;
        sign_posted_ = sign_built_;
        kb_posted_ = kb_built_;
        code_posted_ = code_built_;
    }
    bool page_moving(int64_t now) const { return busy() && (move_.at < 0 || now < move_.end); }
    bool settled(int64_t now) const { return !page_moving(now); }
    bool swiping() const { return sw_.on; }
    bool take_landed() { return std::exchange(landed_, false); }
    const char* motion_term(int64_t now, bool shown, bool* idle = nullptr) const;
#if FD_DEVCTL || !defined(FD_ALSA)
    std::string state_line(int64_t now) const;
#endif
    std::string keys_line() const;
    int64_t wake_at(int64_t now) const;
    void hold_still(bool on) { held_still_ = on; }
    bool idle_shown(bool shown) const { return shown && rest_at_ >= 0 && !busy() && idles(); }
    void screen_off(int64_t now)
    {
        lk_.hold = lk_.gone = lk_.pic = lk_.due = unlocked_ = false;
        lk_.d = 0;
        lk_.at = lk_.end = -1;
        land(now);
        text_left_ = art_left_ = false;
        turn_at_ = veil_at_ = mark_at_ = line_at_ = line_fade_ = level_at_ = -1;
        roll_ = VolRoll{};
        due_ = VolDue{};
        wt_.step = -1;
        tab_w_ = tab_g_ = 0;
        key_at_.fill(-1);
        key_down_.fill(false);
        play_low_at_ = -1;
        play_low0_ = 0;
        rest_at_ = scrub_out_ = line_rise_ = -1;
        hold_clear();
        fold_drop();
        press_drop();
        scrub_arm_ = scrub_on_ = menu_down_ = false;
        scrub_drop();
        sb_ = SeekBand{};
        sk_ = SeekRun{};
        rd_ = RailDrag{};
        next_at_ = -1;
        track_land(now);
        rows_land(now);
        recent_end();
        pins_end();
        settle_scroll();
        form_drop();
        tab_drop();
        pull_drop();
        wh_ = Wheel{};
        value_keys_ = 0;
        pic_ = CurvePic{};
        narrow_drop();
        mp_ = MapScrub{};
        levs_.fill(LevelRun{});
        tint_at_ = -1;
        roles_ = tint_to_;
    }
    void cancel_touch(bool fling = false)
    {
        pr_.down = false;
        if (pr_.on && pr_.ask && pr_.drag && !pr_.given)
            pull_settle(1, 0, frame_now_);
        if (pr_.on && pr_.touch) {
            pr_.touch = 0;
            if (pr_.ask)
                pr_.queue.clear();
            pr_.g.reset();
            if (std::exchange(pr_.scroll, false))
                pr_.sc.set(pr_.sc.pos_in());
            if (pr_.drag)
                pull_lift(frame_now_, false, frame_now_);
        }
        pull_disarm();
        hold_clear();
        down_ = band_low_ = scrub_arm_ = menu_down_ = false;
        if (wh_.press >= 0 && !wh_.play)
            menu_lift(frame_now_);
        scrub_snap_.reset();
        if (std::exchange(scrub_on_, false))
            scrub_out_ = frame_now_;
        form_down_ = Form::None;
        edge_.reset();
        map_end(frame_now_);
        value_lift(frame_now_);
        if (lk_.hold)
            lock_run(false, frame_now_);
        if (std::exchange(sw_.hold, false)) {
            sw_.v = 0;
            swipe_run(sw_.given, frame_now_);
        }
        drag_stop(frame_now_, fling);
        if (!fling) {
            settle_scroll();
            return;
        }
        scroll_.end_drag();
        drag_.reset();
        press_cancel(frame_now_);
    }
    void cancel_touch_at(int64_t now)
    {
        press_cancel(now);
        cancel_touch();
    }
#if FD_DEVCTL
    void holdmark(const std::string& title, const std::string& artist)
    {
        mark_on_ = true;
        mark_title_ = title;
        mark_artist_ = artist;
    }
    bool mark_touch(const Event& e, int64_t now);
#endif

private:
    enum class Kind : uint8_t { None, Push, Back, In, Out, Rows };
    struct WordEnd {
        uint16_t layer = 0;
        Rect src, at;
        uint32_t rgb = 0;
    };
    struct PageMove {
        Kind kind = Kind::None;
        int64_t asked = -1, at = -1, end = -1;
        int from = 0, to = 0;
        Rect src, dst, rest;
        Hit hit = Hit::None;
        uint32_t cell = 0;
        int land = -1, near = -1, far = -1, lat = 0, tile = -1, row = -1;
        struct Word {
            WordEnd end[2];
            bool fades = false;
            bool turns = false;
            int join[2] = {};
            double wide[2] = {}, rise[2] = {};
        };
        Word word[3];
        int words = 0;
        fx dip = 0;
        bool ring = false;
        bool pic = false;
        bool cut = false;
        bool sq = false;
        bool face = false;
        uint32_t said = 0, ground = 0;
    };
    enum class SwipeSide : uint8_t { Left, Right, Bottom, Rows };
    struct SwipeRun {
        SwipeSide side = SwipeSide::Left;
        bool on = false, hold = false, early = false, seen = false, due = false, taken = false, given = false,
             view = false, late = false, tried = false, head = false;
        int64_t seen_at = -1;
        int goal = -1, lat = 0, off = 0, in0 = 0;
        double base = 0, raw = 0, d = 0, v = 0, to = 0, gap = 0, give = 0;
        int64_t at = -1, end = -1, moved = -1, born = -1, asked = -1, home_at = -1;
        Velocity vel;
    };
    struct LockRun {
        bool on = false, hold = false, gone = false, pic = false, due = false;
        std::string clock, date;
        double base = 0, d = 0, to = 0;
        int y0 = 0;
        int64_t at = -1, end = -1, moved = -1;
        Velocity vel;
    };
    struct LockAt {
        int dx = 0, dy = 0;
        Rect view;
    };
    struct Pl {
        uint32_t ver = 1, whole = 0, keyed = 0;
        DamageLog log;
        Rect owed, late, ink = kScreen;
        uint32_t fresh[kTextSlots] = {};
        uint32_t stand() const { return whole != ver ? whole : 0; }
    };
    struct Cell {
        uint32_t id = kNone;
        uint64_t key = 0;
        bool track = false, owed = false, art = false, full = false, lost = false, failed = false, bare = false,
             card = false, low = false, soft = false;
        uint64_t src = 0, photo = 0;
        int rows = 0;
        uint32_t ver = 0;
    };
    struct Small {
        int cell = -1, host = -1, side = 0;
        uint32_t sharp = 0;
    };
    struct GlassWork;
    struct GlassRun {
        std::shared_ptr<GlassWork> work;
        uint64_t key = 0;
        uint32_t turn = 0;
        int shown = -1, next = -1;
        double x = 0, y = 0;
        int64_t at = -1, end = -1, level_at = -1;
        double level = 0;
        bool back = false, rise = false, slept = false, moved = false;
    };
    struct GlassGo {
        int x = 0, y = 0;
    };
    struct Keys {
        uint32_t track = kNone, album = kNone;
        uint64_t phone_song = 0;
        bool playing = false;
        Status status;
        Home home;
        Now now;
        Card card;
        int64_t second = -1;
        int64_t pos = 0, len = 0;
    };
    struct Boxes {
        Rect r[kNpBoxes], rows[kNpBoxes];
        int ink[kNpBoxes] = {}, fit[kNpBoxes] = {};
        int n = 0, row = -1, times_x = 0;
        bool ok = false;
    };
    struct Slot {
        Now now;
        Card card;
        int64_t second = -1;
        int64_t pos = 0, len = 0;
        mutable Boxes boxes[2];
    };
    struct LinePart {
        Rect r;
        int x0 = 0, x1 = 0, box = 0;
        std::string text;
        int dx = 0, dy = 0;
    };
    struct LineWipe {
        Rect box;
        int head = -1, start = 0;
    };
    struct TrackMove {
        int64_t asked = -1, at = -1, end = -1;
        int from = 0, to = -1, np_from = kCellNp, hero_from = kCellHero;
        bool prev = false, said = false;
        int next = -1, fill0 = -1, shift = 0, held = -2, held_row = -1;
        uint32_t key = 0, late = 0;
    };
    struct WipeTail {
        int64_t at = -1, end = -1;
        int cell = -1, slot = -1, start[3] = {-1, -1, -1};
        uint32_t id = 0, key = 0, track = 0;
        bool prev = false;
    };
    struct RowsMove {
        int64_t asked = -1, at = -1, end = -1;
        int to = -1, next = -1;
        int64_t hurry = -1;
        bool said = false, narrow = false;
    };
    static constexpr int kRowAway = -1, kRowNone = -2;
    static constexpr int kListRows = 2 + std::max(rows_fit(tok::rail_statusH, tok::rail_textPitch),
                                                  rows_fit(tok::rail_statusH, tok::rail_artPitch));
    static constexpr int kListNear = 8;
    static_assert(kListRows >= kTextRowsFit + 2 && kListRows >= kArtRowsFit + 2,
                  "a list's change holds every row shown");
    struct ListPlan {
        int a = 0, na = 0, b = 0, nb = 0, end = 0, ms = ms_of(tok::rail_panelMs), out = ms;
        int to[kListRows], from[kListRows], old_at[kListRows], new_at[kListRows];
    };
    enum class Look : uint8_t { Cover, Card, Square };
    struct CoverLate {
        int64_t at = -1;
        uint64_t song = 0;
        Look look = Look::Cover;
        bool known = false;
    };
    struct RowsPlan {
        int n = 0, back = 0, end = 0;
        int to[kNextRows], from[kNextRows], old_at[kNextRows], old_ms[kNextRows], new_at[kNextRows];
    };
    struct SeekRun {
        int64_t at = -1, from = 0, pos = 0, fed = -1;
        uint32_t track = kNone;
        uint64_t phone_song = 0;
        bool playing = false;
    };
    struct WaitRun {
        bool on = false, shown = false, turned = false, said = false, owed = false;
        int64_t since = -1, song = -1, next = -1, step = -1, box = -1, back = -1, lit = -1;
        uint32_t track = kNone, ver = 0, np = 0, text = 0;
        int w = 0, wide = 0;
    };
    struct Count {
        int a = -1, b = -1;
        int64_t second = 0;
        fx p = 0;
        bool half = false;
    };
    struct BarPull {
        int from = 0, at = 0, lead = 0;
    };
    static bool bar_starts(int along, int across)
    {
        return std::abs(along) >= kSwipeStart && std::abs(along) >= std::abs(across);
    }
    static BarPull bar_from(int from, int at, int finger)
    {
        return {from, at, finger < from ? -kSwipeStart : kSwipeStart};
    }
    static int bar_at(const BarPull& b, int finger);
    struct BarRun {
        int off = 0, finger = 0;
        int64_t at = -1;
    };
    static BarRun bar_run(int shown, int finger, int64_t now) { return {shown - finger, finger, now}; }
    static int bar_now(BarRun& b, int64_t now);
    struct RailDrag {
        BarRun pull;
        bool armed = false, on = false;
        int64_t out = -1;
        int pose = 0, y = 0, out0 = 0, hold = -1;
        uint32_t track = kNone;
    };
    struct HomeHold {
        int slot = -1, cell = -1, veil = 0;
    };
    enum class Way : uint8_t { Slide, Shrink, Grow };
    struct RecentItem {
        HomeArt art;
        int place0 = 0, place1 = 0;
        Way way = Way::Slide;
    };
    struct RecentMove {
        int64_t asked = -1, at = -1, end = -1, frozen = -1, in = -1;
        Songs from, to;
        RecentItem item[2 * kRecentCells];
        int n = 0, d = 0, r = 0, g = 0, t = 0, v = 0;
        bool on = false, linked = false, fade = false, face = false, swapped = false, said = false, over = false,
             still = false;
    };
    enum class PinStage : uint8_t { Wait, Open, Covers, Out, Gap, In, Close };
    struct PinMove : RecentMove {
        Songs want;
        PinStage stage = PinStage::Wait;
        int64_t step = -1;
        int h0 = 0, h1 = 0;
    };
    struct WordBand {
        int top = 0, y = 0, a = 0;
    };
    struct RecentPart {
        HomeArt art;
        Rect at, src;
        fx scale = kOne;
        int a = 256;
        bool goes = false;
    };
    struct HeroSrc {
        int slot, cell;
        const Now* now;
        int64_t pos, len;
        bool held;
    };
    enum class Form : uint8_t { None, Card, Notice, Hold, Menu };
    static constexpr int kCardSlot = 2;
    struct FormRun {
        Form kind = Form::None;
        board::Span span{};
        int64_t asked = -1, in_at = -1, out_at = -1, hold_from = -1, pause = -1;
        int a0 = 0;
        fx g0 = 0, g1 = kOne;
        bool drawn = true, swap = false, said = false;
    };
    enum class Tab : uint8_t { Volume, Value, Hold, Notice, Song, None };
    static constexpr int kTabKinds = (int)Tab::None, kTabTexts = 2;
    struct TabWords {
        Tab kind = Tab::None;
        int w = 0, word = -1, slot = -1;
        uint32_t ver = 0;
        std::string a, b;
        bool same(const TabWords& o) const { return kind == o.kind && word == o.word && a == o.a && b == o.b; }
    };
    struct TabAsk {
        TabWords is;
        board::Span rows{0, 0};
        int64_t at = -1, wait = -1;
        bool said = false;
    };
    struct TabRun {
        TabWords now, to;
        board::Span rows{0, 0}, rows0{0, 0};
        int w0 = 0, go = ms_of(tok::rail_panelMs);
        int64_t in = -1, out = -1, turn = -1, last = -1, keep = -1, move = -1;
        bool words() const { return now.kind == Tab::Hold || now.kind == Tab::Notice || now.kind == Tab::Song; }
        int mid() const { return (rows.top + rows.bottom) / 2; }
        bool head = false, slide = true, cut = false;
    };
    struct Wheel {
        Menu rows;
        int lit = 0, press = -1, line_l = 0, line_a = 0, took = 0, press_l0 = 0, press_lo = 0;
        fx turn0 = 0;
        int64_t turn_at = -1, press_at = -1, lift = -1;
        bool play = false, line = false;
    };
    struct PullWord {
        int k = kPullOff, min = 0;
        bool operator==(const PullWord& o) const { return k == o.k && min == o.min; }
    };
    struct PullTile {
        int64_t at = -1;
        fx from = 0;
        PullWord was;
        int up = 1;
    };
    static constexpr int kQuestTiles = kRailTiles, kQuestLines = 8, kQuestFixed = 12, kQuestSeen = 12;
    static constexpr int kQuestInks = 2 * (kQuestTiles + kQuestLines) + kQuestTiles;
    static constexpr int kAskLines = 4, kAskSeen = kRailTiles + 1, kAskCells = 16;
    static_assert(!board::kStyleUi || ((kPullSlots - kAskLines) * kTextSlotH >= kAskSeen * px_of(tok::rail_menuTile) &&
                                       kPullSlots * kTextSlotH <= kAskCells * px_of(tok::rail_menuTile)),
                  "a form's lines and every tile it shows have cells of their own in StyD");
    static constexpr int kBigCells = 11, kBigMost = 6;
    struct BigWord {
        int head = -1, tail = -1;
        std::string num;
    };
    struct Level {
        std::vector<fx> at;
        std::vector<BigWord> words;
        std::vector<std::string> bits;
        std::vector<Rect> bit_at;
        std::vector<int> bit_w64;
        int num_w64[kBigCells] = {}, rows = 0;
    };
    struct Quest {
        uint32_t seq = 0, ver = 0, dark = 0;
        fx hit_to = 0;
        View v;
        std::vector<std::string> title, info, words, rows;
        std::vector<Rect> box;
        int n = 0, press = -1, lit = -1, x = 0, y = 0, slot = 0;
        bool ok = false, in = false, full = false;
        int top = 0, foot = 0, code = 0;
        bool value = false, level = false, armed = false, slides = false, quiet = false;
        bool acts = false, scrolls = false, held = false, turned = false;
        int to = 0, was = -1, light = 0, light0 = 0, off = 0, win = 0;
        int64_t turn = -1, last = -1, pick = -1, hit = -1, hold = -1;
        BarRun pull;
        Level lv;
        uint32_t ink = 0, lit_ver = 0, owed = 0;
        std::array<uint32_t, kAskCells> cell_ver{};
    };
    struct PullRing {
        int n = 0, from = 0, slots = kPullSlots, above = kPullAbove;
        int slot(int r) const { return from + r % slots; }
        int lo(int win) const { return std::max(0, win - above); }
        int hi(int win) const { return std::min(n, win - above + slots); }
    };
    PullRing pull_ring() const;
    PullRing quest_ring(const Quest& q) const;
    int quest_off(const Quest& q) const;
    int quest_first(const Quest& q) const { return q.full ? 0 : quest_off(q) / px_of(tok::rail_textPitch); }
    void quest_full(Quest& q) const;
    void ask_read(Quest& q) const;
    Rect ask_cell(const Quest& q, int r) const;
    std::string ask_value(const View& v, int item) const;
    std::vector<std::string> ask_lines(const std::string& s, int w64) const;
    void ask_step(int64_t now);
    void ask_light(int i, int64_t now);
    void ask_ops(Frame& f, uint16_t first, int e, int64_t now) const;
    void paint_ask(Canvas& c) const;
    static bool ask_flag(const std::vector<bool>& b, int item) { return item < (int)b.size() && b[(size_t)item]; }
    int quest_at(const Quest& q, int i) const;
    void quest_page(Frame& f, uint16_t first, int e, int64_t now) const;
    bool quest_code() const { return pr_.on && pr_.ask && qu_.full && !qu_.v.code.empty(); }
    bool kb_hides() const { return viewing() && vshow_.kb && (pr_.ask || quest_next()); }
    void code_cells(Frame& f, uint16_t first, const std::string& code, int y, int dx, Rect view) const;
    bool quest_read(const View& v, Quest& q) const;
    int quest_base(const Quest& q) const;
    Rect quest_tile(const Quest& q, int i, int e) const;
    int tile_base(Rect t) const;
    bool quest_open() const;
    bool quest_over() const
    {
        return !viewing() || (vent_.move == Move::Rest && vshow_.ask < 0 && (!vshow_.kb || view_.under == vent_.key));
    }
    bool quest_wants() const { return quest_open() && pr_.ask && view_.seq == qu_.seq; }
    bool quest_next() const { return quest_open() && quest_over() && nq_.ok && nq_.seq == view_.seq && !quest_wants(); }
    bool quest_unread() const { return quest_open() && quest_over() && nq_.seq != view_.seq && !quest_wants(); }
    void quest_step(int64_t now);
    void quest_run(int64_t now);
    void quest_take(bool unseen = false);
    fx quest_g(int64_t now) const;
    double quest_share(int y, int64_t now) const;
    static Rect quest_slot(int k);
    void quest_ops(Frame& f, uint16_t first, int e, int64_t now) const;
    void paint_quest(Canvas& c) const;
    bool value_wanted() const
    {
        return view_.open && !view_.closing && !view_.fold && view_.rail && !view_.form &&
               view_.lead < (int)view_.words.size();
    }
    bool ask_wanted() const
    {
        return view_.open && !view_.closing && !view_.fold && view_.rail && view_.form;
    }
    bool value_marked() const { return qu_.v.mark >= qu_.v.lead && qu_.v.mark < (int)qu_.v.words.size(); }
    struct Side;
    int value_row(const Side& sd) const
    {
        return sd.screen == (int)Screen::View ? view_row(sd, qu_.v.key - kViewKey) : key_row(sd, qu_.v.key, qu_.v.svc);
    }
    void value_read(Quest& q) const;
    void value_gone(uint32_t seq);
    void value_run(int to, int64_t now);
    void value_turn(int by, int64_t now);
    void value_down(int y, int64_t now);
    void value_move(int y, int64_t now);
    void value_follow(int64_t now);
    void value_tap(int item, int y, int64_t now);
    void value_lift(int64_t now);
    bool value_moving(int64_t now) const;
    int64_t value_wake() const;
    fx value_away(int64_t now) const;
    Rect value_spot(int item) const;
    fx value_hit(const Quest& q, int i, int64_t now) const;
    uint32_t value_ground(const Quest& q, int i, fx hit, int64_t now) const;
    bool ink_turns() const { return roles_.on_accent != roles_.light; }
    uint32_t held_ink(uint32_t rgb, bool square, fx pressed, uint32_t ground) const
    {
        bool light = key_contrast(roles_.on_accent, 0) > key_contrast(roles_.accent, 0);
        if (light && (square || key_contrast(roles_.light, roles_.key) >= 2))
            return key_mix(rgb, roles_.light, pressed);
        if (square && scheme_ == ColorScheme::Teal)
            return key_mix(rgb, base_black(), pressed / 3);
        return key_ink(rgb, light ? roles_.dark : roles_.on_key, pressed, ground);
    }
    bool ink_over(uint32_t ground) const
    {
        return key_contrast(roles_.on_accent, ground) > key_contrast(roles_.light, ground);
    }
    bool ink_spare(const Quest& q) const
    {
        return q.value && !q.acts && !q.scrolls && roles_.on_key == roles_.on_accent;
    }
    uint32_t answer_ink(const Quest& q, int i) const
    {
        return q.dark && q.lit == i ? roles_.on_accent : roles_.light;
    }
    bool answer_lit(const Quest& q, int i) const
    {
        return q.lit == i && (!ink_turns() || (q.dark && pl_[kPlD].whole >= q.dark));
    }
    bool quest_rests() const { return pr_.ask && qu_.in && pr_.close < 0; }
    Rect answer_slot() const;
    void answer_turn(int64_t now);
    fx value_level(const Quest& q, int i, int64_t now) const;
    int value_top(const Quest& q, int i) const;
    int value_light(const Quest& q, int64_t now) const;
    int value_near(const Quest& q, int y) const;
    void value_ops(Frame& f, uint16_t first, const Quest& q, int i, Rect in, int dy, int64_t now,
                   int dx = 0) const;
    void level_ops(Frame& f, uint16_t first, const Quest& q, Rect in, int dy, int64_t now,
                   int dx = 0) const;
    void paint_level(Canvas& c, const Quest& q) const;
    static Rect big_cell(int slot, int top, int d);
    Act quest_event(const Event& e, int64_t now);
    bool quest_lead(const Event& e, int x, int y, int64_t now);
    bool quest_lift(int64_t now, int64_t up);
    enum class CardSub { Count, Value, Hero };
    struct PullText {
        PullKind kind = PullKind::Row;
        std::string name, state;
        bool operator==(const PullText& o) const { return kind == o.kind && name == o.name && state == o.state; }
    };
    struct PullShift {
        int64_t at = 0;
        int ms = 0, dy = 0;
    };
    struct PullLine {
        static constexpr int64_t kStood = INT64_MIN / 4;
        std::string key;
        PullText text;
        int row = 0, cell = -1, next = -1, was = -1, y = 0, state_w = 0, was_w = 0;
        int64_t in = kStood, out = -1, state_in = kStood, was_out = -1, state_due = -1;
        bool waits = false, fixed = false, slid = false, plain = false;
        std::vector<PullShift> shifts;
        double slip = 0, slip_v = 0, far = 1;
        int64_t slip_at = -1;
        int slip_to = 0;
    };
    struct PullRun {
        PullMode mode = PullMode::List;
        std::string head_word, foot, stands;
        pos64 list_at = 0;
        std::vector<PullLine> lines;
        PullText cells[kDevSlots], picked;
        uint32_t cell_ver[kDevSlots] = {};
        bool cell_on[kDevSlots] = {};
        bool back_led = false, slips = false;
        int64_t slip_end = -1;
        bool edged = false;
        std::string pick_key;
        bool ask = false, bye = false, bare = false, page_name = false;
        bool sub = false, sub_low = false;
        CardSub sub_as = CardSub::Count;
        uint32_t sub_ver = 0, sub_page = 0;
        std::string sub_text;
        int64_t quit = -1, wipe = -1, bare_at = -1;
        bool on = false, arm = false, page = false, drag = false, down = false,
             seen = false, fit = false, back = false, cast = false, tap = false, scroll = false, laid = false,
             key = false, power = false;
        int stop = 0, from = 0, base = 0, x0 = 0, f = 0, ms = 0, lv_from = 0, roll_from = -1, roll_up = 1, touch = 0,
            tile = -1, win = 0, line = 0, mix = -1;
        int64_t set = -1, close = -1, last = -1, lv_at = -1, roll_at = -1, hold = -1;
        int64_t charge = -1, bar_in = -1, bar_out = -1, swap = -1;
        int64_t head_at = -1, aside_at = -1, bed_at = -1, drain_at = -1, drain_out = -1;
        double v = 0, pace = 0, gap = 0;
        fx charge0 = 0, bar0 = 0, pos0 = 0, aside0 = 0, drain0 = 0;
        int head = 0, down_x = 0, down_y = 0;
        int64_t hide_at = -1, born = -1;
        fx hide0 = 0;
        bool hide = false, joined = false;
        int pick = -1, pick_lo = 0;
        int64_t pick_at = -1, pick_out = -1;
        uint32_t pick_ver = 0;
        uint32_t head_ver = 0, head_from = 0;
        bool low = false, rise = false, given = false;
        bool aside = false, slid = false, first = false, bed = false, bar = false;
        BarPull pull;
        PullTile tiles[kPullRows];
        uint32_t fit_key = 0;
        Gesture g;
        Velocity vel, vy;
        Scroll sc{ScrollKind::Rail};
        std::vector<Event> queue;
        std::string path;
    };
    struct MixPart {
        bool on = false;
        double from = 0;
        int64_t at = -1;
    };
    struct MixRun {
        MixPart bar[2], hint;
        int pct[2] = {}, lv_from[2] = {};
        int64_t lv_at[2] = {-1, -1};
        uint32_t ver = 0;
        std::string name;
    };
    struct PullPose {
        fx s = 0, k = kOne;
        int d = 0;
        bool fit = false;
    };
    struct PullCard {
        bool on = false, wide = false, np = false, home = false;
        fx ride = 0, up = 0, go = 0, aside = 0, turn = 0;
        int size = 0, art = 0, under = 0, rest = 0, right = 0, end = 0, out = 0, lead = 0;
        int from = 0, to = 0;
        double start = 0, stop = 1;
    };
    struct HomePose {
        int drop = 0, hero = kHeroSide, x = px_of(tok::rail_homeTextX), w = kHeroSlotW, dy = 0,
            bar = px_of(tok::rail_homeProgressY);
        fx k = kOne;
    };
    struct KeyPick {
        uint64_t art = 0;
        bool absent = true;
        KeyLab lab;
        Roles roles{};
        uint32_t seen = 0;
    };
    struct Press {
        int row = -1, side = -1, old = -1, painted = -1, wait = -1, l0 = 0, lo = 0, top0 = 0, bottom0 = 0;
        int64_t at = -1, lift = -1, out = -1, move = -1, wait_at = -1;
        uint32_t ver = 0;
        bool carry = false, whole = false, next = false, keep = false, opens = false, turns = false, thin = false;
        uint64_t turn_id = 0;
        std::string turn_on, turn_off;
    };
    struct CtlRun {
        int n = -1, side = -1, screen = -1;
        int64_t at = -1, out = -1;
        fx from = kOne;
        bool keep = false, open = false;
    };
    struct VerbRun {
        int n = -1, old = -1;
        int64_t at = -1, out = -1, down = -1, old_at = -1;
        fx from = kOne, old_from = 0;
        bool keep = false, open = false;
    };
    enum class FoldDown : uint8_t { None, Hold, Touch };
    struct RowFold {
        Verbs v;
        int64_t at = -1, out = -1, lift = -1;
        int edge = 0, h = 0, cut = 0, b0 = 0, b1 = 0;
        fx g0 = 0;
        bool on = false, below = true, stay = false, more = false, back = false, leads = false;
    };
    static constexpr int kPicks = 4, kSeekParts = 6;
    struct BandEdge {
        int y0 = 0, d1 = 0, d2 = 0, t1 = 0, t2 = 0;
        fx xj = kOne;
        bool sweep = false;
    };
    struct BandPart {
        int y0 = 0, y1 = 0, x = 0, cut = 0, f0 = 0, f1 = 0, end = -1;
        BandEdge e;
    };
    struct SeekBand {
        int key = -1, span = -1, from = -1, l0 = 0, l1 = 0, lms = 0, a0 = 0, fa0 = 0, fx0 = -1, ex0 = 0, end = -1;
        int drawn = 0, hold = 0, px = -1, fl0 = -1, parts = 0;
        int64_t at = -1, out = -1, pause = -1, gone = -1, ease = -1, lat = -1, pos = 0, len = 0;
        int64_t pat = -1, page = -1, track = -1;
        int side = -1;
        BandEdge top, bottom, lp;
        BandPart part[kSeekParts], row[kSeekParts];
        int rows = 0;
        bool move = false, both = false;
    };
    struct DevRun {
        DevTile dev;
        fx g0 = 0, q0 = 0;
        int64_t at = -1;
        int hot = -1;
        std::string state;
        int64_t turn = -1, tap = -1;
        int wide = 0;
        DevTile subs;
        int sub0 = 0;
        int64_t sub_at = -1;
    };
    struct ArtistRow {
        uint32_t id = kNone;
        int number = 0;
    };
    struct FindArtist {
        uint32_t id = kNone, album = kNone, albums = 0;
    };
    struct Side {
        int screen = -1;
        uint32_t item = kNone;
        uint64_t key = 0;
        PageId page = PageId::Hub;
        Lib lib;
        std::vector<ArtistRow> artist_rows;
        std::vector<int> artist_tops, artist_lines;
        uint32_t artist_n[2] = {};
        uint64_t face = 0;
        bool face_low = false;
        int track_x = 0;
        Rect ring[4];
        Rect ring_box;
        int rings = 0, ring_row = -1;
        int cell[kArtSlots] = {};
        uint32_t shared = 0;
        pos64 scroll = 0;
        int win = -1, end = -1, narrow = 0, got_win = -1, got_lo = 0, got_hi = 0;
        bool waits = false, keyed = false, keep = false;
        uint64_t slot_id[kTextSlots] = {}, find_id[kArtSlots] = {};
        mutable std::vector<FindArtist> find_artists;
        std::shared_ptr<const View> view;
        std::shared_ptr<const SignModel> sign;
        std::shared_ptr<const Found> find;
        bool hot = false, bare = false, name_off = false;
        uint32_t hot_ver = 0;
        mutable Boxes lines;
        mutable int ink_row[2] = {-1, -1}, ink_x[2] = {};
        mutable bool ink_right[2] = {};
        mutable uint32_t right_ver = 0, text_ver = 0;
        mutable int right_w[kTextSlots] = {}, name_x[kTextSlots] = {};
    };
    struct Item {
        std::string title, sub, value, number, time, pair;
        uint32_t album = kNone, track = kNone, artist = kNone;
        uint64_t photo = 0;
        bool tracked = false, marked = false, line = false, edit = false, head = false, dim = false,
             under = false, bright = false;
        int ink = 0;
    };
    struct RowFit {
        TextStyle title, sub;
        std::string line, sub_line;
        int x = 0;
    };
    struct HomeLine {
        const char* text = "";
        TextStyle st;
        int x = 0, base = 0;
        bool right = false, dim = false;
    };
    struct StyleSrc : FrameSources {
        Style* st;
        explicit StyleSrc(Style* s) : st(s) {}
        bool layer(uint16_t id, LayerRef& r) const override;
        bool rects(uint16_t id, const Rect*& out, int& n) const override;
        bool extent(uint16_t id, PaintedExt& e) const override;
        bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const override;
        int damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
    };

    static constexpr int kPlText2 = kStyT - kStyP0 + 1, kPlD = kPlText2 + 1, kPls = kPlD + 1;
    static bool own_page(PageId id)
    {
        return id == PageId::Settings || id == PageId::SvcLogin || page_slot(id) >= 0;
    }
    static bool fed_entry(const Entry& e) { return e.shared && !own_page(e.page); }
    int band_side() const;
    const BookPlace* book_at(uint32_t album) const;
    uint32_t book_mark(const Side& sd) const;
    static bool fed(const Side& sd) { return sd.screen == (int)Screen::Shared && !own_page(sd.page); }
    static bool read_side(const Side& sd) { return page_side(sd, PageId::Read); }
    static bool page_side(const Side& sd, PageId id) { return sd.screen == (int)Screen::Shared && sd.page == id; }
    static bool set_page(const Side& sd)
    {
        return page_side(sd, PageId::Settings) || (sd.screen == (int)Screen::Shared && page_slot(sd.page) >= 0);
    }
    const SetModel& model(PageId id) const { return page_slot(id) < 0 ? set_ : pages_[page_slot(id)]; }
    const SetModel& model(const Side& sd) const { return model(sd.page); }
    const std::vector<SetRow>* rows_at(const Side& sd) const
    {
        return set_page(sd) && sd.item != kNone && sd.item < model(sd).rows.size() ? &model(sd).rows[sd.item] : nullptr;
    }
    static uint32_t first_item(PageId id)
    {
        return id == PageId::Settings || id == PageId::Web || id == PageId::CompanionPair || id == PageId::Rescan ||
                       id == PageId::System || id == PageId::Stats || id == PageId::Sync || id == PageId::UsbDac ||
                       id == PageId::Radio
                   ? 0
                   : kNone;
    }
    struct SheetRun {
        uint32_t seq = 0;
        int64_t start = 0, due = -1;
        bool in = false, out = false, timed = false;
    };
    bool sheet_on() const { return view_.open && view_.fold && !view_.closing; }
    bool sheet_held() const
    {
        return view_.open && view_.fold &&
               (view_.closing || !sheet_.in || sheet_.seq != view_.seq || sheet_.start != view_.start);
    }
    bool sheet_row(const Side& sd, int row) const
    {
        const std::vector<SetRow>* r = rows_at(sd);
        return r && row >= 0 && row < (int)r->size() && (*r)[(size_t)row].key == kRowVerb;
    }
    void sheet_step(int64_t now);
    void sheet_fit(pos64 was);
    void wrap_rows(SetModel& m) const;
    int set_dy(const Side& sd, int row, int64_t now) const;
    static bool sign_page(const Side& sd) { return sd.screen == (int)Screen::Shared && sd.page == PageId::SvcLogin; }
    bool busy_side(const Side& sd) const
    {
        return page_side(sd, PageId::Rescan) || (page_side(sd, PageId::System) && model(sd).busy);
    }
    static bool eq_side(const Side& sd)
    {
        return page_side(sd, PageId::Eq) || (page_side(sd, PageId::Bt) && sd.item == kRxEqPivot);
    }
    bool eq_top() const { return tops(PageId::Eq) || (tops(PageId::Bt) && page_item() == kRxEqPivot); }
    bool cols_side(const Side& sd) const
    {
        return eq_side(sd) && sd.item != kNone && (!cols_.cols.empty() || curve_.on);
    }
    bool col_open() const { return eq_top() && (cols_.pick >= 0 || (curve_.on && curve_.edit)); }
    struct ColRun {
        int64_t at = -1, move = -1;
        int from = -1, gain0 = 0, slot = 0;
        bool back = false;
        std::string text[kColSlots];
        uint32_t ver = 0, text_ver[kColSlots] = {};
    };
    struct ColDrag {
        int col = -1, y = 0, gain10 = 0;
        bool on = false;
        int x = 0, gx = 0;
        float total = 0;
    };
    struct CurveFace {
        std::string word;
        fx lit = 0;
        uint32_t tint = 0;
        bool glass = false;
        bool operator==(const CurveFace& o) const
        {
            return word == o.word && lit == o.lit && tint == o.tint && glass == o.glass;
        }
    };
    struct CurveDot {
        int x = 0, y = 0, half = 0;
        uint32_t rgb = 0;
    };
    struct CurveMark {
        int x = 0, base = 0, a = 0;
    };
    static constexpr int kCurveMarks = 4;
    struct CurvePic {
        bool on = false, up = false, stale = false, rests = false;
        int side = -1, tiles = 0;
        uint32_t words = 0;
        int64_t last = -1, at = 0;
        CurveModel m;
        std::vector<CurveDot> dots;
        CurveMark mark[kCurveMarks];
        CurveFace face[kCurveTiles];
    };
    struct CurveRun {
        int64_t at = -1, turn = -1, scale_at = -1, heard_at = -1, edit_at = -1;
        int from = -1, shown = -1, edit0 = 0, near = 0, tap_x = -1, tap_y = -1;
        fx scale0 = 0, heard0 = 0;
        bool deep = false, want = false, live = false, edits = false, draws = false;
        std::array<int16_t, kCurveN> own{};
        CurveBand words;
        int due = 0;
        CurveFace face[kCurveTiles];
    };
    static constexpr int kCurveTop = 168, kCurveY0 = 186, kCurveY1 = 568, kCurveEnd = 608, kCurveCut = 584,
                         kCurveTileY = 632, kCurveTileH = 96, kCurveFoot = 736, kCurveRows = 744,
                         kCurveHalf = 250, kCurveReach = 40, kCurveDot = 28, kCurveSame = 24,
                         kCurvePick = 14;
    int cols_top() const { return curve_.on ? kCurveRows : kColRowsTop; }
    int cols_foot() const { return curve_.on ? kCurveFoot : kColFoot; }
    void cols_relay();
    float curve_y(float db, int64_t now) const;
    fx curve_scale(int64_t now) const;
    fx curve_heard(int64_t now) const;
    fx curve_lit(int field, int64_t now) const;
    bool curve_moving(int64_t now) const;
    bool curve_deep() const;
    Rect curve_tile(const Side& sd, int k) const;
    void curve_spot(const Side& sd, int band, int64_t now, int& x, int& y) const;
    int curve_near(const Side& sd, int px, int py, int k, int reach) const;
    int curve_at(const Side& sd, int px, int py) const;
    Rect curve_rect(const Side& sd, int n) const;
    void curve_bump(bool graph, bool tiles);
    void curve_flush(int64_t now);
    void curve_strip(int due, int64_t now);
    void curve_lend(int64_t now);
    void curve_put(int64_t now);
    void curve_rest(int64_t now);
    void curve_land(int64_t now);
    void curve_drop();
    bool curve_waits() const { return pic_.on && (!pic_.up || pic_.rests); }
    CurveFace curve_face(int k, int64_t now) const;
    Rect curve_cell(const Side& sd, int k) const;
    void curve_dots(const Side& sd, int64_t now, std::vector<CurveDot>& out) const;
    void curve_marks(const Side& sd, int64_t now, CurveMark* out) const;
    void curve_pic(Frame& f, uint16_t first, const Side& sd, Rect view, int64_t now) const;
    void paint_graph(Canvas& c, const Side& sd, const CurveModel& m, int64_t now, Rect at, int part) const;
    void paint_curve_tile(Canvas& c, const Side& sd, int k, const CurveFace& face, int dy) const;
    void paint_pic(Canvas& c) const;
    void cols_tint();
    void curve_step(int64_t now);
    bool curve_drag(const Event& e);
    Act curve_tap(int n, int px, int py);
    void curve_ops(Frame& f, uint16_t first, const Side& sd, Rect view, int64_t now) const;
    void paint_curve(Canvas& c, const Side& sd) const;
    Rect col_rect(const Side& sd, int i) const;
    int col_y(int gain10) const;
    int col_gain(int64_t now) const;
    int col_scroll(const Side& sd, int64_t now) const { return px64(sd.scroll) - fold_shift(sd, now); }
    bool col_drawn(int i) const { return i == cols_.pick || (i == col_.from && !col_.back); }
    bool cols_moving(int64_t now) const;
    void col_step(int64_t now);
    void col_text(int slot, const std::string& s);
    bool text2_waits() const;
    void col_bump(int i);
    void busy_ops(Frame& f, uint16_t first, const Side& sd, Rect view, int64_t t, int in) const;
    void col_ops(Frame& f, uint16_t first, int side, Rect view, int64_t now) const;
    void col_page(Frame& f, uint16_t first, int side, Rect band, int64_t now, int a = 256) const;
    void paint_cols(Canvas& c, const Side& sd) const;
    void paint_col_text(Canvas& c) const;
    enum class Veil : uint8_t { None, Rise, Whole, Fall };
    struct SignRun {
        Veil phase = Veil::None;
        int64_t at = -1;
        int a0 = 0;
        bool deep = false, said = false;
    };
    struct KbSlide {
        int64_t at = -1, asked = -1, held = -1;
        fx from = kOne;
        bool in = false, on = false, done = false;
    };
    static bool kb_view(const Side& sd) { return sd.screen == (int)Screen::View && sd.view && sd.view->kb; }
    bool kb_side(const Side& sd) const { return kb_view(sd) || (kb_find_ && search_side(sd)); }
    bool find_keys() const { return find_ && find_->keys; }
    bool find_typed() const
    {
        return kb_find_ && find_keys() && !viewing() && search_side(sides_[front_]) && !find_->text.empty();
    }
    int find_foot(const Side& sd) const
    {
        return search_side(sd) && kb_.on && (kb_side(sd) || &sd == &sides_[front_]) ? keys_.top : kScreen.y1;
    }
    static bool pick_side(const Side& sd) { return sd.screen == (int)Screen::View && sd.view && sd.view->pick; }
    static int pick_count(const Side& sd) { return (int)sd.view->words.size(); }
    static bool value_side(const Side& sd)
    {
        return sd.screen == (int)Screen::View && sd.view && sd.view->choice && !sd.view->pick;
    }
    Rect pick_rect(const Side& sd, int i) const
    {
        int pitch = kPickSide + px_of(tok::rail_pickGap);
        return square(px_of(tok::rail_contentX0) + i % kPickAcross * pitch, top_of(sd, i / kPickAcross), kPickSide);
    }
    const Side* pick_shown() const;
    bool pick_holds() const;
    bool pick_seen(int slot) const;
    void pick_cells();
    bool pick_ask();
    void ring_run(Frame& f, uint16_t& id, Rect box, int g, fx q, uint32_t rgb, Rect clip) const;
    static bool code_side(const Side& sd)
    {
        return sd.screen == (int)Screen::View && sd.view && !sd.view->code.empty();
    }
    static int kb_ms() { return ms_of(tok::rail_panelMs); }
    bool kb_moving(int64_t now) const
    {
        return kb_.on && (kb_.at < 0 || now - kb_.at < kb_ms() || keys_.moving);
    }
    fx kb_pose(int64_t now) const;
    void kb_step(int64_t now);
    bool kb_near(int64_t now);
    void kb_back(int64_t now);
    void kb_ops(Frame& f, uint16_t first, int64_t now) const;
    void kb_row_op(Frame& f, uint16_t first, Rect band) const;
    void kb_band(Frame& f, uint16_t first, Rect band) const;
    bool kb_stands() const { return !kb_ride_ || kb_side(sides_[front_]); }
    std::shared_ptr<const SignModel> sign_snap(const SignModel& m) const;
    void sign_step(int64_t now);
    void sign_take(int side);
    void sign_word();
    bool sign_owed() const { return sign_page(sides_[front_]) && sgn_ && sides_[front_].sign != sgn_; }
    bool sign_hot(int side) const;
    int sign_veil(int64_t now) const;
    Rect sign_card(const Side& sd) const;
    const std::vector<std::string>& sign_steps(const Side& sd) const { return sd.sign->steps[sd.narrow ? 1 : 0]; }
    int sign_base(int line) const;
    void sign_word_op(Frame& f, uint16_t id, const Side& sd, int a) const;
    void sign_ops(Frame& f, uint16_t first, int side, int64_t now) const;
    void paint_sign(Canvas& c, const Side& sd) const;
    void paint_sign_word(Canvas& c) const;
    bool pressable(const Side& sd, int row) const;
    bool view_held(int64_t now) const;
    void view_step(int64_t now);
    void view_relay();
    bool view_lift(bool want, int64_t now);
    void view_take(bool under, int64_t now);
    void view_leave(bool under, int64_t now);
    int view_item(const Side& sd, int row) const;
    int view_row(const Side& sd, int item) const;
    std::string view_value(const View& v, int i) const;
    std::shared_ptr<const View> view_snap(const View& v) const;
    int key_row(const Side& sd, int key, const std::string& svc = std::string()) const;
    int pivot_row(uint32_t p, PageId id = PageId::Settings) const;
    Rect field_box(const Side& sd, int i) const;
    uint32_t field_rgb(const View& v, int i, int64_t now) const;
    bool fields_moving(int64_t now) const;
    void field_ops(Frame& f, uint16_t first, const Side& sd, Rect view, int64_t now) const;
    void thumb_ops(Frame& f, uint16_t first, const Side& sd, Rect view) const;
    void code_ops(Frame& f, uint16_t first, const Side& sd, Rect view) const;
    void paint_pins(Canvas& c, const Side& sd) const;
    struct FieldMove {
        int64_t at = -1;
        int from = -1, to = -1;
    };
    struct FieldRoll {
        int64_t at = -1;
        int field = -1, up = 1;
        std::string from;
    };
    struct TabValue {
        int64_t at = -1;
        int shown = -1, from = -1, up = 1;
        std::string text[kTabSlots];
        int w[kTabSlots] = {}, px[kTabSlots] = {px_of(tok::rail_volNumber), px_of(tok::rail_volNumber)}, most = 0;
        bool said = false;
    };
    static constexpr int kRollSlots = 128;
    struct VolRoll {
        std::array<uint8_t, kRollSlots> v{};
        int64_t at = -1;
        int to = 0;
        fx from = 0;
    };
    struct VolDue {
        int n = -1, pct = 0;
    };
    struct FoldRow {
        enum Kind : uint8_t { Stay, Gone, Come };
        uint64_t id = 0;
        int to = -1;
        Kind kind = Stay;
        SetRow row = {};
    };
    struct FoldDraw {
        int slot = -1, top = 0;
        fx k = 0;
        int to = -1, h = 0, dy = 0;
    };
    static constexpr int kLevelRuns = 4;
    struct LevelRun {
        uint64_t id = 0;
        int64_t at = -1;
        fx from = 0;
        int px = 0;
        bool hold = false, flash = false;
        fx lit = 0;
    };
    struct MapScrub {
        bool arm = false, on = false;
        int64_t in = -1, out = -1, due = -1, till = -1;
        fx s0 = 0, y = 0;
        pos64 grip = 0, off = 0;
        int pick = -1, sec[kTabSlots] = {-1, -1}, w[kTabSlots] = {};
    };
    static bool set_side(const Side& sd) { return page_side(sd, PageId::Settings); }
    const std::vector<SetRow>* sets_of(const Side& sd) const;
    const SetRow* set_row(const Side& sd, int row) const;
    bool blocks(const Side& sd) const;
    void set_base(SetRow& r) const;
    bool set_len_of(const Side& sd, int row) const
    {
        const SetRow* q = set_row(sd, row);
        return q && q->pos >= 0;
    }
    bool head_row(const Side& sd, int row) const;
    static bool find_side(const Side& sd) { return page_side(sd, PageId::Bt) && sd.item == kRxFindPivot; }
    SetRow::Part part_of(const Side& sd, int row) const
    {
        const std::vector<SetRow>* rows = find_side(sd) ? rows_at(sd) : nullptr;
        return rows && row >= 0 && row < (int)rows->size() ? (*rows)[(size_t)row].part : SetRow::Whole;
    }
    int row_next(const Side& sd, int row) const { return row + (part_of(sd, row) == SetRow::Lead ? 2 : 1); }
    static int part_h(SetRow::Part p)
    {
        return p == SetRow::Lead ? kTwoLead : p == SetRow::Tail ? kTwoTail : px_of(tok::rail_textPitch);
    }
    bool tight_row(const Side& sd, int row) const
    {
        return (Screen)sd.screen == Screen::View && sd.view && (size_t)row < sd.view->tight.size() &&
               sd.view->tight[(size_t)row];
    }
    static bool dev_page(const Side& sd) { return page_side(sd, PageId::Bt) && sd.item == kNone; }
    bool dev_side(const Side& sd) const { return dev_page(sd) && !devs_.empty(); }
    fx dev_g(const DevRun& r, int64_t now) const;
    fx dev_q(int i, int64_t now) const;
    int dev_h(int i, int64_t now) const;
    int devs_h(int64_t now) const;
    static int dev_lines(const DevTile& t) { return (int)t.played + (int)t.verbs.size(); }
    static int dev_sub_h(const DevRun& r, bool last, int64_t now);
    std::string count_fit(const Side& sd, const std::string& word, const std::string& count) const;
    int dev_sub_h(int i, int64_t now) const { return dev_sub_h(devs_[(size_t)i], i + 1 == (int)devs_.size(), now); }
    int dev_of_sub(int k) const;
    int dev_at_hit(int n) const { return n < kDevTiles ? n : dev_of_sub(n - kDevTiles); }
    Rect dev_sub_box(const Side& sd, int k, int64_t now) const;
    Rect dev_box(const Side& sd, int i, int64_t now) const;
    bool devs_move(int64_t now) const;
    void dev_lay(const Side& sd);
    void dev_step(int64_t now);
    void dev_sub_ops(Frame& f, uint16_t first, const Side& sd, int from, int x1, Rect view, int64_t now) const;
    void dev_line(Canvas& c, const Side& sd, const TextStyle& st, const std::string& text, int y, uint32_t rgb) const;
    int dev_base(const TextStyle& st) const;
    void paint_devs(Canvas& c, const Side& sd) const;
    void paint_hot(Canvas& c) const;
    int dev_at() const
    {
        return busy() && dev_page(sides_[move_.to]) ? move_.to : dev_page(sides_[front_]) ? front_ : -1;
    }
    int dev_thin() const { return narrow_ >= 0 && dev_page(sides_[narrow_]) ? narrow_ : -1; }
    void dev_ops(Frame& f, uint16_t first, const Side& sd, Rect band, Rect view, int64_t now) const;
    struct FindRow {
        int group = -1;
        uint32_t i = 0;
        bool head = false;
    };
    static constexpr int kFindGroups = 3;
    static bool search_side(const Side& sd) { return sd.screen == (int)Screen::Search; }
    static const std::vector<uint32_t>* find_hits(const Side& sd, int group);
    static int find_count(const Side& sd, int group)
    {
        const std::vector<uint32_t>* v = find_hits(sd, group);
        return v ? (int)v->size() : 0;
    }
    static FindRow find_at(const Side& sd, int row);
    static int find_top(const Side& sd, int row);
    static int find_rows(const Side& sd, int foot);
    static bool find_head(const Side& sd, int row) { return search_side(sd) && find_at(sd, row).head; }
    enum class FindPart : uint8_t { Whole, Word, Count, Fade };
    struct FindRun {
        Item it;
        uint64_t id = 0;
        int slot = -1, cell = -1, y0 = 0, y1 = 0, h = 0, cy = 0;
        fx w0 = 0, w1 = 0, cw = 0;
        FindPart part = FindPart::Whole;
        bool pic = false, swap = false;
    };
    struct FindMove {
        int64_t at = -1, asked = -1, held = -1;
        uint32_t ver = 0;
        int scroll = 0, n = 0, gone_n = 0, wait = 0;
        int dy[kArtSlots] = {};
        fx way[kArtSlots] = {}, count[kArtSlots] = {};
        bool cross[kArtSlots] = {}, apart[kArtSlots] = {};
        FindRun gone[kArtSlots];
    };
    bool find_take(int side);
    static uint64_t find_key(const Side& sd, int row);
    static int find_slot(const Side& sd, int row);
    int find_fill(Side& sd, int lo, int hi, int to, Rect* in, int& n);
    void find_fresh(int side);
    void find_home();
    bool find_old(const Side& sd) const { return search_side(sd) && sd.lib.snap != lib_.snap; }
    int find_shown(const Side& sd, FindRun* out) const;
    void find_plan(Side& sd, const FindRun* old, int olds);
    void find_step(int64_t now);
    bool find_near(const Pl& p, int64_t now);
    bool find_narrow(const Side& sd) const;
    int find_end(const Side& sd) const;
    bool find_bare(const Side& sd) const;
    const FindArtist& find_artist(const Side& sd, uint32_t id) const;
    fx find_part(int64_t now, int from, int ms) const;
    fx find_q(int64_t now) const;
    fx find_goes(const FindRun& r) const;
    int find_dy(int row) const;
    fx find_way(int row) const;
    fx find_come(fx way) const;
    bool find_apart(int row) const { return fm_.at != -1 && row >= 0 && row < fm_.n && fm_.apart[row]; }
    static int find_dx(fx way);
    int find_gone_y(const FindRun& r, int scroll) const;
    int find_split(const Side& sd) const;
    void find_gone(Frame& f, uint16_t first, const Side& sd, Rect view) const;
    void find_paint(Canvas& c, const Side& sd) const;
    int find_text_x1(const Side& sd) const;
    Rect find_box(const Side& sd, int n) const;
    Rect find_ink(const Side& sd) const;
    void paint_find(Canvas& c, const Side& sd) const;
    std::string none_word(const Side& sd) const;
    static bool artist_side(const Side& sd) { return sd.screen == (int)Screen::ArtistAlbums; }
    static bool face_side(const Side& sd) { return artist_side(sd) && sd.face; }
    bool row_times(const Side& sd) const { return !art_list(sd) || queue_list(sd) || artist_side(sd); }
    static bool song_row(const Side& sd, int row)
    {
        return artist_side(sd) && row >= 0 && row < (int)sd.artist_rows.size() &&
               sd.artist_rows[(size_t)row].number > 0;
    }
    bool cover_row(const Side& sd, int row) const { return art_list(sd) && !song_row(sd, row) && !find_head(sd, row); }
    void rows_ahead(const Side& sd, int first, int& lo, int& hi) const;
    void rows_span(const Side& sd, int first, int& lo, int& hi) const;
    void rows_got(const Side& sd, int& lo, int& hi) const;
    bool rows_short(const Side& sd) const;
    void rows_take(int side, int first, int lo, int hi);
    bool line_song(const Side& sd, int line) const
    {
        const std::vector<int>& at = sd.artist_lines;
        int first = artist_side(sd) ? first_row(sd) : -1;
        return first >= 0 && song_row(sd, (int)(std::upper_bound(at.begin(), at.end(), at[(size_t)first] + line) -
                                                at.begin()) - 1);
    }
    int row_quads(const Side& sd, int row) const { return artist_side(sd) && !song_row(sd, row) ? 2 : 1; }
    Rect row_slot(const Side& sd, int row, int line = 0) const;
    int line_dy(const Side& sd, int row, int line) const
    {
        if (row_quads(sd, row) == 1)
            return row_dy(sd, row);
        return px_of(line ? tok::rail_artSubBaseline : tok::rail_artTitleBaseline) - kFaceBase;
    }
    int row_op(const Side& sd, int row, int first) const
    {
        return artist_side(sd) ? sd.artist_lines[(size_t)row] - sd.artist_lines[(size_t)first]
                               : (art_list(sd) ? 2 : 1) * (row - first);
    }
    static int face_end(const Side& sd)
    {
        return !sd.face ? px_of(tok::rail_artTop) : sd.face_low ? px_of(tok::rail_trackTop) : kFaceEnd;
    }
    int face_dy(const Side& sd) const
    {
        return fold_dy((int)(&sd - sides_), -1, frame_now_) - px64(sd.scroll);
    }
    int face_rise(const Side& sd) const;
    int face_pull(const Side& sd) const;
    Rect face_box(const Side& sd) const;
    bool face_own(const Side& sd) const;
    bool face_ready(const Side& sd, int& cell) const;
    void artist_lay(Side& sd);
    void face_sync();
    void face_cell();
    std::string face_name(const Side& sd) const;
    void paint_face(Canvas& c, const Side& sd) const;
    void paint_artist_row(Canvas& c, const Side& sd, int row) const;
    int row_dy(const Side& sd, int row) const
    {
        return cover_row(sd, row)                 ? art_dy(sd)
               : head_row(sd, row)                ? kSetHeadDy
               : part_of(sd, row) == SetRow::Tail ? kTwoDy
               : tight_row(sd, row)               ? kFactDy
                                                  : kTextSlotDy;
    }
    int row_h(const Side& sd, int row) const { return row_top(sd, row + 1) - row_top(sd, row); }
    void set_lay();
    void set_note(const std::vector<SetRow>& was, const std::vector<SetRow>& is, int64_t now);
    LevelRun& level_slot(uint64_t id);
    void press_turns(int row);
    void turn_step(int64_t now);
    int turn_len(const SetRow& r, int64_t now) const;
    fx turn_lit(uint64_t id, int64_t now) const;
    int set_reach_at(const SetRow& r, int i) const;
    int set_reach(const SetRow& r, fx pos) const;
    fx set_pos(const SetRow& r, int64_t now) const;
    uint32_t set_ground(const SetRow& r, int64_t now) const;
    void set_bump(uint64_t id);
    fx edit_g(int64_t now) const;
    void edit_step(int64_t now);
    void set_ink(int key);
    void set_step(int64_t now);
    bool set_moving(int64_t now) const;
    int64_t set_wake() const;
    int set_len(const SetRow& r, int64_t now, fx k, int grow) const;
    int set_copy_x1(int row) const;
    void set_blocks(Frame& f, uint16_t first, const Side& sd, const FoldDraw* d, int n, int edge, fx k,
                    const int* grow, fx stays, Rect view, int64_t now) const;
    void set_ops(Frame& f, uint16_t first, int side, Rect band, Rect view, int64_t now) const;
    void set_quad(Frame& f, uint16_t id, uint16_t layer, Rect s, int dx, int dy, Rect clip, int a) const;
    int set_list(const Side& sd, const Side& from, Rect band, int64_t now, FoldDraw* d) const;
    bool map_side(const Side& sd) const;
    int map_at(fx y) const;
    pos64 map_pos(fx y) const;
    pos64 map_goal() const { return std::clamp<pos64>(map_pos(mp_.y) - mp_.grip, 0, scroll_.limit()); }
    void map_follow(int64_t now);
    bool map_lift(int64_t now);
    void map_open(fx y, int64_t now);
    void map_start(fx y, int64_t ms, int64_t now);
    void map_hold(int64_t now);
    void map_tap(fx y, int64_t now);
    void map_move(const Event& e);
    void map_end(int64_t now);
    fx map_wide(int64_t now) const;
    fx map_turn(bool last, int64_t now) const;
    fx map_g(int64_t now, int& side) const;
    int map_own(int64_t now) const;
    int map_y(int c) const;
    int map_lit(const Side& sd, int64_t now, int& y1) const;
    fx map_place(int& y) const;
    void map_names();
    void map_ops(Frame& f, uint16_t first, int dx, int a, int64_t now) const;
    void map_tab(Frame& f, uint16_t first, int64_t now) const;
    struct SetFold {
        int64_t at = -1;
        uint32_t item = kNone;
        std::vector<FoldRow> rows;
        PageId page = PageId::Settings;
        int from = 0;
    };
    int tab_word_x0(int64_t now) const;
    void tab_slot_paint(int i, const std::string& s, int w, int px);
    void tab_end(bool drop, int64_t now);
    void paint_tab(Canvas& c) const;
    uint64_t id_of(const Side& sd, int row) const;
    uint64_t row_mark(const Side& sd, int row) const;
    void down_note(const Side& sd, const Target& t);
    bool down_moved(const Side& sd, const Target& t) const;
    int slot_by_id(const Side& sd, uint64_t id) const;
    Rect text_row_slot(const Side& sd, int row) const;
    void ring_keys(int s, bool fresh);
    void set_fold_start(int s, const std::vector<SetRow>& old);
    void fold_land(int64_t now);
    bool folding(const Side& sd, int64_t now) const;
    int fold_shift(const Side& sd, int64_t now) const;
    int fold_draw(const Side& sd, int64_t now, FoldDraw* out, int cap) const;
    void fold_quad(Frame& f, uint16_t id, uint16_t layer, const FoldDraw& d, int dx, Rect view, int a) const;
    void bar_step(int64_t now);
    void row_in(int row, int64_t now);
    bool bar_open() const { return bshow_.on && bar_out_ < 0; }
    bool eq_held() const { return bar_open() || (col_open() && !viewing()); }
    bool eq_takes(const Target& t) const
    {
        return !bar_open() && t.hit == Hit::Column && !(curve_.on && t.n == kCurveGraph);
    }
    bool bar_moving(int64_t now) const;
    fx bar_g(int64_t now) const;
    fx bar_pos(int64_t now) const;
    int bar_row(const Side& sd) const;
    bool pre_on() const;
    int pre_edge(int64_t now) const;
    int pre_wide() const;
    void pre_say(int64_t now);
    bool pre_touch(const Event& e, int64_t now);
    void pre_act(int64_t now, bool lift);
    void step_ops(Frame& f, uint16_t first, const Side& sd, Rect view, int64_t now) const;
    static int pl_of(uint16_t id);
    static int side_of(uint16_t id) { return id == kStyP1 || id == kStyL1 ? 1 : 0; }
    bool painted(uint16_t id) const { return on() && pl_of(id) >= 0; }
    bool art_list(const Side& sd) const;
    static bool queue_side(const Side& sd) { return sd.screen == (int)Screen::Queue; }
    static bool lyric_side(const Side& sd) { return sd.screen == (int)Screen::Lyrics; }
    static bool head_side(const Side& sd) { return queue_side(sd) || lyric_side(sd); }
    static bool home_head(const Side& sd) { return sd.screen == (int)Screen::Home || lyric_side(sd); }
    static bool queue_list(const Side& sd) { return sd.screen == (int)Screen::Playlist || queue_side(sd); }
    static bool hero_side(const Side& sd) { return sd.screen == (int)Screen::Album || queue_list(sd); }
    int hero_end(const Side& sd) const { return list_top(sd) - (queue_side(sd) ? kCtlH : 0); }
    static pos64 queue_end(const QueueMark& q);
    static pos64 queue_open(const QueueMark& q);
    void queue_touch(const Event& e, int64_t now);
    Target queue_aimed(Target t) const;
    const QueueRow* queue_at(const Side& sd, int row) const;
    void queue_step(int64_t now);
    void queue_tiles();
    bool queue_keeps() const;
    bool head_up() const;
    void queue_fill();
    bool queue_plan();
    bool queue_owed() const;
    void queue_ring(int64_t now);
    int hero_cell(const Side& sd) const;
    void queue_turn_ops(Frame& f, uint16_t first, int64_t now) const;
    bool queue_rises(const Event& e) const;
    void queue_early(const Event& e, int64_t now);
    void queue_pull(const Event& e, int64_t now);
    void queue_home(const Event& e, int64_t now);
    Act queue_lift(const Event& e, int64_t now);
    bool queue_heads() const;
    void queue_head();
    void queue_run_ops(Frame& f, uint16_t first, int64_t now) const;
    bool head_pair() const;
    bool hero_pair() const;
    void wipe_keep(int64_t now);
    void head_find();
    void head_run(Frame& f, uint16_t first, double u, int words, Rect view, int64_t now) const;
    void head_fly(Frame& f, uint16_t first, double q1, double q2, int words, Rect view, int64_t now) const;
    static int art_x(const Side& sd) { return px_of(queue_list(sd) ? tok::rail_nextTextX : tok::rail_artTextX); }
    static int art_dy(const Side& sd) { return queue_list(sd) ? kNextDy : kArtSlotDy; }
    static int art_side_x(const Side& sd) { return queue_list(sd) ? art_x(sd) : side_x(sd, art_x(sd)); }
    int queue_w64(const Item& it) const;
    bool text_list(const Side& sd) const;
    bool scrolls(const Side& sd) const
    {
        return sd.screen == (int)Screen::Home || lyric_side(sd) || art_list(sd) || text_list(sd);
    }
    int row_top(const Side& sd, int row) const;
    const std::vector<int>* tops_of(const Side& sd) const;
    uint32_t ctl_mask(const Side& sd) const;
    int ctl_h(const Side& sd) const { return queue_side(sd) || ctl_mask(sd) ? kCtlH : 0; }
    int ctl_top(const Side& sd) const
    {
        if (queue_side(sd))
            return hero_end(sd);
        return row_top(sd, 0) - kCtlH - px64(sd.scroll) + fold_dy((int)(&sd - sides_), -1, frame_now_);
    }
    int queue_place(const Side& sd, int i) const;
    int ctl_x(int side, int i, int64_t now) const;
    int ctl_lit(const Side& sd) const;
    fx ctl_hot(int side, int i, int64_t now) const;
    void ctl_ops(Frame& f, uint16_t first, int side, Rect view, int64_t now) const;
    void ctl_start(int i, int64_t at);
    void ctl_cancel(int64_t now);
    void ctl_step(int64_t now);
    bool ctl_moving(int64_t now) const;
    int rows_shown(const Side& sd) const;
    int first_row(const Side& sd) const;
    pos64 limit_of(const Side& sd) const;
    void home_owe();
    void scroll_to_front(bool keep);
    void settle_scroll();
    void cover(int side);
    int list_top(const Side& sd) const
    {
        if (face_side(sd))
            return px_of(tok::rail_statusH);
        if (queue_side(sd))
            return row_top(sd, 0);
        return cols_side(sd) || dev_side(sd) ? px_of(tok::rail_textTop) : row_top(sd, 0) - ctl_h(sd);
    }
    int pins(const Side& sd) const
    {
        if (sign_page(sd))
            return sd.sign && sd.sign->cancel ? 1 : 0;
        return sd.screen == (int)Screen::View && sd.view ? sd.view->pin : 0;
    }
    bool pinned(const Side& sd, int row) const { return pins(sd) && row >= list_size(sd) - pins(sd); }
    int pin_top(const Side& sd, int row) const
    {
        return kScreen.y1 - (list_size(sd) - row) * px_of(tok::rail_textPitch);
    }
    int notes_y1(const Side& sd) const
    {
        return pin_top(sd, list_size(sd) - pins(sd)) - px_of(tok::rail_dialogInset);
    }
    int top_of(const Side& sd, int row) const
    {
        return pinned(sd, row) ? pin_top(sd, row) : row_top(sd, row) - px64(sd.scroll);
    }
    int cover_next(const Side& sd, int row) const
    {
        while (row < rows_shown(sd) && !cover_row(sd, row))
            row++;
        return row;
    }
    bool card_row(const Side& sd, int lead, int row) const;
    Rect row_art(const Side& sd, int row) const
    {
        if (song_row(sd, row) || find_head(sd, row))
            return {};
        return square(px_of(tok::rail_contentX0), top_of(sd, row) + px_of(tok::rail_artCoverTop),
                      queue_list(sd) ? kNextSide : kRowSide);
    }
    Target hit(const Side& sd, int x, int y) const;
    Rect target_rect(const Side& sd, Target t, Rect* whole = nullptr) const;
    template <class F> void targets(const Side& sd, F&& f) const;
    int bar_value_x(const Item& it) const;
#if FD_DEVCTL
    uint16_t dev_page_cls(const Side& sd) const;
    uint16_t dev_row_cls(const Side& sd, int row, int& sheet) const;
    uint16_t dev_cls(const Side& sd, const Target& t, int& sheet) const;
    uint16_t dev_tile_cls(int i) const;
    uint64_t dev_key(const Side& sd, const Target& t) const;
    template <class F> void dev_walk(bool off, int64_t now, F&& f) const;
    bool dev_takes(const DevSpot& s, int x, int y) const;
    void dev_touch(const Event& e, int64_t now);
    void dev_did(DevDid did, DevZone by, int64_t now);
    void dev_tap(int64_t now);
    void dev_say(DevDid did, DevZone by, const DevSpot& s, int64_t now);
#else
    void dev_touch(const Event&, int64_t) {}
    void dev_did(DevDid, DevZone, int64_t) {}
    void dev_tap(int64_t) {}
#endif
    int list_size(const Side& sd) const;
    bool list_item(const Side& sd, int row, Item& out) const;
    void set_item(const Side& sd, const SetRow& r, Item& out) const;
    void set_value(const SetRow& r, Item& out) const;
    static std::string album_info(const LibAlbum& al);
    int track_title_x(const Side& sd) const;
    bool header(const Side& sd, std::string& word, std::string& count) const;
    void ring_find(Side& sd);
    bool album_text(const Side& sd, std::string& title, std::string& artist, std::string& third) const;
    Rect line_box(int x0, int x1, int base, int px, int line) const;
    Rect ink_box(int x0, int x1, int base, const TextStyle& st, const char* s) const;
    std::string hero_title(const std::string& s, int w = kHeroSlotW) const;
    std::string hero_sub(const std::string& s, int w = kHeroSlotW) const;
    int np_line(const TextStyle& st, const std::string& s, std::string& out,
                int x1 = px_of(tok::rail_contentX1)) const;
    int hero_boxes(const std::string& title, const std::string& artist, const std::string& third, Rect* out,
                   int* ink = nullptr, Rect* rows = nullptr) const;
    int np_boxes(const Slot& sl, Boxes& b) const;
    int track_boxes(const Slot& sl, bool on_np, Rect* out, int& row, int* ink = nullptr, Rect* rows = nullptr,
                    int* fit = nullptr) const;
    int np_times_x(const Slot& sl) const;
    void line_parts(const Slot& sl, bool on_np, LinePart* p) const;
    int line_wipes(bool on_np, LinePart* was, LinePart* is, LineWipe* w) const;
    int page_boxes(const Side& sd, Rect* out, int* ink = nullptr, Rect* rows = nullptr) const;
    int home_rows() const;
    int home_end() const;
    static int cover_rows(const Songs& s)
    {
        int n = 0;
        for (const HomeArt& h : s)
            n += h.thing != Thing::None;
        return (n + kRecentAcross - 1) / kRecentAcross;
    }
    static int block_h(const Songs& s)
    {
        int rows = cover_rows(s);
        return rows ? recent_rect(0, kRecentAcross * (rows - 1)).y1 : 0;
    }
    int pin_h() const;
    int recent_top() const { return home_end() + pin_h(); }
    Rect pin_art(int i) const { return recent_rect(home_end(), i); }
    Rect recent_art(int i) const { return recent_rect(recent_top(), i); }
    Rect cover_art(bool pin, int i) const { return pin ? pin_art(i) : recent_art(i); }
    const Songs& covers(bool pin) const { return pin ? shown_.home.pins : shown_.home.songs; }
    static int heard_count(const Songs& s)
    {
        int n = 0;
        for (const HomeArt& h : s)
            n += h.thing != Thing::None;
        return n < kRecentAcross ? 0 : n;
    }
    bool heard_side(const Side& sd) const
    {
        return sd.screen == (int)Screen::Music && heard_count(heard_);
    }
    int heard_top(const Side& sd) const { return row_top(sd, list_size(sd)); }
    Rect heard_art(const Side& sd, int i) const { return recent_rect(heard_top(sd), i); }
    int heard_dy(const Side& sd, fx k) const;
    Rect heard_at(const Side& sd, int i) const { return heard_map(sd, heard_art(sd, i)); }
    Rect heard_map(const Side& sd, Rect r) const;
    Rect heard_drawn(const Side& sd, int i) const;
    Rect heard_whole(const Side& sd, int i) const;
    bool heard_ready(const Side& sd, int& cell) const;
    void heard_step();
    void heard_take();
    void heard_ops(Frame& f, uint16_t first, int side, Rect band, Rect view, int64_t now) const;
    void home_word(Frame& f, uint16_t id, int word, int y, int a, Rect clip) const;
    const HomeArt* cover_of(Hit h, int i) const;
    Rect cover_art(const Side& sd, Hit h, int i) const
    {
        return h == Hit::Heard ? heard_art(sd, i) : cover_art(h == Hit::Pin, i);
    }
    Rect cell_box(int cell) const;
    int word_a(bool pin, int64_t now) const;
    bool word_band(const Side& sd, int word, int64_t now, WordBand& out) const;
    static Rect word_drawn(const WordBand& b, Rect r);
    void home_words(Frame& f, uint16_t first, const Side& sd, Rect cut, int64_t now) const;
    int home_edge(const Side& sd) const;
    int home_item(int i, int edge, int line = px_of(tok::rail_homeItemsTop)) const;
    Rect hero_view(int side, int64_t now) const;
    Rect home_drawn(const Side& sd, Rect r, Rect* whole = nullptr) const;
    void home_page(Frame& f, uint16_t first, int side, Rect band, int a = 256) const;
    void home_page(Frame& f, uint16_t first, int side, const PullPose& p, int64_t now) const;
    void recent_cells();
    int cell_of(const HomeArt& h) const;
    static bool has_cell(const Songs& s, const Cell& c)
    {
        return c.id != kNone && std::any_of(s.begin(), s.end(), [&c](const HomeArt& h) {
                   return h.pic() == c.id && h.track() == c.track && h.photo == c.photo;
               });
    }
    static bool shape(RecentMove& mv, bool heads);
    int cover_plan(RecentMove& mv, bool heads, const Songs* beside, const Songs* coming) const;
    void recent_ask(int64_t now);
    void recent_step(int64_t now);
    void recent_end();
    Rect recent_whole(bool pin, Thing thing, uint32_t id, int64_t now) const;
    bool recent_ready(const Songs& s, int& cell) const;
    bool recent_moving(int64_t now) const;
    bool recent_linked() const { return (tm_.to >= 0 && tm_.at < 0) || tm_.next >= 0; }
    int recent_parts(bool pin, int64_t now, RecentPart* out) const;
    template <class Art>
    int move_parts(const RecentMove& mv, const Songs& rest, int cap, Art art, int most, int64_t now,
                   RecentPart* out) const;
    void cover_op(Frame& f, uint16_t id, const RecentPart& p, Rect a, fx k, Rect cut, bool face) const;
    bool covers_calm() const { return !rm_.on && !pm_.on; }
    bool pins_calm() const
    {
        return !busy() && tm_.to < 0 && !rm_.on && !pr_.on && !fold_.on;
    }
    void pins_ask(int64_t now);
    void pins_join();
    bool pins_open(int64_t now);
    void pins_step(int64_t now);
    void fade_swap(RecentMove& mv, bool pin);
    void pins_take();
    void pins_end();
    bool pins_moving(int64_t now) const { return pm_.on && pm_.frozen < 0 && pm_.end >= 0 && now < pm_.end; }
    Rect part_rect(const Side& sd, const RecentPart& p, Rect* whole = nullptr) const;
    int home_at(int row) const;
    int home_lines(HomeLine* out, int x1 = px_of(tok::rail_contentX1)) const;
    int home_boxes(Rect* out, int* ink, Rect* rows = nullptr) const;
    Rect home_count(const Side& sd) const;
    Rect row_band(const Side& sd, int k) const;
    RowFit row_fit(const Side& sd, const Item& it, int right64) const;
    int right_w64(const Item& it) const;
    int row_right(const Side& sd, int row) const;
    std::string value_fit(const Side& sd, const std::string& title, const std::string& value, size_t keep = 0) const;
    int row_ink(const Side& sd, int row, bool band = false) const;
    int row_end(const Side& sd, int row, bool name) const;
    bool page_plain(int side, int64_t now) const;
    bool page_still(int side, int64_t now) const;
    int line_left(const board::KeySpan& s, bool both, int h = px_of(tok::rail_lineH), bool band = false) const;
    int line_set(int side, bool band, Rect* b, int* ink, bool* arts, int n, int cap) const;
    void line_hold(int64_t now);
    int held_left() const;
    bool line_pose(int64_t now, int& left, int& a) const;
    void fill_back(size_t n, int64_t now);
    int64_t wheel_t(size_t n, int64_t now) const;
    fx play_low(int64_t now) const;
    void wheel_back(int64_t now);
    bool seek_pose(int64_t now, Rect& band, int& a, Rect& fill, int& fa) const;
    int seek_parts(int64_t now, const Rect& band, Rect* parts, Rect* fills) const;
    int part_left(const BandPart& p, int64_t now) const;
    bool seek_hides(int top, int bottom, int64_t now) const;
    int seek_step(int64_t now);
    int band_target(int64_t now) const;
    int band_left(int64_t now) const;
    void band_ease(int to, int ms, int64_t now);
    void band_in(int span, int top, int bottom, int left, int alpha, int64_t now);
    void band_parts(const BandPart* was, const int* xs, int n, int top, int bottom, int left, int64_t now);
    bool band_read(int64_t now);
    void band_out(int to, int64_t now);
    int band_out_ms() const;
    static void band_join(BandEdge& e, int d1, int tc, int ms);
    static BandEdge band_path(int from, int need, int tc, int to, int ms);
    static int edge_y(const BandEdge& e, int64_t t, int ms);
    fx menu_g(const FormRun& r, int64_t now) const;
    fx menu_g(int64_t now) const;
    const FormRun* menu_run() const;
    int open_left(int64_t now) const;
    bool wheel_on() const { return menu_run() || pr_.on; }
    bool pull_free(int64_t now) const;
    bool pull_band(const Event& e, int64_t now) const;
    void pull_begin(int64_t now, bool eases = false);
    bool power_busy() const { return pr_.swap >= 0 || (pr_.charge >= 0 && pr_.bar_out < 0); }
    void power_ride(int64_t now);
    fx power_level(int64_t now) const;
    fx power_reach(int64_t now) const;
    fx power_swap(int64_t now) const;
    int pull_edge(int64_t now) const;
    int pull_aim() const { return pr_.stop == 2 ? kScreen.x0 : pr_.stop == 1 ? kPullX0 : px_of(tok::rail_x0); }
    int pull_run(int64_t t) const;
    static double pull_pace(int64_t v);
    void pull_ride(int to, double v, int64_t now);
    PullPose pull_pose(int side, int64_t now) const;
    HomePose home_pose(const PullPose& p) const;
    int home_map(int y, fx k) const;
    int home_place(const Side& sd, int y, const HomePose& h) const;
    int home_edge(const Side& sd, const HomePose& h) const;
    bool pull_fits(const Side& sd) const;
    int pull_bt() const;
    PullWord tile_word(const PullFeed& p, int i) const;
    bool tile_counts(int i, int64_t now) const;
    PullWord tile_shown(int i, int64_t now) const;
    fx tile_level(const PullFeed& p, int i) const;
    fx pull_level_at(int i, int64_t now) const;
    void pull_head_ops(Frame& f, uint16_t first, const Side& sd, const PullPose& p) const;
    Rect pull_block(int away, int64_t now) const;
    void pull_give(int64_t now);
    void pull_head(int64_t now);
    void paint_pull_head(Canvas& c) const;
    fx head_aside(int64_t now) const;
    fx head_hidden(int64_t now) const;
    void head_hide(bool hide, int64_t now);
    double head_share(int y0, int y1, int64_t now) const;
    void head_step_out(bool out, int64_t at, int64_t now);
    Rect pull_name(PullRow r) const { return r == PullRow::Speed ? pull_speed_word_ : pull_word_[(int)r]; }
    bool bed_tile(int i) const { return i >= 0 && i < pshow_.n && !pr_.power && pshow_.row[i] == PullRow::Bedtime; }
    bool bed_runs(int i) const { return bed_tile(i) && tile_word(pshow_, i).k != kPullOff; }
    void bed_press(int64_t now);
    void bed_lift(int64_t now);
    void bed_done(int64_t now);
    fx bed_drain(int64_t now) const;
    void pull_status_ops(Frame& f, uint16_t first, int e, int64_t now) const;
    void pull_dev_ops(Frame& f, uint16_t first, double q, int bt, int64_t now) const;
    Rect next_region(const Side& sd, int region) const
    {
        return sd.narrow == kPullX1 ? (region ? Rect{} : kPullNext) : narrow_rows(region);
    }
    int next_x(const Side& sd) const;
    int64_t pull_close_at() const;
    void pull_start(const Event& e, int64_t now);
    void pull_move(int f);
    void pull_gap(int64_t now);
    void pull_lift(int64_t now, bool moved, int64_t up);
    void pull_settle(int to, double v, int64_t now);
    void pull_shut(double v, int64_t now);
    void pull_grab(int64_t now);
    void pull_step(int64_t now);
    void pull_sub();
    Act pull_event(const Event& e, int64_t now);
    Rect pull_bar() const;
    Rect mix_rows(int i) const;
    bool mix_clear() const;
    static int64_t mix_end(const MixPart& p);
    double mix_share(const MixPart& p, int64_t now) const;
    int mix_off(const MixPart& p, Rect rows, int64_t now) const;
    int mix_level(int i, int64_t now) const;
    double mix_veil(int y, int64_t now) const;
    int mix_at(int y) const;
    bool mix_runs(int64_t now) const;
    void mix_begin();
    void mix_words();
    bool mix_worded() const;
    void mix_step(int64_t now);
    void mix_word(Frame& f, uint16_t id, int part, int x, int y, int h, Rect clip) const;
    void paint_mix(Canvas& c) const;
    int pull_bar_pct(int x) const;
    void pull_ops(Frame& f, uint16_t first, int64_t now, bool open) const;
    bool pull_track(int side) const;
    bool rail_names(int side) const { return pr_.on && pr_.page_name && side == front_; }
    static int rail_part(int d, int from, int to, int w)
    {
        return w * (std::clamp(d, from, to) - from) / (to - from);
    }
    static int low_rise(bool one)
    {
        return kLowBase - px_of(tok::rail_homeArtistBaseline) - (one ? px_of(tok::rail_homeSubLine) : 0);
    }
    void name_ops(Frame& f, uint16_t first, const Side& sd, const PullPose& p) const;
    bool pull_charges() const;
    PullCard pull_card(int64_t now) const;
    int card_away(int y0, int y1, int64_t now) const;
    bool card_at(int x, int y, int64_t now) const;
    void card_back(Frame& f, uint16_t first, const PullCard& c, int64_t now) const;
    void card_front(Frame& f, uint16_t first, const PullCard& c, int64_t now) const;
    void card_song(Frame& f, uint16_t first, const PullCard& c, int64_t now) const;
    void card_list(Frame& f, uint16_t first, const PullCard& c, int64_t now) const;
    void card_line(Frame& f, uint16_t id, int role, bool wide, int x, const int* base, fx k, Rect clip,
                   int64_t now, int a = 256) const;
    int card_cell(int np, int hero, int size) const;
    void write_pull();
    void pull_disarm()
    {
        if (std::exchange(pr_.arm, false))
            pr_.laid = false;
    }
    void pull_end();
    int pull_row_at(int y) const;
    bool pull_row_in(int row, int64_t now) const;
    void pull_pick(int row, int64_t now);
    void pull_unpick(bool acts, int64_t now);
    int pull_pick_left(int64_t now) const;
    pos64 pull_limit() const;
    void pull_lay();
    void pull_devs(int64_t now);
    PullText pull_text(const PullDev& d) const { return {d.kind, d.name, d.state}; }
    std::vector<PullLine> pull_rows() const;
    void pull_stand();
    void pull_recast(PullMode was, int64_t now);
    bool pull_stands(const PullLine& l) const;
    bool pull_pick_waits(int64_t now);
    void pull_leave(PullLine& l, int64_t at, int64_t now) const;
    int pull_foot_y() const;
    int pull_line_y(const PullLine& l, int64_t now) const;
    double pull_slip(const PullLine& l, int64_t now) const;
    void pull_cells(int64_t now);
    int pull_cell(const PullText& t, const PullLine& own);
    void pull_lines(int64_t now);
    bool pull_moves(int64_t now) const;
    void pull_led_back(int dx, int y, int64_t now);
    bool pull_let_back(int dx, int64_t v, int64_t now);
    void pull_line_ops(Frame& f, uint16_t first, const PullLine& l, int e, double q, Rect words, int64_t now) const;
    int pull_ink(int foot, double q, int64_t now) const;
    int pull_state_w(const std::string& s) const;
    void paint_pull_text(Canvas& c, Rect s, const PullText& t, uint32_t name, uint32_t state) const;
    void pull_scroll(int64_t now);
    void pull_side(int64_t now);
    void paint_pull_list(Canvas& c) const;
    bool side_stale() const;
    void mem_note();
    void side_sync();
    bool side_warm(int64_t now) const;
    bool warm_ready(int64_t now) const;
    void warm_step(int64_t now);
    fx menu_pos(int64_t now) const;
    fx tile_d(int i, int64_t now) const;
    void wheel_to(int i, int64_t now);
    void wheel_wait(int64_t until, int64_t now);
    int64_t wheel_from(int64_t now) const;
    Rect tile_rect(int i, int64_t now) const;
    int tile_at(int x, int y, int64_t now) const;
    Rect slot_rows() const;
    void menu_press_at(int tile, bool play, int64_t now);
    bool menu_dim(int i) const
    {
        return menu_run() && i >= 0 && i < wh_.rows.n && wh_.rows.value[i] == MenuValue::Dim;
    }
    void menu_lift(int64_t now);
    int menu_press_left(int64_t now) const;
    fx menu_pressed(int64_t now) const;
    void menu_step(int64_t now);
    void menu_ops(Frame& f, uint16_t first, int64_t now) const;
    fx squeeze_k(int64_t now) const;
    static int sq_x(int x, fx k);
    void squeeze_ops(Frame& f, uint16_t first, int n0, int side, fx k, int a) const;
    void narrow_ops(Frame& f, uint16_t first, int a, fx k, int64_t now) const;
    void narrow_key(int edge);
    void narrow_drop();
    void narrow_front();
    int edge_of(const Side& sd) const { return sd.narrow ? sd.narrow : px_of(tok::rail_contentX1); }
    static int side_x(const Side& sd, int x);
    int narrow_dx(int side, int x, int64_t now, bool fixed = false) const;
    void paint_narrow(Canvas& c, const Side& sd) const;
    bool play_now(const Side& sd, int row, Now& out, uint32_t track = kNone) const;
    Rect playing_cover(int side, bool& ring) const;
    void shrink();
    void rise(int side, int row);
    bool label_at(int side, int row, Rect& box, Rect& at) const;
    std::string header_fit(const std::string& word, int count64, int x1 = px_of(tok::rail_contentX1)) const;
    std::string header_line(const Side& sd) const;
    Rect header_box(const Side& sd) const;
    Rect count_box(const Side& sd) const;
    Rect sum_box(const Side& sd) const;
    Rect empty_box(const Side& sd) const;
    static constexpr int kPushRows = 48;
    struct PushRow {
        int b0 = 0, b1 = 0, y0 = 0, y1 = 0, x1 = 0, item = -1;
        bool hard = false, low = false, tile = false;
        double pow = 1, d = 0;
    };
    struct PushMemo {
        int64_t asked = -1;
        uint32_t page = 0, rows = 0, bands = 0;
        pos64 scroll = 0;
        int n = 0, inks = 0;
        PushRow row[kPushRows];
        Rect ink[kPushRows];
    };
    int lay_rows(int side, PushRow* out) const;
    const PushMemo& push_memo(int side) const;
    int push_rows(int side, int lat, PushRow* out) const;
    int page_inks(int side, Rect* out) const;
    struct PushRun {
        double block = 0;
        bool in = false, rail = false, wide = false, bar = false;
        Rect hole[3];
        int holes = 0;
        bool parts = false;
        double part[3] = {};
        int under = 0;
        Rect count;
    };
    struct Fly {
        fx x = 0, y = 0, w = 0, p = 0;
    };
    void push_side(Frame& f, uint16_t first, int n0, int side, const PushRow* rows, int n, const PushRun& run) const;
    struct WordLine {
        std::string text, line;
        bool bold = true;
        TextStyle st{};
    };
    void word_join(const WordLine& list, const WordLine& page);
    int hero_base(const Side& sd) const;
    std::string hero_line(const Side& sd) const;
    Rect push_view(const Side& list, Rect at, fx p) const;
    bool page_word(int side, WordEnd& e, WordLine& w) const;
    bool list_word(int side, const std::string& text, WordEnd& e, WordLine& w) const;
    void word_find();
    bool home_word(int part, WordEnd& e, WordLine& w) const;
    bool np_word(int part, WordEnd& e, WordLine& w, int slot = -1) const;
    Rect word_box(const TextStyle& st, const std::string& line, int x, int base) const;
    void word_add(const WordEnd& list, const WordEnd& page, bool fades);
    void up_find();
    void push_word(Frame& f, uint16_t first, int k, const Fly& at, Rect view) const;
    bool wipe_word(Frame& f, uint16_t first, int k, const Fly& at, Rect view, bool over) const;
    void draw_word(Frame& f, uint16_t first, int k, const Fly& at, Rect view) const;
    void word_quad(Frame& f, uint16_t id, const WordEnd& e, Rect src, const Fly& at, int a, Rect view) const;
    void word_line(Frame& f, uint16_t first, const PageMove::Word& w, const Fly& at, Rect view) const;
    void up_ops(Frame& f, uint16_t first, int64_t now, bool live) const;
    bool lock_still() const { return lk_.on && up_ && !lock_moves(); }
    void lock_run(bool on, int64_t now);
    void lock_step(int64_t now);
    double lock_d(int64_t now) const;
    fx lock_part(double from, double to) const;
    Rect lock_goal() const;
    bool lock_flies() const;
    void lock_ops(Frame& f, uint16_t first, int64_t now, bool live) const;
    void lock_page(Frame& f, uint16_t first, int64_t now, bool live, double front, const PushRow* old, int no,
                   int under) const;
    void lock_status(Frame& f, uint16_t first, Rect view) const;
    void lock_cover(Frame& f, uint16_t first, fx x, fx y, fx w, Rect view, int64_t now) const;
    void paint_lock(Canvas& c) const;
    void push_ops(Frame& f, uint16_t first, int64_t now, bool live) const;
    void push_move(Screen s, uint32_t item, int64_t now, Rect from, bool ring, Hit hit = Hit::None,
                   bool carry = false);
    void bump(Pl& p, Rect r);
    void bump_parts(Pl& p, const Rect* parts, int n);
    struct TArea {
        Rect owed, held, late;
    };
    static constexpr std::array<uint8_t, kTRows> t_rows()
    {
        std::array<uint8_t, kTRows> out{};
        for (int k = 0; k < kTRows; k++) {
            int slot = k / kTRowsSlot, hot = slot < kDevHot ? kTHot + slot : kTAreas;
            out[(size_t)k] = (uint8_t)(k % kTRowsSlot < kTRowsWords ? slot : hot);
        }
        return out;
    }
    static constexpr int kLyrHeld = 2, kLyrOpen = 96, kLyrSeen = 32, kLyrPieces = 4;
    static constexpr int kLyrOutMs = 800, kGoalMs = 3000, kTapInMs = 80, kTapMs = 600;
    struct LyrStop {
        int32_t at = 0, end = 0;
        int x0 = 0, x1 = 0;
        bool left = false;
    };
    struct LyrSpan {
        int x0 = 0, x1 = 0;
    };
    struct LyrRow {
        GlyphRun run;
        int x = 0, w = 0, y = 0, low = 0;
        bool small = false, whole = false;
        double edge = 1;
        int tick = 0;
        std::vector<LyrStop> stops;
    };
    struct LyrLine {
        int64_t ms = 0;
        int h = kTRowH, main = 0;
        bool laid = false, whole = false, gap = false;
        std::vector<LyrRow> rows;
    };
    struct LyrText {
        uint32_t track = kNone, rev = 0;
        int32_t offset = 0;
        bool timed = false, look = false;
        std::vector<LyrLine> lines;
    };
    struct LyrCell {
        int text = -1, line = 0, row = 0;
        uint32_t ver = 0;
        int64_t in = -1, at = -1;
        int rank = 0;
        double rail = 0;
        bool miss = false, late = false, lean = false;
    };
    struct LyrLight {
        int line = -1;
        double from = 0;
        int64_t at = 0;
        bool on = false;
    };
    struct LyrAt {
        int text = 0, line = 0, row = 0, y = 0;
        double a = 0;
        int rank = 0;
    };
    struct LyrRun {
        bool on = false, pressed = false, hand = false, far = false, done = false, pays = false, times = false,
             paid = false, away = false, out = false, fills = false, under = false, quit = false,
             tired = false, pair = false, gone = false;
        int cur = 0, last = -1, ref = 0, was_ref = 0, ms = 1, lit = -1, goal = -1, tap = -1;
        int old_ref = 0, old_lit = -1;
        double y = 0, from = 0, was_y = 0, old_y = 0;
        int64_t out_at = -1, look_at = -1, into = 0, old_into = 0;
        int64_t at = -1, still = 0, goal_at = -1, tap_at = -1, pair_at = -1, edge_at = -1;
        int tick = 0;
        bool edges = false;
        uint64_t words = 0;
        int hold = -1;
        int64_t arm = -1, hold_at = -1, hold_out = -1, hold_last = 0;
        double hold_g0 = 0;
        int32_t hold_ms = 0;
        LyrText text[3];
        LyrCell cell[kTRows];
        LyrLight light[4];
    };
    bool lyric_have() const;
    bool lyric_own_text() const;
    bool lyric_pair() const;
    bool lyric_rests() const;
    bool lyric_keeps() const;
    int lyric_kept() const;
    void lyric_claim();
    void lyric_give();
    void lyric_yield();
    void lyric_pay(int64_t now);
    void lyric_return(int64_t now);
    void lyric_load(int64_t now);
    void lyric_times();
    void lyric_line(int k);
    static int lyric_step_of(const LyrLine& l);
    void lyric_stops(int k, LyrRow& r);
    static int lyric_spans(const LyrRow& r, int64_t into, LyrSpan* out, int most);
    static int lyric_pieces(const LyrRow& r, const LyrSpan* s, int n);
    uint64_t lyric_words(int64_t& due) const;
    void lyric_lay(int ref, double at);
    double lyric_way(int from, int to) const;
    double lyric_place(int64_t now) const;
    void lyric_go(int ref, double y, int ms, int64_t now);
    int lyric_next(int64_t sung) const;
    int lyric_after(int k) const;
    double lyric_lit(int line, int64_t now) const;
    void lyric_light(int line, int64_t now);
    int lyric_set(int text, int ref, double at, LyrAt* out, int n, int most, bool rests = false) const;
    void lyric_edges(int64_t now);
    int lyric_seen(int64_t now, LyrAt* out, int most) const;
    int lyric_cell(int text, int line, int row) const;
    int lyric_spare(const std::bitset<kTRows>& used) const;
    void lyric_paint(int64_t now, bool all);
    void lyric_whole(int64_t now);
    bool lyric_ready() const;
    bool lyric_presses() const { return lyr_.on && lyr_.pressed && down_ && !busy(); }
    void lyric_late(Rect box, bool owed);
    bool lyric_lates() const;
    void lyric_again();
    void lyric_bump(const std::bitset<kTRows>& cells);
    void lyric_press(int64_t now);
    void lyric_open(int64_t now);
    void lyric_down(const Target& t, int64_t now);
    void lyric_hold(int64_t now);
    void lyric_shut(int64_t now);
    bool lyric_opened() const
    {
        return lyr_.hold >= 0 && lyr_.hold_out < 0 && lyric_side(sides_[front_]) && !busy();
    }
    void lyric_unhold();
    void lyric_offset();
    double lyric_grown(int64_t now) const;
    int lyric_cut(int64_t now) const;
    int lyric_shift(int line, int64_t now) const;
    Rect lyric_held(int64_t now) const;
    void lyric_swap(int64_t now);
    int64_t lyric_lean_at(const LyrCell& c) const;
    bool lyric_begun(int64_t now, bool still) const;
    void lyric_turn(int64_t now);
    void lyric_end();
    void lyric_look(int64_t now);
    void lyric_own(int keep);
    bool lyric_devs() const;
    void lyric_lend(int64_t now);
    bool lyric_quits(int64_t now) const;
    void lyric_quit(int64_t now);
    bool lyric_hides(int64_t now) const;
    bool lyric_lies(int64_t now) const { return lyric_hides(now) || (lk_.on && !lock_moves()); }
    int lyric_slot() const { return tm_.to >= 0 ? tm_.to : line_slot_; }
    double lyric_share(int64_t now) const;
    double lyric_bend(const LyrAt& at, int64_t now) const;
    double lyric_lean(const LyrAt& at, int64_t now) const;
    int lyric_ranks(LyrAt* row, int n) const;
    void lyric_head(Frame& f, uint16_t first, int side, int64_t now) const;
    void lyric_lines(Frame& f, uint16_t first, int64_t now) const;
    void lyric_wait(int64_t now);
    bool lyric_even(int64_t now);
    void lyric_step(int64_t now);
    void lyric_rest();
    void lyric_follow(int64_t now);
    void lyric_grab(int64_t now);
    void lyric_drag(int64_t now);
    void lyric_scroll(int64_t now);
    Act lyric_tap(const Target& t, int64_t now);
    double lyric_tapped(int64_t now) const;
    Rect lyric_rect(int line) const;
    bool lyric_turns() const;
    bool lyric_moves(int64_t now) const;
    bool lyric_runs(int64_t now) const;
    int64_t lyric_wake(int64_t now) const;
    std::string lyric_time() const;
    int lyric_top(const LyrAt& at) const;
    void lyric_op(Frame& f, uint16_t& id, const LyrAt& at, Rect clip, int64_t now) const;
    void lyric_ops(Frame& f, uint16_t first, int page) const;
    double lyric_clock(int64_t now) const;
    int lyric_in_ms(int64_t now) const;
    void lyric_loads(Frame& f, uint16_t id, int x, int y, Rect view) const;
    void lyric_run_ops(Frame& f, uint16_t first, int64_t now) const;
    void paint_lyric(Canvas& c) const;
    bool t_owns(int area, Rect r) const;
    void t_bump(int area, Rect r);
    void t_flush(Rect TArea::*from);
    void t_late(Rect box, bool owed);
    void rows_bump(Pl& p, Rect* slots, int n, bool art);
    bool row_old(const Pl& p, Rect slot, bool art) const;
    void bump_ink(Pl& p, Rect ink, Rect more = {});
    void bump_page_ink(int side);
    void bump_rows_ink(int side);
    void narrow_bump();
    int page_foot(const Side& sd) const;
    int rows_foot(const Side& sd) const;
    void bump_form(Form k);
    void form_show(Form k, board::Span span, int64_t now);
    void form_step(int64_t now);
    void form_drop();
    void form_clear(Form k);
    const FormRun& form_last() const { return form_next_.kind != Form::None ? form_next_ : form_; }
    const FormRun& form_take() const { return form_next_.kind == Form::Menu ? form_ : form_last(); }
    int64_t form_land(const FormRun& r) const;
    int64_t form_out_at(const FormRun& r) const;
    int64_t form_end(const FormRun& r) const;
    int form_pose(const FormRun& r, int64_t now) const;
    Rect form_box(const FormRun& r) const;
    Rect form_rect(int64_t now) const;
    Form form_hit(const Event& e, int64_t now) const;
    bool card_holds(int64_t now) const;
    static int64_t tab_hold(Tab k);
    bool tab_shows(Tab k) const { return (tb_.turn >= 0 ? tb_.to : tb_.now).kind == k; }
    bool tab_stays(Tab k) const { return tab_shows(k) && tb_.out < 0; }
    bool tab_holds() const { return tab_stays(Tab::Hold) && (tb_.turn >= 0 ? tb_.to : tb_.now).word == kWordHold; }
    bool tab_told() const;
    bool tab_blocked(int64_t now) const;
    int tab_full(const TabWords& t, int64_t now) const;
    int tab_wide(const TabRun& t, int64_t now) const;
    Rect tab_box(const TabRun& t, int64_t now) const;
    Rect tab_box(int64_t now) const { return tab_box(tb_, now); }
    static board::Span tab_rows(const TabRun& t, int64_t now);
    fx tab_g(int64_t now) const;
    int64_t tab_due() const;
    bool tab_moves(int64_t now) const;
    void tab_ask(TabWords t, board::Span rows, int64_t now);
    void tab_begin(const TabAsk& a, int64_t now);
    void tab_out(int64_t now);
    void tab_rush(int64_t now);
    void tab_free();
    void tab_drop();
    void tab_step(int64_t now);
    int64_t tab_wake(int64_t now) const;
    void tab_fades(Frame& f, uint16_t id, const TabRun& t, Rect c, bool whole, int64_t now) const;
    void tab_text(Frame& f, uint16_t id, const TabWords& t, int x0, Rect c, Rect clip, int a) const;
    void tab_ops(Frame& f, uint16_t first, const TabRun& t, int64_t now, int edge) const;
    void vol_number(Frame& f, uint16_t& id, fx cx, int mid, fx vw, int a, Rect clip, int64_t now) const;
    fx level_g(int64_t now) const;
    void level_turn(int64_t now);
    void hold_fades(Frame& f, uint16_t id, Rect card, int a) const;
    bool busy() const { return move_.kind != Kind::None || move_.cut; }
    bool running() const { return move_.kind != Kind::None && move_.at >= 0; }
    int swipe_span() const
    {
        return sw_.side == SwipeSide::Bottom ? kUpWay : sw_.side == SwipeSide::Rows ? kQueueWay : kPortraitW;
    }
    int swipe_in(const Event& e) const;
    int swipe_across(const Event& e) const;
    bool swipe_grabs(const Event& e) const;
    bool swipe_start(const Event& e, int64_t now);
    bool swipe_follow(const Event& e, int64_t now);
    void swipe_turn(int64_t now);
    void swipe_begin(SwipeSide side, int lat, int goal, int64_t now);
    void swipe_out(int goal, int64_t now);
    void swipe_grab(const Event& e, int64_t now);
    void swipe_move(const Event& e, int64_t now);
    Act swipe_lift(const Event& e, int64_t now);
    void swipe_run(bool on, int64_t now);
    static double run_gap(double gap, int64_t t);
    static double run_ms(double left, double span, double toward);
    static double run_at(double from, double to, double v, double ms, double t);
    std::vector<PageId> swipe_take(int64_t now);
    void swipe_step(const Now& nw, int64_t now);
    double swipe_d(int64_t now) const;
    fx swipe_u() const;
    fx swipe_p() const;
    bool stacks(const Side& sd) const
    {
        return (art_list(sd) || text_list(sd)) && !fed(sd) && !sign_page(sd) && !cols_side(sd) && !pr_.bare &&
               sd.screen != (int)Screen::View;
    }
    int swipe_lines(int side, Rect band, Rect* out, int* inks = nullptr) const;
    void swipe_ops(Frame& f, uint16_t first, int64_t now, bool live) const;
    struct Tilt {
        double lean = 0, slide = 0;
    };
    static Tilt tilt_of(int d, int w);
    static constexpr Rect kTiltCut{kScreen.x0, px_of(tok::rail_statusH), px_of(tok::rail_x0), kScreen.y1};
    void tilt_quad(Frame& f, Op o, const Tilt& t, bool tone, Rect cut = kTiltCut) const;
    static bool trim_src(Op& o, Rect r, int dx);
    void slant(Frame& f, Op o, Rect r, double share, int w) const;
    static double pull_pow(int y0, int y1, int line);
    double pull_take(int64_t now) const;
    double pull_give(int64_t from, int64_t now) const;
    double pull_share(int y0, int y1, int64_t now) const;
    int pull_off(int y0, int y1, int64_t now) const;
    void pull_line(int y, int64_t now);
    void tilt_fill(Frame& f, const Op& o, Rect r, const Tilt& t, bool tone, Rect cut = kTiltCut) const;
    Op plain_op(int side, Rect at) const;
    bool comes() const { return running() && !sw_.on && !wipes(); }
    fx come_v(int64_t now) const;
    int grow_from() const { return move_.kind == Kind::Back ? move_.to : move_.from; }
    static bool runs(int64_t at, int64_t now, int ms) { return at >= 0 && now - at < ms; }
    int veil(int64_t now) const;
    bool answering(int64_t now) const;
    bool finger_leads() const;
    bool key_leads() const { return now_.seek && now_.seek_key >= 0; }
    bool idles() const;
    void idle_start(int64_t now);
    void idle_step(int64_t now);
    bool bar_rests(int64_t now) const;
    fx tab_weight(int64_t now) const;
    fx roll_pose(int64_t now) const;
    void vol_roll(int pct, int64_t now);
    void vol_step(int64_t now);
    int press_end_x(const Side& sd) const;
    Rect press_rows(const Side& sd, int row, int dy = 0) const;
    int press_left(int64_t now) const;
    bool press_band(int64_t now, Rect& band) const;
    bool press_moving(int64_t now) const;
    bool press_owes(int64_t now) const;
    struct Dip {
        Target t;
        int side = -1, x = 0, y = 0;
        int64_t at = -1, out = -1;
        fx from = 0;
    };
    bool dips(const Side& sd, const Target& t) const;
    void dip_start(const Target& t, int x, int y, int64_t now);
    void dip_end(int64_t now);
    void dip_step(int64_t now);
    fx dip_q(int64_t now) const;
    bool dip_moving(int64_t now) const;
    Rect dip_box() const;
    void dip_matrix(Rect r, fx q, double* m) const;
    bool dip_pose(Frame& f, Op& o, const double* m, double kx, double ky, double x, double y) const;
    Rect dip_map(Rect r, fx q) const;
    void dip_ops(Frame& f, uint16_t first, int n0, int side, int64_t now) const;
    void press_start(int row, int64_t now, bool rests = false);
    bool row_opens(const Side& sd, int row) const;
    void press_paint();
    void press_cancel(int64_t now);
    void press_drop();
    void press_step(int64_t now);
    void press_back(int64_t now);
    void press_ops(Frame& f, uint16_t first, int side, Rect view, bool copy, int64_t now) const;
    bool press_seen(int side, int64_t now, Rect& band) const;
    int press_word(int side, int64_t now) const;
    void press_copy(Frame& f, uint16_t id, Rect clip, int a, int64_t now, int dx = 0) const;
    void press_draw(Frame& f, uint16_t first, int side, Rect b, bool copy, int64_t now) const;
    void menu_head_ops(Frame& f, uint16_t first, const Side& sd, int64_t now) const;
    void hold_clear()
    {
        hold_at_ = mp_.due = -1;
    }
    void hold_arm(Target t, int64_t now);
    void fold_start(const Verbs& v, int64_t now);
    void fold_drop();
    void fold_step(int64_t now);
    void fold_end(int64_t now);
    bool fold_side(int side) const { return fold_.on && fold_.v.side == side; }
    bool fold_held(int side, int row) const
    {
        return fold_side(side) && fold_.out < 0 && !fold_.stay && fold_.v.held.hit == Hit::Row &&
               fold_.v.held.n == row && !art_list(sides_[side]);
    }
    void press_free(int64_t now);
    void press_thin(bool on);
    bool fold_home() const { return fold_.on && home_cover(fold_.v.held.hit); }
    bool fold_closing() const { return fold_.on && fold_.out >= 0; }
    bool fold_keyed() const
    {
        return fold_.on && fold_.out < 0 && !fold_.stay && !fold_.more && fold_down_ == FoldDown::None;
    }
    void fold_freed();
    int fold_lift(int64_t now) const;
    int verb_slot(int i) const;
    int verb_cell(int i) const;
    bool verb_box(int64_t now, Rect& b) const;
    fx verb_hot(int i, int64_t now) const;
    void ctl_sign(Frame& f, uint16_t box, uint16_t id, Rect at, int cell, uint32_t rgb, fx hot, Rect row, int d,
                  int gone) const;
    int ctl_at(int side, int i, int64_t now) const;
    int dots_d(int side, int64_t now, int& gone) const;
    bool fold_moving(int64_t now) const;
    int64_t fold_due() const;
    fx fold_g(int64_t now) const;
    int fold_grown(int64_t now) const;
    int fold_cut(int64_t now) const;
    int fold_edge(int64_t now) const;
    int fold_dy(int side, int row, int64_t now) const;
    int fold_hs(const Side& sd, Rect r) const;
    int hero_dy(const Side& sd) const;
    int fold_top(int64_t now) const;
    Rect fold_map(Rect r, int64_t now) const;
    Rect fold_row(int i, int64_t now) const;
    int fold_at(int x, int y, int64_t now) const;
    Rect fold_art() const;
    bool fold_cover(uint32_t album) const;
    Act fold_event(const Event& e, int64_t now);
    void fold_ops(Frame& f, uint16_t first, int side, Rect view, int64_t now) const;
    void verb_press(int i, int64_t now);
    void verb_take(int i, int64_t now);
    void verb_out(int64_t now);
    void verb_step(int64_t now);
    void bump_slot(Rect r);
#if FD_DEVCTL
    void mark_step(int64_t now);
#endif
    int64_t bar_time(int side, int64_t now) const;
    Rect bar_ops(Frame& f, uint16_t id, Rect track, Rect clip, int64_t t, bool up = false, int a = 256) const;
    int turn_dy(int64_t now) const;
    static Rect veil_box(Rect at, int v);
    int newest() const
    {
        if (tm_.next >= 0 || tm_.to >= 0)
            return tm_.next >= 0 ? tm_.next : tm_.to;
        return rv_.next >= 0 ? rv_.next : rv_.to >= 0 ? rv_.to : line_slot_;
    }
    void track_ask(int to, int64_t now);
    void track_land(int64_t now);
    static constexpr int kSlotNp = 1, kSlotRows = 2, kSlotHero = 4, kSlotAll = 7;
    struct NextSlot {
        int slot = -1, done = 0, tries = 0;
        int64_t at = 0;
    };
    struct LateSlot {
        int slot = -1, bits = 0;
        int64_t at = 0;
    };
    bool same_drawn(const Now& a, const Now& b) const;
    bool slot_live(int i) const;
    bool texts_ready(const Slot& s, int bits, Need need) const;
    bool hero_shown() const;
    void hero_mark(Rect r);
    void slot_mark(int slot, int bits);
    void slot_ask(int slot, int bits, int64_t now);
    void late_step(int64_t now);
    void next_step(int64_t now);
    static int set_rows(const Now& n);
    static bool row_heard(const Now& n, int k)
    {
        int at = n.next_n + (n.next_end ? 1 : 0);
        return k >= at && k < at + n.heard_n;
    }
    static bool row_song(const Now& n, int k) { return k < n.next_n || row_heard(n, k); }
    bool nothing(const Slot& sl) const
    {
        return !sl.now.valid && !sl.now.phone && shown_.home.songs[0].thing != Thing::None;
    }
    bool nine_on() const { return nothing(slots_[line_slot_]) && shown_.card.picture.empty(); }
    Rect nine_rect(Rect art, int i) const;
    uint32_t lone_track() const;
    void nine_ops(Frame& f, uint16_t first, Rect art, Rect view) const;
    void heard_label(Frame& f, uint16_t first, int dy, Rect clip) const;
    static bool line_on(const Now& n) { return n.valid || n.phone || n.due; }
    const std::string& np_text(const Slot& sl) const;
    static bool same_row(const Now& a, int i, const Now& b, int j);
    static bool same_rows(const Now& a, const Now& b);
    static bool rows_moved(const Now& a, const Now& b);
    int64_t next_secs(const Slot& sl, int k, int64_t second) const;
    static std::string next_text(int64_t secs);
    int next_time_w(const Slot& sl, int k) const;
    static int64_t count_at(int64_t a, int64_t b, fx p) { return a + (((b - a) * p + kHalf) >> kFxBits); }
    bool seek_runs(int64_t now) const;
    void seek_note(const Now& nw, int64_t at, int64_t now);
    Count counting(int64_t now) const;
    int times_left(const Count& c, int lo, int hi, int d = 0) const;
    int next_y(int y, const PullPose& p) const;
    int times_w64(std::string_view s) const;
    void count_ops(Frame& f, uint16_t& id, const std::string& s, int x, int base, bool right, Rect clip, uint32_t rgb,
                   int a = 256) const;
    void next_times(Frame& f, uint16_t& id, int side, const Count& c, Rect clip, Rect band, uint32_t rgb, int a,
                    int64_t now) const;
    uint16_t line_times(Frame& f, uint16_t id, bool on_np, const Count& c, int dy, Rect clip, uint32_t rgb,
                        int alpha = 256) const;
    void notice(const std::string& line, int64_t now, board::Span rows);
    std::string elapsed(const Slot& sl) const;
    std::string np_time(const Slot& sl) const;
    void wait_step(const Now& nw, int64_t now);
    void wait_again(int64_t now);
    void wait_word(bool on, int64_t now);
    bool wait_held(int64_t now) const;
    bool wait_side() const;
    bool wait_calm(int64_t now) const;
    bool wait_free(int64_t now) const;
    int64_t wait_wake(int64_t now) const;
    Rect wait_block(int64_t now) const;
    void wait_box(Frame& f, uint16_t first, int64_t now) const;
    void idle_hold(bool on, int64_t now);
    bool idle_left(int64_t now) const;
    void band_times(Frame& f, uint16_t& id, Rect clip, uint32_t rgb, int a, int64_t now) const;
    int menu_d(int64_t now) const;
    int times_d(int side, int64_t now) const;
    int times_w(const Slot& sl) const;
    void menu_times(Frame& f, uint16_t first, int64_t now) const;
    int tab_w64(const TextStyle& st, const std::string& s) const;
    void next_lines(Canvas& c, const Slot& sl, int k, int top, int tx, int x1, bool press) const;
    void bump_set(int slot);
    void bump_times(int slot);
    int next_cell(uint32_t track) const;
    void next_cells();
    bool next_ready(const Now& n, int& cell) const;
    bool np_side(const Side& sd) const { return sd.screen == (int)Screen::Np && !sd.narrow; }
    int next_set() const { return tm_.at >= 0 ? tm_.to : rv_.at >= 0 ? rv_.to : line_slot_; }
    bool row_late(int k) const { return tm_.late >> k & 1; }
    static int late_at(int k)
    {
        return ms_of(tok::rail_pageMs) + ms_of(tok::rail_stripLag) + ms_of(tok::rail_swapGap) * k;
    }
    bool row_busy(int k) const { return rv_.to >= 0 || (tm_.at >= 0 && (tm_.shift == 0 || row_late(k))); }
    int64_t swap_end(int k) const;
    bool np_pressed() const
    {
        return press_.painted >= 0 && !press_.carry && press_.side >= 0 &&
               sides_[press_.side].screen == (int)Screen::Np;
    }
    bool press_waits() const { return tm_.at >= 0 && press_.lift > tm_.at; }
    int press_set() const { return press_.carry && tm_.at >= 0 && !press_waits() ? tm_.from : next_set(); }
    void rows_plan(const Now& a, const Now& b, int n);
    const RowsPlan* plan_at(int64_t now, int64_t& t) const;
    bool plan_time(int k, bool carried, int64_t now, int& x, fx& p, bool& late) const;
    void rows_hurry(int64_t now);
    int64_t rows_t(int64_t now) const;
    void lean_ops(Frame& f, int from, int d, Rect cut) const;
    void rows_ask(const Now& nw, int64_t now);
    void rows_step(int64_t now);
    void rows_land(int64_t now);
    int rows_shift_dy(int64_t now) const;
    void next_parts(const Slot& sl, int k, int y, Rect* b, int tx = px_of(tok::rail_nextTextX),
                    int x1 = px_of(tok::rail_contentX1), int side = kNextSide) const;
    void next_ops(Frame& f, uint16_t first, int side, int64_t now) const;
    void next_row_ops(Frame& f, uint16_t& id, uint16_t layer, int set, int k, int y, Rect clip, bool text, int a = 256,
                      int dx = 0, int side = kNextSide) const;
    void narrow_rows_ops(Frame& f, uint16_t first, uint16_t layer, int a, int64_t now, int dx = 0) const;
    int64_t song_wake(int64_t now) const;
    int fill_top(int64_t now) const;
    fx level_now(int64_t now) const;
    int fill_rest(const Slot& sl) const { return kPortraitH - fill_px(sl.pos, sl.len, kPortraitH); }
    int fill_a(int64_t now) const;
    int64_t drag_ms(int y) const;
    int drag_top(int64_t now) const;
    void drag_stop(int64_t now, bool hold);
    Rect next_drawn(int k, int64_t now) const;
    void key_step(int64_t now, const Now& nw);
    KeyPick& key_pick_of(uint64_t art, const Image* img);
    void key_refit();
    void tint_land();
    void title_bump(int only = -1);
    bool cell_shows(int cell) const { return cells_[cell].art || cells_[cell].full; }
    bool covers_side(const Side& sd) const
    {
        return art_list(sd) || pick_side(sd) || sd.screen == (int)Screen::Home;
    }
    bool cell_up(int cell) const
    {
        bool list = cell >= kCellRecent && cell < kCellNext && (!running() || sw_.head);
        bool left = list && cell_shows(cell) && art_whole_ && cells_[cell].ver > art_whole_ &&
                    (art_lags_ || down_ || scroll_.moving() || sw_.head);
        art_left_ = art_left_ || left;
        return cell_shows(cell) && !left;
    }
    void cell_ops(Frame& f, uint16_t id, int cell, Rect dst, Rect clip, int a) const;
    uint32_t art_take(int cell) const
    {
        art_late_ = art_late_ || cells_[cell].ver > art_whole_;
        return art_gen_;
    }
    int np_split(int k) const;
    uint32_t np_ink(const Slot& sl, int box) const;
    void cell_roles(int base, int* map, const uint32_t* ids, bool phone, uint64_t key, bool card, int from, bool hold);
    const Entry& dest() const;
    bool key(int side, const Entry& e);
    void cells_for(int side);
    void photos_step();
    void two_covers();
    bool side_whole(int side, uint16_t& id, uint32_t& v) const;
    bool grow_ready(const Now& nw, int& cell) const;
    bool lent_waits() const;
    bool cover_ready(int c0, int c1, uint32_t id, bool track, int& cell, uint64_t photo = 0) const;
    bool waited(int64_t asked) const { return asked >= 0 && frame_now_ - asked > kMoveWaitMs; }
    void side_cells(const Side& sd, std::bitset<kCells>& out) const;
    Rect left_box(bool rows = true) const;
    bool art_copied(int64_t asked) const;
    bool cover_none(int cell, bool late) const;
    bool flight_veiled() const;
    int flight_cell() const
    {
        return move_.face ? face_cell_ : move_.cell == kCellNp ? np_flight() : (int)move_.cell;
    }
    bool flown(int side, Rect at) const
    {
        if (lk_.on)
            return lk_.pic && side == front_ && same_rect(at, lock_goal());
        return running() && move_.pic &&
               same_rect(at, side == grow_from() ? move_.rest : move_.dst) && !cells_[flight_cell()].lost;
    }
    int np_flight() const
    {
        return tm_.to >= 0 && sides_[move_.from].screen == (int)Screen::Np ? tm_.np_from : np_cell_[0];
    }
    int length(Kind k) const;
    int come_lat(int64_t now) const;
    void ask(Kind k, int64_t now);
    void settle();
    void cut();
    void home_back(bool kept);
    void thaw();
    bool wipes() const { return move_.kind == Kind::In || move_.kind == Kind::Out; }
    bool quiet(int64_t now) const
    {
        return move_.kind == Kind::Out ||
               (move_.kind == Kind::In && (move_.at < 0 || now < move_.at + ms_of(tok::rail_answerMs)));
    }
    int64_t in_wake(int64_t now) const;
    int rail_dx(int64_t now) const;
    void screen_ops(Frame& f, uint16_t first, int64_t now) const;
    void make_canvas();
    void write_marks();
    void write_digits();
    void write_letters();
    void write_words();
    void write_home_words();
    bool scrub_list(const Side& sd) const;
    int row_letter(const Side& sd, uint32_t row) const;
    void scrub_start(const Side& sd, int64_t now);
    void scrub_move(fx y, int64_t now);
    void scrub_end(int64_t now);
    void scrub_jump(int64_t now);
    void whole_read(uint16_t id);
    void scrub_step(int64_t now);
    void scrub_ops(Frame& f, uint16_t first, int64_t now) const;
    void scrub_dim(Frame& f, int n0) const;
    Rect scrub_tile(int64_t now) const;
    void paint_scrub(Canvas& c) const;
    std::vector<PageId> drop_from(size_t at);
    uint64_t key_of(Screen s, uint32_t item) const;
    uint32_t item_of(Screen s, uint64_t key) const;
    void refind(int64_t now);
    void want(int cell, uint32_t id, bool track, uint64_t key = 0, uint64_t photo = 0);
    void want_card(int cell);
    void write_cells();
    bool cell_first(int i) const;
    int small_host(int cell) const;
    bool waking(int64_t now) const;
    static constexpr int kFirstMost = 500;
    bool glass_moves(int64_t now) const
    {
        return glass_on() && (glass_.level_at >= 0 || (glass_.at >= 0 && now < glass_.end));
    }
    double glass_level(int64_t now) const;
    void glass_turn(bool rise, int64_t now);
    int64_t glass_wake(int64_t now) const;
    GlassGo glass_go() const;
    void glass_arrive();
    uint32_t rail_ink() const;
    uint32_t pane_sub() const { return glass_on() ? roles_.light : roles_.text2; }
    uint32_t toast_sub() const { return glass_on() ? roles_.light : roles_.toast_sub; }
    uint32_t rail_rgb() const { return glass_on() ? roles_.dark : roles_.rail; }
    int glass_depth() const;
    void glass_parts(Frame& f, uint16_t first, const GlassLook& k) const;
    void glass_step(int64_t now);
    void glass_make(int cell, uint64_t key);
    void glass_land();
    bool copy_cell(int to);
    int twin_cell(int to) const;
    bool art_calm() const;
    bool art_soon(int cell) const;
    bool next_down() const;
    std::string fit(const TextStyle& st, const std::string& s, int w64) const;
    int draw_line(Canvas& c, const TextStyle& st, const std::string& s, int x, int base, uint32_t rgb,
                  bool right) const;
    void draw_high(Canvas& c, const TextStyle& st, const std::string& s, int x, int base, uint32_t rgb, int room) const;
    int digit_w64(const TextStyle& st) const;
    int draw_tabular(Canvas& c, const TextStyle& st, const std::string& s, int x, int base, uint32_t rgb,
                     bool right) const;
    void side_ops(Frame& f, uint16_t first, int side, Rect band, int64_t now, bool live,
                  int a = 0, fx k = kOne) const;
    void flight_ops(Frame& f, uint16_t first, int64_t t, const Fly& at, Rect view, int64_t now) const;
    int fade_a(int64_t t) const;
    HeroSrc hero_src() const;
    void home_ops(Frame& f, uint16_t first, int side, int64_t now, bool live) const;
    void square_ops(Frame& f, uint16_t cell, uint16_t name, Rect r, int side, Rect view = kScreen, int dx = 0) const;
    void np_ops(Frame& f, uint16_t first, int side, Rect band, int64_t now, bool live) const;
    void np_page(Frame& f, uint16_t first, int side) const;
    void np_cover(Frame& f, uint16_t first, int side, int64_t now, bool stands = false) const;
    void np_lines(Frame& f, uint16_t first, int side, Rect band, int64_t now) const;
    int np_dy(int side, int64_t now) const;
    void album_cover(Frame& f, uint16_t first, int side) const;
    void list_ops(Frame& f, uint16_t first, int side, Rect band, int64_t now) const;
    void rail_ops(Frame& f, uint16_t first, int64_t now, bool live) const;
    void form_ops(Frame& f, uint16_t first, int64_t now) const;
    void track_ops(Frame& f, uint16_t first, int64_t now) const;
    void track_lines(Frame& f, uint16_t first, uint16_t times, int64_t now, const LockAt* lock = nullptr) const;
    void track_cover(Frame& f, uint16_t first, int cell, Rect art, Rect view, int64_t now) const;
    bool list_turns(const Side& sd) const;
    void list_ask(int64_t now);
    void list_cancel();
    bool list_plan();
    uint64_t list_sign(const Side& sd, int row) const;
    int list_dy(int side, int row, int64_t now) const;
    int list_lean(int side, int row, int64_t now) const;
    void list_gone(Frame& f, uint16_t first, int64_t now) const;
    void list_count(Frame& f, uint16_t first, int64_t now) const;
    bool list_runs() const { return move_.kind == Kind::Rows && running(); }
    bool track_squares() const;
    Look cover_look() const;
    void cover_late(int64_t now);
    bool cover_runs(int64_t now) const;
    static Rect strip_cut(Rect art, int64_t t, bool prev);
    void strip_key(Frame& f, uint16_t first, Rect art, Rect view, int64_t t, bool prev, uint32_t rgb) const;
    void paint_page(Canvas& c, const Side& sd) const;
    void paint_status(Canvas& c, int right = px_of(tok::rail_contentX1)) const;
    void paint_battery(Canvas& c, int right, int dy, const std::string& word, PowerSign power,
                       uint32_t ink) const;
    std::string battery_word() const;
    Rect battery_box(int right = px_of(tok::rail_contentX1)) const;
    Rect battery_level() const;
    void paint_power(Canvas& c, int right, int dy, PowerSign p, uint32_t ink) const;
    void paint_home(Canvas& c, const Side& sd) const;
    void paint_hero(Canvas& c) const;
    void paint_form(Canvas& c) const;
    void hero_text(Canvas& c, int x, int oy, const std::string& title, const std::string& artist,
                   const std::string& third, int w = kHeroSlotW) const;
    void paint_header(Canvas& c, const Side& sd) const;
    void paint_album(Canvas& c, const Side& sd) const;
    void paint_rows(Canvas& c, const Side& sd) const;
    void row_lines(Canvas& c, const Side& sd, const Item& it, int top, int dx, bool press) const;
    void paint_press(Canvas& c) const;
    void paint_name(Canvas& c, const Side& sd) const;
    void paint_np(Canvas& c) const;
    void paint_np_narrow(Canvas& c, const Slot& sl, int x1, int oy) const;

    Fonts& fonts_;
    TileCache& tiles_;
    UiStyle style_ = UiStyle::Base;
    ColorScheme scheme_ = board::kStyleScheme;
    bool black_ = board::kBackgroundRow, dynamic_ = false, tint_shown_ = false;
    Roles roles_, tint_to_;
    uint32_t tint_from_ = 0, pick_seen_ = 0;
    uint64_t tint_art_ = 0;
    int64_t tint_at_ = -1;
    KeyPick picks_[kPicks];
    Lib lib_;
    Status status_;
    Home home_;
    Now now_;
    Card card_;
    Lib found_;
    std::vector<Entry> stack_{Entry{}};
    fx down_x_ = 0, down_y_ = 0, band_y_ = 0;
    bool down_ = false, bands_ = true, band_low_ = false, down_hit_ = false;
    Target down_t_;
    uint64_t down_id_ = 0;
    std::string down_dev_;
    HomeArt home_src_;
    Songs heard_;
    uint32_t heard_lib_ = 0;
    std::vector<DevRun> devs_;
    std::string dev_hot_[kDevHot];
    uint32_t dev_ver_ = 0;
    bool devs_live_ = false, nothing_ = false;
    Gesture edge_, drag_;
    Scroll scroll_{ScrollKind::Rail};
    int64_t dragged_ = -1;
    bool home_lim_ = false;
    Velocity vel_;
    Press press_;
    Dip dip_;
    mutable Rect press_drawn_;
    VerbRun verb_;
    mutable Rect verb_drawn_;
    RowFold fold_;
    Target hold_t_;
    FoldDown fold_down_ = FoldDown::None;
    int64_t hold_at_ = -1, down_at_ = -1, fold_from_ = -1;
    int verb_act_ = -1;
    mutable int press_x_ = -1;
    mutable bool sq_rings_ = false, scaled_ = false, pushes_ = false;
    bool tap_ok_ = true;
    std::vector<PageId> left_;
    PlayAsk play_ask_;
    Pl pl_[kPls];
    std::array<uint8_t, kTRows> t_own_ = t_rows();
    TArea t_area_[kTAreas];
    bool t_pair_ = false;
    LyrFeed lyf_;
    LyrRun lyr_;
    int64_t lyr_ask_ = -1, lyr_look_ = -1;
    uint32_t lyr_wish_ = kNone;
    bool lyr_find_ = false, lyr_sure_ = false;
    Side sides_[2];
    int front_ = 0;
    pos64 home_pos_ = -1;
    mutable PushMemo memo_[2];
    uint32_t shared_gen_ = 0, lib_gen_ = 0, songs_gen_ = 0;
    PageMove move_;
    SwipeRun sw_;
    WaitRun wt_;
    bool loads_ = false;
    LockRun lk_;
    bool up_ = false, unlocked_ = false;
    bool soft_back_ = false, soft_home_ = false, haste_ = false;
    std::string in_by_;
    int ahead_ = 0;
    bool landed_ = false, drawn_ = false, posted_ = false, dark_ = false, first_ = false;
    int64_t lit_at_ = -1, woke_at_ = -1, seen_at_ = -1;
    Now prov_;
    uint32_t prov_from_ = kNone, prov_id_ = 0;
    bool prov_on_ = false, primed_ = false, prov_cut_ = false;
    int64_t turn_at_ = -1, veil_at_ = -1, mark_at_ = -1;
    int turn_from_ = 0;
    int veil_from_ = 0, veil_to_ = 0, mark_rings_ = 0;
    int mark_row_ = -1, mark_top_ = 0;
    Rect mark_ring_;
    int digit_w64_[kDigitCells] = {}, number_w64_[kDigitCells] = {}, time_w64_[kTimeCells] = {};
    std::array<int64_t, board::kKeySpans.size()> key_at_{};
    int64_t play_low_at_ = -1;
    fx play_low0_ = 0;
    int line_span_ = -1, vol_ = -1, level_to_ = 0;
    fx level_from_ = 0, tab_w_ = 0, tab_g_ = 0, lv_g_ = 0;
    bool lv_on_ = false;
    int64_t line_at_ = -1, level_at_ = -1, lv_at_ = -1, line_fade_ = -1;
    VolRoll roll_;
    VolDue due_;
    bool swap_ = false, digits_ = false, digits_failed_ = false, digits_said_ = false, held_still_ = false,
         answered_ = false, line_own_ = false, letters_ = false, letters_failed_ = false, letters_said_ = false;
    uint32_t digits_rev_ = 0, letters_rev_ = 0, words_rev_ = 0;
    bool words_ = false, words_failed_ = false, words_said_ = false;
    int hold_w_[kWordCells] = {}, home_word_base_[kMarkWords] = {};
    bool home_words_ = false, home_words_failed_ = false, home_words_said_ = false;
    uint32_t home_words_rev_ = 0;
    TabRun tb_, tl_;
    TabAsk asks_[kTabKinds];
    TabWords tab_text_[kTabTexts];
    bool scrub_arm_ = false, scrub_on_ = false, scrub_low_ = false;
    uint32_t scrub_ver_ = 0, scrub_rows_ = 0;
    int64_t scrub_since_ = -1;
    int scrub_to_ = -1;
    int scrub_n_ = 0, scrub_at_ = -1, scrub_top_ = 0, scrub_y_ = 0, scrub_side_ = -1, scrub_screen_ = -1;
    int64_t scrub_in_ = -1, scrub_out_ = -1;
    std::shared_ptr<const Snapshot> scrub_snap_;
    struct ScrubWas {
        Side side;
        uint32_t ver = 0, whole = 0, letter = 0, fresh[kTextSlots] = {};
        int at = -1, slot = 0;
        bool low = false, ok = false, shown = false, said = false, asked = false;
        uint32_t covers = 0;
    } swas_;
    int scrub_slot_ = 0;
    bool cells_lent_ = false;
    void scrub_drop()
    {
        scrub_snap_.reset();
        swas_ = ScrubWas{};
        scrub_since_ = -1;
    }
    bool sweeps() const { return scrub_on_ || scrub_since_ >= 0; }
    bool sweep_owes() const;
    uint32_t covers_owed() const;
    std::array<uint8_t, kSectionCount> scrub_sec_{};
    std::array<int, kSectionCount> scrub_row_{};
    int64_t rest_at_ = -1, bar_t_ = -1, land_at_ = -1;
    struct IdleBand {
        int64_t at = -1;
        int rise = 0, h = 0;
    };
    std::array<IdleBand, kIdleBands> idle_{};
    int64_t idle_next_ = -1;
    bool idle_held_ = false, idle_out_ = false;
    uint32_t idle_rest_ = 0;
    std::mt19937 idle_rng_;
    Slot slots_[kNpSlots];
    int line_slot_ = 0, line_left_ = 0;
    Now after_;
    NextSlot next_;
    LateSlot late_;
    Rect hero_due_;
    int64_t calm_at_ = -1, next_wake_ = -1;
    TrackMove tm_;
    WipeTail wipe_;
    RowsMove rv_;
    RowsPlan rp_;
    CoverLate cl_;
    ListPlan li_;
    bool scan_ = false;
    std::shared_ptr<const Found> find_;
    FindAct find_act_ = FindAct::Type;
    FindMove fm_;
    int64_t find_rest_ = -1;
    uint32_t row_hand_ = kNone;
    RailDrag rd_;
    SeekRun sk_;
    Target next_t_;
    int64_t next_at_ = -1, seek_to_ = 0;
    uint32_t seek_of_ = kNone;
    int nshow_ = 0;
    HomeHold home_hold_;
    FormRun form_, form_next_;
    std::string hold_title_, hold_artist_;
    Form form_down_ = Form::None;
    int form_ph_ = 0;
    Menu menu_;
    bool menu_down_ = false, menu_carry_ = false;
    int menu_act_ = -1, narrow_ = -1, sq_src_ = -1;
    Wheel wh_;
    PullRun pr_;
    MixRun mx_;
    Quest qu_, qo_, nq_;
    uint32_t qlast_ = 0;
    int ans_y_ = -1;
    int64_t ans_end_ = -1;
    std::vector<Event> replay_;
    int64_t replay_at_ = -1;
    PullFeed pull_, pshow_;
    PullDev pull_dev_;
    std::string pull_held_;
    CtlFeed ctl_feed_;
    CtlRun ctl_;
    int ctl_act_ = -1;
    bool queue_aims_ = false;
    int64_t queue_aim_ = -1, queue_hand_ = -1;
    int ring_from_ = -1;
    bool queue_saves_ = false, queue_shuffles_ = false;
    QueueMark queue_;
    uint64_t queue_seen_ = 0, queue_asked_ = 0;
    std::function<std::shared_ptr<const QueueSet>(int, int)> queue_read_;
    QueueRow queue_tap_;
    bool queue_arm_ = false;
    PullHead head_[2];
    std::string head_clock_, head_battery_;
    PowerSign head_power_{};
    bool pull_long_ = false, pull_reset_ = false, pull_given_ = false, warm_due_ = false;
    uint32_t side_p_ = 0, side_l_ = 0;
    int pull_act_ = -1, pull_lv_ = -1, pull_npct_ = 0, pull_dw64_ = 0, pull_word_base_ = 0, pull_state_base_ = 0;
    Rect pull_speed_word_, pull_speed_[kPullSpeeds];
    Rect pull_word_[kPullWords], pull_state_[kPullStates], pull_digit_[kDigitCells], pull_ten_[kPullTens];
    Rect pull_pct_[kPullPcts], pull_music_, pull_per_;
    Rect power_word_[kPowerWords];
    int pull_pct_v_[kPullPcts] = {}, pull_sleep_max_ = 0;
    bool pulls_ = false, pulls_failed_ = false, pulls_said_ = false;
    uint32_t pulls_rev_ = 0;
    std::array<bool, board::kKeySpans.size()> key_down_{};
    int64_t line_rise_ = -1;
    int line_rise_a_ = 0;
    SeekBand sb_;
#if FD_DEVCTL
    bool mark_on_ = false, mark_drag_ = false;
    int mark_y_ = 0, mark_y0_ = 0, mark_x_ = 0, mark_down_ = 0;
    fx mark_fx_ = 0, mark_fy_ = 0;
    std::string mark_title_, mark_artist_;
    DevSpot dev_at_, dev_from_;
    DevTook dev_took_;
    uint32_t dev_down_ = 0;
#endif
    int want_ = -1;
    int64_t want_to_ = -1;
    SharedRows shared_;
    BandRows bands_of_[2];
    std::vector<BookPlace> books_;
    std::shared_ptr<const TocPages> pages_at_;
    uint32_t shared_hid_ = 0;
    SetModel set_, pages_[kListPageCount];
    SheetRun sheet_;
    bool sheet_late_ = false;
    int64_t rush_at_ = -1;
    bool kb_ride_ = false, kb_gone_ = false, kb_find_ = false, find_shut_ = false;
    double kb_pull_ = 0;
    mutable Rect code_at_;
    void rush_step(int64_t now);
    View view_, vshow_;
    std::shared_ptr<const View> vptr_;
    Entry vent_, vunder_;
    struct ViewBack {
        std::shared_ptr<const View> v;
        uint32_t seq = 0;
        pos64 scroll = 0;
    };
    std::vector<ViewBack> vback_;
    Answer answer_;
    SetPress set_press_, held_set_;
    bool held_set_on_ = false;
    Bar bar_, bshow_;
    int64_t bar_in_ = -1, bar_out_ = -1, bar_move_ = -1, bar_last_ = -1;
    int pre_drag_ = 0, pre_was_ = 0;
    BarRun pre_pull_;
    bool bar_over_ = false;
    fx bar_g0_ = 0, bar_from_ = 0;
    int bar_ink_ = 0, edit_key_ = 0;
    int64_t edit_at_ = -1;
    bool edit_on_ = false;
    std::vector<int> set_tops_, set_secs_;
    int map_was_[2] = {};
    std::array<LevelRun, kLevelRuns> levs_{};
    MapScrub mp_;
    int value_keys_ = 0;
    uint32_t view_in_ = 0, view_out_ = 0;
    int act_row_ = -1, swap_row_ = -1;
    bool back_head_ = false, dead_ = false, ring_said_ = false;
    FieldMove fsel_, pring_;
    struct PickCell {
        int item = -1;
        std::string name;
    };
    PickCell pick_[kPickCells];
    FieldRoll froll_;
    TabValue tval_;
    SetFold set_fold_;
    std::shared_ptr<const SignModel> sgn_;
    std::string sign_text_, sign_word_, read_word_, read_count_;
    uint32_t sign_ver_ = 0;
    SignRun sg_;
    mutable int sign_built_ = 0;
    int sign_posted_ = 0;
    bool sign_cancel_ = false;
    ColModel cols_;
    CurveModel curve_;
    CurveRun cu_;
    CurvePic pic_;
    ColRun col_;
    ColDrag cdrag_;
    ColAct col_act_;
    KeysFeed keys_;
    const FrameSources* keys_src_ = nullptr;
    KeysDraw keys_draw_;
    KbSlide kb_;
    mutable int kb_built_ = 0, code_built_ = 0;
    int kb_posted_ = 0, code_posted_ = 0;
    int np_cell_[kNpCells] = {kCellNp, kCellNp + 1, kCellNp + 2};
    int face_cell_ = kCellNp + kNpCells - 1;
    bool face_on_ = false;
    int hero_cell_[kHeroCells] = {kCellHero, kCellHero + 1, kCellHero + 2};
    RecentMove rm_;
    PinMove pm_;
    int64_t frame_now_ = 0;
    std::function<bool(uint16_t, uint32_t)> whole_;
    std::function<uint32_t(uint16_t, uint32_t)> held_;
    std::function<bool(uint16_t, Rect)> copied_;
    std::function<int(uint16_t)> copy_rows_;
    int64_t copies_at_ = -1;
    std::function<bool(uint16_t, uint32_t, Rect)> copy_ask_;
    std::function<bool(uint16_t, uint32_t, bool)> near_;
    std::function<bool()> keys_near_;
    std::function<bool(uint16_t, uint32_t)> even_;
    std::function<void(Canvas&, PageId, int)> page_paint_;
    Keys shown_;
    Buffer art_{0, 0};
    uint32_t art_gen_ = 0, art_whole_ = 0;
    bool art_lags_ = false;
    mutable bool art_late_ = false, art_left_ = false, text_left_ = false;
    DamageLog art_log_;
    Cell cells_[kCells];
    bool art_owed_ = false, art_holds_ = false;
    Small small_;
    GlassRun glass_;
    bool kasumi_ = false, ground_gpu_ = true;
    Buffer glass_tiles_{0, 0};
    uint32_t glass_gen_ = 0;
    DamageLog glass_log_;
    std::function<bool(bool)> ground_made_;
    mutable int glass_edge_ = -1;
    mutable Rect glass_tab_;
    uint32_t pl_owed_ = 0, photo_seen_ = 0;
    Buffer mark_{0, 0};
    uint32_t mark_gen_ = 0;
    uint32_t seq_ = 0, posted_seq_ = 0, tried_seq_ = 0;
    bool glyphs_due_ = false;
    StyleSrc src_{this};
};

struct NoStyle {
    NoStyle(Fonts&, TileCache&) {}
    bool on() const;
    void choose(UiStyle s, ColorScheme c, bool black);
    bool make_ahead();
    void screen_out(uint32_t ground, int64_t now);
    void screen_in(uint32_t ground, int64_t now);
    bool out_done(int64_t now) const;
    bool out_on() const;
    int64_t in_at() const;
    const std::string& in_held() const;
    void land(int64_t now);
    void set_scheme(ColorScheme c, bool black);
    void set_dynamic(bool on);
    void set_kasumi(bool on);
    void set_ground_gpu(bool on);
    void set_ground_made(std::function<bool(bool two)> made);
    bool glass_wanted() const;
    bool glass_on() const;
    ColorScheme scheme() const;
    bool black() const;
    uint32_t ground() const;
    void set_lib(const Lib& l);
    void set_dark(bool on, int64_t now);
    void set_light(int64_t at);
    void set_status(const Status& s);
    void set_scan(bool on);
    void set_home(const Home& h);
    void set_now(const Now& n);
    void set_after(const Now& n);
    void set_card(const Card& c);
    void set_menu(const Menu& m);
    void set_ctl(const CtlFeed& c);
    int ctl_act() const;
    int ctl_lit() const;
    void set_queue(const QueueMark& q);
    void set_queue_read(std::function<std::shared_ptr<const QueueSet>(int, int)> f);
    const QueueSet* queue_held() const;
    const QueueRow& queue_tap() const;
    pos64 queue_rest() const;
    void set_shared(const SharedRows& s);
    void set_books(std::vector<BookPlace> b);
    void set_pages(std::shared_ptr<const TocPages> p);
    bool books_held() const;
    bool bands_owed() const;
    void set_settings(const SetModel& m);
    void feed_page(PageId id, const SetModel& m);
    bool rows_held(PageId id) const;
    void keep_press(bool on, int64_t now);
    void lift_press(int64_t now);
    bool take_sheet_due();
    bool take_find();
    void lyrics_come(int64_t now);
    void set_view(const View& v);
    void set_bar(const Bar& b);
    void set_found(std::shared_ptr<const Found> f);
    bool finds() const;
    FindAct find_act() const;
    bool find_tops() const;
    bool find_rests() const;
    bool take_find_shut();
    static bool find_row(int row);
    std::vector<uint32_t> find_tracks(uint32_t row, uint32_t& start) const;
    void set_sign(const SignModel& m);
    void set_cols(const ColModel& m);
    void set_curve(const CurveModel& m);
    const ColAct& col_act() const;
    void aim(int key, const std::string& svc, int64_t now);
    bool rail_fits(const View& v) const;
    bool valuing() const;
    bool value_key(int key, int64_t now);
    bool value_took(int key);
    void key_fresh(int key);
    bool value_vol(int up, int64_t now);
    int value_live() const;
    bool value_typed(int x, int y) const;
    void value_play(int64_t now);
    bool value_close(int64_t now);
    bool lyric_close(int64_t now);
    bool value_due(int64_t now) const;
    bool value_same() const;
    Answer value_answer() const;
    Rect value_number() const;
    bool bar_due(int64_t now) const;
    bool pre_follow(int64_t now);
    bool sign_cancel() const;
    bool sign_clear(int64_t now) const;
    Rect sign_secret() const;
    void set_keys(const KeysFeed& k);
    void set_keys_draw(const FrameSources* s, KeysDraw d);
    void kb_dress(KbDress& d, int& keys, bool hint) const;
    bool keys_up() const;
    bool keys_rest(int64_t now) const;
    bool keys_at(int x, int y) const;
    int keys_drawn() const;
    Rect code_secret() const;
    bool bar_typed(int x, int y) const;
    int set_key_at(int x, int y) const;
    int view_item_at(int x, int y) const;
    int row_of(int key) const;
    int verb_at(int i) const;
    int view_at(int item) const;
    Rect quest_rect(int item) const;
    Rect map_spot(int key) const;
    int set_place(int key) const;
    bool take_held_set(SetPress& out);
    bool viewing() const;
    uint32_t take_view_in();
    uint32_t take_view_out();
    const Answer& answer() const;
    const SetPress& set_press() const;
    bool back_head() const;
    int act_row() const;
    void rise_row(int row);
    const Now& now() const;
    void art_ready();
    void art_wake(int64_t now);
    void set_shown(bool shown, int64_t now);
    void set_lock(bool on, const std::string& clock, const std::string& date, int64_t now);
    void lock_touch(const Event& e, int64_t now);
    void lock_open();
    bool locked() const;
    bool lock_moves() const;
    bool lock_goes() const;
    bool take_unlocked();
    void prepare(int64_t now);
    void prepare_cut(int64_t now);
    bool unready() const;
    bool side_next(uint16_t id) const;
    void ops(Frame& f, uint16_t first, int64_t now, bool live) const;
    void glass(Frame& f, uint16_t first, uint16_t ground, int64_t now) const;
    const FrameSources& src() const;
    void set_whole(std::function<bool(uint16_t, uint32_t)> w);
    void set_held(std::function<uint32_t(uint16_t, uint32_t)> h);
    void set_copied(std::function<bool(uint16_t, Rect)> c);
    void set_copy_rows(std::function<int(uint16_t)> n);
    void set_copy_ask(std::function<bool(uint16_t, uint32_t, Rect)> a);
    void set_near(std::function<bool(uint16_t, uint32_t, bool)> n);
    void set_keys_near(std::function<bool()> n);
    bool keys_come() const;
    void set_even(std::function<bool(uint16_t, uint32_t)> e);
    bool covers_left() const;
    bool covers_next() const;
    void set_page_paint(std::function<void(Canvas&, PageId, int)> p);
    void bump_page();
    int rest_ids(uint16_t* out) const;
    int move_ids(uint16_t* out) const;
    int drag_ids(uint16_t* out) const;
    bool swipe_waits() const;
    bool swipe_leads(int64_t now) const;
    bool in_sweep() const;
    bool sweep_due(int64_t now) const;
    void tried();
    int copies(uint16_t* out, int cap) const;
    bool page_waits() const;
    bool rows_wait(int64_t now) const;
    bool copies_wait() const;
    bool scrub_waits(int64_t now);
    void glyphs_ask();
    bool scrub_turn();
    bool wait_ids(uint16_t* out, int& n) const;
    bool keys_wait() const;
    bool view_asks() const;
    void rush(int64_t now);
    void go(Screen s, uint32_t item, pos64 scroll = 0);
    void open(Screen s, uint32_t item, int64_t now);
    void open_play(uint32_t id, int64_t now, uint32_t track = kNone);
    bool hold_due(int64_t now) const;
    bool hold_take(bool live, int64_t now, Verbs& out);
    void fold_open(const Verbs& v, int64_t now);
    void fold_close(int64_t now);
    void fold_key(int64_t now);
    bool fold_turn(int by, int64_t now);
    bool fold_pick(int64_t now);
    bool fold_hand() const;
    void fold_leads();
    void fold_back();
    void fold_heart(bool on);
    const Verbs& verbs() const;
    int verb_lit() const;
    int verb_row() const;
    void rows_hand(uint32_t track);
    void queue_hand(uint32_t key);
    void verb_album(uint32_t album, int64_t now);
    void verb_artist(uint32_t artist, int64_t now);
    void play_failed(uint32_t id);
    void press(int key, int64_t now);
    void release(int key, int64_t now);
    bool keys_lit() const;
    void keys_sync(int down, int64_t now);
    void play_want(int64_t until, int64_t now);
    void play_drop();
    void volume(int dir, int pct, int64_t now);
    void tab_value(int dir, const std::string& text, int64_t now);
    bool toast(const std::string& title, const std::string& artist, int key, int64_t now);
    void notice(const std::string& line, int64_t now);
    void notice_until(int64_t at);
    bool notice_ready(int64_t now) const;
    bool notice_waits(const std::string& line) const;
    bool notice_up(const std::string& line) const;
    void notice_out(const std::string& line, int64_t now);
    std::string notice_fit(const std::string& pre, const std::string& name, const std::string& post) const;
    bool hold(const std::string& title, const std::string& artist, int64_t now);
    bool hold_ready(int64_t now) const;
    void hold_tab(bool locked, int64_t now);
    bool play_menu(int64_t now);
    void menu_out(int64_t now);
    bool menu_up(int64_t now) const;
    bool menu_keys(int64_t now) const;
    int menu_row() const;
    const Now& menu_now() const;
    bool next_due(int64_t now) const;
    Target next_tap();
    void next_out(int64_t now);
    int64_t seek_target() const;
    uint32_t seek_track() const;
    void seek_refused(int64_t now);
    bool menu_turn(int key, int64_t now);
    bool menu_took(int key);
    bool menu_down(int64_t now);
    int menu_play(int64_t now);
    bool menu_hold(int64_t now);
    void set_pull(const PullFeed& p);
    bool pull_up() const;
    bool pull_due() const;
    bool quest_due() const;
    bool pull_stop() const;
    bool drawn() const;
    bool power_free(int64_t now) const;
    bool asking() const;
    void ask_refused();
    bool power_waits(int64_t now) const;
    bool power_set() const;
    bool pull_mixes() const;
    bool power_down(int64_t at, int64_t now);
    void power_up(int64_t now);
    bool power_full(int64_t now);
    const PullDev& pull_dev() const;
    bool pull_full() const;
    PullMode pull_mode() const;
    bool take_pull_hold();
    std::string take_pull_held();
    bool take_pull_reset();
    bool pull_reset(int64_t now);
    void pull_let(int64_t now);
    void pull_open(int64_t now);
    bool pull_back(int key, int64_t now);
    bool pull_band_at(const Event& e, int64_t now) const;
    std::vector<Event> take_replay();
    void pull_key(int64_t now);
    bool pull_keys(int64_t now) const;
    bool pull_rest(int64_t now) const;
    int pull_row() const;
    int pull_level() const;
    bool pull_turn(int key, int64_t now);
    bool pull_took(int key);
    bool pull_down(int64_t now);
    bool pull_play(int64_t now);
    bool pull_hold(int64_t now);
    void pull_bright(int dir, int pct, int64_t now);
    void pull_close(int64_t now);
    void pull_drop();
    void pull_away(int64_t now);
    void tabs_off();
    void go_album(uint32_t album, int64_t now);
    void go_artist(uint32_t artist, int64_t now);
    bool keys_shown(int64_t now) const;
    void form_out(int64_t now);
    void take_out(int64_t now);
    bool form_up(int64_t now) const;
    bool form_showing(int64_t now) const;
    bool form_waits(int64_t now) const;
    int64_t form_hold_end(int64_t now) const;
    int64_t form_wake(int64_t now) const;
    bool form_at(const Event& e, int64_t now) const;
    void set_loading(bool on);
    void set_lyrics(const LyrFeed& l);
    bool lyrics_front() const;
    void set_swap(bool on);
    std::vector<PageId> leave(int64_t now);
    std::vector<PageId> leave_all(int64_t now);
    uint32_t artist_at(uint32_t row) const;
    Act event(const Event& e, int64_t now);
    std::vector<PageId> take_left();
    const PlayAsk& play_ask() const;
    void ask_play(const PlayAsk& a);
    std::vector<uint32_t> artist_tracks(uint32_t row, uint32_t& start) const;
    const Lib& shown_lib() const;
    SetRef set_ref(Thing t, uint32_t id) const;
    Target hit(int x, int y) const;
    Rect target_rect(Target t) const;
#if FD_DEVCTL
    void dev_spots(bool off, int64_t now, const DevSee& see) const;
    DevSpot dev_spot_at(int x, int y, int64_t now) const;
    int dev_first() const;
    const DevTook& dev_took() const;
#endif
    std::vector<PageId> home(bool keep = false);
    std::vector<PageId> up_home(int64_t now);
    std::vector<PageId> erase_from(PageId id);
    std::vector<PageId> remove(PageId id);
    void push_shared(PageId id, int64_t now = -1);
    std::vector<PageId> replace_shared(PageId id, int64_t now);
    void push_pivot(int p, int64_t now);
    void replace_pivot(int p, int64_t now);
    void enter_pivot(int p);
    bool holds(PageId id) const;
    bool holds(Screen s) const;
    bool holds(Screen s, uint64_t key) const;
    uint32_t epub_held() const;
    Rect page_box() const;
    Rect page_text() const;
    uint32_t page_ink() const;
    void set_read(const std::string& word, const std::string& count);
    void push_read(int row, bool play, int64_t now);
    bool head_at(const Event& e) const;
    bool tops(PageId id) const;
    PageId page_top() const;
    uint64_t page_key() const;
    bool row_menu() const;
    bool page_rest() const;
    void set_bands(bool on);
    void set_soft(bool back, bool home);
    bool swipe_takes(const Event& e) const;
    bool edge_down(const Event& e) const;
    bool edge_drag(const Event& down, const Event& e) const;
    Band band() const;
    int depth() const;
    int depth_of(PageId id) const;
    Screen page() const;
    uint32_t page_item() const;
    Move top_move() const;
    bool top_rest() const;
    bool list() const;
    bool due() const;
    void posted();
    bool page_moving(int64_t now) const;
    bool settled(int64_t now) const;
    bool swiping() const;
    bool take_landed();
    const char* motion_term(int64_t now, bool shown, bool* idle = nullptr) const;
#if FD_DEVCTL || !defined(FD_ALSA)
    std::string state_line(int64_t now) const;
#endif
    std::string keys_line() const;
    int64_t wake_at(int64_t now) const;
    void hold_still(bool on);
    bool idle_shown(bool shown) const;
    void screen_off(int64_t now);
    void cancel_touch();
    void cancel_touch_at(int64_t now);
#if FD_DEVCTL
    void holdmark(const std::string& title, const std::string& artist);
    bool mark_touch(const Event& e, int64_t now);
#endif
};

}

}
