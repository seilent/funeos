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
     "fingerprint ends in {0}. If the player does not ask, disconnect the cable and connect it again."},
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
     "REBOOT, then RECOVERY. REBOOT is hidden during USB storage or a card format. Then wait on this page."},
    {Gate::UsbDebug, "G_USB_DEBUG",
     "On the player: Settings > connect > USB DEBUGGING: ON. If Settings does not open, hold the power key and choose "
     "REBOOT, then RECOVERY.\nThe player can also be updated from its microSD card: Settings > system > ABOUT > UPDATE "
     "FIRMWARE."},
    {Gate::Reconnect, "G_RECONNECT", "Disconnect the cable and connect it again."},
    {Gate::PowerOff, "G_POWER_OFF", "Turn the player off, then turn it on again."},
    {Gate::RestoreUnit, "G_RESTORE_UNIT",
     "On the player: Settings > System > restore android storage, then erase and restore."},
    {Gate::DevLock, "G_DEVLOCK", "Another tool is working on the player. Wait for it or close it."},
    {Gate::Busy, "G_BUSY",
     "Another program is using the player's connection. Close other Android or phone tools on this computer, then "
     "disconnect the cable and connect it again. If adb runs on this computer, run adb kill-server."},
    {Gate::Udev, "G_UDEV",
     "Run once: {0}, then connect the player again."},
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
    {Gate::M500Adb, "G_M500_ADB", "Connect the player with USB debugging on. {0}."},
    {Gate::NotM500, "G_NOT_M500", "This is not a HiBy M500."},
    {Gate::Wait, "", "{0}"},
};

}

const char* const kKeepAwake = "Keep this computer awake and its lid open while it works.";
const char* const kPcBattery = "This computer's battery is under {0} %. Connect its charger.";
const char* const kDriverCli = "Windows needs a driver for USB debugging. Type yes below, then select Yes in the "
                               "Windows prompt. A standard account needs an administrator's password here.";
const char* const kDriverMode =
    "Windows has no driver for this USB mode. On the player: Settings > connect > USB MODE: CHARGE.";
const char* const kDriverLoader =
    "Windows needs a driver for the player in bootloader mode. Select Install driver, then Yes in the Windows prompt. "
    "A standard account needs an administrator's password here.";
const char* const kDriverDownload =
    "Windows needs a driver for the player in download mode. Other MediaTek devices in download mode use the driver "
    "too, and Windows keeps it and its certificate. Select Install driver, then Yes in the Windows prompt. A standard "
    "account needs an administrator's password here. Once the driver is installed, unplug the player and turn it off. "
    "Wait 10 s, then hold Play and Volume Down while you connect the cable. Keep holding them until you are told to "
    "let go.";
const char* const kDriverRk =
    "Windows needs a driver to read and write the player's storage. Other Rockchip devices that connect the same way "
    "use the driver too, and Windows keeps it and its certificate. Select Install driver, "
    "then Yes in the Windows prompt. A standard account needs an administrator's password here.";
const char* const kDX160Package = "The driver for the player ({0}) was just installed. Other Rockchip devices that "
                                  "connect the same way use it too. Windows keeps it and its certificate. To remove it: "
                                  "Device Manager, where the player shows as \"DX160 loader mode\", or pnputil "
                                  "/delete-driver {0} /uninstall from an administrator's prompt.";
const char* const kDX160PlayHold =
    "Turn the player off. Hold Play, connect the cable, and keep holding Play until the next step shows.";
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
const char* const kUnplugged = "The player was disconnected. Connect it again to go on where you were.";
const char* const kPutCard = "Put a microSD card in the player.";
const char* const kCardBack =
    "The microSD card changed after funeOS was copied to it. Put that card back in the player.";
const char* const kCardSpace =
    "The microSD card in the player needs {0} MB free (now {1} MB). Free space on it, then {2}.";
const char* const kCardCopying = "Copying funeOS to the player's microSD card: {0} of {1} MB.";
const char* const kFilesCopying = "Backing up the player's internal storage: {0} of {1} MB.";
const char* const kInternalFull = "The player's internal storage holds more files than can be backed up. "
                                  "Copy your files to this computer yourself. Then {0}, and choose not to back up the "
                                  "internal storage.";
const char* const kPartsCopying = "Backing up the player's partitions: {0} %. Leave the player on its waiting screen.";
const char* const kCardNotCopied = "The funeOS files did not copy to the microSD card ({0}). {1}";
const char* const kCardNoWrite = "The player cannot write to its microSD card. {0}";
const char* const kCardNoVolume =
    "The microSD card in the player is not formatted as FAT32 or exFAT. Put a microSD card formatted as FAT32 in the "
    "player, then {0}.";
const char* const kCardExfat =
    "funeOS was not copied to the player's microSD card because the card is formatted as exFAT. Put the card in a card "
    "reader on this computer, copy {2} from {0} to the card's top folder, put the card back in "
    "the player and {1}.";
const char* const kCardSmall =
    "The microSD card in the player holds {1} MB, and funeOS needs {0} MB. Put a bigger microSD card in the player, "
    "then {2}.";
const char* const kCardUnmounted =
    "funeOS was not copied to the player's microSD card because the card does not open on the player. Hold the "
    "player's power key and choose REBOOT, then RECOVERY. With POWER MENU off, choose Settings > power > REBOOT, then "
    "RECOVERY. When the recovery menu shows, {0}: funeOS is copied to the card from there. If the card still does "
    "not open, put it in a card reader on this computer and check that it is formatted as FAT32 or exFAT.";
#ifdef _WIN32
const char* const kCardCheckFirst =
    "funeOS was not copied to the player's microSD card because the card needs a check first. Put the card in a card "
    "reader on this computer and find its drive letter in File Explorer. Right-click Command Prompt in the Start "
    "menu and select Run as administrator. Run chkdsk <the card's letter>: /f to check and repair the card. Then copy "
    "{2} from {0} to the card's top folder, put the card back in the player and {1}.";
#else
const char* const kCardCheckFirst =
    "funeOS was not copied to the player's microSD card because the card needs a check first. Put the card in a card "
    "reader on this computer. Find the card's partition with lsblk, by the card's size. Unmount it with sudo umount "
    "/dev/<card partition>. Only then run sudo fsck.vfat -a /dev/<card partition> to check and repair the card. Then "
    "mount the card, copy {2} from {0} to its top folder, put the card back in the player and "
    "{1}.";
const char* const kCardCheckFirstExfat =
    "funeOS was not copied to the player's microSD card because the card needs a check first. Put the card in a card "
    "reader on this computer. Find the card's partition with lsblk, by the card's size. Unmount it with sudo umount "
    "/dev/<card partition>. Only then run sudo fsck.exfat -p /dev/<card partition> to check and repair the card. Then "
    "mount the card, copy {2} from {0} to its top folder, put the card back in the player and "
    "{1}.";
#endif
const char* const kPinKept = "This install goes on with funeOS {0}, the version it started with.";
const char* const kPinDropped = "The install of funeOS {0} started before is replaced by funeOS {1}.";
const char* const kPinRefused =
    "This install started with funeOS {0}, which cannot be installed from here. {1}, then install again.";
const char* const kPinMissing = "funeOS {0}, the version this install started with, is not on this computer yet. {1} "
                                "to get it.";
const char* const kPinNotInFolder = "funeOS {0}, the version this install started with, is not in {1}. {2}";
const char* const kNotDownloaded = "funeOS did not download ({0}). {1}";
const char* const kServerBusy = "the server is busy";
const char* const kBusyAgain = "The server is busy. Trying again in {0} seconds.";
const char* const kLostAgain = "The connection was lost. Trying again in {0} seconds.";
const char* const kTryingAgain = "Trying again.";
const char* const kNoAnswer = "No answer from the server for {0} seconds.";
const char* const kInstallerOutdated = "This installer is out of date: the new version is at {0}.";
const char* const kVersionAsk = "Which funeOS version?";
const char* const kVersionNewest = "{0} ({1}), newest";
const char* const kVersionRow = "{0} ({1})";
const char* const kVersionOff = "funeOS {0} is not available for this player. Available: {1}.";
const char* const kPutsVersion = "The player gets funeOS {0}.";
const char* const kUpFromTo = "Updating funeOS {0} to {1}.";
const char* const kUpToOlder = "Replacing funeOS {0} with the older {1}.";
const char* const kUpNews = "What's new:";
const char* const kUpNewest = "funeOS {0} is already on the player.";
const char* const kUpAgain = "funeOS {0} is already on the player.{1} Settings, logins and music stay.";
const char* const kUpNeedsCard = " A microSD card is needed to install it again.";
const char* const kUpNeedsDownload = " The player has to start in download mode to install it again.";
const char* const kUpAgainDark = " If the player does not start, install it again.";
const char* const kA30NewerAgain =
    "If the player does not start, install funeOS {0} again with the newest installer.";
const char* const kUpNoDebug =
    "The funeOS version on the player cannot be checked with USB DEBUGGING off.";
const char* const kA30NoDebug =
    "With USB DEBUGGING off, the funeOS version on the player is checked in download mode.";
const char* const kOwnChecks = "The player is checking funeOS. Keep the cable in.";
const char* const kOwnTakingBack = "Canceling the update. Keep the cable in.";
const char* const kOwnTurnOn =
    "The player turns off, then on again to install funeOS. If it is still off after a minute, turn it on. Keep the "
    "cable in.";
const char* const kOwnStaysOn = "The player did not turn off. Turn it off and on again, then {0}.";
const char* const kOwnOther = "This is another player. Connect the first one again.";
const char* const kOwnRefused = "The update did not start on the player ({0}). {1} to try again.";
const char* const kOwnDownload = "The player cannot install this update by itself, so download mode is used.";
const char* const kOwnNotDone = "funeOS {0} was not installed. The player still has funeOS {1}. {2} to try again.";
const char* const kOwnUnseen = "funeOS has not started yet. If the player is off, turn it on, then {0}.";
const char* const kOwnStateArmed = "funeOS can still be installed when the player starts.";
const char* const kUpOlderPlain = "The player has funeOS {0}, which is newer than {1}.";
const char* const kUpOlder =
    "The player has funeOS {0}, which is newer than {1}. Older versions can be installed from the player's microSD "
    "card: Settings > system > ABOUT > UPDATE FIRMWARE.";
const char* const kUpRoom =
    "The player's internal storage needs {0} MB free for the update (now {1} MB). Free space on it, then {2}.";
const char* const kUpRefused =
    "The update did not start on the player ({0}). {1} to install funeOS with a microSD card.";
const char* const kUpInstalling = "The player is installing funeOS and restarts on its own. Keep the cable in.";
const char* const kUpWriting = "The player is still writing to its storage.";
const char* const kUpOther = "The player is busy with another update. Restart the player, then {0}.";
const char* const kUpNotDone =
    "funeOS {0} was not installed. The player still has funeOS {1}. {2} to install it with a microSD card.";
const char* const kUpInMenu =
    "funeOS {0} was not installed, and the player shows its recovery menu. {1} to install it with a microSD card.";
const char* const kUpAndroid =
    "funeOS did not start, and the player went back to Android. {0} to install funeOS again.";
const char* const kUpLoader = "The player is in its bootloader. Restart it, then {0}.";
const char* const kUpUnseen =
    "The player restarted to install funeOS, but funeOS has not started after 15 minutes. Hold the power key until the "
    "player restarts, then {0}.";
const char* const kUpStateAndroid = "Android runs on the player.";
const char* const kUpStateMenu = "The player is in its recovery menu.";
const char* const kCardCheck = "The player is checking its microSD card.";
const char* const kInstalling = "The player is installing funeOS.";
const char* const kCharging = "The player is charging. Leave the cable in.";
const char* const kSettingUp = "The player is setting up funeOS. Finish on the player.";
const char* const kHandOff =
    "The computer part is done. You can disconnect the cable now.\nOn the player (volume keys move, the power key "
    "chooses): INSTALL FUNE, then YES.\nAfter the restart, tap, or move with the volume keys and press the play "
    "key: INTERNAL STORAGE and the size funeOS gets, SET UP STORAGE, then YES. The player restarts twice into funeOS "
    "and can stay on the SONY logo for a few minutes.\nTo stop, choose BOOT ANDROID. If the player starts Android, "
    "{0}.";
const char* const kHandOffReinstall =
    "The computer part is done. You can disconnect the cable now.\nOn the player (volume keys move, the power key "
    "chooses): INSTALL FUNE, then YES. funeOS starts only then. The player restarts into funeOS.\nTo stop, choose "
    "BOOT ANDROID. If the player starts Android, {0}.";
const char* const kStateHanded = "Waiting for INSTALL FUNE on the player. Android stays on the player.";

const char* const kStopOutsideUpdate = "Android was updated on this player since the installer last ran; {0}.";
const char* const kStopWentBack =
    "funeOS did not start, and the player went back to Android. {0} to try once more.";
const char* const kStopWentBackAgain = "funeOS could not start on this player. Android works as before.";
const char* const kStopNotInstalled =
    "funeOS was not installed, and the player went back to Android. {0} to try once more.";
const char* const kStartsOver = "{0}, so the install starts over.";
const char* const kOldJournal = "You started this install with an older installer";
const char* const kOutsideUpdate = "Android was updated on this player since you last ran the installer";
const char* const kStopNotYet = "funeOS is not installed yet. Choose BOOT ANDROID on the player.";
const char* const kVersionNote =
    "funeOS has not been tested with Sony software version {0}. It can be installed, but some features may not work.";
const char* const kModelNote =
    "Android on this player is for a different NW-A105 model than when you last ran the installer. The data for that "
    "model is used.";
const char* const kBootRecordNote = "The player's boot record did not read, so the number of start attempts "
                                    "funeOS has left is unknown. The install goes on, and Android may start the next "
                                    "time the player restarts.";
const char* const kStopCrashNet = "funeOS does not start on the player.";
const char* const kOneCopyReplaced = "funeOS replaces one of the player's two Android systems; Android stays on the "
                                     "other. The partition table is saved on this computer either way.";
const char* const kEraseAsk = "{0} erases the player's internal storage and Android's settings.";
const char* const kNoLockedRestore =
    "Relocking the bootloader is not available: this Android is not a known version.";
const char* const kStockCopyNote =
    "The parts funeOS needs from Android were not copied, so some features may not work.";
const char* const kStockPartsNote =
    "funeOS has not been tested with the Sony software on this player, so some features may not work.";
const char* const kStartScreenKept =
    "There is no backup of Sony's boot logo on this computer. The fune logo may stay on the player.";
const char* const kStartScreenRefused =
    "Sony's boot logo could not be restored. The fune logo may stay on the player.";
const char* const kStartScreenSony =
    "funeOS is still on the player, with Sony's boot logo. To use the fune boot logo, choose SETTINGS, then BOOT LOGO "
    "in the recovery menu.";
const char* const kGlNote = "funeOS runs without its graphics support, so animations may not be smooth.";
const char* const kStopRelockPart =
    "This Android is not a known version, so the bootloader cannot be relocked. {0} instead.";
const char* const kStopRelockOld = "funeOS on the player is too old to check Android. {0} again, then {1}.";
const char* const kAndroidUnread = "Android on the player did not read. {0}";
const char* const kKeepConnected = "Do not turn the player off now. Keep it connected until this step ends.";
const char* const kA30Lost = "The connection to the player was lost. Unplug it, hold Power until the logo "
                             "appears, then run the installer again.";
const char* const kA30LostWriting = "The connection to the player was lost while writing. Unplug it and leave it off, "
                                    "then run the installer again to finish or to restore Sony's firmware.";
const char* const kA30LostWritingNoBand =
    "The connection to the player was lost while writing. Unplug it and leave it off, then run the installer "
    "again to finish.";
const char* const kA30LostCutNoBand =
    "The connection to the player was lost. Unplug it and leave it off, then run the installer again to finish.";
const char* const kA30LostCut = "The connection to the player was lost. Unplug it and leave it off, then run the "
                                "installer again to finish or to restore Sony's firmware.";
const char* const kA30NoSessionCutNoBand =
    "The player did not answer in download mode ({0}). Unplug it and leave it off, then run the installer again to "
    "finish.";
const char* const kA30NoRelease = "No funeOS release for this player was found ({0}). {1}";
const char* const kSigMissing =
    "No {1} found beside {0}. The funeOS version on the player needs both files. Put {1} there, then {2}.";
const char* const kA30ReleaseBad = "{0} failed its check ({1}). Put the whole file there, then {2}.";
const char* const kA30NoSession = "The player did not answer in download mode ({0}). Unplug it, hold Power until the "
                                  "logo appears, then run the installer again.";
const char* const kA30NoSessionCut = "The player did not answer in download mode ({0}). Unplug it and leave it off, "
                                     "then run the installer again to finish or to restore Sony's firmware.";
const char* const kA30OtherDevice = "Another MediaTek device is in download mode. Disconnect it.";
const char* const kA30Udev =
    "Run once: {0}, then unplug the player and turn it off. "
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
const char* const kA30Package = "The download mode driver ({0}) was just installed. Other MediaTek devices in download "
                                "mode use it too, and Windows keeps it and its certificate. To remove it: Device "
                                "Manager, or pnputil /delete-driver {0} /uninstall from an administrator's prompt.";
const char* const kA30Awake =
    "This computer could not be kept awake ({0}). Run the installer again.";
const char* const kA30BatteryAsk = "Is the player's battery at {0} % or more?";
const char* const kA30BatteryDark =
    "Charge the player on a USB charger first. Its battery must be at {0} % or more. Is it charged?";
const char* const kA30Charge = "Charge the player, then run the installer again.";
const char* const kA30EraseAsk = "Updating funeOS keeps your music and settings. Installing it on a player "
                                 "without funeOS erases the internal storage, music included. Copy your files off "
                                 "the player first.";
const char* const kA30EraseLate = "funeOS is not set up on the player in download mode. Installing it erases the "
                                  "player's internal storage, music included. To keep its files, stop and copy "
                                  "them off the player first.";
const char* const kA30RestoreAsk =
    "Restore Sony's firmware. funeOS's data on the internal storage is erased, music included.";
const char* const kA30RestoreAskEarlier = "Restore the player's earlier firmware from the backup. funeOS's data on the "
                                          "internal storage is erased, music included.";
const char* const kA30RestoreAskOlder =
    "Restore Sony's firmware from the backup, an older version than the newest this player held. funeOS's data on "
    "the internal storage is erased, music included.";
const char* const kA30RestoreAskUpdater =
    "This backup does not hold Sony's updater, and a firmware update from Sony could leave the player unable to start. "
    "A backup made before the first funeOS install holds it.";
const char* const kA30OlderNote = "You are putting back an older Sony firmware than this player had.";
const char* const kA30RestoreOther = "The backup in {0} is from another player. You put its Sony firmware on this "
                                     "player. Nothing else on this player changes.";
const char* const kA30RestoreOtherMod = "This player runs firmware other than Sony's. The backup in {0} is from "
                                        "another player. Nothing was written to the player.";
const char* const kA30SpaceFirst =
    "The backup needs {0} GB free on {1} (now {2} GB). Free space on that drive, or {3}.";
const char* const kA30RoomFirst = "The free space on {0} did not read ({1}). {2}.";
const char* const kFolderNoPath = "{0} is not a full path. {1}.";
const char* const kFolderOther = "{0} holds the backup of another player. {1}.";
const char* const kFolderSaveFailed = "{0} could not be saved. Free space on that drive, or {1}.";
const char* const kFolderSaveDenied =
    "{0} could not be saved: that folder could not be limited to your account. {1}.";
const char* const kFolderUnread = "{0} cannot be read. {1}.";
const char* const kFolderOffline = "{0} cannot be read. Connect the drive it is on, then try again, or {1}.";
const char* const kA30NoSetFirst =
    "No complete backup of this player's Sony firmware was found. {0}.";
const char* const kA30SetBadFirst = "The backup in {0} cannot restore this player ({1}). {2}.";
const char* const kA30BootDownload =
    "The player is in download mode. Unplug it and hold Power until the logo appears. Then connect the cable.";
const char* const kA30StartedFuneos = "funeOS started on the player.";
const char* const kA30StartedVersion = "funeOS {0} started on the player.";
const char* const kA30StartedSony =
    "Sony's firmware started on the player. The backup it came from is in {0}.";
const char* const kA30StartedEarlier =
    "The player's earlier firmware started. The backup it came from is in {0}.";
const char* const kA30NoEnd =
    "The player's download mode did not end. First unplug it and hold Power until the logo appears.";
const char* const kA30NoEndCut = "The player's download mode did not end. Unplug it and leave it off.";
const char* const kA30Off = "The player is turning off. To start it, hold Power until the logo appears.";
const char* const kA30OffCut = "The player is turning off. Unplug it and leave it off.";
const char* const kA30HungNext = "To get it working again, {0}.";
const char* const kA30TurningOff = "The player is turning off.";
const char* const kA30CableIn = "Keep the cable in.";
const char* const kA30BackupCutNoBand =
    "An install of funeOS on this player was interrupted. Run install to finish it.";
const char* const kA30BackupCut = "An install of funeOS on this player was interrupted. Run install to finish it, or "
                                  "restore sony to put Sony's firmware back, then back it up.";
const char* const kA30RestoreCut =
    "A restore of Sony's firmware on this player was interrupted. To finish it, {1}. After that, {0}.";
const char* const kA30CutRelease = "An install of funeOS {0} on this player was interrupted. To finish it, use that "
                                   "{1}: {2} To put Sony's firmware back instead, {3}.";
const char* const kA30CutReleaseNoBand =
    "An install of funeOS {0} on this player was interrupted. To finish it, use that {1}: {2}";
const char* const kA30BackupFuneos =
    "This player runs funeOS, and a backup saves Sony's firmware only. This player's Sony backup is the one made at "
    "install.";
const char* const kA30CidTwice = "The player's two copies of its eMMC CID do not match.";
const char* const kA30OtherUnit =
    "The player in download mode is not the one you started with. Run the installer again.";
const char* const kA30NoBackupHere = "No record of a backup of this player was found. {0}.";
const char* const kA30NotModel =
    kA40Ships ? "This player is not an NW-A30, NW-A40 or NW-A50 series player. Only these models are supported."
              : "This player is not an NW-A30 or an NW-A50 series player. Only these models are supported.";
const char* const kA30NotLayout =
    kA40Ships ? "This player's internal storage does not match an NW-A30, NW-A40 or NW-A50 series player. Nothing was "
                "written to the player."
              : "This player's internal storage does not match an NW-A30 or an NW-A50 series player. Nothing was "
                "written to the player.";
const char* const kA30NotLayoutWrote =
    kA40Ships ? "This player's internal storage does not match an NW-A30, NW-A40 or NW-A50 series player. Writing to "
                "it had already begun."
              : "This player's internal storage does not match an NW-A30 or an NW-A50 series player. Writing to it "
                "had already begun.";
const char* const kA30SeriesUnknown =
    "This player's series could not be read. Nothing was written to the player.";
const char* const kLogsBoard = kA40Ships ? "Logs can be saved only from the NW-A30, NW-A40 and NW-A50 series for now."
                                         : "Logs can be saved only from the NW-A30 and NW-A50 series for now.";
const char* const kA30SmallContents =
    "This player's internal storage is smaller than Sony's firmware needs on a {0} GB player. Nothing was written to "
    "the player.";
const char* const kA30OtherModel =
    "The player is not the model this computer has on record for it. Run the installer again.";
const char* const kA30OtherSeries =
    "This is an {0} series player, not the {1} series you picked. {2}, and pick the {0} series.";
const char* const kA30Cm4Note = "The firmware of this player's audio processor is a version not tested with funeOS, "
                                "so playback with the screen off may not work.";
const char* const kA30PickNote = "This player's series could not be read, so funeOS for the {0} series you picked is "
                                 "on it. If the player is of another series, funeOS may not work as it should.";
const char* const kA30MidNote = "This player's {0} GB storage is not the size Sony recorded, so it may have been "
                                "replaced.";
const char* const kA30SmallNote = "This player's internal storage is smaller than Sony's firmware needs on a {0} GB "
                                  "player, so you cannot restore Sony's firmware with this installer.";
const char* const kA30NoBandNote =
    "This player's internal storage is not a size on the installer's list, so it may have been replaced. You cannot "
    "restore Sony's firmware with this installer.";
const char* const kA30NoBandRestore =
    "You cannot restore Sony's firmware on this player with this installer: its internal storage is not a size on the "
    "installer's list. Nothing was written to the player.";
const char* const kA30NoRoom =
    "The part of this player's internal storage that holds music is too small for funeOS. Nothing was written to the "
    "player.";
const char* const kA30CutUnreadNote =
    "An install or update of funeOS on this player was interrupted, and the install record did not name the version. "
    "funeOS {0} was installed in its place.";
const char* const kA30CutNote =
    "An install of funeOS {0} on this player was interrupted. funeOS {1} was installed in its place.";
const char* const kA30ReadFailed =
    "Part of the player's {0} did not read ({1}). Run the installer again.";
const char* const kA30ReadCut =
    "Part of the player's {0} did not read ({1}). Run the installer again to finish or to restore Sony's firmware.";
const char* const kA30ReadCutNoBand =
    "Part of the player's {0} did not read ({1}). Run the installer again to finish.";
const char* const kA30RestoreRead = "Part of the player's {0} did not read ({1}). {2}.";
const char* const kA30ReadTwice =
    "Part of the player's firmware read differently twice. Run the installer again.";
const char* const kA30SaveFailed =
    "{0} could not be saved. Nothing was written to the player. Free space on that drive, or {1}.";
const char* const kA30SaveDenied =
    "{0} could not be saved: that folder could not be limited to your account. Nothing was written to the "
    "player. {1}.";
const char* const kA30OtherFolder = "{0} holds the backup of another player. {1}.";
const char* const kA30Space =
    "The backup needs {0} GB free on {1} (now {2} GB). Free space on that drive, or {3}.";
const char* const kA30Copying = "Backing up the player's firmware: {0} of {1} MB. Keep the cable in.";
const char* const kA30BackupDone = "The backup is in {0}. Nothing was written to the player.";
const char* const kA30BackupKept =
    "The player matches the backup in {0}, which stays as it is. Nothing was written to the player.";
const char* const kA30Unconfirmed =
    "{0} was not confirmed before download mode. Run the installer again.";
const char* const kA30SetBadCutNoBand = "The backup in {0} changed since it was made ({1}). Put that folder back as it "
                                         "was, then run the installer again to finish.";
const char* const kA30SetBadCut = "The backup in {0} changed since it was made ({1}). Put that folder back as it was, "
                                  "then run the installer again to finish or to restore Sony's firmware.";
const char* const kA30ReleaseCut =
    "{0} changed since it was checked ({1}). Put the whole file there, then {2} to finish, or {3}.";
const char* const kA30ReleaseCutNoBand =
    "{0} changed since it was checked ({1}). Put the whole file there, then {2} to finish.";
const char* const kA30Erased = "The player's internal storage was erased. To format it, {0}.";
const char* const kA30ErasedNoBand = "The player's internal storage was erased. To set it up for funeOS, {0}.";
const char* const kA30Checking = "Checking the backup in {0}.";
const char* const kA30SetBad = "The backup in {0} changed since it was made ({1}). Put that folder back as it was, "
                               "then run the installer again.";
const char* const kA30NoRecordCutNoBand =
    "The install record does not name this player's backup. The interrupted install or update cannot be finished, "
    "and Sony's firmware cannot be restored, with this installer. Keep the report.";
const char* const kA30NoRecordCut = "The install record does not name this player's backup. To put Sony's firmware "
                                    "back, {0}. After that, {1}.";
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
const char* const kA30BackFailedNoBand =
    "Writing funeOS stopped ({0}), and the player's earlier firmware did not go back whole. To write it back, {1}.";
const char* const kA30BackCut = "The player's earlier firmware did not go back whole ({0}). {1}.";
const char* const kA30BackCutNoBand =
    "The player's earlier firmware did not go back whole ({0}). To write it back, {1}.";
const char* const kA30WriteNone = "Writing funeOS stopped ({0}). Run the installer again.";
const char* const kA30WriteStopped =
    "Writing funeOS stopped ({0}). Run the installer again to finish or to restore Sony's firmware.";
const char* const kA30WriteStoppedFinish = "Writing funeOS stopped ({0}). Run the installer again to finish.";
const char* const kA30WriteLayoutChanged =
    kA40Ships ? "Writing funeOS stopped ({0}). The player's internal storage no longer matches an NW-A30, NW-A40 or "
                "NW-A50 series player. Neither funeOS nor Sony's firmware can be written to it with this installer. "
                "Keep the report."
              : "Writing funeOS stopped ({0}). The player's internal storage no longer matches an NW-A30 or an NW-A50 "
                "series player. Neither funeOS nor Sony's firmware can be written to it with this installer. Keep the "
                "report.";
const char* const kA30RestoreStopped = "Writing Sony's firmware stopped ({0}). {1}.";
const char* const kA30RestoreStoppedEarlier = "Writing the player's earlier firmware back stopped ({0}). {1}.";
const char* const kA30TriesOut = "Writing part of the player's firmware failed twice. {0}.";
const char* const kA30TriesOutNoBand = "Writing part of the player's firmware failed twice. To try again, {0}.";
const char* const kA30RestoreTries = "Writing part of the player's storage failed twice in this restore. {0}.";
const char* const kA30ResumeSony = "The player holds Sony's firmware. {0}";
const char* const kA30RestoreNewer = "The player holds a newer Sony firmware than the backup.";
const char* const kA30RestoreChanged = "The player's firmware changed since the backup in {0} was made. Nothing was "
                                       "written to the player.";
const char* const kA30NoFat =
    "The internal storage's FAT32 could not be prepared ({0}).";
const char* const kA30Installed = "The player is turning off. To start it, hold Power until the logo appears. "
                                  "On its first start after an install, the player prepares its storage. Do not hold "
                                  "Power meanwhile. If the screen stays dark, hold Power again until the logo appears.";
const char* const kA30Updated =
    "funeOS is updated. The player is turning off. To start it, hold Power until the logo appears.";
const char* const kA30OnPlayer =
    "funeOS {0} is on the player. If the player is dark, hold Power until the logo appears.";
const char* const kA30OnPlayerFirst =
    "funeOS {0} is on the player. If the player is dark, hold Power until the logo appears. If it shows FORMAT, choose "
    "it.";
const char* const kA30SonyOnPlayer =
    "Sony's firmware is back on the player. If the player is dark, hold Power until the logo appears. The backup it "
    "came from is in {0}.";
const char* const kA30EarlierOnPlayer =
    "The player's earlier firmware is back. If the player is dark, hold Power until the logo appears. The backup it "
    "came from is in {0}.";
const char* const kA30PutOn =
    "funeOS {0} is installed. The player is turning off. To start it, hold Power until the logo appears.";
const char* const kA30Restored = "Sony's firmware is back on the player. The player is turning off. To start it, hold "
                                 "Power until the logo appears. The backup it came from is in {0}.";
const char* const kA30RestoredEarlier =
    "The player's earlier firmware is back. The backup it came from is in {0}.";
const char* const kA30UpdaterGone = "Do not start a firmware update from Sony on this player. The backup does not hold "
                                    "Sony's updater, and the player would no longer start.";
const char* const kA30LogoStays = "The fune boot logo may stay on the player.";
const char* const kA30Table = kA40Ships ? "The NW-A30, NW-A40 and NW-A50 data did not read ({0})."
                                         : "The NW-A30 and NW-A50 data did not read ({0}).";
const char* const kA30StateFuneos = "funeOS is on the player.";
const char* const kA30StateSony = "Sony's firmware is on the player.";
const char* const kA30StateBack = "The player holds its earlier firmware again.";
const char* const kA30StateCut = "The player's firmware was partly written. The player may not start.";
const char* const kA30StateHung = "An update on the player did not finish. The player may not start.";
const char* const kA30StateMisc = "The player's firmware was not changed.";
const char* const kDX160Lost =
    "The connection to the player was lost. Connect it again, then run the installer again.";
const char* const kDX160LostWriting = "The connection to the player was lost while writing. Connect it again, then run "
                                      "the installer again to finish or to restore iBasso's firmware.";
const char* const kDX160Layout =
    "This is not an iBasso DX160, or its storage layout is not a known one.";
const char* const kDX160Replug = "Disconnect the cable and connect it again, then run the installer again.";
const char* const kDX160Recovery = "If the player shows Android's recovery menu, choose Reboot system now there. To "
                                   "install without Android, turn it off, then hold Play, connect the cable, and keep "
                                   "holding Play until the next step shows.";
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
    "Root access was not available on this player's Android. To install without copying the player's files to "
    "this computer, turn it off and run install again. Then hold Play, connect the cable, and keep holding Play until "
    "the next step shows.";
const char* const kDX160KeptRoot = "Root access is still on in Android. Restart the player, then run install again.";
const char* const kDX160OtherUnit =
    "This is a different DX160 from the one you started with. Connect that one.";
const char* const kDX160OtherChosen =
    "This is a different DX160 from the one you chose. Connect that one.";
const char* const kDX160Maskrom = "The player is in its chip's own USB mode, which is not used here. Unplug it and "
                                  "keep the report.";
const char* const kDX160FwOld =
    "This player runs iBasso firmware {0}. Update it with iBasso's updater to {1}, then run install again.";
const char* const kDX160FwUnknown =
    "This player runs iBasso firmware {0}, which is not a known version (known: {1}).";
const char* const kDX160StockUnknown =
    "This player's iBasso firmware is not a known version (known: {0}).";
const char* const kDX160FuneosFw =
    "This player's funeOS was installed over an iBasso firmware that is not a known version (known: {0}).";
const char* const kDX160BootBad =
    "This release cannot start on this player with iBasso firmware {0}.";
const char* const kDX160BootBadOver = "This release cannot start on this player, whose funeOS was installed over "
                                      "iBasso firmware {0}.";
const char* const kDX160Logo = "The funeOS startup logo could not be put on this player.";
const char* const kDX160BootBadCut =
    "This release cannot start on this player with iBasso firmware {0}. Run the installer again with a whole copy of "
    "the same dx160.upt to finish, or to restore iBasso's firmware.";
const char* const kDX160BootBadOverCut =
    "This release cannot start on this player, whose funeOS was installed over iBasso firmware {0}. Run the installer "
    "again with a whole copy of the same dx160.upt to finish, or to restore iBasso's firmware.";
const char* const kDX160LogoCut = "The funeOS startup logo could not be put on this player. Run the installer again "
                                  "to finish or to restore iBasso's firmware.";
const char* const kDX160Holds = "The player holds {0}, not what it showed earlier. Run install again.";
const char* const kDX160NoSet = "No complete backup of this player's iBasso firmware was found. Choose the folder that "
                                "holds its backup.";
const char* const kDX160SetTooBig = "The internal storage in this backup is larger than the player's internal "
                                    "storage. Choose a folder with a backup that fits.";
const char* const kDX160NoKey = "This player's storage ID could not be read.";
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
    "funeOS did not start. The player came back to the installer. To try again, {0}. To put iBasso's firmware back, "
    "{1}.";
const char* const kDX160InRecovery =
    "funeOS did not start. The player shows Android's recovery. {0}, then install again, and keep the report.";
const char* const kDX160InAndroid =
    "funeOS did not start. Android started on the player. {0}, then install again, and keep the report.";
const char* const kDX160FirstStart = "funeOS is starting on the player. On its first start it prepares its storage. If "
                                     "its screen stays dark, run install again.";
const char* const kDX160FirstWriter =
    "funeOS is starting on the player. On its first start it prepares its storage. If the player's screen stays dark "
    "or the recovery menu opens, turn the player off, run install again, then hold Play, connect the cable, "
    "and keep holding Play until the next step shows.";
const char* const kDX160Starts = "The player holds this funeOS, which is starting now.";
const char* const kDX160Restarting = "The player is restarting into {0}. Keep the cable in.";
const char* const kDX160CutRelease = "An install of funeOS {0} on this player was interrupted. To finish it, use "
                                     "that dx160.upt: {1} To put iBasso's firmware back instead, {2}.";
const char* const kDX160ReleaseOther = "{0} is funeOS {1}, from a different release than this installer. {2}";
const char* const kDX160ReleaseFiles = "The funeOS files inside {0} cannot be used. {1}";
const char* const kDX160SameRelease = "Use the dx160.upt from the same release as the installer: {0}";
const char* const kDX160BackFirst = "To put iBasso's firmware back, {0}. After that, {1}.";
const char* const kDX160RestoreCut =
    "A restore of iBasso's firmware on this player was interrupted. To finish it, {0}.";
const char* const kDX160AsItWas = "The player holds iBasso's firmware as it was. Run install again.";
const char* const kDX160RestoreAsk = "Restore iBasso's firmware. funeOS and the player's internal storage are erased, "
                                     "music included.";
const char* const kDX160CopyBack = "Android starts as new. Copy your files back from {0}.";
const char* const kDX160OlderSet =
    "The newest backup ({0}) cannot be used, so the older one of {1} ({2}) is restored.";
const char* const kDX160OlderStorage = "Its copy of the player's internal storage is written back too.";
const char* const kDX160OtherSet = "This backup is from another DX160 ({0}). Only its iBasso firmware is used. Use it?";
const char* const kDX160NoLogoBack = "iBasso's startup logo could not be put back, so the player keeps the startup "
                                     "logo it has now.";
const char* const kDX160NoRecoverySave =
    "Let Android start once, then run install again. Android's recovery is missing on this player, so a backup of "
    "iBasso's firmware would have no recovery.img and could not be restored. If this shows again, {0} with an earlier "
    "backup, or use iBasso's firmware package.";
const char* const kDX160SetNoRecovery =
    "The backup in {0} has no recovery.img (Android's recovery), so it cannot be restored. Choose a folder with "
    "another backup of this player, or use iBasso's firmware package.";
const char* const kDX160SetOtherFw =
    "The backup in {0} holds iBasso firmware {1}, but the player has {2}. Choose a folder with a backup of {2}, or use "
    "iBasso's firmware package.";
const char* const kDX160RecoveryUnread =
    "The recovery.img in {0} is missing or did not read as it was saved, so iBasso's firmware cannot be restored. Put "
    "that folder back as it was, then {1}.";
const char* const kDX160RecoveryFrom = "The player's recovery now comes from the copy saved in {0}.";
const char* const kDX160AndroidStarts =
    "Android is starting on the player. Android's first start after a restore takes a few minutes.";
const char* const kDX160Restored =
    "iBasso's firmware is back on the player. The backup it came from is in {0}.";
const char* const kDX160RestoreNotStarted = "Android did not start on the player. {0}, and keep the report.";
const char* const kDX160MiscKept = "One part of the backup holds a command to start Android's recovery, so that part "
                                   "was left out. If the player starts in Android's recovery, choose Reboot system "
                                   "now there.";
const char* const kDX160MiscUnread = "One part of the backup did not read as it was saved, so that part was left "
                                     "out. If the player starts in Android's recovery, choose Reboot system now "
                                     "there.";
const char* const kDX160Framing = "The connection to the player failed ({0}). Disconnect the cable and connect it "
                                  "again, then run the installer again.";
const char* const kDX160ReadFailed =
    "Part of the player's storage did not read ({0}). Run the installer again.";
const char* const kDX160ReadCut =
    "Part of the player's storage did not read ({0}). Run the installer again to finish or to restore iBasso's "
    "firmware.";
const char* const kDX160ReadTwice =
    "Part of the player's storage read differently twice. Run the installer again.";
const char* const kDX160TriesOut = "Writing part of the player's storage failed twice. Run the installer again to "
                                   "finish, or {0}.";
const char* const kDX160RestoreTries = "Writing part of the player's storage failed twice. {0}.";
const char* const kDX160SetBadCut = "The backup in {0} changed since it was made ({1}). Put that folder back as it "
                                    "was, then run the installer again to finish or to restore iBasso's firmware.";
const char* const kDX160StockGone =
    "The backup of iBasso's firmware in {0} did not read as it was saved. Put that folder back as it was, or move it "
    "to another place to update without that backup. Then run the installer again.";
const char* const kDX160StockMissing =
    "The backup of iBasso's firmware in {0} is missing or did not read as it was saved. To restore iBasso's firmware "
    "on this player later, put that folder back as it was, or use iBasso's firmware package.";
const char* const kDX160StockSaved =
    "The backup of iBasso's firmware in {0} is missing or did not read as it was saved. To restore iBasso's firmware "
    "on this player later, put that folder back as it was, or use iBasso's firmware package. The backup in {1} holds "
    "the recovery this player had before this update. Keep that folder for a restore of iBasso's firmware.";
const char* const kDX160StockNoRecovery =
    "The backup of iBasso's firmware in {0} has no recovery.img (Android's recovery), so it cannot be restored. To put "
    "iBasso's firmware back on this player later, use iBasso's firmware package.";
const char* const kDX160BeforeKept =
    "The backup in {0} holds the recovery this player had before this update. Keep that folder for a restore of "
    "iBasso's firmware.";
const char* const kDX160NoRecordCut = "The install record does not name this player's backup. To put iBasso's "
                                      "firmware back, {0}. After that, {1}.";
const char* const kDX160LogoOther = "The startup logo to write now is not the one that was started on the player. To "
                                    "put iBasso's firmware back, {0}. After that, {1}.";
const char* const kDX160WriteStopped = "Writing funeOS stopped ({0}). Run the installer again to finish, or {1}.";
const char* const kDX160RestoreStopped = "Writing iBasso's firmware stopped ({0}). {1}.";
const char* const kDX160Restoring = "Writing iBasso's firmware to the player: {0} of {1} MB. Keep the cable in.";
const char* const kDX160StateIbasso = "iBasso's firmware is on the player.";
const char* const kM500FuneosAdb = "On the player: Settings > connect > USB DEBUGGING: ON, then restart the player";
const char* const kM500EitherAdb =
    "In funeOS: Settings > connect > USB DEBUGGING: ON, then restart the player. In Android: Settings > System > "
    "Developer options > USB debugging. If Developer options is not there, open Settings > About device and tap "
    "Firmware Version until the player says you are a developer";
const char* const kM500NextKey =
    ". If the player does not start: hold the power button until the screen goes dark. Then hold Next and press power, "
    "and keep holding Next until FastBoot Mode shows";
const char* const kM500StartedRestart =
    "funeOS {0} is installed on the player. The player is restarting, then funeOS starts.";
const char* const kM500LostWriting = "The connection to the player was lost while writing. Connect it again, then run "
                                     "the installer again to finish or to restore HiBy's firmware.";
const char* const kM500UsbBack = "funeOS is reconnecting its USB.";
const char* const kM500LoaderBack = "The player is reconnecting its USB. Keep the cable in.";
const char* const kM500Locked = "This player's bootloader is locked. funeOS cannot be installed on it.";
const char* const kM500LockedRestore = "This player's bootloader is locked, so HiBy's firmware cannot be restored.";
const char* const kM500NotFastboot = "The player did not restart into its bootloader. Run the installer again.";
const char* const kM500NotFastbootCut = "The player did not restart into its bootloader. Run the installer again to "
                                        "finish or to restore HiBy's firmware.";
const char* const kM500NotLoader = "The player's bootloader answer is not known ({0}).";
const char* const kM500OtherUnit =
    "This is a different M500 from the one you started with. Connect that one.";
const char* const kM500TooBig = "This release does not fit the player. Keep the report.";
const char* const kM500Writing = "Writing funeOS to the player: step {0} of {1}. Keep the cable in.";
const char* const kM500Erasing = "Erasing the player's internal storage. Keep the cable in.";
const char* const kM500Preparing = "The player is restarting and preparing its storage. Keep the cable in.";
const char* const kM500Restarts =
    "The player will restart 4 times during the install and show other screens in between. Keep the cable in until the "
    "install is done.";
const char* const kM500Restart1 = "The player is restarting (1 of 4). The screen may stay dark.";
const char* const kM500Restart2 =
    "The player is restarting (2 of 4) and preparing its storage. This takes about a minute. Keep the cable in.";
const char* const kM500Restart3 =
    "The player is restarting (3 of 4) and installing funeOS. This takes about 40 seconds. Keep the cable in.";
const char* const kM500SetupShown =
    "The player has not reconnected. If funeOS shows SETUP, the install is done and the installer can be closed.";
const char* const kM500Restart4 =
    "funeOS {0} is installed on the player. The player is restarting (4 of 4), then funeOS starts.";
const char* const kM500NotReady = "The player did not finish preparing its storage in 5 minutes.";
const char* const kM500Copying = "Copying funeOS to the player: {0} of {1} MB. Keep the cable in.";
const char* const kM500Checking = "Checking the copy of funeOS on the player: {0} of {1} MB. Keep the cable in.";
const char* const kM500NotCopied = "funeOS was not copied to the player ({0}). {1}";
const char* const kM500Verifying = "Checking funeOS on the player. Keep the cable in.";
const char* const kM500ReadBack =
    "funeOS on the player does not match this release. {0}, then install again, and keep the report.";
const char* const kM500Room = "The player's storage needs {0} MB free for funeOS (now {1} MB). Keep the report.";
const char* const kM500NoRestart = "The player did not restart. Restart it, then {0}.";
const char* const kM500InAndroid =
    "funeOS did not start, and the player went back to HiBy's firmware. Run the installer again, and keep the report.";
const char* const kM500BackInLoader = "funeOS did not start. The player stopped in its bootloader. {0}, then "
                                      "install again, and keep the report.";
const char* const kM500NoStart =
    "The player did not reconnect after its restart. Check the cable, then run the installer again. If the player "
    "starts with HiBy's firmware, set it up and turn on USB debugging first. If the player does not start, {0}. Keep "
    "the report.";
const char* const kM500NotBack =
    "The player did not reconnect. If funeOS starts, turn on Settings > connect > USB DEBUGGING on the player, restart "
    "the player, then {0}. If HiBy's firmware starts, turn on USB debugging on the player, then {0}. If the player "
    "does not start, {1}. Keep the report.";
const char* const kM500ApplyFailed =
    "funeOS did not install on the player ({0}). {1}, then install again, and keep the report.";
const char* const kM500WhyCheck = "m500.upt failed the check";
const char* const kM500WhyWrite = "writing to the player's storage failed";
const char* const kM500WhySpace = "not enough room on the player";
const char* const kM500WhyBusy = "the player was busy";
const char* const kM500WhyTwice = "writing to the player's storage failed twice";
const char* const kM500WhyTries = "the install did not finish after 3 tries";
const char* const kM500ApplyRetry =
    "funeOS did not install on the player ({0}). To try again, {1}. To put HiBy's firmware back, {2}.";
const char* const kM500NotApplied =
    "This release did not install on the player. {0}, then install again, and keep the report.";
const char* const kM500NotUpdated =
    "This release did not install on the player. To try again, {0}. To put HiBy's firmware back, {1}.";
const char* const kM500SeqUnread = "The player restarted to install funeOS. Check that funeOS starts on the player. To "
                                   "confirm the install here, turn on Settings > connect > USB DEBUGGING on the "
                                   "player. The setting takes effect when the player restarts. Restart the player, "
                                   "then {0}.";
const char* const kM500NotSeen =
    "Start the player with USB debugging on, then run the installer again. If the player does not start, {0} first.";
const char* const kM500Unknown = "funeOS {0} does not support the HiBy firmware on this player yet. Keep the report.";
const char* const kM500Updating =
    "A HiBy update on the player is not finished. Restart the player, leave it on until the update is finished, then "
    "run the installer again. If the player shows no update, keep the report.";
const char* const kM500Merging =
    "The player is still finishing a HiBy update in the background. Nothing on its screen shows this. Leave the player "
    "on and charging, then run the installer again later. If this message keeps coming back, keep the report.";
const char* const kM500TooOld =
    "funeOS needs HiBy firmware 1.30 or newer. This player has {0}. On the player, open Settings > System > System "
    "updates and install updates until no more are found. Then run the installer again. If no update is found, keep "
    "the report.";
const char* const kM500FwUnread = "a version that could not be read";
const char* const kM500FwOther =
    "This player has HiBy firmware {1}. funeOS was tested with {0} and may not start with {1}. The storage is erased "
    "even if funeOS does not start. HiBy's firmware can then be restored with this installer. This may not work on a "
    "player that came with HiBy firmware 1.10.";
const char* const kM500FwFirst =
    "Recommended: stop here and update the player to {0} first, in Settings > System > System updates.";
const char* const kM500UpdateFirst =
    "This player needs one HiBy update before funeOS can be installed. On the player: Settings > System > System "
    "updates. Then run the installer again. If the player finds no update, keep the report.";
const char* const kM500FirstStart =
    "HiBy's firmware on the player has not finished its first start. Start the player, leave it on for 5 minutes, "
    "then run the installer again.";
const char* const kM500NotFound =
    "HiBy's firmware was not found on the player. Start the player with USB debugging on, then run the installer "
    "again. Keep the report.";
const char* const kM500NoHiby = "HiBy's firmware on this player cannot be started. Keep the report.";
const char* const kM500OldRestore =
    "This player's bootloader is too old, so HiBy's firmware cannot be restored with this installer. Keep the report.";
const char* const kM500OldLoader =
    "The player's bootloader is too old for this. If funeOS starts, set Settings > connect > USB DEBUGGING to ON, "
    "restart the player and run the installer again.";
const char* const kM500MusicNote =
    "Music on the internal storage stays on the player, but shows only in funeOS v0.6.3 and later.";
const char* const kM500FallBack =
    "If funeOS does not start, restart the player until HiBy's firmware starts, up to 7 times.";
const char* const kM500EraseAsk =
    "The player's internal storage is erased: music, apps and settings. The files you chose are copied to this "
    "computer first. HiBy's firmware can be restored later with this installer. This may not work on a player that "
    "came with HiBy firmware 1.10. If a Google account is on the player, keep its password: Android can ask for it "
    "after a restore. Erase and go on?";
const char* const kM500EraseNoFiles =
    "The player's internal storage is erased: music, apps and settings. No files were copied from this player. HiBy's "
    "firmware can be restored later with this installer. This may not work on a player that came with HiBy firmware "
    "1.10. If a Google account is on the player, keep its password: Android can ask for it after a restore. Erase and "
    "go on?";
const char* const kM500RestoreAsk =
    "Restore HiBy's firmware on the connected HiBy M500 (serial number {0}). funeOS and the player's internal "
    "storage are erased, music included.";
const char* const kM500Restored =
    "HiBy's firmware is restored on the player and starts as new. If funeOS starts instead, run the installer again.";
const char* const kM500StateHiby = "HiBy's firmware is on the player.";
const char* const kM500StateBack = "HiBy's firmware is not restored yet.";
const char* const kM500StateWritten = "funeOS is partly installed.";
const char* const kM500StatePart = "funeOS is partly installed. The player's internal storage was erased.";
const char* const kM500StateCopied = "funeOS is copied to the player and installs when the player restarts.";
const char* const kM500StateRestarted = "The player restarted to install funeOS.";
const char* const kM500StateEarlier = "The earlier funeOS is still on the player.";
const char* const kM500Refused = "{0} was refused by the player's bootloader ({1}). Run the installer again.";
const char* const kM500WritingFuneos = "Writing funeOS";
const char* const kM500WritingHiby = "Restoring HiBy's firmware";
const char* const kM500Reading = "A read of the player's state";
const char* const kM500RefusedCut =
    "{0} was refused by the player's bootloader ({1}). Run the installer again to finish, or {2}.";
const char* const kM500Usb =
    "The USB transfer to the player failed at {0} ({1}). Check the cable, then run the installer again.";
const char* const kM500UsbCut = "The USB transfer to the player failed at {0} ({1}). Check the cable, then run the "
                                "installer again to finish, or {2}.";
const char* const kM500Answer = "The player's bootloader answer to {0} was '{1}'. Keep the report.";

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
