#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <linux/input-event-codes.h>

#include "glkinds.h"
#include "kinds.h"

namespace fd::board {

constexpr const char* kName = "m500";
constexpr uint8_t kSvcBoard = 0;

constexpr int kScreenW = 720;
constexpr int kScreenH = 1280;
constexpr int kBackdropW = kScreenW, kBackdropH = kScreenH;
constexpr int kFbBpp = 32;
constexpr int kFbRed = 16, kFbGreen = 8, kFbBlue = 0;
constexpr bool kFbRotated = false;
constexpr bool kFbFlip = false;
constexpr bool kFbTe = false;
constexpr uint32_t kFrameBudgetUs = 0;
constexpr bool kPanelCopyFills = false;
constexpr Display kDisplay = Display::Drm;
constexpr bool kDrmDisableFirst = true;
constexpr bool kFlipStampNow = true;
constexpr int kOutputW = kScreenW, kOutputH = kScreenH;
constexpr bool kHosted = false;
constexpr const char* kMusicHint = "copy music over usb";
constexpr bool kGetrandom = true;
constexpr bool kExecveat = true;

constexpr const char* kInputTouch[] = {"Goodix-CTP", nullptr};
constexpr const char* kInputKeys = "gpio-keys-hiby";
constexpr const char* kInputKeyDevs[] = {"gpio-keys-hiby", "qpnp_pon", "ring-keys"};
constexpr const char* kInputAdcKeys = "";
constexpr const char* kInputRing = "";
constexpr const char* kInputRemote = "";
constexpr const char* kJackSwitch = "/sys/class/switch/h2w/state";
constexpr const char* kJackSwitch2 = "/sys/class/switch/balance/state";
constexpr const char* kRemoteSw = "";
constexpr const char* kInputPad = "";
constexpr uint16_t kPadBus = 0, kPadVendor = 0, kPadProduct = 0;
constexpr const char* kPadPhys = "";
constexpr const char* kPadLink = "";
constexpr JackKind kJackKind = JackKind::Switch;
constexpr const char* kJackExtcon = "";
constexpr const char* kJackWakeCount = "";
constexpr const char* kHoldSwitch = "";
constexpr int kHoldKey = -1;
constexpr const char* kHoldSwDev = "gpio-keys-hiby";
constexpr int kHoldSwCode = SW_KEYPAD_SLIDE;
constexpr int kHoldSwOn = 1;
constexpr int kTouchRawW = 720, kTouchRawH = 1280;
constexpr const char* kTouchBlankFb = "";
constexpr int kKeyRingCw = -1, kKeyRingCcw = -1;
constexpr int kRingPairMs = 0;
constexpr int kKeyPrev = KEY_PREVIOUSSONG, kKeyPlay = KEY_PLAYPAUSE, kKeyNext = KEY_NEXTSONG;
constexpr int kKeyPower = KEY_POWER;
constexpr int kKeyVolUp = KEY_VOLUMEUP, kKeyVolDown = KEY_VOLUMEDOWN;
constexpr KeyMap kKeyMap = KeyMap::Icons;
constexpr bool kNextKeyAbove = false;
constexpr std::array<KeySpan, 3> kKeySpans{{{kKeyPrev, 495, 632}, {kKeyPlay, 637, 771}, {kKeyNext, 776, 911}}};
constexpr std::array<Span, 1> kKnobSpan{{{116, 232}}};
constexpr Span kHoldSpan{984, 1104};
constexpr int kHoldTravel = 17;
constexpr Span kPowerSpan{347, 472};
constexpr bool kPrevNextVol = false;
constexpr bool kCwLouder = false;
constexpr int kAdcHoldMs = 500;

constexpr unsigned kPcmCard = 0, kPcmDevice = 0;
constexpr const char* kPcmName = "";
constexpr const char* kCtlLeft = "Plat Left Playback Volume";
constexpr const char* kCtlRight = "Plat Right Playback Volume";
constexpr const char* kCtlBalanceL = "";
constexpr const char* kCtlBalanceR = "";
constexpr bool kBalanceSamples = true;
constexpr const char* kCtlMute = "";
constexpr const char* kCodecSys = "";
constexpr const char* kCodecPower = "";
constexpr const char* kCodecGain = "";
constexpr const char* kCodecHardMute = "";
constexpr const char* kCodecLoader = "";
constexpr const char* kCodecSzcParam = "";
constexpr int kCodecPcmMuteMs = 0, kCodecRampMuteMs = 0, kCodecDsdMuteMs = 0;
constexpr bool kPrepareAtWrite = false;
constexpr const char* kCtlPort = "Output Select";
constexpr int kPortLevelMs = 600;
constexpr const char* kCodecKernel = "";
constexpr CodecTable kCodecTables[] = {{"", "", 0}};
constexpr const char* kCtlFilter = "";
constexpr const char* kFilterFile = "/sys/devices/platform/sa_sound_setting/digital_filter";
constexpr const char* kDacRateFile = "/sys/bus/i2c/devices/0-0030/reg_val";
constexpr std::array<const char*, 4> kFilterWords{"fast_rolloff_low_latency", "fast_rolloff_phase_compensated",
                                                  "slow_rolloff_low_latency", "slow_rolloff_phase_compensated"};
constexpr const char* kCtlDop = "";
constexpr const char* kCtlDre = "";
constexpr const char* kCtlNos = "";
constexpr int kNosFilter = -1;
constexpr bool kHasDre = false;
constexpr const char* kCtlFullScale = "";
constexpr bool kHasFullScale = false;
constexpr const char* kCtlRouteKept = "";
constexpr int kGainDefault = 3;
constexpr bool kPanNearMove = true;
constexpr bool kMipPan = true;
constexpr bool kWarpPrefetch = false;
constexpr bool kWarpRowWalk = false;
constexpr bool kMvSmooth = true;
constexpr bool kMvGpu = false;
constexpr int kMvMixRows = 0;
constexpr int kMvGroundMax = kScreenH;
constexpr int kNpStartMs = 120;
constexpr int kFlingTailPx = 0;
constexpr int kTouchReportMs = 0;
#ifdef FD_RESCUE
constexpr BackendKind kBackend = BackendKind::Cpu;
#else
constexpr BackendKind kBackend = BackendKind::Gl;
#endif
constexpr int kGlId = 1030;
constexpr const char* kGlLibDir = "/dev/funeos-gllib";
constexpr const char* kGlLibs[] = {"libc++.so", "libgsl.so", "libadreno_utils.so", "libllvm-glnext.so",
                                   "libllvm-qgl.so", "egl/libGLESv2_adreno.so", "egl/libEGL_adreno.so"};
constexpr bool kGlProcAddr = false;
constexpr const char* kGlVersion = "V@0615.93";
constexpr GlLoader kGlLoader = GlLoader::Bgal;
constexpr uint32_t kGlNeed = 2;
constexpr const char* kGlExts[] = {"EGL_KHR_surfaceless_context"};
constexpr bool kGlFragHigh = true;
constexpr bool kGlOwnCopy = false;
constexpr uint64_t kGlOwnCopyPermille = 0;
constexpr uint32_t kGlBoard = kGlBoardM500;
constexpr const char* kGlHelperNodes[] = {"/dev/kgsl-3d0"};
constexpr const char* kGlPlayerRefuse[] = {"/dev/kgsl-3d0"};
constexpr const char* kGlBufDir = "/dev/funeos-gl";
constexpr int kGlOom = 0;
constexpr uint64_t kGlAsBaseKb = 131072;
constexpr uint64_t kGlAsFloorKb = 393216;
constexpr uint64_t kGlNofile = 64;
constexpr int64_t kGlLateNs = 12000000;
constexpr int64_t kGlHungNs = 60000000000;
constexpr int64_t kGlReapNs = 61000000000;
constexpr int64_t kGpuUpRate = 1215 * 1024;
constexpr int64_t kGpuSendRate = kGpuUpRate;
constexpr int64_t kGpuFrameUs = 15150;
constexpr int64_t kGpuDelta0KiB = 1215;
constexpr int64_t kGpuRestMs = 15;
constexpr int64_t kGpuUpTick = kGpuUpRate;
constexpr int64_t kGpuPaintRate = 0;
constexpr int64_t kGpuPaintTick = 552960;
constexpr int64_t kGpuBeginMs = 50;
constexpr int kGpuHolds = 3;
constexpr int kGpuEdgeHolds = kGpuHolds;
constexpr int64_t kGlOpenSpanNs = 0;
constexpr int64_t kGlOpenRowNs = 0;
constexpr int64_t kGlOpenCopyNs = 0;
constexpr int kGpuCounts[] = {23, 3, 2, 2, 3, 4, 0, 4, 2, 6, 2, 6, 1, 2, 2, 4, 4, 2, 2, 2, 2, 2, 2, 0, 1, 1, 1, 1,
                               3, 2, 1, 2, 2, 2, 2, 1, 2, 2};
constexpr int kGpuCountsTileGlow = 4;
constexpr int kGpuCountsHomeGlow = 4;
constexpr int kGpuCountsHomeItem = 18;
constexpr int kGpuCountsHomeSub = 18;
constexpr int kGpuCountsPress[] = {2, 2, 2};
constexpr int kGpuCountsStyle[] = {2, 1, 2};
constexpr long kGpuPoolKb = 489472;
constexpr long kGlBufKb = 445440;
constexpr GlLoss kGlLoss = GlLoss::End;
constexpr GlRoute kGlRoutes[] = {GlRoute::Held, GlRoute::End, GlRoute::Held, GlRoute::Held,
                                 GlRoute::Held, GlRoute::End, GlRoute::CpuFrame, GlRoute::LastWhole};
constexpr int kGlUpSpans = 384;
constexpr bool kGlReadOut = true;
constexpr bool kRowsOut = false;
constexpr bool kGlyphsAhead = false;
constexpr bool kFontCopyLock = false;
constexpr bool kFontDataCopy = true;
constexpr size_t kRasterRange = 1085440;
constexpr size_t kRasterTouch = 274432;
constexpr bool kCpuBoost = true;
constexpr bool kBoostMovesOnly = false;
constexpr bool kBoostMotionOnly = true;
constexpr bool kBoostAtInput = false;
constexpr bool kBoostDriftFree = true;
constexpr uint32_t kDriftKhz = 1344000;
constexpr std::array<const char*, 2> kBoostPolicies{"/sys/devices/system/cpu/cpufreq/policy0",
                                                    "/sys/devices/system/cpu/cpufreq/policy4"};
constexpr uint32_t kBoostKhz = 1516800;
constexpr const char* kBoostWakeNode = "/dev/cpu_dma_latency";
constexpr const char* kBoostPlaceNode = "/proc/sys/walt/sched_boost";
constexpr const char* kGpuFloorNode = "/sys/class/devfreq/5900000.qcom,kgsl-3d0";
constexpr uint64_t kGpuFloorHz = 785000000;
constexpr uint64_t kGpuFloorRestHz = 320000000;
constexpr bool kUiRt = false;
constexpr bool kOutPace = false;
constexpr bool kRtGrant = false;
constexpr bool kWordResident = true;
constexpr bool kWordColor = true;
constexpr bool kWordNamed = true;
constexpr bool kMoveMaskResident = true;
constexpr bool kPressArriveHome = false;
constexpr bool kTilePrewarm = false;
constexpr bool kHasNav = false;
constexpr bool kQwerty = true;
constexpr bool kScaleRow = false;
constexpr bool kBackgroundRow = true;
constexpr bool kBootLogo = false;
constexpr bool kStyleUi = true;
constexpr bool kStyleListed = true;
constexpr bool kStyleTail = true;
constexpr int kFrameOps = 127;
constexpr ColorScheme kStyleScheme = ColorScheme::Teal;
constexpr bool kStyleDynamic = false;
constexpr bool kRescue = false;
constexpr int kRescueKey = KEY_PLAYPAUSE;
constexpr const char* kRescueKeyDev = "gpio-keys-hiby";
constexpr LogCopy kLogCopy = LogCopy::Datafw;
constexpr bool kMsgDrm = true;
constexpr bool kHasWifi = true;
constexpr bool kRadioNoCoex = false;
constexpr bool kWifi24Only = false;
constexpr int kWifiHelperMs = 60000;
constexpr int kAicWifiHelperMs = kWifiHelperMs;
constexpr int kWebPeers = 4;
constexpr bool kSleep = true;
constexpr bool kIdleSleep = true;
constexpr bool kScreenOffIdle = false;
constexpr int64_t kRadioRestMs = -1;
constexpr IdleNodes kIdleNodes{"", ""};
constexpr bool kLateStage = false;
constexpr bool kLdacSink = true;
constexpr unsigned kNumidMute = 0, kNumidPort = 0, kNumidFilter = 0;
constexpr bool kMixerStrict = false;
constexpr bool kMixerReadback = false;
constexpr bool kMuteByVolume = false;
constexpr VolumeLaw kVolumeLaw = VolumeLaw::Index;
constexpr int kVolumeIndexDb2[] = {
    -255, -176, -166, -156, -146, -142, -138, -134, -130, -126, -124, -122, -120, -118, -116, -114, -112, -110, -108,
    -106, -104, -102, -100, -98, -96, -94, -92, -90, -88, -86, -84, -82, -80, -78, -76, -74, -72, -70, -68, -66, -64,
    -62, -60, -58, -56, -55, -54, -53, -52, -51, -50, -49, -48, -47, -46, -45, -44, -43, -42, -41, -40, -39, -38, -37,
    -36, -35, -34, -33, -32, -31, -30, -29, -28, -27, -26, -25, -24, -23, -22, -21, -20, -19, -18, -17, -16, -15, -14,
    -13, -12, -11, -10, -9, -8, -7, -6, -5, -4, -3, -2, -1, 0};
constexpr bool kVolumeCurve = true;
constexpr int kVolumeFloorDb2 = -132;
constexpr EqCost kEqCost{0.0025, 0.0081, {10.6, 13.5, 19.4, 36.8}, {2.6, 4.3, 7.4, 9.7, 10.6}, {1.1, 2, 2.5, 3.4, 3.6},
                          {1.4, 5.9, 7.0, 5.1, 4.5}, 80, 6.4};
constexpr WvCost kWvCost{0, 0, {0, 0, 0}, 0, 0};
constexpr uint32_t kApeExtraMax = 768000;
constexpr uint32_t kApeInsaneMax = 192000;
constexpr uint32_t kRingBytes = 8388608;
constexpr bool kPcmCleared = true;
constexpr bool kAudioAgm = true;
constexpr bool kUsbCleared = true;
constexpr bool kAdbdKick = false;
constexpr bool kUsbDac = false;
constexpr int kOutputPortPcm = 2;
constexpr int kOutputPortPcm2 = 3;
constexpr int kOutputPortDop = 2;
constexpr int kOutputPortOff = -1;
constexpr int kOutputPortLine = -1;
constexpr int kOutputPortCoax = -1;
constexpr int kOutputPortUsb = 5;
constexpr int kUsbDacPort = -1;
constexpr unsigned kCoaxCard = 0, kCoaxDevice = 0;
constexpr bool kOutputRest = true;
constexpr int kOutputRestPort = 0;
constexpr bool kFilterStage = false;
constexpr double kFilterCost = 0;
constexpr bool kPcmNeedsJack = false;
constexpr int kRunAheadMs = 0;
constexpr int kJackDetectMs = 0;
constexpr bool kJackNeedsAwake = false;
constexpr bool kLpaSleep = false;
constexpr bool kLpaLong = true;
constexpr bool kLpaIdleWake = false;
constexpr bool kBtRidesSleep = false;
constexpr const char* kBtUart = "ttyHS0";
constexpr std::array<const char*, 1> kWakeIrqRtc{"pm8xxx_rtc_alarm"};
constexpr std::array<const char*, 0> kWakeIrqBt{};
constexpr std::array<const char*, 1> kWakeIrqKey{"pon_kpdpwr_status"};
constexpr bool kSleepWithRoute = false;
constexpr uint32_t kLpaBufferMs = 20000, kLpaPeriodMs = 23, kLpaWakeMarginMs = 4000, kLpaNoStepMs = 2000;
constexpr uint32_t kLpaRingBytes = 15400960, kLpaPeriodBytes = 8192, kLpaRingMinBytes = 0;
constexpr uint32_t kLpaShallowBytes = 65536, kLpaStartBytes = 0;
constexpr bool kPcmDrainState = false;
constexpr bool kDop = false;
constexpr unsigned kDopMaxRate = 0;
constexpr bool kStartPace = false;
constexpr int kStartEase = 0;
constexpr bool kStartPostpone = false;
constexpr int kStartCostPct = 8;
constexpr uint32_t kHistFrames = 32768;
constexpr const char* kFilters[] = {"fast", "fast phase", "slow", "slow phase"};

constexpr int kBacklightMax = 255;
constexpr int kBacklightTop = kBacklightMax;
constexpr const char* kPanelGamma = "";
constexpr const char* kLed = "/sys/class/leds/sgm31324-leds/write_pattern";
constexpr LedKind kLedKind = LedKind::Regs;
constexpr const char* kLedRed = "";
constexpr const char* kLedBlue = "";
constexpr bool kLedLampLevels = true;
constexpr int kLedPatterns = 0;
constexpr std::array<LedPwm, 0> kLedPwm{};
constexpr std::array<const char*, 51> kLedRegs{{
    "00000000000000000006", "1800000054000000FF06", "18000000450005010006", "18000000540000010000",
    "18000000450006000006", "00000000000000000006", "181E7D0042BBF0000006", "180E7D0042BB10000006",
    "18000000440000010006", "1800000050000000FF06", "18000000510003000006", "18000000540000005F06",
    "18000000450002000006", "18000000540000000000", "18000000450003000006", "00000000000000000006",
    "181E7D0042BB5F000006", "180E7D0042BB07000006", "18000000440000000006", "18000000500000005F06",
    "18000000510001000006", "18000000540000002F06", "18000000450001000006", "18000000540000000000",
    "18000000450001000006", "00000000000000000006", "181E7D0042BB2F000006", "180E7D0042BB03000006",
    "18000000440000000006", "18000000500000002F06", "18000000510000000006", "18000000540000001706",
    "18000000450000000006", "18000000540000000000", "18000000450000000006", "00000000000000000006",
    "181E7D0042BB17000006", "180E7D0042BB01000006", "18000000440000000006", "18000000500000001706",
    "18000000510000000006", "18000000540000000B06", "18000000450000000006", "18000000540000000000",
    "18000000450000000006", "00000000000000000006", "181E7D0042BB0B000006", "180E7D0042BB00000006",
    "18000000440000000006", "18000000500000000B06", "18000000510000000006",
}};
constexpr std::array<std::array<uint8_t, 3>, 3> kLedLights{{{{0, 1, 2}}, {{1, 2, 3}}, {{2, 3, 4}}}};
constexpr std::array<LedLight, 5> kLedBlocks{{{0, 10}, {10, 20}, {20, 30}, {30, 40}, {40, 50}}};
constexpr std::array<LedPick, 9> kLedPicks{{
    {"blue", "blue", 1}, {"deepBlue", "deep blue", 9}, {"yellow", "yellow", 2}, {"seaBlue", "sea blue", 3},
    {"orange", "orange", 4}, {"green", "green", 8}, {"magenta", "magenta", 10}, {"redPulse", "red pulse", 6},
    {"off", "off", 0},
}};
constexpr std::array<int8_t, 11> kLedDefaults{{0, 2, 3, 4, 6, 5, 1, 6, -1, -1, 7}};
constexpr const char* kBatterySupply = "/sys/class/power_supply/cw2015";
constexpr const char* kAcOnline = "/sys/class/power_supply/mp2731-charger/online";
constexpr const char* kUsbOnline = "/sys/class/power_supply/tcpm-source-psy-7-0022/online";
constexpr int kDrainLowMv = 3500;
constexpr bool kExtNeedsCharging = false;
constexpr bool kBatteryGauge = true;
constexpr const char* kSetupDisk = "";
constexpr const char* kAxpReg = "";
constexpr int kKeyOffBoundMs = 10000;
constexpr const char* kAxpVoltage = "";
constexpr const char* kCellVoltage = "";
constexpr const char* kChargeCurrent = "/sys/class/power_supply/mp2731-charger/charge_control_limit";
constexpr int kChargeFastMa = 4000, kChargeSlowMa = 1000, kChargeUnit = 1000;
constexpr int kChargeTopMa = 4520;
constexpr bool kChargeBack = true;
constexpr const char* kChargerStatus = "/sys/class/power_supply/mp2731-charger/status";
constexpr const char* kChargeStop = "/sys/bus/i2c/devices/2-004b/mp2731_charge_enable";
constexpr int kChargeStopMv = 4200, kChargeStartMv = 4100;
constexpr Kernel kKernels[] = {
    {Gadget::Configfs, "/sys/kernel/config/usb_gadget/m500",
     "/sys/kernel/config/usb_gadget/m500/functions/mass_storage.0/lun.0/file",
     "/sys/kernel/config/usb_gadget/m500/functions/mass_storage.0/lun.0/inquiry_string", "",
     "/sys/class/backlight/panel0-backlight", 0, 0, "", ""}};
constexpr const char* kCardHost = "4784000.sdhci";
constexpr bool kAdbToggle = false;
constexpr const char* kAdbScript = "";
constexpr bool kAdbAtStart = true;
constexpr bool kGadgetLinkBound = false;
constexpr bool kUacFeedback = false;
constexpr UacKind kUacKind = UacKind::None;
constexpr const char* kUacFunction = "";
constexpr bool kUsbBtOutput = false;
constexpr const char* kUsbRole = "";
constexpr const char* kUsbComposite = "";
constexpr bool kUsbMaxPowerByMode = false;
constexpr bool kSdManaged = true;
#ifdef FD_RESCUE
constexpr MemBudget kMem{GateMode::Total, 406528, 169336, true, 134217728, 21233664, 5308416, 32, 4194304, 1048576,
                         262144, 0, 67108864, 791700, 3746548};
#else
constexpr MemBudget kMem{GateMode::Total, 406528, 144760, true, 134217728, 21233664, 5308416, 32, 4194304, 1048576,
                         262144, 0, 67108864, 791700, 3746548, 25165824};
#endif
constexpr long kMemFloorKb = 65536;
constexpr MemPlay kMemPlay{0, 0};
constexpr ArtPin kArtPin{};
constexpr int kThumbPx[] = {348, 222, 458, 168, 38, 195};
constexpr bool kArtAhead = false;
constexpr long kAheadFloorKb = 67584;
constexpr long kAheadSwitchKb = 5888;
constexpr long kAheadMarginKb = 1024;
constexpr long kCmaKb = 335872;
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
constexpr bool kHomeWordsRest = false;
constexpr bool kMoveHeadRow = false;
constexpr int kSaverPhases = 4;
constexpr int kSaverSlotLeadMs = 0;
constexpr bool kSaverDropBehind = false;
constexpr bool kBtCleared = true;
constexpr bool kHybrid = false;
constexpr bool kVolumeRamp = false;
constexpr bool kVolumeWalk = false;
constexpr uint32_t kReceiverPeriod = 512;
constexpr uint32_t kReceiverPeriods = 4;
constexpr uint32_t kReceiverStart = 0;
constexpr uint32_t kPcmRateMin = 48000;
constexpr uint32_t kPcmRateMax = 192000;
constexpr uint32_t kMixRateMax = 192000;
constexpr uint32_t kPcmRateGaps[] = {0};
constexpr uint32_t kPcmRateList[] = {48000, 96000, 192000};
constexpr const char* kInternalCardId = "bengalidpsndcar";
constexpr bool kCompanionCleared = true;
constexpr int kPhoneRingKb = 5120;
constexpr uint32_t kStreamPoolChunks = 80;
constexpr uint32_t kStreamMoovKb = 16384;
constexpr uint32_t kPhoneNextChunks = 16;
constexpr bool kPhoneWav = false;
constexpr bool kPhoneAdvert = false;
constexpr bool kExfatReadOnly = false;
constexpr bool kExfatTreePass = true;
constexpr bool kExfatUtf8Charset = true;
constexpr const char* kMount = "/mnt/sd_0";
constexpr const char* kMountRoot = "";
constexpr const char* kVfatData = "codepage=437,iocharset=utf8,utf8,shortname=mixed,errors=remount-ro,noatime,gid=1010,fmask=0007,dmask=0007";
constexpr const char* kCardGroup = "iocharset=utf8,noatime,gid=1010,fmask=0007,dmask=0007";
constexpr const char* kCardMask = "noatime,gid=1010,fmask=0007,dmask=0007";
constexpr int kDataMode = 0640;
constexpr bool kUsbWeb = false;
constexpr bool kMtp = true;
constexpr int kMtpId = 1010;
constexpr int kMtpUsbBuffer = 0x4000;
constexpr const char* kUserArea = "/data/media";
constexpr int kWebId = 1061;
constexpr bool kWebNoNet = true;
constexpr const char* kWebRoot = "/usr/share/funeos";
constexpr int kDhcpId = 0;
constexpr int kReadOpenId = 1063;
constexpr int kReadShelfId = 1065;
constexpr const char* kUnitIdFile = "";
constexpr const char* kUsbWebModule = "";
constexpr char kMkfs[] = "/sbin/mkdosfs";
constexpr const char* kMkfsLabel = "FUNEM500";
constexpr bool kMkfsExcl = false;
constexpr bool kMkfsAlign = true;
constexpr uint32_t kFatClusterCap = 0x0FFFFFF6u;
constexpr bool kFormatK = false;
constexpr bool kFormatTable = false;
constexpr bool kRecoveryCard = false;
constexpr char kMkfsExfat[] = "/usr/sbin/mkfs.exfat";
constexpr char kFsckExfat[] = "/usr/lib/funeos/fsck/fsck.exfat";
constexpr int kFsckId = 1064;
constexpr UpdateKind kUpdateKind = UpdateKind::InitUpt;
#define FD_IMAGE_NOTICE 1
constexpr const char* kUpdateFile = "m500.upt";
constexpr const char* kSignFile = "m500.upt";
constexpr const char* kUpdateOther = "";
constexpr const char* kRecoveryNames[] = {"m500.upt"};
constexpr bool kRecoveryCardRw = false;
constexpr const char* kUpdateProduct = "";
constexpr bool kPlayerPkg = true;
constexpr const char* kPlayerFile = "m500-player.fnpl";
constexpr bool kPlayerKeepData = true;
constexpr const char* kDeviceName = "fune m500";
constexpr const char* kUsbMaker = "fune";

}
