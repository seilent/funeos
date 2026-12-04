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
     "On the player: 1. Settings > About, tap Build number 7 times. 2. Developer options: turn on OEM unlocking and "
     "confirm (enter the screen lock PIN if asked). 3. Developer options: turn on USB debugging and confirm."},
    {Gate::Driver, "G_DRIVER",
     "Windows needs a driver for the player's debug connection. Select Install driver, then Yes in the Windows "
     "prompt. A standard account needs an administrator's password here."},
    {Gate::Allow, "G_ALLOW",
     "Unlock the player's screen. In \"Allow USB debugging?\", tick Always allow from this computer, then OK. The key "
     "ends in {0}. No question on the player: disconnect the cable and connect it again."},
    {Gate::OemUnlock, "G_OEMUNLOCK", "Developer options: turn on OEM unlocking and confirm."},
    {Gate::Battery, "G_BATTERY", "Charge the player to 50 % (now {0} %). Leave it connected."},
    {Gate::Space, "G_SPACE", "This needs {0} GB free on {1} (now {2} GB). Free space or choose another folder."},
    {Gate::CardFile, "G_CARD_FILE", "Put a microSD card with {0} MB free in the player."},
    {Gate::Wipe, "G_WIPE",
     "The player shows Android recovery. Pick Wipe data/factory reset with the volume keys, press the power key, "
     "confirm."},
    {Gate::AndroidSetup, "G_ANDROID_SETUP",
     "Android starts as new. Finish its first screens, then turn on USB debugging again: Settings > About, tap Build "
     "number 7 times; Developer options > USB debugging."},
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
     "Another program uses the player's connection (often adb or fastboot). Close it, or run: adb kill-server"},
    {Gate::Udev, "G_UDEV", "Linux does not let this program open the player. Run once: {0}, then reconnect the player."},
    {Gate::One, "G_ONE", "More than one player is connected. Disconnect the others."},
    {Gate::Same, "G_SAME",
     "This is another player (serial {0}). Connect the player you started with, or start over with this one."},
    {Gate::NotA105, "G_NOT_A105", "This is not an NW-A105."},
    {Gate::OtherBoard, "G_OTHER_BOARD", "This is not the player this run is for. Disconnect it."},
    {Gate::Wait, "", "{0}"},
};

}

const char* const kKeepAwake = "Keep this computer awake and its lid open while it works.";
const char* const kPcBattery = "This computer runs on battery under {0} %; connect its charger.";
const char* const kDriverCli = "Windows needs a driver for the player's debug connection. Type yes below, then select "
                               "Yes in the Windows prompt. A standard account needs an administrator's password here.";
const char* const kDriverFuneos =
    "Windows has no driver for the funeOS now on the player. Update funeOS from its card, then connect it again.";
const char* const kDriverLoader =
    "Windows needs a driver for the player's loader mode connection. Select Install driver, then Yes in the Windows "
    "prompt. A standard account needs an administrator's password here.";
const char* const kUnlocking = "Unlocking, about 2 minutes. Keep the cable in. If the player asks to confirm, confirm it.";
const char* const kBusyNoSerial =
    "The player is busy erasing its storage (its loader lists no serial). Leave it connected.";
const char* const kToLoader = "The player restarts into its loader; the screen may stay dark.";
const char* const kAfterWrites = "The player restarts. It shows an unlocked notice for about 10 s.";
const char* const kSetupRestarts = "The player sets up its storage and restarts twice.";
const char* const kWipePrompt = "If the player shows Android recovery asking to wipe data: pick Wipe data/factory reset "
                                "with the volume keys, press the power key, confirm.";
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
    "The computer part is done. On the player: choose INSTALL FUNEOS, then INSTALL FUNEOS again. The player checks "
    "its card, restarts and asks for the internal storage size: choose it, set up storage, then erase and set up. The "
    "player restarts twice and starts funeOS. You can disconnect the cable now. To stop instead, choose BOOT ANDROID "
    "on the player. If the player starts Android, {0}.";
const char* const kHandOffReinstall = "funeOS does not start until you choose INSTALL FUNEOS.";

const char* const kStopOutsideUpdate = "Android was updated on this player since the installer last ran; {0}.";
const char* const kStopNotSupported = "This Android version is not supported yet.";
const char* const kStopNeverUsed =
    "The copy of Android that funeOS would replace was never used on this player, so it may hold no working loader. "
    "funeOS cannot go there yet. Nothing was changed.";
const char* const kStopWentBack =
    "funeOS did not start; the player went back to Android. Either funeOS stopped before its first minute, or the "
    "player's loader for the copy funeOS was written to did not load. {0} to try once more.";
const char* const kStopWentBackAgain =
    "funeOS could not start from the copy it was written to. Android works as before on the other copy. The loader of "
    "the copy funeOS was written to may not work (not checked yet).";
const char* const kStopNotInstalled = "funeOS was not installed: the player went back to Android.";
const char* const kStopOldJournal = "This install was started by an older installer. {0}.";
const char* const kStopNotYet = "funeOS is not installed yet. Choose BOOT ANDROID on the player.";
const char* const kStopStockParts = "Android's parts on this player are not Sony's for {0}, so funeOS cannot use them. "
                                    "Choose BOOT ANDROID on the player.";
const char* const kStopStockPartsAgain = "Android's parts on this player are not Sony's for {0}, so funeOS cannot be "
                                         "installed again. funeOS on the player was not changed.";
const char* const kStopCrashNet = "funeOS does not start on the player.";
const char* const kStopUpdateFirst = "Update the player to {0} with Sony's updater first, then run this again.";
const char* const kOneCopyReplaced =
    "One of the player's two Android copies is replaced by funeOS and is not in the backup; the other stays.";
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
    std::string t = text;
    for (size_t i = 0; i < args.size(); i++) {
        std::string mark = "{" + std::to_string(i) + "}";
        for (size_t at = t.find(mark); at != std::string::npos; at = t.find(mark, at + args[i].size()))
            t.replace(at, mark.size(), args[i]);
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
