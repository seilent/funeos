#pragma once
#include <string>
#include <vector>

namespace fd::inst {

enum class Gate {
    None,
    Plug,
    Prepare,
    Driver,
    Allow,
    OemUnlock,
    Battery,
    Space,
    Setup,
    SetupBattery,
    Wipe,
    AndroidSetup,
    Charger,
    Card,
    RecMenu,
    ToFastboot,
    Reconnect,
    PowerOff,
    RestoreUnit,
    DevLock,
    Busy,
    Udev,
    One,
    Same,
    NotA105,
    Wait,
};

const char* gate_name(Gate g);
std::string gate_text(Gate g, const std::vector<std::string>& args = {});
std::string fill(const std::string& text, const std::vector<std::string>& args);

extern const char* const kKeepAwake;
extern const char* const kPcBattery;
extern const char* const kExtractFirst;
extern const char* const kDriverCli;
extern const char* const kDriverFuneos;
extern const char* const kUnlocking;
extern const char* const kToLoader;
extern const char* const kAfterWrites;
extern const char* const kSetupRestarts;
extern const char* const kWipePrompt;
extern const char* const kDarkScreen;
extern const char* const kScreenOff;
extern const char* const kUsbCancel;
extern const char* const kUpdating;
extern const char* const kLocking;
extern const char* const kUnplugged;

extern const char* const kStopOutsideUpdate;
extern const char* const kStopNotSupported;
extern const char* const kStopNeverUsed;
extern const char* const kStopWentBack;
extern const char* const kStopWentBackAgain;
extern const char* const kStopCrashNet;
extern const char* const kStopUpdateFirst;
extern const char* const kOneCopyReplaced;
extern const char* const kNoLockedRestore;
extern const char* const kStopRelockPart;
extern const char* const kUncheckedCopy;
extern const char* const kKeepConnected;

}
