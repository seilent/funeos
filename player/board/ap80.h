#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <linux/input-event-codes.h>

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
constexpr Display kDisplay = Display::Fbdev;
constexpr int kOutputW = kScreenW, kOutputH = kScreenH;
constexpr bool kHosted = false;

constexpr const char* kInputTouch = "GT9XX";
constexpr const char* kInputKeys = "gpio-keys";
constexpr const char* kInputKeyDevs[] = {"gpio-keys"};
constexpr const char* kInputAdcKeys = "";
constexpr const char* kInputRing = "sa-ring-keys";
constexpr const char* kInputRemote = "earpods_adc";
constexpr const char* kJackSwitch = "/sys/class/switch/headset/state";
constexpr const char* kRemoteSw = "";
constexpr const char* kRemoteOurs = "";
constexpr const char* kInputPad = "";
constexpr uint16_t kPadBus = 0, kPadVendor = 0, kPadProduct = 0;
constexpr const char* kPadPhys = "";
constexpr const char* kPadLink = "";
constexpr JackKind kJackKind = JackKind::Switch;
constexpr const char* kJackExtcon = "";
constexpr const char* kJackWakeCount = "";
constexpr const char* kHoldSwitch = "";
constexpr bool kTouchAbsinfo = true;
constexpr int kTouchRawW = 360, kTouchRawH = 480;
constexpr int kKeyRingCw = KEY_LEFT, kKeyRingCcw = KEY_RIGHT;
constexpr int kKeyPrev = KEY_PREVIOUSSONG, kKeyPlay = KEY_POWER, kKeyNext = KEY_NEXTSONG;
constexpr int kKeyPower = KEY_PLAYPAUSE;
constexpr int kKeyVolUp = -1, kKeyVolDown = -1;
constexpr KeyMap kKeyMap = KeyMap::Nav;
constexpr bool kPrevNextVol = true;
constexpr bool kCwLouder = true;
constexpr int kAdcHoldMs = 400;

constexpr unsigned kPcmCard = 0, kPcmDevice = 0;
constexpr const char* kPcmName = "";
constexpr const char* kCtlLeft = "Left Playback Volume";
constexpr const char* kCtlRight = "Right Playback Volume";
constexpr const char* kCtlBalanceL = "";
constexpr const char* kCtlBalanceR = "";
constexpr const char* kCtlMute = "Hardware Mute";
constexpr const char* kCodecSzcParam = "";
constexpr int kCodecPcmMuteMs = 0, kCodecRampMuteMs = 0, kCodecDsdMuteMs = 0;
constexpr const char* kCtlPort = "Output Port Switch";
constexpr CodecTable kCodecTables[] = {{"", "", 0}};
constexpr const char* kCtlFilter = "Digital Filter";
constexpr const char* kCtlDop = "";
constexpr const char* kCtlDre = "";
constexpr const char* kCtlNos = "";
constexpr int kNosFilter = -1;
constexpr const char* kOpenCodecCtl = "";
constexpr bool kHasDre = false;
constexpr const char* kCtlFullScale = "";
constexpr bool kHasFullScale = false;
constexpr const char* kCtlRouteKept = "";
constexpr int kGainDefault = 3;
constexpr bool kPanNearMove = false;
constexpr bool kMipPan = false;
constexpr bool kWarpPrefetch = true;
constexpr BackendKind kBackend = BackendKind::Cpu;
constexpr bool kCpuBoost = false;
constexpr bool kBoostMovesOnly = false;
constexpr bool kUiRt = false;
constexpr bool kOutPace = false;
constexpr bool kWordResident = false;
constexpr bool kWordColor = false;
constexpr bool kWordNamed = false;
constexpr bool kMoveMaskResident = true;
constexpr bool kPressArrive = false;
static_assert(!kPressArrive || kMoveMaskResident, "the press paint writes content_ with its resident mask");
constexpr bool kTilePrewarm = false;
constexpr bool kHasNav = true;
constexpr bool kHasSize = false;
constexpr bool kKeptSheet = false;
constexpr bool kBootLogo = false;
constexpr bool kHasWifi = false;
constexpr int kWifiHelperMs = 10000;
constexpr bool kSleep = false;
constexpr bool kLateStage = false;
constexpr bool kLdacSink = false;
constexpr unsigned kNumidMute = 4, kNumidPort = 5, kNumidFilter = 3;
constexpr bool kMixerStrict = false;
constexpr bool kMixerReadback = true;
constexpr bool kMuteByVolume = false;
constexpr VolumeLaw kVolumeLaw = VolumeLaw::Attenuation;
constexpr int kVolumeIndexDb2[] = {-255};
constexpr bool kVolumeCurve = false;
constexpr int kVolumeFloorDb2 = 0;
constexpr EqCost kEqCost{0.0106, 0.0375, {23.62, 30.45, 44.46, 63.53}, {1.5, 2.6, 4.7, 8.3, 8.9}, {3.31, 5.84, 12.86, 27.49, 28.76},
                          11.4, 60};
constexpr bool kPcmCleared = true;
constexpr bool kUsbCleared = true;
constexpr bool kUsbDac = true;
constexpr int kOutputPortPcm = 2;
constexpr int kOutputPortDop = 2;
constexpr int kOutputPortOff = -1;
constexpr bool kPcmNeedsJack = false;
constexpr int kRunAheadMs = 0;
constexpr int kJackDetectMs = 0;
constexpr bool kLpaSleep = false;
constexpr bool kBtRidesSleep = false;
constexpr const char* kBtUart = "";
constexpr std::array<const char*, 0> kWakeIrqRtc{}, kWakeIrqBt{};
constexpr bool kSleepWithRoute = true;
constexpr uint32_t kLpaBufferMs = 0, kLpaPeriodMs = 0, kLpaWakeMarginMs = 0, kLpaNoStepMs = 0;
constexpr bool kDop = false;
constexpr unsigned kDopMaxRate = 0;
constexpr bool kStartPace = false;
constexpr int kStartCostPct = 8;
constexpr const char* kFilters[] = {"linear fast", "linear slow", "min fast",    "min slow",
                                    "apod fast",   "apod slow",   "hybrid fast", "brick wall"};

constexpr const char* kBacklight = "/sys/class/backlight/pwm-backlight.0";
constexpr int kBacklightMax = 255;
constexpr const char* kLed = "";
constexpr LedKind kLedKind = LedKind::Pattern;
constexpr const char* kLedRed = "";
constexpr const char* kLedBlue = "";
constexpr bool kLedLampLevels = false;
constexpr std::array<LedPwm, 0> kLedPwm{};
constexpr const char* kBatterySupply = "/sys/class/power_supply/battery";
constexpr const char* kAcOnline = "/sys/class/power_supply/ac/online";
constexpr const char* kUsbOnline = "/sys/class/power_supply/usb/online";
constexpr const char* kAxpReg = "";
constexpr const char* kAxpVoltage = "";
constexpr const char* kChargeCurrent = "";
constexpr int kChargeNormal = 0;
constexpr const char* kCardPresent = "/sys/bus/platform/drivers/jzmmc_v1.2/jzmmc_v1.2.0/present";
constexpr const char* kCardHost = "";
constexpr Gadget kGadget = Gadget::AndroidUsb;
constexpr const char* kGadgetPath = "/sys/class/android_usb/android0";
constexpr const char* kGadgetLun = "/sys/class/android_usb/android0/f_mass_storage/lun/file";
constexpr const char* kGadgetInquiry = "/sys/class/android_usb/android0/f_mass_storage/inquiry_string";
constexpr bool kAdbToggle = false;
constexpr const char* kAdbScript = "";
constexpr bool kUacFeedback = false;
constexpr bool kSdManaged = true;
constexpr MemBudget kMem{GateMode::Total, 24576, 0, false, 1572864, 1048576, 262144, 4, 0, 1048576, 262144, 0, 3614884,
                         469156, 0};
constexpr bool kArtAhead = false;
constexpr long kAheadFloorKb = 12288;
constexpr long kAheadSwitchKb = 5888;
constexpr long kAheadMarginKb = 1024;
constexpr bool kArtAskedFirst = false;
constexpr bool kArtPreload = false;
constexpr bool kSaverGroundCut = false;
constexpr bool kBackdropRows = false;
constexpr int kSaverPhases = 4;
constexpr bool kBtCleared = true;
constexpr uint32_t kReceiverPeriod = 512;
constexpr uint32_t kReceiverPeriods = 4;
constexpr uint32_t kPcmRateMin = 0;
constexpr uint32_t kPcmRateMax = 0;
constexpr const char* kInternalCardId = "ap80";
constexpr bool kCompanionCleared = true;
constexpr int kPhoneRingKb = 0;
constexpr bool kExfatReadOnly = false;
constexpr bool kExfatTreePass = false;
constexpr bool kExfatUtf8Charset = false;
constexpr const char* kMount = "/mnt/sd_0";
constexpr const char* kMountRoot = "";
constexpr const char* kVfatData = "codepage=936,iocharset=utf8,shortname=mixed,errors=remount-ro";
constexpr const char* kCardGroup = "";
constexpr const char* kCardMask = "";
constexpr bool kMtp = false;
constexpr int kMtpId = 0;
constexpr int kMtpUsbBuffer = 0x10000;
constexpr char kMkfs[] = "/bin/mkfs.fat";
constexpr const char* kMkfsLabel = "FUNEAP80";
constexpr bool kMkfsExcl = true;
constexpr UpdateKind kUpdateKind = UpdateKind::Ap80Iso;
constexpr const char* kUpdateFile = "update.upt";
constexpr const char* kUpdateOther = "ap80.upt";
constexpr const char* kRecoveryNames[] = {"ap80.upt", "update.upt"};
constexpr const char* kUpdateProduct = "name=ap80";
constexpr const char* kDeviceName = "fune ap80";
constexpr const char* kUsbMaker = "fune";

}
