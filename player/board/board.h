#pragma once

#ifdef FD_BOARD_HEADER
#include FD_BOARD_HEADER
#elif defined(FD_BOARD_R1)
#include "r1.h"
#define FD_PIX16 1
#define FD_READER 1
#elif defined(FD_BOARD_V1)
#include "v1.h"
#define FD_PIX16 1
#define FD_READER 1
#elif defined(FD_BOARD_A105)
#include "a105.h"
#define FD_SONYFX 1
#define FD_PREFETCH 1
#define FD_DRM 1
#define FD_GL 1
#define FD_READER 1
#elif defined(FD_BOARD_PB)
#include "pb.h"
#define FD_DRM 1
#elif defined(FD_BOARD_PBREC)
#include "pbrec.h"
#define FD_DRM 1
#elif defined(FD_BOARD_DX160)
#include "dx160.h"
#define FD_DRM 1
#define FD_READER 1
#ifndef FD_RESCUE
#define FD_GL 1
#endif
#elif defined(FD_BOARD_R4)
#include "r4.h"
#define FD_DRM 1
#elif defined(FD_BOARD_M500)
#include "m500.h"
#define FD_DRM 1
#define FD_READER 1
#ifndef FD_RESCUE
#define FD_GL 1
#endif
#elif defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)
#include "a30.h"
#define FD_READER 1
#define FD_SONYFX 1
#ifndef FD_RESCUE
#define FD_GL 1
#endif
#else
#include "ap80.h"
#define FD_FB_ROTATED 1
#define FD_READER 1
#define FD_WEB 1
#endif
#ifndef FD_WEB
#define FD_WEB FD_NET
#endif

static_assert(fd::board::kMem.glyphs_scaled <= fd::board::kMem.glyphs, "scaled glyphs fit the glyph cap");
static_assert(fd::board::kMem.read_chunk <= fd::board::kMem.read_ahead, "a read chunk fits the read ahead ring");
static_assert(fd::board::kMem.gate != fd::board::GateMode::Net ||
                  (fd::board::kMem.ledger && fd::board::kMem.gate_net_kb > 0),
              "a net gate needs the ledger and a net value");
static_assert(!fd::board::kMem.ledger || fd::board::kMem.ram_kb > 0, "a ledger board names its ram");

#ifndef FD_BOARD_HEADER
static_assert(fd::board::kMemFloorKb >= 0 && fd::board::kMemFloorKb < fd::board::kAheadFloorKb,
              "covers and ahead reads stop before the player gives memory back or ends");
namespace fd::board {
constexpr bool kSwapKeys = kKeyPrev >= 0 && kKeyNext >= 0 && kKeyMap == KeyMap::Icons;
constexpr bool kFourthKey = kKeyPrev < 0 && kKeyPlay >= 0 && kKeyNext >= 0 && kKeyMap == KeyMap::Icons;
constexpr bool kRoomByFree = kMemFloorKb > 0 && kMem.gate_total_kb >= 40960;
namespace dflt {
constexpr bool kMemfd = true;
constexpr int kGlUpSpans = 0;
constexpr bool kGlReadOut = false;
constexpr const char* kGlBufDir = "";
constexpr int kGlOwnAhead = 0;
constexpr bool kGlPageOver = false;
constexpr size_t kTilesLow = 0;
constexpr long kTilesFreeKb = 0;
constexpr uint32_t kImageInstallSeq = 0;
constexpr bool kArmProven = false;
constexpr bool kMenuProven = false;
constexpr bool kImageCardOnly = false;
constexpr bool kChargeSpeedHidden = false;
constexpr int kFrameOps = 96;
constexpr uint32_t kInkColsUs = 2000;
constexpr long kGlBufKb = 0;
constexpr int kGpuBookBufs = 0;
constexpr SetupForm kSetupForm = SetupForm::None;
constexpr bool kReader = false;
constexpr bool kBootLogoOwn = false;
constexpr long kReadArenaKb = 0;
constexpr long kReadRunsKb = 0;
constexpr const Kernel& kernel() { return kKernels[0]; }
constexpr bool uac_feedback() { return kUacFeedback; }
constexpr bool usb_bt_output() { return kUsbBtOutput; }
constexpr bool usb_web() { return kUsbWeb; }
constexpr bool mtp() { return kMtp; }
constexpr bool inline_remote() { return *kInputRemote; }
constexpr const char* kBlockDir = "/dev";
constexpr bool kCardNodesMdev = false;
constexpr std::array<const char*, 1> kRecNames{""};
constexpr const char* kNvpSet = "";
constexpr NvpSet kNvpSets[] = {{"", 0, ""}};
constexpr const char* kFsckExfat = "";
constexpr int kFsckId = 0;
constexpr long kFsckMemKb = 0;
constexpr int kFxId = 0;
constexpr double kFxShare = 0;
constexpr double kFxDcShare = 0;
constexpr double kFxVinylShare = 0;
constexpr const char* kFxRoot = "";
constexpr const char* kFxLib = "";
constexpr const char* kFxSha = "";
constexpr const char* kFxBuild = "";
constexpr const char* kFxTables = "";
constexpr const char* kFxVinyl = "";
constexpr bool kMsgDrm = false;
constexpr const char* kHoldSwDev = "";
constexpr const char* kRescueKeyDev = kInputAdcKeys;
constexpr bool kRescueMenu = false;
constexpr const char* kChargeCare = "";
constexpr const char* kChargeCareOn = "";
constexpr const char* kChargeCareOff = "";
constexpr const char* kChargeCareStock = "";
constexpr const char* kChargerStatus = "";
constexpr const char* kChargeStop = "";
constexpr int kChargeStopMv = 0, kChargeStartMv = 0;
constexpr const char* kChargeRegs = "";
constexpr const char* kChargeNow = "";
constexpr int kDrainLowMv = 0, kDrainOffMv = 0;
constexpr const char* kHeatFile = "";
constexpr std::array<int, 0> kHeatVoid{};
constexpr std::array<std::array<int, 2>, 0> kHeatScale{};
constexpr const char* kUsbVerdict = "";
constexpr const char* kUsbConnect = "";
constexpr bool kLineNeedsJack = false;
constexpr const char* kJackPin = "";
constexpr const char* kJackAdc = "";
constexpr int kJackAdcIn = 0;
constexpr const char* kCoaxCardId = "";
constexpr uint32_t kCoaxRateMin = 0;
constexpr const char* kBridgeNode = "";
constexpr const char* kBridgeOn = "";
constexpr const char* kBridgeOff = "";
constexpr const char* kAxp192Reg = "";
constexpr int kRechargeMv = 0, kRechargeCareMv = 0;
constexpr bool kBoostDriftFree = false;
constexpr unsigned kBoostSteadyPct = 0;
constexpr uint32_t kDriftKhz = 0;
constexpr uint32_t kBoostDriftKhz = 0;
constexpr uint32_t kBoostRestKhz = 0;
constexpr const char* kBoostPlaceNode = "";
constexpr uint64_t kGpuDriftHz = 0;
constexpr const char* kDarkMemNode = "";
constexpr uint64_t kDarkMemHz = 0;
constexpr int kDarkRestMs = 0;
constexpr unsigned kDarkLoadPct = 0;
constexpr const char* kChargeLimitPref = "4200";
constexpr const char* kChargeLimitWord = "4.20 v";
constexpr int kChargeFastMa = 500, kChargeSlowMa = 300, kChargeUnit = 1;
constexpr int kChargeTopMa = 2000;
constexpr bool kChargeBack = false;
constexpr const char* kFbNode = "/dev/fb0";
constexpr int kHoldSwCode = -1;
constexpr int kHoldSwOn = 1;
constexpr bool kDrmDisableFirst = false;
constexpr bool kDrmKeepPicture = false;
constexpr bool kFlipStampNow = false;
constexpr int kVblankOffMs = 0;
constexpr const char* kEmmcDisk = "";
constexpr const char* kCardDisk = "";
constexpr bool kAudioAgm = false;
constexpr bool kSleepAuto = false;
constexpr bool kPlayWakes = true;
constexpr bool kNextWakes = true;
constexpr bool kSleepParksWifi = false;
constexpr const char* kSpmWake = "";
constexpr const char* kSpmLines = "";
constexpr const char* kSpmTimer = "";
constexpr const char* kWakeKeyDev = "";
constexpr uint32_t kWakeKeyLine = 0;
constexpr const char* kUsbRoleRead = "";
constexpr bool kGadgetLinkBound = true;
constexpr const char* kUsbRoleSet = "";
constexpr const char* kFilterFile = "";
constexpr const char* kDacRateFile = "";
constexpr const char* kJackSwitch2 = "";
constexpr int kOutputPortPcm2 = -1;
constexpr int kPortLevelMs = 0;
constexpr const char* kCtlHalfL = "";
constexpr const char* kCtlHalfR = "";
constexpr LevelLayout kCodecLevels{0, 0, 0, 0, 0};
constexpr int kBtAskMs = 25000;
constexpr std::array<const char*, 0> kFilterWords{};
constexpr std::array<const char*, 0> kLedRegs{};
}
using namespace dflt;
constexpr bool kChargeLimit = *kAxpReg || *board::kChargeCare || *board::kChargeStop || *board::kChargeRegs;
constexpr bool kDacBridge = kUacKind == UacKind::Bridge;
constexpr bool kChargeSpeedRow = (*kChargeCurrent || *board::kChargeRegs) && !board::kChargeSpeedHidden;
constexpr bool kFilterRow = *kCtlFilter || kNumidFilter > 0 || kFilterStage || *board::kFilterFile;
constexpr bool kUsbHost = board::kOutputPortUsb >= 0 && (*board::kUsbRole || *board::kUsbRoleSet);
constexpr bool kHasHold = *kHoldSwitch || kHoldKey >= 0 || board::kHoldSwCode >= 0;
constexpr bool kRecoveryMenu =
    board::kRescueMenu || kUpdateKind == UpdateKind::InitUpt || kUpdateKind == UpdateKind::RkRec;
constexpr bool kImageNotice = *kUpdateFile != '\0';
constexpr bool no_image_install(UpdateKind k) { return k == UpdateKind::None || board::kImageCardOnly; }
constexpr bool image_intake(UpdateKind k, bool writer) { return !no_image_install(k) && (!card_stage(k) || writer); }
static_assert(!board::kImageCardOnly || card_image(kUpdateKind),
              "a board that takes firmware from the card alone installs it from the card");
static_assert(!*board::kFilterFile || board::kFilterWords.size() == sizeof kFilters / sizeof *kFilters,
              "a filter file has a word for each filter");
static_assert(kExecveat || !board::kMemfd, "a kernel with no execveat is not counted on for a sealed memfd");
}

#ifdef FD_IMAGE_NOTICE
static_assert(fd::board::kImageNotice, "FD_IMAGE_NOTICE goes with an image file");
#else
static_assert(!fd::board::kImageNotice, "an image file goes with FD_IMAGE_NOTICE");
#endif
#ifdef FD_PREFETCH
static_assert(fd::board::kMem.prefetch > 0, "a prefetch board has a prefetch window");
#else
static_assert(fd::board::kMem.prefetch == 0, "a prefetch window needs FD_PREFETCH");
#endif
#ifdef FD_SONYFX
static_assert(fd::board::kFxId > 0 && *fd::board::kFxLib && *fd::board::kFxBuild,
              "an FD_SONYFX board names its effects helper's id, the library and its build");
#else
static_assert(fd::board::kFxId == 0, "a board without FD_SONYFX names no effects helper");
#endif
#ifdef FD_READER
static_assert(fd::board::kReader, "an FD_READER board turns the reader on");
#else
static_assert(!fd::board::kReader, "a board without FD_READER keeps the reader off");
#endif
static_assert((fd::board::kJackKind == fd::board::JackKind::Switch) == (*fd::board::kJackSwitch != '\0'),
              "a switch jack names its path");
static_assert((fd::board::kJackKind == fd::board::JackKind::Extcon) == (*fd::board::kJackExtcon != '\0'),
              "an extcon jack names its class dir and device");
static_assert((*fd::board::kJackSwitch2 != '\0') == (fd::board::kOutputPortPcm2 >= 0),
              "a second jack names its switch and its port");
static_assert(!*fd::board::kJackSwitch2 || fd::board::kJackKind == fd::board::JackKind::Switch,
              "a second jack is a switch beside the first");
static_assert(!fd::board::kPortLevelMs || fd::board::kVolumeLaw == fd::board::VolumeLaw::Index,
              "a port that resets the level gets it back by index");
static_assert(!*fd::board::kChargeStop || (fd::board::kChargeStopMv > fd::board::kChargeStartMv &&
                                           fd::board::kChargeStartMv > 0 && *fd::board::kChargerStatus),
              "a charge switch has its two voltages and a status that follows it");
static_assert((*fd::board::kHeatFile != '\0') == !fd::board::kHeatVoid.empty(),
              "a battery temperature file has the values that are no reading");
static_assert(!*fd::board::kChargeRegs || (*fd::board::kChargeNow && *fd::board::kChargerStatus),
              "a charger set by register has its measured current and its status");
static_assert(!fd::board::kDrainOffMv || fd::board::kDrainLowMv > fd::board::kDrainOffMv,
              "a battery that drains on the cable is low before it is empty");
static_assert(!fd::board::kLineNeedsJack || (fd::board::kOutputPortLine >= 0 &&
                                             fd::board::kJackKind == fd::board::JackKind::Switch),
              "a line out that waits for a plug has a line out and a switch that tells the plug");
static_assert(fd::board::kLineNeedsJack == (*fd::board::kJackPin != '\0') &&
                  fd::board::kLineNeedsJack == (*fd::board::kJackAdc != '\0'),
              "a line out that waits for a plug names the pin and the voltage that tell a plug change");
static_assert(fd::board::kDacBridge == (*fd::board::kBridgeNode != '\0'), "a usb audio bridge names its mode node");
static_assert(!fd::board::kDacBridge || (*fd::board::kBridgeOn && *fd::board::kBridgeOff && *fd::board::kCodecSys &&
                                         *fd::board::kCodecPower && *fd::board::kChargeRegs &&
                                         *fd::board::kUsbVerdict),
              "a usb audio bridge has its two modes, the codec's power, the charger's registers and the usb verdict");
static_assert(!*fd::board::kUsbConnect || (*fd::board::kUsbVerdict && *fd::board::kUsbOnline),
              "a usb connect that is held has the usb verdict and the cable's own node");
static_assert(*fd::board::kBridgeOn != '4' && *fd::board::kBridgeOff != '4',
              "a usb audio bridge is never put in its firmware mode");
static_assert(!fd::board::kOutputRest || fd::board::kOutputRestPort >= 0 || *fd::board::kCodecPower,
              "a board rests its output by a port or by its codec's power");
static_assert(!fd::board::kJackDetectMs || (fd::board::kPcmNeedsJack && fd::board::kOutputPortOff >= 0),
              "a codec jack detect wait needs the jack gate and a route off value");
static_assert(!fd::board::kJackNeedsAwake || fd::board::kUsbDacPort < 0,
              "a codec that reads its jack only while awake keeps its port while a usb dac plays");
static_assert(!fd::board::kPcmRateMax || fd::board::kPcmRateMax >= 192000, "a PCM ceiling keeps 192 kHz");
static_assert(fd::board::kMixRateMax >= 48000, "a mix rate keeps 48 kHz");
static_assert(!fd::board::kPcmRateMax || fd::board::kMixRateMax <= fd::board::kPcmRateMax,
              "the mix rate stays at or under the PCM ceiling");
static_assert(!fd::board::kBalanceSamples || (*fd::board::kCtlBalanceL == '\0' && *fd::board::kCtlBalanceR == '\0'),
              "a sample balance board has no balance controls");
static_assert((*fd::board::kCtlHalfL != '\0') == (*fd::board::kCtlHalfR != '\0') &&
                  (*fd::board::kCtlHalfL != '\0') == (fd::board::kCodecLevels.cols > 0),
              "a codec that plays our own level rows has the two half dB controls");
static_assert(!*fd::board::kCtlHalfL ||
                  (fd::board::kBalanceSamples && fd::board::kVolumeLaw == fd::board::VolumeLaw::Index),
              "the half dB controls belong to the level, the balance is in the samples");
static_assert(!fd::board::kLpaSleep || fd::board::kLpaLong, "a play sleep board plays the long buffer");
static_assert(!fd::board::kIdleSleep || fd::board::kSleep, "a board that sleeps by itself has the sleep");
static_assert(!fd::board::kLpaIdleWake || fd::board::kLpaLong, "an idle wake board plays the long buffer");
static_assert(!fd::board::kLpaShallowBytes || fd::board::kLpaLong, "a shallow floor board plays the long buffer");
static_assert(fd::board::kLpaStartBytes <= fd::board::kLpaShallowBytes, "the least fill reaches the start");
static_assert(fd::board::kPlayerPkg == (*fd::board::kPlayerFile != '\0'), "a package board names its package file");
static_assert(!fd::board::kScreenOffIdle || (fd::board::kLpaLong && fd::board::kLpaIdleWake),
              "the screen off idle plays the long buffer with its idle wake");
static_assert(fd::board::kRadioRestMs < 0 || fd::board::kBtCleared, "a radio that rests in the dark is bluetooth");
static_assert(!fd::board::kScreenOffIdle || fd::board::kRadioRestMs == 0,
              "the screen off idle rests bluetooth at once");
static_assert(!fd::board::kScreenOffIdle || fd::board::kLpaRingBytes > 0,
              "the screen off idle bounds a ring its byte cap sizes");
static_assert(!fd::board::kScreenOffIdle || (*fd::board::kIdleNodes.dpidle && *fd::board::kIdleNodes.cpulimit),
              "the screen off idle names its dpidle and cpu limit nodes");
static_assert(!fd::board::kSleepAuto || (fd::board::kSleep && fd::board::kScreenOffIdle),
              "a sleep the kernel takes by itself starts from the screen off idle");
static_assert(!fd::board::kSleepParksWifi || fd::board::kSleepAuto,
              "only the sleep the kernel takes by itself waits for the wi-fi to be gone");
static_assert(!fd::board::kSleepAuto || (*fd::board::kSpmWake && *fd::board::kSpmTimer),
              "a sleep the kernel takes by itself names its wake reason and its wake timer");
static_assert((*fd::board::kUsbRoleRead != '\0') == (*fd::board::kUsbRoleSet != '\0'),
              "a usb port a wake leaves as host names its role and the switch back");
static_assert(!fd::board::kScreenOffIdle || !fd::board::kCpuBoost ||
                  (fd::board::kBoostMotionOnly && !fd::board::kBoostMovesOnly),
              "the screen off idle holds a boost that only motion raises");
static_assert(!fd::board::kBoostRestKhz || !fd::board::kHasHold,
              "a clock let down at rest and a HOLD cap write the same file");
static_assert(!fd::board::kBoostDriftKhz || (fd::board::kBoostDriftFree && fd::board::kBoostMotionOnly &&
                                             !fd::board::kBoostSteadyPct && !fd::board::kDriftKhz &&
                                             !fd::board::kHasHold),
              "a clock of its own for drifting text goes with a boost only motion raises and no cpu cap");
static_assert(!fd::board::kGpuDriftHz ||
                  (fd::board::kBoostDriftFree && fd::board::kGpuDriftHz < fd::board::kGpuFloorHz),
              "a gpu clock of its own for drifting text is below the one for motion");
static_assert((*fd::board::kDarkMemNode != '\0') == (fd::board::kDarkMemHz > 0) &&
                  (*fd::board::kDarkMemNode != '\0') == (fd::board::kDarkRestMs > 0) &&
                  (*fd::board::kDarkMemNode != '\0') == (fd::board::kDarkLoadPct > 0),
              "a memory clock for the dark names its node, its rate, its wait and its decode load");
static_assert(!*fd::board::kDarkMemNode ||
                  (!fd::board::kScreenOffIdle && (!fd::board::kCpuBoost || fd::board::kBoostMotionOnly)),
              "a memory clock for the dark takes the start hook of a boost or an idle that does not use it");
#ifdef FD_SCREEN_OFF_IDLE
static_assert(fd::board::kScreenOffIdle, "FD_SCREEN_OFF_IDLE goes with kScreenOffIdle");
#ifdef FD_LPA_FALLS
#error "the screen off idle plays the long buffer with no falls"
#endif
#else
static_assert(!fd::board::kScreenOffIdle, "kScreenOffIdle goes with FD_SCREEN_OFF_IDLE");
#endif
#if defined(FD_GL) && !defined(FD_BOARD_A30) && !defined(FD_BOARD_A40) && !defined(FD_BOARD_A50) && \
    !defined(FD_BOARD_M500) && !defined(FD_BOARD_DX160)
static_assert(!fd::board::kPlayerPkg || fd::board::kGlLoss == fd::board::GlLoss::Cpu,
              "a GL board takes player packages only with the CPU GL loss");
#endif
#endif
