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
    ToRecovery,
    UsbDebug,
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
    A30Entry,
    DX160Loader,
    NotDX160,
    M500Adb,
    NotM500,
    Wait,
};

const char* gate_name(Gate g);
std::string gate_text(Gate g, const std::vector<std::string>& args = {});
std::string fill(const std::string& text, const std::vector<std::string>& args);

extern const char* const kKeepAwake;
extern const char* const kPcBattery;
extern const char* const kDriverCli;
extern const char* const kDriverLoader;
extern const char* const kDriverDownload;
extern const char* const kDriverRk;
extern const char* const kDX160Package;
extern const char* const kDX160PlayHold;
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
extern const char* const kInternalFull;
extern const char* const kPartsCopying;
extern const char* const kCardNotCopied;
extern const char* const kCardNoWrite;
extern const char* const kCardNoVolume;
extern const char* const kCardExfat;
extern const char* const kCardSmall;
extern const char* const kCardUnmounted;
extern const char* const kCardCheckFirst;
extern const char* const kCardCheckFirstExfat;
extern const char* const kPinKept;
extern const char* const kPinRefused;
extern const char* const kPinMissing;
extern const char* const kPinNotInFolder;
extern const char* const kNotDownloaded;
extern const char* const kPutsVersion;
extern const char* const kUpFromTo;
extern const char* const kUpNews;
extern const char* const kUpNewest;
extern const char* const kUpAgain;
extern const char* const kUpNeedsCard;
extern const char* const kUpNeedsDownload;
extern const char* const kUpOlder;
extern const char* const kUpNoDebug;
extern const char* const kOwnChecks;
extern const char* const kOwnTakingBack;
extern const char* const kOwnTurnOn;
extern const char* const kOwnStaysOn;
extern const char* const kOwnOther;
extern const char* const kOwnRefused;
extern const char* const kOwnNotDone;
extern const char* const kOwnUnseen;
extern const char* const kOwnStateArmed;
extern const char* const kUpOlderPlain;
extern const char* const kUpRoom;
extern const char* const kUpRefused;
extern const char* const kUpInstalling;
extern const char* const kUpWriting;
extern const char* const kUpOther;
extern const char* const kUpNotDone;
extern const char* const kUpInMenu;
extern const char* const kUpAndroid;
extern const char* const kUpLoader;
extern const char* const kUpUnseen;
extern const char* const kUpStateAndroid;
extern const char* const kUpStateMenu;
extern const char* const kCardCheck;
extern const char* const kInstalling;
extern const char* const kCharging;
extern const char* const kSettingUp;
extern const char* const kHandOff;
extern const char* const kHandOffReinstall;
extern const char* const kStateHanded;

extern const char* const kStopOutsideUpdate;
extern const char* const kStopWentBack;
extern const char* const kStopWentBackAgain;
extern const char* const kStopNotInstalled;
extern const char* const kStartsOver;
extern const char* const kOldJournal;
extern const char* const kOutsideUpdate;
extern const char* const kStopNotYet;
extern const char* const kVersionNote;
extern const char* const kModelNote;
extern const char* const kBootRecordNote;
extern const char* const kStopCrashNet;
extern const char* const kOneCopyReplaced;
extern const char* const kEraseAsk;
extern const char* const kNoLockedRestore;
extern const char* const kStockCopyNote;
extern const char* const kStockPartsNote;
extern const char* const kStartScreenKept;
extern const char* const kStartScreenRefused;
extern const char* const kStartScreenSony;
extern const char* const kGlNote;
extern const char* const kStopRelockPart;
extern const char* const kStopRelockOld;
extern const char* const kAndroidUnread;
extern const char* const kKeepConnected;
extern const char* const kA30Lost;
extern const char* const kA30LostWriting;
extern const char* const kA30LostCut;
extern const char* const kA30NoRelease;
extern const char* const kA30ReleaseBad;
extern const char* const kA30NoSession;
extern const char* const kA30NoSessionCut;
extern const char* const kA30OtherDevice;
extern const char* const kA30Udev;
extern const char* const kA30Busy;
extern const char* const kA30LetGo;
extern const char* const kA30LetGoStop;
extern const char* const kA30SetOwn;
extern const char* const kA30FinishOffer;
extern const char* const kA30PickUnit;
extern const char* const kA30UnitAsk;
extern const char* const kA30UnitNone;
extern const char* const kA30Package;
extern const char* const kA30Awake;
extern const char* const kA30BatteryAsk;
extern const char* const kA30BatteryDark;
extern const char* const kA30Charge;
extern const char* const kA30EraseAsk;
extern const char* const kA30RestoreAsk;
extern const char* const kA30RestoreAskEarlier;
extern const char* const kA30RestoreAskOlder;
extern const char* const kA30RestoreAskUpdater;
extern const char* const kA30OlderNote;
extern const char* const kA30RestoreOther;
extern const char* const kA30RestoreOtherMod;
extern const char* const kA30SpaceFirst;
extern const char* const kA30RoomFirst;
extern const char* const kFolderNoPath;
extern const char* const kFolderOther;
extern const char* const kFolderSaveFailed;
extern const char* const kFolderSaveDenied;
extern const char* const kFolderUnread;
extern const char* const kFolderOffline;
extern const char* const kA30NoSetFirst;
extern const char* const kA30SetBadFirst;
extern const char* const kA30BootDownload;
extern const char* const kA30NotStarted;
extern const char* const kA30NotStartedFinish;
extern const char* const kA30NotStartedSony;
extern const char* const kA30NotStartedEarlier;
extern const char* const kA30StartedFuneos;
extern const char* const kA30StartedVersion;
extern const char* const kA30StartedSony;
extern const char* const kA30StartedEarlier;
extern const char* const kA30NoEnd;
extern const char* const kA30NoEndCut;
extern const char* const kA30Off;
extern const char* const kA30OffCut;
extern const char* const kA30HungNext;
extern const char* const kA30TurningOff;
extern const char* const kA30CableIn;
extern const char* const kA30BackupCut;
extern const char* const kA30RestoreCut;
extern const char* const kA30CutRelease;
extern const char* const kA30CutReleaseNoBand;
extern const char* const kA30BackupFuneos;
extern const char* const kA30CidTwice;
extern const char* const kA30OtherUnit;
extern const char* const kA30NoBackupHere;
extern const char* const kA30NotModel;
extern const char* const kA30NotLayout;
extern const char* const kA30SeriesUnknown;
extern const char* const kLogsBoard;
extern const char* const kA30SmallContents;
extern const char* const kA30OtherModel;
extern const char* const kA30OtherSeries;
extern const char* const kA30Cm4Note;
extern const char* const kA30PickNote;
extern const char* const kA30MidNote;
extern const char* const kA30NoBandNote;
extern const char* const kA30NoBandRestore;
extern const char* const kA30NoRoom;
extern const char* const kA30SmallNote;
extern const char* const kA30CutNote;
extern const char* const kA30CutUnreadNote;
extern const char* const kA30ReadFailed;
extern const char* const kA30ReadCut;
extern const char* const kA30ReadCutNoBand;
extern const char* const kA30RestoreRead;
extern const char* const kA30ReadTwice;
extern const char* const kA30SaveFailed;
extern const char* const kA30SaveDenied;
extern const char* const kA30OtherFolder;
extern const char* const kA30Space;
extern const char* const kA30Copying;
extern const char* const kA30BackupDone;
extern const char* const kA30BackupKept;
extern const char* const kA30Unconfirmed;
extern const char* const kA30SetBadCut;
extern const char* const kA30ReleaseCut;
extern const char* const kA30ReleaseCutNoBand;
extern const char* const kA30Erased;
extern const char* const kA30ErasedNoBand;
extern const char* const kA30Checking;
extern const char* const kA30SetBad;
extern const char* const kA30NoRecordCut;
extern const char* const kA30ReleaseChanged;
extern const char* const kA30Reading;
extern const char* const kA30HeadsRead;
extern const char* const kA30Writing;
extern const char* const kA30WritingBack;
extern const char* const kA30Restoring;
extern const char* const kA30RolledBack;
extern const char* const kA30BackFinished;
extern const char* const kA30BackFailed;
extern const char* const kA30BackFailedNoBand;
extern const char* const kA30BackCut;
extern const char* const kA30BackCutNoBand;
extern const char* const kA30WriteNone;
extern const char* const kA30WriteStopped;
extern const char* const kA30WriteStoppedFinish;
extern const char* const kA30WriteLayoutChanged;
extern const char* const kA30LostWritingNoBand;
extern const char* const kA30LostCutNoBand;
extern const char* const kA30NoSessionCutNoBand;
extern const char* const kA30BackupCutNoBand;
extern const char* const kA30SetBadCutNoBand;
extern const char* const kA30NoRecordCutNoBand;
extern const char* const kA30NotLayoutWrote;
extern const char* const kA30RestoreStopped;
extern const char* const kA30RestoreStoppedEarlier;
extern const char* const kA30TriesOut;
extern const char* const kA30TriesOutNoBand;
extern const char* const kA30RestoreTries;
extern const char* const kA30ResumeSony;
extern const char* const kA30RestoreNewer;
extern const char* const kA30RestoreChanged;
extern const char* const kA30NoFat;
extern const char* const kA30Installed;
extern const char* const kA30Updated;
extern const char* const kA30OnPlayer;
extern const char* const kA30PutOn;
extern const char* const kA30Restored;
extern const char* const kA30RestoredEarlier;
extern const char* const kA30UpdaterGone;
extern const char* const kA30LogoStays;
extern const char* const kA30Table;
extern const char* const kA30StateFuneos;
extern const char* const kA30StateSony;
extern const char* const kA30StateBack;
extern const char* const kA30StateCut;
extern const char* const kA30StateHung;
extern const char* const kA30StateMisc;
extern const char* const kDX160Lost;
extern const char* const kDX160LostWriting;
extern const char* const kDX160Layout;
extern const char* const kDX160Replug;
extern const char* const kDX160Recovery;
extern const char* const kDX160Restarts;
extern const char* const kDX160AndroidAdb;
extern const char* const kDX160EitherAdb;
extern const char* const kDX160ToLoader;
extern const char* const kDX160NotLoader;
extern const char* const kDX160NotLoaderCut;
extern const char* const kDX160RootStop;
extern const char* const kDX160KeptRoot;
extern const char* const kDX160OtherUnit;
extern const char* const kDX160OtherChosen;
extern const char* const kDX160Maskrom;
extern const char* const kDX160FwOld;
extern const char* const kDX160FwUnknown;
extern const char* const kDX160StockUnknown;
extern const char* const kDX160FuneosFw;
extern const char* const kDX160BootBad;
extern const char* const kDX160BootBadOver;
extern const char* const kDX160Logo;
extern const char* const kDX160BootBadCut;
extern const char* const kDX160BootBadOverCut;
extern const char* const kDX160LogoCut;
extern const char* const kDX160Holds;
extern const char* const kDX160NoSet;
extern const char* const kDX160SetTooBig;
extern const char* const kDX160NoKey;
extern const char* const kDX160BatteryAsk;
extern const char* const kDX160NoFiles;
extern const char* const kDX160EraseAsk;
extern const char* const kDX160EraseNoFiles;
extern const char* const kDX160PickUnit;
extern const char* const kDX160BackInLoader;
extern const char* const kDX160InRecovery;
extern const char* const kDX160InAndroid;
extern const char* const kDX160FirstStart;
extern const char* const kDX160FirstWriter;
extern const char* const kDX160Starts;
extern const char* const kDX160Restarting;
extern const char* const kDX160CutRelease;
extern const char* const kDX160ReleaseOther;
extern const char* const kDX160ReleaseFiles;
extern const char* const kDX160RestoreCut;
extern const char* const kDX160AsItWas;
extern const char* const kDX160RestoreAsk;
extern const char* const kDX160CopyBack;
extern const char* const kDX160OtherSet;
extern const char* const kDX160NoLogoBack;
extern const char* const kDX160NoRecoveryBack;
extern const char* const kDX160RecoveryUnread;
extern const char* const kDX160RecoveryFrom;
extern const char* const kDX160AndroidStarts;
extern const char* const kDX160Restored;
extern const char* const kDX160RestoreNotStarted;
extern const char* const kDX160MiscKept;
extern const char* const kDX160MiscUnread;
extern const char* const kDX160Framing;
extern const char* const kDX160ReadFailed;
extern const char* const kDX160ReadCut;
extern const char* const kDX160ReadTwice;
extern const char* const kDX160TriesOut;
extern const char* const kDX160RestoreTries;
extern const char* const kDX160SetBadCut;
extern const char* const kDX160StockGone;
extern const char* const kDX160StockMissing;
extern const char* const kDX160StockSaved;
extern const char* const kDX160StockNoRecovery;
extern const char* const kDX160BeforeKept;
extern const char* const kDX160NoRecordCut;
extern const char* const kDX160LogoOther;
extern const char* const kDX160WriteStopped;
extern const char* const kDX160RestoreStopped;
extern const char* const kDX160Restoring;
extern const char* const kDX160StateIbasso;
extern const char* const kM500FuneosAdb;
extern const char* const kM500EitherAdb;
extern const char* const kM500NextKey;
extern const char* const kM500StartedRestart;
extern const char* const kM500LostWriting;
extern const char* const kM500UsbBack;
extern const char* const kM500Locked;
extern const char* const kM500LockedRestore;
extern const char* const kM500NotFastboot;
extern const char* const kM500NotFastbootCut;
extern const char* const kM500NotLoader;
extern const char* const kM500NotSeen;
extern const char* const kM500OtherUnit;
extern const char* const kM500TooBig;
extern const char* const kM500Writing;
extern const char* const kM500Erasing;
extern const char* const kM500Preparing;
extern const char* const kM500Restarts;
extern const char* const kM500Restart1;
extern const char* const kM500Restart2;
extern const char* const kM500Restart3;
extern const char* const kM500Restart4;
extern const char* const kM500NotReady;
extern const char* const kM500Copying;
extern const char* const kM500Checking;
extern const char* const kM500NotCopied;
extern const char* const kM500Verifying;
extern const char* const kM500ReadBack;
extern const char* const kM500Room;
extern const char* const kM500NoRestart;
extern const char* const kM500InAndroid;
extern const char* const kM500BackInLoader;
extern const char* const kM500NoStart;
extern const char* const kM500ApplyFailed;
extern const char* const kM500WhyCheck;
extern const char* const kM500WhyWrite;
extern const char* const kM500WhySpace;
extern const char* const kM500WhyBusy;
extern const char* const kM500WhyTwice;
extern const char* const kM500WhyTries;
extern const char* const kM500ApplyRetry;
extern const char* const kM500NotApplied;
extern const char* const kM500NotUpdated;
extern const char* const kM500SeqUnread;
extern const char* const kM500EraseAsk;
extern const char* const kM500EraseNoFiles;
extern const char* const kM500RestoreAsk;
extern const char* const kM500Unknown;
extern const char* const kM500Updating;
extern const char* const kM500TooOld;
extern const char* const kM500FwUnread;
extern const char* const kM500FwOther;
extern const char* const kM500FwFirst;
extern const char* const kM500UpdateFirst;
extern const char* const kM500FirstStart;
extern const char* const kM500NotFound;
extern const char* const kM500NoHiby;
extern const char* const kM500OldLoader;
extern const char* const kM500OldRestore;
extern const char* const kM500FallBack;
extern const char* const kM500Restored;
extern const char* const kM500StateHiby;
extern const char* const kM500StateBack;
extern const char* const kM500StateWritten;
extern const char* const kM500StatePart;
extern const char* const kM500StateCopied;
extern const char* const kM500StateEarlier;
extern const char* const kM500Refused;
extern const char* const kM500WritingFuneos;
extern const char* const kM500WritingHiby;
extern const char* const kM500Reading;
extern const char* const kM500RefusedCut;
extern const char* const kM500Usb;
extern const char* const kM500UsbCut;
extern const char* const kM500Answer;

}
