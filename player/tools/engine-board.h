#pragma once

#include "../board/kinds.h"

namespace fd::board {

constexpr bool kAudioAgm = false;
constexpr BackendKind kBackend = BackendKind::Cpu;
constexpr bool kBtCleared = true;
constexpr long kCmaKb = 0;
constexpr int kCodecDsdMuteMs = 0;
constexpr int kDataMode = 0644;
constexpr bool kDop = false;
constexpr unsigned kDopMaxRate = 0;
constexpr EqCost kEqCost{0.0096, 0.0317, {21.93, 28.62, 42.46, 60.83}, {2.6, 4.3, 7.4, 9.7, 10.6}, {3.6, 7, 7.9, 9.3, 10.1},
                          {10.4, 10.4, 10.4, 10.4, 10.4}, 60, 6.4};
constexpr bool kHasDre = false;
constexpr bool kHasFullScale = false;
constexpr uint32_t kHistFrames = 32768;
constexpr bool kHosted = true;
constexpr bool kHybrid = true;
constexpr uint32_t kReceiverPeriod = 0, kReceiverPeriods = 0, kReceiverStart = 0;
constexpr bool kCpuBoost = false, kBoostMotionOnly = false;
constexpr int kJackDetectMs = 0;
constexpr JackKind kJackKind = JackKind::None;
constexpr uint32_t kLpaBufferMs = 0, kLpaPeriodMs = 0, kLpaNoStepMs = 0;
constexpr uint32_t kLpaRingBytes = 0, kLpaPeriodBytes = 0, kLpaRingMinBytes = 0;
constexpr uint32_t kLpaShallowBytes = 0, kLpaStartBytes = 0;
constexpr bool kPcmDrainState = false;
constexpr bool kLpaSleep = false;
constexpr bool kLpaLong = false;
constexpr bool kLpaIdleWake = false;
constexpr MemBudget kMem{GateMode::Total, 24576, 0, false, 1572864, 1048576, 262144, 4, 0, 1048576, 262144, 0, 3937428,
                         791700, 56972};
constexpr bool kRoomByFree = false;
constexpr MemPlay kMemPlay{10784, 2800};
constexpr long kMemFloorKb = 2048;
constexpr long kAheadFloorKb = 9728;
constexpr long kAheadMarginKb = 1024;
constexpr bool kMixerReadback = false;
constexpr bool kMixerStrict = false;
constexpr int kNosFilter = -1;
constexpr int kOutputPortCoax = -1;
constexpr int kOutputPortUsb = -1;
constexpr int kUsbDacPort = -1;
constexpr int kOutputPortDop = 0;
constexpr int kOutputPortLine = -1;
constexpr int kOutputPortOff = -1;
constexpr int kOutputPortPcm = 0;
constexpr int kPortLevelMs = 0;
constexpr bool kPcmCleared = true;
constexpr const char* kPcmName = "";
constexpr bool kOutputRest = false;
constexpr int kOutputRestPort = -1;
constexpr bool kFilterStage = false;
constexpr double kFilterCost = 0;
constexpr const char* kFilters[] = {"fast"};
constexpr bool kPcmNeedsJack = false;
constexpr int kRunAheadMs = 0;
constexpr uint32_t kPcmRateMax = 0;
constexpr uint32_t kMixRateMax = 96000;
constexpr bool kBalanceSamples = false;
constexpr const char* kCtlHalfL = "";
constexpr bool kPrepareAtWrite = false;
constexpr int kStartCostPct = 0;
constexpr bool kStartPace = false;
constexpr int kStartEase = 0;
constexpr bool kOutPace = false;
constexpr unsigned kDarkLoadPct = 0;
constexpr uint32_t kStreamMoovKb = 2048;
constexpr bool kUsbDac = true;
constexpr bool kDacBridge = false;
constexpr bool kLineNeedsJack = false;
constexpr int kVolumeIndexDb2[] = {-255};
constexpr VolumeLaw kVolumeLaw = VolumeLaw::Attenuation;
constexpr bool kVolumeRamp = true;
constexpr bool kVolumeWalk = false;
constexpr WvCost kWvCost{-0.0014, 0.0047, {1.49, 7.85, 29.40}, 3.19, 58, 0.02};
constexpr double kFxShare = 0;
constexpr double kFxDcShare = 0;
constexpr double kFxVinylShare = 0;
constexpr uint32_t kApeExtraMax = 96000;
constexpr uint32_t kApeInsaneMax = 0;
constexpr bool kReader = false;
constexpr uint32_t kRingBytes = 1048576;

}
