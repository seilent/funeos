#include "gates.h"

#include "release.h"

namespace fd::inst {

namespace {

struct Row {
    Gate g;
    const char* name;
    const char* text;
};

const Row kRows[] = {
    {Gate::None, "", ""},
    {Gate::Plug, "G_PLUG", "Connect the player to this computer with a USB data cable and turn it on."},
    {Gate::Prepare, "G_PREPARE",
     "On the player:\n1. Settings > System > About device: scroll down and tap Build number 7 times.\n2. Settings > "
     "System > Advanced > Developer options: turn on OEM unlocking and confirm (enter the screen lock PIN if "
     "asked).\n3. In the same list, turn on USB debugging and confirm."},
    {Gate::Driver, "G_DRIVER",
     "Windows needs a driver for USB debugging. Select Install driver, then Yes in the Windows prompt. A standard "
     "account needs an administrator's password here."},
    {Gate::Allow, "G_ALLOW",
     "Unlock the player's screen. In \"Allow USB debugging?\", tick Always allow from this computer, then OK. The "
     "fingerprint it shows ends in {0}. If the player does not ask, disconnect the cable and connect it again."},
    {Gate::OemUnlock, "G_OEMUNLOCK",
     "Settings > System > Advanced > Developer options: turn on OEM unlocking and confirm."},
    {Gate::Battery, "G_BATTERY", "Charge the player to {0} % (now {1} %). Leave it connected."},
    {Gate::Space, "G_SPACE", "The backup needs {0} GB free on {1} (now {2} GB). Free space on that drive, or {3}."},
    {Gate::CardFile, "G_CARD_FILE", "Put a microSD card with {0} MB free in the player."},
    {Gate::Wipe, "G_WIPE",
     "The player shows Android recovery. Pick Wipe data/factory reset with the volume keys and press the power key. "
     "Confirm the same way."},
    {Gate::AndroidSetup, "G_ANDROID_SETUP",
     "Android was reset. Finish its setup screens. Then on the player: Settings > System > About device: scroll down "
     "and tap Build number 7 times. Settings > System > Advanced > Developer options: turn on USB debugging. The "
     "player then asks again to allow USB debugging."},
    {Gate::Charger, "G_CHARGER", "The player is charging while off. Hold the power key until it starts."},
    {Gate::RecMenu, "G_RECMENU",
     "The player shows the funeOS recovery menu. Choose BOOT FUNEOS (volume keys to move, power key to choose)."},
    {Gate::ToFastboot, "G_TO_FASTBOOT",
     "Turn the player on if it is off. Hold the power key and choose REBOOT, then FASTBOOT. With POWER MENU off, "
     "choose Settings > power > REBOOT, then FASTBOOT. In the recovery menu, choose REBOOT TO FASTBOOT."},
    {Gate::ToRecovery, "G_TO_RECOVERY",
     "Hold the player's power key and choose REBOOT, then RECOVERY. With POWER MENU off, choose Settings > power > "
     "REBOOT, then RECOVERY. REBOOT is hidden during USB storage or a card format. This page moves on by itself."},
    {Gate::Reconnect, "G_RECONNECT", "Disconnect the cable and connect it again."},
    {Gate::PowerOff, "G_POWER_OFF", "Turn the player off, then turn it on again."},
    {Gate::RestoreUnit, "G_RESTORE_UNIT",
     "On the player: Settings > System > restore android storage, then erase and restore."},
    {Gate::DevLock, "G_DEVLOCK", "Another tool is working on the player. Wait for it or close it."},
    {Gate::Busy, "G_BUSY",
     "Another program is using the player's connection. Close other Android or phone tools on this computer, then "
     "disconnect the cable and connect it again. If adb runs on this computer, run adb kill-server."},
    {Gate::Udev, "G_UDEV",
     "Linux does not let the installer open the player. Run once: {0}, then connect the player again."},
    {Gate::One, "G_ONE", "More than one player is connected. Disconnect the others."},
    {Gate::Same, "G_SAME",
     "This is another player (serial number {0}). Connect the player you started with. To use this one instead, {1}."},
    {Gate::NotA105, "G_NOT_A105", "This is not an NW-A105."},
    {Gate::OtherBoard, "G_OTHER_BOARD", "This is a different player model. Disconnect it."},
    {Gate::A30Entry, "G_A30_ENTRY",
     "Unplug the player and turn it off. Wait 10 s, then hold Play and Volume Down while you connect the cable. Keep "
     "holding them until you are told to let go."},
    {Gate::DX160Loader, "G_DX160_LOADER", "{0}\nOr turn on USB debugging. {1}."},
    {Gate::NotDX160, "G_NOT_DX160", "This is not an iBasso DX160."},
    {Gate::Wait, "", "{0}"},
};

}

const char* const kKeepAwake = "Keep this computer awake and its lid open while it works.";
const char* const kPcBattery = "This computer's battery is under {0} %. Connect its charger.";
const char* const kDriverCli = "Windows needs a driver for USB debugging. Type yes below, then select Yes in the "
                               "Windows prompt. A standard account needs an administrator's password here.";
const char* const kDriverLoader =
    "Windows needs a driver for the player in bootloader mode. Select Install driver, then Yes in the Windows prompt. "
    "A standard account needs an administrator's password here.";
const char* const kDriverDownload =
    "Windows needs a driver for the player in download mode. The driver also serves other MediaTek devices in download "
    "mode, and Windows keeps it and its certificate. Select Install driver, then Yes in the Windows prompt. A standard "
    "account needs an administrator's password here. Once the driver is installed, unplug the player and turn it off. "
    "Wait 10 s, then hold Play and Volume Down while you connect the cable. Keep holding them until you are told to "
    "let go.";
const char* const kDriverRk =
    "Windows needs a driver so the installer can read and write the player's storage. The driver also serves other "
    "Rockchip devices that connect the same way, and Windows keeps it and its certificate. Select Install driver, "
    "then Yes in the Windows prompt. A standard account needs an administrator's password here.";
const char* const kDX160Package = "The driver just installed for the player ({0}) also serves other Rockchip devices "
                                  "that connect the same way. Windows keeps it and its certificate. To remove it: "
                                  "Device Manager, where the player shows as \"DX160 loader mode\", or pnputil "
                                  "/delete-driver {0} /uninstall from an administrator's prompt.";
const char* const kDX160PlayHold =
    "Turn the player off. Hold Play, connect the cable, and keep holding Play until this page moves on.";
const char* const kUnlocking = "Unlocking the bootloader, about 2 minutes. Keep the cable in. If the screen is off, "
                               "press the power key. If the player asks to confirm, confirm it.";
const char* const kBusyNoSerial = "The player is busy erasing its storage. Leave it connected.";
const char* const kToLoader = "The player is restarting into its bootloader. The screen may stay dark.";
const char* const kAfterWrites = "The player is restarting and shows an unlocked notice for about 10 s.";
const char* const kSetupRestarts = "The player is setting up its storage and restarts twice.";
const char* const kWipePrompt = "If the player shows Android recovery asking to wipe data: pick Wipe data/factory reset "
                                "with the volume keys and press the power key. Confirm the same way.";
const char* const kDarkScreen = "If the screen stays dark, hold the power key until the player restarts.";
const char* const kScreenOff = "If the screen is off, press the power key.";
const char* const kLocking = "Relocking the bootloader, about 1 minute. Keep the cable in.";
const char* const kUnplugged = "The player was disconnected. Connect it again, and the installer goes on where it was.";
const char* const kPutCard = "Put a microSD card in the player.";
const char* const kCardBack =
    "The microSD card changed after funeOS was copied to it. Put that card back in the player.";
const char* const kCardSpace =
    "The microSD card in the player needs {0} MB free (now {1} MB). Free space on it, then {2}.";
const char* const kCardCopying = "Copying funeOS to the player's microSD card: {0} of {1} MB.";
const char* const kFilesCopying = "Backing up the player's internal storage: {0} of {1} MB.";
const char* const kInternalFull = "The player's internal storage holds more files than the installer can back up. "
                                  "Copy your files to this computer yourself. Then {0}, and choose not to back up the "
                                  "internal storage.";
const char* const kPartsCopying = "Backing up the player's partitions: {0} %. Leave the player on its waiting screen.";
const char* const kCardNotCopied = "The funeOS files did not copy to the microSD card ({0}). {1}";
const char* const kCardNoWrite = "The player cannot write to its microSD card. {0}";
#ifdef _WIN32
const char* const kCardCheckFirst =
    "funeOS was not copied to the player's microSD card because the card needs a check first. Put the card in a card "
    "reader on this computer and find its drive letter in File Explorer. Right-click Command Prompt in the Start "
    "menu and select Run as administrator. Run chkdsk <the card's letter>: /f to check and repair the card. Then copy "
    "a105.upt and a105.upt.sig from {0} to the card's top folder, put the card back in the player and {1}.";
#else
const char* const kCardCheckFirst =
    "funeOS was not copied to the player's microSD card because the card needs a check first. Put the card in a card "
    "reader on this computer. Find the card's partition with lsblk, by the card's size. Unmount it with sudo umount "
    "/dev/<card partition>. Only then run sudo fsck.vfat -a /dev/<card partition> to check and repair the card. Then "
    "mount the card, copy a105.upt and a105.upt.sig from {0} to its top folder, put the card back in the player and "
    "{1}.";
#endif
const char* const kPinKept = "This install goes on with funeOS {0}, the version it started with.";
const char* const kPinRefused =
    "This install started with funeOS {0}, which this installer does not install. {1}, then install again.";
const char* const kPinMissing = "funeOS {0}, the version this install started with, is not on this computer yet. {1} "
                                "to get it.";
const char* const kPinNotInFolder = "funeOS {0}, the version this install started with, is not in {1}. {2}";
const char* const kNotDownloaded = "funeOS did not download ({0}). {1}";
const char* const kPutsVersion = "The player gets funeOS {0}.";
const char* const kCardCheck = "The player is checking its microSD card.";
const char* const kInstalling = "The player is installing funeOS.";
const char* const kCharging = "The player is charging. Leave the cable in.";
const char* const kSettingUp = "The player is setting up funeOS. Finish on the player.";
const char* const kHandOff =
    "The computer part is done. You can disconnect the cable now.\nOn the player (volume keys move, the power key "
    "chooses): INSTALL FUNE, then on the next screen move to INSTALL FUNE and choose it.{1}\nAfter the restart, "
    "tap, or move with the volume keys and press the play key: INTERNAL STORAGE and the size funeOS gets, SET UP "
    "STORAGE, then ERASE AND SET UP. The player restarts twice into funeOS and can stay on the SONY logo for a few "
    "minutes.\nTo stop, choose BOOT ANDROID. If the player starts Android, {0}.";
const char* const kHandOffReinstall = "funeOS starts only then.";
const char* const kStateHanded = "funeOS is waiting for INSTALL FUNE on the player. Android stays on the player.";

const char* const kStopOutsideUpdate = "Android was updated on this player since the installer last ran; {0}.";
const char* const kStopNotSupported = "The player runs software version {1}. This installer supports version {0} only.";
const char* const kStopWentBack =
    "funeOS did not start, and the player went back to Android. {0} to try once more.";
const char* const kStopWentBackAgain = "funeOS could not start on this player. Android works as before.";
const char* const kStopNotInstalled =
    "funeOS was not installed, and the player went back to Android. {0} to try once more.";
const char* const kStopOldJournal = "This install was started by an older installer. {0}.";
const char* const kStopNotYet = "funeOS is not installed yet. Choose BOOT ANDROID on the player.";
const char* const kStopStockParts =
    "The installer does not know this Android, so funeOS cannot use its parts. Choose BOOT ANDROID on the player.";
const char* const kStopStockPartsAgain = "The installer does not know this Android, so funeOS cannot be installed "
                                         "again. funeOS on the player was not changed.";
const char* const kStopCrashNet = "funeOS does not start on the player.";
const char* const kStopUpdateFirst =
    "Update the player's software to version {0} first. On the player, connect to Wi-Fi, then Settings > System > "
    "Advanced > System updates. The player updates itself and restarts.";
const char* const kOneCopyReplaced = "funeOS replaces one of the player's two Android systems; Android stays on the "
                                     "other. The partition table is saved on this computer either way.";
const char* const kEraseAsk = "{0} erases the player's internal storage and Android's settings.";
const char* const kNoLockedRestore =
    "Relocking the bootloader is not available: the installer does not know this Android.";
const char* const kStopRelockPart =
    "The installer does not know this Android, so the bootloader cannot be relocked. {0} instead.";
const char* const kStopRelockOld = "funeOS on the player is too old to check Android. {0} again, then {1}.";
const char* const kAndroidUnread = "Android on the player did not read. {0}";
const char* const kKeepConnected = "Do not turn the player off now. Keep it connected until this step ends.";
const char* const kA30Lost = "The connection to the player was lost. Unplug it, hold Power until the WALKMAN logo "
                             "appears, then run the installer again.";
const char* const kA30LostWriting = "The connection to the player was lost while writing. Unplug it and leave it off, "
                                    "then run the installer again to finish or to restore Sony's firmware.";
const char* const kA30LostCut = "The connection to the player was lost. Unplug it and leave it off, then run the "
                                "installer again to finish or to restore Sony's firmware.";
const char* const kA30NoRelease = "No funeOS release for this player was found ({0}). {1}";
const char* const kA30ReleaseBad = "{0} failed its check ({1}). Put the whole file there, then {2}.";
const char* const kA30NoSession = "The player did not answer in download mode ({0}). Unplug it, hold Power until the "
                                  "WALKMAN logo appears, then run the installer again.";
const char* const kA30NoSessionCut = "The player did not answer in download mode ({0}). Unplug it and leave it off, "
                                     "then run the installer again to finish or to restore Sony's firmware.";
const char* const kA30OtherDevice = "Another MediaTek device is in download mode. Disconnect it.";
const char* const kA30Udev =
    "Linux does not let the installer open the player. Run once: {0}, then unplug the player and turn it off. "
    "Wait 10 s, then hold Play and Volume Down while you connect the cable. Keep holding them until you are told to "
    "let go.";
const char* const kA30Busy =
    "Another program is using the player's connection. Close other Android or phone tools on this computer. If adb "
    "runs on this computer, run adb kill-server. Then unplug the player and turn it off. Wait 10 s, then hold Play "
    "and Volume Down while you connect the cable. Keep holding them until you are told to let go.";
const char* const kA30LetGo = "The player is in download mode. You can let go of the buttons.";
const char* const kA30LetGoStop = "You can let go of the buttons.";
const char* const kA30SetOwn = "Is the backup in {0} from the player you are restoring?";
const char* const kA30FinishOffer =
    kA40Ships ? "An install of funeOS on an NW-A30, NW-A40 or NW-A50 series player was interrupted. Finish it now, "
                "with the player in download mode?"
              : "An install of funeOS on an NW-A30 or NW-A50 series player was interrupted. Finish it now, with the "
                "player in download mode?";
const char* const kA30PickUnit = "This computer has records of more than one player. Is it this one: {0}?";
const char* const kA30UnitAsk = "Which player are you restoring?";
const char* const kA30UnitNone = "None of these";
const char* const kA30Package = "The download mode driver just installed ({0}) also serves other MediaTek devices in "
                                "download mode, and Windows keeps it and its certificate. To remove it: Device "
                                "Manager, or pnputil /delete-driver {0} /uninstall from an administrator's prompt.";
const char* const kA30Awake =
    "The installer could not keep this computer awake ({0}). Run the installer again.";
const char* const kA30BatteryAsk = "Is the player's battery at {0} % or more?";
const char* const kA30BatteryDark =
    "Charge the player on a USB charger first: the installer needs its battery at {0} % or more. Is it charged?";
const char* const kA30Charge = "Charge the player, then run the installer again.";
const char* const kA30EraseAsk = "Installing funeOS erases the player's internal storage, music included. Copy your "
                                 "files off the player first. Updating funeOS keeps them.";
const char* const kA30RestoreAsk =
    "Sony's firmware comes back. If the internal storage holds funeOS's data, it is erased, music included.";
const char* const kA30RestoreAskEarlier = "The player's earlier firmware comes back from the backup. If the internal "
                                          "storage holds funeOS's data, it is erased, music included.";
const char* const kA30RestoreOther = "The backup in {0} is from another player. The Sony firmware from that backup "
                                     "goes on this player, and the rest of this player stays as it is.";
const char* const kA30RestoreOtherMod = "This player runs firmware other than Sony's. The backup in {0} is from "
                                        "another player. Nothing was written to the player.";
const char* const kA30SpaceFirst =
    "The backup needs {0} GB free on {1} (now {2} GB). Free space on that drive, or {3}.";
const char* const kA30RoomFirst = "The free space on {0} did not read ({1}). {2}.";
const char* const kFolderNoPath = "The installer cannot turn {0} into a full path. {1}.";
const char* const kFolderOther = "{0} holds the backup of another player. {1}.";
const char* const kFolderSaveFailed = "{0} could not be saved. Free space on that drive, or {1}.";
const char* const kFolderSaveDenied =
    "{0} could not be saved: the installer cannot limit that folder to your account. {1}.";
const char* const kFolderUnread = "{0} cannot be read. {1}.";
const char* const kFolderOffline = "{0} cannot be read. Connect the drive it is on, then try again, or {1}.";
const char* const kA30NoSetFirst =
    "No complete backup of this player's Sony firmware was found. {0}.";
const char* const kA30SetBadFirst = "The backup in {0} cannot restore this player ({1}). {2}.";
const char* const kA30BootDownload =
    "The player is in download mode. Unplug it and hold Power until the WALKMAN logo appears. Then connect the cable.";
const char* const kA30NotStarted = "The player did not start funeOS. If it is dark, hold Power until the WALKMAN logo "
                                   "appears. If it shows FORMAT, choose it. If it stays dark, {0}. After that, {1}.";
const char* const kA30NotStartedSony =
    "The player did not start Sony's firmware. If it stays dark, hold Power until the WALKMAN logo appears, then {0}.";
const char* const kA30NotStartedEarlier = "The player did not start its earlier firmware. If it stays dark, hold Power "
                                          "until the WALKMAN logo appears, then {0}.";
const char* const kA30StartedFuneos = "funeOS started on the player.";
const char* const kA30StartedVersion = "funeOS {0} started on the player.";
const char* const kA30StartedSony = "Sony's firmware started on the player. The backup it came from is in {0}. Keep a "
                                    "second copy of that folder.";
const char* const kA30StartedEarlier = "The player's earlier firmware started. The backup it came from is in {0}. "
                                       "Keep a second copy of that folder.";
const char* const kA30NoEnd =
    "The player's download mode did not end. First unplug it and hold Power until the WALKMAN logo appears.";
const char* const kA30NoEndCut = "The player's download mode did not end. Unplug it and leave it off.";
const char* const kA30Off = "The player is turning off. To start it, hold Power until the WALKMAN logo appears.";
const char* const kA30OffCut = "The player is turning off. Unplug it and leave it off.";
const char* const kA30TurningOff = "The player is turning off.";
const char* const kA30CableIn = "Keep the cable in.";
const char* const kA30BackupCut = "An install of funeOS on this player was interrupted. Run install to finish it, or "
                                  "restore sony to put Sony's firmware back, then back it up.";
const char* const kA30RestoreCut =
    "A restore of Sony's firmware on this player was interrupted. To finish it, {1}. After that, {0}.";
const char* const kA30CutUnread = "An install of funeOS on this player was interrupted, and the installer's record "
                                  "does not name the funeOS version it used. To put Sony's firmware back, {0}. After "
                                  "that, {1}.";
const char* const kA30CutRelease = "An install of funeOS {0} on this player was interrupted. To finish it, the "
                                   "installer needs that {1}: {2} To put Sony's firmware back instead, {3}.";
const char* const kA30BackupFuneos =
    "This player runs funeOS, and a backup saves Sony's firmware only. This player's Sony backup is the one made at "
    "install.";
const char* const kA30CidTwice = "The player's two copies of its eMMC CID do not match.";
const char* const kA30OtherUnit =
    "The player in download mode is not the one the installer started with. Run the installer again.";
const char* const kA30NoBackupHere = "No record of a backup of this player was found. {0}.";
const char* const kA30NotModel =
    kA40Ships ? "This player is not an NW-A30, NW-A40 or NW-A50 series player, the models this installer supports."
              : "This player is not an NW-A30 or an NW-A50 series player, the models this installer supports.";
const char* const kA30NotLayout =
    kA40Ships ? "This player's internal storage does not match an NW-A30, NW-A40 or NW-A50 series player. Nothing was "
                "written to the player."
              : "This player's internal storage does not match an NW-A30 or an NW-A50 series player. Nothing was "
                "written to the player.";
const char* const kA30SeriesUnknown =
    "This player's NW-A series could not be read. Nothing was written to the player.";
const char* const kA30SmallContents =
    "This player's internal storage is smaller than Sony's firmware needs on a {0} GB player. Nothing was written to "
    "the player.";
const char* const kA30OtherModel =
    "The player is not the model this computer has on record for it. Run the installer again.";
const char* const kA30OtherSeries =
    "This is an {0} series player, not the {1} series you picked. {2}, and pick the {0} series.";
const char* const kA30Cm4Unproven = "The firmware of this player's audio processor is a version funeOS has not been "
                                    "tested with (sha256 {0}). A backup of the player's firmware is in {1}.";
const char* const kA30ReadFailed =
    "Part of the player's {0} did not read ({1}). Run the installer again.";
const char* const kA30ReadCut =
    "Part of the player's {0} did not read ({1}). Run the installer again to finish or to restore Sony's firmware.";
const char* const kA30RestoreRead = "Part of the player's {0} did not read ({1}). {2}.";
const char* const kA30ReadTwice =
    "Part of the player's firmware read differently twice. Run the installer again.";
const char* const kA30SaveFailed =
    "{0} could not be saved. Nothing was written to the player. Free space on that drive, or {1}.";
const char* const kA30SaveDenied =
    "{0} could not be saved: the installer cannot limit that folder to your account. Nothing was written to the "
    "player. {1}.";
const char* const kA30OtherFolder = "{0} holds the backup of another player. {1}.";
const char* const kA30Space =
    "The backup needs {0} GB free on {1} (now {2} GB). Free space on that drive, or {3}.";
const char* const kA30Copying = "Backing up the player's firmware: {0} of {1} MB. Keep the cable in.";
const char* const kA30BackupDone = "The backup is in {0}. Nothing was written to the player.";
const char* const kA30BackupKept =
    "The player reads the same as the backup in {0}, which stays as it is. Nothing was written to the player.";
const char* const kA30Unconfirmed =
    "The installer did not confirm {0} before download mode. Run the installer again.";
const char* const kA30SetBadCut = "The backup in {0} changed since it was made ({1}). Put that folder back as it was, "
                                  "then run the installer again to finish or to restore Sony's firmware.";
const char* const kA30ReleaseCut =
    "{0} changed since it was checked ({1}). Put the whole file there, then {2} to finish, or {3}.";
const char* const kA30Erased = "The player's internal storage was erased. To format it, {0}.";
const char* const kA30Checking = "Checking the backup in {0}.";
const char* const kA30SetBad = "The backup in {0} changed since it was made ({1}). Put that folder back as it was, "
                               "then run the installer again.";
const char* const kA30NoRecordCut = "The installer's record does not name this player's backup. To put Sony's "
                                    "firmware back, {0}. After that, {1}.";
const char* const kA30ReleaseChanged =
    "{0} changed since it was checked ({1}). Put the whole file there, then {2}.";
const char* const kA30Reading = "Reading the player's firmware: {0} of {1} MB. Keep the cable in.";
const char* const kA30HeadsRead = "Checking which firmware the player runs: {0} of {1} MB. Keep the cable in.";
const char* const kA30Writing = "Writing funeOS to the player: {0} of {1} MB. Keep the cable in.";
const char* const kA30WritingBack = "Writing the player's earlier firmware back: {0} of {1} MB. Keep the cable in.";
const char* const kA30Restoring = "Writing Sony's firmware to the player: {0} of {1} MB. Keep the cable in.";
const char* const kA30RolledBack = "Writing funeOS stopped ({0}). The player's earlier firmware was written back and "
                                   "checked. Run the installer again.";
const char* const kA30BackFinished =
    "The player's earlier firmware was written back and checked. Run the installer again.";
const char* const kA30BackFailed =
    "Writing funeOS stopped ({0}), and the player's earlier firmware did not go back whole. {1}.";
const char* const kA30BackCut = "The player's earlier firmware did not go back whole ({0}). {1}.";
const char* const kA30WriteNone = "Writing funeOS stopped ({0}). Run the installer again.";
const char* const kA30WriteStopped =
    "Writing funeOS stopped ({0}). Run the installer again to finish or to restore Sony's firmware.";
const char* const kA30RestoreStopped = "Writing Sony's firmware stopped ({0}). {1}.";
const char* const kA30RestoreStoppedEarlier = "Writing the player's earlier firmware back stopped ({0}). {1}.";
const char* const kA30TriesOut = "Writing part of the player's firmware failed twice, so it is not written again. "
                                 "{0}.";
const char* const kA30RestoreTries = "Writing part of the player's storage failed twice in this restore. {0}.";
const char* const kA30ResumeSony = "The player holds Sony's firmware. {0}";
const char* const kA30RestoreNewer = "The player holds a newer Sony firmware than the backup.";
const char* const kA30RestoreChanged = "The player's firmware changed since the backup in {0} was made. Nothing was "
                                       "written to the player.";
const char* const kA30NoFat =
    "The installer could not prepare the internal storage's FAT32 ({0}).";
const char* const kA30Installed = "The player is turning off. To start it, hold Power until the WALKMAN logo appears. "
                                  "The first start after an install prepares its storage. Do not hold Power while it "
                                  "does. If the screen stays dark, hold Power again until the WALKMAN logo appears.";
const char* const kA30Updated =
    "funeOS is updated. The player is turning off. To start it, hold Power until the WALKMAN logo appears.";
const char* const kA30PutOn =
    "funeOS {0} is installed. The player is turning off. To start it, hold Power until the WALKMAN logo appears.";
const char* const kA30Restored = "Sony's firmware is back on the player. The player is turning off. To start it, hold "
                                 "Power until the WALKMAN logo appears. The backup it came from is in {0}. Keep a "
                                 "second copy of that folder.";
const char* const kA30RestoredEarlier = "The player's earlier firmware is back. The backup it came from is in {0}. "
                                        "Keep a second copy of that folder.";
const char* const kA30Table = kA40Ships ? "The installer's NW-A30, NW-A40 and NW-A50 data did not read ({0})."
                                         : "The installer's NW-A30 and NW-A50 data did not read ({0}).";
const char* const kA30StateFuneos = "funeOS is on the player.";
const char* const kA30StateSony = "Sony's firmware is on the player.";
const char* const kA30StateBack = "The player holds its earlier firmware again.";
const char* const kA30StateCut = "The player's firmware was partly written. The player may not start.";
const char* const kDX160Lost =
    "The connection to the player was lost. Connect it again, then run the installer again.";
const char* const kDX160LostWriting = "The connection to the player was lost while writing. Connect it again, then run "
                                      "the installer again to finish or to restore iBasso's firmware.";
const char* const kDX160Layout =
    "This is not an iBasso DX160, or its storage layout is one the installer does not know.";
const char* const kDX160Replug = "Disconnect the cable and connect it again, then run the installer again.";
const char* const kDX160Recovery = "If the player shows Android's recovery menu, choose Reboot system now there. To "
                                   "install without Android, turn it off, then hold Play, connect the cable, and keep "
                                   "holding Play until this page moves on.";
const char* const kDX160Restarts = "Android is restarting its USB.";
const char* const kDX160AndroidAdb = "USB debugging is in Android's Developer options. If Developer options is not in "
                                     "Settings, open About in Settings and tap Build number 7 times first";
const char* const kDX160EitherAdb = "In funeOS: Settings > connect > USB DEBUGGING: ON. In Android, it is in "
                                    "Developer options. If Developer options is not in Settings, open About in "
                                    "Settings and tap Build number 7 times first";
const char* const kDX160ToLoader = "The player is restarting. The screen may stay dark.";
const char* const kDX160NotLoader = "The player did not restart for the installer.";
const char* const kDX160NotLoaderCut = "The player did not restart for the installer. Run the installer again to "
                                       "finish or to restore iBasso's firmware.";
const char* const kDX160RootStop =
    "This player's Android did not give the installer root access. To install without copying the player's files to "
    "this computer, turn it off and run install again. Then hold Play, connect the cable, and keep holding Play until "
    "the page moves on.";
const char* const kDX160KeptRoot = "Android kept the root access the installer turned on. Restart the player, then run "
                                   "install again.";
const char* const kDX160OtherUnit =
    "This is a different DX160 from the one the installer started with. Connect that one.";
const char* const kDX160OtherChosen =
    "This is a different DX160 from the one you chose. Connect that one.";
const char* const kDX160Maskrom = "The player is in its chip's own USB mode, which the installer does not use. Unplug "
                                  "it and keep the report.";
const char* const kDX160FwOld =
    "This player runs iBasso firmware {0}. Update it with iBasso's updater to {1}, then run install again.";
const char* const kDX160FwUnknown =
    "This player runs iBasso firmware {0}, which this installer does not know (it knows {1}).";
const char* const kDX160StockUnknown =
    "This player's iBasso firmware is not one this installer knows (it knows {0}).";
const char* const kDX160FuneosFw =
    "This player's funeOS was installed over an iBasso firmware this installer does not know (it knows {0}).";
const char* const kDX160BootBad =
    "This release cannot start on this player with iBasso firmware {0}.";
const char* const kDX160BootBadOver = "This release cannot start on this player, whose funeOS was installed over "
                                      "iBasso firmware {0}.";
const char* const kDX160Logo = "The installer cannot put the funeOS startup logo on this player.";
const char* const kDX160BootBadCut =
    "This release cannot start on this player with iBasso firmware {0}. Run the installer again with a whole copy of "
    "the same dx160.upt to finish, or to restore iBasso's firmware.";
const char* const kDX160BootBadOverCut =
    "This release cannot start on this player, whose funeOS was installed over iBasso firmware {0}. Run the installer "
    "again with a whole copy of the same dx160.upt to finish, or to restore iBasso's firmware.";
const char* const kDX160LogoCut = "The installer cannot put the funeOS startup logo on this player. Run the installer "
                                  "again to finish or to restore iBasso's firmware.";
const char* const kDX160Holds = "The player holds {0}, not what it showed earlier. Run install again.";
const char* const kDX160NoSet = "No complete backup of this player's iBasso firmware was found. Choose the folder that "
                                "holds its backup.";
const char* const kDX160SetTooBig = "The internal storage in this backup is larger than the player's internal "
                                    "storage. Choose a folder with a backup that fits.";
const char* const kDX160NoKey = "The installer could not read this player's storage ID.";
const char* const kDX160BatteryAsk = "Is the player's battery at {0} % or more?";
const char* const kDX160NoFiles = "The player's files can be copied only while it runs Android.";
const char* const kDX160EraseAsk = "funeOS replaces Android on the player. The player's internal storage is erased, "
                                   "music and apps included. The files you chose are copied to this computer first. "
                                   "Erase and go on?";
const char* const kDX160EraseNoFiles = "funeOS replaces Android on the player. The player's internal storage is "
                                       "erased, music and apps included. No files were copied from this player. Erase "
                                       "and go on?";
const char* const kDX160PickUnit = "Is the player you are connecting this one: {0}?";
const char* const kDX160BackInLoader =
    "funeOS did not start. The player came back to the installer. {0}, then install again, and keep the report.";
const char* const kDX160InRecovery =
    "funeOS did not start. The player shows Android's recovery. {0}, then install again, and keep the report.";
const char* const kDX160FirstStart = "funeOS is starting on the player. On its first start it prepares its storage. If "
                                     "its screen stays dark, run install again.";
const char* const kDX160Starts = "The player holds this funeOS, which is starting now.";
const char* const kDX160Restarting = "The player is restarting into {0}. Keep the cable in.";
const char* const kDX160CutRelease = "An install of funeOS {0} on this player was interrupted. Put that dx160.upt "
                                     "beside the installer to finish it, or restore iBasso's firmware.";
const char* const kDX160RestoreCut =
    "A restore of iBasso's firmware on this player was interrupted. To finish it, {0}.";
const char* const kDX160AsItWas = "The player holds iBasso's firmware as it was. Run install again.";
const char* const kDX160RestoreAsk = "iBasso's firmware comes back. funeOS and its data on the player are erased.";
const char* const kDX160CopyBack = "Android starts as new. Copy your files back from {0}.";
const char* const kDX160OtherSet = "This backup is from another DX160 ({0}). Only its iBasso firmware is used. Use it?";
const char* const kDX160NoLogoBack = "The installer could not put iBasso's startup logo back, so the player keeps the "
                                     "startup logo it has now.";
const char* const kDX160AndroidStarts =
    "Android is starting on the player. Android's first start after a restore takes a few minutes.";
const char* const kDX160Restored = "iBasso's firmware is back on the player. The backup it came from is in {0}. Keep a "
                                   "second copy of that folder.";
const char* const kDX160RestoreNotStarted = "Android did not start on the player. {0}, and keep the report.";
const char* const kDX160MiscKept = "One part of the backup holds a command to start Android's recovery, so the "
                                   "installer left that part out. If the player starts in Android's recovery, choose "
                                   "Reboot system now there.";
const char* const kDX160MiscUnread = "One part of the backup did not read as it was saved, so the installer left "
                                     "that part out. If the player starts in Android's recovery, choose Reboot "
                                     "system now there.";
const char* const kDX160Framing = "The connection to the player failed ({0}). Disconnect the cable and connect it "
                                  "again, then run the installer again.";
const char* const kDX160ReadFailed =
    "Part of the player's storage did not read ({0}). Run the installer again.";
const char* const kDX160ReadCut =
    "Part of the player's storage did not read ({0}). Run the installer again to finish or to restore iBasso's "
    "firmware.";
const char* const kDX160ReadTwice =
    "Part of the player's storage read differently twice. Run the installer again.";
const char* const kDX160TriesOut = "Writing part of the player's storage failed twice, so it is not written again. "
                                   "{0}.";
const char* const kDX160RestoreTries = "Writing part of the player's storage failed twice in this restore. {0}.";
const char* const kDX160SetBadCut = "The backup in {0} changed since it was made ({1}). Put that folder back as it "
                                    "was, then run the installer again to finish or to restore iBasso's firmware.";
const char* const kDX160NoRecordCut = "The installer's record does not name this player's backup. To put "
                                      "iBasso's firmware back, {0}. After that, {1}.";
const char* const kDX160LogoOther = "The startup logo the installer would write now is not the one it started writing "
                                    "to the player. To put iBasso's firmware back, {0}. After that, {1}.";
const char* const kDX160WriteStopped = "Writing funeOS stopped ({0}). Run the installer again to finish, or {1}.";
const char* const kDX160RestoreStopped = "Writing iBasso's firmware stopped ({0}). {1}.";
const char* const kDX160Restoring = "Writing iBasso's firmware to the player: {0} of {1} MB. Keep the cable in.";
const char* const kDX160StateIbasso = "iBasso's firmware is on the player.";

const char* gate_name(Gate g)
{
    for (const Row& r : kRows)
        if (r.g == g)
            return r.name;
    return "";
}

std::string fill(const std::string& text, const std::vector<std::string>& args)
{
    std::string t;
    for (size_t i = 0; i < text.size(); i++) {
        size_t end = text[i] == '{' ? text.find('}', i) : std::string::npos, n = 0;
        bool num = end != std::string::npos && end > i + 1 && end - i <= 4;
        for (size_t k = i + 1; num && k < end; k++) {
            num = text[k] >= '0' && text[k] <= '9';
            n = n * 10 + (size_t)(text[k] - '0');
        }
        if (num && n < args.size()) {
            t += args[n];
            i = end;
            continue;
        }
        t += text[i];
    }
    return t;
}

std::string gate_text(Gate g, const std::vector<std::string>& args)
{
    for (const Row& r : kRows)
        if (r.g == g)
            return fill(r.text, args);
    return "";
}

}
