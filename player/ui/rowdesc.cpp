#include "rowdesc.h"

#include <algorithm>

#include "../board/board.h"
#include "../link/proto.h"

namespace fd {

namespace {

using K = SettingsPage::Key;
namespace kind = proto::val::ROW_KIND;
namespace flag = proto::val::ROW_FLAG;
namespace dk = proto::val::DRAFT_KIND;

std::string off_or(int v, const char* unit) { return v <= 0 ? "OFF" : std::to_string(v) + " " + unit; }

RowDesc steps(const char* id, K k, std::string (*word)(int))
{
    RowDesc d;
    d.id = id;
    d.kind = kind::steps;
    d.ini = true;
    for (int v : row_steps(k)) {
        d.values.push_back(std::to_string(v));
        d.words.push_back(word(v));
    }
    return d;
}

RowDesc words(const char* id, uint8_t kd, bool ini, std::vector<std::string> values, std::vector<std::string> shown)
{
    RowDesc d;
    d.id = id;
    d.kind = kd;
    d.ini = ini;
    d.values = std::move(values);
    d.words = std::move(shown);
    return d;
}

RowDesc fixed(const char* id, uint8_t kd, std::vector<uint8_t> flags)
{
    RowDesc d;
    d.id = id;
    d.kind = kd;
    d.flags = std::move(flags);
    return d;
}

RowDesc range(const char* id, int lo, int hi, int step)
{
    RowDesc d;
    d.id = id;
    d.kind = kind::range;
    d.ini = true;
    d.min = lo;
    d.max = hi;
    d.step = step;
    return d;
}

}

bool RowDesc::has(uint8_t f) const { return std::find(flags.begin(), flags.end(), f) != flags.end(); }

bool RowDesc::settable() const
{
    return id && ini && !has(flag::readOnly) &&
           (kind == kind::choice || kind == kind::steps || kind == kind::range || kind == kind::toggle);
}

std::vector<int> row_steps(SettingsPage::Key k)
{
    switch (k) {
    case K::VolumeStep:
        return token_steps(tok::settings_volumeSteps);
    case K::MaxVolume:
        return token_steps(tok::settings_maxVolumeSteps);
    case K::PowerOnVolume:
        return token_steps(tok::settings_powerOnSteps);
    case K::Brightness:
        return token_steps(tok::settings_brightnessSteps);
    case K::ScreenOff:
        return token_steps(tok::settings_screenOffSteps);
    case K::Idle:
        return token_steps(tok::settings_idleSteps);
    case K::Sleep:
        return token_steps(tok::settings_sleepSteps);
    case K::Crossfade:
        return token_steps(tok::settings_crossfadeSteps);
    default:
        return {};
    }
}

namespace {

RowDesc desc(K k, BtRole role)
{
    const std::vector<std::string> toggle = {"off", "on"}, toggle_words = {"OFF", "ON"};
    switch (k) {
    case K::OutputPriority:
        return words("outputPriority", kind::choice, true, {"newest", "headphones", "bluetooth"},
                     {"NEWEST", "JACK", "BLUETOOTH"});
    case K::VolumeStep:
        return steps("volumeStep", k, [](int v) { return std::to_string(v) + "%"; });
    case K::MaxVolume:
        return steps("maxVolume", k, [](int v) { return std::to_string(v); });
    case K::PowerOnVolume:
        return steps("powerOnScale", k, [](int v) { return v > 0 ? std::to_string(v) : std::string("LAST"); });
    case K::Balance:
        return range("balance", -balance_limit(), balance_limit(), 1);
    case K::Filter: {
        std::vector<std::string> v, w;
        for (size_t i = 0; i < sizeof board::kFilters / sizeof *board::kFilters; i++) {
            v.push_back(std::to_string(i));
            w.push_back(row_upper(board::kFilters[i]));
        }
        return words(kFilterKey, kind::choice, true, v, w);
    }
    case K::BtCodec: {
        std::vector<std::string> v, w;
        for (BtCodec c : codec_steps(role)) {
            v.push_back(codec_word(c));
            w.push_back(row_upper(codec_word(c)));
        }
        RowDesc d = words(role == BtRole::Receiver ? "btCodec" : "btCodecHeadphones", kind::draft, true, v, w);
        d.flags = {flag::restart};
        d.draft = dk::btCodec;
        d.role = role == BtRole::Receiver ? proto::val::BT_ROLE::receiver : proto::val::BT_ROLE::headphones;
        return d;
    }
    case K::SampleRate:
        return fixed("sampleRate", kind::info, {flag::readOnly});
    case K::Replaygain:
        return words("replaygain", kind::choice, true, {"off", "track", "album"}, {"OFF", "TRACK", "ALBUM"});
    case K::Normalization:
        return words("normalization", kind::choice, true, {"off", "normal", "quiet"}, {"OFF", "NORMAL", "QUIET"});
    case K::BtAudio:
        return words("btAudio", kind::toggle, true, toggle, toggle_words);
    case K::BtHybrid: {
        RowDesc d = words("btHybrid", kind::toggle, true, toggle, toggle_words);
        d.role = proto::val::BT_ROLE::receiver;
        return d;
    }
    case K::Led: {
        RowDesc d = words("led", kind::choice, true, {"off", "low", "mid", "high"}, {"OFF", "LOW", "MID", "HIGH"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::Gain: {
        RowDesc d = words("outputGain", kind::choice, true, {"high", "mid", "low"}, {"HIGH", "MID", "LOW"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::DsdOutput: {
        RowDesc d = words("dsdOutput", kind::choice, true, {"dop", "pcm"}, {"DOP", "PCM"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::JackOutput: {
        std::vector<std::string> v, w;
        for (JackOutput o : {JackOutput::Headphones, JackOutput::Line, JackOutput::Coax})
            if (jack_output_listed(o)) {
                v.push_back(jack_output_word(o));
                w.push_back(row_upper(jack_output_shown(o)));
            }
        RowDesc d = words("jackOutput", kind::choice, true, v, w);
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::Crossfade:
        return steps("crossfade", k, [](int v) { return off_or(v, "S"); });
    case K::Eq:
        return fixed("eq", kind::info, {flag::readOnly});
    case K::EarEq:
        return fixed("eqEar", kind::info, {flag::readOnly});
    case K::Crossfeed:
        return words("crossfeed", kind::choice, true, {"off", "default", "chuMoy", "janMeier"},
                     {"OFF", "DEFAULT", "CHU MOY", "JAN MEIER"});
    case K::Tube:
        return words("tube", kind::choice, true, {"off", "low", "mid", "high"}, {"OFF", "LOW", "MID", "HIGH"});
    case K::Bass:
        return words("fbass", kind::choice, true, {"off", "on", "plus"}, {"OFF", "FBASS", "FBASS+"});
    case K::Dsee: {
        RowDesc d = words("dseeHx", kind::toggle, true, toggle, toggle_words);
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::DcPhase: {
        RowDesc d = words("dcPhase", kind::choice, true,
                          {"off", "aLow", "aStandard", "aHigh", "bLow", "bStandard", "bHigh"},
                          {"OFF", "A LOW", "A STANDARD", "A HIGH", "B LOW", "B STANDARD", "B HIGH"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::Vinyl: {
        RowDesc d = words("vinyl", kind::choice, true, {"off", "standard", "arm", "turntable", "surface"},
                          {"OFF", "STANDARD", "ARM RESONANCE", "TURNTABLE", "SURFACE NOISE"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::Width: {
        std::vector<std::string> v, w;
        for (int n : kWidths) {
            v.push_back(n == kWidths[0] ? "off" : std::to_string(n));
            w.push_back(n == kWidths[0] ? "OFF" : std::to_string(n) + "%");
        }
        return words("stereoWidth", kind::choice, true, v, w);
    }
    case K::Artists:
        return words("artists", kind::choice, true, {"album", "track"}, {"ALBUM ARTIST", "TRACK ARTIST"});
    case K::PlayThrough:
        return words("playThrough", kind::choice, true, {"off", "folders", "albums", "playlist", "library"},
                     {"OFF", "FOLDERS", "ALBUMS", "PLAYLIST", "LIBRARY"});
    case K::Resume:
        return words("resume", kind::choice, true, {"off", "track", "position"}, {"OFF", "TRACK", "POSITION"});
    case K::Books:
        return words("books", kind::toggle, true, toggle, toggle_words);
    case K::Playlists:
        return words("playlists", kind::toggle, true, toggle, toggle_words);
    case K::History:
        return words("history", kind::toggle, true, toggle, toggle_words);
    case K::Radio: {
        RowDesc d = words("radio", kind::toggle, true, toggle, toggle_words);
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::CompanionPair:
        return fixed("companionPair", kind::action, {flag::readOnly});
    case K::WebUi:
        return fixed("webui", kind::action, {flag::readOnly});
    case K::DeviceSync:
        return fixed("devicesync", kind::action, {flag::readOnly});
    case K::Wifi:
        return fixed("wifi", kind::info, {flag::readOnly, flag::boardOnly});
    case K::Apps: {
        RowDesc d = words("apps", kind::toggle, true, toggle, toggle_words);
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::Streaming: {
        RowDesc d = words("streaming", kind::toggle, true, toggle, toggle_words);
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::Folders:
        return fixed("folders", kind::info, {flag::readOnly});
    case K::Rescan:
        return fixed("rescan", kind::action, {});
    case K::Format:
        return fixed("format", kind::action, {flag::readOnly});
    case K::ClearHistory:
        return fixed("clearHistory", kind::action, {flag::readOnly});
    case K::Stats:
        return fixed("stats", kind::action, {flag::readOnly});
    case K::CheckCard:
        return fixed("checkCard", kind::action, {flag::readOnly});
    case K::Accent:
        return range("accentHue", 0, (int)((tok::accent_hueCount >> kFxBits) - 1) * (int)(tok::accent_hueStep >> kFxBits),
                     (int)(tok::accent_hueStep >> kFxBits));
    case K::AccentOff:
        return words("accentOff", kind::toggle, true, toggle, toggle_words);
    case K::UiStyle:
        return words("uiStyle", kind::choice, true, {"fune", "rail", "flood", "strip"},
                     {"FUNE", "RAIL (WIP)", "FLOOD", "STRIP"});
    case K::ColorScheme:
        return words("colorScheme", kind::choice, true, {"teal", "red"}, {"TEAL", "RED"});
    case K::DynamicColor:
        return words("dynamicColor", kind::toggle, true, toggle, toggle_words);
    case K::Background: {
        RowDesc d = words("background", kind::choice, true, {"gray", "black"}, {"GRAY", "BLACK"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::Brightness:
        return steps("brightness", k, percent_word);
    case K::Scale:
        return fixed("scale", kind::info, {flag::readOnly});
    case K::Saver:
        return words("saverMode", kind::choice, true, {"off", "on", "charge"}, {"OFF", "ON", "CHARGE"});
    case K::ClockFormat:
        return words("clock", kind::choice, true, {"24h", "12h", "off"}, {"24H", "12H", "OFF"});
    case K::BatteryPercent:
        return words("batteryPercent", kind::toggle, true, toggle, toggle_words);
    case K::StatusVolume:
        return words("statusVolume", kind::toggle, true, toggle, toggle_words);
    case K::ScreenOff:
        return steps("screenOffSeconds", k, [](int s) { return row_upper(row_minutes(s)); });
    case K::Sleep: {
        RowDesc d = steps("sleep", k, [](int m) { return off_or(m, "MIN"); });
        d.kind = kind::draft;
        d.draft = dk::sleep;
        d.ini = false;
        d.min = 0;
        d.max = 999;
        return d;
    }
    case K::Idle:
        return steps("idleShutdownMinutes", k, [](int m) { return off_or(m, "MIN"); });
    case K::WhenIdle: {
        RowDesc d = words("whenIdle", kind::choice, true, {"sleep", "powerOff"}, {"SLEEP", "POWER OFF"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::SleepPause: {
        RowDesc d = words("sleepAfterPause", kind::choice, true, {"0", "5", "15"}, {"RIGHT AWAY", "5 MIN", "15 MIN"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::ChargeLimit: {
        RowDesc d = words("chargeLimit", kind::choice, true, {"off", board::kChargeLimitPref},
                          {"OFF", row_upper(board::kChargeLimitWord)});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::ChargeSpeed: {
        RowDesc d = words("chargeSpeed", kind::choice, true,
                          {std::to_string(board::kChargeFastMa), std::to_string(board::kChargeSlowMa)},
                          {std::to_string(board::kChargeFastMa) + " MA", std::to_string(board::kChargeSlowMa) + " MA"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::Quickplay:
        return words("quickplay", kind::toggle, true, toggle, toggle_words);
    case K::JackDetect: {
        RowDesc d;
        d.words = toggle_words;
        return d;
    }
    case K::UsbHost: {
        RowDesc d = words("usbHost", kind::toggle, true, toggle, toggle_words);
        d.flags = {flag::readOnly, flag::boardOnly};
        return d;
    }
    case K::ScreenLock:
        return words("screenLock", kind::toggle, true, toggle, toggle_words);
    case K::SaverLyricsScene:
        return words("saverLyricsScene", kind::toggle, true, toggle, toggle_words);
    case K::SaverBlur:
        return words("saverBlur", kind::toggle, true, toggle, toggle_words);
    case K::SaverFps:
        return words("saverFps", kind::choice, true, {"30", "60"}, {"30 FPS", "60 FPS"});
    case K::NpWhenIdle:
        return words("nowPlayingWhenIdle", kind::toggle, true, toggle, toggle_words);
    case K::NpButtons: {
        RowDesc d = words("npButtons", kind::choice, true, {"side", "bottom"}, {"SIDE", "BOTTOM"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::NpHide:
        return words("npButtonsHide", kind::toggle, true, toggle, toggle_words);
    case K::ArtistPhoto:
        return words("artistPhoto", kind::toggle, true, toggle, toggle_words);
    case K::LyricsStyle:
        return words("lyricsStyle", kind::choice, true, {"text", "mv"}, {"TEXT", "STATIC MV"});
    case K::NoSynced:
        return words("noSyncedLyrics", kind::choice, true, {"saver", "text"}, {"SAVER", "TEXT"});
    case K::MvStyle: {
        std::vector<std::string> v, w;
        for (int i = 0; i < (int)MvStyle::Count; i++) {
            v.push_back(mv_style_word((MvStyle)i));
            w.push_back(row_upper(mv_style_shown((MvStyle)i)));
        }
        v.push_back(kMvRandom);
        w.push_back(row_upper(kMvRandomShown));
        return words("mvStyle", kind::choice, true, std::move(v), std::move(w));
    }
    case K::NavBar:
        return words("navBar", kind::toggle, true, toggle, toggle_words);
    case K::NavOrder:
        return words("navOrder", kind::choice, true, {"backLeft", "backRight"}, {"BACK LEFT", "BACK RIGHT"});
    case K::NavButton:
        return words("navButton", kind::choice, true, {"play", "np", "bt", "next", "shuffle", "search", "settings"},
                     {"PLAY/PAUSE", "NOW PLAYING", "BLUETOOTH", "NEXT", "SHUFFLE ALL", "SEARCH", "SETTINGS"});
    case K::Gestures:
        return words("gestures", kind::toggle, true, toggle, toggle_words);
    case K::KanaKeys:
        return words("kanaKeys", kind::toggle, true, toggle, toggle_words);
    case K::AccentKeys:
        return words("accentKeys", kind::toggle, true, toggle, toggle_words);
    case K::LockKnob:
        return words("lockKnob", kind::toggle, true, toggle, toggle_words);
    case K::PowerMenu:
        return words("powerMenu", kind::toggle, true, toggle, toggle_words);
    case K::OffKeys:
        return words("screenOffKeys", kind::choice, true, {"all", "play", "none"}, {"ALL", "PLAY ONLY", "NONE"});
    case K::BootLogo: {
        RowDesc d = board::kBootLogoOwn
                        ? words("bootLogo", kind::choice, true, {"fune", "original"}, {"FUNE", "ORIGINAL"})
                        : words("bootLogo", kind::choice, true, {"fune", "picture"}, {"FUNE", "PICTURE"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::Hold: {
        RowDesc d = words("hold", kind::choice, true, {"screen", "keys", "both"}, {"SCREEN ONLY", "KEYS ONLY", "BOTH"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::SwapKeys: {
        RowDesc d = words("swapTrackKeys", kind::toggle, true, toggle, toggle_words);
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::FourthKey: {
        RowDesc d = words("fourthKey", kind::choice, true, {"play", "previous"}, {"PLAY/PAUSE", "PREVIOUS"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::Remote:
        return words("inlineRemote", kind::toggle, true, toggle, toggle_words);
    case K::UsbMode: {
        RowDesc d = words("usbMode", kind::draft, true, {"prompt", "storage", "charge"},
                          {"ASK", "STORAGE", "CHARGE"});
        if (board::kUsbDac) {
            d.values.push_back("audio");
            d.words.push_back("AUDIO");
        }
        if (board::mtp()) {
            d.values.push_back("mtp");
            d.words.push_back("MTP");
        }
        if (usb_web_listed()) {
            d.values.push_back("web");
            d.words.push_back("WEB UI");
        }
        d.draft = dk::usbMode;
        return d;
    }
    case K::UsbFeedback: {
        RowDesc d = words("usbFeedback", kind::toggle, true, toggle, toggle_words);
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::UsbOutput: {
        RowDesc d = words("usbOutput", kind::choice, true, {"headphones", "bluetooth"}, {"JACK", "BLUETOOTH"});
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::UsbStorage:
        return fixed("usbStorage", kind::action, {flag::readOnly});
    case K::UsbDebug: {
        RowDesc d = words("usbDebug", kind::toggle, true, toggle, toggle_words);
        d.flags = {flag::readOnly, flag::boardOnly};
        return d;
    }
    case K::DateTime:
    case K::SelectDate:
    case K::SelectTime:
    case K::Zone: {
        RowDesc d = fixed("dateTime", kind::draft, {});
        d.draft = dk::clock;
        return d;
    }
    case K::Companion: {
        RowDesc d = words("companion", kind::toggle, true, toggle, toggle_words);
        d.flags = {flag::readOnly, flag::boardOnly};
        return d;
    }
    case K::Scrobble:
        return words("scrobble", kind::toggle, true, toggle, toggle_words);
    case K::OnlineLyrics:
    case K::OnlinePhotos:
    case K::HoldScreen:
    case K::HoldVolume:
    case K::HoldPlay:
    case K::HoldSkip:
    case K::HoldPower:
    case K::HoldAirplane:
    case K::HoldLowPower:
        return words(nullptr, kind::toggle, true, toggle, toggle_words);
    case K::MinorUpdates: {
        RowDesc d = words("minorUpdates", kind::toggle, true, toggle, toggle_words);
        d.flags = {flag::boardOnly};
        return d;
    }
    case K::About:
        return fixed("about", kind::info, {flag::readOnly});
    default:
        return {};
    }
}

bool web_row(K k)
{
    switch (k) {
    case K::OutputPriority:
    case K::VolumeStep:
    case K::Balance:
    case K::Gain:
    case K::Filter:
    case K::DsdOutput:
    case K::JackOutput:
    case K::SampleRate:
    case K::EarEq:
    case K::Eq:
    case K::Crossfeed:
    case K::Tube:
    case K::Bass:
    case K::Dsee:
    case K::DcPhase:
    case K::Vinyl:
    case K::Width:
    case K::Replaygain:
    case K::Normalization:
    case K::Crossfade:
    case K::Rescan:
    case K::Artists:
    case K::PlayThrough:
    case K::Resume:
    case K::Radio:
    case K::Brightness:
    case K::Led:
    case K::Accent:
    case K::AccentOff:
    case K::Background:
    case K::Scale:
    case K::ClockFormat:
    case K::BatteryPercent:
    case K::StatusVolume:
    case K::Saver:
    case K::SaverLyricsScene:
    case K::SaverBlur:
    case K::SaverFps:
    case K::NpWhenIdle:
    case K::NpButtons:
    case K::NpHide:
    case K::Quickplay:
    case K::ArtistPhoto:
    case K::LyricsStyle:
    case K::NoSynced:
    case K::MvStyle:
    case K::NavBar:
    case K::NavOrder:
    case K::NavButton:
    case K::Gestures:
    case K::KanaKeys:
    case K::AccentKeys:
        return true;
    default:
        return false;
    }
}

}

RowDesc row_desc(SettingsPage::Key k, BtRole role)
{
    RowDesc d = desc(k, role);
    d.web = d.id && web_row(k);
    return d;
}

RowDesc update_row() { return fixed("update", kind::action, {flag::readOnly, flag::boardOnly}); }

RowDesc minor_updates_row() { return desc(SettingsPage::Key::MinorUpdates, BtRole::Receiver); }

}
