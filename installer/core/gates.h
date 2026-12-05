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
    CardFile,
    Wipe,
    AndroidSetup,
    Charger,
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
    OtherBoard,
    Wait,
};

const char* gate_name(Gate g);
std::string gate_text(Gate g, const std::vector<std::string>& args = {});
std::string fill(const std::string& text, const std::vector<std::string>& args);

extern const char* const kKeepAwake;
extern const char* const kPcBattery;
extern const char* const kDriverCli;
extern const char* const kDriverLoader;
extern const char* const kNoLoaderDriver;
extern const char* const kUnlocking;
extern const char* const kBusyNoSerial;
extern const char* const kToLoader;
extern const char* const kAfterWrites;
extern const char* const kSetupRestarts;
extern const char* const kWipePrompt;
extern const char* const kDarkScreen;
extern const char* const kScreenOff;
extern const char* const kLocking;
extern const char* const kUnplugged;
extern const char* const kPutCard;
extern const char* const kCardBack;
extern const char* const kCardSpace;
extern const char* const kCardCopying;
extern const char* const kFilesCopying;
extern const char* const kPartsCopying;
extern const char* const kCardNotCopied;
extern const char* const kCardNoWrite;
extern const char* const kPinKept;
extern const char* const kPinRefused;
extern const char* const kPinMissing;
extern const char* const kPinNotInFolder;
extern const char* const kNotDownloaded;
extern const char* const kCardCheck;
extern const char* const kInstalling;
extern const char* const kCharging;
extern const char* const kSettingUp;
extern const char* const kHandOff;
extern const char* const kHandOffReinstall;
extern const char* const kStateHanded;

extern const char* const kStopOutsideUpdate;
extern const char* const kStopNotSupported;
extern const char* const kStopNeverUsed;
extern const char* const kStopWentBack;
extern const char* const kStopWentBackAgain;
extern const char* const kStopNotInstalled;
extern const char* const kStopOldJournal;
extern const char* const kStopNotYet;
extern const char* const kStopStockParts;
extern const char* const kStopStockPartsAgain;
extern const char* const kStopCrashNet;
extern const char* const kStopUpdateFirst;
extern const char* const kOneCopyReplaced;
extern const char* const kEraseAsk;
extern const char* const kNoLockedRestore;
extern const char* const kStopRelockPart;
extern const char* const kUncheckedCopy;
extern const char* const kKeepConnected;
extern const char* const kA30Lost;
extern const char* const kA30LostWriting;
extern const char* const kA30NoRelease;
extern const char* const kA30ReleaseBad;
extern const char* const kA30NoSession;
extern const char* const kA30OtherDevice;
extern const char* const kA30NoEnd;
extern const char* const kA30BackupCut;
extern const char* const kA30RestoreCut;
extern const char* const kA30CutUnread;
extern const char* const kA30CutRelease;
extern const char* const kA30NotBuilt;
extern const char* const kA30StateFuneos;
extern const char* const kA30StateSony;
extern const char* const kA30StateBack;
extern const char* const kA30StateCut;
extern const char* const kDX160Lost;
extern const char* const kDX160LostWriting;

}
