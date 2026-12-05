#include "gates.h"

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
     "Windows needs a driver for the player's debug connection. Select Install driver, then Yes in the Windows "
     "prompt. A standard account needs an administrator's password here."},
    {Gate::Allow, "G_ALLOW",
     "Unlock the player's screen. In \"Allow USB debugging?\", tick Always allow from this computer, then OK. The "
     "fingerprint it shows ends in {0}. If the player shows no question, disconnect the cable and connect it again."},
    {Gate::OemUnlock, "G_OEMUNLOCK",
     "Settings > System > Advanced > Developer options: turn on OEM unlocking and confirm."},
    {Gate::Battery, "G_BATTERY", "Charge the player to 50 % (now {0} %). Leave it connected."},
    {Gate::Space, "G_SPACE", "This needs {0} GB free on {1} (now {2} GB). Free space on that drive, or {3}."},
    {Gate::CardFile, "G_CARD_FILE", "Put a microSD card with {0} MB free in the player."},
    {Gate::Wipe, "G_WIPE",
     "The player shows Android recovery. Pick Wipe data/factory reset with the volume keys and press the power key. "
     "Confirm the same way."},
    {Gate::AndroidSetup, "G_ANDROID_SETUP",
     "Android starts as new. Finish its first screens. Then on the player: Settings > System > About device: scroll "
     "down and tap Build number 7 times. Settings > System > Advanced > Developer options: turn on USB debugging. The "
     "player then asks again to allow USB debugging."},
    {Gate::Charger, "G_CHARGER", "The player is charging while off. Hold the power key until it starts."},
    {Gate::RecMenu, "G_RECMENU",
     "The player shows the funeOS recovery menu. Choose BOOT FUNEOS (volume keys to move, power key to choose)."},
    {Gate::ToFastboot, "G_TO_FASTBOOT",
     "If the player is on, hold the power key until it turns off. Then hold Volume down and press the power key until "
     "the funeOS recovery menu shows, and choose REBOOT TO FASTBOOT."},
    {Gate::Reconnect, "G_RECONNECT", "Disconnect the cable and connect it again."},
    {Gate::PowerOff, "G_POWER_OFF",
     "Hold the power key until the player turns off. If it stays off, press the power key."},
    {Gate::RestoreUnit, "G_RESTORE_UNIT",
     "On the player: Settings > System > restore android storage, then erase and restore."},
    {Gate::DevLock, "G_DEVLOCK", "Another tool is working on the player. Wait for it or close it."},
    {Gate::Busy, "G_BUSY",
     "Another program uses the player's connection. Close other Android or phone tools on this computer, then "
     "disconnect the cable and connect it again. If adb runs on this computer, run adb kill-server."},
    {Gate::Udev, "G_UDEV", "Linux does not let this program open the player. Run once: {0}, then reconnect the player."},
    {Gate::One, "G_ONE", "More than one player is connected. Disconnect the others."},
    {Gate::Same, "G_SAME",
     "This is another player (serial {0}). Connect the player you started with. To use this one instead, {1}."},
    {Gate::NotA105, "G_NOT_A105", "This is not an NW-A105."},
    {Gate::OtherBoard, "G_OTHER_BOARD", "This is not the player this run is for. Disconnect it."},
    {Gate::A30Entry, "G_A30_ENTRY",
     "Unplug the player. Hold Power about 10 s until it turns off. Then hold Play and Volume Down, connect the cable "
     "and keep holding until this page moves on."},
    {Gate::Wait, "", "{0}"},
};

}

const char* const kKeepAwake = "Keep this computer awake and its lid open while it works.";
const char* const kPcBattery = "This computer runs on battery under {0} %; connect its charger.";
const char* const kDriverCli = "Windows needs a driver for the player's debug connection. Type yes below, then select "
                               "Yes in the Windows prompt. A standard account needs an administrator's password here.";
const char* const kDriverLoader =
    "Windows needs a driver for the player's loader mode connection. Select Install driver, then Yes in the Windows "
    "prompt. A standard account needs an administrator's password here.";
const char* const kNoLoaderDriver = "Windows has no driver for this player's loader mode connection yet.";
const char* const kUnlocking = "Unlocking, about 2 minutes. Keep the cable in. If the screen is off, press the power "
                               "key. If the player asks to confirm, confirm it.";
const char* const kBusyNoSerial =
    "The player is busy erasing its storage (its loader lists no serial). Leave it connected.";
const char* const kToLoader = "The player restarts into its loader; the screen may stay dark.";
const char* const kAfterWrites = "The player restarts. It shows an unlocked notice for about 10 s.";
const char* const kSetupRestarts = "The player sets up its storage and restarts twice.";
const char* const kWipePrompt = "If the player shows Android recovery asking to wipe data: pick Wipe data/factory reset "
                                "with the volume keys and press the power key. Confirm the same way.";
const char* const kDarkScreen = "If the screen stays dark, hold the power key until the player restarts.";
const char* const kScreenOff = "If the screen is off, press the power key.";
const char* const kLocking = "Locking the player, about 1 minute. Keep the cable in.";
const char* const kUnplugged = "The player was disconnected. Connect it again; the installer goes on where it was.";
const char* const kPutCard = "Put a microSD card in the player.";
const char* const kCardBack =
    "The microSD card changed after funeOS was copied to it. Put that card back in the player.";
const char* const kCardSpace =
    "The microSD card in the player needs {0} MB free (now {1} MB). Free space on it, then {2}.";
const char* const kCardCopying = "Copying funeOS to the player's microSD card: {0} of {1} MB.";
const char* const kFilesCopying = "Backing up the player's internal storage: {0} of {1} MB.";
const char* const kPartsCopying = "Backing up the player's partitions: {0} %. Leave the player on its waiting screen.";
const char* const kCardNotCopied = "The funeOS files did not copy to the microSD card ({0}). {1}";
const char* const kCardNoWrite = "The player cannot write to its microSD card. {0}";
const char* const kPinKept = "This install goes on with funeOS {0}, the version it started with.";
const char* const kPinRefused =
    "This install started with funeOS {0}, which this installer does not install. {1}, then install again.";
const char* const kPinMissing = "funeOS {0}, the version this install started with, is not on this computer yet. {1} "
                                "to get it.";
const char* const kPinNotInFolder = "funeOS {0}, the version this install started with, is not in {1}. Run the "
                                    "installer again with --release naming a folder that holds it.";
const char* const kNotDownloaded = "funeOS did not download ({0}). {1}";
const char* const kCardCheck = "The player checks its card.";
const char* const kInstalling = "The player is installing funeOS.";
const char* const kCharging = "The player is charging. Leave the cable in.";
const char* const kSettingUp = "The player is setting up funeOS. Finish on the player.";
const char* const kHandOff =
    "The computer part is done. You can disconnect the cable now.\nOn the player (volume keys move, the power key "
    "chooses): INSTALL FUNEOS, then on the next screen move to INSTALL FUNEOS and choose it.{1}\nAfter the restart, "
    "tap, or move with the volume keys and press the play key: INTERNAL STORAGE and the size funeOS gets, SET UP "
    "STORAGE, then ERASE AND SET UP. The player restarts twice into funeOS and can stay on the SONY logo for a few "
    "minutes.\nTo stop, choose BOOT ANDROID. If the player starts Android, {0}.";
const char* const kHandOffReinstall = "funeOS starts only then.";
const char* const kStateHanded =
    "funeOS waits on the player's other copy for INSTALL FUNEOS; Android stays on its own copy.";

const char* const kStopOutsideUpdate = "Android was updated on this player since the installer last ran; {0}.";
const char* const kStopNotSupported = "The player runs software version {1}. This installer supports version {0} only.";
const char* const kStopNeverUsed =
    "The copy of Android that funeOS would replace was never used on this player, so it may hold no working loader. "
    "funeOS cannot go there yet. Nothing was changed.";
const char* const kStopWentBack =
    "funeOS did not start; the player went back to Android. {0} to try once more.";
const char* const kStopWentBackAgain =
    "funeOS could not start from the copy it was written to. Android works as before on the other copy.";
const char* const kStopNotInstalled =
    "funeOS was not installed: the player went back to Android. {0} to try once more.";
const char* const kStopOldJournal = "This install was started by an older installer. {0}.";
const char* const kStopNotYet = "funeOS is not installed yet. Choose BOOT ANDROID on the player.";
const char* const kStopStockParts = "Android on this player is not Sony's own for this model, so funeOS cannot use its "
                                    "parts. Choose BOOT ANDROID on the player.";
const char* const kStopStockPartsAgain = "Android on this player is not Sony's own for this model, so funeOS cannot be "
                                         "installed again. funeOS on the player was not changed.";
const char* const kStopCrashNet = "funeOS does not start on the player.";
const char* const kStopUpdateFirst =
    "Update the player's software to version {0} first. On the player, connect to Wi-Fi, then Settings > System > "
    "Advanced > System updates. The player updates itself and restarts.";
const char* const kOneCopyReplaced =
    "funeOS replaces one of the player's two copies of Android. The partition table is kept on this computer in any "
    "case; the backups below are copies to keep.";
const char* const kEraseAsk =
    "funeOS goes on the player's other copy of Android. {0} erases the player's internal storage and Android's "
    "settings. The microSD card stays as it is, with the two funeOS files on it.";
const char* const kNoLockedRestore =
    "Android's boot image is not Sony's stock for this model; the locked restore is not available.";
const char* const kStopRelockPart = "Android's {0} is not Sony's stock for this model, so the player cannot be relocked. "
                                    "Restore Android without relocking instead.";
const char* const kUncheckedCopy = "The player was unlocked outside the installer, so the copy funeOS goes to could not "
                                   "be checked.";
const char* const kKeepConnected = "Do not turn the player off now. Keep it connected; this restarts the step.";
const char* const kA30Lost = "The connection to the player was lost. Nothing was written. Unplug it, hold Power about "
                             "10 s, then run the installer again.";
const char* const kA30LostWriting = "The connection to the player was lost while writing. Unplug it, hold Power about "
                                    "10 s, then run the installer again to finish or to restore Sony's firmware.";
const char* const kA30NoRelease = "This run has no funeOS release for this player ({0}). Run the installer again with "
                                  "--release naming a folder that holds it.";
const char* const kA30ReleaseBad = "{0} did not check ({1}). Put a whole copy there, then {2}.";
const char* const kA30NoSession = "The player's download mode did not start a session ({0}). Nothing was written. "
                                  "Unplug it, hold Power about 10 s, then run the installer again.";
const char* const kA30OtherDevice = "Another MediaTek device is in download mode. Disconnect it.";
const char* const kA30BackupDark = "The player shows only download mode, and a backup starts only from Sony's firmware "
                                   "or funeOS. Run install to finish a cut write of funeOS, or restore sony to put "
                                   "Sony's firmware back.";
const char* const kA30Finish = "The player shows only download mode, and a cut write of funeOS is on record. This run "
                               "finishes it.";
const char* const kA30BatteryAsk = "Is the player's battery at 40 % or more?";
const char* const kA30BatteryDark =
    "Charge the player on a USB charger first: the installer needs its battery at 40 % or more. Is it charged?";
const char* const kA30Charge = "Charge the player, then run the installer again.";
const char* const kA30EraseAsk = "Installing funeOS erases the player's internal storage, music included. Copy your "
                                 "own files off it first: the installer copies none of them.";
const char* const kA30RestoreAsk =
    "Sony's firmware comes back. If the internal storage holds funeOS's data, it is erased, music included.";
const char* const kA30RestoreOther = "The saved copy in {0} is another player's. Its Sony firmware goes on this "
                                     "player, and the rest of this player stays as it is.";
const char* const kA30SpaceFirst = "The backup needs {0} GB free on {1} (now {2} GB). Free space on that drive, or "
                                   "cancel and run the installer again with another backup folder.";
const char* const kA30RoomFirst = "The free space on {0} did not read ({1}). Nothing was written. Use another backup "
                                  "folder, then run the installer again.";
const char* const kA30NoSetFirst = "No whole saved copy of this player's Sony firmware was found. Nothing was written. "
                                   "Run restore sony again and choose the folder that holds its backup.";
const char* const kA30SetBadFirst = "The saved copy in {0} is no whole copy of this player's Sony firmware ({1}). "
                                    "Nothing was written. Run restore sony again and choose the folder that holds its "
                                    "backup.";
const char* const kA30BootDownload = "The player is in download mode. Unplug it and hold Power about 10 s.";
const char* const kA30NotStarted = "The player did not start funeOS. If it shows FORMAT, choose it; if it stays dark, "
                                   "run restore sony, then install.";
const char* const kA30NotStartedSony = "The player did not start Sony's firmware. If it stays dark, hold Power about "
                                       "10 s, then run restore sony again.";
const char* const kA30StartedFuneos = "funeOS started on the player.";
const char* const kA30StartedSony = "Sony's firmware started on the player. The backup it came from is in {0}; keep a "
                                    "second copy of that folder.";
const char* const kA30NoEnd = "The player's download mode did not end. Unplug it and hold Power about 10 s first.";
const char* const kA30BackupCut = "A write of funeOS to this player was cut. Run install to finish it, or restore sony "
                                  "to put Sony's firmware back, then back it up.";
const char* const kA30RestoreCut =
    "This player's restore of Sony's firmware was cut. Run restore sony to finish it, then {0}.";
const char* const kA30CutUnread = "A write of funeOS to this player was cut, and its journal does not name the release "
                                  "it used. Run restore sony to put Sony's firmware back, then install again.";
const char* const kA30CutRelease = "A write of funeOS {0} to this player was cut. Install again with that {1} to "
                                   "finish it, or run restore sony to put Sony's firmware back.";
const char* const kA30BackupFuneos =
    "This player runs funeOS, and a backup copies Sony's firmware only. Its Sony backup is the one install took.";
const char* const kA30OtherUnit = "The player in download mode is not the one this run started with. Nothing was "
                                  "written. Unplug it, hold Power about 10 s, then run the installer again.";
const char* const kA30NotModel = "This player is not an NW-A30 or an NW-A50 series player, the models this installer "
                                 "supports. Nothing was written.";
const char* const kA30OtherModel = "The player is not the model it showed before download mode. Nothing was written. "
                                   "Run the installer again.";
const char* const kA30KindDiffers = "The player holds {0}, not what it showed before download mode. Nothing was "
                                    "written. Run the installer again.";
const char* const kA30KindHolds = "The player holds {0}. Nothing was written. Run the installer again.";
const char* const kA30UnknownSony = "This player's Sony firmware is not one the installer knows. A backup of it is in "
                                    "{0}. Update it with Sony's own updater to {1} first. Nothing was written.";
const char* const kA30FuneosUnlisted =
    "This player runs a funeOS this file does not list. Nothing was written. Use the latest release.";
const char* const kA30FuneosNewer = "This player already runs this funeOS or a newer one. Nothing was written.";
const char* const kA30ReadFailed = "The player's {0} did not read ({1}). Nothing was written. Unplug it, hold Power "
                                   "about 10 s, then run the installer again.";
const char* const kA30ReadCut = "The player's {0} did not read ({1}). Unplug it, hold Power about 10 s, then run the "
                                "installer again to finish or to restore Sony's firmware.";
const char* const kA30RestoreRead = "The player's {0} did not read ({1}). Unplug it, hold Power about 10 s, then run "
                                    "restore sony again.";
const char* const kA30ReadTwice = "The player's {0} read differently twice. Nothing was written. Unplug it, hold "
                                  "Power about 10 s, then run the installer again.";
const char* const kA30SaveFailed = "{0} did not write. Nothing was written to the player. Free space on that drive or "
                                   "use another backup folder, then unplug the player, hold Power about 10 s and run "
                                   "the installer again.";
const char* const kA30RoomUnread = "The free space on {0} did not read ({1}). Nothing was written. Use another backup "
                                   "folder, then unplug the player, hold Power about 10 s and run the installer again.";
const char* const kA30OtherFolder = "{0} holds the backup of another player. Nothing was written. Use another "
                                    "backup folder, then unplug the player, hold Power about 10 s and run the "
                                    "installer again.";
const char* const kA30Space = "The backup needs {0} GB free on {1} (now {2} GB). Free space on that drive and the copy "
                              "starts, or cancel the run, then unplug the player, hold Power about 10 s and run the "
                              "installer again with another backup folder.";
const char* const kA30Copying = "Copying the player's firmware to this computer: {0} of {1} MB. Keep the cable in.";
const char* const kA30EraseAgain = "Check that this is the player to install on: storage ID ending {0}, Sony serial "
                                   "{1}. Installing funeOS erases its internal storage, music included. The installer "
                                   "copies none of your files.";
const char* const kA30BackupDone = "The backup is in {0}. Nothing was written to the player.";
const char* const kA30BackupKept =
    "The player reads the same as the backup in {0}, which stays as it is. Nothing was written to the player.";
const char* const kA30Unconfirmed = "This run did not confirm {0} before download mode. Nothing was written. Unplug "
                                   "the player, hold Power about 10 s, then run the installer again.";
const char* const kA30SetBadCut = "The saved copy in {0} does not read as it did when it was saved ({1}). Put that "
                                  "folder back as it was, then unplug the player, hold Power about 10 s and run the "
                                  "installer again to finish or to restore Sony's firmware.";
const char* const kA30ReleaseCut = "{0} changed since it was checked ({1}). Put a whole copy there, then {2} to "
                                   "finish, or run restore sony to put Sony's firmware back.";
const char* const kA30Erased = "Its internal storage was erased; restore sony formats it.";
const char* const kA30Checking = "Checking the saved copy in {0}.";
const char* const kA30SetBad = "The saved copy in {0} does not read as it did when it was saved ({1}). Nothing was "
                               "written. Put that folder back as it was, then unplug the player, hold Power about 10 s "
                               "and run the installer again.";
const char* const kA30ReleaseChanged =
    "{0} changed since it was checked ({1}). Nothing was written. Put a whole copy there, then {2}.";
const char* const kA30Reading = "Reading the player's firmware: {0} of {1} MB. Keep the cable in.";
const char* const kA30Writing = "Writing funeOS to the player: {0} of {1} MB. Keep the cable in.";
const char* const kA30WritingBack = "Writing the player's earlier firmware back: {0} of {1} MB. Keep the cable in.";
const char* const kA30Restoring = "Writing Sony's firmware to the player: {0} of {1} MB. Keep the cable in.";
const char* const kA30RolledBack = "Writing funeOS stopped ({0}). The player's earlier firmware was written back and "
                                   "checked. Unplug the player, hold Power about 10 s, then run the installer again.";
const char* const kA30BackFinished = "The player's earlier firmware was written back and checked. Unplug the player, "
                                     "hold Power about 10 s, then run the installer again.";
const char* const kA30BackFailed = "Writing funeOS stopped ({0}), and the player's earlier firmware did not go back "
                                   "whole. Unplug the player, hold Power about 10 s, then run restore sony.";
const char* const kA30BackCut = "The player's earlier firmware did not go back whole ({0}). Unplug the player, hold "
                                "Power about 10 s, then run restore sony.";
const char* const kA30WriteNone = "Writing funeOS stopped ({0}). Nothing was written. Unplug the player, hold Power "
                                  "about 10 s, then run the installer again.";
const char* const kA30WriteStopped = "Writing funeOS stopped ({0}). Unplug the player, hold Power about 10 s, then run "
                                     "the installer again to finish or to restore Sony's firmware.";
const char* const kA30RestoreStopped = "Writing Sony's firmware stopped ({0}). Unplug the player, hold Power about "
                                       "10 s, then run restore sony again.";
const char* const kA30TriesOut = "The player's {0} took its two tries, so it is not written again. Unplug the "
                                 "player, hold Power about 10 s, then run restore sony.";
const char* const kA30RestoreTries = "The player's {0} took its two tries in this restore. Unplug the player, hold "
                                     "Power about 10 s, then run restore sony again.";
const char* const kA30ResumeSony = "The player holds Sony's firmware. Run install again.";
const char* const kA30NoRestoreSet = "No whole saved copy of this player's Sony firmware was found. Nothing was "
                                     "written. Unplug the player, hold Power about 10 s, then run restore sony again "
                                     "and choose the folder that holds its backup.";
const char* const kA30RestoreSetBad = "The saved copy in {0} is no whole copy of this player's Sony firmware "
                                      "({1}). Nothing was written. Unplug the player, hold Power about 10 s, then run "
                                      "restore sony again and choose the folder that holds its backup.";
const char* const kA30RestoreNewer = "The player holds a newer Sony firmware than the saved copy. Nothing was written.";
const char* const kA30NoFat = "The installer did not make the internal storage's FAT32 ({0}). Nothing was written.";
const char* const kA30Installed = "The player restarts. The first start after an install prepares its storage; do not "
                                  "hold Power while it does. If the screen stays dark, hold Power about 10 s.";
const char* const kA30Updated = "funeOS is updated. The player restarts.";
const char* const kA30Restored = "Sony's firmware is back on the player. The player restarts. The backup it came from "
                                 "is in {0}; keep a second copy of that folder.";
const char* const kA30Table = "The installer's NW-A30 and NW-A50 table did not read ({0}).";
const char* const kA30StateFuneos = "funeOS is on the player.";
const char* const kA30StateSony = "Sony's firmware is on the player.";
const char* const kA30StateBack = "The player holds its earlier firmware again.";
const char* const kA30StateCut = "The player's firmware was partly written; it may not start.";
const char* const kDX160Lost = "The connection to the player was lost. Nothing was written. Connect it again, then run "
                               "the installer again.";
const char* const kDX160LostWriting = "The connection to the player was lost while writing. Connect it again, then run "
                                      "the installer again to finish or to restore iBasso's firmware.";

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
