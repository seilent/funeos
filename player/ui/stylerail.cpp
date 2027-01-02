#include "style.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <string_view>

#include "../core/curves.h"
#include "../core/gesture.h"
#include "../core/log.h"
#include "../gfx/glass.h"
#include "../gfx/wrap.h"
#include "accent.h"
#if FD_DEVCTL
#include "devtree.h"
#endif
#include "glroles.h"
#include "hub.h"
#include "keyboard.h"
#include "nowplaying.h"

namespace fd::style {

namespace {

constexpr uint16_t kOpPage = 0, kOpHeroText = 1, kOpHeroCell = 2, kOpTrack = 3, kOpFill = 4, kOpHeroName = 12,
                   kOpSweep = 13, kOpHeroVeil = 14, kOpRecent = 15, kOpHomeBody = kOpRecent + kRecentDraws,
                   kOpHomeGround = kOpHomeBody + 1, kOpFoldGround = kOpHomeBody + 2, kOpFold = kOpHomeBody + 3,
                   kOpGrowFade = 60, kOpBands = 61, kOpRise = 65, kOpBandKeys = 66, kOpFly = 70, kOpFlyRing = 71,
                   kOpStrip = 75, kOpStripCover = 76, kOpLines = 77, kOpMenuCell4 = 78, kOpStripVeil = 79,
                   kOpRingFills = 81, kOpRail = 88;
constexpr uint16_t kRailGround = 0, kRailIdle = 1, kRailGlyphs = 5, kRailTurn = 8, kRailFill = 9, kRailOnKey = 10,
                   kRailSpans = 13, kRailOnAccent = 16, kRailTicks = 19, kRailTurnOnKey = 21, kRailTurnOnAccent = 22,
                   kRailProgress = 23, kRailOnLight = 24, kRailTurnOnLight = 27, kRailTickOnLight = 28,
                   kRailWait = 30, kRailBlock = 37, kRailMap = 38, kRailTickOnKey = 39;
static_assert(kRailMap > kRailBlock && kRailTickOnKey > kRailMap,
              "Settings' map and the ticks' copies on a bar's fill take the rail's last ids");
static_assert(kRailBlock >= kRailTickOnLight + 2, "a pull's key block takes a rail id past the progress fill's");
static_assert(kRailWait >= kRailTickOnLight + 2 && kRailWait + 6 <= kRailBlock,
              "a loading song's step takes the rail ids between the ticks' light copies and the pull's block");
static_assert(kRailOnLight == kRailProgress + 1 && kRailTurnOnLight == kRailOnLight + 3 &&
                  kRailTickOnLight == kRailTurnOnLight + 1,
              "the progress fill and its light copies take the rail ids past the key answers'");
static_assert(kRailIdle + kIdleBands == kRailGlyphs, "each idle band has its own rail id");
static_assert((tok::rail_idleRiseMax + tok::rail_idleGapMin - 1) / tok::rail_idleGapMin <= kIdleBands,
              "the idle ring holds every band in flight");
static_assert(tok::rail_idleBand3 >= tok::rail_idleBand0 && tok::rail_idleBand3 >= tok::rail_idleBand1 &&
                  tok::rail_idleBand3 >= tok::rail_idleBand2,
              "the idle travel clears the tallest band");
constexpr uint16_t kOpRows = 1, kOpAlbumCell = 1, kOpAlbumRows = 2, kOpQueueTimes = 21, kOpRing = 30;
static_assert(!board::kStyleUi ||
                  kOpAlbumRows + 2 * ((kPortraitH - px_of(tok::rail_trackTop)) / kNextRowH + 2) <= kOpQueueTimes,
              "a playlist's rows and covers take their ids under their times'");
constexpr uint16_t kOpNpLines = 1, kOpNpCell = 2, kOpNpName = 5, kOpNpVeil = 6, kOpNpRows = 9;
constexpr uint16_t kOpLabelIn = 56, kOpHeaderIn = 57, kOpPress = 58, kOpKeyLine = 80, kOpFlyVeil = 85, kOpTab = 86,
                   kOpLabel = 89, kOpHide = 90, kOpHeader = 91;
constexpr uint16_t kOpPressCopy = 87, kOpFormGround = 92, kOpMenuLine = 93, kOpFormText = 94, kOpScrub = 95,
                   kOpSeekBand = 96, kOpTimes = 97, kOpBattery = 99, kOpMenuCell1 = 100,
                   kOpMenuTile1 = 103, kOpHoldGround = 107, kOpHoldWord = 108, kOpNarrow = 109;
constexpr uint16_t kOpUnder = 110, kOpPull = 114;
constexpr uint16_t kOpTabGone = 98, kOpTabGoneFade = 115;
static_assert(kOpTimes < kOpTabGone && kOpTabGone < kOpBattery && kOpTabGoneFade == kOpPull + 1,
              "a tab on its way in beside another one takes ids of its own");
constexpr uint16_t kOpStepMark = 41, kOpFields = 42, kOpThumb = 43, kOpCode = 44, kOpSignVeil = 45, kOpSignWord = 46;
static_assert(kOpRing < kOpStepMark && kOpStepMark < kOpFields && kOpFields < kOpThumb && kOpThumb < kOpCode &&
                  kOpCode < kOpSignVeil && kOpSignVeil < kOpSignWord && kOpSignWord < kOpLabelIn,
              "the step bar's marker, the field boxes, the long ask's thumb, the pairing code and the sign "
              "in page's veil and state word take ids between a list's ring and the press and the moves");
constexpr uint16_t kOpKbRow = 47, kOpKeys = 48;
static_assert(kOpSignWord < kOpKbRow && kOpKbRow < kOpKeys && kOpKeys < kOpLabelIn,
              "the keyboard page's field row and its keys take the ids after the sign in page's");
constexpr uint16_t kOpBusyTrack = 116, kOpBusyFill = 117, kOpColPick = 116, kOpColFrom = 121, kOpDip = 126;
constexpr int kColParts = kOpColFrom - kOpColPick;
constexpr uint16_t kOpColTrack = kOpFields;
constexpr uint16_t kOpWait = kOpBusyFill + 1;
static_assert(kOpWait < kOpColFrom, "the box over the times takes an id of the EQ page's chosen column");
static_assert(kOpColTrack + 1 == kOpThumb && kOpStepMark < kOpColTrack,
              "the EQ page's chosen and leaving columns' tracks over their numbers take a view's field and thumb ids, "
              "past the step bar's");
static_assert(!board::kStyleUi || (kOpPull < kOpBusyTrack && kOpDip == kOpColFrom + kColParts &&
                                   kOpDip < board::kFrameOps),
              "the busy band, the EQ page's chosen and leaving columns and a sunk row take the last ids, one page a "
              "side");
constexpr uint16_t kOpFaceTimes = kOpBusyTrack, kOpNpPage = kOpColFrom;
static_assert(kOpNpPage + 3 <= kOpDip,
              "the pieces of Now Playing's page past the first take the ids of the EQ page's leaving columns");
constexpr uint16_t kOpHomeFace = 49;
static_assert(kOpHomeFace > kOpVerbs && kOpHomeFace > kOpKeys && kOpHomeFace + kRecentFaces <= kOpLabelIn,
              "a Recent picture fade's covers take Home's page ids past the actions' and under the moves");
constexpr uint16_t kOpPins = 34, kOpHeard = 34, kOpHomeWord = 53;
static_assert(kOpHeard > kOpVerbs && kOpHeard + kHeardCells <= kOpHomeFace,
              "Music's played covers take ids between the actions' and the fades', on Home's pins', a page of its own");
static_assert(kOpPins > kOpVerbs && kOpPins + kRecentDraws <= kOpHomeFace &&
                  kOpHomeWord >= kOpHomeFace + kRecentFaces && kOpHomeWord + kHomeWords <= kOpLabelIn,
              "the Pinned covers take Home's page ids between the actions' and the fades', its two labels the ones "
              "past the fades'");
constexpr uint16_t kOpFace = 34, kOpFaceBody = 35, kOpFaceGround = 36, kOpFaceFold = 37, kOpFaceCover = 38;
static_assert(kOpFace > kOpVerbs && kOpFaceCover > kOpFaceFold && kOpFaceCover + kFaceCovers <= kOpHomeFace &&
                  kOpRows + kTextSlots <= kOpRing,
              "an artist's picture, the pieces of its page and its rows' covers take ids past the actions', its lines "
              "theirs under the ring's");
constexpr uint16_t kOpCtl = kOpHomeWord + kHomeWords;
static_assert(kOpCtl < kOpLabelIn && kOpCtl >= kOpFaceCover + kFaceCovers && kOpCtl > kOpRing,
              "a page's row of controls takes the id between Home's labels and the moves");
constexpr uint16_t kOpFindGone = kOpHeard;
constexpr uint16_t kOpNine = 36;
static_assert(kOpNine > kOpVerbs && kOpNine + kRecentCells <= kOpHomeFace,
              "the nine covers of Now Playing's empty square take ids between the actions' and Home's fades'");
constexpr uint16_t kOpDevSub[kDevSubs] = {kOpRows + kDevSongSlot, kOpRows + kDevVerbSlot,
                                              kOpRows + kTextRowsFit + 1 + kDevSongSlot};
constexpr uint16_t kOpDev = 21, kOpHot = 6, kOpDevWipe[] = {12, 13, 19, 20};
static_assert(!board::kStyleUi || (kOpHot >= kOpRows + kDevSlot && kOpDev + 3 * kDevTiles <= kOpHomeWord &&
                                   kOpHot + 3 * kDevHot <= kOpDevWipe[0] &&
                                   kOpDevWipe[1] <= kOpRows + kTextRowsFit && kOpDevWipe[3] < kOpDev &&
                                   kOpDevWipe[2] >= kOpRows + kTextRowsFit + 1 + kDevSlot &&
                                   kOpDev >= kOpRows + kTextRowsFit + 1 + kDevSlot),
              "the Bluetooth page's device tiles take ids past its five words and their values'");
constexpr int kKeysShift = 2 * px_of(tok::rail_x0) - px_of(tok::rail_contentX1);
constexpr int kCodeRows =
    (px_of(tok::rail_pairCodeY) - px_of(tok::rail_textTop)) / px_of(tok::rail_textPitch) + 1;
static_assert(tok::rail_code == tok::rail_volNumber,
              "the pairing code's digits are the volume number's digit cells, one face and size");
static_assert(kOpRows + kTextSlots <= kOpRing, "a row set change's rows, one a slot, take ids under the ring's");
static_assert(kOpAlbumCell + kPickCells + 8 <= kOpRing, "the picture pick's tiles and its two rings' sides do too");
constexpr uint16_t kOpNpLine = 7;
constexpr int kNpQuads = 3;
static_assert(kOpNarrow < board::kFrameOps && kSectionCount + 3 < board::kFrameOps && kOpPull < board::kFrameOps &&
                  kOpPull > kOpNarrow,
              "the scrub's, the seek band's, the menu's, the battery's, the narrow side's and the pull's ids and the "
              "scrub letters' ids fit the style's op ids");
constexpr uint16_t kOpMenuCell[] = {kOpFormText,      kOpMenuCell1, kOpMenuCell1 + 1,
                                    kOpMenuCell1 + 2, kOpMenuCell4, kOpHoldWord};
static_assert(std::size(kOpMenuCell) == (size_t)kMenuRows && kOpMenuCell1 + 3 == kOpMenuTile1 &&
                  kOpMenuTile1 + kMenuRows - 2 == kOpHoldGround && kOpLines < kOpMenuCell4 &&
                  kOpMenuCell4 < kOpStripVeil,
              "each play menu tile past the first has its own cell and ground id, the sixth the hold tab's two: one "
              "form runs at a time, the menu or the hold");
static_assert(kOpHoldGround < kOpHoldWord && kOpHoldWord < kOpNarrow && kOpPress < kOpGrowFade,
              "the hold tab's ground and word sit past the forms' ids and the press before the moves");
static_assert(kOpNpLine > kOpNpVeil && kOpNpLine + kNpQuads - 1 <= kOpNpRows && kOpNpRows < kOpHeroName,
              "the Now Playing line Quads past the first and the up next rows' Group take the ids between the Now "
              "Playing ops and Home's");
static_assert(kOpTrack > kOpNpCell && kOpTrack < kOpNpName,
              "the times a pull rides beside the album take the id between Now Playing's cover and its name");
static_assert(kSectionCount * kLetterSide <= kScreen.y1 - px_of(tok::rail_statusH),
              "every present letter gets a whole cell between the status line and the screen's bottom");
constexpr const char* kHomeItems[] = {"Music", "Playlists", "Audiobooks", "Radio", "Settings"};
constexpr int kHomeRows = (int)std::size(kHomeItems), kHomeLines = kHomeRows + 1, kHeroBoxes = 3;
static_assert(std::string_view(kHomeItems[kListsRow]) == "Playlists" &&
                  std::string_view(kHomeItems[kBooksRow]) == "Audiobooks" &&
                  std::string_view(kHomeItems[kRadioRow]) == "Radio",
              "each switch hides its own home row");
static_assert(std::size(kHomeScreens) == kRadioRow && kRadioRow + 2 == std::size(kHomeItems),
              "every home row but the last two opens a screen");
constexpr const char* kEndWord = "End of queue";
constexpr const char* kWaitWord = "Loading";
constexpr const char* kWaitLine = "Still loading";
constexpr int kWaitBeat = 2400, kWaitSlow = 6000, kWaitTired = 10000, kWaitLong = 20000;
constexpr TextStyle kTrackNumber{Weight::StyleRegular, px_of(tok::rail_trackNumber)};
constexpr TextStyle kHeroTitle{Weight::StyleBold, px_of(tok::rail_homeTitle)};
constexpr TextStyle kHeroSub{Weight::StyleRegular, px_of(tok::rail_homeSub)};
constexpr TextStyle kHeroTimes{Weight::StyleMedium, px_of(tok::rail_homeTime)};
constexpr TextStyle kNpTitle{Weight::StyleBold, px_of(tok::rail_npTitle)};
constexpr TextStyle kNpArtist{Weight::StyleMedium, px_of(tok::rail_npArtist)};
constexpr TextStyle kNpAlbum{Weight::StyleRegular, px_of(tok::rail_npAlbum)};
constexpr TextStyle kNpTimes{Weight::StyleMedium, px_of(tok::rail_npTime)};
constexpr TextStyle kNextTitle{Weight::StyleSemiBold, px_of(tok::rail_artTitle)};
constexpr TextStyle kNextSub{Weight::StyleRegular, px_of(tok::rail_artSub)};
constexpr TextStyle kHomeLabel{Weight::StyleBold, px_of(tok::rail_homeLabel)};
constexpr TextStyle kDevName{Weight::StyleSemiBold, px_of(tok::rail_textTitle)};
constexpr TextStyle kHomeCount{Weight::StyleRegular, px_of(tok::rail_homeCount)};
constexpr TextStyle kRecentLabel{Weight::StyleRegular, px_of(tok::rail_recentLabel)};
constexpr TextStyle kToastTitle{Weight::StyleSemiBold, px_of(tok::rail_toastTitle)};
constexpr TextStyle kToastArtist{Weight::StyleRegular, px_of(tok::rail_toastArtist)};
constexpr TextStyle kNoticeLine{Weight::StyleRegular, px_of(tok::rail_noticeText)};
constexpr TextStyle kHeaderWord{Weight::StyleBold, px_of(tok::rail_header)};
constexpr TextStyle kHeaderCount{Weight::StyleRegular, px_of(tok::rail_headerCount)};
constexpr TextStyle kTextValue{Weight::StyleRegular, px_of(tok::rail_textValue)};
constexpr TextStyle kFindText{Weight::StyleMedium, px_of(tok::rail_fieldText)};
constexpr const char* kWordClear = "Clear";
constexpr const char* kWordFind = "Artist, album or song";
constexpr TextStyle kSignStep{Weight::StyleRegular, px_of(tok::rail_signSteps)};
constexpr TextStyle kEqGain{Weight::StyleMedium, px_of(tok::rail_eqGain)};
constexpr TextStyle kEqFreq{Weight::StyleRegular, px_of(tok::rail_eqFreq)};
constexpr TextStyle kTileWord{Weight::StyleSemiBold, px_of(tok::rail_toastTitle)};
constexpr int kEqGainBase = px_of(tok::rail_textBaseline) - kTextSlotDy;
constexpr const char* kCurveWord[] = {"+12", "-12", "-24", "0 dB"};
constexpr int kCurveRim = 4, kCurveWordW = 80, kCurveWordPad = 4;
constexpr Rect curve_word(int i)
{
    Rect s = col_slot(0);
    return {s.x0 + i * kCurveWordW, s.y0, s.x0 + (i + 1) * kCurveWordW, s.y1};
}
static_assert(!board::kStyleUi || curve_word((int)std::size(kCurveWord) - 1).x1 <= kText2W,
              "the curve's scale words stand side by side in the first EQ value's slot");
constexpr Rect kPicAt{20, 168, 680, 584};
constexpr int64_t pic_bytes(int part)
{
    return (int64_t)(kPicAt.x1 - kPicAt.x0) * (kPicAt.y1 - kPicAt.y0) * part * part / 16 * 4;
}
constexpr int kPicPart = 2 * pic_bytes(3) <= kFrameBytes ? 3 : 2, kPicRim = 1,
              kPicW = (kPicAt.x1 - kPicAt.x0) * kPicPart / 4, kPicH = (kPicAt.y1 - kPicAt.y0) * kPicPart / 4,
              kPicTileY = 320, kPicWord = 44;
static_assert((kPicAt.x1 - kPicAt.x0) % 4 == 0 && (kPicAt.y1 - kPicAt.y0) % 4 == 0 && kPicH + 2 * kPicRim <= kPicTileY,
              "the moving curve's picture is a whole number of quarters and stands over its tiles");
static_assert(kEqGainBase > 0 && kEqGainBase < kTextSlotH, "the chosen column's gain sits inside its slot");
constexpr uint32_t kCodeInk = 0x000000, kCodePaper = 0xFFFFFF;
constexpr int kSignWordBase = px_of(tok::rail_textBaseline) - kTextSlotDy;
static_assert(!board::kStyleUi || (kSignWordBase >= px_of(tok::rail_headerCount) && kSignWordBase < kTextSlotH),
              "the sign in page's state word sits on a text row's baseline in its slot");
constexpr int kMenuIcon[] = {kIconShuffle, kIconRepeat,  kIconPin,   kIconAlbum, kIconShuffle,
                             kIconPlay,    kIconShuffle, kIconHeart, kIconPerson};
static_assert(std::size(kMenuIcon) == (size_t)MenuRow::Artist + 1, "every menu row has its icon");

constexpr int menu_cell(MenuRow k, MenuValue v)
{
    bool on = v == MenuValue::On || v == MenuValue::All || v == MenuValue::One;
    if (k == MenuRow::Heart)
        return on ? kIconHearted : kIconHeart;
    if (k == MenuRow::Repeat && v == MenuValue::One)
        return kIconOnOne;
    if (!on)
        return kMenuIcon[(int)k];
    return k == MenuRow::Shuffle ? kIconOnShuffle : k == MenuRow::Repeat ? kIconOnRepeat : kIconOnPin;
}

constexpr std::pair<Screen, int> kHubPivots[] = {
    {Screen::Albums, kAlbumPivot}, {Screen::Artists, kArtistPivot}, {Screen::Songs, kSongPivot},
    {Screen::Genres, kGenrePivot}, {Screen::Folders, kFolderPivot}, {Screen::Playlists, kListPivot},
};

std::string empty_word(Screen s)
{
    std::string w = s == Screen::Audiobooks ? Hub::empty_line(HubSet::Books, 0)
                    : s == Screen::Search   ? "No results"
                                            : std::string();
    for (const std::pair<Screen, int>& p : kHubPivots)
        if (p.first == s)
            w = Hub::empty_line(HubSet::Music, p.second);
    if (!w.empty())
        w[0] = (char)std::toupper((unsigned char)w[0]);
    return w;
}

std::string times_of(int64_t second, int64_t dur_ms)
{
    std::string at = format_time(second * 1000);
    return dur_ms > 0 ? at + " / " + format_time(dur_ms) : at;
}

std::string times_most(int64_t dur_ms)
{
    constexpr int64_t kUntimed = 36000000;
    std::string d = format_time(dur_ms > 0 ? dur_ms : kUntimed);
    return dur_ms > 0 ? d + " / " + d : d;
}

constexpr int span_at(int key) { return span_of(key); }

constexpr int key_mid(const board::Span& s) { return (s.top + s.bottom) / 2; }

constexpr Rect toast_box(const board::Span& s)
{
    int x1 = px_of(tok::rail_contentX1), h = std::max(s.bottom - s.top, px_of(tok::rail_toastMinH));
    int y0 = key_mid(s) - h / 2;
    return {x1 - px_of(tok::rail_toastW), y0, x1, y0 + h};
}

double glide(double t, double rise, double fall)
{
    double u = std::clamp(t, 0.0, 1.0), top = 1 / (fall - rise / 2 + (1 - fall) / 2);
    if (u < rise)
        return top * u * u / (2 * rise);
    return u < fall ? top * (u - rise / 2) : 1 - top * (1 - u) * (1 - u) / (2 * (1 - fall));
}

double glide_at(double p, double rise, double fall)
{
    double top = 1 / (fall - rise / 2 + (1 - fall) / 2), left = 1 - std::clamp(p, 0.0, 1.0), way = 1 - left;
    if (way < top * rise / 2)
        return std::sqrt(2 * rise * way / top);
    return left < top * (1 - fall) / 2 ? 1 - std::sqrt(2 * (1 - fall) * left / top) : way / top + rise / 2;
}

fx soft(int64_t t, int span) { return curve(Curve::Soft, fx_div(fx_int((int)t), fx_int(span))); }

constexpr int kTickKeys[] = {board::kKeyVolUp, board::kKeyVolDown};
constexpr int kGlyphKeys[] = {board::kKeyNext, board::kKeyPlay, board::kKeyPrev};
constexpr bool kKnob = !board::kKnobSpan.empty();

constexpr bool spans_listed()
{
    if (board::kKnobSpan.size() > 1)
        return false;
    for (int k : kTickKeys)
        if ((span_at(k) < 0) != kKnob)
            return false;
    for (int k : kGlyphKeys)
        if (span_at(k) < 0)
            return false;
    return true;
}

static_assert(spans_listed(), "the board's key span table holds every key the rail marks");
constexpr board::Span kHoldFree{board::kHoldSpan.top + board::kHoldTravel,
                                board::kHoldSpan.bottom + board::kHoldTravel};

static_assert(board::kHoldSpan.top >= 0 && board::kHoldSpan.bottom > board::kHoldSpan.top &&
                  board::kHoldSpan.bottom <= kPortraitH && board::kHoldTravel >= 0,
              "the board's hold span, the switch at Hold, lies on the screen and is not empty");
static_assert(toast_box(board::kHoldSpan).y0 >= px_of(tok::rail_statusH) && toast_box(kHoldFree).y1 <= kPortraitH,
              "the board's hold card and tab lie on the screen below the status line at both ends of the switch");

static_assert(board::kPowerSpan.top >= 0 && board::kPowerSpan.bottom > board::kPowerSpan.top &&
                  board::kPowerSpan.bottom <= kPortraitH,
              "the board's power span lies on the screen and is not empty");

constexpr int kSkipKeys[] = {board::kKeyPrev, board::kKeyNext};

constexpr bool cards_apart()
{
    Rect h = toast_box(board::kHoldSpan);
    h.y1 = toast_box(kHoldFree).y1;
    for (int k : kSkipKeys) {
        const board::KeySpan& s = board::kKeySpans[(size_t)span_at(k)];
        Rect c = toast_box({s.top, s.bottom});
        if (c.y0 < h.y1 && h.y0 < c.y1)
            return false;
    }
    return true;
}

static_assert(cards_apart(), "every skip card's rows lie apart from the hold card's and the hold tab's");
static_assert(std::min(board::kKeySpans[(size_t)span_at(board::kKeyPrev)].top,
                       board::kKeySpans[(size_t)span_at(board::kKeyNext)].top) >=
                  px_of(tok::rail_homeTimeBaseline) + px_of(tok::rail_homeTime),
              "no seek band meets Home's two times");

constexpr bool in_slot(fx base, fx size, int dy) { return px_of(base) - px_of(size) >= dy; }

constexpr int kTrackRowsFit = rows_fit(tok::rail_trackTop, tok::rail_trackPitch);
constexpr Rect kHeadSlot = art_slot(kArtSlots);
constexpr int kHeadBase = kHeadSlot.y0 + 58, kHeroHeadBase = kHeadBase;
constexpr int kSetBoxes = std::max(kNpBoxes, kHomeLines);
constexpr int kLineBoxes = 2 * std::max({2 * kNpBoxes + kHomeLines + kHomeWords + 1 + 2 * kRecentDraws,
                                         kHeroBoxes + 1 + kTrackRowsFit + 1, kTextRowsFit + 1, 2 * (kArtRowsFit + 1),
                                         kSharedRows});

constexpr int kPreStub = 8;
constexpr int kTiltEye = 1656, kTiltOff = 2;
constexpr fx kTiltRest = kOne * 82 / 100;
constexpr double kTiltTone = 0.34, kPushBeside = 0.7;
constexpr int kPushGap = 120, kPushSpan = px_of(tok::rail_x0) + kPushGap, kPushNear = 80, kPushWait = 160,
              kPushInk = 4, kPushCut = 12, kPushLast = 100, kPushStep = 8;
constexpr double kFlyWait = 0.3, kBarIn = 0.8;
constexpr int kBarOutMs = 120, kBlendW = 336;
constexpr int kUpTop = 1420, kUpLow = 216, kUpFoot = 1250, kUpOut = 170, kUpLag = 40, kUpDrop = 280;
constexpr int kRunTop = 1030, kRunTurn = 654, kRunLow = 460;
constexpr int kUpFace = 560, kUpWords = 480, kUpPart = 230, kUpBar = 400, kUpRing = 444;
constexpr int kLockTop = px_of(tok::rail_lockHeroTop), kLockSide = px_of(tok::rail_lockCover),
              kLockTextX = px_of(tok::rail_contentX0) + kLockSide + px_of(tok::rail_homeTextX) -
                           px_of(tok::rail_contentX0) - px_of(tok::rail_homeCover);
constexpr TextStyle kLockClock{Weight::StyleExtraBold, px_of(tok::rail_lockClock)};
constexpr TextStyle kLockDate{Weight::StyleRegular, px_of(tok::rail_lockDate)};
constexpr int kLockClockUp = px_of(tok::rail_lockClock), kLockDateDrop = 40,
              kLockCut = kLockClockUp + kLockDateDrop / 4;
constexpr double kLockStatus = 0.7;
constexpr double kUpTile = (double)kPushSpan * ms_of(tok::rail_answerMs) / ms_of(tok::rail_pageMs);
static_assert(kOpUnder > kOpNarrow && kOpUnder + 4 <= kOpPull, "carried words take the ids before the pull's");
constexpr int kVeilA = fx_round(fx_mul(fx_int(256), tok::rail_veilA));
constexpr int kDipTone = 51, kDipQuads = 5;
constexpr fx kDipSink = kOne * 4 / 100;
constexpr double kDipTurn = 9 * M_PI / 180, kDipEye = 900;
constexpr int kSwipeLines = kNpBoxes + kHomeLines + std::max(2 * kArtRowsFit + 2, kTextRowsFit + 1) + 3 * kNextRest + 1;
constexpr int swipe_id(int k) { return kOpGrowFade + k; }
static_assert(kSharedRows <= 32, "every fed shared page row has its bit in the hidden values mask");
static_assert(kArtRowsFit <= kArtSlots && kArtRowsFit <= kRowCells && kTextRowsFit <= kTextSlots &&
                  kTrackRowsFit <= kTextSlots,
              "every shown row has its own slot and cover cell");
static_assert(kArtSlots >= kArtRowsFit + 1 + 2 * kArtAbove &&
                  kTextSlots >= std::max(kTextRowsFit, kTrackRowsFit) + 1 + 2 * kTextAbove,
              "a row ring holds every row a scroll shows and as many rows below as it keeps above");
static_assert(kHeadSlot.y1 <= kPortraitH && art_slot(kArtSlots - 1).y1 <= kHeadSlot.y0 &&
                  text_slot(kTextSlots - 1).y1 <= kHeadSlot.y0 &&
                  kHeadBase - px_of(tok::rail_header) >= kHeadSlot.y0,
              "the header word's slot sits below both row rings in the StyL extent and holds the word");
static_assert(all_inside(art_slot, kArtSlots, kPortraitW, kPortraitH) &&
                  all_inside(text_slot, kTextSlots, kPortraitW, kPortraitH),
              "every row slot sits inside the StyL extent");
static_assert(in_slot(tok::rail_artTitleBaseline, tok::rail_artTitle, kArtSlotDy) &&
                  in_slot(tok::rail_textBaseline, tok::rail_textTitle, kTextSlotDy) &&
                  in_slot(tok::rail_textBaseline, tok::rail_textValue, kTextSlotDy) &&
                  in_slot(tok::rail_textBaseline, tok::rail_trackNumber, kTextSlotDy) &&
                  in_slot(tok::rail_textBaseline, tok::rail_trackTitle, kTextSlotDy) &&
                  in_slot(tok::rail_textBaseline, tok::rail_trackTime, kTextSlotDy),
              "every row slot starts above its first line's glyph top");
static_assert(kOpRows + 2 * kArtRowsFit <= kOpRing && kOpRows + kTextRowsFit < kOpLabelIn &&
                  kOpAlbumRows + kTrackRowsFit < kOpLabelIn,
              "the row ops end before the ring, the press and the moves");
static_assert(kRecentCells <= kRecentDraws && kOpFold < kOpLabelIn && kOpHeaderIn < kOpPress && kOpPress < kOpGrowFade,
              "Home's op ids are apart");
static_assert(kOpFold < kOpVerbs && kOpRing < kOpVerbs && kOpRows + kTextRowsFit < kOpVerbs &&
                  kOpAlbumRows + kTrackRowsFit < kOpVerbs && kOpNpLine + kNpQuads <= kOpVerbs &&
                  kOpVerbs < kOpLabelIn && kVerbRows + 2 <= kOpVerbs,
              "the actions' block and carry Groups take page ids past every page's rows and under the moves, and "
              "their children's ids fit");
static_assert(px_of(tok::rail_recent0X) == px_of(tok::rail_contentX0) &&
                  px_of(tok::rail_recent1X) - px_of(tok::rail_recent0X) == px_of(tok::rail_recentPitch) &&
                  px_of(tok::rail_recent2X) - px_of(tok::rail_recent1X) == px_of(tok::rail_recentPitch) &&
                  px_of(tok::rail_recent2X) + kRecentSide == px_of(tok::rail_contentX1),
              "the Recent covers sit on one strip at the recent pitch, its rows cut at the content edges");
constexpr int kOpRowTimes = kOpRows + kTextRowsFit + 2;
static_assert(kOpRowTimes + std::max(kTextRowsFit + 1, kTrackRowsFit) < kOpRing &&
                  kOpAlbumRows + kTrackRowsFit <= kOpRowTimes,
              "the values a pull carries beside a list's rows take ids between the rows' and the ring's");
static_assert(kRecentDraws >= 4 * (kRecentCells / kRecentAcross) + 1 && kRecentDraws >= kRecentCells + kRecentFaces,
              "a Recent change draws at most four covers a row and one that shrinks or grows, a picture fade the "
              "resting covers and the ones over them");
static_assert(2 * kArtRowsFit <= kRowCells, "both sides' art rows fit the row cells at once");
static_assert(kBands * px_of(tok::rail_bandH) == kPortraitH, "the rail's bands cover the screen");
static_assert(ms_of(tok::rail_panelMs) <= ms_of(tok::rail_pageMs), "a grow's fade is whole when its page switches");
static_assert(kNpLinesTop + kNpSlotH <= kPortraitH && kNextTop <= kNpLinesTop + kNpSlotH &&
                  px_of(tok::rail_npAlbumBaseline) < kNextTop,
              "the Now Playing lines fit one StyT slot on the screen, above the up next rows");
static_assert(px_of(tok::rail_nextTextX) - kNextSide == px_of(tok::rail_artTextX) - kRowSide &&
                  px_of(tok::rail_artCoverTop) + kNextSide + px_of(tok::rail_artCoverTop) == kNextRowH,
              "an up next row's text sits the art rows' gap past its thumbnail, the thumbnail inset in the row");

constexpr int queue_sign(int i)
{
    return i == kQueueShuffle ? kCtlShuffle : -1 - (i == kQueueSave ? kSignSave : kSignClear);
}

void drop_covered(Frame& f, int n0, int x)
{
    int w = n0;
    for (int i = n0; i < f.n; i++) {
        Op o = f.ops[i];
        bool drawn = o.kind == OpKind::Quad || o.kind == OpKind::Fill;
        Rect at = o.kind == OpKind::Quad ? xform_bounds(o.xf, o.src) : o.src;
        if (drawn && at.intersect(o.clip).x0 >= x)
            continue;
        if (drawn)
            o.clip.x1 = std::min(o.clip.x1, x);
        f.ops[w++] = o;
    }
    f.n = w;
}

}

void Style::ops(Frame& f, uint16_t first, int64_t now, bool live) const
{
    art_late_ = art_left_ = false;
    press_drawn_ = verb_drawn_ = {};
    glass_edge_ = -1;
    glass_tab_ = {};
    bool moves = running() && (sign_hot(move_.from) || sign_hot(move_.to));
    bool rests = !running() && (sign_hot(front_) || (narrow_ >= 0 && sign_hot(narrow_)));
    sign_built_ = moves ? 2 : rests ? 1 : 0;
    auto shown = [&](auto of) {
        return running() ? 2 * (of(sides_[move_.from]) || of(sides_[move_.to])) : (int)of(sides_[front_]);
    };
    kb_built_ = kb_.on && (running() || kb_moving(now)) ? 2 : shown([this](const Side& sd) { return kb_side(sd); });
    if (pr_.on && kb_built_)
        kb_built_ = 2;
    code_built_ = shown(code_side);
    code_at_ = {};
    if (quest_code()) {
        bool rests = pr_.stop == 2 && pr_.set < 0 && pr_.close < 0 && pr_.quit == -1;
        code_built_ = rests && !code_built_ ? 1 : 2;
        code_at_ = {kScreen.x0, qu_.code, kPortraitW, qu_.code + kDigitH};
    }
    if (lk_.on) {
        bool moved = lock_d(now) > 0;
        sign_built_ = moved && sign_built_ ? 2 : 0;
        kb_built_ = moved && kb_built_ ? 2 : 0;
        code_built_ = moved && code_built_ ? 2 : 0;
        lock_ops(f, first, now, live);
        rail_ops(f, first, now, live);
        return;
    }
    if (move_.kind == Kind::In && !running()) {
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpRise))) {
            o->src = kScreen;
            o->rgb = move_.ground;
        }
        return;
    }
    bool swipes = sw_.on && (sw_.goal < 0 || running());
    if (swipes) {
        swipe_ops(f, first, now, live);
    } else if (!running() && pr_.on && !menu_run()) {
        int e = pull_edge(now), top = px_of(tok::rail_statusH), x1 = std::max(e, kPullX0);
        if (PullCard c = pull_card(now); c.on && e > kScreen.x0) {
            int n0 = f.n;
            card_back(f, first, c, now);
            drop_covered(f, n0, e);
        } else if (e > kScreen.x0) {
            int n0 = f.n;
            side_ops(f, first, front_, kScreen, now, live);
            track_ops(f, first, now);
            bool bare = x1 >= px_of(tok::rail_x0) || (pull_track(front_) && press_.row < 0);
            if (rail_names(front_))
                top = std::clamp(ctl_top(sides_[front_]) + kCtlH, top, kScreen.y1);
            if (Op* o = bare ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + kOpNarrow))) {
                o->src = {x1 - px_of(tok::rail_x0) + px_of(tok::rail_contentX1), top, x1, kScreen.y1};
                o->rgb = roles_.dark;
            }
            drop_covered(f, n0, e);
        }
    } else if (!running()) {
        fx g = menu_g(now);
        bool cross = g > 0 && narrow_ >= 0;
        fx k = g > 0 && (cross || sq_src_ == front_) ? squeeze_k(now) : kOne;
        int n0 = f.n;
        side_ops(f, first, front_, kScreen, now, live, cross ? fx_round(fx_mul(fx_int(256), g)) : 0, k);
        scrub_dim(f, n0);
        int n1 = f.n;
        track_ops(f, first, now);
        if (k != kOne)
            squeeze_ops(f, first, n1, front_, k, 0);
        menu_times(f, first, now);
        wait_box(f, first, now);
    } else if (lyric_pair()) {
        lyric_run_ops(f, first, now);
    } else if (list_runs()) {
        side_ops(f, first, move_.to, kScreen, now, live);
        list_gone(f, first, now);
        list_count(f, first, now);
        queue_turn_ops(f, first, now);
    } else if (wipes()) {
        side_ops(f, first, front_, kScreen, now, live);
    } else {
        push_ops(f, first, now, live);
    }
    if (!swipes && !comes() && kb_stands())
        kb_ops(f, first, now);
    map_tab(f, first, now);
    rail_ops(f, first, now, live);
    if (PullCard c = pull_card(now); c.on)
        card_front(f, first, c, now);
    scrub_ops(f, first, now);
#if FD_DEVCTL
    if (log_frames_on() && (!press_drawn_.empty() || press_x_ >= 0)) {
        int x = press_drawn_.empty() ? -1 : press_drawn_.x0, step = x >= 0 && press_x_ >= 0 ? std::abs(x - press_x_) : 0;
        log_info("funeos: style press at %lld band %d %d %d %d step %d\n", (long long)now, press_drawn_.x0,
                 press_drawn_.y0, press_drawn_.x1, press_drawn_.y1, step);
        press_x_ = x;
    }
    Rect sb, sf;
    int sa = 0, sfa = 0;
    if (log_frames_on() && seek_pose(now, sb, sa, sf, sfa))
        log_info("funeos: style band at %lld span %d key %d out %d left %d top %d bottom %d fill %d a %d fa %d\n",
                 (long long)now, sb_.span, sb_.key, (int)(sb_.out >= 0), sb.x0, sb.y0, sb.y1, sf.x1, sa, sfa);
    if (log_frames_on() && menu_run())
        log_info("funeos: style menu at %lld open %d left %d lit %d pos %d press %d\n", (long long)now,
                 fx_round(fx_mul(fx_int(256), menu_g(now))), open_left(now), wh_.lit,
                 fx_round(fx_mul(fx_int(100), menu_pos(now))), wh_.press);
    if (log_frames_on() && pr_.on)
        log_info("funeos: style pull at %lld edge %d finger %d stop %d lit %d fit %d list %d\n", (long long)now,
                 pull_edge(now), pr_.drag ? pr_.f : -1, pr_.stop, wh_.lit, (int)pr_.fit, (int)(pl_[kPlD].whole > 0));
    if (log_frames_on() && (fold_.on || !verb_drawn_.empty()))
        log_info("funeos: style rowfold at %lld open %d edge %d cut %d band %d %d %d %d\n", (long long)now,
                 fx_round(fx_mul(fx_int(256), fold_g(now))), fold_.on ? fold_edge(now) : -1,
                 fold_.on ? fold_cut(now) : 0, verb_drawn_.x0, verb_drawn_.y0, verb_drawn_.x1, verb_drawn_.y1);
#endif
}

static_assert(!board::kStyleUi || kGlassPage == px_of(tok::rail_x0), "the ground's waves cross the page to the rail");
static_assert(kGlassTall == kGlassH, "the ground's mesh has a row where its tile ends");

uint32_t Style::rail_ink() const
{
    constexpr uint32_t kBrightest = 0x787878;
    constexpr double kSign = 3;
    const Roles& r = roles_;
    if (!glass_on() || key_contrast(r.key, kBrightest) >= kSign)
        return r.key;
    fx lo = 0, hi = kOne;
    for (int i = 0; i < 7; i++) {
        const fx mid = (lo + hi) / 2;
        (key_contrast(key_mix(r.key, r.light, mid), kBrightest) >= kSign ? hi : lo) = mid;
    }
    return key_mix(r.key, r.light, fx_mul(hi, (fx)std::lround(glass_level(frame_now_) * kOne)));
}

void Style::glass(Frame& f, uint16_t first, uint16_t ground, int64_t now) const
{
    if (!glass_on() || glass_edge_ < 0 || f.n >= Frame::kOps)
        return;
    const GlassRun& g = glass_;
    GlassLook k;
    k.on = true;
    k.back = g.back;
    k.tile = glass_rect(2 * g.shown);
    k.was = glass_rect(2 * (1 - g.shown));
    k.lit = glass_rect(1).y0 - glass_rect(0).y0;
    k.edge = glass_edge_;
    k.tab = glass_tab_;
    k.page = kStyP0;
    k.rail = roles_.rail;
    k.level = (float)glass_level(now);
    k.turn = g.turn;
    k.a = k.b = (float)g.x;
    double low = g.y;
    if (const GlassGo go = glass_go(); go.y) {
        low += go.y * swipe_d(now) / swipe_span();
    } else if (go.x) {
        const int ms = (int)std::max<int64_t>(move_.end - move_.at, 1);
        const bool swipes = sw_.on && sw_.goal >= 0;
        const bool across = sw_.side == SwipeSide::Left || sw_.side == SwipeSide::Right;
        k.b = (float)(g.x + go.x);
        k.p = swipes ? (float)(swipe_d(now) / swipe_span())
                     : (float)soft(std::clamp<int64_t>(now - move_.at, 0, ms), ms) / kOne;
        k.y = (float)(!swipes ? move_.lat : across ? sw_.lat : kPortraitH);
    }
    k.drift.y = (float)std::fmod(low, 2.0 * kPortraitH);
    if (running() && wipes()) {
        const float at = (float)(now - move_.at) / (float)std::max<int64_t>(move_.end - move_.at, 1);
        k.light = std::clamp(move_.kind == Kind::Out ? 1 - at : at, 0.0f, 1.0f);
    }
    if (g.at >= 0)
        k.song = std::clamp((float)(now - g.at) / kGlassMs, 0.0f, 1.0f);
    glass_parts(f, first, k);
    Op* o = f.add(OpKind::Quad, ground);
    if (!o)
        return;
    const fx scale = fx_div(fx_int(kPortraitH), fx_int(kGlassH));
    o->layer = kStyGlass;
    o->version = glass_gen_;
    o->src = k.tile;
    o->xf = Xform::at(-fx_mul(scale, fx_int(k.tile.x0)), -fx_mul(scale, fx_int(k.tile.y0)));
    o->xf.scale = scale;
    f.glass = k;
}

void Style::scrub_ops(Frame& f, uint16_t first, int64_t now) const
{
    int fade = ms_of(tok::rail_answerMs), a = 256;
    if (!scrub_on_) {
        if (scrub_out_ < 0 || now >= scrub_out_ + fade)
            return;
        a = 256 - (int)((now - scrub_out_) * 256 / fade);
    }
    int h = kScreen.y1 - scrub_top_;
    if (scrub_n_ <= 0 || h <= 0 || !letters_)
        return;
    const Roles& r = roles_;
    int rx0 = px_of(tok::rail_x0), cx = (rx0 + px_of(tok::rail_x1)) / 2, half = kLetterSide / 2;
    Rect tile = scrub_tile(now);
    if (Op* o = f.add(OpKind::Group, (uint16_t)(first + kOpScrub)))
        o->clip = {tile.empty() ? rx0 : tile.x0, kScreen.y0, px_of(tok::rail_x1), kScreen.y1};
    if (!tile.empty()) {
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kSectionCount + 1))) {
            o->src = tile;
            o->rgb = r.toast;
        }
        const Pl& p = pl_[kPlText2];
        bool late = p.whole < scrub_ver_;
        text_left_ = text_left_ || late;
        if (Op* o = late ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + kSectionCount + 2))) {
            o->layer = kStyText2;
            o->version = p.ver;
            o->stand = p.stand();
            o->src = scrub_slot(scrub_slot_);
            o->xf = Xform::at(fx_int(tile.x0 - o->src.x0), fx_int(tile.y0 - o->src.y0));
            o->clip = tile;
        }
    }
    for (int k = 0; k < scrub_n_; k++) {
        int cy = scrub_top_ + (2 * k + 1) * h / (2 * scrub_n_);
        Rect cell{cx - half, cy - half, cx + half, cy + half};
        bool on = k == scrub_at_;
        if (on)
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kSectionCount))) {
                o->src = cell;
                o->rgb = r.key;
                o->a = a;
            }
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + k))) {
            Rect m = letter_rect(scrub_sec_[(size_t)k]);
            o->layer = kStyMark;
            o->version = mark_gen_;
            o->src = m;
            o->xf = Xform::at(fx_int(cell.x0 - m.x0), fx_int(cell.y0 - m.y0));
            o->rgb = on ? r.on_key : r.text2;
            o->a = a;
        }
    }
    f.add(OpKind::End, 0);
}

Rect Style::scrub_tile(int64_t now) const
{
    int in = ms_of(tok::rail_answerMs), rx0 = px_of(tok::rail_x0), tall = px_of(tok::rail_menuTile);
    const Side& sd = sides_[front_];
    if (scrub_at_ < 0 || scrub_at_ >= scrub_n_ || front_ != scrub_side_ || sd.screen != scrub_screen_ || busy())
        return {};
    fx g = soft(std::clamp<int64_t>((scrub_on_ ? now : scrub_out_) - scrub_in_, 0, in), in);
    if (!scrub_on_)
        g = fx_mul(g, kOne - soft(std::clamp<int64_t>(now - scrub_out_, 0, in), in));
    int row = scrub_row_[(size_t)scrub_at_], top = top_of(sd, row), foot = top_of(sd, row + 1);
    int y = std::clamp(scrub_y_ - tall / 2, list_top(sd), kScreen.y1 - tall);
    if (y < foot && y + tall > top)
        y = foot + tall <= kScreen.y1 ? foot : top - tall;
    Rect r{rx0 - fx_round(fx_mul(fx_int(px_of(tok::rail_menuShift)), g)), y, rx0, y + tall};
    return r.x0 < rx0 ? r : Rect{};
}

void Style::scrub_dim(Frame& f, int n0) const
{
    const Side& sd = sides_[front_];
    if (!scrub_on_ || !scrub_low_ || scrub_at_ < 0 || front_ != scrub_side_ || sd.screen != scrub_screen_)
        return;
    int lit = scrub_sec_[(size_t)scrub_at_], light = roles_.light >> 8 & 255, dim = roles_.text2 >> 8 & 255;
    int a = light > 0 ? std::min(256, 256 * dim / light) : 256;
    for (int i = n0; i < f.n; i++) {
        Op& o = f.ops[i];
        if (o.kind != OpKind::Quad || o.layer != kStyL0 + front_)
            continue;
        Rect r = op_bounds(o).intersect(o.clip);
        int y = (r.y0 + r.y1) / 2, row = first_row(sd), rows = rows_shown(sd);
        while (row + 1 < rows && y >= top_of(sd, row + 1))
            row++;
        if (!r.empty() && row < rows && row_letter(sd, (uint32_t)row) != lit)
            o.a = o.a * a / 256;
    }
}

bool Style::page_plain(int side, int64_t now) const
{
    return !pr_.on && page_still(side, now);
}

bool Style::page_still(int side, int64_t now) const
{
    return side == front_ && !busy() && !sw_.on && !pushes_ && !scaled_ && !sides_[side].narrow && !fold_.on &&
           dip_.side < 0 && menu_g(now) <= 0;
}

int Style::row_end(const Side& sd, int row, bool name) const
{
    int w = row_right(sd, row), &x = sd.name_x[row % kTextSlots];
    if (x < 0) {
        sd.ink_row[row & 1] = -1;
        x = row_ink(sd, row, true);
    }
    uint32_t old = pl_[pl_of((uint16_t)(kStyL0 + (int)(&sd - sides_)))].stand();
    if (old && old < sd.text_ver)
        return kScreen.x1;
    return (w > 0 && !name ? edge_of(sd) : x) + kRowInk;
}

void Style::side_ops(Frame& f, uint16_t first, int side, Rect band, int64_t now, bool live,
                     int a, fx k) const
{
    const Side& sd = sides_[side];
    if (lyric_side(sd)) {
        lyric_ops(f, first, a >= 256 && narrow_ >= 0 ? narrow_ : side);
        if (a > 0)
            narrow_ops(f, first, a, k, now);
        int n0 = f.n;
        lyric_head(f, first, side, now);
        if (k != kOne)
            squeeze_ops(f, first, n0, side, k, a);
        lyric_lines(f, first, now);
        return;
    }
    PullPose pose = pull_pose(side, now);
    int ps = (a >= 256 && narrow_ >= 0) || pose.fit ? narrow_ : side;
    int n1 = f.n;
    if (sd.screen == (int)Screen::Home && pose.d > 0)
        home_page(f, first, side, pose, now);
    else if (sd.screen == (int)Screen::Home)
        home_page(f, first, ps, band);
    else if ((cols_side(sd) && col_scroll(sd, now)) || (face_side(sd) && face_dy(sd)) || dev_side(sd))
        col_page(f, first, ps, band, now);
    else if (sd.screen == (int)Screen::Np && !running() && !pr_.on && !pose.d && !a && k == kOne &&
             same_rect(band, kScreen))
        np_page(f, first, ps);
    else if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpPage))) {
        bool list = page_still(side, now) && (ps == side || pose.fit) && (art_list(sd) || text_list(sd)) &&
                    !pl_[ps].stand();
        int foot = list ? page_foot(sides_[ps]) : band.y1;
        o->layer = (uint16_t)(kStyP0 + ps);
        o->version = pl_[ps].ver;
        o->stand = pl_[ps].stand();
        o->src = {band.x0, band.y0, band.x1, std::min(band.y1, foot)};
        o->blend = Blend::Ground;
        if (Op* g = foot < band.y1 ? f.add(OpKind::Fill, (uint16_t)(first + kOpHide)) : nullptr) {
            g->src = {band.x0, foot, band.x1, band.y1};
            g->rgb = roles_.dark;
        }
    }
    if (pose.d > 0 && !pose.fit)
        pull_head_ops(f, first, sd, pose);
    if (a > 0)
        narrow_ops(f, first, a, k, now);
    if (menu_d(now) > 0 && side == front_)
        menu_head_ops(f, first, sd, now);
    bool low = artist_side(sd) && sd.face_low;
    bool album = hero_side(sd) || low;
    if (int tx = px_of(tok::rail_homeTextX), dx = album ? narrow_dx(side, tx, now) : 0; dx) {
        int hx = side_x(sd, tx), top = px_of(tok::rail_homeCoverY), x1 = edge_of(sd), dy = low ? face_dy(sd) : 0;
        Rect under{kScreen.x0, px_of(tok::rail_statusH), kScreen.x1, kScreen.y1};
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpHeroVeil))) {
            o->src = Rect{hx, top + dy, x1 + dx, top + dy + kHeroSlotH}.intersect(under);
            o->rgb = roles_.dark;
        }
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpLabelIn))) {
            o->layer = (uint16_t)(kStyP0 + side);
            o->version = pl_[side].ver;
            o->stand = pl_[side].stand();
            o->src = {hx, top, x1, top + kHeroSlotH};
            o->xf = Xform::at(fx_int(dx), fx_int(dy));
            o->clip = Rect{hx + dx, top + dy, x1 + dx, top + dy + kHeroSlotH}.intersect(under);
        }
    }
    int n0 = f.n;
    sq_rings_ = k != kOne || scaled_;
    if (sd.screen == (int)Screen::Home)
        home_ops(f, first, side, now, live);
    else if (sd.screen == (int)Screen::Np)
        np_ops(f, first, side, band, now, live);
    else if (art_list(sd) || text_list(sd))
        list_ops(f, first, side, band, now);
    sq_rings_ = false;
    if (k != kOne)
        squeeze_ops(f, first, n0, side, k, a);
    if (k == kOne && !a && !pose.d && !pushes_ && same_rect(band, kScreen))
        dip_ops(f, first, n1, side, now);
}

Rect Style::dip_box() const
{
    const Side& sd = sides_[dip_.side];
    const Target& t = dip_.t;
    int rail = px_of(tok::rail_x0);
    switch (t.hit) {
    case Hit::Row: {
        int fy = fold_dy(dip_.side, t.n, frame_now_);
        return {kScreen.x0, top_of(sd, t.n) + fy, rail, top_of(sd, row_next(sd, t.n)) + fy};
    }
    case Hit::Next: {
        Rect r = next_drawn(t.n, frame_now_);
        return {kScreen.x0, r.y0, rail, r.y1};
    }
    case Hit::Recent:
    case Hit::Pin:
        return t.n >= 0 && t.n < kRecentCells ? home_drawn(sd, cover_art(t.hit == Hit::Pin, t.n)) : Rect{};
    case Hit::Heard:
        return heard_side(sd) && t.n >= 0 && t.n < heard_count(heard_) ? heard_drawn(sd, t.n) : Rect{};
    case Hit::Hero:
        return home_drawn(sd, hero_art());
    default:
        return target_rect(sd, t);
    }
}

Rect Style::dip_map(Rect r, fx q) const
{
    Rect b = dip_box();
    fx k = kOne - fx_mul(kDipSink, q), cx = fx_int(b.x0 + b.x1) / 2, cy = fx_int(b.y0 + b.y1) / 2;
    auto to = [&](int v, fx c) { return fx_round(c + fx_mul(fx_int(v) - c, k)); };
    return {to(r.x0, cx), to(r.y0, cy), to(r.x1, cx), to(r.y1, cy)};
}

void Style::dip_matrix(Rect r, fx q, double* m) const
{
    double u = (double)q / kOne, s = 1 - u * kDipSink / kOne, cx = (r.x0 + r.x1) / 2.0, cy = (r.y0 + r.y1) / 2.0;
    double ax = -kDipTurn * u * std::clamp((dip_.y - cy) / (cy - r.y0), -1.0, 1.0);
    double ay = kDipTurn * u * std::clamp((dip_.x - cx) / (cx - r.x0), -1.0, 1.0);
    const double at[9] = {s * std::cos(ay), 0, 0, s * std::sin(ay) * std::sin(ax), s * std::cos(ax), 0,
                          s * std::sin(ay) * std::cos(ax) / kDipEye, -s * std::sin(ax) / kDipEye, 1};
    std::copy(at, at + 9, m);
    for (int i = 0; i < 3; i++)
        m[3 * i + 2] -= m[3 * i] * cx + m[3 * i + 1] * cy;
    for (int i = 0; i < 3; i++) {
        m[i] += cx * m[6 + i];
        m[3 + i] += cy * m[6 + i];
    }
}

bool Style::dip_pose(Frame& f, Op& o, const double* m, double kx, double ky, double x, double y) const
{
    double h[9];
    for (int i = 0; i < 3; i++) {
        h[3 * i] = m[3 * i] * kx;
        h[3 * i + 1] = m[3 * i + 1] * ky;
        h[3 * i + 2] = m[3 * i] * x + m[3 * i + 1] * y + m[3 * i + 2];
    }
    for (int i = 0; i < 9; i++)
        h[i] /= i < 8 ? h[8] : 1;
    h[8] = 1;
    const Hom* hm = f.homography(h);
    if (!hm)
        return false;
    o.xf = Xform::homography(hm);
    o.sample = Sample::Linear;
    return true;
}

void Style::dip_ops(Frame& f, uint16_t first, int n0, int side, int64_t now) const
{
    fx q = side == dip_.side ? dip_q(now) : 0;
    Rect r = q > 0 ? dip_box() : Rect{};
    if (r.empty())
        return;
    double m[9];
    dip_matrix(r, q, m);
    int dark = 256 - fx_round(fx_mul(q, fx_int(kDipTone))), left = kDipQuads;
    auto pose = [&](Op& o, double kx, double ky, double x, double y) {
        return left-- > 0 && dip_pose(f, o, m, kx, ky, x, y);
    };
    auto turn = [&](Op& o) {
        double k = (double)o.xf.scale / kOne;
        if (!pose(o, k, k, (double)o.xf.x / kOne, (double)o.xf.y / kOne))
            return;
        if (o.layer == kStyArt || o.layer == kStyP0 || o.layer == kStyP0 + 1)
            o.gain = o.gain * dark / 256;
        else
            o.a = o.a * dark / 256;
    };
    bool cover = home_cover(dip_.t.hit) || dip_.t.hit == Hit::Hero || dip_.t.hit == Hit::Nine;
    Rect in = r.grow(px_of(tok::rail_artRing)), bar;
    for (int i = n0; i < f.n; i++)
        if (f.ops[i].kind == OpKind::Fill && f.ops[i].id == first + kOpPress)
            bar = f.ops[i].src.intersect(r);
    int w = n0, at = -1;
    bool turned = false;
    for (int i = n0; i < f.n; i++) {
        Op o = f.ops[i];
        int id = o.id - first;
        Rect d = o.kind == OpKind::Quad || o.kind == OpKind::Fill ? op_bounds(o).intersect(o.clip) : Rect{};
        bool own = !d.empty() && same_rect(d.intersect(in), d) && id != kOpPress &&
                   (id != kOpPressCopy || value_side(sides_[side])) && id != kOpHide;
        if (own && !cover && (id == kOpRing || (id >= kOpRingFills && id < kOpRingFills + 4)))
            continue;
        if (own && cover && id == kOpHeroVeil && turned) {
            double kx = (double)(o.src.x1 - o.src.x0) / (kSolid.x1 - kSolid.x0);
            double ky = (double)(o.src.y1 - o.src.y0) / (kSolid.y1 - kSolid.y0);
            o.kind = OpKind::Quad;
            o.layer = kStyMark;
            o.version = mark_gen_;
            if (pose(o, kx, ky, o.src.x0 - kSolid.x0 * kx, o.src.y0 - kSolid.y0 * ky)) {
                o.src = kSolid;
                f.ops[w++] = o;
            }
            continue;
        }
        bool gone = !cover && id == kOpHide && !d.empty() && same_rect(d.intersect(in), d);
        if (at < 0 && (own || gone || (id == kOpPress && !bar.empty())))
            at = w;
        if (gone) {
            o = plain_op(side, d.grow(2));
            o.id = (uint16_t)(first + kOpHide);
            turn(o);
            f.ops[w++] = o;
            continue;
        }
        if (own && !bar.empty() && (o.layer == kStyL0 || o.layer == kStyL1))
            o.clip.x1 = std::min(o.clip.x1, bar.x0);
        if (own && o.clip.empty())
            continue;
        if (own && o.kind == OpKind::Fill)
            o.src = dip_map(o.src, q);
        f.ops[w++] = o;
        if (own && o.kind == OpKind::Quad && !o.xf.hom) {
            turn(f.ops[w - 1]);
            turned = true;
        }
    }
    f.n = w;
    if (cover)
        return;
    int rest = r.y0;
    if (dip_.t.hit == Hit::Item)
        rest += px_of(tok::rail_homeItemsTop) + dip_.t.n * px_of(tok::rail_homeItemH) -
                home_item(dip_.t.n, home_edge(sides_[side]));
    Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpDip));
    if (!o)
        return;
    o->layer = (uint16_t)(kStyP0 + side);
    o->version = pl_[side].ver;
    o->stand = pl_[side].stand();
    o->src = {r.x0, rest, r.x1, rest + r.y1 - r.y0};
    o->xf = Xform::at(0, fx_int(r.y0 - rest));
    int over = dip_.t.hit == Hit::Row ? list_top(sides_[side]) : px_of(tok::rail_statusH);
    o->clip = {kScreen.x0, over, r.x1, kScreen.y1};
    turn(*o);
    if (at >= 0)
        std::rotate(f.ops + at, f.ops + f.n - 1, f.ops + f.n);
}

Op Style::plain_op(int side, Rect at) const
{
    constexpr int kTimes = 4, kX = px_of(tok::rail_contentX0), kY = px_of(tok::rail_statusH) + 4;
    Op o;
    o.kind = OpKind::Quad;
    o.layer = (uint16_t)(kStyP0 + side);
    o.version = pl_[side].ver;
    o.stand = pl_[side].stand();
    o.src = {kX, kY, kX + (at.x1 - at.x0 + kTimes - 1) / kTimes, kY + (at.y1 - at.y0 + kTimes - 1) / kTimes};
    o.xf = Xform::at(fx_int(at.x0 - kTimes * kX), fx_int(at.y0 - kTimes * kY));
    o.xf.scale = kTimes * kOne;
    o.sample = Sample::Linear;
    return o;
}

fx Style::squeeze_k(int64_t now) const
{
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), g = px_of(tok::rail_x0) - x1;
    return fx_div(fx_int(open_left(now) - g - x0), fx_int(x1 - x0));
}

int Style::sq_x(int x, fx k)
{
    int x0 = px_of(tok::rail_contentX0);
    return x <= x0 ? x : x0 + fx_round(fx_mul(fx_int(x - x0), k));
}

int Style::side_x(const Side& sd, int x)
{
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1);
    return sd.narrow && !sd.keep && x > x0 ? x0 + (x - x0) * (sd.narrow - x0) / (x1 - x0) : x;
}

int Style::narrow_dx(int side, int x, int64_t now, bool fixed) const
{
    const Side& sd = sides_[side];
    if (!sd.narrow || side != sq_src_)
        return 0;
    int dx = sq_x(x, menu_g(now) > 0 ? squeeze_k(now) : kOne) - (fixed ? x : side_x(sd, x));
    return std::abs(dx) > 1 ? dx : 0;
}

void Style::squeeze_ops(Frame& f, uint16_t first, int n0, int side, fx k, int a) const
{
    const Side& sd = sides_[side];
    Screen sc = (Screen)sd.screen;
    bool home = home_head(sd), np = sc == Screen::Np, art = art_list(sd);
    int x0 = px_of(tok::rail_contentX0), rx0 = px_of(tok::rail_x0);
    uint16_t rows = (uint16_t)(kStyL0 + side);
    int ring_y = art && sd.rings && sd.ring_row >= 0 ? row_art(sd, sd.ring_row).y0 : 0;
    auto scale = [&](int y, int y0) { return y0 + fx_round(fx_mul(fx_int(y - y0), k)); };
    auto box = [&](Rect r, int y0) {
        int bx = sq_x(r.x0, k);
        return Rect{bx, scale(r.y0, y0), bx + fx_round(fx_mul(fx_int(r.x1 - r.x0), k)), scale(r.y1, y0)};
    };
    auto span = [&](Rect c) { return Rect{sq_x(c.x0, k), c.y0, c.x1 >= rx0 ? c.x1 : sq_x(c.x1, k), c.y1}; };
    int md = a > 0 ? menu_d(frame_now_) : 0, x1 = px_of(tok::rail_contentX1);
    bool queue = queue_list(sd);
    int right = queue ? kOpQueueTimes : kOpRowTimes;
    int last = queue ? kOpRing - 1 : right + kTextRowsFit + 1;
    bool ctl = false;
    auto shorten = [&](Op& o, int id) {
        if (home && id == kOpHeroText)
            o.clip.y1 = std::min(o.clip.y1, px_of(tok::rail_homeProgressY) + px_of(tok::rail_homeProgressH));
        if (np && o.layer == kStyT && id == kOpNpLine + kNpQuads - 2)
            o.clip.x1 = std::min(o.clip.x1, x1 - md - times_w(slots_[line_slot_]));
        if (np && o.layer == rows) {
            Count c = counting(frame_now_);
            int row = std::clamp((o.clip.y0 - kNextTop) / kNextRowH, 0, kNextRows - 1);
            int left = times_left(c.a < 0 ? Count{line_slot_, line_slot_} : c, row, row);
            o.clip.x1 = left < rx0 ? std::min(o.clip.x1, left - md) : o.clip.x1;
        }
    };
    int w = n0;
    for (int i = n0; i < f.n; i++) {
        Op o = f.ops[i];
        int id = o.id - first;
        ctl = ctl || (o.kind == OpKind::Group && id == kOpCtl);
        if (ctl) {
            f.ops[w++] = o;
            ctl = o.kind != OpKind::End;
            continue;
        }
        if (dev_side(sd) && ((id >= kOpDev && id < kOpDev + 3 * kDevTiles) ||
                             (id >= kOpHot && id < kOpHot + 3 * kDevHot) ||
                             std::find(std::begin(kOpDevSub), std::end(kOpDevSub), id) != std::end(kOpDevSub) ||
                             std::find(std::begin(kOpDevWipe), std::end(kOpDevWipe), id) != std::end(kOpDevWipe))) {
            f.ops[w++] = o;
            continue;
        }
        if (cols_side(sd) && id >= kOpColPick && id < kOpDip) {
            if (o.kind == OpKind::Fill) {
                o.src = span(o.src);
            } else {
                Rect d = xform_bounds(o.xf, o.src);
                int cx = (d.x0 + d.x1) / 2;
                o.xf.x = fx_int(sq_x(cx, k)) - fx_mul(k, fx_int(o.src.x0 + (o.src.x1 - o.src.x0) / 2));
                o.xf.y = fx_int(d.y0 + kEqGainBase) - fx_mul(k, fx_int(o.src.y0 + kEqGainBase));
                o.xf.scale = k;
                o.sample = Sample::Linear;
            }
        } else if (o.kind == OpKind::Quad && o.layer == kStyArt && !o.xf.hom) {
            bool nine = np && id >= kOpNine && id < kOpNine + kRecentCells;
            Rect d = xform_bounds(o.xf, o.src), m = box(d, nine ? np_art().y0 : d.y0);
            fx s = fx_mul(o.xf.scale, k);
            o.xf.x = fx_int(m.x0) - fx_mul(s, fx_int(o.src.x0));
            o.xf.y = fx_int(m.y0) - fx_mul(s, fx_int(o.src.y0));
            o.xf.scale = s;
            o.sample = Sample::Linear;
            o.clip = same_rect(o.clip.intersect(d.grow(1)), o.clip) ? box(o.clip, nine ? np_art().y0 : d.y0)
                                                                      : span(o.clip);
        } else if (o.kind == OpKind::Fill && !o.layer) {
            bool bar = home && (id == kOpTrack || id == kOpFill);
            bool keep = (home && (id == kOpHomeGround || id == kOpFoldGround)) || id == kOpPress;
            if (bar) {
                o.src = span(o.src);
                o.clip = span(o.clip);
            } else if (!keep) {
                bool ring = art && id >= kOpRingFills && id < kOpRingFills + 4;
                Rect d = o.src;
                o.src = box(d, ring ? ring_y : d.y0);
                o.clip = same_rect(o.clip.intersect(d.grow(1)), o.clip) ? box(o.clip, ring ? ring_y : d.y0)
                                                                          : span(o.clip);
            }
        } else if (o.kind == OpKind::Quad && a > 0 && !o.xf.hom &&
                   (o.layer == rows || o.layer == kStyT || o.layer == kStyText2) &&
                   !(home && id == kOpHeroName) && !(np && id == kOpNpName)) {
            bool ends = artist_side(sd) ? id >= kOpFaceTimes : id >= right && id <= last;
            if (md > 0 && !home && !np && row_times(sd) && o.layer == rows && ends) {
                f.ops[w++] = o;
                continue;
            }
            if (a >= 256)
                continue;
            int bx = home && o.layer == kStyText2 ? px_of(tok::rail_homeTextX)
                     : art && o.layer == rows    ? line_song(sd, id - kOpRows) ? x0 : art_x(sd)
                     : np && o.layer == rows     ? px_of(tok::rail_nextTextX)
                                                 : x0;
            int dx = sq_x(bx, k) - bx;
            o.xf.x += fx_int(dx);
            if (o.clip.x0 > kScreen.x0)
                o.clip.x0 += dx;
            if (o.clip.x1 < rx0)
                o.clip.x1 += dx;
            if (md > 0)
                shorten(o, id);
            o.a = o.a * (256 - a) / 256;
        }
        f.ops[w++] = o;
    }
    f.n = w;
}

void Style::narrow_ops(Frame& f, uint16_t first, int a, fx k, int64_t now) const
{
    const Side& sd = sides_[narrow_];
    uint16_t layer = (uint16_t)(kStyL0 + narrow_);
    const Pl& lp = pl_[pl_of(layer)];
    int rx0 = px_of(tok::rail_x0), g = rx0 - px_of(tok::rail_contentX1);
    f.add(OpKind::Group, (uint16_t)(first + kOpNarrow));
    if (a < 256 && sd.screen == (int)Screen::Home) {
        home_page(f, first, narrow_, kScreen, a);
    } else if (a < 256 && ((cols_side(sd) && col_scroll(sd, now)) || (face_side(sd) && face_dy(sd)) ||
                           dev_side(sd))) {
        col_page(f, first, narrow_, kScreen, now, a);
    } else if (Op* o = a < 256 ? f.add(OpKind::Quad, (uint16_t)(first + kOpPage)) : nullptr) {
        o->layer = (uint16_t)(kStyP0 + narrow_);
        o->version = pl_[narrow_].ver;
        o->stand = pl_[narrow_].stand();
        o->src = kScreen;
        o->src.y1 = sd.screen == (int)Screen::Np ? px_of(tok::rail_statusH) : o->src.y1;
        o->a = a;
    }
    if (Rect b = battery_level(); !b.empty())
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpBattery))) {
            int nx = edge_of(sd) - px_of(tok::rail_contentX1);
            o->src = {b.x0 + nx, b.y0, b.x1 + nx, b.y1};
            o->rgb = shown_.status.charging ? roles_.key : roles_.text2;
            o->a = a;
        }
    bool low = artist_side(sd) && sd.face_low;
    if (a < 256 && (hero_side(sd) || low)) {
        int tx = px_of(tok::rail_homeTextX), top = px_of(tok::rail_homeCoverY), x = sq_x(tx, k);
        int dy = low ? face_dy(sd) : 0;
        Rect under{kScreen.x0, px_of(tok::rail_statusH), kScreen.x1, kScreen.y1};
        Rect wide{tx, top, edge_of(sides_[front_]), top + kHeroSlotH};
        Rect thin{side_x(sd, tx), top, edge_of(sd), top + kHeroSlotH};
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpHeroVeil))) {
            Rect all = wide.unite(thin);
            o->src = Rect{all.x0, all.y0 + dy, all.x1, all.y1 + dy}.intersect(under);
            o->rgb = roles_.dark;
        }
        auto hero = [&](uint16_t id, int side, Rect src, int alpha) {
            if (Op* o = alpha > 0 ? f.add(OpKind::Quad, (uint16_t)(first + id)) : nullptr) {
                o->layer = (uint16_t)(kStyP0 + side);
                o->version = pl_[side].ver;
                o->stand = pl_[side].stand();
                o->src = src;
                o->xf = Xform::at(fx_int(x - src.x0), fx_int(dy));
                o->clip = Rect{x, src.y0 + dy, x + src.x1 - src.x0, src.y1 + dy}.intersect(under);
                o->a = alpha;
            }
        };
        hero(kOpLabelIn, front_, wide, 256 - a);
        hero(kOpHeroText, narrow_, thin, a);
    }
    auto quad = [&](uint16_t id, Rect src, int dx, int dy, Rect clip) {
        if (Op* o = clip.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id))) {
            o->layer = layer;
            o->version = lp.ver;
            o->stand = lp.stand();
            o->src = src;
            o->xf = Xform::at(fx_int(dx), fx_int(dy));
            o->clip = clip;
            o->a = a;
        }
    };
    if (home_head(sd)) {
        int tx = px_of(tok::rail_homeTextX), hx = side_x(sd, tx);
        int top = px_of(tok::rail_homeCoverY);
        Rect src{hx, top, edge_of(sd), top + kHeroSlotH};
        int dx = sq_x(tx, k) - hx;
        if (menu_d(now) > 0)
            src.y1 = px_of(tok::rail_homeProgressY) + px_of(tok::rail_homeProgressH);
        if (tm_.at < 0)
            quad(kOpHeroText, src, dx, 0,
                 Rect{src.x0 + dx, src.y0, src.x1 + dx, src.y1}.intersect(hero_view(narrow_, now)));
    } else if (sd.screen == (int)Screen::Np) {
        int tx = px_of(tok::rail_nextTextX), dx = sq_x(tx, k) - side_x(sd, tx);
        if (tm_.at < 0)
            narrow_rows_ops(f, first, layer, a, now, std::abs(dx) > 1 ? dx : 0);
    } else if (art_list(sd) || text_list(sd)) {
        bool art = art_list(sd), album = hero_side(sd);
        int ax = art_x(sd), dx = art && !sd.keep ? sq_x(ax, k) - art_side_x(sd) : 0;
        uint16_t at = (uint16_t)(album ? kOpAlbumRows : kOpRows);
        Rect view{kScreen.x0, list_top(sd), rx0, kScreen.y1};
        bool fold = !art && folding(sd, now);
        if (blocks(sd)) {
            FoldDraw fd[kTextSlots];
            int grow[kTextSlots], left = open_left(now);
            std::fill(std::begin(grow), std::end(grow), 256);
            set_blocks(f, first, sd, fd, set_list(sd, sd, kScreen, now, fd), left,
                       fx_div(fx_int(left - px_of(tok::rail_contentX0)), fx_int(rx0 - px_of(tok::rail_contentX0))), grow,
                       -1, view, now);
        }
        if (fold) {
            FoldDraw fd[kTextSlots];
            for (int m = 0, nf = fold_draw(sd, now, fd, kTextSlots); m < nf; m++)
                fold_quad(f, (uint16_t)(first + at + m), layer, fd[m], dx, view, a);
        }
        for (int r = first_row(sd), n = fold ? r : rows_shown(sd); r < n; r++) {
            Rect s = row_slot(sd, r), rb = row_band(sd, r);
            int nx = cover_row(sd, r) ? dx : 0;
            if (s.empty())
                continue;
            Rect clip = Rect{kScreen.x0, top_of(sd, r), kScreen.x1, top_of(sd, r + 1)}.intersect(view);
            if ((queue_list(sd) || !cover_row(sd, r)) && seek_hides(rb.y0, rb.y1, now))
                clip.x1 = std::min(clip.x1, row_ink(sd, r, true) + g);
            if (int rw = row_times(sd) && menu_d(now) > 0 ? row_right(sd, r) : 0; rw > 0)
                clip.x1 = std::min(clip.x1, edge_of(sd) - rw - px_of(tok::rail_trackTitleGap));
            for (int l = 0; l < row_quads(sd, r); l++) {
                s = row_slot(sd, r, l);
                quad((uint16_t)(at + row_op(sd, r, first_row(sd)) + l), s, nx - s.x0,
                     top_of(sd, r) + line_dy(sd, r, l) - s.y0, clip);
            }
        }
        if (sign_page(sd))
            sign_word_op(f, (uint16_t)(first + kOpSignWord), sd, a);
    }
    f.add(OpKind::End, 0);
}

const Style::FormRun* Style::menu_run() const
{
    return form_.kind == Form::Menu && form_.drawn ? &form_ : nullptr;
}

fx Style::menu_g(const FormRun& r, int64_t now) const
{
    if (r.in_at < 0)
        return r.g0;
    int64_t t = r.pause >= 0 ? r.pause : now, out = form_out_at(r);
    int ms = ms_of(tok::rail_panelMs);
    if (t < out)
        return fx_lerp(r.g0, kOne, soft(std::clamp<int64_t>(t - r.in_at, 0, ms), ms));
    return fx_lerp(r.g1, 0, soft(std::min<int64_t>(t - out, ms), ms));
}

fx Style::menu_g(int64_t now) const
{
    const FormRun* r = menu_run();
    return r ? menu_g(*r, now) : 0;
}

int Style::open_left(int64_t now) const
{
    if (!menu_run() && pr_.on)
        return pull_edge(now);
    return px_of(tok::rail_x0) - fx_round(fx_mul(fx_int(px_of(tok::rail_menuShift)), menu_g(now)));
}

static constexpr int64_t kWheelStands = INT64_MAX / 2;

fx Style::menu_pos(int64_t now) const
{
    int ms = ms_of(tok::rail_panelMs);
    if (const FormRun* r = menu_run(); r && r->in_at >= 0)
        now = std::min(now, form_out_at(*r));
    if (!runs(wh_.turn_at, now, ms))
        return fx_int(wh_.lit);
    int t = (int)std::max<int64_t>(now - wh_.turn_at, 0);
    return fx_lerp(wh_.turn0, fx_int(wh_.lit), curve(Curve::Sweep, fx_div(fx_int(t), fx_int(ms))));
}

Rect Style::slot_rows() const
{
    const board::KeySpan& s = board::kKeySpans[(size_t)span_at(board::kKeyPlay)];
    int c = key_mid({s.top, s.bottom}), h = px_of(tok::rail_menuTile);
    return {px_of(tok::rail_x0) - px_of(tok::rail_menuShift), c - h / 2, px_of(tok::rail_x1), c - h / 2 + h};
}

fx Style::tile_d(int i, int64_t now) const
{
    int n = wh_.rows.n;
    fx d = fx_int(i) - menu_pos(now), half = fx_int(n) / 2;
    while (n >= 5 && d >= half)
        d -= fx_int(n);
    while (n >= 5 && d < -half)
        d += fx_int(n);
    return d;
}

void Style::wheel_to(int i, int64_t now)
{
    fx d = tile_d(i, now);
    wh_.turn0 = fx_int(i) - d;
    wh_.turn_at = wheel_from(now);
    wh_.lit = i;
    seq_++;
}

int64_t Style::wheel_from(int64_t now) const
{
    if (const FormRun* r = menu_run())
        return r->in_at < 0 ? -1 : std::max(now, form_land(*r));
    if (pr_.on && pr_.drag)
        return kWheelStands;
    return pr_.on && pr_.set >= 0 ? std::max(now, pr_.set + pr_.ms) : now;
}

void Style::wheel_wait(int64_t until, int64_t now)
{
    fx pos = menu_pos(now);
    if (pos == fx_int(wh_.lit))
        return;
    wh_.turn0 = pos;
    wh_.turn_at = until;
}

Rect Style::tile_rect(int i, int64_t now) const
{
    int n = wh_.rows.n, rx0 = px_of(tok::rail_x0);
    if (!wheel_on() || i < 0 || i >= n)
        return {};
    int y = slot_rows().y0 + fx_round(fx_mul(fx_int(px_of(tok::rail_textPitch)), tile_d(i, now)));
    int x0 = open_left(now) + rx0 - px_of(tok::rail_contentX1);
    return x0 < rx0 ? Rect{x0, y, rx0, y + px_of(tok::rail_menuTile)} : Rect{};
}

int Style::tile_at(int x, int y, int64_t now) const
{
    const FormRun* r = menu_run();
    if (r ? r->in_at < 0 || now >= form_out_at(*r) : !pull_keys(now))
        return -1;
    for (int i = 0; i < wh_.rows.n; i++) {
        Rect t = tile_rect(i, now);
        fx d = std::abs(tile_d(i, now));
        if (fx_mul(tok::rail_menuFade, d) < kOne && x >= t.x0 && x < t.x1 && y >= t.y0 && y < t.y1)
            return i;
    }
    return -1;
}

int Style::menu_press_left(int64_t now) const
{
    int rx0 = px_of(tok::rail_x0), in = ms_of(tok::rail_answerMs), out = ms_of(tok::rail_answerMs);
    auto ease = [](int from, int to, int64_t t, int ms) {
        return fx_round(fx_lerp(fx_int(from), fx_int(to), soft(std::clamp<int64_t>(t, 0, ms), ms)));
    };
    if (wh_.lift >= 0)
        return ease(wh_.press_lo, rx0, now - wh_.lift, out);
    return ease(wh_.press_l0, tile_rect(wh_.press, now).x0, now - wh_.press_at, in);
}

fx Style::menu_pressed(int64_t now) const
{
    if (wh_.press < 0 || wh_.press >= wh_.rows.n)
        return 0;
    int rx0 = px_of(tok::rail_x0), tx0 = tile_rect(wh_.press, now).x0;
    if (tx0 >= rx0)
        return 0;
    return std::clamp<fx>(fx_div(fx_int(rx0 - menu_press_left(now)), fx_int(rx0 - tx0)), 0, kOne);
}

void Style::menu_ops(Frame& f, uint16_t first, int64_t now) const
{
    const FormRun* r = menu_run();
    if (!r)
        return;
    fx g = menu_g(*r, now);
    const Roles& ro = roles_;
    int rx0 = px_of(tok::rail_x0), n = wh_.rows.n;
    Rect rail{open_left(now), kScreen.y0, rx0, kScreen.y1};
    Rect tile[kMenuRows];
    int alpha[kMenuRows] = {};
    fx mix[kMenuRows] = {}, pressed = menu_pressed(now);
    uint32_t rest[kMenuRows] = {}, ground[kMenuRows] = {};
    for (int i = 0; i < n; i++) {
        fx d = std::abs(tile_d(i, now));
        tile[i] = tile_rect(i, now).intersect(rail);
        alpha[i] = std::max(0, fx_round(fx_mul(fx_int(256), kOne - fx_mul(tok::rail_menuFade, d))));
        mix[i] = std::min(d, kOne);
        rest[i] = key_mix(ro.accent, ro.toast, mix[i]);
        ground[i] = i == wh_.press && pressed > 0 ? key_mix(rest[i], ro.key, pressed) : rest[i];
    }
    for (int i = 0; i < n; i++)
        if (Op* o = tile[i].empty() || alpha[i] <= 0
                        ? nullptr
                        : f.add(OpKind::Fill, (uint16_t)(first + (i ? kOpMenuTile1 + i - 1 : kOpFormGround)))) {
            o->src = tile[i];
            o->rgb = ground[i];
            o->a = alpha[i];
            o->clip = rail;
        }
    int cx = kMenuCx;
    for (int i = 0; i < n; i++) {
        if (tile[i].empty() || alpha[i] <= 0)
            continue;
        int c = menu_cell(wh_.rows.row[i], wh_.rows.value[i]);
        bool on = c >= kIconOnShuffle && c != kIconHeart && c != kIconPerson;
        Rect m = c < kIconCells ? icon_rect(c) : c == kIconPerson ? kPersonCell : on ? kHeartOn : kHeartOff;
        int side = m.x1 - m.x0, cy = (tile_rect(i, now).y0 + tile_rect(i, now).y1) / 2;
        uint32_t rgb = on ? key_ink(ro.seek_fill, ro.key, mix[i], rest[i])
                          : key_ink(ro.on_accent, ro.light, mix[i], rest[i]);
        if (i == wh_.press)
            rgb = held_ink(rgb, on, pressed, ground[i]);
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpMenuCell[i]))) {
            o->layer = kStyMark;
            o->version = mark_gen_;
            o->src = m;
            o->xf = Xform::at(fx_int(cx - side / 2 - m.x0), fx_int(cy - side / 2 - m.y0));
            o->rgb = rgb;
            o->a = menu_dim(i) ? fx_round(fx_mul(fx_int(alpha[i]), tok::alpha_low)) : alpha[i];
            o->clip = tile[i];
        }
    }
    if (!wh_.line || r->in_at < 0)
        return;
    const board::KeySpan& s = board::kKeySpans[(size_t)span_at(board::kKeyPlay)];
    int c = key_mid({s.top, s.bottom}), h = px_of(tok::rail_lineH);
    int l = fx_round(fx_lerp(fx_int(wh_.line_l), fx_int(kMenuX0), g));
    if (Op* o = l < rail.x0 && now < form_out_at(*r) ? f.add(OpKind::Fill, (uint16_t)(first + kOpMenuLine)) : nullptr) {
        o->src = {l, c - h / 2, rail.x0, c + h / 2};
        o->rgb = ro.accent;
        o->a = wh_.line_a;
    }
}

namespace {

constexpr int kPullGap = px_of(tok::rail_x0) - px_of(tok::rail_contentX1);
constexpr int kPullOut = (px_of(tok::rail_x0) - kPullX0) / 2;
constexpr int kPullSide = kPullX1 - px_of(tok::rail_contentX0);
constexpr fx kHeroPart = kOne / 100 * 55;
constexpr int kHeroUnder = px_of(tok::rail_homeArtistBaseline) + px_of(tok::rail_homeSubLine) + kPullSide +
                           px_of(tok::rail_timesGap);
constexpr int kTimeOut = 120, kNameOut = 200, kNameGap = 20;
constexpr int kPullDeep = 480, kBedTap = 200;
constexpr int kPowerMs = ms_of(tok::input_knobHoldLongMs) - ms_of(tok::input_knobHoldMs),
              kPowerLag = 2 * ms_of(tok::rail_stripLag), kPowerLate = ms_of(tok::input_knobHoldMs);
constexpr int kPullTextX = kPullX0 + kPullGap + px_of(tok::rail_toastInset);
constexpr int kPullShut = (kPullX0 + px_of(tok::rail_x0)) / 2, kPullSpan = px_of(tok::rail_x0) - kPullX0 - kPullGap;
constexpr int kPullHalf = kPullX0 / 2;
constexpr int kCardFoot = kScreen.y1 - px_of(tok::rail_contentX0), kCardY = kCardFoot - px_of(tok::rail_artPitch);
constexpr int kCardHead = 44, kCardFan = 14, kCardDip = 62, kCardCovers = 3, kCardSub = 52,
              kCardTurn = 7;
constexpr fx kCardNarrow = kOne / 100 * 55;
constexpr double kCardRows = 0.32, kCardLag = 0.04;
constexpr double kPullRise = 0.12, kPullFall = 0.7;
constexpr uint16_t kOpCard = kOpFormText;
static_assert(!board::kStyleUi || (px_of(tok::rail_artCoverTop) * 2 + kRowSide == px_of(tok::rail_artPitch) &&
                                   px_of(tok::rail_artTextX) > px_of(tok::rail_contentX0) + kRowSide),
              "the folded page's card is one row of an album list, its cover inset in it and its words beside it");

constexpr int kPullTake = 200, kPullGive = kPowerLag + ms_of(tok::rail_pageMs) - kPullTake;
constexpr double kPullNeed = 0.36, kInkSpan = 0.16, kMarkFrom = 0.5, kMarkSpan = 0.4;
constexpr int kMenuBase = px_of(tok::rail_textBaseline) - kTextSlotDy;
constexpr int kMenuRow = px_of(tok::rail_textTop) + kTextSlotDy;
constexpr int kMenuHeadY = px_of(tok::rail_headerBaseline) - kMenuBase, kMenuFootY = kCardY - 2 * kMenuBase;
constexpr int kMenuClear = 310, kMenuLag = 30, kMenuSwipeClear = 260, kMenuSwipeMs = 300, kMenuAfter = 600;
constexpr int kMenuFar = 5, kMenuNear = 5;
constexpr double kMenuSlack = 0.06;

int card_to(int a, int b, fx t) { return fx_round(fx_lerp(fx_int(a), fx_int(b), t)); }

Rect card_moved(Rect r, int dx, int dy) { return {r.x0 + dx, r.y0 + dy, r.x1 + dx, r.y1 + dy}; }

Rect bit_cell(Rect bit, Rect first) { return card_moved(bit, first.x0, first.y0); }

void card_slide(Op& o, int dx, int dy)
{
    if (o.kind == OpKind::Quad) {
        o.xf.x += fx_int(dx);
        o.xf.y += fx_int(dy);
    } else if (o.kind == OpKind::Fill) {
        o.src = card_moved(o.src, dx, dy);
    }
    o.clip = card_moved(o.clip, dx, dy);
}

void card_seen(Frame& f, int from)
{
    int w = from;
    for (int i = from; i < f.n; i++) {
        const Op& o = f.ops[i];
        bool drawn = o.kind == OpKind::Quad || o.kind == OpKind::Fill;
        if (!drawn || (o.a > 0 && !op_bounds(o).empty()))
            f.ops[w++] = f.ops[i];
    }
    f.n = w;
}
constexpr TextStyle kPullName{Weight::StyleSemiBold, px_of(tok::rail_textTitle)};
constexpr TextStyle kQuestTitle{Weight::StyleBold, px_of(tok::rail_header)};
constexpr int kQuestOut = 200, kQuestIn = ms_of(tok::rail_panelMs);
constexpr int kQuestTop = 228, kQuestLine = kFactLine, kQuestInfo = 34, kQuestGap = 24, kQuestDrop = 44, kQuestDy = 160;
constexpr int kAskBar = 17, kAskTrackId = kRailTiles, kAskTileId = kAskTrackId + 2;
constexpr int kInkH = px_of(tok::rail_textPitch) / 2, kInkDy = (px_of(tok::rail_menuTile) - kInkH) / 2;
constexpr int kLevelFoot = kQuestTop + kQuestDrop + (kRailTiles - 1) * px_of(tok::rail_textPitch) +
                           px_of(tok::rail_menuTile);
constexpr TextStyle kBigText{Weight::StyleBold, px_of(tok::rail_volNumber)};
constexpr int kBigW = 64, kBigH = 72, kBigPad = kBigW / 8, kBigBase = 56, kBigRow = 4;
static_assert(!board::kStyleUi || (kBigText.px <= kBigBase && kToastTitle.px * 3 / 2 <= kInkH &&
                                   kBigRow * kBigW <= px_of(tok::rail_x0) - kPullX0),
              "a value's word stands twice in its tile's row of the picture, in the page's ink and in the key's, and a "
              "level's digits are whole over their baseline");
constexpr TextStyle kHeadBig{Weight::StyleBold, px_of(tok::rail_volNumber)};
constexpr TextStyle kHeadLine{Weight::StyleRegular, px_of(tok::rail_toastArtist)};
constexpr int kHeadX1 = px_of(tok::rail_x0) - px_of(tok::rail_toastEllipsis), kHeadW = kHeadX1 - kPullTextX;
constexpr int kHeadTop = 8, kHeadOut = 78, kHeadNet = 112, kHeadEnd = 148, kHeadMid = 46, kHeadAway = 290;
constexpr int kHeadBigBase = 66, kHeadOutBase = 102, kHeadNetBase = 138, kHeadPitch = 240, kHeadFree = kHeadEnd + 4;
constexpr bool kHeadMeets = board::kPowerSpan.top < kHeadEnd;
constexpr Rect head_slot(int i)
{
    int y = text_slot(kPullSlots).y0;
    return {i * kHeadPitch, y, i * kHeadPitch + kHeadW, y + kHeadNet - kHeadTop};
}
constexpr Rect net_slot(int i)
{
    int y = text_slot(kPullSlots).y0 + i * (kHeadEnd - kHeadNet);
    return {2 * kHeadPitch, y, 2 * kHeadPitch + kHeadW, y + kHeadEnd - kHeadNet};
}
constexpr Rect kClockSlot{2 * kHeadPitch, net_slot(1).y1, kPortraitW, net_slot(1).y1 + 40};
constexpr int kMarkWide = kHeadPitch / 3;
constexpr Rect kMarkSlot{kClockSlot.x1 - kMarkWide - kPowerStep, kClockSlot.y0, kClockSlot.x1, kClockSlot.y1};
static_assert(kHeadW > 0 && kHeadW <= kHeadPitch && net_slot(1).x1 <= kPortraitW && kClockSlot.y1 <= kPortraitH &&
                  head_slot(1).y1 <= kPortraitH && kHeadNet - kHeadOut < kHeadOut &&
                  px_of(tok::rail_statusBaseline) < kHeadTop + 40,
              "both copies of the quick menu's status head and the clock sit in StyD side by side under its device "
              "rows");
static_assert(!board::kStyleUi || (kLockWords.y1 <= head_slot(0).y0 && kLockTop + kLockSide <= kPortraitH &&
                                   kLockClockUp + kLockDateDrop + px_of(tok::rail_lockDate) <= kLockWords.y1),
              "the lock's clock and date take the quick menu's device rows in StyD, which the lock never shows");
constexpr int kTouchRail = 1, kTouchBar = 2, kTouchColumn = 3, kTouchHeld = 4, kTouchList = 5, kTouchDone = 6;
constexpr int kStateIds = 4, kInkIds = 1 + 2 * kStateIds, kTileIds = 2 + 2 * kInkIds, kBarIds = kTileIds * kPullRows,
              kListIds = kBarIds + 8, kDevIds = kListIds + 9, kPowerIds = kDevIds + 2 * (kTextRowsFit + 1),
              kPullIds = kPowerIds + 6 + 2 * (kPowerRows - 1), kPullRailIds = 2 + (int)std::size(kGlyphKeys);
constexpr int kMixIds = kDevIds + 1, kMixInk = 5, kMixBar = 2 + 2 * kMixInk, kMixX = 240;
static_assert(!board::kStyleUi || (kMixIds + 2 * kMixBar < kPowerIds && kMixX >= kHeadW &&
                                   2 * kMixX + kHeadW <= kPortraitW),
              "both levels of a mix and their hint take the device rows' ids, which draw only once they are out, and "
              "their words lie side by side in the pressed device row's slot");
static_assert(kPullIds < board::kFrameOps && kPullSpan > 0 && 2 * kDevSlots <= kBarIds &&
                  (!board::kStyleUi || kPullIds + kPullRailIds <= board::kFrameOps),
              "the pull's children ids, local to its Group, and past them the open rail's ground, key block and key "
              "spans fit the style's op ids");

int pull_ease(int from, int to, int64_t t, int ms, Curve c)
{
    fx q = curve(c, fx_div(fx_int((int)std::clamp<int64_t>(t, 0, ms)), fx_int(ms)));
    return fx_round(fx_lerp(fx_int(from), fx_int(to), q));
}

}

bool Style::pull_free(int64_t now) const
{
    const Entry& top = stack_.back();
    if (lk_.on)
        return lock_still() && !busy() && !pr_.on && pull_.n > 0;
    if (!drawn_ || busy() || !view_pulls() || sheet_on() || bar_open() || col_open() || menu_up(now) || fold_.on ||
        pr_.on || sw_.on || pull_.n <= 0)
        return false;
    return !top.shared || (bands_ && top.page != PageId::SvcLogin);
}

bool Style::pull_band(const Event& e, int64_t now) const
{
    return edge_band(e.x) == Gesture::Edge::Right && (std_event(e).px_y >> kFxBits) < kPullY1 && pull_free(now) &&
           !tops(PageId::System);
}

bool Style::pull_keys(int64_t) const { return pr_.on && !pr_.ask && pr_.close < 0 && pr_.seen && !menu_run(); }

bool Style::pull_rest(int64_t now) const
{
    if (!pr_.on)
        return true;
    int ms = ms_of(tok::rail_answerMs);
    for (int i = 0; i < kPullRows; i++)
        if (runs(pr_.tiles[i].at, now, ms) || tile_counts(i, now))
            return false;
    if (mix_runs(now))
        return false;
    if (pr_.quit != -1 || pr_.wipe != -1 || pr_.hide_at >= 0 || qu_.owed || (qu_.v.form && qu_.lit >= 0))
        return false;
    if (pr_.charge >= 0 || pr_.swap >= 0 || pr_.drain_at >= 0 || runs(pr_.head_at, now, ms_of(tok::rail_answerMs)) ||
        runs(pr_.aside_at, now, ms_of(tok::rail_panelMs)))
        return false;
    return !pr_.drag && pr_.set < 0 && pr_.close < 0 && !runs(pr_.lv_at, now, ms) && !runs(pr_.roll_at, now, ms) &&
           !runs(wh_.turn_at, now, ms_of(tok::rail_panelMs)) && !pr_.sc.moving();
}

bool Style::pull_charges() const
{
    return pr_.on && pr_.charge >= 0 && pr_.bar_out < 0 && pr_.swap < 0 && pr_.set < 0 && pr_.close < 0 && !pr_.drag;
}

double Style::pull_pace(int64_t v) { return (double)v * tok::u / kOne / kOne; }

int Style::pull_run(int64_t t) const
{
    int rx0 = px_of(tok::rail_x0), to = pr_.close >= 0 ? rx0 : pull_aim();
    if (pr_.cast)
        return std::clamp((int)std::lround(run_at(pr_.from, to, pr_.v, pr_.ms, (double)t)), kScreen.x0, rx0);
    return pr_.from + (int)std::lround((to - pr_.from) * glide((double)t / pr_.ms, kPullRise, kPullFall));
}

int Style::pull_edge(int64_t now) const
{
    if (pr_.drag)
        return (int)std::lround(pr_.f + run_gap(pr_.gap, now - pr_.born));
    int64_t at = pr_.close >= 0 ? pr_.close : pr_.set;
    return at >= 0 ? pull_run(now - at) : pull_aim();
}

void Style::pull_ride(int to, double v, int64_t now)
{
    int e = pull_edge(now), aim = to == 2 ? kScreen.x0 : to == 1 ? kPullX0 : px_of(tok::rail_x0), d = aim - e;
    int rx0 = px_of(tok::rail_x0), lo = std::min(e, aim), hi = std::max(e, aim);
    int deep = std::max(0, std::min(hi, kPullX0) - lo), near = std::max(0, hi - std::max(lo, kPullX0));
    pr_.ms = std::max({deep ? kPullDeep * (hi - lo) / kPullX0 : 0,
                       near ? ms_of(tok::rail_panelMs) * (hi - lo) / (rx0 - kPullX0) : 0, 1});
    pr_.cast = pr_.drag;
    pr_.v = v;
    if (pr_.cast)
        pr_.ms = (int)std::max(1l, std::lround(run_ms(std::abs(d), rx0, d < 0 ? -v : v)));
    wheel_wait(d ? now + pr_.ms : now, now);
    if (to)
        head_hide(to == 2 && e > kPullX0, now);
    pr_.from = e;
    pr_.stop = to;
    pr_.drag = false;
    pr_.last = now;
    pr_.hold = -1;
    seq_++;
}

Style::PullPose Style::pull_pose(int side, int64_t now) const
{
    PullPose p;
    if (!pr_.on || running() || menu_run() || side != front_ || lk_.on)
        return p;
    int rx0 = px_of(tok::rail_x0), e = pull_edge(now);
    p.d = rx0 - std::clamp(e, kPullX0, rx0);
    p.s = fx_div(fx_int(p.d), fx_int(rx0 - kPullX0));
    p.k = fx_div(fx_int(kNpSide - p.d), fx_int(kNpSide));
    p.fit = pr_.fit && e <= kPullX0 && narrow_ >= 0 && !seek_runs(now);
    return p;
}

bool Style::pull_track(int side) const
{
    return tm_.at >= 0 && sides_[side].screen == (int)Screen::Np && pull_pose(side, frame_now_).d > 0;
}

Style::PullCard Style::pull_card(int64_t now) const
{
    PullCard c;
    int e = pull_edge(now);
    if (!pr_.on || pr_.ask || running() || menu_run() || e >= kPullX0 || lk_.on)
        return c;
    const Side& sd = sides_[front_];
    PullPose pose = pull_pose(front_, now);
    fx q = fx_div(fx_int(kPullX0 - e), fx_int(kPullX0));
    auto part = [&](fx from, fx over) {
        return curve(Curve::SmoothStep, std::clamp<fx>(fx_div(q - from, over), 0, kOne));
    };
    int in = px_of(tok::rail_artCoverTop), size = kRowSide, art = px_of(tok::rail_headerBaseline) - kCardHead + in;
    bool under = true;
    c.on = true;
    c.np = sd.screen == (int)Screen::Np;
    c.home = home_head(sd);
    c.lead = first_row(sd);
    if (c.np) {
        art = np_art().y0 + np_dy(front_, now);
        size = kNpSide - pose.d;
    } else if (c.home) {
        HomePose hp = home_pose(pose);
        art = hero_art().y0;
        size = hp.hero;
    } else if (hero_side(sd)) {
        art = hero_art().y0;
        size = kHeroSide * (kNpSide - pose.d) / kNpSide;
        under = false;
    } else if (face_side(sd)) {
        Rect box = face_box(sd);
        size = box.x1 - box.x0;
        art = std::max(box.y0, -size);
        under = !sd.face_low;
    } else {
        under = false;
        if (art_list(sd) && !artist_side(sd) && (c.lead = cover_next(sd, c.lead)) < rows_shown(sd)) {
            if (int next = cover_next(sd, c.lead + 1);
                row_art(sd, c.lead).y0 < list_top(sd) && next < rows_shown(sd))
                c.lead = next;
            art = row_art(sd, c.lead).y0;
        }
    }
    int dip = under ? kCardDip : 0;
    c.rest = art + size;
    c.wide = q >= kCardNarrow;
    auto even = [&](double from, double to) {
        return (fx)std::lround(glide(((double)q / kOne - from) / (to - from), 0.1, 0.9) * kOne);
    };
    bool album = hero_side(sd);
    bool heads = !c.np && !c.home && !album && !face_side(sd);
    c.start = under ? 0.12 : 0.14;
    c.stop = under ? 0.84 : 1;
    c.from = heads ? px_of(tok::rail_headerBaseline) - fonts_.ascent(kHeaderWord.px) : art;
    c.to = heads ? kCardY + px_of(tok::rail_artTitleBaseline) - fonts_.ascent(px_of(tok::rail_artTitle))
                 : kCardY + in - dip;
    c.ride = even(c.start, c.stop);
    c.up = even(0.84, 1);
    c.go = part(0, kHalf);
    c.aside = part(kOne / 10, kOne / 5);
    c.turn = part(kOne / 100 * 45, kOne / 10);
    c.size = card_to(size, kRowSide, c.ride);
    c.under = card_to(art, kCardY + in - dip, c.ride) + c.size;
    c.art = c.under - c.size + card_to(0, dip, c.up);
    c.right = card_to(e, px_of(tok::rail_x0), even(0.42, 1));
    c.end = std::max(c.right, card_to(e, px_of(tok::rail_x0), part(kOne / 5, kOne / 100 * 35))) - kPullGap;
    c.out = card_away(pr_.line, pr_.line, now);
    return c;
}

int Style::card_away(int y0, int y1, int64_t now) const
{
    double q = (double)(kPullX0 - pull_edge(now)) / kPullX0;
    double late = kCardLag * std::min(1.0, (pull_pow(y0, y1, pr_.line) - 1) / 3);
    double part = std::clamp((q - late) / kCardRows, 0.0, 1.0);
    return (int)std::lround((kPullX0 + px_of(tok::rail_contentX0)) * part);
}

bool Style::card_at(int x, int y, int64_t now) const
{
    PullCard c = pull_card(now);
    return c.on && x >= px_of(tok::rail_focusX) && x < c.right && y >= kCardY && y < kCardFoot;
}

int Style::card_cell(int np, int hero, int size) const
{
    const Cell &a = cells_[np], &b = cells_[hero];
    return size <= kHeroSide && a.id == b.id && a.key == b.key && cell_shows(hero) ? hero : np;
}

void Style::card_line(Frame& f, uint16_t id, int role, bool wide, int x, const int* base, fx k, Rect clip,
                      int64_t now, int a) const
{
    bool home = home_head(sides_[front_]), np = wide || !home, moves = tm_.at >= 0;
    bool thin = !wide && np && !moves && pull_pose(front_, now).fit;
    int slot[2] = {moves ? tm_.from : line_slot_, tm_.to}, box[2] = {}, from[2] = {};
    std::string text[2];
    Rect own[2], to[2];
    auto small = [&](int v) { return fx_round(fx_mul(fx_int(v), k)); };
    for (int i = 0; i < (moves ? 2 : 1); i++) {
        LinePart p[kLineRoles];
        Rect b[kNpBoxes];
        int row = -1;
        line_parts(slots_[slot[i]], np, p);
        track_boxes(slots_[slot[i]], np, b, row);
        if (p[role].r.empty())
            continue;
        Rect r = b[p[role].box];
        r.x0 = p[role].x0;
        from[i] = np ? px_of(role == kLineTitle    ? tok::rail_npTitleBaseline
                             : role == kLineArtist ? tok::rail_npArtistBaseline
                                                   : tok::rail_npAlbumBaseline)
                  : role == kLineTitle ? px_of(tok::rail_homeTitleBaseline)
                                       : px_of(tok::rail_homeArtistBaseline) +
                                             (role == kLineAlbum ? px_of(tok::rail_homeSubLine) : 0);
        own[i] = r;
        box[i] = p[role].box;
        text[i] = p[role].text;
        to[i] = {x, base[i] + small(r.y0 - from[i]), x + small(r.x1 - r.x0), base[i] + small(r.y1 - from[i])};
    }
    auto put = [&](int i, Rect cut) {
        cut = cut.intersect(to[i]);
        Op* o = cut.empty() ? nullptr : f.add(OpKind::Quad, id);
        if (!o)
            return;
        o->layer = thin ? (uint16_t)(kStyL0 + narrow_) : np ? kStyT : kStyText2;
        const Pl& pl = pl_[pl_of(o->layer)];
        int sx = np ? 0 : hero_slot(slot[i]).x0 - px_of(tok::rail_homeTextX);
        int sy = thin ? 0 : np ? np_slot(slot[i]).y0 - kNpLinesTop : hero_slot(slot[i]).y0 - hero_art().y0;
        o->version = pl.ver;
        o->stand = pl.stand();
        o->src = card_moved(own[i], sx, sy);
        o->xf = Xform::at(fx_int(x) - fx_mul(k, fx_int(own[i].x0 + sx)),
                          fx_int(base[i]) - fx_mul(k, fx_int(from[i] + sy)));
        if (k != kOne) {
            o->xf.scale = k;
            o->sample = Sample::Linear;
        }
        o->clip = cut;
        o->a = a;
        if (np && !thin)
            o->rgb = home && role != kLineTitle ? roles_.text2 : np_ink(slots_[slot[i]], box[i]);
    };
    if (!moves) {
        put(0, clip);
        return;
    }
    int half = ms_of(tok::rail_wipeMs) / 2;
    int64_t u = std::min(now, tm_.end) - tm_.at - ms_of(tok::rail_swapGap) * role;
    bool same = text[0] == text[1] && same_rect(to[0], to[1]);
    if (same || u <= 0 || u >= 2 * half) {
        put(same || u > 0 ? 1 : 0, clip);
        return;
    }
    Rect all = (to[0].empty() ? to[1] : to[1].empty() ? to[0] : to[0].unite(to[1])).intersect(clip);
    if (all.empty())
        return;
    bool out = u < half;
    fx p = curve(Curve::Wipe, fx_div(fx_int((int)(out ? u : u - half)), fx_int(half)));
    int d = card_to(0, all.x1 - all.x0, p), edge = tm_.prev ? all.x1 - d : all.x0 + d;
    Rect words = all, head = all;
    (tm_.prev == out ? words.x1 : words.x0) = edge;
    (tm_.prev == out ? head.x0 : head.x1) = edge;
    put(out ? 0 : 1, words);
    if (Op* o = head.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(id + 1))) {
        o->src = o->clip = head;
        o->rgb = tm_.key;
    }
}

void Style::card_back(Frame& f, uint16_t first, const PullCard& c, int64_t now) const
{
    const Side& sd = sides_[front_];
    PullPose pose = pull_pose(front_, now);
    int ps = pose.fit ? narrow_ : front_, rx0 = px_of(tok::rail_x0), top = px_of(tok::rail_statusH);
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), d = pose.d;
    Rect lines{-kPullTextX, top, rx0, kScreen.y1};
    auto page = [&](int id, Rect src, int dx, int dy, Rect clip) {
        clip = clip.intersect(card_moved(src, dx, dy));
        if (Op* o = clip.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id))) {
            o->layer = (uint16_t)(kStyP0 + ps);
            o->version = pl_[ps].ver;
            o->stand = pl_[ps].stand();
            o->src = src;
            o->xf = Xform::at(fx_int(dx), fx_int(dy));
            o->clip = clip;
        }
    };
    auto count = [&](bool on_np, int dy) {
        if (f.add(OpKind::Group, (uint16_t)(first + kOpTimes))) {
            int n = f.n;
            Count at = counting(now);
            bool still = lyric_side(sd) && !seek_runs(now);
            Count own{line_slot_, line_slot_, still ? slots_[line_slot_].second : sk_.from, still ? kOne : at.p};
            line_times(f, first, on_np, tm_.at < 0 ? own : at, dy, kScreen, roles_.text2);
            for (int i = n; i < f.n; i++)
                card_slide(f.ops[i], -c.out, 0);
            f.add(OpKind::End, 0);
        }
    };
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpNarrow))) {
        o->src = kScreen;
        o->rgb = roles_.dark;
    }
    page(kOpPage, {kScreen.x0, kScreen.y0, kScreen.x1, top}, 0, 0, kScreen);
    if (c.np) {
        const Slot& sl = slots_[line_slot_];
        int from = px_of(tok::rail_npAlbumBaseline);
        int base = c.rest + from - np_art().y1, bases[2] = {base, base};
        bool runs = tm_.at >= 0 || seek_runs(now), valid = sl.now.valid;
        int times = std::min(np_times_x(sl), tm_.at < 0 ? kPortraitW : np_times_x(slots_[tm_.to])) - d;
        Rect words = lines;
        if (!pose.fit && valid)
            words.x1 = times - c.out;
        if (valid || tm_.at >= 0)
            card_line(f, (uint16_t)(first + kOpNpLines), kLineAlbum, false, x0 - c.out, bases, kOne, words, now);
        if (runs) {
            count(true, base - from);
        } else if (!pose.fit && valid) {
            const Pl& pl = pl_[pl_of(kStyT)];
            Rect s = np_slot(line_slot_);
            int y0 = np_split(1), sy = s.y0 - kNpLinesTop;
            if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpTrack))) {
                o->layer = kStyT;
                o->version = pl.ver;
                o->stand = pl.stand();
                o->src = {times + d, y0 + sy, x1, kNextTop + sy};
                o->xf = Xform::at(fx_int(-d - c.out), fx_int(base - from - sy));
                o->clip = card_moved({times + d, y0, x1, kNextTop}, -d - c.out, base - from).intersect(lines);
                o->rgb = roles_.text2;
            }
        }
        int n = f.n;
        next_ops(f, first, front_, now);
        for (int i = n; i < f.n; i++) {
            Op& o = f.ops[i];
            if (o.kind != OpKind::Quad && o.kind != OpKind::Fill)
                continue;
            Rect b = op_bounds(o);
            int k = std::clamp(((b.y0 + b.y1) / 2 - kNextTop + d) / kNextRowH, 0, kNextRows - 1);
            int y = kNextTop - d + k * kNextRowH;
            card_slide(o, -card_away(y, y + kNextRowH, now), 0);
        }
        card_seen(f, n);
        return;
    }
    if (c.home) {
        HomePose hp = home_pose(pose);
        int items = px_of(tok::rail_homeItemsTop), pitch = px_of(tok::rail_homeItemH), line = items + hp.drop;
        int edge = std::max(home_edge(sd, hp), top);
        int across = fx_round(fx_mul(fx_int(px_of(tok::rail_recentPitch)), hp.k));
        int cx = x1 - (fonts_.width64(kHomeCount, shown_.home.music.c_str()) + 63) / 64;
        int sub = c.rest + px_of(tok::rail_homeArtistBaseline) + px_of(tok::rail_homeSubLine) - hero_art().y0;
        const int bases[2] = {sub, sub};
        card_line(f, (uint16_t)(first + kOpHeroText), kLineAlbum, false, x0 - c.out, bases, kOne, lines, now);
        if (tm_.at >= 0 || lyric_side(sd))
            count(false, 0);
        if (lyric_side(sd))
            return;
        f.add(OpKind::Group, (uint16_t)(first + kOpLines));
        for (int i = 0, rows = home_rows(); i < rows; i++) {
            int rest = items + i * pitch, y = std::min(rest + hp.drop, home_item(i, edge, line));
            int over = i + 1 < rows ? std::min(rest + pitch + hp.drop, home_item(i + 1, edge, line)) : edge;
            int out = card_away(y, y + pitch, now);
            Rect view{-kPullTextX, y, rx0, over};
            page(i, {kScreen.x0, rest, i ? x1 : cx, rest + pitch}, -out, y - rest, view);
            if (!i)
                page(kHomeRows, {cx, rest, x1, rest + pitch}, -d - out, y - rest, view);
        }
        f.add(OpKind::End, 0);
        int n = f.n, w = n;
        home_ops(f, first, front_, now, false);
        bool times = false;
        for (int i = n; i < f.n; i++) {
            Op o = f.ops[i];
            int id = o.id - first;
            if (!times && (id == kOpHeroText || id == kOpHeroCell || id == kOpHeroVeil || id == kOpHeroName) &&
                o.kind != OpKind::End)
                continue;
            if (times || id == kOpTimes || id == kOpRingFills || id == kOpRingFills + 1 || id == kOpTrack ||
                id == kOpFill) {
                times = o.kind == OpKind::Group || (times && o.kind != OpKind::End);
                card_slide(o, -c.out, 0);
            } else if (o.kind == OpKind::Quad || o.kind == OpKind::Fill) {
                Rect b = op_bounds(o);
                int y = edge + std::max(0, (b.y0 + b.y1) / 2 - edge) / across * across;
                card_slide(o, -card_away(y, y + across, now), 0);
            }
            f.ops[w++] = o;
        }
        f.n = w;
        card_seen(f, n);
        return;
    }
    bool queue = queue_list(sd), face = artist_side(sd), art = art_list(sd) && !queue && !face;
    bool album = hero_side(sd);
    PushRow rows[kPushRows];
    int m = push_rows(front_, pr_.line, rows), down = cols_side(sd) ? -col_scroll(sd, now) : 0;
    auto out = [&](Rect r) {
        int k = 0, y = (r.y0 + r.y1) / 2;
        while (k + 1 < m && y >= rows[k].b1)
            k++;
        return m ? card_away(rows[k].y0, rows[k].y1, now) : c.out;
    };
    if (Rect b[kLineRoles]; (album || (face_side(sd) && sd.face_low)) && page_boxes(sides_[ps], b, nullptr, b) > 2)
        page(kOpLabelIn, {side_x(sides_[ps], px_of(tok::rail_homeTextX)), b[2].y0, edge_of(sides_[ps]), b[2].y1},
             -card_away(b[2].y0, b[2].y1, now), face ? face_dy(sd) : 0, lines);
    if (!face && !dev_side(sd) && f.add(OpKind::Group, (uint16_t)(first + kOpLines))) {
        const PushMemo& memo = push_memo(front_);
        for (int k = 0; k < memo.inks; k++) {
            Rect r = memo.ink[k].intersect({kScreen.x0, list_top(sd), rx0, kScreen.y1});
            if (!r.empty())
                page(k, {kScreen.x0, r.y0 - down, rx0, r.y1 - down}, -out(r), down, {-kPullTextX, r.y0, rx0, r.y1});
        }
        f.add(OpKind::End, 0);
    }
    int n = f.n, w = n, deep = 0;
    list_ops(f, first, front_, kScreen, now);
    for (int i = n; i < f.n; i++) {
        Op o = f.ops[i];
        if (o.kind != OpKind::Quad && o.kind != OpKind::Fill) {
            deep += o.kind == OpKind::Group ? 1 : -1;
            f.ops[w++] = o;
            continue;
        }
        int id = o.id - first, k = first_row(sd) + (id - kOpRows) / 2;
        bool fill = o.kind == OpKind::Fill, row = art && !deep && id >= kOpRows && id < kOpRing;
        bool ring = art && sd.rings && (id == kOpRing || (id >= kOpRingFills && id < kOpRingFills + 4));
        bool cover = row ? fill || o.layer == kStyArt : ring;
        if (cover)
            cover = card_row(sd, c.lead, ring ? sd.ring_row : k);
        else
            cover = !deep && ((face && id == kOpFace) || (album && id == kOpAlbumCell));
        Rect b = op_bounds(o);
        if (cover || b.empty() || b.x0 >= kPullX0)
            continue;
        if (!(set_side(sd) && fill && b.x1 >= rx0 && o.rgb != roles_.dark))
            card_slide(o, -out(b), 0);
        f.ops[w++] = o;
    }
    f.n = w;
}

void Style::card_song(Frame& f, uint16_t first, const PullCard& c, int64_t now) const
{
    HeroSrc hs = hero_src();
    bool moves = tm_.at >= 0, phone = shown_.now.phone && !shown_.now.phone_key;
    int was = c.home ? hs.cell : tm_.to >= 0 ? tm_.np_from : np_cell_[0], is = c.home ? hero_cell_[0] : np_cell_[0];
    bool art = phone || !cells_[was].lost || (moves && !cells_[is].lost);
    int x0 = px_of(tok::rail_contentX0), from = c.np ? np_art().y1 : hero_art().y0;
    int line = px_of(tok::rail_homeTitleLine), x = art ? card_to(x0, px_of(tok::rail_artTextX), c.ride) : x0;
    Rect clip{x0, px_of(tok::rail_statusH), c.end, kScreen.y1};
    const int start[2][2] = {{px_of(tok::rail_npTitleBaseline) - from, px_of(tok::rail_npArtistBaseline) - from},
                             {px_of(tok::rail_homeTitleBaseline) - from, px_of(tok::rail_homeArtistBaseline) - from}};
    const int small[2][2] = {{45, 88}, {37, 72}};
    const fx size[2][2] = {{tok::rail_npTitle, tok::rail_npArtist}, {tok::rail_homeTitle, tok::rail_homeSub}};
    fx head = fx_lerp(kOne, fx_div(tok::rail_artTitle, tok::rail_homeTitle), c.ride);
    fx turn = !c.home ? (c.wide || !art ? kOne : 0) : art ? c.turn : 0;
    int more[2] = {};
    for (int i = 0; c.home && i < 2; i++) {
        Rect b[kNpBoxes];
        int row = -1;
        track_boxes(slots_[!moves ? line_slot_ : i ? tm_.to : tm_.from], false, b, row);
        more[i] = std::max(0, b[0].y1 - b[0].y0 - line);
    }
    for (int role = kLineTitle; role <= kLineArtist; role++) {
        int bases[2];
        for (int i = 0; i < 2; i++) {
            int low = role == kLineArtist ? fx_round(fx_mul(fx_mul(fx_int(more[i]), head), kOne - turn)) : 0;
            bases[i] = card_to(c.under + card_to(start[c.home][role], small[c.home][role], c.ride) + low,
                               kCardY + px_of(role ? tok::rail_artSubBaseline : tok::rail_artTitleBaseline), c.up);
        }
        auto draw = [&](int id, bool wide, int a) {
            fx row = role ? tok::rail_artSub : tok::rail_artTitle;
            fx k = fx_lerp(kOne, fx_div(row, size[c.home && !wide][role]), c.ride);
            card_line(f, (uint16_t)(first + id + 2 * role), role, wide, x, bases, k, clip, now, a);
        };
        if (role == kLineTitle && (more[0] || more[1]) && turn > 0 && turn < kOne) {
            draw(kCardTurn, false, fx_round(fx_mul(fx_int(256), kOne - turn)));
            draw(1, true, fx_round(fx_mul(fx_int(256), turn)));
        } else {
            draw(1, turn >= kHalf, 256);
        }
    }
    Rect at = square(x0, c.art, c.size);
    if (phone) {
        square_ops(f, (uint16_t)(first + 5), (uint16_t)(first + 6), at, front_, kScreen,
                   (c.size - (c.np ? kNpSide : kHeroSide)) / 2);
        return;
    }
    if (!art)
        return;
    int near = c.home ? was : card_cell(was, tm_.to >= 0 ? tm_.hero_from : hero_cell_[0], c.size);
    cell_ops(f, (uint16_t)(first + 5), near, at, kScreen, 256);
    if (int a = hs.held ? home_hold_.veil : veil(now))
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + 6))) {
            o->src = veil_box(at, a);
            o->rgb = roles_.dark;
            o->a = kVeilA;
            o->veil = true;
        }
    if (moves)
        track_cover(f, first, c.home ? is : card_cell(is, hero_cell_[0], c.size), at, kScreen, now);
}

bool Style::card_row(const Side& sd, int lead, int row) const
{
    int at = lead;
    for (int i = 1; i < kCardCovers && at < row; i++)
        at = cover_next(sd, at + 1);
    return at == row;
}

void Style::card_list(Frame& f, uint16_t first, const PullCard& c, int64_t now) const
{
    const Side& sd = sides_[front_];
    PullPose pose = pull_pose(front_, now);
    bool album = hero_side(sd);
    bool art = art_list(sd) && !album && !artist_side(sd);
    int n = rows_shown(sd), x0 = px_of(tok::rail_contentX0), top = px_of(tok::rail_statusH);
    bool covers = art && c.lead < n, hero = album || face_side(sd);
    int in = px_of(tok::rail_artCoverTop);
    Rect clip{x0, top, c.end, kScreen.y1};
    auto ink = [&](int id, uint16_t layer, Rect src, int own, int x, int base, fx k) {
        auto small = [&](int v) { return fx_round(fx_mul(fx_int(v), k)); };
        Rect at{x, base - small(own - src.y0), x + small(src.x1 - src.x0), base + small(src.y1 - own)};
        at = at.intersect(clip);
        if (Op* o = at.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id))) {
            const Pl& p = pl_[pl_of(layer)];
            o->layer = layer;
            o->version = p.ver;
            o->stand = p.stand();
            o->src = src;
            o->xf = Xform::at(fx_int(x) - fx_mul(k, fx_int(src.x0)), fx_int(base) - fx_mul(k, fx_int(own)));
            o->clip = at;
            if (k != kOne) {
                o->xf.scale = k;
                o->sample = Sample::Linear;
            }
        }
    };
    auto title = [&](int x, int base, fx k) {
        ink(1, (uint16_t)(kStyL0 + front_), {x0, kHeadSlot.y0 + 2, kPortraitW, kHeadSlot.y1},
            hero ? kHeroHeadBase : kHeadBase, x, base, k);
    };
    auto under = [&](int x, int base, fx k) {
        if (pr_.sub && press_.painted < 0 && pl_[kPlText2].whole >= pr_.sub_ver)
            ink(2, kStyText2, kPressSlot, kPressSlot.y0 + kCardSub, x, base, k);
    };
    if (album) {
        int tx = px_of(tok::rail_homeTextX), y = hero_art().y0;
        int low = pr_.sub_low ? card_to(px_of(tok::rail_homeSubLine), 0, c.ride) : 0;
        int x = card_to(x0 + (tx - x0) * (kNpSide - pose.d) / kNpSide, px_of(tok::rail_artTextX), c.ride);
        fx k = fx_lerp(kOne, fx_div(tok::rail_artTitle, tok::rail_homeTitle), c.ride);
        auto base = [&](int own) { return c.art + fx_round(fx_mul(fx_int(own - y), k)); };
        clip.x0 = x0 + c.size;
        title(x, base(px_of(tok::rail_homeTitleBaseline)), k);
        under(x, base(px_of(tok::rail_homeArtistBaseline) + low), k);
        cell_ops(f, (uint16_t)(first + 3), hero_cell(sd), square(x0, c.art, c.size), kScreen, 256);
        return;
    }
    if (face_side(sd)) {
        bool wide = !sd.face_low;
        int name = px_of(wide ? tok::rail_npTitleBaseline : tok::rail_homeTitleBaseline);
        int from = px_of(wide ? tok::rail_contentX0 : tok::rail_homeTextX), y = wide ? np_art().y1 : hero_art().y0;
        int near = x0 + (from - x0) * (kNpSide - pose.d) / kNpSide;
        int sub = px_of(wide ? tok::rail_npArtistBaseline : tok::rail_homeArtistBaseline);
        int x = card_to(near, px_of(tok::rail_artTextX), c.ride);
        fx k = fx_lerp(kOne, fx_div(tok::rail_artTitle, wide ? tok::rail_npTitle : tok::rail_homeTitle), c.ride);
        auto base = [&](int own, int to) {
            return wide ? card_to(c.under + own - y, kCardY + to, c.up) : c.art + card_to(own - y, to - in, c.ride);
        };
        clip.x0 = wide ? x0 : std::min(x, x0 + c.size);
        int b0 = base(name, px_of(tok::rail_artTitleBaseline)), b1 = base(sub, px_of(tok::rail_artSubBaseline));
        title(x, b0, k);
        under(x, b1, kOne);
        if (face_own(sd))
            cell_ops(f, (uint16_t)(first + 3), face_cell_, square(x0, c.art, c.size), kScreen, 256);
        return;
    }
    Rect count = count_box(sd);
    int x = covers ? card_to(x0, px_of(tok::rail_artTextX) + (kCardCovers - 1) * kCardFan, c.aside) : x0;
    int head = card_to(px_of(tok::rail_headerBaseline) - kCardHead, kCardY, c.ride);
    title(x, head + card_to(kCardHead, px_of(tok::rail_artTitleBaseline), c.ride), kOne);
    if (!count.empty())
        under(card_to(count.x0 - pose.d, x0, c.go) + x - x0,
              head + card_to(kCardHead, px_of(tok::rail_artSubBaseline), c.go), kOne);
    int pile[kCardCovers], piled = 0;
    for (int k = c.lead; covers && k < n && piled < kCardCovers; k = cover_next(sd, k + 1))
        pile[piled++] = k;
    for (int i = piled - 1; i >= 0; i--) {
        int k = pile[i], own = row_art(sd, k).y0, y = card_to(own, kCardY + in, c.ride);
        Rect at = square(x0 + card_to(0, kCardFan * i, c.ride), y, kRowSide), view = kScreen;
        view.y0 = own < list_top(sd) ? list_top(sd) + y - own : kScreen.y0;
        if (int a = 256 - (kPullX0 - pull_edge(now)) * 2560 / kPullX0; sd.rings && sd.ring_row == k && a > 0)
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + 3))) {
                o->src = card_moved(sd.ring_box, at.x0 - x0, y - own);
                o->rgb = roles_.accent;
                o->a = a;
                o->clip = view;
            }
        cell_ops(f, (uint16_t)(first + 4 + i), sd.cell[k % kArtSlots], at, view, 256);
    }
}

void Style::card_front(Frame& f, uint16_t first, const PullCard& c, int64_t now) const
{
    if (Op* o = f.add(OpKind::Group, (uint16_t)(first + kOpCard)))
        o->clip = {kScreen.x0, px_of(tok::rail_statusH), px_of(tok::rail_x0), kScreen.y1};
    int left = std::max(px_of(tok::rail_focusX), pull_edge(now));
    if (Op* o = c.right > left ? f.add(OpKind::Fill, first) : nullptr) {
        o->src = {left, kCardY, c.right, kCardFoot};
        o->rgb = roles_.dark;
    }
    if (c.np || c.home)
        card_song(f, first, c, now);
    else
        card_list(f, first, c, now);
    f.add(OpKind::End, 0);
}

bool Style::pull_fits(const Side& sd) const
{
    return sd.screen == (int)Screen::Np || art_list(sd) || (text_list(sd) && !cols_side(sd));
}

int Style::pull_bt() const
{
    const PullRow* end = pshow_.row + pshow_.n;
    const PullRow* at = std::find(pshow_.row, end, PullRow::Bluetooth);
    return at == end ? -1 : (int)(at - pshow_.row);
}

Style::PullWord Style::tile_word(const PullFeed& p, int i) const
{
    if (p.row[i] == PullRow::Speed)
        return {kPullSpeed, p.speed};
    if (p.row[i] != PullRow::Bedtime)
        return {p.on[i] ? kPullOn : kPullOff, 0};
    return p.sleep_end ? PullWord{kPullEnd, 0} : p.sleep > 0 ? PullWord{kPullMin, p.sleep} : PullWord{};
}

bool Style::tile_counts(int i, int64_t now) const
{
    const PullTile& t = pr_.tiles[i];
    return t.was.k == kPullMin && tile_word(pshow_, i).k == kPullMin && runs(t.at, now, ms_of(tok::rail_pageMs));
}

Style::PullWord Style::tile_shown(int i, int64_t now) const
{
    PullWord w = tile_word(pshow_, i);
    if (tile_counts(i, now)) {
        const PullTile& t = pr_.tiles[i];
        w.min = (int)count_at(t.was.min, w.min, soft(now - t.at, ms_of(tok::rail_pageMs)));
    }
    return w;
}

fx Style::tile_level(const PullFeed& p, int i) const
{
    PullWord w = tile_word(p, i);
    int64_t left = std::max<int64_t>(0, shown_.len - shown_.pos), most = (int64_t)pull_sleep_max_ * 60000;
    if (w.k == kPullEnd)
        return most > 0 ? (fx)(std::min(left, most) * kOne / most) : 0;
    if (w.k == kPullMin)
        return pull_sleep_max_ > 0 ? fx_div(fx_int(std::min(w.min, pull_sleep_max_)), fx_int(pull_sleep_max_)) : 0;
    if (w.k == kPullSpeed)
        return w.min == 100 ? 0 : kOne;
    return w.k == kPullOn ? kOne : 0;
}

fx Style::pull_level_at(int i, int64_t now) const
{
    const PullTile& t = pr_.tiles[i];
    int ms = ms_of(tok::rail_answerMs);
    fx to = tile_level(pshow_, i);
    if (!runs(t.at, now, ms))
        return to;
    return fx_lerp(t.from, to, curve(Curve::Level, fx_div(fx_int((int)(now - t.at)), fx_int(ms))));
}

int Style::pull_row_at(int y) const
{
    int top = px_of(tok::rail_textTop), at = y - top + px64(pr_.sc.pos());
    int row = y >= top && y < pull_foot_y() && at >= 0 ? at / px_of(tok::rail_textPitch) : -1;
    return row < (int)pshow_.dev.size() ? row : -1;
}

bool Style::pull_row_in(int row, int64_t now) const
{
    const std::string& key = pshow_.dev[(size_t)row].path;
    return std::any_of(pr_.lines.begin(), pr_.lines.end(), [&](const PullLine& l) {
        return l.key == key && l.out == -1 && !l.waits && l.cell >= 0 && pr_.cell_ver[l.cell] <= pl_[kPlD].whole &&
               now >= l.in + ms_of(tok::rail_settleMs);
    });
}

int Style::pull_pick_left(int64_t now) const
{
    int rx0 = px_of(tok::rail_x0), ms = ms_of(tok::rail_answerMs);
    bool out = pr_.pick_out >= 0 && now >= pr_.pick_out;
    fx t = soft(std::clamp<int64_t>(now - (out ? pr_.pick_out : pr_.pick_at), 0, ms), ms);
    return card_to(out ? pr_.pick_lo : rx0, out ? rx0 : px_of(tok::rail_focusX), t);
}

Style::PullRing Style::pull_ring() const
{
    if (qu_.scrolls || qu_.v.form)
        return quest_ring(qu_);
    int from = (int)(qu_.title.size() + qu_.info.size()) + qu_.n, slots = kPullSlots - from;
    int seen = (qu_.foot - qu_.top) / px_of(tok::rail_textPitch) + 2;
    return {(int)qu_.rows.size(), from, slots, std::max(0, (slots - seen) / 2)};
}

Style::PullRing Style::quest_ring(const Quest& q) const
{
    if (q.v.form) {
        int lines = (int)(q.title.size() + q.info.size());
        int cells = (kPullSlots - lines) * kTextSlotH / px_of(tok::rail_menuTile);
        return {(int)q.words.size(), 0, cells, std::max(0, (cells - kAskSeen) / 2)};
    }
    int from = (q.top - kQuestDy + kTextSlotH - 1) / kTextSlotH, slots = kPullSlots - from;
    return {(int)q.words.size(), from, slots, std::max(0, (slots - kQuestSeen) / 2)};
}

int Style::quest_off(const Quest& q) const { return !q.scrolls ? 0 : q.held ? q.off : px64(pr_.sc.pos()); }

pos64 Style::pull_limit() const
{
    if (pr_.ask) {
        int tall = (int)(qu_.scrolls ? qu_.words : qu_.rows).size() * px_of(tok::rail_textPitch) - (qu_.foot - qu_.top);
        return ((pos64)std::max(0, tall) << kFxBits) * kOne / ppu();
    }
    int foot = px_of(tok::rail_textTop) + (int)pshow_.dev.size() * px_of(tok::rail_textPitch);
    int low = pr_.foot.empty() ? kCardY : kMenuFootY + px_of(tok::rail_focusInset);
    return ((pos64)std::max(0, foot - low) << kFxBits) * kOne / ppu();
}

int64_t Style::pull_close_at() const
{
    if (pr_.ask || pr_.stop == 2)
        return -1;
    if (!pr_.on || pr_.down || pr_.drag || pr_.set >= 0 || pr_.close >= 0 || pr_.last < 0)
        return -1;
    return pr_.last + ms_of(tok::rail_menuHold);
}

Rect Style::pull_bar() const
{
    int c = 0, h = px_of(tok::rail_menuTile);
    if constexpr (kKnob) {
        c = key_mid(board::kKnobSpan[0]);
    } else {
        const board::KeySpan& u = board::kKeySpans[(size_t)span_at(board::kKeyVolUp)];
        const board::KeySpan& d = board::kKeySpans[(size_t)span_at(board::kKeyVolDown)];
        c = (key_mid({u.top, u.bottom}) + key_mid({d.top, d.bottom})) / 2;
    }
    int top = std::max(c - h / 2, kHeadFree);
    return {kScreen.x0, top, px_of(tok::rail_x0), top + h};
}

int Style::pull_bar_pct(int x) const
{
    return std::clamp((px_of(tok::rail_x0) - x) * 100 / kPullSpan, 0, 100);
}

void Style::pull_start(const Event& e, int64_t now)
{
    int x = std_event(e).px_x >> kFxBits;
    Event down = e;
    down.x = down_x_;
    pull_begin(now);
    pr_.drag = pr_.down = pr_.slid = pr_.first = true;
    pr_.touch = kTouchRail;
    pr_.x0 = std_event(down).px_x >> kFxBits;
    pull_move(pr_.base - (pr_.x0 - x));
    pull_gap(now);
    dev_did(DevDid::Drag, DevZone::PullBand, now);
    log_info("funeos: style pull start at %lld finger %d edge %d\n", (long long)now, x, pr_.f);
}

void Style::pull_begin(int64_t now, bool eases)
{
    pr_.on = true;
    pr_.arm = false;
    pr_.base = pr_.f = px_of(tok::rail_x0);
    pr_.stop = 0;
    pr_.line = down_ ? (int)(fx_mul(down_y_, tok::u) >> kFxBits)
                     : (board::kPowerSpan.top + board::kPowerSpan.bottom) / 2;
    wh_ = Wheel{};
    wh_.rows.n = pull_.n;
    std::vector<PullDev> laid = pr_.laid ? std::move(pshow_.dev) : pull_.dev;
    pshow_ = pull_;
    pshow_.dev = std::move(laid);
    mix_begin();
    hold_clear();
    if (!eases || press_.row < 0 || now < press_.at) {
        press_drop();
    } else if (press_.out < 0 && !fold_held(press_.side, press_.row)) {
        press_.lo = press_left(now);
        press_.out = now;
        press_.wait = -1;
        press_.carry = press_.keep = false;
    }
    if (form_last().kind != Form::Menu)
        form_out(now);
    tab_out(now);
    rest_at_ = -1;
}

bool Style::power_down(int64_t at, int64_t now)
{
    bool fresh = !pr_.on;
    if (fresh && !pull_free(now))
        return false;
    if (fresh) {
        cancel_touch();
        tap_ok_ = rd_.armed = false;
        pull_begin(now);
        pr_.key = pr_.seen = true;
    }
    power_ride(now);
    if (!pr_.power) {
        pr_.charge = at;
        if (fresh)
            mix_begin();
        bool meets = !mix_clear() && (mix_share(mx_.bar[1], now) > 0 || mix_share(mx_.hint, now) > 0);
        pr_.bar_in = fresh   ? std::min<int64_t>(now + kPowerLate, at + kPowerMs - ms_of(tok::rail_answerMs))
                     : meets ? now + kPullTake
                             : now;
        head_step_out(true, pr_.bar_in, now);
        pr_.bar_out = -1;
        if (wh_.lit)
            wheel_to(0, now);
    }
    log_info("funeos: style power hold at %lld, open %d set %d\n", (long long)now, (int)!fresh, (int)pr_.power);
    return true;
}

void Style::power_ride(int64_t now)
{
    if (wh_.press >= 0 && wh_.lift < 0)
        menu_lift(now);
    if (pr_.down) {
        pr_.touch = kTouchDone;
        pr_.g.reset();
        pr_.scroll = false;
    }
    if (pr_.stop != 1 || pr_.drag || pr_.close >= 0)
        pull_settle(1, 0, now);
    pr_.queue.clear();
    pr_.close = pr_.hold = -1;
    pr_.last = now;
    seq_++;
}

void Style::power_up(int64_t now)
{
    if (!pr_.on || pr_.power || pr_.charge < 0 || pr_.bar_out >= 0)
        return;
    pr_.charge0 = power_level(now);
    pr_.bar0 = power_reach(now);
    pr_.bar_out = now;
    head_step_out(false, now + ms_of(tok::rail_panelMs), now);
    if (pr_.close < 0)
        pr_.last = now;
    seq_++;
    log_info("funeos: style power let go at %lld, %d of 100\n", (long long)now, fx_round(100 * pr_.charge0));
}

bool Style::power_full(int64_t now)
{
    bool fresh = !pr_.on;
    if (fresh || pr_.charge < 0 || pr_.bar_out >= 0) {
        if (!power_down(now, now))
            return false;
    } else {
        power_ride(now);
    }
    if (pr_.power)
        return true;
    pshow_.powers = pull_.powers;
    std::copy(std::begin(pull_.power), std::end(pull_.power), pshow_.power);
    pr_.charge0 = power_level(now);
    pr_.pos0 = menu_pos(now);
    pr_.power = true;
    pr_.swap = now;
    head_step_out(false, now + ms_of(tok::rail_panelMs), now);
    if (fresh) {
        pr_.charge = pr_.swap = pr_.aside_at = -1;
        pr_.aside = false;
    }
    wh_ = Wheel{};
    wh_.rows.n = pshow_.powers;
    log_info("funeos: style power set at %lld, %d rows, fresh %d\n", (long long)now, wh_.rows.n, (int)fresh);
    return true;
}

fx Style::power_level(int64_t now) const
{
    auto drain = [&](int64_t t, int ms, Curve c) {
        return fx_lerp(pr_.charge0, 0, curve(c, fx_div(fx_int((int)std::clamp<int64_t>(t, 0, ms)), fx_int(ms))));
    };
    if (pr_.charge < 0)
        return 0;
    if (pr_.swap >= 0)
        return drain(now - pr_.swap - kPowerLag, ms_of(tok::rail_pageMs), Curve::Sweep);
    if (pr_.bar_out >= 0)
        return drain(now - pr_.bar_out, ms_of(tok::rail_answerMs), Curve::Level);
    int ms = std::max((int)(pr_.charge + kPowerMs - pr_.bar_in), 1);
    return fx_div(fx_int((int)std::clamp<int64_t>(now - pr_.bar_in, 0, ms)), fx_int(ms));
}

fx Style::power_reach(int64_t now) const
{
    int in = ms_of(tok::rail_answerMs), out = ms_of(tok::rail_answerMs), late = ms_of(tok::rail_stripLag);
    if (pr_.charge < 0)
        return pr_.power ? kOne : 0;
    if (pr_.bar_out >= 0)
        return fx_mul(pr_.bar0, kOne - soft(std::clamp<int64_t>(now - pr_.bar_out - late, 0, out), out));
    return pr_.bar_in < 0 ? kOne : soft(std::clamp<int64_t>(now - pr_.bar_in, 0, in), in);
}

fx Style::power_swap(int64_t now) const
{
    int ms = ms_of(tok::rail_pageMs);
    if (!pr_.power || pr_.swap < 0)
        return pr_.power ? kOne : 0;
    int64_t t = std::clamp<int64_t>(now - pr_.swap - kPowerLag, 0, ms);
    return curve(Curve::Sweep, fx_div(fx_int((int)t), fx_int(ms)));
}

fx Style::head_aside(int64_t now) const
{
    int ms = ms_of(tok::rail_panelMs);
    fx to = kHeadMeets && pr_.aside ? kOne : 0;
    if (pr_.aside_at < 0)
        return to;
    int64_t t = std::clamp<int64_t>(now - pr_.aside_at, 0, ms);
    return fx_lerp(pr_.aside0, to, curve(Curve::Sweep, fx_div(fx_int((int)t), fx_int(ms))));
}

fx Style::head_hidden(int64_t now) const
{
    fx to = pr_.hide ? kOne : 0;
    if (pr_.hide_at < 0)
        return to;
    int ms = ms_of(tok::rail_answerMs);
    return fx_lerp(pr_.hide0, to, soft(std::clamp<int64_t>(now - pr_.hide_at, 0, ms), ms));
}

void Style::head_hide(bool hide, int64_t now)
{
    if (pr_.hide == hide)
        return;
    pr_.hide0 = head_hidden(now);
    pr_.hide = hide;
    pr_.hide_at = pull_edge(now) < px_of(tok::rail_x0) - kPullGap ? now : -1;
}

double Style::head_share(int y0, int y1, int64_t now) const
{
    double q = (double)(kPullX0 - pull_edge(now)) / kPullX0, seen = 1 - (double)head_hidden(now) / kOne;
    if (q <= 0)
        return pull_share(y0, y1, now) * seen;
    return (1 - std::pow(std::min(1.0, q / kPullNeed), std::min(pull_pow(y0, y1, pr_.line), 1.5))) * seen;
}

void Style::head_step_out(bool out, int64_t at, int64_t now)
{
    if (!kHeadMeets || pr_.aside == out)
        return;
    pr_.aside0 = head_aside(now);
    pr_.aside = out;
    pr_.aside_at = at;
}

void Style::bed_press(int64_t now)
{
    pr_.drain0 = bed_drain(now);
    pr_.drain_at = now;
    pr_.drain_out = -1;
}

void Style::bed_lift(int64_t now)
{
    if (pr_.drain_at < 0 || pr_.drain_out >= 0)
        return;
    pr_.drain0 = bed_drain(now);
    pr_.drain_out = now;
    if (!pr_.drain0)
        pr_.drain_at = pr_.drain_out = -1;
}

void Style::bed_done(int64_t now)
{
    pr_.drain0 = kOne;
    pr_.drain_at = now;
    pr_.drain_out = -1;
    log_info("funeos: style pull reset at %lld\n", (long long)now);
}

fx Style::bed_drain(int64_t now) const
{
    int fms = ms_of(tok::rail_answerMs), ms = ms_of(tok::input_keyHoldMs) - kBedTap;
    if (pr_.drain_at < 0)
        return 0;
    if (pr_.drain_out >= 0) {
        int64_t t = std::clamp<int64_t>(now - pr_.drain_out, 0, fms);
        return fx_lerp(pr_.drain0, 0, curve(Curve::Level, fx_div(fx_int((int)t), fx_int(fms))));
    }
    int64_t t = std::clamp<int64_t>(now - pr_.drain_at - kBedTap, 0, ms);
    return fx_lerp(pr_.drain0, kOne, fx_div(fx_int((int)t), fx_int(ms)));
}

void Style::pull_move(int f)
{
    bool one = pull_bt() < 0 || pr_.power || pr_.charge >= 0;
    pr_.f = std::clamp(f, one ? kPullX0 : kScreen.x0, px_of(tok::rail_x0));
    pr_.seen = pr_.seen || pr_.f < px_of(tok::rail_x0);
    seq_++;
}

void Style::pull_gap(int64_t now)
{
    pr_.gap = pr_.base - pr_.f;
    pr_.born = now;
}

void Style::pull_settle(int to, double v, int64_t now)
{
    pull_ride(to, v, now);
    pr_.set = pr_.from == pull_aim() ? -1 : now;
    if (to != 2)
        pr_.sc.stop();
}

void Style::pull_lift(int64_t now, bool moved, int64_t up)
{
    int e = pr_.drag ? pr_.f : pull_edge(now);
    bool live = moved && up - pr_.vel.last_at() <= 2 * ms_of(tok::motion_flingWindow);
    int64_t v = live ? pr_.vel.per_s() : 0;
    bool thrown = std::abs(v) >= std_u(tok::motion_listFlingStop);
    int to = thrown ? (e < kPullX0 ? 1 : 0) + (v < 0 ? 1 : 0) : e > kPullShut ? 0 : e >= kPullHalf ? 1 : 2;
    double pace = pull_pace(v);
    if (pull_bt() < 0 || pr_.power || pr_.charge >= 0)
        to = std::min(to, 1);
    pr_.vel.clear();
    log_info("funeos: style pull lift at %lld edge %d v %lld stop %d rail %d\n", (long long)now, e, (long long)v, to,
             pull_edge(now));
    if (to == 0)
        pull_shut(pace, now);
    else
        pull_settle(to, pace, now);
}

void Style::pull_open(int64_t now)
{
    if (!pull_keys(now) || pr_.stop == 2 || pr_.power || pr_.charge >= 0)
        return;
    if (pr_.touch)
        pr_.touch = kTouchDone;
    pull_settle(2, 0, now);
}

bool Style::pull_back(int key, int64_t now)
{
    if (!pull_keys(now) || pr_.stop != 2)
        return false;
    if (key == board::kKeyPlay)
        pr_.back = true;
    else if (key == board::kKeyPrev || key == board::kKeyNext)
        wh_.took |= 1 << (key == board::kKeyNext ? 1 : 0);
    if (pr_.touch)
        pr_.touch = kTouchDone;
    pull_settle(1, 0, now);
    return true;
}

void Style::pull_grab(int64_t now)
{
    int e = pull_edge(now);
    pull_line((int)(fx_mul(down_y_, tok::u) >> kFxBits), now);
    wheel_wait(kWheelStands, now);
    pr_.close = pr_.set = -1;
    pr_.drag = true;
    pr_.f = pr_.base = e;
    pr_.gap = 0;
    seq_++;
}

void Style::pull_close(int64_t now) { pull_shut(0, now); }

void Style::pull_shut(double v, int64_t now)
{
    if (!pr_.on || pr_.close >= 0)
        return;
    if (now - down_at_ < ms_of(tok::rail_pageMs))
        pull_line((int)(fx_mul(down_y_, tok::u) >> kFxBits), now);
    int e = pull_edge(now);
    if (!pr_.seen || e >= px_of(tok::rail_x0)) {
        log_info("funeos: style pull dropped at %lld, nothing shown\n", (long long)now);
        pull_end();
        return;
    }
    if (wh_.press >= 0 && wh_.lift < 0)
        menu_lift(now);
    pull_ride(0, v, now);
    pr_.sc.stop();
    pr_.close = now;
    pr_.set = -1;
    log_info("funeos: style pull close at %lld from %d in %d\n", (long long)now, e, pr_.ms);
}

void Style::pull_drop()
{
    if (!pr_.on && !pr_.arm)
        return;
    bool owned = pr_.on;
    pr_ = PullRun{};
    mx_ = MixRun{};
    qu_ = qo_ = Quest{};
    if (owned) {
        wh_ = Wheel{};
        narrow_drop();
        fold_freed();
    }
    pull_long_ = false;
    pull_held_.clear();
    seq_++;
}

void Style::pull_away(int64_t now)
{
    if (!pr_.on)
        return;
    pr_.bye = pr_.ask;
    pr_.queue.clear();
    pull_close(now);
    if (!pr_.on)
        qu_ = qo_ = Quest{};
}

void Style::pull_end()
{
    fold_freed();
    pr_ = PullRun{};
    mx_ = MixRun{};
    wh_ = Wheel{};
    pull_long_ = false;
    pull_held_.clear();
    seq_++;
}

void Style::pull_side(int64_t now)
{
    if (lk_.on)
        return;
    int e = pull_edge(now);
    bool still = e <= kPullX0 && pr_.close < 0 && !busy() && pull_fits(sides_[front_]) && tm_.to < 0 && rv_.to < 0 &&
                 !seek_runs(now);
    bool rest = still && pr_.set < 0 && (e == kPullX0 || (e == kScreen.x0 && !pr_.drag));
    uint16_t id = 0;
    uint32_t v = 0;
    if (rest && (narrow_ < 0 || side_stale() || sides_[narrow_].narrow != kPullX1 ||
                 sides_[narrow_].bare != pr_.bare || sides_[narrow_].name_off != pr_.page_name))
        narrow_key(kPullX1);
    bool fit = pr_.fit ? still && narrow_ >= 0 && pl_[narrow_].keyed == pr_.fit_key
                       : rest && side_whole(narrow_, id, v);
    if (fit == pr_.fit)
        return;
    pr_.fit = fit;
    pr_.fit_key = pl_[std::max(narrow_, 0)].keyed;
    press_thin(fit);
    seq_++;
}

void Style::pull_lay()
{
    pr_.laid = true;
    pr_.win = 0;
    pshow_.dev = pull_.dev;
    pr_.mode = pull_.mode;
    pr_.head_word = pull_.head_word;
    pr_.foot = pull_.line;
    pr_.lines.clear();
    std::fill(std::begin(pr_.cell_on), std::end(pr_.cell_on), false);
    pr_.sc.set_limit(pull_limit());
    pr_.sc.set(0);
    pr_.head = 0;
    pr_.head_ver = 0;
    head_[0] = pull_.head;
    head_[0].percent = shown_.status.battery;
    head_clock_ = shown_.status.clock;
    head_battery_ = battery_word();
    head_power_ = shown_.status.power;
    Pl& p = pl_[kPlD];
    if (lk_.on) {
        bump(p, {kScreen.x0, head_slot(0).y0, kPortraitW, kClockSlot.y1});
        pr_.head_from = p.ver;
    } else {
        bump(p, kScreen);
        pull_stand();
        p.keyed = p.ver;
        mix_words();
    }
    log_info("funeos: style pull list asked, %d rows, v %u\n", (int)pshow_.dev.size(), (unsigned)p.ver);
}

void Style::pull_devs(int64_t now)
{
    bool same = pshow_.dev == pull_.dev && pr_.mode == pull_.mode && pr_.head_word == pull_.head_word &&
                pr_.foot == pull_.line;
    bool turns = pr_.mode == PullMode::List && pull_.mode == PullMode::List && pull_moves(now);
    if (!pr_.laid || same || turns || !pull_rest(now) || pull_pick_waits(now))
        return;
    pr_.stands = pull_.keep;
    PullMode was = std::exchange(pr_.mode, pull_.mode);
    pull_recast(was, now);
    pos64 lim = pull_limit();
    pr_.sc.set_limit(lim);
    pr_.sc.set(std::clamp<pos64>(pr_.sc.pos(), 0, lim));
    pull_cells(now);
    seq_++;
}

bool Style::pull_pick_waits(int64_t now)
{
    if (pr_.pick < 0)
        return false;
    bool stays = (pr_.mode == pull_.mode || pr_.pick_key == pull_.keep) &&
                 std::any_of(pull_.dev.begin(), pull_.dev.end(),
                             [&](const PullDev& d) { return d.path == pr_.pick_key; });
    if (!stays)
        pull_unpick(false, now);
    return !stays && pr_.pick >= 0;
}

int Style::pull_foot_y() const { return pr_.foot.empty() ? kCardY : kMenuFootY; }

int Style::pull_state_w(const std::string& s) const
{
    return s.empty() ? 0 : (fonts_.width64(kTextValue, s.c_str()) + 63) / 64;
}

std::vector<Style::PullLine> Style::pull_rows() const
{
    std::vector<PullLine> out;
    auto add = [&](const std::string& key, PullText t, int row) {
        PullLine l;
        l.key = key;
        l.text = std::move(t);
        l.row = row;
        out.push_back(std::move(l));
    };
    if (!pr_.head_word.empty())
        add("head", {PullKind::Head, pr_.head_word, ""}, 0);
    for (size_t i = 0; i < pshow_.dev.size(); i++)
        add(pshow_.dev[i].path, pull_text(pshow_.dev[i]), (int)i);
    if (!pr_.foot.empty())
        add("foot", {PullKind::Foot, pr_.foot, ""}, 0);
    return out;
}

void Style::pull_stand()
{
    std::vector<PullLine> is = pull_rows();
    for (PullLine& l : is)
        for (PullLine& o : pr_.lines)
            if (o.key == l.key && o.cell >= 0 && o.out == -1) {
                l.plain = true;
                l.cell = std::exchange(o.cell, -1);
                l.state_w = o.state_w;
                break;
            }
    pr_.lines = std::move(is);
    pull_cells(frame_now_);
}

int Style::pull_line_y(const PullLine& l, int64_t now) const
{
    if (l.fixed)
        return l.y;
    double y = l.text.kind == PullKind::Head   ? kMenuHeadY
               : l.text.kind == PullKind::Foot ? kMenuFootY
                                               : kMenuRow + l.row * px_of(tok::rail_textPitch) - px64(pr_.sc.pos());
    for (const PullShift& s : l.shifts)
        y += s.dy * (1 - (double)soft(std::clamp<int64_t>(now - s.at, 0, s.ms), s.ms) / kOne);
    return (int)std::lround(y);
}

double Style::pull_slip(const PullLine& l, int64_t now) const
{
    if (l.slip_at < 0)
        return l.slip;
    int64_t t = std::max<int64_t>(now - l.slip_at, 0);
    if (!l.slip_to) {
        int ms = ms_of(tok::rail_settleMs);
        return l.slip * (1 - (double)soft(std::min<int64_t>(t, ms), ms) / kOne);
    }
    double x = std::min(1.0, (double)t / kMenuSwipeMs), left = l.slip_to - l.slip;
    double v = left > 0 ? l.slip_v * kMenuSwipeMs / left : 0;
    return l.slip + left * (v * (x * x * x - 2 * x * x + x) + 3 * x * x - 2 * x * x * x);
}

void Style::pull_leave(PullLine& l, int64_t at, int64_t now) const
{
    if (l.slid || l.out != -1)
        return;
    if (l.waits || l.in > now) {
        l.out = PullLine::kStood;
        return;
    }
    l.y = pull_line_y(l, now);
    l.fixed = true;
    l.shifts.clear();
    l.out = at;
}

void Style::pull_recast(PullMode was, int64_t now)
{
    PullMode is = pr_.mode;
    bool named = pr_.head_word != pull_.head_word;
    pshow_.dev = pull_.dev;
    pr_.head_word = pull_.head_word;
    pr_.foot = pull_.line;
    bool slips = std::exchange(pr_.slips, false);
    if (pr_.stop != 2 || pull_edge(now) > kScreen.x0 || (was == is && is == PullMode::List)) {
        pr_.pick = -1;
        pull_stand();
        return;
    }
    int page = ms_of(tok::rail_pageMs), panel = ms_of(tok::rail_panelMs), settle = ms_of(tok::rail_settleMs);
    int pitch = px_of(tok::rail_textPitch), over = px64(pr_.sc.pos()) / pitch;
    bool turn = was != is, heads = turn && named;
    std::vector<PullLine> next = pull_rows();
    std::vector<PullLine>& old = pr_.lines;
    std::vector<int> ys;
    for (const PullLine& l : old)
        ys.push_back(pull_line_y(l, now));
    auto row = [](const PullLine& l) { return l.text.kind != PullKind::Head && l.text.kind != PullKind::Foot; };
    auto at = [&](const std::string& key) {
        for (size_t i = 0; i < old.size(); i++)
            if (old[i].key == key && old[i].out == -1)
                return (int)i;
        return -1;
    };
    auto stays = [&](const PullLine& l) {
        return !turn || (!heads && l.text.kind == PullKind::Head) || (!pull_.keep.empty() && l.key == pull_.keep);
    };
    auto comes = [&](const PullLine& l) {
        return std::any_of(next.begin(), next.end(), [&](const PullLine& n) { return n.key == l.key; });
    };
    int64_t clear = slips ? std::max(now, pr_.slip_end - kMenuSwipeMs + kMenuSwipeClear) : now + kMenuClear;
    for (PullLine& l : old)
        if (l.out == -1 && !(stays(l) && comes(l))) {
            int lag = !row(l) ? (l.text.kind == PullKind::Foot ? 4 : 0) : std::max(1, l.row - over + 1);
            pull_leave(l, turn ? now + kMenuLag * lag : now, now);
        }
    if (turn && was == PullMode::List)
        pr_.list_at = pr_.sc.pos();
    if (turn) {
        pos64 lim = pull_limit();
        pr_.sc.set_limit(lim);
        pr_.sc.set(was == PullMode::Held && is == PullMode::List ? std::clamp<pos64>(pr_.list_at, 0, lim) : 0);
    }
    over = px64(pr_.sc.pos()) / pitch;
    size_t had = old.size();
    for (PullLine& n : next) {
        int k = at(n.key);
        if (k >= 0 && stays(old[(size_t)k])) {
            PullLine& l = old[(size_t)k];
            bool told = l.text.state != n.text.state;
            l.text = n.text;
            l.row = n.row;
            l.plain = l.plain && !told;
            if (int dy = ys[(size_t)k] - pull_line_y(l, now); row(l) && dy)
                l.shifts.push_back({turn ? clear : now, turn ? panel : settle, dy});
            if (told && turn)
                l.state_due = clear + panel;
            continue;
        }
        if (turn) {
            bool foot = n.text.kind == PullKind::Foot;
            n.in = clear + kMenuLag * (n.text.kind == PullKind::Head ? 0 : foot ? 3 : std::max(0, n.row - over) + 1);
        } else {
            int y = pull_line_y(n, now);
            for (size_t i = 0; i < had; i++)
                if (old[i].out >= now && std::abs(ys[i] - y) < pitch / 2 && old[i].fixed)
                    n.in = std::max(n.in, now + kMenuClear);
            n.waits = n.in < now;
        }
        old.push_back(std::move(n));
    }
    log_info("funeos: style pull turn %d to %d at %lld, %d rows, ends %lld\n", (int)was, (int)is, (long long)now,
             (int)pshow_.dev.size(), (long long)(clear + page));
}

int Style::pull_cell(const PullText& t, const PullLine& own)
{
    bool used[kDevSlots] = {};
    for (const PullLine& l : pr_.lines)
        for (int c : {l.cell, l.next, l.was})
            if (c >= 0)
                used[c] = true;
    int at = -1;
    for (int c = 0; c < kDevSlots; c++) {
        if (used[c])
            continue;
        if (pr_.cell_on[c] && pr_.cells[c] == t)
            return c;
        at = at < 0 || (pr_.cell_on[at] && !pr_.cell_on[c]) ? c : at;
    }
    if (at < 0) {
        int far = 0, pitch = px_of(tok::rail_textPitch);
        PullLine* from = nullptr;
        for (PullLine& l : pr_.lines) {
            int y = pull_line_y(l, frame_now_), out = std::max(-y, y - kCardY);
            if (&l != &own && l.cell >= 0 && out > pitch && out > far) {
                far = out;
                from = &l;
            }
        }
        if (!from || std::max(-pull_line_y(own, frame_now_), pull_line_y(own, frame_now_) - kCardY) >= far)
            return -1;
        at = std::exchange(from->cell, -1);
    }
    pr_.cells[at] = t;
    pr_.cell_on[at] = true;
    bump(pl_[kPlD], text_slot(at));
    pr_.cell_ver[at] = pl_[kPlD].ver;
    return at;
}

void Style::pull_cells(int64_t now)
{
    int pitch = px_of(tok::rail_textPitch);
    for (int near : {0, kMenuNear * pitch})
        for (PullLine& l : pr_.lines) {
            int y = pull_line_y(l, now);
            if (l.out != -1 || y + kTextSlotH + near <= kScreen.y0 || y - near >= kCardFoot)
                continue;
            if (l.cell < 0) {
                l.cell = pull_cell(l.text, l);
                l.state_w = pull_state_w(l.text.state);
            } else if (l.next < 0 && !(pr_.cells[l.cell] == l.text)) {
                l.next = pull_cell(l.text, l);
            }
        }
}

bool Style::pull_moves(int64_t now) const
{
    int page = ms_of(tok::rail_pageMs), settle = ms_of(tok::rail_settleMs);
    return std::any_of(pr_.lines.begin(), pr_.lines.end(), [&](const PullLine& l) {
        return l.waits || l.next >= 0 || l.was >= 0 || l.out != -1 || l.slip_at >= 0 || !l.shifts.empty() ||
               now < l.in + page || now < l.state_in + settle;
    });
}

void Style::pull_lines(int64_t now)
{
    if (!pr_.laid || pr_.lines.empty())
        return;
    int page = ms_of(tok::rail_pageMs), settle = ms_of(tok::rail_settleMs);
    bool moved = pull_moves(now);
    auto ready = [&](int c) { return c >= 0 && pr_.cell_ver[c] <= pl_[kPlD].whole; };
    for (PullLine& l : pr_.lines) {
        int y = l.waits ? pull_line_y(l, now) : 0;
        if (l.waits && (ready(l.cell) || y + kTextSlotH <= kScreen.y0 || y >= kCardFoot)) {
            l.waits = false;
            l.in = now;
        }
        if (ready(l.next)) {
            const std::string& state = pr_.cells[l.next].state;
            bool told = !l.plain && pr_.cells[l.cell].state != state;
            l.was_w = l.state_w;
            l.was = told && l.was_w > 0 ? l.cell : -1;
            l.was_out = now;
            l.cell = std::exchange(l.next, -1);
            l.state_w = pull_state_w(state);
            int64_t due = std::max(std::exchange(l.state_due, -1), l.was >= 0 ? now + settle : now);
            l.state_in = told ? due : PullLine::kStood;
        }
        if (l.was >= 0 && now >= l.was_out + settle)
            l.was = -1;
        l.shifts.erase(std::remove_if(l.shifts.begin(), l.shifts.end(),
                                      [&](const PullShift& s) { return now >= s.at + s.ms; }),
                       l.shifts.end());
        if (l.slip_at >= 0 && !l.slip_to && now >= l.slip_at + settle) {
            l.slip = 0;
            l.slip_at = -1;
        }
    }
    pr_.lines.erase(std::remove_if(pr_.lines.begin(), pr_.lines.end(),
                                   [&](const PullLine& l) {
                                       return l.slid ? now >= l.slip_at + kMenuSwipeMs
                                                     : l.out != -1 && now >= l.out + page;
                                   }),
                    pr_.lines.end());
    if (pr_.slips && now >= pr_.slip_end + kMenuAfter) {
        pr_.slips = false;
        pull_stand();
    }
    pull_cells(now);
    seq_ += moved;
}

bool Style::pull_stands(const PullLine& l) const
{
    bool held = pr_.mode == PullMode::Held;
    return (l.text.kind == PullKind::Head && (held || pr_.mode == PullMode::Ask)) || (held && l.key == pr_.stands);
}

void Style::pull_led_back(int dx, int y, int64_t now)
{
    int pitch = px_of(tok::rail_textPitch);
    for (PullLine& l : pr_.lines) {
        if (l.out != -1 || pull_stands(l))
            continue;
        double rows = (double)std::abs(pull_line_y(l, now) + kMenuBase - y) / pitch;
        l.far = l.slip > 0 ? l.far : 1 - kMenuSlack * std::min<double>(kMenuFar, rows);
        l.slip_at = -1;
        l.slip = std::max(dx, 0) * l.far;
    }
    seq_++;
}

bool Style::pull_let_back(int dx, int64_t v, int64_t now)
{
    double pace = (double)((v * tok::u >> kFxBits) / 1000) / kOne;
    bool goes = std::abs(v) >= std_u(tok::motion_listFlingStop) ? v > 0 : dx >= px_of(tok::rail_x0) / 2;
    for (PullLine& l : pr_.lines) {
        if (l.out != -1 || pull_stands(l))
            continue;
        l.slip_at = now;
        l.slip_to = goes ? px_of(tok::rail_x0) : 0;
        l.slip_v = std::max(pace, 0.0) * l.far;
        if (goes) {
            l.y = pull_line_y(l, now);
            l.fixed = l.slid = true;
            l.shifts.clear();
        }
    }
    pr_.slips = goes;
    pr_.slip_end = now + kMenuSwipeMs;
    seq_++;
    log_info("funeos: style pull back swipe at %lld by %d, goes %d\n", (long long)now, dx, (int)goes);
    return goes;
}

void Style::pull_head(int64_t now)
{
    if (!pr_.laid)
        return;
    bool said = head_battery_ == battery_word() && head_power_ == shown_.status.power;
    if ((head_clock_ != shown_.status.clock || !said) && pull_rest(now)) {
        head_clock_ = shown_.status.clock;
        head_battery_ = battery_word();
        head_power_ = shown_.status.power;
        bump(pl_[kPlD], kClockSlot);
    }
    if (pr_.head_ver) {
        if (!whole_(kStyD, pr_.head_ver))
            return;
        const PullHead &was = head_[pr_.head], &is = head_[1 - pr_.head];
        bool rolls = pull_edge(now) < kHeadX1 && !(was.same_out(is) && was.same_net(is));
        pr_.head = 1 - pr_.head;
        pr_.head_ver = 0;
        pr_.head_at = rolls ? now : -1;
        seq_++;
        return;
    }
    PullHead is = pull_.head;
    is.percent = shown_.status.battery;
    if (is == head_[pr_.head] || !(pull_rest(now) || pull_charges()) || tm_.at >= 0 || rv_.at >= 0)
        return;
    int to = 1 - pr_.head;
    head_[to] = is;
    bump(pl_[kPlD], head_slot(to));
    bump(pl_[kPlD], net_slot(to));
    pr_.head_ver = pl_[kPlD].ver;
}

void Style::pull_scroll(int64_t now)
{
    if (!pr_.laid)
        return;
    if (pr_.sc.moving()) {
        pr_.sc.step(now);
        pr_.last = now;
        seq_++;
    }
    if (!pr_.ask || (qu_.v.form && !qu_.scrolls))
        return;
    PullRing g = pull_ring();
    int first = std::clamp(px64(pr_.sc.pos()) / px_of(tok::rail_textPitch), 0, g.n);
    if (first == pr_.win)
        return;
    for (int r = g.lo(first), hi = g.hi(first); r < hi; r++)
        if (r < g.lo(pr_.win) || r >= g.hi(pr_.win)) {
            bump(pl_[kPlD], qu_.v.form ? ask_cell(qu_, r) : text_slot(g.slot(r)));
            if (qu_.v.form)
                qu_.cell_ver[(size_t)g.slot(r)] = qu_.owed = pl_[kPlD].ver;
        }
    pr_.win = first;
}

void Style::pull_sub()
{
    const Side& sd = sides_[front_];
    uint32_t page = pl_[front_].ver;
    if (press_.painted >= 0 || pr_.sub_page == page || !(art_list(sd) || text_list(sd)))
        return;
    std::string word, text, third;
    CardSub as = CardSub::Count;
    bool low = false;
    if (!header(sd, word, text)) {
        text.clear();
        if (album_text(sd, word, text, third)) {
            bool wide = face_side(sd) && !sd.face_low;
            as = wide ? CardSub::Value : CardSub::Hero;
            low = !wide && text.empty();
            text = wide ? text + ", " + third : low ? third : text;
        }
    }
    pr_.sub_page = page;
    pr_.sub_low = low;
    if (text == pr_.sub_text && as == pr_.sub_as)
        return;
    pr_.sub = !text.empty();
    pr_.sub_as = as;
    pr_.sub_text = std::move(text);
    bump_slot(kPressSlot);
    pr_.sub_ver = pl_[kPlText2].ver;
}

void Style::pull_step(int64_t now)
{
    if (board::kBtCleared && ((pr_.arm && !pr_.on) || pr_.key) && !pr_.laid)
        pull_lay();
    if (!pr_.on)
        return;
    if (pr_.drag && pr_.gap != 0) {
        if (run_gap(pr_.gap, now - pr_.born) == 0)
            pr_.gap = 0;
        seq_++;
    }
    if (pr_.pick >= 0) {
        if (pr_.touch != kTouchList)
            pull_unpick(false, now);
        if (pr_.ask || (pr_.pick_out >= 0 && now - pr_.pick_out >= ms_of(tok::rail_answerMs)))
            pr_.pick = -1;
        seq_++;
    }
    if (pr_.hide && pull_edge(now) <= kPullX0 * (1 - kPullNeed)) {
        pr_.hide = false;
        pr_.hide_at = -1;
    } else if (pr_.hide_at >= 0) {
        pr_.hide_at = now - pr_.hide_at < ms_of(tok::rail_answerMs) ? pr_.hide_at : -1;
        seq_++;
    }
    if (pr_.ask) {
        if (pr_.set >= 0 && now - pr_.set >= pr_.ms) {
            pr_.set = -1;
            seq_++;
        }
        if (pr_.quit >= 0 && now - pr_.quit >= kPullTake + kPullGive) {
            pr_.quit = -1;
            pr_.power = false;
            wh_ = Wheel{};
            seq_++;
        }
        if (pr_.wipe >= 0 && now - pr_.wipe >= kQuestOut + kQuestIn) {
            pr_.wipe = -1;
            qo_ = Quest{};
            seq_++;
        }
        pull_side(now);
        pull_head(now);
        if (qu_.scrolls && pr_.sc.moving())
            qu_.last = now;
        if (qu_.full || qu_.scrolls)
            pull_scroll(now);
        if (pr_.close >= 0 && now - pr_.close >= pr_.ms) {
            log_info("funeos: style question %u out at %lld\n", (unsigned)qu_.seq, (long long)now);
            view_out_ = qu_.seq;
            if (qu_.value)
                value_gone(qu_.seq);
            qu_ = qo_ = Quest{};
            replay_ = std::move(pr_.queue);
            pull_end();
        }
        return;
    }
    pull_sub();
    int strip = kPowerLag + ms_of(tok::rail_pageMs);
    int drain = ms_of(tok::rail_stripLag) + ms_of(tok::rail_answerMs);
    if ((pr_.swap >= 0 && now - pr_.swap >= strip) || (pr_.bar_out >= 0 && now - pr_.bar_out >= drain)) {
        if (pr_.swap >= 0)
            pr_.last = now;
        pr_.charge = pr_.swap = pr_.bar_out = -1;
        seq_++;
    }
    if (pr_.hold >= 0 && now >= pr_.hold && pr_.touch == kTouchList) {
        dev_did(DevDid::Hold, DevZone::PullRow, now);
        pr_.hold = -1;
        pr_.touch = kTouchDone;
        pull_unpick(false, now);
        pull_lift(now, false, now);
        pull_held_ = pr_.path;
        log_info("funeos: style pull row held at %lld\n", (long long)now);
    }
    if (pr_.hold >= 0 && now >= pr_.hold) {
        dev_did(DevDid::Hold, DevZone::PullTile, now);
        pr_.hold = -1;
        pr_.touch = kTouchDone;
        menu_lift(now);
        if (bed_tile(pr_.tile)) {
            bed_done(now);
            pull_reset_ = true;
        } else {
            pull_long_ = true;
            log_info("funeos: style pull hold at %lld\n", (long long)now);
        }
    }
    if (pr_.set >= 0 && now - pr_.set >= pr_.ms) {
        pr_.set = -1;
        pr_.last = now;
        seq_++;
        log_info("funeos: style pull settled at %lld stop %d\n", (long long)now, pr_.stop);
    }
    pull_side(now);
    if (board::kBtCleared && !pr_.laid && pr_.stop > 0 && !busy() && (pull_rest(now) || pull_charges()))
        pull_lay();
    pull_devs(now);
    pull_lines(now);
    pull_head(now);
    pull_scroll(now);
    mix_step(now);
    if (pr_.close >= 0 && now - pr_.close >= pr_.ms) {
        log_info("funeos: style pull closed at %lld\n", (long long)now);
        replay_ = std::move(pr_.queue);
        pull_end();
        return;
    }
    if (int64_t c = pull_close_at(); c >= 0 && now >= c)
        pull_close(now);
    auto take = [&] {
        std::vector<PullDev> dev = std::move(pshow_.dev);
        pshow_ = pull_;
        pshow_.dev = std::move(dev);
    };
    bool rows = pull_.n == pshow_.n && std::equal(pull_.row, pull_.row + pull_.n, pshow_.row);
    if (pr_.power && !(pull_ == pshow_)) {
        PowerRow lit = pshow_.power[std::clamp(wh_.lit, 0, kPowerRows - 1)];
        take();
        wh_.rows.n = pshow_.powers;
        PowerRow *from = pshow_.power, *end = from + pshow_.powers;
        int at = (int)(std::find(from, end, lit) - from);
        if (at = at < pshow_.powers ? at : 0; at != wh_.lit)
            wheel_to(at, now);
        seq_++;
    } else if (!rows && pull_stop()) {
        int lit = std::clamp(wh_.lit, 0, std::max(0, pull_.n - 1));
        take();
        for (PullTile& t : pr_.tiles)
            t = PullTile{};
        wh_ = Wheel{};
        wh_.rows.n = pull_.n;
        wh_.lit = lit;
        seq_++;
    } else if (!rows && pr_.close < 0) {
        pull_close(now);
    } else if (rows && !(pull_ == pshow_)) {
        int bright = pshow_.bright;
        for (int i = 0; i < pull_.n; i++) {
            PullWord was = tile_word(pshow_, i), is = tile_word(pull_, i);
            if (was == is)
                continue;
            bool less = is.k == kPullOff || (is.k == was.k && is.min < was.min);
            fx level = pull_level_at(i, now);
            if (bed_tile(i) && is.k == kPullOff) {
                level = fx_mul(level, kOne - bed_drain(now));
                pr_.drain_at = pr_.drain_out = -1;
            }
            pr_.tiles[i] = {now, level, tile_shown(i, now), less ? -1 : 1};
        }
        take();
        if (runs(pr_.roll_at, now, ms_of(tok::rail_answerMs)) || runs(pr_.lv_at, now, ms_of(tok::rail_answerMs)))
            pshow_.bright = bright;
        seq_++;
    }
    bool timer = false;
    for (int i = 0; i < pshow_.n; i++)
        timer = timer || bed_runs(i);
    if (!timer || (pr_.drain_out >= 0 && now - pr_.drain_out >= ms_of(tok::rail_answerMs)))
        pr_.drain_at = pr_.drain_out = -1;
}

Act Style::pull_event(const Event& e, int64_t now)
{
    if (pr_.ask)
        return quest_event(e, now);
    Event p = std_event(e);
    int x = p.px_x >> kFxBits, y = p.px_y >> kFxBits;
    if (e.kind == Ev::TouchDown) {
        int edge = pull_edge(now);
        pr_.down = true;
        pr_.tile = pr_.mix = -1;
        pr_.slid = pr_.first = pr_.bar = false;
        pr_.down_x = x;
        pr_.down_y = y;
        pr_.bed_at = -1;
        if (power_busy() || busy()) {
            pr_.touch = kTouchDone;
            return Act::None;
        }
        if (x < edge) {
            pr_.touch = pr_.close >= 0 ? kTouchHeld : kTouchColumn;
            if (pr_.touch == kTouchHeld)
                pr_.queue.push_back(e);
            return Act::None;
        }
        pull_grab(now);
        pr_.x0 = x;
        pr_.g.arm(e.x, e.y, Gesture::Edge::None, false, false, e.ms);
        pr_.vel.clear();
        pr_.vel.add(e.ms, e.x);
        if (pr_.stop == 2) {
            int at = pull_row_at(y);
            if (at >= 0 && !pull_row_in(at, now))
                at = -1;
            pr_.touch = kTouchList;
            pr_.tap = !pr_.sc.grab(e.ms);
            if (!pr_.tap)
                pr_.g.caught();
            pr_.path = at < 0 ? std::string() : pshow_.dev[(size_t)at].path;
            pr_.pick = -1;
            pr_.edged = pr_.mode != PullMode::List && edge <= kScreen.x0 && edge_band(e.x) == Gesture::Edge::Left;
            pr_.back_led = false;
            bool bars = at >= 0 && pshow_.dev[(size_t)at].taps && pshow_.dev[(size_t)at].kind != PullKind::Both;
            if (bars && pr_.tap && edge <= kScreen.x0 && pl_[kPlD].whole)
                pull_pick(at, now);
            if (pr_.pick >= 0 && pshow_.dev[(size_t)at].holds)
                pr_.hold = now + ms_of(tok::input_keyHoldMs);
            pr_.scroll = false;
            pr_.vy.clear();
            pr_.vy.add(e.ms, e.y);
            return Act::None;
        }
        Rect bar = pull_bar();
        pr_.mix = pr_.power ? -1 : mix_at(y);
        if (pr_.mix >= 0 || (!pr_.power && y >= bar.y0 && y < bar.y1)) {
            pr_.touch = kTouchBar;
            return Act::None;
        }
        pr_.touch = kTouchRail;
        pr_.tile = mix_veil(y, now) > 0 ? -1 : tile_at(x, y, now);
        if (pr_.tile >= 0) {
            menu_press_at(pr_.tile, false, now);
            pr_.bed = bed_runs(pr_.tile);
            if (bed_tile(pr_.tile))
                pr_.bed_at = now;
            if (pr_.bed)
                bed_press(now);
            if (pr_.bed || (!pr_.power && pshow_.row[pr_.tile] == PullRow::Bluetooth))
                pr_.hold = now + ms_of(tok::input_keyHoldMs);
        }
        return Act::None;
    }
    if (pr_.touch == 0)
        return Act::None;
    if (pr_.touch == kTouchDone) {
        if (e.kind == Ev::TouchUp) {
            pr_.touch = 0;
            pr_.down = false;
            pr_.g.reset();
            pr_.last = now;
        }
        return Act::None;
    }
    if (pr_.touch == kTouchHeld) {
        pr_.queue.push_back(e);
        if (e.kind == Ev::TouchUp)
            pr_.down = false;
        return Act::None;
    }
    if (e.kind == Ev::TouchMove) {
        if (pr_.touch == kTouchColumn)
            return Act::None;
        bool was = pr_.g.state() == Gesture::State::Vertical;
        pr_.g.move(e.x, e.y, e.ms);
        pr_.vel.add(e.ms, e.x);
        Gesture::State st = pr_.g.state();
        if (pr_.first && st == Gesture::State::Vertical) {
            pull_give(now);
            return Act::None;
        }
        if (pr_.first && st == Gesture::State::Horizontal) {
            pr_.first = scrub_arm_ = rd_.armed = false;
            drag_.reset();
            edge_.reset();
        }
        if (pr_.touch == kTouchBar) {
            if (!pr_.bar && st == Gesture::State::Vertical)
                pr_.touch = kTouchRail;
            if (!pr_.bar && !bar_starts(x - pr_.down_x, y - pr_.down_y))
                return Act::None;
            if (!std::exchange(pr_.bar, true)) {
                pull_lv_ = pr_.mix >= 0 ? mx_.pct[pr_.mix] : pshow_.bright;
                int top = px_of(tok::rail_x0) - kPullSpan * std::max(pull_lv_, 0) / 100;
                pr_.pull = bar_from(pr_.down_x, top, x);
                if (std::exchange(pr_.first, false)) {
                    scrub_arm_ = rd_.armed = false;
                    drag_.reset();
                    edge_.reset();
                }
            }
            int pct = pull_bar_pct(bar_at(pr_.pull, x));
            if (pct == pull_lv_)
                return Act::None;
            dev_did(DevDid::Drag, DevZone::PullBar, now);
            pull_lv_ = pct;
            pull_act_ = pr_.mix >= 0 ? kPullPhone + pr_.mix : kPullBright;
            pr_.last = now;
            return Act::Pull;
        }
        int dx = x - pr_.down_x, dy = y - pr_.down_y;
        bool goes = st == Gesture::State::Pending && std::abs(dx) >= kSwipeStart &&
                    std::abs(dx) * 10 > std::abs(dy) * 14;
        bool starts = (st == Gesture::State::Horizontal || goes) && !std::exchange(pr_.slid, true);
        if (starts) {
            dev_did(DevDid::Drag, DevZone::PullDrag, now);
            pr_.base = pr_.f;
            pr_.back_led = pr_.touch == kTouchList && pr_.edged && dx > 0;
            if (pr_.back_led)
                pr_.x0 += kSwipeStart;
        }
        bool moves = pr_.slid && st != Gesture::State::Vertical;
        if (moves || st != Gesture::State::Pending) {
            pull_unpick(false, now);
            pr_.hold = -1;
            if (wh_.press >= 0 && !wh_.play && wh_.lift < 0)
                menu_lift(now);
        }
        if (st == Gesture::State::Horizontal && std::exchange(pr_.scroll, false))
            pr_.sc.end_drag();
        if (st == Gesture::State::Vertical && pr_.touch == kTouchList && pl_[kPlD].whole) {
            dev_did(DevDid::Drag, DevZone::Scroll, now);
            if (!std::exchange(pr_.scroll, true))
                pr_.sc.begin(was ? e.y : pr_.g.start_y(), was ? e.ms : pr_.g.start_ms());
            pr_.sc.drag(e.y, e.ms);
            pr_.vy.add(e.ms, e.y);
            seq_++;
        }
        if (moves && pr_.back_led)
            pull_led_back(x - pr_.x0, pr_.down_y, now);
        else if (moves)
            pull_move(pr_.base - (pr_.x0 - x));
        if (starts && !pr_.back_led)
            pull_gap(now);
        return Act::None;
    }
    if (e.kind != Ev::TouchUp)
        return Act::None;
    int kind = std::exchange(pr_.touch, 0), tile = std::exchange(pr_.tile, -1);
    Gesture::State ended = pr_.g.state();
    bool stops = pr_.g.stops();
    bool tap = ended == Gesture::State::Pending && !pr_.bar, moved = ended == Gesture::State::Horizontal;
    bool full = (pr_.slid ? pr_.base : pull_edge(now)) <= kScreen.x0;
    bool card = kind == kTouchList && tap && pr_.tap && full && card_at(x, y, now);
    int row = kind == kTouchList && tap && pr_.tap && full && !card && pl_[kPlD].whole ? pull_row_at(y) : -1;
    bool leaves = pr_.path == kPullPair || pr_.path == kPullSearch;
    pull_unpick(row >= 0 && pshow_.dev[(size_t)row].path == pr_.path && !leaves, now);
    bool held = pr_.bed_at >= 0 && now - pr_.bed_at >= (pr_.bed ? kBedTap : ms_of(tok::input_keyHoldMs));
    pr_.first = false;
    pr_.g.reset();
    pr_.down = false;
    pr_.last = now;
    pr_.hold = -1;
    if (std::exchange(pr_.scroll, false)) {
        pr_.vy.add(e.ms, e.y);
        if (stops)
            pr_.sc.end_drag();
        else
            pr_.sc.release(now, pr_.vy);
    }
    if (kind == kTouchColumn) {
        dev_tap(now);
        pull_close(now);
        return Act::None;
    }
    if (wh_.press >= 0 && !wh_.play && wh_.lift < 0)
        menu_lift(now);
    if (tap && !held && pr_.close < 0)
        dev_tap(now);
    if (std::exchange(pr_.back_led, false)) {
        bool live = e.ms - pr_.vel.last_at() <= 2 * ms_of(tok::motion_flingWindow);
        int64_t v = live ? pr_.vel.per_s() : 0;
        pull_lift(now, false, e.ms);
        return pull_let_back(x - pr_.x0, v, now) ? Act::PullStep : Act::None;
    }
    if (moved && kind != kTouchBar && pr_.slid && !e.bare_lift)
        pull_move(pr_.base - (pr_.x0 - x));
    pull_lift(now, moved && kind != kTouchBar, e.ms);
    if (card && pr_.close < 0) {
        pull_settle(1, 0, now);
        return Act::None;
    }
    if (kind == kTouchList && tap && pr_.tap && full && pr_.mode != PullMode::List && y >= px_of(tok::rail_statusH) &&
        y < px_of(tok::rail_textTop))
        return Act::PullStep;
    if (kind == kTouchList && tap && pr_.tap && full && !card && pr_.close < 0 && pr_.mode == PullMode::Held &&
        y >= px_of(tok::rail_statusH) && (row < 0 || !pshow_.dev[(size_t)row].taps))
        return Act::PullStep;
    if (row >= 0 && pr_.close < 0 && pshow_.dev[(size_t)row].path == pr_.path) {
        pull_dev_ = pshow_.dev[(size_t)row];
        if (!pull_dev_.taps)
            return Act::None;
        if (pull_dev_.kind == PullKind::Both)
            pull_dev_.path = x >= kMenuHalf ? kPullNo : kPullYes;
        return Act::PullRow;
    }
    if (kind == kTouchBar && tap && pr_.close < 0) {
        pull_lv_ = x < kPullX0 + kPullGap ? 100 : pull_bar_pct(x);
        pull_act_ = pr_.mix >= 0 ? kPullPhone + pr_.mix : kPullBright;
        return Act::Pull;
    }
    if (kind != kTouchRail || !tap || tile < 0 || held || pr_.close >= 0)
        return Act::None;
    if (tile != wh_.lit) {
        wheel_to(tile, now);
        return Act::None;
    }
    pull_act_ = tile;
    return Act::Pull;
}

bool Style::pull_turn(int key, int64_t now)
{
    if (!pull_keys(now) || !power_busy())
        return pull_keys(now) && menu_turn(key, now);
    wh_.took |= 1 << (key == board::kKeyNext ? 1 : 0);
    return true;
}

bool Style::pull_down(int64_t now)
{
    if (!pull_keys(now))
        return false;
    if (!power_busy()) {
        menu_press_at(wh_.lit, true, now);
        if (bed_runs(wh_.lit))
            bed_press(now);
    }
    pr_.last = now;
    return true;
}

bool Style::pull_reset(int64_t now)
{
    if (!pull_keys(now) || wh_.press != wh_.lit || !wh_.play || wh_.lift >= 0 || pr_.drain_at < 0 ||
        pr_.drain_out >= 0)
        return false;
    menu_lift(now);
    bed_done(now);
    pr_.last = now;
    return true;
}

void Style::pull_let(int64_t now)
{
    menu_lift(now);
    pr_.back = false;
    pr_.last = now;
}

void Style::pull_give(int64_t now)
{
    pull_given_ = pr_.page = true;
    pr_.first = pr_.down = tap_ok_ = false;
    pr_.touch = 0;
    pr_.g.reset();
    pr_.vel.clear();
    log_info("funeos: style pull gives the touch back at %lld edge %d\n", (long long)now, pr_.f);
    pull_shut(0, now);
}

bool Style::pull_play(int64_t now)
{
    pr_.back = false;
    if (!pull_keys(now) || wh_.press != wh_.lit || !wh_.play || wh_.lift >= 0)
        return false;
    bool held = pr_.drain_at >= 0 && now - wh_.press_at >= kBedTap;
    menu_lift(now);
    if (held) {
        pr_.last = now;
        return false;
    }
    pull_act_ = wh_.lit;
    pr_.last = now;
    return true;
}

bool Style::pull_hold(int64_t now)
{
    if (!pull_keys(now) || std::exchange(pr_.back, false))
        return false;
    bool list = !pr_.power && pr_.charge < 0 && wh_.press == wh_.lit && wh_.play && wh_.lift < 0 &&
                wh_.lit == pull_bt();
    if (wh_.press >= 0 && wh_.lift < 0)
        menu_lift(now);
    pr_.last = now;
    if (list) {
        pull_long_ = true;
        log_info("funeos: style pull hold at %lld\n", (long long)now);
    }
    return !list;
}

void Style::pull_bright(int dir, int pct, int64_t now)
{
    if (!pr_.on)
        return;
    int fms = ms_of(tok::rail_answerMs), to = kPullSpan * std::max(pshow_.bright, 0) / 100;
    pr_.lv_from = runs(pr_.lv_at, now, fms)
                      ? pull_ease(pr_.lv_from, to, now - pr_.lv_at, fms, Curve::Level)
                      : to;
    pr_.lv_at = now;
    pr_.roll_from = pshow_.bright;
    pr_.roll_up = dir > 0 ? 1 : -1;
    pr_.roll_at = now;
    pull_.bright = pshow_.bright = pct;
    pr_.last = now;
    seq_++;
}

void Style::pull_head_ops(Frame& f, uint16_t first, const Side& sd, const PullPose& p) const
{
    int side = (int)(&sd - sides_), x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1);
    auto slide = [&](uint16_t veil, uint16_t id, Rect src, int from, int dx, int dy = 0) {
        int head = px_of(tok::rail_statusH);
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + veil))) {
            o->src = Rect{from, src.y0 + dy, src.x1, src.y1 + dy}.intersect({kScreen.x0, head, kScreen.x1, kScreen.y1});
            o->rgb = roles_.dark;
        }
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + id))) {
            o->layer = (uint16_t)(kStyP0 + side);
            o->version = pl_[side].ver;
            o->stand = pl_[side].stand();
            o->src = src;
            o->xf = Xform::at(fx_int(dx), fx_int(dy));
            o->clip = Rect{src.x0 + dx, src.y0 + dy, src.x1 + dx, src.y1 + dy}.intersect(
                {kScreen.x0, head, kScreen.x1, kScreen.y1});
        }
    };
    bool hero = hero_side(sd) ||
                (artist_side(sd) && sd.face_low);
    if (rail_names(side))
        name_ops(f, first, sd, p);
    if (hero && !rail_names(side)) {
        int x = px_of(tok::rail_homeTextX), to = x0 + (x - x0) * (kNpSide - p.d) / kNpSide;
        int top = px_of(tok::rail_homeCoverY);
        slide(kOpFly, kOpFlyRing, {x, top, x1, top + kHeroSlotH}, to, to - x, artist_side(sd) ? face_dy(sd) : 0);
    } else if (!hero && (art_list(sd) || text_list(sd))) {
        if (Rect c = count_box(sd); !c.empty())
            slide(kOpLabelIn, kOpHeaderIn, c, c.x0 - p.d - px_of(tok::rail_trackTitleGap), -p.d);
    }
}

void Style::name_ops(Frame& f, uint16_t first, const Side& sd, const PullPose& p) const
{
    int side = (int)(&sd - sides_), dy = face_side(sd) ? face_dy(sd) : 0, x0 = px_of(tok::rail_contentX0);
    Rect line[kLineRoles], cut = kTiltCut;
    int n = page_boxes(sd, line, nullptr, line);
    bool low = n && (!face_side(sd) || sd.face_low);
    if (!n && !(line[0] = header_box(sd)).empty())
        n = 1;
    if (!n)
        return;
    cut.x1 -= p.d;
    Rect all = line[0];
    for (int i = 1; low && i < n; i++)
        all = all.unite(line[i]);
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFly))) {
        o->src = Rect{all.x0, all.y0 + dy, all.x1, all.y1 + dy}.intersect(kTiltCut);
        o->rgb = roles_.dark;
    }
    if (!f.add(OpKind::Group, (uint16_t)(first + kOpFlyRing)))
        return;
    auto put = [&](int id, Rect src, int x, int y, int d) {
        Op o;
        o.kind = OpKind::Quad;
        o.id = (uint16_t)(first + id);
        o.layer = (uint16_t)(kStyP0 + side);
        o.version = pl_[side].ver;
        o.stand = pl_[side].stand();
        o.src = src;
        o.xf = Xform::at(fx_int(x - src.x0), fx_int(y - src.y0));
        if (d <= 0) {
            o.clip = Rect{x, y, x + src.x1 - src.x0, y + src.y1 - src.y0}.intersect(cut);
            if (Op* q = o.clip.empty() ? nullptr : f.add(OpKind::Quad, o.id))
                *q = o;
            return;
        }
        Tilt t = tilt_of(d, cut.x1);
        if (d < cut.x1 && cut.x1 - x > t.slide)
            tilt_quad(f, o, t, !roles_.dark, cut);
    };
    for (int i = 0; i < (low ? n : 1); i++)
        put(i, line[i], line[i].x0 - p.d, line[i].y0 + dy + face_rise(sd),
            rail_part(p.d, 0, kNameOut + i * kNameGap, cut.x1));
    for (int i = 1, up = low_rise(n < kLineRoles); low && i < n; i++) {
        int in = rail_part(p.d, kLineIn + (i - 1) * kNameGap, px_of(tok::rail_x0) - kPullX0, cut.x1);
        put(kLineRoles + i, line[i], x0 + cut.x1 - kPullX0, line[i].y0 + dy + up, cut.x1 - in);
    }
    f.add(OpKind::End, 0);
}

void Style::menu_head_ops(Frame& f, uint16_t first, const Side& sd, int64_t now) const
{
    int side = (int)(&sd - sides_), x1 = px_of(tok::rail_contentX1), d = menu_d(now);
    int far = x1 - edge_of(sides_[narrow_]);
    auto slide = [&](int id, Rect src, int left) {
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpBands + id))) {
            o->src = {std::max(left, src.x0 - far), src.y0, src.x1, src.y1};
            o->rgb = roles_.dark;
        }
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpBands + id + 1))) {
            o->layer = (uint16_t)(kStyP0 + side);
            o->version = pl_[side].ver;
            o->stand = pl_[side].stand();
            o->src = src;
            o->xf = Xform::at(fx_int(-d), 0);
            o->clip = {src.x0 - d, src.y0, src.x1 - d, src.y1};
        }
    };
    const Status& s = shown_.status;
    if (s.battery >= 0) {
        TextStyle st{Weight::StyleMedium, px_of(tok::rail_statusText)};
        std::string word = std::to_string(std::min(s.battery, 100)) + "%";
        int x0 = s.percent ? x1 - (fonts_.width64(st, word.c_str()) + 63) / 64 : battery_box().x0;
        x0 -= s.power != PowerSign::None ? kPowerStep : 0;
        slide(0, {x0, kScreen.y0, x1, px_of(tok::rail_statusH)}, kScreen.x0);
    }
    if (art_list(sd) || text_list(sd))
        if (Rect c = count_box(sd); !c.empty())
            slide(2, c, header_box(sd).x1);
    if (sd.screen == (int)Screen::Home && !shown_.home.music.empty() && home_edge(sd) == home_end()) {
        int x0 = x1 - (fonts_.width64(kHomeCount, shown_.home.music.c_str()) + 63) / 64;
        int top = px_of(tok::rail_homeItemsTop);
        slide(4, {x0, top, x1, top + px_of(tok::rail_homeItemH)}, kScreen.x0);
    }
}

Rect Style::pull_block(int away, int64_t now) const
{
    if (pr_.ask && pr_.quit == -1)
        return {};
    int rx0 = px_of(tok::rail_x0), leave = kPullX0 * 3 / 10, past = std::clamp(kPullX0 - pull_edge(now), 0, leave);
    int join = std::min(away, (px_of(tok::rail_x1) - rx0) * (leave - past) / leave);
    join = fx_round(fx_mul(fx_int(join), std::abs(kOne - 2 * power_swap(now))));
    if (pr_.ask)
        join = fx_round(fx_mul(fx_int(join), std::max(0, kOne - 2 * quest_g(now))));
    if (join <= 0 || !wh_.rows.n)
        return {};
    fx part = menu_pos(now) & (kOne - 1);
    int lean = fx_round(fx_mul(fx_int(4 * px_of(tok::rail_joinShift)), fx_mul(part, kOne - part)));
    bool down = fx_int(wh_.lit) > wh_.turn0;
    Rect s = slot_rows();
    bool far = past > 0 || pr_.ask || (pr_.power && pr_.swap >= 0);
    int x0 = far ? px_of(tok::rail_x1) - join : rx0;
    return {x0, s.y0 - (down ? lean : 0), x0 + join, s.y1 + (down ? 0 : lean)};
}

bool Style::quest_read(const View& v, Quest& q) const
{
    int wide = (px_of(tok::rail_contentX1) - kPullTextX) * 64, all = (int)v.words.size() - v.lead;
    q = Quest{};
    q.seq = v.seq;
    if (v.form && v.rail) {
        if (v.kb)
            return false;
        q.v = v;
        while (q.v.lead < (int)v.words.size() && ask_flag(v.lines, q.v.lead))
            q.v.lead++;
        for (size_t i = (size_t)q.v.lead; i < v.words.size(); i++)
            q.words.push_back(ask_flag(v.given, (int)i) ? v.words[i] : cased(v.words[i]));
        q.n = (int)q.words.size();
        quest_full(q);
        return q.ok;
    }
    q.value = v.rail;
    q.level = v.rail && v.scale;
    q.acts = v.rail && v.acts;
    int n = q.level ? 1 : q.acts ? std::min(all, kQuestTiles) : all;
    if ((v.ask < 0 && !v.rail) || v.kb || v.fields || all < 1 || n > kQuestTiles)
        return false;
    std::string title = text_shown(v.title, v.title_given);
    q.title = wrap_lines(fonts_, kQuestTitle, title, wide, SIZE_MAX);
    if (q.acts && q.title.size() > 2) {
        q.title[1] = fit(kQuestTitle, title.substr(title.find(q.title[1], q.title[0].size())), wide);
        q.title.resize(2);
    }
    auto put = [&](const std::string& s, bool given) {
        for (std::string& l : wrap_lines(fonts_, kTextValue, text_shown(s, given), wide, SIZE_MAX))
            q.info.push_back(std::move(l));
    };
    for (size_t i = 0; i < (size_t)v.lead; i++) {
        put(v.words[i], i < v.given.size() && v.given[i]);
        if (i < v.subs.size() && !v.subs[i].empty())
            put(v.subs[i], v.sub_given);
    }
    for (size_t i = (size_t)v.lead; i < v.words.size(); i++)
        q.words.push_back(v.rail && i < v.given.size() && v.given[i] ? v.words[i] : cased(v.words[i]));
    q.v = v;
    q.v.form = false;
    if (q.acts && quest_tile(q, all - 1, kPullX0).y1 > kPortraitH - px_of(tok::rail_contentX0)) {
        q.top = quest_tile(q, 0, kPullX0).y0;
        q.foot = kPortraitH - px_of(tok::rail_contentX0) + px_of(tok::rail_textPitch) - px_of(tok::rail_menuTile);
        q.held = q.scrolls = true;
        n = std::min(all, kQuestSeen);
    }
    q.n = n;
    q.to = std::clamp(v.mark - v.lead, 0, all - 1);
    if (q.level)
        value_read(q);
    int up = 0, down = 0, y = kQuestTop;
    auto line = [&](const TextStyle& st, const std::string& s, int base) {
        up = fonts_.ascent(st.px);
        down = fonts_.descent(st.px);
        q.box.push_back({kPullTextX, base - up, kPullTextX + (fonts_.width64(st, s.c_str()) + 63) / 64, base + down});
    };
    for (size_t i = 0; i < q.title.size(); i++)
        line(kQuestTitle, q.title[i], y + (int)i * kQuestLine);
    y += ((int)q.title.size() - 1) * kQuestLine + kQuestGap + fonts_.ascent(kTextValue.px);
    for (size_t i = 0; i < q.info.size(); i++)
        line(kTextValue, q.info[i], y + (int)i * kQuestInfo);
    for (int i = 0; i < n; i++)
        q.box.push_back(quest_tile(q, i, kPullX0));
    q.ok = v.code.empty() && v.notes.empty() && (int)(q.title.size() + q.info.size()) <= kQuestLines &&
           (q.scrolls || quest_tile(q, n - 1, kPullX0).y1 <= kPortraitH - px_of(tok::rail_contentX0));
    if (!q.ok)
        quest_full(q);
    return q.ok;
}

int Style::quest_at(const Quest& q, int i) const
{
    int t = (int)q.title.size();
    if (i < t)
        return kQuestTop + i * kQuestLine;
    return kQuestTop + (t - 1) * kQuestLine + kQuestGap + fonts_.ascent(kTextValue.px) + (i - t) * kQuestInfo;
}

void Style::quest_full(Quest& q) const
{
    const View& v = q.v;
    int wide = (px_of(tok::rail_contentX1) - px_of(tok::rail_contentX0)) * 64, pitch = px_of(tok::rail_textPitch);
    auto wrap = [&](std::vector<std::string>& to, const TextStyle& st, const std::string& s, bool given) {
        for (std::string& l : wrap_lines(fonts_, st, text_shown(s, given), wide, SIZE_MAX))
            to.push_back(std::move(l));
    };
    q.full = true;
    q.box.clear();
    q.title.clear();
    q.info.clear();
    wrap(q.title, kQuestTitle, v.title, v.title_given);
    for (size_t i = 0; i < (size_t)v.lead; i++) {
        wrap(q.info, kTextValue, v.words[i], i < v.given.size() && v.given[i]);
        for (size_t at = 0; i < v.subs.size() && at < v.subs[i].size();) {
            size_t e = std::min(v.subs[i].find('\n', at), v.subs[i].size());
            if (e > at)
                wrap(q.info, kTextValue, v.subs[i].substr(at, e - at), v.sub_given);
            at = e + 1;
        }
    }
    if (v.form) {
        ask_read(q);
        return;
    }
    for (size_t i = 0; i < v.notes.size(); i++) {
        if (i < v.note_gaps.size() && v.note_gaps[i])
            q.rows.emplace_back();
        if (!v.notes[i].empty())
            wrap(q.rows, kTextValue, v.notes[i], true);
    }
    q.foot = kPortraitH - q.n * pitch - px_of(tok::rail_dialogInset);
    auto under = [&] {
        int fixed = (int)(q.title.size() + q.info.size());
        int at = quest_at(q, fixed - 1) + fonts_.descent(q.info.empty() ? kQuestTitle.px : kTextValue.px) + kQuestGap;
        q.code = v.code.empty() ? 0 : at;
        return v.code.empty() ? at : at + kDigitH + kQuestGap;
    };
    q.top = under();
    bool tight = (int)(q.title.size() + q.info.size()) + q.n > kQuestFixed ||
                 q.top + (q.rows.empty() ? 0 : 3 * pitch) > q.foot;
    if (tight && !q.info.empty()) {
        q.rows.insert(q.rows.begin(), std::make_move_iterator(q.info.begin()), std::make_move_iterator(q.info.end()));
        q.info.clear();
        q.top = under();
    }
    q.ok = !q.title.empty() && (int)q.title.size() + q.n <= kQuestFixed && q.top + pitch <= q.foot;
}

void Style::ask_read(Quest& q) const
{
    int pitch = px_of(tok::rail_textPitch);
    q.title.resize(std::min<size_t>(q.title.size(), 2));
    q.info.resize(std::min<size_t>(q.info.size(), (size_t)kAskLines - q.title.size()));
    q.ok = !q.title.empty();
    if (!q.ok)
        return;
    int foot = quest_at(q, (int)(q.title.size() + q.info.size()) - 1) +
               fonts_.descent(q.info.empty() ? kQuestTitle.px : kTextValue.px);
    int room = std::min((kPortraitH - foot) / pitch, kRailTiles);
    q.scrolls = q.n > room;
    q.top = kPortraitH - std::min(q.n, room) * pitch;
    q.foot = kPortraitH;
}

Rect Style::ask_cell(const Quest& q, int r) const
{
    int tall = px_of(tok::rail_menuTile);
    int y = (int)(q.title.size() + q.info.size()) * kTextSlotH + quest_ring(q).slot(r) * tall;
    return {kScreen.x0, y, px_of(tok::rail_x0), y + tall};
}

std::string Style::ask_value(const View& v, int item) const
{
    if (item >= (int)v.values.size())
        return {};
    const std::string& s = v.values[(size_t)item];
    return ask_flag(v.value_given, item) ? s : cased(s);
}

std::vector<std::string> Style::ask_lines(const std::string& s, int w64) const
{
    TextBlock b;
    WrapSpec w;
    w.max_lines = 2;
    w.mode = Break::Even;
    wrap_block(fonts_, kTextValue, s, w64, w, b);
    std::vector<std::string> out;
    for (const std::pair<size_t, size_t>& l : b.lines)
        out.push_back(s.substr(l.first, l.second - l.first));
    if (out.size() == 2)
        out[1] = fit(kTextValue, s.substr(b.lines[1].first), w64);
    return out;
}

void Style::ask_light(int i, int64_t now)
{
    qu_.was = std::exchange(qu_.lit, i);
    qu_.hit = now;
    bump(pl_[kPlD], ask_cell(qu_, i < 0 ? qu_.was : i));
    qu_.lit_ver = qu_.owed = pl_[kPlD].ver;
}

void Style::ask_step(int64_t now)
{
    Pl& p = pl_[kPlD];
    if (qu_.owed && p.whole >= qu_.owed) {
        qu_.owed = 0;
        qo_ = Quest{};
        seq_++;
    }
    if (busy() || pr_.close >= 0 || !quest_wants())
        return;
    if (qu_.lit >= 0 && now - qu_.hit >= ms_of(tok::rail_answerMs)) {
        ask_light(-1, now);
        ans_y_ = -1;
    }
    const View &v = view_, &o = qu_.v;
    bool tint = tint_at_ < 0 && qu_.ink != roles_.key;
    bool same = v.words == o.words && v.values == o.values && v.subs == o.subs && v.title == o.title &&
                v.lines == o.lines && v.given == o.given && v.value_given == o.value_given &&
                v.title_given == o.title_given && v.sub_given == o.sub_given && v.changed == o.changed &&
                v.off == o.off;
    if (same && v.bar != o.bar) {
        qu_.v.bar = v.bar;
        seq_++;
    }
    if ((same && !tint) || fonts_.owes())
        return;
    Quest q;
    if (!quest_read(v, q))
        return;
    if (q.n != qu_.n || q.title.size() != qu_.title.size() || q.info.size() != qu_.info.size()) {
        cancel_touch();
        q.in = qu_.in;
        q.ink = roles_.key;
        if (p.whole >= qu_.ver) {
            qu_.off = quest_off(qu_);
            qu_.win = pr_.win;
            qu_.held = true;
            qo_ = std::move(qu_);
        }
        qu_ = std::move(q);
        pr_.win = 0;
        pr_.sc.set_limit(pull_limit());
        pr_.sc.set(0);
        bump(p, {kScreen.x0, kScreen.y0, kScreen.x1, quest_slot(0).y1});
        qu_.ver = qu_.owed = p.ver;
        log_info("funeos: style form %u has %d tiles at %lld\n", (unsigned)qu_.seq, qu_.n, (long long)now);
        return;
    }
    int titles = (int)q.title.size(), lines = titles + (int)q.info.size();
    auto line = [&](const Quest& s, int i) -> const std::string& {
        return i < titles ? s.title[(size_t)i] : s.info[(size_t)(i - titles)];
    };
    for (int i = 0; i < lines; i++)
        if (line(q, i) != line(qu_, i))
            bump(p, text_slot(i));
    auto sub = [](const View& w, int item) {
        return item < (int)w.subs.size() ? w.subs[(size_t)item] : std::string();
    };
    PullRing g = quest_ring(qu_);
    int win = qu_.scrolls ? pr_.win : 0;
    for (int r = g.lo(win); r < g.hi(win); r++) {
        int a = q.v.lead + r, b = o.lead + r;
        if (tint || q.words[(size_t)r] != qu_.words[(size_t)r] || ask_value(q.v, a) != ask_value(o, b) ||
            sub(q.v, a) != sub(o, b) || q.v.sub_given != o.sub_given ||
            ask_flag(q.v.changed, a) != ask_flag(o.changed, b) || ask_flag(q.v.off, a) != ask_flag(o.off, b))
            bump(p, ask_cell(qu_, r));
    }
    qu_.title = std::move(q.title);
    qu_.info = std::move(q.info);
    qu_.words = std::move(q.words);
    qu_.v = std::move(q.v);
    if (tint)
        qu_.ink = roles_.key;
    qu_.owed = p.ver;
    seq_++;
}

void Style::ask_ops(Frame& f, uint16_t first, int e, int64_t now) const
{
    const Pl& p = pl_[kPlD];
    const Quest& q = p.whole < qu_.ver && qo_.v.form ? qo_ : qu_;
    int rx0 = px_of(tok::rail_x0), lines = (int)(q.title.size() + q.info.size());
    Rect all{e, kHeadEnd, rx0, kScreen.y1}, view = all;
    if (q.scrolls)
        view.y0 = std::max(view.y0, q.top);
    auto aside = [&](int y) { return (int)std::lround(rx0 * (1 - quest_share(y, now))); };
    auto text = [&](int id, Rect s, int y, Rect clip, int dx, double share) {
        Op o;
        o.kind = OpKind::Quad;
        o.id = (uint16_t)(first + id);
        o.layer = kStyD;
        o.version = p.ver;
        o.stand = p.stand();
        o.src = {s.x0, s.y0, rx0, s.y1};
        o.xf = Xform::at(fx_int(dx), fx_int(y - s.y0));
        if (p.whole >= q.ver)
            slant(f, o, clip, share, rx0);
    };
    auto fill = [&](int id, Rect r, uint32_t rgb) {
        if (Op* o = r.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + id))) {
            o->src = r;
            o->rgb = rgb;
        }
    };
    for (int i = 0; i < lines; i++) {
        int base = quest_at(q, i), y = base - kSignWordBase;
        text(i, text_slot(i), y, Rect{kScreen.x0, y, rx0, y + kTextSlotH}.intersect(all), 0, quest_share(base, now));
    }
    if (q.v.bar >= 0) {
        int y = quest_at(q, lines - 1) + kAskBar, dx = aside(y);
        Rect track{px_of(tok::rail_contentX0) + dx, y, px_of(tok::rail_contentX1) + dx, y + px_of(tok::rail_busyBarH)};
        Rect part = track;
        part.x1 = part.x0 + (track.x1 - track.x0) * std::min(q.v.bar, 1000) / 1000;
        fill(kAskTrackId, track.intersect(all), roles_.track);
        fill(kAskTrackId + 1, part.intersect(all), roles_.key);
    }
    PullRing g = quest_ring(q);
    int win = !q.scrolls ? 0 : q.held ? q.win : pr_.win, lit = p.whole >= q.lit_ver ? q.lit : q.was;
    for (int r = g.lo(win); r < g.hi(win); r++) {
        Rect t = quest_tile(q, r, kScreen.x0);
        int dx = aside(t.y0), id = kAskTileId + 2 * g.slot(r);
        Rect at = Rect{t.x0 + dx, t.y0, t.x1 + dx, t.y1}.intersect(view);
        if (at.empty())
            continue;
        fill(id, at, r == lit ? roles_.accent : roles_.toast);
        if (p.whole >= q.cell_ver[(size_t)g.slot(r)])
            text(id + 1, ask_cell(q, r), t.y0, at, dx, 1);
    }
}

void Style::paint_ask(Canvas& c) const
{
    const View& v = qu_.v;
    int titles = (int)qu_.title.size(), lines = titles + (int)qu_.info.size(), left = px_of(tok::rail_contentX0);
    for (int i = 0; i < lines; i++) {
        Rect s = text_slot(i);
        if (c.clip().intersect(s).empty())
            continue;
        if (i < titles)
            draw_line(c, kQuestTitle, qu_.title[(size_t)i], left, s.y0 + kSignWordBase, roles_.light, false);
        else
            draw_line(c, kTextValue, qu_.info[(size_t)(i - titles)], left, s.y0 + kSignWordBase, pane_sub(), false);
    }
    int x0 = left + px_of(tok::rail_toastInset), x1 = px_of(tok::rail_contentX1) - px_of(tok::rail_toastInset);
    int wide = (x1 - x0) * 64;
    int ta = fonts_.ascent(kToastTitle.px), th = ta + fonts_.descent(kToastTitle.px);
    int aa = fonts_.ascent(kToastArtist.px), ah = aa + fonts_.descent(kToastArtist.px);
    PullRing g = quest_ring(qu_);
    int win = qu_.scrolls ? pr_.win : 0;
    for (int r = g.lo(win); r < g.hi(win); r++) {
        Rect s = ask_cell(qu_, r);
        if (c.clip().intersect(s).empty())
            continue;
        int item = v.lead + r;
        bool lit = r == qu_.lit;
        uint32_t name = lit ? roles_.on_accent : roles_.light;
        uint32_t ink = lit ? roles_.on_accent : ask_flag(v.changed, item) ? roles_.key : roles_.text2;
        std::string value = ask_value(v, item), word = fit(kToastTitle, qu_.words[(size_t)r], wide);
        if (item < (int)v.subs.size() && !v.subs[(size_t)item].empty()) {
            const std::string& sub = v.subs[(size_t)item];
            int top = s.y0 + (s.y1 - s.y0 - th - ah) / 2, base = top + th + aa;
            draw_line(c, kToastTitle, word, x0, top + ta, name, false);
            int w64 = draw_line(c, kToastArtist, value, x1, base, ink, true);
            draw_line(c, kToastArtist,
                      fit(kToastArtist, v.sub_given ? sub : cased(sub), wide - (w64 ? w64 + kPullGap * 64 : 0)), x0,
                      base, ink, false);
            continue;
        }
        int base = tile_base(s), a = ask_flag(v.off, item) ? fx_round(fx_mul(fx_int(256), tok::alpha_low)) : 256;
        fonts_.draw(c, kToastTitle, word.c_str(), x0 * 64, base, name, a);
        int room = wide - fonts_.width64(kToastTitle, word.c_str()) - kPullGap * 64;
        if (value.empty() || room <= 0)
            continue;
        std::vector<std::string> two = ask_lines(value, room);
        base -= ((int)two.size() - 1) * kQuestInfo / 2;
        for (size_t l = 0; l < two.size(); l++)
            draw_line(c, kTextValue, two[l], x1, base + (int)l * kQuestInfo, ink, true);
    }
}

int Style::quest_base(const Quest& q) const
{
    int base = kQuestTop + ((int)q.title.size() - 1) * kQuestLine;
    if (!q.info.empty())
        base += kQuestGap + fonts_.ascent(kTextValue.px) + ((int)q.info.size() - 1) * kQuestInfo;
    return base;
}

Rect Style::quest_tile(const Quest& q, int i, int e) const
{
    if (q.full) {
        int pitch = px_of(tok::rail_textPitch);
        int at = q.scrolls ? q.top + i * pitch - quest_off(q) : kPortraitH - (q.n - i) * pitch;
        return {px_of(tok::rail_contentX0), at, px_of(tok::rail_contentX1), at + px_of(tok::rail_menuTile)};
    }
    int y = quest_base(q) + kQuestDrop + (quest_first(q) + i) * px_of(tok::rail_textPitch) - quest_off(q);
    return {e + kPullGap, y, px_of(tok::rail_x0), q.level ? kLevelFoot : y + px_of(tok::rail_menuTile)};
}

int Style::tile_base(Rect t) const
{
    return (t.y0 + t.y1 + fonts_.ascent(kToastTitle.px) - fonts_.descent(kToastTitle.px)) / 2;
}

Rect Style::quest_rect(int item) const
{
    int i = item - qu_.v.lead;
    return pr_.ask && qu_.in && i >= 0 && i < qu_.n ? quest_tile(qu_, i, pull_edge(frame_now_)) : Rect{};
}

bool Style::quest_open() const
{
    return value_wanted() || ask_wanted() ||
           (view_.open && !view_.closing && !view_.fold && !view_.rail && view_.ask >= 0);
}

Rect Style::quest_slot(int k)
{
    int x1 = k ? kPullX0 : px_of(tok::rail_x0), x0 = k ? kScreen.x0 : kPullX0;
    return {x0, kScreen.y0, x1, text_slot(kPullSlots).y0};
}

fx Style::quest_g(int64_t now) const
{
    int ms = kPullTake + kPullGive;
    if (pr_.quit < 0)
        return pr_.quit == -1 ? kOne : 0;
    return curve(Curve::Sweep, fx_div(fx_int((int)std::clamp<int64_t>(now - pr_.quit, 0, ms)), fx_int(ms)));
}

double Style::quest_share(int y, int64_t now) const
{
    return pr_.quit == -1 ? 1 : pr_.quit < 0 ? 0 : std::pow(pull_give(pr_.quit, now), pull_pow(y, y, kQuestTop));
}

void Style::quest_take(bool unseen)
{
    bool after = pr_.ask && qu_.seq && !unseen;
    int slot = after ? 1 - qu_.slot : unseen ? qu_.slot : 0;
    if (after) {
        qu_.off = quest_off(qu_);
        qu_.win = pr_.win;
        qu_.held = true;
        qo_ = std::move(qu_);
    }
    qu_ = nq_;
    qu_.slot = slot;
    qu_.held = false;
    qu_.ink = roles_.key;
    pr_.queue.clear();
    if (pr_.touch == kTouchHeld)
        pr_.touch = 0;
    if (after || qu_.scrolls) {
        pr_.win = 0;
        pr_.sc.set_limit(pull_limit());
        pr_.sc.set(0);
    }
    if (qu_.value || qu_.v.form)
        nq_ = Quest{};
    qlast_ = qu_.seq;
    fold_.back = false;
    Pl& p = pl_[kPlD];
    if (!pr_.laid) {
        head_[0] = pull_.head;
        head_[0].percent = shown_.status.battery;
        head_clock_ = shown_.status.clock;
        head_battery_ = battery_word();
        head_power_ = shown_.status.power;
        bump(p, kScreen);
    } else {
        bump(p, qu_.full ? Rect{kScreen.x0, kScreen.y0, kScreen.x1, quest_slot(0).y1} : quest_slot(slot));
    }
    p.keyed = qu_.ver = p.ver;
    mx_.ver = 0;
    pr_.laid = true;
    seq_++;
}

void Style::quest_step(int64_t now)
{
    if (!pr_.ask && view_.open && view_.closing && (view_.ask >= 0 || view_.rail) &&
        !(viewing() && vent_.key == view_.seq)) {
        log_info("funeos: style question %u gone at %lld\n", (unsigned)view_.seq, (long long)now);
        view_out_ = view_.seq;
        return;
    }
    if (quest_unread() && !fonts_.owes())
        quest_read(view_, nq_);
    if (pr_.ask) {
        if (qu_.v.form)
            ask_step(now);
        quest_run(now);
        return;
    }
    if (!quest_next() || !drawn_)
        return;
    bool folds = fold_.on && !(fold_.more && view_.acts);
    if (busy() || menu_up(now) || folds || bshow_.on || col_open() || col_.from >= 0) {
        if (!sw_.on)
            rush(now);
        menu_out(now);
        fold_close(now);
        return;
    }
    if (((viewing() ? vshow_.kb : search_side(sides_[front_])) && kb_.on) || set_fold_.at != -1)
        return;
    if (pr_.on && (pr_.charge >= 0 || pr_.swap >= 0 || pr_.bar_out >= 0))
        return;
    if (pr_.on) {
        if (pr_.touch || pr_.drag)
            cancel_touch();
        if (!pr_.on)
            return;
        if (pr_.close >= 0 || pr_.stop != 1) {
            pull_settle(1, 0, now);
            pr_.queue.clear();
            pr_.close = -1;
        }
        if (pr_.set >= 0)
            return;
        pr_.pos0 = menu_pos(now);
        pr_.quit = -2;
        pr_.hold = pr_.drain_at = pr_.drain_out = -1;
    } else {
        cancel_touch();
        pull_begin(now, true);
        pr_.key = pr_.seen = true;
        pr_.bare = nq_.value && !nq_.acts;
        pr_.page_name = nq_.acts && nq_.v.page_name;
    }
    quest_take();
    pr_.ask = true;
    if (qu_.value)
        row_in(value_row(sides_[front_]), now);
    pr_.win = 0;
    pr_.sc.set_limit(pull_limit());
    pr_.sc.set(0);
}

void Style::quest_run(int64_t now)
{
    if (pr_.bye)
        return;
    answer_turn(now);
    bool whole = pl_[kPlD].whole >= qu_.ver, runs = pr_.quit != -1 || pr_.wipe != -1;
    bool beside = quest_next() && !qu_.full && !nq_.full, unseen = pr_.quit == -2 || pr_.wipe == -2;
    if (beside && (!runs || unseen)) {
        cancel_touch();
        if (pr_.close >= 0 || std::exchange(pr_.given, false)) {
            pull_settle(1, 0, now);
            pr_.close = -1;
        }
        if (pr_.stop && !unseen)
            pr_.wipe = -2;
        quest_take(unseen);
        log_info("funeos: style question %u after %u at %lld\n", (unsigned)qu_.seq, (unsigned)qo_.seq, (long long)now);
        return;
    }
    if (!quest_wants() && !beside && !quest_unread()) {
        uint32_t seq = qu_.seq;
        bool value = qu_.value;
        if (value && viewing() && view_.open && !view_.closing && !view_.rail && view_.seq == vent_.key &&
            pr_.close < 0)
            view_relay();
        if (fold_.more && !fold_.leads && !fold_.back)
            fold_close(now);
        pull_shut(std::exchange(pr_.pace, 0), now);
        if (!pr_.on) {
            view_out_ = seq;
            if (value)
                value_gone(seq);
            qu_ = qo_ = Quest{};
            ans_end_ = now;
        }
        return;
    }
    if (pr_.given && quest_wants() && now - pr_.last > kMoveWaitMs) {
        pr_.given = false;
        pull_settle(1, 0, now);
    }
    if (!whole || pr_.close >= 0 || pr_.given || !quest_wants())
        return;
    if (pr_.quit == -2 || pr_.wipe == -2) {
        if (pr_.quit == -2 && qu_.full)
            pull_settle(2, 0, now);
        (pr_.quit == -2 ? pr_.quit : pr_.wipe) = now;
        if (qu_.value && !qu_.acts && !std::exchange(pr_.bare, true))
            pr_.bare_at = now;
        seq_++;
        log_info("funeos: style question %u in place at %lld\n", (unsigned)qu_.seq, (long long)now);
    } else if (pr_.stop != (qu_.full ? 2 : 1) && pr_.set < 0 && !runs) {
        pull_settle(qu_.full ? 2 : 1, 0, now);
        log_info("funeos: style question %u in at %lld\n", (unsigned)qu_.seq, (long long)now);
    } else if (!qu_.in && pr_.set < 0 && !runs) {
        qu_.in = true;
        qu_.last = now;
        view_in_ = qu_.seq;
    }
}

void Style::quest_ops(Frame& f, uint16_t first, int e, int64_t now) const
{
    constexpr int kWords = kQuestTiles;
    static_assert(kWords + kQuestLines + kQuestTiles <= kQuestInks && kQuestInks + 2 * kBigMost <= kListIds,
                  "a question's lines and answers, a value's second ink and a level's number take ids of their own");
    const Pl& p = pl_[kPlD];
    int x0 = px_of(tok::rail_x0);
    if (pr_.quit == -2)
        return;
    if (qu_.v.form) {
        ask_ops(f, first, e, now);
        return;
    }
    if (qu_.full) {
        quest_page(f, first, e, now);
        return;
    }
    auto words = [&](int id, const Quest& q, Rect r, Rect clip, int dy = 0, int dx = 0) {
        clip = clip.intersect({e, kHeadEnd, x0, kScreen.y1});
        Op* o = p.whole < q.ver || clip.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id));
        if (!o)
            return;
        int in = q.slot * kPullX0;
        o->layer = kStyD;
        o->version = p.ver;
        o->stand = p.stand();
        o->src = {r.x0 - in, r.y0 - kQuestDy, r.x1 - in, r.y1 - kQuestDy};
        o->xf = Xform::at(fx_int(in + dx), fx_int(kQuestDy + dy));
        o->clip = clip;
    };
    auto ground = [&](const Quest& q, int i, Rect r) {
        if (Op* o = r.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + i))) {
            o->src = r;
            o->rgb = answer_lit(q, i) ? roles_.accent : roles_.toast;
        }
    };
    auto tile = [&](const Quest& q, int i) {
        return quest_tile(q, i, kPullX0).intersect({e, q.scrolls ? q.top : kHeadEnd, x0, kScreen.y1});
    };
    Rect room{e, kHeadEnd, x0, kScreen.y1};
    if (pr_.quit >= 0) {
        int lines = (int)qu_.box.size() - qu_.n, in = qu_.slot * kPullX0;
        for (int i = 0; i < (int)qu_.box.size(); i++) {
            Rect r = qu_.box[(size_t)i];
            double share = quest_share(r.y0, now);
            int off = i < lines ? 0 : (int)std::lround(kPullSpan * (1 - share));
            if (off >= kPullSpan || share <= 0)
                continue;
            Rect at = Rect{r.x0 + off, r.y0, x0, r.y1}.intersect(room);
            if (i >= lines && qu_.value) {
                value_ops(f, first, qu_, i - lines, at, 0, now, off);
                continue;
            }
            if (i >= lines)
                ground(qu_, i - lines, at);
            r.x0 = kPullTextX;
            Op o;
            o.kind = OpKind::Quad;
            o.id = (uint16_t)(first + kWords + i);
            o.layer = kStyD;
            o.version = p.ver;
            o.stand = p.stand();
            o.src = {r.x0 - in, r.y0 - kQuestDy, r.x1 - in, r.y1 - kQuestDy};
            o.xf = Xform::at(fx_int(in + off), fx_int(kQuestDy));
            if (p.whole >= qu_.ver)
                slant(f, o, Rect{r.x0 + off, r.y0, r.x1 + off, r.y1}.intersect({r.x0, kHeadEnd, x0, kScreen.y1}),
                      i < lines ? share : 1, x0 - kPullTextX);
        }
        return;
    }
    if (pr_.wipe < 0) {
        const Quest& q = pr_.wipe == -2 ? qo_ : qu_;
        for (int i = 0; q.value && i < q.n; i++)
            value_ops(f, first, q, i, tile(q, i), 0, now);
        if (q.value) {
            words(kWords, q, {kPullTextX, kQuestDy, x0, q.scrolls ? q.top : quest_tile(q, 0, kPullX0).y0}, kScreen);
            return;
        }
        for (int i = 0; i < q.n; i++)
            ground(q, i, tile(q, i));
        words(kWords, q, {kPullTextX, kQuestDy, x0, quest_tile(q, q.n - 1, kPullX0).y1}, kScreen);
        return;
    }
    int64_t u = std::max<int64_t>(now - pr_.wipe, 0);
    bool out = u < kQuestOut;
    const Quest& q = out ? qo_ : qu_;
    fx part = out ? soft(u, kQuestOut) : soft(std::min<int64_t>(u - kQuestOut, kQuestIn), kQuestIn);
    int lines = (int)q.box.size() - q.n, lead = kQuestTop, lit = q.value ? q.lit - quest_first(q) : q.lit;
    if (out && q.lit >= 0 && lit >= 0 && lit < q.n) {
        Rect t = quest_tile(q, lit, kPullX0);
        lead = (t.y0 + t.y1) / 2;
    }
    auto share = [&](Rect r) {
        double far = (double)std::max({0, r.y0 - lead, lead - r.y1}) / px_of(tok::rail_bandH);
        double g = std::pow((double)part / kOne, 1 + far);
        return out ? 1 - g : g;
    };
    for (int i = lines; i < (int)q.box.size(); i++) {
        Rect at = tile(q, i - lines);
        int dx = (int)std::lround(kPullSpan * (1 - share(at)));
        at.x0 = std::max(at.x0, kPullX0 + kPullGap + dx);
        if (at.empty())
            continue;
        if (q.value) {
            value_ops(f, first, q, i - lines, at, 0, now, dx);
            continue;
        }
        Rect r = q.box[(size_t)i];
        r.x0 = kPullTextX;
        ground(q, i - lines, at);
        words(kWords + i, q, r, at, 0, dx);
    }
    for (int i = 0; i < lines && p.whole >= q.ver; i++) {
        Rect r = q.box[(size_t)i];
        int in = q.slot * kPullX0;
        r.x0 = kPullTextX;
        Op o;
        o.kind = OpKind::Quad;
        o.id = (uint16_t)(first + kWords + i);
        o.layer = kStyD;
        o.version = p.ver;
        o.stand = p.stand();
        o.src = {r.x0 - in, r.y0 - kQuestDy, r.x1 - in, r.y1 - kQuestDy};
        o.xf = Xform::at(fx_int(in), fx_int(kQuestDy));
        slant(f, o, r.intersect({kPullTextX, kHeadEnd, x0, kScreen.y1}), share(r), x0 - kPullTextX);
    }
}

bool Style::rail_fits(const View& v) const
{
    int n = (int)v.words.size() - v.lead, wide = (px_of(tok::rail_contentX1) - kPullTextX) * 64;
    return n < kRailTiles ||
           (n == kRailTiles &&
            wrap_lines(fonts_, kQuestTitle, text_shown(v.title, v.title_given), wide, SIZE_MAX).size() < 2);
}

void Style::value_read(Quest& q) const
{
    Level& l = q.lv;
    int n = (int)q.words.size(), x = 0, row = (kBigCells + kBigRow - 1) / kBigRow;
    int most = px_of(tok::rail_x0) - kPullX0;
    auto figure = [](char c) { return std::isdigit((unsigned char)c) || c == '.'; };
    auto bit = [&](const std::string& s) {
        if (s.empty())
            return -1;
        for (size_t i = 0; i < l.bits.size(); i++)
            if (l.bits[i] == s)
                return (int)i;
        int w64 = fonts_.width64(kBigText, s.c_str()), w = std::min((w64 + 63) / 64 + 2 * kBigPad, most);
        if (x + w > most) {
            x = 0;
            row++;
        }
        l.bits.push_back(s);
        l.bit_w64.push_back(w64);
        l.bit_at.push_back({x, row * kBigH, x + w, (row + 1) * kBigH});
        x += w;
        return (int)l.bits.size() - 1;
    };
    int top = 0;
    for (int i = 0; i < n; i++) {
        const std::string& s = q.words[(size_t)i];
        size_t a = 0;
        while (a < s.size() && !std::isdigit((unsigned char)s[a]))
            a++;
        size_t b = a;
        while (b < s.size() && figure(s[b]))
            b++;
        BigWord w;
        w.head = bit(s.substr(0, a));
        w.num = s.substr(a, b - a);
        w.tail = bit(s.substr(b));
        int v = std::atoi(w.num.c_str());
        top = i ? top : v;
        l.words.push_back(std::move(w));
        l.at.push_back(q.v.typed ? (n > 1 ? fx_div(fx_int(n - 1 - i), fx_int(n - 1)) : 0)
                         : top > 0 ? std::clamp<fx>(fx_div(fx_int(v), fx_int(top)), 0, kOne)
                                   : 0);
    }
    l.rows = row + 1;
    for (int d = 0; d < kBigCells; d++) {
        const char t[2] = {d < 10 ? (char)('0' + d) : '.', 0};
        l.num_w64[d] = fonts_.width64(kBigText, t);
    }
}

Rect Style::big_cell(int slot, int top, int d)
{
    int x = (slot ? 0 : kPullX0) + d % kBigRow * kBigW, y = top - kQuestDy + d / kBigRow * kBigH;
    return {x, y, x + kBigW, y + kBigH};
}

Rect Style::value_number() const
{
    if (!valuing() || !qu_.level || !qu_.v.typed || !qu_.in || pr_.close >= 0 || qu_.pick >= 0)
        return {};
    Rect t = quest_tile(qu_, 0, kPullX0);
    return {t.x0, t.y0, t.x1, t.y0 + px_of(tok::rail_menuTile)};
}

Rect Style::value_spot(int item) const
{
    int i = item - qu_.v.lead, n = (int)qu_.words.size();
    if ((!valuing() && !qu_.v.form) || !qu_.in || i < 0 || i >= n)
        return {};
    if (!qu_.level) {
        int j = i - quest_first(qu_), e = pull_edge(frame_now_);
        Rect seen{e, qu_.scrolls ? qu_.top : 0, kPortraitW, kPortraitH};
        return j < 0 || j >= qu_.n ? Rect{} : quest_tile(qu_, j, e).intersect(seen);
    }
    Rect t = quest_tile(qu_, 0, pull_edge(frame_now_)), b = value_number();
    int y = value_top(qu_, i), lo = i ? (value_top(qu_, i - 1) + y) / 2 : t.y0;
    int hi = i + 1 < n ? (y + value_top(qu_, i + 1)) / 2 : t.y1;
    return {t.x0, std::max(lo, b.empty() ? lo : b.y1), t.x1, hi};
}

void Style::value_ops(Frame& f, uint16_t first, const Quest& q, int i, Rect in, int dy, int64_t now, int dx) const
{
    if (q.level) {
        level_ops(f, first, q, in, dy, now, dx);
        return;
    }
    const Pl& p = pl_[kPlD];
    int item = quest_first(q) + i, more = i - kQuestTiles, room = q.acts ? px_of(tok::rail_menuTile) : kInkH;
    if (item >= (int)q.words.size())
        return;
    bool turns = q.lit == item && ink_turns(), spare = turns && ink_spare(q);
    fx lv = value_level(q, item, now), hit = value_hit(q, item, now);
    if (turns && q.dark && p.whole < q.dark)
        hit = q.hit_to;
    uint32_t ground = value_ground(q, item, hit, now);
    if (Op* o = in.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + (more < 0 ? i : kQuestInks + more)))) {
        o->src = in;
        o->rgb = ground;
    }
    Rect t = quest_tile(q, i, kPullX0);
    int slot = q.slot * kPullX0, on = fx_round(fx_mul(fx_int(256), lv));
    if (spare)
        on = ink_over(ground) || (q.turn != q.hit && (q.turn >= 0 || q.v.mark >= q.v.lead)) ? 256 : 0;
    for (int ink = 0; ink < 2; ink++) {
        int a = ink ? on : 256 - on, y = t.y0 + (q.acts ? 0 : kInkDy), from = y - kQuestDy + ink * kInkH, h = room;
        if (q.scrolls) {
            PullRing g = quest_ring(q);
            int win = q.held ? q.win : pr_.win;
            if (item < g.lo(win) || item >= g.hi(win))
                continue;
            y = tile_base(t) - kSignWordBase;
            from = text_slot(g.slot(item)).y0;
            h = kTextSlotH;
        }
        int id = ink ? kQuestInks + i : more < 0 ? kQuestTiles + kQuestLines + i : kQuestInks + 2 + more;
        Rect clip = in.intersect({kPullTextX + dx, y + dy, px_of(tok::rail_x0), y + dy + h});
        Op* o = p.whole < q.ver || a <= 0 || clip.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id));
        if (!o)
            continue;
        o->layer = kStyD;
        o->version = p.ver;
        o->stand = p.stand();
        o->src = {kPullTextX - slot, from, px_of(tok::rail_x0) - slot, from + h};
        o->xf = Xform::at(fx_int(slot + dx), fx_int(y + dy - from));
        o->clip = clip;
        o->a = a;
    }
}

void Style::level_ops(Frame& f, uint16_t first, const Quest& q, Rect in, int dy, int64_t now, int dx) const
{
    const Pl& p = pl_[kPlD];
    const Level& l = q.lv;
    Rect t = quest_tile(q, 0, kPullX0);
    int y = value_light(q, now), from = q.v.typed ? (t.y0 + t.y1) / 2 : t.y1;
    Rect lit = Rect{t.x0, std::min(y, from) + dy, t.x1, std::max(y, from) + dy}.intersect(in);
    uint32_t held = mix(roles_.fill, (roles_.fill_a * 100 + 128) / 256, roles_.toast);
    auto fill = [&](int id, Rect r, uint32_t rgb) {
        if (Op* o = r.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + id))) {
            o->src = r;
            o->rgb = rgb;
        }
    };
    fill(0, in, roles_.toast);
    fill(1, lit, held);
    if (p.whole < q.ver)
        return;
    int tall = px_of(tok::rail_menuTile);
    int base = t.y0 + dy + (tall + fonts_.ascent(kBigText.px) - fonts_.descent(kBigText.px)) / 2;
    const BigWord& w = l.words[(size_t)q.to];
    for (int ink = 0; ink < 2; ink++) {
        Rect clip = ink ? lit : in;
        if (!ink && !lit.empty())
            clip.y1 = std::min(clip.y1, lit.y0);
        clip = clip.intersect({in.x0, t.y0 + dy, in.x1, t.y0 + dy + tall});
        int pen = (kPullTextX + dx) * 64, id = first + kQuestInks + ink * kBigMost, end = id + kBigMost;
        int top = t.y0 + ink * l.rows * kBigH;
        auto put = [&](Rect s, int w64) {
            Op* o = clip.empty() || id >= end ? nullptr : f.add(OpKind::Quad, (uint16_t)id++);
            if (o) {
                o->layer = kStyD;
                o->version = p.ver;
                o->stand = p.stand();
                o->src = s;
                o->xf = Xform::at(fx_int(((pen + 32) >> 6) - kBigPad - s.x0), fx_int(base - kBigBase - s.y0));
                o->clip = clip;
            }
            pen += w64;
        };
        auto bit = [&](int i) {
            if (i >= 0)
                put(bit_cell(l.bit_at[(size_t)i], big_cell(q.slot, top, 0)), l.bit_w64[(size_t)i]);
        };
        bit(w.head);
        for (char c : w.num)
            put(big_cell(q.slot, top, c == '.' ? 10 : c - '0'), l.num_w64[c == '.' ? 10 : c - '0']);
        bit(w.tail);
    }
}

void Style::paint_level(Canvas& c, const Quest& q) const
{
    int t = quest_tile(q, 0, kPullX0).y0;
    for (int ink = 0; ink < 2; ink++) {
        int top = t + ink * q.lv.rows * kBigH;
        auto put = [&](Rect s, const std::string& word) {
            if (!c.clip().intersect(s).empty())
                draw_line(c, kBigText, word, s.x0 + kBigPad, s.y0 + kBigBase, ink ? roles_.on_key : roles_.light,
                          false);
        };
        for (int d = 0; d < kBigCells; d++)
            put(big_cell(q.slot, top, d), std::string(1, d < 10 ? (char)('0' + d) : '.'));
        for (size_t i = 0; i < q.lv.bits.size(); i++)
            put(bit_cell(q.lv.bit_at[i], big_cell(q.slot, top, 0)), q.lv.bits[i]);
    }
}

void Style::quest_page(Frame& f, uint16_t first, int e, int64_t now) const
{
    const Pl& p = pl_[kPlD];
    int rx0 = px_of(tok::rail_x0), pitch = px_of(tok::rail_textPitch), id = 0;
    int lines = (int)(qu_.title.size() + qu_.info.size()), off = px64(pr_.sc.pos());
    PullRing g = pull_ring();
    Rect all{e, kHeadEnd, rx0, kScreen.y1};
    auto line = [&](int slot, int y, Rect view, int dx = 0, double share = 1) {
        Rect s = text_slot(slot), clip = Rect{kScreen.x0, y, rx0, y + kTextSlotH}.intersect(view).intersect(all);
        Op o;
        o.kind = OpKind::Quad;
        o.id = (uint16_t)(first + id++);
        o.layer = kStyD;
        o.version = p.ver;
        o.stand = p.stand();
        o.src = {s.x0, s.y0, rx0, s.y1};
        o.xf = Xform::at(fx_int(dx), fx_int(y - s.y0));
        if (p.whole >= qu_.ver)
            slant(f, o, clip, share, rx0);
    };
    auto aside = [&](int y) { return (int)std::lround(rx0 * (1 - quest_share(y, now))); };
    int up = fonts_.ascent(kTextValue.px);
    for (int i = 0; i < lines; i++) {
        int base = quest_at(qu_, i);
        line(i, base - kSignWordBase, all, 0, quest_share(base, now));
    }
    if (!qu_.v.code.empty())
        code_cells(f, (uint16_t)(first + id++), qu_.v.code, qu_.code, aside(qu_.code), all);
    Rect view{e, qu_.top + kTextSlotDy + kSignWordBase - up, rx0, qu_.foot};
    for (int r = std::max(0, off / pitch); r < g.n && qu_.top + r * pitch - off < qu_.foot; r++)
        if (r >= g.lo(pr_.win) && r < g.hi(pr_.win) && !qu_.rows[(size_t)r].empty()) {
            int y = qu_.top + r * pitch - off + kTextSlotDy;
            line(g.slot(r), y, view, 0, quest_share(y, now));
        }
    int h = qu_.foot - qu_.top, tall = g.n * pitch, span = view.y1 - view.y0;
    if (Op* o = tall > h ? f.add(OpKind::Fill, (uint16_t)(first + id++)) : nullptr) {
        int len = std::max(1, span * h / tall), y = view.y0 + (int)((int64_t)(span - len) * off / (tall - h));
        int x1 = px_of(tok::rail_contentX1);
        o->src = {x1 - px_of(tok::rail_longThumbW) + aside(y), y, x1 + aside(y), y + len};
        o->rgb = roles_.light;
        o->a = fx_round(fx_mul(fx_int(256), tok::rail_longThumbA));
        o->clip = all;
    }
    for (int i = 0; i < qu_.n; i++) {
        Rect t = quest_tile(qu_, i, kScreen.x0);
        int dx = aside(t.y0);
        t = Rect{t.x0 + dx, t.y0, t.x1 + dx, t.y1}.intersect(all);
        if (Op* o = t.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + id))) {
            o->src = t;
            o->rgb = answer_lit(qu_, i) ? roles_.accent : roles_.toast;
        }
        id++;
        line(lines + i, tile_base(quest_tile(qu_, i, kScreen.x0)) - kSignWordBase, t, dx);
    }
}

Rect Style::answer_slot() const
{
    int i = qu_.value ? qu_.lit - quest_first(qu_) : qu_.lit;
    if (qu_.full)
        return text_slot((int)(qu_.title.size() + qu_.info.size()) + i);
    int x = kPullTextX - qu_.slot * kPullX0;
    if (qu_.scrolls) {
        Rect r = text_slot(quest_ring(qu_).slot(qu_.lit));
        return {x, r.y0, x + px_of(tok::rail_x0) - kPullTextX, r.y1};
    }
    Rect t = quest_tile(qu_, i, kPullX0);
    return {x, t.y0 - kQuestDy, x + t.x1 - kPullTextX, t.y1 - kQuestDy};
}

void Style::answer_turn(int64_t now)
{
    if (qu_.dark && !qu_.turned && pl_[kPlD].whole >= qu_.dark) {
        qu_.turned = true;
        seq_++;
    }
    bool own = qu_.v.form || qu_.level || ink_spare(qu_);
    if (qu_.lit < 0 || qu_.dark || own || !ink_turns() || running())
        return;
    fx hit = qu_.value ? value_hit(qu_, qu_.lit, now) : 0;
    if (qu_.value && !ink_over(value_ground(qu_, qu_.lit, hit, now)))
        return;
    qu_.hit_to = hit;
    bump(pl_[kPlD], answer_slot());
    qu_.dark = pl_[kPlD].ver;
}

void Style::ask_refused()
{
    if (qu_.dark && qu_.lit >= 0)
        bump(pl_[kPlD], answer_slot());
    qu_.dark = 0;
    qu_.turned = false;
    qu_.lit = ans_y_ = -1;
    seq_++;
}

void Style::paint_quest(Canvas& c) const
{
    if (qu_.v.form) {
        paint_ask(c);
        return;
    }
    if (qu_.full) {
        PullRing g = pull_ring();
        int lines = (int)(qu_.title.size() + qu_.info.size()), x = px_of(tok::rail_contentX0);
        auto put = [&](int slot, const TextStyle& st, const std::string& s, uint32_t rgb) {
            if (Rect r = text_slot(slot); !s.empty() && !c.clip().intersect(r).empty())
                draw_line(c, st, s, x, r.y0 + kSignWordBase, rgb, false);
        };
        for (int i = 0; i < lines; i++) {
            size_t at = (size_t)i, t = qu_.title.size();
            if (at < t)
                put(i, kQuestTitle, qu_.title[at], roles_.light);
            else
                put(i, kTextValue, qu_.info[at - t], pane_sub());
        }
        x += px_of(tok::rail_toastInset);
        for (int i = 0; i < qu_.n; i++) {
            put(lines + i, kToastTitle, fit(kToastTitle, qu_.words[(size_t)i], (px_of(tok::rail_contentX1) - x) * 64),
                answer_ink(qu_, i));
        }
        x -= px_of(tok::rail_toastInset);
        for (int r = g.lo(pr_.win); r < g.hi(pr_.win); r++)
            put(g.slot(r), kTextValue, qu_.rows[(size_t)r], pane_sub());
        return;
    }
    for (const Quest* q : {&qu_, &qo_}) {
        if (!q->n || c.clip().intersect(quest_slot(q->slot)).empty())
            continue;
        int x = kPullTextX - q->slot * kPullX0, base = kQuestTop - kQuestDy;
        for (const std::string& l : q->title) {
            draw_line(c, kQuestTitle, l, x, base, roles_.light, false);
            base += kQuestLine;
        }
        base += kQuestGap + fonts_.ascent(kTextValue.px) - kQuestLine;
        for (const std::string& l : q->info) {
            draw_line(c, kTextValue, l, x, base, pane_sub(), false);
            base += kQuestInfo;
        }
        if (q->level) {
            paint_level(c, *q);
            continue;
        }
        int room = (px_of(tok::rail_contentX1) - kPullTextX) * 64;
        if (q->scrolls) {
            PullRing g = quest_ring(*q);
            int win = q->held ? q->win : pr_.win;
            for (int r = g.lo(win); r < g.hi(win); r++)
                draw_line(c, kToastTitle, fit(kToastTitle, q->words[(size_t)r], room), x,
                          text_slot(g.slot(r)).y0 + kSignWordBase, answer_ink(*q, r), false);
            continue;
        }
        bool wraps = q->acts || !q->value;
        for (int i = 0; wraps && i < q->n; i++) {
            size_t k = (size_t)(q->v.lead + i);
            bool given = k < q->v.given.size() && q->v.given[k];
            const std::string& w = q->words[(size_t)i];
            std::vector<std::string> two = given ? std::vector<std::string>{fit(kToastTitle, w, room)}
                                                 : wrap_lines(fonts_, kToastTitle, w, room, 2);
            int at = tile_base(quest_tile(*q, i, kPullX0)) - kQuestDy - ((int)two.size() - 1) * kQuestInfo / 2;
            for (size_t l = 0; l < two.size(); l++)
                draw_line(c, kToastTitle, two[l], x, at + (int)l * kQuestInfo, answer_ink(*q, i), false);
        }
        for (int i = 0; !wraps && i < q->n; i++) {
            Rect t = quest_tile(*q, i, kPullX0);
            std::string word = fit(kToastTitle, q->words[(size_t)i], room);
            draw_line(c, kToastTitle, word, x, tile_base(t) - kQuestDy, answer_ink(*q, i), false);
            draw_line(c, kToastTitle, word, x, tile_base(t) - kQuestDy + kInkH, roles_.on_key, false);
        }
    }
}

bool Style::quest_lead(const Event& e, int x, int y, int64_t now)
{
    int dx = x - qu_.x, rise = qu_.y - y, way = pr_.rise ? rise : dx;
    bool starts = !pr_.drag;
    if (starts) {
        bool level = qu_.level && qu_.press >= 0;
        bool up = pr_.low && !level && rise >= kSwipeStart && rise * 10 > std::abs(dx) * 14;
        bool right = dx >= kSwipeStart && dx * 10 > std::abs(rise) * 14;
        if (!qu_.value || qu_.full || qu_.slides || pr_.scroll || (!up && !right))
            return false;
        value_lift(now);
        pr_.rise = up;
        pr_.base = pr_.f = pull_edge(now);
        pr_.drag = true;
        pr_.touch = 0;
        pr_.vel.clear();
        way = up ? rise : dx;
        dev_did(DevDid::Drag, DevZone::PullDrag, now);
    }
    if (!touch_tap(down_x_, down_y_, e.x, e.y))
        qu_.press = -1;
    pr_.vel.add(e.ms, pr_.rise ? -e.y : e.x);
    pull_move(pr_.base + way);
    if (starts)
        pull_gap(now);
    return true;
}

bool Style::quest_lift(int64_t now, int64_t up)
{
    int64_t v = up - pr_.vel.last_at() <= 2 * ms_of(tok::motion_flingWindow) ? pr_.vel.per_s() : 0;
    bool thrown = std::abs(v) >= std_u(tok::motion_listFlingStop), shuts = thrown ? v > 0 : pr_.f > kPullShut;
    double pace = pull_pace(v);
    pr_.vel.clear();
    log_info("funeos: style question %u lift at %lld edge %d v %lld shuts %d\n", (unsigned)qu_.seq, (long long)now,
             pr_.f, (long long)v, (int)shuts);
    if (!shuts) {
        pull_settle(1, pace, now);
        return false;
    }
    pr_.given = true;
    pr_.pace = pace;
    pr_.last = now;
    return true;
}

Act Style::quest_event(const Event& e, int64_t now)
{
    if (pr_.bye)
        return Act::None;
    Event p = std_event(e);
    int x = p.px_x >> kFxBits, y = p.px_y >> kFxBits, edge = pull_edge(now);
    if (e.kind != Ev::TouchDown && pr_.touch == kTouchHeld) {
        pr_.queue.push_back(e);
        bool tap = touch_tap(down_x_, down_y_, e.x, e.y);
        if (e.kind == Ev::TouchUp && (qu_.x < px_of(tok::rail_x0) || (tap && !pr_.tap)))
            pr_.queue.clear();
        if (e.kind == Ev::TouchUp)
            pr_.touch = 0;
        return Act::None;
    }
    if (e.kind == Ev::TouchDown) {
        down_x_ = e.x;
        down_y_ = e.y;
        qu_.x = x;
        qu_.y = y;
        qu_.press = -1;
        if (pr_.close >= 0 || (qu_.value && qu_.pick >= 0)) {
            pr_.down = false;
            pr_.tap = pr_.close >= 0;
            pr_.touch = kTouchHeld;
            pr_.queue.assign(1, e);
            return Act::None;
        }
        pr_.down = qu_.in && pr_.close < 0 && pr_.set < 0 && qu_.lit < 0 && qu_.pick < 0 && !pr_.given &&
                   (!qu_.v.form || pl_[kPlD].whole >= qu_.ver);
        pr_.low = low_band(e.y);
        int least = qu_.scrolls ? qu_.top : 0, rows = std::min(qu_.n, (int)qu_.words.size() - quest_first(qu_));
        for (int i = 0; pr_.down && y >= least && i < rows; i++)
            if (Rect t = quest_tile(qu_, i, edge); x >= t.x0 && x < t.x1 && y >= t.y0 && y < t.y1)
                qu_.press = qu_.v.form && ask_flag(qu_.v.off, qu_.v.lead + i) ? -1 : i;
        if (pr_.down && (qu_.full || qu_.scrolls)) {
            pr_.touch = kTouchList;
            pr_.tap = !pr_.sc.grab(e.ms);
            pr_.scroll = false;
            pr_.g.arm(e.x, e.y, Gesture::Edge::None, false, false, e.ms);
            if (!pr_.tap)
                pr_.g.caught();
            pr_.vy.clear();
            pr_.vy.add(e.ms, e.y);
        }
        if (pr_.down && qu_.value)
            value_down(y, now);
        return Act::None;
    }
    if (e.kind == Ev::TouchMove && pr_.down && quest_lead(e, x, y, now))
        return Act::None;
    if (e.kind == Ev::TouchMove && pr_.down && qu_.press >= 0 && qu_.armed &&
        (qu_.slides || bar_starts(y - qu_.y, x - qu_.x))) {
        dev_did(DevDid::Drag, DevZone::ChoiceRail, now);
        value_move(y, now);
        return Act::None;
    }
    if (e.kind == Ev::TouchMove && pr_.down && pr_.touch == kTouchList) {
        bool was = pr_.g.state() == Gesture::State::Vertical;
        pr_.g.move(e.x, e.y, e.ms);
        if (pr_.g.state() == Gesture::State::Horizontal && std::exchange(pr_.scroll, false))
            pr_.sc.end_drag();
        if (pr_.g.state() != Gesture::State::Vertical || pl_[kPlD].whole < qu_.ver)
            return Act::None;
        dev_did(DevDid::Drag, DevZone::Scroll, now);
        if (!std::exchange(pr_.scroll, true))
            pr_.sc.begin(was ? e.y : pr_.g.start_y(), was ? e.ms : pr_.g.start_ms());
        pr_.sc.drag(e.y, e.ms);
        pr_.vy.add(e.ms, e.y);
        seq_++;
        return Act::None;
    }
    if (e.kind != Ev::TouchUp || !std::exchange(pr_.down, false))
        return Act::None;
    if (pr_.drag && touch_tap(down_x_, down_y_, e.x, e.y)) {
        pr_.vel.clear();
        pull_settle(1, 0, now);
    } else if (pr_.drag) {
        if (!quest_lift(now, e.ms))
            return Act::None;
        if (!qu_.acts) {
            value_play(now);
            return Act::None;
        }
        back_head_ = false;
        return Act::Back;
    }
    int i = std::exchange(qu_.press, -1);
    bool slid = qu_.slides;
    if (qu_.value)
        value_lift(now);
    if (slid)
        return Act::None;
    if (std::exchange(pr_.touch, 0) == kTouchList) {
        bool stops = pr_.g.stops();
        pr_.g.reset();
        if (std::exchange(pr_.scroll, false)) {
            pr_.vy.add(e.ms, e.y);
            if (stops)
                pr_.sc.end_drag();
            else
                pr_.sc.release(now, pr_.vy);
            return Act::None;
        }
        i = pr_.tap ? i : -1;
    }
    bool tap = touch_tap(down_x_, down_y_, e.x, e.y), pull = x - qu_.x >= px_of(fx_mul(tok::gesture_swipe, tok::u)) / 2;
    if (tap)
        dev_tap(now);
    else if (pull)
        dev_did(DevDid::Drag, DevZone::PullDrag, now);
    if ((tap && qu_.x < edge) || (!tap && pull)) {
        if (qu_.value && (tap || !qu_.acts)) {
            value_play(now);
            return Act::None;
        }
        back_head_ = false;
        return Act::Back;
    }
    if (!tap || i < 0)
        return Act::None;
    if (qu_.value && value_typed(x, y))
        return Act::Type;
    if (qu_.value) {
        value_tap(quest_first(qu_) + i, y, now);
        return Act::None;
    }
    int item = qu_.v.lead + i;
    Rect t = quest_tile(qu_, i, edge);
    if (qu_.v.form)
        ask_light(i, now);
    else
        qu_.lit = i;
    answer_turn(now);
    ans_y_ = (t.y0 + t.y1) / 2;
    seq_++;
    answer_ = {qu_.seq, item, qu_.v.words[(size_t)item], qu_.v.ask};
    log_info("funeos: style question %u row %d at %lld\n", (unsigned)qu_.seq, i, (long long)now);
    return Act::Answer;
}

void Style::pull_status_ops(Frame& f, uint16_t first, int e, int64_t now) const
{
    const Pl& p = pl_[kPlD];
    fx loud = tb_.head && tab_shows(Tab::Volume) ? tab_g(now) : 0, away = std::max(head_aside(now), loud);
    int rx0 = px_of(tok::rail_x0), aside = fx_round(fx_mul(fx_int(kHeadAway), away)), rms = ms_of(tok::rail_answerMs);
    auto place = [&](int y0, int y1) {
        double share = head_share(y0, y1, now);
        return aside + (int)std::lround((rx0 - kPullTextX) * (1 - share));
    };
    Rect box = battery_box(), cell = kBatteryCell, view{e, kScreen.y0, px_of(tok::rail_x0), kHeadEnd};
    if (int level = std::min(shown_.status.battery, 100); level >= 0) {
        fx k = kOne * 3 / 2, bx = fx_int(kHeadX1 - kBatteryCellW + place(kHeadTop, kHeadOut));
        fx by = fx_int(kHeadMid - kBatteryCellH / 2);
        bool seen = bx < fx_int(rx0);
        uint32_t ink = roles_.light;
        if (Op* o = !seen ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + kListIds + 5))) {
            o->layer = kStyMark;
            o->version = mark_gen_;
            o->src = cell;
            o->xf = Xform::at(bx - fx_int(cell.x0), by - fx_int(cell.y0));
            o->rgb = ink;
            o->clip = view;
        }
        PowerSign power = shown_.status.power;
        fx sx = bx - fx_int(kPowerCellW + kPowerGap);
        bool signs = power != PowerSign::None && sx < fx_int(rx0);
        if (Op* o = signs ? f.add(OpKind::Quad, (uint16_t)(first + kListIds + 8)) : nullptr) {
            Rect at = power_cell(power == PowerSign::Plugged);
            o->layer = kStyMark;
            o->version = mark_gen_;
            o->src = at;
            o->xf = Xform::at(sx - fx_int(at.x0), by - fx_int(at.y0));
            o->rgb = ink;
            o->clip = view;
        }
        int in = px_of(tok::rail_batteryInset), w = ((box.x1 - box.x0 - 2 * in) * level + 50) / 100;
        auto at = [&](fx from, int v) { return fx_round(from + fx_mul(k, fx_int(v))); };
        if (Op* o = w > 0 && seen ? f.add(OpKind::Fill, (uint16_t)(first + kListIds + 6)) : nullptr) {
            o->src = {at(bx, in), at(by, in), at(bx, in + w), at(by, box.y1 - box.y0 - in)};
            o->rgb = shown_.status.charging ? rail_ink() : ink;
            o->clip = view;
        }
    }
    if (loud > 0) {
        uint16_t id = (uint16_t)(first + kOpTab);
        int w64 = 0;
        for (char ch : std::to_string(std::max(vol_, 0)))
            w64 += digit_w64_[ch - '0'];
        vol_number(f, id, fx_int(kPullTextX) + w64 * (kOne / 128), (kHeadTop + kHeadOut) / 2, 0,
                   fx_round(fx_mul(fx_int(256), loud)), view, now);
    }
    if (!pr_.laid || !p.whole || p.whole < pr_.head_from)
        return;
    if (int cx = px_of(tok::rail_contentX0), cw = kMarkSlot.x0 - kClockSlot.x0; e < cx + cw)
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kListIds + 7))) {
            o->layer = kStyD;
            o->version = p.ver;
            o->stand = p.stand();
            o->src = {kClockSlot.x0, kClockSlot.y0, kMarkSlot.x0, kClockSlot.y1};
            o->xf = Xform::at(fx_int(cx - kClockSlot.x0), fx_int(kHeadTop - kClockSlot.y0));
            o->clip = Rect{cx, kHeadTop, cx + cw, kHeadTop + 40}.intersect(view);
        }
    double part = std::clamp(((double)(kPullX0 - e) / kPullX0 - kMarkFrom) / kMarkSpan, 0.0, 1.0);
    if (part > 0 && !head_battery_.empty()) {
        int wide = kMarkWide + (head_power_ != PowerSign::None ? kPowerStep : 0);
        int end = px_of(tok::rail_contentX1), x = end - wide;
        int dx = (int)std::lround((rx0 - x) * (1 - part));
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kListIds + 5))) {
            o->layer = kStyD;
            o->version = p.ver;
            o->stand = p.stand();
            o->src = {kMarkSlot.x1 - wide, kMarkSlot.y0, kMarkSlot.x1, kMarkSlot.y1};
            o->xf = Xform::at(fx_int(end + dx - kMarkSlot.x1), fx_int(kHeadTop - kMarkSlot.y0));
            o->clip = Rect{x + dx, kHeadTop, end + dx, kHeadTop + 40}.intersect(view);
        }
        Rect b = battery_level();
        if (Op* o = b.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + kListIds + 6))) {
            o->src = {b.x0 + dx, b.y0, b.x1 + dx, b.y1};
            o->rgb = shown_.status.charging ? rail_ink() : pane_sub();
            o->clip = view;
        }
    }
    if (away >= kOne)
        return;
    auto quad = [&](int id, Rect src, int y, int y0, int y1) {
        int x = kPullTextX + place(y0, y1);
        Rect at = Rect{x, y, x + kHeadW, y + src.y1 - src.y0}.intersect({kScreen.x0, y0, rx0, y1});
        Op* o = at.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + kListIds + id));
        if (!o)
            return;
        o->layer = kStyD;
        o->version = p.ver;
        o->stand = p.stand();
        o->src = src;
        o->xf = Xform::at(fx_int(x - src.x0), fx_int(y - src.y0));
        o->clip = at;
    };
    const PullHead &is = head_[pr_.head], &was = head_[1 - pr_.head];
    bool rolls = runs(pr_.head_at, now, rms), out = rolls && !is.same_out(was), net = rolls && !is.same_net(was);
    fx t = rolls ? curve(Curve::Roll, fx_div(fx_int((int)(now - pr_.head_at)), fx_int(rms))) : kOne;
    Rect s = head_slot(pr_.head), o = head_slot(1 - pr_.head);
    int cut = kHeadOut - kHeadTop, line = kHeadNet - kHeadOut, step = fx_round(fx_mul(fx_int(line), t));
    if (out) {
        quad(0, {s.x0, s.y0, s.x1, s.y0 + cut}, kHeadTop, kHeadTop, kHeadOut);
        quad(1, {o.x0, o.y0 + cut, o.x1, o.y1}, kHeadOut - step, kHeadOut, kHeadNet);
        quad(2, {s.x0, s.y0 + cut, s.x1, s.y1}, kHeadNet - step, kHeadOut, kHeadNet);
    } else if (e > kPullX0) {
        quad(0, {s.x0, s.y0, s.x1, s.y0 + cut}, kHeadTop, kHeadTop, kHeadOut);
        quad(2, {s.x0, s.y0 + cut, s.x1, s.y1}, kHeadOut, kHeadOut, kHeadNet);
    } else {
        quad(0, s, kHeadTop, kHeadTop, kHeadNet);
    }
    int tall = kHeadEnd - kHeadNet, up = net ? fx_round(fx_mul(fx_int(tall), t)) : tall;
    if (net && was.wifi)
        quad(3, net_slot(1 - pr_.head), kHeadNet - up, kHeadNet, kHeadEnd);
    if (is.wifi)
        quad(4, net_slot(pr_.head), kHeadEnd - up, kHeadNet, kHeadEnd);
}

void Style::paint_pull_head(Canvas& c) const
{
    const Roles& r = roles_;
    const uint32_t sub = pane_sub();
    if (!c.clip().intersect(kClockSlot).empty())
        draw_line(c, {Weight::StyleMedium, px_of(tok::rail_statusText)}, head_clock_, kClockSlot.x0,
                  kClockSlot.y0 + px_of(tok::rail_statusBaseline) - kHeadTop, sub, false);
    if (!c.clip().intersect(kMarkSlot).empty())
        paint_battery(c, kMarkSlot.x1, kMarkSlot.y0 - kHeadTop, head_battery_, head_power_, sub);
    for (int i = 0; i < 2; i++) {
        const PullHead& h = head_[i];
        auto pair = [&](Rect s, int base, const std::string& name, const std::string& value) {
            int w64 = value.empty() ? 0 : fonts_.width64(kHeadLine, value.c_str());
            draw_line(c, kHeadLine, fit(kHeadLine, name, kHeadW * 64 - (w64 ? w64 + kPullGap * 64 : 0)), s.x0, base,
                      r.light, false);
            if (w64)
                draw_line(c, kHeadLine, value, s.x1, base, sub, true);
        };
        if (Rect s = head_slot(i); !c.clip().intersect(s).empty()) {
            if (h.percent >= 0)
                draw_line(c, kHeadBig, std::to_string(std::min(h.percent, 100)) + "%", s.x0,
                          s.y0 + kHeadBigBase - kHeadTop, r.light, false);
            if (!h.out.empty())
                pair(s, s.y0 + kHeadOutBase - kHeadTop, h.out, h.codec);
        }
        if (Rect s = net_slot(i); h.wifi && !c.clip().intersect(s).empty()) {
            int w64 = fonts_.width64(kHeadLine, "Wi-Fi");
            pair(s, s.y0 + kHeadNetBase - kHeadNet, "Wi-Fi",
                 fit(kHeadLine, h.net, kHeadW * 64 - w64 - kPullGap * 64));
        }
    }
}

int Style::pull_ink(int foot, double q, int64_t now) const
{
    PullCard card = pull_card(now);
    double met = (double)(foot - card.from) / std::max(1, card.to - card.from);
    double from = card.on ? card.start + (card.stop - card.start) * glide_at(met, 0.1, 0.9) : 0;
    from = std::clamp(from, kPullNeed, 1 - kInkSpan);
    return (int)std::lround(256 * std::clamp((q - from) / kInkSpan, 0.0, 1.0));
}

void Style::pull_line_ops(Frame& f, uint16_t first, const PullLine& l, int e, double q, Rect words, int64_t now) const
{
    const Pl& p = pl_[kPlD];
    int page = ms_of(tok::rail_pageMs), settle = ms_of(tok::rail_settleMs), rx0 = px_of(tok::rail_x0);
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), y = pull_line_y(l, now);
    if (l.waits || l.cell < 0 || pr_.cell_ver[l.cell] > p.whole || now < l.in || l.out == PullLine::kStood)
        return;
    auto run = [&](int64_t at, int ms) { return (double)soft(std::clamp<int64_t>(now - at, 0, ms), ms) / kOne; };
    double away = 1 - run(l.in, page), slip = pull_slip(l, now);
    away = l.out >= 0 && !l.slid ? std::max(away, run(l.out, page)) : away;
    int a = pull_ink(y + kTextSlotH, q, now);
    if (away >= 1 || slip >= rx0 || a <= 0)
        return;
    bool row = l.text.kind != PullKind::Head && l.text.kind != PullKind::Foot;
    Rect view{e, row ? kMenuRow - kTextSlotDy : kScreen.y0, kScreen.x1,
              row && !l.fixed && !pr_.foot.empty() ? kMenuFootY : kCardFoot};
    auto part = [&](int id, int cell, int s0, int s1, double share, int w) {
        Rect s = text_slot(cell);
        Op o;
        o.kind = OpKind::Quad;
        o.id = (uint16_t)(first + id);
        o.layer = kStyD;
        o.version = p.ver;
        o.stand = p.stand();
        o.src = {s0, s.y0, s1, s.y1};
        o.a = a;
        if (share < 1 && e <= kScreen.x0 && slip <= 0) {
            o.xf = Xform::at(0, fx_int(y - s.y0));
            slant(f, o, Rect{s0, y, s1, y + kTextSlotH}.intersect(view), share, w);
            return;
        }
        int dx = e + (int)std::lround(slip + w * (1 - share));
        o.xf = Xform::at(fx_int(dx), fx_int(y - s.y0));
        o.clip = Rect{s0 + dx, y, s1 + dx, y + kTextSlotH}.intersect(view).intersect(words);
        if (Op* to = o.clip.empty() ? nullptr : f.add(OpKind::Quad, o.id))
            *to = o;
    };
    double own = l.state_w > 0 ? 1 - run(l.state_in, settle) : 0;
    int gap = px_of(tok::rail_focusX), at = x1 - l.state_w;
    bool alone = l.state_w > 0 && (own > 0 || l.was >= 0);
    part(l.cell, l.cell, x0, alone ? at - gap : x1, 1 - away, rx0);
    if (alone && now >= l.state_in && own < 1)
        part(kDevSlots + l.cell, l.cell, at, x1, away > 0 ? 1 - away : 1 - own, away > 0 ? rx0 : rx0 - at);
    if (l.was >= 0)
        if (double gone = run(l.was_out, settle); gone < 1)
            part(kDevSlots + l.was, l.was, x1 - l.was_w, x1, 1 - gone, rx0 - x1 + l.was_w);
}

void Style::pull_dev_ops(Frame& f, uint16_t first, double q, int bt, int64_t now) const
{
    const Pl& p = pl_[kPlD];
    if (!pr_.laid || !p.whole || bt < 0)
        return;
    int e = pull_edge(now), rx0 = px_of(tok::rail_x0), inset = px_of(tok::rail_focusInset);
    int pitch = px_of(tok::rail_textPitch);
    for (const PullLine& l : pr_.lines) {
        int y = pull_line_y(l, now);
        if (y + kTextSlotH <= kScreen.y0 || y >= kCardFoot)
            continue;
        Rect band;
        bool picked = pr_.pick >= 0 && now >= pr_.pick_at && l.key == pr_.pick_key && l.out != PullLine::kStood;
        int a = picked ? pull_ink(y + kTextSlotH, q, now) : 0;
        if (picked && a > 0) {
            int top = y - kTextSlotDy + inset, dx = e + (int)std::lround(pull_slip(l, now));
            band = Rect{pull_pick_left(now) + dx, top, rx0 + dx, top + pitch - 2 * inset};
            band = band.intersect({e, kMenuRow - kTextSlotDy, kScreen.x1, pull_foot_y()});
        }
        bool inked = !band.empty() && p.whole >= pr_.pick_ver;
        auto fill = [&] {
            if (Op* o = band.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + kListIds))) {
                o->src = band;
                o->wipe = true;
                o->rgb = roles_.key;
                o->a = a;
            }
        };
        if (!inked)
            fill();
        pull_line_ops(f, first, l, e, q, kScreen, now);
        if (!inked)
            continue;
        fill();
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kListIds + 1))) {
            int dx = e + (int)std::lround(pull_slip(l, now));
            o->layer = kStyD;
            o->version = p.ver;
            o->stand = p.stand();
            o->src = kPickSlot;
            o->xf = Xform::at(fx_int(dx), fx_int(y - kPickSlot.y0));
            o->a = a;
            o->clip = Rect{kScreen.x0, y, kScreen.x1, y + kTextSlotH}.intersect(band);
        }
    }
}

void Style::paint_pull_text(Canvas& c, Rect s, const PullText& t, uint32_t name, uint32_t state) const
{
    if (c.clip().intersect(s).empty())
        return;
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), base = s.y0 + kMenuBase;
    if (t.kind == PullKind::Head) {
        draw_line(c, kHeaderWord, fit(kHeaderWord, t.name, (x1 - x0) * 64), x0, base, name, false);
        return;
    }
    if (t.kind == PullKind::Small || t.kind == PullKind::Foot) {
        draw_line(c, kTextValue, fit(kTextValue, t.name, (x1 - x0) * 64), x0, base, state, false);
        return;
    }
    if (t.kind == PullKind::Both) {
        draw_line(c, kPullName, t.name, x0, base, name, false);
        draw_line(c, kPullName, t.state, kMenuNoX, base, name, false);
        return;
    }
    int w64 = draw_line(c, kTextValue, t.state, x1, base, state, true);
    draw_line(c, kPullName, fit(kPullName, t.name, (x1 - x0) * 64 - (w64 ? w64 + kPullGap * 64 : 0)), x0, base, name,
              false);
}

void Style::paint_pull_list(Canvas& c) const
{
    const Roles& r = roles_;
    for (int i = 0; i < kDevSlots; i++)
        if (pr_.cell_on[i])
            paint_pull_text(c, text_slot(i), pr_.cells[i], r.light, pane_sub());
    if (pr_.pick >= 0)
        paint_pull_text(c, kPickSlot, pr_.picked, r.on_key, r.on_key);
    else
        paint_mix(c);
}

void Style::pull_ops(Frame& f, uint16_t first, int64_t now, bool open) const
{
    const Roles& ro = roles_;
    int rx0 = px_of(tok::rail_x0), e = pull_edge(now), n = pshow_.n;
    if (e >= rx0)
        return;
    int ta0 = fonts_.ascent(kToastTitle.px), th = ta0 + fonts_.descent(kToastTitle.px);
    int aa0 = fonts_.ascent(kToastArtist.px), ah = aa0 + fonts_.descent(kToastArtist.px);
    int fms = ms_of(tok::rail_answerMs), rms = ms_of(tok::rail_answerMs), tall = px_of(tok::rail_menuTile);
    int bt = pull_bt();
    bool quits = pr_.ask && pr_.quit != -1;
    fx q = e < kPullX0 && !quits ? fx_div(fx_int(kPullX0 - e), fx_int(kPullX0)) : 0;
    auto to = [](int a, int b, fx t) { return fx_round(fx_lerp(fx_int(a), fx_int(b), t)); };
    if (Op* o = open ? nullptr : f.add(OpKind::Group, (uint16_t)(first + kOpPull)))
        o->clip = {e, kScreen.y0, q > 0 ? kScreen.x1 : rx0, kScreen.y1};
    pull_status_ops(f, first, e, now);
    if (Op* o = quits ? f.add(OpKind::Group, (uint16_t)(first + kDevIds)) : nullptr)
        o->clip = {e, kScreen.y0, rx0, kScreen.y1};
    if (pr_.ask)
        quest_ops(f, first, e, now);
    if (quits)
        f.add(OpKind::End, 0);
    if (pr_.ask && !quits) {
        f.add(OpKind::End, 0);
        return;
    }
    auto cell = [&](int id, Rect m, int x, int base, int cb, uint32_t rgb, int a, Rect clip, fx k = kOne) {
        Rect at{x, base - fx_round(fx_mul(fx_int(cb), k)), x + fx_round(fx_mul(fx_int(m.x1 - m.x0), k)),
                base + fx_round(fx_mul(fx_int(m.y1 - m.y0 - cb), k))};
        clip = clip.intersect(at);
        if (Op* o = m.empty() || a <= 0 || clip.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id))) {
            o->layer = kStyMark;
            o->version = mark_gen_;
            o->src = m;
            o->xf = Xform::at(fx_int(x) - fx_mul(k, fx_int(m.x0)), fx_int(base) - fx_mul(k, fx_int(cb + m.y0)));
            if (k != kOne) {
                o->xf.scale = k;
                o->sample = Sample::Linear;
            }
            o->rgb = rgb;
            o->a = a;
            o->clip = clip;
        }
    };
    auto state = [&](int id, PullWord w, int x, int base, uint32_t rgb, int a, Rect clip) {
        int ten = w.min / 10 - 10;
        std::string s = w.k == kPullMin ? std::to_string(w.min) : std::string();
        if (!s.empty() && ten >= 0 && ten < kPullTens) {
            cell(id++, pull_ten_[ten], x, base, pull_state_base_, rgb, a, clip);
            x += 2 * pull_dw64_;
            s.erase(0, 2);
        }
        for (char ch : s) {
            cell(id++, pull_digit_[ch - '0'], x, base, pull_state_base_, rgb, a, clip);
            x += pull_dw64_;
        }
        int step = (int)(std::find(kSpeedPct, kSpeedPct + kSpeedSteps, w.min) - kSpeedPct);
        cell(id, w.k != kPullSpeed ? pull_state_[w.k] : step < kSpeedSteps ? pull_speed_[step] : Rect{}, x, base,
             pull_state_base_, rgb, a, clip);
    };
    auto level = [&](int id, Rect r, uint32_t rgb, int fa, int a) {
        if (Op* o = r.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + id))) {
            o->src = r;
            o->rgb = rgb;
            o->a = fa * a / 256;
        }
    };
    auto filled = [&](int id, Rect r, Rect in, uint32_t ground, int a) {
        int over = ro.fill_a * a / 256, both = 256 - (256 - over) * (256 - a) / 256;
        uint32_t rgb = 0;
        for (int sh = 0; both > 0 && sh < 24; sh += 8) {
            int top = (int)(ro.fill >> sh & 255), under = (int)(ground >> sh & 255);
            rgb |= (uint32_t)((top * over + under * (both - over) + both / 2) / both) << sh;
        }
        level(id, {r.x0, r.y0, in.empty() ? r.x1 : in.x0, r.y1}, ground, 256, a);
        level(id + 1, in, rgb, both, 256);
    };
    Rect bar = pull_bar(), slot = slot_rows();
    int pitch = px_of(tok::rail_textPitch);
    fx pressed = menu_pressed(now), pos = menu_pos(now);
    double take = pull_take(now);
    for (int i = take >= 1 ? -1 : n - 1; i >= 0; i--) {
        fx d = std::abs(fx_int(i) - pos);
        int y = slot.y0 + fx_round(fx_mul(fx_int(pitch), fx_int(i) - pos)), off = pull_off(y, y + tall, now);
        if (fx_mul(tok::rail_menuFade, d) >= kOne || off >= kPullSpan)
            continue;
        int id = i * kTileIds, left = kPullX0 + kPullGap + off, x = kPullTextX + off;
        int alpha = std::max(0, fx_round(fx_mul(fx_int(256), kOne - fx_mul(tok::rail_menuFade, d))));
        if (double veil = mix_veil(y, now); veil > 0)
            alpha = (int)std::lround(alpha * (1 - veil));
        if (alpha <= 0)
            continue;
        fx lv = pull_level_at(i, now), pr = i == wh_.press && !wh_.play && !pr_.power ? pressed : 0;
        if (bed_tile(i))
            lv = fx_mul(lv, kOne - bed_drain(now));
        Rect t{left, y, rx0, y + tall}, in = t, out = t;
        in.x0 = std::min(rx0, left + kPullSpan - fx_round(fx_mul(fx_int(kPullSpan), lv)));
        out.x1 = in.x0;
        uint32_t ground = pr > 0 ? key_mix(ro.toast, ro.accent, pr) : ro.toast;
        filled(id, t, in, ground, alpha);
        int top = y + (tall - th - ah) / 2, wb = top + ta0, sb = top + th + aa0;
        fx part_a = fx_int(alpha) / 256;
        uint32_t shown = key_mix(ro.rail, ro.key, part_a);
        auto reads = [&](uint32_t rgb) { return key_contrast(key_mix(shown, rgb, part_a), shown); };
        bool dark = alpha >= 256 || reads(ro.on_key) >= reads(ro.light);
        auto lit_ink = [&](uint32_t faded) { return dark ? ro.on_key : faded; };
        const PullTile& run = pr_.tiles[i];
        PullWord is = tile_shown(i, now);
        bool rolls = runs(run.at, now, rms) && !tile_counts(i, now);
        int step = rolls ? to(0, ah, curve(Curve::Roll, fx_div(fx_int((int)(now - run.at)), fx_int(rms)))) : ah;
        for (int ink = 0; ink < 2; ink++) {
            Rect clip = ink ? in : out, line = clip.intersect({left, top + th, rx0, top + th + ah});
            uint32_t wc = ink ? lit_ink(ro.light) : key_ink(ro.light, ro.on_accent, pr, ground);
            uint32_t to_sub = wc == ro.light ? ro.light : ro.on_accent;
            uint32_t sc = ink ? wc : key_ink(toast_sub(), to_sub, pr, ground);
            int at = id + 2 + ink * kInkIds;
            Rect m = pull_name(pshow_.row[i]);
            cell(at, m, x, wb, pull_word_base_, wc, alpha, clip);
            if (rolls)
                state(at + 1, run.was, x, sb - run.up * step, sc, alpha, line);
            state(at + 1 + kStateIds, is, x, sb + run.up * (ah - step), sc, alpha, line);
        }
    }
    if (q > 0 && bt >= 0)
        pull_dev_ops(f, first, q / (double)kOne, bt, now);
    if (double reach = (double)power_reach(now) / kOne; reach > 0) {
        board::Span key = board::kPowerSpan;
        int mid = (key.top + key.bottom) / 2;
        double give = pull_give(pr_.power ? pr_.swap : -1, now);
        double gone = !quits || !pr_.power || pr_.quit < 0
                          ? 0
                          : (double)soft(std::clamp<int64_t>(now - pr_.quit, 0, kPullTake), kPullTake) / kOne;
        double part = pr_.power ? 1 - take : reach * pull_share(key.top, key.bottom, now);
        if (int off = (int)std::lround(kPullSpan * (1 - part)); off < kPullSpan) {
            Rect t{kPullX0 + kPullGap + off, key.top, rx0, key.bottom}, in = t, out = t;
            int lit = fx_round(fx_mul(fx_int(kPullSpan), power_level(now))), wb = (key.top + key.bottom - th) / 2 + ta0;
            in.x0 = pr_.power ? t.x0 : std::min(rx0, t.x0 + kPullSpan - lit);
            out.x1 = in.x0;
            level(kPowerIds, out, ro.toast, 256, 256);
            level(kPowerIds + 1, in, ro.key, 256, 256);
            for (int ink = 0; ink < 2; ink++)
                cell(kPowerIds + 2 + ink, power_word_[kPowerRows], kPullTextX + off, wb, pull_word_base_,
                     ink ? ro.on_key : ro.light, 256, ink ? in : out);
        }
        for (int i = pr_.power ? wh_.rows.n - 1 : -1; i >= 0; i--) {
            fx d = tile_d(i, now), pr = i == wh_.press && !wh_.play ? pressed : 0;
            int alpha = std::max(0, fx_round(fx_mul(fx_int(256), kOne - fx_mul(tok::rail_menuFade, std::abs(d)))));
            int id = kPowerIds + 4 + 2 * i, y = slot.y0 + fx_round(fx_mul(fx_int(pitch), d));
            double p = pull_pow(y, y + tall, mid);
            double share = std::min({std::pow(give, p), pull_share(y, y + tall, now), 1 - std::pow(gone, p)});
            int off = (int)std::lround(kPullSpan * (1 - share));
            if (alpha <= 0 || off >= kPullSpan)
                continue;
            Rect t{kPullX0 + kPullGap + off, y, rx0, y + tall};
            uint32_t ground = pr > 0 ? key_mix(ro.toast, ro.accent, pr) : ro.toast;
            level(id, t, ground, 256, alpha);
            cell(id + 1, power_word_[(int)pshow_.power[i]], kPullTextX + off, y + (tall - th) / 2 + ta0,
                 pull_word_base_, key_ink(ro.light, ro.on_accent, pr, ground), alpha, t);
        }
    }
    if (mx_.bar[0].on || mix_runs(now)) {
        for (int i = 0; i < 2; i++) {
            Rect r = mix_rows(i);
            int off = mix_off(mx_.bar[i], r, now), id = kMixIds + i * kMixBar, x = kPullTextX + off;
            if (off >= kPullSpan)
                continue;
            r.x0 = kPullX0 + kPullGap + off;
            int lit = std::min(rx0, r.x0 + kPullSpan - mix_level(i, now));
            Rect fill{lit, r.y0, rx0, r.y1}, clear{r.x0, r.y0, lit, r.y1};
            filled(id, r, fill, ro.toast, 256);
            int top = r.y0 + (r.y1 - r.y0 - th - ah) / 2, sb = top + th + aa0;
            std::string s = std::to_string(std::clamp(mx_.pct[i], 0, 100));
            for (int ink = 0; ink < 2; ink++) {
                int at = id + 2 + ink * kMixInk, dx = x;
                Rect clip = ink ? fill : clear, line = clip.intersect({r.x0, top + th, rx0, top + th + ah});
                if (i)
                    cell(at, pull_music_, x, top + ta0, pull_word_base_, ink ? ro.on_key : ro.light, 256, clip);
                else
                    mix_word(f, (uint16_t)(first + at), ink, x, top, th, clip);
                for (char ch : s) {
                    cell(++at, pull_digit_[ch - '0'], dx, sb, pull_state_base_, ink ? ro.on_key : toast_sub(), 256,
                         line);
                    dx += pull_dw64_;
                }
                cell(++at, pull_per_, dx, sb, pull_state_base_, ink ? ro.on_key : toast_sub(), 256, line);
            }
        }
        Rect r = mix_rows(1);
        if (int off = mix_off(mx_.hint, r, now); off < kPullSpan)
            mix_word(f, (uint16_t)(first + kMixIds + 2 * kMixBar), 2, kPullTextX + off, r.y0, ah,
                     {std::max(e, kScreen.x0), r.y0, rx0, r.y1});
    }
    int moved = pull_off(bar.y0, bar.y1, now), tx = kPullTextX + moved;
    Rect b = moved < kPullSpan ? Rect{kPullX0 + kPullGap + moved, bar.y0, rx0, bar.y1} : Rect{};
    if (b.empty() || pshow_.bright < 0) {
        f.add(OpKind::End, 0);
        return;
    }
    int full = kPullSpan * pshow_.bright / 100;
    int lw = runs(pr_.lv_at, now, fms) ? pull_ease(pr_.lv_from, full, now - pr_.lv_at, fms, Curve::Level) : full;
    int lit = std::min(rx0, b.x0 + kPullSpan - lw);
    Rect fill{lit, b.y0, rx0, b.y1}, clear{b.x0, b.y0, lit, b.y1};
    filled(kBarIds, b, fill, ro.toast, 256);
    int top = b.y0 + (b.y1 - b.y0 - th - ah) / 2, wb = top + ta0, sb = top + th + aa0;
    Rect line{b.x0, top + th, b.x1, top + th + ah};
    auto pct = [&](int v) {
        for (int j = 0; j < pull_npct_; j++)
            if (pull_pct_v_[j] == v)
                return pull_pct_[j];
        return Rect{};
    };
    auto text = [&](int id, uint32_t wrgb, uint32_t srgb, Rect clip) {
        cell(id, pull_word_[kPullBright], tx, wb, pull_word_base_, wrgb, 256, clip);
        Rect sline = line.intersect(clip);
        if (runs(pr_.roll_at, now, rms) && pr_.roll_from >= 0) {
            int step = fx_round(fx_mul(fx_int(ah), curve(Curve::Roll, fx_div(fx_int((int)(now - pr_.roll_at)),
                                                                               fx_int(rms)))));
            cell(id + 1, pct(pr_.roll_from), tx, sb - pr_.roll_up * step, pull_state_base_, srgb, 256, sline);
            cell(id + 2, pct(pshow_.bright), tx, sb + pr_.roll_up * (ah - step), pull_state_base_, srgb, 256,
                 sline);
        } else {
            cell(id + 1, pct(pshow_.bright), tx, sb, pull_state_base_, srgb, 256, sline);
        }
    };
    text(kBarIds + 2, ro.light, toast_sub(), clear);
    text(kBarIds + 5, ro.on_key, ro.on_key, fill);
    f.add(OpKind::End, 0);
}

int Style::swipe_lines(int side, Rect band, Rect* out, int* inks) const
{
    const Side& sd = sides_[side];
    int n = 0, row = -1, x1 = px_of(tok::rail_contentX1);
    auto add = [&](Rect r, int ink = kScreen.x1) {
        if (n >= kSwipeLines || r.empty() || r.y0 >= band.y1 || r.y1 <= band.y0)
            return;
        if (inks)
            inks[n] = std::min(r.x1, ink);
        out[n++] = r;
    };
    Rect b[kSetBoxes];
    int ends[kSetBoxes] = {};
    auto wide = [&](const TextStyle& st, const std::string& s) { return (fonts_.width64(st, s.c_str()) + 63) / 64; };
    auto held = [](Rect r, int end) {
        r.x1 = std::min(r.x1, end);
        return r;
    };
    if (sd.screen == (int)Screen::Np) {
        const Slot& sl = slots_[line_slot_];
        for (int i = 0, k = track_boxes(sl, true, b, row, ends); i < k; i++)
            add(held(b[i], ends[i]));
        for (int k = 0; k < std::min(set_rows(sl.now), kNextRest); k++) {
            next_parts(sl, k, next_row(k).y0, b);
            if (row_song(sl.now, k)) {
                b[1] = held(b[1], b[1].x0 + wide(kNextTitle, sl.now.ahead[k].title));
                b[2] = held(b[2], b[2].x0 + wide(kNextSub, sl.now.ahead[k].artist));
            }
            for (int i = 1; i < 4; i++)
                add(b[i]);
        }
        return n;
    }
    if (lyric_side(sd)) {
        LyrAt at[kLyrSeen];
        int x0 = px_of(tok::rail_homeTextX), w = (times_w64(lyric_time()) + 63) / 64;
        for (int i = 0, k = track_boxes(slots_[line_slot_], false, b, row, ends); i < k; i++)
            if (i != row)
                add(held(b[i], ends[i]));
        add(line_box(x0, x0 + w, kLyrTimeBase, px_of(tok::rail_homeTime), 0));
        for (int i = 0, k = lyric_seen(frame_now_, at, kLyrSeen); i < k; i++) {
            const LyrRow& w = lyr_.text[at[i].text].lines[(size_t)at[i].line].rows[(size_t)at[i].row];
            add({w.x, at[i].y - w.low, w.x + w.w, at[i].y + kTRowH});
        }
        return n;
    }
    if (sd.screen == (int)Screen::Home) {
        for (int i = 0, k = track_boxes(slots_[hero_src().slot], false, b, row, ends); i < k; i++)
            add(home_drawn(sd, held(b[i], ends[i])));
        for (int i = 0, k = home_boxes(b, ends); i < k; i++)
            add(home_drawn(sd, held(b[i], ends[i])));
        return n;
    }
    if (cols_side(sd)) {
        int s = col_scroll(sd, frame_now_);
        for (int i = 0; i < (int)cols_.cols.size(); i++) {
            Rect r = col_rect(sd, i);
            int y = px_of(tok::rail_eqY1) - s;
            add({r.x0, y, r.x1, y + fonts_.ascent(kEqFreq.px) + fonts_.descent(kEqFreq.px)}, r.x0);
        }
    }
    if (!stacks(sd))
        return n;
    bool art = art_list(sd);
    Item it;
    for (int i = 0, k = page_boxes(sd, b, ends), dy = artist_side(sd) ? face_dy(sd) : 0; i < k; i++)
        add({b[i].x0, b[i].y0 + dy, b[i].x1, b[i].y1 + dy}, ends[i]);
    if (search_side(sd)) {
        bool typed = sd.find && !sd.find->text.empty();
        int most = find_text_x1(sd), x0 = px_of(tok::rail_contentX0);
        add(find_ink(sd), std::min(most, x0 + wide(kFindText, typed ? sd.find->text : std::string(kWordFind))));
    }
    add(header_box(sd));
    add(count_box(sd));
    add(empty_box(sd));
    bool queue = queue_list(sd);
    int shift = art ? art_dy(sd) - kArtSlotDy : 0;
    for (int k = first_row(sd); k < rows_shown(sd); k++) {
        art = cover_row(sd, k);
        int base = px_of(art ? tok::rail_artTitleBaseline : tok::rail_textBaseline) + shift;
        int top = top_of(sd, k) + (tight_row(sd, k) ? kFactDy - kTextSlotDy : 0);
        if (top >= band.y1 || top_of(sd, k + 1) <= band.y0 || !list_item(sd, k, it))
            continue;
        top += part_of(sd, k) == SetRow::Tail ? kTwoDy - kTextSlotDy : 0;
        const std::string& value = it.tracked || queue ? it.time : it.value;
        int vw = queue ? (queue_w64(it) + 63) / 64 : art || value.empty() ? 0 : wide(kTextValue, value);
        RowFit rf = row_fit(sd, it, vw * 64);
        int x0 = it.tracked ? px_of(tok::rail_contentX0) : rf.x, text = rf.x + wide(rf.title, rf.line);
        if (head_row(sd, k)) {
            int low = top + px_of(tok::rail_recentLabelDrop), px = px_of(tok::rail_textValue);
            add(line_box(x0, text, low, px, 0));
            add(vw ? line_box(x1 - vw, x1, low, px, 0) : Rect{});
            continue;
        }
        const SetRow* q = set_row(sd, k);
        int end = q ? std::min(x1, px_of(tok::rail_x0) - set_len(*q, frame_now_, kOne, 256)) : x1;
        add(line_box(x0, std::min(text, end), top + base, px_of(art ? tok::rail_artTitle : tok::rail_textTitle), 0));
        if (art)
            add(line_box(rf.x, rf.x + wide(rf.sub, rf.sub_line), top + shift + px_of(tok::rail_artSubBaseline),
                         px_of(tok::rail_artSub), 0));
        if (!it.pair.empty())
            add(line_box(kMenuNoX, kMenuNoX + wide(rf.title, it.pair), top + base, px_of(tok::rail_textTitle), 0));
        if (vw)
            add(line_box(x1 - vw, end, top + base, px_of(tok::rail_textValue), 0));
    }
    return n;
}

Style::Tilt Style::tilt_of(int d, int w)
{
    int wide = std::max(w - d, fx_round(fx_mul(fx_int(w), kTiltRest)));
    double lo = 0, hi = M_PI / 4;
    for (int i = 0; i < 24; i++) {
        double a = (lo + hi) / 2;
        (w * std::cos(a) * kTiltEye / (kTiltEye + w * std::sin(a)) > wide ? lo : hi) = a;
    }
    if (w - d >= wide)
        return {lo, 0};
    double left = std::max(w - d, 0);
    return {lo, w - left * kTiltEye / (kTiltEye * std::cos(lo) - left * std::sin(lo))};
}

bool Style::trim_src(Op& o, Rect r, int dx)
{
    double z = o.xf.scale;
    fx x = o.xf.x - fx_int(dx), y = o.xf.y;
    auto lo = [z](int v, fx at) { return (int)std::floor((fx_int(v) - at) / z + 1e-3); };
    auto hi = [z](int v, fx at) { return (int)std::ceil((fx_int(v) - at) / z - 1e-3); };
    o.src = Rect{lo(r.x0, x), lo(r.y0, y), hi(r.x1, x), hi(r.y1, y)}.intersect(o.src);
    return !o.src.empty();
}

void Style::slant(Frame& f, Op o, Rect r, double share, int w) const
{
    int d = (int)std::lround(w * (1 - share)), rail = px_of(tok::rail_x0);
    if (r.empty() || d >= w)
        return;
    if (d <= 0) {
        o.clip = r;
        if (Op* p = f.add(OpKind::Quad, o.id))
            *p = o;
        return;
    }
    Tilt t = tilt_of(d, w);
    if (rail - r.x0 > t.slide && trim_src(o, r, 0))
        tilt_quad(f, o, t, true,
                  {kScreen.x0, std::min(r.y0, px_of(tok::rail_statusH)), px_of(tok::rail_x0), kScreen.y1});
}

double Style::pull_pow(int y0, int y1, int line)
{
    return 1 + (double)std::max({0, y0 - line, line - y1}) / px_of(tok::rail_bandH);
}

double Style::pull_take(int64_t now) const
{
    int64_t at = pr_.power ? pr_.swap : pr_.ask && pr_.quit != -1 ? pr_.quit : -2;
    if (at < 0)
        return pr_.power ? 1 : 0;
    return (double)soft(std::clamp<int64_t>(now - at, 0, kPullTake), kPullTake) / kOne;
}

double Style::pull_give(int64_t from, int64_t now) const
{
    return from < 0 ? 1 : (double)soft(std::clamp<int64_t>(now - from - kPullTake, 0, kPullGive), kPullGive) / kOne;
}

double Style::pull_share(int y0, int y1, int64_t now) const
{
    int e = pull_edge(now);
    double q = (double)(kPullX0 - e) / kPullX0, p = pull_pow(y0, y1, pr_.line);
    double u = std::clamp((double)(px_of(tok::rail_x0) - kPullGap - e) / kPullSpan, 0.0, 1.0);
    return q > 0 && !pr_.ask ? 1 - std::pow(std::min(1.0, q / kPullNeed), std::min(p, 1.5))
                             : std::pow(u, std::min(p, 2.5));
}

int Style::pull_off(int y0, int y1, int64_t now) const
{
    double share = pull_share(y0, y1, now), take = pull_take(now);
    int mid = (board::kPowerSpan.top + board::kPowerSpan.bottom) / 2;
    if (take > 0)
        share = std::min(share, 1 - std::pow(take, pull_pow(y0, y1, mid)));
    return (int)std::lround(kPullSpan * (1 - share));
}

int64_t Style::mix_end(const MixPart& p) { return p.at + (p.on ? kPullGive : kPullTake); }

double Style::mix_share(const MixPart& p, int64_t now) const
{
    if (p.at < 0)
        return p.on;
    int ms = (int)(mix_end(p) - p.at);
    double t = (double)soft(std::clamp<int64_t>(now - p.at, 0, ms), ms) / kOne;
    return p.from + (p.on - p.from) * t;
}

Rect Style::mix_rows(int i) const
{
    Rect r = pull_bar();
    int dy = (i + 1) * px_of(tok::rail_textPitch);
    return {r.x0, r.y0 + dy, r.x1, r.y1 + dy};
}

bool Style::mix_clear() const
{
    Rect r = mix_rows(1);
    return (pr_.charge < 0 && !pr_.power) || r.y0 >= board::kPowerSpan.bottom || r.y1 <= board::kPowerSpan.top;
}

int Style::mix_off(const MixPart& p, Rect rows, int64_t now) const
{
    return std::max(pull_off(rows.y0, rows.y1, now), (int)std::lround(kPullSpan * (1 - mix_share(p, now))));
}

int Style::mix_level(int i, int64_t now) const
{
    int ms = ms_of(tok::rail_answerMs), full = kPullSpan * std::clamp(mx_.pct[i], 0, 100) / 100;
    return runs(mx_.lv_at[i], now, ms) ? pull_ease(mx_.lv_from[i], full, now - mx_.lv_at[i], ms, Curve::Level) : full;
}

double Style::mix_veil(int y, int64_t now) const
{
    if (!mx_.bar[0].on && !mix_runs(now))
        return 0;
    Rect r = mix_rows(1);
    int over = std::clamp(r.y1 + kPullGap - y, 0, r.y1 - r.y0);
    int off = std::min(mix_off(mx_.bar[1], r, now), mix_off(mx_.hint, r, now));
    return (double)over / (r.y1 - r.y0) * std::max(0, kPullSpan - off) / kPullSpan;
}

int Style::mix_at(int y) const
{
    for (int i = 0; i < 2; i++)
        if (Rect r = mix_rows(i); mx_.bar[i].on && y >= r.y0 && y < r.y1)
            return i;
    return -1;
}

bool Style::mix_runs(int64_t now) const
{
    auto turns = [&](const MixPart& p) { return p.at >= 0 && now < mix_end(p); };
    int ms = ms_of(tok::rail_answerMs);
    return turns(mx_.bar[0]) || turns(mx_.bar[1]) || turns(mx_.hint) || runs(mx_.lv_at[0], now, ms) ||
           runs(mx_.lv_at[1], now, ms);
}

void Style::mix_words()
{
    mx_.name = pull_.mix.name;
    mx_.ver = pl_[kPlD].ver;
}

bool Style::mix_worded() const
{
    return !lk_.on && mx_.ver && pl_[kPlD].whole >= mx_.ver && mx_.name == pull_.mix.name;
}

void Style::mix_begin()
{
    const PullMix& m = pull_.mix;
    bool phone = m.phone && mix_worded(), low = phone && mix_clear();
    mx_.bar[0] = {phone, 0, -1};
    mx_.bar[1] = {low && m.music, 0, -1};
    mx_.hint = {low && m.hint && !m.music, 0, -1};
    for (int i = 0; i < 2; i++) {
        mx_.pct[i] = m.pct[i];
        mx_.lv_at[i] = -1;
    }
}

void Style::mix_step(int64_t now)
{
    if (!pr_.laid)
        return;
    const PullMix& m = pull_.mix;
    bool hidden = !mx_.bar[0].on && mix_share(mx_.bar[0], now) <= 0;
    bool owed = m.phone && !lk_.on && !pr_.ask && pr_.pick < 0 && (!mx_.ver || mx_.name != m.name);
    if (owed && (hidden || pull_rest(now))) {
        bump(pl_[kPlD], kPickSlot);
        mix_words();
        seq_++;
    }
    auto turn = [&](MixPart& p, bool on, int late) {
        if (p.on == on)
            return;
        p = {on, mix_share(p, now), now + late};
        seq_++;
    };
    bool mixed = mx_.bar[1].on, phone = m.phone && (mx_.bar[0].on || mix_worded());
    bool low = phone && mix_clear(), music = low && m.music;
    int hinted = mix_share(mx_.hint, now) > 0 ? kPullTake : 0, sung = mix_share(mx_.bar[1], now) > 0 ? kPullTake : 0;
    turn(mx_.bar[0], phone, 0);
    turn(mx_.bar[1], music, music ? hinted : 0);
    turn(mx_.hint, low && m.hint && !m.music, low && !m.music ? sung : 0);
    for (int i = 0; i < 2; i++) {
        if (!mx_.bar[i].on || mx_.pct[i] == m.pct[i])
            continue;
        bool fresh = i && !mixed;
        mx_.lv_from[i] = mix_level(i, now);
        mx_.lv_at[i] = fresh ? -1 : now;
        mx_.pct[i] = m.pct[i];
        seq_++;
    }
    if (pr_.touch == kTouchBar && pr_.mix >= 0 && ((mixed && !music) || !mx_.bar[pr_.mix].on)) {
        pr_.touch = kTouchDone;
        pr_.last = now;
        log_info("funeos: style pull level %d let go at %lld\n", pr_.mix, (long long)now);
    }
    for (MixPart* p : {&mx_.bar[0], &mx_.bar[1], &mx_.hint})
        if (p->at >= 0 && now >= mix_end(*p)) {
            p->at = -1;
            seq_++;
        }
}

void Style::mix_word(Frame& f, uint16_t id, int part, int x, int y, int h, Rect clip) const
{
    const Pl& p = pl_[kPlD];
    Rect src{part * kMixX, kPickSlot.y0, part * kMixX + kHeadW, kPickSlot.y0 + h};
    clip = clip.intersect({x, y, x + kHeadW, y + h});
    bool there = pr_.laid && mx_.ver && p.whole >= mx_.ver && pr_.pick < 0;
    Op* o = there && !clip.empty() ? f.add(OpKind::Quad, id) : nullptr;
    if (!o)
        return;
    o->layer = kStyD;
    o->version = p.ver;
    o->stand = p.stand();
    o->src = src;
    o->xf = Xform::at(fx_int(x - src.x0), fx_int(y - src.y0));
    o->clip = clip;
}

void Style::paint_mix(Canvas& c) const
{
    if (mx_.name.empty() || c.clip().intersect(kPickSlot).empty())
        return;
    std::string name = fit(kToastTitle, mx_.name, kHeadW * 64);
    int base = kPickSlot.y0 + fonts_.ascent(kToastTitle.px);
    draw_line(c, kToastTitle, name, 0, base, roles_.light, false);
    draw_line(c, kToastTitle, name, kMixX, base, roles_.on_key, false);
    draw_line(c, kHeadLine, kMixHint, 2 * kMixX, kPickSlot.y0 + fonts_.ascent(kHeadLine.px), pane_sub(), false);
}

void Style::pull_line(int y, int64_t now)
{
    int e = pull_edge(now);
    if (e == px_of(tok::rail_x0) || e == kPullX0 || e == kScreen.x0)
        pr_.line = y;
}

void Style::tilt_quad(Frame& f, Op o, const Tilt& t, bool tone, Rect cut) const
{
    int dark = tone ? 256 - (int)std::lround(256 * kTiltTone * std::sin(t.lean)) : 256;
    fx k = o.xf.scale;
    o.xf.x += (fx)std::lround(t.slide * kOne);
    o.xf.hinge = fx_round(fx_div(fx_int(cut.x1) - o.xf.x, k));
    o.xf.eye = fx_round(fx_div(fx_int(kPortraitH / 2) - o.xf.y, k));
    o.xf.d = fx_round(fx_div(fx_int(kTiltEye), k));
    o.xf.angle = -(fx)std::lround(t.lean * 180 / M_PI * kOne);
    o.sample = Sample::Linear;
    o.clip = cut;
    if (o.layer == kStyMark) {
        uint32_t out = 0;
        for (int s = 0; s < 24; s += 8)
            out |= ((o.rgb >> s & 255) * (uint32_t)dark / 256) << s;
        o.rgb = out;
    } else if (o.layer == kStyArt || o.layer == kStyP0 || o.layer == kStyP0 + 1) {
        o.gain = o.gain * dark / 256;
    } else {
        o.a = o.a * dark / 256;
    }
    if (o.blend == Blend::Ground)
        o.blend = Blend::Over;
    if (Op* p = f.add(OpKind::Quad, o.id))
        *p = o;
}

void Style::tilt_fill(Frame& f, const Op& o, Rect r, const Tilt& t, bool tone, Rect cut) const
{
    struct Cut {
        double off = 1e9, k = 1;
        int w = 1, h = 1;
    };
    auto cut_of = [](int w, int h) {
        constexpr int kW = kSolid.x1 - kSolid.x0, kH = kSolid.y1 - kSolid.y0;
        Cut best;
        auto put = [&](double k) {
            int pw = std::clamp((int)std::lround(w / k), 1, kW), ph = std::clamp((int)std::lround(h / k), 1, kH);
            double off = std::max(std::abs(pw * k - w), std::abs(ph * k - h));
            if (off < best.off - 1e-6)
                best = {off, k, pw, ph};
        };
        for (int n = kH; n > 0; n--)
            put((double)h / n);
        for (int n = kW; n > 0; n--)
            put((double)w / n);
        return best;
    };
    int w = r.x1 - r.x0, h = r.y1 - r.y0, n = 1;
    bool wide = w >= h;
    double most = std::min<double>(kTiltOff, std::min(w, h) / 4.0);
    Cut c = cut_of(w, h);
    while (c.off > most && n < 4) {
        n++;
        c = wide ? cut_of(w / n + kTiltOff, h) : cut_of(w, h / n + kTiltOff);
    }
    fx k = (fx)std::lround(c.k * kOne);
    double dw = w - c.w * c.k, dh = h - c.h * c.k;
    for (int i = 0; i < n; i++) {
        Op q = o;
        double x = n > 1 && wide ? dw * i / (n - 1) : r.x1 >= cut.x1 ? dw : dw / 2;
        double y = n > 1 && !wide ? dh * i / (n - 1) : dh / 2;
        q.kind = OpKind::Quad;
        q.layer = kStyMark;
        q.version = mark_gen_;
        q.stand = 0;
        q.src = {kSolid.x0, kSolid.y0, kSolid.x0 + c.w, kSolid.y0 + c.h};
        q.xf = Xform::at((fx)std::lround((r.x0 + x - kSolid.x0 * c.k) * kOne),
                         (fx)std::lround((r.y0 + y - kSolid.y0 * c.k) * kOne));
        q.xf.scale = k;
        tilt_quad(f, q, t, tone, cut);
    }
}

fx Style::come_v(int64_t now) const
{
    int ms = ms_of(tok::rail_pageMs);
    return soft(std::clamp<int64_t>(now - move_.at, 0, ms), ms);
}

int Style::lay_rows(int side, PushRow* out) const
{
    const Side& sd = sides_[side];
    int n = 0, from = px_of(tok::rail_statusH), gap = (px_of(tok::rail_recentPitch) - kRecentSide) / 2;
    int drop = px_of(tok::rail_recentDrop), art_h = px_of(tok::rail_artCoverTop);
    auto row = [&](int to, Rect ink, bool hard = false, int item = -1) {
        if (n == kPushRows || to <= from || from >= kScreen.y1)
            return;
        PushRow& r = out[n++];
        r = PushRow{};
        r.b0 = from;
        r.b1 = from = to;
        int low = std::min(r.b1, kScreen.y1);
        r.y0 = std::clamp(ink.empty() ? r.b0 : ink.y0, r.b0, low);
        r.y1 = std::clamp(ink.empty() ? low : ink.y1, r.y0, low);
        r.hard = hard;
        r.item = item;
    };
    auto high = [](Rect r, int up) { return r.empty() ? r : Rect{r.x0, r.y0 - up, r.x1, r.y1}; };
    auto np = [&](int dy) {
        Rect art = np_art();
        for (int k = 0; k < kRecentCells && nine_on() && !nine_rect(art, 1).empty(); k += kRecentAcross) {
            Rect r = nine_rect(art, k);
            row(k + kRecentAcross < kRecentCells ? r.y1 + gap + dy : kNpLinesTop + dy,
                {r.x0, r.y0 + dy, r.x1, r.y1 + dy});
        }
        row(kNpLinesTop + dy, {art.x0, art.y0 + dy, art.x1, art.y1 + dy});
        row(kNextTop + dy, line_box(0, 1, px_of(tok::rail_npTitleBaseline) + dy, kNpTitle.px, 0)
                               .unite(line_box(0, 1, px_of(tok::rail_npAlbumBaseline) + dy, kNpAlbum.px, 0)));
    };
    bool album = hero_side(sd);
    if (sd.screen == (int)Screen::Home) {
        int edge = home_edge(sd), base = px_of(tok::rail_homeLabelBaseline);
        row(home_item(0, edge), home_drawn(sd, hero_art()));
        for (int i = 0; i < home_rows(); i++)
            row(home_item(i + 1, edge), line_box(0, 1, home_item(i, edge) + base, kHomeLabel.px, 0));
        for (bool pin : {true, false})
            for (int k = 0; k < cover_rows(covers(pin)); k++) {
                Rect r = home_drawn(sd, cover_art(pin, k * kRecentAcross));
                row(r.empty() ? from : r.y1 + gap, high(r, k ? 0 : drop));
            }
    } else if (lyric_side(sd)) {
        LyrAt at[kLyrSeen];
        row(px_of(tok::rail_homeItemsTop), hero_art());
        for (int i = 0, k = 0, m = lyric_seen(frame_now_, at, kLyrSeen); i < m; i = k) {
            for (k = i + 1; k < m && at[k].line == at[i].line && at[k].text == at[i].text;)
                k++;
            row(k < m ? lyric_top(at[k]) : kScreen.y1, {0, lyric_top(at[i]), 1, at[k - 1].y + kTRowH});
        }
    } else if (sd.screen == (int)Screen::Np) {
        np(np_dy(side, frame_now_));
        for (int k = 0; k < kNextRest; k++) {
            Rect r = next_row(k);
            int y = r.y0 + fold_dy(side, k, frame_now_), next = r.y1 + fold_dy(side, k + 1, frame_now_);
            row(next, {r.x0, y + art_h, r.x1, y + art_h + kNextSide});
        }
    } else if (fed(sd)) {
        const BandRows& b = bands_of_[side];
        if (read_side(sd))
            row(px_of(tok::rail_textTop), header_box(sd).unite(count_box(sd)));
        for (int k = 0; b.page == sd.page && b.ver == pl_[side].ver && k < b.n; k++)
            row(b.band[k].y1, b.band[k], true);
        row(kScreen.y1, {}, true);
    } else {
        if (face_side(sd) && !sd.face_low) {
            int dy = face_dy(sd);
            row(kNpLinesTop + dy, face_box(sd));
            Rect name = line_box(0, 1, px_of(tok::rail_npTitleBaseline) + dy, kNpTitle.px, 0);
            row(face_end(sd) + dy,
                name.unite(line_box(0, 1, px_of(tok::rail_npArtistBaseline) + dy, kTextValue.px, 0)));
        } else if (album || face_side(sd)) {
            int dy = album ? 0 : face_dy(sd);
            Rect r = hero_art();
            row(album ? hero_end(sd) : face_end(sd) + dy, {r.x0, r.y0 + dy, r.x1, r.y1 + dy});
        } else {
            row(std::min(list_top(sd), px_of(tok::rail_textTop)), header_box(sd).unite(count_box(sd)));
        }
        if (cols_side(sd)) {
            int dy = col_scroll(sd, frame_now_);
            if (curve_.on)
                row((kCurveEnd + kCurveTileY) / 2 - dy, {0, kCurveTop - dy, 1, kCurveEnd - dy}, true);
            int y0 = curve_.on ? kCurveTileY : px_of(tok::rail_eqY0);
            row(cols_foot() - dy, {0, y0 - dy, 1, cols_foot() - dy}, true);
        }
        for (int i = 0; dev_side(sd) && i < (int)devs_.size(); i++) {
            Rect r = dev_box(sd, i, frame_now_);
            row(r.y1 + kDevGap / 2, r, true);
        }
        for (int k = 0; dev_side(sd) && k < kDevSubs; k++)
            if (Rect r = dev_sub_box(sd, k, frame_now_); r.y1 > r.y0)
                row(r.y1, r, true);
        for (size_t i = 0; sign_page(sd) && sd.sign && i < sign_steps(sd).size(); i++) {
            Rect r = line_box(0, 1, sign_base((int)i), kSignStep.px, px_of(tok::rail_homeSubLine));
            row(r.y1, r);
        }
        if (search_side(sd))
            row(list_top(sd), find_ink(sd));
        if (ctl_h(sd))
            row(ctl_top(sd) + kCtlH, square(0, ctl_top(sd) + (kCtlH - kCtlSide) / 2, kCtlSide));
        int end = art_list(sd) || text_list(sd) ? rows_shown(sd) : 0, foot = pins(sd) ? notes_y1(sd) : find_foot(sd);
        for (int k = first_row(sd); k < end; k++) {
            if (part_of(sd, k) == SetRow::Tail)
                continue;
            int y = top_of(sd, k) + fold_dy(side, k, frame_now_), next = top_of(sd, row_next(sd, k));
            next += row_next(sd, k) < end ? fold_dy(side, row_next(sd, k), frame_now_) : 0;
            int in = tight_row(sd, k) ? kFactDy - kTextSlotDy : 0;
            Rect r = line_box(0, 1, y + in + px_of(tok::rail_textBaseline), px_of(tok::rail_textTitle), 0);
            if (find_head(sd, k))
                r = line_box(0, 1, y + px_of(tok::rail_recentLabelDrop), px_of(tok::rail_textValue), 0);
            if (pick_side(sd))
                r = pick_rect(sd, k * kPickAcross);
            else if (cover_row(sd, k))
                r = {0, y + art_h, 1, y + art_h + kRowSide};
            row(std::min(next, foot), r, false, k);
        }
        for (int k = list_size(sd) - pins(sd); pins(sd) && k < list_size(sd); k++)
            row(pin_top(sd, k) + px_of(tok::rail_textPitch),
                line_box(0, 1, pin_top(sd, k) + px_of(tok::rail_textBaseline), px_of(tok::rail_textTitle), 0));
        for (int k = 0; heard_side(sd) && k < cover_rows(heard_); k++) {
            Rect r = heard_drawn(sd, k * kRecentAcross);
            row(r.empty() ? from : r.y1 + gap, high(r, k ? 0 : drop));
        }
        for (int k = 0; kb_side(sd) && k < (int)std::size(keys_.rows); k++) {
            int next = k + 1 < (int)std::size(keys_.rows) ? keys_.rows[k + 1] : kScreen.y1;
            if (!keys_.joined[k])
                row(keys_.rows[k], {});
            if (next > keys_.rows[k])
                row(next, {0, keys_.rows[k], 1, next}, true);
        }
    }
    if (n)
        out[n - 1].b1 = kScreen.y1;
    bool hard[kPushRows] = {};
    for (int k = 0; k < n; k++)
        for (int i = 0; i < n; i++)
            hard[k] = hard[k] || (out[i].hard && out[i].y0 < out[k].y1 + kPushNear &&
                                  out[i].y1 > out[k].y0 - kPushNear);
    for (int k = 0; k < n; k++)
        out[k].hard = hard[k];
    return n;
}

const Style::PushMemo& Style::push_memo(int side) const
{
    PushMemo& m = memo_[side];
    const Side& sd = sides_[side];
    uint32_t page = pl_[side].ver, rows = pl_[pl_of((uint16_t)(kStyL0 + side))].ver, bands = bands_of_[side].ver;
    bool still = m.n > 0 && m.asked == move_.asked && m.page == page && m.rows == rows && m.scroll == sd.scroll &&
                 m.bands == bands &&
                 !fold_.on && !devs_move(frame_now_) && !rm_.on && !pm_.on && !lyric_side(sd);
    if (still)
        return m;
    m.asked = move_.asked;
    m.page = page;
    m.rows = rows;
    m.bands = bands;
    m.scroll = sd.scroll;
    m.n = lay_rows(side, m.row);
    Rect line[kSwipeLines];
    for (int i = 0, k = 0, c = swipe_lines(side, kScreen, line); i < c && m.n > 0; i++, k = 0) {
        while (k + 1 < m.n && (line[i].y0 + line[i].y1) / 2 >= m.row[k].b1)
            k++;
        m.row[k].x1 = std::max(m.row[k].x1, line[i].x1);
    }
    for (int k = 0; k < m.n; k++) {
        PushRow& w = m.row[k];
        const SetRow* q = w.item >= 0 ? set_row(sd, w.item) : nullptr;
        w.tile = q && set_len(*q, frame_now_, kOne, 256) > 0;
        w.x1 = w.hard || !w.x1 ? px_of(tok::rail_x0) : w.x1;
    }
    m.inks = page_inks(side, m.ink);
    return m;
}

int Style::push_rows(int side, int lat, PushRow* out) const
{
    const PushMemo& m = push_memo(side);
    std::copy(m.row, m.row + m.n, out);
    for (int k = 0; k < m.n; k++)
        out[k].pow = 1 + (double)std::max({0, out[k].y0 - lat, lat - out[k].y1}) / px_of(tok::rail_bandH);
    return m.n;
}

std::string Style::hero_line(const Side& sd) const
{
    std::string title, artist, third, line;
    bool album = hero_side(sd);
    if ((!album && !face_side(sd)) || !album_text(sd, title, artist, third))
        return {};
    if (face_side(sd) && !sd.face_low) {
        np_line(kNpTitle, title, line, edge_of(sd));
        return line;
    }
    return hero_title(title);
}

int Style::page_inks(int side, Rect* out) const
{
    const Side& sd = sides_[side];
    int n = 0, dy = artist_side(sd) ? face_dy(sd) : 0;
    Rect b[kSetBoxes];
    int ends[kSetBoxes] = {};
    auto add = [&](Rect r, int end = kPortraitW) {
        r.x1 = std::min(r.x1, end + kPushInk);
        if (n < kPushRows && !r.empty())
            out[n++] = r;
    };
    if (lyric_side(sd))
        return n;
    if (sd.screen == (int)Screen::Home) {
        for (int i = 0, k = home_boxes(b, ends); i < k; i++)
            add(home_drawn(sd, b[i]), i < home_rows() ? ends[i] : kPortraitW);
        return n;
    }
    if (fed(sd)) {
        const BandRows& r = bands_of_[side];
        bool whole = r.page == sd.page && r.ver == pl_[side].ver && r.n > 0;
        for (int k = 0; whole && k < r.n; k++)
            add({kScreen.x0, r.band[k].y0, px_of(tok::rail_x0), r.band[k].y1});
        if (!whole)
            add({kScreen.x0, px_of(tok::rail_statusH), px_of(tok::rail_x0), kScreen.y1});
        if (whole && read_side(sd)) {
            add(header_box(sd));
            add(count_box(sd));
        }
        return n;
    }
    for (int i = 0, k = page_boxes(sd, b, ends); i < k; i++)
        add({b[i].x0, b[i].y0 + dy, b[i].x1, b[i].y1 + dy}, ends[i]);
    add(find_ink(sd));
    add(header_box(sd));
    add(count_box(sd));
    add(empty_box(sd));
    if (cols_side(sd)) {
        int s = col_scroll(sd, frame_now_);
        if (curve_.on)
            add({kScreen.x0, kCurveTop - s, px_of(tok::rail_x0), kCurveEnd - s});
        add({kScreen.x0, (curve_.on ? kCurveTileY : px_of(tok::rail_eqY0)) - s, px_of(tok::rail_x0), cols_foot() - s});
    }
    if (sign_page(sd) && sd.sign) {
        if (sd.sign->code)
            add(sign_card(sd));
        for (size_t i = 0; i < sign_steps(sd).size(); i++)
            add(line_box(px_of(tok::rail_contentX0), px_of(tok::rail_contentX1), sign_base((int)i), kSignStep.px,
                         px_of(tok::rail_homeSubLine)));
    }
    return n;
}

void Style::push_side(Frame& f, uint16_t first, int n0, int side, const PushRow* rows, int n, const PushRun& run) const
{
    const Side& sd = sides_[side];
    int rail = px_of(tok::rail_x0), head = px_of(tok::rail_statusH), kept = f.n - n0, deep = 0, id = 0, inks = 0;
    int text1 = px_of(tok::rail_contentX1), block[kPushRows];
    Op was[Frame::kOps];
    Rect clips[kFrameDepth + 1] = {kScreen}, ink[kPushRows];
    std::copy(f.ops + n0, f.ops + f.n, was);
    f.n = n0;
    if (!n)
        return;
    std::fill(std::begin(block), std::end(block), rail);
    if (run.wide)
        for (int k = 0; k < n; k++)
            ink[inks++] = {kScreen.x0, rows[k].b0, rail, rows[k].b1};
    else
        std::copy(memo_[side].ink, memo_[side].ink + (inks = memo_[side].inks), ink);
    auto row_at = [&](Rect r) {
        int k = 0, y = (r.y0 + r.y1) / 2;
        while (k + 1 < n && y >= rows[k].b1)
            k++;
        return k;
    };
    auto stands = [&](const Op& o, Rect at) {
        return set_side(sd) && o.kind == OpKind::Fill && !o.layer && at.x1 >= rail && at.y0 >= head &&
               o.rgb != roles_.dark;
    };
    for (int i = 0; i < kept; i++)
        if (Rect at = was[i].src; stands(was[i], at))
            block[row_at(at)] = std::min(block[row_at(at)], at.x0);
    Tilt t;
    int leant = -1, bar = px_of(tok::rail_homeProgressY), foot = 0, words = 0;
    if (run.parts) {
        Rect b[kNpBoxes];
        int ends[kNpBoxes] = {}, row = -1, c = track_boxes(slots_[hero_src().slot], false, b, row, ends);
        for (int i = 0; i < c; i++)
            words = i == row ? words : std::max(words, std::min(ends[i], text1));
        words = words ? words : text1;
        bar += hero_dy(sd);
        foot = home_item(0, home_edge(sd));
    }
    int text0 = px_of(tok::rail_homeTextX);
    auto piece_of = [&](Rect r) {
        return !run.parts || r.y1 <= head || r.y0 >= foot ? -1 : r.x0 < text0 ? 0 : (r.y0 + r.y1) / 2 < bar ? 1 : 2;
    };
    fx sunk = !run.in && !run.rail && dip_.side == side && move_.kind == Kind::Push ? dip_q(frame_now_) : 0;
    Rect low = sunk > 0 ? dip_box() : Rect{};
    double sink[9];
    int turns = kDipQuads;
    if (!low.empty())
        dip_matrix(low, sunk, sink);
    auto put = [&](Op o, Rect at, Rect r, int k, bool rides) {
        const PushRow& w = rows[k];
        bool page = o.kind == OpKind::Quad && (o.layer == kStyP0 || o.layer == kStyP0 + 1);
        int piece = piece_of(r);
        if (piece == 1 && run.under && o.kind == OpKind::Quad) {
            o.xf.y += fx_int(run.under);
            at = {at.x0, at.y0 + run.under, at.x1, at.y1 + run.under};
            r = {r.x0, r.y0 + run.under, r.x1, r.y1 + run.under};
        }
        double d = piece < 0 ? w.d : run.part[piece];
        double tile = run.block < 0 ? std::min(1.0, w.d / kUpTile) : run.block;
        int dx = r.y1 <= head ? 0
                 : rides      ? (int)std::lround((rail - block[k]) * tile)
                 : w.low      ? 0
                 : run.bar && !k ? (int)std::lround(run.in ? kPushSpan - d : d)
                 : run.in     ? (int)std::lround((kPushSpan - d) * (run.rail ? -1 : 1))
                              : (int)std::lround(d * (run.rail ? 1 : -1));
        o.id = (uint16_t)(first + id);
        if (w.hard || rides || dx <= 0) {
            int dy = w.low && r.y1 > head ? (int)std::lround(w.d) : 0;
            Rect to = Rect{r.x0 + dx, r.y0 + dy, r.x1 + dx, r.y1 + dy}.intersect(
                {kScreen.x0, kScreen.y0, rail, kScreen.y1});
            if (to.empty())
                return;
            if (o.kind == OpKind::Fill) {
                o.src = {o.src.x0 + dx, o.src.y0 + dy, o.src.x1 + dx, o.src.y1 + dy};
            } else {
                o.xf.x += fx_int(dx);
                o.xf.y += fx_int(dy);
            }
            o.clip = to;
            Rect seen = r.intersect({kScreen.x0, kScreen.y0, rail, kScreen.y1});
            if (turns > 0 && !low.empty() && o.kind == OpKind::Quad && !o.xf.hom &&
                same_rect(seen.intersect(low), seen)) {
                if (!trim_src(o, r, dx))
                    return;
                turns--;
                double m[9], z = (double)o.xf.scale / kOne;
                std::copy(sink, sink + 9, m);
                for (int i = 0; i < 3; i++)
                    m[i] += dx * m[6 + i];
                if (dip_pose(f, o, m, z, z, (double)(o.xf.x - fx_int(dx)) / kOne, (double)o.xf.y / kOne)) {
                    int dark = 256 - fx_round(fx_mul(sunk, fx_int(kDipTone)));
                    if (page || o.layer == kStyArt)
                        o.gain = page && roles_.dark ? o.gain : o.gain * dark / 256;
                    else
                        o.a = o.a * dark / 256;
                    o.clip = Rect{kScreen.x0, r.y0, rail, r.y1};
                }
            }
            if (Op* p = f.add(o.kind, o.id)) {
                *p = o;
                id++;
            }
            return;
        }
        if (dx >= rail || (o.kind == OpKind::Quad && o.xf.hom))
            return;
        if (dx != leant)
            t = tilt_of(dx, rail);
        leant = dx;
        if (rail - r.x0 <= t.slide)
            return;
        if (o.kind == OpKind::Fill) {
            tilt_fill(f, o, r, t, true);
            id++;
            return;
        }
        if (!same_rect(r, at) && !trim_src(o, r, 0))
            return;
        tilt_quad(f, o, t, !page);
        id++;
    };
    auto part = [&](const Op& o, Rect at, Rect r) {
        if (r.empty())
            return;
        if (Rect h = r.intersect(run.count); o.kind == OpKind::Quad && !h.empty()) {
            if (h.x0 > r.x0)
                put(o, at, {r.x0, r.y0, h.x0, r.y1}, row_at(r), false);
            put(o, at, {h.x0, r.y0, r.x1, r.y1}, 0, false);
            return;
        }
        if (o.kind == OpKind::Quad && piece_of(r) > 0) {
            Rect top = r.intersect({r.x0, r.y0, words + kPushInk, bar}), low = r.intersect({r.x0, bar, r.x1, r.y1});
            for (Rect s : {top, low})
                if (!s.empty())
                    put(o, at, s, row_at(s), false);
            return;
        }
        int k = row_at(r), w = o.layer == kStyL0 + side && rows[k].item >= 0 ? row_right(sd, rows[k].item) : 0;
        int cut = std::max(block[k], text1 - w - kPushInk);
        if (o.kind == OpKind::Quad && w > 0 && block[k] < rail && cut < r.x1) {
            put(o, at, {r.x0, r.y0, cut, r.y1}, k, false);
            put(o, at, {cut, r.y0, r.x1, r.y1}, k, true);
            return;
        }
        put(o, at, r, k, stands(o, at));
    };
    auto meets = [&](Rect r, Rect hole) {
        Rect h = r.intersect(hole);
        return !h.empty() && 2 * (h.y1 - h.y0) >= std::min(hole.y1 - hole.y0, r.y1 - r.y0);
    };
    auto holed = [&](auto&& self, const Op& o, Rect at, Rect r, int i) -> void {
        while (i < run.holes && !meets(r, run.hole[i]))
            i++;
        if (i >= run.holes || o.kind != OpKind::Quad || o.layer == kStyArt) {
            part(o, at, r);
            return;
        }
        const Rect& hole = run.hole[i];
        Rect h = r.intersect(hole);
        int k = row_at(h), w = rows[k].item >= 0 ? row_right(sd, rows[k].item) : 0;
        bool times = o.layer == kStyT && hole.y1 > px_of(tok::rail_npAlbumBaseline);
        int right = times ? np_times_x(slots_[line_slot_]) : w > 0 ? text1 - w - kPushInk : r.x1;
        if (hole.y0 - r.y0 > kPushCut)
            self(self, o, at, {r.x0, r.y0, r.x1, hole.y0}, i + 1);
        if (right < r.x1)
            part(o, at, {std::max(hole.x1, right), h.y0, r.x1, h.y1});
        if (r.y1 - hole.y1 > kPushCut)
            self(self, o, at, {r.x0, hole.y1, r.x1, r.y1}, i + 1);
    };
    for (int i = 0; i < kept; i++) {
        const Op& o = was[i];
        if (o.kind == OpKind::Group || o.kind == OpKind::End) {
            deep = std::clamp(deep + (o.kind == OpKind::Group ? 1 : -1), 0, kFrameDepth);
            if (o.kind == OpKind::Group)
                clips[deep] = clips[deep - 1].intersect(o.clip);
            continue;
        }
        Rect at = o.kind == OpKind::Quad ? xform_bounds(o.xf, o.src) : o.src;
        Rect r = at.intersect(o.clip).intersect(clips[deep]);
        bool page = o.kind == OpKind::Quad && (o.layer == kStyP0 || o.layer == kStyP0 + 1);
        bool ground = o.kind == OpKind::Fill && !o.layer && o.a >= 256 && o.rgb == roles_.dark;
        if (r.empty() || ground || (run.in && r.y1 <= head))
            continue;
        if (!page) {
            holed(holed, o, at, r, 0);
            continue;
        }
        if (Rect s = r.intersect({kScreen.x0, kScreen.y0, rail, head}); !run.in && !s.empty())
            put(o, at, s, 0, false);
        for (int k = 0; k < inks; k++)
            if (Rect b = r.intersect(ink[k]).intersect({kScreen.x0, head, rail, kScreen.y1}); !b.empty())
                holed(holed, o, at, b, 0);
    }
}

int Style::hero_base(const Side& sd) const
{
    return px_of(artist_side(sd) && !sd.face_low ? tok::rail_npTitleBaseline : tok::rail_homeTitleBaseline);
}

bool Style::page_word(int side, WordEnd& e, WordLine& w) const
{
    const Side& sd = sides_[side];
    int x0 = px_of(tok::rail_contentX0);
    std::string count;
    if (sd.screen == (int)Screen::Np) {
        const Slot& sl = slots_[line_slot_];
        if (!sl.now.valid)
            return false;
        w.text = sl.now.title;
        np_line(kNpTitle, w.text, w.line, px_of(tok::rail_contentX1));
        w.st = kNpTitle;
        int x1 = x0 + (fonts_.width64(kNpTitle, w.line.c_str()) + 63) / 64;
        e.at = e.src = line_box(x0, x1, px_of(tok::rail_npTitleBaseline), kNpTitle.px, 0);
        e.src.y0 += np_slot(line_slot_).y0 - kNpLinesTop;
        e.src.y1 += np_slot(line_slot_).y0 - kNpLinesTop;
        e.layer = kStyT;
        e.rgb = roles_.light;
        return true;
    }
    e.layer = (uint16_t)(kStyL0 + side);
    if (header(sd, w.text, count)) {
        w.line = header_line(sd);
        w.st = kHeaderWord;
        e.at = e.src = header_box(sd);
        e.src.y0 += kHeadBase - px_of(tok::rail_headerBaseline);
        e.src.y1 += kHeadBase - px_of(tok::rail_headerBaseline);
        return !e.at.empty();
    }
    std::string artist, third;
    Rect b[kSetBoxes];
    int ends[kSetBoxes] = {}, dy = artist_side(sd) ? face_dy(sd) : 0;
    if (!album_text(sd, w.text, artist, third) || page_boxes(sd, b, ends) < 1)
        return false;
    w.line = hero_line(sd);
    w.st = artist_side(sd) && !sd.face_low ? kNpTitle : kHeroTitle;
    e.at = {b[0].x0, b[0].y0 + dy, ends[0], b[0].y1 + dy};
    int up = kHeroHeadBase - hero_base(sd);
    e.src = {x0, b[0].y0 + up, x0 + ends[0] - b[0].x0, b[0].y1 + up};
    return e.at.y0 >= px_of(tok::rail_statusH);
}

bool Style::list_word(int side, const std::string& text, WordEnd& e, WordLine& w) const
{
    const Side& sd = sides_[side];
    bool home = sd.screen == (int)Screen::Home;
    if (home && move_.pic && move_.hit == Hit::Hero) {
        if (!home_word(0, e, w) || w.text != text)
            return false;
        Rect at = home_drawn(sd, e.at);
        return same_rect(at, e.at);
    }
    if (home && move_.pic)
        return false;
    HomeLine ls[kHomeLines];
    Item it;
    int lines = home ? std::min(home_lines(ls), home_rows()) : 0, end = home ? lines : rows_shown(sd);
    bool list = art_list(sd) || text_list(sd);
    const Side& page = sides_[1 - side];
    const std::vector<SetRow>* nets = set_side(sd) && page_side(page, PageId::Wifi) ? rows_at(sd) : nullptr;
    for (int row = home ? 0 : first_row(sd); (home || list) && row < end; row++) {
        if (move_.row >= 0 && row != move_.row)
            continue;
        bool opens = nets && row < (int)nets->size() && (*nets)[(size_t)row].key == model(page).key;
        if (home ? text != ls[row].text : !list_item(sd, row, it) || (nets ? !opens : it.title != text))
            continue;
        if (sides_[1 - side].screen == (int)Screen::Np && it.track != slots_[line_slot_].now.track)
            continue;
        e.layer = (uint16_t)(kStyL0 + side);
        w.bold = home;
        if (home) {
            w.line = ls[row].text;
            w.st = ls[row].st;
        } else {
            RowFit rf = row_fit(sd, it, it.tracked || !art_list(sd) ? right_w64(it) : 0);
            w.line = rf.line;
            w.st = rf.title;
        }
        return label_at(side, row, e.src, e.at);
    }
    return false;
}

bool Style::home_word(int part, WordEnd& e, WordLine& w) const
{
    HeroSrc hs = hero_src();
    const Now& n = slots_[hs.slot].now;
    const std::string& text = part == 0 ? n.title : part == 1 ? n.artist : n.album_title;
    if (!n.valid || text.empty())
        return false;
    w.text = text;
    w.bold = !part;
    w.line = part ? hero_sub(text) : hero_title(text);
    w.st = part ? kHeroSub : kHeroTitle;
    int base = part ? px_of(tok::rail_homeArtistBaseline) + (part - 1) * px_of(tok::rail_homeSubLine)
                    : px_of(tok::rail_homeTitleBaseline);
    int tx = px_of(tok::rail_homeTextX), dy = hero_slot(hs.slot).y0 - hero_art().y0;
    e.at = word_box(w.st, w.line, tx, base);
    e.src = {e.at.x0 - tx, e.at.y0 + dy, e.at.x1 - tx, e.at.y1 + dy};
    e.layer = kStyText2;
    return !e.at.empty();
}

Rect Style::word_box(const TextStyle& st, const std::string& line, int x, int base) const
{
    return line_box(x, x + (fonts_.width64(st, line.c_str()) + 63) / 64, base, st.px, 0);
}

bool Style::np_word(int part, WordEnd& e, WordLine& w, int slot) const
{
    slot = slot < 0 ? line_slot_ : slot;
    const Slot& sl = slots_[slot];
    const std::string& text = part == 0 ? sl.now.title : part == 1 ? sl.now.artist : sl.now.album_title;
    if (!sl.now.valid || text.empty())
        return false;
    const TextStyle& st = part == 0 ? kNpTitle : part == 1 ? kNpArtist : kNpAlbum;
    fx base = part == 0   ? tok::rail_npTitleBaseline
              : part == 1 ? tok::rail_npArtistBaseline
                          : tok::rail_npAlbumBaseline;
    int dy = np_slot(slot).y0 - kNpLinesTop;
    w.text = text;
    w.bold = !part;
    int x = np_line(st, text, w.line, part == 2 ? np_times_x(sl) : px_of(tok::rail_contentX1));
    e.at = word_box(st, w.line, x, px_of(base));
    e.src = {e.at.x0, e.at.y0 + dy, e.at.x1, e.at.y1 + dy};
    e.layer = kStyT;
    e.rgb = part == 0 ? roles_.light : part == 1 ? roles_.key : roles_.text2;
    return !e.at.empty();
}

void Style::word_add(const WordEnd& list, const WordEnd& page, bool fades)
{
    if (move_.words < (int)std::size(move_.word))
        move_.word[move_.words++] = {{list, page}, fades};
}

bool Style::head_pair() const
{
    const Side &a = sides_[move_.from], &b = sides_[move_.to];
    auto np = [](const Side& sd) { return sd.screen == (int)Screen::Np; };
    return move_.pic && shown_.now.valid && ((np(a) && head_side(b)) || (head_side(a) && np(b)));
}

bool Style::hero_pair() const
{
    return move_.pic && move_.hit == Hit::Hero && sides_[grow_from()].screen == (int)Screen::Home &&
           sides_[1 - grow_from()].screen == (int)Screen::Np;
}

void Style::wipe_keep(int64_t now)
{
    wipe_ = WipeTail{};
    if (tm_.at < 0 || now >= tm_.end || tm_.to < 0 || sides_[front_].screen != (int)Screen::Np || track_squares() ||
        !cell_shows(tm_.np_from))
        return;
    LinePart from[kLineRoles], to[kLineRoles];
    LineWipe w[kLineRoles];
    line_wipes(true, from, to, w);
    wipe_.at = tm_.at;
    wipe_.end = tm_.end;
    wipe_.cell = tm_.np_from;
    wipe_.id = cells_[tm_.np_from].id;
    wipe_.slot = tm_.from;
    wipe_.track = slots_[tm_.from].now.track;
    wipe_.key = tm_.key;
    wipe_.prev = tm_.prev;
    for (int k = 0; k < 3; k++)
        wipe_.start[k] = w[k].head < 0 ? -1 : w[w[k].head].start;
}

bool Style::wipe_word(Frame& f, uint16_t first, int k, const Fly& at, Rect view, bool over) const
{
    int half = ms_of(tok::rail_wipeMs) / 2;
    int64_t u = frame_now_ - wipe_.at - (k < 3 ? wipe_.start[k] : 0);
    if (wipe_.at < 0 || frame_now_ >= wipe_.end || k > 2 || wipe_.start[k] < 0 || u >= 2 * half ||
        over != (u >= half))
        return false;
    const WordEnd& is = move_.word[k].end[1];
    WordEnd was;
    WordLine w;
    bool old = slots_[wipe_.slot].now.track == wipe_.track && np_word(k, was, w, wipe_.slot);
    fx z = fx_div(at.w, fx_int(std::max(1, is.src.y1 - is.src.y0)));
    int wide = std::max(is.src.x1 - is.src.x0, old ? was.src.x1 - was.src.x0 : 0);
    if (!f.add(OpKind::Group, (uint16_t)(first + kOpLines + k)))
        return false;
    if (old && !over)
        word_quad(f, 0, was, was.src,
                  {at.x - fx_mul(z, fx_int(was.src.x0)), at.y - fx_mul(z, fx_int(was.src.y0)), z, at.p}, 256, view);
    int x0 = fx_round(at.x), x1 = fx_round(at.x + fx_mul(z, fx_int(wide)));
    fx q = curve(Curve::Wipe, fx_div(fx_int((int)std::clamp<int64_t>(u < half ? u : u - half, 0, half)), fx_int(half)));
    int edge = fx_round(fx_mul(fx_int(x1 - x0), q));
    Rect box{x0, fx_round(at.y), x1, fx_round(at.y + at.w)};
    (wipe_.prev == (u < half) ? box.x0 : box.x1) = wipe_.prev ? x1 - edge : x0 + edge;
    if (Op* o = u > 0 && !box.empty() ? f.add(OpKind::Fill, 1) : nullptr) {
        o->src = box;
        o->rgb = wipe_.key;
        o->clip = view;
    }
    f.add(OpKind::End, 0);
    return true;
}

void Style::head_find()
{
    const Side& page = sides_[1 - grow_from()];
    WordEnd a, b;
    WordLine wa, wb;
    Rect r[kNpBoxes];
    int ends[kNpBoxes] = {};
    std::string title, artist, third;
    bool lines = lyric_side(page);
    move_.words = 0;
    for (int k = 0; k < (lines ? 3 : 2); k++)
        if (np_word(k, a, wa) && home_word(k, b, wb))
            word_add(a, b, wa.line != wb.line);
    if (lines)
        return;
    bool count = album_text(page, title, artist, third) && hero_boxes("", "", third, r, ends);
    a = b = WordEnd{};
    if (!count || !np_word(2, a, wa))
        return;
    b.at = {r[0].x0, r[0].y0, ends[0], r[0].y1};
    word_add(a, b, true);
}

void Style::head_run(Frame& f, uint16_t first, double u, int words, Rect view, int64_t now) const
{
    auto part = [](double v) { return std::clamp(v, 0.0, 1.0); };
    double way = part(u) * (kRunTop - kRunLow);
    head_fly(f, first, part(way / (kRunTop - kRunTurn)), part((way - kRunTop + kRunTurn) / (kRunTurn - kRunLow)),
             words, view, now);
}

void Style::head_fly(Frame& f, uint16_t first, double q1, double q2, int words, Rect view, int64_t now) const
{
    auto mid = [](double a, double b, double q) { return (fx)std::lround((a + (b - a) * q) * kOne); };
    bool goes = sides_[grow_from()].screen == (int)Screen::Np;
    fx q = (fx)std::lround(q1 * kOne), p = goes ? q : kOne - q;
    int ms = ms_of(tok::rail_pageMs);
    Rect a = np_art(), b = hero_art();
    flight_ops(f, first, std::min<int64_t>(ms - 1, std::lround(ms * (goes ? q1 : 1 - q1))),
               {mid(a.x0, b.x0, q1), mid(a.y0, b.y0, q1), mid(a.y1 - a.y0, b.y1 - b.y0, q1), p}, view, now);
    view.x1 = px_of(tok::rail_contentX1);
    for (int k = 0; k < words; k++) {
        a = move_.word[k].end[!goes].at;
        b = move_.word[k].end[goes].at;
        push_word(f, first, k,
                  {mid(a.x0, b.x0, q1), mid(a.y0, b.y0 + kUpDrop, q1) - (fx)std::lround(kUpDrop * q2 * kOne),
                   mid(a.y1 - a.y0, b.y1 - b.y0, q1), p}, view);
    }
}

void Style::word_find()
{
    if (head_pair()) {
        head_find();
        return;
    }
    int list = grow_from(), page = 1 - list;
    WordEnd a, b;
    WordLine wa, wb;
    move_.words = 0;
    if (page_word(page, b, wb) && list_word(list, wb.text, a, wa))
        word_add(a, b, true);
    if (move_.words && (!hero_pair() || wa.line == wb.line))
        word_join(wa, wb);
    for (int k = 1; k < 3 && move_.words && hero_pair(); k++) {
        a = b = WordEnd{};
        if (home_word(k, a, wa) && np_word(k, b, wb))
            word_add(a, b, wa.line != wb.line);
    }
}

void Style::word_join(const WordLine& list, const WordLine& page)
{
    auto bare = [](const std::string& s) {
        bool cut = s.size() > 3 && s.compare(s.size() - 3, 3, "...") == 0;
        return s.substr(0, s.size() - (cut ? 3 : 0));
    };
    PageMove::Word& w = move_.word[0];
    bool same = list.line == page.line;
    std::string a = same ? list.line : bare(list.line), b = same ? page.line : bare(page.line);
    size_t n = 0;
    while (n < a.size() && n < b.size() && a[n] == b[n])
        n++;
    while (n > 0 && n < a.size() && ((unsigned char)a[n] & 0xC0) == 0x80)
        n--;
    a.resize(n);
    w.turns = !n || (!same && (fonts_.layout(list.st, list.line, Dir::Auto)->para.base & 1) != 0);
    for (int i : {0, 1}) {
        const TextStyle& st = i ? page.st : list.st;
        const Rect& s = w.end[i].src;
        int wide = fonts_.width64(st, a.c_str()), h = s.y1 - s.y0, up = fonts_.ascent(st.px);
        w.turns = w.turns || wide <= 0 || h <= 0;
        w.wide[i] = wide / 64.0;
        w.rise[i] = h > 0 ? (double)(up + (h - up - fonts_.descent(st.px)) / 2) / h : 0;
        w.join[i] = same ? s.x1 : std::min(s.x1, s.x0 + (wide + 63) / 64);
    }
}

void Style::up_find()
{
    const Side& sd = sides_[move_.from];
    bool ring = false, np = sd.screen == (int)Screen::Np, album = sd.screen == (int)Screen::Album;
    move_.words = 0;
    if (sides_[move_.to].screen != (int)Screen::Home || playing_cover(move_.to, ring).empty() ||
        cells_[hero_cell_[0]].lost)
        return;
    WordEnd a, b;
    WordLine wa, wb;
    if (np) {
        shrink();
        for (int k = 0; k < 3 && move_.pic; k++)
            if (home_word(k, a, wa) && np_word(k, b, wb))
                word_add(a, b, wa.line != wb.line);
        return;
    }
    if (head_side(sd)) {
        move_.pic = true;
        move_.src = move_.rest = move_.dst = hero_art();
        move_.cell = (uint32_t)hero_cell_[0];
        move_.hit = Hit::Hero;
        for (int k = 0; k < (lyric_side(sd) ? 3 : 2); k++)
            if (home_word(k, a, wa))
                word_add(a, a, false);
        return;
    }
    int row = -1, cell = album && sd.item == shown_.album ? kCellAlbum : -1;
    Rect at = hero_art();
    Item it;
    bool songs = sd.screen == (int)Screen::Songs || queue_list(sd) || (search_side(sd) && !sd.rings);
    for (int k = first_row(sd); art_list(sd) && k < rows_shown(sd) && row < 0; k++)
        if (cover_row(sd, k) && list_item(sd, k, it) &&
            (songs ? it.track == shown_.now.track : sd.rings && sd.ring_row == k))
            row = k;
    if (row >= 0) {
        cell = sd.cell[row % kArtSlots];
        at = row_art(sd, row);
    }
    if (cell < 0 || cells_[cell].lost)
        return;
    if (cell_shows(hero_cell_[0]) && (songs || !tiles_.own_art(shown_.now.track)))
        cell = hero_cell_[0];
    move_.pic = true;
    move_.src = move_.rest = hero_art();
    move_.dst = at;
    move_.cell = (uint32_t)cell;
    move_.hit = Hit::Hero;
    move_.row = row;
    move_.ring = row >= 0 && (!songs || (sd.rings && sd.ring_row == row));
    if (songs && row >= 0 && label_at(move_.from, row, b.src, b.at) && home_word(0, a, wa)) {
        b.layer = (uint16_t)(kStyL0 + move_.from);
        word_add(a, b, true);
        int down = px_of(tok::rail_artSubBaseline) - px_of(tok::rail_artTitleBaseline);
        Rect t = line_box(b.src.x0, px_of(tok::rail_contentX1), 0, px_of(tok::rail_artTitle), 0);
        Rect s = line_box(b.src.x0, px_of(tok::rail_contentX1), down, px_of(tok::rail_artSub), 0);
        int up = b.at.y0 - b.src.y0;
        b.src = {s.x0, b.src.y0 + s.y0 - t.y0, s.x1, b.src.y0 + s.y1 - t.y0};
        b.at = {s.x0, b.src.y0 + up, s.x1, b.src.y1 + up};
        if (home_word(1, a, wa))
            word_add(a, b, true);
    }
}

void Style::push_word(Frame& f, uint16_t first, int k, const Fly& at, Rect view) const
{
    if (!wipe_word(f, first, k, at, view, false))
        draw_word(f, first, k, at, view);
    wipe_word(f, first, k, at, view, true);
}

void Style::draw_word(Frame& f, uint16_t first, int k, const Fly& at, Rect view) const
{
    const PageMove::Word& w = move_.word[k];
    if (!k && !w.turns && w.wide[0] > 0) {
        word_line(f, first, w, at, view);
        return;
    }
    bool up = sw_.on && sw_.side == SwipeSide::Bottom, near = sw_.head && !sw_.seen && move_.kind == Kind::Push;
    int own = !k || w.end[0].layer != kStyT;
    for (int n : {0, 1}) {
        int i = up ? 1 - n : n;
        WordEnd e = w.end[i];
        if (e.src.empty() || (near && i))
            continue;
        if (k && !w.fades && e.layer == kStyT)
            e.rgb = key_mix(roles_.text2, e.rgb, i ? at.p : kOne - at.p);
        int a = near ? 256 : !w.fades ? 256 * (i == own) : fx_round(fx_mul(fx_int(512), i ? at.p : kOne - at.p));
        if (w.turns)
            a = i == (at.p * 2 >= kOne) ? 256 : 0;
        if (w.end[1 - i].src.empty())
            a = fx_round(fx_mul(fx_int(256), std::max(0, kOne - 4 * (i ? kOne - at.p : at.p))));
        uint16_t id = (uint16_t)(first + (k ? kOpUnder + 2 * k - 2 + i : i ? kOpHeader : kOpLabel));
        fx z = fx_div(at.w, fx_int(e.src.y1 - e.src.y0));
        word_quad(f, id, e, e.src,
                  {at.x - fx_mul(z, fx_int(e.src.x0)), at.y - fx_mul(z, fx_int(e.src.y0)), z, at.p}, a, view);
    }
}

void Style::word_line(Frame& f, uint16_t first, const PageMove::Word& w, const Fly& at, Rect view) const
{
    double p = (double)at.p / kOne, wide = w.wide[0] + (w.wide[1] - w.wide[0]) * p;
    double rise = w.rise[0] + (w.rise[1] - w.rise[0]) * p, base = at.y + at.w * rise;
    auto put = [&](int i, int id, int x0, int x1, double a) {
        const WordEnd& e = w.end[i];
        const Rect& s = e.src;
        double z = wide / w.wide[i] * kOne;
        Fly o{at.x - (fx)std::lround(z * s.x0),
              (fx)std::lround(base - z * (s.y0 + (s.y1 - s.y0) * w.rise[i])), (fx)std::lround(z), at.p};
        word_quad(f, (uint16_t)(first + id), e, {x0, s.y0, x1, s.y1}, o,
                  (int)std::lround(256 * std::clamp(a, 0.0, 1.0)), view);
    };
    const Rect &list = w.end[0].src, &page = w.end[1].src;
    put(1, kOpHeader, page.x0, w.join[1], 1);
    put(0, kOpUnder, w.join[0], list.x1, 1 - 3 * p);
    put(1, kOpUnder + 1, w.join[1], page.x1, 2 * p - 1);
}

void Style::word_quad(Frame& f, uint16_t id, const WordEnd& e, Rect src, const Fly& at, int a, Rect view) const
{
    Op* o = a > 0 && !src.empty() ? f.add(OpKind::Quad, id) : nullptr;
    if (!o)
        return;
    o->layer = e.layer;
    o->version = pl_[pl_of(e.layer)].ver;
    o->stand = pl_[pl_of(e.layer)].stand();
    o->src = src;
    o->xf = Xform::at(at.x, at.y);
    o->xf.scale = at.w;
    o->sample = Sample::Linear;
    o->a = std::min(a, 256);
    o->clip = view;
    if (e.layer == kStyT)
        o->rgb = e.rgb;
    fx q = move_.kind == Kind::Push && dip_.side == move_.from ? dip_q(frame_now_) : 0;
    double m[9], z = (double)at.w / kOne;
    if (q <= 0 || dip_box().empty())
        return;
    dip_matrix(dip_box(), q, m);
    if (dip_pose(f, *o, m, z, z, (double)at.x / kOne, (double)at.y / kOne))
        o->a = o->a * (256 - fx_round(fx_mul(q, fx_int(kDipTone)))) / 256;
}

Rect Style::push_view(const Side& list, Rect at, fx p) const
{
    int head = px_of(tok::rail_statusH), top = list_top(list);
    bool rows = list.screen != (int)Screen::Home && list.screen != (int)Screen::Np && !lyric_side(list);
    top = rows && at.y0 < top && at.y1 > top ? top : head;
    fx open = std::min(kOne, fx_div(p, kOne * 3 / 10));
    return {kScreen.x0, fx_round(fx_lerp(fx_int(top), fx_int(head), open)), px_of(tok::rail_x0), kScreen.y1};
}

void Style::up_ops(Frame& f, uint16_t first, int64_t now, bool live) const
{
    int side = sw_.goal < 0 ? front_ : move_.from, head = px_of(tok::rail_statusH), rail = px_of(tok::rail_x0);
    if (sw_.goal < 0) {
        side_ops(f, first, side, kScreen, now, live);
        if (kb_side(sides_[side]))
            kb_band(f, first, kScreen);
        if (!running())
            track_ops(f, first, now);
        return;
    }
    bool both = sw_.seen, np = sides_[side].screen == (int)Screen::Np;
    bool home = sides_[move_.to].screen == (int)Screen::Home;
    double u = swipe_d(frame_now_) / swipe_span(), front = kUpTop - (kUpTop - kUpLow) * u, late = 1;
    auto part = [](double v) { return std::clamp(v, 0.0, 1.0); };
    double one = part((330 - front) / 114);
    if (sw_.late)
        late = (double)soft(std::clamp<int64_t>(now - sw_.seen_at, 0, ms_of(tok::rail_answerMs)),
                            ms_of(tok::rail_answerMs)) / kOne;
    PushRow old[kPushRows], is[kPushRows];
    int no = push_rows(side, 0, old), ni = both ? push_rows(move_.to, 0, is) : 0, tall = move_.dst.y1 - move_.dst.y0;
    Rect face = hero_art();
    double lead = move_.pic ? 0 : rail * (1 - part((kUpFace - front) / kUpPart));
    double text = rail * (1 - part((kUpWords - front) / kUpPart));
    bool beside = !np && move_.words > 0;
    int bar = beside ? kUpBar : 450;
    double line = rail * (1 - part((bar - front) / (bar - kUpLow)));
    auto mid = [](double a, double b, double q) { return (fx)std::lround((a + (b - a) * q) * kOne); };
    double q = one;
    Rect s = move_.src, d = move_.dst, view{kScreen.x0, head, rail, kScreen.y1};
    double own = move_.row < 0 ? d.y0 : std::min<double>(d.y0, front > 330 ? front - tall - 2 : 328 - tall);
    auto clear = [&](int x1, double from) {
        double gone = std::max(0.0, from - front) * kPushSpan / kUpOut;
        lead = std::max(lead, x1 - face.x0 + px_of(tok::rail_homeTextX) - face.x1 - gone);
    };
    for (int i = 0; i < no; i++) {
        int foot = np && !i ? old[i].y1 : old[i].b1, edge = std::clamp(foot, kUpLow, kUpFoot);
        if (!move_.pic && old[i].y0 < face.y1 && old[i].y1 > face.y0) {
            clear(old[i].x1, edge + kUpOut);
            if (old[i].tile)
                clear(rail, edge + kUpOut * (1 - kUpTile / kPushSpan));
        }
        old[i].d = kPushSpan * part((edge + kUpOut - front) / kUpOut);
        if (move_.pic && move_.row >= 0 && old[i].item >= 0 && old[i].item < move_.row) {
            double s = std::min(old[i].y1 + kUpOut, kUpTop - 2 - tall), g = front - tall - 2;
            old[i].d = kPushSpan * part((s - g) / std::max(1.0, s - old[i].y1));
        }
        old[i].hard = true;
    }
    for (int i = 0; i < ni; i++) {
        bool hero = home && !i;
        is[i].d = hero ? kPushSpan - rail * (1 - part((450 - front) / (450 - kUpLow)) * late)
                 : home ? 1.1 * std::max(0.0, front + kUpLag * (i - 1) - 416)
                        : 1.1 * (front - kUpLow + kUpLag * i * (1 - u));
        if (!hero)
            is[i].d = kPortraitH - (kPortraitH - is[i].d) * late;
        is[i].low = !hero;
    }
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpHide))) {
        o->src = kScreen;
        o->rgb = roles_.dark;
    }
    for (bool in : {false, true}) {
        if (in && !both)
            break;
        int at = in ? move_.to : side;
        PushRun run{-1, in};
        run.parts = in && home && !(np && move_.pic);
        double reach[] = {lead, std::max(text, lead), std::max({line, text, lead})};
        for (int k = 0; k < 3; k++)
            run.part[k] = kPushSpan - rail + (rail - std::min<double>(reach[k], rail)) * late;
        for (int k = 0; k < move_.words && both; k++)
            if (const WordEnd& e = move_.word[k].end[!in]; !e.src.empty()) {
                run.hole[run.holes++] = e.at;
                if (run.parts && beside && !move_.word[k].end[1].src.empty())
                    run.under = fx_round(mid(move_.word[k].end[1].at.y0 + own - d.y0, e.at.y0, q)) - e.at.y0;
            }
        if (Op* o = f.add(OpKind::Group, (uint16_t)(first + swipe_id(in))))
            o->clip = {kScreen.x0, kScreen.y0, rail, kScreen.y1};
        int n0 = f.n;
        scaled_ = pushes_ = true;
        side_ops(f, first, at, kScreen, now, live);
        scaled_ = pushes_ = false;
        if (kb_side(sides_[at]))
            kb_band(f, first, kScreen);
        push_side(f, first, n0, at, in ? is : old, in ? ni : no, run);
        f.add(OpKind::End, 0);
    }
    if (np) {
        if (move_.pic)
            head_run(f, first, (kRunTop - front) / (kRunTop - kRunLow), both ? move_.words : 0, view, now);
        return;
    }
    if (move_.pic) {
        int top = move_.row >= 0 && d.y0 < list_top(sides_[side]) ? list_top(sides_[side]) : head;
        view.y0 = head + (int)std::lround((top - head) * (1 - std::min(1.0, one / 0.3)));
        Fly at{mid(d.x0, s.x0, q), mid(own, s.y0, q), mid(tall, s.y1 - s.y0, q), kOne - (fx)std::lround(q * kOne)};
        int ms = ms_of(tok::rail_pageMs);
        flight_ops(f, first, std::min<int64_t>(ms - 1, std::lround(ms * (1 - q))), at, view, now);
        if (move_.ring && f.add(OpKind::Group, (uint16_t)(first + kOpRingFills))) {
            int g = px_of(tok::rail_artRing), x = fx_round(at.x), y = fx_round(at.y), w = fx_round(at.w);
            uint16_t id = 0;
            fx open = (fx)std::lround((1 - part((kUpRing - front) / (kUpRing - 330.0))) * kOne);
            ring_run(f, id, Rect{x, y, x + w, y + w}.grow(g), g, open, roles_.accent, view);
            f.add(OpKind::End, 0);
        }
    }
    for (int k = 0; k < move_.words && both; k++) {
        Rect a = move_.word[k].end[1].at, b = move_.word[k].end[0].at;
        double up = move_.row >= 0 ? own - d.y0 : 0;
        push_word(f, first, k,
                  {mid(a.x0, b.x0, q), mid(a.y0 + up, b.y0, q), mid(a.y1 - a.y0, b.y1 - b.y0, q),
                   kOne - (fx)std::lround(q * kOne)},
                  {kScreen.x0, view.y0, px_of(tok::rail_contentX1), kScreen.y1});
    }
}

Rect Style::lock_goal() const
{
    return sides_[front_].screen == (int)Screen::Np ? np_art() : hero_art();
}

bool Style::lock_flies() const
{
    const Side& sd = sides_[front_];
    bool home = home_head(sd), np = sd.screen == (int)Screen::Np && !sd.narrow, ring = false;
    if (!shown_.now.valid || (!home && !np) || (home && !lyric_side(sd) && px64(sd.scroll) != 0) ||
        cells_[hero_cell_[0]].lost ||
        !cell_shows(hero_cell_[0]) || (shown_.now.phone && !shown_.now.phone_key))
        return false;
    return np || !playing_cover(front_, ring).empty();
}

void Style::lock_ops(Frame& f, uint16_t first, int64_t now, bool live) const
{
    int rail = px_of(tok::rail_x0), x0 = px_of(tok::rail_contentX0), edge = rail;
    double u = lock_d(now) / kUpWay, front = kUpTop - (kUpTop - kUpLow) * u;
    auto part = [](double v) { return std::clamp(v, 0.0, 1.0); };
    bool pic = u > 0 && lk_.pic, np = sides_[front_].screen == (int)Screen::Np;
    double top = kLockTop, wide = kLockSide, q = 0;
    if (pic && np) {
        Rect d = np_art();
        int foot = kLockTop + kLockSide;
        q = part((foot + 2 - front) / (foot - d.y1));
        wide += (d.x1 - d.x0 - kLockSide) * q;
        top = q < 1 ? std::min<double>(kLockTop, front - 2 - wide) : d.y0;
    } else if (pic) {
        Rect d = hero_art();
        q = part((330 - front) / 114);
        top = std::min<double>(kLockTop, front > 330 ? front - kLockSide - 2 : 328 - kLockSide);
        top += (d.y0 - top) * q;
        wide += (d.x1 - d.x0 - kLockSide) * q;
    }
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpHide))) {
        o->src = kScreen;
        o->rgb = roles_.dark;
    }
    if (pr_.on)
        edge = std::max(pull_edge(now), kPullX0);
    Rect view{kScreen.x0, kScreen.y0, edge, kScreen.y1};
    PushRow old[2];
    int clock = px_of(tok::rail_lockClockBaseline);
    auto away = [&](int foot) {
        int low = std::clamp(foot, kUpLow, kUpFoot);
        if (!pic || foot >= kLockTop)
            return kPushSpan * part((low + kUpOut - front) / kUpOut);
        double s = std::min(foot + kUpOut, kLockTop);
        return kPushSpan * part((s - top) / std::max(1.0, s - foot));
    };
    const Pl& words = pl_[kPlD];
    auto line = [&](int i, const TextStyle& st, const std::string& s, int base, int own) {
        int up = fonts_.ascent(st.px), down = fonts_.descent(st.px), w = (fonts_.width64(st, s.c_str()) + 63) / 64;
        old[i].y0 = base - up;
        old[i].y1 = base + down;
        old[i].x1 = s.empty() ? 0 : x0 + w;
        old[i].d = away(old[i].y1);
        int dx = (int)std::lround(old[i].d), dy = base - own;
        Rect src{0, std::max(own - up, i ? kLockCut : kLockWords.y0), w + 4,
                 std::min(own + down, i ? kLockWords.y1 : kLockCut)};
        Rect at = Rect{x0 - dx, src.y0 + dy, x0 - dx + src.x1, src.y1 + dy}.intersect(view);
        Op* o = s.empty() || at.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + kOpUnder + i));
        if (!o)
            return;
        o->layer = kStyD;
        o->version = words.ver;
        o->stand = words.stand();
        o->src = src;
        o->xf = Xform::at(fx_int(x0 - dx), fx_int(dy));
        o->clip = at;
    };
    line(0, kLockClock, lk_.clock, clock, kLockClockUp);
    line(1, kLockDate, lk_.date, clock + kLockDateDrop, kLockClockUp + kLockDateDrop);
    int under = line_box(0, 1, px_of(tok::rail_homeArtistBaseline), kHeroSub.px, 0).y1 - hero_art().y0;
    bool carried = pic && !np;
    int gone = carried ? 0 : (int)std::lround(away(kLockTop + under));
    int slid = pr_.on ? (rail - edge) * (rail - kLockTextX) / (rail - kPullX0) : 0;
    HeroSrc hs = hero_src();
    Rect slot = hero_slot(hs.slot);
    const Pl& hero = pl_[pl_of(kStyText2)];
    auto hero_words = [&](int id, int y0, int y1, int x, int y) {
        Rect src{slot.x0, slot.y0 + y0, slot.x1, slot.y0 + y1}, at{x, y, x + src.x1 - src.x0, y + y1 - y0};
        at = at.intersect(view);
        Op* o = at.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id));
        if (!o)
            return;
        o->layer = kStyText2;
        o->version = hero.ver;
        o->stand = hero.stand();
        o->src = src;
        o->xf = Xform::at(fx_int(x - src.x0), fx_int(y - src.y0));
        o->clip = at;
    };
    if (!carried && tm_.at < 0)
        hero_words(kOpHeroText, 0, under, kLockTextX - gone + slid, kLockTop);
    int high = (int)std::lround(top);
    if (u > 0)
        lock_page(f, first, now, live, front, old, 2, carried ? high - hero_art().y0 : 0);
    lock_status(f, first, view);
    int left = pic ? 0 : (int)std::lround(away(kLockTop + kLockSide));
    if (left < kPushSpan) {
        fx x = fx_int(x0 - left), y = (fx)std::lround(top * kOne), w = (fx)std::lround(wide * kOne);
        lock_cover(f, first, x, y, w, view, now);
    }
    if (carried) {
        int x = (int)std::lround(kLockTextX + (px_of(tok::rail_homeTextX) - kLockTextX) * q);
        hero_words(kOpHeroText, 0, under, x, high);
    }
    if (tm_.at < 0)
        return;
    Rect art{x0, kLockTop, x0 + kLockSide, kLockTop + kLockSide};
    track_cover(f, first, hero_cell_[0], art, view, now);
    LockAt at{kLockTextX - px_of(tok::rail_homeTextX) + slid, kLockTop - hero_art().y0,
              Rect{kScreen.x0, kLockTop, edge, kLockTop + under}};
    f.add(OpKind::Group, (uint16_t)(first + kOpLines));
    track_lines(f, first, 0, now, &at);
    f.add(OpKind::End, 0);
}

void Style::lock_cover(Frame& f, uint16_t first, fx x, fx y, fx w, Rect view, int64_t now) const
{
    HeroSrc hs = hero_src();
    Rect at{fx_round(x), fx_round(y), fx_round(x + w), fx_round(y + w)};
    if (at.intersect(view).empty())
        return;
    if (hs.now->phone && !hs.now->phone_key) {
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpHeroCell))) {
            o->src = at;
            o->rgb = roles_.card;
            o->clip = view;
        }
    } else {
        bool own = fx_round(w) > kHeroSide && np_cell_[0] >= 0 && cells_[np_cell_[0]].id == cells_[hs.cell].id;
        int cell = own && cell_shows(np_cell_[0]) ? np_cell_[0] : hs.cell;
        int n = f.n;
        cell_ops(f, (uint16_t)(first + kOpHeroCell), cell, at, view, 256);
        if (f.n > n && f.ops[n].kind == OpKind::Quad) {
            Op& o = f.ops[n];
            Rect s = cell_box(cell);
            fx k = fx_div(w, fx_int(s.x1 - s.x0));
            o.xf = Xform::at(x - fx_mul(k, fx_int(s.x0)), y - fx_mul(k, fx_int(s.y0)));
            o.xf.scale = k;
            o.sample = Sample::Linear;
            o.clip = view.intersect(at);
        }
    }
    if (int a = veil(now))
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpHeroVeil))) {
            o->src = veil_box(at, a);
            o->rgb = roles_.dark;
            o->a = kVeilA;
            o->veil = true;
            o->clip = view;
        }
}

void Style::lock_page(Frame& f, uint16_t first, int64_t now, bool live, double front, const PushRow* old, int no,
                      int under) const
{
    int rail = px_of(tok::rail_x0), side = front_;
    bool home = sides_[side].screen == (int)Screen::Home, np = sides_[side].screen == (int)Screen::Np;
    bool words = lk_.pic && !np;
    double u = (kUpTop - front) / (kUpTop - kUpLow);
    auto part = [](double v) { return std::clamp(v, 0.0, 1.0); };
    PushRow is[kPushRows];
    PushRun run{-1, true};
    int ni = push_rows(side, 0, is);
    Rect face = hero_art();
    double lead = lk_.pic ? 0 : rail * (1 - part((kUpFace - front) / kUpPart));
    double text = rail * (1 - part((kUpWords - front) / kUpPart));
    int bar = words ? kUpBar : 450;
    double line = rail * (1 - part((bar - front) / (bar - kUpLow)));
    for (int i = 0; i < no && !lk_.pic; i++)
        if (old[i].x1 > 0 && old[i].y0 < face.y1 && old[i].y1 > face.y0)
            lead = std::max(lead, old[i].x1 - face.x0 + px_of(tok::rail_homeTextX) - face.x1 - old[i].d);
    for (int i = 0; i < ni; i++) {
        bool hero = home && !i;
        is[i].d = hero   ? kPushSpan - rail * (1 - part((450 - front) / (450 - kUpLow)))
                  : home ? 1.1 * std::max(0.0, front + kUpLag * (i - 1) - 416)
                         : 1.1 * (front - kUpLow + kUpLag * i * (1 - u));
        is[i].low = !hero;
    }
    run.parts = home;
    double reach[] = {lead, std::max(text, lead), std::max({line, text, lead})};
    for (int k = 0; k < 3; k++)
        run.part[k] = kPushSpan - std::min<double>(reach[k], rail);
    for (int k = 0; k < 2 && words && (home || lyric_side(sides_[side])); k++) {
        WordEnd e;
        WordLine w;
        if (home_word(k, e, w))
            run.hole[run.holes++] = e.at;
        run.under = home ? under : 0;
    }
    if (Op* o = f.add(OpKind::Group, (uint16_t)(first + swipe_id(1))))
        o->clip = {kScreen.x0, kScreen.y0, rail, kScreen.y1};
    int n0 = f.n;
    scaled_ = pushes_ = true;
    side_ops(f, first, side, kScreen, now, live);
    scaled_ = pushes_ = false;
    if (kb_side(sides_[side]))
        kb_band(f, first, kScreen);
    push_side(f, first, n0, side, is, ni, run);
    f.add(OpKind::End, 0);
}

void Style::lock_status(Frame& f, uint16_t first, Rect view) const
{
    int rail = px_of(tok::rail_x0), head = px_of(tok::rail_statusH), mid = rail / 2;
    int clock = fx_round(fx_mul(fx_int(256), lock_part(kLockStatus, 1)));
    auto part = [&](int id, int x0, int x1, int a) {
        Rect at = Rect{x0, kScreen.y0, x1, head}.intersect(view);
        Op* o = a <= 0 || at.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id));
        if (!o)
            return;
        o->layer = (uint16_t)(kStyP0 + front_);
        o->version = pl_[front_].ver;
        o->stand = pl_[front_].stand();
        o->src = at;
        o->a = a;
    };
    part(kOpPage, mid, rail, 256);
    part(kOpLabelIn, kScreen.x0, mid, clock);
}

void Style::paint_lock(Canvas& c) const
{
    if (c.clip().intersect(kLockWords).empty())
        return;
    draw_line(c, kLockClock, lk_.clock, 0, kLockClockUp, roles_.light, false);
    draw_line(c, kLockDate, lk_.date, 0, kLockClockUp + kLockDateDrop, roles_.text2, false);
}

void Style::push_ops(Frame& f, uint16_t first, int64_t now, bool live) const
{
    PushRow old[kPushRows], is[kPushRows];
    bool swipes = sw_.on, real = !swipes || sw_.goal >= 0, both = real && (!swipes || sw_.seen);
    int from = real ? move_.from : front_, to = move_.to, lat = swipes ? sw_.lat : move_.lat;
    int no = push_rows(from, lat, old), ni = both ? push_rows(to, lat, is) : 0, ans = ms_of(tok::rail_answerMs);
    int page = ms_of(tok::rail_pageMs), wait = page - kPushWait;
    double v = swipes ? swipe_d(frame_now_) / swipe_span() : (double)come_v(now) / kOne, late = 1;
    if (swipes && sw_.late)
        late = (double)soft(std::clamp<int64_t>(now - sw_.seen_at, 0, ans), ans) / kOne;
    fx k = sq_src_ == from && menu_g(now) > 0 ? squeeze_k(now) : kOne;
    bool cross = swipes && real && move_.pic && sides_[from].screen != (int)Screen::Np;
    int c0 = std::min(move_.src.y0, move_.dst.y0), c1 = std::max(move_.src.y1, move_.dst.y1);
    Rect near = move_.words ? move_.word[0].end[0].at : Rect{}, far = move_.words ? move_.word[0].end[1].at : Rect{};
    bool flies = move_.pic && move_.words, beside = flies && far.x0 >= move_.dst.x1;
    int low = move_.src.y1, rest = move_.dst.y1;
    for (int i = 0; i < move_.words; i++) {
        low = std::max(low, move_.word[i].end[0].at.y1);
        rest = std::max(rest, move_.word[i].end[1].at.y1);
    }
    auto passed = [&](int y0, int y1, int y) {
        int t = 0;
        while (t < wait - kPushLast &&
               y0 + fx_round(fx_mul(fx_int(y1 - y0), curve(Curve::Lift, fx_div(fx_int(t), fx_int(wait))))) > y)
            t += kPushStep;
        return std::min(t, wait - kPushLast);
    };
    auto facts = [&](int side) { return sides_[side].view && sides_[side].view->facts; };
    bool lone = both && !move_.pic && move_.words;
    bool rises = lone && !swipes && facts(to), falls = lone && swipes && facts(from) && near.y1 > far.y1;
    auto before = [&](int y) {
        double left = std::cbrt((double)(near.y1 - y) / (near.y1 - far.y1));
        return kPushSpan * std::clamp(v / (kFlyWait + (1 - kFlyWait) * (1 - left)), 0.0, 1.0);
    };
    auto after = [&](int gone) {
        int64_t t = std::clamp<int64_t>(now - move_.at - kPushWait - gone, 0, wait - gone);
        return kPushSpan * (double)soft(t, wait - gone) / kOne;
    };
    auto way = [&](const PushRow& w, bool in) {
        if (in && !swipes && (flies || rises) && w.y0 >= rest && w.y0 < low)
            return after(passed(low, rest, w.y0));
        if (!in && falls && w.y0 >= far.y1 && w.y0 < near.y1)
            return before(w.y0);
        bool last = in && !swipes && beside && far.y0 < w.y1 && far.y1 > w.y0;
        bool met = last || (cross && w.y0 < c1 && w.y1 > c0);
        bool waits = in && swipes && !flies && sides_[to].screen == (int)Screen::Home && w.y0 < far.y1 && w.y1 > far.y0;
        double u = waits ? (v - 0.14) / 0.86 : !met ? v : in ? (v - 0.6) / 0.4 : 2 * v;
        double d = kPushSpan * std::pow(std::clamp(u, 0.0, 1.0), w.pow);
        return last ? std::min(d, after(passed(near.y1, far.y1, far.y1 + kPushCut))) : d;
    };
    auto entry = [&](int side, const PushRow* row, int i) {
        while (i > 0 && row[i].item > 0 && tight_row(sides_[side], row[i].item) && row[i - 1].item == row[i].item - 1)
            i--;
        return row[i];
    };
    for (int i = 0; i < no; i++)
        old[i].d = way(entry(from, old, i), false);
    for (int i = 0; i < ni; i++) {
        is[i].d = way(entry(to, is, i), true);
        for (int j = 0; j < no; j++)
            if (old[j].y0 < is[i].y1 + kPushNear && old[j].y1 > is[i].y0 - kPushNear)
                is[i].d = std::min(is[i].d, old[j].d + kPushGap);
        is[i].d *= late;
    }
    int home = sides_[from].screen == (int)Screen::Home ? from : to, rail = px_of(tok::rail_x0);
    bool bar = real && hero_pair() && home_item(0, home_edge(sides_[home])) > px_of(tok::rail_statusH);
    if (bar && home == from) {
        old[0].d = rail * (double)soft(std::clamp<int64_t>(now - move_.at, 0, kBarOutMs), kBarOutMs) / kOne;
    } else if (bar) {
        double u = swipes ? (v - kBarIn) / (1 - kBarIn) : (double)(now - move_.at - page + ans) / ans;
        fx in = soft(std::lround(ans * std::clamp(u, 0.0, 1.0)), ans);
        is[0].d = kPushSpan - rail + rail * late * in / kOne;
    }
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpHide))) {
        o->src = kScreen;
        o->rgb = roles_.dark;
    }
    bool word = both && move_.words > 0, pic = real && move_.pic, np = sides_[from].screen == (int)Screen::Np;
    auto block = [&](bool in) {
        double part = (double)ans / page, u = std::clamp(in ? (v - 1 + part) / part : v / part, 0.0, 1.0);
        int64_t t = now - move_.at - (in ? page - ans : 0);
        u = swipes ? u : (double)soft(std::clamp<int64_t>(t, 0, ans), ans) / kOne;
        return in ? 1 - u : u;
    };
    for (bool in : {false, true}) {
        if (in && !both)
            break;
        int side = in ? to : from;
        PushRun run{block(in), in, swipes && sw_.side == SwipeSide::Left, !in && k != kOne};
        run.bar = bar && sides_[side].screen == (int)Screen::Home;
        run.count = run.bar ? home_count(sides_[side]) : Rect{};
        run.parts = in && !run.rail && !run.bar && sides_[side].screen == (int)Screen::Home;
        for (int i = 0; i < 3 && ni > 0; i++)
            run.part[i] = is[0].d - kPushGap * i * (1 - is[0].d / kPushSpan);
        for (int i = 0; word && i < move_.words; i++)
            if (const WordEnd& e = move_.word[i].end[in != swipes]; !e.src.empty())
                run.hole[run.holes++] = e.at;
        if (Op* o = f.add(OpKind::Group, (uint16_t)(first + swipe_id(in))))
            o->clip = {kScreen.x0, kScreen.y0, px_of(tok::rail_x0), kScreen.y1};
        int n0 = f.n;
        scaled_ = pushes_ = true;
        side_ops(f, first, side, kScreen, now, live, 0, in ? kOne : k);
        scaled_ = pushes_ = false;
        if ((in || swipes) && kb_side(sides_[side]))
            kb_band(f, first, kScreen);
        else if (!in && !swipes && kb_stands())
            kb_ops(f, first, now);
        push_side(f, first, n0, side, in ? is : old, in ? ni : no, run);
        f.add(OpKind::End, 0);
    }
    if (!real && !running())
        track_ops(f, first, now);
    int64_t t = std::clamp<int64_t>(now - move_.at - kPushWait, 0, wait);
    auto fly = [&](double u) {
        double left = 1 - std::clamp(u, 0.0, 1.0);
        return swipes ? (fx)std::lround(left * left * left * kOne)
                      : curve(Curve::Lift, fx_div(fx_int((int)t), fx_int(wait)));
    };
    if (pic && head_pair()) {
        head_run(f, first, (double)fly(v) / kOne, both ? move_.words : 0,
                 {kScreen.x0, px_of(tok::rail_statusH), px_of(tok::rail_x0), kScreen.y1}, now);
        return;
    }
    const Side& list = sides_[grow_from()];
    auto mid = [](Rect s, Rect d, fx p) {
        return Fly{fx_lerp(fx_int(s.x0), fx_int(d.x0), p), fx_lerp(fx_int(s.y0), fx_int(d.y0), p), 0, p};
    };
    if (pic) {
        fx p = fly(np ? v : (v - kFlyWait) / (1 - kFlyWait));
        int64_t at = swipes ? std::min<int64_t>(page - 1, std::lround(page * (1 - v))) : now - move_.at;
        Rect view = move_.hit == Hit::Hero ? hero_view(grow_from(), now) : push_view(list, move_.src, p);
        if (view.y1 < kScreen.y1)
            view.y1 = fx_round(fx_lerp(fx_int(view.y1), fx_int(move_.dst.y1), p));
        Fly o = mid(move_.src, move_.dst, p);
        o.w = fx_lerp(fx_int(move_.src.x1 - move_.src.x0), fx_int(move_.dst.x1 - move_.dst.x0), p);
        flight_ops(f, first, at, o, view, now);
        bool ring = list.rings && (move_.ring || flown(grow_from(), row_art(list, list.ring_row)));
        if (ring && f.add(OpKind::Group, (uint16_t)(first + kOpRingFills))) {
            int g = px_of(tok::rail_artRing), x = fx_round(o.x), y = fx_round(o.y), w = fx_round(o.w);
            uint16_t id = 0;
            ring_run(f, id, Rect{x, y, x + w, y + w}.grow(g), g, kOne - p, roles_.accent,
                     push_view(list, move_.src, p));
            f.add(OpKind::End, 0);
        }
    }
    for (int k = 0; word && k < move_.words; k++) {
        near = move_.word[k].end[0].at;
        far = move_.word[k].end[1].at;
        bool down = flies && near.x0 >= move_.src.x1 && near.y0 < move_.src.y1 && far.y0 >= move_.dst.y1;
        double u = np ? v : (v - kFlyWait) / (1 - kFlyWait);
        fx p = fly(u), leg = kOne;
        if (down && swipes)
            leg = (fx)std::lround((1 - std::clamp((u - kPushBeside) / (1 - kPushBeside), 0.0, 1.0)) * kOne);
        else if (down)
            leg = soft(std::clamp<int64_t>(now - move_.at, 0, ans), ans);
        int drop = down ? move_.src.y1 - move_.src.y0 : 0;
        Rect view = push_view(list, near, p);
        Fly o = mid({near.x0, near.y0 + drop, near.x1, near.y1 + drop}, far, p);
        o.y -= fx_mul(fx_int(drop), kOne - leg);
        o.w = fx_lerp(fx_int(near.y1 - near.y0), fx_int(far.y1 - far.y0), p);
        view.x1 = px_of(tok::rail_contentX1);
        push_word(f, first, k, o, view);
    }
}

void Style::swipe_ops(Frame& f, uint16_t first, int64_t now, bool live) const
{
    if (sw_.side == SwipeSide::Bottom)
        up_ops(f, first, now, live);
    else if (sw_.goal >= 0 && lyric_pair())
        lyric_run_ops(f, first, now);
    else if (sw_.head)
        queue_run_ops(f, first, now);
    else
        push_ops(f, first, now, live);
}

void Style::queue_run_ops(Frame& f, uint16_t first, int64_t now) const
{
    constexpr double kGone = 0.4, kSigns = 0.75, kTimes = 4;
    bool goes = sides_[move_.from].screen == (int)Screen::Np, both = sw_.seen, list = !goes || both, np = goes || both;
    int ns = goes ? move_.from : move_.to, qs = goes ? move_.to : move_.from;
    int rail = px_of(tok::rail_x0), head = px_of(tok::rail_statusH), x1 = px_of(tok::rail_contentX1);
    int ans = ms_of(tok::rail_answerMs), gap = px_of(tok::rail_timesGap);
    const Side& q = sides_[qs];
    const QueueSet& set = *q.lib.queue;
    const Slot& sl = slots_[line_slot_];
    auto part = [](double v) { return std::clamp(v, 0.0, 1.0); };
    auto px = [](double v) { return (int)std::lround(v); };
    double way = swipe_d(frame_now_) / swipe_span(), u = goes ? way : 1 - way, late = 1;
    if (sw_.late)
        late = (double)soft(std::clamp<int64_t>(now - sw_.seen_at, 0, ans), ans) / kOne;
    int at = set.mark.next >= 0 ? set.mark.next : set.mark.at + 1, top = list_top(q);
    bool same[kNextRest] = {}, pairs = false;
    for (int k = 0; k < kNextRest; k++) {
        const QueueRow* w = queue_at(q, at + k);
        int y = top_of(q, at + k);
        same[k] = w && k < sl.now.next_n && w->track == sl.now.ahead[k].track && y < kScreen.y1 &&
                  y > top - kNextRest * kNextRowH;
        pairs = pairs || same[k];
    }
    int dy = px((pairs ? kNextTop - top_of(q, at) : kQueueWay) * (1 - u)), up = px(kQueueWay * u);
    Rect view{kScreen.x0, px(kNextTop + (top - kNextTop) * u), rail, std::min(kScreen.y1, kNextFoot + up)};
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpHide))) {
        o->src = kScreen;
        o->rgb = roles_.dark;
    }
    auto quad = [&](uint16_t id, uint16_t layer, Rect src, int x, int y, Rect clip, int a) {
        clip = clip.intersect({x, y, x + src.x1 - src.x0, y + src.y1 - src.y0});
        if (Op* o = clip.empty() || a <= 0 ? nullptr : f.add(OpKind::Quad, id)) {
            const Pl& p = pl_[pl_of(layer)];
            o->layer = layer;
            o->version = p.ver;
            o->stand = p.stand();
            o->src = src;
            o->xf = Xform::at(fx_int(x - src.x0), fx_int(y - src.y0));
            o->clip = clip;
            o->a = a;
            if (layer == kStyT)
                o->rgb = roles_.text2;
        }
    };
    quad((uint16_t)(first + kOpPage), (uint16_t)(kStyP0 + move_.from), {kScreen.x0, kScreen.y0, kScreen.x1, head},
         kScreen.x0, kScreen.y0, kScreen, 256);
    if (!f.add(OpKind::Group, (uint16_t)(first + swipe_id(0))))
        return;
    uint16_t id = first;
    auto cover = [&](uint32_t track, int y) {
        Rect art = square(px_of(tok::rail_contentX0), y + px_of(tok::rail_artCoverTop), kNextSide);
        int c = kCells;
        for (int k = kCellRow; k < kCells && (c == kCells || !cell_up(c)); k++)
            if (cells_[k].id == track && cells_[k].track && !cells_[k].card && (c == kCells || cell_up(k)))
                c = k;
        if (art.intersect(view).empty())
            return;
        if (c < kCells) {
            cell_ops(f, id++, c, art, view, 256);
        } else if (Op* o = f.add(OpKind::Fill, id++)) {
            o->src = art;
            o->rgb = roles_.card;
            o->clip = view;
        }
    };
    for (int k = 0, n = std::min(set_rows(sl.now), kNextRest); np && k < n; k++) {
        int y = kNextTop + k * kNextRowH - up, n0 = f.n;
        if (same[k] && list)
            continue;
        if (same[k])
            y = top_of(q, at + k) + dy;
        Rect row = Rect{kScreen.x0, y, rail, y + kNextRowH}.intersect(view);
        next_row_ops(f, id, (uint16_t)(kStyL0 + ns), line_slot_, k, y, row, false);
        next_row_ops(f, id, (uint16_t)(kStyL0 + ns), line_slot_, k, y, row, true);
        if (!same[k])
            lean_ops(f, n0, px(rail * part(u / kGone)), view);
    }
    int lo = std::max(first_row(q) - kNextRest, set.lo), hi = std::min(rows_shown(q), set.lo + (int)set.rows.size());
    for (int r = lo; list && r < hi; r++) {
        int y = top_of(q, r) + dy, k = r - at, n0 = f.n;
        bool mate = k >= 0 && k < kNextRest && same[k];
        if (y + kNextRowH <= view.y0 || y >= view.y1)
            continue;
        double lean = mate || (pairs && (k < 0 || k >= kNextRest)) ? 0 : 1 - part((u - kGone) / (1 - kGone));
        if (goes && !mate)
            lean = std::max(lean, 1 - late);
        const QueueRow& w = *queue_at(q, r);
        Rect row{kScreen.x0, y, rail, y + kNextRowH}, slot = row_slot(q, r);
        int tw = row_right(q, r), nw = mate ? next_time_w(sl, k) : 0, right = x1 - std::max(tw, nw) - gap;
        cover(w.track, y);
        auto text = [&](int from, int to, int a) {
            quad(id++, (uint16_t)(kStyL0 + qs), slot, kScreen.x0, y + kNextDy,
                 row.intersect({from, y, to, y + kNextRowH}).intersect(view), a);
        };
        if (mate) {
            text(kScreen.x0, right, 256);
            if (tw > 0)
                text(x1 - tw, rail, px(256 * part(2 * u - 1)));
            if (np && nw > 0)
                next_row_ops(f, id, (uint16_t)(kStyL0 + ns), line_slot_, k, y,
                             row.intersect({x1 - nw, y, rail, y + kNextRowH}).intersect(view), true,
                             px(256 * part(1 - 2 * u)));
        } else {
            text(kScreen.x0, rail, 256);
        }
        for (int i = 0; q.rings && q.ring_row == r && i < q.rings; i++)
            if (Op* o = f.add(OpKind::Fill, id++)) {
                o->src = {q.ring[i].x0, q.ring[i].y0 + dy, q.ring[i].x1, q.ring[i].y1 + dy};
                o->rgb = roles_.accent;
                o->clip = view;
            }
        lean_ops(f, n0, px(rail * lean), view);
    }
    f.add(OpKind::End, 0);
    if (!f.add(OpKind::Group, (uint16_t)(first + swipe_id(1))))
        return;
    id = first;
    Rect all{kScreen.x0, head, rail, kScreen.y1};
    if (double in = part((u - kSigns) / (1 - kSigns)) * late; list && in > 0) {
        Rect row{kScreen.x0, hero_end(q), rail, hero_end(q) + kCtlH};
        int n0 = f.n, lit = ctl_lit(q);
        for (int i = 0; i < kQueueCtls; i++) {
            if (!(ctl_mask(q) >> i & 1))
                continue;
            ctl_sign(f, id, (uint16_t)(id + 1), square(ctl_x(qs, i, now), row.y0 + (kCtlH - kCtlSide) / 2, kCtlSide),
                     queue_sign(i), lit == i ? roles_.key : roles_.light, 0, row, 0, 0);
            id += 2;
        }
        lean_ops(f, n0, px(rail * (1 - in)), row);
    }
    double turn = part((u * (kRunTop - kRunLow) - kRunTop + kRunTurn) / (kRunTurn - kRunLow));
    if (Rect b[kNpBoxes]; list && turn > 0) {
        int ends[kNpBoxes] = {}, n = page_boxes(q, b, ends);
        if (Rect r = n ? b[n - 1] : Rect{}; !r.empty()) {
            r.x1 = ends[n - 1];
            quad(id++, (uint16_t)(kStyP0 + qs), r, r.x0, r.y0 + px(kUpDrop * (1 - turn)), all,
                 px(256 * turn * late));
        }
    }
    int y0 = np_split(1), sy = np_slot(line_slot_).y0 - kNpLinesTop;
    quad(id++, kStyT, {np_times_x(sl) + gap, y0 + sy, x1, y0 + sy + kTextSlotH}, np_times_x(sl) + gap, y0 - up, all,
         px(256 * part(1 - kTimes * u)));
    f.add(OpKind::End, 0);
    head_run(f, first, u, move_.words, all, now);
}

Rect Style::line_box(int x0, int x1, int base, int px, int line) const
{
    int a = fonts_.ascent(px), d = fonts_.descent(px), h = line ? line : a + d, top = base - a - (h - a - d) / 2;
    return {x0, top, x1, top + h};
}

Rect Style::ink_box(int x0, int x1, int base, const TextStyle& st, const char* s) const
{
    int top = 0, bottom = 0;
    fonts_.ink_rows(st, s, top, bottom);
    return {x0, base + top, x1, base + bottom};
}

std::string Style::hero_title(const std::string& s, int w) const { return fit(kHeroTitle, s, w * 64); }

std::string Style::hero_sub(const std::string& s, int w) const { return fit(kHeroSub, s, w * 64); }

int Style::np_line(const TextStyle& st, const std::string& s, std::string& out, int x1) const
{
    int x0 = px_of(tok::rail_contentX0);
    out = fit(st, s, (x1 - x0) * 64);
    return x0;
}

int Style::hero_boxes(const std::string& title, const std::string& artist, const std::string& third, Rect* out,
                      int* ink, Rect* rows) const
{
    int x0 = px_of(tok::rail_homeTextX), x1 = px_of(tok::rail_contentX1), base = px_of(tok::rail_homeTitleBaseline);
    int line = px_of(tok::rail_homeTitleLine), sub = px_of(tok::rail_homeSub), subline = px_of(tok::rail_homeSubLine);
    auto end = [&](const TextStyle& st, const std::string& s) {
        return x0 + (fonts_.width64(st, s.c_str()) + 63) / 64;
    };
    std::string name = hero_title(title);
    int n = 0, at = px_of(tok::rail_homeArtistBaseline);
    if (!name.empty()) {
        if (ink)
            ink[n] = end(kHeroTitle, name);
        if (rows)
            rows[n] = ink_box(x0, x1, base, kHeroTitle, name.c_str());
        out[n++] = line_box(x0, x1, base, kHeroTitle.px, line);
    }
    if (!artist.empty()) {
        std::string s = ink || rows ? hero_sub(artist) : std::string();
        if (ink)
            ink[n] = end(kHeroSub, s);
        if (rows)
            rows[n] = ink_box(x0, x1, at, kHeroSub, s.c_str());
        out[n++] = line_box(x0, x1, at, sub, subline);
    }
    if (!third.empty()) {
        std::string s = ink || rows ? hero_sub(third) : std::string();
        if (ink)
            ink[n] = end(kHeroSub, s);
        if (rows)
            rows[n] = ink_box(x0, x1, at + subline, kHeroSub, s.c_str());
        out[n++] = line_box(x0, x1, at + subline, sub, subline);
    }
    return n;
}

int Style::np_boxes(const Slot& sl, Boxes& b) const
{
    const Now& n = sl.now;
    int x0 = kScreen.x0, x1 = px_of(tok::rail_contentX1), k = 0;
    int base = px_of(tok::rail_npTitleBaseline), px = px_of(tok::rail_npTitle);
    auto end = [&](const TextStyle& st, const std::string& s, int at, int to) {
        std::string fitted;
        int x = np_line(st, s, fitted, to);
        b.ink[k] = b.fit[k] = fitted.empty() ? x : x + (fonts_.width64(st, fitted.c_str()) + 63) / 64;
        b.rows[k] = ink_box(x0, x1, at, st, fitted.c_str());
    };
    const std::string& title = n.valid ? n.title : np_text(sl);
    const std::string& artist = n.valid ? n.artist : sl.card.subtext;
    b.row = -1;
    b.times_x = x1;
    if (!title.empty()) {
        int top = 0, bottom = 0;
        fonts_.ink_rows(kNpTitle, title.c_str(), top, bottom);
        b.r[k] = line_box(x0, x1, base, px, px_of(tok::rail_npTitleLine));
        b.r[k].y1 = std::max(b.r[k].y1, base + bottom);
        end(kNpTitle, title, base, x1);
        k++;
    }
    if (!artist.empty()) {
        end(kNpArtist, artist, px_of(tok::rail_npArtistBaseline), x1);
        b.r[k++] = line_box(x0, x1, px_of(tok::rail_npArtistBaseline), px_of(tok::rail_npArtist), 0);
    }
    if (n.valid) {
        int at = px_of(tok::rail_npAlbumBaseline);
        std::string run = times_most(n.dur_ms);
        b.times_x = x1 - (tab_w64(kNpTimes, run) + 63) / 64 - px_of(tok::rail_timesGap);
        end(kNpAlbum, n.album_title, at, b.times_x);
        b.ink[k] = x1;
        b.rows[k] = b.rows[k].unite(ink_box(x0, x1, at, kNpTimes, run.c_str()));
        b.r[k++] = line_box(x0, x1, at, px_of(tok::rail_npAlbum), 0);
    }
    b.n = k;
    return k;
}

int Style::np_times_x(const Slot& sl) const
{
    Rect b[kNpBoxes];
    int row = -1;
    track_boxes(sl, true, b, row);
    return sl.boxes[1].times_x;
}

int Style::np_split(int k) const
{
    const int px[kNpQuads] = {px_of(tok::rail_npTitle), px_of(tok::rail_npArtist), px_of(tok::rail_npAlbum)};
    const int base[kNpQuads] = {px_of(tok::rail_npTitleBaseline), px_of(tok::rail_npArtistBaseline),
                                px_of(tok::rail_npAlbumBaseline)};
    return (base[k] + fonts_.descent(px[k]) + base[k + 1] - fonts_.ascent(px[k + 1])) / 2;
}

uint32_t Style::np_ink(const Slot& sl, int box) const
{
    bool title = !(sl.now.valid ? sl.now.title : np_text(sl)).empty();
    bool artist = !(sl.now.valid ? sl.now.artist : sl.card.subtext).empty();
    return title && box == 0 ? roles_.light : artist && box == (title ? 1 : 0) ? roles_.key : roles_.text2;
}

int Style::track_boxes(const Slot& sl, bool on_np, Rect* out, int& row, int* ink, Rect* rows, int* fit) const
{
    Boxes& b = sl.boxes[on_np];
    if (!b.ok && on_np) {
        np_boxes(sl, b);
    } else if (!b.ok) {
        const Now& n = sl.now;
        int nb = n.valid ? hero_boxes(n.title, n.artist, n.album_title, b.r, b.ink, b.rows)
                         : hero_boxes(np_text(sl), sl.card.subtext, "", b.r, b.ink, b.rows);
        int py = px_of(tok::rail_homeProgressY);
        b.row = -1;
        if (line_on(n)) {
            b.r[nb] = {px_of(tok::rail_homeTextX), py, px_of(tok::rail_contentX1), py + px_of(tok::rail_homeRowH)};
            b.rows[nb] = b.r[nb];
            b.ink[nb] = px_of(tok::rail_contentX1);
            b.row = nb++;
        }
        b.n = nb;
        std::copy(b.ink, b.ink + b.n, b.fit);
    }
    b.ok = true;
    std::copy(b.r, b.r + b.n, out);
    if (ink)
        std::copy(b.ink, b.ink + b.n, ink);
    if (rows)
        std::copy(b.rows, b.rows + b.n, rows);
    if (fit)
        std::copy(b.fit, b.fit + b.n, fit);
    row = b.row;
    return b.n;
}

void Style::line_parts(const Slot& sl, bool on_np, LinePart* p) const
{
    const Now& n = sl.now;
    Rect b[kNpBoxes];
    int fit[kNpBoxes] = {}, row = -1, k = 0, x0 = px_of(on_np ? tok::rail_contentX0 : tok::rail_homeTextX);
    track_boxes(sl, on_np, b, row, nullptr, nullptr, fit);
    auto line = [&](int role, const std::string& s) {
        if (s.empty())
            return;
        p[role] = {b[k], x0, fit[k], k, s};
        k++;
    };
    PullPose pose = pull_pose(front_, frame_now_);
    HomePose hp = on_np ? HomePose{} : home_pose(pose);
    auto ride = [&](int role, int dx, int dy, int to) {
        LinePart& q = p[role];
        if (q.r.empty() || !pose.d)
            return;
        q.dx = dx;
        q.dy = dy;
        q.r.x1 = std::min(q.r.x1, to);
        q.x1 = std::min(q.x1, to);
    };
    int hx = hp.x - px_of(tok::rail_homeTextX), x1 = px_of(tok::rail_contentX1);
    line(kLineTitle, n.valid ? n.title : np_text(sl));
    line(kLineArtist, n.valid ? n.artist : sl.card.subtext);
    if (n.valid)
        line(kLineAlbum, n.album_title);
    for (int role : {kLineTitle, kLineArtist, kLineAlbum})
        ride(role, on_np ? 0 : hx, on_np ? -pose.d : hp.dy, on_np ? x1 - pose.d : x1);
}

int Style::line_wipes(bool on_np, LinePart* was, LinePart* is, LineWipe* w) const
{
    line_parts(slots_[tm_.from], on_np, was);
    line_parts(slots_[tm_.to], on_np, is);
    int n = -1, head = -1, end = 0;
    if (on_np)
        was[kLineAlbum].r.x1 = is[kLineAlbum].r.x1 =
            std::min(np_times_x(slots_[tm_.from]), np_times_x(slots_[tm_.to])) + px_of(tok::rail_timesGap) -
            pull_pose(front_, frame_now_).d;
    for (int i = 0; i < kLineRoles; i++) {
        const LinePart &a = was[i].r.empty() ? is[i] : was[i], &b = is[i].r.empty() ? a : is[i];
        if (a.r.empty())
            continue;
        Rect u{std::min(a.x0 + a.dx, b.x0 + b.dx), std::min(a.r.y0 + a.dy, b.r.y0 + b.dy),
               std::max(a.x1 + a.dx, b.x1 + b.dx), std::max(a.r.y1 + a.dy, b.r.y1 + b.dy)};
        bool still = was[i].text == is[i].text && a.x1 == b.x1 && a.r.y0 == b.r.y0 && a.r.y1 == b.r.y1;
        bool joins = !still && head >= 0 && u.y0 < w[head].box.y1;
        if (!joins)
            n++;
        if (still)
            continue;
        if (joins) {
            w[head].box = w[head].box.unite(u);
            w[i].head = head;
            continue;
        }
        head = i;
        w[i] = {u, i, ms_of(tok::rail_swapGap) * n};
        end = w[i].start + ms_of(tok::rail_wipeMs);
    }
    return end;
}

int Style::page_boxes(const Side& sd, Rect* out, int* ink, Rect* rows) const
{
    Boxes& b = sd.lines;
    if (!b.ok) {
        std::string title, artist, third;
        bool text = (!artist_side(sd) || sd.face) && album_text(sd, title, artist, third);
        b.n = text ? hero_boxes(title, artist, third, b.r, b.ink, b.rows) : 0;
        for (int i = 0, x0 = px_of(tok::rail_contentX0); text && artist_side(sd) && !sd.face_low && i < 2; i++) {
            const TextStyle& st = i ? kTextValue : kNpTitle;
            int base = px_of(i ? tok::rail_npArtistBaseline : tok::rail_npTitleBaseline);
            std::string line;
            np_line(st, i ? artist + ", " + third : title, line, edge_of(sd));
            b.r[i] = line_box(x0, px_of(tok::rail_contentX1), base, st.px, 0);
            b.ink[i] = x0 + (fonts_.width64(st, line.c_str()) + 63) / 64;
            b.rows[i] = ink_box(x0, px_of(tok::rail_contentX1), base, st, line.c_str());
            b.n = i + 1;
        }
        b.ok = true;
    }
    std::copy(b.r, b.r + b.n, out);
    if (ink)
        std::copy(b.ink, b.ink + b.n, ink);
    if (rows)
        std::copy(b.rows, b.rows + b.n, rows);
    return b.n;
}

void Style::flight_ops(Frame& f, uint16_t first, int64_t t, const Fly& at, Rect view, int64_t now) const
{
    int ms = px_of(tok::rail_pageMs), fc = flight_cell();
    Rect c = cell_box(fc);
    fx x = at.x, y = at.y, w = at.w, p = at.p, scale = fx_div(w, fx_int(c.x1 - c.x0));
    int gain = 256 - fx_round(fx_mul(fx_mul(move_.dip, kOne - p), fx_int(kDipTone)));
    bool shows = cell_shows(fc);
    if (move_.near >= 0 && t < ms) {
        int cut = fx_round(x) + fx_round(fx_mul(w, soft(t, ms)));
        for (int i = 0; i < 2; i++) {
            Rect b = cell_box(i ? move_.far : move_.near);
            fx k = fx_div(w, fx_int(b.x1 - b.x0));
            Rect clip{i ? fx_round(x) : kScreen.x0, kScreen.y0, i ? cut : kScreen.x1, view.y1};
            if (Op* o = clip.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + (i ? kOpHide : kOpFly)))) {
                o->layer = kStyArt;
                o->version = art_take(i ? move_.far : move_.near);
                o->src = b;
                o->xf = Xform::at(x - fx_mul(k, fx_int(b.x0)), y - fx_mul(k, fx_int(b.y0)));
                o->xf.scale = k;
                o->sample = Sample::Linear;
                o->gain = gain;
                o->clip = clip;
            }
        }
    } else if (int64_t u = frame_now_ - wipe_.at; wipe_.at >= 0 && u < ms + ms_of(tok::rail_stripLag) && t < ms &&
               shows && cell_shows(wipe_.cell) && cells_[wipe_.cell].id == wipe_.id) {
        int side = fx_round(w), x0 = fx_round(x), y0 = fx_round(y);
        Rect all{x0, y0, x0 + side, y0 + side}, in = strip_cut(all, u - ms_of(tok::rail_stripLag), wipe_.prev);
        for (int i = 0; i < 2; i++) {
            Rect b = cell_box(i ? fc : wipe_.cell);
            fx k = fx_div(w, fx_int(b.x1 - b.x0));
            Op* o = i && in.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + (i ? kOpStripCover : kOpFly)));
            if (!o)
                continue;
            o->layer = kStyArt;
            o->version = art_take(i ? fc : wipe_.cell);
            o->src = b;
            o->xf = Xform::at(x - fx_mul(k, fx_int(b.x0)), y - fx_mul(k, fx_int(b.y0)));
            o->xf.scale = k;
            o->sample = Sample::Linear;
            o->gain = gain;
            o->clip = i ? in.intersect(view) : view;
            if (!i)
                strip_key(f, first, all, view, u, wipe_.prev, wipe_.key);
        }
    } else if (Op* o = t < ms && !cells_[fc].lost
                           ? f.add(shows ? OpKind::Quad : OpKind::Fill, (uint16_t)(first + kOpFly))
                           : nullptr) {
        o->clip = view;
        if (!shows) {
            o->src = {fx_round(x), fx_round(y), fx_round(x) + fx_round(w), fx_round(y) + fx_round(w)};
            o->rgb = roles_.card;
        } else {
            o->layer = kStyArt;
            o->version = art_take(fc);
            o->src = c;
            o->xf = Xform::at(x - fx_mul(scale, fx_int(c.x0)), y - fx_mul(scale, fx_int(c.y0)));
            o->xf.scale = scale;
            o->sample = Sample::Linear;
            o->gain = gain;
        }
    }
    int hero = hero_src().cell, over = kBlendW * kOne - w;
    bool lands = (hero_pair() || head_pair()) && move_.near < 0 && t < ms;
    if (lands && over > 0 && fc != hero && card_cell(fc, hero, kHeroSide) == hero)
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpFlyRing))) {
            Rect b = cell_box(hero);
            fx k = fx_div(w, fx_int(b.x1 - b.x0));
            o->layer = kStyArt;
            o->version = art_take(hero);
            o->src = b;
            o->xf = Xform::at(x - fx_mul(k, fx_int(b.x0)), y - fx_mul(k, fx_int(b.y0)));
            o->xf.scale = k;
            o->sample = Sample::Linear;
            o->gain = gain;
            o->a = std::min(256, (int)((int64_t)over * 256 / ((kBlendW - kHeroSide) * kOne)));
            o->clip = view;
        }
    bool bare = grow_from() == move_.to && !flight_veiled() && sides_[move_.from].screen == (int)Screen::Np;
    bool own = sides_[grow_from()].screen == (int)Screen::Np;
    if (flight_veiled() || ((bare || own) && t < ms))
        if (int a = veil(now))
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFlyVeil))) {
                o->clip = view;
                o->src = veil_box({fx_round(x), fx_round(y), fx_round(x) + fx_round(w), fx_round(y) + fx_round(w)}, a);
                o->rgb = roles_.dark;
                bool up = sw_.on && sw_.side == SwipeSide::Bottom && sides_[move_.from].screen != (int)Screen::Np;
                int part = up ? fx_round(fx_mul(fx_int(256), kOne - p)) : 256;
                o->a = kVeilA * (bare || own ? 256 - fade_a(bare ? ms - t : t) : part) / 256;
                o->veil = true;
            }
}

int Style::fade_a(int64_t t) const
{
    int fade = ms_of(tok::rail_panelMs);
    fx p = curve(Curve::Soft, fx_div(fx_int((int)std::min<int64_t>(t, fade)), fx_int(fade)));
    return fx_round(fx_mul(fx_int(256), p));
}

void Style::np_ops(Frame& f, uint16_t first, int side, Rect band, int64_t now, bool) const
{
    const Side& sd = sides_[side];
    Rect view{kScreen.x0, px_of(tok::rail_statusH), px_of(tok::rail_x0), kScreen.y1};
    if (sd.narrow && tm_.at < 0)
        narrow_rows_ops(f, first, (uint16_t)(kStyL0 + side), 256, now,
                        narrow_dx(side, px_of(tok::rail_nextTextX), now));
    np_lines(f, first, side, band, now);
    np_cover(f, first, side, now);
    press_ops(f, first, side, view, false, now);
    next_ops(f, first, side, now);
    press_ops(f, first, side, view, true, now);
    fold_ops(f, first, side, view, now);
}

int Style::np_dy(int side, int64_t now) const
{
    return fold_dy(side, -1, now);
}

void Style::np_lines(Frame& f, uint16_t first, int side, Rect band, int64_t now) const
{
    const Roles& r = roles_;
    Rect s = np_slot(line_slot_);
    const Pl& pl = pl_[pl_of(kStyT)];
    const Side& sd = sides_[side];
    PullPose pose = pull_pose(side, now);
    int rx0 = px_of(tok::rail_x0);
    if (pose.fit) {
        uint16_t layer = (uint16_t)(kStyL0 + narrow_);
        const Pl& np = pl_[pl_of(layer)];
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpNpLines))) {
            o->layer = layer;
            o->version = np.ver;
            o->stand = np.stand();
            o->src = {kScreen.x0, kNpLinesTop, rx0, kNextTop};
            o->xf = Xform::at(0, fx_int(-pose.d));
            o->clip = {kScreen.x0, kNpLinesTop - pose.d, rx0, kNextTop - pose.d};
        }
        heard_label(f, first, -pose.d, {kScreen.x0, px_of(tok::rail_statusH), rx0, kScreen.y1});
        return;
    }
    Rect lb[kNpBoxes];
    int row = -1, nl = track_boxes(slots_[line_slot_], true, lb, row);
    int ab = slots_[line_slot_].now.valid ? nl - 1 : -1, dy = np_dy(side, now) - pose.d;
    int times = pose.d > 0 && ab >= 0 ? np_times_x(slots_[line_slot_]) : 0;
    Rect view{kScreen.x0, px_of(tok::rail_statusH), rx0, kScreen.y1};
    bool counts = ab >= 0 && !sd.narrow && seek_runs(now);
    if (counts && f.add(OpKind::Group, (uint16_t)(first + kOpTimes))) {
        line_times(f, first, true, {line_slot_, line_slot_, sk_.from, counting(now).p}, dy, kScreen, r.text2);
        f.add(OpKind::End, 0);
    }
    for (int k = 0, y = kNpLinesTop; k < kNpQuads && tm_.at < 0 && !sd.narrow; k++) {
        int y1 = k + 1 < kNpQuads ? np_split(k) : kNextTop;
        uint16_t id = (uint16_t)(first + (k ? kOpNpLine + k - 1 : kOpNpLines));
        Rect clip = Rect{kScreen.x0, y + dy, rx0, y1 + dy}.intersect(view);
        if (k == kNpQuads - 1 && counts)
            clip.x1 = std::min(clip.x1, np_times_x(slots_[line_slot_]) + px_of(tok::rail_timesGap) - pose.d);
        auto line = [&](uint16_t at, int x0, int x1, int dx) {
            Rect c = clip.intersect({x0 + dx, clip.y0, x1 + dx, clip.y1});
            if (Op* o = y < band.y1 && y1 > band.y0 && !c.empty() ? f.add(OpKind::Quad, at) : nullptr) {
                o->layer = kStyT;
                o->version = pl.ver;
                o->stand = pl.stand();
                o->src = {s.x0 + x0, s.y0 + y - kNpLinesTop, s.x0 + x1, s.y0 + y1 - kNpLinesTop};
                o->xf = Xform::at(fx_int(dx - s.x0), fx_int(kNpLinesTop - s.y0 + dy));
                o->clip = c;
                o->rgb = k == 0 ? r.light : k == 1 ? r.key : r.text2;
            }
        };
        bool split = times > 0 && k == kNpQuads - 1;
        line(id, kScreen.x0, split ? times - pose.d : kPortraitW, 0);
        if (split && !counts)
            line((uint16_t)(first + kOpTrack), times, px_of(tok::rail_contentX1), -pose.d);
        y = y1;
    }
    heard_label(f, first, dy, view.intersect(band));
}

void Style::heard_label(Frame& f, uint16_t first, int dy, Rect clip) const
{
    if (nothing(slots_[line_slot_]) && slots_[line_slot_].now.heard_n && home_words_)
        home_word(f, (uint16_t)(first + kOpHomeWord + kHomeRecent), kHomeRecent, kFaceEnd + dy, 256, clip);
}

void Style::np_page(Frame& f, uint16_t first, int side) const
{
    constexpr Rect kArt = np_art();
    constexpr Rect kParts[] = {{kScreen.x0, kScreen.y0, kScreen.x1, kArt.y0},
                               {kScreen.x0, kArt.y0, kArt.x1, kArt.y1},
                               {kArt.x1, kArt.y0, kScreen.x1, kArt.y1},
                               {kScreen.x0, kArt.y1, kScreen.x1, kScreen.y1}};
    uint16_t id = kOpPage;
    for (const Rect& part : kParts) {
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + id))) {
            o->layer = (uint16_t)(kStyP0 + side);
            o->version = pl_[side].ver;
            o->stand = pl_[side].stand();
            o->src = o->clip = part;
            o->blend = Blend::Ground;
        }
        id = id == kOpPage ? kOpNpPage : (uint16_t)(id + 1);
    }
}

void Style::np_cover(Frame& f, uint16_t first, int side, int64_t now, bool stands) const
{
    if (!stands && flown(side, np_art()))
        return;
    int dy = np_dy(side, now), d = pull_pose(side, now).d;
    Rect art = np_art(), view{kScreen.x0, dy ? px_of(tok::rail_statusH) : kScreen.y0, kScreen.x1, kScreen.y1};
    art.x1 -= d;
    art.y0 += dy;
    art.y1 += dy - d;
    if (nine_on()) {
        if (shown_.home.songs[kRecentCells - 1].thing == Thing::None)
            cell_ops(f, (uint16_t)(first + kOpNpCell), np_cell_[0], art, view, 256);
        else
            nine_ops(f, first, art, view);
        return;
    }
    bool under = pull_track(side) && now - tm_.at >= ms_of(tok::rail_pageMs) && !track_squares() &&
                 !cells_[np_cell_[0]].lost, tracks = tm_.to >= 0;
    const Now& was = slots_[tm_.from].now;
    Look look = shown_.now.phone && !shown_.now.phone_key ? Look::Square : Look::Cover;
    if (tracks)
        look = was.valid && was.phone && !was.phone_key ? Look::Square : Look::Cover;
    else if (side == front_ && !running() && cl_.known)
        look = cl_.look;
    if (look == Look::Square && !under) {
        square_ops(f, (uint16_t)(first + kOpNpCell), (uint16_t)(first + kOpNpName), art, side, view, -d / 2);
    } else if (look == Look::Card) {
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpNpCell))) {
            o->src = art;
            o->rgb = roles_.card;
            o->clip = view;
        }
    } else if (!under) {
        cell_ops(f, (uint16_t)(first + kOpNpCell), tracks ? tm_.np_from : np_cell_[0], art, view, 256);
    }
    if (!tracks && look != Look::Cover && cover_runs(now) && side == front_) {
        int64_t t = now - cl_.at;
        strip_key(f, first, art, view, t, false, roles_.key);
        if (Rect c = strip_cut(art, t - ms_of(tok::rail_stripLag), false); !c.empty())
            cell_ops(f, (uint16_t)(first + kOpStripCover), np_cell_[0], art, c.intersect(view), 256);
    }
    bool growing = running() && move_.pic && side == move_.to;
    bool leaving = running() && move_.pic && side == move_.from && flight_veiled();
    if (int a = growing || leaving || under ? 0 : veil(now))
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpNpVeil))) {
            o->src = veil_box(art, a);
            o->rgb = roles_.dark;
            o->a = kVeilA;
            o->veil = true;
            o->clip = view;
        }
}

int Style::rows_shift_dy(int64_t now) const
{
    if (tm_.at < 0 || !tm_.shift)
        return 0;
    int strip = ms_of(tok::rail_pageMs), lag = ms_of(tok::rail_stripLag);
    fx q = soft(std::clamp<int64_t>(now - tm_.at - lag, 0, strip), strip);
    return fx_round(fx_mul(fx_int(tm_.shift * kNextRowH), kOne - q));
}

int64_t Style::swap_end(int k) const
{
    int gap = ms_of(tok::rail_swapGap), ms = ms_of(tok::rail_pageMs);
    if (tm_.at >= 0) {
        if (row_late(k))
            return tm_.at + late_at(k) + ms;
        const Slot &a = slots_[tm_.from], &b = slots_[tm_.to];
        int p = k + tm_.shift;
        bool both = p >= 0 && p < set_rows(a.now) && k < set_rows(b.now);
        bool holds = both && same_row(a.now, p, b.now, k);
        if (!tm_.shift)
            return holds ? -1 : tm_.at + gap + rp_.end;
        return holds || (tm_.shift && !both) ? -1 : tm_.at + gap * (kNpQuads + k) + ms;
    }
    if (rv_.at < 0 || rv_.to < 0)
        return -1;
    const Slot &a = slots_[line_slot_], &b = slots_[rv_.to];
    bool holds = k < set_rows(a.now) && k < set_rows(b.now) && same_row(a.now, k, b.now, k);
    return holds ? -1 : rv_.end;
}

const Style::RowsPlan* Style::plan_at(int64_t now, int64_t& t) const
{
    if (rv_.at >= 0 && rv_.to >= 0) {
        t = rows_t(now);
        return &rp_;
    }
    t = std::min(now, tm_.end) - tm_.at - ms_of(tok::rail_swapGap);
    return tm_.at >= 0 && !tm_.shift ? &rp_ : nullptr;
}

bool Style::plan_time(int k, bool carried, int64_t now, int& x, fx& p, bool& late) const
{
    int64_t t = 0;
    const RowsPlan* r = plan_at(now, t);
    int ms = ms_of(tok::rail_answerMs);
    x = 0;
    if (!r || k >= r->n || r->to[k] == k)
        return true;
    auto part = [&](int64_t from) { return soft(std::clamp<int64_t>(t - from, 0, ms), ms); };
    bool leaves = r->to[k] == kRowAway, comes = r->from[k] == kRowAway;
    if (leaves && comes && carried)
        return false;
    bool out = comes ? !leaves || t < r->new_at[k] : leaves && !carried && t < r->back;
    if (out) {
        int from = leaves ? r->old_at[k] : 0;
        x = fx_round(fx_mul(fx_int(kTimeOut), part(from)));
        p = 0;
        late = false;
        return t < from + ms;
    }
    int from = comes ? r->new_at[k] : r->back;
    if (!leaves)
        return true;
    x = fx_round(fx_mul(fx_int(kTimeOut), kOne - part(from)));
    p = kOne;
    late = true;
    return t >= from;
}

void Style::lean_ops(Frame& f, int from, int d, Rect cut) const
{
    constexpr int kMost = 8;
    int n = std::min(f.n - from, kMost);
    if (d <= 0 || n <= 0)
        return;
    Op was[kMost];
    std::copy(f.ops + from, f.ops + from + n, was);
    f.n = from;
    if (d >= cut.x1)
        return;
    Tilt t = tilt_of(d, cut.x1);
    for (int i = 0; i < n; i++) {
        Op& o = was[i];
        Rect at = o.kind == OpKind::Quad ? xform_bounds(o.xf, o.src) : o.src, r = at.intersect(o.clip).intersect(cut);
        if (r.empty() || cut.x1 - r.x0 <= t.slide)
            continue;
        if (o.kind == OpKind::Fill)
            tilt_fill(f, o, r, t, true, cut);
        else if (same_rect(r, at) || trim_src(o, r, 0))
            tilt_quad(f, o, t, true, cut);
    }
}

Rect Style::next_drawn(int k, int64_t now) const
{
    Rect r = next_row(k);
    int d = rows_shift_dy(now);
    return {r.x0, r.y0 + d, r.x1, r.y1 + d};
}

void Style::next_parts(const Slot& sl, int k, int y, Rect* b, int tx, int x1, int side) const
{
    for (int i = 0; i < 4; i++)
        b[i] = {};
    if (k >= set_rows(sl.now))
        return;
    int x0 = px_of(tok::rail_contentX0);
    if (!row_song(sl.now, k)) {
        b[1] = line_box(x0, x1, y + px_of(tok::rail_nextEndBaseline), kNextSub.px, 0);
        return;
    }
    int tw = next_time_w(sl, k), cut = tw > 0 ? x1 - tw - px_of(tok::rail_timesGap) : x1;
    b[0] = square(x0, y + (kNextRowH - side) / 2, side);
    b[1] = line_box(tx, cut, y + px_of(tok::rail_nextTitleBaseline), kNextTitle.px, 0);
    b[2] = line_box(tx, cut, y + px_of(tok::rail_nextSubBaseline), kNextSub.px, 0);
    if (tw > 0)
        b[3] = line_box(x1 - tw, x1, y + px_of(tok::rail_nextTitleBaseline), kNpTimes.px, 0);
}

int Style::next_x(const Side& sd) const
{
    int tx = px_of(tok::rail_nextTextX), side = kNextSide * (kPullX1 - px_of(tok::rail_contentX0)) / kNpSide;
    return sd.narrow == kPullX1 ? tx - kNextSide + side : side_x(sd, tx);
}

void Style::next_row_ops(Frame& f, uint16_t& id, uint16_t layer, int set, int k, int y, Rect clip, bool text, int a,
                         int dx, int side) const
{
    const Now& n = slots_[set].now;
    if (clip.empty() || a <= 0 || k >= set_rows(n))
        return;
    if (!text) {
        if (!row_song(n, k))
            return;
        Rect art = square(px_of(tok::rail_contentX0), y + (kNextRowH - side) / 2, side);
        if (art.intersect(clip).empty())
            return;
        if (int c = next_cell(n.ahead[k].track); c >= 0) {
            cell_ops(f, id++, c, art, clip, a);
        } else if (Op* o = f.add(OpKind::Fill, id++)) {
            o->src = art;
            o->rgb = roles_.card;
            o->clip = clip;
            o->a = a;
        }
        return;
    }
    const Pl& p = pl_[pl_of(layer)];
    Rect s = next_slot(set, k);
    if (Op* o = f.add(OpKind::Quad, id++)) {
        o->layer = layer;
        o->version = p.ver;
        o->stand = p.stand();
        o->src = s;
        o->xf = Xform::at(fx_int(dx), fx_int(y + kNextDy - s.y0));
        o->clip = clip;
        o->a = a;
    }
}

void Style::next_ops(Frame& f, uint16_t first, int side, int64_t now) const
{
    constexpr uint16_t kNextIds = 10;
    static_assert(3 * kLineRoles <= kNextIds, "a track change's lines take the ids before the rows' in their Group");
    const Side& sd = sides_[side];
    PullPose pose = pull_pose(side, now);
    int rx0 = px_of(tok::rail_x0), ms = ms_of(tok::rail_pageMs), d = pose.d;
    int small = kNextSide * (kNpSide - d) / kNpSide, tdx = small - kNextSide, room = d ? px_of(tok::rail_timesGap) : 0;
    int tx = px_of(tok::rail_nextTextX) + tdx, x1 = px_of(tok::rail_contentX1) - d;
    Rect clip{kScreen.x0, std::max(kNextTop - d + fold_dy(side, -1, now), px_of(tok::rail_statusH)), d ? x1 : rx0,
              d ? kScreen.y1 : kNextFoot};
    bool lines = pull_track(side) && !pull_card(now).on;
    Op* g = f.add(OpKind::Group, (uint16_t)(first + kOpNpRows));
    if (!g)
        return;
    int64_t pt = 0;
    const RowsPlan* plan = plan_at(now, pt);
    int hinge = open_left(now);
    g->clip = lines ? Rect{kScreen.x0, kScreen.y0, rx0, clip.y1} : clip;
    if (plan)
        g->clip.x1 = std::max(g->clip.x1, hinge);
    uint16_t id = (uint16_t)(first + kNextIds), layer = (uint16_t)(kStyL0 + side);
    bool text = !sd.narrow;
    Count count = text ? counting(now) : Count{};
    auto rest = [&](int set, int k, int wide, int lo, int hi) {
        int y = next_y(wide, pose), tw = d && count.a < 0 ? next_time_w(slots_[set], k) : 0;
        Rect row = Rect{kScreen.x0, y, rx0, y + kNextRowH}.intersect(clip);
        next_row_ops(f, id, layer, set, k, y, row, false, 256, 0, small);
        if (!text || row.empty())
            return;
        if (pose.fit) {
            uint16_t thin = (uint16_t)(kStyL0 + narrow_);
            const Pl& p = pl_[pl_of(thin)];
            Rect s{kScreen.x0, kPullNext.y0 + k * kNextRowH, rx0, kPullNext.y0 + (k + 1) * kNextRowH};
            if (Op* o = f.add(OpKind::Quad, id++)) {
                o->layer = thin;
                o->version = p.ver;
                o->stand = p.stand();
                o->src = s;
                o->xf = Xform::at(0, fx_int(y - s.y0));
                o->clip = row;
            }
            return;
        }
        bool song = row_song(slots_[set].now, k);
        Rect left = tw > 0 ? row.intersect({kScreen.x0, y, x1 - tw - room, y + kNextRowH}) : row;
        left.x1 = std::min(left.x1, times_left(count, lo, hi, d) - room);
        next_row_ops(f, id, layer, set, k, y, left, true, 256, song ? tdx : 0);
        if (tw > 0)
            next_row_ops(f, id, layer, set, k, y, row.intersect({x1 - tw, y, x1, y + kNextRowH}), true, 256, -d);
    };
    auto part = [&](int set, int k, int y, Rect bx, int i, fx p, bool in) {
        int roll = fx_round(fx_mul(fx_int(bx.y1 - bx.y0), in ? kOne - p : -p));
        Rect own{bx.x0, bx.y0 + roll, bx.x1, bx.y1 + roll};
        int dx = row_song(slots_[set].now, k) ? tdx : 0;
        if (!bx.empty() && (i == 0 || text))
            next_row_ops(f, id, layer, set, k, y + roll, own.intersect(bx).intersect(clip), i != 0, 256, dx, small);
    };
    auto swap = [&](int a, int pk, int b, int k, int wide, int64_t t, int start) {
        if (t <= start || t >= start + ms) {
            rest(t <= start ? a : b, t <= start ? pk : k, wide, k, k);
            return;
        }
        int y = next_y(wide, pose);
        Rect pa[4], pb[4];
        next_parts(slots_[a], pk, y, pa, tx, x1, small);
        next_parts(slots_[b], k, y, pb, tx, x1, small);
        fx p = soft(std::clamp<int64_t>(t - start, 0, ms), ms);
        for (int i = 0, left = times_left(count, k, k, d) - room; i < 3; i++) {
            pa[i].x1 = std::min(pa[i].x1, left);
            pb[i].x1 = std::min(pb[i].x1, left);
            part(a, pk, y, pa[i], i, p, false);
            part(b, k, y, pb[i], i, p, true);
        }
    };
    auto leans = [&](int set, int k, int wide, int lean) {
        int y = next_y(wide, pose), tw = d ? next_time_w(slots_[set], k) : 0, n0 = f.n;
        Rect row{kScreen.x0, y, std::max(clip.x1, hinge), y + kNextRowH};
        row = row.intersect({kScreen.x0, clip.y0, row.x1, clip.y1});
        if (lean >= hinge || row.empty())
            return;
        next_row_ops(f, id, layer, set, k, y, row, false, 256, 0, small);
        if (text) {
            Rect left = tw > 0 ? row.intersect({kScreen.x0, y, x1 - tw - room, y + kNextRowH}) : row;
            next_row_ops(f, id, layer, set, k, y, left, true, 256, row_song(slots_[set].now, k) ? tdx : 0);
        }
        if (text && tw > 0)
            next_row_ops(f, id, layer, set, k, y, row.intersect({x1 - tw, y, x1, y + kNextRowH}), true, 256, -d);
        lean_ops(f, n0, lean, {kScreen.x0, clip.y0, hinge, clip.y1});
    };
    auto place = [&](int k) { return next_row(k).y0 + (tm_.at < 0 ? fold_dy(side, k, now) : 0); };
    auto planned = [&](int a, int b) {
        int in = ms_of(tok::rail_panelMs);
        auto share = [&](int at, int len) { return soft(std::clamp<int64_t>(pt - at, 0, len), len); };
        for (int k = 0; k < plan->n; k++) {
            int j = plan->to[k];
            fx p = share(plan->old_at[k], plan->old_ms[k]);
            if (j == kRowAway)
                leans(a, k, place(k), fx_round(fx_mul(fx_int(hinge), p)));
            else if (j >= 0)
                rest(b, j, fx_round(fx_lerp(fx_int(place(k)), fx_int(place(j)), p)), std::min(j, k), std::max(j, k));
        }
        for (int j = 0; j < plan->n; j++)
            if (plan->from[j] == kRowAway)
                leans(b, j, place(j), fx_round(fx_mul(fx_int(hinge), kOne - share(plan->new_at[j], in))));
        for (int k = plan->n; k < set_rows(slots_[b].now); k++)
            rest(b, k, place(k), k, k);
    };
    int64_t t = tm_.at >= 0 ? std::min(now, tm_.end) - tm_.at : 0;
    int strip = ms_of(tok::rail_pageMs), lag = ms_of(tok::rail_stripLag), dy = 0;
    if (tm_.at >= 0 && tm_.shift)
        dy = -fx_round(fx_mul(fx_int(tm_.shift * kNextRowH), soft(std::clamp<int64_t>(t - lag, 0, strip), strip)));
    bool carry = press_.next && press_.carry && press_.side == side && press_.row >= 0 && tm_.at >= 0 && text;
    int py = !carry ? 0 : press_waits() ? next_drawn(press_.row, now).y0 : next_row(press_.row).y0 + dy, pa = 0;
    Rect pb;
    if (carry) {
        int fade = ms_of(tok::rail_answerMs), inset = px_of(tok::rail_focusInset), end = strip + lag;
        pa = press_waits() || t < end - fade
                 ? 256
                 : fx_round(fx_mul(fx_int(256), kOne - soft(std::min<int64_t>(t - end + fade, fade), fade)));
        pb = Rect{press_left(now), py + inset, rx0, py + kNextRowH - inset}.intersect(clip);
        if (Op* o = pa > 0 && !pb.empty() ? f.add(OpKind::Fill, id++) : nullptr) {
            o->src = pb;
            o->wipe = true;
            o->rgb = roles_.key;
            o->a = pa;
            press_drawn_ = pb;
        }
    }
    if (tm_.at >= 0 && text) {
        const Slot &a = slots_[tm_.from], &b = slots_[tm_.to];
        int na = set_rows(a.now), nb = set_rows(b.now), s = tm_.shift;
        if (s) {
            for (int p = 0; p < na; p++) {
                int y = next_row(p).y0 + dy, j = p - s;
                if (j < 0 || j >= kNextRows || !row_late(j) || t < late_at(j))
                    rest(tm_.from, p, y, std::min(p, j), std::max(p, j));
            }
            for (int j = 0; j < kNextRows; j++) {
                int p = j + s;
                if (row_late(j) && t >= late_at(j))
                    swap(tm_.from, p, tm_.to, j, next_row(j).y0, t, late_at(j));
                else if (j < nb && (p < 0 || p >= kNextRows))
                    rest(tm_.to, j, next_row(p).y0 + dy, std::min(p, j), std::max(p, j));
            }
        } else {
            planned(tm_.from, tm_.to);
        }
    } else if (rv_.at >= 0 && rv_.to >= 0) {
        planned(line_slot_, rv_.to);
    } else if (tm_.at < 0) {
        for (int k = 0, n = set_rows(slots_[line_slot_].now); k < n; k++)
            rest(line_slot_, k, next_row(k).y0 + fold_dy(side, k, now), k, k);
    }
    int cj = press_waits() ? press_.row : press_.row - tm_.shift;
    bool swaps = cj >= 0 && cj < kNextRows && now < swap_end(cj);
    if (carry && pa > 0 && !pb.empty() && press_.whole && press_.painted >= 0 && !swaps)
        if (Op* o = f.add(OpKind::Quad, id++)) {
            const Pl& p = pl_[kPlText2];
            o->layer = kStyText2;
            o->version = p.ver;
            o->stand = p.stand();
            o->src = kPressSlot;
            o->xf = Xform::at(fx_int(px_of(tok::rail_contentX0) - kPressSlot.x0), fx_int(py + kNextDy - kPressSlot.y0));
            o->clip = pb;
            o->clip.x1 = std::min(pb.x1, times_left(count, std::min(press_.row, cj), std::max(press_.row, cj)));
            o->a = pa;
        }
    if (count.a >= 0 && (narrow_ < 0 || menu_g(now) <= 0)) {
        bool held = !carry && !press_.carry && !running() && press_.side == side && press_band(now, pb);
        next_times(f, id, side, count, clip, carry || held ? pb.intersect(clip) : Rect{}, roles_.on_key,
                   carry ? pa : 256, now);
    }
    if (lines)
        track_lines(f, first, id, now);
    f.add(OpKind::End, 0);
}

int Style::next_y(int y, const PullPose& p) const
{
    if (!p.d)
        return y;
    int below = kPortraitH - px_of(tok::rail_artCoverTop) - kNextFoot;
    int past = std::clamp(y - next_row(kNextRest - 1).y0, 0, kNextRowH) * below / kNextRowH;
    return y - p.d + fx_round(fx_mul(fx_int(past), kOne - p.s));
}

bool Style::seek_runs(int64_t now) const
{
    return runs(sk_.at, now, ms_of(tok::rail_pageMs) + ms_of(tok::rail_stripLag)) && !busy() && tm_.at < 0 &&
           rv_.at < 0 && menu_g(now) <= 0;
}

Style::Count Style::counting(int64_t now) const
{
    int strip = ms_of(tok::rail_pageMs), lag = ms_of(tok::rail_stripLag);
    auto run = [&](int a, int b, int64_t second, int64_t at) {
        int64_t t = now - at - lag;
        return Count{a, b, second, soft(std::clamp<int64_t>(t, 0, strip), strip), t >= strip / 2};
    };
    if (tm_.at >= 0)
        return run(tm_.from, tm_.to, slots_[tm_.from].second, tm_.at);
    if (rv_.at >= 0 && rv_.to >= 0)
        return run(line_slot_, rv_.to, slots_[line_slot_].second, now - rows_t(now));
    return seek_runs(now) ? run(line_slot_, line_slot_, sk_.from, sk_.at) : Count{};
}

int Style::times_left(const Count& c, int lo, int hi, int d) const
{
    int w = 0;
    for (int k = std::max(lo, 0); c.a >= 0 && k <= std::min(hi, kNextRows - 1); k++)
        w = std::max({w, next_time_w(slots_[c.a], k), next_time_w(slots_[c.b], k)});
    return w ? px_of(tok::rail_contentX1) - d - w : px_of(tok::rail_x0);
}

namespace {

int time_cell(std::string_view s, size_t i)
{
    if (s[i] == ' ')
        return kTimeSlash;
    return (i + 1 < s.size() && s[i + 1] == ':' ? kTimePairs : 0) + s[i] - '0';
}

size_t time_letters(int c) { return c < kTimeSlash ? 1 : c < kTimePairs ? 3 : 2; }

}

int Style::times_w64(std::string_view s) const
{
    int w64 = 0;
    for (size_t i = 0; i < s.size(); i += time_letters(time_cell(s, i)))
        w64 += time_w64_[time_cell(s, i)];
    return w64;
}

void Style::count_ops(Frame& f, uint16_t& id, const std::string& s, int x, int base, bool right, Rect clip,
                      uint32_t rgb, int a) const
{
    int pen = x * 64 - (right ? times_w64(s) : 0);
    for (size_t i = 0; digits_ && a > 0 && !clip.empty() && i < s.size(); i += time_letters(time_cell(s, i))) {
        int c = time_cell(s, i), top = base - time_base(c);
        Rect m = time_rect(c), at{(pen >> 6) - 1, top, ((pen + time_w64_[c]) >> 6) + 2, top + m.y1 - m.y0};
        if (Op* o = at.intersect(clip).empty() ? nullptr : f.add(OpKind::Quad, id++)) {
            o->layer = kStyMark;
            o->version = mark_gen_;
            o->src = m;
            o->xf = Xform::at(fx_int(((pen + 32) >> 6) - kTimePad - m.x0), fx_int(base - time_base(c) - m.y0));
            o->rgb = rgb;
            o->clip = clip;
            o->a = a;
        }
        pen += time_w64_[c];
    }
}

void Style::next_times(Frame& f, uint16_t& id, int side, const Count& c, Rect clip, Rect band, uint32_t rgb, int a,
                       int64_t now) const
{
    const Slot &sa = slots_[c.a], &sb = slots_[c.b];
    PullPose pose = pull_pose(side, now);
    int d = times_d(side, now), x1 = px_of(tok::rail_contentX1) - d;
    for (int k = 0; k < kNextRows; k++) {
        int y = next_y(next_row(k).y0 + (tm_.at < 0 ? fold_dy(side, k, now) : 0), pose);
        Rect row{kScreen.x0, y, px_of(tok::rail_x0), y + kNextRowH};
        Rect line = row.intersect(clip), on = row.intersect(band);
        if (line.empty() && on.empty())
            continue;
        int64_t from = k < set_rows(sa.now) ? next_secs(sa, k, c.second) : -1;
        int64_t to = k < set_rows(sb.now) ? next_secs(sb, k, sb.second) : -1;
        bool both = from >= 0 && to >= 0;
        int slip = 0;
        fx p = c.p;
        bool late = c.half;
        if (!plan_time(k, !menu_d(now), now, slip, p, late) || (!both && (late ? to : from) < 0))
            continue;
        std::string s = next_text(both ? count_at(from, to, p) : late ? to : from);
        std::string last = to >= 0 ? next_text(to) : std::string();
        int base = y + px_of(tok::rail_nextTitleBaseline);
        size_t same = 0;
        while (same < std::min(s.size(), last.size()) && s[same] == last[same])
            same++;
        if (c.a != c.b && last.size() == s.size() && same > 0 && !slip) {
            int cut = x1 - (times_w64(std::string_view(s).substr(same)) + 63) / 64;
            Rect head = line.intersect({x1 - next_time_w(sb, k), y, cut, y + kNextRowH});
            next_row_ops(f, id, (uint16_t)(kStyL0 + side), c.b, k, y, head, true, 256, -d);
            count_ops(f, id, s.substr(same), x1, base, true, line, roles_.text2);
        } else {
            count_ops(f, id, s, x1 + slip, base, true, line, roles_.text2);
        }
        count_ops(f, id, s, x1 + slip, base, true, on, rgb, a);
    }
}

uint16_t Style::line_times(Frame& f, uint16_t id, bool on_np, const Count& c, int dy, Rect clip, uint32_t rgb,
                           int alpha) const
{
    const Slot &a = slots_[c.a], &b = slots_[c.b];
    bool both = a.now.valid && b.now.valid;
    if (!both && !(c.half ? b : a).now.valid)
        return id;
    fx p = both ? c.p : c.half ? kOne : 0;
    if (wt_.shown && rgb != roles_.text2)
        return id;
    auto word = [&](uint16_t layer, int x, int from, int base, int oy, Rect view) {
        Rect s = line_box(from, from + wt_.w, base + oy, px_of(tok::rail_npTime), 0);
        Rect to{x, s.y0 - oy + dy, x + wt_.w, s.y1 - oy + dy};
        const Pl& pl = pl_[pl_of(layer)];
        bool old = pl.whole < (layer == kStyT ? wt_.np : wt_.text);
        if (Op* o = old || to.intersect(view).empty() || alpha <= 0 ? nullptr : f.add(OpKind::Quad, id++)) {
            o->layer = layer;
            o->version = pl.ver;
            o->stand = pl.stand();
            o->src = s;
            o->xf = Xform::at(fx_int(to.x0 - s.x0), fx_int(to.y0 - s.y0));
            o->clip = to.intersect(view);
            o->a = alpha;
            if (layer == kStyT)
                o->rgb = rgb;
        }
    };
    int from = a.now.valid ? c.a : c.b;
    std::string at = format_time(count_at(c.second, b.second, p) * 1000);
    std::string len = format_time(count_at(a.now.dur_ms / 1000, b.now.dur_ms / 1000, p) * 1000);
    bool timed = (both ? (p < kOne / 2 ? a : b) : c.half ? b : a).now.dur_ms > 0;
    PullPose pose = pull_pose(front_, frame_now_);
    if (on_np) {
        Rect view{kScreen.x0, px_of(tok::rail_statusH), px_of(tok::rail_x0), kScreen.y1};
        int base = px_of(tok::rail_npAlbumBaseline) + dy;
        if (wt_.shown) {
            int x1 = px_of(tok::rail_contentX1);
            word(kStyT, x1 - times_d(front_, frame_now_) - wt_.w, x1 - wt_.w, px_of(tok::rail_npAlbumBaseline),
                 np_slot(from).y0 - kNpLinesTop, view.intersect(clip));
            return id;
        }
        count_ops(f, id, timed ? at + " / " + len : at, px_of(tok::rail_contentX1) - times_d(front_, frame_now_), base,
                  true, view.intersect(clip), rgb, alpha);
        return id;
    }
    HomePose hp = home_pose(pose);
    if (int d = menu_d(frame_now_)) {
        hp.x = sq_x(hp.x, squeeze_k(frame_now_));
        hp.w = px_of(tok::rail_contentX1) - d - hp.x;
    } else if (lyric_side(sides_[front_]) && !running() && narrow_ >= 0 && menu_g(frame_now_) > 0) {
        hp.x = sq_x(hp.x, squeeze_k(frame_now_));
    }
    bool lines = lyric_side(sides_[front_]) && !lk_.on;
    int base = lines ? kLyrTimeBase : px_of(tok::rail_homeTimeBaseline);
    base += hp.bar - px_of(tok::rail_homeProgressY) + dy;
    if (wt_.shown) {
        Rect s = hero_slot(from);
        dy = base - px_of(tok::rail_homeTimeBaseline);
        word(kStyText2, hp.x, s.x0, px_of(tok::rail_homeTimeBaseline), s.y0 - px_of(tok::rail_homeCoverY), clip);
    } else {
        count_ops(f, id, lines && timed ? at + " / " + len : at, hp.x, base, false, clip, rgb, alpha);
    }
    if (lines || !timed)
        return id;
    count_ops(f, id, len, hp.x + hp.w, base, true, clip, rgb, alpha);
    return id;
}

void Style::band_times(Frame& f, uint16_t& id, Rect clip, uint32_t rgb, int a, int64_t now) const
{
    bool moves = running();
    int side = moves && sides_[move_.to].screen == (int)Screen::Np ? move_.to : front_;
    a = a * fill_a(now) / 256;
    if (clip.empty() || a <= 0 || sides_[side].narrow || lyric_side(sides_[front_]) || lyric_pair())
        return;
    Count c = counting(now);
    if (c.a < 0)
        c = {line_slot_, line_slot_, slots_[line_slot_].second, kOne};
    int dy = np_dy(side, now) - pull_pose(side, now).d;
    id = line_times(f, id, true, c, dy, clip, rgb, a);
    Rect rows{kScreen.x0, std::max(kNextTop + fold_dy(side, -1, now), px_of(tok::rail_statusH)), px_of(tok::rail_x0),
              kNextFoot};
    if (!moves)
        next_times(f, id, side, c, {}, rows.intersect(clip), rgb, a, now);
}

int Style::menu_d(int64_t now) const
{
    int a = fx_round(fx_mul(fx_int(256), menu_g(now)));
    if (running() || narrow_ < 0 || a <= 0 || (a >= 256 && !(rv_.narrow && rv_.at >= 0 && rv_.to >= 0)))
        return 0;
    int x1 = px_of(tok::rail_contentX1);
    return x1 - sq_x(x1, squeeze_k(now));
}

int Style::times_d(int side, int64_t now) const
{
    int d = side == front_ ? menu_d(now) : 0;
    return d ? d : pull_pose(side, now).d;
}

int Style::times_w(const Slot& sl) const
{
    return sl.now.valid ? px_of(tok::rail_contentX1) - px_of(tok::rail_timesGap) - np_times_x(sl) : 0;
}

void Style::menu_times(Frame& f, uint16_t first, int64_t now) const
{
    const Side& sd = sides_[front_];
    bool np = sd.screen == (int)Screen::Np;
    if (!menu_d(now) || (!np && !home_head(sd)) || !f.add(OpKind::Group, (uint16_t)(first + kOpTimes)))
        return;
    Count c = counting(now);
    if (c.a < 0)
        c = {line_slot_, line_slot_, slots_[line_slot_].second, kOne};
    uint16_t id = line_times(f, first, np, c, np ? np_dy(front_, now) : hero_dy(sd), hero_view(front_, now),
                             roles_.text2);
    if (np)
        next_times(f, id, front_, c, {kScreen.x0, kNextTop, px_of(tok::rail_x0), kNextFoot}, {}, 0, 0, now);
    f.add(OpKind::End, 0);
}

void Style::narrow_rows_ops(Frame& f, uint16_t first, uint16_t layer, int a, int64_t now, int dx) const
{
    const Pl& lp = pl_[pl_of(layer)];
    const Side& sd = sides_[layer - kStyL0];
    int rx0 = px_of(tok::rail_x0);
    bool bare = layer == kStyL0 + narrow_ && menu_d(now) > 0;
    uint16_t id = (uint16_t)(first + kOpNpLine);
    auto quad = [&](uint16_t qid, Rect src, int dy, Rect clip, int x = 0) {
        if (Op* o = clip.empty() || a <= 0 ? nullptr : f.add(OpKind::Quad, qid)) {
            o->layer = layer;
            o->version = lp.ver;
            o->stand = lp.stand();
            o->src = src;
            o->xf = Xform::at(fx_int(x), fx_int(dy));
            o->clip = clip;
            o->a = a;
        }
    };
    bool moving = rv_.narrow && rv_.at >= 0 && rv_.to >= 0;
    if (nshow_ == 0 && !moving && !dx && !bare) {
        Rect src{kScreen.x0, kNpLinesTop, rx0, kScreen.y1};
        quad((uint16_t)(first + kOpNpLines), src, 0, src);
        return;
    }
    Rect lines{kScreen.x0, kNpLinesTop, rx0, kNextTop}, clip{kScreen.x0, kNextTop, rx0, kNextFoot};
    if (bare) {
        Rect album = lines;
        lines.y1 = album.y0 = np_split(1);
        album.x1 = edge_of(sd) - times_w(slots_[line_slot_]);
        quad(id++, album, 0, album);
    }
    quad((uint16_t)(first + kOpNpLines), lines, 0, lines);
    int tx = side_x(sd, px_of(tok::rail_nextTextX));
    auto row = [&](int region, int k, int y, Rect box, int x = 0) {
        Rect r = narrow_rows(region);
        int d = y - next_row(k).y0;
        Rect own{box.x0, box.y0 + d, box.x1, box.y1 + d};
        quad(id++, {kScreen.x0, r.y0 + k * kNextRowH, rx0, r.y0 + (k + 1) * kNextRowH}, y - r.y0 - k * kNextRowH,
             own.intersect(box).intersect(clip), x);
    };
    auto still = [&](int region, const Slot& sl, int k) {
        Rect r = next_row(k), b[4];
        if ((!dx && !bare) || !row_song(sl.now, k)) {
            row(region, k, r.y0, r);
            return;
        }
        next_parts(sl, k, r.y0, b, tx, edge_of(sd));
        int cut = b[3].empty() ? rx0 : b[3].x0;
        row(region, k, r.y0, {r.x0, r.y0, cut, r.y1}, dx);
        if (!bare)
            row(region, k, r.y0, {cut, r.y0, rx0, r.y1});
    };
    if (!moving && (dx || bare)) {
        for (int k = 0, n = std::min(set_rows(slots_[line_slot_].now), kNextRest); k < n; k++)
            still(nshow_, slots_[line_slot_], k);
        return;
    }
    if (!moving) {
        Rect r = narrow_rows(nshow_);
        quad(id, {kScreen.x0, r.y0, rx0, r.y1}, kNextTop - r.y0, clip);
        return;
    }
    int64_t t = rows_t(now);
    int in = ms_of(tok::rail_panelMs), hinge = open_left(now);
    const Slot &sa = slots_[line_slot_], &sb = slots_[rv_.to];
    auto ride = [&](int region, const Slot& sl, int k, int y, fx lean) {
        int n0 = f.n, off = fx_round(fx_mul(fx_int(hinge), lean)), cut = rx0;
        Rect r = narrow_rows(region), b[4], src{kScreen.x0, r.y0 + k * kNextRowH, rx0, r.y0 + (k + 1) * kNextRowH};
        bool song = (dx || bare) && row_song(sl.now, k);
        next_parts(sl, k, y, b, tx, edge_of(sd));
        if (song && !b[3].empty())
            cut = b[3].x0;
        quad(id++, src, y - src.y0, Rect{kScreen.x0, y, cut, y + kNextRowH}.intersect(clip), song ? dx : 0);
        if (cut < rx0 && !bare)
            quad(id++, src, y - src.y0, Rect{cut, y, rx0, y + kNextRowH}.intersect(clip));
        lean_ops(f, n0, off, {kScreen.x0, clip.y0, hinge, clip.y1});
    };
    auto share = [&](int at, int len) { return soft(std::clamp<int64_t>(t - at, 0, len), len); };
    for (int k = 0; k < std::min(rp_.n, kNextRest); k++) {
        int j = rp_.to[k], y = next_row(k).y0;
        fx p = share(rp_.old_at[k], rp_.old_ms[k]);
        if (j == kRowAway)
            ride(nshow_, sa, k, y, p);
        else if (j >= 0)
            ride(1 - nshow_, sb, j, fx_round(fx_lerp(fx_int(y), fx_int(next_row(j).y0), p)), 0);
        if (rp_.from[k] == kRowAway)
            ride(1 - nshow_, sb, k, y, kOne - share(rp_.new_at[k], in));
    }
}

int Style::list_dy(int side, int row, int64_t now) const
{
    const ListPlan& p = li_;
    const Side &a = sides_[move_.from], &b = sides_[move_.to];
    auto share = [&](int at) { return soft(std::clamp<int64_t>(now - move_.at - at, 0, p.ms), p.ms); };
    if (int j = row - p.b; side == move_.to && j >= 0 && j < p.nb && row >= 0 && p.from[j] >= 0)
        return fx_round(fx_mul(fx_int(top_of(a, p.from[j]) - top_of(b, row)), kOne - share(p.new_at[j])));
    if (int i = row - p.a; side == move_.from && i >= 0 && i < p.na && row >= 0 && p.to[i] >= 0)
        return fx_round(fx_mul(fx_int(top_of(b, p.to[i]) - top_of(a, row)), share(p.old_at[i])));
    return 0;
}

int Style::list_lean(int side, int row, int64_t now) const
{
    const ListPlan& p = li_;
    int ms = side == move_.to ? p.ms : p.out, rail = px_of(tok::rail_x0), i = row - (side == move_.to ? p.b : p.a);
    auto share = [&](int at) { return soft(std::clamp<int64_t>(now - move_.at - at, 0, ms), ms); };
    if (side == move_.to)
        return i >= 0 && i < p.nb && p.from[i] < 0 ? fx_round(fx_mul(fx_int(rail), kOne - share(p.new_at[i]))) : 0;
    return i >= 0 && i < p.na && p.to[i] < 0 ? fx_round(fx_mul(fx_int(rail), share(p.old_at[i]))) : 0;
}

void Style::list_gone(Frame& f, uint16_t first, int64_t now) const
{
    const ListPlan& p = li_;
    int side = move_.from, rail = px_of(tok::rail_x0);
    const Side& sd = sides_[side];
    uint16_t layer = (uint16_t)(kStyL0 + side), id = first;
    const Pl& l = pl_[pl_of(layer)];
    Rect view{kScreen.x0, list_top(sd), rail, kScreen.y1};
    Op* g = f.add(OpKind::Group, (uint16_t)(first + kOpRise));
    if (!g)
        return;
    g->clip = view;
    for (int i = 0; i < p.na; i++) {
        int row = p.a + i, j = p.to[i] - p.b, lean = list_lean(side, row, now), n0 = f.n;
        if (lean >= rail || (p.to[i] >= 0 && j >= 0 && j < p.nb))
            continue;
        int fy = list_dy(side, row, now), top = top_of(sd, row) + fy, bottom = top_of(sd, row + 1) + fy;
        if (Rect ca = row_art(sd, row); cover_row(sd, row) && !ca.empty())
            cell_ops(f, id++, sd.cell[row % kArtSlots], {ca.x0, ca.y0 + fy, ca.x1, ca.y1 + fy}, view, 256);
        for (int k = 0; k < row_quads(sd, row); k++) {
            Rect s = row_slot(sd, row, k), clip = Rect{kScreen.x0, top, rail, bottom}.intersect(view);
            Op* o = s.empty() || clip.empty() ? nullptr : f.add(OpKind::Quad, id++);
            if (!o)
                continue;
            o->layer = layer;
            o->version = l.ver;
            o->stand = l.stand();
            o->src = s;
            o->xf = Xform::at(fx_int(-s.x0), fx_int(top + line_dy(sd, row, k) - s.y0));
            o->clip = clip;
        }
        lean_ops(f, n0, lean, view);
    }
    f.add(OpKind::End, 0);
}

void Style::list_count(Frame& f, uint16_t first, int64_t now) const
{
    const Side &a = sides_[move_.from], &b = sides_[move_.to];
    std::string word, was, is;
    int ms = ms_of(tok::rail_answerMs);
    fx q = soft(std::clamp<int64_t>(now - move_.at, 0, ms), ms);
    bool same = b.screen == (int)Screen::Playlist ? list_size(a) == list_size(b)
                                                  : !header(a, word, was) || !header(b, word, is) || was == is;
    Rect ca = q < kOne && !same ? sum_box(a) : Rect{}, cb = ca.empty() ? Rect{} : sum_box(b), all = ca.unite(cb);
    if (ca.empty() || cb.empty())
        return;
    int h = all.y1 - all.y0, up = list_size(b) > list_size(a) ? 1 : -1;
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFly))) {
        o->src = all;
        o->rgb = roles_.dark;
    }
    auto part = [&](uint16_t id, int side, Rect box, int dy) {
        Op* o = f.add(OpKind::Quad, (uint16_t)(first + id));
        if (!o)
            return;
        o->layer = (uint16_t)(kStyP0 + side);
        o->version = pl_[side].ver;
        o->stand = pl_[side].stand();
        o->src = box;
        o->xf = Xform::at(0, fx_int(dy));
        o->clip = Rect{box.x0, box.y0 + dy, box.x1, box.y1 + dy}.intersect(all);
    };
    part(kOpFlyRing, move_.from, ca, -up * fx_round(fx_mul(fx_int(h), q)));
    part(kOpLabelIn, move_.to, cb, up * fx_round(fx_mul(fx_int(h), kOne - q)));
}

void Style::queue_turn_ops(Frame& f, uint16_t first, int64_t now) const
{
    const Side &a = sides_[move_.from], &b = sides_[move_.to];
    if (!queue_side(a) || !queue_side(b) || !a.lib.queue || !b.lib.queue)
        return;
    const QueueSet &x = *a.lib.queue, &y = *b.lib.queue;
    bool prev = y.mark.at < x.mark.at;
    int64_t t = now - move_.at;
    if (x.head.track != y.head.track) {
        Rect art = hero_art();
        strip_key(f, first, art, kScreen, t, prev, roles_.key);
        if (Rect c = strip_cut(art, t - ms_of(tok::rail_stripLag), prev); !c.empty())
            cell_ops(f, (uint16_t)(first + kOpStripCover), hero_cell(b), art, c, 256);
    }
    auto page = [&](int id, int side, Rect box, int dy, Rect clip) {
        clip = clip.intersect({box.x0, box.y0 + dy, box.x1, box.y1 + dy});
        if (Op* o = clip.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id))) {
            o->layer = (uint16_t)(kStyP0 + side);
            o->version = pl_[side].ver;
            o->stand = pl_[side].stand();
            o->src = box;
            o->xf = Xform::at(0, fx_int(dy));
            o->clip = clip;
        }
    };
    Rect words, r[2][kNpBoxes];
    int ends[2][kNpBoxes] = {}, n[2] = {page_boxes(a, r[0], ends[0]), page_boxes(b, r[1], ends[1])};
    auto box = [&](int s, int i) {
        return i >= 0 && i < n[s] ? Rect{r[s][i].x0, r[s][i].y0, ends[s][i], r[s][i].y1} : Rect{};
    };
    for (int s : {0, 1}) {
        const QueueRow& h = s ? y.head : x.head;
        bool title = !h.title.empty();
        for (Rect w : {x.head.title != y.head.title && title ? box(s, 0) : Rect{},
                       x.head.artist != y.head.artist && !h.artist.empty() ? box(s, title) : Rect{}})
            if (!w.empty())
                words = words.empty() ? w : words.unite(w);
    }
    int half = ms_of(tok::rail_wipeMs) / 2;
    if (!words.empty() && t < 2 * half) {
        bool out = t < half;
        fx q = curve(Curve::Wipe, fx_div(fx_int((int)(out ? t : t - half)), fx_int(half)));
        int d = fx_round(fx_mul(fx_int(words.x1 - words.x0), q)), edge = prev ? words.x1 - d : words.x0 + d;
        Rect left = words, head = words;
        (prev ? left.x1 : left.x0) = edge;
        (prev == out ? head.x0 : head.x1) = edge;
        if (out)
            page(kOpHeaderIn, move_.from, words, 0, left);
        if (Op* o = head.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + kOpLabel))) {
            o->src = head;
            o->rgb = roles_.key;
        }
    }
    int roll = ms_of(tok::rail_answerMs);
    if ((x.mark.at == y.mark.at && x.mark.n == y.mark.n) || t >= roll)
        return;
    Rect ca = box(0, n[0] - 1), cb = box(1, n[1] - 1), all = ca.unite(cb);
    int h = all.y1 - all.y0, up = y.mark.n < x.mark.n || y.mark.at < x.mark.at ? -1 : 1;
    fx q = soft(t, roll);
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFly))) {
        o->src = all;
        o->rgb = roles_.dark;
    }
    page(kOpFlyRing, move_.from, ca, -up * fx_round(fx_mul(fx_int(h), q)), all);
    page(kOpLabelIn, move_.to, cb, up * fx_round(fx_mul(fx_int(h), kOne - q)), all);
}

bool Style::track_squares() const
{
    const Now &was = slots_[tm_.from].now, &is = slots_[tm_.to].now;
    bool a = was.phone && !was.phone_key, b = is.phone && !is.phone_key;
    return !lk_.on && sides_[front_].screen == (int)Screen::Np ? a && (b || cl_.look == Look::Square) : a || b;
}

Rect Style::strip_cut(Rect art, int64_t t, bool prev)
{
    int side = art.x1 - art.x0, w = t <= 0 ? 0 : fx_round(fx_mul(fx_int(side), soft(t, ms_of(tok::rail_pageMs))));
    if (w <= 0)
        return {};
    return prev ? Rect{art.x1 - w, art.y0, art.x1, art.y1} : Rect{art.x0, art.y0, art.x0 + w, art.y1};
}

void Style::strip_key(Frame& f, uint16_t first, Rect art, Rect view, int64_t t, bool prev, uint32_t rgb) const
{
    Rect c = strip_cut(art, t, prev);
    if (c.empty() || t >= ms_of(tok::rail_pageMs) + ms_of(tok::rail_stripLag))
        return;
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpStrip))) {
        o->src = c;
        o->rgb = rgb;
        o->clip = view;
    }
}

void Style::track_ops(Frame& f, uint16_t first, int64_t now) const
{
    if (tm_.at < 0)
        return;
    bool on_np = sides_[front_].screen == (int)Screen::Np;
    PullPose pose = pull_pose(front_, now);
    int y0 = on_np ? np_art().y0 : hero_art().y0 + hero_dy(sides_[front_]);
    int side = on_np ? kNpSide - pose.d : home_pose(pose).hero;
    track_cover(f, first, on_np ? np_cell_[0] : hero_cell_[0], square(px_of(tok::rail_contentX0), y0, side),
                hero_view(front_, now), now);
    if (pull_track(front_))
        return;
    f.add(OpKind::Group, (uint16_t)(first + kOpLines));
    track_lines(f, first, (uint16_t)(first + 3 * kLineRoles), now);
    f.add(OpKind::End, 0);
}

void Style::track_cover(Frame& f, uint16_t first, int cell, Rect art, Rect view, int64_t now) const
{
    const Roles& r = roles_;
    int64_t t = std::min(now, tm_.end) - tm_.at;
    const Slot& is = slots_[tm_.to];
    if (track_squares())
        return;
    bool own = !lk_.on && sides_[front_].screen == (int)Screen::Np && cl_.known;
    Rect c = strip_cut(art, t - ms_of(tok::rail_stripLag), tm_.prev), in = c.intersect(view);
    strip_key(f, first, art, view, t, tm_.prev, tm_.key);
    if (c.empty())
        return;
    if (own && cl_.look == Look::Square) {
        square_ops(f, (uint16_t)(first + kOpStripCover), (uint16_t)(first + kOpNpName), art, front_, in,
                   -pull_pose(front_, now).d / 2);
    } else if (own && cl_.look == Look::Card) {
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpStripCover))) {
            o->src = c;
            o->rgb = r.card;
            o->clip = view;
        }
    } else {
        cell_ops(f, (uint16_t)(first + kOpStripCover), cell, art, in, 256);
    }
    if (is.now.valid)
        if (int a = veil(now))
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpStripVeil))) {
                o->src = c;
                o->rgb = r.dark;
                o->a = a;
                o->clip = view;
                o->veil = true;
            }
}

void Style::track_lines(Frame& f, uint16_t first, uint16_t times, int64_t now, const LockAt* lock) const
{
    bool on_np = !lock && sides_[front_].screen == (int)Screen::Np;
    int64_t t = std::min(now, tm_.end) - tm_.at;
    int tx = px_of(tok::rail_homeTextX), dx = lock ? lock->dx : 0;
    int dy = lock ? lock->dy : on_np ? 0 : hero_dy(sides_[front_]);
    Rect art = hero_art(), view = lock ? lock->view : hero_view(front_, now);
    auto at = [&](Rect a) { return Rect{a.x0 + dx, a.y0 + dy, a.x1 + dx, a.y1 + dy}.intersect(view); };
    LinePart from[kLineRoles], to[kLineRoles];
    LineWipe w[kLineRoles];
    line_wipes(on_np, from, to, w);
    int half = ms_of(tok::rail_wipeMs) / 2;
    auto edge = [&](const LineWipe& b) {
        int64_t u = t - b.start;
        fx q = curve(Curve::Wipe, fx_div(fx_int((int)(u < half ? u : u - half)), fx_int(half)));
        int d = fx_round(fx_mul(fx_int(b.box.x1 - b.box.x0), q));
        return tm_.prev ? b.box.x1 - d : b.box.x0 + d;
    };
    auto lines = [&](uint16_t at_id, const Slot& sl, int slot, const LinePart* p, bool out) {
        int sy = on_np ? np_slot(slot).y0 - kNpLinesTop : hero_slot(slot).y0 - art.y0, sx = on_np ? 0 : tx;
        uint16_t layer = on_np ? kStyT : kStyText2;
        const Pl& pl = pl_[pl_of(layer)];
        for (int i = 0; i < kLineRoles; i++) {
            Rect s = p[i].r, q{s.x0 + p[i].dx, s.y0 + p[i].dy, s.x1 + p[i].dx, s.y1 + p[i].dy}, c = q;
            int64_t u = w[i].head < 0 ? 2 * half : t - w[w[i].head].start;
            if ((u < half) != out)
                continue;
            if (u > 0 && u < 2 * half)
                (tm_.prev == out ? c.x1 : c.x0) = edge(w[w[i].head]);
            Rect clip = at(c.intersect(q));
            if (Op* o = clip.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(at_id + i))) {
                o->layer = layer;
                o->version = pl.ver;
                o->stand = pl.stand();
                o->src = {s.x0 - sx, s.y0 + sy, s.x1 - sx, s.y1 + sy};
                o->xf = Xform::at(fx_int(sx + dx + p[i].dx), fx_int(dy - sy + p[i].dy));
                o->clip = clip;
                if (on_np)
                    o->rgb = np_ink(sl, p[i].box);
            }
        }
        for (int i = 0; !out && i < kLineRoles; i++) {
            int64_t u = t - w[i].start;
            if (w[i].head != i || u <= 0 || u >= 2 * half)
                continue;
            Rect s = w[i].box;
            (tm_.prev == (u < half) ? s.x0 : s.x1) = edge(w[i]);
            s = at(s);
            if (Op* o = s.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(at_id + kLineRoles + i))) {
                o->src = s;
                o->rgb = tm_.key;
                o->clip = view;
            }
        }
    };
    lines(first, slots_[tm_.from], tm_.from, from, true);
    lines((uint16_t)(first + kLineRoles), slots_[tm_.to], tm_.to, to, false);
    if (!lock)
        line_times(f, times, on_np, counting(now), on_np ? -pull_pose(front_, now).d : dy, view, roles_.text2);
}

int Style::turn_dy(int64_t now) const
{
    int ms = ms_of(tok::rail_answerMs);
    if (!runs(turn_at_, now, ms))
        return 0;
    fx p = curve(Curve::Roll, fx_div(fx_int((int)(now - turn_at_)), fx_int(ms)));
    return fx_round(fx_mul(fx_int(kMarkRoll), kOne - p));
}

Rect Style::veil_box(Rect at, int v) { return {at.x1 - (at.x1 - at.x0) * v / kVeilA, at.y0, at.x1, at.y1}; }

int Style::press_end_x(const Side& sd) const
{
    int x = px_of(tok::rail_focusX);
    if (sd.screen == (int)Screen::Np)
        return x + px_of(tok::rail_nextTextX) - px_of(tok::rail_contentX0);
    if (const SetRow* q = set_row(sd, press_.row); q && q->picks)
        return px_of(tok::rail_contentX1) - row_right(sd, press_.row) - px_of(tok::rail_toastInset);
    return cover_row(sd, press_.row) ? x + art_x(sd) - px_of(tok::rail_contentX0) : x;
}

Rect Style::press_rows(const Side& sd, int row, int dy) const
{
    int inset = px_of(tok::rail_focusInset), pitch = px_of(tok::rail_homeItemH), rx0 = px_of(tok::rail_x0);
    if (sd.screen == (int)Screen::Home) {
        int top = px_of(tok::rail_homeItemsTop) + row * pitch;
        return home_drawn(sd, {kScreen.x0, top + inset, rx0, top + pitch - inset});
    }
    if (sd.screen == (int)Screen::Np) {
        int side = (int)(&sd - sides_), top = next_drawn(row, frame_now_).y0 + fold_dy(side, row, frame_now_) + dy;
        int over = std::max(kNextTop + fold_dy(side, -1, frame_now_), px_of(tok::rail_statusH));
        return Rect{kScreen.x0, top + inset, rx0, top + kNextRowH - inset}.intersect(
            {kScreen.x0, over, rx0, kNextFoot});
    }
    int top = top_of(sd, row) + fold_dy((int)(&sd - sides_), row, frame_now_) + set_dy(sd, row, frame_now_) + dy,
        h = row_top(sd, row_next(sd, row)) - row_top(sd, row);
    return Rect{kScreen.x0, top + inset, rx0, top + h - inset}.intersect({kScreen.x0, list_top(sd), rx0, kScreen.y1});
}

int Style::press_left(int64_t now) const
{
    auto ease = [](int from, int to, int64_t t, int ms) {
        return fx_round(fx_lerp(fx_int(from), fx_int(to), soft(std::clamp<int64_t>(t, 0, ms), ms)));
    };
    if (press_.out >= 0 && now >= press_.out) {
        const SetRow* q = set_row(sides_[press_.side], press_.row);
        int to = px_of(tok::rail_x0) - (q && q->pos >= 0 ? set_reach(*q, fx_int(q->pos)) : 0);
        return ease(press_.lo, to, now - press_.out, ms_of(tok::rail_answerMs));
    }
    return ease(press_.l0, press_end_x(sides_[press_.side]), now - press_.at, ms_of(tok::rail_answerMs));
}

bool Style::press_band(int64_t now, Rect& band) const
{
    if (press_.row < 0 || press_.side < 0 || press_.opens || press_.turns || now < press_.at)
        return false;
    const Side& sd = sides_[press_.side];
    int dy = pull_pose(press_.side, now).d > 0 ? face_pull(sd) : 0, tmove = ms_of(tok::rail_answerMs);
    if (fold_side(press_.side) && fold_.out >= 0 && fold_.v.held.hit == Hit::Row && fold_.v.held.n == press_.row) {
        int back = fx_round(fx_mul(fx_int(fold_.cut), fold_.g0)) - fold_cut(now);
        dy += fold_.below ? -back : back;
    }
    Rect r = press_rows(sd, press_.row, dy);
    if (runs(press_.move, now, tmove) && !r.empty()) {
        fx q = curve(Curve::Sweep, fx_div(fx_int((int)(now - press_.move)), fx_int(tmove)));
        r.y0 = fx_round(fx_lerp(fx_int(press_.top0), fx_int(r.y0), q));
        r.y1 = fx_round(fx_lerp(fx_int(press_.bottom0), fx_int(r.y1), q));
    }
    band = {press_left(now), r.y0, r.x1, r.y1};
    return band.x0 < band.x1 && band.y0 < band.y1;
}

bool Style::press_owes(int64_t now) const
{
    return press_.row >= 0 && press_.side == move_.from && press_.lift >= 0 && press_.out < 0 &&
           now < press_.at + ms_of(tok::rail_answerMs);
}

bool Style::press_moving(int64_t now) const
{
    if (dip_moving(now) || ctl_moving(now))
        return true;
    return press_.row >= 0 && now >= press_.at &&
           (runs(press_.at, now, ms_of(tok::rail_answerMs)) || runs(press_.move, now, ms_of(tok::rail_answerMs)) ||
            press_.out >= 0 || (press_.lift >= 0 && !press_.carry));
}

bool Style::press_seen(int side, int64_t now, Rect& band) const
{
    bool leave = running() && side == move_.from && move_.kind == Kind::Back;
    bool away = press_.carry && ((running() && !leave) || (press_.next && tm_.at >= 0));
    return side == press_.side && !away && press_band(now, band);
}

int Style::press_word(int side, int64_t now) const
{
    Rect b;
    if (!value_side(sides_[side]) || !press_.whole || press_.painted != press_.row || !press_seen(side, now, b))
        return 0;
    int x1 = px_of(tok::rail_x0);
    return std::clamp((x1 - b.x0) * 256 / std::max(1, x1 - press_end_x(sides_[side])), 0, 256);
}

void Style::press_ops(Frame& f, uint16_t first, int side, Rect view, bool copy, int64_t now) const
{
    Rect b;
    if (!press_seen(side, now, b))
        return;
    if (value_side(sides_[side])) {
        if (copy)
            press_copy(f, (uint16_t)(first + kOpPressCopy), press_rows(sides_[side], press_.row).intersect(view),
                       press_word(side, now), now);
        return;
    }
    press_draw(f, first, side, b.intersect(view), copy, now);
}

void Style::press_draw(Frame& f, uint16_t first, int side, Rect b, bool copy, int64_t now) const
{
    if (copy)
        b.x1 = std::min(b.x1, set_copy_x1(press_.row));
    if (copy && (text_list(sides_[side]) || artist_side(sides_[side])) && times_d(side, now) > 0)
        if (int w = row_right(sides_[side], press_.row); w > 0)
            b.x1 = std::min(b.x1, px_of(tok::rail_contentX1) - w - px_of(tok::rail_trackTitleGap));
    if (b.empty())
        return;
    if (copy) {
        press_copy(f, (uint16_t)(first + kOpPressCopy), b, 256, now);
        return;
    }
    const SetRow* q = set_row(sides_[side], press_.row);
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpPress))) {
        o->src = b;
        o->wipe = true;
        o->rgb = q && q->pos >= 0 ? set_ground(*q, now) : roles_.key;
        press_drawn_ = b;
    }
}

void Style::press_copy(Frame& f, uint16_t id, Rect clip, int a, int64_t now, int dx) const
{
    const Pl& p = pl_[kPlText2];
    int row = press_.painted, tmove = ms_of(tok::rail_answerMs);
    if (row < 0 || press_.turns || !press_.whole || clip.empty() ||
        (row != press_.row && !runs(press_.move, now, tmove)))
        return;
    if (sides_[press_.side].screen == (int)Screen::Np) {
        clip.x1 = std::min(clip.x1, times_left(counting(now), row, row));
        if (now < swap_end(row) || clip.empty())
            return;
    }
    if (row != press_.row)
        a = fx_round(fx_mul(fx_int(a), kOne - curve(Curve::Sweep, fx_div(fx_int((int)(now - press_.move)),
                                                                          fx_int(tmove)))));
    const Side& sd = sides_[press_.side];
    Rect s = kPressSlot;
    bool home = sd.screen == (int)Screen::Home, np = sd.screen == (int)Screen::Np;
    int dy = np ? kNextDy : row_dy(sd, row), x = px_of(tok::rail_contentX0) - s.x0;
    dy += part_of(sd, row) == SetRow::Lead ? kTwoPress : 0;
    int top = home ? home_item(row, home_edge(sd))
              : np ? next_drawn(row, now).y0 + fold_dy(press_.side, row, now)
                   : top_of(sd, row) + fold_dy(press_.side, row, now) + set_dy(sd, row, now);
    Op* o = a > 0 ? f.add(OpKind::Quad, id) : nullptr;
    if (!o)
        return;
    o->layer = kStyText2;
    o->version = p.ver;
    o->stand = p.stand();
    o->src = s;
    o->xf = Xform::at(fx_int(x + dx), fx_int(top + dy - s.y0));
    o->clip = clip;
    o->a = a;
}

int64_t Style::bar_time(int side, int64_t now) const
{
    if (held_still_)
        return -1;
    if (!busy())
        return rest_at_ >= 0 ? now - rest_at_ : -1;
    if (!running())
        return move_.kind != Kind::None && side == front_ ? bar_t_ : -1;
    return side == move_.from ? bar_t_ : -1;
}

Rect Style::bar_ops(Frame& f, uint16_t id, Rect track, Rect clip, int64_t t, bool up, int a) const
{
    int ms = ms_of(tok::rail_barMs), w = up ? track.y1 - track.y0 : track.x1 - track.x0;
    if (t < 0)
        return {};
    t %= 2 * ms + ms_of(tok::rail_barRest);
    if (t >= 2 * ms)
        return {};
    fx q = curve(Curve::Sweep, fx_div(fx_int((int)(t < ms ? t : t - ms)), fx_int(ms)));
    int d = t < ms ? -w + fx_round(fx_mul(fx_int(w), q)) : fx_round(fx_mul(fx_int(w), q));
    Rect r = up ? Rect{track.x0, track.y0 - d, track.x1, track.y1 - d}
                : Rect{track.x0 + d, track.y0, track.x1 + d, track.y1};
    if (Op* o = f.add(OpKind::Fill, id)) {
        o->src = r;
        o->rgb = roles_.key;
        o->clip = clip;
        o->a = a;
    }
    return r.intersect(clip);
}

bool Style::bar_moving(int64_t now) const
{
    return bshow_.on && (bar_out_ >= 0 || runs(bar_in_, now, ms_of(tok::rail_panelMs)) ||
                         runs(bar_move_, now, ms_of(tok::rail_answerMs)));
}

fx Style::bar_g(int64_t now) const
{
    int in = ms_of(tok::rail_panelMs), out = in;
    if (!bshow_.on)
        return 0;
    if (bar_out_ >= 0)
        return fx_mul(bar_g0_, kOne - soft(std::clamp<int64_t>(now - bar_out_, 0, out), out));
    return soft(std::clamp<int64_t>(now - bar_in_, 0, in), in);
}

fx Style::bar_pos(int64_t now) const
{
    int ms = ms_of(tok::rail_answerMs);
    fx to = fx_int(bshow_.pos);
    if (!runs(bar_move_, now, ms))
        return to;
    return fx_lerp(bar_from_, to, curve(Curve::Level, fx_div(fx_int((int)(now - bar_move_)), fx_int(ms))));
}

int Style::bar_row(const Side& sd) const
{
    return bshow_.on && eq_side(sd) ? key_row(sd, bshow_.key) : -1;
}

void Style::step_ops(Frame& f, uint16_t first, const Side& sd, Rect view, int64_t now) const
{
    int at = pre_on() ? bar_row(sd) : -1, w = fx_round(fx_mul(fx_int(kPreStub), bar_g(now)));
    if (at < 0 || w <= 0 || set_len_of(sd, at))
        return;
    Rect r = press_rows(sd, at);
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpStepMark))) {
        o->src = {r.x1 - w, r.y0, r.x1, r.y1};
        o->rgb = roles_.accent;
        o->clip = view;
    }
}

void Style::ctl_ops(Frame& f, uint16_t first, int side, Rect view, int64_t now) const
{
    const Side& sd = sides_[side];
    uint32_t mask = ctl_mask(sd);
    int y = mask ? ctl_top(sd) : 0, lit = mask ? ctl_lit(sd) : -1, pad = (kCtlH - kCtlSide) / 2;
    int gone = 0, d = dots_d(side, now, gone);
    Rect row = Rect{kScreen.x0, y, px_of(tok::rail_x0), y + kCtlH}.intersect(view);
    Op* g = !mask || row.empty() ? nullptr : f.add(OpKind::Group, (uint16_t)(first + kOpCtl));
    if (!g)
        return;
    int up = pull_pose(side, now).d > 0 ? face_pull(sd) : 0;
    Rect rest = Rect{row.x0, y + up, row.x1, y + up + kCtlH}.intersect(view);
    g->clip = up > 0 && mask >> kCtlMore & 1 ? row.unite(rest) : row;
    for (int i = 0; i < kCtls; i++) {
        if (!(mask >> i & 1))
            continue;
        bool more = i == kCtlMore;
        int x = ctl_x(side, i, now), cell = i == kCtlPlay && lit == i && ctl_feed_.playing ? kCtlPause : i;
        cell = queue_side(sd) ? queue_sign(i) : cell;
        ctl_sign(f, first, (uint16_t)(first + 1 + i), square(x, y + pad + (more ? up : 0), kCtlSide), cell,
                 lit == i ? roles_.key : roles_.light, ctl_hot(side, i, now), more ? rest : row, more ? d : 0, gone);
    }
    f.add(OpKind::End, 0);
}

int Style::dots_d(int side, int64_t now, int& gone) const
{
    gone = kNameOut;
    if (int d = pull_pose(side, now).d; d > 0)
        return d;
    gone = px_of(tok::rail_menuShift);
    return side == front_ && menu_g(now) > 0 ? px_of(tok::rail_x0) - open_left(now) : 0;
}

void Style::ctl_sign(Frame& f, uint16_t box, uint16_t id, Rect at, int cell, uint32_t rgb, fx hot, Rect row,
                     int d, int gone) const
{
    Rect m = cell < 0 ? sign_rect(-1 - cell) : ctl_rect(cell);
    Op ground, sign;
    ground.kind = OpKind::Fill;
    ground.id = box;
    ground.src = at.grow(kCtlSide / 2);
    ground.rgb = roles_.accent;
    ground.a = fx_round(fx_mul(fx_int(256), hot));
    sign.kind = OpKind::Quad;
    sign.id = id;
    sign.layer = kStyMark;
    sign.version = mark_gen_;
    sign.src = m;
    sign.xf = Xform::at(fx_int(at.x0 - m.x0), fx_int(at.y0 - m.y0));
    sign.rgb = key_mix(rgb, roles_.on_accent, hot);
    ground.clip = sign.clip = row;
    if (d > 0) {
        Rect cut = row;
        cut.x1 -= d;
        int lean = rail_part(d, 0, gone, cut.x1);
        if (lean >= cut.x1)
            return;
        Tilt t = tilt_of(lean, cut.x1);
        if (cut.x1 - ground.src.x0 > t.slide && hot > 0)
            tilt_fill(f, ground, ground.src, t, true, cut);
        if (cut.x1 - at.x0 > t.slide)
            tilt_quad(f, sign, t, true, cut);
        return;
    }
    if (hot > 0)
        if (Op* o = f.add(OpKind::Fill, ground.id))
            *o = ground;
    if (Op* o = f.add(OpKind::Quad, sign.id))
        *o = sign;
}

bool Style::pre_on() const { return bshow_.on; }

int Style::pre_edge(int64_t now) const
{
    fx level = fx_div(bar_pos(now), fx_int(std::max(bshow_.n - 1, 1)));
    fx out = (bar_over_ && bar_open()) || open_left(now) < px_of(tok::rail_x0) ? kOne : bar_g(now);
    return kScreen.y1 - fx_round(fx_mul(fx_mul(fx_int(kScreen.y1), level), out));
}

int Style::pre_wide() const
{
    TextStyle st{Weight::StyleBold, px_of(tok::rail_volNumber)};
    std::string s = cased(bshow_.low);
    int most = 0;
    for (char d = '0'; d <= '9'; d++) {
        for (char& ch : s)
            ch = ch >= '0' && ch <= '9' ? d : ch;
        most = std::max(most, (fonts_.width64(st, s.c_str()) + 63) / 64);
    }
    return std::min(most, kTabSlotW);
}

void Style::pre_say(int64_t now)
{
    if (lyric_side(sides_[front_])) {
        std::string s = offset_shown(lyf_.offset);
        bool same = (tab_stays(Tab::Value) || asks_[(size_t)Tab::Value].at >= 0) && tval_.shown >= 0 &&
                    s == tval_.text[(size_t)tval_.shown];
        if (!same)
            tab_value(bshow_.pos >= pre_was_ ? 1 : -1, s, now);
        pre_was_ = bshow_.pos;
        return;
    }
    int at = bar_row(sides_[front_]);
    Item it;
    bool told = (tab_stays(Tab::Value) || asks_[(size_t)Tab::Value].at >= 0) && tval_.shown >= 0;
    if (at >= 0 && list_item(sides_[front_], at, it) && !it.value.empty() &&
        !(told && cased(it.value) == tval_.text[(size_t)tval_.shown]))
        tab_value(bshow_.pos >= pre_was_ ? 1 : -1, it.value, now);
    pre_was_ = bshow_.pos;
}

bool Style::pre_touch(const Event& e, int64_t now)
{
    Event p = std_event(e);
    int x = p.px_x >> kFxBits, y = p.px_y >> kFxBits;
    if (e.kind == Ev::TouchDown) {
        pre_drag_ = pre_on() && bar_open() && !busy() && x >= px_of(tok::rail_x0) ? 1 : 0;
        return false;
    }
    if (!pre_drag_ || !bar_open())
        return false;
    if (pre_drag_ == 1) {
        if (sw_.on || pr_.on)
            pre_drag_ = 0;
        if (!pre_drag_ || e.kind != Ev::TouchMove)
            return false;
        Event was = e;
        was.x = down_x_;
        was.y = down_y_;
        Event a = std_event(was);
        int from = a.px_y >> kFxBits, dy = y - from, dx = x - (a.px_x >> kFxBits);
        if (!bar_starts(dy, dx)) {
            if (!touch_tap(down_x_, down_y_, e.x, e.y))
                pre_drag_ = 0;
            return false;
        }
        pre_pull_ = bar_run(kPortraitH - kPortraitH * bshow_.pos / std::max(bshow_.n - 1, 1), y, now);
        cancel_touch();
    }
    pre_pull_.finger = y;
    dev_did(DevDid::Drag, DevZone::Pre, now);
    pre_drag_ = e.kind == Ev::TouchUp ? 0 : 2;
    bool lands = !pre_drag_ && pre_pull_.at >= 0;
    if (!pre_drag_)
        pre_pull_.at = -1;
    pre_act(now, !pre_drag_ && !lands);
    return true;
}

void Style::pre_act(int64_t now, bool lift)
{
    int steps = std::max(bshow_.n - 1, 1), up = std::clamp(kPortraitH - bar_now(pre_pull_, now), 0, kPortraitH);
    col_act_ = {kColPre, (up * steps + kPortraitH / 2) / kPortraitH, pre_drag_ == 2, lift};
    bar_last_ = now;
}

bool Style::pre_follow(int64_t now)
{
    if (pre_drag_ != 2 || pre_pull_.at < 0 || !bar_open())
        return false;
    pre_act(now, false);
    return true;
}

Rect Style::field_box(const Side& sd, int i) const
{
    const View* v = (Screen)sd.screen == Screen::View ? sd.view.get() : nullptr;
    if (!v || i < 0 || i >= v->fields || i >= (int)v->values.size())
        return {};
    TextStyle st{Weight::StyleBold, px_of(tok::rail_dateText)};
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), gap = px_of(tok::rail_pickGap);
    int d64 = digit_w64(st), digits = 0;
    for (int k = 0; k < v->fields; k++)
        digits += (int)v->values[(size_t)k].size();
    int inner = (x1 - x0 - gap * (v->fields - 1) - (digits * d64 + 63) / 64) / (2 * v->fields);
    int pad = std::clamp(inner, 0, gap), x = x0;
    auto w = [&](int k) { return ((int)v->values[(size_t)k].size() * d64 + 63) / 64 + 2 * pad; };
    for (int k = 0; k < i; k++)
        x += w(k) + gap;
    int top = top_of(sd, v->field_row);
    return {x, top, x + w(i), top + px_of(tok::rail_menuTile)};
}

uint32_t Style::field_rgb(const View& v, int i, int64_t now) const
{
    int in = ms_of(tok::rail_answerMs), out = in;
    int64_t t = now - fsel_.at;
    if (fsel_.at >= 0 && i == fsel_.to && i != fsel_.from && t < in)
        return key_mix(roles_.card, roles_.key, soft(t, in));
    if (fsel_.at >= 0 && i == fsel_.from && i != fsel_.to && t < out)
        return key_mix(roles_.key, roles_.card, soft(t, out));
    return i == v.edit ? roles_.key : roles_.card;
}

bool Style::fields_moving(int64_t now) const
{
    return runs(fsel_.at, now, ms_of(tok::rail_answerMs)) ||
           runs(froll_.at, now, ms_of(tok::rail_answerMs)) || runs(pring_.at, now, ms_of(tok::rail_pageMs));
}

void Style::field_ops(Frame& f, uint16_t first, const Side& sd, Rect view, int64_t now) const
{
    const View* v = (Screen)sd.screen == Screen::View ? sd.view.get() : nullptr;
    if (!v || !v->fields)
        return;
    TextStyle st{Weight::StyleBold, px_of(tok::rail_dateText)};
    int d64 = digit_w64(st), rms = ms_of(tok::rail_answerMs);
    bool roll = froll_.field >= 0 && froll_.field < v->fields && runs(froll_.at, now, rms);
    uint16_t id = first;
    if (Op* o = f.add(OpKind::Group, (uint16_t)(first + kOpFields)))
        o->clip = view;
    auto digits = [&](const std::string& s, Rect b, int dy) {
        int pen = (b.x0 + b.x1) * 32 - (int)s.size() * d64 / 2, y = (b.y0 + b.y1) / 2 - kDigitH / 2 + dy;
        for (char ch : s) {
            int x = (pen + d64 / 2 - kDigitW * 32 + 32) >> 6;
            pen += d64;
            if (ch < '0' || ch > '9')
                continue;
            if (Op* o = f.add(OpKind::Quad, id++)) {
                Rect m = digit_rect(ch - '0');
                o->layer = kStyMark;
                o->version = mark_gen_;
                o->src = m;
                o->xf = Xform::at(fx_int(x - m.x0), fx_int(y - m.y0));
                o->rgb = roles_.light;
                o->clip = b.intersect(view);
            }
        }
    };
    for (int i = 0; i < v->fields; i++) {
        Rect b = field_box(sd, i);
        if (b.empty() || b.intersect(view).empty())
            continue;
        if (Op* o = f.add(OpKind::Fill, id++)) {
            o->src = b;
            o->rgb = field_rgb(*v, i, now);
            o->clip = view;
        }
        if (!digits_)
            continue;
        if (roll && i == froll_.field) {
            fx q = curve(Curve::Roll, fx_div(fx_int((int)(now - froll_.at)), fx_int(rms)));
            int step = fx_round(fx_mul(fx_int(kDigitH), q));
            digits(froll_.from, b, -froll_.up * step);
            digits(v->values[(size_t)i], b, froll_.up * (kDigitH - step));
        } else {
            digits(v->values[(size_t)i], b, 0);
        }
    }
    f.add(OpKind::End, 0);
}

void Style::thumb_ops(Frame& f, uint16_t first, const Side& sd, Rect view) const
{
    int p = pins(sd), top = list_top(sd), h = notes_y1(sd) - top;
    int all = p ? row_top(sd, list_size(sd) - p) - top : 0;
    if (!p || h <= 0 || all <= h)
        return;
    int len = std::max(1, h * h / all), y = top + (int)((int64_t)(h - len) * px64(sd.scroll) / (all - h));
    int x1 = px_of(tok::rail_contentX1);
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpThumb))) {
        o->src = {x1 - px_of(tok::rail_longThumbW), y, x1, y + len};
        o->rgb = roles_.light;
        o->a = fx_round(fx_mul(fx_int(256), tok::rail_longThumbA));
        o->clip = view;
    }
}

void Style::code_ops(Frame& f, uint16_t first, const Side& sd, Rect view) const
{
    const View* v = (Screen)sd.screen == Screen::View ? sd.view.get() : nullptr;
    if (!v || v->code.empty() || !digits_)
        return;
    TextStyle st{Weight::StyleBold, px_of(tok::rail_code)};
    int base = (kDigitH + fonts_.ascent(st.px) - fonts_.descent(st.px)) / 2;
    int y = px_of(tok::rail_pairCodeY) - px64(sd.scroll) - base;
    code_cells(f, (uint16_t)(first + kOpCode), v->code, y, 0, view);
}

void Style::code_cells(Frame& f, uint16_t first, const std::string& code, int y, int dx, Rect view) const
{
    if (!digits_)
        return;
    int gap64 = px_of(tok::rail_codeSpacing) * 64, w64 = gap64 * ((int)code.size() - 1);
    for (char ch : code)
        w64 += ch >= '0' && ch <= '9' ? digit_w64_[ch - '0'] : 0;
    int pen = (px_of(tok::rail_contentX0) + px_of(tok::rail_contentX1)) * 32 - w64 / 2 + dx * 64;
    uint16_t id = 0;
    if (Op* o = f.add(OpKind::Group, first))
        o->clip = view;
    for (char ch : code) {
        if (ch < '0' || ch > '9')
            continue;
        int a = digit_w64_[ch - '0'], x = (pen - (kDigitW * 64 - a) / 2 + 32) >> 6;
        pen += a + gap64;
        if (Op* o = f.add(OpKind::Quad, id++)) {
            Rect m = digit_rect(ch - '0');
            o->layer = kStyMark;
            o->version = mark_gen_;
            o->src = m;
            o->xf = Xform::at(fx_int(x - m.x0), fx_int(y - m.y0));
            o->rgb = roles_.key;
            o->clip = view;
        }
    }
    f.add(OpKind::End, 0);
}

void Style::busy_ops(Frame& f, uint16_t first, const Side& sd, Rect view, int64_t t, int in) const
{
    int top = top_of(sd, 0), foot = top + px_of(tok::rail_textPitch), h = px_of(tok::rail_busyBarH);
    int ink = top + px_of(tok::rail_textBaseline) + fonts_.descent(px_of(tok::rail_textTitle));
    int y = (ink + foot - h) / 2;
    Rect track{px_of(tok::rail_contentX0), y, px_of(tok::rail_contentX1), y + h};
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpBusyTrack))) {
        o->src = track;
        o->rgb = roles_.track;
        o->clip = view;
    }
    int part = model(sd).fill;
    if (part < 0) {
        bar_ops(f, (uint16_t)(first + kOpBusyFill), track, track.intersect(view), t, false);
    } else if (Op* o = part ? f.add(OpKind::Fill, (uint16_t)(first + kOpBusyFill)) : nullptr) {
        o->src = {track.x0, track.y0, track.x0 + (track.x1 - track.x0) * part / 1000, track.y1};
        o->rgb = roles_.key;
        o->clip = view;
    }
    const std::string& n = model(sd).name;
    TextStyle st{Weight::StyleBold, px_of(tok::rail_code)};
    y = top_of(sd, 1) + px_of(tok::rail_textBaseline) - (kDigitH + fonts_.ascent(st.px) - fonts_.descent(st.px)) / 2;
    int pen = (edge_of(sd) - in) * 64;
    for (char ch : n)
        pen -= digit_w64_[ch - '0'];
    Op* g = digits_ && !n.empty() ? f.add(OpKind::Group, (uint16_t)(first + kOpCode)) : nullptr;
    if (!g)
        return;
    g->clip = view;
    uint16_t id = 0;
    for (char ch : n) {
        int a = digit_w64_[ch - '0'], x = (pen - (kDigitW * 64 - a) / 2 + 32) >> 6;
        pen += a;
        if (Op* o = f.add(OpKind::Quad, id++)) {
            Rect m = digit_rect(ch - '0');
            o->layer = kStyMark;
            o->version = mark_gen_;
            o->src = m;
            o->xf = Xform::at(fx_int(x - m.x0), fx_int(y - m.y0));
            o->rgb = roles_.light;
            o->clip = view;
        }
    }
    f.add(OpKind::End, 0);
}

Rect Style::col_rect(const Side& sd, int i) const
{
    int n = std::max((int)cols_.cols.size(), 1), gap = px_of(tok::rail_eqGap);
    int x0 = px_of(tok::rail_contentX0), pitch64 = (px_of(tok::rail_contentX1) - x0 + gap) * 64 / n;
    int l = x0 + (i * pitch64 + 32) / 64, r = x0 + ((i + 1) * pitch64 + 32) / 64 - gap;
    return {side_x(sd, l), px_of(tok::rail_eqY0), side_x(sd, r), px_of(tok::rail_eqY1)};
}

int Style::col_y(int gain10) const
{
    const ColModel& m = cols_;
    int top = px_of(tok::rail_eqY0) + fonts_.ascent(kEqGain.px) + fonts_.descent(kEqGain.px);
    int span = std::max(m.gain_max - m.gain_min, 1);
    return top + ((m.gain_max - gain10) * (px_of(tok::rail_eqY1) - top) + span / 2) / span;
}

int Style::col_gain(int64_t now) const
{
    const ColModel& m = cols_;
    int at = m.pick >= 0 ? m.pick : col_.from, ms = ms_of(tok::rail_answerMs);
    if (at < 0 || at >= (int)m.cols.size())
        return 0;
    int to = m.cols[(size_t)at].gain10;
    if (col_.move == -2)
        return col_.gain0;
    if (!runs(col_.move, now, ms))
        return to;
    fx q = curve(Curve::Level, fx_div(fx_int((int)(now - col_.move)), fx_int(ms)));
    return fx_round(fx_lerp(fx_int(col_.gain0), fx_int(to), q));
}

bool Style::cols_moving(int64_t now) const
{
    return curve_moving(now) || cu_.live || curve_waits() || col_.at == -2 || col_.move == -2 ||
           runs(col_.at, now, ms_of(tok::rail_panelMs)) || runs(col_.move, now, ms_of(tok::rail_answerMs));
}

void Style::col_ops(Frame& f, uint16_t first, int side, Rect view, int64_t now) const
{
    const Side& sd = sides_[side];
    if (curve_.on) {
        curve_ops(f, first, sd, view, now);
        return;
    }
    const ColModel& m = cols_;
    const Pl& p = pl_[kPlText2];
    int s = col_scroll(sd, now);
    auto fill = [&](int id, Rect r, uint32_t rgb, int alpha) {
        if (r.intersect(view).empty())
            return;
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + id))) {
            o->src = r;
            o->rgb = rgb;
            o->a = alpha;
            o->clip = view;
        }
    };
    auto set = [&](int id, int i, int slot, int gain10, fx g) {
        Rect r = col_rect(sd, i);
        int cx = (r.x0 + r.x1) / 2, half = px_of(tok::rail_eqBarW) / 2, zero = col_y(0) - s, y = col_y(gain10) - s;
        r.y0 -= s;
        r.y1 -= s;
        if (glass_on())
            fill(id, r, roles_.card, fx_round(fx_mul(fx_int(256), g)));
        else
            fill(id, r, key_mix(roles_.dark, roles_.card, g), 256);
        int over = std::min(y, zero), num = over - fonts_.ascent(kEqGain.px) - fonts_.descent(kEqGain.px);
        fill(id + 1, {cx, over, cx + 1, r.y1}, roles_.track, 256);
        fill(id == kOpColPick ? kOpColTrack : kOpColTrack + 1, {cx, r.y0, cx + 1, num}, roles_.track, 256);
        fill(id + 2, {r.x0, zero, r.x1, zero + 1}, roles_.light, fx_round(fx_mul(fx_int(256), tok::rail_stepTrackA)));
        fill(id + 3, {cx - half, std::min(y, zero), cx + half, std::max(y, zero)}, roles_.key, 256);
        Rect t = col_slot(slot);
        int top = std::min(y, zero) - fonts_.descent(kEqGain.px) - kEqGainBase;
        Rect at{cx - (t.x1 - t.x0) / 2, top, cx + (t.x1 - t.x0) / 2, top + kTextSlotH};
        if (p.whole < col_.text_ver[slot] || at.intersect(view).empty())
            return;
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + id + 4))) {
            o->layer = kStyText2;
            o->version = p.ver;
            o->stand = p.stand();
            o->src = t;
            o->xf = Xform::at(fx_int(at.x0 - t.x0), fx_int(at.y0 - t.y0));
            o->clip = view;
        }
    };
    auto ease = [&](int ms) { return col_.at < 0 ? 0 : soft(std::clamp<int64_t>(now - col_.at, 0, ms), ms); };
    int n = (int)m.cols.size();
    if (col_.from >= 0 && col_.from < n && col_.from != m.pick)
        set(kOpColFrom, col_.from, 1 - col_.slot, m.pick < 0 ? col_gain(now) : m.cols[(size_t)col_.from].gain10,
            kOne - ease(ms_of(tok::rail_panelMs)));
    if (m.pick >= 0 && m.pick < n)
        set(kOpColPick, m.pick, col_.slot, col_gain(now), ease(ms_of(tok::rail_panelMs)));
}

float Style::curve_y(float db, int64_t now) const
{
    float open = (float)curve_scale(now) / kOne, tall = (float)(kCurveY1 - kCurveY0);
    return kCurveY0 + (kCurveMax - db) * tall / (kCurveMax - (kCurveLow + (kCurveDeep - kCurveLow) * open));
}

fx Style::curve_scale(int64_t now) const
{
    int ms = ms_of(tok::rail_panelMs);
    return cu_.scale_at < 0 ? (cu_.deep ? kOne : 0)
                            : fx_lerp(cu_.scale0, cu_.deep ? kOne : 0,
                                      soft(std::clamp<int64_t>(now - cu_.scale_at, 0, ms), ms));
}

fx Style::curve_heard(int64_t now) const
{
    int ms = ms_of(tok::rail_panelMs);
    return cu_.heard_at < 0 ? (curve_.heard ? kOne : 0)
                            : fx_lerp(cu_.heard0, curve_.heard ? kOne : 0,
                                      soft(std::clamp<int64_t>(now - cu_.heard_at, 0, ms), ms));
}

bool Style::curve_moving(int64_t now) const
{
    int panel = ms_of(tok::rail_panelMs);
    return curve_.on && (runs(cu_.at, now, panel) || runs(cu_.scale_at, now, panel) ||
                         runs(cu_.heard_at, now, panel) || runs(cu_.edit_at, now, ms_of(tok::rail_answerMs)) ||
                         runs(cu_.turn, now, 2 * kCurveHalf));
}

Rect Style::curve_tile(const Side& sd, int k) const
{
    static constexpr int kX[] = {0, 188, 356, 516}, kW[] = {180, 160, 152, 124};
    static_assert(kX[kCurveTiles - 1] + kW[kCurveTiles - 1] == px_of(tok::rail_x0) - px_of(tok::rail_contentX0),
                  "the four tiles run from the content's edge to the rail");
    int x0 = px_of(tok::rail_contentX0), wide = kX[kCurveTiles - 1] + kW[kCurveTiles - 1];
    int room = edge_of(sd) + kPullGap - x0;
    return {x0 + kX[k] * room / wide, kCurveTileY, x0 + (kX[k] + kW[k]) * room / wide, kCurveTileY + kCurveTileH};
}

void Style::curve_spot(const Side& sd, int band, int64_t now, int& x, int& y) const
{
    const CurveBand& b = curve_.bands[(size_t)band];
    int x0 = px_of(tok::rail_contentX0);
    float down = curve_.pre10 / 10.0f * curve_heard(now) / kOne;
    x = x0 + (edge_of(sd) - x0) * b.u / kCurveUnit;
    y = std::clamp((int)std::lround(curve_y(b.y100 / 100.0f + down, now)), kCurveY0, kCurveY1);
}

int Style::curve_near(const Side& sd, int px, int py, int k, int reach) const
{
    std::vector<std::pair<int, int>> near;
    int s = col_scroll(sd, frame_now_);
    for (int i = 0; i < (int)curve_.bands.size(); i++) {
        int x = 0, y = 0;
        curve_spot(sd, i, frame_now_, x, y);
        int dx = x - px, dy = y - s - py, d = dx * dx + dy * dy;
        if (reach < 0 || d <= reach * reach)
            near.push_back({d, i});
    }
    std::sort(near.begin(), near.end());
    return near.empty() ? -1 : near[(size_t)k % near.size()].second;
}

int Style::curve_at(const Side& sd, int px, int py) const
{
    int y = py + col_scroll(sd, frame_now_);
    if (py < list_top(sd) || px >= px_of(tok::rail_x0) || y >= kCurveFoot)
        return -1;
    for (int k = 0; k < kCurveTiles; k++) {
        Rect r = curve_tile(sd, k);
        if (px >= r.x0 - kPullGap / 4 && px < r.x1 + kPullGap / 4 && y >= r.y0 - kPullGap && y < kCurveFoot)
            return kCurveTile + k;
    }
    int band = curve_near(sd, px, py, 0, kCurveReach);
    return band >= 0 ? band : kCurveGraph;
}

Rect Style::curve_rect(const Side& sd, int n) const
{
    int dy = col_scroll(sd, frame_now_);
    Rect view{kScreen.x0, list_top(sd), px_of(tok::rail_x0), kScreen.y1}, r;
    if (n >= kCurveTile && n < kCurveTile + kCurveTiles) {
        r = curve_tile(sd, n - kCurveTile);
    } else if (n == kCurveGraph) {
        r = {kScreen.x0, kCurveTop, px_of(tok::rail_x0), kCurveEnd};
    } else if (n >= 0 && n < (int)curve_.bands.size()) {
        int x = 0, y = 0;
        curve_spot(sd, n, frame_now_, x, y);
        r = Rect{x, y, x + 1, y + 1}.grow(kCurveDot);
    }
    return r.empty() ? r : Rect{r.x0, r.y0 - dy, r.x1, r.y1 - dy}.intersect(view);
}

void Style::curve_bump(bool graph, bool tiles)
{
    cu_.due |= 4 | (graph ? 1 : 0) | (tiles ? 2 : 0);
    curve_flush(frame_now_);
    seq_++;
}

void Style::curve_flush(int64_t now)
{
    if (!cu_.due)
        return;
    bool here = drawn_ && !busy() && cols_side(sides_[front_]) && !pr_.on && !menu_up(now);
    if (!pic_.on && !here) {
        curve_strip(cu_.due, now);
        return;
    }
    if (!pic_.on)
        curve_lend(now);
    curve_put(now);
}

void Style::curve_strip(int due, int64_t now)
{
    cu_.due = 0;
    for (int s = 0; s < 2; s++) {
        if (!cols_side(sides_[s]))
            continue;
        if (due & 5)
            bump(pl_[s], {kScreen.x0, kCurveTop, px_of(tok::rail_x0), kCurveEnd});
        if (due & 2)
            bump(pl_[s], {kScreen.x0, kCurveTileY, px_of(tok::rail_x0), kCurveFoot});
    }
    for (int k = 0; k < kCurveTiles && due & 2; k++)
        cu_.face[k] = curve_face(k, now);
}

void Style::curve_lend(int64_t now)
{
    narrow_drop();
    pic_ = CurvePic{};
    pic_.on = true;
    pic_.side = 1 - front_;
    sides_[pic_.side] = Side{};
    cu_.due |= 1;
    bump_slot(col_slot(0));
    pic_.words = pl_[kPlText2].ver;
    log_info("funeos: style curve picture in at %lld, %d by %d\n", (long long)now, kPicW, kPicH);
}

void Style::curve_put(int64_t now)
{
    uint16_t id = (uint16_t)(kStyL0 + pic_.side);
    const Side& sd = sides_[front_];
    Pl& l = pl_[pl_of(id)];
    bool first = pic_.last < 0;
    if (!first && !whole_(id, l.ver))
        return;
    Rect part[1 + kCurveTiles];
    int n = 0, due = std::exchange(cu_.due, 0);
    if (due & 1)
        part[n++] = {0, 0, kPicW + 2 * kPicRim, kPicH + 2 * kPicRim};
    for (int k = 0; k < kCurveTiles; k++) {
        CurveFace face = curve_face(k, now);
        bool in = pic_.tiles >> k & 1;
        if (face == (in ? pic_.face[k] : cu_.face[k]))
            continue;
        Rect r = curve_cell(sd, k);
        if (in && face.lit == pic_.face[k].lit && face.tint == pic_.face[k].tint)
            r.y0 += kPicWord;
        part[n++] = r;
        pic_.tiles |= 1 << k;
        pic_.face[k] = face;
    }
    if (due & 1) {
        pic_.m = curve_;
        pic_.at = now;
    }
    curve_dots(sd, now, pic_.dots);
    curve_marks(sd, now, pic_.mark);
    pic_.last = now;
    pic_.stale = true;
    pic_.rests = false;
    seq_++;
    if (!n)
        return;
    l.log.add(l.ver, l.ver + 1, part, n);
    for (int i = 0; i < n; i++)
        l.ink = l.ink.unite(part[i]);
    l.ver++;
    if (first)
        l.keyed = l.ver;
}

void Style::curve_rest(int64_t now)
{
    Pl& l = pl_[pl_of((uint16_t)(kStyL0 + pic_.side))];
    if (!pic_.up && whole_((uint16_t)(kStyL0 + pic_.side), l.ver) && pl_[kPlText2].whole >= pic_.words) {
        pic_.up = true;
        seq_++;
    }
    bool quiet = pic_.up && !cu_.due && !cu_.live && !cdrag_.on && now - pic_.last >= ms_of(tok::rail_answerMs);
    if (quiet && pic_.stale) {
        curve_strip(pic_.tiles ? 3 : 1, now);
        pic_.stale = false;
        pic_.rests = true;
        return;
    }
    if (pic_.rests && whole_((uint16_t)(kStyP0 + front_), pl_[front_].ver)) {
        log_info("funeos: style curve picture out at %lld\n", (long long)now);
        curve_drop();
    }
}

void Style::curve_land(int64_t now)
{
    if (!pic_.on)
        return;
    bool stale = pic_.stale || cu_.due;
    if (stale)
        curve_strip(3, now);
    if (stale || !whole_((uint16_t)(kStyP0 + front_), pl_[front_].ver)) {
        pl_[front_].keyed = pl_[front_].ver;
        pl_[front_].whole = 0;
    }
    curve_drop();
}

void Style::curve_drop()
{
    if (!pic_.on)
        return;
    if (!busy())
        sides_[pic_.side] = Side{};
    pic_ = CurvePic{};
    seq_++;
}

Style::CurveFace Style::curve_face(int k, int64_t now) const
{
    CurveFace face;
    bool old = cu_.shown != curve_.band, some = curve_.band >= 0 && curve_.band < (int)curve_.bands.size();
    if (old || some)
        face.word = old ? cu_.words.word[k] : curve_.bands[(size_t)curve_.band].word[k];
    face.lit = curve_lit(k, now);
    face.tint = tint_to_.accent;
    face.glass = glass_on();
    return face;
}

Rect Style::curve_cell(const Side& sd, int k) const
{
    Rect t = curve_tile(sd, k);
    return {t.x0, kPicTileY, t.x1, kPicTileY + kCurveTileH};
}

void Style::curve_dots(const Side& sd, int64_t now, std::vector<CurveDot>& out) const
{
    constexpr int kOut = kCurvePick + kCurveRim;
    static_assert(kCurveY0 - kCurveTop >= kOut && kCurveEnd - kCurveY1 >= kOut && kCurveCut - kCurveY1 >= kCurvePick,
                  "a picked point with its rim lies inside the graph's rows at both ends of the scale, its square "
                  "under the moving curve's picture");
    const CurveModel& m = curve_;
    const Roles& r = tint_to_;
    int panel = ms_of(tok::rail_panelMs), n = (int)m.bands.size();
    fx on = cu_.at < 0 ? kOne : soft(std::clamp<int64_t>(now - cu_.at, 0, panel), panel);
    auto dot = [&](int i, fx g) {
        CurveDot d;
        curve_spot(sd, i, now, d.x, d.y);
        d.half = fx_round(fx_lerp(fx_int(7), fx_int(kCurvePick), g));
        fx lit = (m.edit & 1 << (int)CurveField::Gain) && i == m.band ? curve_lit((int)CurveField::Gain, now) : 0;
        d.rgb = key_mix(key_mix(r.key, r.light, g), r.accent, lit);
        out.push_back(d);
    };
    out.clear();
    for (int i = 0; i < n; i++)
        if (i != m.band)
            dot(i, i == cu_.from ? kOne - on : 0);
    if (m.band >= 0 && m.band < n)
        dot(m.band, on);
}

void Style::curve_marks(const Side& sd, int64_t now, CurveMark* out) const
{
    int x0 = px_of(tok::rail_contentX0), x1 = edge_of(sd);
    float down = curve_.pre10 / 10.0f * curve_heard(now) / kOne;
    int zero = (int)std::lround(curve_y(0, now)), w = (fonts_.width64(kEqGain, kCurveWord[3]) + 63) / 64;
    out[0] = {x0, kCurveY0 + 18, 256};
    out[1] = {x0, (int)std::lround(curve_y(kCurveLow, now)), 256};
    out[2] = {x0, kCurveY1, fx_round(fx_mul(fx_int(256), curve_scale(now)))};
    out[3] = {x1 - w, zero + (curve_.sum.back() / 100.0f + down > 0 ? 26 : -9), 256};
}

void Style::curve_pic(Frame& f, uint16_t first, const Side& sd, Rect view, int64_t now) const
{
    static_assert(kPicAt.y0 == kCurveTop && kPicAt.y1 == kCurveCut && kPicTileY + kCurveTileH <= kPortraitH &&
                      kCurveMarks == (int)std::size(kCurveWord),
                  "the moving curve's picture covers the curve's own rows, its tiles under it");
    int s = col_scroll(sd, now);
    uint16_t layer = (uint16_t)(kStyL0 + pic_.side), id = first;
    const Pl& p = pl_[pl_of(layer)];
    if (!f.add(OpKind::Group, (uint16_t)(first + kOpColPick)))
        return;
    if (Op* o = f.add(OpKind::Quad, id++)) {
        o->layer = layer;
        o->version = p.ver;
        o->stand = p.stand();
        fx k = kOne * 4 / kPicPart;
        o->bare = true;
        o->known = glass_on();
        o->src = {kPicRim, kPicRim, kPicRim + kPicW, kPicRim + kPicH};
        o->xf = Xform::at(fx_int(kPicAt.x0) - k * kPicRim, fx_int(kPicAt.y0 - s) - k * kPicRim);
        o->xf.scale = k;
        o->sample = Sample::Linear;
        o->clip = Rect{kPicAt.x0, kPicAt.y0 - s, kPicAt.x1, kPicAt.y1 - s}.intersect(view);
    }
    for (int i = 0; i < kCurveMarks; i++) {
        const CurveMark& m = pic_.mark[i];
        Rect cell = curve_word(i);
        set_quad(f, id++, kStyText2, cell, m.x - kCurveWordPad - cell.x0, m.base - kEqGainBase - s, view, m.a);
    }
    auto fill = [&](Rect r, uint32_t rgb) {
        if (Op* o = f.add(OpKind::Fill, id++)) {
            o->src = r;
            o->rgb = rgb;
            o->clip = Rect{view.x0, kCurveTop - s, view.x1, kCurveEnd - s}.intersect(view);
        }
    };
    for (const CurveDot& d : pic_.dots) {
        int out = d.half + kCurveRim, y = d.y - s;
        fill({d.x - out, y - out, d.x + out, y + out}, tint_to_.dark);
        fill({d.x - d.half, y - d.half, d.x + d.half, y + d.half}, d.rgb);
    }
    for (int k = 0; k < kCurveTiles; k++)
        if (int n = f.n; pic_.tiles >> k & 1) {
            set_quad(f, id++, layer, curve_cell(sd, k), 0, kCurveTileY - s, view, 256);
            for (; n < f.n; n++) {
                f.ops[n].bare = true;
                f.ops[n].known = glass_on() && !p.stand();
            }
        }
    f.add(OpKind::End, 0);
}

void Style::cols_tint()
{
    if (curve_.on) {
        if (pic_.on)
            bump_slot(col_slot(0));
        curve_bump(true, true);
        return;
    }
    for (int s = 0; s < 2; s++)
        if (cols_side(sides_[s]))
            bump(pl_[s], {kScreen.x0, px_of(tok::rail_eqY0), px_of(tok::rail_x0), kColFoot});
}

void Style::set_curve(const CurveModel& m)
{
    if (m.gen == curve_.gen)
        return;
    int64_t now = frame_now_;
    bool live = drawn_ && !busy() && cols_side(sides_[front_]);
    fx heard = curve_heard(now);
    CurveModel was = std::exchange(curve_, m);
    seq_++;
    if (was.on != m.on) {
        curve_drop();
        cu_ = CurveRun{};
        cu_.shown = m.band;
        cu_.deep = cu_.want = m.on && curve_deep();
        cols_relay();
        return;
    }
    if (!m.on)
        return;
    if (was.heard != m.heard) {
        cu_.heard0 = heard;
        cu_.heard_at = live ? now : -1;
    }
    cu_.want = curve_deep();
    if (!live)
        cu_.deep = cu_.want;
    if (was.edit != m.edit) {
        cu_.edit0 = was.edit;
        cu_.edit_at = live ? now : -1;
    }
    bool sized = was.bands.size() != m.bands.size();
    if (was.band != m.band || sized) {
        cu_.from = sized ? -1 : was.band;
        cu_.own = was.own;
        cu_.at = live ? now : -1;
        cu_.turn = live && cu_.shown >= 0 && m.band >= 0 ? now : -1;
        if (cu_.turn < 0)
            cu_.shown = m.band;
        else if (cu_.shown >= 0 && cu_.shown < (int)was.bands.size())
            cu_.words = was.bands[(size_t)cu_.shown];
    }
    curve_bump(sized || was.band != m.band || was.pre10 != m.pre10 || was.heard != m.heard || was.sum != m.sum ||
                   was.own != m.own || !(was.bands == m.bands),
               true);
}

bool Style::curve_deep() const
{
    int low = curve_.heard ? curve_.pre10 * 10 : 0, least = 0;
    for (int16_t v : curve_.sum)
        least = std::min(least, v + low);
    for (const CurveBand& b : curve_.bands)
        least = std::min(least, b.gain10 * 10);
    return least < kCurveLow * 100;
}

void Style::curve_step(int64_t now)
{
    if (!curve_.on)
        return;
    curve_flush(now);
    if (bool deep = cu_.want || (cdrag_.on && cu_.deep); deep != cu_.deep && !busy()) {
        cu_.scale0 = curve_scale(now);
        cu_.deep = deep;
        cu_.scale_at = now;
    }
    if (busy() && curve_moving(now))
        cu_.at = cu_.turn = cu_.edit_at = cu_.heard_at = cu_.scale_at = -1;
    if (cu_.shown != curve_.band && (cu_.turn < 0 || now - cu_.turn >= kCurveHalf)) {
        cu_.shown = curve_.band;
        curve_bump(false, true);
    }
    int panel = ms_of(tok::rail_panelMs);
    bool moves = curve_moving(now), edits = runs(cu_.edit_at, now, ms_of(tok::rail_answerMs));
    bool draws = runs(cu_.at, now, panel) || runs(cu_.scale_at, now, panel) || runs(cu_.heard_at, now, panel);
    if (moves || cu_.live)
        curve_bump(draws || cu_.draws, edits || cu_.edits);
    cu_.draws = draws;
    cu_.edits = edits;
    cu_.live = moves;
    if (pic_.on)
        curve_rest(now);
    for (int k = 0; k < kCurveTiles && !pic_.on && !cu_.due; k++)
        cu_.face[k] = curve_face(k, now);
}

void Style::curve_ops(Frame& f, uint16_t first, const Side& sd, Rect view, int64_t now) const
{
    if (pic_.on && pic_.up && &sd == &sides_[front_])
        curve_pic(f, first, sd, view, now);
    if (!runs(cu_.turn, now, 2 * kCurveHalf))
        return;
    int t = (int)(now - cu_.turn), s = col_scroll(sd, now);
    fx q = curve(Curve::Wipe, fx_div(fx_int(t % kCurveHalf), fx_int(kCurveHalf)));
    for (int k = 0; k < kCurveTiles; k++) {
        Rect r = curve_tile(sd, k);
        int at = fx_round(fx_mul(fx_int(r.x1 - r.x0), kOne - q));
        (t < kCurveHalf ? r.x0 : r.x1) = r.x0 + at;
        if (Op* o = r.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + kOpColPick + k))) {
            o->src = {r.x0, r.y0 - s, r.x1, r.y1 - s};
            o->rgb = roles_.key;
            o->clip = view;
        }
    }
}

void Style::paint_graph(Canvas& c, const Side& sd, const CurveModel& m, int64_t now, Rect at, int part) const
{
    const Roles& r = tint_to_;
    int x0 = px_of(tok::rail_contentX0), x1 = edge_of(sd), wide = x1 - x0, panel = ms_of(tok::rail_panelMs);
    int rim = part < 4 ? kPicRim : 0, px0 = rim + (x0 - at.x0) * part / 4, px1 = rim + (x1 - at.x0) * part / 4;
    float k = part / 4.0f, step = (float)(kCurveN - 1) / std::max(wide, 1);
    fx heard = curve_heard(now), on = cu_.at < 0 ? kOne : soft(std::clamp<int64_t>(now - cu_.at, 0, panel), panel);
    float down = m.pre10 / 10.0f * heard / kOne, zero = curve_y(0, now);
    auto bar = [&](int a0, int a1, float y0, float y1, uint32_t rgb, int a) {
        float lo = rim + (std::clamp(y0, (float)kCurveTop, (float)kCurveCut) - at.y0) * k;
        float hi = rim + (std::clamp(y1, (float)kCurveTop, (float)kCurveCut) - at.y0) * k;
        int top = (int)std::floor(lo), foot = (int)std::floor(hi);
        auto edge = [&](int y, float share) {
            if (int cover = (int)std::lround(a * share); cover > 0)
                c.blend({a0, y, a1, y + 1}, rgb, cover);
        };
        if (hi <= lo)
            return;
        if (top == foot) {
            edge(top, hi - lo);
            return;
        }
        edge(top, top + 1 - lo);
        if (foot > top + 1 && a >= 256)
            c.fill({a0, top + 1, a1, foot}, rgb);
        else if (foot > top + 1)
            c.blend({a0, top + 1, a1, foot}, rgb, a);
        edge(foot, hi - foot);
    };
    auto along = [&](int x) { return (at.x0 + (x - rim + 0.5f) / k - x0) * step; };
    auto value = [&](const std::array<int16_t, kCurveN>& v, float u) {
        int i = std::clamp((int)u, 0, kCurveN - 2);
        float p = std::clamp(u - i, 0.0f, 1.0f);
        return (v[(size_t)i] + (v[(size_t)i + 1] - v[(size_t)i]) * p) / 100.0f;
    };
    auto line = [&](const std::array<int16_t, kCurveN>& v, float grow, float shift, float thick, uint32_t rgb, int a) {
        for (int x = px0; x < px1 && a > 0; x++) {
            float u = along(x), y = curve_y(value(v, u) * grow + shift, now);
            float lean = (curve_y(value(v, u + step) * grow, now) - curve_y(value(v, u - step) * grow, now)) / 2;
            float half = thick / 2 * std::sqrt(1 + lean * lean);
            bar(x, x + 1, y - half, y + half, rgb, a);
        }
    };
    for (int x = px0; x < px1; x++) {
        float y = curve_y(value(m.sum, along(x)) + down, now);
        bar(x, x + 1, std::round(std::min(y, zero)), std::round(std::max(y, zero)), r.toast, 256);
    }
    float z = std::round(zero);
    bar(px0, px1, z - 1, z + 1, r.light, fx_round(fx_mul(fx_int(256), tok::rail_stepTrackA)));
    int grey = fx_round(fx_mul(fx_int(256), kOne - heard));
    if (cu_.from >= 0 && on < kOne)
        line(cu_.own, (float)(kOne - on) / kOne, 0, 3, r.text2, grey);
    if (m.band >= 0)
        line(m.own, (float)on / kOne, 0, 3, r.text2, grey);
    line(m.sum, 1, down, 4, r.key, 256);
}

void Style::paint_curve_tile(Canvas& c, const Side& sd, int k, const CurveFace& face, int dy) const
{
    const Roles& r = tint_to_;
    Rect t = curve_tile(sd, k);
    int inset = kPullGap, room = t.x1 - t.x0 - inset - inset * 3 / 4;
    t.y0 += dy;
    t.y1 += dy;
    if (c.clip().intersect(t).empty())
        return;
    const uint32_t on = face.glass ? key_mix(r.dark, r.accent, kOne * 3 / 4) : r.accent;
    c.fill(t, key_mix(r.toast, on, face.lit));
    auto word = [&](TextStyle st, const std::string& s, int base, uint32_t rgb) {
        if (int w = (fonts_.width64(st, s.c_str()) + 63) / 64; w > room && w > 0)
            st.px = std::max(1, st.px * room / w);
        draw_line(c, st, s, t.x0 + inset, base, rgb, false);
    };
    word(kEqGain, curve_.names[k], t.y0 + 36, key_mix(face.glass ? r.light : r.text2, r.on_accent, face.lit));
    word(kTileWord, face.word, t.y0 + 76, key_mix(r.light, r.on_accent, face.lit));
}

void Style::paint_pic(Canvas& c) const
{
    const Side& sd = sides_[front_];
    if (Rect all{0, 0, kPicW + 2 * kPicRim, kPicH + 2 * kPicRim}; !c.clip().intersect(all).empty()) {
        c.fill(all, tint_to_.dark);
        paint_graph(c, sd, pic_.m, pic_.at, kPicAt, kPicPart);
    }
    for (int k = 0; k < kCurveTiles; k++)
        if (pic_.tiles >> k & 1)
            paint_curve_tile(c, sd, k, pic_.face[k], kPicTileY - kCurveTileY);
}

void Style::paint_curve(Canvas& c, const Side& sd) const
{
    const Roles& r = tint_to_;
    int64_t now = frame_now_;
    if (!c.clip().intersect({kScreen.x0, kCurveTop, px_of(tok::rail_x0), kCurveEnd}).empty()) {
        int x0 = px_of(tok::rail_contentX0), wide = edge_of(sd) - x0;
        paint_graph(c, sd, curve_, now, {}, 4);
        static constexpr std::pair<int, const char*> kAt[] = {{2330, "100"}, {5663, "1k"}, {8997, "10k"}};
        for (const auto& [at, word] : kAt) {
            int w = (fonts_.width64(kEqGain, word) + 63) / 64;
            fonts_.draw(c, kEqGain, word, (x0 + wide * at / kCurveUnit - w / 2) * 64, kCurveEnd - 4, r.text2, 256);
        }
        CurveMark mark[kCurveMarks];
        curve_marks(sd, now, mark);
        for (int i = 0; i < kCurveMarks; i++)
            if (mark[i].a > 0)
                fonts_.draw(c, kEqGain, kCurveWord[i], mark[i].x * 64, mark[i].base, r.text2, mark[i].a);
        std::vector<CurveDot> dots;
        curve_dots(sd, now, dots);
        for (const CurveDot& d : dots) {
            int out = d.half + kCurveRim;
            c.fill(Rect{d.x - out, d.y - out, d.x + out, d.y + out}, r.dark);
            c.fill(Rect{d.x - d.half, d.y - d.half, d.x + d.half, d.y + d.half}, d.rgb);
        }
    }
    for (int k = 0; k < kCurveTiles; k++)
        paint_curve_tile(c, sd, k, curve_face(k, now), 0);
}

fx Style::curve_lit(int field, int64_t now) const
{
    int ms = ms_of(tok::rail_answerMs), bit = 1 << field;
    fx q = cu_.edit_at < 0 ? kOne : soft(std::clamp<int64_t>(now - cu_.edit_at, 0, ms), ms);
    return fx_lerp(cu_.edit0 & bit ? kOne : 0, curve_.edit & bit ? kOne : 0, q);
}

void Style::col_page(Frame& f, uint16_t first, int side, Rect band, int64_t now, int a) const
{
    const Side& sd = sides_[side];
    bool face = artist_side(sd);
    int s = face ? -face_dy(side == narrow_ ? sides_[front_] : sd) : col_scroll(sd, now), top = list_top(sd);
    int foot = face ? face_end(sd) + (sd.name_off && sd.face_low ? kLowRise : 0) : cols_foot();
    uint16_t body = face ? kOpFaceBody : kOpHomeBody, under = face ? kOpFaceGround : kOpHomeGround;
    if (dev_side(sd))
        foot = top - std::abs(s);
    auto page = [&](uint16_t id, Rect at, int dy) {
        if (Op* o = at.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id))) {
            o->layer = (uint16_t)(kStyP0 + side);
            o->version = pl_[side].ver;
            o->stand = pl_[side].stand();
            o->src = {at.x0, at.y0 - dy, at.x1, at.y1 - dy};
            o->blend = a < 256 ? Blend::Over : Blend::Ground;
            o->a = a;
            if (dy) {
                o->xf = Xform::at(0, fx_int(dy));
                o->clip = at;
            }
        }
    };
    auto ground = [&](uint16_t id, Rect at) {
        if (Op* o = at.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + id))) {
            o->src = at;
            o->rgb = roles_.dark;
            o->a = a;
        }
    };
    int y0 = std::max(top, top - s), y1 = std::max(top, foot - s);
    page(kOpPage, band.intersect({kScreen.x0, kScreen.y0, kScreen.x1, top}), 0);
    page(body, band.intersect({kScreen.x0, y0, kScreen.x1, y1}), -s);
    ground(under, band.intersect({kScreen.x0, y1, kScreen.x1, kScreen.y1}));
    if (s < 0 && !dev_side(sd))
        ground(face ? kOpFaceFold : kOpFoldGround, band.intersect({kScreen.x0, top, kScreen.x1, y0}));
}

void Style::paint_cols(Canvas& c, const Side& sd) const
{
    const ColModel& m = cols_;
    int x0 = px_of(tok::rail_contentX0), gap = px_of(tok::rail_eqGap), half = px_of(tok::rail_eqBarW) / 2;
    int wide = px_of(tok::rail_contentX1) - x0, foot = px_of(tok::rail_eqY1);
    uint32_t dim = mix(roles_.light, fx_round(fx_mul(fx_int(100), tok::rail_stepTrackA)), roles_.dark);
    auto text = [&](TextStyle st, const std::string& s, int cx, int room, int base) {
        if (sd.narrow)
            st.px = st.px * (sd.narrow - x0) / wide;
        int w = (fonts_.width64(st, s.c_str()) + 63) / 64;
        if (w > room) {
            st.px = st.px * room / w;
            w = (fonts_.width64(st, s.c_str()) + 63) / 64;
        }
        draw_line(c, st, s, cx - w / 2, base, roles_.text2, false);
    };
    for (int i = 0; i < (int)m.cols.size(); i++) {
        Rect r = col_rect(sd, i);
        int cx = (r.x0 + r.x1) / 2, room = r.x1 - r.x0 + gap, zero = col_y(0), y = col_y(m.cols[(size_t)i].gain10);
        if (c.clip().intersect({r.x0 - gap / 2, r.y0, r.x1 + gap / 2, kColFoot}).empty())
            continue;
        text(kEqFreq, m.cols[(size_t)i].freq, cx, room, foot + fonts_.ascent(kEqFreq.px));
        if (col_drawn(i))
            continue;
        int over = std::min(y, zero), num = over - fonts_.ascent(kEqGain.px) - fonts_.descent(kEqGain.px);
        c.fill({cx, r.y0, cx + 1, num}, roles_.track);
        c.fill({cx, over, cx + 1, r.y1}, roles_.track);
        c.fill({r.x0, zero, r.x1, zero + 1}, dim);
        if (y != zero)
            c.fill({cx - half, std::min(y, zero), cx + half, std::max(y, zero)}, tint_to_.key);
        text(kEqGain, m.cols[(size_t)i].gain, cx, room, std::min(y, zero) - fonts_.descent(kEqGain.px));
    }
}

void Style::paint_col_text(Canvas& c) const
{
    for (int i = 0; curve_.on && i < kCurveMarks; i++)
        if (Rect s = curve_word(i); !c.clip().intersect(s).empty())
            draw_line(c, kEqGain, kCurveWord[i], s.x0 + kCurveWordPad, s.y0 + kEqGainBase, tint_to_.text2, false);
    for (int i = 0; i < kColSlots; i++) {
        Rect s = col_slot(i);
        if (col_.text[i].empty() || c.clip().intersect(s).empty())
            continue;
        int w = (fonts_.width64(kEqGain, col_.text[i].c_str()) + 63) / 64;
        draw_line(c, kEqGain, col_.text[i], (s.x0 + s.x1 - w) / 2, s.y0 + kEqGainBase, roles_.light, false);
    }
}

void Style::kb_dress(KbDress& d, int& keys, bool hint) const
{
    const Roles& r = tint_to_;
    int top = px_of(tok::rail_textTop), pitch = px_of(tok::rail_textPitch);
    d.pal = {r.dark, r.card, r.key, r.light, r.text2, r.light, r.key, r.on_key};
    d.row = {px_of(tok::rail_contentX0), top, px_of(tok::rail_contentX1), top + pitch};
    d.w = px_of(tok::rail_x0);
    d.fade = ms_of(tok::rail_answerMs);
    d.ink = key_ink;
    keys = top + (hint ? 2 : 1) * pitch;
}

fx Style::kb_pose(int64_t now) const
{
    if (!kb_.on)
        return kOne;
    int ms = kb_ms();
    if (kb_pull_ > 0)
        return std::min(kOne, (fx)std::lround(kb_pull_ * kOne / kKeysShift));
    fx q = kb_.at < 0 ? 0 : soft(std::clamp<int64_t>(now - kb_.at, 0, ms), ms);
    return fx_lerp(kb_.from, kb_.in ? 0 : kOne, q);
}

void Style::kb_back(int64_t now)
{
    fx from = kb_pose(now);
    kb_pull_ = 0;
    kb_ = KbSlide{};
    kb_.from = from;
    kb_.in = kb_.on = true;
    kb_.at = now;
    seq_++;
}

void Style::kb_step(int64_t now)
{
    bool finds = search_side(sides_[front_]) && !viewing();
    if (kb_pull_ > 0 && !(sw_.on && sw_.hold))
        kb_back(now);
    if (find_keys() || (!busy() && !sw_.on) || !search_side(sides_[front_]))
        kb_find_ = find_keys();
    find_shut_ = find_shut_ && kb_find_;
    if (kb_find_ && finds && !busy() && down_ && !sw_.on && down_hit_ && down_t_.hit == Hit::Row &&
        now - down_at_ >= kPressRest)
        find_shut_ = true;
    bool rode = kb_ride_ && !busy();
    if (rode) {
        kb_ride_ = false;
        kb_ = KbSlide{};
        if ((finds && find_keys()) ||
            (viewing() && vshow_.kb && vent_.move != Move::Leaving && kb_side(sides_[front_]))) {
            kb_.in = kb_.on = true;
            kb_.at = now - kb_ms();
        }
        seq_++;
    }
    bool shown = kb_.on && kb_.in;
    if (kb_hides())
        kb_gone_ = true;
    else if (!viewing() || (vent_.move == Move::Rest && !busy() && (!vshow_.kb || (view_.open && view_.kb))))
        kb_gone_ = false;
    auto rides = [&](const Side& sd) { return kb_view(sd) || (kb_side(sd) && (kb_.in || find_keys())); };
    bool rider = busy() && (rides(sides_[move_.from]) || rides(sides_[move_.to]));
    if (kb_ride_ && !viewing() && !rider) {
        kb_ride_ = false;
        kb_ = KbSlide{};
        shown = false;
    }
    kb_ride_ = kb_ride_ || (rider && !wipes() && (!kb_gone_ || shown));
    bool in = kb_ride_ || (viewing() && vshow_.kb && !kb_gone_ && vent_.move != Move::Leaving) ||
              (find_keys() && finds && !busy());
    if (in != kb_.in) {
        fx from = kb_pose(now);
        kb_pull_ = 0;
        kb_ = KbSlide{};
        kb_.from = from;
        kb_.in = in;
        kb_.on = true;
        kb_.at = in ? -1 : now;
        seq_++;
        log_info("funeos: style keys %s at %lld\n", in ? "in" : "out", (long long)now);
    }
    if (!kb_.on)
        return;
    if (kb_.at < 0 && keys_.ready && (!drawn_ || kb_ride_ || kb_near(now)))
        kb_.at = now;
    if (kb_.at >= 0 && (!drawn_ || kb_ride_ || (rode && in)))
        kb_.at = std::min(kb_.at, now - kb_ms());
    if (kb_.at < 0 || kb_.done)
        return;
    seq_++;
    kb_.done = now - kb_.at >= kb_ms();
    if (!kb_.done)
        return;
    log_info("funeos: style keys %s landed at %lld\n", in ? "in" : "out", (long long)now);
    if (!in)
        kb_ = KbSlide{};
}

bool Style::kb_near(int64_t now)
{
    kb_.asked = kb_.asked < 0 ? now : kb_.asked;
    if (waited(kb_.asked) || !keys_near_)
        return true;
    if (!keys_near_()) {
        kb_.held = now;
        return false;
    }
    return kb_.held < 0 || now - kb_.held >= kCopyRest;
}

void Style::kb_ops(Frame& f, uint16_t first, int64_t now) const
{
    int x1 = px_of(tok::rail_x0), dx = fx_round(fx_mul(fx_int(kKeysShift), kb_pose(now)));
    if (!kb_.on || kb_.at < 0 || !keys_.ready || dx >= x1 || !keys_draw_)
        return;
    if (Op* o = f.add(OpKind::Group, (uint16_t)(first + kOpKeys)))
        o->clip = {kScreen.x0, px_of(tok::rail_statusH), x1, kScreen.y1};
    for (size_t i = 0; i < std::size(keys_.press); i++)
        if (Rect r = keys_.press[i].intersect({kScreen.x0, kScreen.y0, x1, keys_.top}); !r.empty())
            keys_draw_(f, (uint16_t)(first + Keyboard::kFanOps + 1 + i), r, dx, 256, false);
    keys_draw_(f, first, {kScreen.x0, keys_.top, x1, kScreen.y1}, dx, 256, true);
    f.add(OpKind::End, 0);
}

void Style::kb_row_op(Frame& f, uint16_t first, Rect band) const
{
    int y = px_of(tok::rail_textTop);
    Rect r = Rect{kScreen.x0, y, px_of(tok::rail_x0), y + px_of(tok::rail_textPitch)}.intersect(band);
    if (keys_.ready && keys_draw_ && !r.empty())
        keys_draw_(f, (uint16_t)(first + kOpKbRow), r, 0, 256, false);
}

void Style::kb_band(Frame& f, uint16_t first, Rect band) const
{
    Rect r = Rect{kScreen.x0, keys_.top, px_of(tok::rail_x0), kScreen.y1}.intersect(band);
    if (kb_.on && kb_.at >= 0 && keys_.ready && keys_draw_ && !r.empty())
        keys_draw_(f, (uint16_t)(first + kOpKeys), r, fx_round(fx_mul(fx_int(kKeysShift), kb_pose(frame_now_))), 256,
                   false);
}

Rect Style::code_secret() const
{
    int s = std::max(code_built_, code_posted_);
    if (s == 1 && !code_at_.empty())
        return code_at_;
    int y1 = px_of(tok::rail_textTop) + kCodeRows * px_of(tok::rail_textPitch);
    return s > 1 ? kScreen : s ? Rect{kScreen.x0, px_of(tok::rail_statusH), kPortraitW, y1} : Rect{};
}

bool Style::bar_typed(int x, int y) const
{
    const Side& sd = sides_[front_];
    Target t = hit(sd, x, y);
    Item it;
    if (!bar_open() || t.hit != Hit::Row || t.n != bar_row(sd) || !list_item(sd, t.n, it) ||
        it.value.empty())
        return false;
    return x >= bar_value_x(it);
}

int Style::bar_value_x(const Item& it) const
{
    int w = (fonts_.width64(kTextValue, it.value.c_str()) + 63) / 64;
    return px_of(tok::rail_contentX1) - w - px_of(tok::rail_trackTitleGap);
}

int Style::set_key_at(int x, int y) const
{
    const Side& sd = sides_[front_];
    Target t = hit(sd, x, y);
    return page_side(sd, PageId::Settings) && sd.item != kNone && t.hit == Hit::Row && pressable(sd, t.n)
               ? set_.rows[sd.item][(size_t)t.n].key
               : -1;
}

int Style::view_item_at(int x, int y) const
{
    const Side& sd = sides_[front_];
    Target t = hit(sd, x, y);
    return (Screen)sd.screen == Screen::View && t.hit == Hit::Row && pressable(sd, t.n) ? view_item(sd, t.n) : -1;
}

const Style::Side* Style::pick_shown() const
{
    if (pick_side(sides_[front_]))
        return &sides_[front_];
    return busy() && pick_side(sides_[move_.to]) ? &sides_[move_.to] : nullptr;
}

bool Style::pick_holds() const
{
    return pick_shown() && (!busy() || sides_[move_.to].screen != (int)Screen::Home);
}

bool Style::pick_seen(int slot) const
{
    const Side* sd = pick_shown();
    int i = pick_[slot].item;
    if (!sd || i < 0 || i >= pick_count(*sd))
        return false;
    return !pick_rect(*sd, i).intersect({kScreen.x0, list_top(*sd), kScreen.x1, kScreen.y1}).empty();
}

void Style::pick_cells()
{
    const Side* sd = pick_shown();
    bool holds = pick_holds();
    for (int k = 0; k < kPickCells; k++) {
        Cell& c = cells_[kCellPick + k];
        if (sd && (holds || c.id == kNone))
            continue;
        if (std::exchange(pick_[k], PickCell{}).item >= 0 && c.id == kNone)
            c = Cell{};
    }
    if (!sd)
        return;
    int lo = first_row(*sd) * kPickAcross;
    for (int i = lo, n = std::min(pick_count(*sd), lo + kPickCells); i < n; i++) {
        const std::string& name = sd->view->words[(size_t)i];
        int k = pick_slot(i);
        PickCell& p = pick_[k];
        if ((p.item == i && p.name == name) || (!holds && cells_[kCellPick + k].id != kNone))
            continue;
        p = {i, name};
        cells_[kCellPick + k] = Cell{};
    }
}

bool Style::pick_ask()
{
    const Side* sd = pick_shown();
    int lo = sd ? first_row(*sd) * kPickAcross : 0, n = sd ? std::min(pick_count(*sd), lo + kPickCells) : 0;
    for (int i = std::max(lo, 1); i < n; i++) {
        int k = kCellPick + pick_slot(i);
        Cell& c = cells_[k];
        if (c.full || c.failed || c.bare || pick_[pick_slot(i)].item != i)
            continue;
        for (Cell& o : cells_)
            if (&o != &c && !o.full)
                o.card = false;
        want_card(k);
        bool lost = c.lost, asked = tiles_.card_ask(sd->view->words[(size_t)i], kPickSide);
        c.lost = asked && tiles_.card_lost();
        c.failed = c.lost && !tiles_.cover_held();
        c.bare = !asked || tiles_.card_none();
        if (c.lost != lost || c.bare)
            seq_++;
        if (!c.failed && !c.bare)
            return true;
    }
    return false;
}

void Style::ring_run(Frame& f, uint16_t& id, Rect box, int g, fx q, uint32_t rgb, Rect clip) const
{
    int mid = (box.y0 + box.y1) / 2, w = box.x1 - box.x0, up = mid - box.y0, down = box.y1 - mid;
    auto put = [&](Rect r) {
        if (Op* o = r.empty() ? nullptr : f.add(OpKind::Fill, id++)) {
            o->src = r;
            o->rgb = rgb;
            o->clip = clip;
        }
    };
    for (bool top : {true, false}) {
        int side = top ? up : down, n = fx_round(fx_mul(fx_int(2 * side + w), q));
        int a = std::min(n, side), b = std::clamp(n - side, 0, w), c = std::clamp(n - side - w, 0, side);
        int y0 = top ? box.y0 : box.y1 - g;
        put(top ? Rect{box.x1 - g, mid - a, box.x1, mid} : Rect{box.x1 - g, mid, box.x1, mid + a});
        put({box.x1 - b, y0, box.x1, y0 + g});
        put(top ? Rect{box.x0, box.y0, box.x0 + g, box.y0 + c} : Rect{box.x0, box.y1 - c, box.x0 + g, box.y1});
    }
}

std::shared_ptr<const SignModel> Style::sign_snap(const SignModel& m) const
{
    std::shared_ptr<SignModel> s = std::make_shared<SignModel>(m);
    int x0 = px_of(tok::rail_contentX0), wide = (px_of(tok::rail_contentX1) - x0) * 64;
    std::string hint = m.hint_given ? m.hint : cased(m.hint);
    s->secret = m.code;
    if (!m.pending && !hint.empty())
        s->parts = wrap_lines(fonts_, kTextValue, hint, wide, SIZE_MAX);
    for (int i = 0; m.pending && i < 2; i++) {
        int w64 = i ? (kSignNarrowX1 - x0) * 64 : wide;
        std::vector<std::string>& out = s->steps[i];
        auto put = [&](const std::string& t) {
            for (std::string& l : wrap_lines(fonts_, kSignStep, t, w64, SIZE_MAX))
                out.push_back(std::move(l));
        };
        std::string at = m.address;
        if (fonts_.width64(kSignStep, at.c_str()) > w64)
            at = at.substr(0, std::min(at.find('/'), at.size()));
        if (!at.empty() && fonts_.width64(kSignStep, at.c_str()) <= w64)
            out.push_back(at);
        for (const std::string& c : m.codes)
            if (!c.empty())
                put(c);
        s->secret = s->secret || !out.empty();
        if (!hint.empty())
            put(hint);
        out.resize(std::min(out.size(), (size_t)kSignLines));
    }
    return s;
}

bool Style::sign_hot(int side) const
{
    const Side& sd = sides_[side];
    return sign_page(sd) && sd.sign && (sd.sign->secret || (sd.hot && pl_[side].whole < sd.hot_ver));
}

Rect Style::sign_secret() const
{
    int s = std::max(sign_built_, sign_posted_);
    return s > 1 ? kScreen : s ? Rect{kScreen.x0, kSignY, kPortraitW, kScreen.y1 - px_of(tok::rail_textPitch)} : Rect{};
}

int Style::sign_veil(int64_t now) const
{
    int ms = ms_of(tok::rail_panelMs);
    fx q = soft(std::clamp<int64_t>(now - sg_.at, 0, ms), ms);
    switch (sg_.phase) {
    case Veil::None:
        return 0;
    case Veil::Rise:
        return fx_round(fx_lerp(fx_int(sg_.a0), fx_int(256), q));
    case Veil::Whole:
        return 256;
    case Veil::Fall:
        return fx_round(fx_lerp(fx_int(sg_.a0), 0, q));
    }
    return 0;
}

Rect Style::sign_card(const Side& sd) const
{
    int x0 = px_of(tok::rail_contentX0), x1 = sd.narrow ? sd.narrow - kSignGap : px_of(tok::rail_contentX1);
    return square(x0 + (x1 - x0 - kSignSide) / 2, kSignY, kSignSide);
}

int Style::sign_base(int line) const
{
    int a = fonts_.ascent(kSignStep.px), d = fonts_.descent(kSignStep.px), h = px_of(tok::rail_homeSubLine);
    return px_of(tok::rail_signStepsTop) + line * h + a + (h - a - d) / 2;
}

void Style::sign_word_op(Frame& f, uint16_t id, const Side& sd, int a) const
{
    const Pl& p = pl_[kPlText2];
    if (sign_word_.empty() || p.whole < sign_ver_ || a <= 0)
        return;
    if (Op* o = f.add(OpKind::Quad, id)) {
        int x = edge_of(sd) - (kSignSlot.x1 - kSignSlot.x0), y = px_of(tok::rail_headerBaseline) - kSignWordBase;
        o->layer = kStyText2;
        o->version = p.ver;
        o->stand = p.stand();
        o->src = kSignSlot;
        o->xf = Xform::at(fx_int(x - kSignSlot.x0), fx_int(y - kSignSlot.y0));
        o->clip = {x, y, edge_of(sd), y + kTextSlotH};
        o->a = a;
    }
}

void Style::sign_ops(Frame& f, uint16_t first, int side, int64_t now) const
{
    const Side& sd = sides_[side];
    sign_word_op(f, (uint16_t)(first + kOpSignWord), sd, 256);
    int a = side == front_ && !running() ? sign_veil(now) : 0;
    if (Op* o = a > 0 ? f.add(OpKind::Fill, (uint16_t)(first + kOpSignVeil)) : nullptr) {
        int y1 = sg_.deep ? kScreen.y1 : kScreen.y1 - px_of(tok::rail_textPitch);
        o->src = {kScreen.x0, list_top(sd), px_of(tok::rail_x0), y1};
        o->rgb = roles_.dark;
        o->a = a;
    }
}

void Style::paint_sign(Canvas& c, const Side& sd) const
{
    if (!sd.sign)
        return;
    Rect card = sign_card(sd);
    if (sd.sign->code && !c.clip().intersect(card).empty()) {
        c.fill(card, kCodePaper);
        qr_draw(c, sd.sign->qr, card, kCodeInk, kCodePaper);
    }
    const std::vector<std::string>& steps = sign_steps(sd);
    for (size_t i = 0; i < steps.size(); i++)
        draw_line(c, kSignStep, steps[i], px_of(tok::rail_contentX0), sign_base((int)i), roles_.text2, false);
}

void Style::paint_scrub(Canvas& c) const
{
    bool live = scrub_on_ || (scrub_out_ >= 0 && frame_now_ < scrub_out_ + ms_of(tok::rail_answerMs));
    Rect at = scrub_slot(scrub_slot_);
    if (!live || scrub_at_ < 0 || c.clip().intersect(at).empty())
        return;
    std::string s = section_letter(scrub_sec_[(size_t)scrub_at_]);
    if (s.size() == 1 && s[0] >= 'a' && s[0] <= 'z')
        s[0] = (char)(s[0] - 'a' + 'A');
    int w = at.x1 - at.x0, h = at.y1 - at.y0;
    int base = at.y0 + (h + fonts_.ascent(kHeadBig.px) - fonts_.descent(kHeadBig.px)) / 2;
    int x64 = at.x0 * 64 + (w * 64 - fonts_.width64(kHeadBig, s.c_str())) / 2;
    fonts_.draw(c, kHeadBig, s.c_str(), x64, base, roles_.light, 256);
}

void Style::paint_sign_word(Canvas& c) const
{
    if (!sign_word_.empty() && !c.clip().intersect(kSignSlot).empty())
        draw_line(c, kHeaderCount, sign_word_, kSignSlot.x1, kSignSlot.y0 + kSignWordBase, roles_.text2, true);
}

void Style::paint_pins(Canvas& c, const Side& sd) const
{
    Item it;
    for (int row = list_size(sd) - pins(sd); pins(sd) && row < list_size(sd); row++)
        if (list_item(sd, row, it))
            row_lines(c, sd, it, pin_top(sd, row), 0, false);
}

bool Style::folding(const Side& sd, int64_t now) const
{
    return set_fold_.at >= 0 && now - set_fold_.at < ms_of(tok::rail_panelMs) && sd.keyed &&
           page_side(sd, set_fold_.page) && sd.item == set_fold_.item;
}

int Style::fold_shift(const Side& sd, int64_t now) const
{
    int ms = ms_of(tok::rail_panelMs);
    if (!set_fold_.from || !folding(sd, now))
        return 0;
    return fx_round(fx_mul(fx_int(set_fold_.from),
                           kOne - curve(Curve::Arrive, fx_div(fx_int((int)(now - set_fold_.at)), fx_int(ms)))));
}

int Style::set_dy(const Side& sd, int row, int64_t now) const
{
    if (page_slot(sd.page) < 0 || !folding(sd, now))
        return 0;
    FoldDraw fd[kTextSlots];
    for (int m = 0, n = fold_draw(sd, now, fd, kTextSlots); m < n; m++)
        if (fd[m].to == row)
            return fd[m].top - top_of(sd, row);
    return 0;
}

void Style::wrap_rows(SetModel& m) const
{
    int room64 = (px_of(tok::rail_contentX1) - px_of(tok::rail_contentX0)) * 64;
    for (std::vector<SetRow>& rows : m.rows) {
        if (std::none_of(rows.begin(), rows.end(), [](const SetRow& r) { return r.line || !r.room.empty(); }))
            continue;
        std::vector<SetRow> out;
        for (SetRow& r : rows) {
            std::vector<std::string> parts;
            if (!r.room.empty()) {
                TextStyle st{Weight::StyleSemiBold, px_of(tok::rail_textTitle)};
                int beside = fonts_.width64(kTextValue, r.room.c_str()) + px_of(tok::rail_trackTitleGap) * 64;
                parts = wrap_lines(fonts_, st, r.title, room64 - beside, SIZE_MAX);
                size_t at = parts.size() < 2 ? std::string::npos : r.title.find(parts[0]);
                if (at != std::string::npos)
                    at = r.title.find_first_not_of(' ', at + parts[0].size());
                if (at != std::string::npos) {
                    SetRow tail = r;
                    tail.title = r.title.substr(at);
                    tail.value.clear();
                    tail.svc += "/1";
                    tail.part = SetRow::Tail;
                    r.title = std::move(parts[0]);
                    r.part = SetRow::Lead;
                    out.push_back(std::move(r));
                    out.push_back(std::move(tail));
                    continue;
                }
                parts.clear();
            }
            if (r.line)
                parts = wrap_lines(fonts_, kTextValue, r.title_given ? r.title : cased(r.title), room64, SIZE_MAX);
            if (parts.size() < 2) {
                out.push_back(std::move(r));
                continue;
            }
            for (size_t k = 0; k < parts.size(); k++) {
                SetRow p = r;
                p.title = std::move(parts[k]);
                p.title_given = true;
                p.svc += "/" + std::to_string(k);
                out.push_back(std::move(p));
            }
        }
        rows = std::move(out);
    }
}

int Style::fold_draw(const Side& sd, int64_t now, FoldDraw* out, int cap) const
{
    int ms = ms_of(tok::rail_panelMs), n = 0;
    int y = top_of(sd, 0) + fold_shift(sd, now);
    fx q = curve(Curve::Arrive, fx_div(fx_int((int)std::min<int64_t>(now - set_fold_.at, ms)), fx_int(ms))), acc = 0;
    for (const FoldRow& r : set_fold_.rows) {
        fx k = r.kind == FoldRow::Stay ? kOne : r.kind == FoldRow::Gone ? kOne - q : q;
        bool head = r.to >= 0 ? head_row(sd, r.to) : r.row.key == kRowHead;
        SetRow::Part part = r.to >= 0 ? part_of(sd, r.to) : r.row.part;
        int h = head ? kSetHeadH : part_h(part), top = y + fx_round(acc), slot = slot_by_id(sd, r.id);
        acc += fx_mul(fx_int(h), k);
        if (slot < 0 || k <= 0 || n == cap || top + h <= list_top(sd) || top >= kScreen.y1)
            continue;
        out[n++] = {slot, top, k, r.to, h, head ? kSetHeadDy : part == SetRow::Tail ? kTwoDy : kTextSlotDy};
    }
    return n;
}

void Style::fold_quad(Frame& f, uint16_t id, uint16_t layer, const FoldDraw& d, int dx, Rect view, int a) const
{
    int h = fx_round(fx_mul(fx_int(d.h), d.k));
    Rect s = text_slot(d.slot), clip = Rect{kScreen.x0, d.top, kScreen.x1, d.top + h}.intersect(view);
    Op* o = clip.empty() || a <= 0 ? nullptr : f.add(OpKind::Quad, id);
    if (!o)
        return;
    const Pl& p = pl_[pl_of(layer)];
    o->layer = layer;
    o->version = p.ver;
    o->stand = p.stand();
    o->src = s;
    o->xf = Xform::at(fx_int(dx - s.x0), fx_int(d.top + d.dy - s.y0));
    o->clip = clip;
    o->a = a;
}

bool Style::answering(int64_t now) const
{
    int kin = ms_of(tok::rail_answerMs), kms = kin + ms_of(tok::rail_keyHold) + ms_of(tok::rail_answerMs);
    int lms = ms_of(tok::rail_answerMs);
    for (size_t n = 0; n < key_at_.size(); n++)
        if (runs(key_at_[n], now, kms) && !(key_down_[n] && now - key_at_[n] >= kin))
            return true;
    if (runs(play_low_at_, now, kin))
        return true;
    bool still = line_span_ >= 0 && key_down_[(size_t)line_span_] && now - line_at_ >= lms &&
                 !runs(line_rise_, now, kin);
    if ((runs(line_at_, now, lms + ms_of(tok::rail_answerMs)) && !still) || bar_moving(now) || fields_moving(now) ||
        cols_moving(now) || set_moving(now) || (rd_.on && rd_.pull.at >= 0) || (pre_drag_ == 2 && pre_pull_.at >= 0) ||
        runs(set_fold_.at, now, ms_of(tok::rail_panelMs)) || fm_.at != -1 ||
        runs(scrub_out_, now, ms_of(tok::rail_answerMs)) ||
        (scrub_on_ && runs(scrub_in_, now, ms_of(tok::rail_answerMs))) || runs(tint_at_, now, kKeyFadeMs))
        return true;
    int in_ms = ms_of(tok::rail_panelMs), at_ms = sb_.move ? std::max(in_ms, ms_of(tok::rail_answerMs)) : in_ms;
    int edge_ms = std::max(sb_.top.t1 + sb_.top.t2, sb_.bottom.t1 + sb_.bottom.t2);
    if (sb_.span >= 0 && sb_.pause < 0 &&
        ((sb_.out < 0 && (runs(sb_.at, now, std::max(at_ms, edge_ms)) || runs(sb_.ease, now, in_ms) ||
                          runs(sb_.lat, now, sb_.lms) || (sb_.parts && runs(sb_.pat, now, in_ms)))) ||
         runs(sb_.out, now, band_out_ms() + ms_of(tok::rail_answerMs)) ||
         runs(sb_.gone, now, ms_of(tok::rail_answerMs))))
        return true;
    if (fold_moving(now) || runs(rd_.out, now, ms_of(tok::rail_panelMs)) || seek_runs(now) ||
        sg_.phase != Veil::None)
        return true;
    if (const FormRun* r = menu_run()) {
        int64_t out = form_out_at(*r);
        bool opening = r->in_at >= 0 && now < form_land(*r), closing = r->pause < 0 && now >= out;
        if (opening || closing || runs(wh_.turn_at, now, ms_of(tok::rail_panelMs)) ||
            (wh_.press >= 0 && (wh_.lift >= 0 || runs(wh_.press_at, now, in_ms))))
            return true;
    }
    bool pressed = pr_.pick >= 0 || (pr_.on && pull_moves(now)) ||
                   (wh_.press >= 0 && (wh_.lift >= 0 || runs(wh_.press_at, now, in_ms)));
    if (pr_.on && (!pull_rest(now) || pressed))
        return true;
    if (due_.n >= 0 || keys_.fades)
        return true;
    return tab_moves(now) || runs(roll_.at, now, ms_of(tok::rail_answerMs)) ||
           runs(lv_at_, now, ms_of(tok::rail_panelMs)) ||
           (tval_.from >= 0 && runs(tval_.at, now, ms_of(tok::rail_answerMs))) ||
           runs(level_at_, now, ms_of(tok::rail_answerMs));
}

bool Style::keys_shown(int64_t now) const
{
    bool held = line_span_ >= 0 && line_at_ >= 0 && key_down_[(size_t)line_span_];
    return now_.seek_key >= 0 || sb_.span >= 0 || held ||
           runs(line_at_, now, ms_of(tok::rail_answerMs) + ms_of(tok::rail_answerMs));
}

int64_t Style::song_wake(int64_t now) const
{
    const Now& n = shown_.now;
    bool home = sides_[front_].screen == (int)Screen::Home;
    if (!drawn_ || held_still_ || !shown_.playing || !n.valid || n.seek || shown_.len <= 0 || rd_.on ||
        loads_ || (!home && fill_a(now) <= 0))
        return -1;
    int span = home ? kHomeSpan : kPortraitH, px = fill_px(shown_.pos, shown_.len, span);
    int64_t next = px >= span ? -1 : ((2 * px + 1) * shown_.len + 2 * span - 1) / (2 * span);
    int64_t left = (next - now_.pos_ms) * 100, up = left > 0 ? now_.speed - 1 : 0;
    return next < 0 ? -1 : std::max(now + 1, now_.at + (left + up) / now_.speed);
}

int64_t Style::wake_at(int64_t now) const
{
    int64_t w = tab_wake(now);
    if (int64_t at = wait_wake(now); at >= 0)
        w = w < 0 ? at : std::min(w, at);
    if (recent_moving(now))
        w = w < 0 ? rm_.end : std::min(w, rm_.end);
    if (pins_moving(now))
        w = w < 0 ? pm_.end : std::min(w, pm_.end);
    if (const FormRun* r = menu_run(); r && r->in_at >= 0 && r->pause < 0 && now < form_out_at(*r))
        w = w < 0 ? form_out_at(*r) : std::min(w, form_out_at(*r));
    if (int64_t pw = pull_close_at(); pw >= 0)
        w = w < 0 ? pw : std::min(w, pw);
    if (int64_t sw = set_wake(); sw >= 0)
        w = w < 0 ? sw : std::min(w, sw);
    if (warm_due_ || queue_owed() || (sign_owed() && sign_clear(now)))
        w = w < 0 ? now + 1 : std::min(w, now + 1);
    if (int64_t iw = in_wake(now); iw >= 0)
        w = w < 0 ? iw : std::min(w, iw);
    if (dip_.side >= 0 && now < dip_.at)
        w = w < 0 ? dip_.at : std::min(w, dip_.at);
    if (press_.wait >= 0)
        w = w < 0 ? press_.wait_at : std::min(w, press_.wait_at);
    if (press_.row >= 0 && now < press_.at)
        w = w < 0 ? press_.at : std::min(w, press_.at);
    if (ctl_.n >= 0 && now < ctl_.at)
        w = w < 0 ? ctl_.at : std::min(w, ctl_.at);
    if (hold_at_ >= 0)
        w = w < 0 ? hold_at_ : std::min(w, hold_at_);
    if (want_ >= 0)
        w = w < 0 ? want_to_ : std::min(w, want_to_);
    if (int64_t fw = fold_due(); fw >= 0)
        w = w < 0 ? fw : std::min(w, fw);
    if (text_left_ || art_left_ || (curve_.on && cu_.due) || (art_holds_ && art_calm()) || queue_keeps())
        w = w < 0 ? now + 1 : std::min(w, now + 1);
    if (first_ && woke_at_ + kFirstMost > now)
        w = w < 0 ? woke_at_ + kFirstMost : std::min(w, woke_at_ + kFirstMost);
    if (constexpr int64_t kLitMs = 500, kStepMs = 16; lit_at_ >= 0 && posted_ && now < lit_at_ + kLitMs)
        w = w < 0 ? now + kStepMs : std::min(w, now + kStepMs);
    if (int64_t pw = pic_.last + ms_of(tok::rail_answerMs); pic_.on && pic_.stale && !cdrag_.on)
        w = w < 0 ? pw : std::min(w, pw);
    if (int64_t gw = glass_wake(now); gw >= 0)
        w = w < 0 ? gw : std::min(w, gw);
    if (next_wake_ >= 0)
        w = w < 0 ? next_wake_ : std::min(w, next_wake_);
    if (scrub_on_ && scrub_to_ >= 0 && scrub_to_ != scrub_at_)
        w = w < 0 ? now + 1 : std::min(w, now + 1);
    if (int64_t lw = lyric_wake(now); lw >= 0)
        w = w < 0 ? lw : std::min(w, lw);
    if (int64_t nw = song_wake(now); nw >= 0)
        w = w < 0 ? nw : std::min(w, nw);
    if (!busy() && !held_still_ && bar_rests(now)) {
        int64_t period = 2 * ms_of(tok::rail_barMs) + ms_of(tok::rail_barRest);
        int64_t next = rest_at_ + ((now - rest_at_) / period + 1) * period;
        w = w < 0 ? next : std::min(w, next);
    }
    return w;
}

fx Style::tab_weight(int64_t now) const
{
    fx g = menu_g(now);
    if (!tab_stays(Tab::Volume) || tb_.head || g == tab_g_ ||
        (tb_.slide && runs(tb_.in, now, ms_of(tok::rail_panelMs))))
        return tab_w_;
    if (g > tab_g_)
        return g >= kOne ? kOne : tab_w_ + fx_mul(kOne - tab_w_, fx_div(g - tab_g_, kOne - tab_g_));
    return g <= 0 ? 0 : fx_mul(tab_w_, fx_div(g, tab_g_));
}

int64_t Style::tab_hold(Tab k)
{
    return k == Tab::Song ? ms_of(tok::rail_toastHold) : k == Tab::Notice ? ms_of(tok::rail_noticeHold)
                                                                         : ms_of(tok::rail_tabHold);
}

bool Style::tab_told() const
{
    auto told = [](Tab k) { return k == Tab::Song || k == Tab::Notice; };
    return told(tb_.now.kind) || told(tb_.to.kind) || asks_[(size_t)Tab::Song].at >= 0 ||
           asks_[(size_t)Tab::Notice].at >= 0;
}

bool Style::tab_blocked(int64_t now) const
{
    return menu_up(now) || pr_.on || card_holds(now) || pre_on();
}

int Style::tab_full(const TabWords& t, int64_t now) const
{
    int x0 = px_of(tok::rail_x0);
    return t.kind == Tab::Volume  ? x0 - px_of(tok::rail_volTabX0)
           : t.kind == Tab::Value ? x0 - tab_word_x0(now)
                                  : t.w;
}

int Style::tab_wide(const TabRun& t, int64_t now) const
{
    if (t.now.kind == Tab::None)
        return 0;
    int half = ms_of(tok::rail_wipeMs) / 2, ms = ms_of(tok::rail_panelMs), w = tab_full(t.now, now);
    auto to = [](int a, int b, fx q) { return fx_round(fx_lerp(fx_int(a), fx_int(b), q)); };
    if (t.turn >= 0) {
        int64_t e = std::clamp<int64_t>(now - t.turn, 0, 2 * half);
        int end = tab_full(t.to, now), most = std::max(t.w0, end);
        auto q = [&](int64_t u) { return curve(Curve::Wipe, fx_div(fx_int((int)u), fx_int(half))); };
        return e < half ? to(t.w0, most, q(e)) : to(most, end, q(e - half));
    }
    if (t.out >= 0 && now >= t.out)
        return to(t.w0, 0, soft(std::min<int64_t>(now - t.out, t.go), t.go));
    return to(t.w0, w, soft(std::clamp<int64_t>(now - t.in, 0, ms), ms));
}

Rect Style::tab_box(const TabRun& t, int64_t now) const
{
    int w = t.head ? 0 : tab_wide(t, now);
    return w > 0 ? tab_rect(tab_rows(t, now), w) : Rect{};
}

board::Span Style::tab_rows(const TabRun& t, int64_t now)
{
    int ms = ms_of(tok::rail_answerMs);
    if (t.move < 0)
        return t.rows;
    fx q = curve(Curve::Sweep, fx_div(fx_int((int)std::clamp<int64_t>(now - t.move, 0, ms)), fx_int(ms)));
    return {fx_round(fx_lerp(fx_int(t.rows0.top), fx_int(t.rows.top), q)),
            fx_round(fx_lerp(fx_int(t.rows0.bottom), fx_int(t.rows.bottom), q))};
}

fx Style::tab_g(int64_t now) const
{
    int ms = ms_of(tok::rail_panelMs);
    if (tb_.now.kind == Tab::None)
        return 0;
    if (tb_.out >= 0 && now >= tb_.out)
        return kOne - soft(std::min<int64_t>(now - tb_.out, tb_.go), tb_.go);
    return soft(std::clamp<int64_t>(now - tb_.in, 0, ms), ms);
}

int64_t Style::tab_due() const
{
    if (tb_.cut)
        return 0;
    if (tb_.now.kind == Tab::Value && pre_on() && bar_open())
        return INT64_MAX;
    int64_t due = std::max(tb_.in + ms_of(tok::rail_panelMs), tb_.last) + tab_hold(tb_.now.kind);
    return tb_.now.kind == Tab::Notice ? std::max(due, tb_.keep) : due;
}

bool Style::tab_moves(int64_t now) const
{
    return tl_.now.kind != Tab::None ||
           (tb_.now.kind != Tab::None && (tb_.turn >= 0 || tb_.out >= 0 || tb_.move >= 0 ||
                                           runs(tb_.in, now, ms_of(tok::rail_panelMs)) ||
                                           runs(land_at_, now, ms_of(tok::rail_answerMs))));
}

fx Style::level_g(int64_t now) const
{
    int ms = ms_of(tok::rail_panelMs);
    fx to = lv_on_ ? kOne : 0;
    return runs(lv_at_, now, ms) ? fx_lerp(lv_g_, to, soft(now - lv_at_, ms)) : to;
}

void Style::level_turn(int64_t now)
{
    bool on = tab_stays(Tab::Volume) || asks_[(size_t)Tab::Volume].at >= 0;
    if (on == lv_on_)
        return;
    lv_g_ = level_g(now);
    lv_on_ = on;
    lv_at_ = now;
    seq_++;
}

void Style::tab_ask(TabWords t, board::Span rows, int64_t now)
{
    if (!up_)
        return;
    asks_[(size_t)t.kind] = {std::move(t), rows, now, -1, false};
    seq_++;
    tab_step(now);
}

void Style::tab_begin(const TabAsk& a, int64_t now)
{
    TabRun& t = tb_;
    static const char* const kName[] = {"volume", "value", "hold", "notice", "song"};
    if (t.now.kind == Tab::None) {
        t = TabRun{};
        t.now = a.is;
        t.rows = a.rows;
        t.in = t.last = now;
        t.head = pr_.on;
    } else if (t.now.same(a.is)) {
        if (t.out >= 0) {
            t.w0 = tab_wide(tb_, now);
            t.in = now;
            t.out = -1;
        }
        t.last = now;
        bool key = t.now.kind == Tab::Volume || t.now.kind == Tab::Value;
        if (key && (t.rows.top != a.rows.top || t.rows.bottom != a.rows.bottom)) {
            t.rows0 = tab_rows(tb_, now);
            t.rows = a.rows;
            t.move = std::max(now, t.in + ms_of(tok::rail_panelMs));
        }
    } else {
        t.w0 = tab_wide(tb_, now);
        t.to = a.is;
        t.turn = now;
        t.out = -1;
        t.in = std::min<int64_t>(t.in, now - ms_of(tok::rail_panelMs));
    }
    t.cut = false;
    seq_++;
    log_info("funeos: style move %s asked %lld at %lld end %lld\n", kName[(size_t)a.is.kind], (long long)a.at,
             (long long)now, (long long)(now + (t.turn >= 0 ? ms_of(tok::rail_wipeMs) : ms_of(tok::rail_panelMs))));
}

void Style::tab_out(int64_t now)
{
    if (tb_.now.kind == Tab::None || tb_.out >= 0)
        return;
    if (tb_.turn >= 0) {
        tb_.cut = true;
        return;
    }
    tb_.w0 = tab_wide(tb_, now);
    tb_.rows = tab_rows(tb_, now);
    tb_.move = -1;
    tb_.out = now;
    tb_.go = ms_of(tok::rail_panelMs);
    seq_++;
}

void Style::tab_rush(int64_t now)
{
    constexpr int kRush = 100;
    TabRun& t = tb_;
    if (t.out >= 0 && t.out + t.go - now <= kRush)
        return;
    int w = tab_wide(t, now);
    if (t.turn >= 0 && now - t.turn >= ms_of(tok::rail_wipeMs) / 2)
        t.now = t.to;
    t.to = TabWords{};
    t.turn = -1;
    t.out = -1;
    tab_out(now);
    t.w0 = w;
    t.go = kRush;
}

void Style::tab_free()
{
    if (tb_.now.kind == Tab::Value || tb_.to.kind == Tab::Value)
        tval_.shown = -1;
    tb_ = TabRun{};
    seq_++;
}

void Style::tab_drop()
{
    tab_free();
    tl_ = TabRun{};
    for (TabAsk& a : asks_)
        a = TabAsk{};
    lv_on_ = false;
    lv_at_ = -1;
}

void Style::tabs_off()
{
    tab_drop();
    form_drop();
}

void Style::tab_step(int64_t now)
{
    TabRun& t = tb_;
    int wipe = ms_of(tok::rail_wipeMs), ms = ms_of(tok::rail_panelMs);
    if (t.turn >= 0 && now >= t.turn + wipe) {
        t.now = std::exchange(t.to, TabWords{});
        t.last = t.turn + wipe;
        t.turn = -1;
        seq_++;
    }
    if (t.move >= 0 && now >= t.move + ms_of(tok::rail_answerMs)) {
        t.move = -1;
        seq_++;
    }
    bool gone = (t.head && !pr_.on) || (t.out >= 0 && now >= t.out + t.go);
    if (t.now.kind != Tab::None && gone)
        tab_free();
    bool blocked = tab_blocked(now), told = t.now.kind != Tab::Volume && t.now.kind != Tab::Value;
    Screen to = dest().screen;
    bool here = t.now.kind == Tab::Song && (to == Screen::Home || to == Screen::Np || to == Screen::Lyrics);
    if (t.now.kind != Tab::None && t.turn < 0 && t.out < 0 &&
        (now >= tab_due() || here || (told && blocked)) && (tab_w_ <= 0 || tab_w_ >= kOne))
        tab_out(now);
    for (int k = 0; k < kTabKinds; k++) {
        TabAsk& a = asks_[k];
        Tab kind = (Tab)k;
        bool text = kind == Tab::Notice || kind == Tab::Song, free = kind == Tab::Volume || kind == Tab::Value;
        if (a.at < 0 || (t.turn >= 0 && !(free && t.words())))
            continue;
        if (blocked && !free) {
            if (kind == Tab::Song && now - a.at > tab_hold(kind))
                a = TabAsk{};
            continue;
        }
        if (a.wait < 0)
            a.wait = now;
        if (text && a.is.slot < 0) {
            int slot = std::max(t.now.slot, tl_.now.slot) == 0 ? 1 : 0;
            for (TabAsk& o : asks_)
                if (&o != &a && o.is.slot == slot)
                    o.is.slot = -1;
            tab_text_[slot] = a.is;
            bump_slot(form_slot(slot));
            a.is.slot = slot;
            a.is.ver = pl_[kPlText2].ver;
        }
        bool ready = text                 ? pl_[kPlText2].whole >= a.is.ver
                     : kind == Tab::Hold ? words_ && whole_(kStyMark, mark_gen_)
                                          : true;
        if (!ready) {
            if (now - a.wait > kMoveWaitMs && !std::exchange(a.said, true))
                log_info("funeos: style move tab %d waits %lld\n", k, (long long)(now - a.wait));
            break;
        }
        bool keys = free || t.now.kind == Tab::Volume || t.now.kind == Tab::Value;
        bool there = t.rows.top == a.rows.top && t.rows.bottom == a.rows.bottom;
        if (t.now.kind != Tab::None && !t.now.same(a.is) && keys && !there && !t.head) {
            bool apart = a.rows.bottom <= t.rows.top || a.rows.top >= t.rows.bottom;
            if (free && t.words() && apart) {
                tl_ = std::exchange(tb_, TabRun{});
            } else {
                a.wait = -1;
                if (free) {
                    tab_rush(now);
                    break;
                }
                if (now - t.last >= kMoveWaitMs)
                    tab_out(now);
                continue;
            }
        }
        TabAsk go = std::exchange(a, TabAsk{});
        tab_begin(go, now);
        break;
    }
    if (TabRun& l = tl_; l.now.kind != Tab::None) {
        if (l.turn >= 0 && now >= l.turn + wipe) {
            l.now = std::exchange(l.to, TabWords{});
            l.turn = -1;
            l.in = std::min<int64_t>(l.in, now - ms);
            l.w0 = tab_full(l.now, now);
        }
        if (l.turn < 0 && l.out < 0) {
            l.w0 = tab_wide(l, now);
            l.out = now;
        }
        if (l.out >= 0 && now >= l.out + l.go)
            l = TabRun{};
        seq_++;
    }
    level_turn(now);
}

int64_t Style::tab_wake(int64_t now) const
{
    const TabRun& t = tb_;
    if (t.now.kind == Tab::None)
        return -1;
    bool asked = std::any_of(std::begin(asks_), std::end(asks_), [](const TabAsk& a) { return a.at >= 0; });
    int64_t at = t.turn >= 0  ? t.turn + ms_of(tok::rail_wipeMs)
                 : t.out >= 0 ? t.out + t.go
                 : asked      ? std::min(tab_due(), t.last + kMoveWaitMs)
                              : tab_due();
    return std::max(at, now + 1);
}

void Style::tab_fades(Frame& f, uint16_t id, const TabRun& t, Rect c, bool whole, int64_t now) const
{
    constexpr int kNear = 16, kRoom = 48, kTouch = 2;
    if (c.empty() || (running() && !list_runs()) || pr_.on || lk_.on || !f.add(OpKind::Group, id))
        return;
    Rect lines[kSwipeLines];
    int page = sides_[front_].screen;
    bool hero = page == (int)Screen::Playlist || page == (int)Screen::Album;
    Rect sum = hero ? sum_box(sides_[front_]) : Rect{};
    int inks[kSwipeLines] = {};
    int k = swipe_lines(front_, {kScreen.x0, c.y0 - kNear, kScreen.x1, c.y1 + kNear}, lines, inks);
    auto within = [&](const Rect& r) { return r.y0 >= c.y0 && r.y1 <= c.y1; };
    auto part = [&](const TabWords& w, int i, int tall) -> fx {
        int x = px_of(tok::rail_x0) - tab_full(w, now), left = x - lines[i].x0, hid = inks[i] - x;
        if (w.kind == Tab::Value || left <= 0 || 2 * left > 3 * tall || 4 * hid < tall)
            return 0;
        return fx_div(fx_int(std::clamp(inks[i] - c.x0, 0, hid)), fx_int(hid));
    };
    auto stump = [&](int i) {
        int tall = 1, half = ms_of(tok::rail_wipeMs) / 2, ms = ms_of(tok::rail_answerMs);
        for (int j = 0; j < k; j++)
            if (within(lines[j]) && lines[j].x0 == lines[i].x0)
                tall = std::max(tall, lines[j].y1 - lines[j].y0);
        fx q = part(t.now, i, tall);
        if (t.turn >= 0)
            q = fx_lerp(q, part(t.to, i, tall),
                        fx_div(fx_int((int)std::clamp<int64_t>(now - t.turn, 0, half)), fx_int(half)));
        return fx_round(fx_mul(fx_int(256), runs(land_at_, now, ms) ? fx_mul(q, soft(now - land_at_, ms)) : q));
    };
    uint16_t n = 0;
    for (int i = 0; i < k; i++) {
        const Rect& r = lines[i];
        if (!sum.empty() && r.y0 == sum.y0 && r.y0 >= c.y1 - kTouch)
            continue;
        if (running() && r.y1 > list_top(sides_[front_]))
            continue;
        bool under = !whole && within(r);
        int far = std::clamp(std::max(r.y0 - c.y1, c.y0 - r.y1), 0, kNear), in = std::clamp(r.x1 - c.x0, 0, kRoom);
        int a = under ? stump(i) : 256 * (kNear - far) * in / (kNear * kRoom);
        if (Op* o = a > 0 ? f.add(OpKind::Fill, n++) : nullptr) {
            o->src = r;
            o->rgb = roles_.dark;
            o->a = a;
        }
    }
    f.add(OpKind::End, 0);
}

void Style::tab_text(Frame& f, uint16_t id, const TabWords& t, int x0, Rect c, Rect clip, int a) const
{
    if (t.slot < 0 || a <= 0)
        return;
    const Pl& p = pl_[kPlText2];
    Rect s = form_slot(t.slot);
    int tall = fonts_.ascent(kNoticeLine.px) + fonts_.descent(kNoticeLine.px);
    if (t.kind == Tab::Song)
        tall = fonts_.ascent(kToastTitle.px) + fonts_.descent(kToastTitle.px) + fonts_.ascent(kToastArtist.px) +
               fonts_.descent(kToastArtist.px);
    int y = (c.y0 + c.y1 - tall) / 2;
    if (Op* o = f.add(OpKind::Quad, id)) {
        o->layer = kStyText2;
        o->version = p.ver;
        o->stand = p.stand();
        o->src = {s.x0, s.y0, s.x0 + t.w - kTabPad, s.y1};
        o->xf = Xform::at(fx_int(x0 - s.x0), fx_int(y - s.y0));
        o->clip = clip;
        o->a = a;
    }
}

void Style::glass_parts(Frame& f, uint16_t first, const GlassLook& look) const
{
    constexpr int kThin = 12 * kPortraitW / 720, kEdge = 4 * kPortraitW / 720;
    struct Seat {
        Rect r;
        int lit;
        uint32_t rgb;
        bool sung;
    };
    struct Nest {
        int dx = 0, dy = 0;
        Rect clip = kScreen;
        bool seek = false;
    };
    struct Tone {
        int lit;
        uint32_t rgb;
    };
    const Roles& ro = roles_;
    std::vector<Seat> seats;
    std::vector<Nest> in(1);
    auto insert = [&f](int at, const Op& o) {
        if (f.n + 1 >= Frame::kOps)
            return false;
        for (int k = f.n++; k > at; k--)
            f.ops[k] = f.ops[k - 1];
        f.ops[at] = o;
        return true;
    };
    auto along = [](uint32_t from, uint32_t to, uint32_t c, double& t) {
        double near = 0, whole = 0, off = 0;
        for (int sh = 0; sh < 24; sh += 8) {
            const double a = from >> sh & 255, way = (double)(to >> sh & 255) - a;
            near += way * ((double)(c >> sh & 255) - a);
            whole += way * way;
        }
        t = whole > 0 ? std::clamp(near / whole, 0.0, 1.0) : 0;
        for (int sh = 0; sh < 24; sh += 8) {
            const double a = from >> sh & 255, way = (double)(to >> sh & 255) - a;
            off = std::max(off, std::abs(a + way * t - (double)(c >> sh & 255)));
        }
        return off;
    };
    auto tone = [&](uint32_t c) {
        if (c == ro.toast || c == ro.card)
            return Tone{0, ro.key};
        double a = 0, k = 0, b = 0;
        const double hit = along(ro.toast, ro.accent, c, a), fill = along(ro.toast, ro.key, c, k);
        if (along(ro.accent, ro.key, c, b) < std::min(hit, fill))
            return Tone{255, c};
        const double lit = hit <= fill ? a : std::min(k * kOne / tok::rail_fillA, 1.0);
        return Tone{(int)std::lround(255 * lit), hit <= fill ? ro.accent : ro.key};
    };
    auto reads = [&](uint32_t c, const Seat& s) {
        GlassPlate p;
        if (s.lit >= 0)
            p = glass_plate((s.r.x0 + s.r.x1) / 2 >= glass_edge_, (float)s.lit / 255, s.rgb, s.sung);
        double least = 21;
        for (float ground : {0.26f, 0.468f})
            least = std::min(least, key_contrast(c, glass_rgb(p, ground)));
        return least;
    };
    auto ink = [&](uint32_t c, const Seat& s) {
        const bool sign = c == ro.key || s.r.x0 >= px_of(tok::rail_x0);
        if (reads(c, s) >= (sign ? 3 : 4.5))
            return c;
        const uint32_t far = reads(ro.light, s) >= reads(ro.dark, s) ? ro.light : ro.dark;
        for (int p = 10; sign && p < 100; p += 10)
            if (const uint32_t v = mix(far, p, c); reads(v, s) >= 3)
                return v;
        return far;
    };
    auto open = [&](int x, int y) {
        return look.light *
               glass_open(x >= glass_edge_, look.level, (float)x / kGlassPage, (float)y / kPortraitH);
    };
    auto inside = [](Rect r, Rect of) { return r.x0 >= of.x0 && r.y0 >= of.y0 && r.x1 <= of.x1 && r.y1 <= of.y1; };
    for (int i = 0; i < f.n; i++) {
        Op& o = f.ops[i];
        const Nest at = in.back();
        if (o.kind == OpKind::End) {
            if (in.size() > 1)
                in.pop_back();
            continue;
        }
        if (o.kind == OpKind::Group) {
            Nest n = at;
            n.clip = Rect{o.clip.x0 + at.dx, o.clip.y0 + at.dy, o.clip.x1 + at.dx, o.clip.y1 + at.dy}
                         .intersect(at.clip);
            n.dx += fx_round(o.xf.x);
            n.dy += fx_round(o.xf.y);
            n.seek = o.id == first + kOpSeekBand;
            in.push_back(n);
            continue;
        }
        Rect b = op_bounds(o).intersect(o.clip);
        b = Rect{b.x0 + at.dx, b.y0 + at.dy, b.x1 + at.dx, b.y1 + at.dy}.intersect(at.clip);
        if (b.empty() || o.veil || o.plate)
            continue;
        if (o.kind == OpKind::Fill) {
            const int w = o.src.x1 - o.src.x0, h = o.src.y1 - o.src.y0;
            const bool sign = !o.wipe && (std::min(w, h) < kThin || (w == h && w < 3 * kThin));
            if (o.layer || o.id == first + kOpBattery || o.id == first + kListIds + 6 || sign)
                continue;
            const bool done = at.seek && (o.id - first) % 2 == 1;
            if (!done && (o.rgb == ro.dark || o.pane)) {
                seats.push_back({b, -1, 0, false});
                continue;
            }
            const bool song = o.id == first + kRailProgress && o.rgb == ro.key, loud = o.id == first + kRailFill;
            const Tone to = song || loud || at.seek ? Tone{done ? 255 : 0, ro.key} : tone(o.rgb);
            o.lit = (uint8_t)to.lit;
            o.own = o.rgb;
            o.own_a = o.a;
            o.rgb = to.rgb;
            o.way = (int)std::lround(256 * open((b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2));
            o.sung = song || loud;
            o.plate = 1;
            if (o.sung) {
                const int rest = fx_round(fx_mul(fx_int(256), tok::rail_idleA));
                if (loud)
                    o.lit = (uint8_t)std::clamp(255 * (o.a - rest) / std::max(ro.fill_a - rest, 1), 0, 255);
                o.a = std::min(256, o.a * 256 / rest);
            }
            seats.push_back({b, o.lit, o.rgb, o.sung});
            if (song || (loud && o.lit < 255 && shown_.now.valid)) {
                Op edge = o;
                edge.id = (uint16_t)(first + kRailIdle);
                edge.src.y1 = std::min(edge.src.y1, edge.src.y0 + kEdge);
                edge.rgb = ro.key;
                edge.a = (int)std::lround((float)(edge.a * (255 - edge.lit) / 255) *
                                          open((b.x0 + b.x1) / 2, edge.src.y0 + at.dy));
                edge.plate = edge.lit = 0;
                edge.sung = false;
                i += insert(i + 1, edge);
            }
            continue;
        }
        if (o.kind != OpKind::Quad)
            continue;
        if (o.layer == kStyMark && inside(o.src, kSolid)) {
            if (o.rgb == ro.dark)
                continue;
            const Tone to = tone(o.rgb);
            o.lit = (uint8_t)to.lit;
            o.own = o.rgb;
            o.own_a = o.a;
            o.way = (int)std::lround(256 * open((b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2));
            o.rgb = to.rgb;
            o.plate = 1;
            seats.push_back({b, o.lit, o.rgb, false});
            continue;
        }
        if (o.layer != kStyMark && !(o.layer == kStyT && o.rgb))
            continue;
        const int x = (b.x0 + b.x1) / 2, y = (b.y0 + b.y1) / 2;
        size_t k = seats.size();
        while (k > 0 && !(x >= seats[k - 1].r.x0 && x < seats[k - 1].r.x1 && y >= seats[k - 1].r.y0 &&
                          y < seats[k - 1].r.y1))
            k--;
        if (k == 0 || seats[k - 1].lit < 0) {
            if (x >= glass_edge_)
                o.rgb = glass_between(
                    o.rgb, ink(o.rgb, {{px_of(tok::rail_x0), 0, kPortraitW, kPortraitH}, -1, 0, false}), open(x, y));
            continue;
        }
        const Seat s = seats[k - 1];
        const bool square =
            o.layer == kStyMark &&
            (inside(o.src, kHeartOn) || inside(o.src, {icon_rect(kIconOnShuffle).x0, kIconY,
                                                       icon_rect(kIconCells - 1).x1, kIconY + kOnSide}));
        if (square && s.lit >= 128)
            continue;
        o.rgb = glass_between(o.rgb, ink(o.rgb, s), open(x, y));
        o.lit = (uint8_t)s.lit;
        o.plate = 2;
    }
}

void Style::vol_number(Frame& f, uint16_t& id, fx cx, int mid, fx vw, int a, Rect clip, int64_t now) const
{
    if (!digits_ || vol_ < 0)
        return;
    bool in = vw >= kOne;
    int h = fx_round(fx_lerp(fx_int(kDigitH), fx_int(kNumberH), vw)), row = mid - h / 2;
    clip = clip.intersect({kScreen.x0, row, kScreen.x1, row + h});
    fx k = fx_lerp(kOne, fx_div(tok::rail_menuNumber, tok::rail_volNumber), vw);
    const uint32_t ink = rail_ink();
    auto number = [&](int v, int dy) {
        const int* adv = in ? number_w64_ : digit_w64_;
        std::string s = std::to_string(v);
        int w64 = 0, cw = in ? kNumberW : kDigitW;
        for (char ch : s)
            w64 += adv[ch - '0'];
        int pen = -(w64 / 2);
        for (char ch : s) {
            int one = adv[ch - '0'], x64 = pen - (cw * 64 - one) / 2;
            pen += one;
            if (Op* o = f.add(OpKind::Quad, id++)) {
                Rect m = in ? number_rect(ch - '0') : digit_rect(ch - '0');
                o->layer = kStyMark;
                o->version = mark_gen_;
                o->src = m;
                if (vw > 0 && !in) {
                    o->xf = Xform::at(cx + fx_mul(k, x64 * (kOne / 64)) - fx_mul(k, fx_int(m.x0)),
                                      fx_int(mid + dy) - fx_mul(k, fx_int(kDigitH / 2 + m.y0)));
                    o->xf.scale = k;
                    o->sample = Sample::Linear;
                } else {
                    int x = (cx / (kOne / 64) + x64 + 32) >> 6;
                    o->xf = Xform::at(fx_int(x - m.x0), fx_int(row + dy - m.y0));
                }
                o->rgb = ink;
                o->a = a;
                o->clip = clip;
            }
        }
    };
    fx pose = roll_pose(now);
    int at = pose >> kFxBits, off = fx_round(fx_mul(fx_int(h), pose & (kOne - 1)));
    number(roll_.v[(size_t)(at & (kRollSlots - 1))], -off);
    if (off > 0)
        number(roll_.v[(size_t)((at + 1) & (kRollSlots - 1))], h - off);
}

void Style::tab_ops(Frame& f, uint16_t first, const TabRun& t, int64_t now, int edge) const
{
    bool leaves = &t == &tl_;
    Rect c = tab_box(t, now);
    int x0 = px_of(tok::rail_x0), x1 = px_of(tok::rail_contentX1), half = ms_of(tok::rail_wipeMs) / 2;
    int64_t e = t.turn >= 0 ? now - t.turn : -1;
    const TabWords& is = e >= half ? t.to : t.now;
    fx vw = is.kind == Tab::Volume ? tab_weight(now) : 0;
    bool in = vw >= kOne;
    if (pr_.on)
        c.x1 = std::min(c.x1, edge);
    if (c.empty() || (in && edge >= x0))
        return;
    if (!in)
        tab_fades(f, (uint16_t)(first + (leaves ? kOpTabGoneFade : kOpMenuLine)), t, c,
                  is.kind == Tab::Value && lyric_side(sides_[front_]), now);
    Rect clip = in ? Rect{edge, c.y0, x0, c.y1} : c;
    uint16_t id = (uint16_t)(first + 1);
    if (Op* o = f.add(OpKind::Group, (uint16_t)(first + (leaves ? kOpTabGone : kOpTab))))
        o->clip = clip;
    if (Op* o = in ? nullptr : f.add(OpKind::Fill, first)) {
        o->src = c;
        o->rgb = glass_tab_.empty() ? rail_rgb() : roles_.rail;
        o->pane = glass_on() && glass_tab_.empty();
        glass_tab_ = glass_tab_.empty() ? c : glass_tab_;
    }
    int full = tab_full(is, now), mid = (c.y0 + c.y1) / 2;
    switch (is.kind) {
    case Tab::Volume: {
        fx cx = fx_lerp(fx_int(px_of(tok::rail_volNumberCx)), fx_int(kMenuCx), vw);
        vol_number(f, id, cx, mid, vw, 256 - fx_round(fx_mul(fx_int(256), fx_mul(kOne - tab_g(now), vw))), clip, now);
        break;
    }
    case Tab::Value: {
        Rect digits = clip.intersect({kScreen.x0, mid - kDigitH / 2, x0, mid + kDigitH / 2});
        auto word = [&](int slot, int dy) {
            Rect s = tab_slot(slot);
            int w = tval_.w[(size_t)slot];
            if (Op* o = f.add(OpKind::Quad, id++)) {
                o->layer = kStyText2;
                o->version = pl_[kPlText2].ver;
                o->stand = pl_[kPlText2].stand();
                o->src = {s.x0, s.y0, s.x0 + w, s.y1};
                o->xf = Xform::at(fx_int(x1 - w - s.x0), fx_int(mid - kDigitH / 2 + dy - s.y0));
                o->clip = digits;
            }
        };
        int rms = ms_of(tok::rail_answerMs);
        if (tval_.shown >= 0 && tval_.from >= 0 && runs(tval_.at, now, rms)) {
            fx q = curve(Curve::Roll, fx_div(fx_int((int)(now - tval_.at)), fx_int(rms)));
            int step = fx_round(fx_mul(fx_int(kDigitH), q));
            word(tval_.from, -tval_.up * step);
            word(tval_.shown, tval_.up * (kDigitH - step));
        } else if (tval_.shown >= 0) {
            word(tval_.shown, 0);
        }
        break;
    }
    case Tab::Hold:
        if (Op* o = f.add(OpKind::Quad, id++)) {
            Rect m = word_rect(is.word);
            o->layer = kStyMark;
            o->version = mark_gen_;
            o->src = m;
            o->xf = Xform::at(fx_int(x1 - hold_w_[is.word] - m.x0), fx_int(mid - kDigitH / 2 - m.y0));
            o->rgb = rail_ink();
            o->clip = clip;
        }
        break;
    case Tab::Notice:
    case Tab::Song: {
        int pad = is.kind == Tab::Song ? x0 - x1 : px_of(tok::rail_toastInset);
        tab_text(f, id++, is, x0 - full + pad, c, clip, 256);
        break;
    }
    case Tab::None:
        break;
    }
    if (e >= 0) {
        int64_t u = std::clamp<int64_t>(e < half ? e : e - half, 0, half);
        fx q = curve(Curve::Wipe, fx_div(fx_int((int)u), fx_int(half)));
        int w = x0 - c.x0, r = e < half ? 0 : fx_round(fx_mul(fx_int(tab_full(t.to, now)), q));
        int l = e < half ? fx_round(fx_mul(fx_int(std::max(t.w0, tab_full(t.to, now))), q)) : w;
        if (Op* o = l > r ? f.add(OpKind::Fill, id++) : nullptr) {
            o->src = {x0 - l, c.y0, x0 - r, c.y1};
            o->rgb = roles_.key;
            o->clip = clip;
        }
    }
    f.add(OpKind::End, 0);
}

fx Style::roll_pose(int64_t now) const
{
    int ms = ms_of(tok::rail_answerMs);
    if (!runs(roll_.at, now, ms))
        return fx_int(roll_.to);
    return fx_lerp(roll_.from, fx_int(roll_.to), curve(Curve::Roll, fx_div(fx_int((int)(now - roll_.at)), fx_int(ms))));
}

void Style::vol_roll(int pct, int64_t now)
{
    auto at = [&](int k) -> uint8_t& { return roll_.v[(size_t)(k & (kRollSlots - 1))]; };
    fx pose = roll_pose(now);
    if (!runs(roll_.at, now, ms_of(tok::rail_answerMs))) {
        pose = 0;
        roll_.to = 0;
        at(0) = (uint8_t)vol_;
    }
    int d = pct > vol_ ? 1 : -1, to = roll_.to + d, lo = pose >> kFxBits;
    bool two = pose & (kOne - 1);
    while ((to == lo || (two && to == lo + 1)) && at(to) != pct)
        to += d;
    at(to) = (uint8_t)pct;
    roll_.from = pose;
    roll_.to = to;
    roll_.at = now;
    vol_ = pct;
}

fx Style::level_now(int64_t now) const
{
    int ms = ms_of(tok::rail_answerMs);
    if (!runs(level_at_, now, ms))
        return fx_int(level_to_);
    fx q = curve(Curve::Level, fx_div(fx_int((int)(now - level_at_)), fx_int(ms)));
    return fx_lerp(level_from_, fx_int(level_to_), q);
}

void Style::vol_step(int64_t now)
{
    tab_w_ = tab_weight(now);
    tab_g_ = menu_g(now);
    if (due_.n < 0 || tab_shows(Tab::Volume))
        return;
    const FormRun* r = menu_run();
    bool in = r && r->in_at >= 0 && now < form_out_at(*r);
    if (in && now < form_land(*r))
        return;
    VolDue d = std::exchange(due_, VolDue{});
    bool stands = level_g(now) > 0;
    level_from_ = stands ? level_now(now) : fx_int(d.pct);
    level_at_ = stands ? now : -1;
    vol_ = level_to_ = d.pct;
    roll_ = VolRoll{};
    roll_.v[0] = (uint8_t)vol_;
    TabWords t;
    t.kind = Tab::Volume;
    tab_w_ = in ? kOne : 0;
    tab_ask(std::move(t), vol_span(d.n), now);
    tb_.slide = !in;
    log_info("funeos: style volume in %s %d at %lld\n", in ? "rail" : "tab", vol_, (long long)now);
}

int Style::tab_word_x0(int64_t now) const
{
    int x1 = px_of(tok::rail_contentX1), gap = px_of(tok::rail_x0) - x1, rms = ms_of(tok::rail_answerMs);
    if (tval_.shown < 0)
        return x1 + gap;
    int most = pre_on() ? tval_.most : 0, to = x1 - std::max(tval_.w[(size_t)tval_.shown], most) - gap;
    if (tval_.from < 0 || !runs(tval_.at, now, rms))
        return to;
    fx q = curve(Curve::Roll, fx_div(fx_int((int)(now - tval_.at)), fx_int(rms)));
    return fx_round(fx_lerp(fx_int(x1 - std::max(tval_.w[(size_t)tval_.from], most) - gap), fx_int(to), q));
}

bool Style::bar_rests(int64_t now) const
{
    int ms = ms_of(tok::rail_barMs), period = 2 * ms + ms_of(tok::rail_barRest);
    if (busy_side(sides_[front_]) && model(sides_[front_]).fill >= 0)
        return rest_at_ >= 0;
    return rest_at_ >= 0 &&
           ((stack_.back().screen == Screen::Np && !shown_.now.valid) || busy_side(sides_[front_])) &&
           (now - rest_at_) % period >= 2 * ms;
}

void Style::press(int key, int64_t now)
{
    if (quiet(now))
        return;
    if (swap_ && (key == board::kKeyPrev || key == board::kKeyNext))
        key = key == board::kKeyPrev ? board::kKeyNext : board::kKeyPrev;
    int n = span_at(key);
    if (n < 0)
        return;
    key_down_[(size_t)n] = true;
    log_info("funeos: style key %d down at %lld\n", key, (long long)now);
    if (n == sb_.span && sb_.out >= 0 && sb_.pause < 0 && sb_.gone < 0) {
        sb_.pause = now;
        seq_++;
        return;
    }
    if (key == board::kKeyPlay)
        pr_.joined = pull_keys(now);
    int lms = ms_of(tok::rail_answerMs), lfade = ms_of(tok::rail_answerMs);
    bool fresh = !runs(key_at_[(size_t)n], now, 2 * lms + ms_of(tok::rail_keyHold)) && !menu_run();
    fill_back((size_t)n, now);
    if (key == board::kKeyPlay && fresh)
        play_low0_ = 0;
    if (key == board::kKeyPlay && (fresh || play_low_at_ < 0))
        play_low_at_ = key_at_[(size_t)n] + lms;
    if ((wheel_on() && (key == board::kKeyPrev || key == board::kKeyNext)) || (pr_.on && key == board::kKeyPlay)) {
        if (line_span_ == n)
            line_span_ = -1;
        seq_++;
        return;
    }
    if (bshow_.on || viewing() || valuing()) {
        seq_++;
        return;
    }
    bool live = n == line_span_ && runs(line_at_, now, lms + lfade);
    if (live && line_fade_ < 0 && now - line_at_ >= lms) {
        int lx = 0, la = 0;
        line_pose(now, lx, la);
        line_rise_ = now;
        line_rise_a_ = la;
        line_at_ = now - lms;
    } else if (!live) {
        line_span_ = n;
        line_at_ = now - kFirstMs;
        line_fade_ = line_rise_ = -1;
    }
    line_hold(now);
    seq_++;
}

bool Style::next_down() const
{
    int n = span_at(swap_ ? board::kKeyPrev : board::kKeyNext);
    return n >= 0 && key_down_[(size_t)n];
}

void Style::release(int key, int64_t now)
{
    if (swap_ && (key == board::kKeyPrev || key == board::kKeyNext))
        key = key == board::kKeyPrev ? board::kKeyNext : board::kKeyPrev;
    int n = span_at(key);
    if (n < 0 || !std::exchange(key_down_[(size_t)n], false))
        return;
    log_info("funeos: style key %d up at %lld\n", key, (long long)now);
    int kin = ms_of(tok::rail_answerMs), khold = ms_of(tok::rail_keyHold), lms = ms_of(tok::rail_answerMs);
    int64_t& at = key_at_[(size_t)n];
    if (key == board::kKeyPlay && runs(play_low_at_, now, kin)) {
        play_low0_ = play_low(now);
        play_low_at_ = -1;
    }
    if (n == sb_.span && sb_.pause >= 0) {
        int64_t d = now - sb_.pause;
        sb_.out += d;
        sb_.at += d;
        if (sb_.lat >= 0)
            sb_.lat += d;
        if (at >= 0)
            at += d;
        sb_.pause = -1;
        seq_++;
        return;
    }
    if (at >= 0 && now - at > kin + khold && !(n == sb_.span && sb_.key >= 0 && sb_.out < 0))
        at = now - kin - khold;
    if (n == line_span_ && line_at_ >= 0 && line_fade_ < 0 && now - line_at_ > lms) {
        line_at_ = now - lms;
        line_rise_ = -1;
    }
    seq_++;
}

bool Style::keys_lit() const
{
    return std::any_of(key_down_.begin(), key_down_.end(), [](bool down) { return down; });
}

void Style::keys_sync(int down, int64_t now)
{
    bool menu = (form_.kind == Form::Menu && form_.drawn && form_.in_at < 0) || form_next_.kind == Form::Menu;
    for (int key : {board::kKeyPrev, board::kKeyPlay, board::kKeyNext}) {
        int bit = key == board::kKeyPrev ? kDownPrev : key == board::kKeyNext ? kDownNext : kDownPlay;
        if (!(down & bit) && !(menu && key == board::kKeyPlay))
            release(key, now);
    }
}

void Style::play_want(int64_t until, int64_t now)
{
    if (!up_ || !now_.valid || quiet(now))
        return;
    want_ = want_ < 0 ? !shown_.playing : !want_;
    want_to_ = until;
    seq_++;
    log_info("funeos: style play shows %d at %lld\n", want_, (long long)now);
}

void Style::play_drop()
{
    want_ = -1;
    want_to_ = -1;
    seq_++;
}

void Style::fill_back(size_t n, int64_t now)
{
    int kin = ms_of(tok::rail_answerMs), khold = ms_of(tok::rail_keyHold), kout = ms_of(tok::rail_answerMs);
    int64_t& at = key_at_[n];
    int64_t t = now - at;
    if (!runs(at, now, kin + khold + kout)) {
        at = now - kFirstMs;
    } else if (t >= kin + khold) {
        fx left = kOne - soft(t - kin - khold, kout);
        int lo = 0, hi = kin;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (soft(mid, kin) < left)
                lo = mid + 1;
            else
                hi = mid;
        }
        at = now - lo;
    } else if (t >= kin) {
        at = now - kin;
    }
}

int64_t Style::wheel_t(size_t n, int64_t now) const
{
    const FormRun* r = menu_run();
    int kin = ms_of(tok::rail_answerMs), khold = ms_of(tok::rail_keyHold);
    int64_t t = std::min<int64_t>(now - key_at_[n], kin), out = r ? form_out_at(*r) : now;
    if (r && r->in_at >= 0 && now >= out)
        t = std::max<int64_t>(t, kin + khold + (r->pause >= 0 ? r->pause : now) - out);
    return t;
}

fx Style::play_low(int64_t now) const
{
    int ms = ms_of(tok::rail_answerMs);
    if (const FormRun* r = menu_run(); r && r->in_at >= 0)
        return kOne;
    fx q = play_low_at_ < 0 ? 0 : soft(std::clamp<int64_t>(now - play_low_at_, 0, ms), ms);
    return fx_lerp(play_low0_, kOne, q);
}

void Style::wheel_back(int64_t now)
{
    const FormRun* r = menu_run();
    int n = span_at(board::kKeyPlay);
    if (r && r->in_at >= 0)
        wheel_wait(now + ms_of(tok::rail_panelMs), now);
    if (!r || r->in_at < 0 || n < 0 || key_at_[(size_t)n] < 0)
        return;
    key_at_[(size_t)n] = now - wheel_t((size_t)n, now);
    fill_back((size_t)n, now);
}

void Style::volume(int dir, int pct, int64_t now)
{
    int n = kKnob ? 0 : span_at(dir < 0 ? board::kKeyVolDown : board::kKeyVolUp);
    if (n < 0 || quiet(now))
        return;
    vol_step(now);
    const FormRun* r = menu_run();
    bool open = r && r->in_at >= 0 && now < form_out_at(*r), step = dir != 0 || due_.n >= 0;
    bool shows = tab_shows(Tab::Volume) && tb_.head == pr_.on;
    bool back = tb_.out < 0 || (tab_w_ > 0 ? open && now >= form_land(*r) : !open);
    if (!shows || !back) {
        due_ = {n, pct};
        vol_step(now);
    } else {
        due_ = VolDue{};
        board::Span at = dir != 0 ? vol_span(n) : tb_.rows;
        if (tb_.turn < 0 || at.top != tb_.rows.top) {
            TabWords t;
            t.kind = Tab::Volume;
            tab_ask(std::move(t), at, now);
        }
        if (step && pct != vol_)
            vol_roll(pct, now);
        if (step && pct != level_to_) {
            level_from_ = level_now(now);
            level_to_ = pct;
            level_at_ = now;
        }
    }
    if (dir != 0 && form_.kind == Form::Menu && form_.in_at >= 0 && now < form_out_at(form_))
        form_.hold_from = now;
    if (dir != 0 && fold_.on && fold_.out < 0 && fold_down_ == FoldDown::None)
        fold_.lift = now;
    if (dir != 0 && sheet_.due >= 0)
        sheet_.due = now + ms_of(tok::rail_menuHold);
    if (log_info_on() && due_.n < 0)
        log_info("funeos: style tab level %d span %d %d fill %d\n", vol_, tb_.rows.top, tb_.rows.bottom,
                 kScreen.y1 - kScreen.y1 * level_to_ / 100);
    else if (log_info_on())
        log_info("funeos: style volume %d waits at %lld\n", pct, (long long)now);
    seq_++;
}

void Style::tab_value(int dir, const std::string& text, int64_t now)
{
    int n = kKnob ? 0 : span_at(dir < 0 ? board::kKeyVolDown : board::kKeyVolUp);
    if (n < 0 || quiet(now))
        return;
    std::string s = cased(text);
    TextStyle st{Weight::StyleBold, px_of(tok::rail_volNumber)};
    auto wide = [&] { return (fonts_.width64(st, s.c_str()) + 63) / 64; };
    int w = wide();
    while (w > kTabSlotW && st.px > kNpTitle.px) {
        st.px--;
        w = wide();
    }
    if (w > kTabSlotW) {
        if (!std::exchange(tval_.said, true))
            fprintf(stderr, "funeos: style tab value not drawn, %d px of a %d px slot, %s\n", w, kTabSlotW, s.c_str());
        return;
    }
    due_ = VolDue{};
    if (!tab_shows(Tab::Value) || tval_.shown < 0) {
        tval_.from = -1;
        tval_.at = -1;
        tab_slot_paint(0, s, w, st.px);
        tval_.shown = 0;
    } else if (s != tval_.text[(size_t)tval_.shown]) {
        int free = 1 - tval_.shown;
        tab_slot_paint(free, s, w, st.px);
        tval_.from = tval_.shown;
        tval_.shown = free;
        tval_.at = now;
        tval_.up = dir > 0 ? 1 : -1;
    }
    if (board::Span at = vol_span(n); !tab_shows(Tab::Value) || tb_.turn < 0 || at.top != tb_.rows.top) {
        TabWords t;
        t.kind = Tab::Value;
        tab_ask(std::move(t), at, now);
    }
    log_info("funeos: style tab value %s span %d w %d\n", s.c_str(), n, w);
    seq_++;
}

void Style::tab_end(bool drop, int64_t now)
{
    if (!tab_shows(Tab::Value) || tb_.out >= 0)
        return;
    if (drop)
        tab_free();
    else
        tab_out(now);
    log_info("funeos: style tab value %s at %lld\n", drop ? "dropped" : "out", (long long)now);
}

void Style::tab_slot_paint(int i, const std::string& s, int w, int px)
{
    mp_.sec[i] = -1;
    tval_.text[(size_t)i] = s;
    tval_.w[(size_t)i] = w;
    tval_.px[(size_t)i] = px;
    bump_slot(tab_slot(i));
}

void Style::paint_tab(Canvas& c) const
{
    for (int i = 0; i < kTabSlots; i++) {
        bool section = mp_.sec[i] >= 0;
        TextStyle st = section ? kHomeLabel : TextStyle{Weight::StyleBold, tval_.px[(size_t)i]};
        int base = (kDigitH + fonts_.ascent(st.px) - fonts_.descent(st.px)) / 2;
        Rect s = tab_slot(i);
        if (!tval_.text[(size_t)i].empty() && !c.clip().intersect(s).empty())
            draw_line(c, st, tval_.text[(size_t)i], s.x0, s.y0 + base, section ? roles_.on_key : rail_ink(), false);
    }
}

bool Style::toast(const std::string& title, const std::string& artist, int key, int64_t now)
{
    const Entry& to = dest();
    if (quiet(now) || !drawn_ || lk_.on || to.screen == Screen::Home || to.screen == Screen::Np ||
        to.screen == Screen::Queue || to.screen == Screen::Lyrics ||
        (to.shared && (to.page == PageId::Bt || to.page == PageId::UsbDac)))
        return false;
    if (swap_ && (key == board::kKeyPrev || key == board::kKeyNext))
        key = key == board::kKeyPrev ? board::kKeyNext : board::kKeyPrev;
    int n = span_at(key);
    if (n < 0)
        return false;
    const board::KeySpan& s = board::kKeySpans[(size_t)n];
    TabWords t;
    t.kind = Tab::Song;
    t.w = px_of(tok::rail_tabSongW);
    t.a = title;
    t.b = artist;
    Rect c = toast_box({s.top, s.bottom});
    tab_ask(std::move(t), {c.y0, c.y1}, now);
    return true;
}

void Style::notice(const std::string& line, int64_t now)
{
    notice(line, now, {px_of(tok::rail_noticeY0), px_of(tok::rail_noticeY0) + kTabH});
}

void Style::notice(const std::string& line, int64_t now, board::Span rows)
{
    if (quiet(now) || !up_)
        return;
    TabWords t;
    t.kind = Tab::Notice;
    t.a = line;
    int wide = (fonts_.width64(kNoticeLine, line.c_str()) + 63) / 64;
    t.w = (wide > kNoticeRoom - kTabPad ? kNoticeRoom : wide) + kTabPad;
    tab_ask(std::move(t), rows, now);
}

std::string Style::elapsed(const Slot& sl) const
{
    return wt_.shown ? std::string(kWaitWord) : format_time(sl.second * 1000);
}

std::string Style::np_time(const Slot& sl) const
{
    return wt_.shown ? elapsed(sl) : times_of(sl.second, sl.now.dur_ms);
}

void Style::wait_again(int64_t now)
{
    wt_.next = wt_.lit = now + ms_of(tok::rail_pageMs);
}

bool Style::wait_side() const
{
    int s = sides_[front_].screen;
    return slots_[line_slot_].now.valid && !sides_[front_].narrow &&
           (s == (int)Screen::Np || home_head(sides_[front_]));
}

void Style::wait_word(bool on, int64_t now)
{
    wt_.shown = on;
    wt_.w = (tab_w64(kNpTimes, kWaitWord) + 63) / 64;
    int x1 = px_of(tok::rail_contentX1), top = px_of(tok::rail_homeProgressY) + px_of(tok::rail_homeProgressH);
    Rect line = line_box(kScreen.x0, x1, px_of(tok::rail_npAlbumBaseline), px_of(tok::rail_npAlbum), 0);
    for (int i = 0; i < kNpSlots; i++) {
        if (!slots_[i].now.valid)
            continue;
        Rect hero = hero_slot(i);
        hero.y0 += top - px_of(tok::rail_homeCoverY);
        hero_mark(hero);
        int dy = np_slot(i).y0 - kNpLinesTop;
        t_bump(i, {std::min(np_times_x(slots_[i]), x1 - wt_.w), line.y0 + dy, x1, line.y1 + dy});
    }
    narrow_bump();
    for (uint16_t id : {kStyT, kStyText2})
        if (Pl& pl = pl_[pl_of(id)]; !posted_)
            pl.keyed = pl.ver;
    wt_.np = pl_[pl_of(kStyT)].ver;
    wt_.text = pl_[kPlText2].ver;
    seq_++;
    log_info("funeos: style wait word %d at %lld, %d boxed\n", (int)on, (long long)now, (int)(wt_.box >= 0));
}

bool Style::wait_held(int64_t now) const
{
    auto moves = [&](const FormRun& r) {
        bool in = r.in_at < 0 || now < form_land(r);
        return r.kind == Form::Menu && r.drawn && (in || (now >= form_out_at(r) && now < form_end(r)));
    };
    return pr_.arm || (pr_.on && (!pr_.seen || !pull_rest(now))) || moves(form_) || moves(form_next_);
}

bool Style::wait_free(int64_t now) const
{
    bool tab = tab_shows(Tab::Volume) || tab_shows(Tab::Value) || tab_shows(Tab::Hold);
    bool sheet = sheet_on() && !lk_.on;
    return up_ && !tab && !sheet && !tab_blocked(now) && !lv_on_ && level_g(now) <= 0 && !scrub_on_ && !wipes();
}

bool Style::wait_calm(int64_t now) const
{
    int play = span_of(board::kKeyPlay), all = 2 * ms_of(tok::rail_answerMs) + ms_of(tok::rail_keyHold);
    bool keys = keys_lit() || runs(key_at_[(size_t)play], now, all);
    bool hand = down_ || sw_.on || mp_.on || lock_moves() || scroll_.moving();
    return wait_free(now) && map_own(now) <= 0 && !busy() && !keys && !hand;
}

void Style::wait_step(const Now& nw, int64_t now)
{
    WaitRun& w = wt_;
    int64_t in = ms_of(tok::rail_pageMs), half = ms_of(tok::rail_wipeMs) / 2;
    bool fresh = std::exchange(w.track, nw.track) != nw.track;
    if (loads_ != w.on) {
        w.on = loads_;
        w.since = w.song = now;
        w.next = w.on ? now + in : -1;
        w.said = false;
        if (TabAsk& a = asks_[(size_t)Tab::Notice]; !w.on && a.at >= 0 && a.is.a == kWaitLine)
            a = TabAsk{};
    } else if (w.on && fresh) {
        w.song = now;
        w.said = false;
        if (!w.shown && w.box < 0)
            w.since = now;
        if (w.next < 0 || w.since == now)
            w.next = now + in;
    }
    bool want = w.on && now - w.since >= in && !rd_.on, np = sides_[front_].screen == (int)Screen::Np;
    bool held = wait_held(now), open = drawn_ && posted_ && !held && !pr_.on && !menu_up(now) && wait_side();
    held = held || key_down_[(size_t)span_of(board::kKeyPlay)];
    if (w.box >= 0 && (busy() || !open)) {
        w.box = w.back = -1;
        w.turned = false;
        seq_++;
    }
    w.owed = w.box < 0 && want != w.shown && !busy() && held;
    if (w.box < 0 && want != w.shown && !busy() && !held) {
        if (open) {
            const Slot& sl = slots_[line_slot_];
            int word = (tab_w64(kNpTimes, kWaitWord) + 63) / 64;
            std::string time = format_time(sl.second * 1000);
            bool run = np || lyric_side(sides_[front_]);
            w.wide = (tab_w64(kNpTimes, run ? times_of(sl.second, sl.now.dur_ms) : time) + 63) / 64;
            w.wide = std::max(w.wide, word);
            w.box = now;
            w.back = -1;
            w.turned = false;
        } else {
            wait_word(want, now);
        }
    }
    if (w.box >= 0) {
        const Pl& pl = pl_[pl_of(np ? kStyT : kStyText2)];
        if (!w.turned && now >= w.box + half) {
            if (want != w.shown)
                wait_word(want, now);
            w.turned = true;
            w.ver = pl.ver;
        } else if (w.turned && w.back < 0 && (pl.whole >= w.ver || now > w.box + half + kMoveWaitMs)) {
            w.back = now;
        }
        if (w.back >= 0 && now >= w.back + half) {
            w.box = w.back = -1;
            w.turned = false;
        }
        seq_++;
    }
    bool late = now - w.song >= kWaitLong;
    if (late)
        w.next = -1;
    if (w.on && late && !w.said && !dark_ && now >= w.lit && drawn_ && !quiet(now) && wait_free(now)) {
        w.said = true;
        const board::KeySpan& s = board::kKeySpans[(size_t)span_of(board::kKeyPlay)];
        notice(kWaitLine, now, {key_mid({s.top, s.bottom}) - kTabH / 2, key_mid({s.top, s.bottom}) + kTabH / 2});
    }
    if (w.step >= 0 && (now >= w.step + 2 * in || wipes())) {
        w.step = -1;
        seq_++;
    }
    if (w.next >= 0 && now >= w.next && w.step < 0 && wait_calm(now)) {
        w.step = now;
        log_info("funeos: style wait step at %lld, %lld in\n", (long long)now, (long long)(now - w.song));
        w.next = now + (now - w.song >= kWaitTired ? kWaitSlow : kWaitBeat);
    }
    if (w.step >= 0)
        seq_++;
    idle_hold(w.on || w.step >= 0, now);
}

int64_t Style::wait_wake(int64_t now) const
{
    constexpr int kHeldMs = 16;
    int64_t at = wt_.owed && !dark_ ? now + kHeldMs : -1;
    int64_t show = wt_.shown ? -1 : wt_.since + ms_of(tok::rail_pageMs);
    int64_t late = wt_.said ? -1 : std::max(wt_.song + kWaitLong, wt_.lit);
    for (int64_t t : {show, late, wt_.next})
        if (wt_.on && !dark_ && t > now && (at < 0 || t < at))
            at = t;
    return at;
}

Rect Style::wait_block(int64_t now) const
{
    int in = ms_of(tok::rail_pageMs);
    int64_t t = now - wt_.step;
    if (wt_.step < 0 || t < 0 || t >= 2 * in)
        return {};
    const board::KeySpan& s = board::kKeySpans[(size_t)span_of(board::kKeyPlay)];
    fx q = curve(Curve::Sweep, fx_div(fx_int((int)(t < in ? t : t - in)), fx_int(in)));
    int edge = s.bottom - fx_round(fx_mul(fx_int(s.bottom - s.top), q));
    return {px_of(tok::rail_x0), t < in ? edge : s.top, px_of(tok::rail_x1), t < in ? s.bottom : edge};
}

void Style::wait_box(Frame& f, uint16_t first, int64_t now) const
{
    if (wt_.box < 0 || !wait_side() || pr_.on || menu_up(now))
        return;
    bool np = sides_[front_].screen == (int)Screen::Np, out = wt_.back >= 0;
    int half = ms_of(tok::rail_wipeMs) / 2;
    int64_t t = std::clamp<int64_t>(now - (out ? wt_.back : wt_.box), 0, half);
    int edge = fx_round(fx_mul(fx_int(wt_.wide), curve(Curve::Wipe, fx_div(fx_int((int)t), fx_int(half)))));
    int x0 = np ? px_of(tok::rail_contentX1) - wt_.wide : px_of(tok::rail_homeTextX);
    int base = np                           ? px_of(tok::rail_npAlbumBaseline) + np_dy(front_, now)
               : lyric_side(sides_[front_]) ? kLyrTimeBase
                                            : px_of(tok::rail_homeTimeBaseline) + hero_dy(sides_[front_]);
    Rect box = line_box(x0 + (out ? edge : 0), x0 + (out ? wt_.wide : edge), base, px_of(tok::rail_npTime), 0);
    Rect view = np ? Rect{kScreen.x0, px_of(tok::rail_statusH), px_of(tok::rail_x0), kScreen.y1}
                   : hero_view(front_, now);
    box = box.intersect(view);
    if (Op* o = box.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + kOpWait))) {
        o->src = box;
        o->rgb = roles_.key;
    }
}

void Style::notice_until(int64_t at)
{
    if (tab_shows(Tab::Notice))
        tb_.keep = std::max(tb_.keep, at);
}

bool Style::notice_up(const std::string& line) const
{
    auto says = [&](const TabWords& t) { return t.kind == Tab::Notice && t.a == line; };
    const TabAsk& a = asks_[(size_t)Tab::Notice];
    return (a.at >= 0 && says(a.is)) || (tb_.turn >= 0 ? says(tb_.to) : tb_.out < 0 && says(tb_.now));
}

void Style::notice_out(const std::string& line, int64_t now)
{
    if (notice_waits(line))
        asks_[(size_t)Tab::Notice] = TabAsk{};
    if (notice_up(line))
        tab_out(now);
}

std::string Style::notice_fit(const std::string& pre, const std::string& name, const std::string& post) const
{
    int room = kNoticeRoom * 64;
    std::string all = pre + name + post;
    if (name.empty() || fonts_.width64(kNoticeLine, all.c_str()) <= room)
        return all;
    return pre + fit(kNoticeLine, name, std::max(room - fonts_.width64(kNoticeLine, (pre + post).c_str()), 0)) + post;
}

bool Style::hold(const std::string& title, const std::string& artist, int64_t now)
{
    if (tab_holds() || quiet(now))
        return false;
    if (up_) {
        hold_title_ = title;
        hold_artist_ = artist;
    }
    form_show(Form::Hold, board::kHoldSpan, now);
    return true;
}

void Style::hold_tab(bool locked, int64_t now)
{
    if (quiet(now))
        return;
    if (locked && !pr_.ask)
        pull_close(now);
#if FD_DEVCTL
    if (mark_on_)
        return;
#endif
    if (!up_)
        return;
    if (!locked && form_next_.kind == Form::Hold) {
        form_clear(Form::Hold);
        form_next_ = FormRun{};
    } else if (!locked && form_next_.kind == Form::None && form_.kind == Form::Hold) {
        form_out(now);
    }
    const board::Span& s = locked ? board::kHoldSpan : kHoldFree;
    TabWords t;
    t.kind = Tab::Hold;
    t.word = locked ? kWordHold : kWordFree;
    t.w = hold_w_[t.word] + kTabWord;
    Rect c = toast_box(s);
    tab_ask(std::move(t), {c.y0, c.y1}, now);
}

void Style::hold_fades(Frame& f, uint16_t id, Rect card, int a) const
{
    if (a <= 0 || running() || pr_.on || lk_.on || !f.add(OpKind::Group, id))
        return;
    Rect lines[kSwipeLines];
    uint16_t n = 0;
    for (int i = 0, k = swipe_lines(front_, card, lines); i < k; i++) {
        const Rect& r = lines[i];
        if (r.x1 <= card.x0 || (r.y0 >= card.y0 && r.y1 <= card.y1))
            continue;
        if (Op* o = f.add(OpKind::Fill, n++)) {
            o->src = r;
            o->rgb = roles_.dark;
            o->a = a;
        }
    }
    f.add(OpKind::End, 0);
}

bool Style::play_menu(int64_t now)
{
    if (busy() || !drawn_ || menu_.n <= 0 || menu_up(now) || fold_.on || pr_.on || sg_.phase != Veil::None)
        return false;
    const board::KeySpan& s = board::kKeySpans[(size_t)span_at(board::kKeyPlay)];
    cancel_touch(true);
    press_drop();
    wh_ = Wheel{};
    wh_.rows = menu_;
    narrow_key(kNarrowX1);
    form_show(Form::Menu, {s.top, s.bottom}, now);
    return true;
}

Rect Style::form_box(const FormRun& r) const { return toast_box(r.span); }

int Style::form_pose(const FormRun& r, int64_t now) const
{
    int away = px_of(tok::rail_toastShift), ms = ms_of(tok::rail_panelMs);
    auto at = [&](int from, int to, int64_t t) {
        return fx_round(fx_lerp(fx_int(from), fx_int(to), soft(std::clamp<int64_t>(t, 0, ms), ms)));
    };
    if (r.in_at < 0)
        return away;
    int64_t out = form_out_at(r);
    return now >= out ? at(r.out_at >= 0 ? r.a0 : 0, away, now - out) : at(r.a0, 0, now - r.in_at);
}

Rect Style::form_rect(int64_t now) const
{
    if (!card_holds(now))
        return {};
    int a = form_pose(form_, now);
    Rect c = form_box(form_);
    Rect left{kScreen.x0, kScreen.y0, px_of(tok::rail_x0), kScreen.y1};
    return Rect{c.x0 + a, c.y0, c.x1 + a, c.y1}.intersect(left);
}

void Style::form_ops(Frame& f, uint16_t first, int64_t now) const
{
    if (form_.kind != Form::Hold || !form_.drawn || form_.in_at < 0)
        return;
    int b = form_pose(form_, now);
    Rect c = toast_box(form_.span), s = form_slot(kCardSlot);
    hold_fades(f, (uint16_t)(first + kOpHoldGround), c, 256 - 256 * b / px_of(tok::rail_toastShift));
    c.x0 += b;
    c.x1 += b;
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFormGround))) {
        o->src = c;
        o->rgb = roles_.toast;
    }
    const Pl& p = pl_[kPlText2];
    int th = fonts_.ascent(kToastTitle.px) + fonts_.descent(kToastTitle.px);
    int ah = fonts_.ascent(kToastArtist.px) + fonts_.descent(kToastArtist.px);
    int x = c.x0 + px_of(tok::rail_toastInset), top = c.y0 + (c.y1 - c.y0 - th - ah) / 2;
    if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpHoldWord))) {
        o->layer = kStyText2;
        o->version = p.ver;
        o->stand = p.stand();
        o->src = s;
        o->xf = Xform::at(fx_int(x - s.x0), fx_int(top - s.y0));
        o->clip = c;
    }
}

int Style::veil(int64_t now) const
{
    int ms = px_of(tok::rail_panelMs);
    if (!runs(veil_at_, now, ms))
        return veil_to_;
    fx p = curve(Curve::Soft, fx_div(fx_int((int)(now - veil_at_)), fx_int(ms)));
    return fx_round(fx_lerp(fx_int(veil_from_), fx_int(veil_to_), p));
}

void Style::album_cover(Frame& f, uint16_t first, int side) const
{
    int cell = hero_cell(sides_[list_runs() && queue_side(sides_[side]) ? move_.from : side]);
    cell_ops(f, (uint16_t)(first + kOpAlbumCell), cell, hero_art(), kScreen, 256);
}

void Style::cell_ops(Frame& f, uint16_t id, int cell, Rect dst, Rect clip, int a) const
{
    if (cell < 0 || cells_[cell].lost)
        return;
    Op* o = f.add(cell_up(cell) ? OpKind::Quad : OpKind::Fill, id);
    if (!o)
        return;
    o->a = a;
    o->clip = clip;
    if (o->kind == OpKind::Fill) {
        o->src = dst;
        o->rgb = roles_.card;
        return;
    }
    Rect s = cell_box(cell);
    o->layer = kStyArt;
    o->version = art_take(cell);
    o->src = s;
    o->xf = Xform::at(fx_int(dst.x0 - s.x0), fx_int(dst.y0 - s.y0));
    if (int w = dst.x1 - dst.x0; w != s.x1 - s.x0) {
        fx k = fx_div(fx_int(w), fx_int(s.x1 - s.x0));
        o->xf = Xform::at(fx_int(dst.x0) - fx_mul(k, fx_int(s.x0)), fx_int(dst.y0) - fx_mul(k, fx_int(s.y0)));
        o->xf.scale = k;
        o->sample = Sample::Linear;
        o->clip = clip.intersect(dst);
    }
}

void Style::list_ops(Frame& f, uint16_t first, int side, Rect band, int64_t now) const
{
    const Roles& r = roles_;
    int x1 = px_of(tok::rail_contentX1);
    const Side& sd = sides_[side];
    bool art = art_list(sd), album = hero_side(sd);
    uint16_t at = (uint16_t)(first + (album ? kOpAlbumRows : kOpRows)), layer = (uint16_t)(kStyL0 + side);
    auto meets = [&](int y0, int y1) { return y0 < band.y1 && y1 > band.y0; };
    Rect view{kScreen.x0, list_top(sd), px_of(tok::rail_x0), std::max(kScreen.y1, band.y1)}, rows = view;
    if (pins(sd))
        rows.y1 = notes_y1(sd);
    int low = album && rail_names(side) ? rail_part(pull_pose(side, now).d, 0, kLineIn, kLowRise) : 0;
    Rect ctl = view;
    ctl.y0 = hero_end(sd) + low;
    if (!queue_side(sd))
        view.y0 = rows.y0 = ctl.y0;
    Rect ha = hero_art();
    if (int d = album && !rail_names(side) ? pull_pose(side, now).d : 0; d > 0)
        cell_ops(f, (uint16_t)(first + kOpAlbumCell), hero_cell(sd),
                 square(ha.x0, ha.y0, kHeroSide * (kNpSide - d) / kNpSide), kScreen, 256);
    else if (album && meets(ha.y0, ha.y1) && !flown(side, ha))
        album_cover(f, first, side);
    if (Rect at = face_side(sd) ? face_box(sd) : Rect{}; meets(at.y0, at.y1) && !flown(side, at)) {
        if (face_own(sd)) {
            cell_ops(f, (uint16_t)(first + kOpFace), face_cell_, at, view, 256);
        } else if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFace))) {
            o->src = at;
            o->rgb = r.card;
            o->clip = view;
        }
    }
    if (set_side(sd)) {
        set_ops(f, first, side, band, view, now);
        return;
    }
    if (pick_side(sd)) {
        int lo = first_row(sd) * kPickAcross, ms = ms_of(tok::rail_pageMs);
        view.y0 -= px_of(tok::rail_pickRing);
        for (int i = lo, m = std::min(pick_count(sd), lo + kPickCells); i < m; i++) {
            Rect c = pick_rect(sd, i);
            if (!meets(c.y0, c.y1) || c.intersect(view).empty())
                continue;
            uint16_t id = (uint16_t)(first + kOpAlbumCell + i - lo);
            if (pick_[pick_slot(i)].item == i) {
                cell_ops(f, id, kCellPick + pick_slot(i), c, view, 256);
            } else if (Op* o = f.add(OpKind::Fill, id)) {
                o->src = c;
                o->rgb = r.card;
                o->clip = view;
            }
        }
        fx q = runs(pring_.at, now, ms) ? soft(now - pring_.at, ms) : kOne;
        if (f.add(OpKind::Group, (uint16_t)(first + kOpRingFills))) {
            uint16_t id = 0;
            int g = px_of(tok::rail_pickRing);
            for (int i : {q < kOne ? pring_.from : -1, sd.view->mark}) {
                bool old = i != sd.view->mark;
                Rect c = i < 0 || i >= pick_count(sd) ? Rect{} : pick_rect(sd, i).grow(g);
                if (!c.empty() && meets(c.y0, c.y1))
                    ring_run(f, id, c, g, old ? kOne - q : q, roles_.key, view);
            }
            f.add(OpKind::End, 0);
        }
        return;
    }
    if (cols_side(sd))
        col_ops(f, first, side, view.intersect(band), now);
    ctl_ops(f, first, side, ctl.intersect(band), now);
    if (busy_side(sd))
        busy_ops(f, first, sd, view.intersect(band), bar_time(side, now), times_d(side, now));
    if (!art && (blocks(sd) || (pr_.bare && side == front_ && !running()))) {
        set_ops(f, first, side, band, rows, now);
        step_ops(f, first, sd, view.intersect(band), now);
        field_ops(f, first, sd, view.intersect(band), now);
        return;
    }
    int n = rows_shown(sd), first_r = first_row(sd), pics = 0;
    press_ops(f, first, side, view.intersect(band), false, now);
    if (!art && folding(sd, now)) {
        FoldDraw fd[kTextSlots];
        for (int m = 0, nf = fold_draw(sd, now, fd, kTextSlots); m < nf; m++)
            fold_quad(f, (uint16_t)(at + m), layer, fd[m], 0, view.intersect(band), 256);
        n = first_r;
    }
    bool queue = queue_list(sd);
    int nx = art ? narrow_dx(side, art_x(sd), now, queue) : 0;
    int leaves = -1;
    PullPose pose = pull_pose(side, now);
    const Side& rs = pose.fit ? sides_[narrow_] : sd;
    uint16_t from = pose.fit ? (uint16_t)(kStyL0 + narrow_) : layer;
    int rd = times_d(side, now);
    bool rides = rd > 0 && !pose.fit && row_times(sd), apart = rides && artist_side(sd);
    auto time = [&](uint16_t id, Rect s, Rect rb, Rect clip) {
        if (Op* o = f.add(OpKind::Quad, id)) {
            o->layer = layer;
            o->version = pl_[pl_of(layer)].ver;
            o->stand = pl_[pl_of(layer)].stand();
            o->src = s;
            o->xf = Xform::at(fx_int(-rd - s.x0), fx_int(rb.y0 - s.y0));
            o->clip = clip.intersect(rows);
        }
    };
    int times = first + (queue ? kOpQueueTimes : kOpRowTimes);
    bool finds = fm_.at != -1 && side == front_ && search_side(sd);
    bool cuts = page_plain(side, now) && !pose.fit && !nx && !rides && !finds;
    auto old = [&](Rect s) {
        bool is = from == layer && row_old(pl_[pl_of(layer)], s, art && !artist_side(sd));
        text_left_ = text_left_ || is;
        return is;
    };
    int word = press_word(side, now), bent = 0, bent_at = f.n;
    Rect hinge{kScreen.x0, rows.y0, px_of(tok::rail_x0), rows.y1};
    for (int k = first_r; k < n; k++) {
        lean_ops(f, bent_at, bent, hinge);
        bent = list_runs() ? list_lean(side, k, now) : 0;
        bent_at = f.n;
        int fy = fold_dy(side, k, now), top = top_of(sd, k) + fy, bottom = top_of(sd, k + 1) + fy;
        if (!meets(top, bottom) || (word >= 256 && k == press_.row))
            continue;
        uint16_t id = (uint16_t)(at + row_op(sd, k, first_r));
        bool pic = cover_row(sd, k);
        Rect s = row_slot(rs, k), rb = row_band(sd, k);
        if (s.empty())
            continue;
        rb.y0 += fy;
        rb.y1 += fy;
        int rw = rides ? row_right(sd, k) : 0, rx = x1 - rd - rw;
        int wx = finds ? find_dx(find_way(k)) : 0;
        bool cross = finds && k < fm_.n && fm_.cross[k];
        if (wx >= px_of(tok::rail_x0) || (cross && fm_.at < 0))
            continue;
        bool hid = (queue || !pic) && seek_hides(rb.y0, rb.y1, now);
        if (rw > 0 && !hid && !apart && !old(s))
            time((uint16_t)(times + k - first_r), s, rb, {rx, top, x1 - rd, bottom});
        for (int l = 0; l < row_quads(sd, k); l++) {
            s = row_slot(rs, k, l);
            if (old(s))
                continue;
            Op* o = f.add(OpKind::Quad, (uint16_t)(id + l));
            if (!o)
                break;
            o->layer = from;
            o->version = pl_[pl_of(from)].ver;
            o->stand = pl_[pl_of(from)].stand();
            o->src = s;
            o->xf = Xform::at(fx_int((pic ? nx : 0) + wx - s.x0), fx_int(top + line_dy(sd, k, l) - s.y0));
            o->clip = Rect{kScreen.x0, top, kScreen.x1, bottom}.intersect(rows);
            if (word > 0 && k == press_.row)
                o->a = 256 - word;
            bool apart_count = finds && find_apart(k);
            if (cross || apart_count) {
                Op late = *o;
                late.id = (uint16_t)(id + 1);
                late.clip.x0 = find_split(sd);
                o->clip.x1 = std::min(o->clip.x1, late.clip.x0 + wx);
                if (apart_count) {
                    int cx = find_dx(find_come(fm_.count[k])), cy = top - find_dy(k);
                    late.xf = Xform::at(fx_int(cx - s.x0), fx_int(cy + line_dy(sd, k, l) - s.y0));
                    late.clip = Rect{late.clip.x0 + cx, cy, kScreen.x1, cy + bottom - top}.intersect(rows);
                } else {
                    late.a = fx_round(fx_mul(fx_int(256), find_q(now)));
                }
                if (Op* n1 = late.a > 0 && !late.clip.empty() ? f.add(OpKind::Quad, late.id) : nullptr)
                    *n1 = late;
            }
            if (cuts) {
                o->clip.x0 = (pic ? art_side_x(sd) : px_of(tok::rail_contentX0)) - kRowInk;
                o->clip.x1 = std::max(o->clip.x0, std::min(o->clip.x1, row_end(sd, k, false)));
            }
            if (hid)
                o->clip.x1 = std::min(o->clip.x1, row_ink(sd, k, true) + px_of(tok::rail_x0) - x1);
            if (rw > 0)
                o->clip.x1 = std::min(o->clip.x1, rx - px_of(tok::rail_trackTitleGap));
        }
        if (!pic)
            continue;
        Rect ca = row_art(sd, k);
        ca = {ca.x0 + wx, ca.y0 + fy, ca.x1 + wx, ca.y1 + fy};
        uint16_t cover = artist_side(sd) ? (uint16_t)(first + kOpFaceCover + pics++) : (uint16_t)(id + 1);
        if (flown(side, ca))
            leaves = k;
        else
            cell_ops(f, cover, sd.cell[k % kArtSlots], ca, view, 256);
    }
    if (finds)
        find_gone(f, (uint16_t)(first + kOpFindGone), sd, view.intersect(band));
    lean_ops(f, bent_at, bent, hinge);
    if (apart && f.add(OpKind::Group, (uint16_t)(first + kOpFaceTimes))) {
        uint16_t id = (uint16_t)(first + kOpFaceTimes);
        for (int k = first_r; k < n; k++) {
            int fy = fold_dy(side, k, now), top = top_of(sd, k) + fy, bottom = top_of(sd, k + 1) + fy;
            int rw = row_right(sd, k);
            Rect s = row_slot(sd, k), rb = row_band(sd, k);
            rb.y0 += fy;
            rb.y1 += fy;
            if (rw > 0 && meets(top, bottom) && !s.empty() && !seek_hides(rb.y0, rb.y1, now) && !old(s))
                time(id++, s, rb, {x1 - rd - rw, top, x1 - rd, bottom});
        }
        f.add(OpKind::End, 0);
    }
    if (!art) {
        step_ops(f, first, sd, view.intersect(band), now);
        field_ops(f, first, sd, view.intersect(band), now);
        thumb_ops(f, first, sd, rows.intersect(band));
        code_ops(f, first, sd, view.intersect(band));
    }
    if (kb_view(sd))
        kb_row_op(f, first, view.intersect(band));
    heard_ops(f, first, side, band, view, now);
    if (dev_side(sd))
        dev_ops(f, first, sd, band, view, now);
    press_ops(f, first, side, view.intersect(band), true, now);
    fold_ops(f, first, side, view.intersect(band), now);
    if (sign_page(sd))
        sign_ops(f, first, side, now);
    if (!art)
        return;
    int ms = ms_of(tok::rail_pageMs), g = px_of(tok::rail_artRing), ry = sd.rings ? fold_dy(side, sd.ring_row, now) : 0;
    bool turns = list_runs() && queue_side(sd), draws = (side == front_ || turns) && runs(mark_at_, now, ms);
    int my = !draws || !mark_rings_ ? 0
             : turns               ? list_dy(move_.from, mark_row_, now)
                                   : top_of(sd, mark_row_) - mark_top_ + fold_dy(side, mark_row_, now);
    Rect was{mark_ring_.x0, mark_ring_.y0 + my, mark_ring_.x1, mark_ring_.y1 + my};
    bool gone = turns && mark_row_ >= li_.a && mark_row_ < li_.a + li_.na && li_.to[mark_row_ - li_.a] < 0;
    bool leaving = draws && mark_rings_ && !gone && meets(was.y0, was.y1);
    bool shown = sd.rings && !(finds && find_way(sd.ring_row) > 0) && meets(sd.ring_box.y0 + ry, sd.ring_box.y1 + ry) &&
                 !(leaves >= 0 && leaves == sd.ring_row);
    Rect box{sd.ring_box.x0, sd.ring_box.y0 + ry, sd.ring_box.x1, sd.ring_box.y1 + ry};
    if (draws && !leaving && !shown)
        return;
    if (draws && f.add(OpKind::Group, (uint16_t)(first + kOpRingFills))) {
        fx q = soft(now - mark_at_, ms);
        uint16_t id = 0;
        if (leaving)
            ring_run(f, id, was, g, kOne - q, r.accent, view);
        if (shown)
            ring_run(f, id, box, g, q, r.accent, view);
        f.add(OpKind::End, 0);
        return;
    }
    if (!shown)
        return;
    if (!sq_rings_ && !ry) {
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpRing))) {
            o->layer = running() && side == move_.from ? kStyRingFrom : kStyRing;
            o->src = box;
            o->rgb = r.accent;
            o->clip = view;
        }
        return;
    }
    for (int i = 0; i < sd.rings; i++)
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpRingFills + i))) {
            o->src = {sd.ring[i].x0, sd.ring[i].y0 + ry, sd.ring[i].x1, sd.ring[i].y1 + ry};
            o->rgb = r.accent;
            o->clip = view;
        }
}

Style::HeroSrc Style::hero_src() const
{
    if (home_hold_.slot >= 0) {
        const Slot& s = slots_[home_hold_.slot];
        return {home_hold_.slot, home_hold_.cell, &s.now, s.pos, s.len, true};
    }
    const Slot& s = slots_[line_slot_];
    return {line_slot_, tm_.to >= 0 ? tm_.hero_from : hero_cell_[0], &shown_.now, s.pos, s.len, false};
}

int Style::home_edge(const Side& sd) const { return home_edge(sd, HomePose{}); }

int Style::home_edge(const Side& sd, const HomePose& h) const
{
    int end = home_end();
    return home_place(sd, end, h) - fold_hs(sd, {kScreen.x0, end, kScreen.x1, end});
}

int Style::home_item(int i, int edge, int line) const
{
    int left = home_rows() - i;
    return left > 0 ? std::max(line, edge - left * px_of(tok::rail_homeItemH)) : edge;
}

Rect Style::hero_view(int side, int64_t now) const
{
    const Side& sd = sides_[side];
    Rect view = kScreen;
    if (sd.screen != (int)Screen::Home)
        return view;
    HomePose hp = home_pose(pull_pose(side, now));
    if (int edge = home_edge(sd, hp); edge < px_of(tok::rail_homeItemsTop) + hp.drop)
        view.y1 = std::max(edge, px_of(tok::rail_statusH));
    return view;
}

int Style::pin_h() const
{
    if (!pm_.on)
        return block_h(shown_.home.pins);
    if (pm_.step < 0)
        return pm_.h0;
    int ms = ms_of(tok::rail_pageMs);
    int64_t t = std::clamp<int64_t>((pm_.frozen >= 0 ? pm_.frozen : frame_now_) - pm_.step, 0, ms);
    fx p = curve(Curve::Soft, fx_div(fx_int((int)t), fx_int(ms)));
    return fx_round(fx_lerp(fx_int(pm_.h0), fx_int(pm_.h1), p));
}

int Style::word_a(bool pin, int64_t now) const
{
    const RecentMove& mv = pin ? pm_ : rm_;
    bool on = covers(pin)[0].thing != Thing::None;
    if (!mv.on || mv.at < 0 || mv.face)
        return on ? 256 : 0;
    bool was = mv.from[0].thing != Thing::None, will = mv.to[0].thing != Thing::None;
    if (was == will)
        return was ? 256 : 0;
    int64_t t = mv.frozen >= 0 ? mv.frozen : now;
    int ms = ms_of(mv.fade ? tok::rail_answerMs : tok::rail_pageMs);
    if (mv.swapped && (!will || mv.in < 0))
        return 0;
    int a = fx_round(fx_mul(fx_int(256), soft(std::clamp<int64_t>(t - (mv.swapped ? mv.in : mv.at), 0, ms), ms)));
    return was ? 256 - a : mv.fade && !mv.swapped ? 0 : a;
}

bool Style::word_band(const Side& sd, int word, int64_t now, WordBand& out) const
{
    HomePose hp = home_pose(pull_pose((int)(&sd - sides_), now));
    int drop = px_of(tok::rail_recentDrop), line = px_of(tok::rail_statusH);
    out.top = word == kHomePinned ? home_end() : recent_top();
    out.y = home_place(sd, out.top, hp) - fold_hs(sd, {kScreen.x0, out.top, kScreen.x1, out.top + drop});
    out.a = word_a(word == kHomePinned, now);
    return out.a > 0 && out.y < kScreen.y1 && out.y + drop > line;
}

Rect Style::word_drawn(const WordBand& b, Rect r)
{
    int dy = b.y - b.top;
    return Rect{r.x0, r.y0 + dy, r.x1, r.y1 + dy}.intersect(
        {kScreen.x0, px_of(tok::rail_statusH), kScreen.x1, kScreen.y1});
}

void Style::cover_op(Frame& f, uint16_t id, const RecentPart& p, Rect a, fx k, Rect cut, bool face) const
{
    int c = cell_of(p.art);
    Rect s = p.src;
    fx z = fx_mul(p.scale, k);
    if (a.intersect(cut).empty() || c < 0 || (cells_[c].lost && !face))
        return;
    if (cells_[c].lost || !cell_up(c)) {
        if (Op* o = f.add(OpKind::Fill, id)) {
            int half = fx_round(fx_mul(fx_int(kRecentSide / 2), z)), cx = (a.x0 + a.x1) / 2,
                cy = (a.y0 + a.y1) / 2;
            o->src = p.scale != kOne ? Rect{cx - half, cy - half, cx + half, cy + half} : a;
            o->rgb = cells_[c].lost ? roles_.dark : roles_.card;
            o->a = p.a;
            o->clip = cut;
        }
        return;
    }
    if (Op* o = f.add(OpKind::Quad, id)) {
        o->layer = kStyArt;
        o->version = art_take(c);
        o->src = s;
        o->xf = Xform::at(fx_int(a.x0 - s.x0), fx_int(a.y0 - s.y0));
        o->a = p.a;
        o->clip = cut;
        if (p.scale != kOne) {
            fx half = fx_mul(fx_int(kRecentSide / 2), z);
            fx x = fx_int((a.x0 + a.x1) / 2) - half, y = fx_int((a.y0 + a.y1) / 2) - half;
            o->xf = Xform::at(x - fx_mul(z, fx_int(s.x0)), y - fx_mul(z, fx_int(s.y0)));
            o->xf.scale = z;
            o->sample = Sample::Linear;
        } else if (z != kOne) {
            o->xf = Xform::at(fx_int(a.x0) - fx_mul(z, fx_int(s.x0)), fx_int(a.y0) - fx_mul(z, fx_int(s.y0)));
            o->xf.scale = z;
            o->sample = Sample::Linear;
            o->clip = cut.intersect(a);
        }
    }
}

void Style::home_words(Frame& f, uint16_t first, const Side& sd, Rect cut, int64_t now) const
{
    for (int i = 0; home_words_ && i < kHomeWords; i++) {
        WordBand b;
        if (word_band(sd, i, now, b))
            home_word(f, (uint16_t)(first + kOpHomeWord + i), i, b.y, b.a,
                      cut.intersect({kScreen.x0, px_of(tok::rail_statusH), kScreen.x1, kScreen.y1}));
    }
}

void Style::home_word(Frame& f, uint16_t id, int word, int y, int a, Rect clip) const
{
    if (Op* o = f.add(OpKind::Quad, id)) {
        Rect s = home_word_rect(word);
        o->layer = kStyMark;
        o->version = mark_gen_;
        o->src = s;
        o->xf = Xform::at(fx_int(px_of(tok::rail_contentX0) - s.x0),
                          fx_int(y + px_of(tok::rail_recentLabelDrop) - home_word_base_[word] - s.y0));
        o->rgb = roles_.text2;
        o->a = a;
        o->clip = clip;
    }
}

int Style::heard_dy(const Side& sd, fx k) const
{
    int s = px64(sd.scroll), top = heard_top(sd), line = top + px_of(tok::rail_recentDrop), at = list_top(sd) + s;
    if (k != kOne && s > 0 && at > line)
        return line + fx_round(fx_mul(fx_int(at - line), k)) - list_top(sd);
    return s + fold_hs(sd, {kScreen.x0, top, kScreen.x1, line});
}

Rect Style::heard_map(const Side& sd, Rect r) const
{
    PullPose pose = pull_pose((int)(&sd - sides_), frame_now_);
    int x0 = px_of(tok::rail_contentX0), line = heard_top(sd) + px_of(tok::rail_recentDrop);
    if (!pose.d) {
        int s = px64(sd.scroll) + fold_hs(sd, r);
        return {r.x0, r.y0 - s, r.x1, r.y1 - s};
    }
    auto small = [&](int v) { return fx_round(fx_mul(fx_int(v), pose.k)); };
    int x = x0 + small(r.x0 - x0), y = line + small(r.y0 - line) - heard_dy(sd, pose.k);
    return {x, y, x + small(r.x1 - r.x0), y + small(r.y1 - r.y0)};
}

Rect Style::heard_drawn(const Side& sd, int i) const
{
    return heard_at(sd, i).intersect({kScreen.x0, list_top(sd), px_of(tok::rail_x0), kScreen.y1});
}

Rect Style::heard_whole(const Side& sd, int i) const
{
    Rect r = heard_side(sd) && i >= 0 && i < heard_count(heard_) ? heard_drawn(sd, i) : Rect{};
    return r.x1 - r.x0 == kRecentSide && r.y1 - r.y0 == kRecentSide ? r : Rect{};
}

const std::string& Style::np_text(const Slot& sl) const
{
    static const std::string kNone = "Nothing playing";
    return sl.card.text.empty() && !line_on(sl.now) ? kNone : sl.card.text;
}

uint32_t Style::lone_track() const
{
    const HomeArt& h = shown_.home.songs[0];
    if (h.track())
        return h.id;
    const Snapshot* s = lib_.snap.get();
    return s && h.pic() < s->albums() ? s->album_track(s->album(h.pic()).first) : kNone;
}

Rect Style::nine_rect(Rect art, int i) const
{
    if (shown_.home.songs[kRecentCells - 1].thing == Thing::None)
        return i ? Rect{} : art;
    int w = art.x1 - art.x0, pitch = px_of(tok::rail_recentPitch) * w / kNpSide;
    return square(art.x0 + i % kRecentAcross * pitch, art.y0 + i / kRecentAcross * pitch, kRecentSide * w / kNpSide);
}

void Style::nine_ops(Frame& f, uint16_t first, Rect art, Rect view) const
{
    for (int i = 0; i < kRecentCells; i++) {
        const HomeArt& h = shown_.home.songs[(size_t)i];
        Rect r = nine_rect(art, i);
        int c = cell_of(h);
        if (h.thing == Thing::None || r.empty())
            continue;
        if (c >= 0) {
            cell_ops(f, (uint16_t)(first + kOpNine + i), c, r, view, 256);
        } else if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpNine + i))) {
            o->src = r;
            o->rgb = roles_.card;
            o->clip = view;
        }
    }
}

int Style::dev_base(const TextStyle& st) const
{
    return (kTextSlotH + fonts_.ascent(st.px) - fonts_.descent(st.px)) / 2;
}

void Style::dev_line(Canvas& c, const Side& sd, const TextStyle& st, const std::string& text, int y,
                     uint32_t rgb) const
{
    int x0 = px_of(tok::rail_contentX0) + kDevIn, x1 = edge_of(sd);
    if (x1 > x0 && !c.clip().intersect({kScreen.x0, y, kScreen.x1, y + kTextSlotH}).empty())
        draw_line(c, st, fit(st, text, (x1 - x0) * 64), x0, y + dev_base(st), rgb, false);
}

void Style::paint_devs(Canvas& c, const Side& sd) const
{
    for (size_t i = 0; i < devs_.size(); i++) {
        int k = kDevSlot + 2 * (int)i;
        dev_line(c, sd, kDevName, devs_[i].dev.name, text_slot(k).y0, roles_.light);
        dev_line(c, sd, kTextValue, devs_[i].state, text_slot(k + 1).y0, toast_sub());
    }
    if (int i = dev_of_sub(0); i >= 0) {
        const DevTile& t = devs_[(size_t)i].subs;
        int x0 = px_of(tok::rail_contentX0) + kDevIn, x1 = edge_of(sd), y = text_slot(kDevSongSlot).y0;
        std::string by = fit(kTextValue, t.artist, (x1 - x0) * 32);
        int w = t.artist.empty() ? 0 : (fonts_.width64(kTextValue, by.c_str()) + 63) / 64 + kDevGap;
        if (x1 > x0 && !c.clip().intersect(text_slot(kDevSongSlot)).empty()) {
            draw_line(c, kTextValue, by, x1, y + dev_base(kTextValue), roles_.text2, true);
            draw_line(c, kDevName, fit(kDevName, t.song, (x1 - x0 - w) * 64), x0, y + dev_base(kTextValue),
                      roles_.light, false);
        }
    }
    for (int k = 1; k < kDevSubs; k++)
        if (int i = dev_of_sub(k); i >= 0 && !c.clip().intersect(text_slot(kDevVerbSlot)).empty())
            draw_line(c, kDevName, cased(devs_[(size_t)i].subs.verbs[(size_t)k - 1]),
                      k == 1 ? px_of(tok::rail_contentX0) + kDevIn : kMenuNoX,
                      text_slot(kDevVerbSlot).y0 + dev_base(kDevName), roles_.light, false);
}

void Style::paint_hot(Canvas& c) const
{
    int side[2] = {dev_at(), dev_thin()};
    for (const DevRun& r : devs_)
        for (int k = 0; k < 2 && r.hot >= 0; k++)
            if (side[k] >= 0 && t_owns(kTHot + r.hot, dev_hot_rows(r.hot))) {
                int y = dev_hot_rect(r.hot, k == 1).y0;
                dev_line(c, sides_[side[k]], kHomeLabel, r.dev.name, y, roles_.on_key);
                dev_line(c, sides_[side[k]], kTextValue, r.state, y + kTextSlotH, roles_.on_key);
            }
}

void Style::dev_ops(Frame& f, uint16_t first, const Side& sd, Rect band, Rect view, int64_t now) const
{
    int side = (int)(&sd - sides_), x0 = px_of(tok::rail_contentX0) + kDevIn, wipes = 0;
    int right = side == front_ && !running() ? std::max(open_left(now), kPullX0) : px_of(tok::rail_x0);
    int x1 = right - px_of(tok::rail_x0) + px_of(tok::rail_contentX1);
    bool thin = right < px_of(tok::rail_x0) && side == front_ && narrow_ >= 0 && pl_[pl_of(kStyT)].whole >= dev_ver_;
    for (uint16_t id : {(uint16_t)(kStyL0 + narrow_), (uint16_t)(kStyP0 + narrow_)})
        thin = thin && whole_(id, pl_[pl_of(id)].ver);
    int from = thin ? narrow_ : side;
    auto fill = [&](int id, Rect at, uint32_t rgb) {
        if (Op* o = at.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + id))) {
            o->src = at;
            o->rgb = rgb;
            o->clip = view;
        }
    };
    auto text = [&](int id, uint16_t layer, int y, const TextStyle& st, int base, fx k, Rect clip) {
        clip = clip.intersect(view);
        Op* o = clip.empty() || x1 <= x0 ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id));
        if (!o)
            return;
        const Pl& p = pl_[pl_of(layer)];
        o->layer = layer;
        o->version = p.ver;
        o->stand = p.stand();
        o->rgb = layer == kStyT ? roles_.on_key : o->rgb;
        o->src = {x0, y, x1, y + kTextSlotH};
        o->xf = Xform::at(fx_int(x0) - fx_mul(k, fx_int(x0)), fx_int(base) - fx_mul(k, fx_int(y + dev_base(st))));
        o->clip = clip;
        if (k != kOne) {
            o->xf.scale = k;
            o->sample = Sample::Linear;
        }
    };
    fx small = fx_div(tok::rail_textTitle, tok::rail_homeLabel), big = fx_div(tok::rail_homeLabel, tok::rail_textTitle);
    auto to = [](int a, int b, fx g) { return fx_round(fx_lerp(fx_int(a), fx_int(b), g)); };
    uint32_t lit = mix(roles_.fill, (roles_.fill_a * 100 + 128) / 256, roles_.toast);
    dev_sub_ops(f, first, sd, from, x1, view, now);
    for (int i = 0; i < (int)devs_.size(); i++) {
        const DevRun& r = devs_[(size_t)i];
        Rect t = dev_box(sd, i, now);
        t.x1 = right;
        if (t.intersect(view).intersect(band).empty())
            continue;
        fx g = dev_g(r, now), q = r.hot < 0 ? 0 : dev_q(i, now);
        int name = t.y0 + to(44, 78, g), state = t.y0 + to(77, 119, g), slot = kDevSlot + 2 * i;
        int left = t.x1 - fx_round(fx_mul(fx_int(t.x1 - t.x0), q));
        left = t.x1 - left < 3 ? t.x1 : left - t.x0 < 3 ? t.x0 : left;
        bool hot = r.hot >= 0;
        Rect clear{t.x0, t.y0, hot ? left : t.x1, t.y1}, full{left, t.y0, t.x1, t.y1};
        fill(kOpDev + 3 * i, {t.x0, t.y0, left, t.y1}, roles_.toast);
        if (hot)
            fill(kOpHot + 3 * r.hot, full, lit);
        uint16_t rows = (uint16_t)(kStyL0 + from);
        text(kOpDev + 3 * i + 1, rows, text_slot(slot).y0, kDevName, name, fx_lerp(kOne, big, g), clear);
        text(kOpDev + 3 * i + 2, rows, text_slot(slot + 1).y0, kTextValue, state, kOne, clear);
        if (hot) {
            int y = dev_hot_rect(r.hot, thin).y0;
            text(kOpHot + 3 * r.hot + 1, kStyT, y, kHomeLabel, name, fx_lerp(small, kOne, g), full);
            text(kOpHot + 3 * r.hot + 2, kStyT, y + kTextSlotH, kTextValue, state, kOne, full);
        }
        int half = ms_of(tok::rail_wipeMs) / 2;
        int64_t u = r.turn < 0 ? -1 : now - r.turn;
        if (u < 0 || u >= 2 * half || wipes >= (int)std::size(kOpDevWipe))
            continue;
        Rect box = line_box(x0, std::min(x0 + r.wide, x1), state, kTextValue.px, 0).intersect(t);
        int at = box.x0 + fx_round(fx_mul(fx_int(box.x1 - box.x0),
                                          curve(Curve::Wipe, fx_div(fx_int((int)(u % half)), fx_int(half)))));
        (u < half ? box.x1 : box.x0) = at;
        fill(kOpDevWipe[wipes++], box, hot && left <= t.x0 ? roles_.on_key : roles_.key);
    }
}

void Style::dev_sub_ops(Frame& f, uint16_t first, const Side& sd, int from, int x1, Rect view, int64_t now) const
{
    int x0 = px_of(tok::rail_contentX0) + kDevIn;
    for (int k = 0; k < kDevSubs; k++) {
        Rect r = dev_sub_box(sd, k, now), clip = r.intersect(view);
        bool second = k == 2;
        int half = k ? second ? x1 : kMenuNoX : x1, s0 = second ? kMenuNoX : x0;
        if (r.y1 <= r.y0 || clip.empty() || half <= s0)
            continue;
        Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpDevSub[k]));
        if (!o)
            continue;
        const Pl& p = pl_[pl_of((uint16_t)(kStyL0 + from))];
        const TextStyle& st = k ? kDevName : kTextValue;
        int y = text_slot(k ? kDevVerbSlot : kDevSongSlot).y0;
        o->layer = (uint16_t)(kStyL0 + from);
        o->version = p.ver;
        o->stand = p.stand();
        o->src = {s0, y, half, y + kTextSlotH};
        o->xf = Xform::at(fx_int(x0 - s0), fx_int(r.y0 + px_of(tok::rail_textBaseline) - y - dev_base(st)));
        o->clip = clip;
    }
}

void Style::heard_ops(Frame& f, uint16_t first, int side, Rect band, Rect view, int64_t now) const
{
    const Side& sd = sides_[side];
    if (!heard_side(sd))
        return;
    PullPose pose = pull_pose(side, now);
    fx k = pose.d ? pose.k : kOne;
    int drop = px_of(tok::rail_recentDrop), y = heard_top(sd) - heard_dy(sd, k);
    if (home_words_ && y < std::min(view.y1, band.y1) && y + drop > std::max(view.y0, band.y0))
        home_word(f, (uint16_t)(first + kOpHomeWord + kHomeRecent), kHomePlayed, y, 256, view);
    for (int i = 0, n = heard_count(heard_); i < n; i++) {
        Rect at = heard_drawn(sd, i).empty() ? Rect{} : heard_at(sd, i);
        int c = at.intersect(band).empty() || flown(side, at) ? -1 : cell_of(heard_[(size_t)i]);
        if (c >= 0)
            cover_op(f, (uint16_t)(first + kOpHeard + i), {heard_[(size_t)i], heard_art(sd, i), cell_box(c)}, at, k,
                     view, false);
    }
}

static_assert(hero_art().y1 <= px_of(tok::rail_homeItemsTop) &&
                  px_of(tok::rail_homeCoverY) + kHeroSlotH <= px_of(tok::rail_homeItemsTop) &&
                  px_of(tok::rail_homeProgressY) + px_of(tok::rail_homeRowH) <= px_of(tok::rail_homeItemsTop),
              "every part of Home's hero ends at the first row's top or above, so it draws at rest at any scroll");

Rect Style::home_drawn(const Side& sd, Rect r, Rect* whole) const
{
    auto cut = [whole](Rect at, Rect view) {
        if (whole)
            *whole = at;
        return at.intersect(view);
    };
    int line = px_of(tok::rail_homeItemsTop), head = px_of(tok::rail_statusH), edge = home_edge(sd);
    if (r.y1 <= line)
        return cut(r, {kScreen.x0, kScreen.y0, kScreen.x1, edge < line ? std::max(edge, head) : kScreen.y1});
    if (r.y1 <= home_end()) {
        int pitch = px_of(tok::rail_homeItemH), i = (r.y0 - line) / pitch, y = home_item(i, edge);
        int dy = y - line - i * pitch;
        return cut({r.x0, r.y0 + dy, r.x1, r.y1 + dy},
                   {kScreen.x0, y, kScreen.x1, std::min(home_item(i + 1, edge), kScreen.y1)});
    }
    int s = px64(sd.scroll) + fold_hs(sd, r);
    return cut({r.x0, r.y0 - s, r.x1, r.y1 - s}, {kScreen.x0, head, kScreen.x1, kScreen.y1});
}

template <class Art>
int Style::move_parts(const RecentMove& mv, const Songs& still, int cap, Art art, int most, int64_t now,
                      RecentPart* out) const
{
    int n = 0;
    auto rest = [&](const Songs& s, int a, bool leaves = false) {
        for (int i = 0; i < cap && n < most; i++)
            if (int c = cell_of(s[i]); c >= 0 && a > 0)
                out[n++] = {s[i], art(i), cell_box(c), kOne, a, leaves && place_of(mv.to, s[i]) < 0};
    };
    if (!mv.on || mv.at < 0 || mv.face) {
        rest(still, 256);
        return n;
    }
    int64_t t = mv.frozen >= 0 ? mv.frozen : now;
    int strip = ms_of(tok::rail_pageMs), fade = ms_of(tok::rail_answerMs);
    if (mv.fade) {
        if (!mv.swapped)
            rest(mv.from, 256 - fx_round(fx_mul(fx_int(256), soft(std::clamp<int64_t>(t - mv.at, 0, fade), fade))),
                 true);
        else if (mv.in >= 0)
            rest(mv.to, fx_round(fx_mul(fx_int(256), soft(std::clamp<int64_t>(t - mv.in, 0, fade), fade))));
        return n;
    }
    fx p = soft(std::clamp<int64_t>(t - mv.at, 0, strip), strip);
    int pitch = px_of(tok::rail_recentPitch), span = px_of(tok::rail_contentX1) - px_of(tok::rail_contentX0);
    int row = kRecentAcross * pitch, rate = 2 * std::max(1, mv.v);
    for (int j = 0; j < mv.n; j++) {
        const RecentItem& it = mv.item[j];
        int c = cell_of(it.art);
        if (c < 0)
            continue;
        Rect cr = cell_box(c);
        if (it.way != Way::Slide) {
            fx sc = kOne - std::min(kOne, rate * (it.way == Way::Shrink ? p : kOne - p));
            if (sc > 0 && n < most)
                out[n++] = {it.art, art(it.place0), cr, sc, 256, true};
            continue;
        }
        int u = fx_round(fx_lerp(fx_int(it.place0 * pitch), fx_int(it.place1 * pitch), p));
        for (int r = 0; r < kRecentCells / kRecentAcross && n < most; r++) {
            int r0 = r * row, lo = std::max(u, r0), hi = std::min(u + kRecentSide, r0 + span);
            if (lo >= hi)
                continue;
            Rect a = art(r * kRecentAcross);
            out[n++] = {it.art,
                        {a.x0 + lo - r0, a.y0, a.x0 + hi - r0, a.y1},
                        {cr.x0 + lo - u, cr.y0, cr.x0 + hi - u, cr.y1},
                        kOne,
                        256,
                        it.place1 >= kRecentCells};
        }
    }
    return n;
}

int Style::recent_parts(bool pin, int64_t now, RecentPart* out) const
{
    auto art = [&](int i) { return cover_art(pin, i); };
    return move_parts(pin ? pm_ : rm_, covers(pin), kRecentCells, art, kRecentDraws, now, out);
}

Rect Style::part_rect(const Side& sd, const RecentPart& p, Rect* whole) const
{
    if (p.scale == kOne)
        return home_drawn(sd, p.at, whole);
    int w = fx_round(fx_mul(fx_int(kRecentSide), p.scale)), cx = (p.at.x0 + p.at.x1) / 2, cy = (p.at.y0 + p.at.y1) / 2;
    return home_drawn(sd, {cx - w / 2, cy - w / 2, cx - w / 2 + w, cy - w / 2 + w}, whole);
}

void Style::home_page(Frame& f, uint16_t first, int side, Rect band, int a) const
{
    const Side& sd = sides_[side];
    int line = px_of(tok::rail_homeItemsTop), pitch = px_of(tok::rail_homeItemH), end = home_end();
    int edge = home_edge(sd), rows = home_rows(), s = end - edge, k = std::clamp(s / pitch, 0, rows);
    auto page = [&](uint16_t id, int y0, int y1, int dy) {
        Rect at = Rect{kScreen.x0, y0, kScreen.x1, y1}.intersect(band);
        if (Op* o = at.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id))) {
            o->layer = (uint16_t)(kStyP0 + side);
            o->version = pl_[side].ver;
            o->stand = pl_[side].stand();
            o->src = {at.x0, at.y0 - dy, at.x1, at.y1 - dy};
            o->xf = Xform::at(0, fx_int(dy));
            o->clip = at;
            o->blend = a < 256 ? Blend::Over : Blend::Ground;
            o->a = a;
        }
    };
    auto ground = [&](uint16_t id, int y0, int y1) {
        Rect at = Rect{kScreen.x0, y0, kScreen.x1, y1}.intersect(band);
        if (Op* o = at.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + id))) {
            o->src = at;
            o->rgb = roles_.dark;
            o->a = a;
        }
    };
    if (!s) {
        page(kOpPage, kScreen.y0, kScreen.y1, 0);
        return;
    }
    int low = std::max(edge, px_of(tok::rail_statusH));
    page(kOpPage, kScreen.y0, std::min(low, line), 0);
    ground(kOpHomeGround, low, kScreen.y1);
    if (s < 0)
        ground(kOpFoldGround, line, line - s);
    if (s > 0 && k < rows && s % pitch) {
        int over = home_item(k + 1, edge);
        page(kOpFold, line, over, -k * pitch);
        k++;
    }
    if (k < rows)
        page(kOpHomeBody, home_item(k, edge), std::min(edge, kScreen.y1), -s);
}

Style::HomePose Style::home_pose(const PullPose& p) const
{
    HomePose h;
    if (!p.d)
        return h;
    auto part = [&](fx from) {
        return curve(Curve::SmoothStep, std::clamp<fx>(fx_div(p.s - from, kHeroPart), 0, kOne));
    };
    auto to = [](int a, int b, fx t) { return fx_round(fx_lerp(fx_int(a), fx_int(b), t)); };
    fx down = part(kOne - kHeroPart);
    h.hero = to(kHeroSide, kPullSide, p.s);
    h.x = to(h.x, px_of(tok::rail_contentX0), part(0));
    h.w = to(h.w, kPullSide, p.s);
    h.dy = to(0, kPullSide, down);
    h.bar = to(h.bar, kHeroUnder, down);
    h.drop = to(0, kHeroUnder + px_of(tok::rail_homeRowH) - px_of(tok::rail_homeItemsTop), p.s);
    h.k = p.k;
    return h;
}

int Style::home_map(int y, fx k) const
{
    int end = home_end(), drop = px_of(tok::rail_recentDrop), pins = pin_h();
    auto small = [&](int v) { return fx_round(fx_mul(fx_int(v), k)); };
    if (y <= end + std::min(drop, pins))
        return y;
    if (y < end + pins)
        return end + drop + small(y - end - drop);
    int top = end + (pins > drop ? drop + small(pins - drop) : pins), past = y - end - pins;
    return top + (past > drop ? drop + small(past - drop) : past);
}

int Style::home_place(const Side& sd, int y, const HomePose& h) const
{
    int s = px64(sd.scroll), top = px_of(tok::rail_homeItemsTop);
    if (h.k == kOne)
        return y - s;
    return home_map(y, h.k) - (s > 0 ? home_map(top + s, h.k) - top : s) + h.drop;
}

void Style::home_page(Frame& f, uint16_t first, int side, const PullPose& p, int64_t now) const
{
    const Side& sd = sides_[side];
    HomePose hp = home_pose(p);
    int top = px_of(tok::rail_homeItemsTop), pitch = px_of(tok::rail_homeItemH), line = top + hp.drop;
    int x1 = px_of(tok::rail_contentX1), edge = home_edge(sd, hp), rows = home_rows();
    int cx = x1 - (fonts_.width64(kHomeCount, shown_.home.music.c_str()) + 63) / 64;
    auto page = [&](uint16_t id, Rect src, int dx, int dy, Rect clip) {
        clip = clip.intersect({src.x0 + dx, src.y0 + dy, src.x1 + dx, src.y1 + dy});
        Op* o = clip.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id));
        if (o) {
            o->layer = (uint16_t)(kStyP0 + side);
            o->version = pl_[side].ver;
            o->stand = pl_[side].stand();
            o->src = src;
            o->xf = Xform::at(fx_int(dx), fx_int(dy));
            o->clip = clip;
        }
        return o;
    };
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpHomeGround))) {
        o->src = kScreen;
        o->rgb = roles_.dark;
    }
    page(kOpPage, {kScreen.x0, kScreen.y0, kScreen.x1, std::min(top, hero_view(side, now).y1)}, 0, 0, kScreen);
    int k = 0;
    while (k < rows && home_item(k + 1, edge, line) <= home_item(k, edge, line))
        k++;
    if (k == rows)
        return;
    int y = home_item(k, edge, line), over = std::min(home_item(k + 1, edge, line), kScreen.y1), rest = top + k * pitch;
    Rect view{kScreen.x0, y, kScreen.x1, over};
    page(kOpHomeBody, {kScreen.x0, rest, cx, rest + pitch}, 0, y - rest, {kScreen.x0, y, k ? cx : cx - p.d, over});
    if (!k)
        page(kOpHeaderIn, {cx, rest, x1, rest + pitch}, -p.d, y - rest, view);
    if (k + 1 < rows)
        page(kOpLabelIn, {kScreen.x0, rest + pitch, cx, home_end()}, 0, over - rest - pitch,
             {kScreen.x0, over, kScreen.x1, std::min(edge, kScreen.y1)});
}

void Style::home_ops(Frame& f, uint16_t first, int side, int64_t now, bool live) const
{
    const Roles& r = roles_;
    const Side& sd = sides_[side];
    int x1 = px_of(tok::rail_contentX1), tx = px_of(tok::rail_homeTextX);
    int dy = hero_dy(sd), top = px_of(tok::rail_homeCoverY) + dy;
    Rect view = hero_view(side, now), cut = kScreen;
    auto at = [&](Rect a) { return Rect{a.x0, a.y0 + dy, a.x1, a.y1 + dy}; };
    HeroSrc hs = hero_src();
    Rect slot = hero_slot(hs.slot);
    PullPose pose = pull_pose(side, now);
    HomePose hp = home_pose(pose);
    cut.y0 = std::min(view.y1, px_of(tok::rail_homeItemsTop) + hp.drop);
    if (PullCard c = pull_card(now); c.home && side == front_)
        view.y1 = kScreen.y1;
    bool counts = !sd.narrow && hs.now->valid && hs.slot == line_slot_ && seek_runs(now);
    if (pose.d > 0 && tm_.at < 0) {
        int split = px_of(tok::rail_homeProgressY) + px_of(tok::rail_homeProgressH) - px_of(tok::rail_homeCoverY);
        int mid = kHeroSlotW / 2, times = hp.bar - px_of(tok::rail_homeProgressY);
        const Pl& pl = pl_[pl_of(kStyText2)];
        auto piece = [&](uint16_t id, Rect r, int x, int down) {
            if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + id))) {
                o->layer = kStyText2;
                o->version = pl.ver;
                o->stand = pl.stand();
                o->src = {slot.x0 + r.x0, slot.y0 + r.y0, slot.x0 + r.x1, slot.y0 + r.y1};
                o->xf = Xform::at(fx_int(x - slot.x0), fx_int(top + down - slot.y0));
                o->clip = Rect{r.x0 + x, r.y0 + top + down, r.x1 + x, r.y1 + top + down}.intersect(view);
            }
        };
        piece(kOpHeroText, {0, 0, kHeroSlotW, split}, hp.x, hp.dy);
        if (!counts) {
            piece(kOpRingFills, {0, split, mid, kHeroSlotH}, hp.x, times);
            piece(kOpRingFills + 1, {mid, split, kHeroSlotW, kHeroSlotH}, hp.x + hp.w - kHeroSlotW, times);
        }
    }
    if (sd.narrow) {
        uint16_t layer = (uint16_t)(kStyL0 + side);
        int hx = side_x(sd, tx), hy = px_of(tok::rail_homeCoverY);
        int dx = narrow_dx(side, tx, now);
        slot = {hx, hy, edge_of(sd), hy + kHeroSlotH};
        Rect text = Rect{hx + dx, top, edge_of(sd) + dx, top + kHeroSlotH}.intersect(view);
        if (Op* o = tm_.at < 0 && !text.empty() ? f.add(OpKind::Quad, (uint16_t)(first + kOpHeroText)) : nullptr) {
            o->layer = layer;
            o->version = pl_[pl_of(layer)].ver;
            o->stand = pl_[pl_of(layer)].stand();
            o->src = slot;
            o->xf = Xform::at(fx_int(dx), fx_int(top - hy));
            o->clip = text;
        }
    }
    Rect text = Rect{tx, top, tx + slot.x1 - slot.x0, top + slot.y1 - slot.y0}.intersect(view);
    if (counts && f.add(OpKind::Group, (uint16_t)(first + kOpTimes))) {
        text.y1 = std::min(text.y1, px_of(tok::rail_homeProgressY) + px_of(tok::rail_homeProgressH) + dy);
        line_times(f, first, false, {line_slot_, line_slot_, sk_.from, counting(now).p}, dy, view, r.text2);
        f.add(OpKind::End, 0);
    }
    bool whole_text = tm_.at < 0 && !text.empty() && !sd.narrow && !pose.d;
    if (Op* o = whole_text ? f.add(OpKind::Quad, (uint16_t)(first + kOpHeroText)) : nullptr) {
        o->layer = kStyText2;
        o->version = pl_[pl_of(kStyText2)].ver;
        o->stand = pl_[pl_of(kStyText2)].stand();
        o->src = slot;
        o->xf = Xform::at(fx_int(tx - slot.x0), fx_int(top - slot.y0));
        o->clip = text;
    }
    int y = hp.bar + dy, h = px_of(tok::rail_homeProgressH);
    Rect track{hp.x, y, pose.d ? hp.x + hp.w : x1, y + h};
    if (pose.d > 0 && pose.s < kOne) {
        bool old = pose.s < kHalf;
        int from = old ? HomePose{}.x : px_of(tok::rail_contentX0), edge = px_of(tok::rail_x0) - pose.d;
        int dx = fx_round(fx_mul(fx_int(edge - from), curve(Curve::SmoothStep, 2 * (old ? pose.s : kOne - pose.s))));
        y = (old ? HomePose{}.bar : kHeroUnder) + dy;
        track = {from + dx, y, (old ? x1 : from + kPullSide) + dx, y + h};
    }
    int fill = fill_px(hs.pos, hs.len, kHomeSpan), bar_a = line_on(slots_[hs.slot].now) ? 256 : 0;
    if (tm_.at >= 0) {
        const Slot& to = slots_[tm_.to];
        int strip = ms_of(tok::rail_pageMs), lag = ms_of(tok::rail_stripLag);
        fx q = soft(std::clamp<int64_t>(now - tm_.at - lag, 0, strip), strip);
        fill = fx_round(fx_lerp(fx_int(fill), fx_int(fill_px(to.pos, to.len, kHomeSpan)), q));
        bar_a = fx_round(fx_lerp(fx_int(bar_a), fx_int(line_on(to.now) ? 256 : 0), q));
    }
    bool seen = bar_a > 0 && !track.intersect(view).empty();
    if (Op* o = seen ? f.add(OpKind::Fill, (uint16_t)(first + kOpTrack)) : nullptr) {
        o->src = track;
        o->rgb = r.track;
        o->a = bar_a;
        o->clip = view;
    }
    if (Op* o = seen && fill > 0 ? f.add(OpKind::Fill, (uint16_t)(first + kOpFill)) : nullptr) {
        o->src = {track.x0, y, track.x0 + fill * (track.x1 - track.x0) / kHomeSpan, y + h};
        o->rgb = r.key;
        o->a = bar_a;
        o->clip = view;
    }
    if (!hs.now->valid && seen && fill <= 0)
        bar_ops(f, (uint16_t)(first + kOpFill), track, track.intersect(view), live ? bar_time(side, now) : -1,
                false, bar_a);
    Rect art = at(square(hero_art().x0, hero_art().y0, hp.hero));
    if (hs.now->phone && !hs.now->phone_key)
        square_ops(f, (uint16_t)(first + kOpHeroCell), (uint16_t)(first + kOpHeroName), art, side, view,
                   (hp.hero - kHeroSide) / 2);
    else if (!art.intersect(view).empty() && !flown(side, art))
        cell_ops(f, (uint16_t)(first + kOpHeroCell), hs.cell, art, view, 256);
    if (int a = art.intersect(view).empty() || flown(side, art) ? 0 : hs.held ? home_hold_.veil : veil(now))
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpHeroVeil))) {
            o->src = veil_box(art, a);
            o->rgb = r.dark;
            o->a = kVeilA;
            o->veil = true;
            o->clip = view;
        }
    press_ops(f, first, side, cut, false, now);
    press_ops(f, first, side, cut, true, now);
    home_words(f, first, sd, cut, now);
    auto cover = [&](const RecentPart& p, uint16_t id, bool face) {
        int cy = -px64(sd.scroll) - fold_hs(sd, p.at);
        Rect a = {p.at.x0, p.at.y0 + cy, p.at.x1, p.at.y1 + cy};
        if (pose.d > 0) {
            int x0 = px_of(tok::rail_contentX0), ay = home_place(sd, p.at.y0, hp);
            auto small = [&](int v) { return fx_round(fx_mul(fx_int(v), hp.k)); };
            a = {x0 + small(p.at.x0 - x0), ay, x0 + small(p.at.x1 - x0), ay + small(p.at.y1 - p.at.y0)};
        }
        if (!flown(side, a))
            cover_op(f, id, p, a, hp.k, cut.intersect({kScreen.x0, px_of(tok::rail_statusH), kScreen.x1, kScreen.y1}),
                     face);
    };
    for (bool pin : {true, false}) {
        RecentPart parts[kRecentDraws];
        for (int i = 0, n = recent_parts(pin, now, parts); i < n; i++)
            cover(parts[i], (uint16_t)(first + (pin ? kOpPins : kOpRecent) + i), false);
    }
    int fms = ms_of(tok::rail_answerMs), faces = 0;
    for (bool pin : {true, false}) {
        const RecentMove& mv = pin ? pm_ : rm_;
        if (!mv.face || mv.at < 0)
            continue;
        int64_t ft = std::clamp<int64_t>((mv.frozen >= 0 ? mv.frozen : now) - mv.at, 0, fms);
        int fa = fx_round(fx_mul(fx_int(256), soft(ft, fms)));
        for (int i = 0; i < kRecentCells && fa > 0 && faces < kRecentFaces; i++)
            if (int c = same_pic(mv.from[i], mv.to[i]) ? -1 : cell_of(mv.to[i]); c >= 0)
                cover({mv.to[i], cover_art(pin, i), cell_box(c), kOne, fa}, (uint16_t)(first + kOpHomeFace + faces++),
                      true);
    }
    fold_ops(f, first, side, cut, now);
    if (!live || held_still_ || busy() || rm_.on || pm_.on || rest_at_ < 0 || side != front_ || menu_full(now))
        return;
    int64_t t = now - rest_at_ - ms_of(tok::rail_sweepFirst);
    int every = ms_of(tok::rail_sweepEvery), sms = ms_of(tok::rail_sweepMs), count = 0;
    Rect whole[2 * kRecentCells];
    for (int i = 0; i < 2 * kRecentCells; i++) {
        bool pin = i < kRecentCells;
        Rect a = home_drawn(sd, cover_art(pin, i % kRecentCells));
        if (covers(pin)[(size_t)(i % kRecentCells)].thing != Thing::None && a.y1 - a.y0 == kRecentSide)
            whole[count++] = a;
    }
    if (t < 0 || count == 0 || t % every >= sms)
        return;
    Rect a = whole[(int)(t / every % count)];
    fx q = curve(Curve::Level, fx_div(fx_int((int)(t % every)), fx_int(sms)));
    int sy = a.y0 + kRecentSide - fx_round(fx_mul(fx_int(2 * kRecentSide), q));
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpSweep))) {
        o->src = {a.x0, sy, a.x1, sy + px_of(tok::rail_sweepH)};
        o->rgb = r.light;
        o->a = fx_round(fx_mul(fx_mul(fx_int(256), tok::rail_sweepA), kOne - menu_g(now)));
        o->clip = a;
    }
}

void Style::square_ops(Frame& f, uint16_t cell, uint16_t name, Rect r, int side, Rect view, int dx) const
{
    if (Op* o = f.add(OpKind::Fill, cell)) {
        o->src = r;
        o->rgb = roles_.card;
        o->clip = view;
    }
    if (Op* o = r.intersect(view).empty() ? nullptr : f.add(OpKind::Quad, name)) {
        Rect s = text_slot(0);
        o->layer = (uint16_t)(kStyL0 + side);
        o->version = pl_[pl_of(o->layer)].ver;
        o->stand = pl_[pl_of(o->layer)].stand();
        o->src = s;
        o->xf = Xform::at(fx_int(dx - s.x0), fx_int((r.y0 + r.y1) / 2 - kTextSlotH / 2 - s.y0));
        o->clip = r.intersect(view);
    }
}

int Style::home_rows() const
{
    return kHomeRows - (shown_.home.lists ? 0 : 1) - (shown_.home.books ? 0 : 1) - (shown_.home.radio ? 0 : 1);
}

int Style::home_end() const { return px_of(tok::rail_homeItemsTop) + home_rows() * px_of(tok::rail_homeItemH); }

int Style::home_at(int row) const
{
    if (!shown_.home.lists && row >= kListsRow)
        row++;
    if (!shown_.home.books && row >= kBooksRow)
        row++;
    if (!shown_.home.radio && row >= kRadioRow)
        row++;
    return row;
}

int Style::home_lines(HomeLine* out, int x1) const
{
    int x0 = px_of(tok::rail_contentX0);
    int rows = px_of(tok::rail_homeItemsTop), pitch = px_of(tok::rail_homeItemH);
    int base = px_of(tok::rail_homeLabelBaseline), n = 0;
    for (int i = 0; i < home_rows(); i++)
        out[n++] = {kHomeItems[home_at(i)], kHomeLabel, x0, rows + i * pitch + base, false, false};
    out[n++] = {shown_.home.music.c_str(), kHomeCount, x1, rows + base, true, true};
    return n;
}

Rect Style::home_count(const Side& sd) const
{
    HomeLine ls[kHomeLines];
    const HomeLine& l = ls[home_lines(ls) - 1];
    int w = *l.text ? (fonts_.width64(l.st, l.text) + 63) / 64 : 0;
    return w ? home_drawn(sd, line_box(l.x - w - kPushInk, l.x, l.base, l.st.px, 0)) : Rect{};
}

int Style::home_boxes(Rect* out, int* ink, Rect* rows) const
{
    HomeLine ls[kHomeLines];
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), k = 0;
    for (int i = 0, n = home_lines(ls); i < n; i++) {
        if (!*ls[i].text)
            continue;
        out[k] = line_box(x0, x1, ls[i].base, ls[i].st.px, 0);
        if (ink)
            ink[k] = ls[i].right ? ls[i].x : ls[i].x + (fonts_.width64(ls[i].st, ls[i].text) + 63) / 64;
        if (rows)
            rows[k] = ink_box(x0, x1, ls[i].base, ls[i].st, ls[i].text);
        k++;
    }
    return k;
}

bool Style::label_at(int side, int row, Rect& box, Rect& at) const
{
    const Side& sd = sides_[side];
    if (sd.screen == (int)Screen::Home) {
        HomeLine ls[kHomeLines];
        if (row < 0 || row >= std::min(home_lines(ls), home_rows()))
            return false;
        const HomeLine& l = ls[row];
        int edge = home_edge(sd), dy = home_item(row, edge) - px_of(tok::rail_homeItemsTop) -
                                       row * px_of(tok::rail_homeItemH);
        box = line_box(l.x, l.x + (fonts_.width64(l.st, l.text) + 63) / 64, l.base, l.st.px, 0);
        at = {box.x0, box.y0 + dy, box.x1, box.y1 + dy};
        return home_item(row + 1, edge) >= at.y1;
    }
    bool art = art_list(sd);
    Item it;
    if ((!art && !text_list(sd)) || row < first_row(sd) || row >= rows_shown(sd) || !list_item(sd, row, it) ||
        find_head(sd, row))
        return false;
    Rect s = row_slot(sd, row);
    if (s.empty())
        return false;
    RowFit rf = row_fit(sd, it, it.tracked || !art ? right_w64(it) : 0);
    if (artist_side(sd)) {
        int d = top_of(sd, row) + line_dy(sd, row, 0) - s.y0;
        box = line_box(rf.x, rf.x + (fonts_.width64(rf.title, rf.line.c_str()) + 63) / 64, s.y0 + kFaceBase,
                       rf.title.px, 0);
        at = {box.x0, box.y0 + d, box.x1, box.y1 + d};
        return !rf.line.empty() && at.y1 > list_top(sd) && at.y0 < kScreen.y1;
    }
    int base = art ? s.y0 - kArtSlotDy + px_of(tok::rail_artTitleBaseline)
                   : s.y0 - kTextSlotDy + px_of(tok::rail_textBaseline);
    int dy = row_band(sd, row).y0 - s.y0;
    box = line_box(rf.x, rf.x + (fonts_.width64(rf.title, rf.line.c_str()) + 63) / 64, base, rf.title.px, 0);
    at = {box.x0, box.y0 + dy, box.x1, box.y1 + dy};
    return !rf.line.empty() && at.y1 > list_top(sd) && at.y0 < kScreen.y1;
}

std::string Style::header_fit(const std::string& word, int count64, int x1) const
{
    int x0 = px_of(tok::rail_contentX0);
    return fit(kHeaderWord, word, x1 * 64 - x0 * 64 - (count64 ? count64 + px_of(tok::rail_trackTitleGap) * 64 : 0));
}

std::string Style::header_line(const Side& sd) const
{
    std::string word, count;
    if (!header(sd, word, count))
        return {};
    return header_fit(word, count.empty() ? 0 : fonts_.width64(kHeaderCount, count.c_str()));
}

Rect Style::header_box(const Side& sd) const
{
    std::string line = header_line(sd);
    if (line.empty())
        return {};
    int x0 = px_of(tok::rail_contentX0), x1 = x0 + (fonts_.width64(kHeaderWord, line.c_str()) + 63) / 64;
    return line_box(x0, x1, px_of(tok::rail_headerBaseline), kHeaderWord.px, 0);
}

Rect Style::count_box(const Side& sd) const
{
    std::string word, count;
    if (!header(sd, word, count) || count.empty())
        return {};
    int x1 = px_of(tok::rail_contentX1), x0 = x1 - (fonts_.width64(kHeaderCount, count.c_str()) + 63) / 64;
    return line_box(x0, x1, px_of(tok::rail_headerBaseline), kHeaderCount.px, 0);
}

Rect Style::sum_box(const Side& sd) const
{
    Rect b[kLineRoles];
    bool hero = (Screen)sd.screen == Screen::Playlist || (Screen)sd.screen == Screen::Album;
    int ends[kLineRoles] = {}, n = hero ? page_boxes(sd, b, ends) : 0;
    return n ? Rect{b[n - 1].x0, b[n - 1].y0, ends[n - 1], b[n - 1].y1} : count_box(sd);
}

std::string Style::none_word(const Side& sd) const
{
    std::string word, count;
    if (fed(sd) || list_size(sd) || !header(sd, word, count))
        return {};
    if (!search_side(sd))
        return count.empty() ? count : empty_word((Screen)sd.screen);
    bool lone = sd.find && sd.find->of.size() == 1;
    return find_hits(sd, 0) && !lone ? empty_word(Screen::Search) : std::string();
}

Rect Style::empty_box(const Side& sd) const
{
    if (sign_page(sd)) {
        int y0 = sd.sign && sd.sign->pending ? list_top(sd) : kScreen.y1 - pins(sd) * px_of(tok::rail_textPitch);
        return y0 < kScreen.y1 ? Rect{kScreen.x0, y0, px_of(tok::rail_x0), kScreen.y1} : Rect{};
    }
    std::string empty = none_word(sd);
    if (empty.empty())
        return {};
    bool art = art_list(sd);
    TextStyle none{Weight::StyleRegular, px_of(art ? tok::rail_artSub : tok::rail_textValue)};
    int x0 = px_of(tok::rail_contentX0), x1 = x0 + (fonts_.width64(none, empty.c_str()) + 63) / 64;
    int base = row_top(sd, 0) + px_of(art ? tok::rail_artTitleBaseline : tok::rail_textBaseline);
    return line_box(x0, x1, base, none.px, 0);
}

Rect Style::row_band(const Side& sd, int k) const
{
    int y = top_of(sd, k) + row_dy(sd, k);
    return {kScreen.x0, y, kPortraitW, y + (art_list(sd) && !find_head(sd, k) ? kArtSlotH : kTextSlotH)};
}

Style::RowFit Style::row_fit(const Side& sd, const Item& it, int right64) const
{
    bool art = art_list(sd) && !it.tracked && !it.head, tracked = it.tracked;
    int x1 = edge_of(sd), gap = px_of(queue_list(sd) ? tok::rail_timesGap : tok::rail_trackTitleGap);
    RowFit rf;
    if (queue_list(sd))
        right64 = queue_w64(it);
    rf.title = {Weight::StyleSemiBold,
                px_of(art ? tok::rail_artTitle : tracked ? tok::rail_trackTitle : tok::rail_textTitle)};
    if (!art && (it.line || it.head))
        rf.title = kTextValue;
    rf.sub = {Weight::StyleRegular, px_of(tok::rail_artSub)};
    rf.x = art ? art_side_x(sd) : tracked ? sd.track_x : px_of(tok::rail_contentX0) + (it.under ? kDevIn : 0);
    int w64 = (x1 - rf.x) * 64 - (right64 ? right64 + gap * 64 : 0);
    rf.line = fit(rf.title, it.title, w64);
    if (art)
        rf.sub_line = fit(rf.sub, it.sub, w64);
    return rf;
}

int Style::queue_w64(const Item& it) const
{
    TextStyle times = kNpTimes;
    times.tabular = true;
    return it.time.empty() ? 0 : fonts_.run(times, it.time, Dir::Auto).width64;
}

int Style::right_w64(const Item& it) const
{
    if (it.tracked) {
        TextStyle times{Weight::StyleRegular, px_of(tok::rail_trackTime)};
        times.tabular = true;
        return fonts_.run(times, it.time, Dir::Auto).width64;
    }
    return it.value.empty() ? 0 : fonts_.width64(kTextValue, it.value.c_str());
}

int Style::row_right(const Side& sd, int row) const
{
    uint32_t ver = pl_[pl_of((uint16_t)(kStyL0 + (int)(&sd - sides_)))].ver;
    if (sd.right_ver != ver) {
        sd.right_ver = sd.text_ver = ver;
        std::fill(sd.right_w, sd.right_w + kTextSlots, -1);
        std::fill(sd.name_x, sd.name_x + kTextSlots, -1);
    }
    int& w = sd.right_w[row % kTextSlots];
    Item it;
    if (w < 0)
        w = list_item(sd, row, it) ? ((queue_list(sd) ? queue_w64(it) : right_w64(it)) + 63) / 64 : 0;
    return w;
}

std::string Style::value_fit(const Side& sd, const std::string& title, const std::string& value, size_t keep) const
{
    TextStyle st{Weight::StyleSemiBold, px_of(tok::rail_textTitle)};
    int room = edge_of(sd) - px_of(tok::rail_contentX0) - px_of(tok::rail_trackTitleGap);
    std::string out = fit(kTextValue, value, std::max(room * 64 - fonts_.width64(st, title.c_str()), 0));
    if (!keep || out == value)
        return out;
    std::string kept = value.substr(0, keep);
    return fonts_.width64(kTextValue, out.c_str()) < fonts_.width64(kTextValue, kept.c_str()) ? kept : out;
}

std::shared_ptr<const View> Style::view_snap(const View& v) const
{
    std::shared_ptr<View> s = std::make_shared<View>(v);
    if (v.pick)
        return s;
    for (size_t i = 0; i < s->sets.size(); i++) {
        SetRow& r = s->sets[i];
        if (r.pos < 0)
            continue;
        if (vptr_ && i < vptr_->sets.size() && vptr_->sets[i].key == r.key && vptr_->sets[i].svc == r.svc)
            r.base = vptr_->sets[i].base;
        set_base(r);
    }
    int room64 = (px_of(tok::rail_contentX1) - px_of(tok::rail_contentX0)) * 64;
    int gap64 = px_of(tok::rail_trackTitleGap) * 64;
    auto put = [&](std::string t, int w64, int item, bool wrap, size_t most = SIZE_MAX) {
        std::vector<std::string> parts;
        if (wrap)
            parts = wrap_lines(fonts_, kTextValue, t, w64, most);
        if (parts.empty())
            parts.push_back(std::move(t));
        for (std::string& p : parts) {
            s->parts.push_back(std::move(p));
            s->part_item.push_back(item);
        }
    };
    auto space = [&] {
        s->parts.emplace_back();
        s->part_item.push_back(-1);
    };
    if ((v.fields && !v.field_row) || v.kb)
        space();
    for (int k = 0; !v.code.empty() && k < kCodeRows; k++)
        space();
    bool noted = v.notes.empty();
    auto notes = [&] {
        if (std::exchange(noted, true))
            return;
        for (size_t k = 0; k < v.notes.size(); k++) {
            if (k < v.note_gaps.size() && v.note_gaps[k]) {
                s->parts.emplace_back();
                s->part_item.push_back(-1);
            }
            if (!v.notes[k].empty())
                put(v.notes[k], room64, -1, true);
        }
    };
    for (int i = v.fields; i < (int)v.words.size(); i++) {
        size_t u = (size_t)i;
        if (i >= v.lead)
            notes();
        std::string t = text_shown(v.words[u], u < v.given.size() && v.given[u]);
        bool fact = u < v.sets.size() && v.sets[u].fact;
        if (i < v.lead || (u < v.lines.size() && v.lines[u] && !fact)) {
            std::string val = view_value(v, i);
            int w64 = val.empty() ? 0 : fonts_.width64(kTextValue, val.c_str());
            TextStyle st{Weight::StyleSemiBold, px_of(tok::rail_textTitle)};
            if (v.facts && w64 > room64 - fonts_.width64(st, t.c_str()) - gap64) {
                s->values[u].clear();
                put(std::move(t), room64, i, true);
                s->tight.resize(s->parts.size());
                put(std::move(val), room64, -1, true, kFactLines);
                s->tight.resize(s->parts.size(), true);
                continue;
            }
            put(std::move(t), room64 - (val.empty() ? 0 : fonts_.width64(kTextValue, val.c_str()) + gap64), i, true);
        } else {
            put(std::move(t), room64, i, false);
        }
        if (v.field_row && i == v.fields)
            space();
        for (size_t at = 0; i < v.lead && u < v.subs.size() && at < v.subs[u].size();) {
            size_t e = std::min(v.subs[u].find('\n', at), v.subs[u].size());
            std::string line = v.subs[u].substr(at, e - at);
            if (!line.empty())
                put(v.sub_given ? line : cased(line), room64, -1, true);
            at = e + 1;
        }
    }
    notes();
    if (v.ask >= 0 && !v.notes.empty())
        s->pin = std::max(0, (int)v.words.size() - std::max(v.lead, 0));
    bool heads = std::any_of(v.sets.begin(), v.sets.end(), [](const SetRow& r) { return r.key == kRowHead; });
    auto tight = [&](size_t r) { return r < s->tight.size() && s->tight[r]; };
    s->tops.clear();
    for (size_t r = 0, y = 0; (heads || !s->tight.empty()) && r <= s->parts.size(); r++) {
        s->tops.push_back((int)y);
        if (tight(r) || tight(r + 1)) {
            y += (size_t)(tight(r) && tight(r + 1) ? kFactLine : kFactRowH);
            continue;
        }
        int i = r < s->parts.size() ? s->part_item[r] : -1;
        bool first = i >= 0 && (!r || s->part_item[r - 1] != i);
        bool head = first && (size_t)i < v.sets.size() && v.sets[(size_t)i].key == kRowHead;
        y += (size_t)(head ? kSetHeadH : px_of(tok::rail_textPitch));
    }
    return s;
}

int Style::row_ink(const Side& sd, int row, bool band) const
{
    int& x = sd.ink_x[row & 1];
    bool& right = sd.ink_right[row & 1];
    if (std::exchange(sd.ink_row[row & 1], row) != row) {
        Item it;
        right = false;
        if (!list_item(sd, row, it)) {
            x = px_of(tok::rail_contentX0);
        } else {
            bool art = art_list(sd) && !it.tracked && !it.head;
            right = queue_list(sd) || (!art && (!it.time.empty() || !it.value.empty()));
            RowFit rf = row_fit(sd, it, art ? 0 : right_w64(it));
            int w64 =
                std::max(fonts_.width64(rf.title, rf.line.c_str()), fonts_.width64(rf.sub, rf.sub_line.c_str()));
            x = rf.x + (w64 + 63) / 64;
            if (!it.pair.empty())
                x = kMenuNoX + (fonts_.width64(rf.title, it.pair.c_str()) + 63) / 64;
        }
    }
    return right && !band ? edge_of(sd) : x;
}

void Style::line_hold(int64_t now)
{
    if (!running() || line_span_ < 0 || line_fade_ >= 0 ||
        !runs(line_at_, now, ms_of(tok::rail_answerMs) + ms_of(tok::rail_answerMs)))
        return;
    const board::KeySpan& s = board::kKeySpans[(size_t)line_span_];
    bool own = move_.at - line_at_ >= ms_of(tok::rail_answerMs);
    if (!own && line_left(s, true) < px_of(tok::rail_x0))
        return;
    line_fade_ = std::max(move_.at, line_at_);
    line_left_ = line_left(s, false);
    line_own_ = own;
}

int Style::held_left() const
{
    if (running() && move_.at <= line_fade_)
        return line_left_;
    return std::max(line_left(board::kKeySpans[(size_t)line_span_], true), line_left_);
}

int Style::line_set(int side, bool band, Rect* b, int* ink, bool* arts, int n, int cap) const
{
    {
        const Side& sd = sides_[side];
        Rect t[kSetBoxes], tr[kSetBoxes];
        int e[kSetBoxes] = {}, row = -1;
        auto add = [&](int k) {
            for (int i = 0; i < k && n < cap; i++, n++) {
                b[n] = band ? tr[i] : t[i];
                ink[n] = e[i];
                arts[n] = false;
            }
        };
        auto art = [&](Rect a) {
            t[0] = tr[0] = a;
            e[0] = a.x1;
            int at = n;
            add(1);
            if (n > at)
                arts[at] = true;
        };
        bool np = sd.screen == (int)Screen::Np, home = sd.screen == (int)Screen::Home;
        bool page = hero_side(sd);
        if (lyric_side(sd)) {
            LyrAt at[kLyrSeen];
            add(track_boxes(slots_[line_slot_], false, t, row, e, tr, nullptr));
            if (tm_.at >= 0)
                add(track_boxes(slots_[tm_.to], false, t, row, e, tr, nullptr));
            art(hero_art());
            int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1);
            if (!band) {
                t[0] = tr[0] = {x0, hero_art().y1, x1, kScreen.y1};
                e[0] = 2 * x1 - px_of(tok::rail_x0);
                add(1);
                return n;
            }
            for (int i = 0, m = lyric_seen(frame_now_, at, kLyrSeen); i < m; i++) {
                t[0] = tr[0] = {x0, lyric_top(at[i]), x1, at[i].y + kTRowH};
                e[0] = x1;
                add(1);
            }
            return n;
        }
        int start = n;
        if (np || home) {
            int* fit = np && band ? e : nullptr;
            add(track_boxes(slots_[home ? hero_src().slot : line_slot_], np, t, row, e, tr, fit));
            if (tm_.at >= 0)
                add(track_boxes(slots_[tm_.to], np, t, row, e, tr, fit));
            art(np ? np_art() : hero_art());
        }
        if (int dy = np ? fold_dy(side, -1, frame_now_) : 0)
            for (int k = start; k < n; k++)
                b[k] = Rect{b[k].x0, b[k].y0 + dy, b[k].x1, b[k].y1 + dy}.intersect(
                    {kScreen.x0, px_of(tok::rail_statusH), kScreen.x1, kScreen.y1});
        if (home) {
            add(home_boxes(t, e, tr));
            for (int k = start; k < n; k++)
                b[k] = home_drawn(sd, b[k]);
            for (int i = 0; i < kHomeWords; i++) {
                WordBand wb;
                if (!home_words_ || !word_band(sd, i, frame_now_, wb))
                    continue;
                int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1);
                int base = wb.top + px_of(tok::rail_recentLabelDrop);
                t[0] = word_drawn(wb, line_box(x0, x1, base, kRecentLabel.px, 0));
                tr[0] = word_drawn(wb, ink_box(x0, x1, base, kRecentLabel, kHomeWord[i]));
                e[0] = x0 + (fonts_.width64(kRecentLabel, kHomeWord[i]) + 63) / 64;
                add(1);
            }
            for (bool pin : {true, false}) {
                RecentPart parts[kRecentDraws];
                for (int i = 0, count = recent_parts(pin, frame_now_, parts); i < count; i++)
                    art(part_rect(sd, parts[i]));
            }
        }
        if (search_side(sd)) {
            t[0] = tr[0] = find_ink(sd);
            e[0] = t[0].x1;
            add(1);
        }
        if (page) {
            add(page_boxes(sd, t, e, tr));
            art(hero_art());
        }
        if (face_side(sd)) {
            int at = n, dy = face_dy(sd);
            add(page_boxes(sd, t, e, tr));
            for (int k = at; k < n; k++)
                b[k] = {b[k].x0, b[k].y0 + dy, b[k].x1, b[k].y1 + dy};
            art(face_box(sd));
        }
        if (fed(sd) && sd.page == shared_.page)
            for (int i = 0, x1 = px_of(tok::rail_contentX1); i < shared_.n; i++) {
                t[0] = shared_.band[i];
                tr[0] = shared_.ink[i];
                e[0] = band || shared_.value[i].empty() ? std::min(shared_.ink[i].x1, x1) : x1;
                add(1);
            }
        if (cols_side(sd)) {
            int dy = col_scroll(sd, frame_now_), x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1);
            t[0] = tr[0] = {x0, (curve_.on ? kCurveTop : px_of(tok::rail_eqY0)) - dy, x1, cols_foot() - dy};
            e[0] = band ? x0 : x1;
            add(1);
        }
        if (sign_page(sd) && sd.sign) {
            t[0] = tr[0] = sign_card(sd);
            e[0] = t[0].x1;
            add(sd.sign->code ? 1 : 0);
            const std::vector<std::string>& steps = sign_steps(sd);
            for (size_t i = 0; i < steps.size(); i++) {
                int x0 = px_of(tok::rail_contentX0), base = sign_base((int)i);
                t[0] = tr[0] = line_box(x0, px_of(tok::rail_contentX1), base, kSignStep.px,
                                        px_of(tok::rail_homeSubLine));
                e[0] = x0 + (fonts_.width64(kSignStep, steps[i].c_str()) + 63) / 64;
                add(1);
            }
        }
        for (int i = 0; fold_side(side) && i < fold_.v.n; i++) {
            int x = ctl_at(side, verb_slot(i), frame_now_);
            t[0] = tr[0] = Rect{x, kScreen.y0, x + kCtlSide, kScreen.y1}.intersect(fold_row(i, frame_now_));
            e[0] = x + kCtlSide;
            add(1);
        }
        if (!art_list(sd) && !text_list(sd))
            return n;
        if (pick_side(sd)) {
            for (int i = first_row(sd) * kPickAcross; i < std::min(pick_count(sd), rows_shown(sd) * kPickAcross); i++)
                art(pick_rect(sd, i));
            return n;
        }
        for (int k = first_row(sd); k < rows_shown(sd); k++) {
            t[0] = tr[0] = row_band(sd, k);
            e[0] = row_ink(sd, k, band);
            add(1);
            if (int fy = fold_dy(side, k, frame_now_)) {
                t[0].y0 = tr[0].y0 += fy;
                t[0].y1 = tr[0].y1 += fy;
                add(1);
            }
            if (cover_row(sd, k))
                art(row_art(sd, k));
        }
        for (int i = 0; dev_side(sd) && i < (int)devs_.size(); i++)
            if (Rect c = dev_box(sd, i, frame_now_).intersect({kScreen.x0, list_top(sd), kScreen.x1, kScreen.y1});
                !c.empty())
                art(c);
        for (int k = 0; dev_side(sd) && k < kDevSubs; k++)
            if (Rect c = dev_sub_box(sd, k, frame_now_).intersect({kScreen.x0, list_top(sd), kScreen.x1, kScreen.y1});
                !c.empty())
                art(c);
        if (heard_side(sd)) {
            int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), top = heard_top(sd);
            int base = top - heard_dy(sd, kOne) + px_of(tok::rail_recentLabelDrop);
            Rect in{kScreen.x0, list_top(sd), kScreen.x1, kScreen.y1};
            t[0] = line_box(x0, x1, base, kRecentLabel.px, 0).intersect(in);
            tr[0] = ink_box(x0, x1, base, kRecentLabel, kHomeWord[kHomePlayed]).intersect(in);
            e[0] = x0 + (fonts_.width64(kRecentLabel, kHomeWord[kHomePlayed]) + 63) / 64;
            add(t[0].empty() ? 0 : 1);
            for (int i = 0, m = heard_count(heard_); i < m; i++)
                if (Rect c = heard_drawn(sd, i); !c.empty())
                    art(c);
        }
    }
    return n;
}

int Style::line_left(const board::KeySpan& s, bool both, int h, bool band) const
{
    if (lk_.on)
        return px_of(tok::rail_contentX0);
    Rect b[kLineBoxes];
    int ink[kLineBoxes] = {};
    bool arts[kLineBoxes] = {};
    int n = line_set(front_, band, b, ink, arts, 0, kLineBoxes);
    if (both && running() && !wipes())
        n = line_set(1 - front_, band, b, ink, arts, n, kLineBoxes);
    int x0 = px_of(tok::rail_contentX0), left = x0, g = px_of(tok::rail_x0) - px_of(tok::rail_contentX1);
    int y0 = key_mid({s.top, s.bottom}) - h / 2;
    bool text = false;
    for (int i = 0; i < n; i++)
        if (y0 + h > b[i].y0 && y0 < b[i].y1) {
            left = std::max(left, ink[i] + g);
            text = text || !arts[i];
        }
    return text ? left : x0;
}

bool Style::line_pose(int64_t now, int& left, int& a) const
{
    int rx0 = open_left(now), lms = ms_of(tok::rail_answerMs), lfade = ms_of(tok::rail_answerMs);
    int kin = ms_of(tok::rail_answerMs);
    bool held = line_span_ >= 0 && line_at_ >= 0 && key_down_[(size_t)line_span_] && line_fade_ < 0;
    if (line_span_ < 0 || (!held && !runs(line_at_, now, lms + lfade)))
        return false;
    const board::KeySpan& s = board::kKeySpans[(size_t)line_span_];
    int64_t t = now - line_at_;
    if (held)
        t = std::min<int64_t>(t, lms);
    int end = 0, fade = 256;
    if (line_fade_ < 0) {
        end = line_left(s, true);
    } else {
        int vms = ms_of(tok::rail_answerMs);
        int64_t mt = std::clamp<int64_t>(now - line_fade_, 0, vms);
        if (!line_own_)
            fade = fx_round(fx_mul(fx_int(256), kOne - curve(Curve::Soft, fx_div(fx_int((int)mt), fx_int(vms)))));
        end = held_left();
    }
    fx q = curve(Curve::Sweep, fx_div(fx_int((int)t), fx_int(lms)));
    left = rx0 - fx_round(fx_mul(fx_int(std::max(rx0 - end, 0)), q));
    a = (t < lms ? 256 : fx_round(fx_mul(fx_int(256), kOne - soft(t - lms, lfade)))) * fade / 256;
    if (runs(line_rise_, now, kin))
        a = fx_round(fx_lerp(fx_int(line_rise_a_), fx_int(256), soft(now - line_rise_, kin))) * fade / 256;
    return true;
}

bool Style::seek_hides(int top, int bottom, int64_t now) const
{
    if (sb_.span < 0 || (sb_.out >= 0 && (sb_.pause >= 0 ? sb_.pause : now) - sb_.out >= band_out_ms()))
        return false;
    const board::KeySpan& s = board::kKeySpans[(size_t)sb_.span];
    int y0 = s.top, y1 = s.bottom;
    if (sb_.out < 0 && sb_.move && sb_.from >= 0 && runs(sb_.at, now, ms_of(tok::rail_answerMs))) {
        const board::KeySpan& f = board::kKeySpans[(size_t)sb_.from];
        y0 = std::min(y0, f.top);
        y1 = std::max(y1, f.bottom);
    }
    return top < y1 && bottom > y0;
}

int Style::edge_y(const BandEdge& e, int64_t t, int ms)
{
    if (e.t1 > 0 && t < e.t1) {
        fx s = curve(Curve::Soft, e.xj);
        fx p = curve(Curve::Soft, fx_mul(e.xj, fx_div(fx_int((int)std::max<int64_t>(t, 0)), fx_int(e.t1))));
        return e.y0 + (s > 0 ? fx_round(fx_mul(fx_int(e.d1), fx_div(p, s))) : 0);
    }
    int t2 = e.t2 > 0 ? e.t2 : ms;
    fx q = curve(e.sweep ? Curve::Sweep : Curve::Soft,
                 fx_div(fx_int((int)std::clamp<int64_t>(t - e.t1, 0, t2)), fx_int(t2)));
    return e.y0 + e.d1 + fx_round(fx_mul(fx_int(e.d2), q));
}

int Style::band_left(int64_t now) const
{
    if (sb_.lat < 0 || sb_.lms <= 0)
        return sb_.l1;
    int64_t t = (sb_.pause >= 0 ? sb_.pause : now) - sb_.lat;
    if (sb_.out >= 0)
        return edge_y(sb_.lp, t, sb_.lms);
    return fx_round(fx_lerp(fx_int(sb_.l0), fx_int(sb_.l1), soft(std::clamp<int64_t>(t, 0, sb_.lms), sb_.lms)));
}

int Style::part_left(const BandPart& p, int64_t now) const
{
    int64_t t = (sb_.pause >= 0 ? sb_.pause : now) - (sb_.out >= 0 ? sb_.lat : sb_.pat);
    return edge_y(p.e, t, p.e.t2);
}

void Style::band_ease(int to, int ms, int64_t now)
{
    sb_.l0 = band_left(now);
    sb_.l1 = to;
    sb_.lat = now;
    sb_.lms = ms;
}

int Style::band_target(int64_t now) const
{
    const board::KeySpan& s = board::kKeySpans[(size_t)sb_.span];
    if (sb_.out >= 0)
        return line_left(s, true);
    int y0 = s.top, y1 = s.bottom;
    if (sb_.move && sb_.from >= 0 && runs(sb_.at, now, ms_of(tok::rail_answerMs))) {
        const board::KeySpan& f = board::kKeySpans[(size_t)sb_.from];
        y0 = std::min(y0, f.top);
        y1 = std::max(y1, f.bottom);
    }
    return line_left({s.key, y0, y1}, true, y1 - y0, true);
}

void Style::band_join(BandEdge& e, int d1, int tc, int ms)
{
    bool up = e.d2 < 0;
    int total = std::abs(e.d2);
    if (tc <= 0 || total < 2)
        return;
    d1 = std::clamp(d1, 1, total - 1);
    int d2 = total - d1;
    auto ratio = [](double x) {
        fx p = (fx)std::lround(x * kOne);
        double s = curve(Curve::Soft, p) / (double)kOne, k = soft_slope(p) / (double)kOne;
        return s > 0 ? k * x / s : 1.0;
    };
    double start = soft_slope(0) / (double)kOne, r = start * d2 / d1 * tc / ms, xm = 0, fm = 0;
    for (int i = 1; i <= 128; i++)
        if (double v = ratio(i / 128.0); v > fm) {
            fm = v;
            xm = i / 128.0;
        }
    double xj = xm;
    if (r <= fm) {
        double lo = xm, hi = 1;
        for (int i = 0; i < 24; i++) {
            double mid = (lo + hi) / 2;
            if (ratio(mid) > r)
                lo = mid;
            else
                hi = mid;
        }
        xj = (lo + hi) / 2;
    } else {
        e.t2 = std::max(ms, (int)std::lround(start * d2 * tc / (d1 * fm)));
    }
    e.t1 = tc;
    e.xj = (fx)std::lround(xj * kOne);
    e.d1 = up ? -d1 : d1;
    e.d2 = up ? -d2 : d2;
}

Style::BandEdge Style::band_path(int from, int need, int tc, int to, int ms)
{
    BandEdge e{from, 0, to - from, 0, ms, kOne, false};
    if (tc <= 0 || to >= from)
        return e;
    if (need < from)
        band_join(e, from - need, tc, ms);
    if (e.t1 <= 0 || e.t2 > ms)
        e = BandEdge{from, 0, to - from, tc, ms, kOne, true};
    return e;
}

int Style::band_out_ms() const
{
    int ms = std::max(ms_of(tok::rail_panelMs), sb_.lp.t1 + sb_.lp.t2);
    for (int j = 0; j < sb_.parts; j++)
        ms = std::max(ms, sb_.part[j].e.t1 + sb_.part[j].e.t2);
    return sb_.out >= 0 ? ms + (int)(sb_.lat - sb_.out) : ms;
}

void Style::band_out(int to, int64_t now)
{
    int out = ms_of(tok::rail_panelMs), from = band_left(now), xs[kSeekParts] = {};
    int64_t t0 = now - sb_.out;
    auto leaves = [&](int y0, int y1) {
        auto meets = [&](int64_t t) { return edge_y(sb_.top, t, out) < y1 && edge_y(sb_.bottom, t, out) > y0; };
        if (!meets(t0) || meets(out))
            return 0;
        int64_t lo = t0, hi = out;
        while (lo < hi) {
            int64_t mid = (lo + hi) / 2;
            if (meets(mid))
                lo = mid + 1;
            else
                hi = mid;
        }
        return (int)(lo - t0);
    };
    for (int j = 0; j < sb_.parts; j++)
        xs[j] = part_left(sb_.part[j], now);
    sb_.l1 = to;
    sb_.lat = now;
    sb_.lms = out;
    sb_.lp = BandEdge{from, 0, to - from, 0, out, kOne, false};
    for (int j = 0; j < sb_.parts; j++) {
        BandPart& p = sb_.part[j];
        int x = std::min(p.x, xs[j]);
        int clear = 0;
        for (int i = 0; i < sb_.rows; i++)
            clear = std::max(clear, sb_.row[i].x > to ? leaves(sb_.row[i].y0, sb_.row[i].y1) : 0);
        p.e = band_path(xs[j], x, clear, to, out);
        log_info("funeos: style band out at %lld row %d %d from %d to %d meets %d at %d ms, span 2 %d px %d ms\n",
                 (long long)now, p.y0, p.y1, xs[j], to, xs[j] + p.e.d1, p.e.t1, std::abs(p.e.d2), p.e.t2);
    }
}

void Style::band_in(int span, int top, int bottom, int left, int alpha, int64_t now)
{
    const board::KeySpan& s = board::kKeySpans[(size_t)span];
    int in = ms_of(tok::rail_panelMs), tmove = ms_of(tok::rail_answerMs), n = sb_.parts, xs[kSeekParts] = {};
    BandPart was[kSeekParts];
    bool keep = span == sb_.span && n > 0;
    for (int j = 0; j < n; j++) {
        was[j] = sb_.part[j];
        xs[j] = part_left(was[j], now);
    }
    sb_.span = span;
    sb_.at = sb_.pat = now;
    sb_.out = sb_.pause = sb_.ease = -1;
    sb_.a0 = alpha;
    sb_.drawn = left;
    sb_.l0 = left;
    sb_.lat = now;
    sb_.lms = in;
    sb_.l1 = band_target(now);
    if (!keep)
        band_parts(was, xs, n, top, bottom, left, now);
    for (int j = 0; keep && j < n; j++)
        sb_.part[j].e = BandEdge{xs[j], 0, sb_.part[j].x - xs[j], 0, in, kOne, false};
    for (int j = 0; j < sb_.parts; j++)
        sb_.part[j].end = -1;
    int y0 = s.top, y1 = s.bottom, ms = sb_.move ? tmove : in;
    bool up = y0 < top;
    sb_.top = BandEdge{top, 0, y0 - top, 0, ms, kOne, sb_.move && !up};
    sb_.bottom = BandEdge{bottom, 0, y1 - bottom, 0, ms, kOne, sb_.move && up};
    log_info("funeos: style band in at %lld span %d from %d %d %d to %d %d %d in %d ms, %d rows\n", (long long)now,
             span, left, top, bottom, sb_.l1, y0, y1, ms, sb_.parts);
}

void Style::band_parts(const BandPart* was, const int* xs, int n, int top, int bottom, int left, int64_t now)
{
    sb_.page = running() ? move_.at : -1;
    sb_.track = tm_.at;
    sb_.side = front_;
    sb_.both = sb_.move && sb_.from >= 0 && runs(sb_.at, now, ms_of(tok::rail_answerMs));
    const board::KeySpan& s = board::kKeySpans[(size_t)sb_.span];
    int y0 = s.top, y1 = s.bottom, k = 0, in = ms_of(tok::rail_panelMs);
    int g = px_of(tok::rail_x0) - px_of(tok::rail_contentX1);
    BandPart* ps = sb_.part;
    if (sb_.both) {
        const board::KeySpan& f = board::kKeySpans[(size_t)sb_.from];
        y0 = std::min(y0, f.top);
        y1 = std::max(y1, f.bottom);
    }
    Rect b[kLineBoxes];
    int ink[kLineBoxes] = {};
    bool arts[kLineBoxes] = {};
    int count = line_set(front_, true, b, ink, arts, 0, kLineBoxes);
    if (running() && !wipes())
        count = line_set(1 - front_, true, b, ink, arts, count, kLineBoxes);
    for (int i = 0; i < count; i++) {
        if (arts[i] || b[i].y0 >= y1 || b[i].y1 <= y0)
            continue;
        int m = 0;
        while (m < k && (b[i].y0 >= ps[m].y1 || b[i].y1 <= ps[m].y0))
            m++;
        if (m == k) {
            while (m > 0 && ps[m - 1].y0 > b[i].y0)
                m--;
            if (k < kSeekParts) {
                std::copy_backward(ps + m, ps + k, ps + k + 1);
                ps[m] = BandPart{b[i].y0, b[i].y1, ink[i] + g};
                k++;
                continue;
            }
            m = std::max(m - 1, 0);
        }
        ps[m].y0 = std::min(ps[m].y0, b[i].y0);
        ps[m].y1 = std::max(ps[m].y1, b[i].y1);
        ps[m].x = std::max(ps[m].x, ink[i] + g);
        while (m + 1 < k && ps[m + 1].y0 < ps[m].y1) {
            ps[m].y1 = std::max(ps[m].y1, ps[m + 1].y1);
            ps[m].x = std::max(ps[m].x, ps[m + 1].x);
            std::copy(ps + m + 2, ps + k, ps + m + 1);
            k--;
        }
    }
    if (k == 0)
        ps[k++] = BandPart{y0, y1, px_of(tok::rail_contentX0)};
    sb_.rows = k;
    std::copy(ps, ps + k, sb_.row);
    BandPart one{ps[0].y0, ps[k - 1].y1, 0};
    for (int j = 0; j < k; j++)
        one.x = std::max(one.x, ps[j].x);
    one.x = std::min(one.x, px_of(tok::rail_x0) - px_of(tok::rail_textPitch));
    ps[0] = one;
    sb_.parts = k = 1;
    for (int j = 0; j < k; j++) {
        BandPart& p = ps[j];
        int c = (p.y0 + p.y1) / 2, i = 0, next = j + 1 < k ? ps[j + 1].y0 : 2 * kScreen.y1 - p.y1;
        p.cut = (p.y1 + next) / 2;
        if (n > 0 && p.y0 < bottom && next >= bottom)
            p.cut = std::max(p.cut, bottom);
        if (n > 0 && p.y1 <= top && j + 1 < k && ps[j + 1].y1 > top)
            p.cut = std::min(p.cut, top);
        while (i + 1 < n && was[i].cut <= c)
            i++;
        bool off = n > 0 && (p.y1 <= top || p.y0 >= bottom);
        int from = off ? p.x : n > 0 ? xs[i] : left;
        p.f0 = n > 0 ? was[i].f0 : sb_.fl0;
        p.f1 = n > 0 ? was[i].f1 : sb_.fx0;
        p.end = n > 0 && !off ? was[i].end : -1;
        p.e = BandEdge{from, 0, sb_.out < 0 ? p.x - from : 0, 0, in, kOne, false};
    }
}

bool Style::band_read(int64_t now)
{
    bool over = sb_.both && !runs(sb_.at, now, ms_of(tok::rail_answerMs));
    if (!over && sb_.page == (running() ? move_.at : -1) && sb_.track == tm_.at && sb_.side == front_)
        return false;
    BandPart was[kSeekParts];
    int xs[kSeekParts] = {}, n = sb_.parts, left = band_left(now);
    int64_t t = (sb_.pause >= 0 ? sb_.pause : now) - (sb_.out >= 0 ? sb_.out : sb_.at);
    for (int j = 0; j < n; j++) {
        was[j] = sb_.part[j];
        xs[j] = part_left(was[j], now);
    }
    band_parts(was, xs, n, edge_y(sb_.top, t, sb_.top.t2), edge_y(sb_.bottom, t, sb_.bottom.t2), left, now);
    sb_.pat = now;
    seq_++;
    log_info("funeos: style band read at %lld, %d slices to %d\n", (long long)now, n, sb_.parts);
    return true;
}

int Style::seek_parts(int64_t now, const Rect& band, Rect* parts, Rect* fills) const
{
    int in = ms_of(tok::rail_panelMs), rx0 = band.x1;
    int64_t t = now - sb_.at, len = std::max<int64_t>(sb_.len, 0), pos = std::clamp<int64_t>(sb_.pos, 0, len);
    bool back = sb_.key == board::kKeyPrev;
    fx q = soft(std::min<int64_t>(t, in), in);
    auto lerp = [](int from, int to, fx k) { return fx_round(fx_lerp(fx_int(from), fx_int(to), k)); };
    for (int j = 0; j < sb_.parts; j++) {
        const BandPart& p = sb_.part[j];
        int y0 = j == 0 ? band.y0 : std::max(band.y0, sb_.part[j - 1].cut);
        int y1 = j == sb_.parts - 1 ? band.y1 : std::min(band.y1, p.cut);
        int x0 = std::min(part_left(p, now), rx0), f0 = std::max(p.f0, x0), f1 = p.f1;
        if (sb_.out < 0) {
            int base = std::min(back ? std::max(x0, p.x) : std::min(x0, p.x), rx0);
            f1 = base + fill_px(pos, len, rx0 - base);
            if (sb_.fx0 >= 0)
                f1 = lerp(p.f1, f1, q);
            if (runs(sb_.ease, now, in))
                f1 = lerp(p.f1, f1, soft(now - sb_.ease, in));
            else if (p.end >= 0 && (sb_.fx0 < 0 || t >= in))
                f1 = back ? std::min(f1, p.end) : std::max(f1, p.end);
            f0 = sb_.fx0 >= 0 ? std::max(lerp(p.f0, x0, q), x0) : x0;
        }
        parts[j] = {x0, y0, rx0, y1};
        f1 = std::min(f1, rx0);
        fills[j] = {std::min(f0, f1), y0, f1, y1};
    }
    return sb_.parts;
}

bool Style::seek_pose(int64_t now, Rect& band, int& a, Rect& fill, int& fa) const
{
    if (sb_.span < 0)
        return false;
    int rx0 = px_of(tok::rail_x0), in = ms_of(tok::rail_panelMs), out = ms_of(tok::rail_panelMs);
    int lfade = ms_of(tok::rail_answerMs), vms = ms_of(tok::rail_answerMs);
    auto lerp = [](int from, int to, fx q) { return fx_round(fx_lerp(fx_int(from), fx_int(to), q)); };
    bool gone = sb_.gone >= 0;
    int top = 0, bottom = 0, left = gone ? sb_.hold : band_left(now);
    if (sb_.out < 0) {
        int64_t t = now - sb_.at;
        int ms = sb_.move ? ms_of(tok::rail_answerMs) : in;
        top = edge_y(sb_.top, t, ms);
        bottom = edge_y(sb_.bottom, t, ms);
        fx q = soft(std::min<int64_t>(t, in), in);
        a = lerp(sb_.a0, 256, q);
        fa = lerp(sb_.fa0, 256, q);
        bool back = sb_.key == board::kKeyPrev;
        int base = sb_.fa0 > 0 ? left : back ? std::max(left, sb_.l1) : std::min(left, sb_.l1);
        int end = base + fill_px(std::clamp<int64_t>(sb_.pos, 0, std::max<int64_t>(sb_.len, 0)), sb_.len, rx0 - base);
        if (sb_.fx0 >= 0)
            end = lerp(sb_.fx0, end, q);
        if (runs(sb_.ease, now, in))
            end = lerp(sb_.ex0, end, soft(now - sb_.ease, in));
        else if (sb_.end >= 0 && (sb_.fx0 < 0 || t >= in))
            end = back ? std::min(end, sb_.end) : std::max(end, sb_.end);
        int x1 = std::min(end, rx0), x0 = sb_.fl0 >= 0 ? std::max(lerp(sb_.fl0, left, q), left) : left;
        fill = x1 > x0 ? Rect{x0, top, x1, bottom} : Rect{x1, top, x1, bottom};
    } else {
        int64_t t = (sb_.pause >= 0 ? sb_.pause : now) - sb_.out;
        int end = band_out_ms(), x0 = std::max(sb_.fl0, left);
        if (t >= end + lfade)
            return false;
        top = edge_y(sb_.top, t, out);
        bottom = edge_y(sb_.bottom, t, out);
        a = t < end ? sb_.a0 : fx_round(fx_mul(fx_int(sb_.a0), kOne - soft(t - end, lfade)));
        fa = t < out ? lerp(sb_.fa0, 0, soft(t, out)) : 0;
        fill = Rect{x0, top, std::max(x0, std::min(sb_.fx0, rx0)), bottom};
    }
    band = {left, top, rx0, bottom};
    if (gone) {
        fx g = kOne - soft(std::min<int64_t>(now - sb_.gone, vms), vms);
        a = fx_round(fx_mul(fx_int(a), g));
        fa = fx_round(fx_mul(fx_int(fa), g));
    }
    return true;
}

int Style::seek_step(int64_t now)
{
    int fed = quiet(now) ? -1 : now_.seek_key, rx0 = px_of(tok::rail_x0), lh = px_of(tok::rail_lineH);
    int in = ms_of(tok::rail_panelMs), out = in;
    int64_t pos = now_.seek ? now_.pos_ms : 0, len = now_.seek ? now_.dur_ms : 0;
    int kin = ms_of(tok::rail_answerMs), khold = ms_of(tok::rail_keyHold);
    auto line = [&](int n) { return line_left(board::kKeySpans[(size_t)n], true); };
    auto unfed = [&](int n) {
        const board::KeySpan& s = board::kKeySpans[(size_t)n];
        const Side& fs = sides_[front_];
        bool meets = !Style::fed(fs);
        for (int i = 0; !meets && fs.page == shared_.page && i < shared_.n; i++)
            meets = shared_.band[i].y0 < s.bottom && shared_.band[i].y1 > s.top;
        return !meets;
    };
    bool plans = sb_.span >= 0 && sb_.gone < 0 && sb_.pause < 0 && (sb_.out < 0 || now - sb_.out < band_out_ms());
    bool read = plans && band_read(now);
    if (plans)
        if (int to = band_target(now); to != sb_.l1 || (read && sb_.out >= 0)) {
            if (sb_.out >= 0)
                band_out(to, now);
            else
                band_ease(to, in, now);
        }
    Rect band, fill;
    int a = 0, fa = 0;
    bool shown = seek_pose(now, band, a, fill, fa);
    if (sb_.span >= 0 && !shown)
        sb_ = SeekBand{sb_.key};
    if (shown && sb_.out < 0)
        sb_.end = fill.x1;
    Rect parts[kSeekParts], fills[kSeekParts];
    int np = shown ? seek_parts(now, band, parts, fills) : 0, wide = 0;
    bool room = false;
    for (int i = 0; i < np; i++) {
        room = room || !parts[i].empty();
        wide = parts[i].x0 < parts[wide].x0 ? i : wide;
        if (sb_.out < 0)
            sb_.part[i].end = fills[i].x1;
    }
    auto hold_fills = [&] {
        for (int i = 0; i < np; i++) {
            sb_.part[i].f0 = fills[i].x0;
            sb_.part[i].f1 = fills[i].x1;
        }
    };
    sb_.drawn = band.x0;
    auto fill_out = [&](int n) {
        int64_t& at = key_at_[(size_t)n];
        if (at >= 0 && now - at >= kin)
            at = now - kin - khold;
    };
    auto take = [&](int n) {
        const board::KeySpan& s = board::kKeySpans[(size_t)n];
        if (line_span_ == n)
            line_at_ = line_fade_ = -1;
        int64_t& at = key_at_[(size_t)n];
        if (key_down_[(size_t)n] && at >= 0)
            at = now - std::min<int64_t>(now - at, kin);
        else
            fill_back((size_t)n, now);
        if (tab_stays(Tab::Song) && tb_.mid() == key_mid({s.top, s.bottom}))
            tab_out(now);
    };
    auto out_at = [&](Rect b, Rect f, int alpha, int falpha) {
        const board::KeySpan& s = board::kKeySpans[(size_t)sb_.span];
        int top = key_mid({s.top, s.bottom}) - lh / 2;
        hold_fills();
        for (int j = 0; j < sb_.parts; j++)
            sb_.part[j].e = BandEdge{part_left(sb_.part[j], now), 0, 0, 0, out, kOne, false};
        sb_.fx0 = std::max(f.x1, b.x0);
        sb_.fl0 = std::min(std::max(f.x0, b.x0), sb_.fx0);
        sb_.fa0 = falpha;
        sb_.a0 = alpha;
        sb_.lp = BandEdge{b.x0, 0, 0, 0, out, kOne, false};
        sb_.lat = now;
        sb_.lms = out;
        sb_.out = sb_.at = now;
        sb_.pause = sb_.ease = -1;
        sb_.top = BandEdge{b.y0, 0, top - b.y0, 0, out, kOne, false};
        sb_.bottom = BandEdge{b.y1, 0, top + lh - b.y1, 0, out, kOne, false};
        band_out(line(sb_.span), now);
    };
    if (shown && sb_.gone < 0 && band.x0 < rx0)
        sb_.hold = band.x0;
    if (shown && running() && sb_.gone < 0 && !room) {
        sb_.gone = now;
    } else if (sb_.gone >= 0 && sb_.key >= 0 && sb_.out < 0 && !running()) {
        sb_.gone = -1;
        sb_.fa0 = fa;
        sb_.fx0 = sb_.fl0 = sb_.end = -1;
        sb_.move = false;
        band_in(sb_.span, band.y0, band.y1, sb_.hold, a, now);
    } else if (sb_.gone >= 0 && (sb_.key < 0 || sb_.out >= 0) && !runs(sb_.gone, now, ms_of(tok::rail_answerMs))) {
        sb_ = SeekBand{sb_.key};
    }
    if (fed != sb_.key) {
        int key = fed;
        if (swap_ && (key == board::kKeyPrev || key == board::kKeyNext))
            key = key == board::kKeyPrev ? board::kKeyNext : board::kKeyPrev;
        int n = key >= 0 ? span_at(key) : -1;
        if (n >= 0 && unfed(n))
            n = -1;
        if (n >= 0 && sb_.span < 0) {
            const board::KeySpan& s = board::kKeySpans[(size_t)n];
            int lx = 0, la = 0, c = key_mid({s.top, s.bottom});
            bool shows = line_span_ == n && line_pose(now, lx, la);
            sb_ = SeekBand{};
            sb_.hold = rx0;
            band_in(n, c - lh / 2, c - lh / 2 + lh, shows ? lx : line(n), shows ? la : 0, now);
            take(n);
        } else if (n >= 0) {
            if (sb_.out < 0 && n != sb_.span)
                fill_out(sb_.span);
            else if (sb_.out >= 0)
                hold_fills();
            sb_.move = n != sb_.span;
            sb_.from = sb_.move ? sb_.span : -1;
            sb_.fx0 = sb_.out >= 0 ? std::max(fill.x1, band.x0) : -1;
            sb_.fl0 = sb_.out >= 0 ? fill.x0 : -1;
            sb_.fa0 = fa;
            sb_.end = -1;
            sb_.gone = -1;
            band_in(n, band.y0, band.y1, band.x0, a, now);
            take(n);
        } else if (sb_.span >= 0 && sb_.out < 0) {
            fill_out(sb_.span);
            if (sb_.gone < 0)
                out_at(band, fill, a, fa);
        }
        sb_.key = fed;
        seq_++;
    } else if (shown && sb_.key >= 0 && sb_.out < 0 && len != sb_.len && len > 0 && sb_.len > 0) {
        sb_.ex0 = std::max(fill.x1, band.x0);
        sb_.ease = now;
        sb_.end = -1;
        hold_fills();
        for (int i = 0; i < np; i++)
            sb_.part[i].end = -1;
    }
    sb_.pos = pos;
    sb_.len = len;
    auto fed_side = [&](int k) { return Style::fed(sides_[k]) && sides_[k].page == shared_.page; };
    int side = fed_side(front_) || !running() ? front_ : 1 - front_;
    uint32_t hid = 0;
    for (int i = 0; fed_side(side) && i < shared_.n; i++)
        if (!shared_.value[i].empty() && seek_hides(shared_.value[i].y0, shared_.value[i].y1, now))
            hid |= 1u << i;
    if (hid != shared_hid_) {
        Rect r;
        for (int i = 0; i < shared_.n; i++)
            if ((hid ^ shared_hid_) >> i & 1)
                r = r.unite(shared_.value[i]);
        shared_hid_ = hid;
        bump(pl_[side], r);
    }
    return np > 0 && sb_.span >= 0 && sb_.out < 0 ? fills[wide].x1 : -1;
}

int Style::rail_dx(int64_t now) const
{
    if (!running() || !wipes())
        return 0;
    int in = ms_of(tok::rail_answerMs);
    bool out = move_.kind == Kind::Out;
    fx q = soft(std::clamp<int64_t>(out ? now - move_.end + in : now - move_.at, 0, in), in);
    return fx_round(fx_mul(fx_int(px_of(tok::rail_keyShift)), out ? q : kOne - q));
}

void Style::screen_ops(Frame& f, uint16_t first, int64_t now) const
{
    if (!running() || !wipes())
        return;
    bool in = move_.kind == Kind::In;
    int x1 = px_of(tok::rail_x0), ms = ms_of(tok::rail_bandMs), lead = ms_of(tok::rail_bandLead);
    int n = in ? kBands : 1, h = in ? px_of(tok::rail_bandH) : kScreen.y1;
    auto reach = [&](int64_t u) {
        fx q = curve(Curve::Sweep, fx_div(fx_int((int)std::clamp<int64_t>(u, 0, ms)), fx_int(ms)));
        return fx_round(fx_mul(fx_int(x1), q));
    };
    auto fill = [&](int id, Rect r, uint32_t rgb) {
        if (Op* o = r.x0 < r.x1 ? f.add(OpKind::Fill, (uint16_t)(first + id)) : nullptr) {
            o->src = r;
            o->rgb = rgb;
        }
    };
    for (int k = 0; k < n; k++) {
        int64_t u = now - move_.at - (in ? ms_of(tok::rail_answerMs) + ms_of(tok::rail_bandGap) * k : 0);
        int a = reach(u), b = reach(u - lead), y = h * k;
        fill(kOpBands + k, {kScreen.x0, y, in ? x1 - a : b, y + h}, move_.ground);
        fill(kOpBandKeys + k, {in ? x1 - a : b, y, in ? x1 - b : a, y + h}, roles_.key);
    }
    fill(kOpRise, {x1, kScreen.y0, x1 + rail_dx(now), kScreen.y1}, move_.ground);
}

void Style::rail_ops(Frame& f, uint16_t first, int64_t now, bool live) const
{
    const Roles& r = roles_;
    const uint32_t sign = rail_ink();
    int rx0 = px_of(tok::rail_x0), rx1 = px_of(tok::rail_x1), lx = 0, la = 0;
    const FormRun* mr = menu_run();
    bool pull = !mr && pr_.on;
    int edge = open_left(now);
    int away = pull ? std::clamp(rx0 - edge, 0, kPullOut) * (rx1 - rx0) / kPullOut : 0;
    fx mg = pull ? fx_div(fx_int(std::clamp(rx0 - edge, 0, rx0 - kPullX0)), fx_int(rx0 - kPullX0)) : menu_g(now);
    int stays = pull ? 256 : 256 - fx_round(fx_mul(fx_int(256), mg));
    if (Rect b = battery_level(); !b.empty()) {
        int dx = edge_of(sides_[front_]) - px_of(tok::rail_contentX1);
        bool covered = pull && edge <= b.x0 + dx;
        int d = menu_d(now), ba = !running() && narrow_ >= 0 && mr && mg >= kOne && !d ? 0 : 256;
        dx -= d;
        if (Op* o = ba > 0 && !covered ? f.add(OpKind::Fill, (uint16_t)(first + kOpBattery)) : nullptr) {
            o->src = {b.x0 + dx, b.y0, b.x1 + dx, b.y1};
            o->rgb = shown_.status.charging ? r.key : r.text2;
            o->a = ba;
        }
    }
    screen_ops(f, first, now);
    if (line_pose(now, lx, la) && lx < edge) {
        const board::KeySpan& s = board::kKeySpans[(size_t)line_span_];
        int c = key_mid({s.top, s.bottom}), h = px_of(tok::rail_lineH);
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpKeyLine))) {
            o->src = {lx, c - h / 2, edge, c + h / 2};
            o->rgb = r.accent;
            o->a = la;
        }
    }
    Rect seek, seek_fill;
    int sa = 0, sfa = 0;
    Rect parts[kSeekParts], fills[kSeekParts];
    if (int np = seek_pose(now, seek, sa, seek_fill, sfa) ? seek_parts(now, seek, parts, fills) : 0; np > 0) {
        if (Op* o = f.add(OpKind::Group, (uint16_t)(first + kOpSeekBand)))
            o->clip = {kScreen.x0, seek.y0, rx0, seek.y1};
        uint16_t digits = (uint16_t)(first + 2 * kSeekParts);
        for (int k = 0; k < np; k++) {
            uint16_t id = (uint16_t)(first + 2 * k);
            Rect on = parts[k], done = fills[k].intersect(on), before = on;
            if (Op* o = on.empty() ? nullptr : f.add(OpKind::Fill, id)) {
                o->src = on;
                o->rgb = r.accent;
                o->a = sa;
            }
            if (Op* o = done.empty() || sfa <= 0 ? nullptr : f.add(OpKind::Fill, (uint16_t)(id + 1))) {
                o->src = done;
                o->rgb = r.seek_fill;
                o->a = sfa;
            }
            if (on.empty())
                continue;
            if (!done.empty()) {
                before.x1 = done.x0;
                on.x0 = done.x1;
                band_times(f, digits, done, key_mix(r.on_accent, r.dark, fx_div(fx_int(sfa), fx_int(256))), sa, now);
                band_times(f, digits, before, r.on_accent, sa, now);
            }
            band_times(f, digits, on, r.on_accent, sa, now);
        }
        f.add(OpKind::End, 0);
    }
    form_ops(f, first, now);
    fx loudness = fx_mul(level_g(now), kOne - tab_weight(now));
    int lfade = fx_round(fx_mul(fx_int(256), loudness));
    if (tl_.now.kind != Tab::None)
        tab_ops(f, first, tl_, now, edge);
    if (mg <= 0)
        tab_ops(f, first, tb_, now, edge);
    int slide = rail_dx(now);
    if (Op* o = f.add(OpKind::Group, (uint16_t)(first + kOpRail)); o && slide > 0)
        o->xf = Xform::at(fx_int(slide), 0);
    bool one = pull && !running() && !slide && rx0 + away >= rx1 && sides_[front_].screen == (int)Screen::Np;
    auto rail_id = [&](int id, int past) { return (uint16_t)(first + (one ? kPullIds + past : id)); };
    if (Op* o = f.add(OpKind::Fill, rail_id(kRailGround, 0))) {
        o->src = {edge - fx_round(fx_mul(fx_int(kSetWide), map_wide(now))), kScreen.y0, rx1, kScreen.y1};
        o->rgb = rail_rgb();
        o->pane = glass_on();
        glass_edge_ = o->src.x0 + slide;
    }
    bool loud = lfade > 0;
    map_ops(f, (uint16_t)(first + kRailMap), away, (loud ? 256 - lfade : 256) * stays / 256, now);
    if (live && stays > 0 && !held_still_ && !glass_wanted() && !glass_on() && rest_at_ >= 0 && !busy() &&
        stack_.back().screen == Screen::Home) {
        int ia = fx_round(fx_mul(fx_int(stays), tok::rail_idleA));
        int64_t travel = kScreen.y1 + px_of(tok::rail_idleBand3);
        for (int j = 0; j < kIdleBands; j++) {
            const IdleBand& b = idle_[j];
            int64_t age = now - b.at;
            if (b.at < 0 || age < 0 || age >= b.rise)
                continue;
            int y = kScreen.y1 - (int)(travel * age / b.rise);
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kRailIdle + j))) {
                o->src = {rx0, y, rx1, y + b.h};
                o->rgb = r.key;
                o->a = ia;
            }
        }
    }
    int ms = ms_of(tok::rail_answerMs), gx = px_of(tok::rail_glyphX0) + away;
    bool turn = runs(turn_at_, now, ms);
    fx p = turn ? curve(Curve::Roll, fx_div(fx_int((int)(now - turn_at_)), fx_int(ms))) : kOne;
    int in = turn_dy(now), pad = (kMarkRoll - kMarkSide) / 2;
    int64_t mfade = ms_of(tok::rail_answerMs);
    int under = 256;
    if (scrub_on_ && letters_)
        under = 256 - (int)(std::clamp<int64_t>(now - scrub_in_, 0, mfade) * 256 / mfade);
    else if (letters_ && scrub_out_ >= 0 && now < scrub_out_ + mfade)
        under = (int)(std::clamp<int64_t>(now - scrub_out_, 0, mfade) * 256 / mfade);
    int own = map_own(now);
    if (own > 0)
        under = 256 - own + (loud ? own * lfade / 256 : 0);
    auto glyph = [&](uint16_t id, int mark, int y, int dy, int a, uint32_t rgb, Rect clip) {
        Op* o = gx < rx1 && under > 0 ? f.add(OpKind::Quad, (uint16_t)(first + id)) : nullptr;
        if (!o)
            return;
        Rect m = mark_rect(mark);
        o->layer = kStyMark;
        o->version = mark_gen_;
        o->src = m;
        o->xf = Xform::at(fx_int(gx - m.x0), fx_int(y + dy - m.y0));
        o->rgb = rgb;
        o->a = a * under / 256 * stays / 256;
        o->clip = clip.intersect({gx, y - pad, gx + kMarkSide, y + kMarkSide + pad});
    };
    int now_mark = shown_.playing ? kMarkPause : kMarkPlay, was = shown_.playing ? kMarkPlay : kMarkPause;
    const int marks[] = {swap_ ? kMarkPrev : kMarkNext, turn ? was : now_mark, swap_ ? kMarkNext : kMarkPrev};
    constexpr size_t kGlyphs = std::size(kGlyphKeys);
    int ys[kGlyphs] = {}, dys[kGlyphs] = {};
    Rect rail{rx0, kScreen.y0, rx1, kScreen.y1}, lane{rx0 + away, kScreen.y0, rx1, kScreen.y1}, fill, prog;
    uint32_t fill_rgb = r.fill, fill_ink = r.on_key;
    int fill_alpha = r.fill_a, ink_a = 256, light_a = 0;
    bool lit = lfade > 0 && rx0 + away < rx1;
    int pfade = pre_on() && rx0 + away < rx1 ? fx_round(fx_mul(fx_int(256), bar_g(now))) : 0;
    bool pre = pfade > 0 && !lit, opens = mg > 0;
    int stay = 256 - (lit ? lfade : pfade), song = fill_a(now), pa = 0;
    fx turned = lit ? loudness : 0;
    auto mid = [&](int a, int b) { return fx_round(fx_lerp(fx_int(a), fx_int(b), turned)); };
    Rect from{lane.x0, pre_on() ? pre_edge(now) : kScreen.y1, rx1, kScreen.y1};
    if (song > 0 && rx0 + away < rx1) {
        pa = fx_round(fx_mul(fx_int(song), tok::rail_idleA)) * stays / 256;
        int bs = running() && sides_[move_.from].screen == (int)Screen::Np ? move_.from : front_;
        if (!shown_.now.valid) {
            if (stay > 0)
                prog = bar_ops(f, (uint16_t)(first + kRailProgress), lane, lane, live ? bar_time(bs, now) : -1, true,
                               pa * stay / 256);
        } else if (lit && !opens) {
            from.y0 = kScreen.y1 - (kScreen.y1 - fill_top(now)) * song / 256;
            fill_rgb = key_mix(r.key, r.fill, turned);
            fill_ink = key_mix(r.light, r.on_key, turned);
            fill_alpha = mid(pa, r.fill_a);
            ink_a = mid(song, 256);
            light_a = mid(song, 0);
        } else if (int top = kScreen.y1 - (kScreen.y1 - fill_top(now)) * (opens ? 256 : stay) / 256;
                   top < kScreen.y1 && stay > 0) {
            prog = {lane.x0, top, rx1, kScreen.y1};
            pa = opens ? pa * stay / 256 : pa;
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kRailProgress))) {
                o->src = prog;
                o->rgb = r.key;
                o->a = pa;
            }
        }
    }
    int pf = prog.empty() ? 0 : shown_.now.valid && !opens ? song : song * stay / 256;
    if (lit) {
        int tall = (int)((int64_t)kScreen.y1 * level_now(now) / 100 >> kFxBits);
        fill = Rect{lane.x0, opens ? kScreen.y1 - tall : mid(from.y0, kScreen.y1 - tall), rx1, kScreen.y1};
    } else if (pre) {
        fill = from;
    }
    if (opens && (lit || pre)) {
        ink_a = lit ? lfade : pfade;
        fill_alpha = r.fill_a * ink_a / 256;
    }
    auto fill_op = [&] {
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kRailFill))) {
            o->src = fill;
            o->rgb = fill_rgb;
            o->a = fill_alpha;
        }
    };
    bool under_marks = kKnob || light_a > 0;
    if (under_marks && (lit || pre))
        fill_op();
    for (size_t i = 0; i < kGlyphs; i++) {
        const board::KeySpan& s = board::kKeySpans[(size_t)span_at(kGlyphKeys[i])];
        bool old = turn && i == 1;
        ys[i] = key_mid({s.top, s.bottom}) - kMarkSide / 2;
        dys[i] = old ? turn_from_ + fx_round(fx_mul(fx_int(-kMarkRoll - turn_from_), p)) : 0;
        glyph((uint16_t)(kRailGlyphs + i), marks[i], ys[i], dys[i], 256, sign, kScreen);
    }
    if (turn)
        glyph(kRailTurn, now_mark, ys[1], in, 256, sign, kScreen);
    auto reach = [&](Rect c, int y) { return c.y0 < y + kMarkSide + pad && c.y1 > y - pad && c.x0 < c.x1; };
    for (size_t i = 0; i < kGlyphs && pf > 0; i++)
        if (reach(prog, ys[i]))
            glyph((uint16_t)(kRailOnLight + i), marks[i], ys[i], dys[i], pf, r.light, prog);
    if (turn && pf > 0 && reach(prog, ys[1]))
        glyph(kRailTurnOnLight, now_mark, ys[1], in, pf, r.light, prog);
    if (lit || pre) {
        if (!under_marks)
            fill_op();
        for (size_t i = 0; i < kGlyphs; i++)
            glyph((uint16_t)(kRailOnKey + i), marks[i], ys[i], dys[i], ink_a, fill_ink, fill);
        if (turn)
            glyph(kRailTurnOnKey, now_mark, ys[1], in, ink_a, fill_ink, fill);
    }
    if (Rect step = wait_block(now); !step.empty()) {
        step.x0 = lane.x0;
        Rect sung = lit && !opens && !pre_on() ? from : prog;
        Rect on = step, gap = sung.empty() ? Rect{} : step.intersect(sung);
        on.y1 = gap.empty() ? on.y1 : gap.y0;
        int wa = 256 - std::max(lfade, pfade), ga = wa * under / 256 * stays / 256;
        for (int k = 0; k < 2; k++) {
            Rect part = k ? gap : on;
            uint32_t ink = k ? sign : r.on_key;
            if (part.empty() || ga <= 0)
                continue;
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kRailWait + k))) {
                o->src = part;
                o->a = ga;
                o->rgb = k ? rail_rgb() : r.key;
                o->pane = k && glass_on();
            }
            if (!reach(part, ys[1]))
                continue;
            glyph((uint16_t)(kRailWait + 2 + k), marks[1], ys[1], dys[1], wa, ink, part);
            if (turn)
                glyph((uint16_t)(kRailWait + 4 + k), now_mark, ys[1], in, wa, ink, part);
        }
    }
    Rect block = pull ? pull_block(away, now) : Rect{};
    if (Op* o = block.empty() ? nullptr : f.add(OpKind::Fill, rail_id(kRailBlock, 1))) {
        o->src = block;
        o->rgb = r.key;
    }
    int kin = ms_of(tok::rail_answerMs), khold = ms_of(tok::rail_keyHold), kout = ms_of(tok::rail_answerMs);
    int kshift = px_of(tok::rail_keyShift), dim = own > 0 ? std::exchange(under, 256) : under;
    for (size_t i = 0; i < kGlyphs; i++) {
        int n = span_at(kGlyphKeys[i]);
        int64_t at = key_at_[(size_t)n], t = now - at;
        bool pin = n == sb_.span && sb_.key >= 0 && sb_.out < 0 && at >= 0;
        bool held = key_down_[(size_t)n] && at >= 0;
        bool play = kGlyphKeys[i] == board::kKeyPlay && mr && at >= 0;
        bool joined = kGlyphKeys[i] == board::kKeyPlay && pull && at >= 0 && (pr_.joined || pull_keys(now));
        int64_t mout = play ? form_out_at(*mr) : -1;
        bool open = play && (mr->in_at < 0 || now < mout);
        if (n == sb_.span && sb_.pause >= 0 && at >= 0)
            t = sb_.pause - at;
        if (!runs(at, now, kin + khold + kout) && !pin && !held && !play)
            continue;
        if (pin || held || open)
            t = std::min<int64_t>(t, kin);
        else if (play)
            t = wheel_t((size_t)n, now);
        if (t >= kin + khold + kout)
            continue;
        int dx = t < kin           ? fx_round(fx_mul(fx_int(kshift), kOne - soft(t, kin)))
                 : t < kin + khold ? 0
                                   : fx_round(fx_mul(fx_int(kshift), soft(t - kin - khold, kout)));
        const board::KeySpan& s = board::kKeySpans[(size_t)n];
        Rect lit{rx0 + dx, s.top, rx1 + dx, s.bottom}, clip = rail;
        if ((play || joined) && mg > 0) {
            lit.x0 = joined ? lit.x0 : std::min(lit.x0, edge + rx0 - px_of(tok::rail_contentX1));
            clip = {edge, kScreen.y0, rx1, kScreen.y1};
        }
        if (fx q = kGlyphKeys[i] != board::kKeyPlay ? 0 : joined && mg > 0 ? kOne : play_low(now); q > 0) {
            Rect slot = slot_rows();
            lit.y0 = fx_round(fx_lerp(fx_int(s.top), fx_int(slot.y0), q));
            lit.y1 = fx_round(fx_lerp(fx_int(s.bottom), fx_int(slot.y1), q));
        }
        if (joined && mg > 0) {
            lit.x0 = std::max(lit.x0, block.x0);
            lit.x1 = std::min(lit.x1, block.x1);
            if (block.empty() || lit.x0 >= lit.x1)
                continue;
        }
        fx lit_press = play && mg > 0 && wh_.press == wh_.lit ? menu_pressed(now) : 0;
        uint32_t ground = lit_press > 0 ? key_mix(r.accent, r.key, lit_press) : r.accent;
        if (Op* o = f.add(OpKind::Fill, rail_id(kRailSpans + (int)i, 2 + (int)i))) {
            o->src = lit;
            o->rgb = ground;
            o->clip = clip;
        }
        glyph((uint16_t)(kRailOnAccent + i), marks[i], ys[i], dys[i], 256,
              held_ink(r.on_accent, false, lit_press, ground), lit.intersect(rail));
        if (turn && i == 1)
            glyph(kRailTurnOnAccent, now_mark, ys[1], in, 256,
                  r.on_accent, lit.intersect(rail));
    }
    under = dim;
    Rect ticks[std::size(kTickKeys)];
    size_t nt = 0;
    auto tick = [&](int top, int bottom) {
        Rect t{px_of(tok::rail_tickX0) + away, top, px_of(tok::rail_tickX1) + away, bottom};
        if (Op* o = t.x0 < rx1 && under > 0 ? f.add(OpKind::Fill, (uint16_t)(first + kRailTicks + nt)) : nullptr) {
            o->src = t;
            o->rgb = sign;
            o->a = under;
        }
        ticks[nt++] = t;
    };
    if constexpr (kKnob) {
        const board::Span& s = board::kKnobSpan[0];
        tick(s.top, s.bottom);
    } else {
        for (size_t i = 0; i < std::size(kTickKeys); i++) {
            const board::KeySpan& s = board::kKeySpans[(size_t)span_at(kTickKeys[i])];
            tick(s.top, s.bottom);
        }
    }
    auto on_fill = [&](int id, const Rect& part, uint32_t ink, int a) {
        for (size_t i = 0; i < nt && a > 0; i++)
            if (Rect c = ticks[i].intersect(part); !c.empty())
                if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + id + i))) {
                    o->src = c;
                    o->rgb = ink;
                    o->a = under * a / 256 * stays / 256;
                }
    };
    on_fill(kRailTickOnLight, prog, r.light, pf);
    if (lit || pre)
        on_fill(kRailTickOnKey, fill, fill_ink, ink_a);
    if (!one)
        f.add(OpKind::End, 0);
    if (mr)
        menu_ops(f, first, now);
    else if (pull)
        pull_ops(f, first, now, one);
    if (mg > 0)
        tab_ops(f, first, tb_, now, edge);
}

void Style::paint_page(Canvas& c, const Side& sd) const
{
    c.fill(kScreen, roles_.dark);
    if (fed(sd) && page_paint_) {
        page_paint_(c, sd.page, sd.narrow ? sd.narrow : kPortraitW);
        for (int i = 0; sd.page == shared_.page && i < shared_.n; i++)
            if (shared_hid_ >> i & 1)
                page_ground(c, shared_.value[i], ui_scheme());
    }
    paint_status(c, sd.narrow == kPullX1 ? px_of(tok::rail_contentX1) : edge_of(sd));
    if (sd.screen == (int)Screen::Home)
        paint_home(c, sd);
    else if (hero_side(sd))
        paint_album(c, sd);
    else if (face_side(sd))
        paint_face(c, sd);
    else
        paint_header(c, sd);
    if (sign_page(sd))
        paint_sign(c, sd);
    if (cols_side(sd))
        curve_.on ? paint_curve(c, sd) : paint_cols(c, sd);
    paint_pins(c, sd);
}

void Style::paint_artist_row(Canvas& c, const Side& sd, int row) const
{
    const Roles& r = roles_;
    Item it;
    Rect s = row_slot(sd, row), sub = row_quads(sd, row) > 1 ? row_slot(sd, row, 1) : Rect{};
    bool title = !c.clip().intersect(s).empty(), low = !c.clip().intersect(sub).empty();
    if ((!title && !low) || !list_item(sd, row, it))
        return;
    TextStyle times{Weight::StyleRegular, px_of(tok::rail_trackTime)};
    RowFit rf = row_fit(sd, it, title && it.tracked ? draw_tabular(c, times, it.time, edge_of(sd), s.y0 + kFaceBase,
                                                                   r.text2, true)
                                                    : 0);
    if (title && it.tracked)
        draw_tabular(c, kTrackNumber, it.number, px_of(tok::rail_contentX0), s.y0 + kFaceBase, r.text2, false);
    if (title)
        draw_high(c, rf.title, rf.line, rf.x, s.y0 + kFaceBase,
                  it.tracked && it.track == shown_.track ? tint_to_.key : r.light, kFaceBase);
    if (low)
        draw_line(c, rf.sub, rf.sub_line, rf.x, sub.y0 + kFaceBase, r.text2, false);
}

void Style::paint_face(Canvas& c, const Side& sd) const
{
    std::string name, albums, songs, line;
    if (!album_text(sd, name, albums, songs))
        return;
    int x0 = sd.face_low ? side_x(sd, px_of(tok::rail_homeTextX)) : px_of(tok::rail_contentX0), x1 = edge_of(sd);
    if (sd.face_low && sd.name_off) {
        hero_text(c, px_of(tok::rail_contentX0), low_rise(false), "", albums, songs, kHeroSlotW);
        return;
    }
    if (sd.face_low) {
        hero_text(c, x0, 0, name, albums, songs, x1 - x0);
        return;
    }
    np_line(kNpTitle, name, line, x1);
    if (!sd.name_off)
        draw_line(c, kNpTitle, line, x0, px_of(tok::rail_npTitleBaseline), roles_.light, false);
    np_line(kTextValue, albums + ", " + songs, line, x1);
    draw_line(c, kTextValue, line, x0, px_of(tok::rail_npArtistBaseline), roles_.text2, false);
}

std::string Style::count_fit(const Side& sd, const std::string& word, const std::string& count) const
{
    int room = (edge_of(sd) - px_of(tok::rail_contentX0) - kDevIn) * 64 - fonts_.width64(kHeaderWord, word.c_str());
    return count.empty() ? count : fit(kHeaderCount, count, std::max(room, 0));
}

void Style::paint_header(Canvas& c, const Side& sd) const
{
    std::string word, count;
    if (!header(sd, word, count))
        return;
    const Roles& r = roles_;
    int x0 = px_of(tok::rail_contentX0), x1 = edge_of(sd), base = px_of(tok::rail_headerBaseline);
    int cw = sign_page(sd) ? fonts_.width64(kHeaderCount, count.c_str())
                           : draw_line(c, kHeaderCount, count, x1, base, r.text2, true);
    if (!sd.name_off)
        draw_line(c, kHeaderWord, header_fit(word, cw, x1), x0, base, r.light, false);
    if (search_side(sd))
        paint_find(c, sd);
    if (std::string none_line = none_word(sd); !none_line.empty()) {
        bool art = art_list(sd);
        TextStyle none{Weight::StyleRegular, px_of(art ? tok::rail_artSub : tok::rail_textValue)};
        int y = row_top(sd, 0) + px_of(art ? tok::rail_artTitleBaseline : tok::rail_textBaseline);
        draw_line(c, none, none_line, x0, y, r.text2, false);
    }
}

int Style::find_text_x1(const Side& sd) const
{
    int x1 = edge_of(sd);
    if (!sd.find || sd.find->text.empty())
        return x1;
    return x1 - (fonts_.width64(kTextValue, kWordClear) + 63) / 64 - px_of(tok::rail_trackTitleGap);
}

Rect Style::find_box(const Side& sd, int n) const
{
    int y = px_of(tok::rail_textTop), rail = px_of(tok::rail_x0);
    if (!search_side(sd) || n < 0 || n > 1)
        return {};
    Rect r{kScreen.x0, y, rail, y + px_of(tok::rail_textPitch)};
    if (n)
        r.x0 = sd.find && !sd.find->text.empty() ? find_text_x1(sd) : rail;
    return r;
}

Rect Style::find_ink(const Side& sd) const
{
    if (!search_side(sd))
        return {};
    int base = px_of(tok::rail_textTop) + px_of(tok::rail_textBaseline), px = kFindText.px;
    return {px_of(tok::rail_contentX0), base - fonts_.ascent(px), edge_of(sd),
            base + fonts_.descent(px) + px_of(tok::rail_fieldUnderline)};
}

void Style::paint_find(Canvas& c, const Side& sd) const
{
    const Roles& r = roles_;
    int x0 = px_of(tok::rail_contentX0), x1 = edge_of(sd), right = find_text_x1(sd);
    int base = px_of(tok::rail_textTop) + px_of(tok::rail_textBaseline), under = base + fonts_.descent(kFindText.px);
    if (sd.find && !sd.find->text.empty()) {
        Rect keep = c.clip();
        draw_line(c, kTextValue, kWordClear, x1, base, r.text2, true);
        c.set_clip(keep.intersect({x0, px_of(tok::rail_textTop), right, px_of(tok::rail_textTop) +
                                                                            px_of(tok::rail_textPitch)}));
        int w = (fonts_.width64(kFindText, sd.find->text.c_str()) + 63) / 64;
        draw_line(c, kFindText, sd.find->text, std::min(x0, right - w), base, r.light, false);
        c.set_clip(keep);
    } else {
        draw_line(c, kFindText, fit(kFindText, kWordFind, (right - x0) * 64), x0, base, r.text2, false);
    }
    c.fill({x0, under, x1, under + px_of(tok::rail_fieldUnderline)}, sd.find && sd.find->keys ? tint_to_.key : r.text2);
}

bool Style::album_text(const Side& sd, std::string& title, std::string& artist, std::string& third) const
{
    const Snapshot* s = sd.lib.snap.get();
    if (artist_side(sd)) {
        title = face_name(sd);
        artist = count_label(sd.artist_n[0], "album", "albums");
        third = count_label(sd.artist_n[1], "song", "songs");
        return !title.empty();
    }
    if ((Screen)sd.screen == Screen::Playlist) {
        const PlaylistSet* ls = sd.lib.lists.get();
        if (!s || !ls || sd.item >= ls->lists.size())
            return false;
        const Playlist& p = ls->lists[sd.item];
        title = p.name;
        artist.clear();
        int64_t ms = 0;
        for (uint32_t t : p.tracks)
            ms += t < s->tracks() ? s->track(t).dur_ms : 0;
        int64_t min = (ms + 30000) / 60000, h = min / 60;
        third = count_label((uint32_t)p.tracks.size(), "song", "songs");
        std::string len = h ? std::to_string(h) + " h" : std::string();
        if (min % 60)
            len += (h ? " " : "") + std::to_string(min % 60) + " min";
        std::string tail = list_tail(p, ls->counted);
        size_t cut = tail.empty() ? tail.size() : tail.find(", ", 2);
        if (cut < tail.size()) {
            artist = third + tail.substr(0, cut);
            third = tail.substr(cut + 2) + (len.empty() ? "" : ", " + len);
        } else if (!tail.empty() && !len.empty()) {
            artist = third + tail;
            third = len;
        } else {
            third += len.empty() ? tail : ", " + len;
        }
        return true;
    }
    if (const ShelfBook* b = (Screen)sd.screen == Screen::Album ? sd.lib.epub(sd.item) : nullptr) {
        title = b->title;
        artist = b->creator.empty() ? "Unknown author" : b->creator;
        third = "EPUB";
        return true;
    }
    if (queue_side(sd)) {
        const QueueSet* q = sd.lib.queue.get();
        if (!q)
            return false;
        title = q->head.title;
        artist = q->head.artist;
        third = std::to_string(q->mark.at + 1) + " of " + std::to_string(q->mark.n);
        return true;
    }
    if ((Screen)sd.screen != Screen::Album || !s || sd.item >= s->albums())
        return false;
    const LibAlbum& al = s->album(sd.item);
    title = name_shown(s->str(al.title));
    artist = name_shown(s->str(al.artist));
    third = s->book_album(sd.item) ? count_label(al.count, "chapter", "chapters") : album_info(al);
    return true;
}

void Style::paint_album(Canvas& c, const Side& sd) const
{
    std::string title, artist, third;
    int x = side_x(sd, px_of(tok::rail_homeTextX));
    if (!album_text(sd, title, artist, third))
        return;
    if (sd.name_off)
        hero_text(c, px_of(tok::rail_contentX0), low_rise(artist.empty()), "", artist, third, kHeroSlotW);
    else
        hero_text(c, x, 0, title, artist, third, edge_of(sd) - x);
}

int Style::track_title_x(const Side& sd) const
{
    size_t digits = 0;
    Item it;
    for (int row = 0, n = text_list(sd) || artist_side(sd) ? list_size(sd) : 0; row < n; row++)
        if (list_item(sd, row, it) && it.tracked)
            digits = std::max(digits, it.number.size());
    int w = ((int)digits * digit_w64(kTrackNumber) + 63) >> 6;
    return std::max(px_of(tok::rail_trackTitleX), px_of(tok::rail_contentX0) + w + px_of(tok::rail_trackTitleGap));
}

void Style::paint_rows(Canvas& c, const Side& sd) const
{
    bool art = art_list(sd);
    const Roles& r = roles_;
    if (sd.narrow)
        paint_narrow(c, sd);
    auto drawn = [&](int i) { return slot_live(i) && (i != next_.slot || next_.done & kSlotRows); };
    for (int i = 0; np_side(sd) && i < kNpSlots; i++)
        for (int k = 0, n = drawn(i) ? set_rows(slots_[i].now) : 0; k < n; k++)
            if (Rect s = next_slot(i, k); !c.clip().intersect(s).empty())
                next_lines(c, slots_[i], k, s.y0 - kNextDy, px_of(tok::rail_nextTextX), px_of(tok::rail_contentX1),
                           false);
    if (read_side(sd)) {
        if (!c.clip().intersect(kHeadSlot).empty())
            draw_line(c, kHeaderWord, header_line(sd), px_of(tok::rail_contentX0), kHeadBase, r.light, false);
        return;
    }
    if (!art && !text_list(sd)) {
        paint_name(c, sd);
        HomeLine ls[kHomeLines];
        for (int i = 0, n = sd.screen == (int)Screen::Home ? std::min(home_lines(ls), home_rows()) : 0; i < n; i++)
            draw_line(c, ls[i].st, ls[i].text, ls[i].x, ls[i].base, r.light, false);
        return;
    }
    if (std::string line = c.clip().intersect(kHeadSlot).empty() ? std::string() : hero_line(sd); !line.empty())
        draw_line(c, artist_side(sd) && !sd.face_low ? kNpTitle : kHeroTitle, line, px_of(tok::rail_contentX0),
                  kHeroHeadBase, r.light, false);
    else if (!c.clip().intersect(kHeadSlot).empty())
        draw_line(c, kHeaderWord, header_line(sd), px_of(tok::rail_contentX0), kHeadBase, r.light, false);
    Item it;
    int lo = 0, hi = 0;
    rows_span(sd, first_row(sd), lo, hi);
    for (int row = lo; row < hi; row++) {
        if (artist_side(sd)) {
            paint_artist_row(c, sd, row);
            continue;
        }
        Rect s = row_slot(sd, row);
        if (!s.empty() && !c.clip().intersect(s).empty() && list_item(sd, row, it))
            row_lines(c, sd, it, s.y0 - (art && !it.tracked && !it.head ? kArtSlotDy : kTextSlotDy), 0, false);
    }
    if (search_side(sd))
        find_paint(c, sd);
    if (dev_side(sd))
        paint_devs(c, sd);
    if (set_fold_.at == -1 || !sd.keyed || !page_side(sd, set_fold_.page) || sd.item != set_fold_.item)
        return;
    for (const FoldRow& g : set_fold_.rows) {
        int k = g.kind == FoldRow::Gone ? slot_by_id(sd, g.id) : -1;
        if (k < 0 || c.clip().intersect(text_slot(k)).empty())
            continue;
        set_item(sd, g.row, it);
        row_lines(c, sd, it, text_slot(k).y0 - kTextSlotDy, 0, false);
    }
}

void Style::row_lines(Canvas& c, const Side& sd, const Item& it, int top, int dx, bool press) const
{
    const Roles& r = roles_;
    auto ink = [&](uint32_t rgb) { return !press ? rgb : value_side(sd) ? r.key : r.on_key; };
    int x0 = px_of(tok::rail_contentX0) + dx, x1 = edge_of(sd) + dx;
    if (art_list(sd) && !it.tracked && !it.head) {
        RowFit rf = row_fit(sd, it, 0);
        int title = top + px_of(tok::rail_artTitleBaseline);
        if (queue_list(sd))
            draw_tabular(c, kNpTimes, it.time, x1, title, ink(r.text2), true);
        draw_high(c, rf.title, rf.line, rf.x + dx, title, ink(r.light), px_of(tok::rail_artTitleBaseline) - kArtSlotDy);
        draw_line(c, rf.sub, rf.sub_line, rf.x + dx, top + px_of(tok::rail_artSubBaseline), ink(r.text2), false);
        return;
    }
    int base = top + px_of(tok::rail_textBaseline);
    if (it.tracked) {
        TextStyle times{Weight::StyleRegular, px_of(tok::rail_trackTime)};
        draw_tabular(c, kTrackNumber, it.number, x0, base, ink(r.text2), false);
        RowFit rf = row_fit(sd, it, draw_tabular(c, times, it.time, x1, base, ink(r.text2), true));
        bool mark = it.track == shown_.track || (shown_.album != sd.item && it.track == book_mark(sd));
        draw_high(c, rf.title, rf.line, rf.x + dx, base, ink(mark ? tint_to_.key : r.light), kFaceBase);
        return;
    }
    int off = fx_round(fx_mul(fx_int(100), tok::rail_menuFade));
    auto tone = [&](uint32_t rgb) { return it.dim ? mix(rgb, off, r.dark) : rgb; };
    uint32_t value = it.ink == 2   ? r.on_accent
                     : it.ink == 1 ? r.on_key
                     : it.edit     ? r.key
                                   : tone(it.bright ? r.light : r.text2);
    RowFit rf = row_fit(sd, it, draw_line(c, kTextValue, it.value, x1, base, ink(value), true));
    uint32_t title = it.bright && it.value.empty() ? r.light
                     : it.line || it.head          ? r.text2
                     : it.marked                   ? (set_page(sd) ? tint_to_.key : r.key)
                                                   : tone(r.light);
    draw_high(c, rf.title, rf.line, rf.x + dx, base, ink(title), kFaceBase);
    if (!it.pair.empty())
        draw_high(c, rf.title, it.pair, kMenuNoX + dx, base, ink(title), kFaceBase);
}

void Style::paint_press(Canvas& c) const
{
    if (c.clip().intersect(kPressSlot).empty())
        return;
    if (press_.painted < 0) {
        CardSub as = pr_.sub_as;
        const TextStyle& st = as == CardSub::Count ? kHeaderCount : as == CardSub::Value ? kTextValue : kHeroSub;
        if (pr_.sub)
            draw_line(c, st, fit(st, pr_.sub_text, (as == CardSub::Hero ? kHeroSlotW : kPressSlot.x1) * 64),
                      kPressSlot.x0, kPressSlot.y0 + kCardSub, roles_.text2, false);
        return;
    }
    const Side& sd = sides_[press_.thin && narrow_ >= 0 ? narrow_ : press_.side];
    int dx = kPressSlot.x0 - px_of(tok::rail_contentX0);
    if (sd.screen == (int)Screen::Np) {
        const Slot& sl = slots_[press_set()];
        if (press_.painted < set_rows(sl.now))
            next_lines(c, sl, press_.painted, kPressSlot.y0 - kNextDy, px_of(tok::rail_nextTextX) + dx,
                       px_of(tok::rail_contentX1) + dx, true);
        return;
    }
    if (press_.turns) {
        const uint32_t ink[kTurnWords] = {roles_.text2, roles_.on_key, roles_.on_accent};
        for (int i = 0; i < kTurnWords; i++) {
            Rect s = turn_cell(i);
            draw_line(c, kTextValue, i ? press_.turn_on : press_.turn_off, s.x1 - kSetStub,
                      s.y0 + px_of(tok::rail_textBaseline) - kTextSlotDy, ink[i], true);
        }
        return;
    }
    if (sd.screen != (int)Screen::Home) {
        Item it;
        int row = press_.painted, y = kPressSlot.y0;
        if (part_of(sd, row) == SetRow::Lead) {
            y -= kTwoPress;
            if (list_item(sd, row + 1, it))
                row_lines(c, sd, it, y - kTextSlotDy + kTwoLine, dx, true);
        }
        if (list_item(sd, row, it))
            row_lines(c, sd, it, y - (art_list(sd) && !it.tracked ? kArtSlotDy : kTextSlotDy), dx, true);
        return;
    }
    HomeLine ls[kHomeLines];
    int pitch = px_of(tok::rail_homeItemH), top = px_of(tok::rail_homeItemsTop) + press_.painted * pitch;
    for (int i = 0, n = home_lines(ls); i < n; i++)
        if (ls[i].base > top && ls[i].base < top + pitch)
            draw_line(c, ls[i].st, ls[i].text, ls[i].x + dx, ls[i].base - top - kTextSlotDy + kPressSlot.y0,
                      roles_.on_key, ls[i].right);
}

void Style::paint_name(Canvas& c, const Side& sd) const
{
    const Now& n = sd.screen == (int)Screen::Home ? *hero_src().now : shown_.now;
    Rect s = text_slot(0);
    bool late = sd.screen == (int)Screen::Np && n.phone && cl_.look == Look::Square;
    if ((!late && (!n.phone || n.phone_key)) || c.clip().intersect(s).empty())
        return;
    TextStyle sub{Weight::StyleRegular, px_of(tok::rail_artSub)};
    int side = sd.screen == (int)Screen::Np ? kNpSide : kHeroSide;
    std::string name = fit(sub, n.phone_name, side * 64);
    if (name.empty())
        return;
    int w64 = fonts_.width64(sub, name.c_str());
    int base = s.y0 + kTextSlotH / 2 + (fonts_.ink_ascent(sub.px) - fonts_.ink_descent(sub.px)) / 2;
    fonts_.draw(c, sub, name.c_str(), px_of(tok::rail_contentX0) * 64 + (side * 64 - w64) / 2, base, roles_.text2,
                256);
}

void Style::paint_status(Canvas& c, int right) const
{
    const Roles& r = roles_;
    const Status& s = shown_.status;
    TextStyle st{Weight::StyleMedium, px_of(tok::rail_statusText)};
    int base = px_of(tok::rail_statusBaseline);
    draw_line(c, st, s.clock, px_of(tok::rail_contentX0), base, r.text2, false);
    paint_battery(c, right, 0, battery_word(), shown_.status.power, r.text2);
}

std::string Style::battery_word() const
{
    const Status& s = shown_.status;
    return s.battery < 0 ? "" : s.percent ? std::to_string(std::min(s.battery, 100)) + "%" : "-";
}

void Style::paint_battery(Canvas& c, int right, int dy, const std::string& word, PowerSign power, uint32_t ink) const
{
    if (word.size() > 1) {
        int w64 = draw_line(c, {Weight::StyleMedium, px_of(tok::rail_statusText)}, word, right,
                            dy + px_of(tok::rail_statusBaseline), ink, true);
        paint_power(c, right - (w64 + 63) / 64, dy, power, ink);
    }
    if (word != "-")
        return;
    int k = px_of(tok::rail_batteryStroke), nh = px_of(tok::rail_batteryNubH), cy = dy + px_of(tok::rail_statusH) / 2;
    Rect b = battery_box(right);
    b.y0 += dy;
    b.y1 += dy;
    c.fill({b.x0, b.y0, b.x1, b.y0 + k}, ink);
    c.fill({b.x0, b.y1 - k, b.x1, b.y1}, ink);
    c.fill({b.x0, b.y0 + k, b.x0 + k, b.y1 - k}, ink);
    c.fill({b.x1 - k, b.y0 + k, b.x1, b.y1 - k}, ink);
    c.fill({b.x1, cy - nh / 2, right, cy - nh / 2 + nh}, ink);
    paint_power(c, b.x0, dy, power, ink);
}

void Style::paint_power(Canvas& c, int right, int dy, PowerSign p, uint32_t ink) const
{
    if (p == PowerSign::None)
        return;
    Coverage sign;
    glyph_coverage(power_glyph(p == PowerSign::Plugged), px_of(tok::rail_batteryH), sign);
    int cy = dy + px_of(tok::rail_statusH) / 2;
    draw_centered(c, sign, right - kPowerStep + kPowerCellW / 3, cy, ink, 256);
}

Rect Style::battery_box(int right) const
{
    int w = px_of(tok::rail_batteryW), h = px_of(tok::rail_batteryH);
    int x1 = right - px_of(tok::rail_batteryNubW), y0 = px_of(tok::rail_statusH) / 2 - h / 2;
    return {x1 - w, y0, x1, y0 + h};
}

Rect Style::battery_level() const
{
    const Status& s = shown_.status;
    if (s.battery < 0 || s.percent)
        return {};
    Rect b = battery_box();
    int in = px_of(tok::rail_batteryInset), fw = ((b.x1 - b.x0 - 2 * in) * std::min(s.battery, 100) + 50) / 100;
    return {b.x0 + in, b.y0 + in, b.x0 + in + fw, b.y1 - in};
}

void Style::paint_home(Canvas& c, const Side& sd) const
{
    const Roles& r = roles_;
    HomeLine ls[kHomeLines];
    for (int i = 0, n = home_lines(ls, edge_of(sd)); i < n; i++)
        draw_line(c, ls[i].st, ls[i].text, ls[i].x, ls[i].base, ls[i].dim ? r.text2 : r.light, ls[i].right);
}

void Style::paint_narrow(Canvas& c, const Side& sd) const
{
    const Roles& r = roles_;
    int x1 = edge_of(sd);
    if (home_head(sd)) {
        HeroSrc hs = hero_src();
        const Slot& sl = slots_[hs.slot];
        int x = side_x(sd, px_of(tok::rail_homeTextX)), top = px_of(tok::rail_homeCoverY);
        if (c.clip().intersect({x, top, x1, top + kHeroSlotH}).empty())
            return;
        if (!hs.now->valid) {
            hero_text(c, x, 0, np_text(sl), sl.card.subtext, "", x1 - x);
            return;
        }
        hero_text(c, x, 0, hs.now->title, hs.now->artist, hs.now->album_title, x1 - x);
        if (lyric_side(sd))
            return;
        int base = px_of(tok::rail_homeTimeBaseline);
        draw_tabular(c, kHeroTimes, elapsed(sl), x, base, r.text2, false);
        if (hs.now->dur_ms > 0)
            draw_tabular(c, kHeroTimes, format_time(hs.now->dur_ms), x1, base, r.text2, true);
        return;
    }
    if (sd.screen != (int)Screen::Np)
        return;
    int tx = next_x(sd), most = sd.narrow == kPullX1 ? kNextRows : kNextRest;
    for (int g = 0; g < 2; g++) {
        int slot = g == 0 ? line_slot_ : rv_.narrow && rv_.to >= 0 ? rv_.to : -1;
        Rect rr = next_region(sd, g == 0 ? nshow_ : 1 - nshow_);
        if (slot < 0 || c.clip().intersect(rr).empty())
            continue;
        for (int k = 0, m = std::min(set_rows(slots_[slot].now), most); k < m; k++)
            next_lines(c, slots_[slot], k, rr.y0 + k * kNextRowH, tx, x1, false);
    }
    if (!c.clip().intersect({kScreen.x0, kNpLinesTop, px_of(tok::rail_x0), kNextTop}).empty())
        paint_np_narrow(c, slots_[line_slot_], x1, 0);
}

void Style::paint_np_narrow(Canvas& c, const Slot& sl, int x1, int oy) const
{
    const Roles& r = roles_;
    const Now& n = sl.now;
    std::string fitted;
    auto one = [&](const TextStyle& st, const std::string& text, fx base, uint32_t rgb, int to) {
        int x = np_line(st, text, fitted, to);
        draw_line(c, st, fitted, x, px_of(base) + oy, rgb, false);
    };
    if (!n.valid) {
        one(kNpTitle, np_text(sl), tok::rail_npTitleBaseline, r.light, x1);
        one(kNpArtist, sl.card.subtext, tok::rail_npArtistBaseline, r.key, x1);
        return;
    }
    std::string run = times_most(n.dur_ms);
    one(kNpTitle, n.title, tok::rail_npTitleBaseline, r.light, x1);
    one(kNpArtist, n.artist, tok::rail_npArtistBaseline, r.key, x1);
    one(kNpAlbum, n.album_title, tok::rail_npAlbumBaseline, r.text2,
        x1 - (tab_w64(kNpTimes, run) + 63) / 64 - px_of(tok::rail_timesGap));
    draw_tabular(c, kNpTimes, np_time(sl), x1, px_of(tok::rail_npAlbumBaseline) + oy, r.text2, true);
}

void Style::paint_hero(Canvas& c) const
{
    const Roles& r = roles_;
    for (int i = 0; i < kHeroSlots; i++) {
        Rect s = hero_slot(i);
        const Slot& sl = slots_[i];
        const Now& n = sl.now;
        if (c.clip().intersect(s).empty())
            continue;
        int oy = s.y0 - px_of(tok::rail_homeCoverY);
        if (!n.valid) {
            hero_text(c, s.x0, oy, np_text(sl), sl.card.subtext, "");
            continue;
        }
        hero_text(c, s.x0, oy, n.title, n.artist, n.album_title);
        int base = px_of(tok::rail_homeTimeBaseline) + oy;
        draw_tabular(c, kHeroTimes, elapsed(sl), s.x0, base, r.text2, false);
        if (n.dur_ms > 0)
            draw_tabular(c, kHeroTimes, format_time(n.dur_ms), s.x1, base, r.text2, true);
    }
}

void Style::paint_form(Canvas& c) const
{
    const Roles& r = roles_;
    auto line = [&](const TextStyle& st, const std::string& s, Rect slot, int base, uint32_t rgb) {
        draw_line(c, st, fit(st, s, (slot.x1 - slot.x0) * 64), slot.x0, base, rgb, false);
    };
    auto card = [&](Rect t, const std::string& title, const std::string& artist) {
        if (c.clip().intersect(t).empty())
            return;
        int base = t.y0 + fonts_.ascent(kToastTitle.px);
        line(kToastTitle, title, t, base, r.light);
        base += fonts_.descent(kToastTitle.px) + fonts_.ascent(kToastArtist.px);
        line(kToastArtist, artist, t, base, toast_sub());
    };
    card(form_slot(kCardSlot), hold_title_, hold_artist_);
    for (int i = 0; i < kTabTexts; i++) {
        Rect t = form_slot(i);
        const TabWords& w = tab_text_[i];
        if (w.kind == Tab::None || c.clip().intersect(t).empty())
            continue;
        if (w.kind == Tab::Notice) {
            line(kNoticeLine, w.a, t, t.y0 + fonts_.ascent(kNoticeLine.px), r.light);
            continue;
        }
        t.x1 = t.x0 + w.w - kTabPad;
        int base = t.y0 + fonts_.ascent(kToastTitle.px);
        line(kToastTitle, w.a, t, base, r.light);
        line(kToastArtist, w.b, t, base + fonts_.descent(kToastTitle.px) + fonts_.ascent(kToastArtist.px), pane_sub());
    }
}

void Style::hero_text(Canvas& c, int x, int oy, const std::string& title, const std::string& artist,
                      const std::string& third, int w) const
{
    const Roles& r = roles_;
    draw_line(c, kHeroTitle, hero_title(title, w), x, px_of(tok::rail_homeTitleBaseline) + oy, r.light, false);
    int base = px_of(tok::rail_homeArtistBaseline) + oy;
    draw_line(c, kHeroSub, hero_sub(artist, w), x, base, r.text2, false);
    draw_line(c, kHeroSub, hero_sub(third, w), x, base + px_of(tok::rail_homeSubLine), r.text2, false);
}

bool Style::texts_ready(const Slot& s, int bits, Need need) const
{
    const Now& n = s.now;
    if (!n.valid || n.phone)
        return true;
    bool ok = true;
    auto ask = [&](const TextStyle& st, const std::string& t) {
        if (t.empty() || fonts_.cached(st, t.c_str()))
            return;
        fonts_.warm(st, t.c_str(), need);
        ok = false;
    };
    if (bits & kSlotNp) {
        ask(kNpTitle, n.title);
        ask(kNpArtist, n.artist);
        ask(kNpAlbum, n.album_title);
    }
    for (int k = 0, m = bits & kSlotRows ? set_rows(n) : 0; k < m; k++)
        if (row_song(n, k)) {
            ask(kNextTitle, n.ahead[k].title);
            ask(kNextSub, n.ahead[k].artist);
        }
    if (bits & kSlotHero) {
        ask(kHeroTitle, n.title);
        ask(kHeroSub, n.artist);
        ask(kHeroSub, n.album_title);
    }
    return ok;
}

void Style::paint_np(Canvas& c) const
{
    const Roles& r = roles_;
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1);
    std::string fitted;
    paint_hot(c);
    paint_lyric(c);
    for (int i = 0; i < kNpSlots; i++) {
        Rect s = np_slot(i);
        const Slot& sl = slots_[i];
        const Now& n = sl.now;
        if (c.clip().intersect(np_words(i)).empty() || !t_owns(i, np_words(i)))
            continue;
        int oy = s.y0 - kNpLinesTop;
        auto one = [&](const TextStyle& st, const std::string& text, fx base, uint32_t rgb, int to) {
            if (c.clip().intersect(line_box(x0, x1, px_of(base) + oy, st.px, 0)).empty())
                return;
            int x = np_line(st, text, fitted, to);
            draw_line(c, st, fitted, x, px_of(base) + oy, rgb, false);
        };
        if (!n.valid) {
            one(kNpTitle, np_text(sl), tok::rail_npTitleBaseline, r.light, x1);
            one(kNpArtist, sl.card.subtext, tok::rail_npArtistBaseline, r.key, x1);
            continue;
        }
        one(kNpTitle, n.title, tok::rail_npTitleBaseline, r.light, x1);
        one(kNpArtist, n.artist, tok::rail_npArtistBaseline, r.key, x1);
        one(kNpAlbum, n.album_title, tok::rail_npAlbumBaseline, r.text2, np_times_x(sl));
        draw_tabular(c, kNpTimes, np_time(sl), x1, px_of(tok::rail_npAlbumBaseline) + oy, r.text2, true);
    }
}

int Style::tab_w64(const TextStyle& st, const std::string& s) const
{
    TextStyle t = st;
    t.tabular = true;
    return fonts_.run(t, s, Dir::Auto).width64;
}

int64_t Style::next_secs(const Slot& sl, int k, int64_t second) const
{
    const Now& n = sl.now;
    if (!n.next_timed || !row_song(n, k) || !n.ahead[k].timed || n.dur_ms <= 0)
        return -1;
    return (std::max<int64_t>(0, n.dur_ms - second * 1000) + n.ahead[k].offset) / 1000;
}

std::string Style::next_text(int64_t secs) { return format_time(secs * 1000); }

int Style::next_time_w(const Slot& sl, int k) const
{
    const Now& n = sl.now;
    if (!n.next_timed || !row_song(n, k) || !n.ahead[k].timed || n.dur_ms <= 0)
        return 0;
    return (tab_w64(kNpTimes, next_text((n.dur_ms + n.ahead[k].offset) / 1000)) + 63) / 64;
}

void Style::next_lines(Canvas& c, const Slot& sl, int k, int top, int tx, int x1, bool press) const
{
    const Roles& r = roles_;
    const Now& n = sl.now;
    auto ink = [&](uint32_t rgb) { return press ? r.on_key : rgb; };
    if (!row_song(n, k)) {
        const char* word = n.heard_n ? kHomeWord[kHomeRecent] : kEndWord;
        draw_line(c, kNextSub, n.count.empty() ? word : n.count, px_of(tok::rail_contentX0),
                  top + px_of(tok::rail_nextEndBaseline), ink(r.text2), false);
        return;
    }
    const NextRow& w = n.ahead[k];
    int tw = next_time_w(sl, k), cut = tw > 0 ? x1 - tw - px_of(tok::rail_timesGap) : x1;
    if (tw > 0)
        draw_tabular(c, kNpTimes, next_text(next_secs(sl, k, sl.second)), x1,
                     top + px_of(tok::rail_nextTitleBaseline), ink(r.text2), true);
    draw_high(c, kNextTitle, fit(kNextTitle, w.title, (cut - tx) * 64), tx, top + px_of(tok::rail_nextTitleBaseline),
              ink(r.light), px_of(tok::rail_nextTitleBaseline) - kNextDy);
    draw_line(c, kNextSub, fit(kNextSub, w.artist, (cut - tx) * 64), tx, top + px_of(tok::rail_nextSubBaseline),
              ink(r.text2), false);
}

Rect Style::target_rect(Target t) const { return target_rect(sides_[front_], t); }

Rect Style::target_rect(const Side& sd, Target t, Rect* whole) const
{
    auto cut = [whole](Rect at, Rect view) {
        if (whole)
            *whole = at;
        return at.intersect(view);
    };
    int x1 = px_of(tok::rail_contentX1), rail = px_of(tok::rail_x0);
    Screen s = (Screen)sd.screen;
    switch (t.hit) {
    case Hit::Hero:
        if (np_side(sd))
            return cut(np_art(), kScreen);
        if (lyric_side(sd))
            return cut({kScreen.x0, px_of(tok::rail_statusH), rail, px_of(tok::rail_homeItemsTop)}, kScreen);
        return home_drawn(sd, {kScreen.x0, px_of(tok::rail_homeCoverY), rail, px_of(tok::rail_homeItemsTop)}, whole);
    case Hit::Item: {
        int top = px_of(tok::rail_homeItemsTop) + t.n * px_of(tok::rail_homeItemH);
        int edge = home_edge(sd), text = px_of(tok::rail_homeLabelBaseline) + fonts_.descent(kHomeLabel.px);
        if (home_item(t.n + 1, edge) < home_item(t.n, edge) + text)
            return {};
        return home_drawn(sd, {kScreen.x0, top, rail, top + px_of(tok::rail_homeItemH)}, whole);
    }
    case Hit::Recent:
    case Hit::Pin:
        return t.n >= 0 && t.n < kRecentCells ? home_drawn(sd, cover_art(t.hit == Hit::Pin, t.n), whole) : Rect{};
    case Hit::Heard:
        return heard_side(sd) && t.n >= 0 && t.n < heard_count(heard_)
                   ? cut(heard_at(sd, t.n), {kScreen.x0, list_top(sd), rail, kScreen.y1})
                   : Rect{};
    case Hit::Row: {
        if (lyric_side(sd))
            return cut(lyric_rect(t.n), kScreen);
        int fy = fold_dy((int)(&sd - sides_), t.n, frame_now_);
        int y1 = pins(sd) && !pinned(sd, t.n) ? notes_y1(sd) : find_foot(sd);
        return cut({kScreen.x0, top_of(sd, t.n) + fy, rail, top_of(sd, row_next(sd, t.n)) + fy},
                   {kScreen.x0, list_top(sd), rail, y1});
    }
    case Hit::Tile: {
        if (pick_side(sd))
            return t.n >= 0 && t.n < pick_count(sd)
                       ? cut(pick_rect(sd, t.n), {kScreen.x0, list_top(sd), rail, kScreen.y1})
                       : Rect{};
        if (t.n < 0 || t.n >= kCtls || !(ctl_mask(sd) >> t.n & 1))
            return {};
        int side = (int)(&sd - sides_), y = ctl_top(sd), x = ctl_x(side, t.n, frame_now_) + kCtlSide / 2;
        int half = (ctl_at(side, kCtlMore, frame_now_) - ctl_at(side, 0, frame_now_)) / (kCtls - 1) / 2;
        half = s == Screen::Songs ? kCtlH : half;
        int place = queue_side(sd) ? queue_place(sd, t.n) : t.n;
        return cut({place ? x - half : kScreen.x0, y, t.n == kCtlMore ? rail : x + half, y + kCtlH},
                   {kScreen.x0, hero_end(sd), rail, kScreen.y1});
    }
    case Hit::Verb:
        if (lyric_side(sd))
            return cut(lyric_held(frame_now_), kScreen);
        return fold_side((int)(&sd - sides_)) && t.n >= 0 && t.n < fold_.v.n ? fold_row(t.n, frame_now_) : Rect{};
    case Hit::Next:
        if (!np_side(sd) || t.n < 0 || t.n >= kNextRows || !row_song(slots_[next_set()].now, t.n))
            return {};
        return cut(next_drawn(t.n, frame_now_), {kScreen.x0, kNextTop, rail, kNextFoot});
    case Hit::Header:
        if (queue_side(sd))
            return {kScreen.x0, px_of(tok::rail_statusH), rail, hero_end(sd)};
        if (hero_side(sd))
            return {px_of(tok::rail_homeTextX), px_of(tok::rail_statusH), x1,
                    px_of(tok::rail_homeArtistBaseline) + px_of(tok::rail_homeSubLine) +
                        px_of(tok::rail_titleBlockPad)};
        if (face_side(sd)) {
            int dy = face_dy(sd), x = sd.face_low ? px_of(tok::rail_homeTextX) : kScreen.x0;
            int top = sd.face_low ? hero_art().y0 : kNpLinesTop;
            return Rect{x, top + dy, rail, face_end(sd) + dy}.intersect({x, list_top(sd), rail, kScreen.y1});
        }
        return {kScreen.x0, px_of(tok::rail_statusH), rail, list_top(sd)};
    case Hit::Menu: {
        Rect r = tile_rect(t.n, frame_now_);
        return tile_at((r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, frame_now_) == t.n ? r : Rect{};
    }
    case Hit::Field:
        return search_side(sd) ? find_box(sd, t.n) : field_box(sd, t.n);
    case Hit::Choice:
        return value_spot(t.n);
    case Hit::Nine:
        return np_side(sd) && nine_on() && t.n >= 0 && t.n < kRecentCells &&
                       shown_.home.songs[(size_t)t.n].thing != Thing::None
                   ? nine_rect(np_art(), t.n)
                   : Rect{};
    case Hit::Device:
        if (dev_side(sd) && t.n >= kDevTiles)
            return cut(dev_sub_box(sd, t.n - kDevTiles, frame_now_), {kScreen.x0, list_top(sd), rail, kScreen.y1});
        return dev_side(sd) && t.n >= 0 && t.n < (int)devs_.size()
                   ? cut(dev_box(sd, t.n, frame_now_), {kScreen.x0, list_top(sd), rail, kScreen.y1})
                   : Rect{};
    case Hit::Column: {
        if (cols_side(sd) && curve_.on)
            return curve_rect(sd, t.n);
        if (!cols_side(sd) || t.n < 0 || t.n >= (int)cols_.cols.size())
            return {};
        Rect r = col_rect(sd, t.n);
        int half = px_of(tok::rail_eqGap) / 2, dy = col_scroll(sd, frame_now_);
        return cut({r.x0 - half, r.y0 - dy, r.x1 + half, kColRowsTop - dy},
                   {kScreen.x0, list_top(sd), rail, kScreen.y1});
    }
    default:
        return {};
    }
}

template <class F>
void Style::targets(const Side& sd, F&& f) const
{
    auto see = [&](const Target& t) {
        Rect whole, r = target_rect(sd, t, &whole);
        return !r.empty() && f(t, r, whole);
    };
    if (sd.screen == (int)Screen::Home) {
        if ((hero_src().now->valid || nothing(slots_[line_slot_])) && see({Hit::Hero, 0}))
            return;
        for (int i = 0; i < home_rows(); i++)
            if (see({Hit::Item, i}))
                return;
        for (bool pin : {true, false}) {
            RecentPart parts[kRecentDraws];
            for (int i = 0, n = recent_parts(pin, frame_now_, parts); i < n; i++) {
                Rect whole, r = part_rect(sd, parts[i], &whole);
                if (!r.empty() && f({pin ? Hit::Pin : Hit::Recent, place_of(covers(pin), parts[i].art), kNone,
                                     parts[i].art}, r, whole))
                    return;
            }
        }
        return;
    }
    if (np_side(sd)) {
        const Now& n = slots_[next_set()].now;
        if (lyf_.can && now_.valid && see({Hit::Hero, 0}))
            return;
        for (int i = 0; i < kRecentCells && tm_.to < 0; i++)
            if (see({Hit::Nine, i, kNone, shown_.home.songs[(size_t)i]}))
                return;
        for (int k = 0; k < kNextRows; k++)
            if (row_song(n, k) && see({Hit::Next, k, n.ahead[k].track}))
                return;
        return;
    }
    if (lyric_side(sd)) {
        if (lyr_.hold >= 0 && see({Hit::Verb, 0}))
            return;
        if (see({Hit::Hero, 0}) || !lyr_.on || !lyr_.text[lyr_.cur].timed)
            return;
        LyrAt row[kLyrSeen];
        for (int i = 0, n = lyric_seen(frame_now_, row, kLyrSeen); i < n; i++)
            if ((!i || row[i].line != row[i - 1].line) && see({Hit::Row, row[i].line}))
                return;
        return;
    }
    if (read_side(sd)) {
        see({Hit::Header, 0});
        return;
    }
    if (search_side(sd) && (see({Hit::Field, 1}) || see({Hit::Field, 0})))
        return;
    if ((!art_list(sd) && !text_list(sd)) || see({Hit::Header, 0}))
        return;
    if (pick_side(sd)) {
        for (int i = first_row(sd) * kPickAcross, n = std::min(pick_count(sd), i + kPickCells); i < n; i++)
            if (see({Hit::Tile, i}))
                return;
        return;
    }
    for (int i = 0; i < kCtls && ctl_h(sd); i++)
        if (see({Hit::Tile, i}))
            return;
    for (int i = 0; sd.screen == (int)Screen::View && sd.view && i < sd.view->fields; i++)
        if (see({Hit::Field, i}))
            return;
    if (cols_side(sd) && curve_.on) {
        for (int k = 0; k < kCurveTiles; k++)
            if (see({Hit::Column, kCurveTile + k}))
                return;
        for (int i = 0; i < (int)curve_.bands.size(); i++)
            if (see({Hit::Column, i}))
                return;
        if (see({Hit::Column, kCurveGraph}))
            return;
    }
    for (int i = 0; cols_side(sd) && i < (int)cols_.cols.size(); i++)
        if (see({Hit::Column, i}))
            return;
    for (int i = 0; dev_side(sd) && i < (int)devs_.size(); i++)
        if (see({Hit::Device, i}))
            return;
    for (int k = 0; dev_side(sd) && k < kDevSubs; k++)
        if (see({Hit::Device, kDevTiles + k}))
            return;
    for (int r = list_size(sd) - pins(sd); pins(sd) && r < list_size(sd); r++)
        if (see({Hit::Row, r}))
            return;
    int from = first_row(sd);
    for (int r = from - (part_of(sd, from) == SetRow::Tail), n = rows_shown(sd); r < n; r = row_next(sd, r))
        if (see({Hit::Row, r}))
            return;
    for (int i = 0, n = heard_side(sd) ? heard_count(heard_) : 0; i < n; i++)
        if (see({Hit::Heard, i, kNone, heard_[(size_t)i]}))
            return;
}

Target Style::hit(int x, int y) const { return hit(sides_[front_], x, y); }

Target Style::hit(const Side& sd, int x, int y) const
{
    Target out;
    targets(sd, [&](const Target& t, Rect r, const Rect&) {
        bool in = t.hit == Hit::Column && curve_.on ? curve_at(sd, x, y) == t.n
                                                    : x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1;
        if (in)
            out = t;
        return in;
    });
    return out;
}

#if FD_DEVCTL
namespace {

constexpr const char* kPullKeys[] = {kPullPair, kPullRx, kPullSearch, "question", kPullYes, kPullNo, "searching", ""};
constexpr uint64_t kPullHeadKey = std::size(kPullKeys) + 1;

uint64_t pull_key_of(const std::string& path)
{
    for (size_t i = 0; i < std::size(kPullKeys); i++)
        if (path == kPullKeys[i])
            return i + 1;
    if (path == kPullWay || path == kPullForget)
        return kPullHeadKey + (path == kPullWay ? 1 : 2);
    size_t n = path.size();
    if (n < 5)
        return std::hash<std::string>{}(path);
    return 0x10000 | std::strtoul((path.substr(n - 5, 2) + path.substr(n - 2)).c_str(), nullptr, 16);
}

}

#pragma GCC diagnostic push
#pragma GCC diagnostic error "-Wswitch"

uint16_t Style::dev_page_cls(const Side& sd) const
{
    auto all = [](PageId p) {
        uint16_t c = 0;
        for (int act = 0; act < 64; act++)
            if (uint16_t one = DevTree::cls_page((int)p, act); one != kClsUnclassed)
                c |= one;
        return c;
    };
    if (sign_page(sd))
        return kClsNet;
    if (sd.screen != (int)Screen::Shared)
        return 0;
    if (sd.page == PageId::Bt)
        return (uint16_t)(kClsBt | (eq_side(sd) ? all(PageId::Eq) : 0));
    return all(sd.page);
}

uint16_t Style::dev_row_cls(const Side& sd, int row, int& sheet) const
{
    if ((Screen)sd.screen == Screen::View) {
        sheet = view_item(sd, row);
        const View* v = sd.view.get();
        bool ask = v && v->ask >= 0 && sheet >= 0 && sheet < (int)v->words.size();
        return ask ? DevTree::cls_dialog(v->ask, v->words[(size_t)sheet].c_str()) : (uint16_t)kClsUnclassed;
    }
    const std::vector<SetRow>* rows = rows_at(sd);
    const SetRow* r = rows && row >= 0 && row < (int)rows->size() ? &(*rows)[(size_t)row] : nullptr;
    if (sheet_on() && r && r->verb >= 0) {
        sheet = r->verb;
        return kClsUnclassed;
    }
    if (set_side(sd))
        return !r                       ? (uint16_t)kClsUnclassed
               : r->key == kRowHead ? 0
               : r->key == kWifiKey ? kClsNet
                                    : DevTree::cls_setting(r->key);
    return dev_page_cls(sd);
}

uint16_t Style::dev_cls(const Side& sd, const Target& t, int& sheet) const
{
    uint16_t phone = shown_.now.phone ? kClsBt : 0;
    switch (t.hit) {
    case Hit::None:
        return kClsUnclassed;
    case Hit::Item:
    case Hit::Recent:
    case Hit::Pin:
    case Hit::Heard:
    case Hit::Nine:
    case Hit::Hero:
        return 0;
    case Hit::Next:
    case Hit::Menu:
        return phone;
    case Hit::Header:
        return page_side(sd, PageId::Bt) || page_side(sd, PageId::CompanionPair) ? kClsBt : 0;
    case Hit::Row:
        return dev_row_cls(sd, t.n, sheet);
    case Hit::Device:
        if (sheet_on() && t.n > kDevTiles) {
            sheet = t.n - kDevTiles - 1;
            return kClsUnclassed;
        }
        return kClsBt;
    case Hit::Column:
        return (uint16_t)(kClsVol | (page_side(sd, PageId::Bt) ? kClsBt : 0));
    case Hit::Tile:
        if (queue_side(sd))
            return DevTree::cls_sheet(t.n == kQueueSave    ? "add to playlist"
                                      : t.n == kQueueClear ? "clear now playing"
                                                           : "shuffle");
        if (ctl_h(sd))
            return t.n == kCtlNext   ? DevTree::cls_sheet("play next")
                   : t.n == kCtlAdd  ? DevTree::cls_sheet("add to now playing")
                   : t.n == kCtlPlay ? DevTree::cls_sheet("play")
                   : t.n == kCtlMore ? (uint16_t)0
                                     : DevTree::cls_sheet("shuffle");
        sheet = t.n;
        return kClsUnclassed;
    case Hit::Field:
        if (search_side(sd))
            return 0;
        [[fallthrough]];
    case Hit::Choice:
        sheet = t.n;
        return kClsUnclassed;
    case Hit::Verb:
        break;
    }
    if (t.n < 0 || t.n >= fold_.v.n)
        return lyric_side(sd) ? 0 : kClsUnclassed;
    switch (fold_.v.verb[t.n]) {
    case Verb::Play:
        return DevTree::cls_sheet("play");
    case Verb::Next:
        return DevTree::cls_sheet("play next");
    case Verb::Add:
        return DevTree::cls_sheet("add to now playing");
    case Verb::Shuffle:
        return DevTree::cls_sheet("shuffle");
    case Verb::Over:
        return DevTree::cls_sheet("start over");
    case Verb::Album:
        return DevTree::cls_sheet("go to album");
    case Verb::Artist:
        return DevTree::cls_sheet("go to artist");
    case Verb::Pin:
        return DevTree::cls_sheet("pin to quickplay");
    case Verb::Unpin:
        return DevTree::cls_sheet("unpin from quickplay");
    case Verb::Heart:
        return DevTree::cls_sheet(fold_.v.heart ? "remove from favorites" : "add to favorites");
    case Verb::Remove:
        return DevTree::cls_sheet("remove");
    case Verb::Up:
        return DevTree::cls_sheet("move up");
    case Verb::Down:
        return DevTree::cls_sheet("move down");
    case Verb::More:
        return 0;
    }
    return kClsUnclassed;
}

uint16_t Style::dev_tile_cls(int i) const
{
    if (pr_.power) {
        switch (pshow_.power[i]) {
        case PowerRow::ScreenOff:
            return 0;
        case PowerRow::Usb:
            return kClsUsb;
        case PowerRow::Suspend:
        case PowerRow::PowerOff:
        case PowerRow::Recovery:
        case PowerRow::Restart:
            return kClsPower;
        }
        return kClsUnclassed;
    }
    switch (pshow_.row[i]) {
    case PullRow::Bluetooth:
        return kClsBt;
    case PullRow::Shuffle:
        return shown_.now.phone ? kClsBt : 0;
    case PullRow::Bedtime:
        return kClsPower;
    case PullRow::Speed:
        return kClsData;
    }
    return kClsUnclassed;
}

uint64_t Style::dev_key(const Side& sd, const Target& t) const
{
    auto text = [](const std::string& s) { return (uint64_t)std::hash<std::string>{}(s); };
    auto art = [](const HomeArt& h) { return (uint64_t)h.thing << 32 | h.id; };
    switch (t.hit) {
    case Hit::None:
    case Hit::Hero:
    case Hit::Header:
        return 0;
    case Hit::Item:
        return (uint64_t)home_at(t.n) + 1;
    case Hit::Recent:
    case Hit::Pin:
    case Hit::Heard:
    case Hit::Nine:
        return art(t.art);
    case Hit::Next:
        return (uint64_t)t.song + 1;
    case Hit::Row:
        return row_mark(sd, t.n);
    case Hit::Device:
        return text(devs_[(size_t)dev_at_hit(t.n)].dev.path) + (uint64_t)(t.n < kDevTiles ? 0 : t.n - kDevTiles + 1);
    case Hit::Menu:
        return (pr_.on ? pr_.power ? 0x20 + (uint64_t)pshow_.power[t.n] : 0x10 + (uint64_t)pshow_.row[t.n]
                       : (uint64_t)wh_.rows.row[t.n]) + 1;
    case Hit::Verb:
        return lyric_side(sd) ? 1 : (uint64_t)fold_.v.verb[t.n] + 1;
    case Hit::Tile:
        if (ctl_h(sd))
            return (uint64_t)t.n + 1;
        return sd.view && t.n < (int)sd.view->words.size() ? text(sd.view->words[(size_t)t.n]) : 0;
    case Hit::Column:
    case Hit::Field:
    case Hit::Choice:
        return (uint64_t)t.n + 1;
    }
    return 0;
}

#pragma GCC diagnostic pop

template <class F>
void Style::dev_walk(bool off, int64_t now, F&& f) const
{
    const Side& sd = sides_[front_];
    int rail = px_of(tok::rail_x0), x1 = kScreen.x1, y1 = kScreen.y1;
    bool done = false;
    auto put = [&](DevSpot s) {
        if (done || (s.rect.empty() && !s.off))
            return;
        s.whole = s.whole.empty() ? s.rect : s.whole;
        s.cut = !s.off && !same_rect(s.whole, s.rect);
        s.x = (s.rect.x0 + s.rect.x1) / 2;
        s.y = (s.rect.y0 + s.rect.y1) / 2;
        done = f(s);
    };
    auto zone = [&](DevZone z, Rect r, bool press, uint16_t cls = 0, int n = -1, uint64_t key = 0) {
        DevSpot s;
        s.zone = z;
        s.n = n;
        s.key = key;
        s.whole = r;
        s.rect = r.intersect(kScreen);
        s.cls = cls;
        s.press = press;
        put(s);
    };
    auto page = [&](const Target& t, Rect r, const Rect& whole, bool press, bool turns = false) {
        DevSpot s;
        s.zone = DevZone::Page;
        s.hit = t.hit;
        s.n = t.n;
        s.key = dev_key(sd, t);
        s.rect = r;
        s.whole = whole;
        s.cls = dev_cls(sd, t, s.sheet);
        s.press = press;
        s.turns = turns;
        put(s);
    };
    auto units = [](int px) { return fx_div(fx_int(px), tok::u); };
    auto touch = [&](int x, int y) {
        Event e{Ev::TouchDown};
        e.px_x = fx_int(x);
        e.px_y = fx_int(y);
        e.ppu = tok::u;
        e.x = units(x);
        e.y = units(y);
        return e;
    };
    if (lk_.on ? !up_ || (!pr_.on && !lock_still()) : !drawn_ || busy() || view_held(now))
        return;
    if (lk_.on && !pr_.on) {
        zone(DevZone::Lock, {kScreen.x0, kScreen.y0, rail, y1}, false);
        return;
    }
    if (!lk_.on && keys_rest(now))
        zone(DevZone::Keys, {kScreen.x0, keys_.top, rail, y1}, true, kClsUnclassed);
    if (menu_up(now)) {
        for (int i = 0; i < wh_.rows.n; i++)
            page({Hit::Menu, i}, target_rect(sd, {Hit::Menu, i}).intersect(kScreen), tile_rect(i, now),
                 i != wh_.lit || !menu_dim(i), i != wh_.lit);
        zone(DevZone::Out, kScreen, true);
        return;
    }
    if (pr_.on) {
        int edge = pull_edge(now);
        if (pr_.close >= 0 || pr_.set >= 0 || power_busy() || (pr_.ask && (!qu_.in || qu_.lit >= 0)))
            return;
        if (Rect b = value_number(); !b.empty())
            zone(DevZone::Value, b, true, kClsUnclassed);
        for (int i = 0; (valuing() || qu_.v.form) && i < (int)qu_.words.size(); i++) {
            Target t{Hit::Choice, qu_.v.lead + i};
            Rect r = target_rect(sd, t);
            page(t, r, r, !qu_.v.form || !ask_flag(qu_.v.off, t.n));
        }
        if (valuing() && qu_.level)
            zone(DevZone::ChoiceRail, quest_tile(qu_, 0, edge), false, kClsUnclassed);
        for (int i = 0; pr_.ask && !qu_.value && !qu_.v.form && i < qu_.n; i++) {
            int item = qu_.v.lead + i;
            const char* word = item < (int)qu_.v.words.size() ? qu_.v.words[(size_t)item].c_str() : "";
            zone(DevZone::Ask, quest_tile(qu_, i, edge), true, DevTree::cls_dialog(qu_.v.ask, word), i,
                 (uint64_t)i + 1);
        }
        zone(pr_.ask ? DevZone::AskOut : DevZone::PullOut, {kScreen.x0, kScreen.y0, edge, y1}, true);
        if (pr_.ask ? qu_.full || qu_.scrolls : pr_.stop == 2)
            zone(DevZone::Scroll, {std::max(edge, kScreen.x0), px_of(tok::rail_statusH), rail, y1}, false);
        if (!pr_.ask && pr_.stop == 2) {
            if (PullCard c = pull_card(now); c.on && edge <= kScreen.x0)
                zone(DevZone::PullCard, {px_of(tok::rail_focusX), kCardY, c.right, kCardFoot}, true);
            int top = px_of(tok::rail_textTop), pitch = px_of(tok::rail_textPitch), s = px64(pr_.sc.pos());
            if (pr_.mode != PullMode::List && edge <= kScreen.x0)
                zone(DevZone::PullRow, {kScreen.x0, px_of(tok::rail_statusH), x1, top}, true, kClsBt, -1, kPullHeadKey);
            for (int i = 0; edge <= kScreen.x0 && pl_[kPlD].whole && i < (int)pshow_.dev.size(); i++) {
                Rect r{std::max(edge, kScreen.x0), top + i * pitch - s, x1, top + (i + 1) * pitch - s};
                DevSpot d;
                d.zone = DevZone::PullRow;
                d.n = i;
                d.key = pull_key_of(pshow_.dev[(size_t)i].path);
                d.whole = r;
                d.rect = r.intersect({kScreen.x0, top, x1, kCardY});
                d.off = d.rect.empty();
                d.rect = d.off ? r : d.rect;
                d.cls = kClsBt;
                d.press = pshow_.dev[(size_t)i].taps;
                bool both = pshow_.dev[(size_t)i].kind == PullKind::Both;
                for (int half = 0; (off || !d.off) && half <= both; half++) {
                    DevSpot h = d;
                    if (both) {
                        h.key = pull_key_of(half ? kPullNo : kPullYes);
                        (half ? h.rect.x0 : h.rect.x1) = kMenuHalf;
                        (half ? h.whole.x0 : h.whole.x1) = kMenuHalf;
                    }
                    put(h);
                }
            }
        } else if (!pr_.ask) {
            Rect bar = pull_bar();
            if (!pr_.power)
                zone(DevZone::PullBar, {edge, bar.y0, x1, bar.y1}, true);
            for (int i = 0; i < wh_.rows.n; i++) {
                DevSpot d;
                d.zone = DevZone::PullTile;
                d.hit = Hit::Menu;
                d.n = i;
                d.key = dev_key(sd, {Hit::Menu, i});
                d.whole = tile_rect(i, now);
                d.rect = target_rect(sd, {Hit::Menu, i}).intersect(kScreen);
                d.cls = dev_tile_cls(i);
                d.press = true;
                d.turns = i != wh_.lit;
                put(d);
            }
        }
        zone(DevZone::PullDrag, {std::max(edge, kScreen.x0), kScreen.y0, x1, y1}, false);
        return;
    }
    if (fold_.on) {
        for (int i = 0; !fold_.stay && !fold_.more && !fold_closing() && i < fold_.v.n; i++)
            page({Hit::Verb, i}, fold_row(i, now).intersect(kScreen), fold_row(i, now), true);
        zone(DevZone::Out, kScreen, true);
        return;
    }
    for (Rect r : {form_rect(now), tab_box(now)})
        if (Form k = r.empty() ? Form::None : form_hit(touch((r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2), now);
            k != Form::None)
            zone(DevZone::Tab, r, true, 0, (int)k, (uint64_t)k);
    int left = 0, right = x1, low = y1;
    while (left < x1 && edge_band(units(left)) == Gesture::Edge::Left)
        left++;
    while (right > 0 && edge_band(units(right - 1)) == Gesture::Edge::Right)
        right--;
    while (low > 0 && low_band(units(low - 1)))
        low--;
    if (pull_band(touch(x1 - 1, kScreen.y0), now))
        zone(DevZone::PullBand, {right, kScreen.y0, x1, kPullY1}, false);
    if (edge_down(touch(0, y1 / 2)))
        zone(DevZone::Left, {kScreen.x0, kScreen.y0, left, low}, false);
    if (edge_down(touch(x1 - 1, y1 / 2)))
        zone(DevZone::Right, {right, kPullY1, x1, low}, false);
    if (edge_down(touch(x1 / 2, y1 - 1)))
        zone(DevZone::Low, {left, low, right, y1}, false);
    if (page_rest()) {
        zone(DevZone::Shared, kScreen, true, kClsUnclassed);
        return;
    }
    uint16_t phone = shown_.now.phone ? kClsBt : 0;
    if (np_side(sd) && tm_.to < 0 && rv_.at < 0 && now_.seekable && !now_.seek)
        zone(DevZone::Seek, {right, kScreen.y0, x1, low}, false, phone);
    if (pre_on() && bar_open())
        zone(DevZone::Pre, {rail, kScreen.y0, x1, y1}, false, kClsVol);
    if (scrub_list(sd))
        zone(DevZone::Letters, {right, kScreen.y0, x1, y1}, false);
    for (size_t i = 0; map_side(sd) && i < set_secs_.size(); i++) {
        int row = set_secs_[i], y = i ? map_y(set_tops_[(size_t)row]) : kScreen.y0;
        int foot = i + 1 < set_secs_.size() ? map_y(set_tops_[(size_t)set_secs_[i + 1]]) : y1;
        zone(DevZone::Map, {rail, y, x1, foot}, true, 0, (int)i, id_of(sd, row));
    }
    if (bar_open()) {
        int row = bar_row(sd), none = -1;
        Item it;
        if (Rect r = target_rect(sd, {Hit::Row, row}); list_item(sd, row, it) && !it.value.empty() && !r.empty())
            zone(DevZone::Value, {bar_value_x(it), r.y0, r.x1, r.y1}, true, dev_row_cls(sd, row, none), row,
                 row_mark(sd, row));
    }
    bool columns = col_open() && !viewing(), sheet = sheet_on(), bar = bar_open();
    bool typed = viewing() && sd.view && sd.view->edit >= 0;
    targets(sd, [&](const Target& t, Rect r, const Rect& whole) {
        bool press = t.hit != Hit::Row || pressable(sd, t.n);
        if (bar || columns) {
            press = eq_takes(t);
        } else if (t.hit != Hit::Header) {
            if (sheet)
                press = press && t.hit == Hit::Row;
            else if (typed)
                press = press && (t.hit == Hit::Row || t.hit == Hit::Field);
        }
        page(t, r, whole, press);
        return done;
    });
    bool lists = sd.screen != (int)Screen::Home && !np_side(sd) && !pick_side(sd) && (art_list(sd) || text_list(sd));
    int first = lists ? first_row(sd) : 0, last = lists ? rows_shown(sd) : 0;
    for (int r = 0, n = lists && off ? list_size(sd) - pins(sd) : 0; r < n && !done; r = row_next(sd, r)) {
        if (row_next(sd, r) > first && r < last)
            continue;
        DevSpot s;
        s.zone = DevZone::Page;
        s.hit = Hit::Row;
        s.n = r;
        s.key = row_mark(sd, r);
        s.rect = s.whole = {kScreen.x0, top_of(sd, r), rail, top_of(sd, row_next(sd, r))};
        s.cls = dev_row_cls(sd, r, s.sheet);
        s.press = pressable(sd, r);
        s.off = true;
        put(s);
    }
    if (scrolls(sd) && limit_of(sd) > 0) {
        int top = sd.screen == (int)Screen::Home ? px_of(tok::rail_statusH) : list_top(sd);
        zone(DevZone::Scroll, {kScreen.x0, top, rail, y1}, false);
    }
    if (bar || sheet || columns || typed)
        zone(DevZone::Out, kScreen, true, bar || columns ? dev_page_cls(sd) : 0);
}

bool Style::dev_takes(const DevSpot& s, int x, int y) const
{
    const Side& sd = sides_[front_];
    if (s.off || !s.press)
        return false;
    if (s.zone == DevZone::Page && s.hit == Hit::Column && curve_.on)
        return curve_at(sd, x, y) == s.n;
    return x >= s.rect.x0 && x < s.rect.x1 && y >= s.rect.y0 && y < s.rect.y1;
}

DevSpot Style::dev_spot_at(int x, int y, int64_t now) const
{
    DevSpot out;
    dev_walk(false, now, [&](const DevSpot& s) {
        bool in = dev_takes(s, x, y);
        if (in)
            out = s;
        return in;
    });
    return out;
}

void Style::dev_spots(bool off, int64_t now, const DevSee& see) const
{
    dev_walk(off, now, [&](DevSpot s) {
        if (s.press && !s.off) {
            DevSpot top = dev_spot_at(s.x, s.y, now);
            s.under = top.zone != s.zone || top.hit != s.hit || top.n != s.n;
        }
        see(s);
        return false;
    });
}

int Style::dev_first() const
{
    const Side& sd = sides_[front_];
    bool lists = sd.screen != (int)Screen::Home && !np_side(sd) && !pick_side(sd) && (art_list(sd) || text_list(sd));
    return lists && list_size(sd) > 0 ? first_row(sd) : -1;
}

void Style::dev_touch(const Event& e, int64_t now)
{
    if (e.kind != Ev::TouchDown && e.kind != Ev::TouchUp)
        return;
    Event p = std_event(e);
    dev_at_ = dev_spot_at(p.px_x >> kFxBits, p.px_y >> kFxBits, now);
    if (e.kind == Ev::TouchUp)
        return;
    dev_from_ = dev_at_;
    dev_down_ = dev_took_.n;
    dev_say(DevDid::Down, dev_from_.zone, dev_from_, now);
}

void Style::dev_did(DevDid did, DevZone by, int64_t now)
{
    bool runs = did == DevDid::Drag && dev_took_.did == did && dev_took_.by == by && dev_took_.n > dev_down_;
    if (!runs)
        dev_say(did, by, dev_from_, now);
}

void Style::dev_tap(int64_t now)
{
    if (dev_at_.zone != DevZone::None)
        dev_say(DevDid::Tap, dev_at_.zone, dev_at_, now);
}

void Style::dev_say(DevDid did, DevZone by, const DevSpot& s, int64_t now)
{
    dev_took_ = {dev_took_.n + 1, did, by, s, now};
}
#endif

}
