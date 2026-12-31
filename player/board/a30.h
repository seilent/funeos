#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <linux/input-event-codes.h>

#include "glkinds.h"
#include "kinds.h"

namespace fd::board {

#if defined(FD_BOARD_A50)
constexpr const char* kName = "a50";
#elif defined(FD_BOARD_A40)
constexpr const char* kName = "a40";
#else
constexpr const char* kName = "a30";
#endif
constexpr uint8_t kSvcBoard = 4;

constexpr int kScreenW = 480;
constexpr int kScreenH = 800;
constexpr int kBackdropW = kScreenW, kBackdropH = kScreenH;
constexpr int kFbBpp = 32;
constexpr int kFbRed = 16, kFbGreen = 8, kFbBlue = 0;
constexpr bool kFbRotated = false;
constexpr bool kFbFlip = false;
constexpr bool kFbTe = false;
constexpr const char* kFbNode = "/dev/graphics/fb0";
constexpr uint32_t kFrameBudgetUs = 0;
constexpr bool kPanelCopyFills = false;
constexpr int64_t kFbPeriodNs = 16442000;
constexpr int64_t kFbLatchNs = 13420000;
constexpr Display kDisplay = Display::Fbdev;
constexpr int kOutputW = kScreenW, kOutputH = kScreenH;
constexpr bool kHosted = false;
constexpr const char* kMusicHint = "copy music over usb";
constexpr bool kGetrandom = false;
constexpr bool kExecveat = false;
constexpr bool kMemfd = false;

constexpr const char* kInputTouch[] = {"himax-hx8526-icx", nullptr};
constexpr const char* kInputKeys = "icx_key";
constexpr const char* kInputKeyDevs[] = {"mtk-kpd", "icx_key"};
constexpr const char* kInputAdcKeys = "";
constexpr const char* kInputRing = "";
constexpr const char* kInputRemote = "";
constexpr const char* kJackSwitch = "/sys/class/switch/cxd3778gf_h2w/state";
constexpr const char* kRemoteSw = "";
constexpr const char* kInputPad = "";
constexpr uint16_t kPadBus = 0, kPadVendor = 0, kPadProduct = 0;
constexpr const char* kPadPhys = "";
constexpr const char* kPadLink = "";
constexpr JackKind kJackKind = JackKind::Switch;
constexpr const char* kJackExtcon = "";
constexpr const char* kJackWakeCount = "";
constexpr const char* kHoldSwitch = "";
constexpr int kHoldKey = KEY_H;
constexpr int kTouchRawW = 480, kTouchRawH = 800;
constexpr const char* kTouchBlankFb = "";
constexpr int kKeyRingCw = -1, kKeyRingCcw = -1;
constexpr int kRingPairMs = 0;
constexpr int kKeyPrev = KEY_LEFT, kKeyPlay = KEY_ENTER, kKeyNext = KEY_RIGHT;
constexpr int kKeyPower = KEY_POWER;
constexpr int kKeyVolUp = KEY_VOLUMEUP, kKeyVolDown = KEY_VOLUMEDOWN;
constexpr KeyMap kKeyMap = KeyMap::Icons;
constexpr bool kNextKeyAbove = true;
constexpr std::array<KeySpan, 0> kKeySpans{};
constexpr std::array<Span, 0> kKnobSpan{};
constexpr bool kPrevNextVol = false;
constexpr bool kCwLouder = false;
constexpr int kAdcHoldMs = 500;

constexpr unsigned kPcmCard = 0, kPcmDevice = 4;
constexpr const char* kPcmName = "";
constexpr const char* kCtlLeft = "master volume";
constexpr const char* kCtlRight = "";
constexpr const char* kCtlBalanceL = "";
constexpr const char* kCtlBalanceR = "";
constexpr const char* kCtlHalfL = "l balance volume";
constexpr const char* kCtlHalfR = "r balance volume";
constexpr bool kBalanceSamples = true;
constexpr const char* kCtlMute = "playback mute";
constexpr const char* kCodecSys = "";
constexpr const char* kCodecPower = "";
constexpr const char* kCodecGain = "";
constexpr const char* kCodecHardMute = "";
constexpr const char* kCodecLoader = "/etc/funeos/ownroot";
constexpr const char* kCodecSzcParam = "";
constexpr int kCodecPcmMuteMs = 0, kCodecRampMuteMs = 0, kCodecDsdMuteMs = 0;
constexpr bool kPrepareAtWrite = false;
constexpr const char* kCtlPort = "output device";
constexpr LevelLayout kCodecLevels{13, 27, 1, 3, 5};
#if defined(FD_BOARD_A40)
constexpr const char* kCodecKernel = "Linux version 3.10.26 (slave@azslave50) (gcc version 4.8 (GCC) ) #1 SMP PREEMPT Fri Oct 20 16:00:34 JST 2017";
constexpr CodecTable kCodecTables[] = {
    {"/system/usr/share/audio_dac/ov_1290.tbl", "/proc/icx_audio_cxd3778gf_data/ovt", 2 * 27 * 121 * 13 + 8},
    {"/system/usr/share/audio_dac/tc_1290.tbl", "/proc/icx_audio_cxd3778gf_data/tct", 9 * 320 + 8},
};
#elif defined(FD_BOARD_A50)
constexpr const char* kCodecKernel = "Linux version 3.10.26 (slave@azslave5q) (gcc version 4.8 (GCC) ) #1 SMP PREEMPT Wed Jul 31 16:22:50 JST 2019";
constexpr CodecTable kCodecTables[] = {
    {"/system/usr/share/audio_dac/ov_1291.tbl", "/proc/icx_audio_cxd3778gf_data/ovt", 2 * 27 * 121 * 13 + 8},
    {"/system/usr/share/audio_dac/tc_1291.tbl", "/proc/icx_audio_cxd3778gf_data/tct", 9 * 320 + 8},
};
#else
constexpr const char* kCodecKernel = "Linux version 3.10.26 (slave@azslave5h) (gcc version 4.8 (GCC) ) #1 SMP PREEMPT Wed Jul 31 16:24:44 JST 2019";
constexpr CodecTable kCodecTables[] = {
    {"/system/usr/share/audio_dac/ov_1291.tbl", "/proc/icx_audio_cxd3778gf_data/ovt", 2 * 27 * 121 * 13 + 8},
    {"/system/usr/share/audio_dac/tc_1291.tbl", "/proc/icx_audio_cxd3778gf_data/tct", 9 * 320 + 8},
};
#endif
constexpr const char* kCtlFilter = "";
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
constexpr bool kMvGpu = true;
constexpr int kFrameOps = 108;
constexpr int kMvMixRows = 0;
constexpr int kMvGroundMax = kScreenH;
constexpr int kNpStartMs = 170;
constexpr int kFlingTailPx = 0;
constexpr int kTouchReportMs = 0;
#ifdef FD_RESCUE
constexpr BackendKind kBackend = BackendKind::Cpu;
#else
constexpr BackendKind kBackend = BackendKind::Gl;
#endif
constexpr bool kRowsOut = false;
constexpr bool kGlyphsAhead = true;
constexpr bool kFontCopyLock = true;
constexpr bool kFontDataCopy = true;
constexpr size_t kRasterRange = 528384;
constexpr size_t kRasterTouch = 159744;
constexpr bool kCpuBoost = true;
constexpr bool kBoostMovesOnly = false;
constexpr bool kBoostMotionOnly = true;
constexpr bool kBoostAtInput = true;
constexpr bool kBoostDriftFree = true;
constexpr unsigned kBoostSteadyPct = 80;
constexpr std::array<const char*, 1> kBoostPolicies{"/sys/devices/system/cpu/cpu0/cpufreq"};
constexpr uint32_t kBoostKhz = 0;
constexpr const char* kBoostWakeNode = "";
constexpr const char* kGpuFloorNode = "";
constexpr uint64_t kGpuFloorHz = 0;
constexpr uint64_t kGpuFloorRestHz = 0;
constexpr bool kUiRt = false;
constexpr bool kOutPace = false;
constexpr bool kRtGrant = true;
constexpr bool kWordResident = true;
constexpr bool kWordColor = false;
constexpr bool kWordNamed = true;
constexpr bool kMoveMaskResident = true;
constexpr bool kPressArriveHome = true;
constexpr bool kTilePrewarm = true;
constexpr bool kHasNav = false;
constexpr bool kQwerty = true;
constexpr bool kScaleRow = false;
constexpr bool kBackgroundRow = true;
constexpr bool kBootLogo = false;
constexpr bool kStyleUi = false;
constexpr bool kStyleListed = false;
constexpr bool kStyleTail = false;
constexpr ColorScheme kStyleScheme = ColorScheme::Teal;
constexpr bool kStyleDynamic = false;
constexpr bool kRescue = false;
constexpr bool kRescueMenu = true;
constexpr int kRescueKey = -1;
constexpr LogCopy kLogCopy = LogCopy::Datafw;
constexpr bool kHasWifi = true;
constexpr bool kRadioNoCoex = true;
constexpr bool kWifi24Only = false;
constexpr int kWifiHelperMs = 20000;
constexpr int kAicWifiHelperMs = kWifiHelperMs;
constexpr int kWebPeers = 2;
constexpr bool kSleep = true;
constexpr bool kIdleSleep = true;
constexpr bool kSleepAuto = true;
constexpr bool kSleepParksWifi = true;
constexpr const char* kSpmWake = "/sys/devices/platform/icx_pm_helper/spm_r12";
constexpr const char* kSpmLines = "/sys/devices/platform/icx_pm_helper/eint_sta";
constexpr const char* kSpmTimer = "/sys/module/mt_sleep/parameters/slp_pwake_time";
constexpr const char* kWakeKeyDev = "/dev/icx_key";
constexpr uint32_t kWakeKeyLine = 1u << 6;
constexpr const char* kUsbRoleRead = "/sys/class/switch/otg_state/state";
constexpr const char* kUsbRoleSet = "/sys/devices/platform/mt_usb/mode";
#define FD_SCREEN_OFF_IDLE 1
constexpr bool kScreenOffIdle = true;
constexpr int64_t kRadioRestMs = 0;
constexpr IdleNodes kIdleNodes{"/sys/power/dpidle_state", "/sys/devices/system/cpu/cpufreq/hotplug/cpu_num_limit"};
constexpr bool kLateStage = false;
constexpr bool kLdacSink = true;
constexpr unsigned kNumidMute = 0, kNumidPort = 0, kNumidFilter = 0;
constexpr bool kMixerStrict = true;
constexpr bool kMixerReadback = false;
constexpr bool kMuteByVolume = false;
constexpr VolumeLaw kVolumeLaw = VolumeLaw::Index;
constexpr int kVolumeIndexDb2[] = {
    -255, -238, -236, -234, -232, -230, -228, -226, -224, -222, -220, -218, -216, -214, -212, -210, -208, -206, -204,
    -202, -200, -198, -196, -194, -192, -190, -188, -186, -184, -182, -180, -178, -176, -174, -172, -170, -168, -166,
    -164, -162, -160, -158, -156, -154, -152, -150, -148, -146, -144, -142, -140, -138, -136, -134, -132, -130, -128,
    -126, -124, -122, -120, -118, -116, -114, -112, -110, -108, -106, -104, -102, -100, -98, -96, -94, -92, -90, -88,
    -86, -84, -82, -80, -78, -76, -74, -72, -70, -68, -66, -64, -62, -60, -58, -56, -54, -52, -50, -48, -46, -44, -42,
    -40, -38, -36, -34, -32, -30, -28, -26, -24, -22, -20, -18, -16, -14, -12, -10, -8, -6, -4, -2, 0};
constexpr bool kVolumeCurve = true;
constexpr int kVolumeFloorDb2 = -141;
constexpr EqCost kEqCost{0.009, 0.0185, {10.7, 15.7, 30.5, 60.3}, {2.6, 4.3, 7.4, 9.7, 10.6}, {2.3, 3.9, 5.4, 7.7, 8.3},
                          {10.4, 10.4, 10.4, 10.4, 10.4}, 80, 6.4};
constexpr WvCost kWvCost{0, 0, {0, 0, 0}, 0, 0};
constexpr uint32_t kApeExtraMax = 384000;
constexpr uint32_t kApeInsaneMax = 96000;
constexpr uint32_t kRingBytes = 4194304;
constexpr bool kPcmCleared = true;
constexpr bool kUsbCleared = true;
constexpr bool kAdbdKick = true;
constexpr bool kUsbDac = true;
constexpr int kOutputPortPcm = 1;
constexpr int kOutputPortDop = 1;
constexpr int kOutputPortOff = 0;
constexpr int kOutputPortLine = -1;
constexpr int kOutputPortCoax = -1;
constexpr int kOutputPortUsb = -1;
constexpr int kUsbDacPort = -1;
constexpr unsigned kCoaxCard = 0, kCoaxDevice = 0;
constexpr bool kOutputRest = false;
constexpr int kOutputRestPort = 0;
constexpr bool kFilterStage = true;
constexpr double kFilterCost = 0.0008;
constexpr bool kPcmNeedsJack = true;
constexpr int kRunAheadMs = 0;
constexpr int kJackDetectMs = 2500;
constexpr bool kJackNeedsAwake = true;
constexpr bool kLpaSleep = false;
constexpr bool kLpaLong = true;
constexpr bool kLpaIdleWake = true;
constexpr bool kBtRidesSleep = false;
constexpr const char* kBtUart = "";
constexpr std::array<const char*, 0> kWakeIrqRtc{}, kWakeIrqBt{}, kWakeIrqKey{};
constexpr bool kSleepWithRoute = true;
constexpr uint32_t kLpaBufferMs = 20000, kLpaPeriodMs = 23, kLpaWakeMarginMs = 4000, kLpaNoStepMs = 2000;
constexpr uint32_t kLpaRingBytes = 2097152, kLpaPeriodBytes = 30720, kLpaRingMinBytes = 0;
constexpr uint32_t kLpaShallowBytes = 393216, kLpaStartBytes = 139264;
constexpr bool kPcmDrainState = true;
constexpr bool kDop = false;
constexpr unsigned kDopMaxRate = 0;
constexpr bool kStartPace = true;
constexpr int kStartEase = 0;
constexpr bool kStartPostpone = false;
constexpr int kStartCostPct = 8;
constexpr uint32_t kHistFrames = 32768;
constexpr const char* kFilters[] = {"default", "fast", "fast phase", "slow", "slow phase", "nos"};

constexpr int kBacklightMax = 255;
constexpr int kBacklightTop = kBacklightMax;
constexpr const char* kPanelGamma = "/dev/mtk_disp";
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
constexpr const char* kBatterySupply = "/sys/class/power_supply/battery";
constexpr const char* kAcOnline = "/sys/class/power_supply/dc/online";
constexpr const char* kUsbOnline = "/sys/class/power_supply/usb/online";
constexpr int kDrainLowMv = 3450;
constexpr bool kExtNeedsCharging = true;
constexpr bool kBatteryGauge = false;
constexpr const char* kHeatFile = "/sys/class/power_supply/battery/device/battery_temp_raw";
constexpr std::array<int, 1> kHeatVoid{0};
constexpr std::array<std::array<int, 2>, 8> kHeatScale{{{{41205, 250}}, {{30998, 350}}, {{26590, 400}}, {{24940, 420}},
                                                      {{22664, 450}}, {{19286, 500}}, {{16353, 550}}, {{13844, 600}}}};
constexpr const char* kAxpReg = "";
constexpr const char* kChargeCare = "/sys/class/power_supply/battery/device/fully_weakly";
constexpr const char* kChargeCareOn = "weakly";
constexpr const char* kChargeCareOff = "fully";
constexpr const char* kChargeCareStock = "fully";
constexpr int kRechargeMv = 4050, kRechargeCareMv = 4000;
constexpr const char* kChargeLimitPref = "4100";
constexpr const char* kChargeLimitWord = "4.10 v";
constexpr int kKeyOffBoundMs = 10000;
constexpr const char* kAxpVoltage = "";
constexpr const char* kCellVoltage = "";
constexpr const char* kChargeCurrent = "";
constexpr Kernel kKernels[] = {{Gadget::AndroidUsb, "/sys/class/android_usb/android0",
                                "/sys/class/android_usb/android0/f_mass_storage/lun/file", "", "",
                                "/sys/class/leds/lcd-backlight", 0, 0, "", ""}};
constexpr const char* kCardHost = "mtk-msdc.1";
constexpr const char* kBlockDir = "/dev/block";
constexpr bool kCardNodesMdev = true;
constexpr bool kAdbToggle = true;
constexpr const char* kAdbScript = "/usr/libexec/funeos-adb";
constexpr bool kAdbAtStart = false;
constexpr bool kUacFeedback = false;
constexpr UacKind kUacKind = UacKind::Sony;
constexpr const char* kUacFunction = "audio_func";
constexpr bool kUsbBtOutput = true;
constexpr const char* kUsbRole = "";
constexpr const char* kUsbComposite = "";
constexpr bool kUsbMaxPowerByMode = true;
constexpr bool kSdManaged = true;
constexpr SetupForm kSetupForm = SetupForm::Format;
constexpr MemBudget kMem{GateMode::Total, 262144, 0, false, 25165824, 4194304, 1048576, 32, 1048576, 4194304, 262144, 0,
                         8388608, 791700, 467932};
constexpr long kMemFloorKb = 8192;
constexpr size_t kTilesLow = 2796202;
constexpr long kTilesFreeKb = 20480;
constexpr MemPlay kMemPlay{24280, 2800};
constexpr ArtPin kArtPin{};
constexpr int kThumbPx[] = {232, 148, 299, 112, 25, 130};
constexpr bool kArtAhead = true;
constexpr long kAheadFloorKb = 9984;
constexpr long kAheadSwitchKb = 12800;
constexpr long kAheadMarginKb = 1024;
constexpr long kCmaKb = 0;
constexpr bool kReader = true;
constexpr long kReadArenaKb = 3072;
constexpr long kReadHelperKb = 8192;
constexpr long kReadRunsKb = 2048;
constexpr bool kReadIdsFree = true;
constexpr bool kArtAskedFirst = false;
constexpr bool kArtPreload = false;
constexpr bool kSaverGroundCut = false;
constexpr bool kBackdropRows = false;
constexpr bool kMixBands = true;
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
constexpr uint32_t kReceiverPeriods = 40;
constexpr uint32_t kReceiverStart = 2048;
constexpr uint32_t kPcmRateMin = 44100;
constexpr uint32_t kPcmRateMax = 192000;
constexpr uint32_t kMixRateMax = 192000;
constexpr uint32_t kPcmRateGaps[] = {0};
constexpr uint32_t kPcmRateList[] = {0};
constexpr const char* kInternalCardId = "sonysoccard";
constexpr bool kCompanionCleared = true;
constexpr int kPhoneRingKb = 5120;
constexpr uint32_t kStreamPoolChunks = 80;
constexpr uint32_t kStreamMoovKb = 4096;
constexpr uint32_t kPhoneNextChunks = 16;
constexpr bool kPhoneWav = false;
constexpr bool kPhoneAdvert = false;
constexpr bool kExfatReadOnly = false;
constexpr bool kExfatTreePass = true;
constexpr bool kExfatUtf8Charset = true;
constexpr const char* kMount = "/mnt/sd_0";
constexpr const char* kMountRoot = "";
constexpr const char* kVfatData = "codepage=437,iocharset=utf8,utf8,shortname=mixed,errors=remount-ro,noatime,gid=1010,fmask=0007,dmask=0007";
constexpr const char* kCardGroup = "noatime,gid=1010,fmask=0007,dmask=0007";
constexpr const char* kCardMask = "noatime,gid=1010,fmask=0007,dmask=0007";
constexpr int kDataMode = 0640;
constexpr bool kUsbWeb = true;
constexpr bool kMtp = true;
constexpr int kMtpId = 1010;
constexpr int kMtpUsbBuffer = 0x4000;
constexpr const char* kUserArea = "/data/media";
constexpr int kGlId = 1030;
constexpr int kWebId = 1061;
constexpr bool kWebNoNet = true;
constexpr const char* kWebRoot = "/usr/libexec/funeos-web";
constexpr int kDhcpId = 1062;
constexpr int kReadOpenId = 1063;
constexpr int kReadShelfId = 1065;
constexpr const char* kUnitIdFile = "/sys/block/mmcblk0/device/cid";
constexpr const char* kUsbWebModule = "/lib/modules/funeos-ncm.ko";
constexpr char kMkfs[] = "/sbin/mkdosfs";
#if defined(FD_BOARD_A50)
constexpr const char* kMkfsLabel = "FUNEA50";
#elif defined(FD_BOARD_A40)
constexpr const char* kMkfsLabel = "FUNEA40";
#else
constexpr const char* kMkfsLabel = "FUNEA30";
#endif
constexpr bool kMkfsExcl = false;
constexpr bool kMkfsAlign = true;
constexpr uint32_t kFatClusterCap = 0x0FFFFFF6u;
constexpr bool kFormatK = false;
constexpr bool kFormatTable = false;
constexpr bool kRecoveryCard = false;
constexpr char kMkfsExfat[] = "/usr/sbin/mkfs.exfat";
constexpr char kFsckExfat[] = "/usr/lib/funeos/fsck/fsck.exfat";
constexpr int kFsckId = 1064;
constexpr int kFxId = 1066;
constexpr double kFxShare = 11.3;
constexpr double kFxDcShare = 0.8;
constexpr double kFxVinylShare = 4.1;
constexpr const char* kFxRoot = "/usr/libexec/funeos-fx";
constexpr const char* kFxLib = "/usr/lib/funeos/fx/libSoundServiceFw.so";
constexpr const char* kFxSha = "2f4110acb2175c09c3cba62cda0cc7f588169bf8a434a53157e5668819806204";
constexpr const char* kFxBuild = "012289984df7cafd1a70908c0720bf77612fc819";
constexpr const char* kFxTables = "/usr/lib/funeos/fx/DseeAi_HP_ICX1291";
constexpr const char* kFxVinyl = "/usr/lib/funeos/fx/vinylcoeff.csv";
constexpr UpdateKind kUpdateKind = UpdateKind::NwRec;
#define FD_IMAGE_NOTICE 1
#if defined(FD_BOARD_A50)
constexpr const char* kUpdateFile = "a50.upg";
constexpr const char* kSignFile = "a50.upg";
constexpr const char* kNvpSet = "a50";
constexpr uint32_t kImageInstallSeq = 6002000;
#elif defined(FD_BOARD_A40)
constexpr const char* kUpdateFile = "a40.upg";
constexpr const char* kSignFile = "a40.upg";
constexpr const char* kNvpSet = "a40";
constexpr uint32_t kImageInstallSeq = 6002000;
#else
constexpr const char* kUpdateFile = "a30.upg";
constexpr const char* kSignFile = "a30.upg";
constexpr const char* kNvpSet = "a30";
constexpr uint32_t kImageInstallSeq = 6002000;
#endif
constexpr NvpSet kNvpSets[] = {
    {"a30", 0x220000, "fe5f7a1a05e842653c760a21a48aa2bb893b4738aafb10c539b36ba4e605b1d4"},
    {"a50", 0x250000, "d40898f02ed4ca1172987dcdf23245b71e6790c506fa16cba574726ac98948b8"},
    {"a40", 0x240000, "bc7cbe190fcd291d503322b085d1ce7ea23d0735a31ea888db5a25eca8b731f1"},
};
constexpr const char* kUpdateOther = "";
constexpr const char* kRecoveryNames[] = {""};
constexpr bool kRecoveryCardRw = false;
constexpr std::array<const char*, 2> kRecNames{"bootimg", "android"};
constexpr const char* kCardDisk = "mmcblk1";
constexpr const char* kUpdateProduct = "";
constexpr bool kPlayerPkg = true;
#if defined(FD_BOARD_A50)
constexpr const char* kPlayerFile = "a50-player.fnpl";
#elif defined(FD_BOARD_A40)
constexpr const char* kPlayerFile = "a40-player.fnpl";
#else
constexpr const char* kPlayerFile = "a30-player.fnpl";
#endif
constexpr bool kPlayerKeepData = true;
#if defined(FD_BOARD_A50)
constexpr const char* kDeviceName = "fune a50";
#elif defined(FD_BOARD_A40)
constexpr const char* kDeviceName = "fune a40";
#else
constexpr const char* kDeviceName = "fune a30";
#endif
constexpr const char* kUsbMaker = "fune";

constexpr const char* kGlLibDir = "/system/lib";
constexpr const char* kGlLibs[] = {"libMali_linux.so"};
#if defined(FD_BOARD_A40)
constexpr const char* kGlVersion = "f511e72818abd7c12cbd22e60396e59a";
#else
constexpr const char* kGlVersion = "32eea36260c279ba405a3a53934a9d99";
#endif
constexpr GlLoader kGlLoader = GlLoader::Dl;
constexpr int kGlOom = 0;
constexpr uint64_t kGlAsBaseKb = 131072;
constexpr uint64_t kGlAsFloorKb = 393216;
constexpr uint64_t kGlNofile = 64;
constexpr int64_t kGlLateNs = 32884000;
constexpr int64_t kGlHungNs = 60000000000;
constexpr int64_t kGlReapNs = 61000000000;
constexpr const char* kGlHelperNodes[] = {"/dev/mali", "/dev/graphics/fb0"};
constexpr const char* kGlPlayerRefuse[] = {"/dev/mali"};
constexpr const char* kGlBufDir = "/dev/funeos-gl";
constexpr int64_t kGpuUpRate = 147 * 1024;
constexpr int64_t kGpuSendRate = kGpuUpRate;
constexpr int64_t kGpuFrameUs = 15150;
constexpr int64_t kGpuDelta0KiB = 433;
constexpr int64_t kGpuRestMs = 15;
constexpr int64_t kGpuUpTick = 462080;
constexpr int64_t kGpuPaintRate = 0;
constexpr int64_t kGpuPaintTick = 552960;
constexpr int64_t kGpuBeginMs = 50;
constexpr int kGpuHolds = 3;
constexpr int kGpuEdgeHolds = kGpuHolds;
constexpr int64_t kGlOpenSpanNs = 0;
constexpr int64_t kGlOpenRowNs = 0;
constexpr int64_t kGlOpenCopyNs = 0;
constexpr int kGpuCounts[] = {22, 3, 2, 2, 3, 4, 0, 4, 2, 6, 2, 6, 1, 2, 2, 4, 4, 2, 2, 2, 2, 2, 2, 0, 1, 1, 1, 1,
                               3, 2, 1, 2, 2, 2, 2, 1, 2, 2};
constexpr int kGpuCountsTileGlow = 4;
constexpr int kGpuCountsHomeGlow = 4;
constexpr int kGpuCountsHomeItem = 18;
constexpr int kGpuCountsHomeSub = 18;
constexpr int kGpuCountsPress[] = {2, 2, 2};
constexpr int kGpuCountsStyle[] = {0, 0, 0};
constexpr long kGpuPoolKb = 207636;
constexpr long kGlBufKb = 193540;
constexpr int kGpuBookBufs = 5;
constexpr GlRoute kGlRoutes[] = {GlRoute::Held, GlRoute::End, GlRoute::Held, GlRoute::Held,
                                 GlRoute::Held, GlRoute::End, GlRoute::Layer, GlRoute::LastWhole};
constexpr uint32_t kGlNeed = 0;
constexpr const char* kGlExts[] = {"EGL_KHR_fence_sync"};
constexpr bool kGlFragHigh = false;
constexpr bool kGlOwnCopy = false;
constexpr uint64_t kGlOwnCopyPermille = 0;
#if defined(FD_BOARD_A40) || defined(FD_BOARD_A50)
constexpr uint32_t kGlBoard = kGlBoardA50;
#else
constexpr uint32_t kGlBoard = kGlBoardA30;
#endif
constexpr GlLoss kGlLoss = GlLoss::End;
constexpr int kGlUpSpans = 384;
constexpr bool kGlProcAddr = false;

}
