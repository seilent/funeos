#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <linux/input-event-codes.h>

#include "kinds.h"

namespace fd::board {

constexpr const char* kName = "r1";
constexpr uint8_t kSvcBoard = 2;

constexpr int kScreenW = 480;
constexpr int kScreenH = 800;
constexpr int kBackdropW = kScreenW, kBackdropH = kScreenH;
constexpr int kFbBpp = 16;
constexpr int kFbRed = 11, kFbGreen = 5, kFbBlue = 0;
constexpr bool kFbRotated = false;
constexpr bool kFbFlip = true;
constexpr bool kFbTe = false;
constexpr uint32_t kFrameBudgetUs = 14800;
constexpr bool kPanelCopyFills = false;
constexpr uint32_t kInkColsUs = 1200;
constexpr Display kDisplay = Display::Fbdev;
constexpr int kOutputW = kScreenW, kOutputH = kScreenH;
constexpr bool kHosted = false;
constexpr const char* kMusicHint = "copy music to the card over usb";
constexpr bool kGetrandom = true;
constexpr bool kExecveat = true;

constexpr const char* kInputTouch[] = {"hyn_ts", nullptr};
constexpr const char* kInputKeys = "md-gpio-keys";
constexpr const char* kInputKeyDevs[] = {"md-gpio-keys"};
constexpr const char* kInputAdcKeys = "jz adc keyboard";
constexpr const char* kInputRing = "";
constexpr const char* kInputRemote = "earpods_adc";
constexpr const char* kJackSwitch = "/sys/class/switch/headset/state";
constexpr const char* kRemoteSw = "/sys/devices/platform/earpods_adc/earpods_adc/earpods_adc_sw";
constexpr const char* kInputPad = "";
constexpr uint16_t kPadBus = 0, kPadVendor = 0, kPadProduct = 0;
constexpr const char* kPadPhys = "";
constexpr const char* kPadLink = "";
constexpr JackKind kJackKind = JackKind::Switch;
constexpr const char* kJackExtcon = "";
constexpr const char* kJackWakeCount = "";
constexpr const char* kHoldSwitch = "";
constexpr int kHoldKey = -1;
constexpr int kTouchRawW = 480, kTouchRawH = 800;
constexpr const char* kTouchBlankFb = "";
constexpr int kKeyRingCw = -1, kKeyRingCcw = -1;
constexpr int kRingPairMs = 0;
constexpr int kKeyPrev = -1, kKeyPlay = KEY_PLAYPAUSE, kKeyNext = KEY_NEXTSONG;
constexpr int kKeyPower = KEY_POWER;
constexpr int kKeyVolUp = KEY_VOLUMEUP, kKeyVolDown = KEY_VOLUMEDOWN;
constexpr KeyMap kKeyMap = KeyMap::Icons;
constexpr bool kNextKeyAbove = false;
constexpr std::array<KeySpan, 0> kKeySpans{};
constexpr std::array<Span, 0> kKnobSpan{};
constexpr bool kPrevNextVol = false;
constexpr bool kCwLouder = false;
constexpr int kAdcHoldMs = 500;

constexpr unsigned kPcmCard = 0, kPcmDevice = 0;
constexpr const char* kPcmName = "";
constexpr const char* kCtlLeft = "Left Playback Volume";
constexpr const char* kCtlRight = "Right Playback Volume";
constexpr const char* kCtlBalanceL = "";
constexpr const char* kCtlBalanceR = "";
constexpr bool kBalanceSamples = false;
constexpr const char* kCtlMute = "Mute Output";
constexpr const char* kCodecSys = "";
constexpr const char* kCodecPower = "";
constexpr const char* kCodecGain = "";
constexpr const char* kCodecHardMute = "";
constexpr const char* kCodecLoader = "";
constexpr const char* kCodecSzcParam = "/sys/module/codec_cs43131/parameters/pcm_szc";
constexpr int kCodecPcmMuteMs = 20, kCodecRampMuteMs = 130, kCodecDsdMuteMs = 150;
constexpr bool kPrepareAtWrite = true;
constexpr const char* kCtlPort = "Output Port Switch";
constexpr const char* kCodecKernel = "";
constexpr CodecTable kCodecTables[] = {{"", "", 0}};
constexpr const char* kCtlFilter = "Digital Filter";
constexpr const char* kCtlDop = "DOP_EN";
constexpr const char* kCtlDre = "DRE_EN";
constexpr const char* kCtlNos = "NOS_EN";
constexpr int kNosFilter = 4;
constexpr bool kHasDre = true;
constexpr const char* kCtlFullScale = "Output Full Scale";
constexpr bool kHasFullScale = true;
constexpr const char* kCtlRouteKept = "";
constexpr int kGainDefault = 0;
constexpr bool kPanNearMove = true;
constexpr bool kMipPan = true;
constexpr bool kWarpPrefetch = false;
constexpr bool kWarpRowWalk = false;
constexpr bool kMvSmooth = false;
constexpr bool kMvGpu = false;
constexpr int kMvMixRows = 0;
constexpr int kMvGroundMax = kScreenH;
constexpr int kNpStartMs = 170;
constexpr int kFlingTailPx = 0;
constexpr int kTouchReportMs = 23;
constexpr BackendKind kBackend = BackendKind::Cpu;
constexpr bool kRowsOut = false;
constexpr bool kGlyphsAhead = true;
constexpr bool kFontCopyLock = true;
constexpr bool kFontDataCopy = true;
constexpr size_t kRasterRange = 528384;
constexpr size_t kRasterTouch = 159744;
constexpr bool kCpuBoost = false;
constexpr bool kBoostMovesOnly = false;
constexpr bool kBoostMotionOnly = false;
constexpr bool kBoostAtInput = false;
constexpr std::array<const char*, 0> kBoostPolicies{};
constexpr uint32_t kBoostKhz = 0;
constexpr const char* kBoostWakeNode = "";
constexpr const char* kGpuFloorNode = "";
constexpr uint64_t kGpuFloorHz = 0;
constexpr uint64_t kGpuFloorRestHz = 0;
constexpr bool kUiRt = true;
constexpr bool kOutPace = true;
constexpr bool kRtGrant = true;
constexpr bool kWordResident = false;
constexpr bool kWordColor = false;
constexpr bool kWordNamed = false;
constexpr bool kMoveMaskResident = false;
constexpr bool kPressArriveHome = true;
constexpr bool kTilePrewarm = true;
constexpr bool kHasNav = false;
constexpr bool kQwerty = true;
constexpr bool kScaleRow = false;
constexpr bool kBackgroundRow = true;
constexpr bool kBootLogo = true;
constexpr bool kStyleUi = false;
constexpr bool kStyleListed = false;
constexpr bool kStyleTail = false;
constexpr ColorScheme kStyleScheme = ColorScheme::Teal;
constexpr bool kStyleDynamic = false;
constexpr bool kRescue = true;
constexpr bool kRescueMenu = true;
constexpr int kRescueKey = KEY_PLAYPAUSE;
constexpr LogCopy kLogCopy = LogCopy::Cardfw;
constexpr bool kHasWifi = true;
constexpr bool kRadioNoCoex = false;
constexpr bool kWifi24Only = true;
constexpr int kWifiHelperMs = 10000;
constexpr int kAicWifiHelperMs = 25000;
constexpr int kWebPeers = 2;
constexpr bool kSleep = true;
constexpr bool kIdleSleep = false;
constexpr bool kScreenOffIdle = false;
constexpr int64_t kRadioRestMs = 900000;
constexpr IdleNodes kIdleNodes{"", ""};
constexpr bool kLateStage = true;
constexpr bool kLdacSink = true;
constexpr unsigned kNumidMute = 0, kNumidPort = 0, kNumidFilter = 0;
constexpr bool kMixerStrict = true;
constexpr bool kMixerReadback = false;
constexpr bool kMuteByVolume = true;
constexpr VolumeLaw kVolumeLaw = VolumeLaw::Attenuation;
constexpr int kVolumeIndexDb2[] = {-255};
constexpr bool kVolumeCurve = true;
constexpr int kVolumeFloorDb2 = -132;
constexpr EqCost kEqCost{0.0074, 0.0317, {21.93, 28.62, 42.46, 60.83}, {2.6, 4.3, 7.4, 9.7, 10.6}, {3.6, 7, 7.9, 9.3, 10.1},
                          {3.97, 17.27, 20.71, 14.98, 13.13}, 60, 6.4, 60, 80};
constexpr WvCost kWvCost{-0.0014, 0.0047, {1.49, 7.85, 29.40}, 3.19, 58, 0.02};
constexpr uint32_t kApeExtraMax = 96000;
constexpr uint32_t kApeInsaneMax = 0;
constexpr uint32_t kRingBytes = 2097152;
constexpr bool kPcmCleared = true;
constexpr bool kUsbCleared = true;
constexpr bool kAdbdKick = false;
constexpr bool kUsbDac = true;
constexpr int kOutputPortPcm = 2;
constexpr int kOutputPortDop = 2;
constexpr int kOutputPortOff = -1;
constexpr int kOutputPortLine = -1;
constexpr int kOutputPortCoax = -1;
constexpr int kOutputPortUsb = 5;
constexpr int kUsbDacPort = -1;
constexpr unsigned kCoaxCard = 0, kCoaxDevice = 0;
constexpr bool kOutputRest = false;
constexpr int kOutputRestPort = 0;
constexpr bool kFilterStage = false;
constexpr double kFilterCost = 0;
constexpr bool kPcmNeedsJack = false;
constexpr int kRunAheadMs = 0;
constexpr int kJackDetectMs = 0;
constexpr bool kJackNeedsAwake = false;
constexpr bool kLpaSleep = false;
constexpr bool kLpaLong = false;
constexpr bool kLpaIdleWake = false;
constexpr bool kBtRidesSleep = false;
constexpr const char* kBtUart = "";
constexpr std::array<const char*, 0> kWakeIrqRtc{}, kWakeIrqBt{}, kWakeIrqKey{};
constexpr bool kSleepWithRoute = true;
constexpr bool kPlayWakes = false;
constexpr uint32_t kLpaBufferMs = 0, kLpaPeriodMs = 0, kLpaWakeMarginMs = 0, kLpaNoStepMs = 0;
constexpr uint32_t kLpaRingBytes = 0, kLpaPeriodBytes = 0, kLpaRingMinBytes = 0;
constexpr uint32_t kLpaShallowBytes = 0, kLpaStartBytes = 0;
constexpr bool kPcmDrainState = false;
constexpr bool kDop = true;
constexpr unsigned kDopMaxRate = 352800;
constexpr bool kStartPace = true;
constexpr int kStartEase = 2158;
constexpr bool kStartPostpone = true;
constexpr int kStartCostPct = 8;
constexpr uint32_t kHistFrames = 32768;
constexpr const char* kFilters[] = {"fast", "fast phase", "slow", "slow phase", "nos"};

constexpr int kBacklightMax = 101;
constexpr int kBacklightTop = 100;
constexpr const char* kPanelGamma = "";
constexpr const char* kLed = "/sys/class/leds";
constexpr LedKind kLedKind = LedKind::Pwm2;
constexpr const char* kLedRed = "red";
constexpr const char* kLedBlue = "blue";
constexpr bool kLedLampLevels = true;
constexpr int kLedPatterns = 0;
constexpr std::array<LedPwm, 67> kLedPwm{{
    {0, 0, false}, {0, 100, false}, {0, 100, false}, {100, 100, false},
    {100, 100, false}, {100, 0, false}, {0, 0, true}, {0, 0, false},
    {0, 100, false}, {0, 100, false}, {100, 100, false}, {0, 40, false},
    {0, 40, false}, {40, 40, false}, {40, 40, false}, {40, 0, false},
    {0, 0, true}, {0, 0, false}, {0, 40, false}, {0, 40, false},
    {40, 40, false}, {0, 10, false}, {0, 10, false}, {10, 10, false},
    {10, 10, false}, {10, 0, false}, {0, 0, true}, {0, 0, false},
    {0, 10, false}, {0, 10, false}, {10, 10, false}, {100, 100, false},
    {40, 40, false}, {10, 10, false}, {0, 16, false}, {0, 16, false},
    {16, 16, false}, {16, 16, false}, {16, 0, false}, {0, 0, true},
    {0, 0, false}, {0, 16, false}, {0, 16, false}, {16, 16, false},
    {0, 4, false}, {0, 4, false}, {4, 4, false}, {4, 4, false},
    {4, 0, false}, {0, 0, true}, {0, 0, false}, {0, 4, false},
    {0, 4, false}, {4, 4, false}, {0, 1, false}, {0, 1, false},
    {1, 1, false}, {1, 1, false}, {1, 0, false}, {0, 0, true},
    {0, 0, false}, {0, 1, false}, {0, 1, false}, {1, 1, false},
    {16, 16, false}, {4, 4, false}, {1, 1, false},
}};
constexpr std::array<std::array<uint8_t, 3>, 3> kLedLights{{{{0, 1, 2}}, {{1, 3, 4}}, {{2, 4, 5}}}};
constexpr std::array<LedLight, 6> kLedBlocks{{{0, 31}, {10, 32}, {20, 33}, {33, 64}, {43, 65}, {53, 66}}};
constexpr std::array<LedPick, 5> kLedPicks{{
    {"blue", "blue", 1}, {"red", "red", 5}, {"magenta", "magenta", 3}, {"redPulse", "red pulse", 6}, {"off", "off", 0},
}};
constexpr std::array<int8_t, 11> kLedDefaults{{0, 0, 2, 2, 2, 0, 0, 2, -1, -1, 3}};
constexpr const char* kBatterySupply = "/sys/class/power_supply/battery";
constexpr const char* kAcOnline = "/sys/class/power_supply/ac/online";
constexpr const char* kUsbOnline = "/sys/class/power_supply/usb/online";
constexpr int kDrainLowMv = 3500;
constexpr bool kExtNeedsCharging = false;
constexpr bool kBatteryGauge = true;
constexpr const char* kHeatFile = "/sys/class/power_supply/axp_battery/temp";
constexpr std::array<int, 1> kHeatVoid{650};
constexpr const char* kAxpReg = "/sys/class/axp/axp_reg";
constexpr int kKeyOffBoundMs = 18000;
constexpr const char* kAxpVoltage = "/sys/module/axp2101/parameters/charge_voltage_limit";
constexpr const char* kCellVoltage = "/sys/class/power_supply/battery/voltage_now";
constexpr const char* kChargeCurrent = "/sys/class/power_supply/usb/constant_charge_current_max";
constexpr Kernel kKernels[] = {{Gadget::Configfs, "/sys/kernel/config/usb_gadget/adb_demo",
                                "/sys/kernel/config/usb_gadget/adb_demo/functions/mass_storage.0/lun.0/file",
                                "/sys/kernel/config/usb_gadget/adb_demo/functions/mass_storage.0/inquiry_string",
                                "/sys/bus/platform/drivers/md_ingenic,mmc/md_ingenic,mmc.1/present",
                                "/sys/class/backlight/backlight_pwm0", 0, 0, "/sys/module/soc_fb/parameters/funeos",
                                ""}};
constexpr const char* kCardHost = "";
constexpr bool kAdbToggle = true;
constexpr const char* kAdbScript = "/etc/init.d/adb/S440adb";
constexpr bool kAdbAtStart = false;
constexpr bool kUacFeedback = true;
constexpr UacKind kUacKind = UacKind::Vendor;
constexpr const char* kUacFunction = "uac_sa.a";
constexpr bool kUsbBtOutput = true;
constexpr const char* kUsbRole = "/sys/devices/platform/tcs1421/tcs1421_cfg";
constexpr const char* kUsbComposite = "";
constexpr bool kUsbMaxPowerByMode = false;
constexpr bool kSdManaged = true;
constexpr MemBudget kMem{GateMode::Total, 27648, 0, false, 2796202, 1048576, 262144, 4, 0, 1048576, 262144, 0, 3937428,
                         791700, 0};
constexpr long kMemFloorKb = 2048;
constexpr MemPlay kMemPlay{22748, 2800};
constexpr ArtPin kArtPin{};
constexpr int kThumbPx[] = {232, 148, 299, 112, 25, 130};
constexpr bool kArtAhead = true;
constexpr long kAheadFloorKb = 9984;
constexpr long kAheadSwitchKb = 12800;
constexpr long kAheadMarginKb = 1024;
constexpr long kCmaKb = 0;
constexpr bool kReader = true;
constexpr long kReadArenaKb = 1536;
constexpr long kReadHelperKb = 4096;
constexpr long kReadRunsKb = 512;
constexpr bool kReadIdsFree = true;
constexpr bool kArtAskedFirst = false;
constexpr bool kArtPreload = false;
constexpr bool kSaverGroundCut = true;
constexpr bool kBackdropRows = true;
constexpr bool kMixBands = true;
constexpr bool kGround5 = true;
constexpr bool kFlatRuns = false;
constexpr bool kMoveGroundCut = false;
constexpr bool kGroundInked = false;
constexpr bool kFuseRows = true;
constexpr bool kKeyPressWords = false;
constexpr bool kHomeWordsRest = true;
constexpr bool kMoveHeadRow = false;
constexpr int kSaverPhases = 4;
constexpr int kSaverSlotLeadMs = 2000;
constexpr bool kSaverDropBehind = true;
constexpr bool kBtCleared = true;
constexpr bool kHybrid = false;
constexpr bool kVolumeRamp = true;
constexpr bool kVolumeWalk = false;
constexpr uint32_t kReceiverPeriod = 512;
constexpr uint32_t kReceiverPeriods = 4;
constexpr uint32_t kReceiverStart = 0;
constexpr uint32_t kPcmRateMin = 0;
constexpr uint32_t kPcmRateMax = 384000;
constexpr uint32_t kMixRateMax = 96000;
constexpr uint32_t kPcmRateGaps[] = {64000};
constexpr uint32_t kPcmRateList[] = {0};
constexpr const char* kInternalCardId = "hibysoundcard";
constexpr bool kCompanionCleared = true;
constexpr int kPhoneRingKb = 5120;
constexpr uint32_t kStreamPoolChunks = 80;
constexpr uint32_t kStreamMoovKb = 1024;
constexpr uint32_t kPhoneNextChunks = 16;
constexpr bool kPhoneWav = false;
constexpr bool kPhoneAdvert = false;
constexpr bool kExfatReadOnly = false;
constexpr bool kExfatTreePass = true;
constexpr bool kExfatUtf8Charset = false;
constexpr const char* kMount = "/usr/data/mnt/sd_0";
constexpr const char* kMountRoot = "";
constexpr const char* kVfatData = "codepage=936,iocharset=utf8,utf8,shortname=mixed,errors=remount-ro,noatime,gid=1010,fmask=0007,dmask=0007";
constexpr const char* kCardGroup = "nodelayed_meta,utf8,noatime,gid=1010,fmask=0007,dmask=0007";
constexpr const char* kCardMask = "noatime,gid=1010,fmask=0007,dmask=0007";
constexpr int kDataMode = 0640;
constexpr bool kUsbWeb = true;
constexpr bool kMtp = true;
constexpr int kMtpId = 1010;
constexpr int kMtpUsbBuffer = 0x10000;
constexpr const char* kUserArea = "";
constexpr int kWebId = 1061;
constexpr bool kWebNoNet = true;
constexpr const char* kWebRoot = "/usr/share/funeos";
constexpr int kDhcpId = 1062;
constexpr int kReadOpenId = 1063;
constexpr int kReadShelfId = 1065;
constexpr const char* kUnitIdFile = "/proc/jz/efuse/efuse_chip_id";
constexpr const char* kUsbWebModule = "";
constexpr char kMkfs[] = "/sbin/mkdosfs";
constexpr const char* kMkfsLabel = "FUNER1";
constexpr bool kMkfsExcl = false;
constexpr bool kMkfsAlign = true;
constexpr uint32_t kFatClusterCap = 32u << 20;
constexpr bool kFormatK = true;
constexpr bool kFormatTable = false;
constexpr bool kRecoveryCard = true;
constexpr char kMkfsExfat[] = "/usr/sbin/mkfs.exfat";
constexpr char kFsckExfat[] = "/usr/lib/funeos/fsck/fsck.exfat";
constexpr int kFsckId = 1064;
constexpr long kFsckMemKb = 12288;
constexpr UpdateKind kUpdateKind = UpdateKind::V1Ota;
#define FD_IMAGE_NOTICE 1
constexpr const char* kUpdateFile = "r1.upt";
constexpr const char* kUpdateOther = "update.upt";
constexpr const char* kRecoveryNames[] = {"r1.upt", "update.upt"};
constexpr bool kRecoveryCardRw = false;
constexpr const char* kUpdateProduct = "";
constexpr bool kPlayerPkg = true;
constexpr const char* kPlayerFile = "r1-player.fnpl";
constexpr bool kPlayerKeepData = false;
constexpr const char* kDeviceName = "fune r1";
constexpr const char* kUsbMaker = "fune";

}
