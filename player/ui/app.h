#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "../core/gesture.h"
#include "../core/input.h"
#include "../core/log.h"
#include "../core/press.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/compose.h"
#include "../gfx/font.h"
#include "../gfx/present.h"
#include "../gfx/mip.h"
#include "../gfx/warp.h"
#include "../gfx/glyph.h"
#include "../board/board.h"
#include "../bt/btart.h"
#include "../bt/guard.h"
#include "../lib/cardlog.h"
#include "../lib/listenlog.h"
#include "../lib/listensum.h"
#include "../lib/lyricfind.h"
#include "../lib/tagfind.h"
#include "../lib/updview.h"
#include "../lib/svcplay.h"
#include "../lib/tagjob.h"
#include "../link/library.h"
#include "../link/server.h"
#include "../sys/jackwatch.h"
#include "../sys/sleeprun.h"
#ifdef FD_GL
#include "../gfx/glpan.h"
#endif
#ifdef FD_BOARD_A105
#include "../sys/boottarget.h"
#endif
#ifdef FD_GL
#include "gllower.h"
#include "glroles.h"
#endif
#include "btpage.h"
#include "btstate.h"
#include "hub.h"
#include "albcol.h"
#include "artplaces.h"
#include "appspage.h"
#include "backend.h"
#include "busydots.h"
#include "detail.h"
#include "eqpage.h"
#include "frame.h"
#include "hud.h"
#include "keyboard.h"
#include "ledpage.h"
#include "lock.h"
#include "lyroff.h"
#include "navbar.h"
#include "nowplaying.h"
#include "overlay.h"
#include "pageid.h"
#include "pagemove.h"
#include "pages.h"
#include "picker.h"
#include "pledit.h"
#include "pulldown.h"
#include "marks.h"
#include "player.h"
#include "seekramp.h"
#include "prefs.h"
#include "switchset.h"
#include "quickplay.h"
#include "radiomodel.h"
#include "radiopage.h"
#include "reader.h"
#include "rowdesc.h"
#include "saver.h"
#include "settings.h"
#include "streampage.h"
#include "style.h"
#include "scrobview.h"
#include "svclogin.h"
#include "svcpage.h"
#include "syncmodel.h"
#include "syncold.h"
#include "syslink.h"
#include "tiles.h"
#include "usbdacpage.h"
#include "webmodel.h"
#include "wifipage.h"

namespace fd {

enum class Phase { HomeEnter, Home, HomeExit, PageEnter, Page, PageExit, NpEnter, Np, NpExit };
enum class Over { None, Sheet, Dialog, Jump, Volume, Keyboard, PullDown, Guard, Adjust, Picker };
enum class WakeBy : uint8_t { Frame, Pair, Time, Second, Font, Art, Sound, Other, Busy, Count };
enum class StoreForm { Usb, Formatting, WorkingUsb, WorkingCard, Mounting };
constexpr uint8_t kIdleInput = 1, kIdleFinger = 2, kIdleSettle = 4, kIdleOver = 8, kIdleHome = 16, kIdlePage = 32,
                  kIdleNp = 64, kIdleSaver = 128;

struct WordPath {
    fx x0 = 0, s0 = kOne, x1 = 0, s1 = kOne;
    bool on = false;
    fx r0 = fx_int(kPortraitW), r1 = fx_int(kPortraitW);
    fx track = 0, from = kOne, full = 0;
    bool operator==(const WordPath& o) const
    {
        return on == o.on &&
               (!on || (x0 == o.x0 && s0 == o.s0 && x1 == o.x1 && s1 == o.s1 && r0 == o.r0 && r1 == o.r1 &&
                        track == o.track && from == o.from));
    }
};

bool card_rel(const std::string& rel);
bool area_target(const Snapshot& lib, bool album, uint32_t index);
Canvas origin_canvas(const Canvas& c, int ox, int oy);

enum class DelWhy : uint8_t { Ok, Changed, Card, ReadOnly, Missing, Count, Cue, Path, Running };

struct SyncPass;
struct Took;

enum class ListEdit : uint8_t {
    Ok,
    Card,
    ReadOnly,
    AreaReadOnly,
    FavsUnreadable,
    DislikesUnreadable,
    Unreadable,
    FavsFull,
    DislikesFull,
    Full,
    NoSongs,
    Failed,
    Gone,
    End
};

enum class FirstStep : uint8_t { Welcome, Wifi, Date, Updates, Online, Home, Color, Done };

struct StackEntry {
    PageId id = PageId::Hub;
    bool from = false, homed = false;
    PageId src = PageId::Hub;
    int pivot = -1;
    std::string word;
    int row = -1;
    std::string row_word;
    uint32_t album = kNone;
    bool tile = false;
    uint64_t key = 0;
    int view_pivot = 0, view_focus = -1;
    pos64 view_off = 0;
    uint32_t serial = 0;
};

struct BandStep {
    std::string text;
    bool count = false;
};

struct BusyBand {
    BandStep step;
    int fill = -2;
    int64_t next = 0, t0 = -1, text_at = 0;
};

const char* phase_name(Phase p);

struct QpRows {
    int a = 0, z = 0;
};

struct PanForm {
    MipForm qp = MipForm::Bilinear, menu = MipForm::Bilinear;
    fx sw = kMipSwitch;
    bool near_move = board::kPanNearMove;
};

struct SleepFacts {
    bool flag = board::kIdleSleep, started = false, lost = false, lost_held = false, disabled = false, cable = true, usb_audio = false;
    bool link_hold = false, ride = false, loud_hold = false;
    bool lpa_on = false, lpa_ready = false, installing = false;
    bool route_up = false, jack_in = false, route_kept = false, rested = false;
    bool menu_wait = false, menu_pending = false, running = false;
    bool display_down = false, net_busy = false, bt_busy = false, key_down = false;
    int64_t input_at = -1;
};

struct PreloadFacts {
    bool cable = false, mtp = false, usb_audio = false;
};

const char* sleep_block_name(SleepBlock b);

constexpr int64_t kPreloadIdleMs = 5000;
constexpr int kPreloadGapMs = 50;
constexpr int kEdgeIdleGapMs = 16;
constexpr int64_t kSleepAlarmFloorMs = 15000, kSleepSaidMs = 30000, kWakePressMs = 1500;
constexpr int64_t kHeatLitMs = 10000;
constexpr int64_t kEqWaitMs = 3000;
constexpr int64_t kPageHoldTailMs = 30000;
constexpr int64_t kPageHoldGiveUpMs = 45000;
constexpr int64_t kJackSettleMs = 500;
constexpr int64_t kMvRandWaitMs = 1000;
constexpr int64_t kLyrOffsetSaveMs = 1000;
constexpr LogBy kPrefsApplied = LogBy::Unknown;
constexpr const char* kFavsUnreadable = "favorites unreadable";
constexpr const char* kDislikesUnreadable = "dislikes unreadable";
constexpr const char* kPlaylistUnreadable = "playlist unreadable";
constexpr const char* kFavsFull = "favorites full";
constexpr const char* kDislikesFull = "dislikes full";
constexpr const char* kPlaylistFull = "playlist full";
constexpr const char* kFavsUnchanged = "favorites not changed";
constexpr const char* kQueueUnchanged = "queue not changed";
constexpr const char* kAddToast = "Songs added to now playing.";
constexpr const char* kPlayNextToast = "Playing next.";
constexpr const char* kPinToast = "Pinned to Quickplay.";
constexpr const char* kUnpinToast = "Unpinned from Quickplay.";
constexpr const char* kDownloadsUnchanged = "downloads not changed";
constexpr const char* kSignOutNotDone = "not signed out";
constexpr int64_t kBootAnswerMs = 150;
constexpr int64_t kHoldCapMs = Saver::kHoldCapMs;
constexpr int64_t kNpStartBound = 336;
constexpr int64_t kStartPostponeSlackMs = 100;
constexpr int64_t kArtHoldMs = 587;
constexpr int64_t kAheadReadMs = 1000;
constexpr int64_t kSaverGroundLeadMs = 1000, kSaverDrawMs = 40, kSaverAheadMs = 250;
constexpr int64_t kNpReturnMs = (int64_t)(tok::settings_npReturn >> kFxBits) * 1000;
constexpr int64_t kAheadBackoffMs = 32000;
constexpr long kAheadLogStepKb = 1024;
constexpr size_t kWarmBacklog = 128;
constexpr int64_t kGlideAskNs = 2000000;
constexpr size_t kWarmIdleCap = 1024;
constexpr int kNpBandRows = 16;
constexpr const char* kEqNotFound = "eq not found";
constexpr const char* kVolumeLowered = "volume lowered";
constexpr const char* kListsNone = "now playing saved";

enum class OpFamily : uint8_t {
    Home,
    HomeItems,
    Move,
    MoveBands,
    MoveLeaveBands,
    Np,
    Overlay,
    Hud,
    MoveRows,
    Adjust,
    Mv,
    NpParts,
    MoveHead,
    Setup,
    MoveChrome,
    MoveHome,
    Style,
    Nav,
    MoveSubs,
    NpLyr,
    MoveWord,
    ListInk,
    MovePane,
    MoveMv,
    Ground,
    Count
};

struct OpIds {
    uint16_t first = 0, count = 0;

    constexpr uint16_t end() const { return (uint16_t)(first + count); }
    constexpr bool has(uint16_t id) const { return id >= first && id < end(); }
    constexpr bool apart(OpIds o) const { return end() <= o.first || o.end() <= first; }
};

inline constexpr OpIds kOpIds[(int)OpFamily::Count] = {{1, 15},   {16, 64}, {1, 15},   {16, 12},
                                                       {28, 12},  {40, 40}, {80, 48},  {128, 32},
                                                       {160, 4},  {164, 16}, {180, 92}, {252, Frame::kOps},
                                                       {252 + Frame::kOps, 1}, {253 + Frame::kOps, 5},
                                                       {258 + Frame::kOps, 2 * (Chrome::kMaxLabels + 2)},
                                                       {294 + Frame::kOps, 23}, {317 + Frame::kOps, Frame::kOps},
                                                       {317 + 2 * Frame::kOps, 9}, {326 + 2 * Frame::kOps, 16},
                                                       {342 + 2 * Frame::kOps, NowPlaying::kLyrQuads},
                                                       {342 + 2 * Frame::kOps + NowPlaying::kLyrQuads, 22},
                                                       {364 + 2 * Frame::kOps + NowPlaying::kLyrQuads, 61},
                                                       {425 + 2 * Frame::kOps + NowPlaying::kLyrQuads, 1},
                                                       {426 + 2 * Frame::kOps + NowPlaying::kLyrQuads, 93},
                                                       {519 + 2 * Frame::kOps + NowPlaying::kLyrQuads, 1}};
inline constexpr OpFamily kHomeOps[] = {OpFamily::Home, OpFamily::HomeItems, OpFamily::Overlay, OpFamily::Hud,
                                        OpFamily::Adjust};
inline constexpr OpFamily kMoveOps[] = {OpFamily::Move,     OpFamily::MoveBands, OpFamily::MoveLeaveBands,
                                        OpFamily::Np,       OpFamily::Overlay,   OpFamily::Hud,
                                        OpFamily::MoveRows, OpFamily::Adjust,    OpFamily::NpParts,
                                        OpFamily::MoveHead, OpFamily::MoveChrome, OpFamily::MoveHome,
                                        OpFamily::MovePane, OpFamily::MoveSubs,  OpFamily::Nav,
                                        OpFamily::NpLyr,    OpFamily::MoveWord};
inline constexpr OpFamily kMvOps[] = {OpFamily::Np, OpFamily::Mv};
inline constexpr OpFamily kMoveMvOps[] = {OpFamily::Move,     OpFamily::MoveBands,  OpFamily::MoveLeaveBands,
                                          OpFamily::Np,       OpFamily::Overlay,    OpFamily::MoveRows,
                                          OpFamily::NpParts,  OpFamily::MoveHead,   OpFamily::MoveChrome,
                                          OpFamily::MoveHome, OpFamily::MovePane,   OpFamily::MoveSubs,
                                          OpFamily::Nav,      OpFamily::NpLyr,      OpFamily::MoveWord,
                                          OpFamily::MoveMv};
inline constexpr OpFamily kVolMvOps[] = {OpFamily::Np, OpFamily::Mv, OpFamily::Hud};
inline constexpr OpFamily kPanMvOps[] = {OpFamily::Home, OpFamily::HomeItems, OpFamily::MoveMv};
inline constexpr OpFamily kListMvOps[] = {OpFamily::ListInk, OpFamily::Nav, OpFamily::MoveMv};
inline constexpr OpFamily kOverMvOps[] = {OpFamily::Np, OpFamily::Mv, OpFamily::Overlay, OpFamily::Adjust,
                                          OpFamily::NpLyr, OpFamily::Nav};
inline constexpr OpFamily kStyleOps[] = {OpFamily::Style, OpFamily::Ground};

constexpr OpIds op_ids(OpFamily f) { return kOpIds[(int)f]; }

template <size_t N> constexpr bool op_ids_apart(const OpFamily (&fs)[N])
{
    for (size_t i = 0; i < N; i++) {
        if (op_ids(fs[i]).count > Frame::kOps)
            return false;
        for (size_t j = i + 1; j < N; j++)
            if (!op_ids(fs[i]).apart(op_ids(fs[j])))
                return false;
    }
    return true;
}

static_assert(op_ids_apart(kHomeOps) && op_ids_apart(kMoveOps) && op_ids_apart(kMvOps) && op_ids_apart(kVolMvOps) &&
                  op_ids_apart(kMoveMvOps) && op_ids_apart(kPanMvOps) && op_ids_apart(kListMvOps) &&
                  op_ids_apart(kOverMvOps) && op_ids_apart(kStyleOps),
              "the op id blocks of one frame do not overlap and each fits the op cap");
static_assert(Saver::kMvTail + 1 + VolumeHud::kParts < Frame::kOps, "the volume overlay ops leave the mv ground room");

constexpr uint16_t kPgStrip0 = kJumpLetter + 1, kPgStrips = 24;
constexpr uint16_t kNpStrip0 = kPgStrip0 + kPgStrips, kNpStripIds = 24;

enum class LayerBlock : uint8_t {
    Home,
    HomeItems,
    Move,
    Overlay,
    Hud,
    Band,
    Adjust,
    Saver,
    Tail,
    Pivot,
    Np,
    NpStrip,
    Mv,
    QpPage,
    HomeParts,
    Setup,
    Press,
    Sys,
    Lock,
    Style,
    Read,
    Nav,
    Lift,
    Word,
    ListStep,
    SheetRows,
    ListInk,
    ListArt,
    JumpLetter,
    NpLyr,
    PgStrip,
    Count
};

inline constexpr OpIds kLayerIds[(int)LayerBlock::Count] = {{1, 15},   {kLayerItem, 18}, {32, 32}, {64, 16},
                                                            {128, 32}, {160, 2},  {164, 16}, {192, 82},
                                                            {80, 16},  {96, 16},  {112, 16}, {kNpStrip0, kNpStripIds},
                                                            {382, 42}, {180, 8},  {188, 3},  {347, 2},
                                                            {274, 11}, {285, 8},  {293, 6},  {349, 12},
                                                            {kReadPage0, kReadPages}, {364, 2}, {424, 6},
                                                            {313, 20}, {333, 6},   {339, 1},  {kListInk, 1},
                                                            {kListArt, kListArts}, {kJumpLetter, 1},
                                                            {kNpLyr0, kNpLyrs}, {kPgStrip0, kPgStrips}};

constexpr OpIds layer_ids(LayerBlock b) { return kLayerIds[(int)b]; }

static_assert(layer_ids(LayerBlock::Style).first == style::kStyP0 &&
                  layer_ids(LayerBlock::Style).count == style::kStyIds &&
                  style::kStyGlass == style::kStyP0 + style::kStyIds - 1,
              "the style layers are the Style block");

static_assert(layer_ids(LayerBlock::Setup).first == kSetupPage && layer_ids(LayerBlock::Setup).count == 2 &&
                  kSetupPanel == kSetupPage + 1,
              "the setup layers are the Setup block");
static_assert(op_ids(OpFamily::Setup).first == kSetupOpPage && op_ids(OpFamily::Setup).count == 5 &&
                  kSetupOpToast == kSetupOpPage + 4,
              "the setup ops are the Setup op block");

constexpr bool layer_in(LayerBlock b, uint16_t id) { return layer_ids(b).has(id); }

constexpr bool move_block(uint16_t id)
{
    return layer_in(LayerBlock::Move, id) || layer_in(LayerBlock::NpStrip, id) || layer_in(LayerBlock::PgStrip, id);
}

constexpr bool layer_ids_apart()
{
    for (int i = 0; i < (int)LayerBlock::Count; i++)
        for (int j = i + 1; j < (int)LayerBlock::Count; j++)
            if (!kLayerIds[i].apart(kLayerIds[j]))
                return false;
    return true;
}

static_assert(layer_ids_apart() && kLayerIds[0].first > 0, "the layer id blocks do not overlap and none holds id 0");
static_assert(layer_in(LayerBlock::Tail, kTailToast) && layer_in(LayerBlock::Tail, kTailToastGlow) &&
                  layer_in(LayerBlock::Tail, kTailProbe),
              "the painted tail layers sit in the Tail block");
static_assert(layer_in(LayerBlock::Pivot, kPivHead) && layer_in(LayerBlock::Pivot, kPivGround) &&
                  layer_in(LayerBlock::Pivot, kPivArt),
              "the pivot switch layers sit in the Pivot block");
constexpr uint16_t kRestPage = 109, kRestGround = 110, kPageList = 111;
static_assert(layer_in(LayerBlock::Pivot, kRestPage) && layer_in(LayerBlock::Pivot, kRestGround) &&
                  layer_in(LayerBlock::Pivot, kPageList) && kRestPage > kPivStripF,
              "the rest frame layers sit in the Pivot block past the pivot switch layers");
constexpr uint16_t kOvRows = 339;
static_assert(layer_in(LayerBlock::SheetRows, kOvRows), "a scrolling sheet's rows are the SheetRows block");
constexpr uint16_t kPressHalo = 274, kPressStep = 276, kPressRingHalo = 279, kPressRingDisc = 280, kPressOver = 281,
                   kPressCell = 283;
constexpr int kPressStepIds = 3, kPressStepPart = kPressStep - kPressHalo, kPressParts = 11, kPressRings = 3;
static_assert(layer_ids(LayerBlock::Press).first == kPressHalo && kPressStep == kPressHalo + 2 &&
                  kPressRingHalo == kPressStep + kPressStepIds && kPressOver == kPressRingDisc + 1 &&
                  kPressCell == kPressOver + 2 && layer_ids(LayerBlock::Press).count == kPressParts,
              "the press layers fill the Press block: two halos, the steps, the ring parts, two over parts, two cells");
constexpr int kPulsePart = kPressOver - kPressHalo;
static_assert(RingRow::kRings <= kPressRings, "a ring row's rings lit at once fit the ring layers");
static_assert(2 * (int64_t)tok::vol_glowRing * std::max(tok::detailRing, tok::detailBlockRing) / tok::vol_ring <
                  tok::detailRingGap,
              "the press halos of two rings side by side do not meet");
constexpr int kHomeRanks = 9;
static_assert(2 * kHomeRanks <= layer_ids(LayerBlock::HomeItems).count,
              "every Home rank has its name and subtitle layers in the Home items block");
constexpr bool press_cover(uint16_t id)
{
    return id < kPressStep || (id >= kPressRingHalo && id < kPressOver) ||
           (id >= kPressCell && id < kPressHalo + kPressParts);
}
constexpr uint16_t kLiftRow = 424;
constexpr int kLiftScan = 4, kLiftFades = 2, kLiftRows = kLiftScan + kLiftFades;
constexpr int kPressAll = kPressParts + kLiftRows;
static_assert(layer_ids(LayerBlock::Lift).first == kLiftRow && layer_ids(LayerBlock::Lift).count == kLiftRows,
              "the lift rows are the Lift block: a layer for each row in play (live, previous and two rest rows) "
              "and a whole one more for each of the two that fade");
constexpr uint16_t kListStep = 333;
constexpr int kListSteps = 6, kStepPart = kPressAll, kPartsAll = kPressAll + kListSteps, kListStepOps = 30;
static_assert(layer_ids(LayerBlock::ListStep).first == kListStep && layer_ids(LayerBlock::ListStep).count == kListSteps,
              "the list steps are the ListStep block: the live and previous rows' title and ring steps and the "
              "version's rest and focus rows");
constexpr int kFadeRows = 2, kLitRows = 1, kEqHeads = 2, kWholeRows = 4, kRestSteps = kFadeRows + 1 + kLitRows;
static_assert(kFadeRows + kLitRows + kEqHeads <= kListSteps && kFadeRows + kWholeRows <= kListSteps,
              "a scroll has a step layer for each row that fades, is lit or is an EQ head, and for each fading row "
              "and each row drawn whole");
static_assert(kRestSteps <= kPressStepIds + 1,
              "a page at rest has a step layer for the live, previous, resting and lit rows, the last one a list step");
constexpr int kStepStrips = 3, kStepRowOps = 1 + kStepStrips, kGlowOps = 2, kListPartOps = 8, kCellOps = 2,
              kFocusSides = 3;
static_assert((kFadeRows + kLitRows + kEqHeads) * kStepRowOps + kStepStrips + kGlowOps <= kListStepOps,
              "the draws of a settings or EQ list in a scroll");
static_assert(kFadeRows * 3 + 2 + kWholeRows * 2 + 1 + kListPartOps <= kListStepOps,
              "the draws of a list in a scroll: fading rows, the resting row, whole rows, the top strip, press parts");
static_assert(kWholeRows * 2 + kFadeRows * kFocusSides + 1 + kFocusSides + kCellOps <= kListStepOps,
              "the draws of a grid in a scroll: whole rows, the two focus boxes, the top strip, the cell glows");
constexpr uint16_t press_id(int k)
{
    return (uint16_t)(k < kPressParts ? kPressHalo + k
                      : k < kPressAll ? kLiftRow + k - kPressParts
                                      : kListStep + k - kPressAll);
}
constexpr int press_part_of(uint16_t id)
{
    return layer_in(LayerBlock::Lift, id)       ? kPressParts + id - kLiftRow
           : layer_in(LayerBlock::ListStep, id) ? kStepPart + id - kListStep
                                                : id - kPressHalo;
}
constexpr bool press_layer(uint16_t id)
{
    return layer_in(LayerBlock::Press, id) || layer_in(LayerBlock::Lift, id) || layer_in(LayerBlock::ListStep, id);
}
template <class P, class = void> inline constexpr bool kRestFramed = false;
template <class P> inline constexpr bool kRestFramed<P, std::void_t<decltype(P::kRestFrame)>> = P::kRestFrame;
static_assert(layer_ids(LayerBlock::Nav).first == kNavBand && layer_ids(LayerBlock::Nav).count == 2 &&
                  kNavGlyphs == kNavBand + 1,
              "the nav band and the nav glyphs are the Nav block");
static_assert(NavBar::Custom + 1 == NavBar::kSlots,
              "the custom glyph is the nav glyphs' last slot, so its columns are the last two");
static_assert(op_ids(OpFamily::Nav).count == 1 + 2 * (NavBar::kSlots + 1),
              "the nav ops are the band, a glyph and a glow per slot, and a second pair for the search glyph's handle");
static_assert(layer_ids(LayerBlock::Word).first == kWord0 && layer_ids(LayerBlock::Word).count == kWordIds,
              "the move word layers are the Word block");
static_assert(layer_in(LayerBlock::Sys, kSysHead) && layer_in(LayerBlock::Sys, kSysLogo + 1) &&
                  layer_in(LayerBlock::Sys, kSysGround),
              "the system screen layers sit in the Sys block");
template <class P, class = void> inline constexpr bool kListPaged = false;
template <class P>
inline constexpr bool kListPaged<P, std::void_t<decltype(std::declval<const P&>().list_clip())>> = true;
template <class P, class = void> inline constexpr bool kListLive = false;
template <class P>
inline constexpr bool kListLive<P, std::void_t<decltype(std::declval<P&>().list_live(int64_t{}))>> = true;
template <class P, class = void> inline constexpr bool kListLift = false;
template <class P>
inline constexpr bool kListLift<P, std::void_t<decltype(std::declval<P&>().set_lift(bool{}))>> = true;
static_assert(layer_in(LayerBlock::Np, kNpBd0) && layer_in(LayerBlock::Np, kNpVar) &&
                  layer_in(LayerBlock::Tail, kTailNpTicks) && layer_in(LayerBlock::Tail, kTailNpStatus) &&
                  layer_in(LayerBlock::Tail, kTailNpShade),
              "the Now Playing layers sit in the Np block, its time and status layers in the Tail block");
static_assert(NowPlaying::kSheetHoldMs == kHoldCapMs, "a lyric line waits for its glyphs as long as any hold");
static_assert(NowPlaying::kLyrOps <= op_ids(OpFamily::Np).count, "an op id for each part of the lyrics view");
static_assert(op_ids(OpFamily::Np).first + NowPlaying::kLyrQuadAt == op_ids(OpFamily::NpLyr).first,
              "the lyric lines draw under the NpLyr op block");
static_assert(NowPlaying::kViewOps + NowPlaying::kLyrQuads + NowPlaying::kTailOps + op_ids(OpFamily::Nav).count <=
                  Frame::kOps,
              "a slide of lit lyric lines, the view, the toast and the nav bar fit the op cap");
static_assert(layer_ids(LayerBlock::QpPage).first == kQpPage0 &&
                  layer_ids(LayerBlock::QpPage).count == kQpPageIds,
              "the Quickplay page layers sit in the QpPage block");
static_assert(layer_ids(LayerBlock::Lock).first == kLockSheet && layer_in(LayerBlock::Lock, kLockPage) &&
                  layer_in(LayerBlock::Lock, kLockLyric0 + 1) && kLockGround0 == kLockLyric0 + 2 &&
                  layer_in(LayerBlock::Lock, kLockGround0 + kLockGrounds - 1),
              "the lock layers sit in the Lock block");
static_assert(layer_ids(LayerBlock::Hud).first == op_ids(OpFamily::Hud).first &&
                  layer_ids(LayerBlock::Hud).count == op_ids(OpFamily::Hud).count,
              "the HUD layers are the HUD op ids");
static_assert(layer_ids(LayerBlock::Adjust).first == op_ids(OpFamily::Adjust).first &&
                  layer_ids(LayerBlock::Adjust).count == op_ids(OpFamily::Adjust).count,
              "the adjust layers are the adjust op ids");

struct HudAtlas {
    int w = 0, h = 0, n = 0;
    Rect slot[op_ids(OpFamily::Hud).count];
    int8_t lane[op_ids(OpFamily::Hud).count] = {};
};

struct HudPut {
    static constexpr int kN = op_ids(OpFamily::Hud).count;
    uint32_t ver = 0, part_at = 0, seen[kN] = {}, at[kN] = {};
    uint32_t cell_seq[kN] = {};
    uint64_t hash[kN] = {}, slot_hash[kN] = {};
    Rect cell_r[kN];
    int8_t map[kN], was[kN], slot_part[kN];
    bool said[kN] = {}, slot_ok[kN] = {}, cell_ok[kN] = {};
    HudPut()
    {
        std::fill(map, map + kN, (int8_t)-1);
        std::fill(was, was + kN, (int8_t)-1);
        std::fill(slot_part, slot_part + kN, (int8_t)-1);
    }
};

struct HudLayout {
    HudAtlas atlas[2];
    int8_t group[HudPut::kN];
    int8_t first[4] = {}, count[4] = {};
};

class App {
public:
    App(Fonts& fonts, TileCache& tiles);
    ~App();

    void start(int64_t now);
    void start_icons();
    void event(const Event& e, int64_t now);
    bool input_quiet() const { return input_quiet_; }
    void drain(int64_t now);
    void frame(int64_t now, Presenter& p, int64_t motion = -1);
    void set_presenter(Presenter* p)
    {
        pres_ = p;
        backend_.screen(p);
    }
    void pan_done(uint32_t seq);
    void set_step_clock(bool on);
    void set_step_flag(bool on)
    {
        step_flag_ = on;
#ifdef FD_GL
        on = on || motion_step_;
#endif
        if (on != step_on_)
            set_step_clock(on);
    }
    bool step_flag() const { return step_flag_; }
    void saver_walk(bool on) { saver_.set_walk(on); }
#if FD_DEVCTL
    void style_holdmark();
    void hold_wifi(int64_t until) { wifi_until_ = until; }
    void wifi_on_from(int64_t from) { wifi_from_ = from; }
#endif
    bool wifi_kept(int64_t now) const { return now < wifi_until_ || now >= wifi_from_; }
    void saver_collide(bool on, std::function<void(const char*)> sink = {});
    bool saver_collide() const { return saver_.collide(); }
    static constexpr bool saver_collides() { return Backend::cpu_saver(); }
    bool step_clock() const { return step_on_; }
    int64_t time_now() const { return now_; }
    Rect menu_rect() const
    {
        return over_ == Over::Sheet || over_ == Over::Dialog || over_ == Over::Guard ? menu_.bounds() : Rect{};
    }
    bool animating(bool pan = true) const;
    bool style_on() const
    {
        if constexpr (board::kStyleUi)
            return style_.on();
        else
            return false;
    }
    bool gpu_lands() const { return backend_.lands(); }
    bool sweep_due(int64_t now) const
    {
        if constexpr (board::kStyleUi)
            return style_on() && !off_ && style_.sweep_due(now);
        else
            return false;
    }
    void sweep_first() { sweep_first_ = true; }
    static constexpr int64_t kWaitClockMs = 3000;
    bool pictures_wait() const
    {
        if constexpr (board::kStyleUi)
            return style_on() && !off_ && style_.page_waits() && backend_.warm_owed() && page_wait_at_ >= 0 &&
                   now_ - page_wait_at_ < kWaitClockMs;
        else
            return false;
    }
    bool style_idle() const
    {
        if constexpr (board::kStyleUi)
            if (style_on())
                return style_.idle_shown(style_parts_shown());
        return false;
    }
    bool rest_animating() const
    {
        if constexpr (board::kStyleUi)
            if (style_on())
                return animating(false);
        return animating();
    }
    const char* animating_term(bool pan = true) const;
    static constexpr char kTermDrift[] = "saver drift", kTermWords[] = "lit words";
    const char* motion_term(bool* idle = nullptr) const;
    static bool term_pulls(const char* term)
    {
        return term && !(board::kBoostDriftFree && (term == kTermDrift || term == kTermWords));
    }
    static bool term_free(const char* term) { return term && !term_pulls(term); }
    bool motion_pulls() const { return term_pulls(motion_term()); }
    bool frames_cpu() const { return saver_.shown() && !sv_gpu() && !mv_gpu(); }
    bool saver_panning() const { return animating() && !animating(false); }
    Phase phase() const { return phase_; }
    PageId top() const { return stack_.empty() ? PageId::Hub : stack_.back().id; }
    bool carried(PageId id) const
    {
        if constexpr (board::kStyleUi)
            return std::find(srun_.carry.begin(), srun_.carry.end(), id) != srun_.carry.end() ||
                   (carry_in_ && phase_ == Phase::HomeExit && pending_page_ == id);
        else
            return false;
    }
    bool held(PageId id) const
    {
        if (carried(id))
            return true;
        if constexpr (board::kStyleUi)
            if (style_on())
                return style_.holds(id);
        return in_stack(id);
    }
    bool shown(PageId id) const
    {
        if constexpr (board::kStyleUi)
            if (style_on())
                return style_.tops(id) && style_.top_rest();
        return phase_ == Phase::Page && top() == id;
    }
    bool at_top(PageId id) const
    {
        if constexpr (board::kStyleUi)
            if (style_on())
                return style_.tops(id);
        return top() == id;
    }
    bool entering(PageId id) const
    {
        if constexpr (board::kStyleUi)
            if (style_on())
                return style_.tops(id) && style_.top_move() == style::Move::Entering;
        return (phase_ == Phase::HomeExit || (phase_ == Phase::PageExit && !popping_)) && pending_page_ == id;
    }
    bool leaving(PageId id) const
    {
        if (carried(id))
            return false;
        if constexpr (board::kStyleUi)
            if (style_on())
                return style_.tops(id) && style_.top_move() == style::Move::Leaving;
        return phase_ == Phase::PageExit && popping_ && top() == id;
    }
    bool style_waits(int64_t now, const Event& e) const
    {
        if constexpr (board::kStyleUi)
            if (style_on())
                return style_.page_moving(now) && !style_.swipe_takes(e);
        return false;
    }
    bool above(PageId to, PageId mode) const;
    bool web_open() const { return held(PageId::Web); }
    bool sync_open() const { return held(PageId::Sync); }
    bool paged() const
    {
        if constexpr (board::kStyleUi)
            if (style_on())
                return style_.depth() > 1;
        return phase_ == Phase::Page;
    }
    const char* page_name() const;
    size_t depth() const { return stack_.size(); }
    bool page_at(size_t i, PageId id) const { return i < stack_.size() && stack_[i].id == id; }
    const StackEntry& stack_entry(size_t i) const { return stack_[i]; }
    ArtistPage& artist_page() { return artist_; }
    const GlyphCache& glyphs() const { return glyphs_; }
    const std::vector<Icon>& icons() const { return icons_; }
    size_t icons_left() const { return icons_.size() - icon_at_; }
    AlbumPage& album_page() { return album_; }
    AlbumColPage& albcol_page() { return albcol_; }
    QueuePage& queue_page() { return queue_; }
    SettingsPage& settings_page() { return settings_; }
    PlaylistsPage& playlists_page() { return playlists_; }
    ListPage& list_page() { return list_page_; }
    StreamPage& stream_page() { return stream_page_; }
    AppsPage& apps_page() { return apps_page_; }
    SvcPage& svc_page() { return svc_page_; }
    SvcPage& svc_artist() { return svc_artist_; }
    SvcPage& svc_album() { return svc_album_; }
    SvcLoginPage& svc_login() { return svc_login_; }
    PlaylistEdits& playlist_edits() { return pled_; }
    const std::vector<std::string>& sheet_verbs() const { return sheet_verbs_; }
    std::string sheet_focus_path() const
    {
        int f = menu_.focus();
        return f >= 0 && f < (int)row_items_.size() ? row_items_[(size_t)f].path : "";
    }
    const std::string& sheet_title() const { return sheet_.title; }
    int sheet_zone() const { return sheet_.zone; }
    std::vector<std::string> sheet_values() const;
    std::vector<SettingsPage::Item> sheet_lines() const;
    int sheet_edit() const { return menu_.edit(); }
    int sheet_panel_h() const { return menu_.panel_h(); }
    bool menu_read_only() const { return menu_.read_only(); }
    const std::vector<uint32_t>& sheet_swatches() const { return menu_.swatches(); }
    void shot_row_keyboard(int64_t now) { row_keyboard(menu_.focus(), now); }
    void shot_sheet_focus(int i, int64_t now) { menu_.value(i, menu_.mark(), false, now); }
    void shot_eq_changed(int64_t now) { eq_changed(now); }
    bool row_sheet() const { return over_ == Over::Sheet && rows_open(); }
    const AdjustHud& adjust() const { return adj_hud_; }
    const ClockPicker& picker() const { return picker_; }
    const VolumeHud& volume_hud() const { return vol_; }
    const AdjustHud& adjust_hud() const { return adj_hud_; }
    const FrameScratch& frame_scratch() const { return backend_.scratch(); }
    FrameScratch& move_scratch() { return backend_.scratch(); }
    void set_movecheck(bool on)
    {
        movecheck_ = on;
        backend_.scratch().check = on;
    }
    bool movecheck() const { return movecheck_; }
    void set_late_slices(bool on) { late_slices_ = on; }
    void set_warptally(bool on) { warptally_ = on; }
    bool warptally() const { return warptally_; }
    void set_postpone(bool on) { postpone_ = on; }
    bool postpone() const { return postpone_; }
    void set_mem_probe(std::function<long()> f) { mem_probe_ = std::move(f); }
    long gate_room() const;
    void memory_low(long avail_kb);
    void covers_fit(long avail_kb, long line_kb);
    bool covers_rest();
    void covers_shown();
    template <class F> size_t covers_free(F&& f)
    {
        uint64_t was = tiles_.mark();
        covers_shown();
        size_t n = f();
        tiles_.mark_back(was);
        return n;
    }
    struct HudSrc : FrameSources {
        const App* app = nullptr;
        bool adjust = false;
        bool layer(uint16_t id, LayerRef& r) const override;
        bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const override;
        bool extent(uint16_t id, PaintedExt& e) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
    };
    bool vol_frame(Frame& f, int64_t now, bool track, int64_t at);
    void adjust_frame(Frame& f, int64_t now);
    HudSrc hud_src(bool adjust) const
    {
        HudSrc s;
        s.app = this;
        s.adjust = adjust;
        return s;
    }
    HistoryPage& history_page() { return history_; }
    EqPage& eq_page() { return eq_; }
    EqPane* eq_pane();
    LedPage* led_form();
    BtPage& bt_page() { return bt_page_; }
    UsbDacPage& usb_dac_page() { return usb_dac_page_; }
    LedPage& led_page() { return led_page_; }
    LedPage& web_page() { return web_page_; }
    LedPage& sync_page() { return sync_page_; }
    LedPage& first_page() { return first_page_; }
    void set_web(WebSend* s)
    {
        web_send_ = s;
        np_.set_web(&web_np_, s);
    }
    void set_web_model(const WebModel& m, int64_t now);
    void np_from_line();
    const WebModel& web_model() const { return web_m_; }
    WebWant web_want() const;
    void web_open_page(int64_t now, bool asked = true);
    void web_back();
    bool web_mark() const { return web_back_ || web_open(); }
    void web_close_page(int64_t now);
    void web_press_pair(int64_t now);
    void web_press_answer(bool ok, int64_t now);
    void web_press_back(int64_t now);
    void web_press_trash(bool empty, int64_t now);
    void web_hooks(const std::string& text, int64_t now);
    void set_sync(SyncSend* s, bool grouped = false)
    {
        sync_send_ = s;
        sync_in_ = grouped;
    }
    bool link_sync_ok() const { return sync_send_ != nullptr; }
    bool link_sync_web() const { return sync_send_ && prefs().wifi_radio && !web_usb_on(); }
    LinkSyncView link_sync() const;
    void link_sync_watch(bool on);
    LinkResult link_sync_go();
    LinkResult link_sync_cfg(const LinkBody& b);
    LinkResult link_sync_window(bool on, const std::string& phone, int64_t now);
    uint8_t link_sync_run() const;
    uint32_t link_sync_left() const;
    bool link_sync_paused() const { return sync_till_ < 0 && boot_now() < sync_rest_; }
    bool link_sync_copies() const;
    bool link_addr_ok() const { return board::kHasWifi && air_; }
    LinkAddrView link_addr() const;
    bool link_addr_row(uint32_t i, LinkAddrRow& r) const;
    LinkResult link_addr_edit(uint8_t cmd, uint64_t id, const std::string* name, const std::string* address,
                              uint32_t& token);
    LinkResult link_addr_play(uint64_t id, int64_t now);
    bool link_addr_done(uint32_t token, LinkResult& r);
    void link_addr_drop(uint32_t token);
    void link_addr_watch(bool on) { air_web_ = on; }
    SyncServe sync_want() const;
    void set_sync_view(SyncView v, int64_t now);
    void sync_open_page(int64_t now);
    void set_usb_dac(const UsbDacState& s) { usb_dac_ = s; }
    bool bridge_go();
    bool usb_dac_scope() const;
    bool usb_dac_on() const;
    SettingsInfo settings_info() const;
    void about_info(SettingsInfo& i) const;
    bool bt_wired() const;
    bool audio_off() const;
    bool output_effective() const;
    bool phone_jack() const;
    bool headset_out() const;
    bool route_in(JackState s) const;
    bool dac_held() const;
    void media_key(const Event& e, int64_t now);
    PairPage& pair_page() { return pair_page_; }
    WifiPage& wifi_page() { return wifi_page_; }
    void set_wifi(WifiSend* s);
    void set_wifi_dev(const std::string& d) { wifi_dev_ = d; }
    void wifi_park(bool on);
    void wifi_model(const WifiModel& m, int64_t now);
    void set_net_hold(std::function<void(bool)> f) { net_hold_ = std::move(f); }
    void set_net_page(std::function<void(bool)> f) { net_page_ = std::move(f); }
    bool radio_possible() const;
    bool bt_streams() const;
    bool wifi_busy() const { return wifi_page_.model().up || wifi_page_.model().starting; }
    bool wifi_held() const { return wifi_held_; }
    bool scrob_idle(int64_t now, int64_t quiet_ms) const;
    uint8_t scrob_idle_terms(int64_t now, int64_t quiet_ms, bool all) const;
    void set_scrob_parked(uint8_t bits, int64_t now);
    void set_scrob_view(const ScrobView& v, int64_t now);
    void set_scrob_calls(ScrobCalls c) { scrob_calls_ = std::move(c); }
    void set_find_calls(FindCalls c) { find_calls_ = std::move(c); }
    void set_find_view(const FindView& v, int64_t now);
    void set_tag_find_calls(TagFindCalls c) { tag_find_calls_ = std::move(c); }
#ifdef FD_IMAGE_NOTICE
    void set_upd_calls(UpdCalls c) { upd_ = std::move(c); }
    void shot_upd_ask(int64_t) { upd_ask_ = true; }
    void shot_about(int64_t t)
    {
        upd_mine_ = true;
        if (style_on())
            open_row_sheet(SettingsPage::Key::About, SettingsPage::Key::Update, t);
    }
#endif
    void set_tag_find(const TagFindView& v, int64_t now);
    const ScrobView& scrob_view() const { return scrob_v_; }
    static bool wall_known(int64_t wall);
    int wifi_glyph() const { return wifi_glyph_; }
    void set_bt(BtSend* s, bool page = true);
    void bt_model(const BtModel& m, int64_t now, bool pos_only = false);
    void bt_event(const BtEvent& e, int64_t now);
    void forget_headset(const std::string& address, int64_t now);
    void set_link(LinkServer* s) { link_ = s; }
    LinkResult link_command(const LinkCommand& c, int64_t now);
    LinkSig link_state(LinkWriter& w, uint32_t lib_rev, const LinkTime& at, bool card_cause, bool svc, bool kinds,
                       bool books, bool now_bit = false, bool keyed = false, bool syl = false, bool fetch = false,
                       bool phone_bit = false, bool owner = false) const;
    LinkResult link_book(const LinkCommand& c, int64_t now);
    LinkSig link_sig(int64_t now, bool card_cause) const;
    std::vector<LinkAboutLine> link_about(bool live) const;
    std::string link_apps_word() const;
    uint32_t link_sigs() const { return link_sigs_; }
    std::shared_ptr<const Snapshot> link_library() const;
    LinkQpSig link_qp_sig() const;
    PlayLog* link_play_log() const { return playlog_ && playlog_->id() ? playlog_ : nullptr; }
    CardLog* link_card_log() const { return cardlog_ && cardlog_->store().id() ? cardlog_ : nullptr; }
    bool link_card_key(std::string& key) const;
    bool link_fetch_key(std::string& key) const;
    bool link_log_key(std::string& key) const;
    std::string link_bind_key() const;
    void link_card_read();
    void link_comp(const std::string& device, uint8_t comp);
    std::shared_ptr<const GenreList> genres(const std::shared_ptr<const Snapshot>& s) const { return genre_cache_.get(s); }
    LinkLib link_lib(bool genres = true) const;
    std::shared_ptr<const KeyTable> link_keys() const;
    std::shared_ptr<const AlbumArtistList> link_artist_list() const;
    bool link_library_artist(const std::string& name);
    std::shared_ptr<const GenreList> link_genres() const { return genre_cache_.get(link_library()); }
    LinkSlot link_slot(uint32_t& present) const;
    void link_present(int64_t work_us, uint32_t budget_us);
    void frame_shown(int64_t work_ns);
    DelWhy link_delete(const std::shared_ptr<const Snapshot>& snap, bool album, uint32_t index, uint32_t count,
                       uint64_t& token);
    bool link_delete_done(uint64_t token, uint32_t& deleted, uint32_t& failed);
    static void remove_token_file(const std::string& path);
    bool link_bind_phone(const std::string& device) const
    {
        return bt_.companion && !device.empty() && device == bt_.companion_phone;
    }
    bool link_bind_bonded(const std::string& device) const;
    std::string link_phone_name(const std::string& device) const;
    bool link_bind_pending(const std::string& device, int64_t now) const;
    std::shared_ptr<const PlaylistSet> link_lists() const { return shown_lists_; }
    uint32_t link_favorites_rev() const { return favs_ && favs_->ready() ? favs_->rev() : 0; }
    bool link_favorites_wait() const { return favs_ && favs_->matching(); }
    void link_favorites_finish() { favs_finish(now_); }
    uint32_t link_dislikes_rev() const { return dislikes_ && dislikes_->ready() ? dislikes_->rev() : 0; }
    LinkResult link_play(PlayReq r, int64_t now, uint32_t* gen = nullptr);
    void link_play_rows(PlayReq& r) const;
    void play_carry_in(uint32_t gen, uint32_t peer, uint32_t play, PlayCarry c, bool join = false);
    bool play_carry_out(uint32_t gen, uint64_t track, PlayCarry& out);
    bool web_handoff(uint64_t track, uint32_t& ms) const;
    bool link_play_done(uint32_t gen, uint32_t token, LinkResult& r);
    void link_play_drop(uint32_t gen, uint32_t token);
    void link_receiver(bool on, const std::string& device, uint32_t gen);
    bool link_receiver_done(uint32_t gen, LinkResult& r);
    void link_receiver_cancel(uint32_t gen);
    LinkResult link_play_service(const std::string& service, uint64_t key, int64_t now, uint32_t* token = nullptr);
    uint8_t link_qp_page(bool svc, LinkQpHead& h, bool full = false);
    void link_qp_item(bool svc, uint32_t i, LinkWriter& w, const KeyTable* keys = nullptr, bool full = false) const;
    LinkResult link_pin(uint8_t kind, const std::string& key, bool on, bool same_snap, bool keyed = false,
                        LogBy by = LogBy::Unit);
    LinkResult link_queue(const LinkCommand& c, const std::vector<uint32_t>* tracks, uint32_t& added, int64_t now,
                          const std::string& origin = {});
    bool link_queue_item(uint32_t slot, LinkQueueItem& out) const;
    void link_jump(uint32_t slot, uint32_t ms, bool paused, int64_t now);
    std::vector<uint32_t> link_upcoming(uint32_t n) const;
    uint32_t link_place(uint64_t id, uint32_t key, uint32_t& slot) const;
    int link_heart(uint32_t slot) const;
    void link_queue_served(uint32_t from, uint32_t to);
    LinkResult link_action(const LinkCommand& c, int64_t now, LogBy by);
    bool link_at_rest() const;
    bool link_scan_found(uint32_t& found) const;
    bool link_scan_any(uint32_t& found) const;
    bool link_svc_art(const std::string& id, uint64_t key, std::string& ref, bool& current) const;
    SvcArtState link_svc_peek(const std::string& id, const std::string& ref, SvcArtFile& out) const;
    SvcArtState link_svc_want(const std::string& id, const std::string& ref, SvcArtFile& out);
    SvcArtState link_svc_next(const std::string& id, const std::string& ref, SvcArtFile& out);
    void link_svc_unwant(const std::string& id, const std::string& ref);
    LinkResult link_svc_favorite(const std::string& id, uint64_t key, int want, int64_t now);
    std::string link_folder(const std::shared_ptr<const Snapshot>& lib, uint32_t t) const;
    void link_lists_current(int64_t now);
    bool link_lists_area() const { return pled_.area(); }
    LinkResult link_favs_ready();
    LinkResult link_list_edit(LinkListEdit& e, int64_t now, LogBy by);
    LinkResult link_list_rename(const std::string& source, const std::string& name, std::string& to, bool& moving,
                                int64_t now, LogBy by);
    bool link_renamed(const std::string& to, bool& ok);
    uint8_t link_track_info(uint64_t id, std::vector<std::string>& lines, std::vector<std::string>& keys,
                            uint32_t& path_row, uint32_t& genre_row) const;
    bool link_hello_ok(const std::string& device) const;
    void link_hello_bind(const std::string& device, int64_t now);
    uint8_t link_phone_rows(const std::string& address, const std::vector<PhoneItem>& items, bool replace,
                            std::vector<uint32_t>& rows);
    void link_phone_keep(const std::string& address, const std::vector<PhoneItem>& items, bool replace);
    std::map<std::string, PhoneItem> link_phone_items(const std::vector<std::string>& paths) const;
    std::vector<uint64_t> link_phone_revs(const std::vector<std::string>& paths) const;
    std::vector<std::string> link_phone_paths() const;
    std::vector<std::string> link_phone_window() const;
    uint32_t link_phone_rev() const;
    void set_phone_tracks(PhoneTracks* t) { phone_tracks_ = t; }
    void set_phone_push(std::function<void(std::vector<std::string>)> fn) { phone_push_ = std::move(fn); }
    void phone_tagged(const std::string& path, const Tags* t);
    const TrackView* phone_row(uint32_t t) const;
    bool phone_guard() const;
    std::string phone_owner() const;
    void link_live(const std::string& device, bool quiet, int64_t now);
    void link_cancel(int64_t now);
    bool edit_cancel(int64_t now);
    uint8_t link_set(const std::string& text, std::vector<std::string>& kept, std::vector<std::string>& refused,
                     int64_t now, bool web = false, LinkPages pages = LinkPages::None, LogBy by = LogBy::Unit);
    uint8_t merge_prefs(const std::string& text, const std::vector<std::string>& extra, std::vector<std::string>& kept,
                        std::vector<std::string>& refused, int64_t now, bool apply = true, bool import = false,
                        bool web = false, LogBy by = LogBy::Unit, std::vector<std::string>* left = nullptr);
#ifndef FD_ALSA
    std::string import_lost() const;
    std::vector<std::string> import_rows() const;
#endif
    bool import_bt_linked() const;
    bool import_bt_free() const;
    bool import_lacks(const std::string& key, const std::string& value) const;
    bool boot_logo_shown() const { return boot_preview_.w > 0; }
    bool boot_logo_valid() const { return boot_valid_; }
    void set_own_logo(std::string path, std::function<void()> write = nullptr)
    {
        own_logo_ = std::move(path);
        own_write_ = std::move(write);
    }
    void boot_logo_preview(Image img, bool confirm, int64_t now);
    void boot_logo_pictures(std::vector<std::string> names, int64_t now);
    bool backup_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::ImportSettings; }
    bool exporting_settings() const { return backup_seq_ != 0; }
    uint8_t link_draft(const LinkBody& b, bool& pending, int64_t now, bool web = false);
    uint8_t link_eq_set(const LinkBody& b, int out, int64_t now, bool stages = false);
    uint32_t link_eq_target(int out) const { return eqs_.target(out); }
    LinkResult link_eq_preset(const LinkBody& b, int out, std::string& key, uint64_t& made, int64_t now);
    uint32_t link_gen(int64_t now) const { return link_gen(prefs(), settings_info(), now); }
    uint32_t link_gen(const Prefs& p, const SettingsInfo& info, int64_t now) const;
    void link_closed();
    const LinkSchema& link_schema(int64_t now, bool legacy, bool web = false, LinkPages pages = LinkPages::None) const;
    uint32_t link_schema_builds() const { return link_memo_.builds; }
    std::string link_settings(int64_t now, bool web = false, LinkPages pages = LinkPages::None) const;
    bool link_led_rows() const;
    void link_eq_names(int out, LinkEq& e) const;
    void link_eq_values(int out, LinkEq& e) const;
    std::vector<LinkEqSlot> link_eq_slots() const;
    std::vector<uint8_t> link_band_types() const;
    uint32_t link_prefs_rev() const { return prefs_rev_; }
    uint64_t link_through() const;
    int64_t link_wall() const { return wall_ ? wall_() : (int64_t)time(nullptr); }
    uint32_t link_eq_rev() const { return eqs_.rev(); }
    uint32_t link_eq_levels_rev() const { return eqs_.levels_rev(); }
    bool link_draft_open() const { return confirm_open() && !over_closing_; }
    bool link_card_off() const
    {
        return sys_ && (!sys_->mounted() || sys_->exported() || sys_->formatting() || sys_->card_changing());
    }
    bool link_card_busy() const { return link_card_off() || (sys_ && sys_->card_run()); }
    bool link_area_only() const { return area_only() && card_queue_in(); }
    bool link_songs_off() const { return link_card_busy() && !link_area_only(); }
    bool link_card_none() const { return sys_ && sys_->card_out(); }
    bool link_card_away() const;
    bool link_logs_copying() const { return sys_ && sys_->logs_copying(); }
    bool link_mtp() const { return sys_ && sys_->usb_mtp_busy(); }
    bool link_mtp_quiet() const { return !sys_ || sys_->mtp_quiet(); }
    bool link_mtp_moves() const { return sys_ && sys_->mtp_moving(); }
    bool link_area_moves() const { return sys_ && sys_->mtp_area_moving(); }
    void link_mtp_list(const std::string& path)
    {
        if (sys_)
            sys_->mtp_list_written(path);
    }
    bool link_card_ro() const;
    bool dap_audible() const;
    uint32_t audible_gen()
    {
        play_edge();
        return audible_gen_;
    }
    LinkResult web_card_work(bool run_open, bool area);
    bool web_card_playing() const;
    bool web_store_playing(bool area) const;
    int link_usb() const { return sys_ ? (int)sys_->usb_row() : -1; }
    bool link_usb_mtp() const { return sys_ && sys_->usb_row() == UsbMode::Mtp; }
    LinkResult web_play_gate(bool& paused);
    int32_t web_level_gain(const LibTrack& t) const { return player_ ? player_->level_gain(t) : 0; }
    bool web_continues(const Snapshot& s, uint32_t a, uint32_t b) const
    {
        const LibTrack& x = s.track(a);
        const LibTrack& y = s.track(b);
        return (x.end_ms && x.path == y.path && x.end_ms == y.begin_ms) || (player_ && player_->follows(s, a, b));
    }
    int32_t web_tube_ref(const LibTrack& t) const { return player_ ? player_->tube_ref(t) : kTubeQuietRef; }
    void web_play_resume(const char* why);
    bool web_book_at(uint64_t track, bool live, uint32_t& ms) const;
    void set_web_spots(std::function<void()> f) { web_spots_ = std::move(f); }
    void web_spot(uint64_t track, int64_t ms, bool end, bool whole);
    void web_play_log(PlayEntry& e, int64_t boot) { write_play(e, boot, false); }
    void listen(const PlayHeard& h, int64_t boot);
    std::vector<std::string> web_busy() const;
    std::vector<std::string> open_songs(bool area, int64_t ahead_ms) const;
    void set_streamed(std::function<std::vector<std::string>(bool)> f) { streamed_ = std::move(f); }
    bool tag_writing(uint32_t track) const;
    DelWhy tag_song(uint32_t track, bool& area, std::string& rel) const;
    bool tag_look(TagLook& look, bool area, std::vector<std::string> rels);
    DelWhy tag_start(std::vector<TagAsk> songs, bool area, LogBy by);
    void tag_stop() { tags_.stop(); }
    void tag_held() { tags_.again(true); }
    bool tags_on() const { return tags_on_; }
    void set_tagging(bool on) { tagging_ = on; }
    bool tag_low() const;
    TagView tag_view() const { return tags_.view(); }
    std::vector<uint32_t> web_queue() const;
    void mtp_moves_wait(uint32_t n, uint32_t area) { web_gap_.wait(root_, n, area); }
    void mtp_lists_written(const std::vector<M3uMove>& moves);
    uint32_t web_relink(const std::vector<M3uMove>& moved, bool fold, LogBy by, uint32_t& refused,
                        const std::map<std::string, uint32_t>& wrote)
    {
        web_gap_.add(root_, moved, fold);
        uint32_t n = pled_.relink(moved, fold, by, refused, wrote);
        for (Favorites* f : {favs_, dislikes_})
            n += f ? f->relink(moved, fold, by, refused) : 0;
        return n;
    }
    std::vector<std::string> web_lists_held() const { return pled_.held(); }
    bool links_owed() const { return (favs_ && favs_->links_owed()) || (dislikes_ && dislikes_->links_owed()); }
    uint32_t web_drop(const std::vector<uint32_t>& tracks, const std::vector<std::string>& paths);
    void web_changing(const std::string& label, int64_t now);
    void link_logs(const std::string& by, int64_t now);
    void web_data_low(int64_t now);
    void web_lists_changed() { pled_.reread(); }
    const std::string& link_card_root() const { return root_; }
    DelWhy link_trash(const std::shared_ptr<const Snapshot>& snap, bool album, uint32_t index, uint32_t count,
                      std::vector<uint32_t>& tracks, std::vector<std::string>& rel);
    LinkResult web_list_drop(const std::string& source, int64_t now, LogBy by);
    void web_list_gone(const std::string& source);
    void web_trash_note(const char* what, uint8_t code, const std::string& text, int64_t now);
    std::string dev_name() const { return prefs().dev_name.empty() ? board::kDeviceName : prefs().dev_name; }
    void link_dev_name(const std::string& name, int64_t now);
    bool link_card_mounted() const { return !link_card_busy(); }
    bool link_play_busy() const;
    bool link_act_busy(Player::Act a) const { return link_play_busy() && !(player_ && player_->area_act(a)); }
    bool link_battery_ok() const { return !sys_ || sys_->battery_ok(); }
    bool link_minor() const { return prefs().minor_updates; }
    uint32_t link_pkg_min_seq(bool refused = true) const { return sys_ ? sys_->pl_min_seq(refused) : 0; }
    std::string link_pkg_armed() const;
    std::string link_pkg_prompt() const;
    LinkPkgWent link_pkg_went() const;
    bool link_go_pending() const { return go_.on && !go_waits(false); }
    uint32_t link_pkg_go_min() const
    {
        FwRefused r;
        return link_pkg_min_seq(!(link_pkg_refused(r) && fw_fixable(r.word)));
    }
    bool link_pkg_refused(FwRefused& r) const { return sys_ && sys_->pl_refused(r); }
#ifdef FD_IMAGE_NOTICE
    static uint32_t notice_floor() { return sig::test_image() ? 0 : sig::running_seq(); }
    std::optional<bool> notice_due(const FwNotice& n) const;
    bool notice_ready(FwNotice n);
    void notice_install(int64_t now);
    bool notice_go() const;
    bool notice_same(const std::string& version, const std::string& changes) const;
    bool notice_now() const;
    bool notice_listed() const;
    void notice_seen(const std::string& version, uint32_t seq);
#endif
    bool link_books() const { return books_on(); }
    void link_book_added(int64_t now);
    uint32_t link_shelf() const { return shelf_seq_; }
    bool link_book_state(const std::string& rel, uint32_t size, std::string& why) const;
    void link_update_ready(int64_t now, bool package, const std::string& name, const std::string& sha,
                           const std::string& version, uint32_t seq, bool go = false);
    void link_ask_done(const LinkAnswer& a, int64_t now);
    void update_yes(int64_t now);
    void link_want_end(const LinkAnswer& a, const std::string& version);
    void set_bt_sending(bool sending);
    void set_bt_holding(bool holding) { bt_holding_ = holding; }
    void set_bt_headset(const std::string& device);
    void set_con_active(bool working, bool busy)
    {
        con_active_ = working;
        con_hold_ = busy;
    }
    void set_phone_paused(int64_t at);
    const BtPhone& phone() const { return phone_; }
    BtArtTarget art_target();
    void phone_art(BtArtEvent e);
    void nudge(int64_t now);
    const PhoneArt* shown_art() const { return art_.matches(phone_) ? &art_ : nullptr; }
    bool bt_variant() const { return np_.variant(); }
    const NowPlaying& now_playing() const { return np_; }
    long shot_fold_ask_kb() const { return fold_ask_kb(); }
    bool shot_cover_room(int64_t now, long need, bool yield) { return cover_room(now, "shot", 0, need, nullptr, yield); }
    NowPlaying& shot_np() { return np_; }
    std::array<int, 8> shot_bd_warm() const
    {
        return {bdwarm_.pages, bdwarm_.bands, bdwarm_.most, bdwarm_.drops, bdwarm_.done, bdwarm_.sets, bdwarm_.span,
                (int)bdwarm_.at};
    }
    const Press& home_press() const { return home_press_; }
    const PressSlots& home_items() const { return home_items_; }
    const PressGlow& home_glow() const { return home_glow_; }
    int64_t pan_press_drawn() const { return pan_press_.drawn; }
    int64_t pan_press_painted() const { return pan_press_.painted; }
    const JumpGrid& jump() const { return jump_; }
    const Menu& menu() const { return menu_; }
    const Quickplay& quickplay() const { return qp_; }
    const char* home_sub(const char* name) const;
    Surface page_layer() { return layer_[0].surface(); }
    const uint8_t* page_mask();
    Surface content_layer() { return content_.surface(); }
    Surface move_layer(bool arrive) { return move_buf(arrive ? mv_.arrive : mv_.leave).surface(); }
    const uint8_t* move_mask(bool arrive);
    bool move_arrived() const { return mv_.arrive_ok; }
    void shot_prebuild(bool on) { prebuild_on_ = on; }
#ifndef FD_ALSA
    void shot_layers_late(bool on) { shot_late_ = on; }
#endif
    void shot_menu_changed() { menu_stale_ = pan_stale_ = full_ = staled("shot"); }
    void shot_home_scroll(pos64 p)
    {
        home_scroll_.set(p);
        shot_menu_changed();
    }
    void shot_home_full() { full_ = true; }
    void shot_style(style::Screen s, uint32_t item, int scroll = 0);
    void shot_style_find(const std::string& text) { style_find_ = text; }
    void shot_style_feed(int64_t now)
    {
        if (style_on())
            style_feed(now);
    }
    int64_t shot_style_in() const
    {
        if constexpr (board::kStyleUi)
            return style_.in_at();
        else
            return -1;
    }
#if FD_DEVCTL || !defined(FD_ALSA)
    std::string style_state() const
    {
        if constexpr (board::kStyleUi)
            return style_.state_line(now_);
        else
            return {};
    }
#endif
    std::string shot_style_keys() const
    {
        if constexpr (board::kStyleUi)
            return style_.keys_line();
        else
            return {};
    }
    Rect shot_style_rect(style::Target t) const
    {
        if constexpr (board::kStyleUi)
            return style_.target_rect(t);
        else
            return {};
    }
    int shot_style_row(SettingsPage::Key k) const { return shot_style_row((int)k); }
    int shot_style_row(int key) const
    {
        if constexpr (board::kStyleUi)
            return style_.row_of(key);
        else
            return -1;
    }
    int shot_style_verb(const std::string& word) const
    {
        if constexpr (board::kStyleUi)
            return style_.verb_at(shot_sheet_row(word));
        else
            return -1;
    }
    void shot_back(int64_t now) { user_back(now); }
    uint32_t shot_read_pictures() const { return read_.pictures(); }
    void shot_tags(const std::string& how, int64_t now);
    void shot_style_more(bool song, int64_t now)
    {
        style::Verbs v;
        if (!style_page_set(v))
            return;
        std::string origin;
        std::vector<uint32_t> tracks = style_verb_tracks(v, origin);
        if (song && !tracks.empty()) {
            v.thing = style::Thing::Song;
            v.id = tracks[0];
        }
        style_more(v, !song, now);
    }
    void shot_set_press(SettingsPage::Key k, int64_t now)
    {
        settings_act(settings_.press_key(k, std::string(), now), now);
    }
    void shot_style_aim(SettingsPage::Key k, int64_t now)
    {
        if constexpr (board::kStyleUi)
            style_.aim((int)k, std::string(), now);
    }
    Rect shot_style_map(SettingsPage::Key k) const
    {
        if constexpr (board::kStyleUi)
            return style_.map_spot((int)k);
        else
            return {};
    }
    int shot_style_place(SettingsPage::Key k) const
    {
        if constexpr (board::kStyleUi)
            return style_.set_place((int)k);
        else
            return 0;
    }
    void shot_style_mv(bool on) { settings_.list_mv(on); }
    void shot_style_section(const std::string& name, int64_t now)
    {
        if constexpr (board::kStyleUi)
            style_.aim(style::kRowHead, name, now);
    }
    Rect shot_style_choice(const std::string& word) const
    {
        int i = shot_sheet_row(word);
        return i < 0 ? Rect{} : shot_style_rect({style::Hit::Choice, i});
    }
    Rect shot_style_number() const
    {
        if constexpr (board::kStyleUi)
            return style_.value_number();
        else
            return {};
    }
    int shot_sheet_row(const std::string& word) const
    {
        for (size_t i = (size_t)sheet_.lead; i < sheet_verbs_.size(); i++)
            if (word.empty() ? (int)i != menu_.mark() : sheet_verbs_[i] == word)
                return (int)i;
        return -1;
    }
    int shot_view_row(const std::string& word) const
    {
        int i = shot_sheet_row(word);
        if constexpr (board::kStyleUi)
            return i >= 0 ? style_.view_at(i) : -1;
        else
            return -1;
    }
    uint32_t shot_over_seq() const { return over_seq_; }
    bool shot_sheet_answer(uint32_t seq, int i, int64_t now)
    {
        std::string text = i >= 0 && i < (int)sheet_verbs_.size() ? sheet_verbs_[(size_t)i] : std::string();
        return sheet_answer(seq, i, text, now);
    }
    void shot_open_news(int64_t now) { open_news(now); }
    void shot_bt_ask(bool play, const std::string& phone, int64_t now)
    {
        std::vector<std::string> items{phone, "cancel", play ? "disconnect and play" : "disconnect"};
        open_dialog(DialogKind::ClearFavs, play ? "disconnect bluetooth?" : "bluetooth", items, 1, now, 1);
        ask_.named = true;
    }
    int shot_eq_row(EqPane::ERow::Kind k) const;
    std::string shot_style_bt(int64_t now) const
    {
        if constexpr (board::kStyleUi)
            return "depth " + std::to_string(style_.depth()) + " bt " + std::to_string((int)style_.tops(PageId::Bt)) +
                   " item " + std::to_string((int)style_.page_item()) + " pivot " + std::to_string(bt_page_.pivot()) +
                   " note " + std::to_string((int)guard_note_up(now));
        else
            return {};
    }
    bool shot_ask_drawn() const { return style_draws() && over_ == Over::Dialog; }
    int shot_ask_item(const std::string& word) const
    {
        for (size_t i = (size_t)ask_.lead; i < dialog_items_.size(); i++)
            if (dialog_items_[i] == word)
                return (int)i;
        return -1;
    }
    Rect shot_ask_rect(const std::string& word) const
    {
        int i = shot_ask_item(word);
        if constexpr (board::kStyleUi)
            return i >= 0 ? style_.quest_rect(i) : Rect{};
        else
            return {};
    }
    bool shot_ask_answer(uint32_t gen, int i, const std::string& text, int64_t now)
    {
        return ask_answer(gen, (int)dialog_, i, text, now);
    }
#ifndef FD_ALSA
    void shot_mix(style::PullMix m) { shot_mix_ = std::move(m); }
    int shot_mix_pct(int i) const { return shot_mix_.pct[i]; }
    void shot_mix_say(const std::string& name, int64_t now) { style_mix_say(name, now); }
#endif
    void shot_style_rx(bool on, int64_t now)
    {
        if (on)
            rx_ask_enter(now);
        else
            rx_ask_leave(now);
    }
    void shot_streaming(bool on, int64_t now)
    {
        Prefs p = prefs();
        p.streaming = on;
        shot_apply_prefs(p, now);
    }
#if FD_DEVCTL || !defined(FD_ALSA)
    bool shot_page_point(const std::string& part, const std::string& arg, fx& x, fx& y) const;
#endif
    void shot_style_still(bool on)
    {
        if constexpr (board::kStyleUi)
            style_.hold_still(on);
    }
    void shot_builtin_ask() { builtin_ask_ = true; }
    void shot_history_ask(int64_t now) { settings_act(SettingsPage::Act::ClearHistory, now); }
    Surface shot_menu_layer() { return layer_[1].surface(); }
    const MipView& shot_pan_ring_view() const { return lr_.l0; }
    int shot_menu_renders() const { return menu_renders_; }
    void shot_menu_reuse(bool on) { menu_reuse_ = on; }
    void shot_pan_clip(bool on) { pan_clip_on_ = on; }
    void shot_pan_cut(bool on) { pan_cut_on_ = on; }
    void shot_pan_ring(bool on) { pan_ring_on_ = on; }
    const std::vector<Rect>& shot_pan_tiles() const { return pan_tiles_; }
    void shot_apply_prefs(const Prefs& p, int64_t now)
    {
        apply_prefs(p, now, kPrefsApplied);
        settings_.set_prefs(p, now);
    }
    bool shot_peek_stale() const { return peek_stale_; }
    void shot_peek_clear()
    {
        peek_sprite_ = Sprite{};
        peek_ver_++;
        peek_run_ = SpriteRun{};
        peek_stale_ = true;
        peek_sig_ = 0;
    }
    const Sprite& shot_peek_sprite() const { return peek_sprite_; }
    uint32_t peek_builds() const { return peek_builds_; }
    uint32_t menu_builds() const { return menu_builds_; }
    bool shot_peek_holds(int64_t now) { return peek_holds(now); }
    bool shot_menu_holds(int64_t now) { return menu_holds(now); }
    uint32_t peek_runs() const { return peek_runs_; }
    uint32_t menu_runs() const { return menu_runs_; }
    bool shot_peek_partial() const { return peek_run_.rows > 0; }
    bool shot_peek_held() const { return peek_held_; }
    bool shot_peek_side() const { return peek_side_on_; }
    int shot_menu_form() const { return (int)pan_form_.menu; }
    bool shot_mask_lent() const { return lent_mask_ != nullptr; }
    uint32_t shot_layer0_gen() const { return layer0_gen_; }
    int shot_leave_bits() const
    {
        int form = stack_.empty() ? (qp_front_ ? 2 : 1) : 0;
        return (leave_.form == form) | (leave_.turns == turns_) << 1 | (leave_.depth == stack_.size()) << 2 |
               (form || leave_.page == top()) << 3 | (leave_.ver == leave_ver()) << 4 | leave_.whole << 5 |
               leave_.owed.empty() << 6 | leave_.glyph_r.empty() << 7 | leave_.on << 8;
    }
    bool shot_shown_gpu() const { return shown_gpu_; }
    bool shot_menu_partial() const { return menu_run_.rows > 0; }
    bool shot_presses_rest() const { return presses_rest(now_); }
    int shot_peek_stage() const { return peek_run_.stage; }
    int shot_peek_row() const { return peek_run_.row; }
    void shot_peek_cost(int64_t ns) { peek_run_.ns[3] = ns; }
    void shot_stamp_off(bool on) { stamp_off_ = on; }
    uint64_t shot_peek_stamp(int64_t now) { return peek_stamp(now); }
    uint64_t shot_qp_now_key() const { return qp_now_key(); }
    int64_t shot_peek_whole_ns() const { return peek_run_.ns[3]; }
    int shot_menu_stage() const { return menu_run_.stage; }
    int shot_warm_band() const { return wbands_.band; }
    int64_t shot_warm_at() const { return wbands_.at; }
    bool shot_warm_fit() const;
    bool shot_front_fit() const;
    int shot_warm_wa() const { return wbands_.wa; }
    int shot_warm_throws() const { return wbands_.throws; }
    bool shot_menu_gen_ok() const { return menu_gen_ == layer1_gen_; }
    bool shot_menu_stale() const { return menu_stale_; }
    void shot_menu_render(int64_t now, int watermark_a);
    void shot_sprite_bands(int n) { sprite_bands_ = n; }
    int shot_qp_stage() const { return qp_run_.stage; }
    uint32_t qp_runs() const { return qp_runs_; }
    int64_t shot_sprite_wake() const { return sprite_wake_; }
    bool shot_bands_owed() const
    {
        return (sprite_wake_ >= 0 && sprite_wake_ <= now_ + 16) ||
               ((qp_run_.stage || menu_run_.stage) && prebuild_due(now_) && now_ >= prebuild_at());
    }
    std::shared_ptr<Image> shot_loan_new() { return loan_new(); }
    int shot_home_w64(int i, bool sub) const { return sub ? items_[(size_t)i].sub_w64 : items_[(size_t)i].name_w64; }
    int shot_press_layer() const { return pan_press_.layer; }
    bool bt_scope() const;
    bool receiver_hold() const;
    bool mix_held() const { return board::kHybrid && board::kStyleUi && mix_held_; }
    bool mix_waits() const { return board::kHybrid && board::kStyleUi && mix_start_; }
    bool hybrid_on() const { return board::kHybrid && (prefs().bt_hybrid || mix_held()); }
    bool mixed() const;
    bool link_scope() const { return bt_scope() || rx_standing() || !rx_stay_.empty(); }
    bool rx_shared() const { return style_on() || (!rx_stay_.empty() && !bt_scope()); }
    bool receiver_link() const { return bt_present_ && bt_.role == BtRole::Receiver && link_scope(); }
    bool receiver_sole() const { return (!hybrid_on() || mix_waits()) && phone_plays(); }
    bool rx_kept() const { return style_on() && prefs().bt_receiver; }
    bool rx_switched() const { return rx_kept() && prefs().bt_radio; }
    bool rx_standing() const
    {
        return bt_present_ && rx_switched() && !dac_held() && (rx_want_ || bt_.role == BtRole::Receiver);
    }
    bool rx_on() const { return rx_standing() || !rx_stay_.empty(); }
    void rx_switch(bool on, int64_t now);
    bool phone_plays() const;
    bool phone_front() const;
    bool phone_on() const;
    bool phone_track() const;
    bool own_np() const;
    bool hold_phone() const;
    bool web_track() const { return web_now_.play != 0 && !phone_on() && !dac_held(); }
    bool web_known() const;
    void force_bt_scope(bool on) { force_scope_ = on; }
    void pair_menu(bool on, int64_t now, bool search = false);
    void pair_menu_set(bool on, int64_t now);
#if FD_DEVCTL
    void pair_menu_tap(const std::string& address);
    std::string pair_menu_note() const;
#endif
    bool play_held() const { return (bool)held_play_; }
    bool play_file(const std::string& path);
    int seek_dir() const { return key_seek_.dir; }
    EqStore& eq_store() { return eqs_; }
    void set_playlists(std::shared_ptr<const PlaylistSet> p);
    void names_ahead(const std::vector<TrackView>& views);
    Over overlay() const { return over_; }
    bool usb_asked() const { return over_ == Over::Dialog && dialog_ == DialogKind::Usb && !over_closing_; }
    bool jump_listed() const { return jump_list_; }
    bool overlay_moving() const { return over_ != Over::None && over_moving_; }
    bool line_only(int64_t now) const;
    bool sheet_on() const { return (over_ == Over::Sheet || over_ == Over::Dialog) && menu_.scrolls(); }
    bool sheet_moves() const { return sheet_on() && (menu_.moves() || menu_.turning()); }
    bool overlay_closing() const { return overlay_moving() && over_closing_; }
    bool overlay_unprompted() const { return rise_tag_ && bar_kind(); }
    struct System {
        int& n;
        explicit System(App& a) : n(a.system_depth_) { n++; }
        ~System() { n--; }
    };
    int focus() const { return focus_; }
    pos64 home_offset() const { return home_scroll_.pos(); }
    void select(int64_t now);
    void back(int64_t now);
    void area_news(const AreaNews& n);
    void set_library(std::shared_ptr<const Snapshot> s, std::vector<uint32_t> newest = {},
                     std::shared_ptr<const Folders> folders = nullptr, const AlbumMoves& moves = {},
                     std::shared_ptr<const SearchIndex> search = nullptr, const CardView& card = {},
                     const IdMoves& ids = {}, std::vector<std::string> not_read = {},
                     std::shared_ptr<const KeyTable> keys = nullptr);
    bool library_pending() const { return pending_ != nullptr; }
    void set_artist_list(std::shared_ptr<const AlbumArtistList> l) { pending_artists_ = std::move(l); }
    void set_artists_by(std::function<void(bool)> f) { artists_by_ = std::move(f); }
    void set_books_by(std::function<void(bool)> f) { books_by_ = std::move(f); }
    std::shared_ptr<const AlbumArtistList> artist_list() const
    {
        return artists_ && artists_->of(hub_.library()) ? artists_ : nullptr;
    }
    void set_card_gen(std::function<uint32_t()> f) { card_gen_ = std::move(f); }
    void set_mount_seq(std::function<MountSeq()> f) { mount_seq_ = std::move(f); }
    bool mount_shown() const { return storage_ && storage_form_ == StoreForm::Mounting; }
    bool band_shown() const { return mount_shown() || formatting_shown(); }
    const std::string& mount_text() const { return mount_band_.step.text; }
    const BusyBand& mount_band() const { return mount_band_; }
    const Frame& band_frame() const { return band_fr_; }
    const FrameSources& band_source() const { return band_src_; }
    uint32_t rescan_number() const { return rescan_n_; }
    bool frame_held(int64_t now);
    bool frame_gate(int64_t now) const { return saver_.half() && saver_calm(now); }
    bool saver_calm(int64_t now) const;
    int64_t saver_next() const;
    void frame_due(int64_t step, int64_t other)
    {
        frame_due_ = step;
        frame_tick_ = other;
    }
    int64_t saver_step() const;
    bool saver_draws() const;
    const char* saver_block() const;
    const std::string& card_dir() const { return card_dir_; }
    void art_ready(bool full = false)
    {
        turn_bump(TurnSite::Art);
        if (!rest_owns(PageId::Hub)) {
            if (log_info_on())
                log_info("funeos: art ready hub invalidate at %lld, buffer gens layer0 %u content %u\n",
                         (long long)now_, layer0_gen_, content_gen_);
            hub_.invalidate();
        }
        if (!rest_owns(PageId::Search))
            search_hub_.invalidate();
        if (!rest_owns(PageId::SearchHits))
            hits_hub_.invalidate();
        if (!rest_owns(PageId::Books))
            books_hub_.invalidate();
        np_.invalidate("art_ready");
        if (!rest_owns(PageId::Artist))
            artist_.invalidate();
        if (!rest_owns(PageId::Album))
            album_.invalidate();
        if (!rest_owns(PageId::Service))
            svc_page_.invalidate();
        if (!rest_owns(PageId::SvcArtist))
            svc_artist_.invalidate();
        if (!rest_owns(PageId::SvcAlbum))
            svc_album_.invalidate();
        TileCache::LandedList landed = tiles_.take_landed();
        list_landed(&landed);
        if (full) {
            qp_pages_dirty();
        } else {
            front_dirty_ = true;
            if (prefs().quickplay)
                qp_landed(landed);
        }
        lock_.art_ready();
        lock_under_ = lock_under_ || lock_shown_;
        if (tiles_.take_first())
            first_art();
        if (move_.live() && mv_.tile_on)
            tile_landed();
        if constexpr (board::kStyleUi)
            style_.art_ready();
    }
    void fonts_ready();
    bool fonts_busy() const { return off_ || animating(false); }
    void fonts_ui(int64_t now);
    void wake_at(int64_t ns) { wake_ns_ = ns; }
    bool copy_hold() const;
    void shot_snapshot(const Surface& dst, int64_t now, bool hide, bool covered);
    int lift_page_dy() const;
    void shot_page_owed() { snap_owed_ = true; }
    uint32_t snapshots() const { return snapshots_; }
    bool snap_hidden() const { return snap_hide_; }
    bool snap_covered() const { return snap_covered_; }
    static constexpr uint16_t kMovePivRow = 1, kMoveLeaveGround = 2, kMoveGround = 3, kMoveLeave = 4,
                              kMoveArriveFill = 5, kMoveArrive = 7, kMoveTile = 8,
                              kMoveWord = 10, kMoveZoom = 11, kMoveLeaveWord = 12, kMoveFade = 13, kMoveLeaveLine = 15,
                              kMoveBand = op_ids(OpFamily::MoveBands).first,
                              kMoveLeaveBand = op_ids(OpFamily::MoveLeaveBands).first,
                              kMoveSub = op_ids(OpFamily::MoveSubs).first,
                              kMoveTail = op_ids(OpFamily::MoveRows).first, kMoveBar = kMoveTail + 1,
                              kMoveLeaveTail = kMoveTail + 2, kMoveLeaveBar = kMoveTail + 3,
                              kMoveNpPeek = op_ids(OpFamily::Np).first, kMoveNpPane = kMoveNpPeek + 1,
                              kMoveNpRing = kMoveNpPeek + 3,
                              kMoveNpUnder = kMoveNpPeek + 4,
                              kMoveNpEnd = kMoveNpUnder + 16, kMoveNpLeave = kMoveNpEnd,
                              kMoveLeaveOps = op_ids(OpFamily::NpParts).first,
                              kMoveNpParts = op_ids(OpFamily::NpParts).first,
                              kMoveHeader = op_ids(OpFamily::MoveHead).first,
                              kMoveLeaveParts = op_ids(OpFamily::MoveChrome).first,
                              kMoveArriveParts = kMoveLeaveParts + Chrome::kMaxLabels + 2,
                              kMoveHomeParts = op_ids(OpFamily::MoveHome).first,
                              kMoveWordParts = op_ids(OpFamily::MoveWord).first;
    static constexpr int kNpLeaveBands = 9;
    static_assert(kMoveNpLeave + kNpLeaveBands <= op_ids(OpFamily::Np).end(), "the T7 leave bands fit the np op block");
    static constexpr uint16_t kOverPage = op_ids(OpFamily::Overlay).first, kOverBand = kOverPage + 1,
                              kOverBandPage = kOverPage + 2, kOverGround = kOverPage + 3, kOverScrim = kOverPage + 4,
                              kOverPanel = kOverPage + 5, kOverThumbPanel = kOverPage + 6, kOverToast = kOverPage + 7,
                              kOverDeco = kOverPage + 8, kOverThumb = kOverPage + 8 + JumpGrid::kDecos,
                              kOverGridBand = kOverThumb + 1, kOverPanelBand = kOverGridBand + 3,
                              kOverToastQuad = kOverPanelBand + 3, kOverToastGlow = kOverPanelBand + 4,
                              kOverSearch = kOverToastGlow + 1, kOverGridB = kOverSearch + 1,
                              kOverGridBBand = kOverGridB + 1, kOverFan = kOverGridBBand + 3,
                              kOverLiftBand = kOverFan + Keyboard::kFanOps, kOverLiftGround = kOverLiftBand + 3,
                              kOverLift = kOverLiftGround + 1, kOverLiftThumb = kOverLift + 1,
                              kOverPress = kOverLiftThumb + 1;
    static_assert(op_ids(OpFamily::Overlay).has(kOverPress), "the overlay ops fit the overlay op block");
    static constexpr int kSheetRows = 22;
    static constexpr uint16_t kOverKeysBand = kOverFan;
    static_assert(kOverKeysBand + 13 <= kOverFan + Keyboard::kFanOps,
                  "a keyboard frame's fade bands take the fan's op ids and run only with no fan");
    static constexpr uint16_t kOverStatus = kOverLiftThumb;
    static constexpr int kPullParts = 1 + kOverStatus - kOverDeco;
    static_assert(kOverPanel < kOverDeco && kOverScrim < kOverDeco && kOverBandPage < kOverDeco &&
                      kOverDeco + kPullParts - 1 <= kOverStatus && kOverStatus < kOverPress &&
                      op_ids(OpFamily::Overlay).has(kOverStatus),
                  "the pull down's panel parts take kOverPanel and the ids from kOverDeco below its status strip's, which has "
                  "the lifted row's thumb id: no row lifts under it");
    static_assert(op_ids(OpFamily::Overlay).apart(op_ids(OpFamily::Np)) &&
                      op_ids(OpFamily::Overlay).apart(op_ids(OpFamily::Move)) &&
                      op_ids(OpFamily::Overlay).apart(op_ids(OpFamily::MoveBands)) &&
                      op_ids(OpFamily::Overlay).apart(op_ids(OpFamily::MoveLeaveBands)) &&
                      op_ids(OpFamily::Overlay).apart(op_ids(OpFamily::MoveRows)),
                  "the overlay toast ops are free in the now playing rest and move frames");
    uint32_t move_renders() const { return move_renders_; }
    uint32_t move_reglyphs() const { return move_reglyphs_; }
    uint32_t shows() const { return shows_; }
    uint32_t none_ticks() const { return none_ticks_; }
    uint32_t move_serial() const { return move_.serial(); }
    uint32_t move_slices() const { return move_slices_; }
    int64_t move_shown_at() const { return mv_.shown; }
    const PageMove& page_move() const { return move_; }
    bool page_moving() const { return move_.live(); }
    bool touch_down() const { return finger_; }
    bool move_boost() const
    {
        int64_t ahead = lyric_boost_at(), start = saver_boost_at();
        return move_.live() || phase_ == Phase::NpEnter || phase_ == Phase::NpExit || wake_.t0 >= 0 || finger_ ||
               glide_running(now_) || (np_.sliding() && now_ - np_.slide_at() < np_.slide_ms()) ||
               (ahead >= 0 && now_ >= ahead) || (start >= 0 && now_ >= start) ||
               (t16_at_ >= 0 && now_ - t16_at_ < (tok::motion_saverFade >> kFxBits));
    }
    void set_boost_lead(int ms) { boost_lead_ = ms; }
    int64_t lyric_boost_at() const;
    int64_t saver_boost_at() const;
    void set_move_forms(const MoveForms& f) { forms_ = f; }
    const Frame& move_frame() const { return move_fr_; }
    size_t move_arrive_mask();
    bool move_arrive_opaque() const { return mv_.arrive_opaque; }
    const FrameSources& move_sources() const { return move_src_; }
    const Frame& over_frame() const { return over_fr_; }
    int over_ms(Over k, bool closing) const;
    uint32_t overlay_renders() const { return over_renders_; }
    uint32_t overlay_preps() const { return over_preps_; }
    uint32_t layer1_gen() const { return layer1_gen_; }
    void test_layer1_write() { menu_scratch(); }
    const FrameSources& over_sources() const { return over_src_; }
    bool move_frame_ok() const { return move_ok_; }
    void test_np_gate(int ms) { np_gate_ = ms; }
    void test_pop_page(int64_t now) { pop_page(now); }
    void test_card_close(int64_t now) { close_card_overlays(now); }
    void test_mode_leave(int64_t now) { mode_leave(now); }
    Event test_move_map(Event e)
    {
        move_touch(e);
        return e;
    }
    size_t content_mask_bytes() const;
    bool word_shown() const { return mv_.word_drawn; }
    bool move_rows() const { return mv_.rows; }
    bool move_bands_drawn() const { return mv_.bands_drawn; }
    bool move_np_whole() const { return mv_.np_whole; }
    NpForm move_np_form() const { return mv_.np_form; }
    NpLeave move_np_leave() const { return mv_.np_leave; }
    size_t move_np_bands() const { return mv_.np_lbands.size(); }
    Rect move_np_band(size_t i) const { return i < mv_.np_lbands.size() ? mv_.np_lbands[i] : Rect{}; }
    Part move_np_band_part(size_t i) const { return i < mv_.np_lparts.size() ? mv_.np_lparts[i] : Part::Count; }
    bool move_to_home() const { return mv_.to_home; }
    size_t held_inputs() const { return held_.size(); }
    int move_np_slice() const { return mv_.np_slice; }
    uint32_t np_strip_renders() const { return np_strip_renders_; }
    bool move_np_masked() const { return mv_.np && !mv_.arrive_opaque; }
    Rect move_np_part(int i) const { return mv_.np_part[i]; }
    Rect move_np_col(int i) const { return i ? mv_.np_col2 : mv_.np_col1; }
    Rect move_np_src() const { return mv_.np_src; }
    Rect move_np_pane_src() const { return mv_.np_pane_src; }
    Rect move_np_reach() const { return mv_.np_reach; }
    Rect move_np_peek_cut(int i) const { return mv_.np_peek_cut[i]; }
    Rect move_np_peek() const { return mv_.np_peek_r; }
    int move_np_peek_eye() const { return mv_.np_peek_eye; }
    Rect move_np_ring() const { return mv_.np_ring; }
    Part move_np_leg(size_t i) const { return i < mv_.np_legs.size() ? mv_.np_legs[i] : Part::Count; }
    bool move_arrive_owed() const { return mv_.arrive_owed; }
    int64_t morph_end_at() const { return mv_.morph_end; }
    bool move_clocked() const { return move_.clocked(); }
    uint32_t np_ring_renders() const { return np_ring_renders_; }
    void set_leave_clock(std::function<int64_t()> c) { leave_clock_ = std::move(c); }
    void set_input_waiting(std::function<bool()> f) { input_waiting_ = std::move(f); }
    void set_all_up(std::function<bool()> f) { all_up_ = std::move(f); }
    void set_own_down(std::function<int()> f) { own_down_ = std::move(f); }
    void set_power_since(std::function<int64_t()> f) { power_since_ = std::move(f); }
    void set_key_down(std::function<void(bool)> f)
    {
        key_down_ = std::move(f);
        if (key_down_)
            key_down_(style_on());
    }
    void set_bt_held(std::function<bool(const std::string&)> f) { bt_held_ = std::move(f); }
    void set_leave_warm(bool on)
    {
        leave_.on = on;
        if (!on)
            leave_drop();
    }
    bool leave_warm() const { return leave_.on; }
    void shot_leave_restart() { leave_restart(); }
    bool shot_np_target() const { return np_target(); }
    int shot_leave_form() const { return leave_.form; }
    bool leave_ready() const { return leave_kept() && leave_.whole && leave_.owed.empty() && leave_.glyph_r.empty(); }
    uint32_t leave_hits() const { return leave_.hits; }
    size_t shot_leave_page_px() const;
    uint32_t leave_misses() const { return leave_.misses; }
    size_t leave_owed() const { return leave_.owed.size(); }
    int leave_took_rects() const { return leave_.took_rects; }
    int64_t leave_took_area() const { return leave_.took_area; }
    bool shot_leave_took() const { return leave_took_; }
    int64_t shot_leave_take_area() const { return leave_.take_area; }
    int64_t leave_step_ns() const { return leave_.step_ns; }
    int64_t leave_item_ns() const { return leave_.item_ns; }
    int64_t leave_band_max() const { return leave_.band_max; }
    void set_leave_rows(int rows) { leave_.fixed = rows; }
    void leave_stats_reset() { leave_.step_ns = leave_.item_ns = leave_.band_max = leave_.band_take = 0; }
    int leave_rows(bool home) const { return leave_.rows[home ? 1 : 0]; }
    std::vector<Rect> leave_owed_rects() const
    {
        std::vector<Rect> v;
        for (const LeaveOwe& o : leave_.owed)
            v.push_back(o.r);
        return v;
    }
    Rect shot_watermark_rect() const { return watermark_rect(); }
    void shot_pd_np(int64_t now) { pd_np(now); }
    void shot_sprites(int64_t now) { ensure_sprites(now); }
    void shot_phone_active(bool on) { phone_.active = on; }
    void shot_play_tile(int64_t now) { play_tile(now, false); }
    void shot_play_open(int64_t now);
    void shot_first_next(int64_t now) { first_next(now); }
    int shot_first_step() const
    {
        return shown(PageId::FirstStart) ? (int)first_path_.back() : shown(PageId::Wifi) ? -1 : -2;
    }
    void shot_untimed() { wall_timed_ = false; }
    void shot_first_end(int64_t now) { first_end(now); }
    void shot_bt_press(int key, int64_t now) { style_bt_press({key, {}}, now); }
    void shot_open_page(PageId id, int64_t now)
    {
        if (id == PageId::Settings)
            open_settings_page(now);
        else if (id == PageId::Bt)
            open_bt_page(now);
        else if (id == PageId::UsbDac)
            enter_usb_dac(now);
        else if (id == PageId::CompanionPair)
            pair_start(false, now);
        else
            push_page(id, now);
    }
    int64_t take_leave_band()
    {
        int64_t b = leave_.band_take;
        leave_.band_take = 0;
        return b;
    }
    size_t word_count(const std::string& text) const;
    void shot_rerender_arrive()
    {
        mv_.arrive_ok = false;
        mv_.slice = 0;
    }
    int move_band_count() const { return mv_.bands; }
    int move_hidden_row() const { return mv_.hide_row; }
    const StackEntry& pending_entry() const { return pending_entry_; }
    bool start_shown() const { return mv_.start_drawn; }
    size_t word_sets() const;
    size_t word_area(const std::string& text) const;
    int word_width(const std::string& text) const;
    static constexpr size_t kWordResidents = 3;
    size_t morph_sets() const;
    size_t fade_sets() const;
    struct Retarget {
        uint32_t seq = 0;
        MoveKind kind = MoveKind::None;
        const char* morph = "";
        const char* zoom = "";
        std::string morph_word, zoom_word;
        long used_kb = -1, room_kb = -1;
        int64_t read_at = -1;
    };
    const Retarget& retarget_last() const { return retarget_; }
    std::string morph_word() const { return mv_.morph ? mv_.word : std::string(); }
    std::string morph_other() const { return mv_.morph ? mv_.other_word : std::string(); }
    const std::string& leave_header_word() const { return mv_.leave_word; }
    uint32_t layer0_gen() const { return layer0_gen_; }
    uint32_t content_gen() const { return content_gen_; }
#ifdef FD_GL
    uint32_t leave_gen() const { return leave_gen_; }
#else
    uint32_t leave_gen() const { return layer0_gen_; }
#endif
    bool move_prepared() const { return mv_.prepared; }
    bool move_prep_on() const { return prep_ok_ || prep_band_ >= 0; }
    bool move_press_painted() const { return press_.painted; }
    uint32_t arrive_misses() const { return arrive_misses_; }
    void set_press_rows(int rows) { press_rows_ = rows; }
    void set_prep_late(bool on) { prep_late_ = on; }
    bool press_late() const;
    bool home_ahead() const;
    void prep_after(int64_t target, bool drew);
    void set_press_words(bool on) { press_words_ = on; }
    void set_press_home(bool on) { press_home_on_ = on; }
    uint32_t press_steps() const { return press_steps_; }
    uint32_t press_takes() const { return press_takes_; }
    bool press_mask_held() const { return press_mask_; }
    size_t np_pre_bytes() const { return np_pre_.size(); }
    const void* np_pre_data() const { return np_pre_.data(); }
    void set_edge_prep(bool on) { edge_on_ = on; }
    uint32_t edge_rows() const { return edge_rows_; }
    uint32_t pop_rows() const { return pop_rows_; }
    TextStyle page_header_style(PageId id) const { return header_style(id); }
    int move_leave_anchor() const { return mv_.leave_anchor; }
    int move_leave_top() const { return mv_.leave_bands > 0 ? mv_.leave_y[0] : -1; }
    int move_leave_bottom() const { return mv_.leave_bands > 0 ? mv_.leave_y[mv_.leave_bands - 1] : -1; }
    const std::string& move_zoom_word() const { return mv_.zoom; }
    bool morph_leave_shown() const { return mv_.leave_sprite; }
    bool morph_arrive_shown() const { return mv_.arrive_sprite; }
    static constexpr size_t kWordArea = board::kWordColor                          ? (size_t)1 << 21
                                        : board::kWordResident && !Backend::spans() ? (size_t)1 << 20
                                                                                    : (size_t)1 << 19;
    uint32_t word_builds() const { return word_builds_; }
    bool holding() const { return hold_at_ >= 0; }
    size_t warm_left() const { return warm_now_.size() + warm_idle_.size(); }
    size_t warm_now_left() const { return warm_now_.size(); }
    int64_t take_warm_now_ns() { return std::exchange(warm_now_ns_, 0); }
    bool warm_due() const;
    size_t icons_unpressed() const { return icon_at_ < icon_press_at_ ? icon_press_at_ - icon_at_ : 0; }
    void set_holds(bool on) { holds_off_ = !on; }
    void set_warm_clock(std::function<int64_t()> c) { warm_clock_ = std::move(c); }
    int64_t warm_pass_ns() const { return warm_pass_ns_; }
    int64_t warm_step_ns() const { return warm_step_ns_; }
    Hub& hub() { return hub_; }
    Hub& search_hub() { return search_hub_; }
    Hub& books_hub() { return books_hub_; }
    const std::string& search_query() const { return search_query_; }
    void shot_query(const std::string& q) { search_query_ = q; }
    void shot_search_kbd(bool on) { search_kbd_ = on; }
    std::shared_ptr<const SearchIndex> search_index() const { return search_index_; }
    void set_search_index(std::shared_ptr<const SearchIndex> index) { pending_search_ = std::move(index); }
    void open_search(int64_t now);
    int search_carry() const;
    int search_fd() const { return search_worker_.event_fd(); }
    void search_poll(int64_t now);
    bool search_idle() const { return search_worker_.idle(); }
    size_t searches_cached() const { return search_cache_.size(); }
    size_t search_cache_bytes() const;
    void copies_beat();
    SearchWorker& search_worker() { return search_worker_; }
    uint32_t search_dropped() const { return search_dropped_; }
    std::shared_ptr<const SearchHits> search_hits(const std::string& query) const;
    Quickplay& quickplay() { return qp_; }
    void set_marks(Marks* m)
    {
        marks_ = m;
        marks_gen_++;
        if (player_)
            player_->set_marks(m);
    }
    void set_reader(BookReader* r) { read_.set_source(r); }
    void read_book(const std::string& path, uint64_t size, int64_t mtime, int64_t now);
    void set_shelf(std::shared_ptr<const ShelfList> s);
    std::vector<uint64_t> take_lost_covers() { return tiles_.take_lost(); }
    void read_news(int64_t now);
    bool read_settled();
#if FD_DEVCTL
    void read_drop(int64_t now) { read_release(now); }
    std::string read_note();
#endif
    void set_play_log(PlayLog* l) { playlog_ = l; }
    void set_listen_log(ListenLog* l) { listen_ = l; }
    bool stats_ready() const { return stats_ready_; }
    void open_stats(int64_t now);
    void listen_quit();
    void set_card_log(CardLog* l) { cardlog_ = l; }
    void set_boot_clock(std::function<int64_t()> f) { boot_ = std::move(f); }
    bool clock_to(int64_t s, bool has_zone, int32_t zone, int64_t step_s = 0);
    void sntp_clock(int64_t s, int32_t zone, int64_t now);
    bool sntp_failing() const { return sntp_failed_; }
    void clock_agreed() { wall_timed_ = true; }
    void set_favorites(Favorites* favs, Favorites* dislikes);
    void zone_boot();
    void zone_tick(int64_t now);
    int place() const { return place_; }
    void set_lyrics_source(ArtService* a) { lyrics_src_ = a; }
    void set_backdrops(ArtService* a)
    {
        bd_src_ = a;
        if (a)
            a->set_shade(NowPlaying::backdrop_shade(), NowPlaying::backdrop_folded(), palette(dark_scheme()).bg);
        if constexpr (board::kReader)
            if (a)
                read_.set_pics([a](DecodeAsk k) { a->decode(std::move(k)); },
                               [a](uint64_t id, long need) { return a->book_room(id, need); });
    }
    void set_ahead(bool on) { ahead_on_ = on; }
    void set_row_request(bool on) { row_on_ = on; }
    void set_ahead_gate(long kb) { ahead_gate_kb_ = kb; }
    long ahead_reserve_kb() const;
    void set_ahead_mem(std::function<bool(long&, long&)> f) { ahead_mem_ = std::move(f); }
    bool mtp_starting();
    const std::vector<uint32_t>& ahead_targets() const { return ahead_targets_; }
    void set_update_art(ArtService* a)
    {
        upd_art_ = a;
        if (a)
            a->set_minor(prefs().minor_updates);
    }
    void set_news(std::vector<FwChange> n) { news_ = std::move(n); }
    void set_quiet_hold(bool on) { quiet_hold_ = on; }
    void quiet_input(int64_t now) { quiet_from_ = std::max(quiet_from_, now); }
    void start_dark(int64_t now);
    bool update_hold() const { return upd_hold_ || upd_confirmed_ || (sys_ && sys_->card_keeping()); }
    bool file_read(FileRead& fr);
    void svc_lyrics_ready(const std::string& path);
    void svc_art_ready(const std::string& id, const std::string& ref);
    void svc_report(const std::string& id, uint32_t stream, const std::string& report);
    void svc_quit();
    bool svc_cover_of(uint32_t track, std::string& id, std::string& ref) const;
    bool phone_cover(uint32_t track, ArtSource& out) const;
    bool link_phone_known(const std::string& path) const;
    void link_lyrics_changed(uint64_t id);
    const Lyrics* link_lyrics(uint64_t id) const;
    const Lyrics* link_svc_lyrics(const std::string& id, uint64_t key) const;
    std::shared_ptr<const Snapshot> link_snapshot() const { return player_ ? player_->library() : nullptr; }
    bool link_stored_art(const Snapshot* s, uint32_t album, uint64_t& id) { return tiles_.stored_art(s, album, id); }
    bool link_phone() const { return phone_track(); }
    const PhoneArt* link_phone_art() const;
    uint32_t link_track_at(uint32_t slot) const { return player_ ? player_->track_at(slot) : kNone; }
    uint32_t link_key_at(uint32_t slot) const { return player_ ? player_->key_at(slot) : 0; }
    uint32_t link_fade_ms(uint32_t slot, uint32_t next) const { return player_ ? player_->fade_ms(slot, next) : 0; }
    uint32_t link_level() const
    {
        return player_ ? (uint32_t)player_->volume() << 8 | (uint32_t)player_->shown_percent() : 0;
    }
    uint32_t link_out() const;
    bool link_raises(const LinkCommand& c) const
    {
        if (!player_ || player_->volume_fixed())
            return false;
        return c.body.has("set")       ? c.body.u("set") > (uint64_t)player_->volume()
               : c.body.has("percent") ? c.body.u("percent") > (uint64_t)player_->shown_percent()
                                       : c.body.i("step") > 0;
    }
    uint32_t link_queue_slot() const { return player_ ? player_->slot() : kNone; }
    const std::vector<uint64_t>* link_history() const { return marks_ ? &marks_->history() : nullptr; }
    uint32_t link_history_rev() const { return marks_ ? marks_->rev() : 0; }
    const Lyrics& lyrics() const { return lyrics_; }
    Dir lyrics_dir() const { return lyr_dir_; }
    bool lyrics_hidden() const { return lyr_hidden_; }
    uint32_t lyrics_texts() const { return lyr_texts_; }
    int32_t lyric_offset(uint64_t id) const;
    uint64_t offset_id(uint32_t t) const;
    std::vector<std::string> svc_info_lines(const TrackView& v) const;
    void set_lyric_offset(uint32_t t, int32_t ms, bool link, int64_t now, LogBy by = LogBy::Unit);
    enum class LyricsForm : uint8_t { Normal, Text, Mv, Zune };
    bool lyrics_key() const;
    bool power_tier() const;
    bool lyrics_hold() const;
    void undo_lyrics_hold(int64_t at);
    LyricsForm lyrics_form() const;
    bool mv_session() const { return mv_session_; }
    bool mv_run() const { return mv_under() || mv_under_was_; }
    void shot_np_keys(int64_t now) { open_np_keys(now); }
    void shot_guard(int64_t now) { refuse_usb_dac(now); }
    const Image* mv_held_ground() const { return mv_img_.get(); }
    void shot_lyrics_open(bool other, int64_t now) { lyrics_open(other, now); }
    int64_t code_end(int64_t now) const;
    bool screen_hold(int64_t now) const;
    int64_t saver_line_due() const;
    void shot_saver_after(int64_t ms) { saver_after_ms_ = ms; }
    int64_t saver_after() const { return saver_after_ms_; }
    void shot_open_adjust(int64_t now) { open_adjust(Adj::Balance, now); }
    void shot_open_clock(int64_t now) { open_clock_picker(false, now); }
    void shot_open_music(int64_t now)
    {
        item_open(PageId::Hub, now);
        leave_home(PageId::Hub, now);
    }
    void shot_np_return_after(int64_t ms) { np_return_ms_ = ms; }
    void shot_page_thumb(int64_t now)
    {
        if (ThumbFade* f = top_fade())
            f->show(now);
    }
    void shot_play_stays(bool on) { play_stays_ = on; }
    void shot_saver_pin(int scene) { saver_.pin_next(scene); }
    uint32_t shot_over_ver() const { return over_ver_; }
    uint32_t shot_layer1_gen() const { return layer1_gen_; }
    Rect shot_layer_bounds() const { return layer_bounds_; }
    bool shot_over_banded() const { return over_banded_; }
    Rect shot_over_band() const { return over_band_; }
    uint32_t shot_toast_ver() const { return toast_ver_; }
    bool shot_toast_shown() const { return toast_up(now_); }
    void shot_toast_step(int64_t t) { toast_step(t); }
    void shot_toast_ops(Frame& f) const { toast_ops(f, 10, 11, 12); }
    void shot_next_tick() { frame_seq_++; }
    const FrameSources& shot_toast_src() const { return toast_src_; }
    static_assert(layer_in(LayerBlock::Home, kLayerMenu) && layer_in(LayerBlock::Home, kLayerGlow + 1) &&
                      layer_in(LayerBlock::Home, kLayerTileGlow + 1) && layer_in(LayerBlock::Home, kLayerMenu1) &&
                      layer_in(LayerBlock::Home, kLayerMark1) &&
                      layer_ids(LayerBlock::HomeItems).first == kLayerItem &&
                      layer_in(LayerBlock::HomeParts, kLayerHomeHalo) &&
                      layer_in(LayerBlock::HomeParts, kLayerHomeDisc),
                  "the Home layer ids sit in the Home blocks");
#ifndef FD_ALSA
    void shot_on_show(std::function<void(const Frame&, const FrameSources&, bool)> f) { shot_show_ = std::move(f); }
    void shot_full_redraw()
    {
        menu_stale_ = peek_stale_ = staled("shot");
        over_dirty_ = over_dirty_ || over_ != Over::None;
        saver_.invalidate();
        lock_.invalidate();
        full_redraw("shot_full_redraw");
    }
    bool shot_pan_layers(bool front, int64_t now) { return pan_layers(front, now); }
    bool shot_menu_levels_ok() const { return menu_level_ok_; }
    void shot_menu_run_rows(int rows) { menu_run_.rows = rows; }
    void shot_menu_band(int band) { menu_band_ = band; }
    void shot_pan_frame(int64_t now, fx t, const Surface& dst) { pan_frame(now, t, dst); }
    const FrameSources& shot_frame_sources() const { return home_src_; }
    size_t shot_frame_scratch() const { return backend_.scratch().bytes(); }
    const Frame& shot_home_frame() const { return backend_.base(); }
    const Frame& shot_front_frame() const { return backend_.next(); }
    int shot_ring_alpha(int64_t now) const { return ring_alpha(now); }
    TileCache& shot_tiles() { return tiles_; }
    void shot_qp_front(Canvas& c) { qp_.render_at(c, now_, true, false, qp_.offset(), true, kPortraitH); }
    const char* shot_snap_why() const { return snap_why_; }
    uint32_t shot_snap_helds() const { return snap_helds_; }
    const char* shot_front_snap() const { return front_snap_why_; }
    uint32_t shot_front_helds() const { return front_helds_; }
    void shot_front_snap_on(bool on) { front_snap_on_ = on; }
    const char* shot_front_term(int64_t now) { return front_snap_term(now); }
    int shot_front_band() const { return fbands_.band; }
    int shot_front_throws() const { return fbands_.throws; }
    void shot_leave_whole(int64_t now) { np_home_layer(now, layer_[0]); }
    void shot_page_mask(std::vector<uint8_t>& out);
    void shot_snap(const Surface& dst, int64_t now, Rect band, bool held);
    void shot_home_bare(const Surface& dst, int64_t now);
    void shot_home_subs(const Surface& dst, int64_t now);
    void shot_home_glow(int item, int64_t now, bool pressed);
    void shot_prebuild_menu(int64_t now) { prebuild_menu(now); }
    bool shot_app_layer(uint16_t id, LayerRef& r) const { return AppSrc(*this, home_src_).layer(id, r); }
    uint16_t shot_pane_id(bool arrive) const { return pane_id(arrive); }
    int shot_block_need(PageId id, int k);
    uint32_t shot_block_writes() const { return blk_writes_; }
    void shot_block_owe(int n) { shot_block_owe_ = n; }
    bool shot_album_cpu(Canvas& c, int64_t now);
    int shot_album_marks();
    Rect shot_album_at(AlbumRaster r) const { return alb_at_[(int)r]; }
    int shot_album_h() const { return alb_h_; }
    bool shot_album_window(int& base, int& top, int& bottom) const
    {
        base = alb_mark_.base;
        top = alb_mark_.top;
        bottom = alb_mark_.bottom;
        return alb_mark_.on;
    }
    uint32_t shot_album_run() const { return alb_run_; }
    uint32_t shot_album_rows() const { return alb_rows_; }
    uint32_t shot_album_w7n() const { return alb_w7n_; }
    AlbumQuads shot_album_quads();
    bool shot_album_lag() const;
    Rect shot_pane_logged(int k) const
    {
        const DamageLog& d = piv_log_[k];
        return d.n ? d.steps[(d.at - 1 + DamageLog::kDepth) % DamageLog::kDepth].r : Rect{};
    }
    const auto& shot_move_ctx() const { return mv_; }
    int shot_leave_lost();
    uint64_t shot_frame_seq() const { return frame_seq_; }
    void shot_pan_menu_at(int64_t at, int64_t press_at);
    void shot_press_return(bool on) { press_return_on_ = on; }
    void shot_home_enter(int64_t now) { begin_home_enter(now, 0); }
    fx shot_pan_peek(int64_t now) const { return peek_enter_.at(now); }
    void shot_pan_form(const PanForm& f)
    {
        pan_form_ = f;
        menu_stale_ = peek_stale_ = staled("shot");
    }
    bool shot_pan_dump(bool front, int64_t now, const std::string& dir);
    void shot_lyrics(Lyrics l, bool mode);
    void shot_lyrics_load(Lyrics l);
    void shot_plain_middle();
    void shot_plain_end();
    int shot_np_sheets();
    void shot_np_text(const std::string& title, const std::string& next, bool set_next)
    {
        np_.shot_text(title, next, set_next);
    }
    void shot_np_view(const std::string& artist, uint32_t dur) { np_.shot_view(artist, dur); }
    void shot_vol_seek(int64_t to, int64_t dur)
    {
        vol_.shot_seek(to, dur);
        over_dirty_ = true;
    }
    void shot_vol_text(std::string artist, std::string title)
    {
        shot_vol_artist_ = std::move(artist);
        shot_vol_title_ = std::move(title);
    }
    void shot_bt_glyph()
    {
        bt_glyph_ = true;
        np_.invalidate("shot_bt_glyph");
    }
    void shot_song_modes(bool shuffle, fa::Repeat repeat, int64_t now)
    {
        player_->set_shuffle(shuffle);
        player_->set_repeat(repeat);
        poll_player(now);
        np_.invalidate("shot_song_modes");
    }
    void shot_link_glyph()
    {
        link_glyph_ = true;
        np_.invalidate("shot_link_glyph");
    }
    void shot_toggle_lyrics(int64_t now) { lyrics_toggle_key(now, false); }
    void shot_toast(int64_t now, const std::string& title, const std::string& body) { toast_.show(now, title, body); }
    void shot_typed(int64_t now, const std::string& text) { toast_.show(now, text, "", false, true); }
    void shot_track_toast(int64_t now, const std::string& artist, const std::string& title)
    {
        toast_.show(now, artist, title, true);
    }
    void shot_adjust_lines(const std::string& line1, const std::string& line2)
    {
        adj_hud_.open(over_start_, adj_hud_.cols(), line1, line2);
        over_dirty_ = true;
    }
    void shot_delete_ro(int64_t now) { delete_refused("album not deleted", "", DelWhy::ReadOnly, now); }
    NowPlaying& shot_now_playing() { return np_; }
    void shot_saver_scene(int scene, int64_t now)
    {
        saver_.shot_scene(scene, now);
        saver_logged_at_ = saver_.scene_at();
    }
    void shot_saver_title(std::string a) { shot_saver_title_ = std::move(a); }
    void shot_saver_artist(std::string a) { shot_saver_artist_ = std::move(a); }
    void shot_saver_album(std::string a) { shot_saver_album_ = std::move(a); }
    void shot_saver_art(int64_t until, bool cut)
    {
        if (cut)
            saver_.shot_tiles(until);
        else
            shot_art_until_ = until;
    }
    bool shot_np_whole() const { return np_whole(); }
    int64_t shot_np_out_at() const { return np_out_at_; }
    void shot_backup_ask(std::string path) { backup_ask_ = std::move(path); }
    void shot_nav_strip(int64_t now) { strip_.show(now); }
    void shot_idle_hook(std::function<void()> f) { idle_hook_ = std::move(f); }
    void pd_reference(const Surface& dst, int64_t now, int inset = 0);
#endif
    bool shot_album_ring(int i, int& x, int& y);
    bool nav_on() const { return nav_held_ || prefs().nav_bar; }
    bool gestures_on() const { return prefs().gestures; }
    bool nav_strip_shown(int64_t now) const { return strip_.visible(now); }
    fx nav_strip_eased(int64_t now) const { return strip_.eased(now); }
    const NavBar& nav_bar() const { return nav_; }
    const NavBar::Look& nav_look() const { return nav_drawn_; }
    unsigned nav_set() const;
    void go_home(int64_t now);
    void set_scan(bool scanning, int found, uint32_t requested = 0, uint32_t done = 0,
                  ScanStatus status = ScanStatus::Done, bool ok = true, uint32_t not_read = 0, uint32_t fails = 0,
                  uint32_t raw_faults = 0, const std::string& card = "")
    {
        bool was = hub_.scanning(), drawn = hub_.scan_shown() || books_hub_.scan_shown() ||
                                            in_stack(PageId::Settings) || in_stack(PageId::FirstStart);
        hub_.set_scan(scanning, found);
        books_hub_.set_scan(scanning, found);
        if ((scanning != was && (drawn || hub_.scan_shown() || books_hub_.scan_shown())) || hub_.scan_stale(now_))
            turn_bump(TurnSite::Scan);
        if (scanning && !was)
            scan_failed_ = false;
        scan_req_ = std::max(scan_req_, requested);
        scan_done_ = done;
        scan_status_ = status;
        scan_good_ = ok;
        scan_not_read_ = not_read;
        scan_fail_owed_ = scan_fail_owed_ || fails > scan_fails_;
        scan_fails_ = fails;
        if (raw_faults && !card.empty() &&
            std::find(errors_shown_.begin(), errors_shown_.end(), card) == errors_shown_.end()) {
            errors_shown_.push_back(card);
            sys_event({SysEvent::Toast, SdNote::CheckErrors}, now_);
        }
    }
    void set_scan_fault(ScanFault f)
    {
        if (f == scan_fault_)
            return;
        scan_fault_ = f;
        hub_.set_fault(f);
        books_hub_.set_fault(f);
        turn_bump(TurnSite::Scan);
    }
    void set_join_over(bool on)
    {
        if (on && !join_over_)
            sys_event({SysEvent::Toast, SdNote::JoinOver}, now_);
        join_over_ = on;
    }
    void set_sys(SysLink* s) { sys_ = s; }
    bool usb_debug_to(bool on, int64_t now);
    void set_bt_radio(bool on, int64_t now);
    enum class RadioTap : uint8_t { Absent, Refused, Toggled };
    RadioTap bt_radio_tap(const std::function<void(RadioTap)>& close, int64_t now);
    bool brightness_step(int dir, int64_t now);
    bool brightness_to(int pct, int64_t now);
    void set_wifi_radio(bool on, int64_t now);
    void set_airplane(bool on, int64_t now);
    void set_powered(bool p) { host_powered_ = p; }
    void set_prefs(PrefStore* p);
    void set_first_start(bool on) { first_due_ = on; }
    static Scheme pref_scheme(const Prefs& p);
    const Prefs& base_prefs() const { return prefs_ ? prefs_->get() : local_prefs_; }
    const Prefs& prefs() const { return ov_.any() ? effective() : base_prefs(); }
    const Prefs& effective() const;
    void set_overlay(const Overlay& o, int64_t now);
    uint32_t overlay_refusals() const { return ov_refused_; }
    void switch_pos(bool held, int64_t now);
    bool switch_held() const { return sw_held_; }
    uint8_t hold_acts() const { return sw_acts_; }
    uint8_t hold_lock(bool held) const;
    bool menu_locked() const;
    int cpu_cap() const { return cpu_cap_; }
    int off_after_s() const { return board::kHosted ? 0 : prefs().screen_off_s; }
    int idle_after_min() const { return board::kHosted ? 0 : prefs().idle_min; }
    void set_background(bool on, int64_t now);
    bool background() const { return background_; }
    bool frames_hidden() const { return board::kHosted && background_ && !mini_; }
    bool slices_owed() const { return peek_run_.stage || menu_run_.stage || (qp_run_.stage && qp_miss()); }
    bool home_enter_on() const { return phase_ == Phase::HomeEnter && (enter_wait_.on || home_entering(now_)); }
    bool enter_waiting() const { return phase_ == Phase::HomeEnter && enter_wait_.on && !run_on(); }
    void set_enter_reading(bool on) { enter_reading_ = on; }
    enum Opening { kOpenPull, kOpenSettings, kOpenMusic, kOpenVolume, kOpenings };
    void set_openings(std::function<void(int)> begin, std::function<void(int, bool)> end)
    {
        opening_begin_ = std::move(begin);
        opening_end_ = std::move(end);
    }
    void openings_watch(bool rest);
    bool openings_still(int64_t now);
    bool on_np() const { return phase_ == Phase::Np; }
    void set_openings_pending(bool on) { openings_pending_ = on; }
    bool take_sliced()
    {
        bool s = sliced_;
        sliced_ = false;
        return s;
    }
    void keep_prompt(const std::string& target, bool playing, int64_t now);
    int take_keep()
    {
        int k = keep_pick_;
        keep_pick_ = 0;
        return k;
    }
    void keep_cancel(int64_t now);
    bool keep_up() const { return over_ == Over::Dialog && dialog_ == DialogKind::Keep; }
    void set_mini(bool on, int64_t now);
    bool mini() const { return mini_; }
    bool mini_fade(int64_t now);
    fx layer_k() const { return layer_k_; }
    bool bt_open() const { return held(PageId::Bt); }
    bool take_mini_hide()
    {
        bool h = mini_hide_;
        mini_hide_ = false;
        return h;
    }
    bool take_mini_close()
    {
        bool c = mini_close_;
        mini_close_ = false;
        return c;
    }
    void host_toast(const char* text, int64_t now) { toast_.show(now, text, ""); }
    bool lock_on() const { return !board::kHosted && prefs().screen_lock; }
    void set_about(std::string version, std::string binary, std::string root)
    {
        version_ = std::move(version);
        binary_ = std::move(binary);
        root_ = std::move(root);
    }
    void jack_edge(JackState s, int64_t now);
    void line_moved(int64_t now);
    bool line_bridge() const;
    void jack_wake(JackState s, int64_t now);
    void jack_second(bool on)
    {
        if (!player_ || on == player_->jack_second())
            return;
        if (!on && jack_detect_ && jack_ == JackState::In && !player_->usb_wired())
            jack_pause();
        if (on) {
            newest_jack_ = true;
            pick_path_.clear();
        }
        player_->set_jack_second(on);
    }
    void set_led(bool writable) { led_ok_ = writable; }
    void set_charge(bool available) { charge_ok_ = available; }
    void set_speed_ok(bool available) { speed_ok_ = available; }
    void set_jack_detect(bool reads)
    {
        jack_reads_ = reads;
        jack_detect_ = reads && prefs().jack_detect;
    }
    void set_jack_send(std::function<void()> f) { jack_send_ = std::move(f); }
    void set_jack_open(bool open) { jack_open_ = open; }
    void set_style_faces(bool on) { style_faces_ = on; }
    void cancel_touch();
    void touch_cut(int64_t now);
    void touch_lost(int64_t now);
    Chrome* header_chrome(PageId id) { return chrome_of(id); }
    const Chrome* header_chrome(PageId id) const { return const_cast<App*>(this)->chrome_of(id); }
    void shot_page_paint(Canvas& c);
#ifndef FD_ALSA
    bool shot_page_parts();
    bool shot_page_form(const std::string& how);
    void shot_page_ranges(int& whole, int& all) const;
#endif
    void shot_page_full() { page_full_ = true; }
    bool shot_page_full_owed() const { return page_full_; }
    void shot_page(PageId id)
    {
        stack_push(id, top());
        settle_phase();
    }
    void test_pd_page(PageId id, int64_t now) { pd_page(id, now); }
    void volume_sync();
    LedState led_state() const;
    void set_clock(std::function<int64_t()> wall, std::function<bool(int64_t)> set)
    {
        wall_ = std::move(wall);
        set_clock_ = std::move(set);
        if (player_)
            player_->set_wall(wall_);
    }
    void set_zone_of(std::function<int32_t(int64_t)> f) { zone_of_ = std::move(f); }
    void set_net_time(std::function<int64_t()> utc, std::function<bool()> agreed,
                      std::function<int64_t()> alone = nullptr)
    {
        net_utc_ = std::move(utc);
        net_agreed_ = std::move(agreed);
        net_alone_ = std::move(alone);
    }
    void set_rescan(std::function<uint32_t()> f) { rescan_ = std::move(f); }
    void set_moves_applied(std::function<void(const std::string&, uint64_t)> f) { moves_applied_ = std::move(f); }
    void set_retagged(std::function<void(const std::vector<std::string>&, LogBy, bool, bool)> f) { retagged_ = std::move(f); }
    void set_rescan_paths(std::function<void(const std::vector<std::string>&)> f) { rescan_paths_ = std::move(f); }
    void set_root_access(std::function<int(const char*, int)> f) { root_access_ = std::move(f); }
    void set_rebuild(std::function<uint32_t()> f) { rebuild_ = std::move(f); }
    void set_lyric_looks(std::function<bool(uint32_t)> f) { lyr_looks_ = std::move(f); }
    void gpu_lost();
#ifdef FD_GL
    using GpuLayer = fd::GpuLayer;
    static int list_tall();
    static std::vector<GpuSlotSize> gpu_classes(bool probe = false, const int* counts = kGpuClassCounts.data(),
                                                bool fold = true);
    static std::string gpu_misfit(Fonts& fonts);
    static std::string home_canvas_line();
    static const HudLayout& hud_layout(bool adjust);
    static constexpr int kHudPad = 2;
    static bool hud_slot_src(int atlas, int slot, Rect r, GlSrc& s);
    static constexpr int kUpProbeSlot = kGpuProbeKey;
    void gpu_attach(Presenter* p)
    {
        gpu_p_ = p;
        backend_.attach(*p, twins_, gpu_classes(up_probe_on_, kGpuClassCounts.data(), fold_on_),
                        gpu_class_bit(kClsScreen), up_probe_on_);
        subs_warm_on_ = alb_warm_on_ = false;
        home_warm_.clear();
        read_warm_.clear();
        prep_words_.clear();
        rest_words_.clear();
        move_words_.clear();
        hud_atlas_say();
    }
    void shot_fold(bool on) { fold_on_ = on; }
    void set_up_probe(bool on)
    {
        up_probe_on_ = on;
        if (gpu_p_)
            gpu_attach(gpu_p_);
    }
    GpuStats gpu_stats() const { return backend_.stats(); }
    bool gpu_frames() const { return backend_.frames(frame_seq_); }
    uint64_t frame_seq() const { return frame_seq_; }
    int gpu_depth() const { return backend_.depth(); }
    GpuPaths gpu_paths() const { return backend_.paths(); }
    GpuUps gpu_ups(uint32_t seq) const { return backend_.ups_of(seq); }
    uint32_t table_skips() const { return backend_.table_skips(); }
    uint32_t ahead_tskips() const { return ahead_tskips_; }
    GlHeld gpu_held() const { return backend_.held(); }
    void shot_gpu_off(bool on) { shot_gpu_off_ = on; }
    bool shot_gpu_lag() const { return gpu_lag(); }
    int64_t shot_gpu_ahead_wake() const { return gpu_ahead_wake(); }
#ifndef FD_ALSA
    static inline void (*shot_rig)(App& app, Presenter& p, Presenter* gpu) = nullptr;
    uint32_t shot_mv_ver(int role) const { return gpu_mv_[role - gl::MvB0].ver; }
    bool shot_mv_whole(int role) const
    {
        const GpuLayer& l = gpu_mv_[role - gl::MvB0];
        return l.painted && l.rows >= l.t.h;
    }
    size_t shot_np_band_owed() const { return np_band_owed_.size(); }
    void shot_np_band_add(Rect b) { np_band_add(b); }
    Rect shot_np_band(size_t i) const { return i < np_band_owed_.size() ? np_band_owed_[i] : Rect{}; }
    uint32_t shot_np_band_sent() const { return np_band_sent_; }
    int64_t shot_np_band_bytes() const { return np_band_bytes_; }
    void shot_mv_stale(int role) { gpu_mv_[role - gl::MvB0].stamp = 0; }
    int shot_mv_rows(int role) const { return gpu_mv_[role - gl::MvB0].rows; }
    void shot_gpu_attach(Presenter* p, const int* counts, GpuClassMask evict);
    const GlBackend& shot_backend() const { return backend_; }
    GlBackend& shot_backend() { return backend_; }
    int shot_op_key(const Op& o) const { return twins_.op_key(o); }
    const HudPut& shot_hud_put(int atlas) const { return hud_put_[atlas]; }
    fd::Shown shot_hud_show(Frame& f, Presenter& p, int64_t now, bool adjust);
    bool shot_pan_frame() const { return shot_pt_ >= 0; }
    void shot_gpu_force(int frames, int kind) { backend_.force(frames, kind); }
    void shot_gpu_wedge(int frames) { backend_.wedge(frames); }
    void shot_gpu_tick(int64_t bytes) { backend_.set_tick_budget(bytes); }
    void shot_move_spare(int64_t ns) { shot_spare_ = ns; }
    uint32_t shot_prep_rev(PageId id) { return prep_stamp(id).rev; }
    Surface shot_layer0() { return layer_[0].surface(); }
    void shot_page_oracle(const Surface& dst, int64_t now)
    {
        snapshot_state(now);
        render_snapshot(dst, now, false, false, false);
    }
    void shot_land_capture(Buffer* b) { shot_land_ = b; }
    void shot_move_cpu(const Surface& dst);
    void shot_gpu_first_tick(int64_t bytes) { gpu_first_tick_ = bytes; }
    void shot_gpu_rest_tick(int64_t bytes) { gpu_rest_tick_ = bytes; }
    bool shot_np_snap_on() const { return np_snap_current(); }
    void shot_np_nosnap(bool on) { shot_np_nosnap_ = on; }
    bool shot_np_flatten(const Surface& dst);
    bool shot_np_snap_write();
    std::string shot_np_snap_why() const;
    uint32_t shot_leave_ver() const { return leave_.ver; }
    uint32_t shot_turn_gen() const { return turn_gen_; }
    uint32_t shot_warm_status() const { return warm_stamp().status; }
    uint32_t shot_page_warm_status(PageId id) const { return page_warm(id).status; }
    uint64_t shot_hub_thumbs();
    int shot_hub_thumb_px() const;
    int shot_thumb_key() const { return stack_.empty() ? -1 : thumb_key(top()); }
    uint16_t shot_pivot_in();
    bool shot_home_warm() const { return warmed_on_ && warmed_gen_ == leave_gen_; }
    void shot_open_queue(int64_t now) { open_queue(now); }
    Rect shot_pivrow_ink() const { return mv_.pivrow_ink; }
    int shot_tail_rows() const { return mv_.tail_on ? mv_.tail.buf.h : 0; }
    void shot_font_budget(int cap) { fonts_.begin_frame(cap); }
    void shot_home_sub(size_t i, const std::string& s);
    void shot_lock_show(int64_t now) { lock_show(now, lock_keep(), false); }
    void shot_lock_hide() { lock_hide(); }
    bool shot_scratch_bound()
    {
        Surface s = layer_[0].surface();
        return hub_.scratch_on(s) && search_hub_.scratch_on(s) && hits_hub_.scratch_on(s) && books_hub_.scratch_on(s);
    }
    uint32_t shot_gpu_ver(uint16_t layer) const
    {
        if (layer == kTailToast || layer == kTailToastGlow)
            return layer == kTailToast ? toast_ver_ : toast_glow_ver_;
        return layer == kLayerTileGlow || layer == kLayerTileGlow + 1 ? tile_glow_[layer - kLayerTileGlow].ver : 0;
    }
    uint32_t shot_gpu_key(uint16_t layer) const
    {
        if (layer == kTailToast || layer == kTailToastGlow)
            return gpu_painted_id(layer == kTailToast ? (int)gl::Toast : (int)gl::ToastGlow, toast_gen_);
        return 0;
    }
    uint32_t shot_peek_gen() const { return peek_gen_; }
    Rect shot_toast_rect() const { return toast_.rect(); }
    const Toast::Look& shot_toast_look() const { return toast_look_; }
    bool shot_toast_on() const { return toast_on_ && toast_seq_ == frame_seq_; }
    bool shot_toast_now(Toast::Look& l) const
    {
        Toast t = toast_;
        return t.visible(now_) && t.look(fonts_, now_, l);
    }
    int shot_move_role(uint16_t id) const { return move_role(id); }
    Chrome* shot_chrome(PageId id);
    bool shot_pivot_cpu(const Frame& f, Canvas& c);
    bool shot_chrome_lag() const { return chrome_lag(); }
    uint32_t shot_ahead_hud() const { return ahead_hud_; }
    uint32_t shot_ahead_page() const { return ahead_page_; }
    uint32_t shot_ahead_np() const { return ahead_np_; }
    bool shot_chrome_ready() const { return chrome_ready(); }
    std::string shot_chrome_rest() const;
    int64_t shot_ahead_left() const { return gpu_rest_tick_ - hold_take_ - backend_.ahead_used(); }
    uint64_t shot_gpu_run_seq() const { return backend_.run_seq(); }
#endif
    const GlFrameCmd* shot_gpu_cmd(int64_t& at, fx& t) const { return backend_.cmd(at, t); }
#endif
#ifdef FD_BOARD_A105
    void set_restore(std::function<bool()> f) { restore_ = std::move(f); }
    void set_boot_target(std::function<std::string(BootTarget)> f) { boot_target_ = std::move(f); }
#endif
    void set_persist(Persist* p) { persist_ = p; }
    void set_home_record(std::string path) { home_record_ = std::move(path); }
    void set_log(ChgLog* l) { log_ = l; }
    void set_settings_owed(std::shared_ptr<SettingsOwed> o) { set_owed_ = std::move(o); }
    std::shared_ptr<Took> sync_own(const SyncPass& p, int64_t now, std::string& why, bool& held);
    bool sync_list_busy(const std::string& source) const { return pled_.saving(source); }
    void sync_list_gone(const std::string& source);
    void sync_own_end();
    bool sync_kept(uint64_t under, std::string& why);
    std::shared_ptr<Took> sync_take(const SyncPass& p, std::string& why, bool& held);
    bool sync_back() const;
    int sync_bring_back();
    void sys_event(const SysEvent& e, int64_t now);
    void format_drop();
    bool storage_shown() const { return storage_; }
    std::pair<fx, fx> storage_row() const;
    bool storage_pressed() const { return storage_down_; }
    bool usb_dialog_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::Usb; }
    bool delete_song_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::DeleteSong; }
    bool delete_album_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::DeleteAlbum; }
    const std::vector<std::string>& dialog_items() const { return dialog_items_; }
    const std::string& menu_title() const { return menu_.title(); }
    const std::vector<std::string>& menu_items() const { return menu_.items(); }
    bool confirm_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::Leave; }
    bool delete_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::Delete; }
    bool eq_delete_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::EqDelete; }
    bool eq_confirm_open() const
    {
        return over_ == Over::Dialog &&
               (dialog_ == DialogKind::EqDelete || dialog_ == DialogKind::EqUpdate || dialog_ == DialogKind::EqReset);
    }
    bool update_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::Update; }
    bool format_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::Format; }
    bool check_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::Check; }
    bool rebuild_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::Rebuild; }
    bool pair_code_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::PairCode; }
    bool discard_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::Discard; }
    const std::string& dialog_title() const { return menu_.title(); }
    int dialog_focus() const { return menu_.focus(); }
    const std::vector<std::string>& dialog_subs() const { return menu_.subs(); }
    bool keys_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::SvcKeys; }
    bool formatting_shown() const { return storage_ && storage_form_ == StoreForm::Formatting; }
    bool working_shown() const
    {
        return storage_ && (storage_form_ == StoreForm::WorkingUsb || storage_form_ == StoreForm::WorkingCard);
    }
    bool quickplay_front() const { return qp_front_; }
    uint32_t art_ask_track() const { return art_ask_ns_ ? art_ask_track_ : kNone; }
    uint32_t warm_build() const { return warm_build_; }
    uint32_t warm_tracks() const { return warm_tracks_; }
    enum BandKind : uint8_t { BandNp, BandLeave, BandPage, BandHome, BandStrips, kBandKinds };
    void take_band_defers(uint32_t* out)
    {
        for (int i = 0; i < kBandKinds; i++)
            out[i] = std::exchange(band_def_[i], 0u);
    }
    bool knob_focus_shown() const { return knob_at_ >= 0; }
    bool pan_dragging() const { return pan_drag_; }
    Rect menu_ink() const { return menu_ink_; }
    Surface menu_layer() { return layer_[1].surface(); }
    const uint8_t* menu_mask();
    bool page_idle(PageId id, int64_t now) const;
    bool page_in_motion(PageId id, int64_t now) const;
    bool page_still(PageId id, int64_t now) const;
    bool page_held(PageId id, int64_t now, HeldRows* out) const;
    fx pan_at(int64_t now) const { return pan_.at(now); }
    bool pan_shown() const { return pan_moving_ || pan_drag_; }
    static constexpr const char* kPanLabel = "qp-pan";
#ifdef FD_GL
    enum class MotionId { Pan, HomeEnter, Move, NpEnter, NpExit, Backdrop, Saver, Lyric, Count };
    struct Motion {
        const char* label = "";
        const char* part = "";
        int64_t begin = -1;
        bool shown = false;
        int ms = 0;
        std::string name() const { return *part ? std::string(label) + "-" + part : std::string(label); }
    };
    Motion motion(MotionId id) const;
    void slot_dump(const std::string& dir);
#endif
    struct T5Probe {
        uint32_t gen = 0, shown = 0;
        int64_t commit = -1;
        bool hold = false;
        uint32_t run = 0;
        PageId page = PageId::Hub;
        int64_t at = -1, last = -1;
    };
    const T5Probe& t5_probe() const { return t5_probe_; }
    bool pan_ending(int64_t now) const
    {
        return board::kMipPan && pan_moving_ && pan_built_ && pan_now(now) >= pan_.end();
    }
#ifdef FD_GL
    bool step_pan()
    {
        pan_step_ = pan_moving_ && !pan_drag_;
        pan_step_n_ = 0;
        return pan_step_;
    }
    bool step_motion(MotionId id)
    {
        if (id == MotionId::Pan)
            return step_pan();
        motion_step_ = true;
        step_anchor_ = motion(id).begin;
        if (!step_on_)
            set_step_clock(true);
        else if (step_base_ >= 0)
            step_root(step_time(now_));
        return true;
    }
    int64_t step_frame_time(uint32_t seq) const
    {
        for (const StepFrame& f : step_frames_)
            if (f.seq == seq)
                return f.t;
        return -1;
    }
    void motion_dumped()
    {
        bool was = motion_step_;
        motion_step_ = false;
        step_anchor_ = -1;
        if (was && !step_flag_ && step_on_)
            set_step_clock(false);
    }
#endif
    bool sprites_stale() const
    {
        return (menu_stale_ && qp_front_) || (peek_stale_ && !qp_front_ && prefs().quickplay);
    }
    bool saver_shown() const { return saver_.shown(); }
    int64_t saver_shown_at() const { return saver_.shown_at(); }
    bool wake_live() const { return wake_.t0 >= 0; }
    bool saver_behind() const
    {
        return over_ == Over::Volume && !mini_ && (saver_.visible(now_) || wake_.t0 >= 0) && !po_ && !storage_ &&
               !kbd_.active() && !boot_logo_shown();
    }
    bool mv_past() const { return saver_.shown() && saver_.mv() && !saver_mv_due(); }
    bool mv_behind() const { return saver_behind() && wake_.t0 < 0 && saver_.mv(); }
    bool mv_fade_on() const
    {
        return kMvOver && saver_.mv() && saver_.visible(now_) && (!saver_.shown() || mv_reshown_) && wake_.t0 < 0;
    }
    bool mv_under() const
    {
        return (over_ == Over::Sheet || over_ == Over::Dialog || over_ == Over::Guard || over_ == Over::Keyboard ||
                over_ == Over::Adjust || over_ == Over::PullDown || over_ == Over::Jump || over_ == Over::Picker) &&
               mv_fade_on() && !po_ && !storage_ && !boot_logo_shown();
    }
    bool mv_moves() const
    {
        return mv_fade_on() && over_ == Over::None && (move_.live() || home_pans()) && !po_ && !storage_ &&
               !lock_shown_ && !boot_logo_shown();
    }
    uint32_t np_src_slices() const { return np_src_slices_; }
    Surface np_source_layer() { return content_.surface(); }
    void shot_saver_frame(Canvas& c, int64_t now) { saver_frame(c, now, kScreen); }
    uint32_t np_shifts() const { return np_shifts_; }
    fx wake_scale(int band, int64_t now) const;
    Xform wake_xf(int band, int64_t now) const;
    int wake_alpha(int band, int64_t now) const;
    size_t fade_alpha_bytes() const { return var_alpha_.capacity() + np_alpha_.capacity(); }
    void mem_regions(std::vector<MemRegion>& out) const;
    bool probe_rest() const { return !animating() && !saver_shown(); }
    bool np_buffers() const { return fade_alpha_bytes() != 0; }
    const Saver& saver() const { return saver_; }
    void slice_saver() { saver_.set_sliced(true); }
    const void* content_mask_data();
    uint64_t shot_lay_key() const { return lay_key_; }
    uint64_t shot_want_photo() const { return want_photo(); }
    uint64_t shot_a1_key() const { return a1_key_; }
    const Image* shot_loan() const { return qp_loan_.get(); }
    const Image* shot_a1_frame() const { return a1_frame_.get(); }
    const Image* shot_copy_own() const { return copy_own_.get(); }
    const Image* shot_cut_own() const { return cut_own_.get(); }
    const Image* shot_wake_sharp() const { return wake_sharp_.get(); }
    const Image* shot_copy_dst() const { return copy_dst_.get(); }
    const Image* shot_copy_bd() const { return copy_bd_.get(); }
    bool shot_qp_back() { return qp_back(); }
    std::shared_ptr<const Image> shot_lend() { return loan_new(); }
    bool shot_prebuild_runs() const { return prebuild_runs(); }
    bool shot_prebuild_due(int64_t now) const { return prebuild_due(now); }
    int64_t t16_at() const { return t16_at_; }
    const Frame& saver_ops() const { return saver_fr_; }
    const FrameSources& shot_saver_src() const { return saver_src_; }
    bool shot_saver_tile(int lane, int phase, LayerRef& r) const
    {
        return saver_src_.layer((uint16_t)(kSvTile + lane * Saver::kPhases + phase), r);
    }
    bool shot_saver_backdrop(LayerRef& r) const { return saver_src_.layer(kSvBackdrop, r); }
    uint32_t t16_layers() const { return t16_layers_; }
    static constexpr int64_t kT16PrepMs = 100, kOutPrepMs = Saver::kOutPrepMs;
    static constexpr uint16_t kSaverOpGround = op_ids(OpFamily::Np).first, kSaverOpBackdrop = kSaverOpGround + 1,
                              kSaverOpFrame = kSaverOpGround + 2, kSaverOpRing = kSaverOpGround + 3,
                              kSaverOpPart = kSaverOpGround + 4, kSaverOpBand = kSaverOpPart + NowPlaying::kParts,
                              kSaverOpPage = kSaverOpBand + NowPlaying::kWakeBands, kSaverOpLayer = kSaverOpPage + 1,
                              kSaverOpToast = kSaverOpLayer + 1, kSaverOpNpGround = kSaverOpToast + 3,
                              kSaverOpPlate = kSaverOpNpGround + 4, kSaverOpDim = kSaverOpPlate + 1,
                              kSaverOpNp = op_ids(OpFamily::NpParts).first;
    static_assert(kSaverOpDim < op_ids(OpFamily::Np).end() && op_ids(OpFamily::NpParts).count >= Frame::kOps,
                  "the saver ops and the toast ops fit the np op block, the parts of now playing their own");
    static constexpr uint16_t kMvOp = op_ids(OpFamily::Mv).first, kMvOpEnd = op_ids(OpFamily::Mv).end();
    static_assert(kMvOpEnd - kMvOp >= 2, "the mv ops start with a ground and a second pose");
    static constexpr uint16_t kMoveMvPlate = op_ids(OpFamily::MoveMv).first, kMoveMvOp = kMoveMvPlate + 1,
                              kMoveMvOpEnd = op_ids(OpFamily::MoveMv).end();
    static_assert(kMoveMvOpEnd - kMoveMvOp == kMvOpEnd - kMvOp, "the mv over a move has the ids it has alone");
    bool lock_shown() const { return lock_shown_; }
    bool lock_armed() const { return lock_armed_; }
    const LockPage& lock() const { return lock_; }
    int lock_offset() const { return lock_.offset(now_); }
    bool lock_stale() const { return lock_.owed() || lock_lost() || lock_under_; }
    uint32_t lock_sheets() const { return lock_sheets_; }
    uint32_t lock_unders() const { return lock_unders_; }
    bool cover_kept() const { return cover_img_ != nullptr; }
    const std::shared_ptr<const Image>& ground_kept() const { return ground_keep_; }
    uint64_t ground_asked() const { return ground_asked_; }
    void qp_focus(bool front, int64_t now);
    void land_touch(const Event& in, int64_t now);
    void show_quickplay(bool front, int64_t now);

    void open_power_menu(int64_t now);
    void open_sheet(int64_t now);
    void open_jump(int64_t now);
    void albcol_pick_letter(int section, int64_t now);
    void albcol_settle();
    void albcol_fire(int64_t now);
    bool albcol_drop();
    void close_overlay(int64_t now);
    void open_keyboard(KbRequest r, int64_t now, const std::string& word = std::string());
    static KbRequest kbtest_request();
    static KbRequest svc_search_request(const SvcPage& pg);
    Keyboard& keyboard() { return kbd_; }
    static constexpr int kSecrets = 5;
    int secrets(Rect out[kSecrets]) const;
    bool password_up() const;
    bool pad_keyboard() const;
    void set_dev_keyboard(bool on) { dev_kbd_ = on; }
    void set_stream_send(StreamSend* s) { stream_send_ = s; }
    void stream_model(const StreamModel& m, int64_t now);
    void set_apps_send(AppsSend* s) { apps_send_ = s; }
    void set_radio_send(RadioSend* s);
    void apps_model(const AppsModel& m, int64_t now);
    void apps_done(const AppsDone& d, int64_t now);
    const AppsModel& apps() const { return apps_m_; }
    bool stream_shown() const { return stream_; }
    const std::string& stream_sub() const { return stream_sub_; }
    void set_svc_send(SvcSend* s);
    void set_svc_art(SvcArt* a);
    void set_svc_history(const SvcHistory* h) { svc_hist_ = h; }
    void svc_model(const std::vector<SvcView>& v, int64_t now);
    void svc_page_reply(const SvcPageReply& r, int64_t now);
    void svc_page_take(const SvcPageReply& r, int64_t now);
    void svc_fav_reply(const SvcFavReply& r, int64_t now);
    void svc_act_reply(const SvcActReply& r, int64_t now);
    void svc_refresh(const SvcRefresh& r);
    void svc_note(const SvcNote& n, int64_t now);
    int np_favorite() const { return np_fav_.state; }
    bool svc_sheet_open() const { return over_ == Over::Sheet && (sheet_.svc || sheet_.svc_value); }
    const std::vector<std::string>& svc_sheet_values() const { return svc_values_; }
    int home_items_count() const { return (int)items_.size(); }
    const char* home_item_name(int i) const { return items_[(size_t)i].name; }
    const char* home_item_sub(int i) const { return items_[(size_t)i].sub; }
    const Scroll& home_scroll() const { return home_scroll_; }
#if FD_DEVCTL
    enum class WalkTarget : uint8_t {
        Home, Row, Col, Ring, Back, Mark, Art, Peek, Center, Top, Bottom, Pitch, Room, Repeat, Strip, QpPlaying, Jump,
        Volume, Lyric
    };
    bool walk_point(WalkTarget t, int index, fx& x, fx& y);
    bool walk_clear(fx x, fx y) const;
#endif
    bool lyrics_sheet_up() const { return over_ == Over::Sheet && sheet_.lyrics; }
    void hold_np_return(bool on)
    {
        if (np_held_ && !on)
            np_free_at_ = now_;
        np_held_ = on;
    }
    bool walk_calm() const;
    bool walk_settled(int64_t now) const;

    void set_player(Player* p);
    void tick(int64_t now, bool frame_only = false);
    bool lean_ahead(int64_t now, int64_t polled) const;
    int64_t poll_at(int64_t polled) const;
    void ask_whole() { whole_ask_ = true; }
    void note_wake(WakeBy by, int line)
    {
        wake_by_ = by;
        wake_line_ = line;
    }
    bool leaned() const { return sv_lean_; }
    int64_t wake_at() const;
    int64_t last_input() const { return last_input_; }
    bool screen_on() const { return !off_; }
    int64_t screen_off_at() const { return off_at_; }
    bool black_owed() const { return off_ && (black_pending_ || black_posted_); }
    void enter_power_off(bool update, int64_t now, Heat heat = Heat::None);
    bool power_shown() const { return po_; }
    bool power_ends() const { return po_ && po_heat_ == Heat::None; }
    bool page_snapped() const { return page_snap_ && page_snap_ == page_ver_ && page_gen_ == 4; }
    bool power_owed() const
    {
        return po_ && over_ != Over::Volume && (page_full_ || backend_.due() || style_due() || style_unready());
    }
    bool holds_down() const { return backend_.holds_down(); }
    bool power_update() const { return po_update_; }
    bool rt_heavy() const;
    bool rt_slides() const { return phase_ == Phase::Np && np_.slide_busy(); }
    void set_rt_give(std::function<void()> f) { rt_give_ = std::move(f); }
    void set_light_hook(std::function<void()> f) { light_hook_ = std::move(f); }
    static constexpr int kGroundFloorMs = 300;
    bool ground_touched() const
    {
        if constexpr (board::kStyleUi)
            return style_on() && style_.glass_on() && touch_down() && screen_on() &&
                   now_ - last_input_ < kGroundFloorMs;
        else
            return false;
    }
    void render_power(Canvas& c);
    bool rescue_wanted() const { return rescue_; }
    const std::string& rescue_line() const { return rescue_line_; }
    void set_keepk(bool own, std::function<bool()> healthy)
    {
        keepk_own_ = own;
        keepk_healthy_ = std::move(healthy);
    }
    void set_package(bool on) { pkg_ = on; }
    void set_unit_low(bool low, int64_t now);
    void set_songs_back(int songs, int64_t now);
    bool builtin_wanted() const { return builtin_; }
    void set_idle_hold(bool on) { idle_hold_ = on; }
    void set_download_hold(bool on) { download_hold_ = on; }
    bool link_downloads() const { return download_hold_; }
    int64_t idle_start() const { return std::max(idle_from_, last_input_); }
    int64_t screen_off_from() const { return std::max(last_input_, unplug_at_); }
    int64_t saver_from() const { return std::max(last_input_, np_return_at_); }
    int64_t saver_due() const { return std::max(saver_from() + saver_after_ms_, np_still_at_ + kT16PrepMs); }
    int64_t sleep_at() const { return sleep_at_; }
    void idle_warning(int64_t now);
    void start_sleep(int minutes, int64_t now);
    bool end_track_ok() const;
    bool off_key(Ev k) const;
    struct NpCaught {
        int64_t at = 0, dark = 0;
        int edge = INT_MIN;
        fx a[NowPlaying::kParts] = {}, ring = 0;
        bool rest = false;
    };
    void open_now_playing(int64_t now, bool knob = false);
    void style_np(int64_t now);
    void close_now_playing(int64_t now, const NpCaught* from = nullptr);
    bool np_waiting() const { return np_wait_; }
    bool np_pending() const { return np_pend_; }
    bool play_holding() const { return play_hold_.on; }
    size_t play_hold_texts() const { return play_hold_.on ? play_hold_.text.size() : 0; }
    bool row_requested() const { return row_req_ != 0; }
    bool np_commit_owed() const { return (bool)np_commit_; }
#ifndef FD_ALSA
    void set_frame_cost(int64_t ns) { frame_cost_ = ns; }
    void shot_np_band(Surface dst, int64_t at, Rect band, bool leave);
    void shot_page_band(PageId id, Surface dst, int64_t at, Rect band);
    void set_np_pend(bool on) { np_pend_ = on; }
#endif
    uint32_t np_rebands() const { return mv_.np_rebands; }
    bool np_glyph_owed() const
    {
        return !mv_.np_glyph_r.empty() || !mv_.np_leave_r.empty() || !mv_.np_glyph_q.empty() || !mv_.np_leave_q.empty();
    }
    bool np_leave_owed() const { return !mv_.np_leave_r.empty() || !mv_.np_leave_q.empty(); }
    Rect np_reband_rect() const { return mv_.np_reband_r; }
    Rect np_reband_leave() const { return mv_.np_reband_lv; }
    int np_reband_bands() const { return mv_.np_reband_n; }
    int move_np_per() const { return std::max(1, mv_.np_per); }
    int move_np_slices() const { return mv_.np_slices; }
    const std::vector<Rect>& move_np_cut() const { return mv_.np_cut; }
    int64_t np_reband_at() const { return mv_.np_reband_at; }
    int64_t np_leave_at() const { return mv_.np_leave_at; }
    bool np_strips_held() const { return mv_.np_strips_glyph; }
    void open_volume(int64_t now);
    void open_pulldown(int64_t now);
    const PullDown& pulldown() const { return pull_; }
    void screen_off(int64_t now);
    void wake(int64_t now);
    void wake_look(int64_t now);
    void light_due(int64_t first, int64_t light, int64_t last);
    void set_sleep_facts(const SleepFacts& f) { sleep_facts_ = f; }
    void set_battery_uses(const BatteryUses* u) { battery_uses_ = u; }
    uint8_t saver_scene() const;
    bool music_on() const;
    void set_pass_facts(bool power, bool usb_audio)
    {
        pass_power_ = power;
        usb_audio_ = usb_audio;
    }
    const SleepFacts& sleep_facts() const { return sleep_facts_; }
    void set_preload_facts(const PreloadFacts& f) { pre_facts_ = f; }
    bool preload_idle(int64_t now) const;
    SleepBlock sleep_ready(int64_t now, bool menu) const;
    int64_t sleep_alarm_ms(int64_t now, bool* timer = nullptr) const;
    bool bt_holds_sleep() const;
    bool bt_link_holds() const;
    bool bt_audio_holds() const { return bt_.holds_sleep && (bt_.role != BtRole::Receiver || link_scope()); }
    bool route_holds_sleep() const;
    bool jack_plays_dark() const;
    bool radio_rests(int64_t now) const;
    bool sleep_log_due(SleepBlock b, int64_t now);
    int64_t stay_until() const
    {
        bool none = board::kPlayWakes || stay_from_ < 0 || prefs().off_keys == OffKeys::None;
        return none ? 0 : stay_from_ + (int64_t)prefs().sleep_pause * 60000;
    }
    void stay_awake(const char* why, int64_t now);
    void note_off_input(int64_t now, bool acts)
    {
        if (off_) {
            if (acts)
                stay_from_ = now;
            sleep_again_ = 0;
            own_short_ = 0;
        }
    }
    void slept(int64_t d);
    void sleep_woke(const SleepWake& w, bool cable, bool timer, int64_t now);
    void sleep_light(int64_t now);
    bool menu_sleep_pending() const { return menu_sleep_; }
    bool take_menu_sleep()
    {
        bool r = menu_sleep_;
        menu_sleep_ = false;
        if (r)
            stay_from_ = -1;
        return r;
    }
    void cancel_exit();
    bool toast_visible() const { return toast_up(now_); }
    bool toast_moving() const { return toast_.moving(now_); }
    std::string toast_text() const { return toast_.artist() + " / " + toast_.title(); }
    bool toast_track() const { return toast_.track(); }
    bool toast_pressed() const { return toast_.pressed(); }
    bool toast_bottom() const { return toast_.bottom(); }
    Rect toast_rect() const { return toast_.rect(); }
    bool guarded(PageId id) const { return id == PageId::Bt || id == PageId::UsbDac; }
    bool exit_gated(PageId id) const;
    bool bt_glyph() const { return bt_glyph_; }
    bool link_glyph() const { return link_glyph_; }
    void set_battery_source(std::function<BatteryLook()> f) { battery_src_ = std::move(f); }
    void set_battery(const BatteryLook& b, int64_t now)
    {
        battery_at_ = now;
        battery_ = b;
    }
    static constexpr int kBatteryMs = 1000, kBatterySlackMs = 100, kPlugMs = 1500, kPlugAskMs = 3000, kPlugLateMs = 6000,
                         kPlugApartMs = 10000;
    void power_is(PowerSign p, int64_t now);
    std::string clock_text() const;
    const std::string& status_clock() const { return status_clock_; }
#if FD_DEVCTL
    friend struct DevTree;
#endif

private:
    using LayerBuf = std::conditional_t<board::kMipPan, Layer, Buffer>;

    enum class FwWait { None, Pick, Keep, Back };
    enum class DialogKind {
        Power, Usb, Leave, Update, Delete, Format, PairCode, Discard, EqDelete, DeleteSong, Check, ImportSettings,
        BootLogo, SvcClear, SvcReset, SvcKeys, Rebuild, SvcRemove, AppInstall, AppError, AppRemove, AppStopped,
        AppAsk, AppClear, AppReset, Keep, DeleteAlbum, EqUpdate, EqReset, FwPick, FwKeep, FwWait, WebPair,
        WebForgetAll, WebDrop, WebEmpty, WebLeave, SvcSignOut, WifiForget, Recovery, BuiltIn, GoBack, AutoNotice,
        LineOut, LyricsNone,
        ClearHistory, ClearStats, ScrobSignOut, ClearQueue, ClearFavs, BtLeave, BtPlay, TagLeave, SyncAsk, DacLeave,
#ifdef FD_IMAGE_NOTICE
        ImageNotice,
        ImageGet,
#endif
#ifdef FD_BOARD_A105
        Restore,
#endif
    };
    struct AskModel {
        uint32_t gen = 0;
        DialogKind kind = DialogKind::Power;
        std::string title;
        std::vector<std::string> subs;
        int lead = 0, key = 0, names = 0;
        bool mixed_title = false, mixed_subs = false, named = false;
        int64_t shown = -1;
    };
    struct SheetTarget {
        bool queue = false, startable = false, qp = false, entry = false, pick = false, info = false, wifi = false, eq = false,
             art = false, artists = false, value = false, row = false, band = false, import = false, type = false,
             direct = false,
             choice = false, go_artist = false, backups = false, bt = false, lyrics = false, pictures = false, stream = false,
             svc = false, svc_value = false, svc_row = false, library = false, playlists = false, apps = false,
             album = false, np_keys = false, firmware = false, web = false, led = false, named = false, speed = false,
             np_book = false, np_speed = false, np_variant = false, np_shuffle = false, np_repeat = false,
             format = false, read = false, lists = false, scrob = false, find = false, results = false, np_list = false,
             np_row = false, security = false, more = false, tags = false, facts = false, air = false;
        SyncSheet sync = SyncSheet::None;
        Kind kind = Kind::Song;
        SettingsPage::Key row_key = SettingsPage::Key::None;
        int band_no = -1, band_out = 0, zone = 0, zone_country = -1;
        uint32_t index = kNone, slot = 0, start = 0, book = kNone, song = kNone, queued = 0;
        uint64_t key = 0, epub = 0;
        int lead = 0, mark = -1, tail = -1;
        std::vector<uint32_t> tracks;
        std::string title, source;
    };
    struct SheetAsk {
        SheetTarget t;
        std::vector<std::string> verbs;
        std::string id;
        int path_row = -1, svc_item = -1, eq_out = 0;
        uint32_t gone = 0;
        SvcRow svc;
        EqPane::ERow eq;
    };
    struct SheetInk {
        Scheme scheme = Scheme::Dark;
        uint32_t accent = 0;
        bool off = false;
        uint32_t faces = 0;
        bool operator==(const SheetInk& o) const
        {
            return scheme == o.scheme && accent == o.accent && off == o.off && faces == o.faces;
        }
    };
    struct SheetPrep {
        int64_t at = -1;
        bool done = true;
        Menu menu;
        std::vector<WarmText> text;
        SheetInk ink;
    };
    struct PowerPrep {
        int64_t at = -1;
        bool ready = false, taken = false;
        uint32_t gen = 0, ver = 0;
        Menu menu;
        SheetInk ink;
    };
    struct RowItem {
        SettingsPage::Key key = SettingsPage::Key::None;
        EqField field = EqField::Type;
        std::string title, value, path;
        bool line = false, mixed = false;
        std::string sub = {};
        int clock = -1;
        bool head = false, fact = false;
        bool changed = false, off = false, word = false;
        bool operator==(const RowItem& o) const
        {
            return key == o.key && field == o.field && title == o.title && value == o.value && path == o.path &&
                   line == o.line && mixed == o.mixed && sub == o.sub && clock == o.clock &&
                   head == o.head && fact == o.fact && changed == o.changed && off == o.off && word == o.word;
        }
        bool same(const RowItem& o) const
        {
            return key == o.key && field == o.field && path == o.path && clock == o.clock;
        }
    };
    struct RowReturn {
        int kind = 0;
        int band = -1, out = 0;
        EqField field = EqField::Type;
        uint64_t track = 0;
        uint32_t index = 0xFFFFFFFFu;
        bool adjust = false;
        SettingsPage::Key key = SettingsPage::Key::None;
        int clock = -1;
    };
    struct Item {
        const char* name;
        const char* sub;
        Tween enter, alpha;
        int sub_w64 = 0, name_w64 = 0;
        fx drop = tok::homeSubtitleDrop;
        std::string line;
        LineEdges edge;
    };
    struct Rec {
        Rect r;
        int x64 = 0, base = 0, a = -1, v = -1;
        bool operator==(const Rec& o) const { return x64 == o.x64 && base == o.base && a == o.a && v == o.v; }
    };
    void move_focus(int to, int64_t now, bool animate = true);
    pos64 home_view() const;
    fx home_off() const { return (fx)home_scroll_.pos(); }
    int home_view_px() const;
    fx watermark_baseline() const;
    int strip_offset(int64_t now) const;
    void home_limit();
    pos64 home_want(int item) const;
    void home_into(int64_t now);
    void home_show(int item);
    void home_focus_after_scroll(int64_t now);
    void stream_tick(int64_t now);
    void books_tick(int64_t now);
    void radio_tick(int64_t now);
    void feature_tick(int64_t now);
    void air_start(int64_t now);
    std::string air_record() const;
    void air_home(uint32_t n, int64_t now);
    void air_tick(int64_t now);
    int64_t air_due() const;
    void air_play(const std::string& url, int64_t now, bool knob);
    ListEdit air_writes(const StationRow* s = nullptr) const;
    bool air_can(int64_t now, const StationRow* s = nullptr);
    const StationRow* air_named(const std::string& url) const;
    void air_edit(StationOp op, const std::string& url, const std::string& name, int64_t now);
    const StationRow* air_at(uint64_t id) const;
    void air_add(int64_t now);
    void air_rename(int64_t now);
    void air_typed(KbTarget target, const std::string& text, int64_t now);
    void air_delete(int64_t now);
    void air_told(const StationDone& d, int64_t now);
    bool air_sheet(SheetAsk& a) const;
    bool air_more(const std::string& url, SheetAsk& a) const;
    bool air_known(const std::string& url) const { return air_ && air_->stations().find(url) >= 0; }
    void air_act(DetailPage::Act a, int64_t now, bool knob);
    void drop_page(PageId id, int64_t now);
    void radio_leave(PageId id, bool on_top, int64_t now);
    void home_item(const char* name, const char* sub, bool on, int64_t now, const char* by);
    void home_item_done(int64_t now, const char* by);
    void home_aside_land(int64_t now);
    Item* home_named(const char* name);
    void apps_tick(int64_t now);
    void apps_home(int64_t now);
    bool apps_waiting() const;
    bool apps_free() const;
    void apps_open(const AppsRow& r, int64_t now);
    void apps_ask(const std::string& title, std::vector<std::string> leads, const std::string& yes,
                  const std::string& no, DialogKind k, bool focus_yes, int64_t now);
    void apps_sub();
    void stream_row_sub(int64_t now);
    std::vector<AppsRow> apps_rows() const;
    const SvcView* svc_view(const std::string& id) const;
    bool svc_gone(const std::string& id) const;
    bool svc_recent(const std::string& id) const;
    SvcRecent recent() const;
    const TrackView* phone_recent(uint64_t id) const;
    uint64_t svc_sig() const;
    uint64_t recent_sig() const;
    uint64_t qp_now_key() const;
    QpNow qp_now() const;
    bool qp_stale() const;
    bool qp_rebuild_due() const;
    bool qp_res_stale(const QpKeys& k) const;
    void qp_found(const Snapshot* lib, Kind k, uint64_t key, uint32_t index);
    void rt_give()
    {
        if (rt_give_)
            rt_give_();
    }
    QpKeys qp_keys() const;
    const QpLists& qp_lists(bool link = false, bool full = false);
    bool pin_room(Kind k, uint64_t key);
    bool card_sure() const;
    bool lib_answered() const;
    bool pin_sure(const Pin& p, bool card) const;
    uint32_t recent_row(uint64_t id, std::string& origin);
    void svc_tick(int64_t now);
    void svc_open(const std::string& id, int64_t now);
    void svc_act(SvcPage& pg, DetailPage::Act a, int64_t now, bool knob);
    void svc_login_act(DetailPage::Act a, int64_t now);
    bool lfm_login() const { return svc_login_.id() == kScrobLfmPage; }
    SvcView lfm_view() const;
    void lfm_open(int64_t now, bool warm);
    void lfm_tick(int64_t now);
    void scrob_row(int s, int64_t now);
    bool scrob_can_sign_in(int s) const;
    void scrob_sign_in(int s, int64_t now);
    void scrob_sheet_pick(int i, int64_t now);
    void svc_play(SvcPage& pg, DetailPage::Act a, int64_t now, bool knob);
    std::vector<uint32_t> svc_queue(const std::string& id, const std::vector<SvcRow>& rows);
    SvcPage* svc_on(PageId id);
    void svc_row_verb(const std::string& verb, int64_t now, bool knob);
    bool svc_row_fetches(const std::string& verb) const;
    void svc_row_play(const std::string& id, const std::vector<SvcRow>& rows, uint32_t start, const std::string& verb,
                      const std::string& origin, bool open, int64_t now, bool knob);
    bool svc_owes_rest(const SvcPage& pg, int item) const;
    void svc_fetch_list(const SvcPage& pg, const std::string& verb, int item, const SvcRow& from, int64_t now,
                        bool knob);
    bool svc_fetch_shown();
    void page_hold_tick(int64_t now);
    void svc_fetch_tick(int64_t now);
    bool svc_fetch_reply(const SvcPageReply& r, int64_t now);
    void svc_fetch_fail(SvcPageErr e, int64_t now);
    void open_svc_sheet(const std::string& id, int64_t now);
    bool svc_sheet_phone(const SvcView& v) const;
    void svc_sheet_menu(const SvcView& v, int64_t now);
    void svc_sheet_tick(int64_t now);
    void svc_sheet_pick(int i, int64_t now);
    void svc_name_ask(DialogKind kind, const char* title, const std::string& name, const char* yes, const char* no,
                      int64_t now);
    void svc_act_send(const std::string& id, const std::string& node, uint64_t key, uint8_t verb,
                      const std::string& title, int64_t now);
    void svc_logout_toast(SvcLogout r, const std::string& word, int64_t now);
    void svc_sign_out(const std::string& id, int64_t now);
    bool svc_take_due() const;
    void svc_phone_take(int64_t now);
    void take_overlays(int64_t now);
    bool over_shut(int64_t now) const;
    void keys_tick(int64_t now);
    void keys_answer(bool yes);
    bool keys_guard(const Event& e, int64_t now);
    bool keys_held(int64_t now) const;
    void replace_page(PageId id, int64_t now);
    void begin_home_enter(int64_t now, int stagger);
    void enter_stand(int64_t now);
    void home_leave(int64_t now);
    void home_arrive(int64_t now);
    void home_warm_paint();
    void home_recs(int64_t now, std::vector<Rec>& recs);
    void render_home(Canvas& c, int64_t now, const std::vector<Rec>& recs, bool peek, int watermark_a, int64_t press_at,
                     int peek_a = -1, bool ground = true, int ring_a = -1, Rect walk = {}, int64_t ring_at = -1);
    Rect draw_home(int64_t now, Presenter& p);
    Rect draw_page(int64_t now, Presenter& p);
    Rect page_direct(int64_t now, Presenter& p);
    void page_catch(int64_t now);
    void pivot_later(int64_t now);
    void move_later(int64_t at);
    Rect np_show(int64_t now, Presenter& p);
    Rect np_fade_show(int64_t now, Presenter& p);
    const HeldRows* page_rows(PageId id) const;
    void page_rows_rest(PageId id, int64_t now);
    void render_page(PageId id, Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered,
                     int edge = kPortraitW);
    Rect update_page(PageId id, Canvas& c, int64_t now);
    bool page_animating(PageId id, int64_t now, bool pan = true) const;
    const ThumbFade* page_fade(PageId id) const;
    void release_thumbs(int64_t now);
    void show_page_thumb(int64_t now);
    ThumbFade* page_fade(PageId id) { return const_cast<ThumbFade*>(static_cast<const App*>(this)->page_fade(id)); }
    ThumbFade* top_fade() { return stack_.empty() ? nullptr : page_fade(top()); }
    void push_page(PageId id, int64_t now);
    void pop_page(int64_t now);
    void settle_phase();
    void hub_select(int64_t now, bool knob);
    void hub_ring(int64_t now, bool knob);
    Hub& hub_at(PageId id)
    {
        return id == PageId::Search       ? search_hub_
               : id == PageId::SearchHits ? hits_hub_
               : id == PageId::Books      ? books_hub_
                                          : hub_;
    }
    const Hub& hub_at(PageId id) const
    {
        return id == PageId::Search       ? search_hub_
               : id == PageId::SearchHits ? hits_hub_
               : id == PageId::Books      ? books_hub_
                                          : hub_;
    }
    bool to_hub() const { return !mv_.to_home && hub_page(mv_.to); }
    static bool hub_page(PageId id)
    {
        return id == PageId::Hub || id == PageId::Search || id == PageId::SearchHits || id == PageId::Books;
    }
    void search_keyboard(int64_t now);
    void run_search(int64_t now);
    void search_tick(int64_t now);
    void search_words();
    void search_back_clear();
    bool search_exit_due() const;
    PageId header_under() const;
    bool search_exit(int64_t now);
    void search_arm_clear();
    bool search_clear_due() const;
    bool hits_drop_due() const;
    std::string search_word(const SearchHits& h) const;
    std::vector<uint32_t> go_targets(const Snapshot& lib, uint32_t track) const;
    void open_track_artists(int64_t now);
    uint32_t np_artists(const Snapshot& lib, uint32_t track, std::vector<uint32_t>* all = nullptr) const;
    void go_artist_ask(const Snapshot& lib, uint32_t track);
    bool np_line(int line, Kind& k, uint32_t& idx) const;
    void np_line_tap(int line, int64_t now);
    void np_go(PageId to, uint32_t idx, int64_t now);
    void np_go_tick(int64_t now);
    void detail_act(DetailPage& pg, DetailPage::Act a, int64_t now, bool knob);
    void open_queue(int64_t now);
    void open_dialog(DialogKind k, const char* title, std::vector<std::string> items, int focus, int64_t now,
                     int lead = 0, std::vector<std::string> subs = {}, bool mixed_title = false,
                     bool mixed_subs = false);
    enum class DelOrigin : uint8_t { Sheet, Link };
    struct DelAsk {
        std::shared_ptr<const Snapshot> snap;
        bool album = false;
        uint32_t index = kNone, count = 0;
        std::string card, title;
        bool file = false;
    };
    void delete_song(int64_t now);
    bool delete_album(int64_t now);
    void delete_exits(std::vector<std::pair<uint64_t, uint64_t>> exits, int64_t now);
    DelWhy delete_check(const std::string& card, uint32_t gen, bool area);
    DelWhy delete_paths(const DelAsk& a, DelOrigin o, std::vector<uint32_t>& tracks, std::vector<std::string>& rel);
    DelWhy delete_run(const DelAsk& a, DelOrigin o, uint64_t& token);
    bool delete_refused(const char* what, const std::string& title, DelWhy w, int64_t now);
    void delete_tick(int64_t now);
    void tag_tick(int64_t now);
    struct TagEdit;
    struct TagEditPtr {
        TagEditPtr();
        ~TagEditPtr();
        std::unique_ptr<TagEdit> p;
    };
    bool tags_can(const std::vector<uint32_t>& tracks);
    void tags_open(const std::vector<uint32_t>& tracks, bool album, const std::string& title, int64_t now);
    void open_tag_sheet(int64_t now, const std::string& focus = "");
    std::vector<RowItem> tag_rows() const;
    std::vector<RowItem> tag_hits() const;
    void tag_search(int64_t now);
    void tag_found_end();
    void tag_form_back(int64_t now);
    void tag_pick(size_t i, int64_t now);
    void tag_accept(const RowItem& it, int64_t now);
    void tag_typed(const std::string& text);
    bool tag_edited() const;
    std::string tag_field() const;
    void tag_back(int64_t now);
    void tag_left(bool yes, int64_t now);
    void tag_save(int64_t now);
    void tag_done(const TagView& v, int64_t now);
    void tag_poll(int64_t now);
    int tag_bar() const;
    void tag_shut();
    void tag_drop();
    void tag_moved(const AlbumMoves& moves);
    bool tag_waits() const;
    bool tag_lost() const;
    std::array<int64_t, 4> tag_place() const;
    bool tag_reads() const;
    bool tag_jump(int slot, int64_t now);
    bool dialog_leads() const;
    void dialog_accept(int64_t now);
    void dialog_act(const std::string& item, int64_t now);
    void dialog_cancel(int64_t now);
    void dialog_dismiss(int64_t now);
    void line_refuse();
    void open_eq_delete(int64_t now);
    void open_eq_update(int64_t now);
    void open_eq_reset(int64_t now);
    void eq_rows_enter(int out, int64_t now);
    void eq_rows_sync(int64_t now, bool frame = true);
    void eq_rows_bump(EqPane& q);
    void eq_export(int64_t now);
    void open_eq_rename(int64_t now);
    bool eq_rename_request(KbRequest& r, std::string& path);
    void open_list_rename(int64_t now);
    const Playlist* list_rename_request(KbRequest& r);
    void run_list_rename(const std::string& name, int64_t now);
    void repoint_list(const std::string& from, const std::string& to, const std::string& name, int64_t now);
    void rename_tick(int64_t now);
    void open_eq_value(int64_t now);
    bool eq_value_request(const EqPane::ERow& row, int out, KbRequest& r);
    static constexpr int kClockMonth = 1, kClockHour = 3;
    static constexpr int clock_col(int part) { return part < kClockHour ? part : part - kClockHour; }
    void clock_rows(std::vector<RowItem>& out) const;
    void clock_open(int part, int64_t now);
    void clock_drop();
    void clock_keep(int64_t now);
    void clock_type(int v, int64_t now);
    bool clock_request(int part, KbRequest& r) const;
    bool apply_clock(int64_t now);
    struct ClockWas {
        int64_t wall;
        bool known;
        int32_t zone;
        int place;
    };
    ClockWas clock_was() const;
    void log_clock(const ClockWas& was) const;
    bool apply_zone(int32_t n, int64_t now);
    void apply_place(int zone, int64_t now);
    void place_write(int64_t utc);
    void place_drop();
    void zone_to(bool has_zone, int32_t zone);
    bool open_leave(UsbLeave why, int64_t now);
    void show_note(SdNote n, int64_t now);
    void render_form(Canvas& c, const char* header, const char* line);
    bool form_head(Canvas& c, const char* header, int ox, int oy, int a);
    bool form_line(Canvas& c, const char* line, int ox, int oy, int a);
    const char* sys_header() const;
    std::string sys_line() const;
    std::string sys_words() const;
    bool storage_settled() const;
    Rect sys_head_box() const;
    const TextBlock& sys_block(std::string_view line) const;
    fx sys_top() const;
    Rect sys_line_box() const;
    bool sys_row_on() const;
    Rect sys_row_box() const;
    int storage_item_base() const;
    bool storage_item(Canvas& c, int ox, int oy, int a);
    void sys_step(int64_t now);
    void sys_ops(Frame& f, int64_t now);
    fd::Shown sys_show(int64_t now, Presenter& p, Rect& d);
    bool style_owed() const
    {
        if constexpr (board::kStyleUi)
            return (style_want_.style != style::UiStyle::Base) != style_on() ||
                   (style_on() && (style_want_.scheme != style_.scheme() || style_want_.black != style_.black()));
        else
            return false;
    }
    enum class StyleLeg : uint8_t { None, Ready, Home, Out, In };
    struct StyleRun {
        StyleLeg leg = StyleLeg::None;
        int64_t cut = 0, cut_ms = 0;
        std::vector<PageId> carry;
        bool list = false, black = false, warm = false, ended = false, said = false;
        Scheme ground = Scheme::Dark;
        style::ColorScheme scheme = board::kStyleScheme;
        uint32_t bg = 0, shows = 0;
        uint64_t shown = 0;
        int64_t left = 0;
        const char* by = "cut";
        std::string artist, title;
        bool toast = false, track = false, typed = false;
        int hold = -1;
    } srun_;
    bool carry_in_ = false;
    bool run_on() const
    {
        if constexpr (board::kStyleUi)
            return srun_.leg != StyleLeg::None;
        else
            return false;
    }
    bool run_shows() const { return run_on() && (srun_.leg == StyleLeg::Out || srun_.leg == StyleLeg::In); }
    const char* run_term() const;
    void run_log(const char* leg, int64_t now) const;
    void run_ask(int64_t now);
    void run_start(int64_t now);
    void run_step(int64_t now);
    bool run_ready(int64_t now);
    void run_leave(int64_t now);
    void run_ground(const std::string& by, int64_t now);
    void run_end(int64_t now);
    void run_land(const char* by, int64_t now);
    void run_pages(const StyleRun& r, bool move, int64_t now);
    void run_shown(const StyleRun& r, int64_t now);
    void run_toast(int64_t now);
    bool run_drops(const Event& e) const;
    void run_free();
    void style_swap(bool warm, int64_t now);
    void style_swapped(int64_t now);
    void style_cut(int64_t now);
    void style_switch(int64_t now);
    void home_go(int64_t now);
    fd::Shown style_show(int64_t now, Presenter& p, Rect& d);
    void style_copies();
    bool style_near(uint16_t id, uint32_t ver, bool ask);
    bool style_keys_near();
    void style_feed(int64_t now);
    void style_after_feed(const std::vector<uint32_t>& up, const Snapshot* snap, int64_t fade);
    void style_heard_feed(const Snapshot* snap);
    void style_warm();
    void style_warm_drop();
    void style_key(const Event& e, int64_t now);
    void style_touch(const Event& e, int64_t now);
    void style_act(style::Act a, int64_t now);
    bool style_kind(Over k) const;
    void style_set_feed();
    void style_heard_volume(int64_t now);
    void style_pages_feed(int64_t now);
    void style_wifi_rows(style::SetModel& m) const;
    void style_web_rows(style::SetModel& m) const;
    void style_sync_rows(style::SetModel& m) const;
    void style_air_rows(style::SetModel& m) const;
    void style_air_press(const style::SetPress& p, int64_t now);
    uint64_t style_air_stamp() const;
    void style_pair_rows(style::SetModel& m) const;
    void style_dac_rows(style::SetModel& m) const;
    void style_dac_press(int key, int64_t now);
    void style_sheet_rows();
    bool style_rows_kind() const
    {
        return over_ == Over::Sheet &&
               ((sheet_.wifi && !sheet_.security) || (sheet_.web && !sheet_.info) || sheet_.eq || sheet_.bt);
    }
    bool style_list_top() const
    {
        return at_top(PageId::Wifi) || at_top(PageId::Web) || at_top(PageId::CompanionPair) || at_top(PageId::Eq) ||
               at_top(PageId::Bt) || at_top(PageId::System) || at_top(PageId::Stats) || at_top(PageId::Sync) ||
               at_top(PageId::UsbDac) || at_top(PageId::Radio);
    }
    void style_system(int64_t now, bool cut);
    void style_system_rows(style::SetModel& m) const;
    bool style_rail_waits(int64_t now);
    bool style_due() const
    {
        if constexpr (board::kStyleUi)
            return style_on() && style_.due();
        else
            return false;
    }
    bool style_unready() const
    {
        if constexpr (board::kStyleUi)
            return style_on() && style_.unready();
        else
            return false;
    }
    static void style_switch(style::SetRow& r, bool on);
    bool style_flip_pick(SettingsPage::Act& a, int64_t now);
    void style_toggle(style::SetRow& r, SettingsPage::Key k) const;
    static void style_band_level(style::SetRow& r, const EqPane& q, int band, EqField f);
    void style_bt_rows(style::SetModel& m) const;
    std::string style_eq_word(int out) const;
    bool style_bt_follows() const;
    void style_bt_press(const style::SetPress& p, int64_t now);
    void style_bt_known(BtPage::Act a);
    void bt_turn(const BtEvent& e, int64_t now);
    void bt_ask_way(const std::string& path, int64_t now);
    bool page_question(const BtEvent& e, int64_t now);
    bool bt_sheet(SheetAsk& a) const;
    std::vector<std::string> bt_verbs(const std::string& path) const;
    void bt_verb(const std::string& path, const std::string& verb, int64_t now);
    void bt_act(BtPage::Act a, int64_t now, bool by_key);
    bool style_eq_bt() const;
    EqPane& style_eq_pane() { return style_eq_bt() ? bt_page_.eq_pane() : eq_.eq_pane(); }
    const EqPane& style_eq_pane() const { return style_eq_bt() ? bt_page_.eq_pane() : eq_.eq_pane(); }
    void style_page_press(const style::SetPress& p, int64_t now);
    void style_row_of(style::View& v) const;
    void style_books_feed(const std::shared_ptr<const Snapshot>& snap);
    void style_find_feed(const std::shared_ptr<const Snapshot>& snap, int64_t now);
    void style_find_act(int64_t now);
    void style_find_open(int64_t now);
    void style_find_shut(int64_t now);
    void style_find_step(int64_t now);
    void style_find_done(int64_t now);
    KbRequest style_find_request() const;
    bool style_find_kb() const
    {
        return style_on() && kbd_.active() && kbd_.request().target == KbTarget::Search;
    }
    bool style_few();
    bool web_row_acts(SettingsPage::Key k) const;
    void style_view_feed();
    void style_bar_feed();
    bool style_bar_page() const;
    bool style_balance() const;
    bool style_sign_clear(int64_t now) const;
    void style_sign_feed(int64_t now);
    bool style_step_key(int up, int64_t now);
    bool style_flip(SettingsPage::Key k, const std::string& svc, int64_t now);
    void style_value_live(int64_t now);
    void style_balance_feed(style::View& v) const;
    void style_value_step(int64_t now);
    bool style_value_key(const Event& e, int key, int64_t now);
    void style_set_aim(PageId id, int64_t now);
    bool style_bands();
    bool style_soft();
    void style_back(int64_t now);
    void style_drop(int64_t now);
    bool sheet_live(uint32_t seq) const;
    bool sheet_answer(uint32_t seq, int i, const std::string& text, int64_t now);
    bool sheet_accept(uint32_t seq, int64_t now);
    bool sheet_back(uint32_t seq, int64_t now);
    static bool style_kb(KbTarget t);
    bool style_kbd() const { return style_draws() && (over_ == Over::Keyboard || over_ == Over::None); }
    bool style_keys_up() const;
    void style_kb_dress(Keyboard& k, const KbRequest& r) const;
    void style_kb_feed(style::View& v) const;
    void style_keys_feed(int64_t now);
    bool style_waits(RestTick& rt) const;
    void style_keys_draw(Frame& f, uint16_t id, Rect r, int dx, int a, bool keys);
    bool style_kb_touch(const Event& e, int64_t now);
    void style_page_touch(const Event& e, int64_t now);
    bool style_kb_prep(KbRequest& r);
    void style_type(int64_t now);
    void eq_act(EqPage::Act a, int64_t now);
    void style_rescan_rows(style::SetModel& m);
    void style_eq_rows(style::SetModel& m) const;
    void style_eq_fill(const EqPane& q, std::vector<style::SetRow>& out) const;
    void style_cols_feed(bool wait);
    void style_curve_feed(const EqPane& q, bool held);
    void style_eq_curve(const style::ColAct& a, int64_t now);
    bool style_eq_pull(int out, int band, int u, int total10, int64_t now);
    void style_eq_kind(int band, int64_t now);
    int style_eq_field() const;
    bool style_eq_focus(int key, int64_t now);
    EqPane::ERow style_eq_gain(int col) const;
    bool style_eq_top() const;
    bool style_eq_page() const;
    bool style_eq_held() const;
    bool style_offset_held() const;
    void style_offset_begin(int64_t now);
    void style_offset_apply(int32_t ms);
    void style_offset_end(int64_t now);
    void style_eq_press(int key, int64_t now);
    void style_eq_column(int64_t now);
    bool style_eq_step(int up, int64_t now);
    void style_eq_end(bool keep, int64_t now);
    void style_eq_type(int64_t now);
    int style_secrets(Rect* out) const;
    static bool style_ask(DialogKind k);
    bool ask_touch() const;
    void style_ask_feed(style::View& v) const;
    bool style_ask_key(const Event& e, int64_t now);
    void style_ask_rest(int64_t now);
    bool style_toast_waits(int64_t now) const;
    void style_set_hold(const style::SetPress& p, int64_t now);
    bool ask_live(uint32_t gen, int kind) const;
    bool ask_answer(uint32_t gen, int kind, int i, const std::string& text, int64_t now);
    bool ask_back(uint32_t gen, int kind, int64_t now);
    void band_event(const Event& e, int64_t now);
    void band_replay(int64_t now);
    bool band_hold_due(int64_t now) const;
    void band_drop();
    bool shared_event(PageId id, const Event& e, int64_t now, bool by_key, bool prep);
    void shared_paint(Canvas& c, PageId id, int edge);
    void style_play(int64_t now);
    void style_play_req(PlayReq req, uint32_t track, int64_t now, style::SetRef from = {});
    bool style_page_set(style::Verbs& v) const;
    static std::string style_more_word(const std::string& verb);
    std::string style_sheet_word(const std::string& row) const
    {
        return sheet_.more && !sheet_.go_artist ? style_more_word(row) : row;
    }
    bool style_more_ask(const style::Verbs& v, bool own, bool row, SheetAsk& a);
    uint32_t style_go_album(const style::Verbs& v) const;
    uint32_t style_go_artist(const style::Verbs& v) const;
    bool style_fold_keys(const Event& e, int key, int64_t now);
    bool style_more(const style::Verbs& v, bool own, int64_t now, bool row = false);
    bool style_more_page(int64_t now);
    void style_more_show(int64_t now);
    bool style_more_act(const std::string& verb, int64_t now);
    void style_more_step(int64_t now);
    bool style_verb_play(const style::Verbs& v, style::Verb k, int64_t now);
    bool style_verb_pin(const style::Verbs& v, bool on);
    bool style_page_started() const;
    void style_page_start(bool shuffle, int64_t now);
    void style_ctl_feed();
    bool style_queue_saves();
    style::QueueMark style_queue_mark();
    std::shared_ptr<const style::QueueSet> style_queue_read(int lo, int n);
    void style_queue_tap(int64_t now);
    void style_queue_save(int64_t now);
    void ask_queue_clear(int64_t now);
    void style_ctl(int64_t now);
    void style_read(int64_t now);
    void style_read_row(size_t row, int64_t now);
    void style_page_play(int64_t now) { style_page_start(false, now); }
    void style_page_shuffle(int64_t now) { style_page_start(true, now); }
    void style_menu_feed();
    void style_shared_feed();
    void style_menu_act(int64_t now);
    void style_menu_artist(uint32_t track, int64_t now);
    bool style_pull_key(const Event& e, int key, int64_t now);
    void style_pull_feed(int64_t now);
    bool mix_ready() const;
    bool mix_sings() const { return mix_held() ? !mix_waits() : mixed(); }
    style::PullMix style_mix() const;
    void style_mix_say(const std::string& name, int64_t now);
    void style_mix_note(int64_t now);
    bool style_mix_key(const Event& e, int64_t now);
    bool style_mix_hold(int64_t now);
    void style_mix_level(int row, int pct, int64_t now);
    void style_head_feed();
    void style_power_feed();
    bool style_power_full(int64_t now);
    void style_power_touch();
    void style_sheet_end(int64_t now);
    bool style_power_wait(int64_t now);
    void style_power_act(style::PowerRow r, int64_t now);
    void style_pull_act(int64_t now);
    void style_pull_row(int64_t now);
    bool pull_bt_up() const { return prefs().bt_radio && (bt_.up || bt_.switching || bt_.stopped); }
    style::PullDev pull_bt_row() const;
    bool jack_wins() const { return !audio_off() && jack_detect_ && output_effective(); }
    std::string pull_known_state(const BtPage::HRow& h) const;
    void menu_pair_open(int64_t now);
    void menu_pair_end(int64_t now);
    void menu_pair_step(int64_t now);
    void menu_pair_feed(style::PullFeed& p, int64_t now);
    void menu_pair_tap(const style::PullDev& d, int64_t now);
    void menu_pair_back(int64_t now);
    void menu_held_open(const std::string& path, int64_t now);
    void menu_held_step();
    void menu_held_feed(style::PullFeed& p) const;
    void menu_held_shut(int64_t now);
    void menu_held_tap(const std::string& path, int64_t now);
    bool menu_goes(const std::string& path, int64_t now) const;
    void menu_unhide(const std::string& path);
    void menu_pair_answer(bool yes, int64_t now);
    bool menu_question(const BtEvent& e, int64_t now);
    void menu_pair_wait(const std::string& path, int64_t now);
    bool menu_failed(const BtEvent& e);
    void style_pull_hold(int64_t now);
    void style_shuffle(int64_t now);
    void style_seek(int64_t now);
    void style_bt_drop(const std::function<void(int64_t)>& again, int64_t now);
    void style_next(int64_t now);
    void style_hold(int64_t now);
    bool style_verbs(style::Verbs& v);
    bool style_verbs_live(const style::Verbs& v) const;
    std::vector<uint32_t> style_verb_tracks(const style::Verbs& v, std::string& origin) const;
    void style_verb_act(int64_t now);
    void render_storage(Canvas& c);
    std::string mount_line() const;
    BandStep mount_step() const;
    int mount_part(uint64_t w) const;
    int mount_fill() const;
    Rect mount_bar(fx top) const;
    Rect mount_text_box(fx top) const;
    Rect draw_band(BusyBand& b, Canvas& c, int64_t now, int fill, const BandStep& s, fx top, bool whole);
    static bool band_step(BusyBand& b, int64_t now, const BandStep& s);
    void band_ops(Frame& f, BusyBand& b, int64_t now, int fill, fx top);
    bool band_text(Canvas& c, const BusyBand& b, fx top, int ox, int oy, int a);
    bool band_due(const BusyBand& b, int64_t now, int fill, const BandStep& s, bool pan = true) const;
    static bool band_text_due(const BusyBand& b, int64_t now, const BandStep& s);
    static bool band_moving(const BusyBand& b, int fill) { return fill < 0 && b.fill < 0 && b.t0 >= 0; }
    Rect draw_mount_band(Canvas& c, int64_t now, bool whole);
    bool mount_due(int64_t now, bool pan = true) const;
    uint32_t ask_rescan();
    void open_rescan(int64_t now);
    void rescan_tick(int64_t now);
    uint32_t ask_rebuild();
    bool rebuild_hold(int64_t now);
    void open_rebuild(int64_t now);
    void rebuild_tick(int64_t now);
    BandStep rescan_step() const { return {count_label((uint32_t)hub_.found(), "song", "songs"), true}; }
    void render_rescan(Canvas& c, int64_t now, bool bare);
    Rect update_rescan(Canvas& c, int64_t now);
    bool rescan_due(int64_t now, bool pan = true) const { return band_due(rescan_band_, now, -1, rescan_step(), pan); }
    void rescan_event(const Event& e, int64_t now);
    void open_wb(int64_t now);
    Rect wb_band();
    Rect wb_slide();
    bool draw_wb_band(Canvas& c, Rect band);
    void render_wb(Canvas& c);
    Rect update_wb(Canvas& c);
    void wb_event(const Event& e, int64_t now);
    void wb_set(int step, int64_t now);
    void read_tick(int64_t now);
    void read_fit();
    void read_open(const std::string& path, uint64_t size, int64_t mtime);
    std::pair<int, uint64_t> read_place() const;
    void read_meet();
    void read_keep(int64_t now, bool all);
    void read_pages(int64_t now);
    void read_contents(int64_t now);
    void read_head();
    void read_style(int64_t now);
    void read_end(int64_t now);
    void read_release(int64_t now);
    void read_give(int64_t now);
    void read_warm(int64_t now);
    bool read_whole(int slot) const;
    bool read_kept(int slot) const;
    uint32_t read_shown_ver() const;
    bool read_ready(int slot) const;
    bool read_frames() const;
    bool read_frame(int64_t now, Presenter& p, Rect& d);
    void read_event(const Event& e, int64_t now);
    bool read_key(const Event& e, int64_t now);
    void open_read_sheet(int64_t now);
    void read_sheet_pick(int i, int64_t now);
    bool shelf_due(int64_t now) const;
    void shelf_tick(int64_t now);
    const ShelfBook* contents_book() const;
    bool contents_top() const;
    void contents_tick(int64_t now, bool moving);
    void read_go(int64_t ask);
    bool epub_sheet(uint32_t album, SheetAsk& a) const;
    void epub_open(uint64_t key, const std::string& verb, int64_t now);
    bool render_read(Canvas& c);
    Rect update_read(Canvas& c, int64_t now);
    bool read_dots(int64_t now) const;
    bool contents_dots(int64_t now) const;
    bool read_here() const;
    fx read_dots_top() const;
    void card_run_tick();
    bool run_waits() const
    {
        return sys_ && sys_->card_run() && sys_->card_run_record().trigger != RunTrigger::KnownGood;
    }
    bool card_left() const
    {
        return *board::kUserArea && pending_ && pending_card_.gen && pending_card_.dir.empty() && !card_dir_.empty();
    }
    bool songs_pend() const { return pending_ && !pending_card_.ids; }
    bool ids_wait(int64_t now) const;
    bool library_due(int64_t now) const;
    const char* card_term() const;
    const char* library_term() const;
    bool drift_pulls() const;
    bool words_busy() const;
    bool words_pull() const;
    const char* service_term() const;
    std::optional<const char*> storage_term(bool pan) const;
    const char* style_term(bool pan) const;
    void close_card_overlays(int64_t now);
    void apply_library(int64_t now);
    void apply_search(int64_t now);
    void apply_artists(int64_t now);
    void artists_changed(int64_t now);
    bool card_queue_in() const;
    bool card_queue_ok(Player::Act a = Player::Act::Here, PrevTo to = PrevTo::ByTime) const;
    uint32_t card_queue_due() const;
    void storage_event(const Event& e, int64_t now);
    void power_off_item(int64_t now, bool confirmed = false);
    void power_suspend(int64_t now);
    void power_recovery();
    bool power_menu_on() const;
    std::vector<std::string> power_items() const;
    bool suspend_offered() const;
    bool rescue_offered() const;
#ifdef FD_BOARD_A105
    bool reboot_offered() const;
#endif
    bool reboot_sheet_open() const;
    void hold_power_off(const Event& e, int64_t now);
    void land_for_power_off(int64_t now);
    void close_for_power_off(int64_t now);
    void heat_page(Heat heat, int64_t now);
    void heat_usb_dac(int64_t now);
    bool heat_event(const Event& e, int64_t now);
    int64_t heat_dark_at() const { return std::max(last_input_, po_at_) + kHeatLitMs; }
    void power_sync(int64_t now);
    void leave_power_off();
    void power_tick(int64_t now);
    const char* pass_gate(int64_t now, bool& wait) const;
    void auto_power_off(const char* why);
    static int hold_bit(Ev k);
    void settings_act(SettingsPage::Act a, int64_t now);
    void settings_apply(int64_t now);
    void open_value_sheet(int64_t now);
    void show_value_sheet(int64_t now, const std::string& title = "");
    void open_codec_sheet(int64_t now);
    void open_audio_sheet(int64_t now);
    void open_hybrid_sheet(int64_t now);
    void about_card(int64_t now);
    std::string codec_value() const;
    void value_menu(int keep, int64_t now);
    void value_step(int d, bool hold, int64_t now);
    void value_pick(int64_t now);
    void value_tick(int64_t now);
    void close_value_sheet(bool revert, bool instant, int64_t now);
    bool rows_open() const
    {
#ifdef FD_BOARD_A105
        if (reboot_sheet_)
            return true;
#endif
        return sheet_.row || sheet_.band || sheet_.import || sheet_.choice || sheet_.backups || sheet_.lyrics ||
               sheet_.pictures || sheet_.playlists || sheet_.firmware || sheet_.format || sheet_.find || sheet_.tags ||
               sheet_.sync != SyncSheet::None;
    }
    bool sheet_rows() const
    {
        return rows_open() && !sheet_.type && !sheet_.choice && !sheet_.led && !sheet_.zone;
    }
    std::vector<RowItem> row_group();
    int row_edit(const std::vector<RowItem>& items);
    void begin_rows(const RowItem& focus, int64_t now);
    void open_row_sheet(SettingsPage::Key opener, SettingsPage::Key focus, int64_t now, int clock = -1);
    void open_fw_sheet(int64_t now);
    void fw_ask(const FwImage& m, bool keep, int64_t now);
    void fw_dialog(DialogKind kind, const std::string& title, std::pair<std::string, std::string> body, const char* yes,
                   const char* no, int64_t now, bool mixed_sub = false);
    void fw_go(bool keep, int64_t now);
    bool check_waits() const;
    void fw_wait(FwWait w, int64_t now);
    bool fw_wait_open() const;
    void fw_wait_tick(int64_t now);
    void fw_wait_end();
    std::string fw_wait_stop() const;
    void open_news(int64_t now);
    void pl_tick(int64_t now);
    void pl_done(const PlDone& d, int64_t now);
    void pl_end(FwQuiet q, const std::string& name, const std::string& pin, int64_t now, bool go = false,
                bool first = false);
    bool pl_went(const std::string& version, uint32_t seq, std::string w);
    void pl_kept();
    void pl_fail(const std::string& version, uint32_t seq, const std::string& w, bool went = true);
    void pl_picked(const std::string& version, const std::string& w);
    std::string pl_stored(bool go) const;
    void pl_drop(const std::string& name, bool copy);
    void go_drop(const std::string& name);
    void pl_toast(const std::string& title, const std::string& sub, int64_t now);
    void pl_note(bool held, const std::string& title, const std::string& sub, int64_t now);
    void auto_notice(int64_t now);
    bool first_waits() const;
    bool zone_first() const;
    bool first_clock_due() const;
    void first_clock(int64_t now);
    bool first_joined() const;
    void first_join(int64_t now);
    int64_t net_now() const;
    bool apps_installed() const;
    uint64_t first_state() const;
    void first_take(int64_t now);
    std::vector<FirstStep> first_steps() const;
    void first_show(int64_t now);
    void first_rows(int64_t now);
    void first_pick(SettingsPage::Key k, int64_t now);
    void first_next(int64_t now);
    void first_act(LedPage::Act a, int64_t now);
    void first_end(int64_t now);
    bool quiet_idle(int64_t now) const;
    int64_t quiet_until() const;
    struct PlArm;
    bool quiet_waits(const PlArm& a) const;
    bool go_waits(bool transfer = true) const;
    void minor_changed(bool on);
    void fw_notes(const FwImage& m);
#ifdef FD_IMAGE_NOTICE
    uint32_t notice_mark() const { return sys_ ? sys_->notice_mark() : 0; }
    uint32_t notice_low() const { return std::max(notice_floor(), sys_ ? sys_->image_left_seq() : 0u); }
    void open_notice(int64_t now);
    enum class UpdWay : uint8_t { None, Card, Wifi, Get };
    UpdWay upd_way() const;
    int upd_part() const;
    bool upd_busy() const { return upd_part() != 0; }
    std::string upd_value() const;
    void upd_look(int64_t now);
    void upd_get(int64_t now);
    void upd_newer(int64_t now);
    void upd_failed(int64_t now);
    void upd_tick(int64_t now);
    void upd_open(int64_t now);
#endif
    bool fw_open() const;
    bool go_open() const { return over_ == Over::Dialog && dialog_ == DialogKind::GoBack; }
    void go_read();
    void go_pick(int64_t now);
    void go_check(int64_t now);
    void go_yes(int64_t now);
    void update_start(int64_t now);
    const FwImage* fw_keep_item() const;
    void open_band_sheet(int band, int out, EqField focus, int64_t now);
    void open_import_sheet(int64_t now);
    void open_backup_sheet(int64_t now);
    void open_format_sheet(FormatFs focus, int64_t now);
    void format_confirm(int64_t now);
    void export_settings(int64_t now);
    void copy_logs(int64_t now);
    void logs_done(const LogsDone& d, int64_t now);
    bool logs_in_web() const;
    std::string logs_card() const;
    std::string logs_way(const std::string& why) const;
    void apply_backup(const EqBackupRead& b, int64_t now);
    void boot_post(BootJob::Kind k, const std::string& path = "");
    void boot_poll(int64_t now);
    bool boot_warm();
    uint16_t boot_id(bool ready) const { return (uint16_t)(kSysLogo + (boot_slot_ ^ (ready ? 1 : 0))); }
    void apply_boot_logo(int was, int word);
    bool boot_event(const Event& e, int64_t now);
    void boot_end(bool keep, int64_t now);
    void open_picture_sheet(int64_t now);
    bool card_sheet() const
    {
        return over_ == Over::Sheet && !over_closing_ && sheet_.row &&
               sheet_.row_key == SettingsPage::Key::NothingPlaying;
    }
    bool card_pictures() const { return sheet_.pictures && sheet_.row_key == SettingsPage::Key::NothingPlaying; }
    void open_card_pictures(int64_t now);
    void close_card_pictures(int64_t now);
    int card_mark() const;
    void card_picture(const std::string& name, int64_t now);
    void card_text(KbTarget t, const std::string& text, int64_t now);
    bool card_request(SettingsPage::Key k, KbRequest& r) const;
    void open_through_sheet(int64_t now);
    int through_mark(const std::vector<RowItem>& items) const;
    ThroughList through_list() const;
    void eq_sheet_act(EqPane::Act a, int64_t now);
    void row_menu(const RowItem& focus, int64_t now);
    void row_tick(int64_t now);
    void close_row_sheet(bool instant, int64_t now);
    EqPane* band_pane();
    bool row_field();
    void row_drop(int64_t now);
    void row_accept(int64_t now);
    void row_step(int d, int64_t now);
    void row_coarse(int d, int64_t now);
    void row_tap(int i, int64_t now);
    bool row_typed(int i) const;
    void row_keyboard(int i, int64_t now);
    bool typed_request(int i, KbRequest& r);
    void row_back(int64_t now);
    void open_type_sheet(int64_t now);
    void type_step(int d, bool hold, int64_t now);
    void type_close(bool keep, bool motion, int64_t now);
    void open_zone_sheet(int64_t now);
    void zone_menu(int focus, int64_t now);
    void zone_pick(int64_t now);
    void zone_back(int64_t now);
    void zone_close(bool motion, int64_t now);
    void open_choice_sheet(int64_t now);
    void choice_close(bool keep, int64_t now);
    bool clock_busy() const;
    void apply_prefs(const Prefs& p, int64_t now, LogBy by = LogBy::Unit);
    void prefs_applied(const Prefs& old, const Prefs& p, int64_t now);
    void bt_radio_down(int64_t now);
    void store_prefs(const Prefs& p, int64_t now, uint32_t through = 0);
    void log_prefs(const Prefs& was, const Prefs& now, LogBy by);
    bool put_setting(const std::string& key, const std::string& value, int64_t now, std::string& why);
    std::string setting_now(const std::string& key) const;
    void settings_return(int64_t now);
    void setting_back(const std::string& key, const std::string& from, const std::string& to);
    void player_prefs(const Prefs& p);
    bool usb_mode_to(UsbMode m, int64_t now);
    void usb_debug_changed(bool on);
    void debug_tick(int64_t now);
    bool usb_audio_refused() const;
    bool bridge_shut() const { return board::kDacBridge && prefs().jack_output == JackOutput::Coax; }
    void usb_dac_due();
    void bridge_ask(int64_t now);
    void bridge_refuse();
    void line_phone_step(const BtPhone& was);
    bool bt_holds_dac() const;
    bool enter_usb_dac(int64_t now);
    void usb_dac_take(int64_t now);
    void leave_usb_dac(int64_t now);
    bool usb_pick_after_dac(UsbMode m, int64_t now);
    void usb_dac_edge(int64_t now);
    void usb_dac_act(UsbDacPage::Act a, int64_t now);
    void usb_dac_rows(int64_t now);
    void open_usb_dac_sheet(SettingsPage::Key k, int64_t now);
    void open_key_sheet(SettingsPage::Key k, const char* title, int64_t now);
    void led_rows();
    void open_led_sheet(SettingsPage::Key k, int64_t now);
    void open_led_form(SettingsPage::Key k, int64_t now);
    void led_form_close(bool keep, bool motion, int64_t now);
    void led_act(LedPage::Act a, int64_t now);
    void web_rows();
    std::string web_address() const;
    void web_toast(int64_t now);
    void web_act(LedPage::Act a, int64_t now);
    void web_opening(int64_t now, bool asked);
    bool web_usb_on() const;
    bool web_usb_up() const;
    void web_usb_tick(int64_t now);
    void web_tick(int64_t now);
    bool web_leave(int64_t now);
    bool web_sheet(SheetAsk& a) const;
    void open_web_browsers(uint32_t id, int64_t now);
    bool web_sheet_pick(int i, const std::string& verb, int64_t now);
    void web_verb(const std::string& verb, int64_t now);
    void open_web_info(int64_t now);
    void open_web_changes(int64_t now);
    void open_web_empty(bool leave, int64_t now);
    std::string web_trash_value() const;
    bool web_card() const;
    void web_trash_tick(int64_t now);
    void open_web_pair(int64_t now);
    std::string web_card_value(std::string& head) const;
    bool page_out(PageId id, const char* why, int64_t now);
    void ask_clear(const char* by, int64_t now);
    bool page_low() const;
    const SyncMemberView* sync_member(const WebKey& key) const;
    size_t sync_others() const;
    size_t sync_near() const;
    std::string sync_date(int64_t ms) const;
    std::string sync_source() const;
    int sync_mode_at() const;
    bool sync_kind_out(const std::string& what) const;
    SyncStat sync_stat() const;
    std::string sync_now_word(bool web = false) const;
    std::string sync_member_word(const SyncMemberView& m, bool web = false) const;
    std::string sync_card_word() const;
    bool sync_pairs() const;
    void sync_rows();
    std::vector<RowItem> sync_info(bool web = false) const;
    const SyncMemberView* sync_offers(bool differ) const;
    std::vector<RowItem> sync_changes() const;
    std::vector<RowItem> sync_differ() const;
    void sync_pick(SyncAct act, const RowItem& it);
    std::string sync_offer_word(bool web) const;
    std::string sync_busy() const;
    bool sync_named() const
    {
        return sheet_.sync == SyncSheet::Member || sheet_.sync == SyncSheet::Changes || sheet_.sync == SyncSheet::Differ;
    }
    std::vector<RowItem> sync_cards() const;
    std::vector<RowItem> sync_items() const;
    int sync_mark() const;
    bool sync_goes() const;
    bool sync_row_acts(SettingsPage::Key k) const;
    void sync_order(SyncAct act, const std::string& text = "", bool on = false, const WebKey& key = {});
    void sync_mode(SyncMode m);
    void sync_act(LedPage::Act a, int64_t now);
    bool sync_hold(int64_t now);
    void sync_titled(SyncSheet s);
    void open_sync_sheet(SyncSheet s, int64_t now);
    void sync_turn(SyncSheet s, int64_t now);
    void sync_accept(const RowItem& it, int64_t now);
    KbRequest sync_address() const;
    void sync_typed(const std::string& ip, int64_t now);
    void sync_ask(SyncDialog d, int64_t now);
    bool sync_ask_live() const;
    void sync_reply(bool yes, bool busy = false);
    void sync_answer(bool yes);
    std::string sync_pair_name() const;
    bool sync_pair_same() const;
    bool sync_pair_up() const;
    bool sync_typing() const;
    bool sync_over() const;
    bool sync_shut(int64_t now);
    void sync_say(const std::string& text, int64_t now);
    bool sync_leave(int64_t now);
    bool take_setting(const std::string& key, const std::string& value, int64_t now, std::string& why);
    bool take_eq_key(const std::string& key, const std::string& value, int64_t now, std::string& why);
    void sync_tick(int64_t now);
    void sync_window_tick(int64_t now);
    void sync_window_end(uint8_t state);
    bool sync_done() const;
    bool sync_radio() const;
    bool sync_date_off() const;
    bool sync_others_rest() const;
    void sync_marks_on();
    void sync_look();
    void sync_restore(int64_t now);
    SyncOld& sync_old();
    std::vector<std::string> sync_old_lists() const;
    void play_edge();
    enum class GuardGo : uint8_t {
        Leave, Home, NowPlaying, Bluetooth, Settings, Gain, Brightness, Crossfeed, Search, Wifi, UsbDac, UsbAnswer
    };
    void guard_toast(int64_t now);
    void open_guard(GuardGo go, int64_t now);
    void close_guard(int64_t now, bool motion);
    void guard_leave(PageId mode, GuardGo go, int64_t now);
    bool guard_note_up(int64_t now) const;
    void guard_event(const Event& e, int64_t now);
    bool guard_player_key(const Event& e, int64_t now);
    void refuse_usb_dac(int64_t now);
    bool bt_leave_usb() const;
    bool bt_leave_stands() const;
    bool bt_asks() const;
    bool bt_ask_due() const;
    void bt_ask_tick(int64_t now);
    bool dac_asks() const { return over_ == Over::Dialog && !over_closing_ && dialog_ == DialogKind::DacLeave; }
    void dac_ask_tick(int64_t now);
    void dac_ask_close(int64_t now);
    void bt_ask_close(int64_t now);
    bool phone_linked() const;
    bool phone_kept() const;
    void ask_room(int64_t now);
    bool phone_starts(Ev k) const;
    bool phone_ask(std::function<void(int64_t)> again, int64_t now);
    bool bt_play_stands() const;
    bool can_mix() const;
    uint32_t mix_asked() const;
    int64_t mix_asked_at() const { return bt_play_at_; }
    void mix_drop();
    bool mix_play(std::function<void(int64_t)> again, int64_t now);
    const char* mix_ends(int64_t now) const;
    void mix_end(const char* why, int64_t now);
    void mix_edge(int64_t now);
    void leave_held(int64_t now);
    void note_held(int64_t now);
    void guard_go(PageId mode, GuardGo go, int64_t now);
    void leave_mode_page(PageId id);
    void mode_pause(PageId id);
    void apply_lists(int64_t now);
    void new_list(int64_t now);
    void shift_list(const std::string& source, int d, int64_t now);
    bool np_adds(SheetTarget& t) const;
    const char* np_list(SheetTarget& t) const;
    void np_unlist(int64_t now);
    void show_lists(int64_t now, bool keep = false);
    void favs_finish(int64_t now);
    void lists_count();
    void lists_sub();
    const Playlist* shown_list(const std::string& source) const;
    bool list_unread(const Playlist* pl, const UnreadList* u, int64_t now);
    bool unread_hold(int64_t now);
    bool list_sheet(const Playlist* pl, SheetAsk& a) const;
    bool np_row_sheet(SheetAsk& a) const;
    bool queue_tracks(SheetTarget& t) const;
    void queue_clear(int64_t now);
    bool eq_sheet(SheetAsk& a);
    bool card_ok() const { return !storage_ && card_mounted(); }
    bool card_writable(int64_t now);
    std::vector<uint32_t> sheet_songs() const;
    void open_picker(int64_t now);
    void open_info(int64_t now);
    static std::vector<std::string> info_text(const Snapshot& lib, uint32_t track, int& path_row,
                                              int* genre_row = nullptr, std::vector<std::string>* keys = nullptr);
    std::vector<std::string> info_lines(const Snapshot& lib, uint32_t track, int& path_row);
    void list_stamp();
    ListEdit card_write_check() const;
    bool root_ro() const;
    const char* card_ro_sub() const;
    ListEdit list_check(const std::string& src, bool open = true);
    ListEdit list_add(const std::string& src, const std::vector<uint32_t>& tracks, std::string& name, int& added,
                      LogBy by);
    ListEdit list_row(const std::string& src, size_t row, uint32_t track, int d, bool exact, long& to, LogBy by,
                      long dest = -1);
    ListEdit list_drop(const std::string& src, LogBy by);
    bool list_refused(ListEdit w, const std::string& name, int64_t now);
    ListEdit set_heart(uint32_t track, Heart to, LogBy by);
    void run_pick(int i, int64_t now);
    void run_entry_verb(const std::string& verb, int64_t now);
    bool move_request(KbRequest& r);
    void open_move_to(int64_t now);
    void run_move_to(const std::string& text, int64_t now);
    void eq_changed(int64_t now);
    void apply_eq();
    void cap_jack(int64_t now);
    bool card_mounted() const { return !sys_ || sys_->mounted(); }
    bool mounted_or_changing() const { return sys_ && (sys_->mounted() || sys_->card_changing()); }
    bool working() const
    {
        return sys_ && sys_->releasing() &&
               (sys_->releasing_then() == SdThen::Export || sys_->releasing_then() == SdThen::Format);
    }
    CardAnswer card_answer() const { return mount_seq_ ? mount_seq_().answer : CardAnswer::Pending; }
    bool answer_wait() const;
    bool held_at(int64_t now) const
    {
        return answer_wait() && (first_draw_ < 0 || now - first_draw_ < kBootAnswerMs);
    }
    bool run_screen() const;
    bool ui_still() const
    {
        return !finger_ && !pan_moving_ && !pan_drag_ &&
               (phase_ != Phase::Page || over_ != Over::None || page_idle(top(), now_));
    }
    bool storage_wanted() const
    {
        return sys_ && (sys_->exported() || sys_->formatting() || working() || (sys_->card_run() && run_screen()));
    }
    StoreForm storage_form() const
    {
        if (working())
            return sys_->releasing_then() == SdThen::Format ? StoreForm::WorkingCard : StoreForm::WorkingUsb;
        if (sys_ && sys_->formatting())
            return StoreForm::Formatting;
        return sys_ && !sys_->exported() && sys_->card_run() ? StoreForm::Mounting : StoreForm::Usb;
    }
    bool format_stale() const
    {
        return !sys_ || !sys_->formattable() || sys_->mounted() != format_mounted_ || sys_->card_id() != format_card_;
    }
    bool check_stale() const
    {
        return !sys_ || !sys_->card_checkable() || sys_->mounted() != format_mounted_ || sys_->card_id() != format_card_;
    }
    bool rebuild_stale() const
    {
        return sys_ && (sys_->mounted() != format_mounted_ || sys_->card_id() != format_card_);
    }
    void land_pages(int64_t now);
    void leave_tiles(PageId id);
    void leave_page(PageId id, int64_t now);
    void leave_pages(size_t from, size_t to, int64_t now);
    void style_left(const std::vector<PageId>& ids, int64_t now);
    bool go_home_guard(int64_t now);
    void home_under(int64_t now);
    bool saver_armed() const;
    bool unwind_due() const;
    void unwind_start();
    bool saver_mv_due() const;
    bool mv_known() const;
    uint64_t mv_key() const;
    MvStyle mv_style_want();
    void mv_tick(int64_t now);
    void beat_tick(int64_t now);
    void draw_mv(int64_t now, Presenter& p);
    enum class MvPage : uint8_t { Flat, Twin, Under };
    void mv_frame_ops(Frame& f, int64_t at, int a, int tail, MvPage page_as = MvPage::Flat);
    bool mv_move_ops(Frame& f, Presenter& p, int64_t now);
    void mv_stand(int64_t now);
    bool mv_list_due(int64_t now);
    bool mv_list_ops(Frame& f, Presenter& p, int64_t now);
    bool mv_list_frame(int64_t now, Presenter& p, Rect& d);
    void mv_twin_ops(Frame& f, int a);
    void mv_under_ops(Frame& f, Presenter& p, int64_t now);
    void mv_under_tick(int64_t now);
    void mv_twin_form();
    void over_cap_say(const Frame& f);
    bool np_open_armed() const;
    bool np_return_armed() const;
    bool np_plays() const;
    bool flip_ready() const;
    void flip_mark();
    void flip_lapse(int64_t now);
    void flip_edge(const BtPhone& was, bool quiet, int64_t now);
    bool receiver_idle() const;
    bool rx_leave_due() const;
    void rx_leave(int64_t now);
    void show_saver(int64_t now, uint32_t seed, int64_t at);
    bool np_still(int64_t now) const;
    bool t16_staged(int64_t now) const;
    void t16_prep_drop();
    void layer0_drop();
    void layer0_back(const char* who);
    void home_drop(int64_t now);
    void draw_t16(int64_t now, Presenter& p);
    void t16_ops(Frame& f, int64_t at, const char* label = "t16");
    void t16_end(int64_t now);
    enum class Hide : uint8_t { Fade, Wake, Land };
    void hide_saver(int64_t now, Hide h);
    bool saver_undo();
    void saver_go(int64_t now);
    void saver_cover_drop();
    void saver_cover_show(int64_t now);
    void saver_start(int64_t now, bool local = true);
    void saver_drop();
    void saver_restore();
    bool saver_ask_held(int64_t now) const;
    uint64_t ground_photo() const;
    uint64_t shown_photo() const;
    uint64_t want_photo() const { return bd_want_ ? bd_want_ ^ (uint64_t)bd_crc_ << 32 : 0; }
    bool loan_consumer() const;
    bool exit_live() const { return wake_.t0 >= 0; }
    bool start_waits_wake(int64_t now) const;
    bool photo_held(uint64_t id) const;
    bool lay_wanted() const;
    std::shared_ptr<Image> loan_new();
    std::shared_ptr<const Image> new_photo() const;
    bool qp_back();
    bool qp_cold() const;
    void lay_tick(int64_t now);
    void lay_take(LayDone& d, int64_t now);
    void lay_ask(int64_t now);
    uint64_t cover_lay_want();
    void cover_lay(int64_t now, uint64_t id);
    void copy_tick(int64_t now);
    void copy_cancel();
    bool mask_lend();
    void mask_home();
    void content_mask_drop();
    bool saver_blur_ground() const;
    bool saver_playing() const;
    bool ground_soon(int64_t now) const;
    void ground_tick(int64_t now, bool show = false);
    void saver_ground_feed(bool show = false);
    void saver_photo(bool stale);
    void saver_ground_bare();
    bool saver_ground_latched() const;
    bool latch_due() const;
    bool ground_current() const;
    bool saver_blur_t16(NpParts& parts) const;
    void land_saver(int64_t keep = -1);
    void leave_saver(int64_t now);
    void saver_text();
    void saver_strings(std::string& title, std::string& artist, std::string& album) const;
    bool saver_lyr_held() const;
    int64_t saver_position() const;
    int64_t saver_position_at(int64_t at) const;
    bool saver_running() const;
    std::shared_ptr<const Saver::Words> saver_words(int64_t dur) const;
    const Image* saver_thumb(SvcArtState* svc = nullptr);
    Saver::Art saver_art();
    uint32_t saver_art_gen() const;
    uint64_t saver_slot_key(int64_t now);
    void saver_slot_tick(int64_t now);
    void saver_swap_tick(int64_t now);
    void saver_np(int64_t now);
    bool saver_np_stale(int64_t now) const;
    bool saver_event(const Event& e, int64_t now);
    bool saver_skip(const Event& e, int64_t now);
    void saver_frame(Canvas& c, int64_t now, Rect r);
    void saver_fade_layer(int64_t now);
    void saver_fade_ops(Frame& f, int64_t now);
    void draw_saver(int64_t now, Presenter& p);
    bool np_zooming(int64_t now) const;
    bool np_whole() const;
    void np_source(int64_t now, bool all, uint32_t ground, bool status = false);
    void np_source_band(int64_t now, uint32_t ground, Rect band);
    bool np_rest_due(int64_t now) const;
    bool np_rest(int64_t now);
    void vol_behind(int64_t now);
    void vol_saver(int64_t now);
    void behind_wrote(Rect r);
    void vol_mv_end();
    bool vol_base(Frame& f, int64_t now, int64_t at, uint16_t first, bool& toned);
    struct SaverSrc : FrameSources {
        App* app = nullptr;
        bool layer(uint16_t id, LayerRef& r) const override;
        bool extent(uint16_t id, PaintedExt& e) const override
        {
            return app->backend_.cells_extent(id, e) || app->toast_src_.extent(id, e);
        }
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override
        {
            return app->toast_src_.content(id, v, c, ox, oy, a);
        }
        bool retained(const Op& o, RetainedOps& out) const override
        {
            return o.kind == OpKind::Paint && o.layer == kSaverText && app->saver_.lane_quads(o.id, out);
        }
        bool paint(const Op& o, Canvas& c) const override
        {
            return o.layer == kSaverText && app->saver_.lane_paint(o.id, c);
        }
    };
    static constexpr bool kSaverGpu = Backend::draws_saver();
    static constexpr bool kMvGpu = board::kMvGpu;
    static constexpr bool kMvParts = std::is_same_v<Backend, CpuBackend>;
    static constexpr bool kMvMenuFade = false, kMvOver = kMvMenuFade && Backend::draws_over_mv();
    static_assert(!kMvGpu || kSaverGpu, "static mv's text is drawn from the saver's text buffers");
    static_assert(!board::kMvMixRows || !board::kMvSmooth, "a mix in the cover's rows is drawn with no smoothing");
    struct SaverHooks : FrameHooks {
        App& a;
        bool mv, np;
        explicit SaverHooks(App& app, bool words = true, bool parts = true) : a(app), mv(words), np(parts) {}
        void after(Presenter&, int64_t& budget) override
        {
            if (mv)
                a.strips_put(budget);
            if (np)
                a.sv_np_put(budget, -1);
        }
        void posted(uint32_t seq) override
        {
            if (mv)
                a.strips_posted(seq);
        }
    };
    static constexpr uint16_t kSvNp = 192, kSvRing = 193, kSvGround = 194, kSvFrame = 195, kSvSaver = 196,
                              kSvPage = 197, kSvBackdrop = 198, kSvPlate = kSaverText + kSaverTexts, kSvTile = 208,
                              kSvTiles = 64;
    static_assert(layer_in(LayerBlock::Saver, kSvNp) && layer_in(LayerBlock::Saver, kSvBackdrop) &&
                      layer_in(LayerBlock::Saver, kSvTile) && layer_in(LayerBlock::Saver, kSvTile + kSvTiles - 1),
                  "the saver layer ids sit in the Saver block");
    static_assert(layer_in(LayerBlock::Saver, kSaverText) && kSaverText > kSvBackdrop && kSvPlate < kSvTile,
                  "the layers of the saver's text sit in the Saver block between its named layers and its tiles");
    static_assert(Saver::kMvGround == layer_ids(LayerBlock::Mv).first && layer_in(LayerBlock::Mv, Saver::kMvEnd - 1) &&
                      !layer_in(LayerBlock::Mv, Saver::kMvEnd),
                  "the mv layer ids fill the Mv block");
    void np_mask(bool on);
    void np_pre_tick(int64_t now);
    void np_pre_drop();
    bool np_mask_due(int64_t now) const;
    uint64_t t16_key() const;
    void t16_times(int64_t now);
    void t16_layer(int64_t now);
    void t16_backdrop(int64_t now);
    bool t16_bd_live() const;
    void np_out_prep(int64_t now);
    void np_out_layer(int64_t now);
    void saver_run_line(int64_t now);
    void saver_run_mark(int64_t now);
    void np_zoom_ops(Frame& f, const NpParts& q, int64_t e);
    void wake_ops(Frame& f, int64_t now);
    void saver_ground_name(Op& o, bool sharp) const;
    void saver_ground_ops(Frame& f, int64_t now, int fv = -1);
    void saver_dim_ops(Frame& f, int64_t now) const;
    void wake_ground_ops(Frame& f, int64_t now);
    void wake_ground_end(int64_t now);
    void saver_tail(Frame& f, int64_t at);
    static constexpr int kMvWholeFrom = 85;
    void saver_show(Frame& f, Presenter& p, int64_t now, bool gpu = kSaverGpu, Frame* plain = nullptr);
    bool mv_gpu() const { return kMvGpu && (saver_.mv() || wake_mv_) && saver_.strips_on() && backend_.gpu_on(); }
    bool mv_wake() const { return kMvGpu && wake_mv_ && sv_gpu(); }
    bool mv_opens(int64_t now) const
    {
        return mv_gpu() && over_ == Over::None && saver_.shown() && saver_.moving(now) && saver_.mv_owes(now);
    }
    bool mv_page(bool mv) const
    {
        return kMvGpu && mv && saver_.strips_only() && backend_.gpu_on() && phase_ == Phase::Np && np_.by_ops();
    }
    bool mv_waits(int64_t now);
    void mv_halves_early(bool idle);
    void mv_ground_in();
    Frame& mv_sheet(Frame& f, int64_t now);
    void saver_black(int64_t now);
    int64_t sv_waited(int64_t now) const;
    void saver_form();
    void saver_strips(int64_t now);
    void strips_put(int64_t& budget);
    void strips_posted(uint32_t seq);
    void draw_scene(int64_t now, Presenter& p);
    enum SvPart : uint8_t { kSvText = 1, kSvArt = 2, kSvTicks = 4, kSvRest = 8, kSvGlow = 16, kSvStatus = 32 };
    static constexpr uint8_t kSvNeed = kSvText | kSvArt | kSvTicks | kSvRest, kSvAll = 63;
    bool sv_gpu() const;
    bool sv_over() const { return sv_gpu() && (saver_.visible(now_) || wake_.t0 >= 0); }
    bool sv_np_loads() const { return sv_over() || (sv_flat_at_ >= 0 && mv_page(saver_.mv())); }
    bool sv_pic_whole(uint32_t gen) const;
    bool sv_same() const;
    bool sv_lower(int64_t now) const;
    bool sv_mix(Frame& f, int a);
    int sv_halves(uint16_t* ids) const;
    bool sv_calm(int64_t now) const;
    int sv_in_a(int a) const { return sv_in_ > 0 ? std::min(256, (a * (256 - sv_in_) >> 8) + sv_in_) : a; }
    void sv_fade_ground(Frame& f, int64_t now, int p);
    bool sv_fade_ready();
    void sv_page_back(int64_t now);
    std::shared_ptr<const Image> sv_ground_ahead() const;
    bool saver_runs() const { return sv_gpu() && saver_.runs(now_); }
    uint8_t sv_np_part(uint16_t layer) const;
    bool sv_np_whole(uint16_t layer, uint32_t version) const;
    uint8_t sv_np_missing() const;
    bool sv_np_owed(bool art, bool none) const;
    void sv_np_tick(int64_t now);
    void sv_np_copy(int64_t now);
    int sv_np_ids(uint16_t* ids) const;
    void sv_np_put(int64_t& budget, int64_t allow, int64_t* room = nullptr);
    void sv_np_warm();
    void sv_np_see();
    bool sv_art(bool& none);
    void sv_np_land(int64_t now);
    void sv_np_drew(int64_t now);
    bool sv_np_moved() const;
    uint32_t sv_laid_gen() const;
    void sv_np_ready(int64_t now);
    void sv_np_lay(int64_t now, bool strip);
    void sv_np_ops(Frame& f, Rect part, const Xform& z, int a, uint16_t layer = 0);
    void sv_ground_np(Frame& f, int a);
    void sv_t16_ops(Frame& f, int64_t at, const char* label);
    void sv_wake_ops(Frame& f, int64_t now);
    void sv_scene_ops(Frame& f, int64_t now, const char* label);
    bool sv_flat_take(int64_t now);
    void sv_flat_drop();
    void sv_fade_start(int64_t now);
    bool sv_fade_wait(int64_t now);
    void sv_fade_ops(Frame& f, int64_t now);
    uint16_t saver_pic(uint32_t gen, uint16_t id) const
    {
        return !saver_.strips_on() ? id : saver_.ground_slot(gen) ? kSvFrame : kSvGround;
    }
    bool saver_np_ops(Frame& f, int64_t now);
    bool saver_np_frame(int64_t now, Presenter& p);
    void saver_np_draw(Canvas& c, const Frame& f);
    bool vol_retry_due() const;
    void vol_prep(int64_t now);
    bool vol_track(int64_t now);
    void hud_page(Frame& f, const char* label, uint16_t first);
    int64_t wake_end() const;
    static constexpr int kLandSlices = 3;
    static constexpr int64_t kLandGapMs = 50;
    uint64_t np_land_seq_ = 0;
    int64_t wake_drew_ = 0;
    void wake_land();
    bool wake_input(const Event& e);
    bool exit_input(const Event& e);
    bool draw_wake(int64_t now, Presenter& p);
    uint32_t wake_under(int64_t now) const;
    bool wake_prep(int64_t now);
    void wake_frame_ops(Frame& f, int64_t now);
    void np_changed(int64_t now);
    bool np_sync_change() const;
    bool np_frozen() const { return phase_ == Phase::NpEnter && move_.live(); }
    void lock_show(int64_t now, bool keep, bool same);
    bool lock_pending() const;
    bool lock_keep() const;
    void lock_warm(int64_t now);
    void lock_warm_set();
    Rect lock_raster();
    void lock_paint(const Rect* parts, int n);
    bool lock_lost() const { return kPageOwn && layer1_gen_ != lock_l1_; }
    void lock_named(uint32_t page, uint32_t sheet);
    bool lock_newest() const;
    bool lock_ground_open(bool now = false);
    bool lock_ground_take(bool cut = false, bool now = false);
    bool lock_ground_whole() const;
    int lock_ground_a(int64_t now) const;
    bool wake_unseen(int64_t now) const { return wg_.press >= 0 && (wg_.light < 0 || now < wg_.last); }
    int64_t wake_give() const { return std::max(wg_.last, wg_.light - 5 * period_ns_ / 2000000); }
    bool wake_back(int64_t now) const { return !wg_.back && wg_.last >= 0 && now >= wake_give(); }
    void wake_ground(const char* how, uint64_t key, int64_t at);
    bool wake_whole(int64_t now);
    bool lock_whole(uint16_t id, uint32_t version) const;
    void lock_hide();
    void lock_end();
    void lock_text();
    uint64_t lock_sig(bool page = false) const;
    uint64_t lock_gen() const;
    void lock_check();
    bool lock_keeps() const;
    void lock_drop(int64_t now);
    void lock_layers(int64_t now);
    void lock_touch(const Event& in, int64_t now);
    bool lock_event(const Event& e, int64_t now);
    void style_lock_event(const Event& e, int64_t now);
    void style_lock_feed(int64_t now);
    void style_lock_say(int64_t now);
    bool style_page_runs() const;
    std::string ask_words(bool coded) const;
    std::string date_text() const;
    bool lock_due() const;
    uint32_t lock_version(int i) const;
    bool lock_switch() const;
    void lock_name_current();
    struct LockSrc : FrameSources {
        App* app = nullptr;
        bool layer(uint16_t id, LayerRef& r) const override;
        bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const override;
        int damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const override;
        bool extent(uint16_t id, PaintedExt& e) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
    };
    struct LockGround {
        std::shared_ptr<const Image> img;
        uint32_t ver = 0;
    };
    struct LockHooks : FrameHooks {
        App& a;
        explicit LockHooks(App& app) : a(app) {}
        int warm(uint16_t* ids, int cap) override;
    };
    static constexpr uint16_t kLockOpPage = op_ids(OpFamily::Np).first, kLockOpFill = kLockOpPage + 1,
                              kLockOpGround = kLockOpPage + 2, kLockOpSheet = kLockOpPage + 3,
                              kLockOpLyric = kLockOpSheet + LockPage::kInks, kLockOpToast = kLockOpLyric + 1;
    static_assert(kLockOpToast + 2 < op_ids(OpFamily::Np).end(), "the lock ops and the toast ops fit the np op block");
    bool lock_lyric_due(int64_t now) const;
    void lock_ops(int64_t now, int off, int a);
    bool lock_post(Presenter& p, int64_t now);
    void draw_lock(int64_t now, Presenter& p);
    void render_page_under(int64_t now);
    bool sheet_target(SheetTarget& t);
    bool sheet_find(SheetAsk& a);
    void sheet_menu(Menu& m, const SheetTarget& t, const std::vector<std::string>& verbs, int path_row, int64_t now);
    SheetInk sheet_ink() const;
    void sheet_long(int64_t now);
    void sheet_take(int64_t now);
    bool album_deletable(const std::shared_ptr<const Snapshot>& lib, uint32_t album,
                         const std::vector<uint32_t>& tracks) const;
    void album_span(const std::shared_ptr<const Snapshot>& lib, const std::vector<uint32_t>& albums) const;
    bool art_sheet(SheetTarget& t);
    void art_ask(uint8_t type, uint8_t cmd, const std::string& name, const std::string& mbid, int64_t now);
    void block_local(const std::string& name, uint32_t crc, int64_t now);
    void open_artists(int64_t now);
    bool library_sheet(Kind k, uint32_t index, SheetTarget& t) const;
    void run_sheet_verb(const std::string& verb, int64_t now, bool knob);
    void long_press(int64_t now);
    void seek_tick(int64_t now);
    void seek_hold(const Event& e, int64_t now);
    void seek_start(int dir, int hb, int64_t at, int64_t now);
    bool vol_glyph_hold(int dir, int64_t now);
    void seek_follow(int64_t now);
    void seek_edge(const PlayEdge& e);
    void seek_end(bool final, int64_t now);
    int64_t seek_wake() const;
    bool pressed_item() const;
    bool touch_drag();
    bool edge_drag();
    bool edge_near();
    void key_ends_drag(const Event& e);
    void take_touch(bool np = true);
    void motion_begin(int64_t now, bool np = true);
    void motion_end(int64_t now);
    struct Shown {
        int64_t at = -1;
        Phase phase = Phase::HomeEnter;
        Over over = Over::None;
    };
    struct Held {
        Event e;
        int8_t then = -1;
        bool back = false;
    };
    static constexpr int kShown = 8;
    void note_shown(int64_t at);
    Shown shown_at(int64_t t) const;
    bool player_key(const Event& e) const;
    bool header_word(PageId id, fx x, fx y) const;
    bool home_next() const;
    void press_event(const Event& e);
    void press_up(int64_t now);
    void press_tick(int64_t now);
    void press_clear();
    bool back_target(fx x, fx y, int64_t now) const;
    bool hold_starts(const Event& e, int64_t now) const;
    bool hold_event(const Event& e, int64_t now);
    bool held_here() const;
    void held_back(int64_t now);
    void end_arrives(const Event& e, int64_t now);
    void end_action(const Event& e, bool on, int64_t now);
    bool hold_back(const Event& e) const;
    bool held_start(const Event& e) const;
    bool pan_input(const Event& e, int64_t now);
    void back_input(const Event& e, int64_t now);
    bool turning() const
    {
        return phase_ == Phase::PageExit || phase_ == Phase::PageEnter || phase_ == Phase::HomeExit ||
               phase_ == Phase::HomeEnter || np_moving();
    }
    bool np_moving() const { return phase_ == Phase::NpEnter || phase_ == Phase::NpExit; }
    bool np_behind() const
    {
        return phase_ == Phase::Np && !po_ && !storage_ && (!saver_.shown() || mv_reshown_ || mv_twin_) &&
               !lock_shown_ && !kbd_.active() && !boot_logo_shown();
    }
    bool vol_ready() const
    {
        return vol_due_ && page_settled() && !finger_ && !(phase_ == Phase::Np && var_at_ >= 0);
    }
    bool reversible() const;
    void drop_vol_due(const Event& e);
    bool drops_volume(const Event& e) const;
    bool panning() const { return phase_ == Phase::Home && pan_moving_; }
    bool home_pans() const { return pan_moving_ || pan_drag_; }
    bool pan_settling() const { return panning() && !pan_finishing_; }
    bool pan_pressed(const Event& e) const { return e.pressed() >= pan_from_ && e.pressed() < pan_until_; }
    bool continuation(const Event& e) const;
    bool motion_input(const Event& e, int64_t now);
    void stack_root(PageId id);
    uint64_t page_key(PageId id) const
    {
        return id == PageId::Album ? album_.key() : id == PageId::Artist ? artist_.key() : 0;
    }
    StackEntry stack_entry_for(PageId id, PageId src);
    uint32_t entry_index(const StackEntry& e) const;
    bool entry_found(const StackEntry& e, uint32_t& i) const;
    void reopen_entry(const StackEntry& e, uint32_t i, int64_t now);
    void stack_view();
    void hold_leave(bool push);
    void stack_push(PageId id, PageId src);
    void stack_pop();
    void stack_erase(size_t from, size_t to);
    void stack_remove(PageId id);
    void exit_stack();
    void turn_land(int64_t now);
    void np_end();
    void np_open_ahead(bool on);
    void playing_rows();
    bool np_commit_due(int64_t now) const;
    bool postpone_now() const;
    int64_t period_ms() const { return (period_ns_ + 999999) / 1000000; }
    int64_t band_spare() const;
    void lend_planes(const void* to = nullptr);
    void lend_back();
    void lend_menu();
    bool post_shown() const { return pres_ && pres_->pan_records() && int32_t(pan_seq_ - post_seq_) >= 0; }
    void np_bind_tick(int64_t now);
    bool np_ready() const;
    void np_cut();
    int64_t np_leave_gone() const;
    int64_t np_paint_at() const { return move_.t0() + mv_.np_shift; }
    NpCaught np_catch(int64_t now) const;
    void np_pose_from(const NpCaught* from);
    void np_reverse(int64_t now);
    void np_release(int64_t at);
    void np_return(int64_t now);
    void album_spot(int64_t now);
    void turn_reverse(int64_t now);
    void page_leave(PageId id, int64_t now);
    void replay(int64_t now);
    void run_event(const Event& e, int64_t now);
    void hold_locked(int64_t now);
    void hold_told(int64_t now, bool air = false);
    bool radio_held(PKey k, int64_t now);
    bool air_ends(PKey k) const { return style_on() && ov_.has(k) && air_only(k); }
    bool air_only(PKey k) const { return (k == PKey::WifiRadio || k == PKey::BtRadio) && !(sw_acts_ & kHoldAirplane); }
    void hold_word_tick(int64_t now);
    bool hold_refused(PKey k, int64_t now);
    void hold_presses(int64_t now);
    bool presses_rest(int64_t now) const;
    bool page_presses_rest(int64_t now) const;
    const char* press_busy(int64_t now) const;
    const char* page_press_busy(int64_t now) const;
    int play_state() const;
    void reset_presses();
    void reset_page_presses();
    struct PressCut {
        bool on = false;
        HeldRows rects;
        Rect band;
        LayerBuf art{0, 0};
    };
    PressCut np_press_cut(int64_t now);
    void select_edge(bool down, int64_t now);
    void run_queue_verb(const std::string& verb, uint32_t slot, int64_t now);
    void add_tracks(const std::vector<uint32_t>& tracks, bool next, int64_t now, const std::string& origin = {});
    bool deleting(uint32_t track) const;
    void drop_deleting(std::vector<uint32_t>& tracks, uint32_t* start = nullptr) const;
    std::string list_origin(const DetailPage& pg) const;
    void toggle_favorite(int64_t now);
    void heart_step(uint32_t track, Heart to, int64_t now);
    void svc_favorite(int64_t now);
    struct SvcFav;
    void svc_favorite(int64_t now, const SvcFav& fav, const std::string& title);
    void svc_fav_show(bool on);
    void svc_fav_tick();
    void transport(const Event& e, int64_t now, PrevTo to = PrevTo::ByTime);
    bool transport_core(const Event& e, int64_t now, PrevTo to = PrevTo::ByTime);
    void hub_play(int64_t now, bool knob);
    bool hub_req(PlayReq& r);
    PlayReq detail_req(const DetailPage& pg, std::vector<uint32_t> tracks, uint32_t start) const;
    void shuffle_library(int64_t now, bool open = true, bool knob = false);
    bool np_hold(const Event& e, int64_t now);
    void open_np_keys(int64_t now);
    struct NpKeysAt {
        uint32_t track = kNone, slot = 0, photo_crc = 0, lists = 0, favs = 0;
        uint64_t photo = 0;
        uint32_t speed = 0;
        bool cover = false, lyrics = false;
        std::string title, words;
        bool operator==(const NpKeysAt& o) const
        {
            return track == o.track && slot == o.slot && photo_crc == o.photo_crc && lists == o.lists &&
                   favs == o.favs && photo == o.photo && speed == o.speed && cover == o.cover && lyrics == o.lyrics &&
                   title == o.title && words == o.words;
        }
    };
    NpKeysAt np_keys_now() const;
    void np_keys_fill();
    void np_keys_tick(int64_t now, int64_t shown);
    bool np_keys_before(int64_t pressed, int row, int64_t now);
    void np_keys_heart(const std::string& verb, int64_t now);
    void np_key_verb(const std::string& verb, int64_t now);
    bool lyrics_sheet_can() const;
    void end_hold(int hb, int64_t now);
    void knob_back(int64_t now);
    enum class Adj : uint8_t { None, Balance, Eq, Field };
    void adjust_check(int64_t now);
    void open_adjust(Adj k, int64_t now);
    std::vector<AdjustHud::Col> adjust_cols(std::string& line1, std::string& line2);
    void adjust_refresh(int64_t now);
    void adjust_step(int side, int d, bool coarse, int64_t now);
    void adjust_knob(int d, int64_t now);
    void adjust_accept(int64_t now);
    void adjust_back(int64_t now);
    void adjust_sheet(int64_t now);
    void sheet_back(int64_t now);
    void adjust_close(bool revert, int64_t now);
    void adjust_event(const Event& e, int64_t now);
    void adjust_typed(int side, int64_t now);
    EqPane* adjust_eq(EqPane::ERow& r);
    int adjust_per(const EqPane::ERow* r) const;
    std::string adjust_key() const;
    bool adjust_set(EqPane* q, const EqPane::ERow& r, int from, int n, int64_t now);
    void adjust_tap(int side, int d, int64_t now);
    void adjust_slide(const Event& e, bool start, int64_t now);
    bool adjust_request(int side, KbRequest& r);
    KbRequest balance_request(int s) const;
    void adjust_tick(int64_t now);
    bool adjust_coarse() const;
    void open_clock_picker(bool date, int64_t now);
    Xform picker_xform(int64_t e) const;
    void picker_event(const Event& e, int64_t now);
    void picker_done(int64_t now);
    void picker_close();
    void picker_sheet(int64_t now);
    void picker_tick(int64_t now);
    bool picker_keys() const;
    uint32_t picker_whole(int sheet) const;
    void picker_ops(Frame& f, const Xform& turn, bool rest, int64_t now);
    void overlay_back(int64_t now);
    void overlay_drop(int64_t now);
    void poll_player(int64_t now);
    void ask_art(uint32_t track = kNone);
    void drop_art_ask();
    void first_art();
    void want_lyrics();
    void remote_held(RemoteHeld& h) const;
    void card_back();
    CardWhy card_why() const;
    bool area_only() const;
    bool fetch_area() const;
    bool area_stale() const;
    bool lists_sure() const;
    bool lists_counted() const { return shown_lists_ && shown_lists_->counted; }
    std::string pages_status() const;
    void area_exits(int64_t now);
    std::string card_status() const;
    std::string card_step() const;
    std::string card_foreign() const;
    SdNote card_note() const;
    const char* card_formats() const;
    void card_gone(int64_t now);
    void card_look(const std::string& status, int64_t now);
    void artist_gone(int64_t now);
    void lyrics_loaded();
    void lyrics_text();
    void lyrics_offset_changed();
    void lyrics_offset_seen();
    int32_t lyric_live(uint64_t id) const;
    uint64_t lyrics_id() const;
    void open_lyrics_sheet(int64_t now);
    bool np_front() const;
    static std::string find_word(const RowItem& it);
    bool find_can() const;
    bool find_stays() const;
    void find_tick(int64_t now);
    void open_find_sheet(int64_t now);
    void find_menu(int64_t now);
    void menu_turn(const RowItem& focus, int64_t now);
    std::vector<RowItem> find_rows() const;
    void find_search(int64_t now);
    void find_back(int64_t now);
    void find_accept(const RowItem& it, int64_t now);
    void open_speed_sheet(int64_t now);
    void speed_pick(int64_t now);
    void book_skip(int64_t ms, int64_t now);
    bool lyrics_sheet_ok() const;
    void lyrics_step(int d, bool coarse, int64_t now);
    void open_lyrics_keyboard(int64_t now);
    KbRequest lyrics_request() const;
    bool over_moves() const;
    void page_np(int64_t now);
    void page_np_wake()
    {
        if (over_ != Over::None)
            page_np_at_ = now_;
    }
    bool np_apart_due() const;
    void np_apart(bool open);
    bool page_apart(uint32_t v) const;
    bool page_strip_apart(uint32_t v) const;
    bool np_under() const;
    void page_np_take(const NowPlaying::PageKey& k);
    bool words_due() const;
    void words_ops(Frame& f, Rect in = kScreen, int alpha = 256) const;
    void words_moved(Rect r);
    Rect words_take();
    Rect over_page_part();
    bool np_strip_apart_due() const;
    bool strip_apart_due() const;
    void strip_seen();
    bool strip_moved() const
    {
        return np_.strip_apart() && np_behind() &&
               (np_.status_ver() != strip_shown_ver_ || np_.strip_turned(now_));
    }
    bool page_np_due() const
    {
        return over_ != Over::None && !over_locked() &&
               ((page_np_at_ >= 0 && now_ >= page_np_at_) || strip_moved() || page_np_woken());
    }
    bool page_np_woken() const;
    void page_home();
    bool page_model_owed();
    bool page_under_drawn(int64_t now) const;
    void page_model();
    bool eq_under(const EqPane& q, uint32_t gens, Rect& site, HeldRows& rows) const;
    bool page_home_due() const
    {
        return (over_ != Over::None || mv_twin_page_) && stack_.empty() && stale_seq_ != page_stale_ &&
               page_gen_ >= 8 && page_gen_ == page_screen();
    }
    bool page_handover() const { return over_ != Over::None && page_late_ && page_version() == page_ver_; }
    bool lyrics_read() const;
    bool lyrics_timed() const;
    bool lyrics_any() const;
    bool lyrics_target() const { return lyrics_form() == LyricsForm::Text; }
    LyricsStyle lyrics_style() const;
    bool lyrics_on() const;
    bool mv_up() const;
    bool mv_up_after() const;
    bool mv_returns() const { return !saver_.shown() && lyrics_form() == LyricsForm::Mv && mv_up_after(); }
    void mv_reshow(int64_t now);
    bool mv_ahead() const;
    void mv_follow(int64_t now);
    void mv_yield(int64_t now);
    void mv_end(int64_t now);
    void lyrics_open(bool other, int64_t now);
    void set_lyrics_want(bool on, int64_t now);
    void lyrics_fade(int64_t now, bool key);
    bool lyrics_follow_due() const;
    void lyrics_follow(int64_t now);
    void reverse_lyrics(int64_t now);
    struct FadeLeg {
        bool ask = false, held = false, wait = false, done = false, second = false;
        int a = 256;
    };
    struct FadeSeen {
        bool lyrics = false, second = false;
        int a = 256;
        uint32_t track = kNone;
    };
    NpCaught np_fade_catch(const FadeSeen& seen, bool lyrics, int64_t now);
    int64_t lyrics_pos(int64_t now) const;
    bool lyrics_second(int64_t now) const;
    void lyrics_at_turn(int64_t now);
    FadeLeg lyrics_leg(int64_t now);
    FadeLeg variant_leg(int64_t now);
    void land_np_fade();
    bool lyrics_toggle_key(int64_t now, bool hold);
    void undo_lyrics();
    void end_np_fade();
    void np_back(int64_t now, const NpCaught* from = nullptr);
    void backdrop_tick(int64_t now);
    bool ground_cuts(int64_t now) const { return off_ || lock_shown_ || saver_.shown() || wake_unseen(now); }
    bool ground_right(bool cover) const;
    bool ground_bare() const;
    void ground_awaited();
    bool ground_late(int64_t now) const;
    void ground_back(int64_t now);
    void ground_none();
    void ground_dark(int64_t now);
    void ground_set(std::shared_ptr<BdImage> img, int64_t now, bool cut, int64_t at);
    bool np_ahead_up() const;
    bool np_gpu_ahead() const;
    bool np_enter_ahead() const;
    bool bd_stage_on() const;
    bool bd_stage_whole() const;
    bool bd_stage_owed() const;
    bool bd_copy_owed() const;
    bool bd_copy_wait();
    void bd_key_of(const std::vector<std::string>& artists, uint64_t& want, uint32_t& crc) const;
    void bd_hand(std::shared_ptr<BdImage> img, uint64_t key, uint32_t crc, bool ok, int64_t now, const char* how);
    void bd_set(std::shared_ptr<BdImage> img, uint64_t key, uint32_t crc, bool ok, int64_t now, bool cut, int64_t at,
                const char* how);
    void bd_keep_left();
    void bd_stage_tick(int64_t now);
    void bd_ahead_tick(int64_t now);
    void bd_drop_ahead();
    bool cover_view() const;
    bool cover_room(int64_t now, const char* what, uint64_t id, long need, const Image* tile, bool yield = true,
                    bool log = true, bool fresh = true);
    struct RoomWait {
        uint64_t id = 0;
        long need = 0;
        uint32_t seq = 0;
        bool held = false, yield = false, unread = false;
    };
    bool room_wait(int64_t now, RoomWait& w, const char* what, uint64_t id, long need, bool yield, bool still,
                   const Image* tile = nullptr);
    bool room_still() const;
    void room_freed();
    long fold_ask_kb() const;
    long cover_ask_kb() const;
    void cover_drop();
    void show_cover(std::shared_ptr<BdImage> img, uint64_t id, int64_t now);
    void cover_set(std::shared_ptr<BdImage> img, uint64_t id, int64_t now, bool cut, int64_t at);
    void cover_stage_drop();
    void cover_tick(int64_t now);
    void wake_art(bool lock);
    void dark_art();
    void fold_tick(int64_t now);
    void ahead_tick(int64_t now);
    bool ahead_admit(size_t bytes);
    void np_content(LayerBuf& b, std::vector<uint8_t>& alpha, int64_t now);
    void np_home_layer(int64_t now, LayerBuf& dst, Rect band = kScreen);
    void move_start(MoveKind k, int64_t now);
    bool leave_seen() const;
    void move_leave();
    void edge_arm(int64_t now);
    bool edge_back_way(fx x) const;
    void home_press_words(int item, PageId to, int64_t now);
    void move_prepare(int item, int row, int64_t now);
#ifdef FD_GL
    void gpu_move_prep(PageId target, int item, int64_t now);
    void gpu_move_cancel(int64_t now);
#else
    void gpu_move_prep(PageId, int, int64_t) {}
    void gpu_move_cancel(int64_t) {}
#endif
    void prep_tick(int64_t budget, bool after, bool force);
    void home_rest_warm();
    void kbd_warm();
    void keys_cover();
    void over_copy_drop();
    void kbd_step();
    Keyboard* keypad();
    bool kbd_still() const { return over_ == Over::Keyboard && !over_moving_ && !over_closing_; }
    bool keys_whole() const;
    bool keys_late() const;
    bool fan_whole() const;
    uint32_t keys_version() const;
    Painted keys_content(uint32_t v, Canvas& c, int ox, int oy, int a);
    void kbd_snap(Canvas& c, int64_t now);
    void press_zoom_tick(int64_t spare);
    void press_home_tick(bool clock, int64_t t0, int64_t budget, int64_t spare);
    int pressed_row(PageId id);
    void press_start(int64_t now);
    void sheet_prepare(int item, int64_t now);
    void pull_prepare(int item, int64_t now);
    void np_prepare(int64_t now);
    void press_words(PageId from, PageId to, const std::string& text, const TextStyle& st, bool lift);
    bool item_page(int item, PageId& id) const;
    void item_open(PageId id, int64_t now);
    bool sheet_push(int item, PageId& to, uint32_t& idx) const;
    void sheet_open(PageId to, uint32_t idx, int64_t now);
    void load_list(const Playlist& pl, int64_t now);
    void open_list(const Playlist& pl, int row, int64_t now);
    bool pull_jump(int item, PageId& to) const;
    static int svc_key(const std::string& id);
    DetailPage* press_page(PageId id);
    void press_arm(PageId to, int key, bool bare);
    bool press_take(PageId to, int key);
    void press_drop(bool live);
    void prep_drop();
    bool press_held();
    int slices_of(PageId to) const;
    int again_slices() const;
    void pivrow_tick(int64_t at, bool held);
    void pivrow_render(PageId id, int left, int right);
    void headrow_render(PageId id);
    bool headrow_due(const Frame& f, int n);
    bool head_clear(const Frame& f, int i0, int i1, int h);
    Rect line_band(PageId id);
    bool row_case(PageId id, Case& c, Weight& w) const;
    pos64 page_scroll(PageId id);
    void move_swap(int64_t at);
    bool move_held(int64_t at) const;
    void press_resume();
    void move_slice(int64_t at, bool all);
    struct ArriveUp {
        bool up = true, page = true;
        int rows = 0, of = 0;
        int64_t copy = 0;
    };
    bool arrive_gates() const;
    int64_t arrive_bound() const;
    bool arrive_release(int64_t at);
    void arrive_fade(int64_t at);
    void move_stop(bool next = false);
    void move_drop_held();
    void draw_move(int64_t at, Presenter& p);
    void move_ops(Frame& f, int64_t at);
    struct ChromeLook {
        PageId id = PageId::Hub;
        bool leave = false, album = false;
        ChromePart head;
        std::vector<ChromePart> piv;
        int row_a = 0;
    };
    Chrome* chrome_look(bool leave, ChromeLook& l);
    void move_chrome_ops(Frame& f, bool leave, int& row_a);
    void move_home_ops(Frame& f);
    bool move_retargetable() const;
    void move_retarget(int64_t now);
    void leave_read(const char* where, int64_t at);
    void move_touch_down(const Event& e);
    static bool np_move(MoveKind k) { return k == MoveKind::T7 || k == MoveKind::T8; }
    bool np_slice(int64_t at, bool all);
    void np_paint_slices(int n);
    void np_band(int y0, int y1);
    void band_begin(int kind);
    bool band_end();
    void np_glyph_tick();
    LayerRef np_buf_ref(int i);
    void np_ahead();
    void np_home_ahead();
    void np_page_ahead();
    void turn_sub_bands(int64_t at);
    void home_sub_lines(const std::vector<Rec>& recs, std::vector<size_t>& out);
    bool home_sub_strip(int64_t at);
    void home_subs_rest();
    void album_art_rest();
    void np_tick();
    void np_strips_render(bool status);
    void np_ring_render();
    void page_bands(PageId id, std::vector<Rect>& r, std::vector<Part>& p);
    struct NpCuts;
    struct PgCuts;
    template <class S> void cut_take(S& cs, std::vector<InkRec>& rs);
    template <class S> static void cut_build(const S& cs, std::vector<InkRec>& rs, std::vector<Rect>& cuts);
    template <class S> void cut_parts(S& cs, Rect band);
    template <class S> bool cut_strips(S& cs, const std::vector<InkRec>& rs, const std::vector<Rect>& cuts, Rect band);
    bool cut_strips(PgCuts& cs, const std::vector<InkRec>& rs, const std::vector<Rect>& cuts, Rect band);
    template <class S> void cut_owe(S& cs, Rect c, bool t8);
    template <class S> void cuts_back(S& cs);
    template <class S> void cuts_restore(S& cs);
    template <class S> void cut_land_cols(S& cs, uint32_t was, int y0, int y1);
    template <class S> void strips_land(const S& cs);
    void np_part_srcs(bool t8, Rect band = kScreen);
    void np_cut_draw(Canvas& cv, Rect c, bool t8, int64_t at);
    void np_cuts_restore();
    void np_land_cols(bool t8, uint32_t was, int y0, int y1);
    void np_leave_table();
    Xform np_role_xf(Xform xf, InkRole r) const;
    struct PgInk;
    PgCuts pg_cuts();
    LayerBuf& pg_buf() { return kPageOwn ? pg_ : layer_[0]; }
    bool pg_live() const { return kPageOwn ? pg_on_ : mv_.np_pg; }
    bool pg_moves() const { return mv_.np_pg && (!kPageOwn || phase_ == Phase::NpExit); }
    bool pg_nav(PageId id, NavBar::Look& l) const;
    bool pg_nav_due(PageId id) const;
    void pg_fit();
    void pg_start(PageId id);
    void pg_missed(Rect r);
    void pg_wrote(LayerBuf& b, Rect r);
    void pg_paint(Rect r, int64_t at);
    bool pg_thumb_due() const;
    Rect pg_thumb(int64_t at);
    bool pg_lag() const;
    void pg_rest(PageId id);
    void pg_ready();
    void pg_owe(Rect r)
    {
        if (pg_on_)
            pg_owed_ = pg_owed_.unite(r);
    }
    bool pg_cuts_due() const;
    bool pg_close();
    void pg_free();
    const DamageLog* move_log(uint16_t id) const;
    uint32_t pg_named() const;
    int pg_pack_rows(uint32_t& v) const;
    void page_copy_paint(LayerBuf& b, PageId id, Rect rect, int64_t at);
    void page_draw(PageId id, Canvas& c, Rect rect, int64_t at);
    void page_cols(Rect rect, uint32_t was);
    bool pg_scan(PgInk& k);
    int64_t pg_cost() const;
    bool pg_room();
    void pg_tally();
    void pg_list(Rect band);
    void pg_land();
    void pg_fill();
    void pg_whole(Rect band = {});
    void pg_strip_inks(std::vector<StripInk>& out);
    bool pg_cut_due(size_t k) const;
    bool pg_cut_fits();
    void pg_cut(size_t k);
    void pg_ahead();
    void pg_ground(Frame& f, uint16_t id, Rect src, int a, const Xform& in);
    void pg_ops(Frame& f, int64_t at, const Xform& in, uint16_t& id);
    void pg_said(bool end);
    void pg_drop();
    void pg_note(PageId id);
    bool pg_moved(PageId id);
    void pg_again(size_t k);
    bool pg_lit() const;
    int64_t frame_spent() const;
    void np_home_render(Rect band);
    Rect home_sub_row(const Rec& r, const Item& it);
    int64_t np_out_area(int64_t at) const;
    Xform np_cam(Part p, int d, int64_t at) const;
    Xform np_under_xf(int64_t at) const;
    bool np_ops(Frame& f, int64_t at);
    void np_touch_down(const Event& e);
    void move_touch(Event& e);
#ifdef FD_GL
    LayerBuf& move_buf(int i) { return i ? content_ : mv_.np ? layer_[0] : leave_twin_; }
#else
    LayerBuf& move_buf(int i) { return i ? content_ : layer_[0]; }
#endif
    uint16_t pane_id(bool arrive) const;
    bool page_gradient(PageId id) const;
    Scheme over_scheme() const;
    Chrome* chrome_of(PageId id);
    static constexpr bool album_on(PageId id) { return id == PageId::Album || id == PageId::SvcAlbum; }
    AlbumBody& album_body(PageId id)
    {
        if (id == PageId::SvcAlbum)
            return svc_album_;
        return album_;
    }
    const AlbumBody& album_body(PageId id) const { return const_cast<App*>(this)->album_body(id); }
    AlbumBody& album_body() { return album_body(top()); }
    const AlbumBody& album_body() const { return album_body(top()); }
    static bool album_header(PageId id)
    {
        return id == PageId::Album || id == PageId::SvcAlbum || id == PageId::AlbumCol;
    }
    const char* header_word(PageId id);
    const char* album_word(PageId id) const;
    TextStyle header_style(PageId id) const;
    fx header_alpha(PageId id) const;
    void header_rest(PageId id, fx& x, fx& y);
    enum class Wrote : uint8_t { Page, Pane, Np, Same };
    void move_render(PageId id, LayerBuf& b, Rect band, bool& owed, bool whole, bool bare = true, bool glyphs = false,
                     Wrote how = Wrote::Page);
    uint32_t& buf_gen(LayerBuf& b);
    void content_wrote(Wrote how, Rect band = {}, bool whole = false);
    struct BareCells {
        PageId id = PageId::Hub;
        uint32_t gen = 0;
        bool on = false;
        ArtCells at;
    } bare_cells_;
    std::vector<Rect> arrive_put_;
    void bare_note(PageId id, Rect band, uint32_t was);
    CoverTile cell_cover(PageId id, const ArtCell& c, uint32_t& gen);
    bool arrive_shows(int64_t at) const { return move_.at(Part::Content, Prop::A, at) > 0; }
    bool arrive_covers(bool started);
    void arrive_glyphs();
    void arrive_touch(int64_t at);
    void arrive_head();
    uint32_t& buf_ground(LayerBuf& b);
    const StackEntry* np_served() const;
    bool np_over_page() const;
    void np_under_warm();
    uint32_t buf_key(LayerBuf& b, const uint8_t* mask);
    Canvas np_canvas();
    void move_table(LayerBuf& b, uint32_t was, Rect band);
    void move_tables();
    void move_map_ahead(int64_t at);
    void table_room();
    void movecheck_lines();
    void chrome_warm(PageId id);
    int home_word(const char* word) const;
    static WordPath rest_path(fx x) { return WordPath{x, kOne, x, kOne, true}; }
    uint64_t word_seen_ = 0;
    struct MorphSide {
        enum class Kind : uint8_t { Pivot, Header, Row };
        std::string text;
        TextStyle st;
        fx x = 0, y = 0, s = kOne, look = kOne, cut = fx_int(kPortraitW);
        int pivot = -1, row = -1;
        Kind kind = Kind::Header;
    };
    MorphSide hold_side_;
    bool hold_side_on_ = false, hold_next_ = false;
    bool morph_side(PageId id, bool pivot, MorphSide& s);
    bool leave_side(PageId id, bool pivot, MorphSide& s);
    bool row_side(PageId id, const StackEntry& e, MorphSide& s);
    bool morph_pair(PageId from, PageId to, bool push, MorphSide& a, MorphSide& b, WordPath& path,
                    const StackEntry* row = nullptr);
    bool row_word(PageId id, int row, std::string& text, TextStyle& st, fx& x, fx& base, fx& look, int* cut = nullptr);
    void hide_row_word(PageId id, int row);
    ListView* list_view(PageId id);
    ListView* rest_list(PageId id);
    EqPane* rest_pane(PageId id);
    UsbDacPage* rest_usb(PageId id);
    BtPage* rest_bt(PageId id);
    template <class F> bool with_row_page(PageId id, F&& f)
    {
        switch (id) {
        case PageId::Eq:
            f(eq_.eq_pane());
            return true;
        case PageId::Led:
            f(led_page_);
            return true;
        case PageId::Web:
            f(web_page_);
            return true;
        case PageId::Stats:
            f(stats_page_);
            return true;
        case PageId::Sync:
            f(sync_page_);
            return true;
        case PageId::FirstStart:
            f(first_page_);
            return true;
        case PageId::UsbDac:
            if (usb_dac_page_.pivot() == UsbDacPage::Eq)
                f(usb_dac_page_.eq_pane());
            else if (usb_dac_page_.pivot() == UsbDacPage::Settings)
                f(usb_dac_page_);
            else
                return false;
            return true;
        case PageId::Bt:
            if (bt_page_.pivot() == BtPage::Settings)
                f(bt_page_);
            else if (bt_page_.pivot() == BtPage::Eq)
                f(bt_page_.eq_pane());
            else
                return false;
            return true;
        default:
            return false;
        }
    }
    int list_top(PageId id, int y0);
    bool grid_page(PageId id);
    void band_rows();
    void band_tail();
    void leave_tail();
    bool row_tail(PageId id, LayerBuf& b, int top, int hb, int need);
    int tail_need(const PageMove& v, int hb, int anchor, fx s0, fx oy) const;
    void move_words(int64_t at);
    bool words_ready() const;
    void row_word_warm(PageId id, int row);
    int word_find(const std::string& text, const TextStyle& st, const WordPath& path = {}) const;
    int word_want(const std::string& text, const TextStyle& st, uint32_t move, bool resident,
                  const WordPath& path = {});
    void words_rest(int64_t now);
    bool page_words_due(int64_t now) const;
    void page_words();
    void words_say(int64_t at);
    void page_word_keep(int i);
    bool word_room_due() const;
    void word_room_rest();
    void words_tick();
    void words_free(uint32_t move);
    bool rest_finds(int item, const TextStyle& zs, int& a, int& b) const;
    bool rest_missing() const;
    bool rest_want(const char* name, const TextStyle& st);
    void home_rest_all();
    void rest_prune();
    bool rest_failed() const;
    TextStyle home_zoom_style() const;
    void track_text(std::string& artist, std::string& title) const;
    void full_redraw(const char* site);
    void page_redraw(const char* site);
    void scheme_switch(Scheme s);
    void photos_again();
    void np_slots_step(int64_t now);
    void snapshot_page(int64_t now, bool hide_focus, bool covered, bool chrome = true);
    void snapshot_lift_end(int64_t now);
    void snapshot_state(int64_t now);
    void render_snapshot(const Surface& dst, int64_t now, bool hide_focus, bool covered, bool chrome,
                         bool under = false, Rect band = kScreen);
    void render_snapshot(Canvas& c, int64_t now, bool hide_focus, bool covered, bool chrome, bool under, bool pure);
    void render_ended(PageId id, Canvas& c, int64_t now, bool hide_focus, bool covered);
    static constexpr bool over_card(Over k) { return k == Over::Sheet || k == Over::Dialog || k == Over::Guard; }
    static constexpr bool over_stands(Over k)
    {
        return over_card(k) || k == Over::Volume || k == Over::Adjust || k == Over::Keyboard;
    }
    static constexpr int kRowFades = JumpGrid::kDecos;
    static constexpr uint16_t row_fade_op(int i) { return (uint16_t)(kOverDeco + i); }
    bool row_fades() const { return row_fade_.seq && row_fade_.seq == over_seq_ && over_card(over_); }
    uint64_t row_fade_place(int& view);
    void row_fade_rows(Over k, int64_t now);
    void row_fade_begin(fx from, int64_t now);
    fx row_fade_level(int64_t now) const;
    void row_fade_hold(int64_t now);
    void row_fade_grab(Presenter& p);
    void row_fade_end();
    void row_fade_draw(Frame& f, int64_t now);
    void page_state(int64_t now, bool hide_focus, bool covered, bool chrome = true)
    {
        page_site(now, hide_focus, covered, chrome, false, kScreen);
    }
    void page_count(int64_t now, bool hide_focus, bool covered, bool chrome = true, Rect site = kScreen)
    {
        page_site(now, hide_focus, covered, chrome, true, site);
    }
    void page_site(int64_t now, bool hide_focus, bool covered, bool chrome, bool count, Rect site);
    void page_form(bool hide_focus, bool covered, bool chrome, bool count, Rect site);
    Rect lift_rect();
    uint32_t page_screen() const;
    bool page_whole(uint32_t v) const;
    uint32_t page_version() const;
    uint32_t page_quad_ver();
    Painted page_content(uint32_t v, Canvas& c, int ox, int oy, int a);
    struct DrawMarks;
    struct LeaveOwe {
        Rect r;
        int64_t at = 0;
    };
    bool leave_here() const;
    bool leave_screen() const;
    bool leave_rest() const;
    bool leave_on_screen() const;
    bool leave_kept() const;
    bool leave_paint_due() const;
    bool leave_split() const { return leave_here() && !stack_.empty() && block_page(top()); }
    uint32_t leave_ver() const { return leave_split() ? leave_page_gen_ : layer0_gen_; }
    LayerBuf& leave_buf();
    void leave_keep_l0();
    void leave_page_free();
    bool leave_pivoting();
    void press_lat(int64_t now);
    void leave_drop();
    void leave_restart();
    uint64_t leave_key(int64_t at);
    void leave_owe(Rect d, int64_t at, bool apart = false);
    bool leave_paint(Rect r, int64_t at, bool keyed = true);
    void leave_items(bool whole, bool capped);
    void leave_tick(int64_t now);
    LayerRef leave_layer();
    void leave_cols_tick(bool still);
    bool leave_take();
    void leave_whole(int64_t at);
    void leave_freeze(int64_t now);
    void page_mark(PageId id, DrawMark& m, bool set);
    void begin_overlay(Over k, int64_t now);
    Rect pivot_letters() const;
    Toast::Place toast_place(int64_t now) const;
    bool hold_toast_up(int64_t now) const;
    void lift_opener(int64_t now);
    bool lift_shown(const ListView*& l);
    bool lift_away() const { return lift_ && std::max(lift_->pos(), lift_->target()) > lift_->rests(); }
    bool lift_homes() const { return lift_home_ && over_closing_; }
    void lift_leave(int64_t now);
    void lift_looks(std::vector<uint64_t>& out);
    Rect lift_row(int i);
    bool lift_fresh();
    bool list_home(int64_t now);
    bool over_motion() const { return bar_kind() && over_moving_; }
    bool confirm_dialog() const;
    void motion_reverse(int64_t now);
    bool overlay_settle(int64_t now);
    void overlay_land(int64_t now);
    bool row_reopen(int64_t now);
    void draw_overlay(int64_t now, Presenter& p);
    void overlay_layer(int64_t now);
    Rect over_render(LayerBuf& b, int64_t now);
    int overlay_dur() const;
    SheetLook sheet_look(int64_t e) const;
    void sheet_swapped(int64_t now);
    struct JumpLook {
        fx page = kOne, alpha = kOne;
        int dy = 0;
    };
    int jump_lead() const { return (int)((period_ns_ + 500000) / 1000000); }
    JumpLook jump_look(int64_t e) const;
    PanelLook kb_look(int64_t e) const;
    void overlay_ops(Frame& f, int64_t now, int64_t e, bool toast, bool& done);
    bool kbd_owed(int64_t now) const
    {
        return over_ == Over::Keyboard && (kbd_.fan_moving(now) || kbd_.fan_look(now).on != kbd_fan_ ||
                                           kbd_.fan_owed() || kbd_.fan_behind() ||
                                           ((!kbd_fan_ || kbd_.forms_up(now)) && keys_version() != keys_named_));
    }
    void pull_ops(Frame& f, PullDown& pd, int64_t now, Rect lit = {});
    void pull_lit_draw(Rect at, int64_t now);
    void pull_lit_ahead(int64_t now);
    bool pull_lit_take(Rect at, int64_t now);
    Painted pull_lit_content(uint32_t v, Canvas& c, int ox, int oy, int a);
    void over_tail_ops(Frame& f, bool toast, int64_t now);
    bool over_show(Presenter& p, int64_t now, Rect clip = kScreen);
    std::string kb_key(const KbRequest& r, bool toast, fx bottom) const;
    KbRequest search_request() const;
    std::string search_open_word() const;
    void jump_prepare(int64_t now);
    void jump_decos(JumpGrid& g, int64_t now, bool warm);
    struct JumpContentKey {
        std::bitset<kSectionCount> has;
        bool search = false;
        fx bottom = 0, ppu = 0;
        uint32_t scheme = 0;
        bool operator==(const JumpContentKey& o) const
        {
            return has == o.has && search == o.search && bottom == o.bottom && ppu == o.ppu && scheme == o.scheme;
        }
    };
    struct JumpPartsAt {
        uint32_t ver = 0;
        int n = 0;
        int items[JumpGrid::kDecos] = {};
    };
    bool still(int64_t now) const;
    void copies_scan();
    void copies_give();
    void copies_rest(int64_t now);
    void jump_rest(int64_t now);
    void jump_warm(bool again);
    void jump_ahead(bool on);
    void jump_coming(int64_t now);
    int64_t jump_wake() const;
    bool jump_opens();
    void jump_shown();
    JumpContentKey jump_key_of(const JumpGrid& g) const;
    JumpContentKey jump_key_of(const bool* avail, bool search) const;
    void jump_take(const JumpGrid& g);
    void jump_release();
    bool jump_extent(uint16_t id, PaintedExt& e) const;
    Painted jump_content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a);
#if FD_DEVCTL || !defined(FD_ALSA)
    void ink_check(const char* of, const Canvas& c, Rect band, int ox, int oy, const Rect* rects, int n) const;
#endif
#ifndef FD_ALSA
    void jump_ink_whole();
    void list_ink_whole();
    uint32_t jink_checked_ = 0;
    uint64_t list_checked_ = 0;
#endif
    bool grid_whole(uint32_t v) const;
    bool jump_trails() const;
    Rect jump_damage() const;
    void kbd_touch(int64_t now);
    void kbd_long(int64_t now);
    bool touch_keyboard(KbRequest& r, std::string& word);
    void kbd_prepare(KbRequest r, const std::string& word, int64_t now);
    void kbd_ahead(int64_t now);
    void pull_layer_prep(int64_t now);
    bool prep_take(Over kind, const std::string& key);
    void vol_ops(int64_t now, Presenter& p);
    void adjust_ops(int64_t now, Presenter& p);
    void overlay_event(const Event& e, int64_t now);
    void vol_touch(const Event& e, int64_t now);
    bool mini_close_hit(const Event& e) const;
    void host_drop(int64_t now);
    void mini_caption(Canvas& c);
    bool vol_drop(const Event& e);
    void vol_close(int64_t now);
    void vol_seek();
    bool pull_event(const Event& e, int64_t now);
    void pulldown_event(const Event& e, int64_t now);
    void pull_close(int64_t now);
    void pull_dismiss();
    void drop_pulldown(int64_t land = -1);
    void pulldown_act(int item, int64_t now);
    void pull_hold(int place, int64_t now);
    void pull_radio(int item, int64_t now);
    void pull_back(int64_t now);
    void pull_edit_warm();
    void pull_edit_end(int64_t now);
    void pull_edit_set(const PullTiles& t, int64_t now);
    void pull_edit_act(int item, int64_t now);
    void pd_page(PageId id, int64_t now);
    PageId jump_mode() const;
    bool jump_blocked(PageId to) const;
    void open_bt_page(int64_t now);
    void open_settings_page(int64_t now);
    void open_search_page(int64_t now);
    void open_wifi_page(int64_t now);
    void bar_transport(Ev k, int64_t now);
    fx nav_bottom() const { return nav_on() ? NavBar::top() : canvas_h(); }
    bool nav_here() const { return nav_on() && !stack_.empty() && top() != PageId::Np; }
    fx surface_bottom() const { return nav_here() ? NavBar::top() : canvas_h(); }
    bool bar_kind() const
    {
        return over_ == Over::Sheet || over_ == Over::Dialog || over_ == Over::Jump || over_ == Over::Keyboard;
    }
    bool bar_here() const { return bar_kind() ? over_nav_ : nav_here(); }
    bool bar_over() const { return bar_kind() && over_nav_; }
    bool bar_under() const { return bar_kind() && over_room_; }
    void nav_layout();
    unsigned nav_set_of(bool home, PageId id) const;
    unsigned nav_page_set() const;
    unsigned nav_next_set() const;
    const char* nav_custom() const;
    void nav_alpha(int64_t now, fx a[NavBar::kSlots]) const;
    bool nav_due(int64_t now) const;
    bool np_strip_due(int64_t now) const;
    bool nav_up(int64_t now) const;
    bool look_due(int64_t now) const;
    bool nav_moving(int64_t now) const;
    bool np_in_motion(int64_t now) const;
    void nav_settle(int64_t now);
    NavBar::Look nav_glyphs(int64_t now, int y);
    void nav_paint(Canvas& c, PageId id, const NavBar::Look& l, int oy);
    void nav_note(uint16_t layer, int64_t at, bool land = false);
    void nav_ops(Frame& f, uint16_t layer, int64_t at);
    void nav_atlas(const char* custom);
    void nav_glyph_ops(Frame& f, const NavBar::Look& l, int a256, bool rings);
    void nav_cells(Canvas& c, int ox, int oy, int a);
    void nav_warm(int64_t now);
    int nav_parts(uint32_t v, Rect* out, int cap) const;
    void nav_damage(Frame& f, uint32_t nv) const;
    void nav_post(uint32_t v);
    void post_owe(const DamageList& l, uint32_t nv, int64_t now);
    void nav_gone()
    {
        nav_shown_ = false;
        nav_band_shown_ = 0;
    }
    Rect nav_slot_box(int slot, const NavBar::Look& l);
    void np_leave_nav(PageId id, const NavBar::Look& l);
    void nav_rest_look(NavBar::Look& l, PageId id) const;
    void np_t8_nav();
    void draw_nav(Canvas& c, int64_t now);
    Rect nav_tail(Presenter& p, Rect d, int64_t now, bool was);
    void draw_strip(Canvas& c, int64_t now);
    bool strip_ops(Frame& f, int64_t now);
    bool np_tail(Frame& f, int64_t now, bool toast);
    void strip_shown(int64_t now);
    bool strip_hit(const Event& e, int64_t now) const;
    NavBar::Look strip_look(int64_t now);
    bool bar_event(const Event& e, int64_t now);
    bool bar_touch(const Event& e, int64_t now, int& act);
    void bar_act(int slot, int64_t now);
    void pd_np(int64_t now);
    void go_np(int64_t now);
    bool toast_event(const Event& e, int64_t now);
    bool back_box(fx x, fx y) const;
    bool np_track() const;
    bool np_target() const;
    void leave_home(PageId id, int64_t now, bool word = false);
    PullDown::Info pulldown_info(int64_t now, const PullDown::Info* stood = nullptr) const;
    bool pull_song() const;
    bool pull_hearts() const;
    bool pull_lit(PullFn f) const;
    void pull_tiles_warm();
    void accept_menu(int64_t now, bool knob);
    bool menu_moving(int64_t now) const
    {
        return ((over_ == Over::Sheet || over_ == Over::Dialog) && (menu_.animating(now) || menu_.gliding())) ||
               (over_ == Over::Jump && (jump_.animating(now) || jump_.moving()));
    }
    bool menu_dragging() const
    {
        return ((over_ == Over::Sheet || over_ == Over::Dialog) && menu_.dragging()) ||
               (over_ == Over::Jump && jump_.dragging());
    }
    bool np_pulls() const { return np_zooming(now_) || np_in_motion(now_) || np_.line_due(); }
    bool over_thumb_fading(int64_t now) const
    {
        return ((over_ == Over::Sheet || over_ == Over::Dialog || over_ == Over::Guard) &&
                menu_.thumb_fade().fading(now)) ||
               (over_ == Over::Jump && jump_.thumb_fade().fading(now));
    }
    bool usb_due() const { return usb_pending_ && !(usb_auto_ && first_waits()); }
    bool slot_free() const { return over_ == Over::None || (over_ == Over::Keyboard && !over_moving_); }
    bool style_draws() const
    {
        if constexpr (board::kStyleUi)
            return style_on() && (over_ == Over::None ? kbd_.active() && style_kb(kbd_.request().target)
                                                      : (over_ == Over::Sheet || over_ == Over::Dialog ||
                                                         over_ == Over::Keyboard) &&
                                                            style_seq_ == over_seq_);
        else
            return false;
    }
    bool style_view_up() const
    {
        if constexpr (board::kStyleUi)
            return style_on() && (style_.viewing() || style_.asking());
        else
            return false;
    }
    bool style_sheet() const { return style_draws() && over_ == Over::Sheet; }
    bool over_locked() const { return lock_shown_ && over_ != Over::None && style_draws(); }
    bool style_shuts() const
    {
        if constexpr (board::kStyleUi)
            return over_ != Over::None && style_shut_seq_ == over_seq_ && style_on() && style_.pull_up();
        else
            return false;
    }
    bool style_rail_out(int64_t now);
    bool zune_view() const { return (over_ != Over::None || kbd_.active()) && !style_draws() && !style_shuts(); }
    bool zune_over() const { return zune_view() || (lock_shown_ && !style_on()); }
    bool style_parts_shown() const
    {
        return !off_ && !zune_over() && (!boot_logo_shown() || style_shuts());
    }
    void keyboard_act(Keyboard::Act a, int64_t now);
    void wifi_act(WifiPage::Act a, int64_t now);
    void open_wifi_info(int64_t now);
    void open_wifi_sheet(int64_t now);
    void open_wifi_security(int64_t now);
    void close_keyboard(int64_t now);
    void resume_keyboard();
    bool keyboard_pad(const Event& e, int64_t now);
    bool pad_event(Event& e, int64_t now);
    bool pad_page(const Event& e, int64_t now);
    void pad_add(int64_t now);
    void pad_seek(int dir, int64_t step, bool cont);
    bool peek_hit(const Event& e) const;
    bool menu_peek_hit(const Event& e) const;
    void menu_peek_box(fx& x0, fx& y0, fx& x1, fx& y1) const;
    int home_hit(const Event& e) const;
    Rect item_rect(const Item& it, int x64, int base) const;
    void item_measure(Item& it);
    int item_sub_drop(const Item& it) const;
    bool page_settled() const { return !run_on() && page_rests(); }
    bool page_rests() const
    {
        if constexpr (board::kStyleUi)
            if (style_on())
                return phase_ == Phase::Home && !pan_moving_ && style_.settled(now_);
        return (phase_ == Phase::Home && !pan_moving_) || phase_ == Phase::Page || phase_ == Phase::Np;
    }
    void qp_dirty();
    void qp_pages_dirty();
    void qp_landed(const TileCache::LandedList& landed);
    void qp_lands_apply();
    bool in_stack(PageId id) const
    {
        return std::any_of(stack_.begin(), stack_.end(), [id](const StackEntry& s) { return s.id == id; });
    }
    bool status_shown() const { return phase_ == Phase::Np; }
    void status_refresh(int64_t now);
    void ensure_sprites(int64_t now);
    void render_menu_layer(int64_t now, int watermark_a, int64_t press_at)
    {
        render_menu_layer(now, watermark_a, press_at, now);
    }
    void render_menu_layer(int64_t now, int watermark_a, int64_t press_at, int64_t look);
    void menu_layer_done(std::vector<Rec> recs, int watermark_a, int64_t press_at);
    const char* menu_refusal() const;
    bool menu_hold_still() const;
    bool menu_hold_due() const;
    int64_t menu_look_at(int64_t now) const;
    void menu_hold_render(int64_t now, int64_t look);
    void menu_level_rects();
    bool menu_hold_fresh(int64_t now, int64_t look);
    bool menu_held(int64_t now, int watermark_a) { return menu_held(now, watermark_a, now); }
    bool menu_held(int64_t now, int watermark_a, int64_t look);
    void draw_home_ring(Canvas& c, int a, fx lit, int ox, int oy);
    void draw_home_ring_part(Canvas& c, uint16_t id, int a, int ox, int oy);
    void draw_home_peek(Canvas& c, int64_t now, int pa, int ox, int oy);
    bool draw_home_mark(Canvas& c, int x64, int base, int a);
    bool draw_home_item(Canvas& c, size_t i, int part, int x64, int base, int a);
    bool item_part(Canvas* c, AlphaRows* o, const Item& it, int part, int x64, int base, int a);
    struct HomeMask {
        std::vector<uint8_t> m;
        Rect er;
        int x = 0, y = 0, w = 0, h = 0, px = 0, track64 = 0;
        Weight weight = Weight::Regular;
        uint32_t ver = 0, gen = 0, miss_ver = 0, miss_landed = 0;
        bool ok = false, missed = false;
    };
    bool home_mask_fill(HomeMask& m, const Item& it, int k, uint32_t v, Rect er, int frac);
    bool home_mask_draw(Canvas& c, const Item& it, int k, uint32_t v, Rect er, int frac, int ox, int oy, int a);
    bool home_mask_kept(const HomeMask& m, int k, uint32_t v, Rect er) const;
    bool home_mask_waits(const HomeMask& m, uint32_t v) const;
    void home_mask_prefill();
    bool draw_home_glow(Canvas& c, PressGlow& g, size_t i, int x64, int base, Rect r, int a);
    fx peek_alpha(int64_t now) const;
    void knob_focus(int64_t now, bool on);
    fx ring_level() const;
    int ring_alpha(int64_t now) const;
    bool render_front(Canvas& c, int64_t now, bool hide_focus, bool presses = true);
    void draw_pan(int64_t now, Presenter& p);
    void pan_frame(int64_t now, fx t, const Surface& dst);
    void pan_frame_project(int64_t now, fx t, const Surface& dst, LayerBuf& l0);
    struct HomeSrc : FrameSources {
        App* app = nullptr;
        bool layer(uint16_t id, LayerRef& r) const override;
        bool rects(uint16_t id, const Rect*& out, int& n) const override;
        bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& out) const override;
        int damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const override;
        bool extent(uint16_t id, PaintedExt& e) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
        bool covers(uint16_t id) const override;
        Painted cover(uint16_t id, uint32_t v, uint8_t* rows, int stride, Rect clip, int ox, int oy) const override;
    };
    struct QpWin {
        int base = 0, dir = 0, turn = 0;
    };
    bool qp_t8() const;
    int qp_view_top() const;
    int qp_pages() const;
    int qp_page_rows(int p) const;
    int qp_split() const;
    int qp_page_of(uint16_t id) const;
    uint64_t qp_base() const;
    uint32_t qp_page_ver(int p) const;
    uint32_t qp_page_live(int p) const;
    uint32_t qp_view_ver() const;
    bool qp_noting() const;
    void qp_note();
    void qp_note_end();
    const char* qp_pages_owed() const;
    int qp_pages_ticks() const;
    static constexpr uint16_t qp_page_id(int p) { return (uint16_t)(kQpPage0 + p % kQpPageIds); }
    void pan_pages_drop();
    void pan_press_warm(bool on);
    uint32_t qp_stand(int p, uint16_t id, uint32_t cur) const;
    void qp_paint_note(int p, uint32_t ver);
    int qp_art_match(int p, uint32_t ver) const;
    int qp_page_wants(uint16_t* ids, int cap) const;
    void qp_redo_sync();
    static constexpr uint8_t kQpLate = 4;
    void qp_page_owe(int p);
    void qp_page_late(int p);
    bool qp_page_due(int p);
    void qp_page_redo(int p);
    void qp_page_tick();
    bool page_front() const;
    bool page_spare() const;
    bool spare_moves() const;
    uint64_t qp_ahead_key() const;
    bool qp_ahead_due() const;
    void qp_ahead_tick();
    void qp_span(int top, int& first, int& last) const;
    void qp_window();
    int qp_front_pages(int* pages, uint32_t* vers, uint32_t* stands, bool* waits = nullptr, bool art = false) const;
    struct AppSrc : FrameSources {
        const App& app;
        const FrameSources& ops;
        AppSrc(const App& a, const FrameSources& o) : app(a), ops(o) {}
        const FrameSources* of(uint16_t id) const;
        const FrameSources& route(uint16_t id) const
        {
            const FrameSources* s = of(id);
            return s ? *s : ops;
        }
        bool layer(uint16_t id, LayerRef& r) const override;
        bool strip(uint16_t id, int row, uint32_t& rgb, int& a) const override;
        bool rects(uint16_t id, const Rect*& out, int& n) const override;
        bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const override;
        int damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const override;
        bool damage_base(uint16_t id, Rect& r, uint32_t& v) const override;
        bool extent(uint16_t id, PaintedExt& e) const override;
        bool extent_at(uint16_t id, uint32_t v, PaintedExt& e) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
        bool covers(uint16_t id) const override;
        Painted cover(uint16_t id, uint32_t v, uint8_t* rows, int stride, Rect clip, int ox, int oy) const override;
        void kept(uint16_t id, uint32_t v) const override;
        bool paint(const Op& o, Canvas& c) const override { return route(o.layer).paint(o, c); }
        bool retained(const Op& o, RetainedOps& out) const override { return route(o.layer).retained(o, out); }
    };
    struct HudHooks : FrameHooks {
        App& a;
        bool adjust;
        HudHooks(App& app, bool adj) : a(app), adjust(adj) {}
        void after(Presenter& p, int64_t& budget) override;
        void posted(uint32_t seq) override;
    };
    struct PanHooks : FrameHooks {
        App& a;
        explicit PanHooks(App& app) : a(app) {}
        void after(Presenter& p, int64_t& budget) override;
        bool fills() const override { return a.pan_menu_owed(); }
        void fill(int64_t&) override { a.pan_menu_fill(); }
        void posted(uint32_t seq) override
        {
            if (kMvOver && a.mv_moves())
                a.strips_posted(seq);
        }
    };
    fd::Shown show(Frame& f, const FrameSources& ops, Presenter& p, int64_t now, FrameHooks& h, ShowOpts o = {});
    void home_ops(Frame& f, int64_t now, const std::vector<Rec>& recs, int pa, int ra);
    void item_versions();
    void item_bump(int rank, int part);
    int item_rank(size_t i) const;
    const Item* item_of_rank(int rank) const;
    uint32_t rank_ver(int rank, int part) const;
    uint32_t item_ver(size_t i, int part) const;
    uint16_t item_layer(size_t i, int part) const;
    void home_scratch(int64_t now);
    const char* home_held(const std::vector<Rec>& recs, Rect* rs, int& n, int cap);
    bool home_snap(Canvas& c, int64_t now, const std::vector<Rec>& recs);
    void tail_ops(Frame& f, int64_t now);
    bool front_menu_op(Op& o) const;
    void front_ops(Frame& f);
    void front_build(Frame& f, int64_t at, uint32_t ground, bool hide_focus, bool presses, bool screen);
    uint64_t front_sig_rest(int64_t now);
    uint32_t front_menu_ver() const;
    uint64_t front_sig(int64_t now);
    bool front_pressed(int64_t now) const;
    bool front_screen() const;
    const char* front_snap_term(int64_t now);
    void front_stamp(int64_t now, int64_t at);
    void front_marks(int64_t now);
    bool front_rests(const Frame& f, int64_t now);
    void tile_glow_tick(int64_t now);
    void tile_glow_prewarm(int64_t now);
    bool tile_glow_rest_shape(int& item, GlowRec& g, std::vector<Rect>& holes) const;
    void front_snapped(int64_t at, const char* why, bool pixels);
    void pan_prep(int64_t now, fx t);
    int pan_half_frames(int64_t now) const;
    void half_bands(int top, int least, int most);
    void half_ahead(int top, int first, int last);
    bool pan_fills(int64_t now);
    void pan_half(int64_t now);
    void half_step(bool due, int frames, bool all = false);
    bool peek_glides() const;
    bool peek_right() const;
    Rect peek_box() const;
    void peek_moves();
    void peek_follow(int64_t now);
    int peek_ops(Op* out, int a);
    bool draw_peek_live(Canvas& c, int a);
    void half_op(Op& o, const Projection& pq, Sample s) const;
    bool menu_view(int level) const;
    bool qp1_held() const;
    void pan_head(Frame& f);
    void pan_ops(Frame& f, int64_t now, fx t);
    bool pan_lined() const { return pan_lines_ && (pan_moving_ || pan_drag_); }
    bool pan_lines_may() const;
    bool pan_lines_pick(bool held, int64_t now);
    void pan_lines_end();
    int pan_lines_level(int level, fx t);
    void pan_line_ops(Frame& f, int64_t now, const Projection& pm, int am, Sample s);
    bool pan_menu_made() const { return !menu_stale_ && menu_view(1); }
    bool pan_menu_owed() const;
    void pan_menu_start();
    void pan_menu_step();
    void pan_menu_halve(bool all);
    void pan_menu_whole();
    void pan_menu_fill();
    struct QpPane {
        int page = 0;
        uint32_t ver = 0, stand = 0;
        Rect src, clip;
        Xform xf;
    };
    int pan_panes(const Projection& pq, QpPane* out);
    void pane_op(Op& o, const QpPane& p, Sample s) const;
    void pan_glow_ops(Frame& f, fx t);
    void pan_leave(int64_t now);
    bool pan_left() const;
    void pan_bake(Op* o, int& n, fx t);
    void pan_ahead(int64_t now);
    bool pan_ahead_due(int64_t now) const;
    bool pan_still(int64_t now) const;
    fx pan_value(fx x) const;
    MipForm pan_tap(Rect s, const Projection& pr, Rect busy, MipForm fm) const;
    void gpu_cpu_layers();
    void gpu_cpu_tick();
    Rect pan_watermark(fx t);
    int mark_alpha(fx t) const;
    mutable Rect name_mark_;
    mutable int name_wb_ = 0;
    mutable uint32_t name_faces_ = 0;
    Rect watermark_rect() const;
    static Rect watermark_rect_at(Fonts& fonts, int baseline_px);
    static Rect mark_box_of(Rect wr);
    void pan_ring();
    bool pan_mark();
    Rect mark_box() const;
    bool mark_owed() const;
    bool ring_current(Rect rr, bool lit) const;
    Rect pan_qp() const;
    void pan_press_pick(bool front, int64_t now, int64_t look);
    void pan_press(int64_t now);
    void pan_press_end();
#ifdef FD_GL
    struct Twins : GlTwins {
        App* app = nullptr;
        bool source(const Op& o, GlSrc& s) const override;
        GpuLayer* twin(uint16_t layer) override;
        int key(uint16_t layer) const override;
        int op_key(const Op& o) const override;
        void evicted(uint16_t key, bool flat) override;
        bool mix_recipe(uint32_t ver, GpuMix& out) const override;
        int refused(const Op& o) const override;
        uint32_t page_snap(const Op& o, int& key, uint32_t& label) const override;
        bool page_band(const Op& o) const override;
    };
    struct MoveHooks : FrameHooks {
        App& a;
        explicit MoveHooks(App& app) : a(app) {}
        void bind(const Frame& f, Presenter& p) override { a.gpu_move_bind(f, p); }
        int warm(uint16_t* ids, int cap) override;
        int land(uint16_t* keys, int cap) override;
        void after(Presenter& p, int64_t& budget) override;
        void sends(int64_t& budget);
        void posted(uint32_t seq) override
        {
            if (kMvOver && a.mv_moves())
                a.strips_posted(seq);
        }
        int64_t tick_cap() const override;
        int due(uint16_t* ids, int cap) const override;
        bool fills() const override;
        bool holds(WarmBy by) const override;
        void fill(int64_t& budget) override;
    };
    struct OverHooks : FrameHooks {
        App& a;
        bool led = false, up = false, paid = false;
        explicit OverHooks(App& app) : a(app) {}
        void bind(const Frame& f, Presenter&) override { a.over_bind(f); }
        void first(Presenter&, int64_t& budget) override;
        bool owed(Presenter&, int64_t& budget) override;
        bool holds(WarmBy by) const override
        {
            return by == WarmBy::OvPage && a.over_ == Over::Keyboard && (a.over_moving_ || !a.keys_whole()) &&
                   !a.over_closing_ && a.page_whole(a.page_named_);
        }
        void after(Presenter&, int64_t& budget) override
        {
            a.over_put(budget, *this);
            if (kMvOver)
                a.strips_put(budget);
        }
        void posted(uint32_t seq) override
        {
            if (kMvOver)
                a.strips_posted(seq);
        }
    };
    static int over_role(uint16_t layer);
    GpuLayer* over_gpu(int role);
    bool over_source(const Op& o, GlSrc& s) const;
    void over_bind(const Frame& f);
    bool panel_bind(Rect at);
    bool over_lowers() const;
    bool over_page_ok() const;
    uint16_t panel_id() const;
    Rect panel_rect(uint16_t id) const;
    uint32_t panel_gen(Rect r) const;
    bool panel_extent(uint16_t id, PaintedExt& e) const;
    Painted panel_content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a);
    bool panel_by_id() const;
    void panel_latch();
    bool panel_draws();
    const DamageLog& panel_log(uint16_t id) const;
    bool pull_owns() const;
    void pull_warm(int64_t now);
    bool power_due(int64_t now) const;
    bool power_ready() const;
    void power_warm(int64_t now);
    void power_take(int64_t now);
    bool pull_rests() const { return pull_rest_.visible(now_); }
    void pull_rest_take(const PullDown::Info& i, int64_t now);
    Painted pull_paint(Canvas& o, Rect r);
    uint32_t pull_version() const;
    uint32_t pull_panel_ver(bool by_id);
    bool pull_same_shape(bool by_id, uint32_t v) const;
    Rect pull_panel_moved();
    bool pane_diffs() const;
    bool panel_diffs() const;
    void panel_take(int64_t now);
    bool over_pass(bool both, int64_t& cap, bool named = false);
    void over_put(int64_t& budget, const OverHooks& h);
    bool kbd_hold();
    bool picker_hold();
    void picker_warm();
    void sheet_warm();
    bool over_land_post(int64_t now, Presenter& p, Rect& d);
    bool hud_land(int64_t now);
    void land_page();
    GpuLayer* gpu_twin_key(int key);
    bool hud_part(bool adjust, int i, Surface& s, const uint8_t*& mask, Rect& r) const;
    uint32_t hud_part_ver(bool adjust, int i) const;
    uint64_t hud_part_hash(bool adjust, int i) const;
    bool hud_part_source(const Op& o, GlSrc& s) const;
    bool hud_atlas_lag() const;
    bool hud_retired(int atlas, int cell) const;
    void hud_lines_map(int atlas);
    int64_t hud_lane_put(GpuWrite& w, bool adjust, int i, Rect sl, int lane, Rect band, Rect* at);
    bool hud_cells_put(int atlas, int64_t& budget);
    bool hud_atlas_put(int atlas, int64_t& budget);
    void hud_stamp(uint32_t seq);
    void hud_atlas_say() const;
    int rest_keys(uint16_t* keys, int cap, Phase ph) const;
    int move_role(uint16_t id) const;
    int pack_role(uint16_t id) const;
    void gpu_move_bind(const Frame& f, Presenter& p);
    bool np_pane_early();
    bool move_source(const Op& o, GlSrc& s) const;
    bool gpu_rects(int role, GpuLayer& l, const MipView& v, const std::vector<Rect>& rs, int64_t& up);
    bool np_delta(int role, uint32_t stamp, const Surface& cpu, const uint8_t* cm, Surface twin, uint8_t* tm,
                  uint32_t key, std::vector<Rect>& owed, Rect area = kScreen);
    static uint32_t np_snap_stamp(uint32_t ver, bool bare = false)
    {
        return (ver & 0x0FFFFFFFu) << 4 | 4u << 1 | (bare ? 0u : 1u);
    }
    uint32_t warm_stamp_np() const { return warmed_gen_ << 4 | 5u << 1; }
    uint32_t np_snap_ver(const Frame& f) const;
    void np_snap_frame(Frame& f, bool bare = false) const;
    const Frame& np_rest_ops() const;
    const Frame& np_snap_ops(bool bare) const;
    bool np_snap_current(bool bare = false) const;
    bool np_snap_near() const;
    const GpuLayer* np_snap_kept() const;
    bool np_snap_now(bool bare = false);
    bool np_snap_step(bool leaving = false, bool bare = false);
    struct NpOwed {
        uint16_t ids[16] = {};
        int n = 0;
        uint32_t want = 0, held = 0;
        bool bound = false, art = false;
    };
    NpOwed np_snap_owed() const;
    bool np_cover_up() const;
    bool np_seen_take(uint16_t& refused);
    void np_seen_keep(const Frame& f);
    bool pull_snap_gate() const;
    void pull_snap_shown(const Frame& f, const FrameSources& src, int64_t now, bool gpu);
    void pull_snap_post();
    bool pull_snap_draw();
    bool pull_snap_name();
    void pull_snap_take(const char* owed);
    const char* pull_snap_open(const char* owed, bool always);
    void pull_snap_drop();
    bool under_opens(Over k) const { return over_card(k) || (k == Over::Keyboard && phase_ != Phase::Np); }
    const char* under_make(uint32_t& was, int64_t now);
    void under_take(const char* miss, uint32_t was, int64_t now);
    bool under_stands() const;
    bool under_due() const;
    bool under_drop(const char* why, bool fades = false);
    int64_t over_late(int64_t now) const;
    void over_stand(int64_t now);
    void over_note(int64_t now, bool held);
    bool over_waits() const { return over_hold_.at >= 0 && over_hold_.stood < kStandMs; }
    uint32_t row_fade_ver() const { return pull_snap_.under; }
    bool row_fade_held() const;
    void row_fade_free();
    int snap_holes(Rect r, int view, uint32_t pv, Rect* h, int n) const;
    static constexpr const char* page_term() { return nullptr; }
    static constexpr void page_keep(const char*, bool, bool, int64_t) {}
    static constexpr void page_keep_drop() {}
    static constexpr bool page_keep_form(Rect*, int&) { return false; }
    static constexpr void page_keep_seed(const Frame&, const FrameSources&, const Presenter&) {}
    bool np_rest_lag() const;
    bool home_check_live() const;
    bool np_ops_owed() const;
    bool np_keys_owed() const;
    bool np_art_owed() const;
    bool np_key_owed(uint16_t id) const;
    bool np_lyric_owed() const;
    uint32_t np_sheets_whole() const;
    bool np_lyrics_behind() const;
    void np_lyric_tick(int64_t now, bool behind = false);
    uint16_t lyr_warm_[NowPlaying::kLyrSheets + 1] = {};
    int lyr_warm_n_ = 0;
    bool np_exit_pend() const;
    bool np_exit_wait() const;
    bool np_exit_held(bool pend, int64_t& asked, int64_t now, const char* what);
    bool np_ops_gate() const;
    bool np_touch_due() const;
    void np_touch();
    void pivrow_touch();
    bool nav_ready();
    void nav_land();
    int64_t ahead_left(uint64_t sent) const;
    int64_t ahead_left() const { return ahead_left(ahead_in_ ? ahead_sent_ : backend_.stats().upload); }
    bool np_land_gate() const;
    bool np_rest_ready() const { return !np_land_gate() || !np_ops_owed(); }
    bool np_land_held(int64_t at);
    void np_pose_take();
    void np_pose_end();
    Rect np_pose_show(int64_t now, Presenter& p);
    void np_fill(int64_t& budget, int64_t allow, bool sheets = true, int64_t* room = nullptr);
    bool np_nav() const;
    bool np_rest_owed() const;
    bool np_timed() const;
    int64_t np_turn_room() const;
    bool np_late_fills() const
    {
        return np_room_ > 0 && np_room_ != INT64_MAX && (np_rest_owed() || np_keys_owed());
    }
    bool np_late_sized() const { return np_room_ != INT64_MAX; }
    bool np_late_holds() const { return np_room_ <= 0; }
    void np_late_fill(int64_t& budget) { np_fill(budget, budget, false); }
    void lyric_start_said(int64_t now);
    int64_t np_room_ = INT64_MAX, np_rest_from_ = -1;
    uint32_t np_rest_track_ = UINT32_MAX;
    bool np_rest_late_ = false;
    struct LyrStart {
        uint32_t track = UINT32_MAX, ver = 0, post = 0;
        int64_t at = -1, pos = 0, rest = 0, early = 0, turn[3] = {}, sum[3] = {}, most[3] = {};
        int first = 0, sheets = 0, turns = 0;
    };
    LyrStart lyr_start_;
    void np_first_step(int64_t now);
    void gpu_pins();
    bool np_home_ready() const;
    bool np_down() const;
    bool np_warm_stale() const;
    uint64_t np_home_key(int64_t at) const;
    void np_home_step(Presenter& p);
    bool np_page_ready() const;
    bool np_page_lag() const;
    bool np_page_focus_due() const;
    void np_page_step();
    void pg_paste(LayerBuf& from, Rect r);
    void np_page_said(const StackEntry& e, bool press);
    void np_page_late(PageId id);
    void move_chrome_ahead(int64_t& budget);
    int move_chrome_layers(bool leave, uint16_t* ls, int cap);
    void prep_words_up(int64_t& budget, bool page);
    int word_prep_sets(int (&want)[2]) const;
    void move_words_warm(const Frame& f);
    void gpu_bind_twin(GpuLayer& l);
    void gpu_bind_arrive(GpuLayer& l, bool opaque);
    bool arrive_later() const;
    bool arrive_unbegun() const;
    bool opens_late() const;
    bool window_open() const;
    bool hub_copy_late();
    bool window_next() const;
    bool tile_waits();
    MipView tile_view();
    bool mv_bind(GpuLayer& l, int role, uint32_t stamp);
    void tile_bind();
    void tile_send(int64_t& budget);
    bool pane_send(int role, GpuLayer& m, int64_t& budget, bool both);
    void arrive_send(int64_t& budget, bool copy);
    ArriveUp arrive_up();
    void page_leave_take(int64_t now);
    void leave_ops_take(PageId id, uint32_t seq, bool pop, bool held, int64_t now);
    void leave_pivot_tick(int64_t now);
    bool leave_prep(PageId id);
    bool leave_hold(PageId id, bool push);
    uint32_t page_copy_ver(const StackEntry& e, Rect& at);
    void leave_lost();
    void arrive_pin();
    void arrive_unpin();
    bool pin_for(PageId id);
    bool rest_up(PageId id);
    void pin_tick(bool page);
    bool read_leave_take();
    void leave_own_paint(PageId id, Rect own);
    int leave_step(int row) const;
    void leave_lower(Frame& f);
    void twin_before(PageId id, Rect band, bool whole);
    bool pane_alone();
    bool page_quiet() const;
    bool rest_done() const;
    bool rest_lag() const;
    void rest_step();
    Rect twin_row(PageId id, int row);
    bool gpu_put_rects(int role, GpuLayer& l, std::vector<Rect>& owed, int64_t& budget, bool both);
    void arrive_put(int role, GpuLayer& l, int64_t& budget);
    void arrive_put_drop();
    void np_band_put(GpuLayer& n, int64_t& budget, int64_t left);
    void np_owed_put(GpuLayer& n);
    void np_band_add(Rect b);
    template <int K = 0> bool np_flat_owe();
    template <int K = 0> bool np_flat_subs(const std::vector<Rec>& recs);
    void np_band_drop();
    void gpu_prep_up(Presenter& p, int64_t budget, int64_t end = -1, bool first = false);
    void press_tile_up(int64_t& budget, int64_t end);
    void press_tile_take(Image& to);
    bool press_up_owed() const;
    void arrive_resume();
    void rows_first(int64_t now);
    bool gpu_press_owed() const;
    uint32_t twin_stamp() const { return leave_ver_ << 4 | 6u << 1; }
    uint32_t arrive_stamp(bool opaque) const { return content_ver_ << 4 | 1u << 1 | (opaque ? 1u : 0u); }
    GpuSlotSize gpu_size(int key) const { return backend_.shape(key); }
    int64_t gpu_ahead_room() const;
    bool qp_panel_owed() const;
    void gpu_pan_masters(const Frame& f);
    bool qp_art_latch() const { return qp_art_latch_; }
    bool ring_rest_owed() const;
    bool menu_l0_now() const;
    bool pan_ring_rest();
    bool gpu_lag() const;
    bool gpu_focus_due() const;
    int64_t gpu_ahead_wake() const;
    void gpu_ahead_owe();
    void gpu_ahead(Presenter& p);
    void menu_scratch();
    void album_ring_up(int64_t& budget);
#else
    void gpu_ahead_owe() {}
    void arrive_put_drop() { arrive_put_.clear(); }
    static constexpr void album_ring_up(int64_t&) {}
    static constexpr bool np_touch_due() { return false; }
    static constexpr void np_touch() {}
    void menu_scratch() { layer1_gen_++; }
    static constexpr bool np_exit_held(bool, int64_t&, int64_t, const char*) { return false; }
    static constexpr bool np_land_held(int64_t) { return false; }
    static constexpr bool np_ops_gate() { return false; }
    static constexpr bool np_key_owed(uint16_t) { return false; }
    static constexpr bool np_lyrics_behind() { return false; }
    static constexpr void np_lyric_tick(int64_t, bool = false) {}
    static constexpr bool np_late_fills() { return false; }
    static constexpr bool np_late_sized() { return false; }
    static constexpr bool np_late_holds() { return false; }
    static constexpr void np_late_fill(int64_t&) {}
    static constexpr void np_pose_take() {}
    static constexpr void np_pose_end() {}
    static constexpr void np_first_step(int64_t) {}
    static constexpr bool panel_draws() { return false; }
    static constexpr void power_take(int64_t) {}
    const DamageLog& panel_log(uint16_t) const { return over_log_; }
    uint32_t pull_panel_ver(bool) const { return over_ver_; }
    static constexpr bool pull_same_shape(bool, uint32_t) { return true; }
    static constexpr bool pull_rests() { return false; }
    static constexpr void pull_rest_take(const PullDown::Info&, int64_t) {}
    static constexpr const char* pull_snap_open(const char* owed, bool) { return owed; }
    static constexpr void pull_snap_take(const char*) {}
    static constexpr void pull_snap_drop() {}
    static constexpr bool under_opens(Over k) { return over_card(k); }
    static constexpr const char* under_make(uint32_t&, int64_t) { return nullptr; }
    void under_take(const char*, uint32_t, int64_t now) { row_fade_hold(now); }
    static constexpr bool under_stands() { return false; }
    static constexpr bool under_due() { return false; }
    static constexpr bool under_drop(const char*, bool = false) { return false; }
    static constexpr int64_t over_late(int64_t) { return 0; }
    static constexpr void over_stand(int64_t) {}
    static constexpr void over_note(int64_t, bool) {}
    static constexpr bool over_waits() { return false; }
    static constexpr uint32_t row_fade_ver() { return 0; }
    bool row_fade_held() const { return !pull_lit_r_.empty(); }
    void row_fade_free()
    {
        pull_lit_ = LayerBuf(0, 0);
        pull_lit_r_ = {};
    }
    static int snap_holes(Rect r, int, uint32_t, Rect* h, int)
    {
        h[0] = r;
        return 1;
    }
    const char* page_term() const;
    bool rest_refocused(PageId id);
    const char* page_keep_ops(Frame& f, const FrameSources*& src, int64_t now);
    void page_keep(const char* owed, bool hide_focus, bool covered, int64_t now);
    void page_keep_drop();
    bool page_keep_form(Rect* parts, int& n);
    void page_keep_seed(const Frame& f, const FrameSources& src, const Presenter& p);
    struct PageKeep {
        DamageList parts;
        uint32_t draws = 0, ver = 0;
        bool form = false, seed = false;
    } page_keep_;
    static Rect pull_panel_moved() { return {}; }
    static constexpr bool pane_diffs() { return false; }
    static constexpr bool panel_extent(uint16_t, PaintedExt&) { return false; }
    static constexpr Painted panel_content(uint16_t, uint32_t, Canvas&, int, int, int) { return Painted::Gone; }
    static constexpr bool qp_art_latch() { return false; }
    static ArriveUp arrive_up() { return {}; }
    static constexpr void page_leave_take(int64_t) {}
    static constexpr bool leave_hold(PageId, bool) { return false; }
    static constexpr void leave_lost() {}
    static constexpr void leave_pivot_tick(int64_t) {}
    static constexpr bool leave_prep(PageId) { return true; }
    static constexpr void arrive_pin() {}
    static constexpr void arrive_unpin() {}
    static constexpr void pin_tick(bool) {}
    static constexpr void leave_lower(Frame&) {}
    static constexpr bool press_up_owed() { return false; }
    static constexpr void rows_first(int64_t) {}
    static constexpr bool window_open() { return false; }
    static constexpr bool window_next() { return false; }
    static constexpr bool tile_waits() { return false; }
    static constexpr void press_tile_take(Image&) {}
    struct MoveHooks : FrameHooks {
        explicit MoveHooks(App&) {}
    };
#endif
    void pan_levels();
    void menu1_touch(const Rect* rs, int n);
    int menu_focus_levels(int64_t render_at, Rect* out = nullptr);
    void menu_bands(bool all, int bands = kMipBands);
    void level_start(MipLevel& lv, Rect src, bool coverage, uint32_t key, int& done);
    bool level_bands(MipLevel& lv, int& done, const Surface& s, const uint8_t* m, uint32_t key, MipBlocks* b0,
                     bool all, int bands = kMipBands);
    void qp_level();
    int64_t pan_now(int64_t now) const
    {
#ifdef FD_GL
        if (pan_step_)
            return pan_begun_ + ((int64_t)pan_step_n_ * 1000 + 30) / 60;
        return now + gpu_lead_;
#else
        return now;
#endif
    }
    bool prebuild_rest(int64_t now, bool held = false) const;
    bool prebuild_due(int64_t now) const;
    bool prebuild_runs() const;
    bool menu_due() const;
    bool menu_wait() const;
    bool menu_warm_due() const;
    bool front_copy_due() const;
    bool front_copy(int ran);
    size_t page_px() const;
    bool front_spare_due() const;
    bool front_spare(int ran);
    void menu_warm(int64_t now);
    uint32_t warm_blocks(int64_t now, bool np, bool page, int64_t cost);
    bool warm_bands_due(int64_t now);
    void warm_bands(int64_t now);
    bool menu_band(int band, int64_t at, const std::vector<Rec>& recs, int watermark_a);
    void warm_dwell(const char* end);
    bool front_bands_due(int64_t now);
    void front_bands(int64_t now);
    void front_dwell(const char* end);
    bool dwell_moved(int64_t& dwell) const;
    bool touch_held() const;
    bool bd_warm_due();
    void bd_warm();
    void bd_warm_end(const char* end);
    bool mix_bands_due(int64_t now);
    void mix_bands(int64_t now);
    void prebuild(int64_t now);
    void prebuild_menu(int64_t now);
    bool icon_due() const;
    void icon_step();
    const char* qp_miss() const;
    int64_t prebuild_at() const;
    int qp_slices(const char* by, int ran = 0);
    uint32_t qp1_key() const;
    bool qp1_fresh(int page) const;
    QpRows qp1_have(int top, QpRows& view) const;
    bool qp1_owed(int top, QpRows& out) const;
    int qp1_short(int top) const;
    bool qp1_fill(int top);
    bool qp_view_owes(int top);
    bool qp1_band(QpRows q, int top);
    void qp1_write(const Surface& s, const uint8_t* m, Rect band, int top);
    bool preload_quiet(int64_t now) const;
    void pan_finish(int64_t now);
    void menu_blocks(Rect dirty);
    void menu_level();
    void sprite_menu(const PanForm& f, Sprite& out);
    MipLayer qp_sprite_src(int top, Projection& pr) const;
    void sprite_peek(const PanForm& f, Sprite& out);
    const uint8_t* peek_mask(LayerBuf& b);
    uint32_t qp_key(const uint8_t* m) const { return m ? qp_ground_ : tok::key_layer; }
    uint32_t menu_key(const uint8_t* m) const { return m ? menu_ground_ : tok::key_layer; }
    uint64_t qp_terms(uint64_t h) const;
    uint64_t peek_stamp(int64_t now);
    uint64_t menu_sig(int64_t now, bool glows = true);
    bool peek_holds(int64_t now);
    void peek_try(bool cut, uint64_t sig, uint32_t lost);
    bool peek_waits() const;
    bool menu_holds(int64_t now);
    void build_peek(int64_t now, const char* site);
    bool peek_banded();
    void move_peek(int64_t now);
    void peek_live(int64_t now);
    bool sprite_due(int64_t now);
    bool sprite_fits(int64_t cost, int bands, bool whole = false);
    bool sprite_may(int64_t cost, int bands, bool whole = false) const;
    bool sprite_floor(int bands, bool whole) const;
    bool sprite_room(int64_t cost, int bands, bool whole) const;
    int64_t sprite_tail() const;
    int64_t tick_used() const;
    int64_t sprite_left(bool whole) const;
    void still_tick(Presenter& p, bool was_moving);
    void still_held();
    bool tail_owed(int64_t now) const;
    bool peek_home_next() const;
    bool peek_t8() const;
    const char* peek_whole(int64_t now);
    void peek_slices(int64_t now, bool all);
    void peek_finish(int64_t now);
    void peek_shown(pos64 off);
    void peek_swap(int64_t now, bool now_due);
    int menu_slices(int64_t now, bool drawn = false);
    bool home_moving(int64_t now) const;
    bool edges_still(int64_t now) const;
    bool home_entering(int64_t now) const;
    bool pan_layers(bool front, int64_t now);
    void pan_begin(fx x, int64_t now);
    void pan_drag(fx x, int64_t at);
    void pan_follow(fx x);
    void pan_run(bool front, int64_t now);
    void pan_retarget(bool front, int64_t now);
    void pan_land(int64_t now);
    void pan_window();
    void pan_stop(int64_t now);
    void pan_drop();
    void pan_end(bool commit, int64_t now);
    int pan_wait_wants();
    const char* pan_wait_why() const;
    void pan_wait_view(bool front, int64_t now);
    bool pan_wait(bool front, bool drag, fx x, int64_t now);
    void pan_wait_tick(int64_t now);
    const char* home_left() const;
    void qp_rest();
    void qp_glide_tick();
    void qp_glide_stop(const char* why);
    bool qp_glide_step(int64_t now);
    void pan_look(int64_t now);
    void pan_wait_drop(const char* why);
    bool enter_waits(int64_t now);
    void enter_wait_tick(int64_t now);
    void quickplay_event(const Event& e, int64_t now);
    bool quickplay_touch(const Event& e, int64_t now);
    void play_tile(int64_t now, bool knob);
    void qp_request();
    PlayReq qp_play_req(const QpTile& t, std::vector<uint32_t> tracks) const;
    void qp_veto();
    DetailPage* row_page(PageId id);
    int row_press();
    bool row_req(PlayReq& r);
    void row_request();
    void row_veto();
    uint32_t row_take(const PlayReq& r);
    void play_unhold();
    bool play_gate(PlayReq& req, std::function<void(bool, int64_t)>& then, int64_t now, bool* local = nullptr);
    void play_open(PlayReq req, std::function<void(bool, int64_t)> then, int64_t now, bool knob);
    void play_open(std::function<bool(int64_t)> f, int64_t now, TrackView warm, bool knob);
    bool play_open_start(int64_t now, bool knob);
    void play_open_drop(int64_t now);
    bool np_cold_hold(int64_t now, bool knob);
    bool np_cold_wait_ok() const;
    void np_cold_open(int64_t now);
    void play_request();
    void play_hold(const TrackView& v);
    void play_flush(int64_t now);
    int stack_last(PageId id) const;
    void play_refused(int64_t now);
    void press_undo(int64_t now);
    void queue_play(uint32_t key, TrackView warm, int64_t now, bool knob);
    void ink_arm();
    void ink_log(int64_t now, bool posted);
    bool qp_same(const QpTile& t) const;
    void record_play();
    void plays_tick();
    void track_play();
    void listen_take(int64_t boot);
    void stats_drop();
    bool stats_looked() const;
    std::string stats_value(size_t i, bool upper) const;
    void stats_ask();
    void stats_tick();
    void stats_rows();
    void stats_act(LedPage::Act a, int64_t now);
    void style_stats_rows(style::SetModel& m) const;
    void write_play(PlayEntry& e, int64_t boot, bool rx);
    bool svc_play_row(uint32_t key, SvcPlayRow& row) const;
    void svc_plays_send(bool quit);
    void card_log_tick(int64_t now);
    int64_t boot_now() const;
    void rebuild_quickplay();
    void local_play(std::function<void(int64_t)> f, int64_t now, uint32_t gen = 0, uint32_t token = 0,
                    bool cardless = false);
    void local_play(PlayReq req, std::function<void(bool, int64_t)> then, int64_t now,
                    std::function<bool()> keep = nullptr);
    uint32_t play_build(PlayReq req);
    void local_commit(uint32_t gen, std::function<void(bool, int64_t)> then, int64_t now,
                      std::function<bool()> keep = nullptr);
    void play_end(uint32_t gen, LinkResult r);
    void play_end(uint32_t gen, Commit c);
    void token_end(uint32_t token, LinkResult r);
    void play_drop(const char* why);
    void play_veto(uint32_t gen, LinkResult r);
    void play_done(uint32_t gen, Commit c, const std::function<void(bool, int64_t)>& then, int64_t now);
    struct Warm {
        WarmText t;
        Need need;
        bool hub = false;
        int pivot = -1;
        bool arm = false;
        PageId page = PageId::Hub;
        bool rows = false;
        int side = 0;
    };
    struct TextHold {
        bool on = false;
        std::vector<WarmText> text;
    };
    bool holds() const { return fonts_.worker() && !holds_off_; }
    void warm_list(std::vector<WarmText> l, Need n, bool hub = false, bool arm = false);
    void warm_track(uint32_t t, uint32_t ahead, Need n, bool toast);
    void warm_hub();
    void warm_home();
    void home_measure(int64_t now);
    bool home_rows_wait(int64_t now) const;
    void home_rows_replay(int64_t now);
    void home_missed_apply();
    void warm_tick(int64_t now);
    void warm_pass(std::deque<Warm>& q, bool idle);
    bool warm_idle_due() const;
    bool list_table_due() const;
    void list_table_pass(int64_t now);
    void list_table_seen();
    bool text_ready(const std::vector<WarmText>& l);
    void hold_text(TextHold& h, std::vector<WarmText> text, int64_t now);
    void hold_np(int64_t now);
    void np_moved(uint32_t t);
    void post_holds();
    void hold_tick(int64_t now);
    void track_toast(int64_t now, const std::string& artist, const std::string& title, bool phone = false);
    struct FailWords {
        uint32_t n = 0, run = 0, mounts = 0;
        std::string title;
    };
    void fail_read(int64_t now);
    void fail_owe(const FailWords& w);
    void fail_hold(const FailWords& w, int64_t now);
    void fail_show(const FailWords& w, int64_t now);
    void fail_tick(int64_t now);
    void fail_card_out(int64_t now);
    bool fail_blocked() const;
    bool fail_can_draw() const;
    bool fail_free(int64_t now) const;
    bool fail_busy(int64_t now) const;
    void track_toast_tick(int64_t now);
    void plug_toast_tick(int64_t now);
    void style_mark(int key, uint32_t shows);
    bool toast_up(int64_t now) const;
    bool toast_holding(int64_t now) const;
    int64_t toast_hold_end() const;
    void toast_drop(int64_t now);
    void hide_toast()
    {
        toast_drop(now_);
        toast_hold_.on = false;
    }
    void bt_post(BtCommand::Type t, const std::string& path = "", const std::string& value = "");
    std::string bt_name(const std::string& path) const;
    void phone_set(const std::string& prop, const std::string& value);
    bool phone_key(const Event& e);
    void web_view(const WebNow& v, int64_t now);
    void web_cmd(WebCmd c, uint32_t seek_ms, int64_t now, bool on = false);
    void step_volume(int dir, int64_t now);
    int vol_pct() const;
    bool vol_phone() const;
    int loud_level() const;
    bool vol_playing() const;
    uint32_t seen_track() const;
    bool pivot_key(const Event& e, int64_t now, bool loop = true);
    bool pivot_page(PageId id) const;
    const Chrome* page_chrome(PageId id) const;
    bool switch_pivot_of(PageId id, int d, int64_t now, bool loop = true);
    template <class F> bool with_pivot_page(PageId id, F&& f)
    {
        switch (id) {
        case PageId::Hub:
        case PageId::Search:
        case PageId::SearchHits:
        case PageId::Books:
            f(hub_at(id));
            return true;
        case PageId::Artist:
            f(artist_);
            return true;
        case PageId::History:
            f(history_);
            return true;
        case PageId::Eq:
            f(eq_);
            return true;
        case PageId::Bt:
            f(bt_page_);
            return true;
        case PageId::UsbDac:
            f(usb_dac_page_);
            return true;
        case PageId::Settings:
            f(settings_);
            return true;
        case PageId::Wifi:
            f(wifi_page_);
            return true;
        case PageId::Service:
            f(svc_page_);
            return true;
        case PageId::SvcArtist:
            f(svc_artist_);
            return true;
        default:
            return false;
        }
    }
    static bool block_page(PageId id) { return id == PageId::Artist || id == PageId::SvcArtist; }
    template <class F> bool with_block(PageId id, F&& f)
    {
        if (!block_page(id))
            return false;
        if (id == PageId::Artist)
            f(artist_);
        else
            f(svc_artist_);
        return true;
    }
    void pivot_tap_down(const Event& e, int64_t now);
    void pivot_follow(const Event& e, int64_t now);
    void pivot_unlock();
    void pivot_lift(int64_t now);
    void pivot_book(PageId id, int64_t now);
    struct PaneSeen {
        PageId page = PageId::Np;
        uint32_t in = 0, out = 0, run = 0;
        const void* in_px = nullptr;
        const void* out_px = nullptr;
    };
    struct PaneMark {
        PageId page = PageId::Np;
        int pivot = -1;
        uint64_t version = 0;
        uint32_t gen = 0, over = 0;
        bool on = false;
    };
    struct AlbumMark {
        PageId page = PageId::Np;
        uint64_t id = 0;
        uint64_t rows_version = 0;
        int base = 0, top = 0, bottom = 0, h = 0, rest = -1;
        uint32_t gen = 0;
        bool rings = false, shown = true, on = false;
        int spot = -1;
        uint32_t spot_rev = 0;
    };
    struct AlbumBand {
        uint64_t version = 0, raw = 0;
        uint32_t gen = 0;
        bool on = false;
    };
    LayerBuf* pane_buf(const void* px);
    void pane_bump(LayerBuf& b);
    void pane_check(PageId id, const PaneMark* out = nullptr);
    void pane_log(LayerBuf& b, Rect r, bool album = false);
    int block_need(PageId id, int k);
    bool block_write(PageId id, int k, int what);
    void block_rest(int64_t now);
    void block_lock(PageId id);
    void block_ops(Frame& f, PageId id, uint16_t in);
    PaneMark pane_mark(PageId id);
    void pane_arrive();
    int pane_unkey(Rect r);
    bool pane_keyed();
    void pivot_settle(PageId id, int64_t now);
    void drop_unpress();
    void pane_seen(int64_t now);
    void pivot_lock_note(PageId id, int rule, int k, bool held, int64_t now, int64_t put = -1, int64_t tick = 0);
    bool pivot_scene(PageId id) const;
    int head_slot(PageId id);
    void pivot_lead(PageId id, int64_t now, ShowOpts& o);
    void pivot_seen(PageId id, int64_t now, fd::Shown s);
    uint16_t pane_layer(const void* px);
    bool pivot_frame(int64_t now, Presenter& p, Rect& d);
    void pivot_ops(Frame& f, PageId id, int64_t now);
    int album_ring_h(const AlbumBody& ap) const;
    void album_misfit(int w, int h);
    void album_layout(AlbumBody& ap, int h);
    Painted album_text(uint32_t v, Canvas& c, int ox, int oy, int a);
    Painted album_text(uint32_t v, uint8_t* rows, int stride, Rect clip, int ox, int oy);
    bool album_paint(AlbumBody& ap, int y0, int y1, int64_t now, bool shown);
    bool album_window(AlbumBody& ap, const AlbumQuads& q, int64_t now, bool frame);
    bool album_looks(const AlbumBody& ap) const;
    void album_steps(AlbumBody& ap, int64_t now, bool fresh);
    void album_drew(AlbumBody& ap, int64_t now, bool cpu);
    Painted album_step(Canvas& c, int oy, int row, fx mix);
    bool album_w7(AlbumBody& ap);
    bool album_press(AlbumBody& ap, const AlbumQuads& q);
    struct RingHooks : FrameHooks {
        App& a;
        bool on;
        RingHooks(App& app, bool ring) : a(app), on(ring) {}
        bool fills() const override { return on; }
        void fill(int64_t& budget) override { a.album_ring_up(budget); }
    };
    int album_marks(const AlbumBody& ap, const AlbumQuads& q) const;
    void album_lock_note(int rule, int marks, int travel, int64_t now);
    void album_ops(Frame& f, AlbumBody& ap, const AlbumQuads& q, int64_t now);
    const Image* album_art(uint32_t& gen, bool touch = false);
    bool album_frame(int64_t now, Presenter& p, Rect& d);
    void album_land(int64_t now);
    void album_settle(int64_t now);
    int strip_slot(PageId id, const Chrome& ch, int layout, int travel, int row);
    void home_pan(int d, int64_t now);
    void key_pan(bool front, int64_t now);
    void np_skip(const Event& e, int64_t now, PrevTo to = PrevTo::ByTime);
    bool swipe_ok();
    bool edge_terms();
    bool edge_ok();
    void page_back(int64_t now);
    void swipe_watch(const Event& e, int64_t now);
    void swipe_act(Swipe s, int64_t now);
    bool swipe_can_act(Swipe s) const;
    bool swipe_same() const;
    void swipe_lift(const Event& e, int64_t now);
    void swipe_take(fx x, int64_t now);
    void refresh_bt_sub(int64_t now);
    void bt_scope_edge(int64_t now);
    void link_hold(int64_t now);
    void hybrid_off();
    void bt_want(bool page);
    enum class RxDo : uint8_t { Answer, Pick, Leave, Switch, Push };
    RxDo rx_ask_rows(bool take, LinkResult& r) const;
    bool rx_ask_due() const;
    void rx_ask_take(int64_t now);
    void rx_ask_end(const LinkResult& r);
    void rx_ask_pick(const std::string& device);
    void rx_ask_leave(int64_t now);
    void rx_ask_enter(int64_t now);
    void rx_role_back();
    void rx_role_take(int64_t now);
    void rx_keep(bool on, int64_t now);
    void rx_edges(int64_t now);
    void rx_picked(const std::string& path, bool turn);
    bool rx_awake() const;
    bool bt_entering() const;
    void post_output();
    void post_wifi_block();
    bool route_wired() const;
    void phone_out_tick(int64_t now);
    bool phone_refuse(const BtCommand& c);
    bool phone_prefs(Prefs& p, int64_t now);
    bool jack_first(bool in, bool pick) const;
    void settle_jack();
    void jack_pause();
    void headset_tap(const BtCommand& c);
    void headset_edges(const BtModel& m);
    void pick_to(bool on, int64_t now);
    void eq_headset(int64_t now);
    void eq_let_go(int64_t now);
    void eq_cap();
    void eq_peaks();
    bool art_gated(int64_t now) const;
    bool local_audio() const;
    void bt_stall(int64_t now);
    void stall_drop();
    void phone_sent(const BtCommand& c);
    void handle(Event e, int64_t now);
    enum class HomeGo : uint8_t { None, Select, Quickplay, Shuffle };
    HomeGo home_event(const Event& e, bool home, int64_t now);
    bool exit_ready() const
    {
        return !off_ && !storage_ &&
               ((phase_ == Phase::Page && top() == PageId::UsbDac) ||
                (over_ == Over::Guard && (phase_ == Phase::Page || phase_ == Phase::Np)));
    }
    bool gate_shut(PageId id) const { return id != guard_pass_ && exit_gated(id); }
    void user_back(int64_t now);
    void mode_leave(int64_t now);
    bool tab_context() const;
    bool nav_event(Event& e, int64_t now);
    void nav_repeat(const Event& e, int64_t now);
    void vol_key(const Event& e, int64_t now);
    bool vol_release(int v);
    void side_key(const Event& e, int64_t now);
    bool tab_tap(int up, int pivot, int64_t at, int64_t now, bool loop = true);
    void apply_bt_prefs(int64_t now);
    void pair_confirm(const BtEvent& e, int64_t now);
    void pair_answer(bool yes, bool hand = false);
    void open_pair_ask(int64_t now);
    void open_pair_code(int64_t now);
    void open_pin_entry(int64_t now);
    void open_pin_show(int64_t now);
    void pin_close(int64_t now);
    void pin_show_end(int64_t now);
    void pair_link(int64_t now);
    void pair_window(bool ring, int64_t now);
    void pair_start(bool ring, int64_t now);
    bool pair_busy() const;
    int64_t pair_leave_at(int64_t now) const;
    void pair_leave(int64_t now);
    void take_bt(const BtModel& m, int64_t now, bool pos_only = false);
    bool np_fade_drawn() const;
    bool np_variant_due() const;
    bool np_lyric_view() const { return np_.lyrics_shown() && np_.by_ops(); }
    bool np_layer_whole(uint16_t id, uint32_t ver) const;
    bool np_view_owed(std::string* ids = nullptr) const;
    void np_variant_switch(int64_t now);
    void np_fade_start(int64_t now);
    void np_drop_view();
    void np_hold_view(bool land);
    void nav_apply(bool on);
    void np_form_step();
    void draw_np_variant(int64_t now, Presenter& p);
    int eq_output() const { return bt_sending_ ? 1 : 0; }

    Fonts& fonts_;
    TileCache& tiles_;
    Hub hub_;
    Hub search_hub_;
    Hub hits_hub_;
    Hub books_hub_;
    std::shared_ptr<const SearchIndex> search_index_, pending_search_;
    mutable SearchWorker search_worker_;
    mutable std::vector<std::pair<std::string, std::shared_ptr<const SearchHits>>> search_cache_;
    bool search_land_ = false;
    uint32_t search_dropped_ = 0;
    std::string search_query_, search_typed_;
    int64_t search_due_ = -1;
    std::string style_find_, style_find_seen_;
    std::shared_ptr<const style::Found> style_found_;
    int64_t style_find_due_ = -1;
    bool search_kbd_ = false, search_push_ = false, search_clear_ = false;
    std::vector<uint32_t> go_artists_;
    struct NpGo {
        PageId to = PageId::Hub;
        int item = -1;
        uint64_t key = 0;
        int64_t at = -1;
    };
    NpGo np_go_;
    int np_line_hold_ = 0;
    bool queue_head_hold_ = false;
    std::vector<Item> items_;
    std::vector<Item> items_aside_;
    Phase phase_ = Phase::HomeEnter;
    int focus_ = 0;
    int64_t phase_start_ = 0;
    int64_t phase_end_ = 0;
    int64_t now_ = 0;
    int64_t whole_at_ = 0;
    mutable int64_t whole_due_ = 0;
    uint32_t mv_ticks_[2] = {}, fade_ticks_[3] = {}, sv_ticks_[3] = {}, sv_frames_[2] = {};
    uint32_t sv_by_[(size_t)WakeBy::Count] = {};
    std::map<int, uint32_t> sv_lines_;
    WakeBy wake_by_ = WakeBy::Frame;
    int wake_line_ = 0;
    int64_t sv_due_ = -1;
    bool tick_owed_ = false, sv_lean_ = false, np_lean_ = false, gpu_ahead_due_ = false, whole_ask_ = false;
    bool full_ = true;
    bool page_full_ = true;
    bool end_shown_ = false;
    uint32_t list_ticks_[2] = {};
    bool background_ = false, mini_ = false, mini_hide_ = false, mini_close_ = false, mini_down_ = false;
    fx mini_x_ = 0, mini_y_ = 0;
    fx layer_k_ = kOne;
    uint32_t pad_seek_track_ = kNone;
    int64_t pad_seek_pos_ = 0;
    PadKey pad_trig_ = PadKey::None;
    uint8_t vol_seen_ = 0;
    Press mini_press_;
    PressGlow mini_glow_;
    uint32_t mini_cap_ver_ = 0;
    fx mini_exit_ = -1, mini_lit_ = -1;
    int keep_pick_ = 0;
    std::string keep_title_;
    std::vector<StackEntry> stack_;
    PageId pending_page_ = PageId::Hub, turn_from_ = PageId::Hub;
    StackEntry pending_entry_;
    int push_row_ = -1;
    uint32_t row_warm_seq_ = 0;
    bool row_warm_up_ = false;
    size_t word_room_at_ = 0;
    int key_words_item_ = -1;
    int64_t key_words_up_ = -1;
    bool popping_ = false;
    std::vector<Rec> drawn_;
    LayerBuf layer_[2];
    LayerBuf leave_page_{1, 1};
    uint32_t leave_page_gen_ = 0, leave_page_ground_ = tok::key_layer;
    bool leave_took_ = false;
    std::vector<Pix> qp_band_px_;
    std::vector<uint8_t> qp_band_m_;
    std::unique_ptr<FrameScratch> pan_sc_;
    struct FrontShown {
        uint64_t sig = 0;
        bool seen = false;
    } front_shown_;
    struct FrontSnap {
        uint32_t gen = 0;
        uint64_t sig = 0;
        bool leave = false;
    } front_snap_;
    const char* front_snap_why_ = nullptr;
    uint32_t front_helds_ = 0;
    bool snap_held_on_ = true, front_snap_on_ = true;
    const char* snap_why_ = nullptr;
    uint32_t snap_helds_ = 0;
    uint32_t qp_gen_ = 0, qp_page_gen_ = 0, qp_ground_ = tok::key_layer;
    int64_t qp_changed_at_ = 0;
    int menu_renders_ = 0;
    int touch_item_ = -1;
    LitRow home_lit_;
    PressGlow home_glow_{tok::homeGlowDilate, tok::homeGlow, tok::homeGlowAlpha},
        home_back_glow_{tok::homeGlowDilate, tok::homeGlow, tok::homeGlowAlpha};
    Press home_press_;
    PressSlots home_items_;
    Scroll home_scroll_{ScrollKind::List, ScrollEdge::Lead};
    DragStart home_start_;
    Velocity home_vel_;
    bool home_drag_ = false, stream_ = false, books_item_ = false, started_ = false, bt_item_ = board::kBtCleared,
         apps_item_ = false, lists_item_ = true, history_item_ = true;
    pos64 home_drawn_off_ = 0;
    fx touch_x_ = 0, touch_y_ = 0;
    int64_t touch_at_ = -1;
    bool touch_down_ = false, shared_touch_ = false, band_touch_ = false;
    std::vector<Event> band_held_;
    bool retry_ = false;
    bool framing_ = false, snap_owed_ = false, snap_hide_ = false, snap_covered_ = false, snap_chrome_ = true;
    bool menu_owed_ = false;
    uint32_t snapshots_ = 0, warm_renders_ = 0;
    bool watermark_owed_ = false;
    int64_t drawn_at_ = -1;
    struct LeaveWarm {
        std::vector<LeaveOwe> owed;
        Rect glyph_r;
        PageId page = PageId::Hub;
        size_t depth = 0;
        uint32_t ver = 0, turns = 0, hits = 0, misses = 0;
        int form = -1, y = 0, fixed = 0, retries = 0, take_rects = 0, took_rects = 0, land_cols = 0;
        int rows[2] = {16, 16};
        int64_t shown_at = -1, retry_at = -1, at = -1, step_ns = 0, item_ns = 0, band_max = 0, band_take = 0;
        int64_t take_ns = 0, take_area = 0, took_area = 0, land_ns = 0;
        uint64_t key = 0;
        std::vector<uint8_t> land_was;
        bool on = true, whole = false, pd = false, cold = false;
    } leave_;
    std::function<int64_t()> leave_clock_;
    std::function<bool()> input_waiting_, all_up_;
    std::function<int()> own_down_;
    std::function<int64_t()> power_since_;
    std::function<void(bool)> key_down_;
    std::function<bool(const std::string&)> bt_held_;
    bool shown_gpu_ = false, glass_gpu_ = false, front_still_ = false;
    Rect shown_home_;
    int64_t lat_at_ = -1;
    uint64_t lat_seq_ = 0;
    uint32_t np_ring_renders_ = 0;

    Over over_ = Over::None, swipe_over_ = Over::None;
    Adj adj_ = Adj::None;
    AdjustHud adj_hud_;
    int adj_side_ = 0, adj_hit_ = -1, adj_num_ = -1, adj_col_ = 0, adj_units_ = 0, adj_from_ = 0;
    fx adj_x_ = 0, adj_y_ = 0, adj_ay_ = 0, adj_ly_ = 0;
    bool adj_down_ = false, adj_tap_ = false, adj_slide_ = false, adj_stop_ = false;
    std::string adj_seen_;
    ClockPicker picker_;
    fx picker_a0_ = 0;
    bool picker_hold_ = false, picker_warmed_ = false;
    bool pick_old_ = false;
    static constexpr int kPickWaits = 4;
    int pick_waits_ = 0;
    bool over_closing_ = false, over_moving_ = false, over_dirty_ = false, over_show_ = false, deco_dirty_ = false,
         over_nav_ = false, over_room_ = false, over_owed_ = false;
    Over over_drawn_ = Over::None;
    bool drag_top_ = false, drag_scrolled_ = false;
    fx drag_y_min_ = 0;
    int64_t over_start_ = 0, rise_end_ = -1, over_risen_ = INT64_MIN, swap_at_ = INT64_MIN;
    int swap_h_ = 0;
    bool rise_tag_ = false, own_open_ = false;
    int rise_seq_ = -1, back_ms_ = -1;
    fx back_from_ = 0, back_o_ = 0;
    int jump_dy0_ = 0, jump_pick_ = -1;
    fx jump_a0_ = kOne, jump_p0_ = 0;
    struct LayerPrep {
        Over kind = Over::None;
        uint32_t gen = 0;
        std::string key;
        bool ahead = false;
    };
    LayerPrep prep1_;
    Rect jdeco_at_[JumpGrid::kDecos];
    int jdeco_n_ = 0;
    Rect jsearch_at_;
    JumpGrid jcontent_;
    JumpContentKey jcontent_key_;
    uint32_t jcontent_ver_ = 1, jcontent_gen_ = 0, jcontent_shown_ = 0, jcontent_last_ = 0;
    int jcontent_at_ = 0, jcontent_tries_ = 0;
    Rect jink_[JumpGrid::kInk], jink_op_[JumpGrid::kInk];
    int jink_n_ = 0;
    fx jink_ppu_ = 0;
    struct ListInk {
        uint64_t key = 0;
        int lo = 0, hi = -1, n = 0;
        Rect r[48];
    };
    ListInk list_ink_;
    bool list_inked_ = false;
    bool jcontent_owed_ = false;
    int64_t jcontent_owed_at_ = -1;
    std::unique_ptr<LayerBuf> jparts_, jcell_;
    uint32_t jparts_ver_ = 1, jparts_shown_ = 0;
    DamageLog jparts_log_;
    JumpPartsAt jparts_at_[DamageLog::kDepth];
    Rect jsearch_cell_;
    Rect jdeco_drawn_[JumpGrid::kDecos + 1], jdeco_shown_[JumpGrid::kDecos + 1];
    uint16_t jwarm_ids_[3] = {};
    int jwarm_n_ = 0, jrest_focus_ = -1;
    bool jrest_on_ = false, jahead_ = false, jheld_ = false, jump_cut_ = false;
    PageId jrest_page_ = PageId::Hub;
    bool jfocus_ = false, jsearch_lit_ = false;
    PullDown::Info pull_prep_;
    uint32_t over_renders_ = 0, over_preps_ = 0;
    PanelLook kb_from_, pull_drawn_;
    uint32_t pull_page_ = 0, pull_lit_ver_ = 0;
    LayerBuf pull_lit_{0, 0}, pull_ahead_{0, 0};
    Rect pull_lit_r_, pull_ahead_r_;
    int64_t pull_ahead_t_ = -1;
    struct RowFade {
        Rect r[kRowFades];
        int n = 0, run = 0, view = 0;
        uint32_t seq = 0;
        int64_t at = 0;
        fx from = 0;
        uint64_t place = 0;
        bool grab = false;
    } row_fade_;
    SheetLook sheet_from_;
    bool lift_open_ = false, lifting_ = false, lift_owed_ = false, lift_ops_ = false, jump_list_ = false;
    bool lift_home_ = false;
    std::vector<uint64_t> lift_looks_;
    bool jump_held_ = false, jump_moved_ = false;
    Rect lift_band_{};
    Buffer lift_ground_{1, kPortraitH};
    uint32_t lift_ground_ver_ = 0;
    Scroll* lift_ = nullptr;
    Menu menu_;
    JumpGrid jump_;
    Keyboard kbd_, kbd_prep_;
    uint32_t keys_named_ = 0, page_ver_ = 1, page_named_ = 0, page_gen_ = 0, page_snap_ = 0, page_stale_ = 0;
    uint32_t page_left_ver_ = 0;
    bool page_hide_ = false, page_covered_ = false, page_chrome_ = true, page_pure_ = false, page_late_ = false;
    bool page_form_only_ = false, page_ended_ = false;
    DamageLog page_log_;
    NowPlaying::PageKey page_np_;
    uint32_t words_ver_ = 0, words_new_ = 0, words_track_ = kNone;
    uint32_t strip_ver_ = 0, strip_shown_ver_ = 0;
    int strip_shown_a_ = 0;
    bool words_dirty_ = false, over_page_ = false, adj_moved_ = false, strip_warm_on_ = false;
    Rect words_area_;
    uint32_t over_page_ver_ = 0;
    int64_t page_t_ = -1, page_np_at_ = -1;
    uint64_t page_sung_ = 0;
    uint32_t page_bd_ = 0;
    int page_line_ = NowPlaying::kNoLyrics;
    std::optional<Scroll> page_lift_;
    bool page_secret_ = false, page_wipe_ = false, snap_secret_ = false, page_model_due_ = false;
    bool keys_wipe_ = false, kbd_hold_ = false, keys_secret_ = false;
    fx kbd_down_x_ = 0, kbd_down_y_ = 0;
    bool kbd_fan_ = false, kbd_warmed_ = false, kbd_copies_ = false;
    bool dev_kbd_ = false;
    Rect layer_bounds_;
    std::shared_ptr<const Snapshot> pending_;
    std::shared_ptr<const Folders> pending_folders_;
    std::function<void()> rt_give_, light_hook_;

    Player* player_ = nullptr;
    GlyphCache glyphs_;
    NowPlaying np_;
    ArtistPage artist_;
    AlbumPage album_;
    AlbumColPage albcol_;
    QueuePage queue_;
    SettingsPage settings_;
    PlaylistsPage playlists_;
    ListPage list_page_;
    PlaylistEdits pled_;
    std::shared_ptr<const PlaylistSet> shown_lists_;
    mutable std::shared_ptr<const PlaylistSet> style_lists_, style_lists_of_;
    mutable uint32_t style_lists_rev_ = 0;
    std::shared_ptr<const PlaylistSet> style_lists() const;
    uint32_t pled_rev_ = 0, list_favs_rev_ = 0, album_save_ = 0;
    std::vector<std::string> pick_sources_;
    int touch_row_ = -1;
    bool touch_stop_ = false;
    HistoryPage history_;
    EqPage eq_;
    EqStore eqs_;
    bool eq_sent_[kEqOutputs] = {}, eq_sent_on_[kEqOutputs] = {}, eq_sent_c_on_[kEqOutputs] = {}, eq_sent_peaks_[kEqOutputs] = {};
    uint32_t eq_peaks_gen_[kEqOutputs] = {}, adj_rev_ = 0, adj_levels_rev_ = 0;
    bool eq_card_ = false, back_wait_ = false, eq_waiting_ = false, eq_wait_over_ = false, eq_dop_ = false;
    int eq_trim_ = 0;
    uint32_t eq_cap_ = 0;
    int64_t eq_wait_at_ = -1;
    std::string eq_capped_key_;
    uint32_t eq_gone_rev_ = UINT32_MAX;
    bool eq_gone_ = false;
    uint32_t mounts_seen_ = 0, back_gen_ = 0, lib_gen_ = 0, lib_seq_ = 0, arrive_misses_ = 0, play_owed_ = 0;
    uint32_t log_mounts_ = 0, log_gen_ = 0, log_ready_mounts_ = 0;
    bool lib_ready_ = false, lists_sure_ = false;
    CardView pending_card_;
    std::string card_dir_, status_, lib_card_;
    bool gone_pop_ = false, unfinished_ = false;
    bool artist_pop_ = false;
    std::function<uint32_t()> card_gen_;
    std::function<MountSeq()> mount_seq_;
    int64_t first_draw_ = -1;
    bool framed_ = false, enter_owed_ = false;
    uint32_t boot_run_ = 0;
    uint32_t run_id_ = 0, run_gen_ = 0, run_want_ = 0;
    int run_sent_ = -1;
    bool run_count_ = false;
    BusyBand mount_band_;
    struct BandSrc : FrameSources {
        Rect dots[kBusyDots];
        int n = 0, y0 = 0;
        bool rects(uint16_t id, const Rect*& out, int& count) const override;
        bool strip(uint16_t id, int row, uint32_t& rgb, int& a) const override;
    };
    Frame band_fr_;
    BandSrc band_src_;
    EqProfileI eq_sent_p_[kEqOutputs], eq_sent_c_[kEqOutputs];
    Saver saver_;
    std::thread unwind_;
    static constexpr int64_t kMvUnwindMs = 3000;
    int64_t mv_unwind_at_ = -1;
    int64_t t16_at_ = -1;
    int64_t saver_after_ms_ = (int64_t)(tok::settings_saverStart >> kFxBits) * 1000;
    int64_t saver_warm_ = -1, saver_asked_ = -1;
    uint32_t saver_asked_track_ = kNone;
    int64_t np_return_ms_ = kNpReturnMs, np_free_at_ = -1;
    bool np_held_ = false;
    LockPage lock_;
    uint32_t lock_said_ = 0;
    bool lock_armed_ = false, lock_shown_ = false, lock_under_ = false;
    uint64_t frame_seq_ = 0, lock_seq_ = 0, full_gen_ = 0, lock_gen_ = 0, lock_sig_ = 0, qp_req_seq_ = 0,
             row_req_seq_ = 0;
    uint32_t lock_sheets_ = 0, lock_unders_ = 0, lock_ver_ = 1u << 30, lock_lyric_ver_ = 0;
    int lock_lyric_slot_ = -1, lock_lyric_a_ = -1;
    bool lock_warm_ = false, lock_warm_due_ = false, lock_old_ = false, lock_rest_ = false, lock_held_ = false,
         lock_valid_[2] = {};
    uint64_t lock_warm_seq_ = 0;
    uint32_t lock_l0_ = 0, lock_l1_ = 0, lock_want_[2] = {}, lock_named_[2] = {}, lock_text_gen_ = 0,
             lock_ground_ver_ = 0;
    LockGround lock_ground_[kLockGrounds];
    int lock_gi_ = 0;
    int64_t lock_ground_at_ = -1;
    bool lock_wakes_ = false;
    struct WakeGround {
        int64_t press = -1, first = -1, light = -1, last = -1, at = -1;
        uint64_t key = 0;
        const char* how = nullptr;
        bool on = false, said = false, back = false, seen = false, whole = false;
    } wg_;
    Rect lock_owe_, lock_ink_[LockPage::kInks];
    int lock_inks_ = 0;
    DamageLog lock_log_;
    LockSrc lock_src_;
    Frame lock_fr_;
    int64_t last_input_ = 0, unplug_at_ = -1, usb_settle_at_ = -1, np_return_at_ = -1;
    bool powered_was_ = false, host_powered_ = false;
    struct Wait {
        std::string key;
        int64_t from = -1;
        int s = 0;
        int64_t next(int64_t now) const { return now + 1000 - (now - from) % 1000; }
    };
    Wait logs_wait_, wifi_wait_, bt_wait_;
    bool waits_rest() const;
    void waited(Wait& w, const std::string& key, int64_t now) const;
    int64_t sleep_at_ = -1, sleep_off_at_ = -1, idle_from_ = 0, idle_warned_ = -1, slept_ms_ = 0;
    bool idle_hold_ = false, download_hold_ = false, con_active_ = false, con_hold_ = false, end_off_ = false;
    int holds_ = 0, seek_holds_ = 0;
    bool phone_swallow_ = false;
    bool saver_touch_ = false;
    struct Wake {
        int64_t t0 = -1, zoom_at = -1, light_at = -1, out_at = -1;
        Saver::Stage stage = Saver::Stage::Scene;
        NpParts from;
        fx from_scale = kOne, from_page = kOne;
        int64_t from_at = -1, hid_at = -1;
        bool blur = false, held = false;
        int ground_f = 256;
    };
    Wake wake_;
    bool wake_ground_ = false, wake_mv_ = false;
    std::shared_ptr<const Image> mv_img_;
    MvMap mv_map_;
    uint64_t mv_img_key_ = 0, mv_asked_ = 0, mv_rushed_ = 0, mv_fail_ = 0, mv_bare_ = 0, mv_held_ = 0, mv_gen_ = 0;
    bool mv_img_set_ = false, mv_stored_ = false, mv_gone_ = false;
    int64_t mv_held_until_ = -1, mv_held_ms_ = kAheadReadMs, mv_ask_ns_ = 0;
    int64_t mv_again_at_ = -1, mv_again_ms_ = kAheadReadMs;
    std::weak_ptr<const Snapshot> mv_lib_;
    uint64_t mv_ask_key_ = 0;
    MvStyle mv_pick_ = MvStyle::Classic, mv_next_ = MvStyle::Classic;
    std::pair<uint64_t, uint32_t> mv_pick_key_{0, kNone};
    bool mv_drawn_ = false;
    int64_t mv_rand_at_ = 0;
    uint64_t ground_laid_ = 0;
    const char* ground_word_ = "bg";
    SaverSrc saver_src_;
    Frame saver_fr_;
    std::unique_ptr<Frame> mv_fr_;
    int64_t np_out_at_ = -1, t16_prep_at_ = -1, saver_run_at_ = -1, np_still_at_ = -1;
    bool np_was_still_ = true;
    uint64_t t16_prep_key_ = 0;
    uint32_t t16_layers_ = 0, saver_us0_ = 0, saver_sync0_ = 0, saver_tsync0_ = 0, saver_late0_ = 0;
    uint32_t saver_held0_ = 0, saver_thumb0_ = 0, saver_swap0_ = 0, t16_bd_gen_ = 0, layer1_gen_ = 0;
    uint32_t saver_tcap0_ = 0, saver_tnofit0_ = 0, saver_tnoart0_ = 0, saver_tbehind0_ = 0;
    uint64_t saver_lost_ = 0;
    uint32_t slot_asks_ = 0, slot_holds_ = 0, slot_fails_ = 0, swap_holds_ = 0, slot_track_ = kNone, slot_wait0_ = 0;
    uint64_t slot_key_ = 0, slot_fail_ = 0, slot_rushed_ = 0, slot_src_gen_ = 0, slot_src_key_ = 0;
    uint32_t slot_src_track_ = kNone;
    RoomWait slot_room_, swap_room_;
    uint32_t over_ver_ = 0, over_gen_ = 0, over_shown_ver_ = 0;
    uint64_t over_stamp_ = 0;
    DamageLog over_log_;
    Rect over_band_, over_panel_;
    int over_need_ = 0;
    int over_press_drawn_ = -1, over_focus_drawn_ = -1;
    bool over_press_ = false, over_banded_ = false;
    void over_whole();
    struct SheetAt {
        uint32_t ver = 0, rows = 0;
        uint64_t head = 0;
        int view = 0, focus = -1;
        bool on = false;
    };
    static constexpr int kSheetTries = 8;
    SheetAt sheet_at_, sheet_up_;
    Rect sheet_drew_;
    std::vector<Menu::RowStamp> rows_sig_, rows_new_;
    DamageLog rows_log_;
    uint32_t rows_ver_ = 1, rows_gen_ = 0;
    int sheet_lo_ = 0, sheet_hi_ = 0, sheet_lit_row_ = -1, sheet_tries_ = 0;
    bool over_slid_ = false, sheet_owe_ = false, sheet_due_ = false, sheet_ring_on_ = false, sheet_ring_up_ = false,
         sheet_shut_ = false, sheet_lag_ = false, sheet_live_ = false, sheet_grip_ = false;
    bool rows_gone_ = false;
    bool sheet_apart() const
    {
        return Backend::moves_tiles() && sheet_on() && menu_.laid();
    }
    bool sheet_gpu() const { return backend_.gpu_on() && !backend_.cpu_run(); }
    bool sheet_ring() const;
    Rect rows_ext() const;
    Painted rows_content(uint32_t v, Canvas& c, int ox, int oy, int a);
    void rows_take();
    void sheet_drawn();
    void sheet_seen();
    bool sheet_have(int y0, int y1) const;
    void sheet_span(int& y0, int& y1) const;
    void sheet_held(int& y0, int& y1) const;
    bool sheet_cover() const;
    bool sheet_stands();
    bool sheet_fresh();
    bool sheet_live();
    bool sheet_part_owed() const
    {
        return menu_.on_notes() && sheet_up_.on && sheet_up_.ver != over_ver_ && sheet_up_.view == sheet_at_.view &&
               sheet_up_.head == sheet_at_.head;
    }
    void sheet_turn();
    void sheet_bound();
    void sheet_lit(int64_t now);
    void sheet_shift(int64_t now);
    void sheet_steer(Frame& f, uint16_t id, int top, Rect clip) const;
    void sheet_rows_ops(Frame& f, int dy, int fade, int& n, int64_t now, bool rest);
    void sheet_press_op(Frame& f) const;
    Canvas pull_lit_canvas(Rect at);
    const BdImage* t16_bd_img_ = nullptr;
    uint32_t t16_bd_img_gen_ = 0;
    bool t16_bd_ = false, t16_photo_ = false, np_restart_ = false, np_out_kept_ = false;
    uint32_t saver_shows_ = 1;
    bool saver_held_ = false;
    uint16_t saver_pics_[2] = {};
    static constexpr int kSvIds = 12;
    static constexpr int64_t kSvCopyMs = 4;
    uint16_t sv_warm_[kSvIds] = {}, sv_op_ = 0;
    int sv_warm_n_ = 0;
    int64_t sv_pic_at_ = -1;
    uint8_t sv_seen_ = 0;
    int64_t sv_seen_at_ = -1, sv_flat_at_ = -1;
    bool sv_under_ = false, sv_flat_on_ = false, sv_owed_ = false, sv_t16_ = false;
    uint32_t sv_flat_ver_ = 0, sv_np_gen_ = 0;
    uint8_t sv_np_drew_ = 0;
    int sv_text_on_ = -1, sv_art_on_ = -1;
    bool sv_np_late_ = false, sv_np_zoom_ = false;
    uint32_t sv_early_ = 0, mv_early_ = 0;
    int64_t mv_wait_at_ = -1, mv_share_at_ = -1, mv_share_ = 0;
    int sv_in_ = 0;
    bool sv_strip_ = true;
    bool sv_copy_ = false, sv_fade_on_ = false, sv_page_owed_ = false;
    int64_t sv_wait_at_ = -1, sv_wait_ms_ = 0, sv_keep_at_ = -1;
    static constexpr int kSvBase = 4;
    Op sv_base_[kSvBase];
    int sv_base_n_ = 0;
    uint32_t sv_base_rgb_ = 0;
    Rect sv_lit_;
    uint64_t sv_lit_show_ = 0, sv_lit_directs_ = 0;
    std::unique_ptr<Frame> sv_np_fr_;
    struct SaverTurn {
        int64_t at = -1, deferred = -1;
        bool hid = false, restart = false, dropped = false;
        NavStrip strip;
        Toast toast;
    };
    SaverTurn turn_;
    int64_t np_src_at_ = -1;
    int np_src_ = 0;
    bool np_src_status_ = false;
    bool np_rest_on_ = false;
    uint32_t np_src_slices_ = 0, np_shifts_ = 0;
    DamageLog behind_log_;
    bool vol_cap_said_ = false, style_cap_said_ = false;
    bool vol_mv_open_ = false;
    uint32_t vol_mv_drops_ = 0;
    bool mv_reshown_ = false, mv_twin_ = false, mv_twin_page_ = false, mv_under_was_ = false, over_cap_said_ = false;
    bool mv_list_ = false;
    int64_t mv_held_at_ = -1, mv_stood_ = 0;
    uint32_t over_mv_drops_ = 0, over_mv_first_ = 0, over_mv_age_ = 0, mv_plate_ver_ = 0;
    uint32_t starts_seen_ = 0, start_key_ = kNone;
    bool start_cut_ = false;
    int saver_mode_seen_ = -1;
    bool saver_dropped_ = false;
    int64_t saver_ask_at_ = -1, saver_logged_at_ = -1, saver_drop_at_ = -1;
    uint32_t sv_draws_ = 0, sv_layer_gen_ = 0;
    const char* saver_block_seen_ = nullptr;
    const char* input_by_ = "start";
    int input_kind_ = -1, input_src_ = -1;
    int64_t saver_from_seen_ = -1000;
    struct SaverLyrKey {
        uint32_t crc_full = 0, track = 0;
        int32_t offset = 0;
        uint32_t texts = 0;
        bool on = false, hidden = false;
        int64_t dur = 0;
        bool operator==(const SaverLyrKey& o) const
        {
            return crc_full == o.crc_full && track == o.track && offset == o.offset && texts == o.texts && on == o.on &&
                   hidden == o.hidden && dur == o.dur;
        }
    };
    static SaverLyrKey saver_lyr_none() { return {0, UINT32_MAX - 1, 0, 0, false, false, 0}; }
    SaverLyrKey saver_lyr_key_ = saver_lyr_none();
    struct SaverLead {
        std::string title, artist, album;
        uint64_t track = 0;
        SaverLyrKey lyr;
        bool mv = false;
        bool operator==(const SaverLead& o) const
        {
            return title == o.title && artist == o.artist && album == o.album && track == o.track && lyr == o.lyr &&
                   mv == o.mv;
        }
    };
    SaverLead saver_lead_;
    SaverLead saver_lead() const;
    SaverLyrKey saver_lyr_want() const;
    int64_t phone_start_at_ = -1000000;
#ifndef FD_ALSA
    std::string shot_saver_title_, shot_saver_artist_, shot_saver_album_, shot_vol_artist_, shot_vol_title_;
    int64_t shot_art_until_ = -1;
#endif
    std::shared_ptr<const PlaylistSet> lists_, pending_lists_;
    std::string lists_sub_ = kListsNone;
    std::string lists_shown_ = kListsNone;
    bool idx_wait_ = false;
    SheetTarget sheet_;
    SheetPrep sheet_prep_;
    PowerPrep power_prep_;
    std::vector<std::string> sheet_verbs_;
    int sheet_path_row_ = -1;
    int64_t lp_at_ = -1;
    fx lp_x_ = 0, lp_y_ = 0;
    bool lp_armed_ = false;
    VolumeHud vol_;
    PullDown pull_;
    int64_t pull_lp_at_ = -1;
    int pull_lp_item_ = -1;
    bool pull_drop_ = false;
    bool pd_arm_ = false, pd_replay_ = false;
    SettingsPage::Key pd_value_ = SettingsPage::Key::None;
    fx pd_x_ = 0, pd_y_ = 0;
    int64_t pd_at_ = 0;
    Gesture swipe_;
    bool swipe_seen_ = false, swipe_watched_ = false, swipe_variant_ = false, swipe_qp_ = false, swipe_took_ = false,
         swipe_peek_ = false;
    Phase swipe_phase_ = Phase::Home, pd_phase_ = Phase::Home;
    uint32_t turns_ = 0, swipe_turns_ = 0, pd_turns_ = 0;
    Toast toast_;
    NavBar nav_;
    NavStrip strip_;
    NavBar::Look nav_drawn_;
    struct NavRec {
        uint32_t ver = 0;
        PageId page = PageId::Hub;
        uint64_t flat = 0, shared = 0;
        NavBar::Look look;
    };
    struct NavAtlas {
        uint32_t ver = 0;
        int glyph = 0, dilate = 0, grow = 0, cell = 0;
        const char* custom = "play";
    };
    NavAtlas nav_atlas_;
    DamageLog nav_atlas_log_;
    NavRec nav_cur_[1], nav_prev_[1];
    DamageLog nav_log_[1];
    Tween nav_fade_[NavBar::kSlots];
    unsigned nav_leave_ = 0, nav_set_drawn_ = 0;
    uint32_t nav_turns_ = UINT32_MAX, nav_band_shown_ = 0;
    uint16_t nav_warm_ = 0;
    bool nav_shown_ = false, strip_drawn_ = false, strip_tailed_ = false, bar_touch_ = false, swipe_strip_ = false;
    NavBar::Look strip_look_;
    bool nav_posted_ = false, nav_only_post_ = false;
    int bar_slot_ = -1;
    uint32_t bar_turns_ = 0;
    bool swipe_bar_ = false;
    fx bar_x_ = 0, bar_y_down_ = 0;
    bool toast_touch_ = false;
    fx toast_x_ = 0, toast_y_ = 0;
    int64_t toast_at_ = 0;
    bool off_ = false, black_pending_ = false, black_held_ = false, black_posted_ = false, led_ok_ = false,
         charge_ok_ = false, speed_ok_ = false;
    bool power_owed_ = false;
    int64_t power_short_owed_ = -1, power_short_up_ = -1;
    Phase power_phase_ = Phase::Home;
    Scheme scheme_want_ = Scheme::Dark;
    SleepFacts sleep_facts_;
    const BatteryUses* battery_uses_ = nullptr;
    BatteryTally battery_used_, battery_before_;
    int battery_level_ = -1;
    bool battery_over_ = false;
    PreloadFacts pre_facts_;
    bool pass_power_ = false, usb_audio_ = false, pass_wait_ = false;
    int64_t off_at_ = 0, sleep_again_ = 0, stay_from_ = -1, on_at_ = -1, asked_at_ = -1;
    std::vector<size_t> scratch_caps_;
    bool sleep_logged_ = false, menu_sleep_ = false;
    SleepBlock sleep_why_ = SleepBlock::None;
    int64_t sleep_why_at_ = 0;
    bool toast_drawn_ = false, hold_drawn_ = false;
    Rect toast_drawn_rect_, toast_owed_;

    Quickplay qp_;
    Marks* marks_ = nullptr;
    uint32_t marks_gen_ = 0;
    QpResolved qp_res_;
    QpKeys qp_res_keys_;
    QpLists qp_lists_, qp_full_;
    bool qp_res_ok_ = false, qp_lists_ok_ = false, qp_full_ok_ = false;
    PlayLog* playlog_ = nullptr;
    ListenLog* listen_ = nullptr;
    PlayOut heard_out_ = PlayOut::None;
    PhoneTracks* phone_tracks_ = nullptr;
    CardLog* cardlog_ = nullptr;
    PlayTracker tracker_;
    uint32_t carry_gen_ = 0, carry_peer_ = 0, carry_play_ = 0;
    RxPlays rx_plays_;
    SvcPlays svc_plays_;
    mutable GenreCache genre_cache_;
    std::function<int64_t()> boot_;
    Favorites* favs_ = nullptr;
    Favorites* dislikes_ = nullptr;
    Hearts hearts_;
    ArtService* lyrics_src_ = nullptr;
    std::function<bool(uint32_t)> lyr_looks_;
    std::shared_ptr<const Snapshot> plays_lib_;
    uint32_t plays_rev_ = 0;
    uint64_t plays_id_ = 0, plays_lrc_ = 0;
    ArtService* upd_art_ = nullptr;
    bool upd_hold_ = false, upd_confirmed_ = false, upd_wait_ = false, upd_art_on_ = false;
    uint32_t upd_mark_ = 0;
    UptInfo upd_info_;
    std::string upt_shown_;
    FwList fw_list_;
    FwImage fw_pick_, fw_next_, fw_wait_img_;
    std::string fw_checking_, rescue_line_;
    FwWait fw_wait_ = FwWait::None;
    bool fw_wait_shown_ = false, fw_wait_over_ = false;
    int64_t fw_wait_at_ = -1;
    int fw_wait_s_ = 0;
    bool fw_pending_ = false, fw_asking_ = false, fw_keep_ = false, fw_recovery_ = false, fw_norec_ = false,
         keepk_own_ = false;
    bool pkg_ = false, unit_low_ = false, low_told_ = false, back_told_ = false, builtin_ask_ = false, builtin_ = false;
    FwImage go_img_;
    int64_t go_bad_size_ = -1, go_bad_mtime_ = -1;
    std::string go_bad_word_;
    sig::PrevLine go_prev_;
    bool go_reach_ = false, go_reading_ = false, go_checking_ = false, go_wait_ = false, go_ask_ = false;
    struct PlArm {
        std::string name, sha, version, wait;
        uint32_t seq = 0, mounts = 0;
        int battery = -1;
        bool on = false;
    };
    PlArm arm_, go_;
    FwImage pl_prompt_;
    FwList pl_list_;
    std::vector<FwQuiet> pl_ends_;
    std::vector<PlJob> pl_jobs_;
    std::vector<std::pair<std::string, std::string>> pl_toasts_;
    std::vector<FwChange> news_;
#ifdef FD_IMAGE_NOTICE
    FwNotice notice_;
    bool notice_ask_ = false, notice_again_ = false;
    std::string notice_shown_, notice_read_, upt_go_;
    uint32_t notice_owed_ = 0;
    UpdCalls upd_;
    UpdPhase upd_was_ = UpdPhase::Idle;
    std::string upd_line_, upd_go_, upd_seen_;
    int upd_open_ = 0;
    bool upd_mine_ = false, upd_ask_ = false, upd_back_ = false;
#endif
    int64_t quiet_from_ = 0, pl_toast_at_ = 0, tree_at_ = -1;
    int bt_short_ = 0, own_short_ = 0;
    bool pl_start_ = true, pl_prompt_due_ = false, pl_ok_ = false, quiet_hold_ = false, pl_dark_ = false;
    bool pl_go_job_ = false, pl_arm_job_ = false;
    std::function<bool()> keepk_healthy_;
    Lyrics lyrics_;
    std::deque<FileRead> late_lyrics_;
    std::deque<SvcPageReply> late_pages_;
    bool text_late(const FileRead& fr);
    bool text_late(const SvcPageReply& r);
    void late_text(int64_t now);
    Dir lyr_dir_ = Dir::Ltr;
    bool lyr_hidden_ = false;
    uint32_t lyr_texts_ = 0;
    int64_t lyrics_hold_at_ = -1;
    uint32_t lyr_hand_track_ = kNone, lyr_hold_hand_ = kNone;
    int lyr_want_hold_ = -1;
    bool lyr_hold_toast_ = false, lyr_art_wait_ = false, lyr_other_ = false, lyr_quiet_ = false, mv_session_ = false;
    int64_t pos_seen_ = -1, pos_seen_at_ = -1, lyr_save_at_ = -1;
    LyricsOffsetField lyr_field_;
    bool screen_held_ = false;
    uint32_t favs_rev_ = 0;
    std::vector<uint32_t> newest_, pending_newest_;
    AlbumMoves pending_moves_;
    IdMoves pending_ids_;
    std::string pending_moves_dir_;
    uint64_t pending_moves_stamp_ = 0;
    std::function<void(const std::string&, uint64_t)> moves_applied_;
    AlbumMoves pending_area_;
    IdMoves pending_area_ids_;
    std::vector<std::string> area_not_read_;
    uint64_t area_stamp_ = 0, lib_area_ = 0;
    bool area_scanned_ = false, area_sure_ = false;
    std::vector<std::string> pending_not_read_;
    std::shared_ptr<const KeyTable> keys_, pending_keys_;
    std::shared_ptr<const AlbumArtistList> artists_, pending_artists_;
    std::vector<uint64_t> row_keys_;
    std::weak_ptr<const Snapshot> row_keys_of_;
    std::function<void(bool)> artists_by_, books_by_;
    uint32_t presents_ = 0;
    bool present_ok_ = false;
    int albcol_pending_ = -1;
    bool albcol_due_ = false;
    uint64_t last_played_ = 0, tick_id_ = 0;
    int64_t record_due_ = -1;
    bool qp_front_ = false, pan_moving_ = false, pan_drag_ = false, pan_finishing_ = false;
    bool front_dirty_ = true;
    int64_t pan_from_ = -1, pan_until_ = -1;
    int64_t pan_begun_ = -1;
    bool pan_half_ = false, pan_lag_ = false, peek_follow_ = false;
    int half_top_ = 0;
    int64_t ahead_ns_ = 0, glide_end_ = -1, front_copy_ns_ = 0, front_spare_ns_ = 0;
    bool spare_made_ = false;
    bool pan_list_ = false;
    bool pan_front_ = false, pan_stale_ = false, pan_focus_ = false, pan_built_ = false, pan_end_built_ = false;
    bool pan_lines_ = false;
    int pan_half_on_ = -1;
    struct PanMenu {
        int band = -1;
        uint32_t gen = 0, seq = 0;
        int64_t at = -1, sum = 0, ns[2] = {}, run[2] = {};
        bool owed = false;
        std::vector<Rec> recs;
    } pan_menu_;
    struct QpNoted {
        int page = 0;
        uint32_t ver = 0;
    };
    mutable std::vector<QpNoted> qp_note_;
    uint64_t qp_note_base_ = 0;
    bool qp_note_on_ = false, qp_lands_owed_ = false;
    int pan_aq_ = 256;
    struct PanPane {
        bool on = false, ok = false;
        fx t = 0;
        uint32_t ver = 0, gen = 0;
        Xform xf;
        Rect r;
    } pan_pane_;
    bool pan_mask_ = false;
    uint32_t pan_mask_gen_ = 0;
    bool pan_moved_ = false, front_said_ = false;
    std::vector<Rect> pan_tiles_, cut_rects_;
    const char* pan_why_ = nullptr;
    bool prebuild_on_ = true;
#ifndef FD_ALSA
    bool shot_late_ = false;
#endif
    struct PanPress {
        int layer = 0, item = -1;
        int64_t drawn = 0;
        Rect r;
        int64_t at = 0, look = 0;
        uint64_t seen = 0;
        uint32_t gen = 0;
        int glow[2] = {-1, -1};
        Rect boxes[2];
        int64_t painted = 0;
    } pan_press_;
    struct PanWait {
        bool on = false, front = false, drag = false;
        int64_t at = 0;
        fx x = 0;
        int ticks = 0, pages = 0;
        uint64_t sent = 0;
        size_t held = 0;
        bool menu = false, fresh = false;
    } pan_wait_;
    struct EnterWait {
        bool on = false;
        int64_t at = 0;
        int ticks = 0;
    } enter_wait_;
    bool enter_reading_ = false;
    void opening(int k);
    bool openings_quiet() const;
    int64_t openings_at() const;
    static constexpr int64_t kOpeningsStillMs = 3000;
    std::function<void(int)> opening_begin_;
    std::function<void(int, bool)> opening_end_;
    uint8_t openings_seen_ = 0, openings_on_ = 0, openings_shown_ = 0, openings_kept_ = 0;
    bool openings_pending_ = false;
    uint32_t openings_track_ = kNone;
    int64_t openings_song_at_ = 0, openings_quiet_at_ = -1;
    bool pan_held_ = false;
    int64_t pan_held_at_ = -1;
    int64_t pan_menu_at_ = -1;
    bool press_return_on_ = true, pan_clip_on_ = true;
    bool pan_cut_on_ = true, pan_ring_on_ = true;
    int menu_part_ = -1;
    std::vector<Rect> menu_rs_;
    bool menu_whole_ = false;
    uint32_t menu_whole_gen_ = 0;
    uint64_t menu_whole_sig_ = 0;
#ifdef FD_GL
    int64_t menu_l0_ = -1;
    bool pan_step_ = false, motion_step_ = false;
    int pan_step_n_ = 0;
#endif
    int64_t gpu_lead_ = 0;
    void frame_at(int64_t now, Presenter& p);
    bool frame_storage(int64_t now);
    void frame_services(int64_t now);
    bool boot_logo_frame(int64_t now, Presenter& p);
    void storage_frame(int64_t now, Presenter& p, Rect& d);
    void style_page(int64_t now, Presenter& p);
    void event_at(const Event& e, int64_t now);
    void tick_begin();
    void tick_at(int64_t now, bool frame_only);
    void saver_lanes(int64_t now);
    bool saver_lean(int64_t now) const;
    bool words_lean(int64_t now) const;
    bool np_runs(int64_t now) const;
    bool over_runs(int64_t now) const;
    bool list_runs(int64_t now) const;
    bool saver_light(int64_t now) const;
    bool tick_light(int64_t now, bool sv) const;
    int64_t step_time(int64_t now);
    void step_begin(int64_t t);
    void step_root(int64_t t);
    int64_t wake_step() const;
    bool np_lines_live() const;
    int boost_lead_ = 0;
    bool step_on_ = false, step_flag_ = false;
    int64_t step_base_ = -1, step_last_ = -1, step_skew_ = 0, step_anchor_ = -1;
    int step_n_ = 0;
#ifdef FD_GL
    struct StepFrame {
        uint32_t seq = 0;
        int64_t t = -1;
    };
    StepFrame step_frames_[4];
#endif
    int menu_band_ = 0;
    bool menu_level_ok_ = false, focus_ahead_ = false;
    uint32_t menu_moved_ = 0;
    std::vector<Rec> recs_, menu_recs_;
    uint32_t menu_gen_ = 0, menu_tried_ = 0, menu_ground_ = tok::key_layer;
    int menu_wa_ = -1;
    bool menu_plain_ = false, menu_reuse_ = true;
    pos64 peek_off_ = -1;
    PanForm pan_form_;
    struct WarmStamp {
        const void* lib = nullptr;
        uint32_t gen = 0, status = 0, queue = 0, track = 0, slot = 0, favs = 0;
        uint64_t art = 0;
        bool playing = false;
        bool operator==(const WarmStamp& o) const
        {
            return lib == o.lib && gen == o.gen && status == o.status && art == o.art && queue == o.queue &&
                   track == o.track && slot == o.slot && favs == o.favs && playing == o.playing;
        }
    };
    WarmStamp warm_stamp() const;
    WarmStamp page_warm(PageId id) const;
    WarmStamp arrive_warm() const;
    struct PrepStamp {
        WarmStamp warm;
        PageId page = PageId::Hub;
        pos64 scroll = 0;
        uint32_t rev = 0, gen = 0, lib = 0;
        int role = 0, eq = 0, pivot = -1;
        bool operator==(const PrepStamp& o) const
        {
            return warm == o.warm && page == o.page && scroll == o.scroll && rev == o.rev && gen == o.gen &&
                   lib == o.lib && role == o.role && eq == o.eq && pivot == o.pivot;
        }
    };
    PrepStamp prep_stamp(PageId id);
    PrepStamp leave_key(PageId id);
    bool cells_known(PageId id);
    bool press_keeps(const PrepStamp& s);
    void press_cells(uint64_t art, int64_t t0, int64_t budget);
    bool press_cells_due() const { return press_.painted && press_.stamp.warm.art != art_turn_; }
    int thumb_key(PageId id) const;
    PrepStamp np_page_key(PageId id);
    static bool np_page_mute(PageId id);
    bool np_page_holds(const StackEntry& e, bool whole);
    static bool np_page_banded(PageId id);
    static bool np_page_layout(PrepStamp a, const PrepStamp& b);
    int page_focus(PageId id);
    Rect press_rows(PageId id, int row);
    PrepStamp twin_key(PageId id);
    Rect page_damage(uint32_t gen, bool hide_focus, bool covered, bool chrome, Rect site, Rect* parts, int& n);
    Rect page_focus_band(PageId id, int focus, Rect clip);
    int page_left(PageId id, int64_t at);
    Rect page_left_rect(PageId id);
    static bool rows_in_clip(PageId id);
    Rect rows_clip(PageId id);
    Rect page_thumb_rect(PageId id);
    int page_timed(PageId id, Rect* out, Rect clip);
    int page_accents(PageId id, Rect* out, Rect clip);
    static bool page_covers(PageId id);
#ifdef FD_GL
    void np_page_turn(bool busy);
    void np_page_focus(PageId id, int64_t at);
    void page_warm_set();
#endif
    PrepStamp prep_;
    bool prep_ok_ = false, prep_owed_ = false;
    int prep_band_ = -1;
    PageId prep_page_ = PageId::Hub;
    uint32_t prep_thumb_ = kNone;
    int prep_hide_ = -1;
    bool prep_edge_ = false, edge_up_ = false, edge_try_ = false, edge_on_ = true, edge_fade_moved_ = false;
    int edge_kept_ = 0, edge_n_ = 0, edge_fade_ = -1;
    int64_t edge_since_ = -1, edge_wait_ = 0;
    uint32_t edge_rows_ = 0, pop_rows_ = 0;
    HeldRows edge_held_, edge_skip_;
    int64_t frame_wait_ns_ = 0, frame_work_ns_ = 0;
    int64_t frame_ns_ = 0, move_ns_ = 0, period_ns_ = 16666667, press_row_ns_ = 0, prep_row_ns_ = 0, word_ns_ = 0;
    int64_t press_row_top_ = 0, press_row_was_ = 0, prep_row_top_ = 0, prep_row_was_ = 0;
    int press_zoom_ = -1;
    int press_home_ = 0, press_home_item_ = -1;
    PageId press_home_to_ = PageId::Hub;
    int64_t press_home_at_ = 0, mask_ns_ = 0, open_ns_[(size_t)PageId::FirstStart + 1] = {}, frame_begin_ns_ = -1;
    bool press_mask_ = false, press_home_on_ = true, prep_late_ = false;
    uint32_t press_steps_ = 0, press_takes_ = 0;
    bool press_words_ = true;
    int64_t press_zoom_at_ = 0;
    enum class PressFrom : uint8_t { None, Home, Page, Sheet, Pull, Edge, Np };
    PressFrom press_from_ = PressFrom::None;
    int press_item_ = -1, press_rows_ = 0;
    struct PressOpen {
        PageId to = PageId::Hub;
        int key = -1, band = -1;
        bool on = false, taken = false, painted = false, owed = false, bare = true, hide_art = false;
        uint32_t gen = 0;
        PrepStamp opened, stamp;
    };
    PressOpen press_;
    int64_t press_cell_ns_ = 0;
    Layer pivrow_kept_{0, 0};
    Rect pivrow_kept_ink_;
    uint32_t pivrow_kept_ground_ = 0;
    uint32_t layer0_gen_ = 0, content_gen_ = 0, tail_gen_ = 0, pivrow_gen_ = 0, layer0_show_gen_ = 0,
             layer0_out_gen_ = 0;
    uint32_t subs_gen_ = 0;
    Layer subs_{0, 0};
    std::vector<Rect> sub_homes_, sub_srcs_;
    uint64_t subs_key_ = 0;
    bool subs_owed_ = false, subs_warm_on_ = false;
    bool np_cold_pend_ = false, np_cold_go_ = false, np_cold_knob_ = false;
    int64_t np_cold_at_ = -1;
    uint32_t lend_gen_[3] = {}, lend_seen_[3] = {}, menu_lend_ = 0;
    bool layer0_out_ = false, menu_lent_ = false, rest_tick_ = false;
    int frames_page_ = -1;
    int64_t home_show_ = -1, home_ask_ = -1;
    uint32_t layer0_ground_ = tok::key_layer, content_ground_ = tok::key_layer;
    bool movecheck_ = false, warptally_ = false, postpone_ = true, late_slices_ = false;
    uint32_t leave_cols_miss_ = 0, np_strip_gen_ = 0;
    StripCols strip_cols_;
    int np_setup_ = 0;
    std::function<long()> mem_probe_;
    mutable long room_kb_ = 0, room_used_kb_ = -1, room_avail_ = -1;
    mutable int64_t room_avail_at_ = INT64_MIN / 2;
    mutable int64_t room_at_ = INT64_MIN;
    Retarget retarget_;
    int64_t leave_read_at_ = -1;
    struct TableOwed {
        LayerBuf* b = nullptr;
        uint32_t was = 0, gen = 0;
        int y0 = kPortraitH, y1 = 0;
    };
    TableOwed table_owed_[3];
    PageId pdrag_id_ = PageId::Hub;
    bool pdrag_ = false;
    uint32_t turn_gen_ = 0, status_turn_ = 0, art_turn_ = 0;
    enum class TurnSite { Accent, Wifi, Card, Ready, Clock, Percent, Library, Bt, Nav, Art, Scan, Link, Background };
    void turn_bump(TurnSite t);
    struct WordSet {
        struct Glyph {
            uint16_t face = 0;
            uint32_t gid = 0;
            int x = 0, y = 0, at = 0, gap = 0;
            bool got = false, asked = false;
            GlyphRaster r;
        };
        struct Part {
            int x = 0;
            fx gap = 0;
        };
        struct Raster {
            int px = 0, w = 0, h = 0, pen = 0, base = 0;
            std::vector<Glyph> g;
            std::vector<Part> parts;
            std::vector<uint8_t> cov;
            MipLevel l1;
            MipBlocks b0;
            MipRuns r0, r1;
            Layer color{0, 0};
            MipLayer layer;
            int slot = -1;
            Rect cut[2];
            uint32_t cut_run = 0;
            bool cut_rest = false;
            uint64_t named = 0, drawn = 0;
            MipLayer cut_layer;
        };
        struct Job {
            Raster r[2];
            std::atomic<bool> done{false};
        };
        std::string text;
        TextStyle st;
        uint32_t move = 0, press = 0;
        bool resident = false, rest = false, page = false, ready = false, hold = false, trim = false;
        int reach = 0, reach_gap = 0, gaps = 0;
        fx left = 0;
        uint64_t seen = 0, born = 0;
        WordPath path;
        Raster r[2];
        std::shared_ptr<Job> job;
    };
    static_assert(std::is_nothrow_move_constructible_v<WordSet>, "words_ growth keeps every set's rasters in place");
    static constexpr int kWordSlots = kWordIds / 2;
    static constexpr size_t kPageWords = 4, kChildWords = 2;
    uint32_t page_words_seq_ = 0;
    static constexpr double kWordCutMargin = 4, kWordLevel0From = 31.0 / 64;
    static constexpr double kWordLevel1To = (Backend::spans() ? 49.0 : 33.0) / 64;
    static constexpr fx kWordRaster0From = kOne / 4, kWordHalfTo = 3 * kOne / 4;
    static constexpr int kWordParts = 12, kWordGapsSeen = 40, kMoveOpsMost = 32 + 2 * (Chrome::kMaxLabels + 1);
    static_assert(kMoveOpsMost + 2 * (kWordParts - 1) <= Frame::kOps, "two words in parts fit the largest move");
    static_assert(op_ids(OpFamily::MoveWord).count == 2 * (kWordParts - 1), "every word part has its op id");
    static void word_compose(WordSet::Raster* r);
    static void word_split(WordSet::Raster* rs, const std::vector<WordSet::Glyph> (&gs)[2]);
    static fx word_shift(const WordPath& p, fx gaps, fx s);
    std::vector<int> word_gaps(TextStyle st, const std::string& text);
    fx word_track(const MorphSide& small, const TextStyle& st, const MorphSide& big);
    static int word_raster(const WordSet& w, fx s, fx x);
    fx word_x(int g, int64_t t, fx s) const;
    static uint32_t word_img(const WordSet& w, int k, int level, Rect cut = Rect{});
    Rect word_cut(int g, const WordSet& w, int k, int level) const;
    static Rect word_rest_cut(const WordSet& w, int k, int level);
    void word_left(int set, PageId to);
    int64_t word_next(int g, const WordSet& w, int& k, int& level, int64_t from) const;
    int64_t word_end(int g) const;
    int word_poses(int g, int64_t t, fx (&x)[2], fx (&s)[2]) const;
    static Rect word_slot(int level = 0);
    uint16_t word_fits(int set, int k, int level);
    bool word_owed(int set);
    bool word_lacks(int cols, int rows, int level);
    bool move_word_up();
    static int slot_unit(int l);
    static int pivrow_rows();
    int word_set(int g, bool ready = true) const;
    void word_cuts(int set, int k);
    uint16_t word_id(int set, int k, int level, bool draw = false);
    bool word_of(uint16_t id, int& set, int& k, int& level) const;
    const MipLayer* word_cut_view(WordSet::Raster& r);
    void word_drop(const WordSet& w);
    void word_warm(WarmBy by, fd::Warm owner, std::vector<uint16_t>& on, const uint16_t* ids, int n);
    void words_lend();
    bool words_back();
    struct MoveCtx {
        PageId from = PageId::Hub, to = PageId::Hub;
        bool from_home = false, to_home = false;
        int item = -1, leave = 0, arrive = 1, slice = 0, slices = 2;
        uint32_t seq = 0;
        size_t leave_depth = 0;
        bool leave_owed = false, arrive_ok = false, arrive_owed = false, arrive_on = false, taken = false;
        int8_t lacks = -1;
        uint32_t landed = 0;
        bool sent_late = true, swapped = false, held = false, leave_held = false, whole = false, glyphs = false, reglyphed = false, pressed = false, word_drawn = false, start_drawn = false, leave_gradient = false, arrive_gradient = false;
        int64_t swapped_at = -1, shown = -1, t0 = 0, np_land_at = -1;
        bool sent_skip = false, let_go = false, paint_late = false;
        uint64_t np_fill_seq = UINT64_MAX;
        bool np_wait_said = false, np_land_said = false, cap_said = false, strips_said = false;
        std::string word, zoom, leave_word;
        TextStyle word_st, zoom_st, leave_word_st;
        bool morph = false, leave_sprite = false, arrive_sprite = false;
        WordPath morph_path, zoom_path, leave_path;
        bool words_in = false;
        int morph_leave = -1, morph_arrive = -1;
        int64_t morph_end = 0;
        fx word_look = kOne, light = 0, light_from = 0;
        std::string other_word;
        bool prepared = false, page_image = false, thumb = false, leave_drawn = false;
        int leave_anchor = 0;
        Layer pivrow{0, 0};
        Rect pivrow_ink, pivrow_due;
        uint32_t pivrow_ground = tok::key_layer;
        int pivrow_y = 0, pivrow_left = 0;
        bool pivrow_on = false;
        Buffer headrow{0, 0};
        uint32_t headrow_ground = 0;
        uint64_t headrow_stamp = 0;
        bool headrow_on = false, headrow_drawn = false;
        int head_keep = 0;
        uint64_t head_seq = 0;
        uint32_t head_kept = 0, head_full = 0;
        int arrive_top = 0;
        uint32_t arrive_top_gen = 0;
        std::vector<Rect> touch;
        bool touch_tail = false;
        Rect leave_line, arrive_line;
        std::vector<Rect> leave_parts;
        struct LeaveOp {
            uint16_t layer = 0;
            uint32_t ver = 0;
            Rect at;
            int dy = 0;
            bool stands = false;
            int dx = 0, a = 256;
        };
        std::vector<LeaveOp> leave_ops;
        Thumb leave_thumb;
        Rect leave_own;
        bool leave_layers = false, pin = false;
        void leave_from(MoveCtx& o)
        {
            leave_ops = std::move(o.leave_ops);
            leave_thumb = o.leave_thumb;
            leave_own = o.leave_own;
            leave_layers = o.leave_layers;
            pin = o.pin;
        }
        Layer tail{0, 0};
        bool subs_on = false;
        uint32_t tail_ground = tok::key_layer;
        int tail_y = 0, bar_x = kPortraitW, leave_bar_x = kPortraitW;
        bool tail_on = false, tail_leave = false;
        struct Fade {
            std::string text;
            TextStyle st;
            WordPath path;
            fx s = kOne, x = 0, y = 0, a = 0, rest = kOne;
        } fade[2];
        int64_t fade_at = 0;
        bool fade_live = false, leave_lit = false;
        fx ox = 0, oy = 0, zx = 0, zy = 0, zoom_pen = 0, zoom_base = 0, leave_pen = 0, leave_base = 0, peek = 0;
        Rect tile_rect;
        Image tile;
        std::vector<uint8_t> tile_mask;
        bool tile_on = false, tile_rest = false, tile_owed = false, tile_row = false;
        uint32_t tile_album = kNone;
        WarmStamp stamp, leave_stamp;
        PrepStamp resume_at;
        int resume = 0, resume_row = 0;
        uint32_t resume_gen = 0;
        bool resume_owed = false;
        int64_t paint_ns = 0, part_ns = 0;
        bool early = false;
        int touch_part = -1;
        fx touch_s = kOne, touch_ox = 0, touch_oy = 0, touch_dx = 0, touch_dy = 0;
        static constexpr int kBands = 12;
        bool rows = false, waits = false, bands_drawn = false;
        int bands = 0, leave_bands = 0, band_lead = 0, leave_lead = 0;
        int band_y[kBands + 1] = {}, leave_y[kBands + 1] = {};
        fx xa = 0, ya = 0, leave_s = kOne, leave_ox = 0, leave_oy = 0;
        int64_t done_at = -1, slice_top = 0, np_whole_at = -1, page_wait_at = -1;
        bool page_short = false, page_fades = false;
        MorphSide::Kind leave_kind = MorphSide::Kind::Header, arrive_kind = MorphSide::Kind::Header;
        std::string row_text;
        TextStyle row_st;
        fx row_x = 0, row_y = 0, row_look = kOne;
        int row_bottom = kPortraitH, row_right = kPortraitW;
        PageId hide_page = PageId::Hub;
        int hide_row = -1;
        Op pan[4];
        int pan_n = 0;
        fx pan_a = 0;
        bool pan_front = false;
        fx tile_s = kOne, tile_x = 0, tile_y = 0;
        bool tile_live = false;
        Image tile_img;
        std::vector<uint8_t> tile_keep;
        int64_t np_shift = 0;
        bool np = false, leave_opaque = false, arrive_opaque = false, np_whole = false, np_late = false;
        bool np_nav = false, np_later = false, np_missed = false, np_bound = false;
        NavBar::Look np_nav_look;
        NpForm np_form = NpForm::Page;
        NpLeave np_leave = NpLeave::Pane;
        int np_from = 0, np_slice = 0, np_slices = 2, np_per = 1, np_hinge = 0, np_eye = 0, np_in_eye = 0, np_in_d = 1,
            np_paned = 1, np_d = 1, np_pd = 1, np_peye = 0, np_cx = 0, np_qp_hinge = 0, np_qp_d = 1, np_qp_eye = 0,
            np_qp_cx = 0, np_peek_hinge = 0, np_peek_d = 1, np_peek_eye = 0, np_heye = 0;
        bool np_home_eye = false;
        Rect np_pane, np_col1, np_col2, np_src, np_pane_src, np_peek_r, np_ring, np_ticks, np_status,
            np_reach;
        Rect np_peek_cut[2];
        Rect np_part[NowPlaying::kParts];
        bool np_mask_tick = false, np_ring_owed = false, np_strips_owed = false, np_pct = false;
        bool np_glyph_due = false, np_glyph_home = false, np_strips_glyph = false;
        Rect np_glyph_r, np_leave_r, np_reband_r, np_reband_lv;
        std::vector<Rect> np_glyph_q, np_leave_q, np_cut;
        int np_reband_n = 0;
        int64_t np_leave_at = 0, np_reband_at = -1;
        bool np_leave_lyrics_off = false;
        std::vector<int> np_faces;
        uint32_t np_rebands = 0;
        int np_vol = -1;
        BatteryLook np_bat{-1};
        std::string np_clock;
        struct NpPiece {
            Rect src;
            uint16_t layer = 0;
            InkRole role = InkRole::Plane;
            uint8_t part = 0, band = 0;
        };
        struct NpStrip {
            Rect at;
            int row = 0, key = 0;
            uint32_t gen = 0;
            bool due = false;
        };
        std::vector<NpPiece> np_pieces;
        std::vector<NpStrip> np_strips;
        Layer np_strip{0, 0};
        std::vector<Rect> np_cuts, np_owed, np_cut_rows;
        std::vector<int> np_lead;
        bool np_cut_t8 = false;
        uint32_t np_pieces_gen = 0;
        int np_z[4] = {};
        int np_part_a[NowPlaying::kParts] = {};
        bool np_said = false, np_cap_said = false, np_gen_said = false, np_stray_said = false, np_strips_said = false;
        std::vector<Rect> np_bands, np_lbands;
        InkRecs np_tiles;
        std::vector<Part> np_legs, np_lparts;
        bool np_artist = false, np_pg = false;
        bool subs_drawn = false;
        std::vector<Rect> sub_bands, sub_ink;
        uint32_t sub_gen = 0;
    };
    static_assert(kMoveNpEnd - kMoveNpUnder == 4 + MoveCtx::kBands,
                  "the T8 page parts are the header, the album artist and title lines, the head and the bands");
    struct OverSrc : FrameSources {
        App* app = nullptr;
        LayerBuf* panel = nullptr;
        bool layer(uint16_t id, LayerRef& r) const override;
        bool strip(uint16_t id, int row, uint32_t& rgb, int& a) const override;
        bool rects(uint16_t id, const Rect*& out, int& n) const override;
        bool extent(uint16_t id, PaintedExt& e) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
        bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const override;
        int damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const override;
    };
    OverSrc over_src_;
    Frame over_fr_;
    struct MoveSrc : FrameSources {
        App* app = nullptr;
        bool layer(uint16_t id, LayerRef& r) const override;
        bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const override;
        int damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const override;
        bool strip(uint16_t id, int row, uint32_t& rgb, int& a) const override;
        bool extent(uint16_t id, PaintedExt& e) const override;
    };
    PageMove move_;
    MoveForms forms_ = MoveForms::board();
    MoveCtx mv_;
    uint32_t tile_album(const MoveCtx& m) const;
    void move_tile_art(MoveCtx& m);
    void tile_now();
    void tile_free();
    void tile_landed();
    int page_bands(PageId id, int* y, int& lead);
    void band_leave(MoveCtx& m);
    void part_leave(MoveCtx& m);
    MoveKind push_kind(PageId from, PageId to, MoveCtx& req, int64_t now);
    bool grid_flies(PageId from, PageId to, Rect& tile, fx& press, int64_t now);
    MoveKind pop_kind(PageId from, PageId to, const StackEntry& e);
    MoveKind albcol_push_kind(PageId from, PageId to, MoveCtx& req, int64_t now);
    MoveKind albcol_pop_kind(PageId from, PageId to, const StackEntry& e);
    bool has_cover(uint32_t album) const;
    void albcol_entry(StackEntry& e, const MoveCtx& req);
    void albcol_tile_ends(MoveKind k, MoveCtx& m, MoveEnds& e);
    void albcol_word(MoveCtx& m, MoveEnds& e, PageId page, bool grow, bool hold);
    bool albcol_cell(PageId id, uint32_t album, Rect& r);
    void albcol_hide(PageId id);
    void albcol_hide_clear();
    void albcol_remap(const AlbumMoves& moves);
    bool word_ends(MoveKind k, MoveCtx& m, MoveEnds& e);
    void leave_head(PageId from, const char* word, MoveCtx& m, MoveEnds& e);
    bool np_ends(MoveKind k, MoveCtx& m, MoveEnds& e);
    NpCuts np_cuts(bool t8, MoveCtx& m);
    enum class PageForm : uint8_t { Clock, Fill, Odd, Plain, Late, Flat };
#ifdef FD_ALSA
    static constexpr PageForm page_form_ = PageForm::Clock;
#else
    PageForm page_form_ = PageForm::Fill;
    int shot_ranges_ = 0, shot_ranges_whole_ = 0;
#endif
    struct PgInk {
        InkRec rec;
        int y = 0, x0 = 0, x1 = 0;
        bool full = false;
        std::vector<ColSpan> ink, run;

        bool owed() const { return y < rec.box.y1; }
    };
    struct PgPart {
        Rect src;
        uint16_t layer = 0;
        InkRole role = InkRole::Plane;
        uint8_t band = 0;
        bool full = false;
    };
    struct PageTurn {
        InkRecs recs;
        std::vector<PgInk> inks;
        std::vector<MoveCtx::NpPiece> pieces;
        std::vector<MoveCtx::NpStrip> strips;
        std::vector<Rect> cuts, gaps;
        std::vector<PgPart> parts;
        std::vector<size_t> lands;
        Layer strip{0, 0};
        uint32_t inks_gen = 0, pieces_gen = 0, covers = 0, base = 0;
        bool whole = false;
        PrepStamp stamp;
        uint64_t line = 0;
        int64_t sliced = -1, last_ms = 0, at = 0;
        int first = -1, seen = 0, thumb = 0;
        PageId id = PageId::Hub;
        std::vector<Rect> bands;
        Rect lit, fresh;
        NavBar::Look look;
        bool nav = false;
        bool landed = false, said = false, cap_said = false, gen_said = false, stray_said = false, strips_said = false,
             ops_said = false, ground_said = false;
    };
    PageTurn page_turn_;
    struct PgTally {
        int64_t frame = -1, spent = 0, was = 0, cuts = 0;
        int scans = 0;
    };
    PgTally pg_tally_;
    InkCols::Band pg_band_;
    int64_t pg_cut_ns_ = 0;
    uint32_t pg_strip_gen_ = 0;
    void tile_retarget(PageMove& n);
    template <class F> void page_scrolls(PageId id, F&& f);
    void scroll_land_move(MoveCtx& m);
    void scroll_unpark(bool next);
    MoveSrc move_src_;
    Frame move_fr_;
    bool move_ok_ = true, move_held_ = false, retargeting_ = false, retarget_still_ = false, prewarmed_ = false;
    int64_t move_held_at_ = -1;
    struct HoldNote {
        int64_t at = -1, stood = 0;
        uint64_t seq = 0;
        uint32_t run = 0;
        PageId page = PageId::Hub;
        bool back = false;
    };
    HoldNote move_hold_, piv_hold_, over_hold_;
    int64_t over_hold_key_ = 0;
    int64_t hold_later(const HoldNote& n, int64_t at, int64_t start) const;
    int64_t focus_at_ = 0;
    LayerBuf content_;
    InkRecs content_recs_;
    std::vector<WordSet> words_;
    uint32_t rest_seq_ = 0, rest_face_gen_ = 0;
    bool rest_skip_ = false;
    bool rest_fail_ = false;
    int word_ids_most_ = 0, word_sets_most_ = 0, word_slots_most_ = 0;
    uint64_t word_slot_drawn_[kWordSlots] = {};
    std::vector<uint16_t> prep_words_, rest_words_, move_words_, words_lent_;
    bool word_build(WordSet& w, bool now = false);
    const MipLayer* word_layer(int set, fx s, fx x, int& raster);
    const MipLayer* word_view(WordSet::Raster& r);
    uint32_t move_renders_ = 0, move_reglyphs_ = 0, move_slices_ = 0, word_builds_ = 0, move_seq_ = 0;
    uint32_t rest_builds_ = 0;
    uint64_t rest_title_ = 0, rest_next_ = 0;
    int64_t np_slice_ns_ = 0;
    std::vector<Icon> icons_;
    size_t icon_at_ = 0, icon_press_at_ = 0;
    std::deque<Warm> warm_now_, warm_idle_;
    TextHold toast_hold_, np_hold_, pd_hold_, auto_hold_, play_hold_, fail_hold_;
    struct FailToast {
        uint32_t seen = 0, card_seen = 0, shows = 0, added = 0;
        FailWords owed, held, shown;
        int64_t end = -1;
        bool up = false, wait = false, swap = false, mounted = false;
    };
    FailToast fail_;
    bool track_toast_owed_ = false, track_owed_phone_ = false;
    std::string track_owed_artist_, track_owed_title_;
    bool np_hold_next_ = false;
    std::string hold_artist_, hold_title_, pd_held_, warm_pd_, warm_phone_;
    size_t warm_lyr_n_ = 0;
    int64_t np_hold_since_ = 0, hold_at_ = -1, warm_pass_ns_ = 0, warm_step_ns_ = 0, warm_now_ns_ = 0;
    uint32_t hold_shows_ = 0;
    bool holds_off_ = false, hold_posted_ = true, preloaded_ = false, faces_warmed_ = false, on_hub_ = false;
    bool edges_left_ = true;
    int64_t edge_idle_at_ = 0;
    uint32_t warm_cur_ = kNone, warm_next_ = kNone, warm_build_ = kNone, warm_rev_ = 0, warm_lyr_track_ = kNone;
    uint32_t warm_tracks_ = 0;
    int warm_line_ = -2;
    bool warm_lyr_shown_ = false;
    std::function<int64_t()> warm_clock_;
    MipRing qp1_;
    MipLevel menu1_, mark1_;
    uint32_t menu1_gen_ = 1, pan_ring_gen_ = 1, mark_gen_ = 1, qp1_gen_ = 1, qp1_ver_ = 0;
    struct QpPv {
        int page = 0;
        uint32_t ver = 0;
    } qp1_pv_[3];
    int qp1_pvn_ = 0;
    DamageLog menu_log_[2];
    MipLayer rm_, rq_;
    MipBlocks menu0_;
    MipScratch mip_sc_;
    MipLayer lm_, lr_, lk_;
    Layer ring_{0, 0}, mark_{0, 0};
    Rect mark_at_{};
    uint32_t mark_built_ = 0;
    bool mark_ok_ = false;
    Rect ring_at_{};
    bool ring_built_ = false, ring_lit_ = false;
    Layer np_ring_{0, 0}, np_ticks_{0, 0}, np_status_{0, 0};
    uint32_t band_d0_ = 0, band_def_[kBandKinds] = {};
    int band_kind_ = BandNp;
    static constexpr int kUnderRows = 36;
    struct UnderKey {
        uint32_t serial = 0;
        PrepStamp stamp;
        uint64_t frame = 0;
        int first = 0, n = -1, count = 0;
        uint64_t rows[kUnderRows] = {};
    };
    void np_page_stamps(PageId id, UnderKey& k);
    void np_page_hold(PageId id, uint32_t serial, const UnderKey* built = nullptr);
    bool np_page_rows(PageId id, uint32_t serial, UnderKey& k, bool& built);
    UnderKey np_page_held_;
    Rect np_page_glyph_, np_page_drew_;
    int64_t np_page_retry_at_ = -1, np_page_from_ = -1;
    DamageLog pg_log_, pg_strip_log_;
    LayerBuf pg_{1, 1};
    Rect pg_owed_;
    uint32_t pg_gen_ = 0, pg_ground_ = tok::key_layer;
    bool np_under_on_ = false, np_ahead_ = false;
    int np_ahead_on_ = 0;
    bool pg_on_ = false, pg_warm_on_ = false;
    uint32_t entry_serial_ = 0;
#ifdef FD_GL
    Presenter* gpu_p_ = nullptr;
    int64_t gpu_ahead_at_ = -1;
    bool menu_master_ = true, shot_gpu_off_ = false, up_probe_on_ = false;
    bool fold_on_ = true;
    const FrameSources* gpu_show_src_ = nullptr;
    bool qp_art_latch_ = true;
    struct UpProbe {
        int64_t render_ns = 0, upload_ns = 0, bytes = 0;
    };
    std::vector<UpProbe> up_probe_[2][(int)MoveKind::None + 1];
    uint32_t up_ver_ = 0;
    int64_t up_arrive_ns_ = 0;
    void up_probe(LayerBuf& b, int64_t render_ns, bool arrive);
    void np_slice_after();
    void np_t8_slices(int n);
    void np_pane_up(uint16_t layer, int64_t& budget);
    bool np_home_late();
    Twins twins_;
    GpuLayer gpu_panel_;
    Rect panel_id_r_;
    uint32_t panel_id_gen_ = 0, panel_id_seq_ = 0;
    uint16_t panel_id_ = 0;
    static constexpr uint32_t kPullVer0 = 1u << 31;
    PullDown pull_rest_;
    DamageLog pull_log_;
    uint32_t pull_ver_ = kPullVer0, pull_gen_ = 0, pull_named_ = 0, pull_panel_ = 0, pull_shape_ = kPullVer0;
    bool pull_ready_ = false, pull_said_ = false;
    GpuLayer gpu_mv_[(int)gl::RowTail - (int)gl::Toast];
    HudPut hud_put_[4];
    mutable uint32_t hud_used_[4] = {};
    uint64_t shot_hud_seq_ = 0;
    uint16_t word_due_[4] = {};
    int word_dues_ = 0;
    LayerBuf leave_twin_;
    int np_page_focus_ = -1;
    uint32_t tile_said_ = 0;
    const char* tile_how_ = "kept";
    int tile_press_ = 0;
    bool press_tile_ = false;
    uint32_t leave_twin_ground_ = tok::key_layer;
    Buffer* shot_land_ = nullptr;
    int64_t shot_spare_ = -1;
    uint32_t ring_gen_ = 0, ticks_gen_ = 0, status_gen_ = 0;
    std::unique_ptr<Frame> np_snap_fr_;
    mutable std::unique_ptr<Frame> np_ops_fr_, np_bare_fr_, np_apart_fr_;
    mutable int64_t np_ops_at_ = -1;
    mutable uint32_t np_ops_gen_ = 0, np_ops_ver_ = 0, np_near_seq_ = 0, np_near_ver_ = 0;
    mutable bool np_near_ = false;
    bool np_snap_ok_ = false, shot_np_nosnap_ = false;
    uint32_t np_snap_directs_ = 0, np_snap_seq_ = 0, np_snap_id_ = 0, np_snap_ver_ = 0;
    struct PullSnap {
        std::unique_ptr<Frame> fr, next, cmp;
        const FrameSources* src = nullptr;
        const FrameSources* fsrc = nullptr;
        int64_t t = -1, at = -1, said = -1;
        uint32_t id = 0, ver = 0, seq = 0, lost = 0, named = 0, label = 0, under = 0, directs = 0, at_directs = 0;
        uint32_t shown = 0, kept = 0, scr = 0, card = 0, page = 0, next_directs = 0;
        int64_t born = 0;
        Rect live, d;
        int key = 0;
        const char* base = "";
        bool ok = false, due = false, drawn = false, last = false, np = false, moved = false, failed = false;
    } pull_snap_;
    void pull_snap_say(const char* at, uint32_t seq) const;
    uint64_t warmed_key_ = 0, np_t8_key_ = 0;
    uint32_t np_leave_serial_ = 0;
    bool np_leave_twin_ = false;
    uint32_t warmed_gen_ = 0, np_t8_gen_ = 0;
    bool np_delta_ok_ = false, np_snap_failed_ = false;
    uint32_t np_seen_sig_ = 0;
    struct NpStage {
        static constexpr int kParts = 2, kSteps = board::kGlUpSpans > 0 ? kParts + 1 : kParts;
        int step = 0;
        bool leave_owed = false, snapped = false, snap_ran = false, took = false, snap_took = false, parts = false;
        uint32_t gen = 0, bare = 0, scheme = 0, accent = 0;
        const char* miss = "nostage";
        int64_t ns[kParts + 1] = {};
        MoveCtx m;
    } np_stage_;
    bool np_stage_hold() const;
    bool np_stage_due() const;
    void np_stage_tick();
    bool np_stage_take(bool& leave_owed);
    bool np_stage_parts(MoveCtx& m);
    void np_stage_end();
    bool warmed_on_ = false, home_delta_ok_ = false;
    std::vector<Rect> np_rows_owed_, home_owed_, np_band_owed_;
    struct HomeCheck {
        uint32_t l0 = 0, twin = 0, serial = 0;
        int y = 0, slices = 0;
        int64_t ns = 0;
        bool same = true;
    } home_check_;
    struct ArrivePin {
        bool on = false, bare = false;
        PageId page = PageId::Np;
        size_t depth = 0;
        uint64_t key = 0;
        uint32_t shows = 0;
        int focus = -1;
        GpuLayer l;
        std::vector<uint32_t> ink;
    } pin_;
    int np_band_skips_ = 0;
    int64_t np_band_bytes_ = 0;
    uint32_t np_band_sent_ = 0;
    int64_t gpu_first_tick_ = kGpuFirstTick, gpu_rest_tick_ = kGpuRestTick;
    uint32_t ahead_hud_ = 0, ahead_page_ = 0, ahead_np_ = 0;
    uint32_t content_ver_ = 0, leave_ver_ = 0;
    int content_rows_ = 0, leave_rows_ = 0, prep_row_ = -1, gprep_holds_ = 0;
    bool twin_on_ = false, rest_stepped_ = false, gprep_on_ = false;
    PageId twin_page_ = PageId::Hub, gprep_to_ = PageId::Hub;
    LayerBuf over_scr_{0, 0};
    uint32_t peek_gen_ = 0;
    bool pane_arrive_key();
#ifndef FD_ALSA
    int64_t shot_pt_ = -1;
    fx shot_t_ = 0;
    std::vector<std::unique_ptr<std::string>> shot_subs_;
#endif
#else
    static constexpr bool pane_arrive_key() { return true; }
    static constexpr bool np_stage_take(bool&) { return false; }
    static constexpr bool np_stage_parts(MoveCtx&) { return false; }
    static constexpr void np_stage_end() {}
#endif
    bool toast_tailed_ = false, cpu_ok_ = true;
    struct ToastSrc : FrameSources {
        App* app = nullptr;
        bool extent(uint16_t id, PaintedExt& e) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
    };
    struct ToastKey {
        std::string text;
        int h = -1;
        fx lit = -1;
    };
    ToastSrc toast_src_;
    NpSrc np_rest_src_;
    struct SysSrc : FrameSources {
        App* app = nullptr;
        bool layer(uint16_t id, LayerRef& r) const override;
        bool strip(uint16_t id, int row, uint32_t& rgb, int& a) const override;
        bool extent(uint16_t id, PaintedExt& e) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
    };
    SysSrc sys_src_;
    std::string sys_head_key_, sys_line_key_, sys_row_key_;
    mutable TextBlock sys_block_;
    mutable std::string sys_block_s_;
    mutable int sys_block_px_ = 0;
    mutable bool sys_block_ready_ = false;
    uint64_t sys_look_ = 0;
    uint32_t sys_head_ver_ = 0, sys_line_ver_ = 0, sys_row_ver_ = 0, sys_ground_ver_ = 0, boot_ver_ = 0,
             boot_ready_ver_ = 0, boot_seq_ = 0;
    int boot_slot_ = 0;
    Buffer sys_ground_{1, kPortraitH};
    struct PivotSrc : FrameSources {
        App* app = nullptr;
        bool layer(uint16_t id, LayerRef& r) const override;
        bool strip(uint16_t id, int row, uint32_t& rgb, int& a) const override;
        bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const override;
        int damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const override;
        bool damage_base(uint16_t id, Rect& r, uint32_t& v) const override;
        bool extent(uint16_t id, PaintedExt& e) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
    };
    struct PivStrip {
        uint64_t key = 0;
        PageId page = PageId::Hub;
        int layout = -1, travel = 0, row = 0;
        uint32_t ver = 0, used = 0;
        int h = 1;
    };
    PivotSrc pivot_src_;
    PivStrip piv_strip_[6];
    uint16_t piv_strip_gen_[6] = {};
    struct PivHead {
        uint64_t key = 0;
        PageId page = PageId::Hub;
        bool on = false;
        uint32_t ver = 0, used = 0;
    };
    PivHead piv_head_[2];
    uint32_t piv_ver_ = 0, piv_use_ = 0, pivot_in_gen_ = 0;
    PaneSeen piv_seen_;
    PaneMark pane_mark_[2];
    AlbumMark alb_mark_;
    AlbumBand alb_w7_, alb_press_;
    Rect alb_at_[(int)AlbumRaster::Count];
    bool alb_shown_ = false;
    pos64 alb_shown_off_ = 0;
    int64_t alb_halo_at_ = -1, alb_said_at_ = -1;
    int alb_h_ = 0, alb_v0_ = 0;
    uint64_t alb_art_id_ = kNone;
    int alb_art_px_ = 0;
    bool alb_art_shown_ = false, alb_live_ = false, alb_gpu_ = false, alb_start_ = false;
    bool alb_owed_ = true, alb_lag_on_ = false, alb_due_ = false, alb_warm_on_ = false, alb_last_ = false;
    enum class AlbTail : uint8_t { None, Moving, Still } alb_tail_ = AlbTail::None;
    AlbumQuads alb_lag_q_;
    pos64 alb_lag_off_ = 0;
    uint32_t alb_run_ = 0, alb_rows_ = 0, alb_w7n_ = 0, alb_pressn_ = 0;
    uint64_t alb_rev_ = 0;
    int64_t alb_retry_at_ = -1;
    bool alb_owed_text_ = false, alb_apart_ = false, alb_misfit_ = false;
    uint64_t alb_text_key_ = 0;
    uint32_t alb_text_ver_ = 0, alb_text_of_ = 0;
    std::vector<uint8_t> alb_text_cov_;
    uint32_t alb_landed_ = 0;
    struct PaneAt {
        uint32_t gen = 0;
        int64_t at = 0;
    } pane_at_[3];
    struct BlockMark {
        PageId page = PageId::Np;
        uint64_t block = 0, focus = 0;
        uint32_t gen = 0;
        bool on = false, focus_on = false;
        Rect name{};
    };
    BlockMark blk_mark_[2];
    int64_t blk_retry_at_ = -1;
    uint32_t blk_writes_ = 0;
#ifndef FD_ALSA
    int shot_block_owe_ = 0;
#endif
    uint32_t over_seq_ = 0;
    DamageLog piv_log_[2];
    uint32_t piv_lver_ = 0, piv_lgen_ = 0, piv_lseen_ = 0, pane_gen_ = 0;
    bool pane_warm_on_ = false;
    void pane_warm(bool lock = false);
    void pane_close();
    bool piv_took_ = false;
    uint32_t piv_early_run_ = 0;
    bool piv_early_on_ = false;
    uint32_t pane_keyed_gen_ = 0;
#ifdef FD_GL
    uint64_t over_land_seq_ = 0;
    uint32_t piv_enter_run_ = 0, piv_start_run_ = 0;
    struct PivHooks : FrameHooks {
        App& a;
        uint16_t leave = 0;
        uint16_t in = 0;
        bool enter = false, rises = false, ahead = false;
        bool album = false, stands = false, start = false;
        int64_t over = 0;
        uint32_t run = 0;
        explicit PivHooks(App& app) : a(app) {}
        void posted(uint32_t) override { a.piv_start_run_ = run ? run : a.piv_start_run_; }
        int land(uint16_t* keys, int cap) override;
        void first(Presenter& p, int64_t& budget) override;
        bool owed(Presenter& p, int64_t& budget) override;
        void after(Presenter& p, int64_t& budget) override;
        bool holds(WarmBy by) const override;
    };
    bool pivot_source(const Op& o, GlSrc& s) const;
    static int pivot_role(uint16_t layer);
    GpuLayer* pivot_gpu(int role);
    const GpuLayer* pivot_gpu(int role) const;
    void pivot_bind(const Frame& f, uint16_t in);
    void pane_bind();
    bool pane_put(int k, int64_t& budget, bool named = false);
    int pivot_rest_pane() const;
    int pivot_hold_pane() const;
    bool pivot_hold_lag() const;
    void pivot_hold_put(int64_t& budget);
    void list_copy(int least);
    int64_t pane_prep(int k, int64_t budget);
    bool album_rest(int64_t& budget);
    bool album_lag() const;
    int pivot_target(PageId id, int target, int fslot);
    void pivot_declare(PageId id, int target, int fslot);
    bool pivot_rest(int64_t& budget);
    void pivot_ahead(int64_t& budget, bool start);
    bool chrome_ready() const;
    bool chrome_lag() const;
    struct ChromeRest {
        PageId page = PageId::Np;
        int act = -1, n = 0;
        uint16_t ls[7] = {};
        uint32_t ver[7] = {};
        uint32_t ground = 0;
    };
    ChromeRest chrome_rest_;
    int chrome_layers(PageId id, uint16_t* ls, int cap);
    int piv_rest_slot_ = -1, piv_rest_head_ = -1;
    bool over_landing_ = false, over_kept_ = false;
#endif
    bool over_land_ = false;
    struct WbRest {
        static constexpr bool kRestFrame = true;
        App& a;
        bool content_due(int64_t now) const
        {
            (void)now;
            return a.wb_dirty_;
        }
        bool rest_busy(int64_t now) const
        {
            (void)now;
            return false;
        }
        Thumb rest_thumb(int64_t now)
        {
            (void)now;
            return {};
        }
        void set_twin(bool on) { (void)on; }
        void set_rest(bool on) { (void)on; }
    };
    struct RescanRest {
        static constexpr bool kRestFrame = true;
        App& a;
        bool content_due(int64_t now) const { return band_text_due(a.rescan_band_, now, a.rescan_step()); }
        bool rest_busy(int64_t now) const
        {
            (void)now;
            return false;
        }
        Thumb rest_thumb(int64_t now)
        {
            (void)now;
            return {};
        }
        void set_twin(bool on) { (void)on; }
        void set_rest(bool on) { a.rescan_rest_ = on; }
    };
    template <class F> bool with_rest_page(PageId id, F&& f)
    {
        auto go = [&](auto& pg) {
            constexpr bool on = kRestFramed<std::decay_t<decltype(pg)>>;
            if constexpr (on)
                f(pg);
            return on;
        };
        switch (id) {
        case PageId::Hub:
        case PageId::Search:
        case PageId::SearchHits:
        case PageId::Books:
            return go(hub_at(id));
        case PageId::Artist:
            return go(artist_);
        case PageId::Album:
            return go(album_);
        case PageId::AlbumCol:
            return go(albcol_);
        case PageId::Queue:
            return go(queue_);
        case PageId::Playlists:
            return go(playlists_);
        case PageId::Radio:
            return go(air_page_);
        case PageId::History:
            return go(history_);
        case PageId::List:
            return go(list_page_);
        case PageId::Stream:
            return go(stream_page_);
        case PageId::Apps:
            return go(apps_page_);
        case PageId::Service:
            return go(svc_page_);
        case PageId::SvcArtist:
            return go(svc_artist_);
        case PageId::SvcAlbum:
            return go(svc_album_);
        case PageId::SvcLogin:
            return go(svc_login_);
        case PageId::Settings:
            return go(settings_);
        case PageId::Eq:
            return go(eq_);
        case PageId::Bt:
            return go(bt_page_);
        case PageId::UsbDac:
            return go(usb_dac_page_);
        case PageId::Led:
            return go(led_page_);
        case PageId::Web:
            return go(web_page_);
        case PageId::Stats:
            return go(stats_page_);
        case PageId::Sync:
            return go(sync_page_);
        case PageId::FirstStart:
            return go(first_page_);
        case PageId::Wifi:
            return go(wifi_page_);
        case PageId::CompanionPair:
            return go(pair_page_);
        case PageId::Wb: {
            WbRest w{*this};
            return go(w);
        }
        case PageId::Rescan: {
            RescanRest r{*this};
            return go(r);
        }
        default:
            return false;
        }
    }
    template <class F> bool with_list_page(PageId id, F&& f)
    {
        bool on = false;
        if (!album_on(id))
            with_rest_page(id, [&](auto& pg) {
                if constexpr (kListPaged<std::decay_t<decltype(pg)>>) {
                    on = true;
                    f(pg);
                }
            });
        return on;
    }
    bool rest_admits(PageId id) const;
    struct RestSrc : FrameSources {
        App* app = nullptr;
        bool strip(uint16_t id, int row, uint32_t& rgb, int& a) const override;
        bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const override;
        int damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const override;
        bool extent(uint16_t id, PaintedExt& e) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
        bool covers(uint16_t id) const override { return id == kListInk || id == kJumpLetter; }
        Painted cover(uint16_t id, uint32_t v, uint8_t* rows, int stride, Rect clip, int ox, int oy) const override;
    };
    RestSrc rest_src_;
    struct NavSrc : FrameSources {
        App* app = nullptr;
        bool extent(uint16_t id, PaintedExt& e) const override;
        bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const override;
        int damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
    };
    NavSrc nav_src_;
    DamageLog rest_log_;
    uint32_t rest_ver_ = 1, rest_shown_ = 0, rest_gen_ = 0, rest_gens_ = 0;
    PageId rest_id_ = PageId::Np;
    size_t rest_depth_ = 0;
    uint32_t rest_hold_ = 0;
    std::vector<MoveCtx::LeaveOp> piv_leave_;
    int piv_leave_from_ = -1;
    bool rest_hold_piv_ = false, leave_takes_ = false;
    uint64_t rest_key_ = 0;
    int64_t rest_at_ = 0;
    struct ArtStamp {
        bool on = false;
        std::vector<std::pair<uint64_t, uint64_t>> cells, was;
    } rest_art_;
    struct RingPulse {
        PairingDraw* draw = nullptr;
        RingAt at;
        fx scale = kOne;
        int sweep = 0;
        bool on = false;
    };
    RingPulse ring_pulse(PageId id, int64_t now);
    void ring_hide(PageId id, bool on);
    void ring_back(int64_t now);
    bool ring_hidden(PageId id) const;
    uint32_t pulse_from_ = 0, pulse_to_ = 0;
    fx press_scale_ = kOne;
    bool press_ringless_ = false;
    int strip_at_ = 0;
    int strip_at(PageId id, int64_t now);
    bool rest_flat_ = false, rest_due_ = false, rest_wait_ = false, rest_warm_on_ = false, rest_switch_ = false;
    bool rest_switch_on_ = false, rest_arrive_ = false, rest_warm_under_ = false, rest_warm_lone_ = false;
    bool rest_warm_text_ = false;
    bool rest_pair_ = false;
    uint32_t rest_prev_ = 0, rest_said_ver_ = 0;
    Painted rest_said_ = Painted::Done;
    struct RestLook {
        int rest = -1, row = -1, col = 0, ring = -1;
        bool operator!=(const RestLook& o) const { return rest != o.rest || row != o.row || col != o.col; }
    };
    RestLook rest_look_, rest_prev_look_;
    struct PressPart {
        int row = -1, glow = 0, a = 0;
        bool up = false, layer = false, lit = false, arc = false, ready = false;
        uint64_t key = 0, geo = 0, whole_geo = 0;
        uint32_t ver = 0, whole_ver = 0;
        Rect r, clip, title, part[2], cut;
        int part_a[2] = {};
        std::vector<GlowText> t;
        size_t n = 0;
        RingAt ring[kPressRings];
        Rect ring_r[kPressRings];
        int ring_a[kPressRings] = {}, rings = 0;
        GlowRec g;
        RestLook look;
        int step = -1, fade = -1;
        fx mix = 0;
        bool list = false, still = false, rows = false, pulse = false;
        uint32_t seq = 0;
        uint64_t base = 0;
        int64_t at = -1;
    };
    struct PressRow {
        Rect box, test, title, strip[3];
        fx live = 0, at = 0, hi = 0, lo = 0, tl = 0, fill = 0, slive[3] = {}, sat[3] = {};
        int strips = 0, ta = 0;
        uint64_t what = 0, ink = 0;
        bool up = false, hide = false, lit = false, tq = false, titled = false;
    };
    std::vector<Rect> press_holes_;
    PressPart press_part_[kPartsAll];
    TileText press_text_;
    std::vector<GlowText> press_glow_;
    struct HideTest {
        uint64_t key = 0;
        bool strip = false, owed = false;
        uint32_t owe = 0;
    };
    HideTest hide_tests_[4];
    int hide_next_ = 0;
    struct InkBox {
        uint64_t key = 0;
        Rect box;
        bool kept = false, whole = false;
    };
    InkBox ink_boxes_[40];
    int ink_next_ = 0;
    std::vector<Pix> hide_px_;
    std::vector<uint8_t> hide_m_;
    uint16_t press_warm_ids_[kPressParts + kListSteps] = {};
    uint16_t press_list_ids_[kPressParts + 1] = {};
    int press_list_n_ = 0;
    int press_warm_n_ = 0;
    uint16_t lift_warm_ids_[kLiftRows] = {};
    int lift_warm_n_ = 0;
    fd::Warm lift_warm_by_ = fd::Warm::Press;
    bool press_short_ = false, press_hand_ = false;
    Rect press_ring_was_, press_ring_;
    Coverage press_arc_;
    int press_arc_d_ = 0, press_arc_stroke_ = 0, press_arc_sweep_ = 0;
    ListView* press_list(PageId id);
    DetailPage* rest_detail(PageId id);
    int rest_ring(PageId id);
    Rect ring_owed(PageId id, int64_t now);
    Rect press_body(PageId id);
    template <class V> int press_rows_in(V& v, int64_t now, int rest, int* rows);
    bool press_due(PageId id, int64_t now);
    int press_ring(PageId id, ListView* v, int count, int64_t now, const RestLook& named, RingAt& row, fx& row_lit,
                   int& rr, RingAt* at, fx* lit);
    Rect press_ink_box(const GlowText& t);
    void press_parts(PageId id, int64_t now, uint32_t qv, bool list = false);
    template <class V> void press_parts_on(PageId id, V* v, int64_t now, uint32_t qv, bool list);
    bool press_step_row(PageId id, ListView& v, int r, int64_t now, const RestLook& named, Rect body, PressRow& pr,
                        bool drawn = true);
    Rect tile_title_rows(DetailPage& d, ListView& v, int r, int64_t now);
    bool press_tile_row(DetailPage& d, ListView& v, int r, int64_t now, const RestLook& named, Rect band,
                        PressRow& pr);
    bool press_step_row(PageId id, SettingsPage& s, int r, int64_t now, const RestLook& named, Rect body,
                        PressRow& pr);
    bool press_glow_row(PageId id, ListView& v, int g, int64_t now, std::vector<GlowText>& t, size_t& n, Rect& clip,
                        int& a);
    bool press_glow_row(PageId id, SettingsPage& s, int g, int64_t now, std::vector<GlowText>& t, size_t& n, Rect& clip,
                        int& a);
    template <class V>
    bool press_step_row(PageId id, V& e, int r, int64_t now, const RestLook& named, Rect body, PressRow& pr,
                        bool list = false);
    template <class V>
    bool press_glow_row(PageId id, V& e, int g, int64_t now, std::vector<GlowText>& t, size_t& n, Rect& clip, int& a);
    template <class V> const SettingsParts& press_set_parts(V& s, int r);
    struct SetParts {
        int row = -1, top = 0;
        uint32_t pass = 0;
        SettingsParts p;
    };
    SetParts set_parts_[8];
    uint32_t parts_pass_ = 0;
    uint32_t press_shown_ver(int k) const;
    void press_ops(Frame& f, int view, Rect clip, bool fixed = false) const;
    void press_warm(const uint16_t* ids, int n);
    void lift_warm(bool on, fd::Warm by);
    bool press_hide(PageId id, int row, Rect box, uint64_t what, const RestLook& look);
    void press_chrome_drew();
    void press_drew(PageId id, int64_t now);
    Painted press_content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a);
    Painted rest_render(Canvas& c, PageId pg, const RestLook& look, int step, bool up, int hide, bool lit = false,
                        int64_t at = -1);
    Rect rest_focus_box(PageId id, ListView& v, int row, int col);
    bool rest_focus_ring(PageId id, ListView& v, int row, Rect& box);
    template <class V>
    void look_rects(PageId id, V& v, const RestLook& at, const RestLook& to, Rect* parts, int& n, Rect* spans, int& ns);
    uint32_t ground_ver(bool flat) const;
    uint32_t rest_ground_ver() const;
    bool rest_cut_stale(bool list, const Rect& l) const;
    int rest_cut(const Rect* in, int n, Rect* out);
    void rest_bump(Rect r, Rect also = {}, bool list = true);
    void rest_log(const Rect* parts, int n, bool whole);
    enum class RestRows : uint8_t { None, SheetDrag, RowChange };
    enum class RestRowsUp : uint8_t { None, Earlier, Newest };
    bool rest_rows_take(RestRows who, const Rect* parts, int n);
    RestRowsUp rest_rows_up(RestRows who, uint32_t& v, int& view);
    void rest_rows_drop(RestRows who);
    void rest_flip(PageId id);
    void rest_drew(Rect r, bool commit = false);
    void rest_say_shown(uint32_t v, int64_t now, const char* by, bool cpu) const;
    void page_rest(int64_t now);
    void rest_bind(PageId id, size_t depth, uint64_t key);
    void rest_arrive(PageId id, size_t depth, int64_t now);
    void rest_freeze(uint32_t seq, bool piv = false);
    void rest_free(uint32_t seq, bool piv = false);
    bool rest_held(int64_t now);
    bool leave_pivot_out(const PivotMotion& m, int64_t now) const
    {
        return m.active(now) && !(m.entering(now) && piv_lead_run_ == m.run());
    }
#ifndef FD_ALSA
    static bool leave_shot() { return getenv("FUNEOS_LEAVE_OPS") != nullptr; }
#else
    static constexpr bool leave_shot() { return false; }
#endif
    static void leave_note(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
    bool rest_leaves() const { return rest_hold_ && !rest_hold_piv_ && rest_hold_ == mv_.seq; }
    void rest_hand();
    bool rest_bound() const;
    bool rest_logged(uint32_t from, uint32_t to) const;
    void rest_art(PageId id);
    ArtCells* page_art(PageId id);
    bool rest_owns(PageId id) const;
    bool rest_busy(PageId id, int64_t now);
    bool rest_moving(PageId id, int64_t now);
    bool rest_change(PageId id, int64_t now);
    Rect rest_take(PageId id, int64_t now);
    bool rest_stale() const;
    bool page_on(bool keys = false) const;
    bool page_gate() const;
    bool rest_screen() const;
    bool rest_draws(int64_t now);
    bool rest_toast(int64_t now) const { return toast_.moving(now) || toast_drawn_ != toast_.visible(now); }
    Thumb rest_thumb(PageId id, int64_t now);
    static Op* thumb_op(Frame& f, uint16_t id, const Thumb& t);
    struct ListGeom {
        Rect r;
        int top = 0, view = 0, lead = 0, up = 0, back = 0;
    };
    template <class F> void rest_chrome(PageId id, int64_t now, F&& put);
    Thumb rest_ops(Frame& f, PageId id, int64_t now, uint32_t qv, const ListGeom* list = nullptr, bool still = true,
                   bool steps = true, bool press = true, bool stands = false);
    Thumb rest_frame_ops(Frame& f, PageId id, int64_t now, uint32_t qv, bool press = true);
    bool rest_frame(int64_t now, Presenter& p, Rect& d);
    struct PivStand {
        PageId page = PageId::Np;
        uint16_t in = 0;
        uint32_t ver = 0, list = 0, pane = 0, shows = 0;
        uint64_t mark = 0;
        int n = 0, frames = 0;
        bool on = false;
        RestLook look;
        Rect rows[4];
    };
    PivStand piv_stand_;
    void stand_note(PageId id, int64_t now);
    bool stand_ready(PageId id) const;
    bool stand_owed() const;
    void stand_copy();
    void stand_ops(Frame& f, PageId id);
    bool stand_frame(PageId id, int64_t now, const ListGeom* list, Presenter& p, Rect& d);
    bool list_geom(PageId id, ListGeom& g);
    void list_ink(const ListGeom& g);
    bool row_geom(PageId id, ListGeom& g);
    pos64 list_offset(PageId id);
    bool list_moving(PageId id);
    bool list_busy(PageId id, int64_t now);
    bool list_look_waits(int64_t now);
    bool list_draws(int64_t now);
    bool lift_kept() const { return lift_ops_ && lift_band_.empty() && page_version() != page_ver_; }
    bool lift_may(int64_t now, ListGeom& g);
    bool lift_list(int64_t now);
    bool jump_list(int64_t now);
    void jump_slide(int64_t now);
    bool jump_rides() const;
    bool jump_hidden(int64_t now) const;
    bool jump_waits(int64_t now) const;
    bool jump_fits(int64_t now);
    int jump_holes(const ListGeom& g, uint32_t pv, int64_t now, Rect* h, bool& split);
    Painted list_content(uint32_t v, Canvas& c, int oy);
    Painted list_pic(uint32_t v, uint8_t* rows, int stride, Rect clip, int oy);
    bool pic_stale(const ListGeom& g);
    void pic_paint(const ListGeom& g);
    bool pic_ink(Rect r) const;
    void pic_bands(Rect r, std::vector<Rect>& out) const;
    void pic_send(const ListGeom& g, bool fresh);
    void pic_ahead(const ListGeom& g);
    void pic_ready(bool page);
    bool pic_waits() const;
    bool pic_owes() const;
    bool pic_ops(Frame& f, const ListGeom& g);
    void pic_shown();
    void pic_off(bool all = false);
    struct LetterLook {
        uint32_t ver = 0;
        int a = 0;
        Rect r;
    };
    const char* edge_letter();
    void letter_take(const ListGeom& g);
    struct GlideAsk {
        const ListView* of = nullptr;
        uint32_t gen = 0, from = 0;
        int dir = 0, next = 0;
        int64_t cost = 0;
    } glide_ask_;
    pos64 glide_by_ = 0;
    int64_t glide_work_ = 0;
    void rows_text(PageId id, ListView& v, int r0, int r1, std::vector<WarmText>& out);
    void rows_ahead(PageId id, ListView& v, pos64 by, std::vector<WarmText>& out);
    void glyphs_ahead(pos64 by);
    void glide_ahead(ListView& v, pos64 by);
    void glide_end();
    void letter_tick(bool page, int64_t now);
    LetterLook letter_look(int64_t now) const;
    bool letter_due(int64_t now) const;
    bool letter_moves(PageId id, int64_t now) const;
    void letter_op(Frame& f, int64_t now);
    Painted letter_draw(uint32_t v, Canvas* c, AlphaRows* o, int ox, int oy, int a);
    Painted list_render(Canvas& c, int oy, const RestLook& look, int step, fx mix, int hide, int64_t at = -1);
    struct ListStep {
        int kind = 0, k = -1, a = 0;
        Rect clip;
    };
    std::vector<ListStep> list_steps_;
    struct RowHop {
        int row = -1;
        uint64_t seq = 0;
    } row_hop_;
    struct StepRun {
        bool first = false, still = false, fast = false;
    };
    struct RowLate {
        int row = -1, id = 0, n = 0;
    } row_late_;
    uint64_t list_step_stamp_ = 0;
    Rect list_step_rect_;
    void list_steps(PageId id, int64_t now, const ListGeom& g);
    template <class V>
    void row_steps(PageId id, V& v, int64_t now, const ListGeom& g, const RestLook& look, bool* used,
                   const StepRun& run);
    void row_late(int row, int id);
    bool row_hops(int live, bool fresh);
    int step_held(uint64_t key, const bool* used) const;
    void list_steps_end(PageId id, int64_t now, const ListGeom& g, const bool* used, bool halo = false);
    int live_view(PageId id);
    bool lift_scan(PageId id, int64_t now, const ListGeom& g, bool frame);
    void list_step_ops(Frame& f, const ListGeom& g, uint16_t first, int cap, bool flat, uint16_t over = kPageList);
    int list_layer(int row, Rect rows, int view, const RestLook& look, uint64_t key, uint64_t base, bool* used,
                   int fade, bool lift = false);
    int list_newest(int row, uint64_t base) const;
    bool list_frame(int64_t now, Presenter& p, Rect& d);
    void list_settle(bool same, int64_t now);
    bool list_look_bump();
    void list_bump(const Rect* parts, int n, bool exact = false);
    void list_lead(const Rect* parts, int n);
    void list_log_at(const Rect* at, int n, bool exact);
    void list_wait_note(Rect r, const std::vector<TileCache::WaitTile>& keys, bool svc);
    void list_landed(const TileCache::LandedList* landed);
    void list_lands(bool page);
    void list_waits_far();
    bool list_lands_at(Rect r, const ListGeom& g) const;
    void rows_lead(PageId id);
    void list_take(PageId id, int64_t now);
    DamageLog list_log_;
    Rect list_owed_[DamageLog::kParts];
    int list_owed_n_ = 0;
    struct ListWait {
        Rect r;
        TileCache::WaitTile key;
        bool keyed = false, any = false;
    };
    static constexpr int kListWaits = 192;
    static constexpr int64_t kListLandPx = (int64_t)kPortraitW * 128, kListLandMs = 600, kListLookMs = 200;
    ListWait list_waits_[kListWaits];
    int list_waits_n_ = 0;
    bool list_late_ = false;
    int64_t list_late_at_ = 0, list_stop_at_ = 0, list_look_end_ = -1;
    Rect list_put_[DamageLog::kParts];
    int list_put_n_ = 0;
    uint32_t list_said_[5] = {};
    int rest_why_ = 0;
    uint32_t list_rows_gen_ = 0;
    uint32_t list_ver_ = 1, list_rest_ver_ = 0, list_run_ver_ = 0, list_shown_ = 0, list_table_ver_ = 0;
    const ListView* list_table_of_ = nullptr;
    RestLook list_look_, list_saw_;
    uint32_t list_same_ = 0;
    void list_see(PageId id, int64_t now, bool gpu);
    uint32_t list_seq_ = 0;
    uint64_t list_show_seq_ = 0, list_open_seq_ = 0;
    bool list_own_ = false;
    uint32_t landed_faces_ = 0;
    bool list_run_ = false, list_ran_ = false, list_wait_ = false, list_cpu_ = false, list_drag_on_ = false,
         list_owe_ = false, list_rings_ = false, list_lack_ = false, list_seen_ = false;
    bool list_due_ = false, list_look_due_ = false, list_look_owe_ = false, list_still_ = false, rest_cuts_ = false;
    Rect rest_clip_, list_rows_;
    struct RestRowsAt {
        RestRows who = RestRows::None;
        uint32_t from = 0, ver = 0, list = 0;
        int view = 0;
        Rect r;
    };
    RestRowsAt rest_rows_;
    struct ListPic {
        bool on = false, owed = false, lack = false, drawn = false, fading = false;
        bool due = false, said = false, art = false;
        int tries = 0, stood = 0, step = 0;
        uint64_t sum = 0;
        uint32_t landed = 0;
        uint32_t ver = 0, list = 0;
        int view = 0;
        Rect r;
        RestLook look;
        uint64_t lone = 0;
        InkTints tints;
        std::vector<uint8_t> cov;
        std::vector<ArtStrip> strips;
        std::vector<ArtPlace> at;
        std::vector<Rect> white, bands;
        ArtPlaces places;
    };
    ListPic list_pic_;
    JumpLetter letter_;
    LetterLook letter_drawn_;
    const char* letter_of_ = nullptr;
    uint32_t letter_ver_ = 0;
    bool letter_missed_ = false;
    int letter_x64_ = 0, letter_base_ = 0;
    Rect letter_box_;
    enum class ListBy : uint8_t { None, List, Rect };
    struct ListFrom {
        ListBy by = ListBy::None;
        int y0 = 0, y1 = 0, view = 0;
    };
    struct ListTimed {
        const Scroll* of = nullptr;
        uint32_t seq = 0;
        int64_t lead = -1;
        int way = 0, holds = 0;
        int64_t held = -1, stood = 0;
        uint64_t held_seq = 0;
        bool said = false;
    };
    ListTimed list_timed_;
    uint32_t list_page_ver() const;
    bool list_lacks(PageId id, bool steps);
    bool stage_runs(bool unseen = false);
    void list_await(PageId id, int64_t now);
    void list_stand(PageId id, int64_t now);
    Scroll* page_bound_ = nullptr;
    pos64 page_pos_ = 0;
    int page_lo_ = 0, page_hi_ = 0, page_heading_ = 1;
    bool sheet_ready_ = true;
    void rest_rows_moved(Rect clip);
    void rest_rows_follow(const Rect* at, int n);
    bool sheet_page_ready();
    int rows_top(const ListGeom& g, int at, int view) const;
    ListFrom list_from(const ListGeom& g, uint32_t qv);
    struct LeavePick {
        ListGeom g;
        ListFrom from;
        uint32_t v = 0;
        bool list = false, bound = false, stands = false;
    };
    LeavePick leave_pick(PageId id);
    const char* leave_bar(PageId id) const;
    const char* leave_lack(PageId id, const LeavePick& p, int64_t now);
    template <class F> void leave_body(const LeavePick& p, F&& add);
    bool leave_op_up(const MoveCtx::LeaveOp& s) const;
    bool leave_pivot(PageId id, int64_t now);
    void page_bound();
    void list_steer(Frame& f, uint16_t id, const ListGeom& g, int y0, int y1) const;
    void list_give(Frame& f, uint16_t id);
    enum class RowRun : uint8_t { None, Wait, Run };
    struct RowChange {
        EqPane* q = nullptr;
        RowRun at = RowRun::None;
        bool held = false, taken = false, all = false, page = false, late = false;
        uint32_t seq = 0, gen = 0, need = 0, full = 0;
        uint64_t sig = 0, looks = 0;
        std::vector<Rect> fresh;
        int64_t last = 0, since = 0;
        RestLook look;
        Rect news[DamageLog::kParts];
        int newn = 0, owns = 0;
        struct Own {
            int row = -1, part = -1;
        } own[kListSteps];
    };
    RowChange row_change_;
    uint32_t row_skip_ = 0;
    const EqPane* row_skip_of_ = nullptr;
    std::vector<EqPane::RowShot> row_shots_;
    std::vector<Rect> row_rects_;
    bool rows_shown(const EqPane* q);
    EqPane* rows_kept();
    bool rows_run() const { return row_change_.at != RowRun::None; }
    void rows_tick(int64_t now);
    void rows_start(EqPane& q, bool held, int64_t now);
    void rows_stop(bool skip);
    void rows_new_list();
    void rows_look(EqPane& q);
    void rows_fresh(EqPane& q);
    void rows_paint(EqPane& q, const ListGeom& g, int64_t now);
    bool rows_own(EqPane& q, const ListGeom& g, int64_t now);
    bool rows_whole(EqPane& q, const ListGeom& g, uint32_t v, int64_t now);
    uint16_t list_drag_ids_[kListSteps + 2] = {};
    int list_drag_n_ = 0;
    void rows_tail(PageId id, EqPane& q, int64_t now);
    void rows_ops(Frame& f, EqPane& q, const ListGeom& g, uint32_t qv, int64_t now);
    bool rows_frame(int64_t now, Presenter& p, Rect& d);
    bool gpu_land_skip(Presenter& p);
    int64_t piv_lead_at_ = -1, piv_lead_from_ = -1;
    uint32_t piv_lead_run_ = 0;
    bool piv_lead_held_ = false;
    T5Probe t5_probe_;
    Thumb piv_thumb_;
    bool piv_flat_ = false;
    Toast::Look toast_look_;
    ToastKey toast_key_;
    uint32_t toast_ver_ = 0, toast_glow_ver_ = 0, toast_gen_ = 0;
    uint64_t toast_seq_ = 0;
    bool toast_on_ = false, toast_missed_ = false, keys_missed_ = false;
    uint32_t home_missed_ = 0;
    void toast_step(int64_t t);
    void toast_ops(Frame& f, uint16_t fill_id, uint16_t quad_id, uint16_t glow_id) const;
    Backend backend_;
    std::conditional_t<board::kStyleUi, style::Style, style::NoStyle> style_;
    struct StyleWant {
        style::UiStyle style = style::UiStyle::Base;
        style::ColorScheme scheme = board::kStyleScheme;
        bool black = board::kBackgroundRow;
    } style_want_;
    const char* style_shut_said_ = nullptr;
    NowPlaying::Shown style_src_;
    style::Now style_now_, style_after_;
    std::array<uint32_t, style::kNextFed> style_slots_{};
    std::array<uint64_t, 8> style_queue_key_{};
    uint64_t style_queue_rev_ = 0;
    std::array<uint64_t, 4> style_save_key_{};
    uint32_t style_save_at_ = 0;
    bool style_save_ = false, style_save_more_ = false;
    style::Status style_status_;
    style::Home style_home_;
    uint32_t style_heard_lib_ = 0, style_heard_plays_ = 0;
    QpKeys style_pins_keys_;
    std::shared_ptr<const AlbumArtistList> style_pins_by_;
    bool style_pins_ok_ = false;
    uint32_t style_pins_photos_ = 0;
    style::Menu style_menu_;
    style::PullFeed style_pull_;
    style::SharedRows style_shared_;
    style::SetModel style_set_, style_page_[style::kListPageCount];
    std::vector<style::SetRow> style_rows_;
    PageId style_rows_page_ = PageId::Hub;
    int style_rows_key_ = 0, style_row_key_ = 0, style_from_[style::kListPageCount] = {};
    std::string style_rows_svc_, style_row_svc_;
    style::View style_view_;
    style::SignModel style_sign_;
    AskModel ask_;
    bool style_pressing_ = false, kb_own_ = false;
    Event kb_edge_from_{};
    KbTarget kb_next_ = KbTarget::BtPin;
    int style_kb_key_ = 0;
    int64_t style_kb_start_ = 0;
    uint32_t style_kb_seq_ = 0, keys_posted_ = 0, style_sheet_after_ = 0;
    std::shared_ptr<const Snapshot> style_books_lib_;
    uint32_t style_books_save_ = 0;
    int wait_wakes_ = 0;
    bool sweep_first_ = false;
    uint32_t text_landed_ = 0;
    int64_t text_hold_at_ = -1;
    uint64_t wait_sent_ = 0;
    int64_t page_wait_at_ = -1;
    style::Verbs more_;
    std::vector<std::string> more_verbs_;
    bool more_own_ = false, more_leave_ = false;
    style::Verb more_go_ = style::Verb::More;
    bool more_facts_ = false;
    void style_heart(uint32_t track, bool says, int64_t now);
    void style_unlist(const style::Verbs& v, int64_t now);
    void open_facts(int64_t now);
    bool hearts(uint32_t track) const;
    uint32_t style_seq_ = 0, style_shut_seq_ = 0, style_layouts_ = 0, style_balance_seq_ = 0;
    std::string style_set_lead_;
    bool style_set_wifi_ = false;
    int style_vol_was_ = -1;
    style::ColModel style_cols_;
    style::CurveModel style_curve_;
    uint32_t style_curve_rev_ = 0;
    int style_curve_out_ = -1, style_curve_band_ = -1, style_eq_band_ = 0, style_eq_edit_ = 0, style_eq_base_ = 0;
    EqSnap style_eq_snap_;
    int style_eq_col_ = -1, style_eq_out_ = -1;
    bool style_eq_drag_ = false, style_eq_cut_ = false;
    int64_t eq_cut_at_ = -1;
    uint32_t style_take_ = 0, style_mark_shows_ = 0;
    int style_mark_key_ = -1, style_owed_key_ = -1, style_held_key_ = -1, style_seek_key_ = -1,
        style_fold_keys_ = 0;
    bool style_play_up_ = false;
    uint32_t style_held_gen_ = 0;
    bool style_raw_ = false, style_form_on_ = false;
    uint32_t style_mix_id_ = 0;
    int style_mix_page_ = 0, style_mix_depth_ = 0;
    int64_t style_mix_until_ = -1;
    bool style_mix_down_ = false, style_mix_press_ = false;
    std::string style_mix_line_;
#ifndef FD_ALSA
    style::PullMix shot_mix_;
#endif
    uint32_t shows_ = 0, none_ticks_ = 0, tick_nones_ = 0, tick_shown_ = 0;
    fx pan_drawn_ = -1, pan_x0_ = 0, swipe_x_ = 0;
    Follow pan_finger_;
    bool pan_line_ = false;
    bool swipe_home_ = false;
    Tween pan_, peek_enter_;
    int64_t knob_at_ = -1;
    int peek_drawn_ = -1, ring_drawn_ = -1;
    Sprite peek_sprite_, peek_side_;
    HomeSrc home_src_;
    QpWin qp_win_;
    mutable std::vector<uint32_t> qp_vers_;
    mutable uint64_t qp_vers_key_ = 0;
    struct QpVerBase {
        int page = -1;
        uint32_t ver = 0;
        uint64_t base = 0, used = 0;
    };
    mutable QpVerBase qp_hist_[4 * kQpPageIds];
    mutable uint64_t qp_hist_use_ = 0;
    std::vector<uint32_t> qp_redo_;
    std::vector<uint8_t> qp_owed_;
    uint64_t qp_redo_base_ = 0, qp_ground_key_ = 0;
    mutable uint32_t qp_split_gen_ = 0;
    mutable int qp_split_v_ = -1;
    bool qp_warm_on_ = false, qp_settle_ = false;
    uint64_t qp_heal_key_ = 0, qp_ahead_key_ = 0, qp_ahead_run_ = 0;
    int qp_ahead_at_ = 0;
    struct QpDrawn {
        int page = -1;
        uint32_t ver = 0, stand = 0;
        bool noted = false;
    } qp_drawn_[kQpPageIds];
    struct QpPaint {
        int page = -1;
        uint32_t ver = 0;
        uint64_t used = 0;
        std::vector<QpArt> arts;
    };
    mutable QpPaint qp_paints_[4 * kQpPageIds];
    mutable uint64_t qp_paints_use_ = 0;
    mutable std::vector<QpArt> qp_arts_now_;
    std::vector<QpArt> qp_arts_band_;
    bool qp_pending_ = false;
    std::vector<Rect> tile_holes_;
    struct TileGlowRec {
        GlowRec g;
        std::vector<Rect> holes;
        uint64_t key = 0;
        uint32_t ver = 0;
        int item = -1;
    };
    TileGlowRec tile_glow_[2];
    std::vector<GlowRec> tile_shapes_;
    uint32_t tile_warm_gen_ = 0, tile_warm_builds_ = 0;
    pos64 tile_warm_off_ = 0;
    bool tile_warm_done_ = false, tile_warm_more_ = false;
    std::vector<Rec> paint_recs_;
    uint32_t peek_ver_ = 0, mark_ver_ = 0;
    uint32_t name_ver_[kHomeRanks] = {}, sub_ver_[kHomeRanks] = {};
    HomeMask home_masks_[2 * kHomeRanks];
    int64_t mask_fill_ns_ = 0;
    uint64_t name_key_[kHomeRanks] = {}, sub_key_[kHomeRanks] = {};
    uint32_t item_ranks_ = 0;
    std::vector<uint64_t> item_key_;
    uint32_t glow_ver_[2] = {};
    int glow_key_[2] = {-1, -1};
    int lit_drawn_ = -1;
    uint64_t home_seq_ = 0, enter_seq_ = 0;
    std::vector<uint16_t> home_warm_;
    uint16_t pan_ids_[8] = {};
    std::vector<uint16_t> style_rest_ids_, style_move_ids_, style_drag_ids_;
    bool home_retry_ = false, home_rest_ = false;
    uint8_t home_rows_owed_ = 0;
    Rect menu_ink_;
    bool peek_stale_ = true, menu_stale_ = true;
    const char* stale_by_ = "start";
    const char* menu_refused_ = "";
    uint32_t stale_seq_ = 0;
    bool staled(const char* by)
    {
        stale_by_ = by;
        stale_seq_++;
        return true;
    }
    const char* stale_tag(const char* why) const;
    uint64_t peek_sig_ = 0, menu_sig_ = 0;
    uint32_t peek_builds_ = 0, menu_builds_ = 0;
    struct SpriteRun {
        int stage = 0, row = 0, rows = 0, view = 0, bands = 0;
        uint64_t sig = 0;
        uint32_t gen = 0, lost = 0;
        bool retry = false;
        int64_t ns[4] = {}, top[4] = {}, was[4] = {};
    } peek_run_, menu_run_, qp_run_;
    struct WarmBands {
        int band = 0, wa = 0, done = 0, throws = 0, thrown = 0, restarts = 0;
        uint32_t gen = 0, seq = 0, blocked = 0;
        uint64_t sig = 0;
        int64_t at = -1, dwell = -1, ns = 0, run = 0, worst = 0, retry = 0;
        bool owed = false, stale = false;
        std::vector<Rec> recs;
    } wbands_;
    struct BdWarm {
        int span = 0, pages = 0, bands = 0, most = 0, drops = 0, sets = 0;
        size_t at = 0;
        uint64_t sig = 0;
        int64_t dwell = -1, ns = 0;
        bool on = false, done = false;
    } bdwarm_;
    static constexpr int kMixHoldFrames = 6;
    static constexpr int kMipBands = 6;
    static constexpr long kFoldKeepKb = (long)((size_t)kPortraitW * kPortraitH * sizeof(Pix) >> 10);
    int64_t mix_ns_ = 0;
    struct FrontBands {
        int band = 0, done = 0, throws = 0, thrown = 0;
        uint32_t gen = 0, blocked = 0;
        uint64_t sig = 0;
        int64_t at = -1, dwell = -1, ns = 0, run = 0, worst = 0, retry = 0;
        bool owed = false;
    } fbands_;
    bool warm_gave_up(int throws, int64_t retry, int64_t now);
    uint32_t peek_runs_ = 0, menu_runs_ = 0, qp_runs_ = 0;
    uint64_t peek_tried_ = 0;
    uint32_t peek_lost_ = 0;
    int64_t frame_due_ = -1, frame_tick_ = -1;
    bool peek_short_ = false;
    int sprite_bands_ = -1;
    bool fitted_ = false, floored_ = false, still_said_ = false, sliced_ = false;
    int still_ = 0, undrawn_ = 0;
    int64_t tail_at_ = -1;
    uint32_t still_pans_ = 0, still_seq_ = 0;
    uint64_t still_up_ = 0;
    int64_t tick_ns_ = 0, sprite_wake_ = -1, frame_qp_ns_ = 0, tick_tail_ns_ = 0, slices_end_ = -1, wake_ns_ = 0,
            tick_from_ = 0, tail_top_ = 0, tail_was_ = 0;
    int tick_ran_ = 0;
    bool slicing_ = false, input_quiet_ = false;
    int peek_decays_ = 0, peek_hold_ticks_ = 0;
    pos64 peek_held_off_ = -1;
    int64_t peek_land_at_ = -1;
    bool peek_side_on_ = false, peek_held_ = false;
    int64_t peek_cost_was_ = 0;
    bool peek_fallback_ = false, stamp_off_ = false;
    int peek_unknown_ = 0;
    bool touch_menu_ = false, touch_aside_ = false, land_qp_ = false;
    BatteryLook battery_{-1};
    PowerSign power_live_ = PowerSign::None;
    bool power_known_ = false, power_new_ = false;
    int64_t plug_at_ = -1, plug_out_at_ = -1;
    uint32_t plug_shows_ = 0;
    std::string status_clock_;
    int64_t status_minute_ = INT64_MIN;
    ClockMode status_mode_ = ClockMode::H24;
    bool status_percent_ = false;
    int status_volume_ = -1;
    int64_t battery_at_ = -1;
    std::function<BatteryLook()> battery_src_;
    int play_state_ = -1;
    uint32_t np_speed_ = 0;
    uint32_t np_rows_ = 0, np_rows_key_ = 0;
    bool np_rows_hold_ = false;
    Presenter* pres_ = nullptr;
    bool frame_deferred_ = false;
    SysLink* sys_ = nullptr;
    DialogKind dialog_ = DialogKind::Power;
    int discard_slot_ = -1;
    std::vector<std::string> dialog_items_;
    UsbLeave leave_why_ = UsbLeave::Manual;
    std::string eq_delete_, eq_rename_, backup_pick_, backup_ask_;
    std::string eq_update_, eq_update_name_;
    int eq_update_out_ = 0, eq_reset_out_ = 0;
    bool eq_update_mode_ = false;
    uint32_t eq_update_fork_ = 0, eq_reset_fork_ = 0;
    std::string list_rename_, list_rename_name_, list_rename_card_, link_ren_to_;
    bool link_ren_done_ = false, link_ren_ok_ = false;
    Image boot_preview_, boot_ready_;
    std::vector<std::string> boot_names_;
    std::string own_logo_;
    bool own_logo_there() const;
    std::function<void()> own_write_;
    bool boot_started_ = false, boot_valid_ = false, boot_listing_ = false, boot_converting_ = false, boot_pick_ = false,
         boot_down_ = false, card_pick_ = false;
    uint64_t backup_seq_ = 0;
    EqPane::ERow eq_value_;
    int eq_value_out_ = 0;
    struct MoveTo {
        bool queue = false;
        uint32_t key = 0, row = 0;
        uint64_t track = 0;
        std::string source;
    };
    MoveTo move_to_;
    std::vector<RowItem> row_items_;
    RowReturn row_return_;
    int clock_part_ = -1, clock_typed_ = -1;
    int row_lp_ = -1;
    bool usb_pending_ = false, usb_auto_ = false;
    bool update_pending_ = false, storage_ = false, storage_down_ = false, format_mounted_ = false;
    bool check_play_ = false, upt_push_ = false, upt_pushed_ = false, upt_ready_ = false, line_seen_ = false;
    std::string upt_push_at_;
    StoreForm storage_form_ = StoreForm::Usb;
    bool format_refocus_ = false;
    FormatFs format_pick_ = FormatFs::Fat32;
    bool format_large_ = false, format_small_ = false, format_asking_ = false, format_back_ = false;
    bool po_ = false, po_update_ = false, po_phone_ = false, po_stored_ = false;
    Heat po_heat_ = Heat::None;
    int64_t po_at_ = 0;
    std::vector<SysEvent> po_held_, po_queue_;
    std::string format_card_;
    PrefStore* prefs_ = nullptr;
    Prefs local_prefs_;
    uint32_t local_rev_ = 0;
    Overlay ov_;
    uint32_t ov_rev_ = 0, ov_refused_ = 0;
    mutable Prefs eff_;
    mutable uint32_t eff_rev_ = 0, eff_ov_ = 0;
    bool sw_seen_ = false, sw_held_ = false, sw_air_ = false, hold_parts_ = false;
    uint8_t sw_acts_ = 0;
    uint32_t sw_rev_ = 0;
    bool hold_due_ = false, hold_ask_ = false, hold_air_ = false;
    int cpu_cap_ = 0;
    uint32_t prefs_rev_ = 0;
    std::string version_, binary_, root_;
    JackState jack_ = JackState::Unknown, jack_settled_ = JackState::Unknown;
    int64_t jack_at_ = -1;
    bool newest_jack_ = false, pick_up_ = false, pick_gone_ = false, jack_open_ = false;
    bool jack_detect_ = board::kJackKind != board::JackKind::None;
    bool jack_reads_ = board::kJackKind != board::JackKind::None;
    std::function<void()> jack_send_;
    bool style_faces_ = false;
    std::string pick_path_;
    std::pair<std::string, std::string> pair_tap_;
    bool rescue_ = false;
    std::function<int64_t()> wall_;
    std::function<bool(int64_t)> set_clock_;
    std::function<int32_t(int64_t)> zone_of_;
    std::function<int64_t()> net_utc_, net_alone_;
    std::function<bool()> net_agreed_;
    bool sntp_failed_ = false, wall_timed_ = false, step_failed_ = false;
    int64_t sntp_fail_d_ = 0;
    int place_ = -1;
    std::function<uint32_t()> rescan_, rebuild_;
    uint32_t scan_req_ = 0, scan_done_ = 0, rescan_n_ = 0, rebuild_n_ = 0, scan_not_read_ = 0, scan_fails_ = 0;
    std::vector<std::string> errors_shown_;
    ScanStatus scan_status_ = ScanStatus::Done, rebuild_end_ = ScanStatus::Done;
    ScanFault scan_fault_ = ScanFault::None;
    bool rebuild_ended_ = false;
    std::string rebuild_card_;
    bool scan_good_ = true, rescan_touch_ = false, rescan_drawn_ = false, rescan_rest_ = false;
    bool scan_failed_ = false, scan_fail_owed_ = false;
    bool join_over_ = false;
    mutable std::weak_ptr<const Snapshot> link_dir_snap_;
    mutable uint32_t link_dir_track_ = kNone;
    mutable std::string link_dir_;
    fx rescan_x_ = 0, rescan_y_ = 0;
    BusyBand rescan_band_;
    Chrome rescan_chrome_;
    bool wb_touch_ = false, wb_field_ = false, wb_dirty_ = false;
    fx wb_x_ = 0, wb_y_ = 0;
#ifdef FD_BOARD_A105
    std::function<bool()> restore_;
    std::function<std::string(BootTarget)> boot_target_;
    void open_reboot_sheet(int64_t now);
    void boot_pick(BootTarget t, const std::string& label, int64_t now);
#endif
    bool reboot_sheet_ = false;
    Persist* persist_ = nullptr;
    ChgLog* log_ = nullptr;
    mutable std::weak_ptr<const Snapshot> span_lib_;
    mutable std::vector<uint8_t> span_;
    uint32_t delete_track_ = kNone, delete_count_ = 0, delete_gen_ = 0;
    uint64_t delete_key_ = 0;
    bool delete_book_ = false, delete_file_ = false;
    std::string delete_title_, delete_card_;
    struct DelBatch {
        uint64_t seq = 0, album = 0, artist = 0;
        DelOrigin origin = DelOrigin::Sheet;
        bool is_album = false;
        std::string title;
        std::vector<std::string> paths, dirs;
        std::vector<uint64_t> ids;
        std::vector<uint32_t> at;
        bool book = false, file = false, whole = false;
    };
    struct LinkDel {
        uint64_t token = 0;
        uint32_t deleted = 0, failed = 0;
    };
    struct LinkPlay {
        uint32_t gen = 0, token = 0;
        bool ended = false;
        uint8_t code = 0;
        const char* text = nullptr;
    };
    std::vector<DelBatch> del_batches_;
    std::set<uint64_t> del_guard_;
    std::vector<std::pair<uint64_t, std::string>> del_fresh_, del_armed_;
    M3uMoves web_gap_{board::kUserArea};
    std::vector<LinkDel> link_dels_;
    std::vector<LinkPlay> link_plays_;
    std::vector<std::string> deleted_;
    std::vector<std::pair<uint64_t, uint64_t>> delete_owed_, delete_exits_, delete_waits_;
    std::function<void(const std::vector<std::string>&)> rescan_paths_;
    std::function<void(const std::vector<std::string>&, LogBy, bool, bool)> retagged_;
    std::function<std::vector<std::string>(bool)> streamed_;
    std::function<void()> web_spots_;
    int64_t tags_ahead_ms_ = 0;
    TagJob tags_;
    TagEditPtr tag_edit_;
    TagFindCalls tag_find_calls_;
    uint32_t tag_find_seq_ = 0;
    LogBy tags_by_ = LogBy::Unit;
    bool tags_area_ = false, tags_on_ = false, tagging_ = false;
    std::function<int(const char*, int)> root_access_;
    uint64_t debug_seq_ = 0;
    bool debug_unsaved_ = false;
    int64_t rescan_at_ = -1;
    BtPage bt_page_;
    UsbDacPage usb_dac_page_;
    UsbDacState usb_dac_;
    bool usb_dac_sent_ = false, pending_usb_dac_ = false, usb_dac_leave_ = false, usb_dac_pick_ = false;
    enum class LineAsk : uint8_t { None, Due, Shown } bridge_ask_ = LineAsk::None;
    bool bridge_want_ = false, bridge_ok_ = false;
    JackOutput usb_dac_jack_ = JackOutput::Headphones;
    UsbMode usb_dac_to_ = UsbMode::Charge;
    int64_t usb_dac_rise_ = -1;
    bool usb_dac_up_ = false;
    int usb_dac_rows_key_ = -1;
    LedPage led_page_;
    uint64_t led_rows_key_ = ~0ull;
    LedPage web_page_;
    LedPage stats_page_;
    ListenSpan stats_span_ = ListenSpan::Month;
    ListenTop stats_top_ = ListenTop::Songs;
    ListenSum stats_sum_;
    std::shared_ptr<std::atomic<bool>> stats_stop_;
    bool stats_ready_ = false;
    int64_t stats_put_ = -1;
    uint32_t stats_rev_ = 0, stats_seen_ = 0;
    LedPage first_page_;
    LedPage sync_page_;
    std::vector<FirstStep> first_path_;
    bool first_due_ = false, first_open_ = false, first_net_ = false, first_zoned_ = false;
    uint64_t first_key_ = 0;
    uint32_t first_join_ = 0;
    int64_t first_join_at_ = -1;
    WebSend* web_send_ = nullptr;
    WebModel web_m_;
    WebNow web_now_, web_np_;
    int web_vol_want_ = -1, web_vol_from_ = 0;
    std::string np_browser_, np_phone_from_, web_line_;
    uint32_t np_phone_key_ = 0, np_phone_puts_ = 0;
    int64_t np_phone_at_ = -1;
    bool np_phone_cover_ = false;
    mutable std::map<std::string, ArtSource> phone_arts_;
    std::vector<uint32_t> link_qp_hist_;
    std::function<void(std::vector<std::string>)> phone_push_;
    std::vector<uint32_t> web_forget_;
    std::vector<std::string> web_values_;
    uint32_t web_opens_ = 0, web_asked_ = 0, web_target_ = 0, web_acts_ = 0;
    std::string link_logs_owed_;
    bool web_ask_wait_ = false, audible_ = false, web_usb_ = false, web_served_ = false, web_paged_ = false;
    std::vector<uint64_t> web_empty_ids_;
    uint64_t web_empty_key_ = 0;
    uint32_t web_empty_gen_ = 0, web_sheet_gone_ = 0;
    bool web_pop_ = false, web_back_ = false, mode_pop_ = false;
    bool dac_go_ = false;
    int64_t dac_ask_at_ = -1;
    int web_reopen_ = 0;
    int64_t web_back_in_ = 0;
    int64_t web_trash_at_ = -1;
    WebModel web_changes_shown_;
    uint32_t audible_gen_ = 0;
    int64_t web_opened_at_ = -1, web_pair_at_ = -1;
    SyncSend* sync_send_ = nullptr;
    SyncView sync_v_;
    WebKey sync_key_{};
    WebKey sync_later_{}, sync_differ_{};
    std::string sync_busy_;
    bool sync_in_ = false, sync_web_ = false, sync_radio_ = false;
    uint8_t sync_end_ = 0;
    int64_t sync_till_ = -1, sync_rest_ = -1, sync_calm_ = -1;
#if FD_SYNC
    SyncOld sync_old_;
#endif
    bool sync_back_shown_ = false;
    std::shared_ptr<SettingsOwed> set_owed_;
    SyncDialog sync_ask_ = SyncDialog::Pair;
    uint32_t sync_asked_ = 0, sync_digits_ = 0;
    uint64_t sync_pair_id_ = 0;
    bool sync_stale_ = false, sync_net_ = false, sync_ask_wait_ = false, sync_no_ = false;
    int64_t sync_opened_at_ = -1, sync_pair_at_ = -1;
    PairPage pair_page_;
    WifiPage wifi_page_;
    StreamPage stream_page_;
    AppsPage apps_page_;
    RadioPage air_page_;
    RadioSend* air_ = nullptr;
    uint32_t air_rev_ = 0, air_seen_ = 0;
    uint64_t style_air_at_ = 0;
    bool air_item_ = false, air_web_ = false, plays_air_ = false;
    struct AirAsk {
        uint32_t token = 0;
        bool ended = false;
        LinkResult r;
    };
    std::vector<AirAsk> air_asks_;
    uint32_t air_token_ = 0;
    std::string air_sub_, air_word_, air_target_, air_made_;
    AppsSend* apps_send_ = nullptr;
    AppsModel apps_m_;
    std::string apps_sub_ = "no apps", apps_target_, apps_file_, apps_ask_id_;
    uint32_t apps_rev_ = 0;
    uint8_t scrob_parked_ = 0;
    std::vector<uint8_t> apps_sha_, apps_asked_sha_;
    std::string apps_asked_;
    std::vector<std::vector<std::string>> apps_errors_;
    bool apps_streaming_ = false;
    std::set<std::string> apps_carded_;
    int64_t apps_ask_by_ = -1;
    SvcPage svc_page_, svc_artist_, svc_album_;
    SvcLoginPage svc_login_;
    ScrobView scrob_v_;
    ScrobCalls scrob_calls_;
    FindCalls find_calls_;
    FindView find_view_;
    std::string find_title_, find_artist_;
    uint64_t find_id_ = 0;
    bool find_due_ = false;
    ScrobLoginSend scrob_send_;
    ScrobRowView scrob_sheet_v_;
    int scrob_target_ = 0;
    int64_t lfm_done_at_ = -1;
    struct ReadSrc : FrameSources {
        App* app = nullptr;
        bool extent(uint16_t id, PaintedExt& e) const override;
        int damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const override;
        Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override;
    };
    ReaderPage read_;
    ReadSrc read_src_;
    BusyBand read_band_;
    std::vector<uint16_t> read_warm_;
    int read_seen_slot_ = -1, read_post_slot_ = -1;
    std::pair<int, uint64_t> read_from_{-1, 0};
    uint32_t read_seen_ver_ = 0, read_post_ver_ = 0;
    int64_t read_wait_at_ = -1;
    bool read_push_ = false, read_shown_ = false, read_due_ = false, read_wake_ = false, read_owed_ = false,
         read_full_ = false, read_drew_ = false, read_drop_ = false;
    ReaderPage::News read_toast_ = ReaderPage::News::None;
    static constexpr int64_t kReadIdle = -3, kReadStart = -2, kReadRing = -1;
    std::shared_ptr<const ShelfList> shelf_, pending_shelf_;
    uint64_t read_key_ = 0;
    int64_t read_ask_ = kReadIdle, read_give_at_ = 0;
    uint32_t shelf_seq_ = 1;
    struct ReadLater {
        std::string path;
        uint64_t size = 0;
        int64_t mtime = 0;
    } read_later_;
    int read_row_ = -1;
    bool read_play_ = false;
    std::string read_name_;
    TextSpot read_file_;
    std::string read_path_;
    std::pair<uint32_t, uint32_t> read_at_{kReadNone, 0};
    int64_t read_at_ms_ = 0, read_saved_ms_ = -(1LL << 40), read_keep_at_ = -1, read_pages_ms_ = 0, read_open_at_ = 0;
    uint64_t read_shelf_ = 0, read_contents_ = 0;
    uint32_t read_pages_rev_ = 0;
    bool read_unit_ = false, read_met_ = false, read_fresh_ = false, read_leave_ = false,
         read_giving_ = false, read_gave_ = false;
    bool contents_gone_ = false, read_toc_ = false;
    std::shared_ptr<const BookGrid> style_grid_;
    std::shared_ptr<const Snapshot> style_grid_lib_;
    std::shared_ptr<const BookToc> style_toc_;
    SvcSend* svc_send_ = nullptr;
    SvcArt* svc_art_ = nullptr;
    const SvcHistory* svc_hist_ = nullptr;
    mutable std::map<uint64_t, TrackView> phone_hist_;
    std::set<std::string> svc_asked_;
    std::vector<std::string> svc_ahead_;
    std::vector<SvcView> svc_views_;
    struct SvcFav {
        std::string id, path, account;
        uint64_t key = 0;
        int state = -1, signed_in = -1;
        uint32_t get = 0;
    };
    struct SvcFavWrite {
        std::string id, path, title;
        uint64_t key = 0;
        bool on = false, link = false;
    };
    struct SvcActWrite {
        std::string id, title;
        uint8_t verb = 0;
    };
    SvcFav np_fav_, np_keys_fav_;
    struct NpKeysWas {
        SheetTarget sheet;
        std::vector<std::string> verbs;
        SvcFav fav;
        ArtistEntry photo;
        Menu menu;
        int focus = -1;
        int64_t shown = -1;
    };
    NpKeysWas np_keys_was_;
    NpKeysAt np_keys_at_;
    std::string np_keys_on_;
    bool np_keys_late_ = false;
    std::map<uint32_t, SvcFavWrite> fav_writes_;
    std::map<uint32_t, SvcActWrite> act_writes_;
    std::string svc_target_, svc_take_, signout_card_;
    bool svc_take_phone_ = false;
    SvcRow svc_row_;
    int svc_item_ = -1;
    struct SvcFetch {
        std::string id, verb, title, origin;
        SvcFeed feed;
        bool knob = false;
        int item = -1;
        SvcRow from = {};
    };
    SvcFetch svc_fetch_;
    std::vector<std::string> svc_values_, fact_values_;
    int fact_row_ = -1;
    std::vector<std::string> svc_keys_;
    std::string svc_key_;
    bool replacing_ = false;
    StreamSend* stream_send_ = nullptr;
    StreamModel stream_m_;
    std::string stream_sub_, stream_target_, books_sub_, home_record_;
    uint32_t books_seen_ = 0;
    StreamKeys keys_on_;
    std::string keys_done_;
    int64_t keys_at_ = -1;
    bool keys_drop_ = false, keys_touch_ = false, touch_live_ = false;
    std::map<uint32_t, int64_t> keys_sessions_;
    WifiSend* wifi_send_ = nullptr;
    std::string wifi_dev_;
    bool wifi_held_ = false, wifi_blocked_ = false, wifi_parked_ = false;
    int64_t wifi_until_ = 0, wifi_from_ = INT64_MAX;
    std::function<void(bool)> net_hold_, net_page_;
    bool page_held_ = false;
    int64_t page_up_at_ = -1, page_tail_ = -1, page_give_at_ = -1, page_gave_ = -1;
    PageId page_gave_on_ = PageId::Hub;
    int page_gave_pivot_ = -1;
    std::vector<std::string> page_ids_;
    int wifi_glyph_ = -1, wifi_txt_ = 0;
    uint32_t pair_token_ = 0, pair_passkey_ = 0;
    bool pair_code_ = true, pair_source_ = false, pair_show_ = false, pair_replaces_ = false;
    BtAsk pair_kind_ = BtAsk::Code;
    std::string pair_name_, pair_watch_, pair_path_;
    struct MenuPair {
        bool on = false, fresh = false, sent = false, replaces = false, typed = false;
        uint32_t token = 0;
        int64_t fresh_end = -1, tap_end = -1, wait_end = -1, link_end = -1;
        std::string tap, wait, aim, asker, name;
        std::vector<style::PullDev> held;
    };
    MenuPair menu_pair_;
    std::string menu_held_, menu_held_name_;
    std::vector<std::string> menu_verbs_;
    std::vector<std::pair<std::string, int64_t>> menu_gone_;
    std::string menu_keep_;
    int64_t menu_keep_end_ = -1;
    bool pair_wait_ = false, pair_yes_ = false, pair_cancel_ = false;
    bool pair_due_ = false, pair_held_ = false, pair_shut_ = false;
    int pair_np_ = -1, np_keep_ = -1;
    int64_t pair_lit_ = -1;
    std::string pair_title_;
    struct BtTap : BtSend {
        App* app = nullptr;
        void post(const BtCommand& c) override;
    };
    BtSend* bt_send_ = nullptr;
    LinkServer* link_ = nullptr;
    struct LinkMemo {
        Prefs prefs;
        SettingsInfo info;
        bool built = false;
        uint32_t gen = 0, defs = 0, builds = 0;
        std::vector<LiveRow> rows;
        LinkSchema schema[kLinkRowSets][2];
        uint32_t schema_gen[kLinkRowSets][2] = {}, schema_defs[kLinkRowSets][2] = {};
    };
    mutable LinkMemo link_memo_;
    mutable uint32_t link_sigs_ = 0;
    ArtService* bd_src_ = nullptr;
    int64_t card_free_mib_ = -1, card_total_mib_ = -1, card_read_at_ = -1;
    std::shared_ptr<Image> qp_loan_, a1_frame_, copy_dst_;
    std::shared_ptr<const Image> cut_own_;
    std::unique_ptr<Image> copy_own_;
    std::shared_ptr<const Image> copy_src_, wake_sharp_, copy_bd_;
    int copy_band_ = -1;
    uint64_t lay_key_ = 0, a1_key_ = 0, lay_none_ = 0, lay_for_ = 0, start_had_ = 0, copy_key_ = 0;
    uint64_t loan_cover_ = 0, cover_lay_none_ = 0;
    const Image* lay_dst_ = nullptr;
    uint8_t* lent_mask_ = nullptr;
    uint32_t start_seq_ = 0, start_done_ = 0, sharp_gen_ = 0;
    bool a1_ = false, wait_wake_ = false, loan_shown_ = false, a1_shown_ = false;
    int64_t gone_at_ = -1;
    RoomWait photo_room_, copy_room_;
    std::vector<std::pair<uint64_t, uint32_t>> bd_keys_[2];
    uint64_t bd_want_ = 0, bd_shown_ = 0;
    uint32_t bd_crc_ = 0, bd_shown_crc_ = 0, bd_track_ = kNone;
    bool bd_phone_ = false, bd_dirty_ = false, bd_on_ = true, bd_ask_ = false, bd_cover_ = false, bd_hold_ = false,
         bd_away_ = false, away_told_ = false;
    struct BdAhead {
        uint64_t key = 0;
        uint32_t crc = 0;
        std::shared_ptr<BdImage> img;
        bool cover = false;
    };
    BdAhead bd_ahead_[2], bd_ahead_ask_, bd_stage_;
    int bd_ahead_side_ = -1, bd_copy_ticks_ = 0;
    int64_t bd_stage_at_ = -1;
    const char* bd_stage_how_ = "";
    bool bd_stage_said_ = false, bd_yield_ = false;
    const Snapshot* bd_near_lib_ = nullptr;
    uint32_t bd_near_[2] = {kNone, kNone}, bd_near_crc_[2] = {};
    uint64_t bd_near_want_[2] = {};
    bool bd_near_stale_ = true;
    uint32_t bd_blocks_gen_ = 0;
    RoomWait bd_room_, lay_room_;
    bool bd_view_ = false, bd_exit_view_ = false, cover_wait_ = false;
    uint64_t cover_want_ = 0, cover_asked_ = 0, cover_shown_ = 0, cover_fail_ = 0, cover_held_ = 0;
    uint64_t cover_key_ = 0, cover_pic_ = 0, cover_img_id_ = 0, cover_img_pic_ = 0, cover_none_ = 0;
    const Image* cover_tile_ = nullptr;
    std::shared_ptr<BdImage> cover_img_;
    int64_t cover_read_at_ = -1000000, low_at_ = -1;
    uint32_t room_seq_ = 0;
    RoomWait mv_room_, mv_style_room_, cover_room_, style_cover_room_;
    uint32_t style_play_id_ = 0, style_started_queue_ = 0;
    style::SetRef style_started_;
    uint64_t fold_want_ = 0, fold_asked_ = 0, fold_held_ = 0, fold_fail_ = 0;
    SideSlots side_slots_;
    uint32_t side_gen_ = 0;
    int64_t fold_at_ = -1, fold_ms_ = kAheadReadMs;
    long cover_anon_ = -1, cover_avail_ = -1;
    std::shared_ptr<const Image> ground_keep_;
    std::weak_ptr<const Image> ground_ref_;
    uint64_t ground_for_ = 0, ground_id_ = 0, ground_asked_ = 0, ground_fail_ = 0;
    RoomWait ground_room_;
#ifndef FD_ALSA
    bool cover_land_ = false;
    std::function<void(const Frame&, const FrameSources&, bool)> shot_show_;
#endif
    std::string bd_svc_artist_;
    int64_t bd_change_at_ = -1, bd_seen_at_ = -1, art_ask_ns_ = 0;
    uint32_t art_ask_track_ = kNone;
    struct AheadKey {
        const Snapshot* lib = nullptr;
        uint32_t rev = 0, slot = 0, cur = kNone;
        int repeat = 0;
        uint64_t tiles = 0;
        bool operator!=(const AheadKey& o) const
        {
            return lib != o.lib || rev != o.rev || slot != o.slot || cur != o.cur || repeat != o.repeat ||
                   tiles != o.tiles;
        }
    } ahead_key_;
    std::vector<uint32_t> ahead_targets_;
    std::function<bool(long&, long&)> ahead_mem_;
    long ahead_gate_kb_ = board::kMem.gate_total_kb;
    uint32_t ahead_pin_ = kNone;
    uint64_t ahead_pin_gen_ = 0;
    int64_t ahead_read_at_ = -1000000, ahead_due_ = -1, ahead_wait_ms_ = kAheadReadMs;
    uint64_t ahead_stops_ = 0;
    long ahead_log_anon_ = -1, ahead_log_avail_ = -1;
    bool ahead_on_ = true, ahead_susp_ = false, ahead_wait_ = false, ahead_log_ok_ = false, row_on_ = true;
    std::string bd_artist_, bd_title_;
    ArtistEntry art_entry_;
    std::vector<std::string> art_names_, art_mbids_;
    struct ArtAsk {
        uint8_t type = 0, cmd = 0;
        std::string name;
        uint32_t crc = 0;
    } art_ask_;
    const Snapshot* bd_lib_ = nullptr;
    NpForm np_req_ = NpForm::Page;
    int np_gate_ = 0;
    bool np_owed_ = false, np_pose_ = false, lyr_exit_ = false, nav_held_ = false;
#ifdef FD_GL
    bool down_tick_ = false, tick_lag_ = false, tick_stale_ = false, tick_ahead_ = false, frame_direct_ = false;
    uint32_t ahead_tskips_ = 0, held_said_ = 0;
    uint8_t held_try_ = 0;
    int held_key_ = 0, held_ticks_ = 0;
    GlHeld held_last_;
    const char* held_label_ = "";
    bool held_owed_ = false, np_touched_ = false, page_touched_ = false;
    int64_t ahead_cap_ = -1, ahead_painted_ = 0, hold_take_ = 0;
    uint64_t ahead_sent_ = 0;
    bool ahead_in_ = false;
#endif
    uint32_t np_strip_renders_ = 0;
    int64_t lyr_exit_at_ = -1, var_ask_at_ = -1;
    std::vector<uint8_t> np_alpha_, var_alpha_;
    std::string bind_;
    int64_t bind_at_ = -1;
    BtTap tap_;
    BtModel bt_;
    bool bt_present_ = false, bt_sending_ = false, bt_holding_ = false, bt_glyph_ = false, bt_lost_ = false;
    std::string bt_headset_;
    int8_t jack_next_ = -1;
    bool jack_on_ = false;
    uint32_t jack_hits_ = 0;
    bool link_glyph_ = false;
    std::string link_name_;
    bool pair_menu_ = false;
    int64_t pair_tail_ = -1;
    bool force_scope_ = false, was_playing_ = false, np_played_ = false, output_sent_ = true;
    enum class RxDrop : uint8_t { None, Now, Left };
    RxDrop rx_drop_ = RxDrop::None;
    bool rx_front_ = false, rx_out_ = false, rx_want_ = false, rx_took_ = false, rx_heard_ = false;
    bool rx_want_turn_ = false;
    int64_t rx_ring_by_ = -1;
    bool page_seen_ = false, rx_left_ = false,
         vol_of_phone_ = false;
    int scope_sent_ = 0;
    BtPhone phone_, phone_view_, nudge_phone_;
    bool phone_rest_ = true;
    bool phone_track_ = false, flip_owed_ = false, flip_np_ = false, flip_hold_ = false;
    int64_t flip_at_ = -1, phone_out_at_ = -1;
    bool rx_leave_ = false;
    std::string rx_stay_;
    int64_t rx_stay_by_ = -1;
    uint32_t rx_stay_fails_ = 0;
    BtPhone rx_view_;
    struct RxAsk {
        uint32_t gen = 0;
        bool on = false, switched = false, done = false;
        std::string device;
        uint8_t code = 0;
        const char* text = nullptr;
    };
    RxAsk rx_ask_;
    bool rx_held_ = false, rx_said_ = false;
    uint32_t role_asks_ = 0, rx_posted_ = 0, mode_starts_ = 0, web_mode_starts_ = 0;
    std::string rx_pick_;
    std::string toast_title_;
    uint32_t phone_forgets_ = 0;
    bool bt_core_seen_ = false;
    PhoneArt art_;
    uint32_t art_gen_ = 0;
    std::string art_handle_, art_gave_;
    std::vector<std::string> art_none_;
    bool art_busy_ = false;
    int64_t phone_active_at_ = 0;
    bool stall_armed_ = true;
    bool stall_echo_ = false;
    int64_t stall_at_ = -1, stall_last_ = -1, stall_play_ = -1, stall_echo_end_ = -1, pause_at_ = -1;
    std::string stall_status_;
    enum class Nudge { Idle, Next, Back, Settle } nudge_ = Nudge::Idle;
    bool nudged_ = false;
    std::string nudge_title_, nudge_img_;
    uint32_t nudge_track_ = 0;
    int64_t nudge_at_ = 0;
    PlayGuard guard_;
    std::function<void(int64_t)> held_play_;
#ifndef FD_ALSA
    std::function<void()> idle_hook_;
#endif
    uint32_t held_gen_ = 0, held_token_ = 0, play_token_ = 0, play_gen_ = 0, qp_req_ = 0, row_req_ = 0;
    int qp_req_tile_ = -1, row_req_row_ = -1;
    PageId row_req_page_ = PageId::Hub;
    PlayReq row_play_;
    bool qp_ask_ = false, row_ask_ = false, row_text_ = false, np_pend_ = false, np_wait_ = false, np_none_ = false, rows_owed_ = false;
    std::vector<uint8_t> np_pre_;
    int64_t np_pre_at_ = -1;
    uint32_t np_gen_ = 0;
    int64_t post_end_ = -1;
    uint32_t ink_seq_ = 0;
    bool ink_owed_ = false;
    uint32_t post_seq_ = 0, pan_seq_ = 0;
    int64_t np_up_ = -1, np_up_us_ = -1, frame_cost_ = -1, np_bind_at_ = -1, np_text_at_ = -1, guard_at_ = -1,
            np_guard_ms_ = 0;
    std::string play_src_;
    const char* play_via_ = nullptr;
    std::function<void(int64_t)> np_commit_;
    bool qp_warm_ = false, qp_text_ = false, play_asked_ = false, play_stays_ = false;
    PlayReq play_ask_;
    TrackView play_warm_;
    HeldRows page_owe_;
    std::function<void(bool, int64_t)> play_then_, play_ask_then_;
    int64_t svc_verb_at_ = -1;
    std::string bt_sub_;
    int64_t var_at_ = -1, var_go_at_ = -1, var_in_at_ = -1, lyr_back_at_ = -1, lyr_turn_at_ = -1,
            keep_view_at_ = -1;
    bool var_in_ = false, var_lyr_ = false, var_drawn_ = false, var_in_wait_ = false, lyr_fade_ = false,
         var_second_ = false;
    FadeSeen fade_seen_;
    std::string sheet_bt_path_;
    bool vol_tab_[2] = {}, vol_held_[2] = {}, vol_guard_[2] = {};
    int nav_rep_ = 0, nav_rep_bit_ = 0;
    int64_t nav_rep_at_ = -1, nav_rep_press_ = -1;
    int64_t motion_at_ = -1, ev_ms_ = -1;
    int motion_seq_ = 0, held_seq_ = 0, touch_seq_ = 0, vol_tries_ = 0;
    bool turn_motion_ = false, land_glyphs_ = false, vol_due_ = false, vol_owed_ = false, vol_retry_ = false,
         finger_ = false;
    int64_t vol_key_[7] = {-1, -1, -1, -1, -1, -1, -1};
    Shown shown_[kShown];
    int shown_n_ = 0;
    std::vector<Held> held_;
    std::vector<Event> cut_starts_;
    bool held_due_ = false, held_replay_ = false, held_target_ = false, held_band_ = false, held_tap_ = false,
         held_home_ = false;
    bool scheme_queued_ = false;
    bool held_dev_ = false, held_drop_ = false, device_pop_ = false;
    int input_depth_ = 0, system_depth_ = 0;
    int held_seg_ = -1;
    Event held_down_;
    bool exit_hold_ = false, exit_note_ = false, note_arm_ = false, exit_arm_ = false;
    Over exit_over_ = Over::None;
    int64_t exit_at_ = -1;
    int64_t hdr_hold_at_ = -1;
    fx hdr_x_ = 0, hdr_y_ = 0;
    Chrome* press_chrome_ = nullptr;
    const Chrome* press_drawn_c_ = nullptr;
    int press_drawn_ = Chrome::kNoPress;
    fx press_x_ = 0, press_y_ = 0;
    bool press_stale() const
    {
        return press_chrome_ != press_drawn_c_ || (press_chrome_ ? press_chrome_->pressed() : Chrome::kNoPress) != press_drawn_;
    }
    int64_t guard_down_at_ = -1, note_down_at_ = -1;
    bool guard_skip_ = false, style_shut_owed_ = false;
    fx guard_x_ = 0, guard_y_ = 0, note_x_ = 0, note_y_ = 0;
    GuardGo guard_go_ = GuardGo::Leave, guard_note_go_ = GuardGo::Leave, bt_leave_go_ = GuardGo::Leave;
    uint32_t guard_note_shows_ = 0;
    bool bt_leave_wait_ = false, bt_play_wait_ = false;
    static constexpr int64_t kBtAskWaitMs = 5000;
    static constexpr int64_t kMixAskMs = 30000;
    bool bt_play_card_ = false;
    int64_t bt_play_at_ = 0;
    std::weak_ptr<const Snapshot> bt_play_lib_;
    std::function<void(int64_t)> bt_play_again_, mix_start_;
    uint32_t mix_ask_ = 0, mix_asks_ = 0;
    bool mix_held_ = false;
    std::string mix_path_;
    PageId guard_pass_ = PageId::Hub;
    enum class SeekEdge : uint8_t { None, Landed, End };
    SeekRamp ramp_;
    KeySeek key_seek_;
    SeekEdge seek_edge_ = SeekEdge::None;
    Skip seek_skip_ = Skip::Refused;
    static constexpr int kGlyphHoldBit = 16;
    bool seek_open_ = false, seek_opened_ = false, seek_web_ = false;
    uint32_t seek_track_ = kNone, seek_key_ = 0, seek_own_ = 0, seek_play_ = 0;
    int64_t seek_followed_ = -1, seek_follow_at_ = -1, seek_caught_at_ = -1, seek_ask_at_ = -1, seek_landed_ms_ = -1, seek_open_ms_ = -1;
    int seek_follows_ = 0, seek_runins_ = 0;
    std::vector<uint64_t> link_served_;
    uint32_t link_served_rev_ = 0;
    std::shared_ptr<const App*> self_ = std::make_shared<const App*>(this);
    uint32_t leave_gen_ = 0, chrome_gen_ = 0, warm_rest_ = 0, warm_list_ = 0;
    PrepStamp warm_key_;
    PageId warm_page_ = PageId::Hub;
    int warm_focus_ = -2, warm_thumb_ = -2, warm_left_ = -1, warm_ring_ = -1;
    uint64_t warm_dirty_ = 0, page_dirty_gen_ = 0;
    HeldRows damage_rows_;
    Rect timed_rows_[DamageLog::kParts];
    int timed_n_ = 0;
    bool page_bare_ = true;
};

}
