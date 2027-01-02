#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include "../gfx/glclient.h"
#include "../gfx/glpan.h"
#include "../gfx/mip.h"
#include "../gfx/pixel.h"
#include "../gfx/present.h"
#include "../gfx/warp.h"
#include "backend.h"
#include "frame.h"
#include "gllower.h"
#include "glroles.h"

namespace fd {

struct GpuLayer {
    Layer px{0, 0};
    const Sprite* sprite = nullptr;
    MipView v;
    GlPanTex t;
    Rect at;
    uint32_t ver = 0, gen = 0, stamp = 0, serial = 0;
    int rows = 0, ox = 0, oy = 0, key = 0, gw = 0, gh = 0;
    double gx = 0, gy = 0;
    bool painted = false, owed = false, over = false, said = false;
    std::string text;
    fx zoom = 0;
    int avail = 1 << 30;
    bool opaque = false, band = false;
};

inline uint32_t gpu_key(uint16_t key, const GpuLayer& l) { return key | l.gen << 16; }

enum GpuClass : int {
    kClsScreen,
    kClsQph,
    kClsHalf,
    kClsMark,
    kClsItem,
    kClsGlow,
    kClsSub,
    kClsWord,
    kClsHead,
    kClsPivot,
    kClsPanRing,
    kClsHomeRing,
    kClsPeek,
    kClsToast,
    kClsNpRing,
    kClsNpTicks,
    kClsNpStatus,
    kClsTile,
    kClsPivRow,
    kClsStrip0,
    kClsStrip1,
    kClsRowTail,
    kClsToastGlow,
    kClsGroup,
    kClsHudStatic,
    kClsHudLines,
    kClsAdjStatic,
    kClsAdjLines,
    kClsNpArt,
    kClsNpText,
    kClsNpGlow,
    kClsNpMix,
    kClsNpSnap,
    kClsNpStrip,
    kClsPgStrip,
    kClsTileGlow,
    kClsMvSubs,
    kClsHomeGlow,
    kClsHomeItem,
    kClsHomeSub,
    kClsLitOne,
    kClsLitTwo,
    kClsPress,
    kClsNav,
    kClsInk,
    kGpuClasses
};

constexpr int kClsNpFlat = kGpuClasses, kClsNpMixFlat = kGpuClasses + 1;
constexpr int kNpFlatClasses = board::kGlUpSpans > 0 ? 2 : 1;
constexpr int kClsStyArt = kGpuClasses + kNpFlatClasses, kClsStyMark = kClsStyArt + 1, kClsStyText = kClsStyArt + 2;
constexpr int kStyleClasses = board::kStyleTail ? 3 : 0;
static_assert(!board::kStyleListed || board::kStyleTail, "a board that lists the style has its tail classes");
constexpr int kClsCopy = kGpuClasses + kNpFlatClasses + kStyleClasses;
constexpr int kCopyClasses = board::kGlOwnAhead > 0 ? 1 : 0;
constexpr bool kOpenAfterPost = kCopyClasses > 0;
constexpr bool kPageTouch = board::kMem.ledger;
constexpr int kGpuCopySide = 64;
constexpr bool kOwnByStyle = board::kGlOwnCopy && kStyleClasses > 0;
constexpr bool gpu_style_class(int cls)
{
    return kStyleClasses > 0 && cls >= kClsStyArt && cls < kClsStyArt + kStyleClasses;
}
constexpr bool gpu_own_class(int cls, bool style)
{
    if (!kOwnByStyle || !style)
        return !kOwnByStyle || !gpu_style_class(cls);
    return gpu_style_class(cls) || cls == kClsScreen || cls == kClsToast || cls == kClsToastGlow ||
           cls == kClsTileGlow || cls == kClsPress;
}
constexpr bool kNpAfterPost = board::kGlUpSpans == 0;
constexpr int kGpuClassesAll = kGpuClasses + kNpFlatClasses + kStyleClasses + kCopyClasses;

using GpuClassMask = uint64_t;

static_assert(kGpuClassesAll <= (int)sizeof(GpuClassMask) * 8, "the class mask holds a bit per pool class");

constexpr GpuClassMask gpu_class_bit(int cls) { return GpuClassMask{1} << cls; }

constexpr int kGpuProbeKey = gl::Keys + 1;
constexpr int kGpuTwinKey = gl::Keys + 2;
constexpr int kGpuGroupKey = gl::Keys + 3;
constexpr int kGpuNpFlatKey = gl::Keys + 4;
constexpr int kGpuNpMixFlatKey = gl::Keys + 5;
constexpr int kGpuLastKey = board::kGlUpSpans > 0 ? kGpuNpMixFlatKey : kGpuGroupKey;
constexpr int kGpuProbeBufs = 2;

enum class GpuKind : uint8_t { Twin, Painted, Scratch, Group, Master, Band, Strip };

struct GpuKeyDef {
    int cls = 0, bufs = 2;
    bool resident = true;
    GpuKind kind = GpuKind::Twin;
    uint16_t layer = 0;
    bool packed = false;
    bool nostale = false;
    bool piece = false;
};

constexpr int kGpuPackW = kPortraitW / 2, kGpuPackH = kPortraitH / 2, kGpuPacks = 4;
constexpr int64_t kGpuUpTail = 16384;
constexpr int kGpuPageBand = 160, kGpuHalfBand = kGpuPageBand / 2, kWindowRows = 16;

inline constexpr std::array<GpuKeyDef, 84> kGpuBaseDefs{{
    {kClsHomeRing, 1, false, GpuKind::Scratch}, {kClsHomeRing, 1, false, GpuKind::Scratch},
    {kClsHomeRing, 1, false, GpuKind::Scratch}, {kClsHomeRing, 1, false, GpuKind::Scratch},
    {kClsPeek, 1, false, GpuKind::Scratch},     {kClsHomeSub, 2, false, GpuKind::Painted},
    {kClsHomeSub, 2, false, GpuKind::Painted},  {kClsHomeItem, 2, false, GpuKind::Painted},
    {kClsHomeSub, 2, false, GpuKind::Painted},  {kClsHomeSub, 2, false, GpuKind::Painted},
    {kClsHomeSub, 2, false, GpuKind::Painted},  {kClsHomeSub, 2, false, GpuKind::Painted},
    {kClsHomeSub, 2, false, GpuKind::Painted},  {kClsHomeSub, 2, false, GpuKind::Painted},
    {kClsHomeSub, 2, false, GpuKind::Painted},  {kClsHomeItem, 2, false, GpuKind::Painted},
    {kClsHomeItem, 2, false, GpuKind::Painted}, {kClsHomeItem, 2, false, GpuKind::Painted},
    {kClsHomeItem, 2, false, GpuKind::Painted}, {kClsHomeItem, 2, false, GpuKind::Painted},
    {kClsHomeItem, 2, false, GpuKind::Painted}, {kClsHomeItem, 2, false, GpuKind::Painted},
    {kClsHomeItem, 2, false, GpuKind::Painted}, {kClsHomeGlow, 2, false, GpuKind::Painted},
    {kClsHomeGlow, 2, false, GpuKind::Painted}, {kClsScreen, 2, false, GpuKind::Painted},
    {kClsStrip1, 1, false, GpuKind::Strip},     {kClsScreen, 1, false, GpuKind::Band},
    {kClsScreen, 1, false, GpuKind::Band},      {kClsScreen, 2, false, GpuKind::Master},
    {kClsItem, 1, false, GpuKind::Scratch},     {kClsItem, 1, false, GpuKind::Scratch},
    {kClsItem, 1, false, GpuKind::Scratch},     {kClsHomeRing, 1, false, GpuKind::Scratch},
    {kClsHomeRing, 1, false, GpuKind::Scratch}, {kClsGlow, 1, false, GpuKind::Scratch},
    {kClsGlow, 1, false, GpuKind::Scratch},     {kClsGlow, 1, false, GpuKind::Scratch},
    {kClsGlow, 1, false, GpuKind::Scratch},     {kClsTileGlow, 1, false, GpuKind::Scratch},
    {kClsTileGlow, 1, false, GpuKind::Scratch}, {kClsScreen, 2, false, GpuKind::Master},
    {kClsScreen, 1, false, GpuKind::Band},      {kClsScreen, 1, false, GpuKind::Band},
    {kClsScreen, 1, false, GpuKind::Band},      {kClsScreen, 1, false, GpuKind::Band},
    {kClsScreen, 1, false, GpuKind::Band},      {kClsScreen, 1, false, GpuKind::Band},
    {kClsScreen, 1, false, GpuKind::Band},      {kClsScreen, 1, false, GpuKind::Band},
    {kClsScreen, 2, false, GpuKind::Painted},   {kClsScreen, 2, false, GpuKind::Painted},
    {kClsScreen, 2, false, GpuKind::Painted},   {kClsScreen, 2, false, GpuKind::Painted},
    {kClsScreen, 1, false, GpuKind::Master},    {kClsScreen, 2, false, GpuKind::Painted},
    {kClsScreen, 1, false, GpuKind::Master},    {kClsScreen, 1, false, GpuKind::Master},
    {kClsScreen, 2, false, GpuKind::Master},    {kClsScreen, 2, false, GpuKind::Master},
    {kClsScreen, 1, false, GpuKind::Scratch},   {kClsScreen, 1, false, GpuKind::Scratch},
    {kClsScreen, 1, false, GpuKind::Band, 0, false, false, true},
    {kClsScreen, 1, false, GpuKind::Band, 0, false, false, true},
    {kClsScreen, 1, false, GpuKind::Band, 0, false, false, true},
    {kClsTileGlow, 2, false, GpuKind::Painted}, {kClsTileGlow, 2, false, GpuKind::Painted},
    {kClsScreen, 2, false, GpuKind::Master},    {kClsHalf, 2, false, GpuKind::Master},
    {kClsPanRing, 2, false, GpuKind::Master},   {kClsMark, 1, false, GpuKind::Master},
    {kClsMark, 1, false, GpuKind::Master},
    {kClsQph, 1, false, GpuKind::Master, 0, false, false, true},
    {kClsQph, 1, false, GpuKind::Master, 0, false, false, true},
    {kClsQph, 1, false, GpuKind::Master, 0, false, false, true},
    {kClsScreen, 2, false, GpuKind::Painted},   {kClsScreen, 2, false, GpuKind::Painted},
    {kClsStrip1, 1, false, GpuKind::Strip},     {kClsStrip0, 1, false, GpuKind::Strip},
    {kClsStrip0, 1, false, GpuKind::Strip},     {kClsPress, 2, false, GpuKind::Painted},
    {kClsInk, 2, false, GpuKind::Painted, kListInk},
    {kClsPgStrip, 2, false, GpuKind::Master, kMvPgPack},
    {kClsNpFlat, 1, false, GpuKind::Group},
}};
inline constexpr std::array<GpuKeyDef, 3> kGpuStyleDefs{{
    {kClsStyArt, 2, false, GpuKind::Master},
    {kClsStyMark, 1, false, GpuKind::Master},
    {kClsStyText, 2, false, GpuKind::Painted},
}};
inline constexpr std::array<GpuKeyDef, 3> kGpuReadDefs{{
    {kClsScreen, 2, false, GpuKind::Painted},
    {kClsScreen, 2, false, GpuKind::Painted},
    {kClsScreen, 2, false, GpuKind::Painted},
}};
inline constexpr std::array<GpuKeyDef, 2> kGpuLitDefs{{
    {kClsLitOne, 2, false, GpuKind::Painted},
    {kClsLitTwo, 2, false, GpuKind::Painted},
}};
static_assert(kGpuBaseDefs.back().cls == kClsNpFlat, "the page snapshot is the last base key");
constexpr int kGpuTextWords = board::kGlOwnCopy || (board::kGlUpSpans > 0 && !board::kGlReadOut) ? 3 : 4;
constexpr int kGpuTextScreens = board::kGlOwnCopy ? 3 : 0;
constexpr int kGpuTexts = kGpuTextWords + kGpuTextScreens;
static_assert(kGpuTexts <= kSaverTexts, "every buffer the saver's text borrows has its layer id");

constexpr std::array<GpuKeyDef, (size_t)kGpuTexts> gpu_text_defs()
{
    std::array<GpuKeyDef, (size_t)kGpuTexts> d{};
    for (int i = 0; i < kGpuTexts; i++)
        d[(size_t)i] = {i < kGpuTextWords ? kClsWord : kClsScreen, 1, false, GpuKind::Band, (uint16_t)(kSaverText + i)};
    return d;
}

inline constexpr std::array<GpuKeyDef, (size_t)kGpuTexts> kGpuTextDefs = gpu_text_defs();
constexpr size_t kGpuStyleRows = board::kStyleTail ? kGpuStyleDefs.size() : 0;
constexpr size_t kGpuReadRows = board::kReader ? kGpuReadDefs.size() : 0;
constexpr size_t kGpuLitRows = board::kGlOwnCopy ? kGpuLitDefs.size() : 0;
constexpr size_t kGpuIdRows = kGpuBaseDefs.size() + kGpuStyleRows + kGpuReadRows + kGpuLitRows + kGpuTextDefs.size();

constexpr std::array<GpuKeyDef, kGpuIdRows> gpu_id_defs()
{
    std::array<GpuKeyDef, kGpuIdRows> d{};
    constexpr size_t style = kGpuBaseDefs.size(), read = style + kGpuStyleRows, lit = read + kGpuReadRows,
                     text = lit + kGpuLitRows;
    for (size_t i = 0; i < kGpuIdRows; i++)
        d[i] = i < style ? kGpuBaseDefs[i]
               : i < read ? kGpuStyleDefs[i - style]
               : i < lit  ? kGpuReadDefs[i - read]
               : i < text ? kGpuLitDefs[i - lit]
                          : kGpuTextDefs[i - text];
    return d;
}

inline constexpr std::array<GpuKeyDef, kGpuIdRows> kGpuIdDefs = gpu_id_defs();
constexpr int kGpuIdKey0 = kGpuLastKey + 1, kGpuKeys = kGpuLastKey + (int)kGpuIdDefs.size();
constexpr int kGpuPageSnapKey = kGpuIdKey0 + (int)kGpuBaseDefs.size() - 1;
constexpr int kGpuTextKey0 = kGpuKeys - kGpuTexts + 1;

constexpr bool gpu_book_row(int key)
{
    constexpr int from = kGpuIdKey0 + (int)(kGpuBaseDefs.size() + kGpuStyleRows);
    return board::kGpuBookBufs > 0 && key >= from && key < from + (int)kGpuReadRows;
}

constexpr bool gpu_text(int key) { return key >= kGpuTextKey0 && key <= kGpuKeys; }

constexpr int gpu_text_key(uint16_t layer)
{
    return layer >= kSaverText && layer < kSaverText + kGpuTexts ? kGpuTextKey0 + (layer - kSaverText) : 0;
}

constexpr GpuKeyDef gpu_key_row(int key)
{
    if constexpr (!kGpuIdDefs.empty())
        if (key >= kGpuIdKey0 && key <= kGpuKeys)
            return kGpuIdDefs[(size_t)(key - kGpuIdKey0)];
    if constexpr (board::kGlUpSpans > 0) {
        if (key == kGpuNpFlatKey)
            return {kClsNpFlat, 2, false};
        if (key == kGpuNpMixFlatKey)
            return {kClsNpMixFlat, 2, false, GpuKind::Master};
    }
    if (key >= gl::NpBd0 && key <= gl::NpBd5)
        return {kClsScreen, 1, false, GpuKind::Master, (uint16_t)(kNpBd0 + (key - gl::NpBd0)), true};
    if (key >= gl::Word0 && key <= gl::Word19)
        return {kClsWord, 1, false, GpuKind::Master, (uint16_t)(kWord0 + (key - gl::Word0))};
    if (key == gl::NpMix)
        return {kClsNpMix, 2, false, GpuKind::Master, kNpMix};
    if (key == gl::NpBdRest)
        return {kClsScreen, 1, false, GpuKind::Master, kTailNpBdRest};
    if (key >= gl::NpArt0 && key <= gl::NpArt2)
        return {kClsNpArt, 1, true, GpuKind::Master, (uint16_t)(kNpArt0 + (key - gl::NpArt0))};
    switch (key) {
    case gl::MvB0:
    case gl::MvB1:
    case kGpuProbeKey:
        return {kClsScreen, 2};
    case gl::Np:
        return {kClsNpSnap, board::kGlUpSpans > 0 ? 2 : 1, board::kGlUpSpans > 0};
    case gl::Toast:
        return {kClsToast, 2, true, GpuKind::Scratch, kTailToast};
    case gl::ToastGlow:
        return {kClsToastGlow, 2, true, GpuKind::Scratch, kTailToastGlow};
    case kGpuTwinKey:
        return {kClsScreen, 2, false, GpuKind::Painted, kTailProbe};
    case kGpuGroupKey:
        return {kClsGroup, 2, false, GpuKind::Group, kTailGroupProbe};
    case gl::NpRing:
        return {kClsNpRing, 2};
    case gl::NpTicks:
        return {kClsNpTicks, 2};
    case gl::NpStatus:
        return {kClsNpStatus, 2};
    case gl::NpStrip:
        return {kClsNpStrip, 2};
    case gl::Tile:
        return {kClsTile, 2};
    case gl::PivRow:
        return {kClsPivRow, 2};
    case gl::RowTail:
        return {kClsRowTail, 2};
    case gl::HudStatic:
        return {kClsHudStatic, 1};
    case gl::HudLines:
        return {kClsHudLines, 1};
    case gl::AdjStatic:
        return {kClsAdjStatic, 1};
    case gl::AdjLines:
        return {kClsAdjLines, 1};
    case gl::PivHead:
        return {kClsHead, 1, true, GpuKind::Scratch, kPivHead};
    case gl::PivStripA:
        return {kClsPivot, 1, true, GpuKind::Painted, kPivStripA};
    case gl::PivStripB:
        return {kClsPivot, 1, true, GpuKind::Painted, kPivStripB};
    case gl::PivStripC:
        return {kClsPivot, 1, true, GpuKind::Painted, kPivStripC};
    case gl::PivStripD:
        return {kClsPivot, 1, true, GpuKind::Painted, kPivStripD};
    case gl::PivStripE:
        return {kClsPivot, 1, true, GpuKind::Painted, kPivStripE};
    case gl::PivStripF:
        return {kClsPivot, 1, true, GpuKind::Painted, kPivStripF};
    case gl::OvPanel:
    case gl::OvPage:
        return {kClsScreen, 2, false};
    case gl::PivHeadArrive:
        return {kClsHead, 1, true, GpuKind::Scratch, kPivHeadArrive};
    case gl::NpRest:
        return {kClsScreen, 2, true, GpuKind::Painted, kNpRest, false, true};
    case gl::NpRest1:
        return {kClsScreen, 2, false, GpuKind::Painted, kTailNpRest1, false, true};
    case gl::NpText0:
        return {kClsNpText, 1, true, GpuKind::Painted, kNpText0};
    case gl::NpText1:
        return {kClsNpText, 1, true, GpuKind::Painted, (uint16_t)(kNpText0 + 1)};
    case gl::NpGlow:
        return {kClsNpGlow, 1, true, GpuKind::Scratch, kNpGlow};
    case gl::NpTime:
        return {kClsNpTicks, 2, true, GpuKind::Painted, kTailNpTicks};
    case gl::NpBar:
        return {kClsNpStatus, 2, true, GpuKind::Painted, kTailNpStatus};
    case gl::MvSubs:
        return {kClsMvSubs, 1, true, GpuKind::Master, kMvSubs};
    case gl::NavGlyphs:
        return {kClsNav, 2, true, GpuKind::Painted, kNavGlyphs};
    }
    return {-1, 0, false};
}

constexpr std::array<GpuKeyDef, kGpuKeys + 1> gpu_key_rows()
{
    std::array<GpuKeyDef, kGpuKeys + 1> t{};
    for (int k = 0; k <= kGpuKeys; k++)
        t[(size_t)k] = gpu_key_row(k);
    return t;
}

inline constexpr std::array<GpuKeyDef, kGpuKeys + 1> kGpuKeyRows = gpu_key_rows();

constexpr const GpuKeyDef& gpu_key_def(int key) { return kGpuKeyRows[key > 0 && key <= kGpuKeys ? (size_t)key : 0]; }

constexpr int snap_twin(int key) { return board::kGlUpSpans > 0 && key == gl::Np ? kGpuNpFlatKey : key; }

inline void gpu_copy_class(std::vector<GpuSlotSize>& s)
{
    if constexpr (kCopyClasses > 0) {
        s[(size_t)kClsCopy] = {kGpuCopySide, kGpuCopySide, true};
        s[(size_t)kClsCopy].group = true;
    }
}

inline void gpu_twin_classes(std::vector<GpuSlotSize>& s)
{
    constexpr std::pair<int, int> pairs[] = {{kClsNpFlat, kClsNpSnap}, {kClsNpMixFlat, kClsNpMix}};
    for (int i = 0; i < kNpFlatClasses; i++) {
        auto [twin, of] = pairs[i];
        GpuSlotSize& t = s[(size_t)twin];
        const GpuSlotSize& o = s[(size_t)of];
        t.w = o.w;
        t.h = o.h;
        t.opaque = o.opaque;
        t.fold = o.fold;
        t.group = true;
        if constexpr (board::kGlUpSpans > 0)
            s[(size_t)of].group = false;
    }
}

constexpr size_t gpu_layer_top()
{
    size_t n = 0;
    for (int k = 1; k <= kGpuLastKey; k++)
        n = std::max(n, (size_t)gpu_key_def(k).layer + 1);
    return n;
}

struct GpuLayerKeys {
    std::array<uint8_t, gpu_layer_top()> painted{}, master{}, group{};
};

constexpr GpuLayerKeys gpu_layer_keys()
{
    GpuLayerKeys t;
    for (int k = kGpuLastKey; k > 0; k--) {
        const GpuKeyDef& d = gpu_key_def(k);
        if (!d.layer)
            continue;
        if (d.kind == GpuKind::Painted || d.kind == GpuKind::Scratch || d.kind == GpuKind::Band)
            t.painted[d.layer] = (uint8_t)k;
        else if (d.kind == GpuKind::Master)
            t.master[d.layer] = (uint8_t)k;
        else if (d.kind == GpuKind::Group)
            t.group[d.layer] = (uint8_t)k;
    }
    return t;
}

static_assert(kGpuLastKey < 256, "a named key fits a byte of the layer tables");
inline constexpr GpuLayerKeys kGpuLayerKeys = gpu_layer_keys();

constexpr int gpu_painted_key(uint16_t layer)
{
    return layer < kGpuLayerKeys.painted.size() ? kGpuLayerKeys.painted[layer] : 0;
}

constexpr uint32_t gpu_painted_id(int key, uint32_t gen) { return (uint32_t)key | gen << 16; }

constexpr int gpu_master_key(uint16_t layer)
{
    return layer < kGpuLayerKeys.master.size() ? kGpuLayerKeys.master[layer] : 0;
}

constexpr int gpu_group_key(uint16_t layer)
{
    return layer < kGpuLayerKeys.group.size() ? kGpuLayerKeys.group[layer] : 0;
}

constexpr int gpu_class_need(int cls)
{
    int n = 0;
    for (int k = 1; k <= gl::Keys; k++)
        n += gpu_key_def(k).cls == cls && gpu_key_def(k).resident ? gpu_key_def(k).bufs : 0;
    return n;
}

constexpr int gpu_press_count(int c)
{
    return board::kGlOwnCopy || c == kClsPress ? board::kGpuCountsPress[c - kClsLitOne] : 0;
}

constexpr std::array<int, kGpuClassesAll> gpu_class_counts()
{
    std::array<int, kGpuClassesAll> n{};
    for (int c = 0, i = 0; c < kGpuClassesAll; c++)
        n[(size_t)c] = c == kClsCopy                       ? 1
                       : c == kClsNav || c == kClsInk      ? 2
                       : c >= kClsStyArt                   ? board::kGpuCountsStyle[c - kClsStyArt]
                       : c == kClsTileGlow                 ? board::kGpuCountsTileGlow
                       : c == kClsHomeGlow                 ? board::kGpuCountsHomeGlow
                       : c == kClsHomeItem                 ? board::kGpuCountsHomeItem
                       : c == kClsHomeSub                  ? board::kGpuCountsHomeSub
                       : c >= kClsLitOne && c <= kClsPress ? gpu_press_count(c)
                                                           : board::kGpuCounts[i++];
    return n;
}

inline constexpr std::array<int, kGpuClassesAll> kGpuClassCounts = gpu_class_counts();
static_assert(kGpuClassCounts[(size_t)kClsScreen] >= kGpuProbeBufs + 9,
              "the storage frame's id layers bind once the posted frame's keys drop");

constexpr bool gpu_counts_hold()
{
    for (int c = 0; c < kGpuClassesAll; c++)
        if (kGpuClassCounts[(size_t)c] < gpu_class_need(c))
            return false;
    return true;
}

constexpr int gpu_pool_bufs()
{
    int n = 0;
    for (int c : kGpuClassCounts)
        n += c;
    return n;
}

constexpr int kGlFdBase = 5, kGlFdPerImage = 0;

constexpr int kGpuPressClasses = kClsPress - kClsLitOne + 1;
static_assert(sizeof board::kGpuCountsPress / sizeof board::kGpuCountsPress[0] == kGpuPressClasses,
              "a count per press box class, one box, two side by side and every box");
static_assert(sizeof board::kGpuCounts / sizeof board::kGpuCounts[0] + 6 + kGpuPressClasses + kStyleClasses +
                      kCopyClasses ==
                  kGpuClassesAll,
              "a count per pool class, the tile glow's in kGpuCountsTileGlow, the home glow's in kGpuCountsHomeGlow, "
              "the home items' in kGpuCountsHomeItem and kGpuCountsHomeSub, the press boxes' in kGpuCountsPress, "
              "the style tail's in kGpuCountsStyle, two each for the nav glyphs and the list ink, and the rest copy "
              "target's one");
static_assert(gpu_counts_hold(), "every class holds the buffers of its resident keys");

struct GpuPieceSpan {
    int from = 0, to = 0;
};

constexpr GpuPieceSpan gpu_piece_span()
{
    GpuPieceSpan s;
    for (int k = kGpuIdKey0; k <= kGpuKeys; k++)
        if (gpu_key_def(k).piece) {
            s.from = s.to ? s.from : k - kGpuIdKey0;
            s.to = k - kGpuIdKey0 + 1;
        }
    return s;
}

constexpr int gpu_piece_rows(int cls)
{
    int n = 0;
    for (int k = kGpuIdKey0; k <= kGpuKeys; k++)
        n += gpu_key_def(k).piece && gpu_key_def(k).cls == cls;
    return n;
}

constexpr bool gpu_rows_bind()
{
    for (int c = 0; c < kGpuClassesAll; c++) {
        int m = 0;
        for (int k = kGpuIdKey0; k <= kGpuKeys; k++)
            m = gpu_key_def(k).cls == c && gpu_key_def(k).bufs > m ? gpu_key_def(k).bufs : m;
        m = std::max(m, std::min(gpu_piece_rows(c), kGlPieces));
        if (m > 0 && kGpuClassCounts[(size_t)c] < gpu_class_need(c) + m)
            return false;
    }
    return true;
}

static_assert(gpu_rows_bind(), "every id row binds beside its class's resident keys: the class count holds the "
                               "resident keys' buffers and the largest id row's or the piece rows'");

constexpr int gpu_id_row_bufs(int cls)
{
    int n = 0;
    for (int k = kGpuIdKey0; k <= kGpuKeys; k++)
        n += gpu_key_def(k).cls == cls ? gpu_key_def(k).bufs : 0;
    return n;
}

static_assert(gpu_id_row_bufs(kClsHomeRing) <= kGpuClassCounts[(size_t)kClsHomeRing],
              "the home ring class holds a buffer for every one of its id rows");

constexpr int gpu_id_row_bufs(int cls, GpuKind kind)
{
    int n = 0;
    for (int k = kGpuIdKey0; k <= kGpuKeys; k++)
        n += gpu_key_def(k).cls == cls && gpu_key_def(k).kind == kind ? gpu_key_def(k).bufs : 0;
    return n;
}

constexpr bool gpu_kind_rows_fit()
{
    for (int c = 0; c < kGpuClassesAll; c++)
        for (int i = 0; i <= (int)GpuKind::Strip; i++)
            if (gpu_id_row_bufs(c, (GpuKind)i) > kGpuClassCounts[(size_t)c])
                return false;
    return true;
}

static_assert(gpu_kind_rows_fit(), "a class holds a buffer for every id row of one kind");
static_assert(board::kGpuBookBufs == 0 ||
                  gpu_id_row_bufs(kClsScreen, GpuKind::Painted) - 2 * (int)kGpuReadRows <=
                      kGpuClassCounts[(size_t)kClsScreen] - board::kGpuBookBufs,
              "with no book open the screen class holds every painted row but the book's");

constexpr bool gpu_text_rows_hold()
{
    for (int i = 0; i < kGpuTexts; i++) {
        GpuKeyDef d = gpu_key_def(gpu_text_key((uint16_t)(kSaverText + i)));
        if (d.layer != kSaverText + i || d.kind != GpuKind::Band || d.bufs != 1 || d.resident || d.packed || d.piece ||
            d.cls != (i < kGpuTextWords ? kClsWord : kClsScreen))
            return false;
    }
    return kGpuTextWords <= kGpuClassCounts[(size_t)kClsWord];
}

static_assert(gpu_text_rows_hold(), "the saver's text rows are the last id rows, one buffer and one layer each, and "
                                    "the word class holds those it lends");

static_assert(gpu_piece_rows(kClsScreen) <= kGlPieces, "the screen class's piece rows fit one layer's pieces");
static_assert(gpu_piece_rows(kClsQph) <= kGlPieces && gpu_piece_rows(kClsQph) <= kGpuClassCounts[(size_t)kClsQph],
              "the quickplay level's piece rows each bind a buffer of their class and fit one layer's pieces");
static_assert(gpu_painted_key(kTailToast) == gl::Toast && gpu_painted_key(kTailToastGlow) == gl::ToastGlow &&
                  gpu_painted_key(kTailProbe) == kGpuTwinKey && gpu_painted_key(kNpRest) == gl::NpRest &&
                  gpu_painted_key(kTailNpRest1) == gl::NpRest1 &&
                  gpu_painted_key(kNpText0 + 1) == gl::NpText1 && gpu_painted_key(kTailNpTicks) == gl::NpTime &&
                  gpu_painted_key(kTailNpStatus) == gl::NpBar && gpu_painted_key(kNpBd0) == 0 &&
                  gpu_painted_key(kNavGlyphs) == gl::NavGlyphs && gpu_painted_key(1) == 0,
              "the painted keys name their layers");
static_assert(gpu_master_key(kNpBd0 + kNpBds - 1) == gl::NpBd5 && gpu_master_key(kNpArt0 + kNpArts - 1) == gl::NpArt2 &&
                  gpu_master_key(kNpRest) == 0 && gl::NpBd5 - gl::NpBd0 + 1 == kNpBds &&
                  gl::NpArt2 - gl::NpArt0 + 1 == kNpArts,
              "the master keys name the now playing backdrop and art layers");
static_assert(gpu_master_key(kMvSubs) == gl::MvSubs, "the subtitle strip's master key names its layer");
static_assert(gpu_master_key(kWord0) == gl::Word0 && gpu_master_key(kWord0 + kWordIds - 1) == gl::Word19 &&
                  gl::Word19 - gl::Word0 + 1 == kWordIds,
              "the move word master keys name the Word block's layers");
static_assert(kGlFdBase + 2 + kGlFdPerImage * (3 + gpu_pool_bufs() + kGpuProbeBufs) <= (int)board::kGlNofile,
              "the helper's fds for the targets and the pool fit its NOFILE");
static_assert(3 + kGpuWinLayers + kGpuWinDumps + gpu_pool_bufs() + kGpuProbeBufs + (int)kGlInFlight <=
                  (int)kGlSockBurst,
              "the import burst and the frames in flight fit the socket buffers");

struct GpuBandList {
    Rect r[kGpuBands];
    int n = 0;
    bool empty() const { return n == 0; }
    void clear() { n = 0; }
    Rect all() const
    {
        Rect u;
        for (int i = 0; i < n; i++)
            u = u.unite(r[i]);
        return u;
    }
    void add(Rect b);
    void join_rows();
};

struct GpuSpan {
    const DamageLog* log = nullptr;
    Rect at, slot;
    bool cols = false;
    static bool span(const void* ctx, uint32_t layer, uint32_t v0, uint32_t v1, Rect& out);
    static int bands(const void* ctx, uint32_t layer, uint32_t v0, uint32_t v1, Rect* out, int cap);
    SlotDamage damage() const { return SlotDamage{this, span, bands, nullptr}; }
};

struct MasterSpan {
    const FrameSources* src = nullptr;
    uint16_t layer = 0;
    Rect at, slot;
    static bool span(const void* ctx, uint32_t layer, uint32_t v0, uint32_t v1, Rect& out);
    static int bands(const void* ctx, uint32_t layer, uint32_t v0, uint32_t v1, Rect* out, int cap);
    static bool base(const void* ctx, uint32_t layer, Rect& out, uint32_t& version);
    SlotDamage damage() const { return SlotDamage{this, span, bands, base}; }
};

struct GpuMix {
    uint16_t layer[kGlSrcs] = {};
    uint32_t ver[kGlSrcs] = {};
    int a[kGlSrcs] = {};
    int n = 0;
    uint32_t fill = 0;
};

constexpr bool gpu_half(int key)
{
    return gpu_key_def(key).packed || key == gl::NpMix || (board::kGlUpSpans > 0 && key == kGpuNpMixFlatKey);
}

constexpr bool gpu_stacked(int key) { return key >= gl::Word0 && key <= gl::Word19; }

constexpr int gpu_stack_level(int key) { return (key - gl::Word0) & 1; }

constexpr bool gpu_stacks_pair()
{
    for (int k = 1; k <= kGpuKeys; k++) {
        if (!gpu_stacked(k))
            continue;
        int sib = gpu_stack_level(k) ? k - 1 : k + 1;
        GpuKeyDef d = gpu_key_def(k), s = gpu_key_def(sib);
        if (!gpu_stacked(sib) || d.packed || d.resident || d.bufs != 1 || s.cls != d.cls ||
            (d.layer - kWord0) % 2 != gpu_stack_level(k) || (d.layer - kWord0) / 2 != (s.layer - kWord0) / 2)
            return false;
    }
    return true;
}

static_assert(gpu_stacks_pair(), "a raster slot's two word keys stack in one buffer of their class: each key's sibling "
                                 "is stacked, of its class and its slot, at the other level");

struct GlTwins {
    virtual ~GlTwins() = default;
    virtual bool source(const Op& o, GlSrc& s) const = 0;
    virtual GpuLayer* twin(uint16_t layer) = 0;
    virtual int key(uint16_t layer) const = 0;
    virtual int op_key(const Op& o) const = 0;
    virtual void evicted(uint16_t key, bool flat) = 0;
    virtual bool mix_recipe(uint32_t, GpuMix&) const { return false; }
    virtual int refused(const Op&) const { return 0; }
    virtual uint32_t page_snap(const Op&, int&, uint32_t&) const { return 0; }
    virtual bool page_band(const Op&) const { return false; }
};

struct GlNoTwins final : GlTwins {
    bool source(const Op&, GlSrc&) const override { return false; }
    GpuLayer* twin(uint16_t) override { return nullptr; }
    int key(uint16_t) const override { return 0; }
    int op_key(const Op&) const override { return 0; }
    void evicted(uint16_t, bool) override {}
};

struct GlUps {
    int64_t ahead = 0, tick_ahead = 0, tick_prep = 0, hook = 0, budget = 0, paint = 0, twins = 0, miss_budget = 0;
    int64_t warm = 0, room = 0, room_used = 0, left_ns = -1;
    uint32_t warmmiss = 0, skips = 0, bindhold = 0;
    int miss_key = 0, miss_rows = -1, miss_h = 0;
    uint64_t from = 0;
};

struct GlHeld {
    uint8_t why = 0, t = 0;
    GlMiss miss;
    int stale_op = -1;
    uint16_t stale_layer = 0;
    GlUps up;
    uint32_t n = 0;
    int refresh = 0;
    int key = 0;
};

class GlBackend {
public:
    static constexpr bool kWarm = true;
    static constexpr bool kArtKeep = false;

    GlBackend()
    {
        cpu_.hold_windows(false);
        cpu_.scratch().plates = false;
    }
    GlBackend(const GlBackend&) = delete;
    GlBackend& operator=(const GlBackend&) = delete;
    ~GlBackend();
    Frame& next() { return cpu_.next(); }
    const Frame& next() const { return cpu_.next(); }
    const Frame& base() const { return cpu_.base(); }
    void set_twins(GlTwins& t)
    {
        twins_ = &t;
        src_.twins = &t;
        src_.gl = this;
    }
    void attach(Presenter& p, GlTwins& t, const std::vector<GpuSlotSize>& classes, GpuClassMask evict,
                bool probe);
    void attach(Presenter& p, const std::vector<GpuSlotSize>& classes, GpuClassMask evict, bool probe)
    {
        attach(p, no_twins_, classes, evict, probe);
    }
    void detach();
    void screen(const Presenter* p) { scr_ = p; }
    void buffers_lost();
    Shown show(Frame& f, const FrameSources& src, Presenter& p, int64_t now, FrameHooks& h, const ShowOpts& o);
    int warm_rows(const Frame& f, const FrameSources& src)
    {
        return run_.path == GpuPath::Cpu ? cpu_.warm_rows(f, src) : 0;
    }
    int warm_show(const Frame& f, const FrameSources& src, Surface to)
    {
        return run_.path == GpuPath::Cpu ? cpu_.warm_show(f, src, to) : 0;
    }
    static constexpr size_t lock_saver_code() { return 0; }
    uint32_t draws() const { return cpu_.draws(); }
    void direct(Rect r)
    {
        cpu_.direct(r);
        supersede(r);
        directed_ = directed_ || !r.empty();
        directs_ += !r.empty();
    }
    void page_cpu(const char* why);
    static constexpr bool page_direct() { return false; }
    void page_owed(const char* page, const char* owed);
    bool directed() const { return directed_; }
    uint32_t directs() const { return directs_; }
    uint32_t table_skips() const { return table_.skips(); }
    uint64_t table_upload() const { return table_.upload(); }
    void lend(FramePlane level, FramePlane composite, FramePlane menu = {})
    {
        if (run_.path == GpuPath::Cpu)
            cpu_.lend(level, composite, menu);
        else
            cpu_.lend({}, {}, {});
    }
    void full_redraw() { cpu_.full_redraw(); }
    void scheme_hold()
    {
        scheme_hold_ = true;
        scheme_ticks_ = 0;
    }
    bool scheme_holding() const { return scheme_held_; }
    void scheme_end() { scheme_hold_ = scheme_held_ = false; }
    bool after() const { return p_ && p_->gpu_after(); }
    int64_t post_end(int64_t t0) const;
    int64_t window_end() const { return warm_end_; }
    int64_t window_bytes(int64_t budget) const;
    bool window_fits(int64_t ns) const;
    bool gpu_off() const { return p_ && p_->gpu_off(); }
    bool ground_made([[maybe_unused]] bool two) const
    {
#ifdef FD_ALSA
        const uint32_t need = two ? glproto::kLateGroundTwo : glproto::kLateGroundOne;
        return p_ && (p_->gpu_made() & need) == need;
#else
        return true;
#endif
    }
    bool gpu_ready() const { return p_ && p_->gpu_up(); }
    bool holds_down() const { return board::kGlLoss == board::GlLoss::End && !(p_ && p_->gpu_up()); }
    void lost();
    FrameScratch& scratch() { return cpu_.scratch(); }
    const FrameScratch& scratch() const { return cpu_.scratch(); }
    static constexpr void fade_reserve(size_t) {}
    static constexpr void spare_windows(uint16_t, int) {}
    static constexpr bool spare_owes(size_t, bool) { return false; }
    static constexpr void spare_open(size_t) {}
    static constexpr void spare_grow(size_t, size_t) {}
    static constexpr bool copy_lacks(const Op&, uint32_t, const FrameSources&) { return false; }
    static constexpr void copy_step(const Op&, uint32_t, const FrameSources&, int) {}
    static void take_screen(Presenter&, Rect, const Surface&, int, int) {}
    bool ok() const { return cpu_.ok(); }
    void uploads(const Frame& f, const FrameSources& src, Presenter& p, int64_t budget, int64_t cap, FrameHooks& h,
                 bool late_warm);
    GlLowered lower(const Frame& f, const FrameSources& src, GlFrameCmd& c);
    bool upload(int key, GpuLayer& l, int64_t& budget, bool both = false, const SlotDamage* d = nullptr);
    bool page_left(const GpuLayer& l) const;
    void page_up(GpuLayer& l, int64_t& budget, int64_t end, int rows, const std::function<bool()>& stop,
                 int key = gl::MvB1);
    int painted_key(uint16_t layer) const;
    void fit(GpuLayer& l, int key);
    GpuSlotSize shape(int key) const;
    bool up();
    bool write(int key, uint32_t layer, uint32_t version, bool both, GpuWrite& w, bool band = false,
               const SlotDamage* d = nullptr, bool cells = false, bool copy = false, int64_t room = 0);
    void wrote(int key, Rect dirty, bool whole, int64_t bytes = 0, const Rect* paid = nullptr, int gx = 0,
               uint32_t gnd = 0, const Rect* owe = nullptr, const GpuRows& put = {});
    bool cells_open(uint16_t layer, const FrameSources& src);
    bool cells_put(uint16_t layer, Rect r, const InkArt* arts, size_t n, bool half);
    template <class T>
    int64_t cells_piece(uint16_t layer, Rect at, bool turned, const CellPic<T>& pic, int y0, int& y1,
                        bool edge = false);
    bool cells_extent(uint16_t layer, PaintedExt& e) const;
    bool cells_copied(uint16_t layer, Rect at) const;
    bool cells_idle() const;
    bool cells_post(bool twice, const uint16_t* more = nullptr, int nm = 0);
    void cells_hold(const FrameSources& src, const uint16_t* more = nullptr, int n = 0);
    static constexpr int cells_texts() { return kGpuTexts; }
    static constexpr int cells_widest(int w) { return board::kGlUpSpans > 0 && !board::kGlReadOut ? w / 2 : w; }
    int64_t cells_rest() const { return kGpuRestTick - ahead_used_; }
    static constexpr int64_t open_tick() { return 4 * kGpuUpRate; }
    void cells_spent(int64_t bytes) { spend(bytes, Spend::Ahead); }
    void cells_drop() { warm_layers(WarmBy::SaverText, Warm::Rest, nullptr, nullptr, 0); }
    static constexpr bool draws_saver() { return !board::kGlReadOut; }
    static constexpr bool cpu_frames() { return cpu_saver() || !board::kMvGpu || kGlPartLayer; }
    static constexpr bool draws_over_mv() { return board::kMvGpu; }
    static constexpr bool cpu_saver()
    {
#ifdef FD_ALSA
        return !draws_saver() || board::kGlLoss != board::GlLoss::End;
#else
        return true;
#endif
    }
    void ahead_put(const FrameSources& src, uint16_t layer, int64_t& budget, int64_t allowance)
    {
        paint_ahead(src, &layer, 1, budget, allowance);
    }
    static constexpr uint32_t page_id() { return gpu_painted_id(kGpuPageSnapKey, 0xFFFF); }
    bool page_take(const Frame& f, const FrameSources& src, uint32_t version)
    {
        return snapshot(f, src, kGpuPageSnapKey, page_id(), version, {}, true);
    }
    void page_free() { snap_drop(kGpuPageSnapKey); }
    uint32_t page_named(int& key) const
    {
        key = kGpuPageSnapKey;
        return page_id();
    }
    static constexpr bool lends_words() { return kGpuTextWords + 2 > kGpuClassCounts[(size_t)kClsWord]; }
    static constexpr int64_t cells_most()
    {
        return std::min<int64_t>(5 * kGpuUpTick / 2, (int64_t)kPortraitW * kPortraitW * 9 / 4);
    }
    uint32_t cells_done() const { return p_ ? p_->gpu_done_seq() : 0; }
    uint32_t cells_last(uint16_t layer) const;
    int ink_scan(int key, const MipView& v, std::initializer_list<const std::vector<Rect>*> owed, uint32_t layer,
                 uint32_t version, bool cols = false);
    int ink_owed(int key, uint32_t layer, uint32_t version) const;
    void ink_owe(int key, Rect dirty)
    {
        if (key <= 0 || key >= (int)ink_.size() || dirty.empty())
            return;
        std::vector<uint32_t>& in = ink_[(size_t)key];
        for (int b = std::max(0, (dirty.y0 - 1) / kGlInkRows); b < (int)in.size() && b * kGlInkRows <= dirty.y1; b++)
            in[(size_t)b] = kGlInkOwed;
    }
    const uint32_t* ink(int key, int& bins) const;
    const uint32_t* now(int key, int* stride, bool other = false, Rect* owed = nullptr, uint32_t* version = nullptr,
                        uint32_t* layer = nullptr) const;
    void owe_rects(int key, uint32_t layer, uint32_t version, std::vector<Rect>& rects);
    bool owes(int key) const
    {
        int stride = 0;
        Rect owed;
        return now(key, &stride, false, &owed) && !owed.empty();
    }
    bool held(int key, uint32_t layer, uint32_t version) const;
    bool whole(int key, uint32_t layer) const;
    bool layer_whole(uint16_t layer, uint32_t version, Rect rows = {}) const;
    bool layer_kept(uint16_t layer, uint32_t version) const { return gpu_ready() && layer_whole(layer, version); }
    bool layer_stands(uint16_t layer, Rect at, uint32_t gen, uint32_t rows_gen) const;
    bool stand_take(uint16_t layer, Rect at);
    bool layer_rows(uint16_t layer, uint32_t version, int y0, int y1) const;
    static constexpr bool held_rows(uint16_t, uint32_t, int, int, WindowRows&) { return false; }
    static constexpr void show_rows(const FrameSources&, uint16_t, int, int) {}
    static constexpr void show_apart(const FrameSources&, uint16_t) {}
    int rows_owed(uint16_t layer, uint32_t version) const;
    bool rest_keep(uint16_t layer, uint32_t version) const { return gpu_ready() && layer_whole(layer, version); }
    uint32_t layer_held(uint16_t layer) const;
    int pack_key(uint16_t layer) const { return id_key(layer); }
    int pack_rows(uint16_t layer, uint32_t version) const;
    bool pack_source(uint16_t layer, const Op& o, GlSrc& s) const;
    bool piece_bound(uint16_t layer) const;
    bool stand_stalled() const { return stand_on_ && stand_idle_ >= kStandTicks; }
    bool pair_held(int key, uint32_t version) const;
    bool pin_view(uint16_t layer, uint32_t version, const PaintedExt* at = nullptr);
    bool pair_owed(int key, uint32_t version) const;
    bool pair_even(uint16_t layer, uint32_t version) const
    {
        return kCopyClasses == 0 || !pair_owed(painted_key(layer), version);
    }
    void unpin_view();
    bool pane_held(int key, uint32_t layer, uint32_t version) const { return held(key, layer, version); }
    static constexpr bool rest_warm() { return true; }
    void paint_ahead(const FrameSources& src, const uint16_t* layers, int n, int64_t& budget, int64_t allowance = -1,
                     int64_t end = -1);
    bool painted_once(uint16_t layer) const
    {
        int k = painted_key(layer);
        return k > 0 && k < (int)paint_.size() && paint_[(size_t)k].calls > 0;
    }
    bool strip_rest(const FrameSources& src, uint16_t layer, int64_t& budget);
    void paint_share(const FrameSources& src, uint16_t layer, int64_t& budget, int64_t allowance, int64_t& room);
    int64_t paint_unspent(const FrameSources& src, const uint16_t* layers, int n, bool still);
    AheadMark ahead_mark() const { return {ahead_used_, stats().upload}; }
    void paint_since(const FrameSources& src, const uint16_t* layers, int n, const AheadMark& m,
                     const uint16_t* masters = nullptr, const uint32_t* versions = nullptr, int nm = 0);
    bool paint_whole(const FrameSources& src, uint16_t layer, uint32_t version, Rect rows = {})
    {
        paint_since(src, &layer, 1, ahead_mark());
        return layer_whole(layer, version, rows);
    }
    static constexpr bool spans() { return board::kGlUpSpans > 0; }
    static constexpr int64_t up_share(int64_t budget) { return spans() ? std::min(budget, kGpuUpTick) : budget; }
    void take_scratch_ns(int64_t& paint, int64_t& copy)
    {
        paint = std::exchange(scratch_paint_ns_, 0);
        copy = std::exchange(scratch_copy_ns_, 0);
    }
    void masters_ahead(const FrameSources& src, int64_t& budget);
    void ahead_open(const uint16_t* layers, int n, bool on, bool issue = true);
    void ahead_once(int key, bool band = false, int rows = 0, bool unseen = false)
    {
        if (board::kGlUpSpans > 0 || (kCopyClasses > 0 && (band || table_.dirty(key))))
            table_.ahead_once(key, band, rows, unseen);
    }
    void share_ahead(int key, bool live)
    {
        if (spans() && live)
            table_.ahead_once(key, false, 0);
    }
    int64_t copy_left(int key, bool& near) const
    {
        int64_t n = 0;
        near = true;
        if constexpr (kCopyClasses > 0) {
            int rows = table_.copy_left(key);
            near = rows <= board::kGlOwnAhead;
            n = (int64_t)rows * shape(key).w * (int64_t)sizeof(uint32_t);
        } else if constexpr (board::kGlUpSpans > 0) {
            n = table_.span_left(key);
            near = n <= kGpuUpTick;
        }
        return n;
    }
    bool copy_owed(uint16_t layer, uint32_t version) const;
    void page_copy(uint16_t layer, uint32_t version);
    void copy_ahead(uint16_t layer)
    {
        int key = painted_key(layer);
        key = key ? key : master_key(layer);
        if (key && table_.bound(key))
            ahead_once(key, true);
    }
    int layer_keys(uint16_t layer, int* keys) const;
    Rect key_place(int key) const;
    Rect key_part(int key, Rect r) const;
    int copy_rows(uint16_t layer, Rect rows = {}) const;
    int copy_in(uint16_t layer, Rect rows) const;
    void copy_stale(uint16_t layer, Rect drawn = {}, int least = 0);
    void copy_none() { table_.ahead_none(); }
    void copy_seen(uint16_t layer, Rect seen, int near, int least);
    void master_ink(int key);
    void master_warm(const FrameSources& src, uint16_t layer, uint32_t version, int64_t& budget, bool both = false);
    void touch(const FrameSources& src, uint16_t layer, const PaintedExt& e);
    void touch_vacant(const FrameSources& src, uint16_t layer, const PaintedExt& e);
    void pin(const uint16_t* keys, int n);
    void span_keys(const uint16_t* keys, int n, bool input);
    bool span_post();
    void pack_near(int key) { pack_hint_ = key; }
    bool snapshot(const Frame& f, const FrameSources& src, int key, uint32_t layer, uint32_t version, Rect damage,
                  bool ring, const DamageList* parts = nullptr);
    bool snap_held(int key, uint32_t layer, uint32_t version);
    bool snap_carry(int key, uint32_t layer, uint32_t version);
    void snap_drop(int key);
    void snap_gone();
    bool sampled(int key) const;
    bool pin_twin(int key, uint32_t layer, uint32_t version)
    {
        return open_ && p_->gpu_up() && table_.pin(key, layer, version);
    }
    void unpin_twin(int key) { table_.unpin(key); }
    bool pin_held(int key, uint32_t layer, uint32_t version) const
    {
        return table_.pinned(key) && held(key, layer, version);
    }
    static constexpr uint32_t pin_slot(int key) { return (uint32_t)key | kGpuHeldSrc; }
    bool pinned(int key) const { return std::find(pins_.begin(), pins_.end(), (uint16_t)key) != pins_.end(); }
    bool masters_owed(const FrameSources& src) const;
    bool master_whole(const FrameSources& src, uint16_t layer, uint32_t version) const;
    bool master_owed(const FrameSources& src, uint16_t layer, uint32_t version) const;
    bool master_copy(const FrameSources& src, uint16_t layer, uint32_t version, bool slim = false);
    bool master_copy(const FrameSources& src, uint16_t layer, uint32_t version, Rect rows);
    void warm_slim(bool on, bool go)
    {
        slim_on_ = on;
        slim_left_ = on && go ? kGpuUpRate : 0;
    }
    void copy_slim(uint16_t layer) { table_.copy_slim(layer ? set_key(layer) : 0); }
    bool master_copying(const FrameSources& src, uint16_t layer, uint32_t version) const;
    void late_copies(const uint16_t* layers, int n);
    void master_pieces(const FrameSources& src, uint16_t layer, Rect at, int64_t& budget);
    bool pieces_rows(const FrameSources& src, uint16_t layer, Rect at) const;
    int rows(int key, uint32_t layer, uint32_t version, int* first = nullptr) const;
    bool bound(int key) const { return open_ && table_.bound(key); }
    uint32_t key_serial(int key) const { return key > 0 && key < (int)recs_.size() ? recs_[(size_t)key].serial : 0; }
    int buf_key(uint32_t id) const;
    void warm(Warm owner, const uint16_t* keys, int n);
    void warm_first(Warm owner, int key);
    void warm_layers(WarmBy by, Warm owner, const FrameSources* src, const uint16_t* ids, int n);
    void drop_layers(const uint16_t* ids, int n);
    void unqueue()
    {
        if (p_)
            p_->gpu_unqueue();
    }
    void warm_now(uint16_t layer, int64_t& budget, int64_t spare = 0, int64_t end = -1);
    bool warm_first(uint16_t layer, int64_t& budget);
    bool layer_near(uint16_t layer) const;
    bool warm_drag(int64_t end);
    void rest_step(const RestTick& tick);
    void late_step(const RestTick& tick);
    void own_style(bool on);
    void own_leave(bool on);
    bool own_leaving() const;
    bool warm_owed() const;
    bool warm_owed(WarmBy by) const;
    bool warm_miss(uint16_t layer) const;
    int64_t rest_spent() const { return ahead_used_ - rest_up_; }
    size_t held_bytes() const
    {
        size_t n = band_.held_bytes() + half_.held_bytes();
        for (const PaintRec& r : paint_)
            n += r.px.held_bytes() + mem::block(r.cov.capacity());
        for (const Layer& l : scratch_)
            n += l.held_bytes();
        return n;
    }
    GpuStats stats() const;
    struct SlotRead {
        std::vector<uint32_t> px;
        int w = 0, h = 0, twin = -1;
        uint32_t version = 0, from = 0, seq = 0;
        const char* why = nullptr;
    };
    bool master_read(uint16_t layer, SlotRead& out);
    GlPanTex master_tex(uint16_t layer) const;
    bool master_held(uint16_t layer) const;
    enum class Spend { Other, Ahead, Prep, Press };
    void set_tick_budget(int64_t bytes) { tick_ = bytes; }
    void run_paint(int64_t bytes) { run_paint_ = bytes; }
    void hold_tick(int64_t bytes, bool list = false)
    {
        hold_tick_ = bytes;
        list_hold_ = list;
    }
    void lyric_window(int64_t bytes, bool after = false)
    {
        lyr_after_ = after;
        lyr_room_ = after ? std::min(bytes, tick_) : bytes;
        lyr_slow_ = false;
    }
    void lyric_slow()
    {
        lyr_room_ = std::min(lyr_room_, kGpuSendRate * kLyrPartUs / 1000);
        lyr_slow_ = true;
    }
    void lyric_wait()
    {
        lyr_room_ = 0;
        lyr_slow_ = true;
    }
    void rest_room(int64_t bytes) { rest_room_ = bytes; }
    int64_t rest_ns() const { return rest_ns_; }
    int64_t lyric_early() const { return lyr_early_; }
    int64_t twins_owed() const { return twins_owed_; }
    void set_paint_budget(int64_t bytes) { paint_tick_ = bytes; }
    void set_paint_ticks(int n) { paint_tick_ = n * kGpuPaintTick; }
    void joint(bool on) { joint_ = on; }
    void rest_paint(bool on) { rest_paint_ = on; }
    bool holding() const { return run_.in_hold; }
    int held_key() const { return run_.in_hold && due_ ? held_.key : 0; }
    int64_t painted() const { return painted_; }
    void spend(int64_t bytes, Spend kind = Spend::Other)
    {
        ahead_used_ += bytes;
        spent_[(int)kind] += bytes;
    }
    GpuPaths& paths() { return paths_; }
    GpuPaths paths() const { return paths_; }
    GpuUps ups_of(uint32_t seq) const;
    GlHeld held() const { return held_; }
    void set_framed(bool on) { framed_ = on; }
    void rest(bool on) { rest_ = on; }
    void tick(bool animating);
    bool land_skip(Presenter& p, Land& land);
    bool left_out() const { return due_; }
    bool leaned() const { return leaned_; }
    void cmd_t(fx t) { cmd_t_ = t; }
    int snap_step() const { return snap_.step; }
    int snap_boxes() const { return snap_.boxes; }
    Rect snap_rows() const { return snap_.rows; }
    GpuPost snap_post() const { return snap_.post; }
    uint32_t snap_seq() const { return snap_.seq; }
    uint32_t last_post() const { return posted_seq_; }
    std::string snap_why() const
    {
        char b[200];
        std::snprintf(b, sizeof b,
                      "snapshot step %d lowered %d miss op %d id %u layer %u why %u, stale op %d, pool %d, post %d",
                      snap_.step, (int)snap_.lw, snap_.miss.op, (unsigned)snap_.miss.id, (unsigned)snap_.miss.layer,
                      (unsigned)snap_.miss.why, snap_.stale_op, (int)snap_.pool, (int)snap_.post);
        return b;
    }
    std::string snap_holder() const;
#if FD_DEVCTL
    static void dev_lean(bool on) { dev_lean_ = on; }
    static void dev_miss()
    {
        dev_late_ = dev_misfit_ = dev_shade_ = kDevMissFrames;
        dev_end_ = 1;
        GpuDevice::dev_refuse = kDevMissFrames;
        log_info("funeos: gl miss forced: %d frames late, %d frames over their class, %d frames of the np shade, the "
                 "last frame of %d page move, %d frames refused\n",
                 dev_late_, dev_misfit_, dev_shade_, dev_end_, kDevMissFrames);
    }
#endif
#ifndef FD_ALSA
    void (*shot_snap_fn)(void* ctx, const GlFrameCmd& c, int key) = nullptr;
    int shot_pack(int key) const { return pack_of(key) >= 0 ? packs_[(size_t)pack_of(key)].buf : -1; }
    void shot_place(bool on) { place_ = on; }
    void* shot_snap_ctx = nullptr;
    std::string shot_snap_why() const { return snap_why(); }
    std::string shot_try_why() const
    {
        char b[120];
        std::snprintf(b, sizeof b, "why %u miss op %d id %u layer %u why %u", (unsigned)why_, miss_.op,
                      (unsigned)miss_.id, (unsigned)miss_.layer, (unsigned)miss_.why);
        return b;
    }
    GlMiss shot_miss() const { return miss_; }
    std::string shot_paint(uint16_t layer) const
    {
        int key = painted_key(layer);
        if (!key || key >= (int)paint_.size())
            return "no painted key";
        const PaintRec& r = paint_[(size_t)key];
        GpuSlotSize s = shape(key);
        Rect owed = r.left.all();
        char b[220];
        std::snprintf(b, sizeof b,
                      "key %d known %d have %d dirty %d want %u ram %u left %d rows calls %u tex %dx%d slot %dx%d held %d",
                      key, (int)r.known, (int)r.have, (int)r.dirty, r.want, r.ram, owed.y1 - owed.y0, r.calls, r.t.w,
                      r.t.h, s.w, s.h, (int)held(key, gpu_painted_id(key, r.e.gen), r.ram));
        return b;
    }
    bool group_held(int key, uint32_t& ver, int& cur) const
    {
        if (key <= 0 || key >= (int)groups_.size())
            return false;
        const GroupRec& g = groups_[(size_t)key];
        ver = g.ver;
        cur = g.cur;
        return g.cur >= 0 && g.whole[g.cur] && g.bver[g.cur] == g.ver;
    }
    void force(int frames, int kind)
    {
        force_ = frames;
        force_kind_ = kind;
    }
    void wedge(int frames) { wedge_ = frames; }
    void set_cut(int cuts) { cut_ = cuts; }
    bool buf(uint32_t id, uint32_t& layer, uint32_t& version) const;
    uint32_t serial_misses() const { return serial_misses_; }
    uint32_t evictions() const { return evictions_; }
    uint32_t resampled() const { return resampled_; }
    bool posted_has(int key) const;
    bool warm_has(int key) const;
    void shot_evict(int key);
    void shot_frame() { frame_++; }
    bool painted_twin(int key, uint32_t& ram, uint32_t& want, Rect& left) const;
    bool painted_fit(int key, int& w, int& h, int64_t& bytes) const;
    bool painted_held(int key) const;
    uint32_t paint_calls(int key) const
    {
        return key > 0 && key < (int)paint_.size() ? paint_[(size_t)key].calls : 0;
    }
#endif
    bool due() const { return due_ || cpu_.due(); }
    void drop_held();
    bool book_waits() const;
    bool book_take();
    void book_over();
    bool book_back();
    bool book_out() const { return book_out_; }
    bool book_shorts() const;
    uint32_t book_short(const uint32_t* from);
    int class_bufs(int cls) const
    {
        int held = cls == kClsScreen ? (int)std::count(owner_.begin(), owner_.end(), kHeldBack) : 0;
        return classes_[(size_t)cls].bufs - held;
    }
    bool word_rooms() const { return glproto::kPackWords && open_; }
    void word_room(int w, int h);
    bool word_short(int cols, int rows, int half) const;
    bool text_short(int key);
    GpuPath path() const { return run_.path; }
    bool lands() const { return run_.path == GpuPath::Gpu; }
    bool cpu_run() const { return run_.path == GpuPath::Cpu; }
    bool cpu_draws() const { return cpu_draws_; }
    void close_copy(int key)
    {
        if (kCopyClasses > 0 && key == gl::MvB0)
            table_.first_copy(key, true);
    }
    void close_done()
    {
        if (kCopyClasses > 0)
            table_.first_copy(gl::MvB0, false);
    }
    bool snap_barred() const { return snap_bar_; }
    bool gpu_on() const { return gpu_ready() && !gpu_off(); }
    static constexpr bool holds_twins() { return true; }
    static constexpr bool composes_ground() { return true; }
    static constexpr bool paints_covers() { return true; }
    static constexpr bool reads_bands() { return true; }
    static constexpr bool draws_blocks() { return false; }
    static constexpr bool moves_tiles() { return true; }
    static constexpr bool page_over() { return board::kGlPageOver; }
    static constexpr int up_rows() { return (int)(kGpuUpTick / ((kPortraitW + 2) * (int64_t)sizeof(uint32_t))); }
    static constexpr int64_t up_part() { return std::min(kGpuUpTick, kGpuUpRate); }
    int64_t wait_tick() const { return (page_wait_ ? kWaitTicks : 1) * kGpuUpTick; }
    static constexpr bool scales_levels() { return true; }
    bool drop_secret(uint16_t layer, uint32_t version);
    uint64_t run_seq() const { return run_.seq; }
    bool motion_shown() const { return run_.seq != 0 && !run_.rest; }
    bool start_held() const { return run_.path == GpuPath::None && run_.in_hold; }
    bool picture_waits() const
    {
        return start_held() && held_key() != 0 && gpu_key_def(held_key()).kind == GpuKind::Master;
    }
    bool tick_over() const { return run_.in_hold || tick_over_; }
    bool upload_named(int key, GpuLayer& l, const SlotDamage* d = nullptr);
    bool run_uploads() const { return run_.uploads; }
    int64_t tick_budget() const { return tick_; }
    int send_ticks(int64_t bytes) const { return (int)(bytes / std::max<int64_t>(tick_, 1) + 1); }
    int64_t begin_budget() const;
    int64_t ahead_used() const { return ahead_used_; }
    int64_t spare_room() const
    {
        int64_t sent = (int64_t)(table_.upload() - ups_.from);
        return std::max<int64_t>(std::min(tick_ - ups_.ahead, ups_.room) - sent, 0);
    }
    int64_t frame_room(int64_t budget) const;
    bool joins(const Frame& f, uint64_t seq) const;
    bool framed() const { return framed_; }
    bool frames(uint64_t seq) const { return run_.path == GpuPath::Gpu && run_.seq + 1 >= seq; }
    int depth() const { return run_.path == GpuPath::Gpu ? gl::depth_of(run_.label) : 1; }
    int depth_on(const char* label) const { return gpu_on() ? gl::depth_of(label) : 1; }
    const GlFrameCmd* cmd(int64_t& at, fx& t) const
    {
        at = cmd_at_;
        t = cmd_t_;
        return cmd_at_ < 0 ? nullptr : &cmd_;
    }

private:
    enum class Try : uint8_t { Ok, Stale, Hold, Cap, Paint, Slot, Gone, Moved, Direct, Pool };
    enum class Cls : uint8_t { NoForm, Moved, Down, Failed };
    enum : int { kSayTry = 0, kSayDown = 256, kSayMixed = 512, kSayOther = 768, kSayPage = 1024 };
    static constexpr uint8_t kWhyNoQuad = 7;
    struct Said {
        const char* label = "";
        int key = 0;
    };
    struct Run {
        const char* label = "";
        int phase = -1;
        uint64_t seq = 0;
        GpuPath path = GpuPath::None;
        int holds = 0;
        int64_t hold_vbl = -1;
        bool lost = false, moved = false, uploads = false;
        uint32_t run = 0, post = 0, first = 0;
        bool post_stale = false, land = false, nostale_said = false, in_hold = false, rest = false, long_said = false;
        bool end_posted = false;
        int posts = 0;
        int64_t lower = -1;
    };
    struct Src : GlSources {
        const GlTwins* twins = nullptr;
        GlBackend* gl = nullptr;
        bool source(const Op& o, GlSrc& s) const override;
        int pieces(const Op& o, GlSrc* out, int cap) const override;
        bool group(const Frame& f, int i, int end, const FrameSources& fs, Rect area, GlGroup& g) const override;
        int cut() const override { return gl->cut_; }
    };
    struct GroupRec {
        std::unique_ptr<GroupCopy> copy;
        uint32_t slots[Frame::kOps] = {};
        DamageLog log;
        uint32_t ver = 0, lost = 0, bver[2] = {};
        bool whole[2] = {}, changed = false;
        int cur = -1;
    };
    struct KeyRec {
        uint32_t serial = 0, used = 0, left = 0, seen = 0;
        int n = 0, buf[2] = {-1, -1};
        bool said = false;
    };
    struct PackRec {
        int buf = -1;
        uint16_t key[kGpuPacks] = {};
    };
    struct MasterRec {
        GpuLayer l;
        uint32_t prev_ver = 0, prev_lver = 0;
        uint32_t ver = 0;
        bool known = false, cover = false, stale_ok = false, stale_start = false, move = false;
    };
    struct PaintRec {
        PaintedExt e;
        bool known = false, have = false, dirty = false, said = false, both = false, secret = false;
        Layer px{0, 0};
        std::vector<uint8_t> cov;
        int cw = 0, ch = 0;
        bool one = false;
        int dw() const { return one ? cw : px.buf.w; }
        int dh() const { return one ? ch : px.buf.h; }
        MipView v;
        GlPanTex t;
        uint32_t ram = 0, want = 0, gen = 0, calls = 0, wait_ver = 0, nogrow = 0, nogrow_ver = 0, pgen = 0, lgen = 0;
        int flat = -1, band = -1, way = 0;
        Rect reach, view;
        uint32_t wait_land = 0, left_ver = 0;
        bool waits = false, gone = false, keep_all = false, edge0 = false, edge1 = false;
        bool waits_at(uint32_t v, uint32_t land) const { return waits && wait_ver == v && (gone || wait_land == land); }
        Rect keep, good;
        GpuBandList left, acc;
        DamageLog log;
    };
    struct WarmSet {
        WarmBy by{};
        Warm owner = Warm::Rest;
        const FrameSources* src = nullptr;
        std::vector<uint16_t> ids;
        std::vector<uint32_t> miss;
        int64_t named = 0;
        bool whole = false;
    };
    struct HoldRec {
        int key = 0;
        PaintedExt e;
        std::vector<uint32_t> ink;
    };
    struct QpSaid {
        uint32_t ver = 0, stand = 0, newest = 0;
        const char* how = nullptr;
    };
    Try attempt(Frame& f, const FrameSources& src, Presenter& p, FrameHooks& h, const ShowOpts& o, GlStale& stale,
                bool skip = true);
    Shown run(Frame& f, const FrameSources& src, Presenter& p, int64_t now, FrameHooks& h, const ShowOpts& o,
              const GlPostParts& parts);
    bool probe_none(const Frame& f, Presenter& p, uint32_t epoch);
    void count(Try r);
    void tally(Cls c, GpuFail r = kGpuFails);
    void tally_try(const Frame& f, Try t);
    void tally_post(GpuPost r, GpuWhy w);
    int chain_key(const Op& o) const;
    void say_cpu(const Frame& f, Try t, const GlStale* stale = nullptr);
    static int say_key(Try t, int why);
    int down_of(const Presenter& p) const;
    void say_down(const Frame& f, int cause) const;
    bool cpu_onset(const char* label, int key);
    void supersede(Rect r);
    bool open();
    bool resident(int key) const;
    bool bind(int key, int tiers, bool quiet = false);
    void say_short(int key);
    bool bind_packed(int key, int tiers);
    bool bind_stacked(int key, int tiers, bool quiet);
    int claim(int cls, int tiers, int key);
    bool make_room(int cls, int need, int tiers, int key, bool dry = false);
    enum class Busy : uint8_t { Pool, Wait, Bound };
    Busy busy_bind(int key);
    bool set_owed(const WarmSet& w, bool landing = true) const;
    bool clean(const PaintRec& r, uint32_t version) const;
    bool layer_waits(uint16_t layer, int key, uint32_t version, bool landing) const;
    int pack_of(int key) const;
    void evict(int key, int by = 0);
    void shrink();
    void pend_free();
    bool keep(int key) const;
    void demand(int cls, int key);
    void named_high(const char* label);
    void say_sent(const char* label);
    void collect(const Frame& f, const FrameSources& src);
    bool drawn_kept() const;
    int id_key(uint16_t layer) const;
    bool id_maps(uint16_t layer, const FrameSources& src, PaintedExt& e, LayerRef& r, GpuKind& kind) const;
    int id_ask(uint16_t layer, const FrameSources& src, bool frame = false);
    enum class Rows { None, Wait, Freed };
    template <class Fn> Rows rows_free(Fn&& of, bool later, uint32_t done);
    bool drawn_later(int key);
    int id_make(uint16_t layer, GpuKind kind, int w, int h, int bufs, bool cover, bool pieces, bool tight = false,
                bool frame = false);
    int piece_keys(uint16_t layer, int* keys) const;
    int piece_make(uint16_t layer, GpuKind kind, int w, bool frame);
    bool piece_ext(int key, const PaintedExt& e, Rect view, const LayerRef* bands = nullptr, bool steer = false);
    bool band_whole(int key, int b, Rect reach, int hp, uint32_t version) const;
    bool pieces_whole(const int* keys, int n, uint32_t version, Rect rows = {}, const LayerRef* bands = nullptr) const;
    int64_t piece_owed(int key, uint32_t version) const;
    int master_key(uint16_t layer) const;
    int master_copy_slot(const FrameSources& src, uint16_t layer, uint32_t version, uint32_t& id) const;
    bool rest_post(int slot, uint32_t layer, uint32_t version, bool slim = false, const Rect* rows = nullptr);
    bool slim_on_ = false;
    int64_t slim_left_ = 0;
    void edge_end(const char* why);
    uint16_t layer_of(int key) const;
    int set_key(uint16_t layer) const;
    void near_copies();
    bool in_sets(uint16_t layer) const;
    const WarmSet* first_set(uint16_t layer, const WarmSet* but) const;
    void union_keys(std::vector<uint16_t>& out) const;
    int64_t warm_up(int64_t& budget, int64_t left, bool frame, int64_t end = -1, uint16_t only = 0,
                    const FrameHooks* h = nullptr);
    int64_t window_part(int64_t most, int64_t row) const;
    bool warm_late(int64_t& budget, int64_t paint, int64_t copy, bool one = false) const;
    bool touched() const { return run_.in_hold && stop_ && *stop_ && (*stop_)(); }
    int64_t tick_left() const { return std::max<int64_t>(tick_own_ - (int64_t)(table_.upload() - tick_from_), 0); }
    int64_t named_bytes() const;
    template <class Fn> bool by_clock(int64_t row, Fn&& send, bool half = false);
    void warm_rest(const RestTick& tick, uint16_t wanted);
    void warm_waits(const RestTick& tick);
    void wait_copies(bool waits);
    bool passes(uint16_t id) const { return !pass_ || std::find(pass_, pass_ + pass_n_, id) != pass_ + pass_n_; }
    bool warm_said();
    bool own_owed() const;
    std::vector<uint32_t> own_ids(bool style, bool fresh) const;
    void own_drop(bool on);
    int sets_owed(bool landing = true) const;
    void warm_spans();
    void span_ahead(const uint16_t* keys, int n, int64_t cap);
    void drop_gone();
    int64_t paint(const Frame& f, const FrameSources& src, const uint16_t* warm, int nw, int64_t& budget,
                  int64_t allowance = -1, bool ahead = false, int64_t room = 0, bool later = false);
    int64_t on_time_room(const Presenter& p) const;
    bool takes(int key, uint32_t layer, uint32_t version, bool band = false);
    bool slot_ready(int key, uint32_t& done);
    void paint_scratch(int key, PaintRec& r, const FrameSources& src, int64_t& budget, int64_t& left, bool lead);
    static int band_rows(int w, int64_t left, int64_t budget);
    bool grows(int key, uint32_t layer, uint32_t version, bool stamp) const;
    void grow(int key, uint32_t layer, uint32_t version, bool stamp);
    void paint_band(int key, PaintRec& r, const FrameSources& src, int64_t& budget, int64_t& left, bool view = false);
    void paint_twin(int key, PaintRec& r, const FrameSources& src, int64_t& budget, int64_t& left);
    static void paint_wipe(PaintRec& r);
    bool painted_source(int key, const Op& o, GlSrc& s) const;
    void stand_expired(int key, const Op& o) const;
    bool stand_live(int key) const;
    enum class Draw { Pinned, Cur, Stand, Stale, Hold };
    Draw draw_of(int key, uint32_t version, uint32_t stand) const;
    void take_ext(PaintRec& r, const PaintedExt& e);
    void stand_reset();
    const HoldRec* hold_of(int key, uint32_t version) const;
    bool master_source(int key, const Op& o, GlSrc& s) const;
    bool strip_source(int key, const Op& o, GlSrc& s) const;
    void master_fit(int key, const LayerRef& r, uint32_t version);
    void master_sync(int key, const LayerRef& r, uint32_t version);
    bool master_owes(int key, const FrameSources& src, bool follow) const;
    bool master_ext(int key, const LayerRef& r, Rect view);
    bool upload_half(int key, const LayerRef& r, MasterRec& m, int64_t& budget);
    bool mix_flatten(int key, MasterRec& m, uint32_t version);
    void masters(const Frame& f, const FrameSources& src, int64_t& budget, bool parts = false);
    void strips(const Frame& f, const FrameSources& src, int64_t& budget);
    void strip_put(int k, uint16_t layer, const PaintedExt& e, const FrameSources& src, int64_t& budget);
    bool group_source(const Frame& f, int i, int end, const FrameSources& fs, Rect area, GlGroup& g);
    void group_posted(uint32_t seq);
    void flats_lost();
    template <class P, class S>
    int64_t part_paint(P& q, const Frame& f, const FrameSources& src, S& p);
    template <class P> void part_none(P& q) { q.nprev = 0; }
    template <class P> void part_bind(P& q)
    {
        q.part_of = &GlBackend::part_of<P>;
        q.part_ctx = this;
    }
    template <class P> static bool part_of(const void* ctx, const Op& o, uint8_t why);
    template <int K = kGpuNpMixFlatKey> bool mix_flat_holds(uint32_t version) const
    {
        const MasterRec& f = master_[(size_t)K];
        return f.known && f.l.painted && f.ver == version && held(K, gpu_key((uint16_t)K, f.l), f.l.ver);
    }
    template <int K = kGpuNpMixFlatKey> bool mix_flat_src(int key, const MasterRec& m, const Op& o, GlSrc& s) const
    {
        if (key != gl::NpMix || (m.known && m.ver == o.version && m.l.rows >= m.l.t.h) || !mix_flat_holds<K>(o.version))
            return false;
        const GpuLayer& l = master_[(size_t)K].l;
        s = GlSrc{(uint32_t)K, 0, 0, kGpuPackW, kGpuPackH, (double)l.ox, (double)l.oy, 2, GlFmt::Opaque};
        return true;
    }
    template <int K = kGpuNpMixFlatKey> void mix_flat_mark(const MasterRec& m, uint32_t version, int j, uint32_t seq)
    {
        MasterRec& f = master_[(size_t)K];
        f.l.t = m.l.t;
        f.l.ox = m.l.ox;
        f.l.oy = m.l.oy;
        f.l.ver = m.l.ver;
        f.l.painted = true;
        f.l.rows = f.l.t.h;
        f.ver = version;
        f.known = true;
        table_.flat(K, j, seq, gpu_key((uint16_t)K, f.l), f.l.ver);
    }
    bool read_buf(int key, int j, const GlPanTex& t, SlotRead& out);

    CpuBackend cpu_;
    Presenter* p_ = nullptr;
    const Presenter* scr_ = nullptr;
    GlNoTwins no_twins_;
    GlTwins* twins_ = nullptr;
    std::vector<GpuSlotSize> classes_;
    GpuClassMask evict_ = 0;
    bool open_ = false, pool_fail_ = false, nostale_held_ = false, directed_ = false, window_dry_ = false;
    bool up_probe_ = false, first_up_ = true, unshown_ = true;
    int nostale_key_ = 0;
    uint32_t nostale_ver_ = 0, directs_ = 0, undrawn_ = 0;
    SlotTable table_;
    std::vector<SlotBuf> pool_;
    std::vector<int> pool_cls_, owner_;
    static constexpr int kHeldBack = -2;
    size_t book_at_ = 0;
    bool book_out_ = false;
    std::vector<PackRec> packs_;
    int pack_hint_ = 0;
    bool place_ = true;
    std::vector<KeyRec> recs_;
    std::vector<PaintRec> paint_;
    std::vector<MasterRec> master_;
    std::vector<uint16_t> pins_;
    std::vector<std::pair<uint16_t, int64_t>> sent_keys_;
    std::vector<HoldRec> held_pins_;
    std::vector<GroupRec> groups_;
    std::vector<std::vector<uint32_t>> ink_;
    int cut_ = kGlCutAll;
    GlFlat flat_;
    std::vector<Layer> scratch_;
    Layer band_{0, 0};
    MipLevelT<X888> half_;
    int demand_high_ = 0, named_ = 0, named_all_ = 0;
    int64_t paint_tick_ = kGpuPaintTick, painted_ = 0;
    bool list_hold_ = false;
    int64_t run_paint_ = -1;
    bool page_wait_ = false;
    void painted_add(int64_t bytes, int shift = 2)
    {
        painted_ += bytes;
        paths_.painted_px += (uint32_t)(bytes >> shift);
    }
    std::vector<uint16_t> cur_, posted_, warm_[kWarmOwners], id_layers_;
    std::vector<WarmSet> sets_;
    std::vector<uint16_t> gone_;
    uint32_t posted_seq_ = 0, frame_ = 0, pool_gen_ = 0, stamp_ = 0;
    int64_t rest_up_ = 0, rest_at_ = -1;
    int rest_gate_ = 0;
    bool edge_ = false, edge_quiet_ = true, issue_on_ = false, issue_go_ = false;
    const char* edge_label_ = "";
    int edge_holds_ = 0, edge_copies_ = 0, issue_np_ = 0;
    std::array<int, 2> late_keys_{};
    uint32_t edge_since_ = 0, run_from_ = 0;
    uint64_t warm_aside_ = 0;
    bool wait_copy_ = false;
    bool rest_due_ = false, no_key_ = false, src_said_ = false, in_run_ = false, warm_bind_ = false;
    bool rows_wait_ = false, row_wait_ = false;
    std::vector<uint16_t> later_;
    const Frame* later_f_ = nullptr;
    const FrameSources* later_src_ = nullptr;
    bool snap_only_ = false, snap_missed_ = false, snap_bar_ = false;
    bool parts_said_ = false;
    bool cpu_draws_ = false;
    mutable bool fmt_said_ = false, stand_used_ = false, stand_on_ = false, stand_said_ = false;
    mutable QpSaid qp_said_[kQpPageIds];
    uint32_t stand_idle_ = 0, landed_ = 0;
    static constexpr uint32_t kStandTicks = 2, kUndrawnTicks = 30;
    static constexpr int64_t kLyrPartUs = 400, kWaitTicks = 2;
    std::vector<std::pair<uint16_t, uint32_t>> id_ops_;
    int snapped_ = 0;
    uint16_t hold_ids_[16] = {};
    uint32_t hold_vers_[16] = {}, hold_in_[16] = {}, hold_skips_ = 0;
    int hold_rows_[16] = {}, hold_n_ = 0;
    std::vector<uint32_t> flats_, strip_col_;
    int64_t scratch_paint_ns_ = 0, scratch_copy_ns_ = 0;
    struct TickRate {
        int64_t ns = 0, b = 0;
        int64_t of(int64_t n) const { return b ? ns * n / b : 0; }
    };
    TickRate paint_rate_[2], copy_rate_[2];
    int64_t warm_end_ = -1, named_end_ = -1, ahead_end_ = -1, show_tick_ = -1, tick_vbl_ = -1, owed_from_ = -1;
    int64_t tick_own_ = 0;
    uint64_t tick_from_ = 0;
    const std::function<bool()>* stop_ = nullptr;
    bool strict_ = false, tick_over_ = false, roomy_ = false;
    int64_t room_at_ = 0;
    bool owed_armed_ = false, own_style_ = false, own_kept_ = false;
    Src src_;
    Run run_;
    GpuPaths paths_;
    GlFrameCmd cmd_;
    int64_t cmd_at_ = -1;
    fx cmd_t_ = 0;
    int64_t tick_ = kGpuUpTick, ahead_used_ = 0, spent_[4] = {}, hold_tick_ = 0, twins_owed_ = 0, lyr_room_ = 0,
            rest_room_ = INT64_MAX, rest_ns_ = 0, lyr_early_ = 0;
    GlUps ups_;
    GpuUps ups_ring_[8];
    uint32_t ups_at_ = 0;
    int64_t lower_at_ = 0;
    bool due_ = false, framed_ = false, rest_ = false, joint_ = false, rest_paint_ = false, scheme_hold_ = false;
    bool scheme_held_ = false, drag_pass_ = false, lyr_after_ = false, lyr_slow_ = false, sized_ = false;
    const uint16_t* pass_ = nullptr;
    int pass_n_ = 0;
    bool pass_still_ = false;
    int scheme_ticks_ = 0;
    Rect owed_;
    uint32_t probe_ = 0;
    bool probe_none_ = false;
    Said said_[32];
    int said_n_ = 0, gpu_said_run_ = 0;
    GlMiss miss_;
    uint8_t why_ = 0;
    bool cls_ = false;
    GlHeld held_;
    uint32_t holds_ = 0;
    struct SnapWhy {
        int step = 0, stale_op = -1, boxes = 0;
        Rect rows;
        GlLowered lw = GlLowered::Ok;
        GlMiss miss;
        bool pool = false;
        GpuPost post = GpuPost::Posted;
        uint32_t seq = 0, last = 0, done = 0;
    } snap_;
    static constexpr uint32_t kPasses = 8;
    struct Pass {
        uint32_t seq = 0;
        const char* kind = "";
        const char* name = "";
        int key = 0;
    } passes_[kPasses];
    uint32_t passes_at_ = 0;
    void pass_note(uint32_t seq, const char* kind, int key, const char* name = "")
    {
        passes_[passes_at_++ % kPasses] = {seq, kind, name, key};
    }
    uint32_t serial_misses_ = 0, evictions_ = 0, resampled_ = 0;
#ifndef FD_ALSA
    int force_ = 0, force_kind_ = 0, wedge_ = 0;
#endif
    struct LeftOp {
        const char *label = "", *why = "";
        uint16_t id = 0, layer = 0;
        bool on = false, flat = false;
    };
    static constexpr int kLeftAsks = 60, kLeftAfter = 12, kLeftSays = 64, kDevMissFrames = 5;
    static constexpr int kStallRuns = 3, kOldPosts = 10 * kLeftAsks;
    static constexpr int64_t kLeftMs = std::min<int64_t>(2000, board::kGlHungNs / 2000000);
    const char* left_why(const Frame& f, GlLowered lw);
    int left_at() const { return miss_.op >= 0 ? miss_.op : miss_.paint; }
    LeftOp* left_of(const char* label, const Op& o);
    void left_note(const Frame& f, int at, const char* why);
    void left_flat(const Frame& f, const char* why);
    GlLowered lower_left(Frame& f, const FrameSources& src, GlStale& stale);
    bool left_land(Frame& f);
    bool old_land(const Frame& f, const GlStale& stale);
    bool old_known(const Frame& f) const;
    bool old_warm(const Frame& f, const GlStale& stale) const;
    bool old_same(const Frame& f, const FrameSources& src, const GlStale& stale) const;
    GlStale left_, left_ask_, left_seen_;
    LeftOp lefts_[32];
    const char *left_run_ = "", *refused_ = "";
    uint64_t left_form_ = 0;
    uint16_t misfits_[16] = {};
    int left_at_ = 0, left_said_ = 0, left_asks_ = 0, refused_said_ = 0;
    const char* old_run_ = "";
    uint64_t old_form_ = 0, old_got_ = 0;
    int old_asks_ = 0, old_posts_ = 0, stalls_ = 0;
    uint16_t pool_layer_ = 0;
    bool anew_ = false, old_said_ = false;
    static inline int dev_late_ = 0, dev_misfit_ = 0, dev_shade_ = 0, dev_end_ = 0;
    bool left_late_ = false, left_owed_ = false, misfit_ = false, dev_grow_ = false;
    bool lean_ = false, leaned_ = false;
#if FD_DEVCTL
    void lean_check(const GlFrameCmd& was, const std::vector<uint16_t>& keys, Try t);
    static inline bool dev_lean_ = false;
    uint32_t lean_seen_ = 0, lean_off_ = 0, lean_keys_ = 0, lean_wrote_ = 0;
#endif
};

static_assert(!GlBackend::kWarm || board::kMoveMaskResident, "the press paint writes content_ with its resident mask");

}
