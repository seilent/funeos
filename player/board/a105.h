#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <linux/input-event-codes.h>

#include "glkinds.h"
#include "kinds.h"

namespace fd::board {

constexpr const char* kName = "a105";
constexpr uint8_t kSvcBoard = 3;

constexpr int kScreenW = 720;
constexpr int kScreenH = 1280;
constexpr int kBackdropW = kScreenW, kBackdropH = kScreenH;
constexpr int kFbBpp = 32;
constexpr int kFbRed = 16, kFbGreen = 8, kFbBlue = 0;
constexpr bool kFbRotated = false;
constexpr bool kFbFlip = false;
constexpr bool kFbTe = false;
constexpr uint32_t kFrameBudgetUs = 15150;
constexpr Display kDisplay = Display::Drm;
constexpr int kOutputW = kScreenW, kOutputH = kScreenH;
constexpr bool kHosted = false;
constexpr const char* kMusicHint = "copy music over usb";
constexpr bool kGetrandom = true;
constexpr bool kExecveat = true;

constexpr const char* kInputTouch[] = {"himax-touchscreen", nullptr};
constexpr const char* kInputKeys = "gpio-keys";
constexpr const char* kInputKeyDevs[] = {"gpio-keys", "30370000.snvs:snvs-powerkey"};
constexpr const char* kInputAdcKeys = "";
constexpr const char* kInputRing = "";
constexpr const char* kInputRemote = "";
constexpr const char* kJackSwitch = "";
constexpr const char* kRemoteSw = "";
constexpr const char* kInputPad = "";
constexpr uint16_t kPadBus = 0, kPadVendor = 0, kPadProduct = 0;
constexpr const char* kPadPhys = "";
constexpr const char* kPadLink = "";
constexpr JackKind kJackKind = JackKind::Extcon;
constexpr const char* kJackExtcon = "/sys/class/extcon/2-004e";
constexpr const char* kJackWakeCount = "/sys/bus/i2c/devices/2-004e/power/wakeup_count";
constexpr const char* kHoldSwitch = "/sys/devices/platform/hold_switch/state";
constexpr int kHoldKey = -1;
constexpr int kTouchRawW = 720, kTouchRawH = 1280;
constexpr const char* kTouchBlankFb = "";
constexpr int kKeyRingCw = -1, kKeyRingCcw = -1;
constexpr int kRingPairMs = 0;
constexpr int kKeyPrev = KEY_PREVIOUSSONG, kKeyPlay = KEY_PLAYPAUSE, kKeyNext = KEY_NEXTSONG;
constexpr int kKeyPower = KEY_POWER;
constexpr int kKeyVolUp = KEY_VOLUMEUP, kKeyVolDown = KEY_VOLUMEDOWN;
constexpr KeyMap kKeyMap = KeyMap::Icons;
constexpr bool kNextKeyAbove = true;
constexpr std::array<KeySpan, 5> kKeySpans{
    {{kKeyVolUp, 202, 307}, {kKeyVolDown, 353, 455}, {kKeyNext, 547, 608}, {kKeyPlay, 686, 745}, {kKeyPrev, 826, 887}}};
constexpr std::array<Span, 0> kKnobSpan{};
constexpr Span kHoldSpan{1017, 1128};
constexpr bool kPrevNextVol = false;
constexpr bool kCwLouder = false;
constexpr int kAdcHoldMs = 500;

constexpr unsigned kPcmCard = 1, kPcmDevice = 2;
constexpr const char* kPcmName = "";
constexpr const char* kCtlLeft = "master volume";
constexpr const char* kCtlRight = "";
constexpr const char* kCtlBalanceL = "l balance volume";
constexpr const char* kCtlBalanceR = "r balance volume";
constexpr bool kBalanceSamples = false;
constexpr const char* kCtlMute = "playback mute";
constexpr const char* kCodecSys = "";
constexpr const char* kCodecPower = "";
constexpr const char* kCodecGain = "";
constexpr const char* kCodecHardMute = "";
constexpr const char* kCodecLoader = "";
constexpr const char* kCodecSzcParam = "";
constexpr int kCodecPcmMuteMs = 0, kCodecRampMuteMs = 0, kCodecDsdMuteMs = 0;
constexpr bool kPrepareAtWrite = false;
constexpr const char* kCtlPort = "output device";
constexpr const char* kCodecKernel = "";
constexpr CodecTable kCodecTables[] = {
    {"/vendor/usr/share/audio_dac/ov_1293.tbl", "/proc/icx_audio_cxd3778gf_data/ovt", 5 * 121 * 13 * 2 + 8},
    {"/vendor/usr/share/audio_dac/tc_1293.tbl", "/proc/icx_audio_cxd3778gf_data/tct", 3 * 5 * 32 * 2 + 8},
};
constexpr const char* kCtlFilter = "";
constexpr const char* kCtlDop = "";
constexpr const char* kCtlDre = "";
constexpr const char* kCtlNos = "";
constexpr int kNosFilter = -1;
constexpr bool kHasDre = false;
constexpr const char* kCtlFullScale = "";
constexpr bool kHasFullScale = false;
constexpr const char* kCtlRouteKept = "route kept in suspend";
constexpr int kGainDefault = 3;
constexpr bool kPanNearMove = false;
constexpr bool kMipPan = true;
constexpr bool kWarpPrefetch = true;
constexpr bool kWarpRowWalk = false;
constexpr bool kMvSmooth = false;
constexpr int kMvGroundMax = kScreenH;
constexpr int kNpStartMs = 120;
constexpr int kFlingTailPx = 0;
constexpr int kTouchReportMs = 0;
constexpr BackendKind kBackend = BackendKind::Gl;
constexpr bool kRowsOut = true;
constexpr bool kGlyphsAhead = false;
constexpr bool kFontCopyLock = false;
constexpr bool kFontDataCopy = true;
constexpr size_t kRasterRange = 749568;
constexpr size_t kRasterTouch = 204800;
constexpr bool kCpuBoost = true;
constexpr bool kBoostMovesOnly = false;
constexpr bool kBoostMotionOnly = false;
constexpr bool kBoostAtInput = false;
constexpr std::array<const char*, 1> kBoostPolicies{"/sys/devices/system/cpu/cpufreq/policy0"};
constexpr uint32_t kBoostKhz = 0;
constexpr const char* kGpuFloorNode = "";
constexpr uint64_t kGpuFloorHz = 0;
constexpr uint64_t kGpuFloorRestHz = 0;
constexpr bool kUiRt = false;
constexpr bool kOutPace = false;
constexpr bool kRtGrant = true;
constexpr bool kWordResident = true;
constexpr bool kWordColor = true;
constexpr bool kWordNamed = true;
constexpr bool kMoveMaskResident = true;
constexpr bool kPressArriveHome = false;
constexpr int kGpuCounts[] = {23, 3, 2, 2, 3, 4, 0, 4, 2, 6, 2, 6, 1, 2, 2, 4, 4, 2, 2, 2, 2, 2, 2, 0, 1, 1, 1, 1,
                               3, 2, 1, 2, 1, 2, 1, 1};
constexpr int kGpuCountsTileGlow = 4;
constexpr int kGpuCountsHomeGlow = 4;
constexpr int kGpuCountsHomeItem = 16;
constexpr int kGpuCountsHomeSub = 16;
constexpr int kGpuCountsPress[] = {2, 2, 2};
constexpr int kGpuCountsStyle[] = {0, 0, 0};
constexpr bool kTilePrewarm = false;
constexpr bool kHasNav = false;
constexpr bool kQwerty = true;
constexpr bool kScaleRow = false;
constexpr bool kBackgroundRow = true;
constexpr bool kBootLogo = false;
constexpr bool kStyleUi = true;
constexpr bool kStyleListed = false;
constexpr bool kStyleTail = false;
constexpr int kFrameOps = 108;
constexpr ColorScheme kStyleScheme = ColorScheme::Red;
constexpr bool kRescue = false;
constexpr int kRescueKey = -1;
constexpr LogCopy kLogCopy = LogCopy::Datafw;
constexpr bool kHasWifi = true;
constexpr bool kRadioNoCoex = false;
constexpr bool kWifi24Only = false;
constexpr int kWifiHelperMs = 20000;
constexpr int kAicWifiHelperMs = kWifiHelperMs;
constexpr int kWebPeers = 4;
constexpr bool kSleep = true;
constexpr bool kScreenOffIdle = false;
constexpr IdleNodes kIdleNodes{"", ""};
constexpr bool kLateStage = false;
constexpr bool kLdacSink = true;
constexpr unsigned kNumidMute = 0, kNumidPort = 0, kNumidFilter = 0;
constexpr bool kMixerStrict = true;
constexpr bool kMixerReadback = false;
constexpr bool kMuteByVolume = false;
constexpr VolumeLaw kVolumeLaw = VolumeLaw::Index;
constexpr int kVolumeIndexDb2[] = {
    -255, -141, -139, -137, -135, -133, -131, -129, -127, -125, -123, -121, -119, -117, -115, -113, -111, -109, -107,
    -105, -103, -101, -99, -97, -96, -95, -94, -93, -92, -91, -90, -89, -88, -87, -86, -85, -84, -83, -82, -81, -80,
    -79, -78, -77, -76, -75, -74, -73, -72, -71, -70, -69, -68, -67, -66, -65, -64, -63, -62, -61, -60, -59, -58, -57,
    -56, -55, -54, -53, -52, -51, -50, -49, -48, -47, -46, -45, -44, -43, -42, -41, -40, -39, -38, -37, -36, -35, -34,
    -33, -32, -31, -30, -29, -28, -27, -26, -25, -24, -23, -22, -21, -20, -19, -18, -17, -16, -15, -14, -13, -12, -11,
    -10, -9, -8, -7, -6, -5, -4, -3, -2, -1, 0};
constexpr bool kVolumeCurve = true;
constexpr int kVolumeFloorDb2 = -141;
constexpr EqCost kEqCost{0.0032, 0.0086, {7, 10.1, 17.6, 32.8}, {2.6, 4.3, 7.4, 9.7, 10.6}, {2.76, 4.82, 10.00, 15.69, 19.96},
                          {10.4, 10.4, 10.4, 10.4, 10.4}, 60, 6.4};
constexpr WvCost kWvCost{0, 0, {0, 0, 0}, 0, 0};
constexpr uint32_t kApeExtraMax = 768000;
constexpr uint32_t kApeInsaneMax = 192000;
constexpr uint32_t kRingBytes = 8388608;
constexpr bool kPcmCleared = true;
constexpr bool kUsbCleared = true;
constexpr bool kAdbdKick = false;
constexpr bool kUsbDac = false;
constexpr int kOutputPortPcm = 1;
constexpr int kOutputPortDop = 1;
constexpr int kOutputPortOff = 0;
constexpr int kOutputPortLine = -1;
constexpr int kOutputPortCoax = -1;
constexpr int kOutputPortUsb = -1;
constexpr unsigned kCoaxCard = 0, kCoaxDevice = 0;
constexpr bool kPcmNeedsJack = true;
constexpr int kRunAheadMs = 1000;
constexpr int kJackDetectMs = 2500;
constexpr bool kJackNeedsAwake = false;
constexpr bool kLpaSleep = true;
constexpr bool kLpaLong = true;
constexpr bool kLpaIdleWake = false;
#define FD_LPA_FALLS 1
constexpr bool kBtRidesSleep = true;
constexpr const char* kBtUart = "ttymxc0";
constexpr std::array<const char*, 1> kWakeIrqRtc{"rtc alarm"};
constexpr std::array<const char*, 2> kWakeIrqBt{"30860000.serial", "wobt_irq"};
constexpr std::array<const char*, 1> kWakeIrqKey{"30370000.snvs:snvs-powerkey"};
constexpr bool kSleepWithRoute = false;
constexpr uint32_t kLpaBufferMs = 20000, kLpaPeriodMs = 23, kLpaWakeMarginMs = 4000, kLpaNoStepMs = 2000;
constexpr uint32_t kLpaRingBytes = 0, kLpaPeriodBytes = 0, kLpaRingMinBytes = 0;
constexpr uint32_t kLpaShallowBytes = 0, kLpaStartBytes = 0;
constexpr bool kPcmDrainState = false;
constexpr bool kDop = false;
constexpr unsigned kDopMaxRate = 0;
constexpr bool kStartPace = false;
constexpr bool kStartPostpone = false;
constexpr int kStartCostPct = 8;
constexpr uint32_t kHistFrames = 32768;
constexpr const char* kFilters[] = {"fast", "fast phase", "slow", "slow phase"};

constexpr int kBacklightMax = 255;
constexpr int kBacklightTop = kBacklightMax;
constexpr const char* kPanelGamma = "";
constexpr const char* kLed = "";
constexpr LedKind kLedKind = LedKind::Pattern;
constexpr const char* kLedRed = "";
constexpr const char* kLedBlue = "";
constexpr bool kLedLampLevels = false;
constexpr int kLedPatterns = 0;
constexpr std::array<LedPwm, 0> kLedPwm{};
constexpr std::array<std::array<uint8_t, 3>, 3> kLedLights{{{{0, 1, 2}}, {{1, 2, 3}}, {{2, 3, 4}}}};
constexpr std::array<LedLight, 5> kLedBlocks{{{0, 31}, {10, 31}, {20, 31}, {31, 31}, {41, 31}}};
constexpr std::array<LedPick, 0> kLedPicks{};
constexpr std::array<int8_t, 11> kLedDefaults{{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1}};
constexpr const char* kBatterySupply = "/sys/class/power_supply/max1704x_battery";
constexpr const char* kAcOnline = "";
constexpr const char* kUsbOnline = "/sys/class/power_supply/bq25898-charger/online";
constexpr bool kExtNeedsCharging = false;
constexpr bool kBatteryGauge = true;
constexpr bool kTimedSaver = true;
constexpr const char* kSetupDisk = "/dev/mmcblk2";
constexpr const char* kAxpReg = "";
constexpr int kKeyOffBoundMs = 10000;
constexpr const char* kAxpVoltage = "";
constexpr const char* kCellVoltage = "";
constexpr const char* kChargeCurrent = "";
constexpr Kernel kKernels[] = {{Gadget::Configfs, "/sys/kernel/config/usb_gadget/funeos",
                                "/sys/kernel/config/usb_gadget/funeos/functions/mass_storage.0/lun.0/file",
                                "/sys/kernel/config/usb_gadget/funeos/functions/mass_storage.0/lun.0/inquiry_string",
                                "", "/sys/class/backlight/backlight", 0, 0, "", ""}};
constexpr const char* kCardHost = "30b50000.mmc";
constexpr bool kAdbToggle = true;
constexpr const char* kAdbScript = "/etc/init.d/S05adb";
constexpr bool kAdbAtStart = false;
constexpr bool kUacFeedback = false;
constexpr UacKind kUacKind = UacKind::Uac2;
constexpr const char* kUacFunction = "uac2.a";
constexpr const char* kUsbRole = "";
constexpr const char* kUsbComposite = "";
constexpr bool kUsbMaxPowerByMode = false;
constexpr SetupForm kSetupForm = SetupForm::Split;
constexpr bool kSdManaged = true;
constexpr uint32_t kStreamPoolChunks = 512;
constexpr uint32_t kStreamMoovKb = 16384;
constexpr long kCmaKb = 819200;
constexpr MemBudget kMem =
    ram_budget({GateMode::Total, 0, 194560, true, 0, 0, 0, 32, 0, 1048576, 262144, 0, 67108864, 791700, 3979432},
               kCmaKb, long(kStreamPoolChunks) * 64 + 2 * long(kStreamMoovKb) + 9085);
constexpr long kMemFloorKb = 65536;
constexpr MemPlay kMemPlay{0, 0};
constexpr ArtPin kArtPin{};
constexpr int kThumbPx[] = {348, 222, 458, 168, 38, 195};
constexpr bool kArtAhead = false;
constexpr long kAheadFloorKb = 67584;
constexpr long kAheadSwitchKb = 5888;
constexpr long kAheadMarginKb = 1024;
constexpr bool kReader = true;
constexpr long kReadArenaKb = 12288;
constexpr long kReadHelperKb = 16384;
constexpr long kReadRunsKb = 8192;
constexpr bool kReadIdsFree = true;
constexpr bool kArtAskedFirst = true;
constexpr bool kArtPreload = true;
constexpr bool kSaverGroundCut = false;
constexpr bool kBackdropRows = false;
constexpr bool kMixBands = false;
constexpr bool kGround5 = false;
constexpr bool kFlatRuns = false;
constexpr bool kMoveGroundCut = false;
constexpr bool kGroundInked = false;
constexpr bool kFuseRows = true;
constexpr bool kKeyPressWords = false;
constexpr bool kMoveHeadRow = false;
constexpr int kSaverPhases = 4;
constexpr int kSaverSlotLeadMs = 0;
constexpr bool kSaverDropBehind = false;
constexpr bool kBtCleared = true;
constexpr bool kHybrid = false;
constexpr bool kVolumeRamp = false;
constexpr uint32_t kReceiverPeriod = 512;
constexpr uint32_t kReceiverPeriods = 4;
constexpr uint32_t kReceiverStart = 0;
constexpr uint32_t kPcmRateMin = 11025;
constexpr uint32_t kPcmRateMax = 192000;
constexpr uint32_t kMixRateMax = 192000;
constexpr uint32_t kPcmRateGaps[] = {12000, 16000, 24000, 32000, 64000};
constexpr uint32_t kPcmRateList[] = {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000};
constexpr const char* kInternalCardId = "imxaudiocxd3778";
constexpr bool kCompanionCleared = true;
constexpr int kPhoneRingKb = 32768;
constexpr uint32_t kPhoneNextChunks = 128;
constexpr bool kPhoneWav = true;
constexpr bool kPhoneAdvert = false;
constexpr bool kExfatReadOnly = false;
constexpr bool kExfatTreePass = false;
constexpr bool kExfatUtf8Charset = true;
constexpr const char* kMount = "/mnt/sd_0";
constexpr const char* kMountRoot = "";
constexpr const char* kVfatData = "codepage=936,iocharset=utf8,utf8,shortname=mixed,errors=remount-ro,noatime,gid=1010,fmask=0007,dmask=0007";
constexpr const char* kCardGroup = "noatime,gid=1010,fmask=0007,dmask=0007";
constexpr const char* kCardMask = "noatime,gid=1010,fmask=0007,dmask=0007";
constexpr int kDataMode = 0640;
constexpr bool kUsbWeb = false;
constexpr bool kMtp = true;
constexpr int kMtpId = 1010;
constexpr int kMtpUsbBuffer = 0x4000;
constexpr const char* kUserArea = "/data/media";
constexpr int kGlId = 1030;
constexpr int kWebId = 1061;
constexpr const char* kWebRoot = "/usr/share/funeos";
constexpr int kDhcpId = 0;
constexpr int kReadOpenId = 1063;
constexpr const char* kUnitIdFile = "";
constexpr char kMkfs[] = "/sbin/mkdosfs";
constexpr const char* kMkfsLabel = "FUNEA105";
constexpr bool kMkfsExcl = false;
constexpr bool kMkfsAlign = true;
constexpr uint32_t kFatClusterCap = 0x0FFFFFF6u;
constexpr bool kFormatK = false;
constexpr bool kFormatTable = false;
constexpr bool kRecoveryCard = false;
constexpr char kMkfsExfat[] = "/usr/sbin/mkfs.exfat";
constexpr char kFsckExfat[] = "/usr/lib/funeos/fsck/fsck.exfat";
constexpr int kFsckId = 1064;
constexpr UpdateKind kUpdateKind = UpdateKind::A105Ab;
constexpr const char* kUpdateFile = "a105.upt";
constexpr const char* kUpdateOther = "update.upt";
constexpr const char* kRecoveryNames[] = {"a105.upt"};
constexpr bool kRecoveryCardRw = false;
constexpr std::array<const char*, 4> kRecNames{"system", "dtbo", "vbmeta", "boot"};
constexpr const char* kUpdateProduct = "";
constexpr bool kPlayerPkg = true;
constexpr const char* kPlayerFile = "a105-player.fnpl";
constexpr bool kPlayerKeepData = true;
constexpr const char* kDeviceName = "fune a105";
constexpr const char* kUsbMaker = "fune";

constexpr const char* kGlLibDir = "/vendor/lib64";
constexpr const char* kGlLibs[] = {"libGAL.so", "libVSC.so", "libGLSLC.so", "egl/libGLESv2_VIVANTE.so",
                                   "libdrm_vivante.so", "egl/libEGL_VIVANTE.so"};
constexpr const char* kGlVersion = "V6.2.4.p4.190076";
constexpr GlLoader kGlLoader = GlLoader::Bgal;
constexpr int kGlOom = 1000;
constexpr uint64_t kGlAsBaseKb = 286819;
constexpr uint64_t kGlAsFloorKb = 317725 + 32768;
constexpr uint64_t kGlNofile = 64;
constexpr int64_t kGlLateNs = 12000000;
constexpr int64_t kGlHungNs = 1500000000;
constexpr int64_t kGlReapNs = 1000000000;
constexpr const char* kGlHelperNodes[] = {"/dev/galcore"};
constexpr const char* kGlPlayerRefuse[] = {"/dev/galcore"};
constexpr int64_t kGpuUpRate = 433 * 1024;
constexpr int64_t kGpuFrameUs = 15150;
constexpr int64_t kGpuDelta0KiB = 433;
constexpr int64_t kGpuRestMs = 15;
constexpr int64_t kGpuUpTick = 462080;
constexpr int64_t kGpuPaintRate = 0;
constexpr int64_t kGpuPaintTick = 552960;
constexpr int64_t kGpuBeginMs = 50;
constexpr int kGpuHolds = 3;
constexpr int kGpuEdgeHolds = 2;
constexpr int64_t kGlOpenSpanNs = 13400000;
constexpr int64_t kGlOpenRowNs = 15000;
constexpr int64_t kGlOpenCopyNs = 1300000;
constexpr long kGpuPoolKb = 262144;
constexpr GlLoss kGlLoss = GlLoss::Cpu;
constexpr GlRoute kGlRoutes[] = {GlRoute::CpuSession, GlRoute::CpuSession, GlRoute::CpuRun, GlRoute::CpuRun,
                                 GlRoute::CpuFrame, GlRoute::CpuRun, GlRoute::CpuFrame, GlRoute::LastWhole};
constexpr uint32_t kGlNeed = 3;
constexpr const char* kGlExts[] = {"EGL_EXT_image_dma_buf_import", "EGL_KHR_surfaceless_context", "EGL_KHR_fence_sync",
                                   "EGL_ANDROID_native_fence_sync"};
constexpr bool kGlFragHigh = true;
constexpr bool kGlOwnCopy = true;
constexpr uint64_t kGlOwnCopyPermille = 1000;
constexpr int kGlOwnAhead = 380;
constexpr bool kGlPageOver = true;
constexpr uint32_t kGlBoard = kGlBoardA105;
constexpr bool kGlProcAddr = false;

}
