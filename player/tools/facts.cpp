#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../board/board.h"
#include "../board/glkinds.h"
#include "../svc/uids.h"

#ifdef FD_FACTS_VALUES
#include <array>
#include <type_traits>

#include "../lib/thumbs.h"
#include "../ui/backend.h"
#include "../ui/tokens.h"
#endif

namespace fd::board {
namespace absent {
struct None {
};
constexpr None kColumnW{}, kCtlRouteKept{}, kExfatTreePass{}, kExfatUtf8Charset{}, kGlId{}, kGpuCounts{},
    kGpuCountsStyle{}, kGpuCountsTileGlow{}, kGpuCountsHomeGlow{}, kGpuCountsHomeItem{}, kGpuCountsHomeSub{},
    kGpuCountsPress{}, kHoldSpan{}, kHoldTravel{}, kJackWakeCount{}, kPcmCard{}, kPcmDevice{}, kPowerSpan{},
    kRecBusybox{}, kSetupDisk{};
constexpr None kGlLibDir{}, kGlLibs{}, kGlVersion{}, kGlOom{}, kGlAsBaseKb{}, kGlAsFloorKb{}, kGlNofile{}, kGlLateNs{},
    kGlHungNs{}, kGlReapNs{}, kGlHelperNodes{}, kGlPlayerRefuse{}, kGpuUpRate{}, kGpuSendRate{}, kGpuFrameUs{},
    kGpuDelta0KiB{}, kGpuRestMs{}, kGpuUpTick{}, kGpuPaintRate{}, kGpuPaintTick{}, kGpuBeginMs{}, kGpuHolds{},
    kGpuPoolKb{},
    kGlLoss{}, kGlRoutes{}, kGlNeed{}, kGlExts{}, kGlFragHigh{}, kGlOwnCopy{}, kGlOwnCopyPermille{}, kGlBoard{},
    kGlLoader{}, kGlProcAddr{}, kGpuEdgeHolds{}, kGlOpenSpanNs{}, kGlOpenRowNs{}, kGlOpenCopyNs{};
constexpr None kFbPeriodNs{}, kFbLatchNs{};
constexpr None kDataUuid{};
constexpr None kReadHelperKb{}, kReadIdsFree{}, kReadOpenId{}, kReadShelfId{};
#ifdef FD_FACTS_VALUES
constexpr None kSignFile{};
#else
constexpr const char* kSignFile = "";
#endif
}
using namespace absent;
}

namespace fd {

constexpr long id_of(long v) { return v; }

constexpr long id_of(board::absent::None) { return 0; }

constexpr bool in_range(long id, long base, long count) { return id >= base && id < base + count; }

static_assert(!*board::kFsckExfat || board::kFsckId > 0, "a board with fsck.exfat names its fsck uid in kFsckId");
static_assert(board::kFsckId == 0 ||
                  (board::kFsckId != board::kMtpId && board::kFsckId != board::kWebId &&
                   board::kFsckId != board::kDhcpId && board::kFsckId != id_of(board::kGlId) &&
                   board::kFsckId != id_of(board::kReadOpenId) &&
                   board::kFsckId != id_of(board::kReadShelfId) &&
                   !in_range(board::kFsckId, kSvcUidBase, kSvcUidCount) &&
                   !in_range(board::kFsckId, kSvcUidBase2, kSvcUidCount2)),
              "kFsckId is a uid no other id trait or service range takes");
static_assert(board::kFxId == 0 ||
                  (board::kFxId != board::kMtpId && board::kFxId != board::kWebId && board::kFxId != board::kDhcpId &&
                   board::kFxId != board::kFsckId && board::kFxId != id_of(board::kGlId) &&
                   board::kFxId != id_of(board::kReadOpenId) && board::kFxId != id_of(board::kReadShelfId) &&
                   !in_range(board::kFxId, kSvcUidBase, kSvcUidCount) &&
                   !in_range(board::kFxId, kSvcUidBase2, kSvcUidCount2)),
              "kFxId is a uid no other id trait or service range takes");

}

using namespace fd;

namespace {

const char* name(board::Gadget v)
{
    switch (v) {
    case board::Gadget::AndroidUsb:
        return "AndroidUsb";
    case board::Gadget::Configfs:
        return "Configfs";
    }
    return nullptr;
}

[[maybe_unused]] const char* name(board::UacKind v)
{
    switch (v) {
    case board::UacKind::None:
        return "None";
    case board::UacKind::Vendor:
        return "Vendor";
    case board::UacKind::Uac2:
        return "Uac2";
    case board::UacKind::Sony:
        return "Sony";
    case board::UacKind::Bridge:
        return "Bridge";
    }
    return nullptr;
}

const char* name(board::UpdateKind v)
{
    switch (v) {
    case board::UpdateKind::Ap80Iso:
        return "Ap80Iso";
    case board::UpdateKind::V1Ota:
        return "V1Ota";
    case board::UpdateKind::A105Ab:
        return "A105Ab";
    case board::UpdateKind::NwRec:
        return "NwRec";
    case board::UpdateKind::InitUpt:
        return "InitUpt";
    case board::UpdateKind::RkRec:
        return "RkRec";
    case board::UpdateKind::None:
        return "None";
    }
    return nullptr;
}

const char* name(board::JackKind v)
{
    switch (v) {
    case board::JackKind::None:
        return "None";
    case board::JackKind::Switch:
        return "Switch";
    case board::JackKind::Extcon:
        return "Extcon";
    }
    return nullptr;
}

[[maybe_unused]] const char* name(board::GlLoss v)
{
    switch (v) {
    case board::GlLoss::Cpu:
        return "Cpu";
    case board::GlLoss::End:
        return "End";
    }
    return nullptr;
}

const char* name(board::BackendKind v)
{
    switch (v) {
    case board::BackendKind::Cpu:
        return "Cpu";
    case board::BackendKind::Gl:
        return "Gl";
    }
    return nullptr;
}

[[maybe_unused]] const char* name(board::GlLoader v)
{
    switch (v) {
    case board::GlLoader::Bgal:
        return "Bgal";
    case board::GlLoader::Dl:
        return "Dl";
    }
    return nullptr;
}

const char* name(board::LedKind v)
{
    switch (v) {
    case board::LedKind::Pattern:
        return "Pattern";
    case board::LedKind::Pwm2:
        return "Pwm2";
    case board::LedKind::Regs:
        return "Regs";
    }
    return nullptr;
}

const char* name(board::LogCopy v)
{
    switch (v) {
    case board::LogCopy::None:
        return "None";
    case board::LogCopy::Cardfw:
        return "Cardfw";
    case board::LogCopy::Datafw:
        return "Datafw";
    }
    return nullptr;
}

const char* name(board::SetupForm v)
{
    switch (v) {
    case board::SetupForm::None:
        return "None";
    case board::SetupForm::Split:
        return "Split";
    case board::SetupForm::Format:
        return "Format";
    }
    return nullptr;
}

[[noreturn]] void fail(const char* key, const char* why)
{
    fprintf(stderr, "funeos-facts: %s %s\n", key, why);
    exit(1);
}

void text(const char* key, const char* v)
{
    if (!v)
        fail(key, "has a value with no name");
    if (strchr(v, '\n'))
        fail(key, "holds a newline");
    printf("%s=%s\n", key, v);
}

[[maybe_unused]] void text(const char*, board::None) {}

void num(const char* key, long long v)
{
    printf("%s=%lld\n", key, v);
}

[[maybe_unused]] void num(const char*, board::None) {}

void flag(const char* key, bool v)
{
    printf("%s=%d\n", key, v ? 1 : 0);
}

template <size_t N> void list(const char* key, const char* const (&v)[N])
{
    std::string s;
    for (size_t i = 0; i < N && v[i]; i++) {
        if (strchr(v[i], ','))
            fail(key, "holds a comma");
        if (i)
            s += ',';
        s += v[i];
    }
    text(key, s.c_str());
}

#ifdef FD_FACTS_VALUES
#define FD_STR2(x) #x
#define FD_STR(x) FD_STR2(x)
#define FD_TRAIT(n) trait(#n, board::n);

const char* name(board::VolumeLaw v)
{
    switch (v) {
    case board::VolumeLaw::Attenuation:
        return "Attenuation";
    case board::VolumeLaw::Index:
        return "Index";
    }
    return nullptr;
}

const char* name(board::KeyMap v)
{
    switch (v) {
    case board::KeyMap::Nav:
        return "Nav";
    case board::KeyMap::Icons:
        return "Icons";
    }
    return nullptr;
}

const char* name(board::Display v)
{
    switch (v) {
    case board::Display::Fbdev:
        return "Fbdev";
    case board::Display::Drm:
        return "Drm";
    case board::Display::Wayland:
        return "Wayland";
    }
    return nullptr;
}

[[maybe_unused]] const char* name(board::GlRoute v)
{
    switch (v) {
    case board::GlRoute::CpuFrame:
        return "CpuFrame";
    case board::GlRoute::CpuRun:
        return "CpuRun";
    case board::GlRoute::CpuSession:
        return "CpuSession";
    case board::GlRoute::LastWhole:
        return "LastWhole";
    case board::GlRoute::Held:
        return "Held";
    case board::GlRoute::End:
        return "End";
    case board::GlRoute::Layer:
        return "Layer";
    }
    return nullptr;
}

const char* name(board::GateMode v)
{
    switch (v) {
    case board::GateMode::Total:
        return "Total";
    case board::GateMode::Net:
        return "Net";
    }
    return nullptr;
}

const char* name(board::ColorScheme v)
{
    switch (v) {
    case board::ColorScheme::Teal:
        return "Teal";
    case board::ColorScheme::Red:
        return "Red";
    }
    return nullptr;
}

std::string fmt(const char* v)
{
    std::string s = "\"";
    for (const char* p = v; *p; p++) {
        if (*p == '"' || *p == '\\')
            s += '\\';
        if (*p == '\n')
            fail("a value", "holds a newline");
        s += *p;
    }
    return s + "\"";
}

std::string fmt(bool v)
{
    return v ? "1" : "0";
}

template <class T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>, int> = 0> std::string fmt(T v)
{
    if constexpr (std::is_signed_v<T>)
        return std::to_string(static_cast<long long>(v));
    else
        return std::to_string(static_cast<unsigned long long>(v));
}

std::string fmt(double v)
{
    char b[32];
    snprintf(b, sizeof b, "%.10g", v);
    return b;
}

template <class T, std::enable_if_t<std::is_enum_v<T>, int> = 0> std::string fmt(T v)
{
    const char* n = name(v);
    if (!n)
        fail("an enum value", "has no name");
    return n;
}

std::string fmt(const board::CodecTable& v)
{
    return "{" + fmt(v.file) + "," + fmt(v.port) + "," + fmt(v.bytes) + "}";
}

std::string fmt(const board::LevelLayout& v)
{
    return "{" + fmt(v.cols) + "," + fmt(v.sets) + "," + fmt(v.sdin1) + "," + fmt(v.play) + "," + fmt(v.hpout) + "}";
}

std::string fmt(const board::NvpSet& v)
{
    return "{" + fmt(v.name) + "," + fmt(v.mid) + "," + fmt(v.kas) + "}";
}

std::string fmt(const board::IdleNodes& v)
{
    return "{dpidle=" + fmt(v.dpidle) + ",cpulimit=" + fmt(v.cpulimit) + "}";
}

std::string fmt(const board::LedPwm& v)
{
    return "{" + fmt(v.red) + "," + fmt(v.blue) + "," + fmt(v.breathe) + "}";
}

std::string fmt(const board::LedLight& v)
{
    return "{" + fmt(v.base) + "," + fmt(v.lamp) + "}";
}

std::string fmt(const board::LedPick& v)
{
    return "{" + fmt(v.key) + "," + fmt(v.word) + "," + fmt(v.id) + "}";
}

std::string fmt(const board::KeySpan& v)
{
    return "{" + fmt(v.key) + "," + fmt(v.top) + "," + fmt(v.bottom) + "}";
}

std::string fmt(const board::Span& v)
{
    return "{" + fmt(v.top) + "," + fmt(v.bottom) + "}";
}

std::string fmt(const board::Kernel& v)
{
    return "{gadget=" + fmt(v.gadget) + ",gadget_path=" + fmt(v.gadget_path) + ",gadget_lun=" + fmt(v.gadget_lun) +
           ",gadget_inquiry=" + fmt(v.gadget_inquiry) + ",card_present=" + fmt(v.card_present) + ",backlight=" +
           fmt(v.backlight) + ",fb_sleep=" + fmt(v.fb_sleep) + ",fb_wait=" + fmt(v.fb_wait) + ",flip_marker=" +
           fmt(v.flip_marker) + ",panel_irq=" + fmt(v.panel_irq) + "}";
}

template <class T, size_t N> std::string fmt(const std::array<T, N>& v);

template <class T> std::string list(const T* v, size_t n)
{
    std::string s = "{";
    for (size_t i = 0; i < n; i++) {
        if constexpr (std::is_pointer_v<T>) {
            if (!v[i])
                break;
        }
        s += (i ? "," : "") + fmt(v[i]);
    }
    return s + "}";
}

template <class T, size_t N> std::string fmt(const T (&v)[N])
{
    return list(v, N);
}

template <class T, size_t N> std::string fmt(const std::array<T, N>& v)
{
    return list(v.data(), N);
}

std::string fmt(const board::EqCost& v)
{
    return "{band=" + fmt(v.band) + ",pcm=" + fmt(v.pcm) + ",dsd=" + fmt(v.dsd) + ",out=" + fmt(v.out) + ",pipe=" +
           fmt(v.pipe) + ",codec=" + fmt(v.codec) + ",budget=" + fmt(v.budget) + ",phone=" + fmt(v.phone) +
           ",pipe_budget=" + fmt(v.pipe_budget) + ",dsd_budget=" + fmt(v.dsd_budget) + "}";
}

std::string fmt(const board::WvCost& v)
{
    return "{base=" + fmt(v.base) + ",term=" + fmt(v.term) + ",dsd=" + fmt(v.dsd) + ",dop=" + fmt(v.dop) + ",line=" +
           fmt(v.line) + ",flt=" + fmt(v.flt) + "}";
}

std::string fmt(const board::MemPlay& v)
{
    return "{plateau_kb=" + fmt(v.plateau_kb) + ",excursion_kb=" + fmt(v.excursion_kb) + "}";
}

std::string fmt(const board::ArtPin& v)
{
    return "{art=" + std::to_string(v.art) + ",bt_art=" + std::to_string(v.bt_art) + "}";
}

std::string fmt(const board::MemBudget& v)
{
    return "{gate=" + fmt(v.gate) + ",gate_total_kb=" + fmt(v.gate_total_kb) + ",gate_net_kb=" + fmt(v.gate_net_kb) +
           ",ledger=" + fmt(v.ledger) + ",tiles=" + fmt(v.tiles) + ",glyphs=" + fmt(v.glyphs) + ",glyphs_scaled=" +
           fmt(v.glyphs_scaled) + ",search=" + fmt(v.search) + ",search_bytes=" + fmt(v.search_bytes) + ",read_ahead=" +
           fmt(v.read_ahead) + ",read_chunk=" + fmt(v.read_chunk) + ",prefetch=" + fmt(v.prefetch) + ",art_source=" +
           fmt(v.art_source) + ",bt_art_source=" + fmt(v.bt_art_source) + ",ram_kb=" + fmt(v.ram_kb) + ",copies=" +
           fmt(v.copies) + "}";
}

template <class T> void trait(const char* key, const T& v)
{
    if constexpr (!std::is_same_v<T, board::absent::None>)
        printf("trait %s %s\n", key, fmt(v).c_str());
}

void macro(const char* key, const char* v)
{
    printf("macro %s %s\n", key, strcmp(key, v) ? v : "-");
}

template <class T> std::string type_name()
{
    std::string s = __PRETTY_FUNCTION__;
    size_t a = s.find("T = ");
    if (a == std::string::npos)
        fail("type_name", "finds no T in __PRETTY_FUNCTION__");
    a += 4;
    return s.substr(a, s.find_first_of(";]", a) - a);
}

template <class T> constexpr bool loader_bgal(const T& v)
{
    if constexpr (std::is_same_v<T, board::GlLoader>)
        return v == board::GlLoader::Bgal;
    else
        return false;
}

void pred(const char* key, bool v)
{
    printf("pred %s %d\n", key, v ? 1 : 0);
}

int values()
{
    printf("board %s\n", board::kName);
    FD_TRAIT(kName) FD_TRAIT(kSvcBoard) FD_TRAIT(kScreenW) FD_TRAIT(kScreenH) FD_TRAIT(kBackdropW) FD_TRAIT(kBackdropH)
    FD_TRAIT(kFbBpp) FD_TRAIT(kFbRed) FD_TRAIT(kFbGreen) FD_TRAIT(kFbBlue) FD_TRAIT(kFbRotated) FD_TRAIT(kFbFlip)
    FD_TRAIT(kFbTe) FD_TRAIT(kFbNode) FD_TRAIT(kFrameBudgetUs) FD_TRAIT(kPanelCopyFills) FD_TRAIT(kDisplay)
    FD_TRAIT(kOutputW) FD_TRAIT(kOutputH) FD_TRAIT(kInkColsUs) FD_TRAIT(kHosted) FD_TRAIT(kInputTouch)
    FD_TRAIT(kFbPeriodNs) FD_TRAIT(kFbLatchNs)
    FD_TRAIT(kInputKeys) FD_TRAIT(kInputKeyDevs) FD_TRAIT(kInputAdcKeys) FD_TRAIT(kInputRing) FD_TRAIT(kInputRemote)
    FD_TRAIT(kJackSwitch) FD_TRAIT(kJackSwitch2) FD_TRAIT(kRemoteSw) FD_TRAIT(kInputPad) FD_TRAIT(kPadBus)
    FD_TRAIT(kPadVendor) FD_TRAIT(kPadProduct) FD_TRAIT(kPadPhys) FD_TRAIT(kPadLink) FD_TRAIT(kJackKind)
    FD_TRAIT(kJackExtcon) FD_TRAIT(kJackWakeCount) FD_TRAIT(kHoldSwitch) FD_TRAIT(kTouchRawW)
    FD_TRAIT(kHoldKey) FD_TRAIT(kHoldSwDev) FD_TRAIT(kHoldSwCode) FD_TRAIT(kHoldSwOn) FD_TRAIT(kDrmDisableFirst) FD_TRAIT(kDrmKeepPicture) FD_TRAIT(kFlipStampNow) FD_TRAIT(kVblankOffMs)
    FD_TRAIT(kTouchRawH) FD_TRAIT(kTouchBlankFb) FD_TRAIT(kKeyRingCw) FD_TRAIT(kKeyRingCcw) FD_TRAIT(kRingPairMs)
    FD_TRAIT(kKeyPrev) FD_TRAIT(kKeyPlay) FD_TRAIT(kKeyNext) FD_TRAIT(kKeyPower) FD_TRAIT(kKeyVolUp)
    FD_TRAIT(kKeyVolDown) FD_TRAIT(kKeyMap) FD_TRAIT(kNextKeyAbove) FD_TRAIT(kKeySpans) FD_TRAIT(kKnobSpan)
    FD_TRAIT(kHoldSpan) FD_TRAIT(kHoldTravel) FD_TRAIT(kPowerSpan)
    FD_TRAIT(kPrevNextVol) FD_TRAIT(kCwLouder) FD_TRAIT(kAdcHoldMs) FD_TRAIT(kPcmCard) FD_TRAIT(kPcmDevice)
    FD_TRAIT(kPcmName) FD_TRAIT(kCtlLeft) FD_TRAIT(kCtlRight) FD_TRAIT(kCtlBalanceL) FD_TRAIT(kCtlBalanceR)
    FD_TRAIT(kBalanceSamples) FD_TRAIT(kCtlHalfL) FD_TRAIT(kCtlHalfR)
    FD_TRAIT(kCodecSys) FD_TRAIT(kCodecPower) FD_TRAIT(kCodecGain) FD_TRAIT(kCodecHardMute) FD_TRAIT(kCodecLoader)
    FD_TRAIT(kCtlMute) FD_TRAIT(kCodecSzcParam) FD_TRAIT(kCodecPcmMuteMs) FD_TRAIT(kCodecRampMuteMs)
    FD_TRAIT(kCodecDsdMuteMs) FD_TRAIT(kPrepareAtWrite) FD_TRAIT(kCtlPort) FD_TRAIT(kPortLevelMs)
    FD_TRAIT(kBtAskMs)
    FD_TRAIT(kCodecKernel) FD_TRAIT(kCodecLevels)
    FD_TRAIT(kCodecTables) FD_TRAIT(kCtlFilter) FD_TRAIT(kFilterFile) FD_TRAIT(kDacRateFile) FD_TRAIT(kFilterWords) FD_TRAIT(kCtlDop)
    FD_TRAIT(kCtlDre) FD_TRAIT(kCtlNos) FD_TRAIT(kNosFilter) FD_TRAIT(kHasDre)
    FD_TRAIT(kCtlFullScale) FD_TRAIT(kHasFullScale) FD_TRAIT(kCtlRouteKept) FD_TRAIT(kGainDefault)
    FD_TRAIT(kPanNearMove) FD_TRAIT(kMipPan) FD_TRAIT(kWarpPrefetch) FD_TRAIT(kWarpRowWalk)
    FD_TRAIT(kNpStartMs) FD_TRAIT(kFlingTailPx) FD_TRAIT(kTouchReportMs)
    FD_TRAIT(kBackend) FD_TRAIT(kGlyphsAhead) FD_TRAIT(kFontCopyLock) FD_TRAIT(kFontDataCopy) FD_TRAIT(kRasterRange)
    FD_TRAIT(kRasterTouch) FD_TRAIT(kCpuBoost) FD_TRAIT(kBoostMovesOnly)
    FD_TRAIT(kBoostMotionOnly) FD_TRAIT(kBoostAtInput) FD_TRAIT(kBoostDriftFree) FD_TRAIT(kBoostSteadyPct)
    FD_TRAIT(kDriftKhz) FD_TRAIT(kBoostDriftKhz) FD_TRAIT(kBoostRestKhz) FD_TRAIT(kBoostPolicies)
    FD_TRAIT(kBoostKhz)
    FD_TRAIT(kBoostWakeNode) FD_TRAIT(kBoostPlaceNode)
    FD_TRAIT(kGpuFloorNode) FD_TRAIT(kGpuFloorHz) FD_TRAIT(kGpuFloorRestHz) FD_TRAIT(kGpuDriftHz)
    FD_TRAIT(kDarkMemNode) FD_TRAIT(kDarkMemHz) FD_TRAIT(kDarkRestMs) FD_TRAIT(kDarkLoadPct)
    FD_TRAIT(kRowsOut)
    FD_TRAIT(kMvSmooth) FD_TRAIT(kMvGpu) FD_TRAIT(kMvMixRows) FD_TRAIT(kMvGroundMax)
    FD_TRAIT(kUiRt) FD_TRAIT(kOutPace) FD_TRAIT(kWordResident) FD_TRAIT(kWordColor) FD_TRAIT(kWordNamed)
    FD_TRAIT(kMoveMaskResident) FD_TRAIT(kPressArriveHome) FD_TRAIT(kTilePrewarm) FD_TRAIT(kHasNav) FD_TRAIT(kScaleRow)
    FD_TRAIT(kQwerty) FD_TRAIT(kBackgroundRow)
    FD_TRAIT(kRtGrant)
    FD_TRAIT(kBootLogo) FD_TRAIT(kBootLogoOwn)
    FD_TRAIT(kStyleUi) FD_TRAIT(kStyleListed) FD_TRAIT(kStyleTail) FD_TRAIT(kStyleScheme)
    FD_TRAIT(kStyleDynamic)
    FD_TRAIT(kRescue) FD_TRAIT(kRescueMenu) FD_TRAIT(kRecoveryMenu)
    FD_TRAIT(kRescueKey) FD_TRAIT(kRescueKeyDev) FD_TRAIT(kLogCopy)
    FD_TRAIT(kMsgDrm) FD_TRAIT(kHasWifi) FD_TRAIT(kRadioNoCoex)
    FD_TRAIT(kWifi24Only) FD_TRAIT(kWifiHelperMs) FD_TRAIT(kAicWifiHelperMs) FD_TRAIT(kWebPeers) FD_TRAIT(kSleep)
    FD_TRAIT(kIdleSleep)
    FD_TRAIT(kScreenOffIdle) FD_TRAIT(kRadioRestMs) FD_TRAIT(kIdleNodes)
    FD_TRAIT(kLateStage) FD_TRAIT(kLdacSink) FD_TRAIT(kNumidMute) FD_TRAIT(kNumidPort) FD_TRAIT(kNumidFilter)
    FD_TRAIT(kMixerStrict) FD_TRAIT(kMixerReadback) FD_TRAIT(kMuteByVolume) FD_TRAIT(kVolumeLaw)
    FD_TRAIT(kVolumeIndexDb2) FD_TRAIT(kVolumeCurve) FD_TRAIT(kVolumeFloorDb2) FD_TRAIT(kEqCost) FD_TRAIT(kWvCost)
    FD_TRAIT(kApeExtraMax) FD_TRAIT(kApeInsaneMax) FD_TRAIT(kRingBytes)
    FD_TRAIT(kPcmCleared) FD_TRAIT(kAudioAgm) FD_TRAIT(kSleepAuto) FD_TRAIT(kPlayWakes)
    FD_TRAIT(kNextWakes)
    FD_TRAIT(kSleepParksWifi) FD_TRAIT(kSpmWake) FD_TRAIT(kSpmLines) FD_TRAIT(kSpmTimer)
    FD_TRAIT(kWakeKeyDev) FD_TRAIT(kWakeKeyLine)
    FD_TRAIT(kUsbRoleRead) FD_TRAIT(kUsbRoleSet)
    FD_TRAIT(kUsbCleared) FD_TRAIT(kAdbdKick) FD_TRAIT(kUsbDac) FD_TRAIT(kOutputPortPcm)
    FD_TRAIT(kOutputPortPcm2) FD_TRAIT(kOutputPortDop)
    FD_TRAIT(kOutputPortOff) FD_TRAIT(kOutputPortLine) FD_TRAIT(kOutputPortCoax) FD_TRAIT(kOutputPortUsb)
    FD_TRAIT(kUsbDacPort)
    FD_TRAIT(kLineNeedsJack) FD_TRAIT(kJackPin) FD_TRAIT(kJackAdc) FD_TRAIT(kJackAdcIn)
    FD_TRAIT(kCoaxCard) FD_TRAIT(kCoaxDevice) FD_TRAIT(kCoaxCardId)
    FD_TRAIT(kCoaxRateMin) FD_TRAIT(kUsbWeb) FD_TRAIT(kDhcpId) FD_TRAIT(kUnitIdFile)
    FD_TRAIT(kUsbWebModule)
    FD_TRAIT(kOutputRest) FD_TRAIT(kOutputRestPort)
    FD_TRAIT(kPcmNeedsJack) FD_TRAIT(kRunAheadMs) FD_TRAIT(kJackDetectMs) FD_TRAIT(kJackNeedsAwake) FD_TRAIT(kLpaSleep)
    FD_TRAIT(kBtRidesSleep)
    FD_TRAIT(kBtUart) FD_TRAIT(kWakeIrqRtc) FD_TRAIT(kWakeIrqBt) FD_TRAIT(kWakeIrqKey) FD_TRAIT(kSleepWithRoute)
    FD_TRAIT(kLpaLong) FD_TRAIT(kLpaIdleWake) FD_TRAIT(kLpaBufferMs)
    FD_TRAIT(kLpaRingBytes) FD_TRAIT(kLpaPeriodBytes) FD_TRAIT(kLpaRingMinBytes) FD_TRAIT(kLpaShallowBytes)
    FD_TRAIT(kLpaStartBytes) FD_TRAIT(kPcmDrainState)
    FD_TRAIT(kLpaPeriodMs) FD_TRAIT(kLpaWakeMarginMs) FD_TRAIT(kLpaNoStepMs) FD_TRAIT(kDop) FD_TRAIT(kDopMaxRate)
    FD_TRAIT(kStartPace) FD_TRAIT(kStartEase) FD_TRAIT(kStartPostpone) FD_TRAIT(kStartCostPct) FD_TRAIT(kHistFrames)
    FD_TRAIT(kFilters)
    FD_TRAIT(kBacklightMax) FD_TRAIT(kBacklightTop) FD_TRAIT(kLed) FD_TRAIT(kLedKind) FD_TRAIT(kLedRed)
    FD_TRAIT(kLedBlue) FD_TRAIT(kLedLampLevels) FD_TRAIT(kLedPatterns) FD_TRAIT(kLedPwm)
    FD_TRAIT(kLedRegs) FD_TRAIT(kLedPicks)
    FD_TRAIT(kLedDefaults) FD_TRAIT(kLedLights) FD_TRAIT(kLedBlocks)
    FD_TRAIT(kPanelGamma)
    FD_TRAIT(kBatterySupply) FD_TRAIT(kAcOnline) FD_TRAIT(kUsbOnline) FD_TRAIT(kAxpReg) FD_TRAIT(kAxpVoltage)
    FD_TRAIT(kExtNeedsCharging)
    FD_TRAIT(kBatteryGauge) FD_TRAIT(kHeatFile) FD_TRAIT(kHeatVoid) FD_TRAIT(kHeatScale)
    FD_TRAIT(kChargeCare) FD_TRAIT(kChargeCareOn) FD_TRAIT(kChargeCareOff) FD_TRAIT(kChargeCareStock)
    FD_TRAIT(kChargerStatus) FD_TRAIT(kAxp192Reg) FD_TRAIT(kRechargeMv) FD_TRAIT(kRechargeCareMv)
    FD_TRAIT(kChargeFastMa) FD_TRAIT(kChargeSlowMa) FD_TRAIT(kChargeUnit)
    FD_TRAIT(kCellVoltage) FD_TRAIT(kChargeCurrent) FD_TRAIT(kCardHost)
    FD_TRAIT(kChargeTopMa) FD_TRAIT(kChargeBack)
    FD_TRAIT(kChargeStop) FD_TRAIT(kChargeStopMv) FD_TRAIT(kChargeStartMv)
    FD_TRAIT(kChargeRegs) FD_TRAIT(kChargeNow) FD_TRAIT(kDrainLowMv) FD_TRAIT(kDrainOffMv)
    FD_TRAIT(kBlockDir) FD_TRAIT(kCardNodesMdev)
    FD_TRAIT(kKeyOffBoundMs)
    FD_TRAIT(kKernels) FD_TRAIT(kUacFeedback) FD_TRAIT(kUacKind) FD_TRAIT(kUacFunction) FD_TRAIT(kUsbBtOutput)
    FD_TRAIT(kDacBridge) FD_TRAIT(kBridgeNode) FD_TRAIT(kBridgeOn) FD_TRAIT(kBridgeOff)
    FD_TRAIT(kSdManaged)
    FD_TRAIT(kUsbRole) FD_TRAIT(kUsbComposite) FD_TRAIT(kUsbVerdict) FD_TRAIT(kUsbConnect)
    FD_TRAIT(kUsbMaxPowerByMode)
    FD_TRAIT(kMem) FD_TRAIT(kMemFloorKb) FD_TRAIT(kTilesLow) FD_TRAIT(kTilesFreeKb)
    FD_TRAIT(kMemPlay) FD_TRAIT(kArtAhead) FD_TRAIT(kAheadFloorKb) FD_TRAIT(kAheadSwitchKb)
    FD_TRAIT(kAheadMarginKb) FD_TRAIT(kCmaKb) FD_TRAIT(kArtPin) FD_TRAIT(kThumbPx)
    FD_TRAIT(kEmmcDisk) FD_TRAIT(kCardDisk)
    FD_TRAIT(kArtAskedFirst) FD_TRAIT(kArtPreload) FD_TRAIT(kSaverGroundCut) FD_TRAIT(kBackdropRows) FD_TRAIT(kMixBands)
    FD_TRAIT(kGround5)
    FD_TRAIT(kFlatRuns) FD_TRAIT(kMoveGroundCut) FD_TRAIT(kGroundInked) FD_TRAIT(kFuseRows) FD_TRAIT(kKeyPressWords)
    FD_TRAIT(kHomeWordsRest)
    FD_TRAIT(kMoveHeadRow) FD_TRAIT(kSaverPhases) FD_TRAIT(kSaverSlotLeadMs) FD_TRAIT(kSaverDropBehind)
    FD_TRAIT(kBtCleared) FD_TRAIT(kReceiverPeriod) FD_TRAIT(kReceiverPeriods) FD_TRAIT(kReceiverStart) FD_TRAIT(kHybrid)
    FD_TRAIT(kVolumeRamp) FD_TRAIT(kVolumeWalk)
    FD_TRAIT(kPcmRateMin) FD_TRAIT(kPcmRateMax) FD_TRAIT(kInternalCardId) FD_TRAIT(kCompanionCleared)
    FD_TRAIT(kPcmRateGaps) FD_TRAIT(kMixRateMax) FD_TRAIT(kPcmRateList)
    FD_TRAIT(kPhoneRingKb) FD_TRAIT(kStreamPoolChunks) FD_TRAIT(kStreamMoovKb) FD_TRAIT(kPhoneNextChunks)
    FD_TRAIT(kPhoneWav) FD_TRAIT(kPhoneAdvert) FD_TRAIT(kExfatReadOnly) FD_TRAIT(kExfatTreePass)
    FD_TRAIT(kExfatUtf8Charset) FD_TRAIT(kMount)
    FD_TRAIT(kMountRoot) FD_TRAIT(kVfatData) FD_TRAIT(kCardGroup) FD_TRAIT(kCardMask) FD_TRAIT(kMtp) FD_TRAIT(kMtpId)
    FD_TRAIT(kDataMode) FD_TRAIT(kDataUuid)
    FD_TRAIT(kMtpUsbBuffer) FD_TRAIT(kMkfs) FD_TRAIT(kMkfsLabel) FD_TRAIT(kMkfsExcl) FD_TRAIT(kMkfsAlign)
    FD_TRAIT(kUserArea)
    FD_TRAIT(kFatClusterCap) FD_TRAIT(kFormatK) FD_TRAIT(kFormatTable) FD_TRAIT(kRecoveryCard) FD_TRAIT(kMkfsExfat)
    FD_TRAIT(kFsckExfat) FD_TRAIT(kFsckId) FD_TRAIT(kFsckMemKb) FD_TRAIT(kUpdateKind)
    FD_TRAIT(kFxId) FD_TRAIT(kFxShare) FD_TRAIT(kFxDcShare) FD_TRAIT(kFxVinylShare) FD_TRAIT(kFxRoot) FD_TRAIT(kFxLib) FD_TRAIT(kFxSha) FD_TRAIT(kFxBuild) FD_TRAIT(kFxTables) FD_TRAIT(kFxVinyl)
    FD_TRAIT(kUpdateFile) FD_TRAIT(kSignFile) FD_TRAIT(kUpdateOther) FD_TRAIT(kRecoveryNames) FD_TRAIT(kRecNames)
    FD_TRAIT(kNvpSet) FD_TRAIT(kNvpSets) FD_TRAIT(kImageInstallSeq) FD_TRAIT(kArmProven) FD_TRAIT(kMenuProven)
    FD_TRAIT(kImageCardOnly) FD_TRAIT(kRecoveryCardRw)
    FD_TRAIT(kUpdateProduct) FD_TRAIT(kDeviceName) FD_TRAIT(kPlayerPkg) FD_TRAIT(kPlayerFile) FD_TRAIT(kPlayerKeepData)
    FD_TRAIT(kUsbMaker) FD_TRAIT(kGpuCounts) FD_TRAIT(kGpuCountsTileGlow) FD_TRAIT(kGpuCountsHomeGlow)
    FD_TRAIT(kGpuCountsHomeItem) FD_TRAIT(kGpuCountsHomeSub) FD_TRAIT(kGpuCountsPress) FD_TRAIT(kGpuCountsStyle)
    FD_TRAIT(kSetupDisk) FD_TRAIT(kGlId)
    FD_TRAIT(kSetupForm)
    FD_TRAIT(kGlLibDir) FD_TRAIT(kGlLibs) FD_TRAIT(kGlVersion) FD_TRAIT(kGlOom) FD_TRAIT(kGlAsBaseKb)
    FD_TRAIT(kGlAsFloorKb) FD_TRAIT(kGlNofile) FD_TRAIT(kGlLateNs) FD_TRAIT(kGlHungNs) FD_TRAIT(kGlReapNs)
    FD_TRAIT(kGlHelperNodes) FD_TRAIT(kGlPlayerRefuse) FD_TRAIT(kGpuUpRate) FD_TRAIT(kGpuSendRate)
    FD_TRAIT(kGpuFrameUs) FD_TRAIT(kGpuDelta0KiB) FD_TRAIT(kGpuRestMs) FD_TRAIT(kGpuUpTick)
    FD_TRAIT(kGpuPaintRate) FD_TRAIT(kGpuPaintTick)
    FD_TRAIT(kGpuBeginMs) FD_TRAIT(kGpuHolds) FD_TRAIT(kGpuEdgeHolds) FD_TRAIT(kGlOpenSpanNs) FD_TRAIT(kGlOpenRowNs)
    FD_TRAIT(kGlOpenCopyNs) FD_TRAIT(kGpuPoolKb) FD_TRAIT(kGlRoutes)
    FD_TRAIT(kGlLoss)
    FD_TRAIT(kGlNeed) FD_TRAIT(kGlExts) FD_TRAIT(kGlFragHigh) FD_TRAIT(kGlOwnCopy) FD_TRAIT(kGlOwnCopyPermille)
    FD_TRAIT(kGlBoard) FD_TRAIT(kGlLoader) FD_TRAIT(kGlBufDir) FD_TRAIT(kGlBufKb) FD_TRAIT(kGpuBookBufs)
    FD_TRAIT(kGlUpSpans) FD_TRAIT(kGlReadOut)
    FD_TRAIT(kGlOwnAhead) FD_TRAIT(kGlPageOver)
    FD_TRAIT(kFrameOps)
    FD_TRAIT(kGlProcAddr)
    FD_TRAIT(kWebId) FD_TRAIT(kWebNoNet) FD_TRAIT(kWebRoot) FD_TRAIT(kColumnW)
    FD_TRAIT(kRecBusybox) FD_TRAIT(kSwapKeys) FD_TRAIT(kFourthKey) FD_TRAIT(kFilterRow)
    FD_TRAIT(kFilterStage) FD_TRAIT(kFilterCost)
    FD_TRAIT(kChargeLimit) FD_TRAIT(kChargeLimitPref) FD_TRAIT(kChargeLimitWord)
    FD_TRAIT(kChargeSpeedHidden) FD_TRAIT(kChargeSpeedRow)
    FD_TRAIT(kRoomByFree) FD_TRAIT(kAdbToggle)
    FD_TRAIT(kAdbScript) FD_TRAIT(kAdbAtStart) FD_TRAIT(kGadgetLinkBound)
    FD_TRAIT(kMusicHint)
    FD_TRAIT(kHasHold) FD_TRAIT(kUsbHost) FD_TRAIT(kImageNotice)
    FD_TRAIT(kGetrandom) FD_TRAIT(kExecveat) FD_TRAIT(kMemfd)
    FD_TRAIT(kReader) FD_TRAIT(kReadArenaKb) FD_TRAIT(kReadHelperKb) FD_TRAIT(kReadRunsKb) FD_TRAIT(kReadIdsFree)
    FD_TRAIT(kReadOpenId) FD_TRAIT(kReadShelfId)
    macro("FD_DRM", FD_STR(FD_DRM));
    macro("FD_FB_ROTATED", FD_STR(FD_FB_ROTATED));
    macro("FD_GL", FD_STR(FD_GL));
    macro("FD_NET", FD_STR(FD_NET));
    macro("FD_PIX16", FD_STR(FD_PIX16));
    macro("FD_PREFETCH", FD_STR(FD_PREFETCH));
    macro("FD_READER", FD_STR(FD_READER));
    macro("FD_SONYFX", FD_STR(FD_SONYFX));
    macro("FD_WEB", FD_STR(FD_WEB));
    printf("type Pix %zu\n", sizeof(Pix));
    printf("type Presenter %s\n", type_name<Presenter>().c_str());
    printf("type Backend %s\n", type_name<Backend>().c_str());
    printf("thumbs");
    for (int s : kThumbSizes)
        printf(" %d", s);
    printf("\n");
    for (const tok::Token& t : tok::kTokens)
        if (!strcmp(t.name, "u"))
            printf("tok %s %s\n", t.name, t.value);
    pred("ab", board::kUpdateKind == board::UpdateKind::A105Ab);
    pred("ap80", !strcmp(board::kName, "ap80"));
    pred("bcb", board::kUpdateKind == board::UpdateKind::A105Ab || board::kUpdateKind == board::UpdateKind::NwRec ||
                board::kUpdateKind == board::UpdateKind::RkRec);
    pred("bgal", board::kBackend == board::BackendKind::Gl && loader_bgal(board::kGlLoader));
    pred("cpuboost", board::kCpuBoost);
    pred("darkrest", *board::kDarkMemNode);
    pred("drm_presenter", board::kDisplay != board::Display::Fbdev);
    pred("dx160", !strcmp(board::kName, "dx160"));
    pred("fsck", *board::kFsckExfat);
    pred("gl", board::kBackend == board::BackendKind::Gl);
    pred("gpufloor", *board::kGpuFloorNode);
    pred("hosted", board::kHosted);
    pred("initupt", board::kUpdateKind == board::UpdateKind::InitUpt);
    pred("m500", !strcmp(board::kName, "m500"));
    pred("net", !strcmp(FD_STR(FD_NET), "1"));
    pred("panelgamma", *board::kPanelGamma);
    pred("pkg", board::kPlayerPkg);
    pred("reader", board::kReader);
    pred("rescue", board::kRescue || board::kRescueMenu);
    pred("rk", board::kUpdateKind == board::UpdateKind::RkRec);
    pred("screenoffidle", board::kScreenOffIdle);
    pred("setup", board::kSetupForm != board::SetupForm::None);
    pred("sonyfx", board::kFxId > 0);
    pred("spans", board::kGlUpSpans > 0);
    pred("styleui", board::kStyleUi);
    pred("web", !strcmp(FD_STR(FD_WEB), "1"));
    return fflush(stdout) == 0 && !ferror(stdout) ? 0 : 1;
}
#endif

}

int main(int argc, [[maybe_unused]] char** argv)
{
#ifdef FD_FACTS_VALUES
    if (argc == 2 && !strcmp(argv[1], "values"))
        return values();
#endif
    if (argc != 1) {
        fprintf(stderr, "usage: funeos-facts\n");
        return 2;
    }
    text("kName", board::kName);
    num("kScreenW", board::kScreenW);
    num("kScreenH", board::kScreenH);
    text("kMount", board::kMount);
    flag("kMtp", board::kMtp);
    num("kMtpId", board::kMtpId);
    num("kWebId", board::kWebId);
    num("kDhcpId", board::kDhcpId);
    text("kVfatData", board::kVfatData);
    text("kCardGroup", board::kCardGroup);
    num("kPcmRateMin", board::kPcmRateMin);
    text("kBacklight", board::kKernels[0].backlight);
    text("kGadget", name(board::kKernels[0].gadget));
    text("kGadgetPath", board::kKernels[0].gadget_path);
    text("kCardHost", board::kCardHost);
    text("kBlockDir", board::kBlockDir);
    text("kUpdateKind", name(board::kUpdateKind));
    text("kUpdateFile", board::kUpdateFile);
    text("kSignFile", board::kSignFile);
    text("kMkfs", board::kMkfs);
    text("kMkfsExfat", board::kMkfsExfat);
    text("kFsckExfat", board::kFsckExfat);
    num("kFsckId", board::kFsckId);
    num("kFsckMemKb", board::kFsckMemKb);
    num("kFxId", board::kFxId);
    text("kFxRoot", board::kFxRoot);
    text("kFxLib", board::kFxLib);
    text("kFxSha", board::kFxSha);
    text("kFxBuild", board::kFxBuild);
    text("kFxTables", board::kFxTables);
    text("kFxVinyl", board::kFxVinyl);
    flag("kExfatReadOnly", board::kExfatReadOnly);
    list("kRecoveryNames", board::kRecoveryNames);
    flag("kPlayerPkg", board::kPlayerPkg);
    text("kPlayerFile", board::kPlayerFile);
    flag("kPlayerKeepData", board::kPlayerKeepData);
    flag("kLateStage", board::kLateStage);
    flag("kCpuBoost", board::kCpuBoost);
    text("kGpuFloorNode", board::kGpuFloorNode);
    num("kGpuFloorRestHz", static_cast<long long>(board::kGpuFloorRestHz));
    text("kDarkMemNode", board::kDarkMemNode);
    flag("kUiRt", board::kUiRt);
    flag("kRtGrant", board::kRtGrant);
    text("kJackKind", name(board::kJackKind));
    num("kMem.prefetch", static_cast<long long>(board::kMem.prefetch));
    num("kCmaKb", board::kCmaKb);
    flag("kHosted", board::kHosted);
    flag("kHasWifi", board::kHasWifi);
    flag("kUsbWeb", board::kUsbWeb);
    num("kWebPeers", board::kWebPeers);
    text("kWebRoot", board::kWebRoot);
    flag("kExecveat", board::kExecveat);
    num("kSvcBoard", board::kSvcBoard);
    flag("kPcmNeedsJack", board::kPcmNeedsJack);
    flag("kRescue", board::kRescue);
    flag("kRescueMenu", board::kRescueMenu);
    flag("kBootLogoOwn", board::kBootLogoOwn);
    text("kLogCopy", name(board::kLogCopy));
    text("kSetupForm", name(board::kSetupForm));
    flag("kBtCleared", board::kBtCleared);
    flag("kQwerty", board::kQwerty);
    flag("kStyleUi", board::kStyleUi);
    flag("kCompanionCleared", board::kCompanionCleared);
    text("kLedKind", name(board::kLedKind));
    flag("kAdbToggle", board::kAdbToggle);
    flag("kAdbAtStart", board::kAdbAtStart);
    text("kAdbScript", board::kAdbScript);
    text("kTouchBlankFb", board::kTouchBlankFb);
    text("kDataUuid", board::kDataUuid);
    flag("kMixerStrict", board::kMixerStrict);
    flag("kHasDre", board::kHasDre);
    text("kCtlDre", board::kCtlDre);
    flag("kHasFullScale", board::kHasFullScale);
    text("kCtlFullScale", board::kCtlFullScale);
    text("kCtlNos", board::kCtlNos);
    text("kCtlMute", board::kCtlMute);
    text("kCodecKernel", board::kCodecKernel);
    std::string ports;
    for (const board::CodecTable& t : board::kCodecTables)
        if (*t.file) {
            const char* p = strrchr(t.port, '/');
            ports += (ports.empty() ? "" : ",") + std::string(p ? p + 1 : t.port) + ":" + std::to_string(t.bytes);
        }
    text("kCodecPorts", ports.c_str());
    text("kRemoteSw", board::kRemoteSw);
    text("kBackend", name(board::kBackend));
    num("kGlId", board::kGlId);
#ifdef FD_GL
    text("kGlLoss", name(board::kGlLoss));
    text("kGlVersion", board::kGlVersion);
    text("kGlLibDir", board::kGlLibDir);
    text("kGlLoader", name(board::kGlLoader));
#endif
#ifndef FD_FACTS_VALUES
    if (*board::kGlBufDir) {
        text("kGlBufDir", board::kGlBufDir);
        num("kGlBufKb", board::kGlBufKb);
    }
#endif
    return fflush(stdout) == 0 && !ferror(stdout) ? 0 : 1;
}
