#include "datatable.h"

#include <fnmatch.h>

#include "../board/board.h"
#include "../sys/update.h"
#include "rescueset.h"

namespace fd {

namespace {

constexpr DataTag U = DataTag::User, D = DataTag::Device, S = DataTag::Secret, T = DataTag::State, K = DataTag::Keep;

std::string bare(const char* pattern)
{
    std::string p = pattern;
    while (p.size() > 1 && p.back() == '/')
        p.pop_back();
    return p;
}

int parts(const std::string& s)
{
    int n = 1;
    for (char c : s)
        n += c == '/';
    return n;
}

}

const std::vector<DataKey>& data_keys()
{
    static const std::vector<DataKey> keys = {
        {"outputPriority", D, false, true},
        {"jackDetect", D, false, true},
        {"output", D, false, true},
        {"volumeStep", U},
        {"uiStyle", U, true},
        {"colorScheme", U, true},
        {"dynamicColor", U, true},
        {"kasumi", U, true},
        {"nothingPicture", U},
        {"nothingText", U},
        {"nothingSubtext", U},
        {"background", U},
        {"backgroundDefault", U},
        {"accentOff", U},
        {"accentHue", U},
        {"brightness", D},
        {"wb", D, true},
        {"saverMode", U},
        {"saverSeconds", U},
        {"screenLock", U},
        {"saverLyricsForm", U},
        {"saverLyricsScene", U},
        {"saverBlur", U},
        {"saverFps", U},
        {"screenOffSeconds", D},
        {"idleShutdownMinutes", D},
        {"whenIdle", D},
        {"whenIdleDefault", D},
        {"sleepAfterPause", D},
        {"chargeLimit", D, true},
        {"chargeSpeed", D, true},
        {"lockKnob", D},
        {"powerMenu", D},
        {"screenOffKeys", D},
        {"bootLogo", D},
        {"hold", D},
        {"holdSet", D},
        {"holdModes", D},
        {"swapTrackKeys", D, true},
        {"fourthKey", D, true},
        {"inlineRemote", D},
        {"clock", U},
        {"batteryPercent", U},
        {"statusVolume", U},
        {"nowPlayingWhenIdle", U},
        {"npButtons", U, true},
        {"npButtonsHide", U},
        {"quickplay", U},
        {"artistPhoto", U},
        {"lyricsStyle", U},
        {"noSyncedLyrics", U},
        {"mvStyle", U},
        {"navBar", U},
        {"navOrder", U},
        {"navButton", U},
        {"gestures", U},
        {"pullTiles", D, true},
        {"pullIcons", D, true},
        {"kanaKeys", U},
        {"accentKeys", U},
        {"artists", U},
        {"playThrough", U},
        {"resume", U},
        {"usbMode", D},
        {"usbPromptDefault", D},
        {"usbFeedback", D},
        {"usbOutput", D, false, true},
        {"eqHeadphones", U, false, false, true},
        {"eqBluetooth", U, false, false, true},
        {"eqModeHeadphones", U, false, false, true},
        {"eqModeBluetooth", U, false, false, true},
        {"eqGraphicHeadphones", U, false, false, true},
        {"eqGraphicBluetooth", U, false, false, true},
        {"eqOnHeadphones", U, false, false, true},
        {"eqOnBluetooth", U, false, false, true},
        {"btRole", D},
        {"btCodec", D},
        {"btCodecHeadphones", D},
        {"btAudio", D, false, true},
        {"btHybrid", D},
        {"btRadio", D, false, true},
        {"btReceiver", D},
        {"digitalFilter", D, true},
        {"filterStage", D, true},
        {"outputGain", D, true, false, true},
        {"led", D, true},
        {"ledIdle", D, true},
        {"ledUpTo48k", D, true},
        {"ledUpTo192k", D, true},
        {"ledHigher", D, true},
        {"ledDsd", D, true},
        {"ledSbc", D, true},
        {"ledAacAptx", D, true},
        {"ledLdac", D, true},
        {"ledPhone", D, true},
        {"ledUsbAudio", D, true},
        {"ledCharging", D, true},
        {"ledIdleLevel", D, true},
        {"ledUpTo48kLevel", D, true},
        {"ledUpTo192kLevel", D, true},
        {"ledHigherLevel", D, true},
        {"ledDsdLevel", D, true},
        {"ledSbcLevel", D, true},
        {"ledAacAptxLevel", D, true},
        {"ledLdacLevel", D, true},
        {"ledPhoneLevel", D, true},
        {"ledUsbAudioLevel", D, true},
        {"ledChargingLevel", D, true},
        {"dsdOutput", D, false, true},
        {"jackOutput", D, true, true},
        {"balance", D, true, false, true},
        {"volumeLaw", D, false, false, true},
        {"maxVolume", D, true, false, true},
        {"powerOnVolume", D, true, false, true},
        {"powerOnScale", D, true, false, true},
        {"powerOnLevel", D, true, false, true},
        {"replaygain", U, false, true},
        {"normalization", U, false, true},
        {"crossfade", U},
        {"fbass", U, false, true},
        {"crossfeed", U, false, true},
        {"tube", U, false, true},
        {"dseeHx", U, true},
        {"dcPhase", U, true},
        {"vinyl", U, true},
        {"stereoWidth", U, false, false, true},
        {"companion", S},
        {"scrobble", U},
        {"scrobbleCard", U},
        {"streaming", U},
        {"books", U},
        {"playlists", U},
        {"history", U},
        {"radio", U},
        {"listenStats", U},
        {"apps", U},
        {"onlineLyrics", U},
        {"onlinePhotos", U},
        {"wifiRadio", D, false, true},
        {"airplane", D, false, true},
        {"minorUpdates", D},
        {"btLastPhone", S},
        {"btLastPhoneName", S},
        {"btLastHeadset", S},
        {"btLastHeadsetAdapter", S},
        {"btPhonesA2dp", S},
        {"btPick", S},
        {"companionPhone", S},
        {"lyricsMode", U},
        {"usbDebug", K},
        {"devName", S},
        {"autoUpdateNotice", K},
        {"setupDone", K},
    };
    return keys;
}

const std::vector<DataPath>& data_paths()
{
    static const std::vector<DataPath> paths = {
        {"settings.ini", U},
        {"eqear.ini", U, true},
        {"eq/", U, true},
        {"eq-*", U, true},
        {"state.json", U},
        {"cards/*/queue.bin", U},
        {"cards/*/spot.json", U},
        {"cards/*/history.bin", U},
        {"cards/*/plays.bin", U},
        {"cards/*/pins.bin", U},
        {"cards/*/lyroff.bin", U},
        {"cards/*/playlists.bin", U},
        {"cards/*/books.bin", U},
        {"cards/*/reads.bin", U},
        {"cards/*/through.txt", U},
        {"internal/marks/*", U, true},
        {"playlog.bin", U, true},
        {"playlog.bin.svc", U, true},
        {"playlog.bin.old*", T},
        {"cardlog.bin", U, true},
        {"cardlog.bin.svc", U, true},
        {"cardlog.bin.old*", T},
        {"art/", U},
        {"svc/*.prefs", U},
        {"svc/events.bin", U, true},
        {"bootlogo.*", S},
        {"wifi*", S},
        {"settings.ini.pin", S},
        {"settings.unread", S},
        {"bt/companion.token*", S},
        {"bt/lib/", S, false, true},
        {"bt/BT_Addr", K},
        {"bt/bt_macaddr.txt", K},
        {"bt/machine-id", K},
        {"hiby.slot", K},
        {"hiby.tree", K},
        {"hiby.kept*", K},
        {"scrob/auth*", S},
        {"web/", S},
        {"sync/", S},
        {"ident/", S},
        {"ident/stats/", S, true},
        {"cards/*/chglog.*", S},
        {"internal/media/chglog.*", S},
        {"cards/*/order.bin", S},
        {"svc/*.store*", S},
        {"svc/*.format*", S},
        {"svc/*.floor", S},
        {"svc/apps/", S},
        {"apps/floor.bin", S},
        {"dev/funecon*", S},
        {"bt/funecon.bonds", S},
        {"bt/pairing.pending", S},
        {"bt/pairing.ask", S},
        {"bt/devices", S},
        {"bt.levels", S},
        {"player/", S},
        {"player.new/", S},
        {"player.gone/", S},
        {"player.job", S},
        {"player.result", S},
        {"player.refused", S},
        {"player.went", S},
        {"player.prev", S},
        {"player.prev.next", S},
        {"player.allow", S},
        {"player.back/", S},
        {"player.armed", S},
        {"player.go", S},
        {"settings.failed", T},
#ifdef FD_IMAGE_NOTICE
        {"fw.notice", T},
#endif
        {"runs", T},
        {"rested", T},
        {"safe.next", T},
        {"logs.want*", T},
        {"crashnet", T},
        {"crashnet.build", T},
        {"kstrike", T},
        {"socid", T},
        {"startrec*", T},
        {"kcrash/", T},
        {"dreboot", T},
        {"shutdown.id", T},
        {"cardfw.*", T},
        {"sd.writer", T},
        {"fatcheck.vol", T},
        {"fatfix.*", T},
        {"kseed/", T},
        {"format.pend", T},
        {"format.start", T},
        {"hang.log*", T},
        {"ktext.rec*", T},
        {"crash.log*", T},
        {"crash.rec", T},
        {"funeos.log.kept*", T},
        {"gpufail", T},
        {"svc/", T},
        {"svc/uids.bin", T},
        {"scrob/", T},
        {"art.*", T},
        {"sleep.log", T},
        {"battery.log", T},
        {"battery.use", T},
        {"bootscreen.log", T},
        {"clock.offset", K},
        {"phone.json", T},
        {"clean", T},
        {"dev/", T},
        {"update/", T},
        {"pkg.ck", T},
        {"upd.ck", T},
        {"upd.look", T},
        {"home.bin", T},
        {"cards/*/library.bin", T},
        {"cards/*/paths.bin", T},
        {"cards/*/moves.bin", T},
        {"phonetracks.bin", T, true},
        {"playlog.bin.phone", T, true},
        {".funeos-dir", K},
        {"sdmnt-stray.*", K},
        {"setup/", K},
        {"model", K},
        {"player.floor", K},
        {"player.left", K},
        {"logo.own", K},
        {"logo.own.md5", K},
    };
    return paths;
}

const std::vector<const char*>& data_never()
{
    static const std::vector<const char*> never = {"*.tmp", ".complete", ".carried", "logo.own.new"};
    return never;
}

const DataKey* data_key(const std::string& name)
{
    for (const DataKey& k : data_keys())
        if (name == k.name)
            return &k;
    return nullptr;
}

bool data_key_is(const std::string& name, DataTag tag)
{
    const DataKey* k = data_key(name);
    return k && k->tag == tag;
}

std::vector<std::string> data_keys_tagged(DataTag tag)
{
    std::vector<std::string> out;
    for (const DataKey& k : data_keys())
        if (k.tag == tag)
            out.push_back(k.name);
    return out;
}

std::vector<std::string> data_keys_board()
{
    std::vector<std::string> out;
    for (const DataKey& k : data_keys())
        if (k.board)
            out.push_back(k.name);
    return out;
}

std::vector<std::string> data_keys_loud()
{
    std::vector<std::string> out;
    for (const DataKey& k : data_keys())
        if (k.loud)
            out.push_back(k.name);
    return out;
}

bool data_path_matches(const char* pattern, const std::string& rel)
{
    std::string p = bare(pattern);
    int n = parts(p);
    size_t at = 0;
    for (int i = 0; i < n; i++) {
        at = rel.find('/', at);
        if (at == std::string::npos)
            return i == n - 1 && fnmatch(p.c_str(), rel.c_str(), FNM_PATHNAME) == 0;
        if (i < n - 1)
            at++;
    }
    return fnmatch(p.c_str(), rel.substr(0, at).c_str(), FNM_PATHNAME) == 0;
}

int data_path_rank(const char* pattern)
{
    std::string p = bare(pattern);
    int lit = 0;
    for (char c : p)
        lit += c != '*' && c != '?';
    return parts(p) * 1000 + lit;
}

const DataPath* data_path_of(const std::string& rel)
{
    const DataPath* best = nullptr;
    int rank = -1;
    for (const DataPath& p : data_paths()) {
        int r = data_path_rank(p.pattern);
        if (r > rank && data_path_matches(p.pattern, rel)) {
            best = &p;
            rank = r;
        }
    }
    return best;
}

bool data_path_never(const std::string& rel)
{
    size_t slash = rel.rfind('/');
    std::string base = slash == std::string::npos ? rel : rel.substr(slash + 1);
    for (const char* n : data_never())
        if (fnmatch(n, base.c_str(), 0) == 0)
            return true;
    return false;
}

DataTag data_path_tag(const std::string& rel)
{
    const DataPath* p = data_path_of(rel);
    return p ? p->tag : DataTag::State;
}

const char* data_tag_word(DataTag t)
{
    switch (t) {
    case DataTag::User:
        return "user";
    case DataTag::Device:
        return "device";
    case DataTag::Secret:
        return "secret";
    case DataTag::State:
        return "state";
    case DataTag::Keep:
        return "keep";
    }
    return "state";
}

std::string data_table_text()
{
    auto path = [](const char* p) { return *p ? std::string(p) : std::string("-"); };
    std::string o =
        "version " + std::to_string(kDataTableVersion) + "\nbattery " + std::to_string(update_battery_min()) + "\n";
    o += "supply " + path(board::kBatterySupply) + " " + path(board::kAcOnline) + " " + path(board::kUsbOnline) + "\n";
    if constexpr (board::kExtNeedsCharging)
        o += "charging 1\n";
    for (const DataKey& k : data_keys())
        o += std::string("key ") + data_tag_word(k.tag) + " " + k.name + (k.board ? " board" : "") +
             (k.loud ? " loud" : "") + (k.live ? " live" : "") + "\n";
    for (const DataPath& p : data_paths())
        o += std::string("path ") + data_tag_word(p.tag) + " " + p.pattern + (p.live ? " live" : "") +
             (p.tar ? " tar" : "") + "\n";
    for (const char* n : data_never())
        o += std::string("never ") + n + "\n";
    for (const SetSpec& s : rescueset_specs())
        o += rescueset_line(s) + "\n";
    return o;
}

}
