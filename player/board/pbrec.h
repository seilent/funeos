#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <linux/input-event-codes.h>

#include "kinds.h"

namespace fd::board {

constexpr const char* kName = "pbrec";
constexpr uint8_t kSvcBoard = 0;

constexpr int kScreenW = 960;
constexpr int kScreenH = 720;
constexpr int kColumnW = 540;
constexpr int kBackdropW = kScreenW, kBackdropH = kScreenH;
constexpr int kFbBpp = 32;
constexpr int kFbRed = 16, kFbGreen = 8, kFbBlue = 0;
constexpr bool kFbRotated = false;
constexpr bool kFbFlip = false;
constexpr bool kFbTe = false;
constexpr Display kDisplay = Display::Drm;
constexpr int kOutputW = 960, kOutputH = 720;
constexpr bool kHosted = false;

constexpr const char* kInputTouch = "hyn_ts";
constexpr const char* kInputKeys = "";
constexpr const char* kInputKeyDevs[] = {"mtk-pmic-keys", "mtk-kpd"};
constexpr const char* kInputAdcKeys = "";
constexpr const char* kInputRing = "";
constexpr const char* kInputRemote = "";
constexpr const char* kJackSwitch = "";
constexpr const char* kRemoteSw = "";
constexpr const char* kRemoteOurs = "";
constexpr const char* kInputPad = "";
constexpr uint16_t kPadBus = 0x0019, kPadVendor = 0x4001, kPadProduct = 0x0428;
constexpr const char* kPadPhys = "ayaneo-gamepad/input0";
constexpr const char* kPadLink = "";
constexpr JackKind kJackKind = JackKind::None;
constexpr const char* kJackExtcon = "";
constexpr const char* kHoldSwitch = "";
constexpr bool kTouchAbsinfo = true;
constexpr int kTouchRawW = 960, kTouchRawH = 720;
constexpr int kKeyRingCw = -1, kKeyRingCcw = -1;
constexpr int kKeyPrev = -1, kKeyPlay = -1, kKeyNext = -1;
constexpr int kKeyPower = KEY_POWER;
constexpr int kKeyVolUp = KEY_VOLUMEUP, kKeyVolDown = KEY_VOLUMEDOWN;
constexpr KeyMap kKeyMap = KeyMap::Nav;
constexpr bool kPrevNextVol = false;
constexpr bool kCwLouder = false;
constexpr int kAdcHoldMs = 500;

constexpr const char* kPcmName = "";
constexpr const char* kCtlLeft = "";
constexpr const char* kCtlRight = "";
constexpr const char* kCtlBalanceL = "";
constexpr const char* kCtlBalanceR = "";
constexpr const char* kCtlMute = "";
constexpr const char* kCtlPort = "";
constexpr CodecTable kCodecTables[] = {{"", "", 0}};
constexpr const char* kCtlFilter = "";
constexpr const char* kCtlDop = "";
constexpr const char* kCtlDre = "";
constexpr const char* kCtlNos = "";
constexpr int kNosFilter = -1;
constexpr const char* kOpenCodecCtl = "";
constexpr bool kHasDre = false;
constexpr const char* kCtlFullScale = "";
constexpr bool kHasFullScale = false;
constexpr int kGainDefault = 3;
constexpr bool kPanNearMove = true;
constexpr bool kTiltNearMove = false;
constexpr bool kMipPan = true;
constexpr bool kCpuBoost = false;
constexpr bool kBoostMovesOnly = false;
constexpr bool kUiRt = false;
constexpr bool kWordResident = true;
constexpr bool kWordColor = true;
constexpr bool kWordNamed = true;
constexpr bool kMoveMaskResident = true;
constexpr bool kWarmRows = true;
constexpr int kRowWordSets = 2;
constexpr bool kTilePrewarm = false;
constexpr bool kHasNav = false;
constexpr bool kHasSize = true;
constexpr bool kKeptSheet = true;
constexpr bool kBootLogo = false;
constexpr bool kHasWifi = false;
constexpr int kWifiHelperMs = 20000;
constexpr bool kSleep = false;
constexpr bool kLateStage = false;
constexpr bool kLdacSink = false;
constexpr unsigned kNumidMute = 0, kNumidPort = 0, kNumidFilter = 0;
constexpr bool kMixerStrict = false;
constexpr bool kMixerReadback = false;
constexpr bool kMuteByVolume = false;
constexpr VolumeLaw kVolumeLaw = VolumeLaw::Attenuation;
constexpr int kVolumeIndexDb2[] = {-255};
constexpr bool kVolumeCurve = true;
constexpr int kVolumeFloorDb2 = -141;
constexpr EqCost kEqCost{0.0096, 0.0317, {21.93, 28.62, 42.46, 60.83}, {2.6, 4.3, 7.4, 9.7, 10.6}, {2.76, 4.82, 10.00, 15.69, 19.96},
                          10.4, 60};
constexpr bool kPcmCleared = true;
constexpr bool kUsbCleared = false;
constexpr bool kUsbDac = false;
constexpr int kOutputPortPcm = 1;
constexpr int kOutputPortDop = 1;
constexpr int kOutputPortOff = 0;
constexpr bool kPcmNeedsJack = false;
constexpr int kRunAheadMs = 0;
constexpr int kJackDetectMs = 0;
constexpr bool kLpaSleep = false;
constexpr bool kBtRidesSleep = false;
constexpr const char* kBtUart = "";
constexpr std::array<const char*, 0> kWakeIrqRtc{};
constexpr std::array<const char*, 0> kWakeIrqBt{};
constexpr bool kSleepWithRoute = false;
constexpr uint32_t kLpaBufferMs = 20000, kLpaPeriodMs = 23, kLpaWakeMarginMs = 4000, kLpaNoStepMs = 2000;
constexpr bool kDop = false;
constexpr unsigned kDopMaxRate = 0;
constexpr bool kStartPace = false;
constexpr int kStartCostPct = 8;
constexpr const char* kFilters[] = {"fast", "fast phase", "slow", "slow phase"};

constexpr const char* kBacklight = "/sys/class/leds/lcd-backlight/brightness";
constexpr int kBacklightMax = 255;
constexpr const char* kLed = "";
constexpr LedKind kLedKind = LedKind::Pattern;
constexpr const char* kLedRed = "";
constexpr const char* kLedBlue = "";
constexpr bool kLedLampLevels = false;
constexpr std::array<LedPwm, 0> kLedPwm{};
constexpr const char* kBatterySupply = "/sys/class/power_supply/battery";
constexpr const char* kAcOnline = "";
constexpr const char* kUsbOnline = "/sys/class/power_supply/mtk-master-charger/online";
constexpr const char* kSetupDisk = "";
constexpr const char* kAxpReg = "";
constexpr const char* kAxpVoltage = "";
constexpr const char* kChargeCurrent = "";
constexpr int kChargeNormal = 0;
constexpr const char* kCardPresent = "";
constexpr const char* kCardHost = "";
constexpr Gadget kGadget = Gadget::Configfs;
constexpr const char* kGadgetPath = "";
constexpr const char* kGadgetLun = "";
constexpr const char* kGadgetInquiry = "";
constexpr bool kUacFeedback = false;
constexpr bool kSdManaged = false;
constexpr MemBudget kMem{GateMode::Total, 268288, 96256, true, 67108864, 9437184, 2359296, 32, 4194304, 1048576, 262144,
                         0, 3937428, 791700, 3008636};
constexpr bool kArtAhead = false;
constexpr long kAheadFloorKb = 9728;
constexpr long kAheadSwitchKb = 5888;
constexpr long kAheadMarginKb = 1024;
constexpr bool kArtAskedFirst = true;
constexpr bool kArtPreload = true;
constexpr bool kSaverGroundCut = false;
constexpr bool kBtCleared = true;
constexpr uint32_t kReceiverPeriod = 512;
constexpr uint32_t kReceiverPeriods = 4;
constexpr uint32_t kPcmRateMin = 0;
constexpr uint32_t kPcmRateMax = 0;
constexpr const char* kInternalCardId = "";
constexpr bool kCompanionCleared = false;
constexpr int kPhoneRingKb = 0;
constexpr bool kExfatReadOnly = false;
constexpr const char* kMount = "/var/lib/blockie/data/music";
constexpr const char* kMountRoot = "/var/lib/blockie/data";
constexpr const char* kVfatData = "";
constexpr const char* kCardGroup = "";
constexpr const char* kCardMask = "";
constexpr bool kMtp = false;
constexpr int kMtpId = 1010;
constexpr int kMtpUsbBuffer = 0x4000;
constexpr int kGlId = 1030;
constexpr char kMkfs[] = "/sbin/mkdosfs";
constexpr const char* kMkfsLabel = "FUNEPB";
constexpr bool kMkfsExcl = false;
constexpr UpdateKind kUpdateKind = UpdateKind::None;
constexpr const char* kUpdateFile = "";
constexpr const char* kUpdateOther = "";
constexpr const char* kRecoveryNames[] = {""};
constexpr const char* kUpdateProduct = "";
constexpr const char* kDeviceName = "fune pb";
constexpr const char* kRecBusybox = "/blockie/recovery/bin/busybox";
constexpr const char* kUsbMaker = "fune";

}
