#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <linux/input-event-codes.h>
#include <string>
#include <unistd.h>

#include "kinds.h"

namespace fd::board {

constexpr const char* kName = "ap80";
constexpr uint8_t kSvcBoard = 0;

constexpr int kScreenW = 360;
constexpr int kScreenH = 480;
constexpr int kBackdropW = kScreenW, kBackdropH = kScreenH;
constexpr int kFbBpp = 32;
constexpr int kFbRed = 16, kFbGreen = 8, kFbBlue = 0;
constexpr bool kFbRotated = true;
constexpr bool kFbFlip = false;
constexpr bool kFbTe = true;
constexpr uint32_t kFrameBudgetUs = 16240;
constexpr bool kPanelCopyFills = true;
constexpr Display kDisplay = Display::Fbdev;
constexpr int kOutputW = kScreenW, kOutputH = kScreenH;
constexpr bool kHosted = false;
constexpr const char* kMusicHint = "copy music to the card over usb";
constexpr bool kGetrandom = true;
constexpr bool kExecveat = true;

constexpr const char* kInputTouch[] = {"GT9XX", nullptr};
constexpr const char* kInputKeys = "gpio-keys";
constexpr const char* kInputKeyDevs[] = {"gpio-keys"};
constexpr const char* kInputAdcKeys = "";
constexpr const char* kInputRing = "sa-ring-keys";
constexpr const char* kInputRemote = "";
constexpr const char* kJackSwitch = "/sys/class/switch/headset/state";
constexpr const char* kRemoteSw = "/sys/devices/platform/earpods_adc.0/earpods_adc/earpods_adc_sw";
constexpr const char* kInputPad = "";
constexpr uint16_t kPadBus = 0, kPadVendor = 0, kPadProduct = 0;
constexpr const char* kPadPhys = "";
constexpr const char* kPadLink = "";
constexpr JackKind kJackKind = JackKind::Switch;
constexpr const char* kJackExtcon = "";
constexpr const char* kJackWakeCount = "";
constexpr const char* kHoldSwitch = "";
constexpr int kHoldKey = -1;
constexpr int kTouchRawW = 360, kTouchRawH = 480;
constexpr const char* kTouchBlankFb = "";
constexpr int kKeyRingCw = KEY_LEFT, kKeyRingCcw = KEY_RIGHT;
constexpr int kRingPairMs = 150;
constexpr int kKeyPrev = KEY_PREVIOUSSONG, kKeyPlay = KEY_PLAYPAUSE, kKeyNext = KEY_NEXTSONG;
constexpr int kKeyPower = KEY_POWER;
constexpr int kKeyVolUp = -1, kKeyVolDown = -1;
constexpr KeyMap kKeyMap = KeyMap::Icons;
constexpr bool kNextKeyAbove = false;
constexpr std::array<KeySpan, 0> kKeySpans{};
constexpr std::array<Span, 0> kKnobSpan{};
constexpr bool kPrevNextVol = false;
constexpr bool kCwLouder = true;
constexpr int kAdcHoldMs = 400;

constexpr unsigned kPcmCard = 0, kPcmDevice = 0;
constexpr const char* kPcmName = "";
constexpr const char* kCtlLeft = "Left Playback Volume";
constexpr const char* kCtlRight = "Right Playback Volume";
constexpr const char* kCtlBalanceL = "";
constexpr const char* kCtlBalanceR = "";
constexpr bool kBalanceSamples = false;
constexpr const char* kCtlMute = "Hardware Mute";
constexpr const char* kCodecSys = "";
constexpr const char* kCodecPower = "";
constexpr const char* kCodecGain = "";
constexpr const char* kCodecHardMute = "";
constexpr const char* kCodecLoader = "";
constexpr const char* kCodecSzcParam = "";
constexpr int kCodecPcmMuteMs = 0, kCodecRampMuteMs = 0, kCodecDsdMuteMs = 0;
constexpr bool kPrepareAtWrite = false;
constexpr const char* kCtlPort = "Output Port Switch";
constexpr const char* kCodecKernel = "";
constexpr CodecTable kCodecTables[] = {{"", "", 0}};
constexpr const char* kCtlFilter = "Digital Filter";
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
constexpr bool kWarpRowWalk = true;
constexpr bool kMvSmooth = false;
constexpr bool kMvGpu = false;
constexpr int kMvMixRows = 64;
constexpr int kMvGroundMax = kScreenH;
constexpr int kNpStartMs = 120;
constexpr int kFlingTailPx = 0;
constexpr int kTouchReportMs = 0;
constexpr BackendKind kBackend = BackendKind::Cpu;
constexpr bool kRowsOut = false;
constexpr bool kGlyphsAhead = false;
constexpr bool kFontCopyLock = false;
constexpr bool kFontDataCopy = true;
constexpr size_t kRasterRange = 360448;
constexpr size_t kRasterTouch = 126976;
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
constexpr bool kUiRt = false;
constexpr bool kOutPace = false;
constexpr bool kRtGrant = false;
constexpr bool kWordResident = false;
constexpr bool kWordColor = false;
constexpr bool kWordNamed = false;
constexpr bool kMoveMaskResident = true;
constexpr bool kPressArriveHome = true;
constexpr bool kTilePrewarm = false;
constexpr bool kHasNav = false;
constexpr bool kQwerty = false;
constexpr bool kScaleRow = true;
constexpr bool kBackgroundRow = true;
constexpr bool kBootLogo = false;
constexpr bool kBootLogoOwn = true;
constexpr bool kStyleUi = false;
constexpr bool kStyleListed = false;
constexpr bool kStyleTail = false;
constexpr ColorScheme kStyleScheme = ColorScheme::Teal;
constexpr bool kStyleDynamic = false;
constexpr bool kRescue = false;
constexpr bool kRescueMenu = true;
constexpr int kRescueKey = KEY_PLAYPAUSE;
constexpr const char* kRescueKeyDev = "gpio-keys";
constexpr LogCopy kLogCopy = LogCopy::Datafw;
constexpr bool kHasWifi = false;
constexpr bool kRadioNoCoex = false;
constexpr bool kWifi24Only = false;
constexpr int kWifiHelperMs = 10000;
constexpr int kAicWifiHelperMs = kWifiHelperMs;
constexpr int kWebPeers = 1;
constexpr bool kSleep = true;
constexpr bool kIdleSleep = false;
constexpr bool kScreenOffIdle = false;
constexpr int64_t kRadioRestMs = 900000;
constexpr IdleNodes kIdleNodes{"", ""};
constexpr bool kLateStage = false;
constexpr bool kLdacSink = true;
constexpr unsigned kNumidMute = 0, kNumidPort = 0, kNumidFilter = 0;
constexpr bool kMixerStrict = false;
constexpr bool kMixerReadback = true;
constexpr bool kMuteByVolume = false;
constexpr VolumeLaw kVolumeLaw = VolumeLaw::Attenuation;
constexpr int kVolumeIndexDb2[] = {-255};
constexpr bool kVolumeCurve = false;
constexpr int kVolumeFloorDb2 = 0;
constexpr EqCost kEqCost{0.0106, 0.0375, {23.62, 30.45, 44.46, 63.53}, {1.5, 2.6, 4.7, 8.3, 8.9}, {4.5, 7.9, 9.4, 11.5, 12.3},
                          {11.4, 11.4, 11.4, 11.4, 11.4}, 60};
constexpr WvCost kWvCost{-0.0017, 0.0056, {1.76, 9.29, 34.78}, 3.77, 58, 0.02366};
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
constexpr int kOutputPortLine = 1;
constexpr int kOutputPortCoax = -1;
constexpr int kOutputPortUsb = 5;
constexpr int kUsbDacPort = 5;
constexpr unsigned kCoaxCard = 0, kCoaxDevice = 0;
constexpr bool kOutputRest = false;
constexpr int kOutputRestPort = -1;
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
constexpr uint32_t kLpaBufferMs = 0, kLpaPeriodMs = 0, kLpaWakeMarginMs = 0, kLpaNoStepMs = 0;
constexpr uint32_t kLpaRingBytes = 0, kLpaPeriodBytes = 0, kLpaRingMinBytes = 0;
constexpr uint32_t kLpaShallowBytes = 0, kLpaStartBytes = 0;
constexpr bool kPcmDrainState = false;
constexpr bool kDop = false;
constexpr unsigned kDopMaxRate = 0;
constexpr bool kStartPace = true;
constexpr int kStartEase = 0;
constexpr bool kStartPostpone = true;
constexpr int kStartCostPct = 8;
constexpr uint32_t kHistFrames = 32768;
constexpr const char* kFilters[] = {"linear fast", "linear slow", "min fast",    "min slow",
                                    "apod fast",   "apod slow",   "hybrid fast", "brick wall"};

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
constexpr const char* kBatterySupply = "/sys/class/power_supply/battery";
constexpr const char* kAcOnline = "/sys/class/power_supply/ac/online";
constexpr const char* kUsbOnline = "/sys/class/power_supply/usb/online";
constexpr int kDrainLowMv = 3500;
constexpr bool kExtNeedsCharging = false;
constexpr bool kBatteryGauge = true;
constexpr const char* kAxpReg = "";
constexpr int kKeyOffBoundMs = 10000;
constexpr const char* kAxpVoltage = "";
constexpr const char* kCellVoltage = "/sys/class/power_supply/battery/voltage_now";
constexpr const char* kChargeCurrent = "/sys/class/power_supply/axp_battery/chgmillicur";
constexpr const char* kAxp192Reg = "/sys/class/axppower/axpreg";
constexpr const char* kChargeCare = kAxp192Reg;
constexpr const char* kChargeCareOn = "4.10";
constexpr const char* kChargeCareOff = "4.20";
constexpr const char* kChargeCareStock = "4.20";
constexpr const char* kChargerStatus = "/sys/class/axppower/axpregs";
constexpr const char* kChargeLimitPref = "4100";
constexpr const char* kChargeLimitWord = "4.10 v";
constexpr int kChargeFastMa = 780, kChargeSlowMa = 450, kChargeUnit = 1;
constexpr Kernel kKernels[] = {{Gadget::AndroidUsb, "/sys/class/android_usb/android0",
                                "/sys/class/android_usb/android0/f_mass_storage/lun/file",
                                "/sys/class/android_usb/android0/f_mass_storage/inquiry_string",
                                "/sys/bus/platform/drivers/jzmmc_v1.2/jzmmc_v1.2.0/present",
                                "/sys/class/backlight/pwm-backlight.0", 0x80044620, 0x80044630, "", "lcdc-1"},
                               {Gadget::Configfs, "/sys/kernel/config/usb_gadget/funeos",
                                "/sys/kernel/config/usb_gadget/funeos/functions/mass_storage.0/lun.0/file",
                                "/sys/kernel/config/usb_gadget/funeos/functions/mass_storage.0/inquiry_string",
                                "/sys/bus/platform/drivers/ingenic,mmc/13450000.msc/present",
                                "/sys/class/backlight/pwm-backlight.0", 0x80044620, 0x80044630,
                                "/sys/module/ap80fb/parameters/funeos", "lcdc-1"}};

inline const Kernel& kernel()
{
    static const bool k44 = [] {
#ifndef FD_ALSA
        return true;
#elif FD_DEVCTL
        const char* r = std::getenv("FUNEOS_SYS_ROOT");
        return ::access((std::string(r ? r : "") + kKernels[1].card_present).c_str(), F_OK) == 0;
#else
        return ::access(kKernels[1].card_present, F_OK) == 0;
#endif
    }();
    return kKernels[k44 ? 1 : 0];
}

inline bool on_configfs() { return kernel().gadget == Gadget::Configfs; }
inline bool uac_feedback() { return on_configfs(); }
inline bool inline_remote() { return *kInputRemote && on_configfs(); }

constexpr const char* kCardHost = "";
constexpr bool kCardNodesMdev = true;
constexpr bool kAdbToggle = true;
constexpr const char* kAdbScript = "/usr/libexec/funeos-adb";
constexpr bool kAdbAtStart = false;
constexpr bool kUacFeedback = false;
constexpr UacKind kUacKind = UacKind::Vendor;
constexpr const char* kUacFunction = "uac_sa.a";
constexpr bool kUsbBtOutput = true;
inline bool usb_bt_output() { return kUsbBtOutput && on_configfs(); }
constexpr const char* kUsbRole = "";
constexpr const char* kUsbComposite = "";
constexpr bool kUsbMaxPowerByMode = false;
constexpr bool kSdManaged = true;
constexpr MemBudget kMem{GateMode::Total, 40960, 0, false, 1572864, 1048576, 262144, 4, 0, 1048576, 262144, 0, 3622252,
                         476524, 0};
constexpr long kMemFloorKb = 3072;
constexpr MemPlay kMemPlay{13704, 2800};
constexpr ArtPin kArtPin{4346512, 1200784};
constexpr int kThumbPx[] = {174, 111, 150, 84, 19, 98, 114};
constexpr bool kArtAhead = true;
constexpr long kAheadFloorKb = 12288;
constexpr long kAheadSwitchKb = 5888;
constexpr long kAheadMarginKb = 1024;
constexpr long kCmaKb = 0;
constexpr bool kReader = true;
constexpr long kReadArenaKb = 1536;
constexpr long kReadHelperKb = 4096;
constexpr long kReadRunsKb = 512;
constexpr bool kReadIdsFree = true;
constexpr bool kArtAskedFirst = false;
constexpr bool kArtPreload = false;
constexpr bool kSaverGroundCut = false;
constexpr bool kBackdropRows = true;
constexpr bool kMixBands = true;
constexpr bool kGround5 = false;
constexpr bool kFlatRuns = true;
constexpr bool kMoveGroundCut = true;
constexpr bool kGroundInked = true;
constexpr bool kFuseRows = false;
constexpr bool kKeyPressWords = true;
constexpr bool kHomeWordsRest = true;
constexpr bool kMoveHeadRow = true;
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
constexpr uint32_t kPcmRateMin = 0;
constexpr uint32_t kPcmRateMax = 384000;
constexpr uint32_t kMixRateMax = 192000;
constexpr uint32_t kPcmRateGaps[] = {0};
constexpr uint32_t kPcmRateList[] = {0};
constexpr const char* kInternalCardId = "ap80";
constexpr bool kCompanionCleared = true;
constexpr int kPhoneRingKb = 0;
constexpr uint32_t kStreamPoolChunks = 80;
constexpr uint32_t kStreamMoovKb = 2048;
constexpr uint32_t kPhoneNextChunks = 16;
constexpr bool kPhoneWav = false;
constexpr bool kPhoneAdvert = false;
constexpr bool kExfatReadOnly = false;
constexpr bool kExfatTreePass = true;
constexpr bool kExfatUtf8Charset = false;
constexpr const char* kMount = "/mnt/sd_0";
constexpr const char* kMountRoot = "";
constexpr const char* kVfatData = "codepage=936,iocharset=utf8,utf8,shortname=mixed,errors=remount-ro,noatime,gid=1010,fmask=0007,dmask=0007";
constexpr const char* kCardGroup = "nodelayed_meta,utf8,noatime,gid=1010,fmask=0007,dmask=0007";
constexpr const char* kCardMask = "noatime,gid=1010,fmask=0007,dmask=0007";
constexpr int kDataMode = 0640;
constexpr bool kUsbWeb = true;
constexpr bool kMtp = true;
constexpr int kMtpId = 1010;
constexpr int kMtpUsbBuffer = 0x4000;
constexpr const char* kUserArea = "";
inline bool usb_web() { return kUsbWeb && on_configfs(); }
inline bool mtp() { return kMtp && on_configfs(); }
constexpr int kWebId = 1061;
constexpr bool kWebNoNet = true;
constexpr const char* kWebRoot = "/usr/share/funeos";
constexpr int kDhcpId = 1062;
constexpr int kReadOpenId = 1063;
constexpr int kReadShelfId = 1065;
constexpr const char* kUnitIdFile = "/data/funeos/bt/machine-id";
constexpr const char* kUsbWebModule = "";
constexpr char kMkfs[] = "/sbin/mkdosfs";
constexpr const char* kMkfsLabel = "FUNEAP80";
constexpr bool kMkfsExcl = false;
constexpr bool kMkfsAlign = true;
constexpr uint32_t kFatClusterCap = 32u << 20;
constexpr bool kFormatK = false;
constexpr bool kFormatTable = true;
constexpr bool kRecoveryCard = false;
constexpr char kMkfsExfat[] = "/usr/sbin/mkfs.exfat";
constexpr char kFsckExfat[] = "/usr/lib/funeos/fsck/fsck.exfat";
constexpr int kFsckId = 1064;
constexpr long kFsckMemKb = 15360;
constexpr UpdateKind kUpdateKind = UpdateKind::Ap80Iso;
#define FD_IMAGE_NOTICE 1
constexpr const char* kUpdateFile = "ap80.upt";
constexpr const char* kSignFile = "ap80.upt";
constexpr const char* kUpdateOther = "update.upt";
constexpr const char* kRecoveryNames[] = {"ap80.upt", "update.upt"};
constexpr bool kRecoveryCardRw = true;
constexpr const char* kUpdateProduct = "name=ap80";
constexpr bool kPlayerPkg = true;
constexpr const char* kPlayerFile = "ap80-player.fnpl";
constexpr bool kPlayerKeepData = false;
constexpr const char* kDeviceName = "fune ap80";
constexpr const char* kUsbMaker = "fune";

}
