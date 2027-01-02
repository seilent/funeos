#include "prefs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <sys/statvfs.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/logevent.h"
#include "../lib/chglog.h"
#include "../lib/ident.h"
#include "../lib/persist.h"
#include "../lib/thumbs.h"
#include "../lib/util.h"
#include "../link/proto.h"
#include "accent.h"
#include "keyboard.h"
#include "player.h"

namespace fd {

namespace {

const char* kOutputs[] = {"auto", "headphones", "bluetooth"};
const char* kUsbModes[] = {"storage", "charge", "audio", "mtp", "prompt", "web"};
static_assert(std::size(kUsbModes) == (size_t)UsbMode::Web + 1);
const char* kCodecs[] = {"auto", "ldac", "aptx", "aac", "sbc"};
const char* kOffKeys[] = {"all", "play", "none"};
const char* kBootLogos[] = {"fune", "picture", "original"};
const char* kHolds[] = {"screen", "keys", "both"};
const char* kFourthKeys[] = {"play", "previous"};
const char* kClocks[] = {"24h", "12h", "off"};
const char* kBackgrounds[] = {"gray", "black"};
const char* kUiStyles[] = {"fune", "rail", "flood", "strip"};
const char* kColorSchemes[] = {"teal", "red"};
const char* kReplayGains[] = {"off", "track", "album"};
const char* kNormalizations[] = {"off", "normal", "quiet"};
const char* kCrossfeeds[] = {"off", "janMeier", "chuMoy", "default"};
const char* kTubes[] = {"off", "low", "mid", "high"};
const char* kBasses[] = {"off", "on", "plus"};
const char* kDcPhases[] = {"off", "aLow", "aStandard", "aHigh", "bLow", "bStandard", "bHigh"};
const char* kVinyls[] = {"off", "standard", "arm", "turntable", "surface"};
const char* kPlayThrough[] = {"off", "folders", "albums", "playlist", "library"};
const char* kResumes[] = {"off", "track", "position"};
const char* kNavOrders[] = {"backLeft", "backRight"};
const char* kLyricsStyles[] = {"text", "mv"};
const char* kArtistsBy[] = {"album", "track"};
const char* kNoSynced[] = {"saver", "text"};
const char* kNpButtons[] = {"side", "bottom"};
const char* kNavButtonWords[] = {"play", "np", "bt", "next", "shuffle", "search", "settings"};
const char* kSaverModes[] = {"off", "on", "charge"};
const char* kLedSlotKeys[] = {"ledIdle", "ledUpTo48k", "ledUpTo192k", "ledHigher", "ledDsd", "ledSbc",
                             "ledAacAptx", "ledLdac", "ledPhone", "ledUsbAudio", "ledCharging"};
const char* kLedLevelKeys[] = {"ledIdleLevel", "ledUpTo48kLevel", "ledUpTo192kLevel", "ledHigherLevel",
                               "ledDsdLevel", "ledSbcLevel", "ledAacAptxLevel", "ledLdacLevel",
                               "ledPhoneLevel", "ledUsbAudioLevel", "ledChargingLevel"};
const char* kLedSlotTitles[] = {"idle", "up to 48k", "up to 192k", "above 192k", "dsd", "sbc",
                                "aac and aptx", "ldac", "phone stream", "usb audio", "charging"};
static_assert(std::size(kLedSlotKeys) == (size_t)kLedSlots && std::size(kLedSlotTitles) == (size_t)kLedSlots &&
              std::size(kLedLevelKeys) == (size_t)kLedSlots);

int led_slot_of(const std::string& k)
{
    for (int i = 0; i < kLedSlots; i++)
        if (k == kLedSlotKeys[i])
            return i;
    return -1;
}

int led_level_slot_of(const std::string& k)
{
    for (int i = 0; i < kLedSlots; i++)
        if (k == kLedLevelKeys[i])
            return i;
    return -1;
}

bool by_rate(LedSlot s) { return s == LedSlot::Phone || s == LedSlot::Usb; }

int led_pick_at(LedSlot s, int8_t pick)
{
    return pick >= 0 && pick < (int)board::kLedPicks.size() ? pick : board::kLedDefaults[(size_t)s];
}

bool parse_codec(const std::string& v, BtRole r, BtCodec& out)
{
    for (BtCodec c : codec_steps(r))
        if (v == kCodecs[(int)c]) {
            out = c;
            return true;
        }
    return false;
}

bool dev_name_ok(const std::string& v)
{
    if (v.empty() || v.size() > (size_t)proto::webLabelMaxBytes)
        return false;
    return std::none_of(v.begin(), v.end(), [](char c) { return (uint8_t)c < 0x20 || c == 0x7f; });
}

std::array<std::string, kPullPlaces> pull_words(const std::string& v)
{
    std::array<std::string, kPullPlaces> out;
    size_t at = 0;
    for (std::string& w : out) {
        size_t c = std::min(v.find(',', at), v.size());
        w = trim(std::string_view(v).substr(at, c - at));
        at = std::min(c + 1, v.size());
    }
    return out;
}

void pull_tiles_read(const std::string& v, PullTiles& t)
{
    std::array<std::string, kPullPlaces> w = pull_words(v);
    t.fn.fill(PullFn::None);
    for (size_t i = 0; i < w.size(); i++)
        for (const PullTile& k : kPullTiles)
            if (w[i] == k.word && t.place(k.fn) < 0)
                t.fn[i] = k.fn;
}

void pull_icons_read(const std::string& v, PullTiles& t)
{
    std::array<std::string, kPullPlaces> w = pull_words(v);
    for (size_t i = 0; i < w.size(); i++)
        t.icon[i] = pull_icon(w[i]);
}

bool address(const std::string& v)
{
    if (v.size() != 17)
        return false;
    for (size_t i = 0; i < v.size(); i++)
        if (i % 3 == 2 ? v[i] != ':' : !isxdigit((unsigned char)v[i]))
            return false;
    return true;
}

}

std::string hold_lines(uint8_t set)
{
    auto words = [set](uint8_t of) {
        std::string out;
        for (const HoldClass& c : kHoldClasses)
            if (set & c.bits & of)
                out += (out.empty() ? "" : ",") + std::string(c.word);
        return out.empty() ? "none" : out;
    };
    return std::string("hold=") + kHolds[hold_near(set)] + "\nholdSet=" + words(kLockAll) + "\nholdModes=" +
           words(kHoldActs) + "\n";
}

std::string pull_tiles_text(const PullTiles& t)
{
    std::string out;
    for (PullFn f : t.fn)
        out += (out.empty() ? "" : ",") + std::string(f == PullFn::None ? "none" : pull_tile(f).word);
    return out;
}

std::string pull_icons_text(const PullTiles& t)
{
    std::string out;
    for (int i = 0; i < kPullPlaces; i++) {
        int at = t.icon[(size_t)i];
        out += std::string(i ? "," : "") + (at < 0 ? "" : kPullIcons[at].word);
    }
    return out;
}

int hold_near(uint8_t set)
{
    bool touch = set & kLockTouch, keys = set & kLockKeys;
    return !keys ? 0 : touch ? 2 : 1;
}

uint8_t hold_near_set(int near)
{
    constexpr uint8_t keys = kLockKeys & ~kLockPower;
    return near == 0 ? kLockTouch : near == 1 ? keys : uint8_t(kLockTouch | keys);
}

std::vector<std::string> ini_words(const std::string& value)
{
    std::vector<std::string> out;
    size_t at = 0;
    while (at <= value.size()) {
        size_t c = value.find(',', at);
        std::string w = trim(std::string_view(value).substr(at, c == std::string::npos ? std::string::npos : c - at));
        if (!w.empty())
            out.push_back(w);
        if (c == std::string::npos)
            break;
        at = c + 1;
    }
    return out;
}

bool hold_set_of(const std::string& value, uint8_t& out, uint8_t of)
{
    uint8_t set = 0;
    for (const std::string& w : ini_words(value))
        for (const HoldClass& c : kHoldClasses)
            if (w == c.word)
                set |= c.bits & of;
    if (!set && value != "none")
        return false;
    out = set;
    return true;
}

std::string hold_set_shown(uint8_t set)
{
    bool all = (set & kLockAll) == kLockAll;
    std::string out = !all ? "" : set & kHoldActs ? "all locks" : "all";
    for (const HoldClass& c : kHoldClasses)
        if (set & c.bits && !(all && c.bits & kLockAll))
            out += (out.empty() ? "" : ", ") + std::string(c.word);
    return out.empty() ? "none" : out;
}

const char* hold_acts_shown(uint8_t set)
{
    bool air = set & kHoldAirplane, low = set & kHoldLowPower;
    return air && low ? "airplane and low power mode" : air ? "airplane mode" : low ? "low power mode" : "";
}

bool card_picture_name(const std::string& v)
{
    size_t dot = v.rfind('.');
    if (dot == std::string::npos || v[0] == '.' || v[0] == ' ' || v.find('/') != std::string::npos)
        return false;
    std::string ext = v.substr(dot + 1);
    for (char& c : ext)
        c = (char)tolower((unsigned char)c);
    return ext == "jpg" || ext == "jpeg" || ext == "png";
}

const char* led_pick_key(LedSlot s, int8_t pick)
{
    if constexpr (!board::kLedPicks.empty()) {
        int i = led_pick_at(s, pick);
        if (i >= 0)
            return board::kLedPicks[(size_t)i].key;
    }
    return "byRate";
}

int balance_limit() { return (int)(tok::settings_balanceMax / tok::settings_balanceStep); }

const char* codec_word(BtCodec c) { return kCodecs[(int)c]; }

const char* play_through_word(PlayThrough m) { return kPlayThrough[(int)m]; }

const char* resume_word(Resume m) { return kResumes[(int)m]; }

const char* led_word(LedLevel l)
{
    static const char* const w[] = {"off", "low", "mid", "high"};
    return w[(int)l];
}

const char* led_slot_key(LedSlot s) { return kLedSlotKeys[(int)s]; }

const char* led_slot_level_key(LedSlot s) { return kLedLevelKeys[(int)s]; }

const char* led_slot_title(LedSlot s) { return kLedSlotTitles[(int)s]; }

bool led_pick_of(LedSlot s, const std::string& word, int8_t& out)
{
    if (word == "byRate" && by_rate(s)) {
        out = -1;
        return true;
    }
    for (size_t i = 0; i < board::kLedPicks.size(); i++)
        if (word == board::kLedPicks[i].key) {
            out = (int)i == board::kLedDefaults[(size_t)s] ? -1 : (int8_t)i;
            return true;
        }
    return false;
}

bool led_level_of(const std::string& word, LedLevel& out)
{
    for (LedLevel l : {LedLevel::Low, LedLevel::Mid, LedLevel::High})
        if (word == led_word(l)) {
            out = l;
            return true;
        }
    return false;
}

const char* led_pick_word(LedSlot s, int8_t pick)
{
    if constexpr (!board::kLedPicks.empty()) {
        int i = led_pick_at(s, pick);
        if (i >= 0)
            return board::kLedPicks[(size_t)i].word;
    }
    return "by rate";
}

std::vector<int8_t> led_picks(LedSlot s)
{
    std::vector<int8_t> out;
    if (board::kLedPicks.empty())
        return out;
    if (by_rate(s))
        out.push_back(-1);
    for (size_t i = 0; i < board::kLedPicks.size(); i++)
        out.push_back((int8_t)i);
    return out;
}

const char* saver_mode_word(SaverMode m) { return kSaverModes[(int)m]; }

const char* gain_word(OutputGain g) { return g == OutputGain::High ? "high" : g == OutputGain::Mid ? "mid" : "low"; }

const char* jack_output_word(JackOutput o)
{
    static const char* const w[] = {"headphones", "line", "coax"};
    return w[(int)o];
}

const char* usb_output_word(const Prefs& p, bool headset)
{
    if (p.usb_output != UsbOutput::Bluetooth)
        return "jack";
    return headset ? "bluetooth" : "bluetooth (not connected)";
}

const char* priority_word(OutputPriority v)
{
    static const char* const w[] = {"newest", "headphones", "bluetooth"};
    return w[(int)v];
}

const char* scrobble_word(Scrobble v)
{
    static const char* const w[] = {"off", "on"};
    return w[(int)v];
}

const char* scrobble_shown(Scrobble v)
{
    static const char* const w[] = {"off", "on"};
    return w[(int)v];
}

std::string scrobble_shown(Scrobble v, bool parked)
{
    return std::string(scrobble_shown(v)) + (parked && v == Scrobble::On ? " (paused)" : "");
}

const char* lyrics_style_shown(LyricsStyle v)
{
    static const char* const w[] = {"text", "static mv"};
    return w[(int)v];
}

const char* artists_shown(ArtistsBy v)
{
    static const char* const w[] = {"album artist", "track artist"};
    return w[(int)v];
}

const char* no_synced_shown(NoSynced v)
{
    static const char* const w[] = {"saver", "text"};
    return w[(int)v];
}

const char* np_buttons_shown(NpButtons v) { return kNpButtons[(int)v]; }

const char* nav_order_shown(NavOrder v)
{
    static const char* const w[] = {"back left", "back right"};
    return w[(int)v];
}

const char* nav_button_shown(NavButton v)
{
    static const char* const w[] = {"play/pause", "now playing", "bluetooth", "next", "shuffle all", "search", "settings"};
    return w[(int)v];
}

const char* priority_shown(OutputPriority v)
{
    static const char* const w[] = {"newest", "jack", "bluetooth"};
    return w[(int)v];
}

const char* jack_output_shown(JackOutput o)
{
    static const char* const w[] = {"headphones", "line out", "coax"};
    return w[(int)o];
}

bool output_bt(const Prefs& p, bool jack_in)
{
    if (!p.bt_audio || !p.bt_radio)
        return false;
    return !jack_in || p.output_priority != OutputPriority::Headphones;
}

bool pick_stands(const Prefs& p, bool detect)
{
    return !detect && p.bt_pick && p.bt_audio && p.bt_radio && p.output_priority == OutputPriority::Headphones;
}

bool boot_output_bt(const Prefs& p, bool jack_in, bool detect) { return output_bt(p, jack_in) || pick_stands(p, detect); }

namespace {

int power_on_n(int power, int max) { return scale_n(power, percent_volume(max)); }

int pick_under(int n, int max, int (*law)(int, int))
{
    int top = percent_volume(max), best = -1;
    for (int s : token_steps(tok::settings_powerOnSteps))
        if (s > 0 && (best < 0 || (law(s, top) <= n && law(s, top) > law(best, top))))
            best = s;
    return best;
}

int power_on_at(int n, int max) { return pick_under(n, max, scale_n); }

bool old_fits(int number, int n, int max)
{
    int top = percent_volume(max);
    return old_scale_n(number, top) == old_scale_n(pick_under(n, max, old_scale_n), top);
}

int old_number(const Prefs& p)
{
    if (p.power_on_level <= 0 || old_fits(p.power_on_volume, p.power_on_level, p.max_volume))
        return p.power_on_volume;
    return pick_under(p.power_on_level, p.max_volume, old_scale_n);
}

void power_on_set(Prefs& p, int n)
{
    p.power_on_level = board::kVolumeCurve ? std::min(n, percent_volume(p.max_volume)) : n;
    if (power_on_n(p.power_on_volume, p.max_volume) != p.power_on_level)
        p.power_on_volume = power_on_at(p.power_on_level, p.max_volume);
}

}

void power_on_pick(Prefs& p, int number)
{
    int n = power_on_n(number, p.max_volume);
    bool shown = number == p.power_on_volume && p.power_on_level > 0;
    p.power_on_volume = number;
    p.power_on_level = shown ? std::min(n, p.power_on_level) : n;
}

void gain_raise(Prefs& p, const Prefs& before)
{
    int raise = full_scale_n((int)p.output_gain) - full_scale_n((int)before.output_gain);
    if (raise > 0 && p.power_on_level > 0)
        power_on_set(p, under_gain(p.power_on_level, raise));
}

void power_on_keep(Prefs& p, const Prefs& before)
{
    if (p.max_volume != before.max_volume && p.power_on_level > 0)
        power_on_set(p, p.power_on_level);
}

Prefs import_volume(const Prefs& cur, const Prefs& back)
{
    Prefs p = cur;
    p.max_volume = std::min(back.max_volume, cur.max_volume);
    if (cur.power_on_level <= 0)
        return p;
    power_on_set(p, back.power_on_level > 0 ? std::min(cur.power_on_level, back.power_on_level) : cur.power_on_level);
    if (!board::kVolumeCurve && p.power_on_volume > p.max_volume) {
        int best = 0;
        for (int s : token_steps(tok::settings_powerOnSteps))
            if (s > 0 && s <= p.max_volume && s > best)
                best = s;
        power_on_pick(p, best);
    }
    return p;
}

std::vector<BtCodec> codec_steps(BtRole r)
{
    if (r == BtRole::Receiver)
        return {BtCodec::Auto, BtCodec::Aptx, BtCodec::Aac, BtCodec::Sbc};
    return {BtCodec::Auto, BtCodec::Ldac, BtCodec::Aptx, BtCodec::Aac, BtCodec::Sbc};
}

namespace {

std::string g_marker = "/etc/funeos/testkey";
std::atomic<int> g_marked{-1};

}

bool usb_debug_default()
{
    if (board::kAdbAtStart)
        return false;
    if (!board::kAdbToggle)
        return true;
    int m = g_marked.load();
    if (m < 0) {
        std::vector<uint8_t> in;
        m = read_file(g_marker, in, 4096) && trim(std::string(in.begin(), in.end())) == "1" ? 1 : 0;
        g_marked.store(m);
    }
    return m == 1;
}

void set_usb_debug_marker(const std::string& path)
{
    g_marker = path;
    g_marked.store(-1);
}

namespace {

std::string prefs_lines(const Prefs& p, bool file)
{
    std::string o;
    auto kv = [&](const char* k, const std::string& v) {
        if (v.find_first_of("\r\n") == std::string::npos)
            o += std::string(k) + "=" + v + "\n";
    };
    kv("outputPriority", priority_word(p.output_priority));
    kv("jackDetect", p.jack_detect ? "on" : "off");
    kv("volumeStep", std::to_string(p.volume_step));
    kv("uiStyle", kUiStyles[(int)p.ui_style]);
    kv("colorScheme", kColorSchemes[(int)p.color_scheme]);
    kv("dynamicColor", p.dynamic_color ? "on" : "off");
    if (board::kStyleListed)
        kv("kasumi", p.kasumi ? "on" : "off");
    kv("nothingPicture", p.nothing_picture);
    kv("nothingText", p.nothing_text);
    kv("nothingSubtext", p.nothing_subtext);
    kv("background", kBackgrounds[(int)p.background]);
    if (board::kBackgroundRow)
        kv("backgroundDefault", "black");
    kv("accentOff", p.accent_off ? "on" : "off");
    kv("accentHue", std::to_string(p.accent_hue));
    kv("brightness", std::to_string(p.brightness));
    if (*board::kPanelGamma)
        kv("wb", std::to_string(p.wb));
    int saver_on = 0;
    for (int s : token_steps(tok::settings_saverSteps))
        if (s > 0 && saver_on == 0)
            saver_on = s;
    kv("saverMode", kSaverModes[(int)p.saver_mode]);
    kv("saverSeconds", std::to_string(p.saver_mode == SaverMode::Off ? 0 : saver_on));
    kv("screenLock", p.screen_lock ? "on" : "off");
    kv("saverLyricsForm", "words");
    kv("saverLyricsScene", p.saver_lyrics_scene ? "on" : "off");
    kv("saverBlur", p.saver_blur ? "on" : "off");
    kv("saverFps", p.saver_half ? "30" : "60");
    kv("screenOffSeconds", std::to_string(p.screen_off_s));
    kv("idleShutdownMinutes", std::to_string(p.idle_min));
    if (board::kSleep)
        kv("whenIdle", p.when_idle == WhenIdle::Sleep ? "sleep" : "powerOff");
    if (board::kIdleSleep)
        kv("whenIdleDefault", "sleep");
    if (board::kSleep && !board::kPlayWakes)
        kv("sleepAfterPause", std::to_string(p.sleep_pause));
    if (board::kChargeLimit)
        kv("chargeLimit", p.charge_limit ? board::kChargeLimitPref : "off");
    if (board::kChargeSpeedRow)
        kv("chargeSpeed", std::to_string(p.charge_speed));
    kv("lockKnob", p.lock_knob ? "on" : "off");
    kv("powerMenu", p.power_menu ? "on" : "off");
    kv("screenOffKeys", kOffKeys[(int)p.off_keys]);
    if (board::kBootLogo || board::kBootLogoOwn)
        kv("bootLogo", kBootLogos[p.boot_logo]);
    if (board::kHasHold)
        o += hold_lines(p.hold_set);
    if (board::kSwapKeys)
        kv("swapTrackKeys", p.swap_keys ? "on" : "off");
    if (board::kFourthKey)
        kv("fourthKey", kFourthKeys[(int)p.fourth_key]);
    kv("inlineRemote", p.remote ? "on" : "off");
    kv("clock", kClocks[(int)p.clock]);
    kv("batteryPercent", p.battery_percent ? "on" : "off");
    kv("statusVolume", p.status_volume ? "on" : "off");
    kv("nowPlayingWhenIdle", p.np_when_idle ? "on" : "off");
    if (kNpForms)
        kv("npButtons", kNpButtons[(int)p.np_buttons]);
    kv("npButtonsHide", p.np_hide ? "on" : "off");
    kv("quickplay", p.quickplay ? "on" : "off");
    kv("artistPhoto", p.artist_photo ? "on" : "off");
    kv("lyricsStyle", kLyricsStyles[(int)p.lyrics_style]);
    kv("noSyncedLyrics", kNoSynced[(int)p.no_synced]);
    kv("mvStyle", p.mv_random ? kMvRandom : mv_style_word(p.mv_style));
    kv("navBar", p.nav_bar ? "on" : "off");
    kv("navOrder", kNavOrders[(int)p.nav_order]);
    kv("navButton", kNavButtonWords[(int)p.nav_button]);
    kv("gestures", p.gestures ? "on" : "off");
    kv("pullTiles", pull_tiles_text(p.pull));
    kv("pullIcons", pull_icons_text(p.pull));
    kv("kanaKeys", p.kana_keys ? "on" : "off");
    kv("accentKeys", p.accent_keys ? "on" : "off");
    kv("artists", kArtistsBy[(int)p.artists]);
    kv("playThrough", kPlayThrough[(int)p.play_through]);
    kv("resume", kResumes[(int)p.resume]);
    kv("books", p.books ? "on" : "off");
    kv("playlists", p.playlists ? "on" : "off");
    kv("history", p.history ? "on" : "off");
    if (board::kHasWifi && p.radio != RadioShown::Auto)
        kv("radio", p.radio == RadioShown::On ? "on" : "off");
    kv("listenStats", p.listen_stats ? "on" : "off");
    kv("usbMode", kUsbModes[(int)p.usb_mode]);
    kv("usbPromptDefault", "on");
    if (board::kAdbToggle || board::kAdbAtStart)
        kv("usbDebug", p.usb_debug ? "on" : "off");
    if (board::uac_feedback())
        kv("usbFeedback", p.usb_feedback ? "on" : "off");
    if (usb_bt_output())
        kv("usbOutput", p.usb_output == UsbOutput::Bluetooth ? "bluetooth" : "headphones");
    kv("eqHeadphones", p.eq[0]);
    kv("eqBluetooth", p.eq[1]);
    kv("eqModeHeadphones", p.eq_graphic[0] ? "graphic" : "parametric");
    kv("eqModeBluetooth", p.eq_graphic[1] ? "graphic" : "parametric");
    kv("eqGraphicHeadphones", p.eq_preset[0]);
    kv("eqGraphicBluetooth", p.eq_preset[1]);
    kv("eqOnHeadphones", p.eq_on[0] ? "on" : "off");
    kv("eqOnBluetooth", p.eq_on[1] ? "on" : "off");
    kv("btRole", p.bt_role == BtRole::Receiver ? "receiver" : "headphones");
    kv("btCodec", kCodecs[(int)p.bt_codec]);
    kv("btCodecHeadphones", kCodecs[(int)p.bt_codec_headphones]);
    kv("btAudio", p.bt_audio ? "on" : "off");
    if (board::kHybrid)
        kv("btHybrid", p.bt_hybrid ? "on" : "off");
    if (board::kBtCleared)
        kv("btRadio", p.bt_radio ? "on" : "off");
    if (pull_tile_listed(PullFn::Airplane) && p.airplane)
        kv("airplane", "on");
    if (board::kStyleUi)
        kv("btReceiver", p.bt_receiver ? "on" : "off");
    kv(kFilterKey, std::to_string(p.filter));
    if (board::kHasFullScale)
        kv("outputGain", gain_word(p.output_gain));
    if (*board::kLed) {
        kv("led", led_word(p.led));
        for (int i = 0; i < kLedSlots; i++)
            kv(kLedSlotKeys[i], led_pick_key((LedSlot)i, p.led_map[(size_t)i]));
        for (int i = 0; i < kLedSlots; i++)
            kv(kLedLevelKeys[i], led_word(p.led_levels[(size_t)i]));
    }
    if (board::kDop)
        kv("dsdOutput", p.dsd_output == DsdOutput::Pcm ? "pcm" : "dop");
    if (kJackOutputRow)
        kv("jackOutput", jack_output_word(p.jack_output));
    kv("balance", std::to_string(p.balance));
    if (board::kVolumeCurve)
        kv("volumeLaw", "steps");
    int listed = p.power_on_level > 0 ? power_on_at(p.power_on_level, 100) : 0;
    kv("maxVolume", std::to_string(p.max_volume));
    kv("powerOnVolume", std::to_string(listed));
    kv("powerOnScale", std::to_string(file ? old_number(p) : p.power_on_volume));
    kv("powerOnLevel", std::to_string(p.power_on_level));
    kv("replaygain", kReplayGains[(int)p.replaygain]);
    kv("normalization", kNormalizations[(int)p.normalization]);
    kv("crossfade", std::to_string(p.crossfade_s));
    kv("crossfeed", kCrossfeeds[(int)p.crossfeed]);
    kv("tube", kTubes[(int)p.tube]);
    kv("fbass", kBasses[(int)p.bass]);
    if (board::kFxId > 0) {
        kv("dseeHx", p.dsee ? "on" : "off");
        kv("dcPhase", kDcPhases[(int)p.dc_phase]);
        kv("vinyl", kVinyls[(int)p.vinyl]);
    }
    kv("stereoWidth", p.width == kWidths[0] ? "off" : std::to_string(p.width));
    kv("companion", p.companion ? "on" : "off");
    kv("scrobble", scrobble_word(p.scrobble));
    if (board::kHasWifi && board::kSvcBoard != 0)
        kv("apps", p.apps ? "on" : "off");
    if (board::kHasWifi) {
        kv("streaming", p.streaming ? "on" : "off");
        kv("wifiRadio", p.wifi_radio ? "on" : "off");
        kv("onlineLyrics", p.fetch_lyrics ? "on" : "off");
        kv("onlinePhotos", p.fetch_art ? "on" : "off");
    }
    if (board::kPlayerPkg)
        kv("minorUpdates", p.minor_updates ? "on" : "off");
    if (board::kPlayerPkg && p.auto_notice)
        kv("autoUpdateNotice", "on");
    kv("setupDone", p.setup_done ? "on" : "off");
    if (!p.bt_last_phone.empty())
        kv("btLastPhone", p.bt_last_phone);
    if (!p.bt_last_phone_name.empty())
        kv("btLastPhoneName", p.bt_last_phone_name);
    if (!p.bt_last_headset.empty())
        kv("btLastHeadset", p.bt_last_headset);
    if (!p.bt_last_headset_adapter.empty())
        kv("btLastHeadsetAdapter", p.bt_last_headset_adapter);
    if (p.bt_pick)
        kv("btPick", "on");
    if (!p.bt_phones_a2dp.empty()) {
        std::string v;
        for (const std::string& a : p.bt_phones_a2dp)
            v += (v.empty() ? "" : ",") + a;
        kv("btPhonesA2dp", v);
    }
    if (!p.companion_phone.empty())
        kv("companionPhone", p.companion_phone);
    if (!p.dev_name.empty())
        kv("devName", p.dev_name);
    if (p.lyrics_mode)
        kv("lyricsMode", "on");
    return o;
}

}

WireText prefs_text(const Prefs& p) { return {prefs_lines(p, false)}; }

FileText prefs_file_text(const Prefs& p)
{
    if (kUsbWebKept || p.usb_mode != UsbMode::Web)
        return {prefs_lines(p, true)};
    Prefs q = p;
    q.usb_mode = p.usb_before;
    return {prefs_lines(q, true)};
}

FileText prefs_backup_text(const Prefs& p)
{
    Prefs q = p;
    if (!kUsbWebKept && p.usb_mode == UsbMode::Web)
        q.usb_mode = p.usb_before;
    q.bt_last_phone.clear();
    q.bt_last_phone_name.clear();
    q.bt_last_headset.clear();
    q.bt_last_headset_adapter.clear();
    q.bt_phones_a2dp.clear();
    q.bt_pick = false;
    q.companion_phone.clear();
    q.dev_name.clear();
    q.lyrics_mode = false;
    q.airplane = false;
    std::string t = prefs_lines(q, true), form = "saverLyricsForm=words\n";
    size_t at = t.find(form);
    if (at != std::string::npos)
        t.erase(at, form.size());
    for (const char* k : {"\nusbDebug=", "\nbtRadio=", "\nwifiRadio="}) {
        at = t.find(k);
        if (at != std::string::npos)
            t.erase(at + 1, t.find('\n', at + 1) - at);
    }
    return {t};
}

std::map<std::string, std::string> ini_map(const std::string& text)
{
    std::map<std::string, std::string> m;
    size_t at = 0;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        std::string line = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? text.size() : nl + 1;
        size_t eq = line.find('=');
        if (eq != std::string::npos)
            m[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return m;
}

namespace {

bool setting_here(const std::string& key)
{
    auto in = [&key](std::initializer_list<const char*> l) {
        return std::any_of(l.begin(), l.end(), [&key](const char* k) { return key == k; });
    };
    if (key.compare(0, 3, "led") == 0)
        return *board::kLed;
    if (in({"hold", "holdSet", "holdModes"}))
        return board::kHasHold;
    if (in({"dseeHx", "dcPhase", "vinyl"}))
        return board::kFxId > 0;
    if (in({"streaming", "onlineLyrics", "onlinePhotos"}))
        return board::kHasWifi;
    if (in({"uiStyle", "colorScheme", "dynamicColor", "kasumi", "nothingText", "nothingSubtext"}))
        return board::kStyleListed;
    return key == "apps"            ? board::kHasWifi && board::kSvcBoard != 0
           : key == "whenIdle"      ? board::kSleep
           : key == "npButtons"     ? kNpForms
           : key == "btHybrid"      ? board::kHybrid
           : key == "background"    ? board::kBackgroundRow
           : key == "screenOffKeys" ? !board::kHosted && !board::kHasHold
           : key == "inlineRemote"  ? *board::kInputRemote != 0
           : key == "accentKeys"    ? kAccentKeys
                                    : true;
}

}

bool sync_setting(const std::string& key)
{
    if (!setting_here(key))
        return false;
    for (const char* k : kSyncKeys)
        if (key == k)
            return true;
    for (const char* k : kSyncExtra)
        if (key == k)
            return true;
    return false;
}

namespace {

bool preset_key(const std::string& key)
{
    return key == "eqHeadphones" || key == "eqBluetooth" || key == "eqGraphicHeadphones" || key == "eqGraphicBluetooth";
}

bool old_preset(const std::string& value)
{
    return value.size() > 8 && (value.compare(value.size() - 8, 8, ".old.txt") == 0 ||
                                value.compare(value.size() - 8, 8, ".old.ini") == 0);
}

}

std::string sync_value(const std::string& key, const std::string& value, const std::string& data_dir)
{
    bool path = preset_key(key) && value.compare(0, data_dir.size() + 1, data_dir + "/") == 0;
    return path ? value.substr(data_dir.size() + 1) : value;
}

std::map<std::string, std::string> sync_settings(const std::string& text)
{
    std::map<std::string, std::string> all = ini_map(text), out;
    all.emplace("pullTiles", pull_tiles_text(PullTiles{}));
    all.emplace("pullIcons", pull_icons_text(PullTiles{}));
    for (const auto& kv : all)
        if (sync_setting(kv.first) && !(preset_key(kv.first) && old_preset(kv.second)))
            out.insert(kv);
    return out;
}

bool sync_value_ok(const std::string& key, const std::string& value)
{
    if (value.find_first_of("\r\n") != std::string::npos || value != trim(value))
        return false;
    std::map<std::string, std::string> m =
        sync_settings(prefs_text(parse_prefs(WireText{"whenIdleDefault=sleep\n" + key + "=" + value + "\n"})).s);
    auto it = m.find(key);
    return it != m.end() && it->second == value;
}

std::set<std::string> settings_gone(const std::string& text)
{
    std::map<std::string, std::string> lines = ini_map(text);
    std::set<std::string> gone;
    auto look = [&](const char* k) {
        if (sync_setting(k) && !lines.count(k))
            gone.insert(k);
    };
    for (const char* k : kSyncKeys)
        look(k);
    for (const char* k : kSyncExtra)
        look(k);
    return text.empty() ? std::set<std::string>() : gone;
}

void settings_enter(ChgLog& log, const std::map<std::string, std::string>& values, LogBy by, SettingsOwed* owed)
{
    LogProv pv;
    pv.by_kind = by;
    for (const auto& kv : values) {
        LogItem it;
        it.name = kv.first;
        it.value = kv.second;
        LogPut r = log.change(0, LogKind::Setting, hash64(kv.first), it, pv);
        if (!owed)
            continue;
        std::lock_guard<std::mutex> l(owed->mu);
        owed->gone.erase(kv.first);
        owed->back.erase(kv.first);
        if (r == LogPut::NotReady || r == LogPut::Full)
            owed->values[kv.first] = kv.second;
        else
            owed->values.erase(kv.first);
    }
}

void settings_finds(ChgLog& log, const std::string& path, SettingsOwed* owed)
{
    std::map<std::string, std::string> late, back;
    std::set<std::string> gone;
    if (owed) {
        std::lock_guard<std::mutex> l(owed->mu);
        late = owed->values;
    }
    settings_enter(log, late, LogBy::Unit, owed);
    if (owed) {
        std::lock_guard<std::mutex> l(owed->mu);
        gone = owed->gone;
    }
    std::set<std::string> none;
    for (const std::string& k : gone) {
        LogRec cur;
        LogEntry e;
        int got = log.lookup(0, LogKind::Setting, hash64(k), cur);
        if (got > 0 && !cur.tomb && log_parse(cur.entry, e) && !(e.item.flags & kLogGone))
            back[k] = e.item.value;
        else if (got >= 0)
            none.insert(k);
    }
    if (!gone.empty()) {
        std::lock_guard<std::mutex> l(owed->mu);
        for (const std::string& k : none)
            owed->gone.erase(k);
        owed->back = back;
        owed->given = !back.empty();
    }
    std::vector<uint8_t> b;
    if (!read_file(path, b, 1u << 20) || b.empty())
        return;
    std::string data = dir_of(path), text(b.begin(), b.end());
    std::map<std::string, std::string> lines = ini_map(text);
    LogProv pv;
    for (const auto& kv : sync_settings(text)) {
        LogItem it;
        LogRec cur;
        if (late.count(kv.first) || back.count(kv.first))
            continue;
        it.name = kv.first;
        it.value = sync_value(kv.first, kv.second, data);
        if (log.find(0, LogKind::Setting, hash64(kv.first), cur)) {
            if (lines.count(kv.first))
                log.found(0, LogKind::Setting, hash64(kv.first), it, pv);
            continue;
        }
        it.flags = kLogSeed;
        log.change(0, LogKind::Setting, hash64(kv.first), it, pv);
    }
    log.walked(0, LogKind::Setting);
}

bool fit_audio(Prefs& p, const PrefsRead& read)
{
    if (read.bt_audio || read.output != OutputWord::Headphones || !p.bt_audio)
        return false;
    p.bt_audio = false;
    return true;
}

bool fit_priority(Prefs& p, const PrefsRead& read, bool detect)
{
    OutputPriority want = p.output_priority;
    if (read.output == OutputWord::Headphones)
        want = OutputPriority::Headphones;
    else if (read.output == OutputWord::Bluetooth)
        want = OutputPriority::Bluetooth;
    else if (!detect && (read.output == OutputWord::Auto || (!read.priority && read.output == OutputWord::None)))
        want = OutputPriority::Bluetooth;
    if (!detect && want == OutputPriority::Newest)
        want = OutputPriority::Bluetooth;
    if (want == p.output_priority && read.output == OutputWord::None)
        return false;
    p.output_priority = want;
    return true;
}

bool fit_background(Prefs& p, const PrefsRead& read)
{
    if (!board::kBackgroundRow || read.background_default || p.background != Background::Gray)
        return false;
    p.background = Background::Black;
    return true;
}

bool fit_style(Prefs& p, bool faces, const PrefsRead& read)
{
    bool on = board::kStyleListed && faces;
    style::UiStyle s = on && ui_style_listed(p.ui_style) ? p.ui_style : style::UiStyle::Base;
    style::ColorScheme c = on ? p.color_scheme : board::kStyleScheme;
    bool d = on ? p.dynamic_color : board::kStyleDynamic;
    Background g = read.strip_black && s == style::UiStyle::Strip ? Background::Black : p.background;
    if (s == p.ui_style && c == p.color_scheme && d == p.dynamic_color && g == p.background)
        return false;
    p.ui_style = s;
    p.color_scheme = c;
    p.dynamic_color = d;
    p.background = g;
    return true;
}

namespace {

Prefs parse_lines(const std::string& text, bool file, PrefsRead* read)
{
    Prefs p;
    PrefsRead r;
    bool steps = false, has_max = false, has_power = false, has_scale = false, scale_last = false, has_level = false;
    bool prompt_default = false, has_seconds = false, has_minor = false, idle_marked = false;
    int max_in = 0, power_in = 0, scale_in = 0, level_in = 0, seconds_in = 0, hold_in = -1;
    size_t at = 0;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        std::string line = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? text.size() : nl + 1;
        size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string k = trim(std::string_view(line).substr(0, eq)), v = trim(std::string_view(line).substr(eq + 1));
        int n;
        if (k == "output") {
            for (int i = 0; i < 3; i++)
                if (v == kOutputs[i])
                    r.output = (OutputWord)i;
        } else if (k == "btAudio") {
            r.bt_audio = true;
            p.bt_audio = v != "off";
        } else if (k == "btHybrid") {
            p.bt_hybrid = board::kHybrid && v == "on";
        } else if (k == "btRadio") {
            if (board::kBtCleared)
                p.bt_radio = v != "off";
        } else if (k == "btReceiver") {
            p.bt_receiver = board::kStyleUi && v == "on";
        } else if (k == "wifiRadio") {
            if (board::kHasWifi)
                p.wifi_radio = v != "off";
        } else if (k == "airplane") {
            p.airplane = pull_tile_listed(PullFn::Airplane) && v == "on";
        } else if (k == "outputPriority") {
            r.priority = true;
            for (OutputPriority o : {OutputPriority::Newest, OutputPriority::Headphones, OutputPriority::Bluetooth})
                if (v == priority_word(o))
                    p.output_priority = o;
        } else if (k == "eqHeadphones" || k == "eqBluetooth") {
            if (!v.empty() && v.find('\n') == std::string::npos)
                p.eq[k == "eqBluetooth"] = v;
        } else if (k == "eqModeHeadphones" || k == "eqModeBluetooth") {
            if (v == "graphic" || v == "parametric")
                p.eq_graphic[k == "eqModeBluetooth"] = v == "graphic";
        } else if (k == "eqGraphicHeadphones" || k == "eqGraphicBluetooth") {
            if (!v.empty())
                p.eq_preset[k == "eqGraphicBluetooth"] = v;
        } else if (k == "eqOnHeadphones" || k == "eqOnBluetooth") {
            if (v == "on" || v == "off")
                p.eq_on[k == "eqOnBluetooth"] = v == "on";
        } else if (k == "btRole") {
            if (v == "receiver" || v == "headphones")
                p.bt_role = v == "receiver" ? BtRole::Receiver : BtRole::Headphones;
        } else if (k == "btCodec") {
            parse_codec(v, BtRole::Receiver, p.bt_codec);
        } else if (k == "btCodecHeadphones") {
            parse_codec(v, BtRole::Headphones, p.bt_codec_headphones);
        } else if (k == "btLastPhone" || k == "btLastHeadset") {
            if (address(v))
                (k == "btLastPhone" ? p.bt_last_phone : p.bt_last_headset) = v;
        } else if (k == "btLastHeadsetAdapter") {
            if (address(v))
                p.bt_last_headset_adapter = v;
        } else if (k == "btLastPhoneName") {
            p.bt_last_phone_name = v;
        } else if (k == "btPick") {
            p.bt_pick = v == "on";
        } else if (k == "btPhonesA2dp") {
            p.bt_phones_a2dp.clear();
            for (size_t from = 0, comma = 0; comma != std::string::npos; from = comma + 1) {
                comma = v.find(',', from);
                std::string a = v.substr(from, comma == std::string::npos ? std::string::npos : comma - from);
                if (address(a) && std::find(p.bt_phones_a2dp.begin(), p.bt_phones_a2dp.end(), a) == p.bt_phones_a2dp.end())
                    p.bt_phones_a2dp.push_back(a);
            }
        } else if (k == "companionPhone") {
            if (address(v))
                p.companion_phone = v;
        } else if (k == "lyricsMode") {
            p.lyrics_mode = v == "on";
        } else if (k == "devName") {
            if (dev_name_ok(v))
                p.dev_name = v;
        } else if (k == "companion") {
            r.companion = r.companion || v == "on" || v == "off";
            if (board::kCompanionCleared && (v == "on" || v == "off"))
                p.companion = v == "on";
        } else if (k == "apps") {
            if (board::kHasWifi && board::kSvcBoard != 0 && (v == "on" || v == "off"))
                p.apps = v == "on";
        } else if (k == "streaming") {
            if (board::kHasWifi && (v == "on" || v == "off"))
                p.streaming = v == "on";
        } else if (k == "onlineLyrics") {
            if (board::kHasWifi && (v == "on" || v == "off"))
                p.fetch_lyrics = v == "on";
        } else if (k == "onlinePhotos") {
            if (board::kHasWifi && (v == "on" || v == "off"))
                p.fetch_art = v == "on";
        } else if (k == "minorUpdates") {
            if (board::kPlayerPkg && (v == "on" || v == "off")) {
                p.minor_updates = v == "on";
                has_minor = true;
            }
        } else if (k == "autoUpdateNotice") {
            if (board::kPlayerPkg && (v == "on" || v == "off"))
                p.auto_notice = v == "on";
        } else if (k == "setupDone") {
            if (v == "on" || v == "off") {
                p.setup_done = v == "on";
                r.setup = true;
            }
        } else if (k == "scrobble") {
            p.scrobble = v == scrobble_word(Scrobble::Off) ? Scrobble::Off : Scrobble::On;
        } else if (k == "lockKnob" || k == "inlineRemote") {
            if (v == "on" || v == "off")
                (k == "lockKnob" ? p.lock_knob : p.remote) = v == "on";
        } else if (k == "powerMenu") {
            if (v == "on" || v == "off")
                p.power_menu = v == "on";
        } else if (k == "batteryPercent" || k == "quickplay") {
            if (v == "on" || v == "off")
                (k == "quickplay" ? p.quickplay : p.battery_percent) = v == "on";
        } else if (k == "jackDetect") {
            if (v == "on" || v == "off")
                p.jack_detect = v == "on";
        } else if (k == "statusVolume") {
            if (v == "on" || v == "off")
                p.status_volume = v == "on";
        } else if (k == "uiStyle") {
            r.strip_black = v == "stripOnBlack";
            for (size_t i = 0; i < std::size(kUiStyles); i++)
                if (v == kUiStyles[i] || (r.strip_black && i == (size_t)style::UiStyle::Strip))
                    p.ui_style = (style::UiStyle)i;
        } else if (k == "colorScheme") {
            for (size_t i = 0; i < std::size(kColorSchemes); i++)
                if (v == kColorSchemes[i])
                    p.color_scheme = (style::ColorScheme)i;
        } else if (k == "dynamicColor") {
            if (v == "on" || v == "off")
                p.dynamic_color = v == "on";
        } else if (k == "kasumi") {
            p.kasumi = v == "on";
        } else if (k == "nothingPicture") {
            p.nothing_picture = card_picture_name(v) ? v : std::string();
        } else if (k == "nothingText" || k == "nothingSubtext") {
            (k == "nothingText" ? p.nothing_text : p.nothing_subtext) = v.size() > kNothingTextMax ? std::string() : v;
        } else if (k == "background") {
            for (int i = 0; i < 2; i++)
                if (v == kBackgrounds[i])
                    p.background = (Background)i;
        } else if (k == "saverMode") {
            for (size_t i = 0; i < std::size(kSaverModes); i++)
                if (v == kSaverModes[i]) {
                    r.saver_mode = true;
                    p.saver_mode = (SaverMode)i;
                }
        } else if (k == "screenLock") {
            if (v == "on" || v == "off")
                p.screen_lock = v == "on";
        } else if (k == "saverLyricsForm") {
            r.lyrics_form = v == "words";
        } else if (k == "saverLyricsScene") {
            if (v == "on" || v == "off")
                p.saver_lyrics_scene = v == "on";
        } else if (k == "saverBlur") {
            if (v == "on" || v == "off")
                p.saver_blur = v == "on";
        } else if (k == "saverFps") {
            if (v == "30" || v == "60")
                p.saver_half = v == "30";
        } else if (k == "nowPlayingWhenIdle") {
            if (v == "on" || v == "off")
                p.np_when_idle = v == "on";
        } else if (k == "npButtons") {
            p.np_buttons = !kNpForms             ? NpButtons::Side
                           : v == kNpButtons[1] ? NpButtons::Bottom
                           : v == kNpButtons[0] ? NpButtons::Side
                                                : kNpButtonsFirst;
        } else if (k == "npButtonsHide") {
            if (v == "on" || v == "off")
                p.np_hide = v == "on";
        } else if (k == "artistPhoto") {
            if (v == "on" || v == "off")
                p.artist_photo = v == "on";
        } else if (k == "lyricsStyle") {
            for (size_t i = 0; i < std::size(kLyricsStyles); i++)
                if (v == kLyricsStyles[i])
                    p.lyrics_style = (LyricsStyle)i;
        } else if (k == "noSyncedLyrics") {
            for (size_t i = 0; i < std::size(kNoSynced); i++)
                if (v == kNoSynced[i])
                    p.no_synced = (NoSynced)i;
        } else if (k == "mvStyle") {
            p.mv_style = MvStyle::Classic;
            p.mv_random = v == kMvRandom;
            mv_style_of(v, p.mv_style);
        } else if (k == "navBar") {
            if (v == "on" || v == "off")
                p.nav_bar = v == "on";
        } else if (k == "navOrder") {
            for (size_t i = 0; i < std::size(kNavOrders); i++)
                if (v == kNavOrders[i])
                    p.nav_order = (NavOrder)i;
        } else if (k == "navButton") {
            for (size_t i = 0; i < std::size(kNavButtonWords); i++)
                if (v == kNavButtonWords[i] && nav_button_listed((NavButton)i))
                    p.nav_button = (NavButton)i;
        } else if (k == "gestures") {
            if (v == "on" || v == "off")
                p.gestures = v == "on";
        } else if (k == "pullTiles") {
            pull_tiles_read(v, p.pull);
        } else if (k == "pullIcons") {
            pull_icons_read(v, p.pull);
        } else if (k == "kanaKeys") {
            if (v == "on" || v == "off")
                p.kana_keys = v == "on";
        } else if (k == "accentKeys") {
            if (v == "on" || v == "off")
                p.accent_keys = v == "on";
        } else if (k == "led") {
            for (LedLevel l : {LedLevel::Off, LedLevel::Low, LedLevel::Mid, LedLevel::High})
                if (*board::kLed && v == led_word(l))
                    p.led = l;
        } else if (int i = led_slot_of(k); i >= 0) {
            if (*board::kLed)
                led_pick_of((LedSlot)i, v, p.led_map[(size_t)i]);
        } else if (int j = led_level_slot_of(k); j >= 0) {
            if (*board::kLed)
                led_level_of(v, p.led_levels[(size_t)j]);
        } else if (k == "outputGain") {
            for (OutputGain g : {OutputGain::Low, OutputGain::Mid, OutputGain::High})
                if (board::kHasFullScale && v == gain_word(g))
                    p.output_gain = g;
        } else if (k == "dsdOutput") {
            if (board::kDop && (v == "dop" || v == "pcm"))
                p.dsd_output = v == "pcm" ? DsdOutput::Pcm : DsdOutput::Dop;
        } else if (k == "jackOutput") {
            for (JackOutput o : {JackOutput::Headphones, JackOutput::Line, JackOutput::Coax})
                if (kJackOutputRow && jack_output_listed(o) && v == jack_output_word(o))
                    p.jack_output = o;
        } else if (k == "whenIdle") {
            if (board::kSleep && (v == "sleep" || v == "powerOff"))
                p.when_idle = v == "sleep" ? WhenIdle::Sleep : WhenIdle::PowerOff;
        } else if (k == "sleepAfterPause") {
            for (int m : kSleepPauseMin)
                if (v == std::to_string(m))
                    p.sleep_pause = m;
        } else if (k == "whenIdleDefault") {
            idle_marked = v == "sleep";
        } else if (k == "chargeLimit") {
            p.charge_limit = board::kChargeLimit && v == board::kChargeLimitPref;
        } else if (k == "chargeSpeed") {
            p.charge_speed = board::kChargeSpeedRow && v == std::to_string(board::kChargeSlowMa) ? board::kChargeSlowMa
                                                                                                 : board::kChargeFastMa;
        } else if (k == "clock") {
            for (int i = 0; i < 3; i++)
                if (v == kClocks[i])
                    p.clock = (ClockMode)i;
        } else if (k == "bootLogo") {
            p.boot_logo = kBootFune;
            for (int i = 0; i < 3; i++)
                if (v == kBootLogos[i] && i != (board::kBootLogoOwn ? kBootPicture : kBootOriginal))
                    p.boot_logo = i;
        } else if (k == "screenOffKeys") {
            for (int i = 0; i < 3; i++)
                if (v == kOffKeys[i])
                    p.off_keys = (OffKeys)i;
        } else if (k == "hold") {
            for (int i = 0; i < 3 && board::kHasHold; i++)
                if (v == kHolds[i]) {
                    hold_in = i;
                    p.hold_set = uint8_t(hold_near_set(i) | (p.hold_set & kHoldActs));
                }
        } else if (k == "holdSet") {
            uint8_t set = 0;
            if (board::kHasHold && hold_set_of(v, set) && (hold_in < 0 || hold_near(set) == hold_in))
                p.hold_set = uint8_t(set | (p.hold_set & kHoldActs));
        } else if (k == "holdModes") {
            uint8_t set = 0;
            if (board::kHasHold && hold_set_of(v, set, kHoldActs))
                p.hold_set = uint8_t((p.hold_set & kLockAll) | set);
        } else if (k == "swapTrackKeys") {
            if (board::kSwapKeys && (v == "on" || v == "off"))
                p.swap_keys = v == "on";
        } else if (k == "fourthKey") {
            for (int i = 0; i < 2 && board::kFourthKey; i++)
                if (v == kFourthKeys[i])
                    p.fourth_key = (FourthKey)i;
        } else if (k == "replaygain") {
            for (int i = 0; i < 3; i++)
                if (v == kReplayGains[i])
                    p.replaygain = (ReplayGain)i;
        } else if (k == "normalization") {
            for (int i = 0; i < 3; i++)
                if (v == kNormalizations[i])
                    p.normalization = (Normalization)i;
        } else if (k == "crossfeed") {
            for (int i = 0; i <= fa::kXfeedPresets; i++)
                if (v == kCrossfeeds[i])
                    p.crossfeed = (Crossfeed)i;
        } else if (k == "fbass") {
            for (int i = 0; i < 3; i++)
                if (v == kBasses[i])
                    p.bass = (Bass)i;
        } else if (k == "dseeHx") {
            if (v == "on" || v == "off")
                p.dsee = v == "on";
        } else if (k == "dcPhase") {
            for (int i = 0; i <= (int)DcPhase::BHigh; i++)
                if (v == kDcPhases[i])
                    p.dc_phase = (DcPhase)i;
        } else if (k == "vinyl") {
            for (int i = 0; i <= (int)Vinyl::Surface; i++)
                if (v == kVinyls[i])
                    p.vinyl = (Vinyl)i;
        } else if (k == "tube") {
            for (int i = 0; i <= fa::kTubeDrives; i++)
                if (v == kTubes[i])
                    p.tube = (Tube)i;
        } else if (k == "stereoWidth") {
            for (int w : kWidths)
                if (v == (w == kWidths[0] ? "off" : std::to_string(w)))
                    p.width = w;
        } else if (k == "artists") {
            for (size_t i = 0; i < std::size(kArtistsBy); i++)
                if (v == kArtistsBy[i])
                    p.artists = (ArtistsBy)i;
        } else if (k == "playThrough") {
            for (int i = 0; i < (int)std::size(kPlayThrough); i++)
                if (v == kPlayThrough[i])
                    p.play_through = (PlayThrough)i;
        } else if (k == "resume") {
            for (int i = 0; i < 3; i++)
                if (v == kResumes[i])
                    p.resume = (Resume)i;
        } else if (k == "books") {
            if (v == "on" || v == "off")
                p.books = v == "on";
        } else if (k == "playlists") {
            if (v == "on" || v == "off")
                p.playlists = v == "on";
        } else if (k == "history") {
            if (v == "on" || v == "off")
                p.history = v == "on";
        } else if (k == "radio") {
            if (v == "on" || v == "off")
                p.radio = v == "on" ? RadioShown::On : RadioShown::Off;
        } else if (k == "listenStats") {
            if (v == "on" || v == "off")
                p.listen_stats = v == "on";
        } else if (k == "usbMode") {
            if (v == "dock")
                p.usb_mode = UsbMode::Charge;
            for (UsbMode m : {UsbMode::Prompt, UsbMode::Storage, UsbMode::Charge, UsbMode::Mtp, UsbMode::Web})
                if (v == kUsbModes[(int)m] && (m != UsbMode::Mtp || board::mtp()) &&
                    (m != UsbMode::Web || usb_web_listed()))
                    p.usb_mode = m;
        } else if (k == "usbDebug") {
            if (board::kAdbToggle || board::kAdbAtStart)
                p.usb_debug = v == "on" || (v != "off" && usb_debug_default());
        } else if (k == "usbFeedback") {
            if (board::uac_feedback() && (v == "on" || v == "off"))
                p.usb_feedback = v == "on";
        } else if (k == "usbOutput") {
            if (usb_bt_output() && (v == "headphones" || v == "bluetooth"))
                p.usb_output = v == "bluetooth" ? UsbOutput::Bluetooth : UsbOutput::Headphones;
        } else if (k == "volumeLaw") {
            steps = v == "steps";
        } else if (k == "usbPromptDefault") {
            prompt_default = v == "on";
        } else if (k == "backgroundDefault") {
            r.background_default = v == "black";
        } else if (!parse_int(v, n)) {
            continue;
        } else if (k == "volumeStep") {
            p.volume_step = step_nearest(token_steps(tok::settings_volumeSteps), n);
        } else if (k == "brightness") {
            p.brightness = step_nearest(token_steps(tok::settings_brightnessSteps), n);
        } else if (k == "wb") {
            if (*board::kPanelGamma)
                p.wb = std::clamp(n, 0, kWbSteps);
        } else if (k == "saverSeconds") {
            has_seconds = true;
            seconds_in = step_nearest(token_steps(tok::settings_saverSteps), n);
        } else if (k == "screenOffSeconds") {
            p.screen_off_s = step_nearest(token_steps(tok::settings_screenOffSteps), n);
        } else if (k == "idleShutdownMinutes") {
            p.idle_min = step_nearest(token_steps(tok::settings_idleSteps), n);
        } else if (k == kFilterKey) {
            if (n >= 0 && n < (int)(sizeof board::kFilters / sizeof *board::kFilters))
                p.filter = n;
        } else if (k == "balance") {
            p.balance = std::max(-balance_limit(), std::min(balance_limit(), n));
        } else if (k == "maxVolume") {
            has_max = true;
            max_in = n;
        } else if (k == "powerOnVolume") {
            has_power = true;
            power_in = n;
            scale_last = false;
        } else if (k == "powerOnScale") {
            has_scale = true;
            scale_in = n;
            scale_last = true;
        } else if (k == "powerOnLevel") {
            has_level = true;
            level_in = std::clamp(n, 0, fa::kMaxVolume);
        } else if (k == "crossfade") {
            p.crossfade_s = step_nearest(token_steps(tok::settings_crossfadeSteps), n);
        }
    }
    auto volume_in = [&](const char* list, int v) {
        std::vector<int> l = token_steps(list);
        if (!board::kVolumeCurve || steps)
            return step_nearest(l, v);
        int old = (std::clamp(v, 0, 100) * fa::kMaxVolume + 50) / 100, best = -1;
        for (int s : l)
            if ((s > 0 || v <= 0) && (best < 0 || std::abs(percent_volume(s) - old) < std::abs(percent_volume(best) - old)))
                best = s;
        return best < 0 ? step_nearest(l, v) : best;
    };
    if (!r.saver_mode && has_seconds)
        p.saver_mode = seconds_in > 0 ? SaverMode::On : SaverMode::Off;
    accent_read(text, p.accent_hue, p.accent_off);
    if (!prompt_default && (p.usb_mode == UsbMode::Storage || p.usb_mode == UsbMode::Charge))
        p.usb_mode = UsbMode::Prompt;
    if (has_max)
        p.max_volume = volume_in(tok::settings_maxVolumeSteps, max_in);
    int level = 0;
    if (has_scale && scale_last) {
        p.power_on_volume = step_nearest(token_steps(tok::settings_powerOnSteps), scale_in);
        level = (file ? old_scale_n : scale_n)(p.power_on_volume, percent_volume(p.max_volume));
    } else if (has_power) {
        int s = volume_in(tok::settings_powerOnSteps, power_in);
        level = percent_volume(board::kVolumeCurve ? std::min(s, p.max_volume) : s);
        p.power_on_volume = s > 0 && board::kVolumeCurve ? power_on_at(level, p.max_volume) : s;
    }
    if (file) {
        bool fits = has_scale && scale_last && old_fits(p.power_on_volume, level_in, p.max_volume);
        if (level_in > 0 && (level > 0 || !(has_scale || has_power)))
            level = fits || !level ? level_in : std::min(level, level_in);
        power_on_set(p, level);
    } else {
        p.power_on_level = has_level ? level_in : level;
    }
    if (!has_minor)
        p.auto_notice = false;
    if (board::kIdleSleep && !idle_marked)
        p.when_idle = WhenIdle::Sleep;
    if (!r.setup)
        p.setup_done = false;
    if (read)
        *read = r;
    return p;
}

FileText fit_text(const FileText& file, const Prefs& was, const Prefs& now)
{
    const std::pair<const char*, const char*> steps[] = {
        {"volumeStep", tok::settings_volumeSteps},        {"brightness", tok::settings_brightnessSteps},
        {"saverSeconds", tok::settings_saverSteps},       {"screenOffSeconds", tok::settings_screenOffSteps},
        {"idleShutdownMinutes", tok::settings_idleSteps}, {"crossfade", tok::settings_crossfadeSteps}};
    const std::string& text = file.s;
    std::string written = prefs_file_text(now).s, out;
    std::map<std::string, std::string> before = ini_map(prefs_file_text(was).s), after = ini_map(written), changed;
    for (const auto& [k, v] : after) {
        auto it = before.find(k);
        if (it == before.end() || it->second != v)
            changed[k] = v;
    }
    if (auto it = after.find("whenIdleDefault"); it != after.end() && changed.count("whenIdle"))
        changed["whenIdleDefault"] = it->second;
    std::map<std::string, std::string> left = changed;
    size_t at = 0;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        std::string line = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? text.size() : nl + 1;
        size_t eq = line.find('=');
        std::string k = eq == std::string::npos ? std::string() : trim(std::string_view(line).substr(0, eq));
        if (before.count(k) && !after.count(k))
            continue;
        auto c = changed.find(k);
        int n = 0;
        if (c != changed.end()) {
            line = k + "=" + c->second;
            left.erase(k);
        } else if (eq != std::string::npos && parse_int(trim(std::string_view(line).substr(eq + 1)), n)) {
            for (const auto& [key, list] : steps)
                if (k == key && step_nearest(token_steps(list), n) != n)
                    line = k + "=" + std::to_string(step_nearest(token_steps(list), n));
        }
        out += line;
        if (nl != std::string::npos)
            out += '\n';
    }
    at = 0;
    while (at < written.size()) {
        size_t nl = written.find('\n', at);
        std::string line = written.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? written.size() : nl + 1;
        if (!left.count(line.substr(0, line.find('='))))
            continue;
        if (!out.empty() && out.back() != '\n')
            out += '\n';
        out += line + "\n";
    }
    return {out};
}

}

Prefs parse_prefs(const FileText& text, PrefsRead* read) { return parse_lines(text.s, true, read); }

Prefs parse_prefs(const WireText& text, PrefsRead* read) { return parse_lines(text.s, false, read); }

namespace {

struct PKeyOps {
    const char* key;
    void (*put)(Prefs&, const Prefs&);
};

template <class T, T Prefs::*M>
constexpr PKeyOps pkey_ops(const char* key)
{
    return {key, [](Prefs& a, const Prefs& b) { a.*M = b.*M; }};
}

const PKeyOps kPKeys[] = {
    pkey_ops<bool, &Prefs::wifi_radio>("wifiRadio"),
    pkey_ops<bool, &Prefs::bt_radio>("btRadio"),
    pkey_ops<int, &Prefs::screen_off_s>("screenOffSeconds"),
    pkey_ops<int, &Prefs::brightness>("brightness"),
    pkey_ops<SaverMode, &Prefs::saver_mode>("saverMode"),
    pkey_ops<bool, &Prefs::fetch_lyrics>("onlineLyrics"),
    pkey_ops<bool, &Prefs::fetch_art>("onlinePhotos"),
    pkey_ops<bool, &Prefs::artist_photo>("artistPhoto"),
};

static_assert(sizeof kPKeys / sizeof kPKeys[0] == size_t(PKey::Count), "every overlay key has its accessors");

}

void Overlay::put(PKey k, const Prefs& from)
{
    kPKeys[size_t(k)].put(vals, from);
    mask |= 1u << unsigned(k);
}

Prefs overlay_effective(const Prefs& base, const Overlay& o)
{
    Prefs e = base;
    for (size_t k = 0; k < size_t(PKey::Count); k++)
        if (o.has(PKey(k)))
            kPKeys[k].put(e, o.vals);
    return e;
}

Prefs overlay_view(const Prefs& in, const Prefs& eff, const Overlay& o)
{
    Prefs v = in;
    for (size_t k = 0; k < size_t(PKey::Count); k++)
        if (o.has(PKey(k)))
            kPKeys[k].put(v, eff);
    return v;
}

Prefs overlay_base(const Prefs& in, const Prefs& base, const Overlay& o)
{
    Prefs s = in;
    for (size_t k = 0; k < size_t(PKey::Count); k++)
        if (o.has(PKey(k)))
            kPKeys[k].put(s, base);
    return s;
}

uint32_t overlay_key(const Overlay& o, const std::string& key)
{
    for (size_t k = 0; k < size_t(PKey::Count); k++)
        if (o.has(PKey(k)) && (key == kPKeys[k].key || (PKey(k) == PKey::SaverMode && key == "saverSeconds")))
            return 1u << unsigned(k);
    return 0;
}

void PrefStore::attach(Persist* p, const std::string& dir)
{
    persist_ = p;
    dir_ = dir;
}

PrefStore::Got PrefStore::take_text(bool tell)
{
    constexpr size_t cap = 1u << 16;
    std::vector<uint8_t> in;
    errno = 0;
    if (read_file(path(), in, cap)) {
        text_.s.assign(in.begin(), in.end());
        return Got::Text;
    }
    int e = errno;
    text_.s.clear();
    if (e == ENOENT)
        return Got::None;
    if (tell)
        fprintf(stderr, "funeos: settings.ini not read, nothing is written over it: %s\n",
                e ? strerror(e) : "cut short or over 65536 bytes");
    return Got::Failed;
}

PrefStore::Got PrefStore::count_read(Got got)
{
    std::string mark = dir_ + "/settings.failed", aside = dir_ + "/settings.unread",
                boot = got == Got::Failed ? read_mark("/proc/sys/kernel/random/boot_id") : std::string();
    if (!persist_)
        return got;
    if (got == Got::Failed && (::access(mark.c_str(), F_OK) != 0 || read_mark(mark) == boot)) {
        write_atomic(mark, boot.data(), boot.size(), "", board::kDataMode);
        return got;
    }
    if (got == Got::Failed) {
        if (rename_sync(path().c_str(), aside.c_str()) != 0) {
            fprintf(stderr, "funeos: settings.ini not moved to settings.unread: %s\n", strerror(errno));
            return got;
        }
        log_event("funeos: settings.ini not read in two boots in a row, moved to settings.unread\n");
        got = Got::None;
    }
    if (::unlink(mark.c_str()) == 0)
        fsync_dir(dir_);
    else if (errno != ENOENT)
        fprintf(stderr, "funeos: settings.failed not removed: %s\n", strerror(errno));
    return got;
}

void PrefStore::load()
{
    read_ = PrefsRead{};
    Got got = count_read(take_text(true));
    told_ = false;
    disk_ = got == Got::Failed ? Disk::Unread : Disk::Ours;
    p_ = got == Got::Text ? parse_prefs(text_, &read_) : Prefs{};
    if (!kUsbWebKept && p_.usb_mode == UsbMode::Web)
        p_.usb_mode = UsbMode::Prompt;
    if (!read_.lyrics_form)
        p_.saver_lyrics_scene = false;
    if ((board::kAdbToggle || board::kAdbAtStart) && !settings_trusted(dir_))
        p_.usb_debug = usb_debug_default();
    p_.airplane = p_.airplane && p_.pull.place(PullFn::Airplane) >= 0;
    base_ = p_;
    dirty_ = false;
    rev_++;
}

bool PrefStore::under_text(FileText& out)
{
    if (disk_ == Disk::Unread) {
        Got got = take_text(false);
        if (got == Got::Failed) {
            if (!told_)
                fprintf(stderr, "funeos: settings.ini still not read, changes last until the player ends\n");
            told_ = true;
            return false;
        }
        count_read(got);
        disk_ = got == Got::Text ? Disk::Under : Disk::Ours;
        if (disk_ == Disk::Ours) {
            out = prefs_file_text(p_);
            return true;
        }
        log_event("funeos: settings.ini read now, this run's changes go on top, the rest counts from the next start\n");
    }
    out = fit_text(text_, base_, p_);
    if (p_.power_on_level == base_.power_on_level) {
        Prefs had = parse_prefs(text_), next = parse_prefs(out), low = next;
        if (had.power_on_level > 0) {
            power_on_set(low, std::min(low.power_on_level, had.power_on_level));
            gain_raise(low, had);
            out = fit_text(out, next, low);
        }
    }
    base_ = p_;
    if (out.s == text_.s)
        return false;
    text_ = out;
    return true;
}

int64_t PrefStore::delay() { return tok::settings_writeDelay >> kFxBits; }

void PrefStore::set(const Prefs& p, int64_t now)
{
    if (p == p_)
        return;
    if (disk_ == Disk::Unread && p.usb_debug != p_.usb_debug)
        base_.usb_debug = p_.usb_debug;
    UsbMode before = p_.usb_mode == UsbMode::Web ? p_.usb_before : p_.usb_mode;
    read_.companion = read_.companion || p.companion_phone != p_.companion_phone || (p_.companion && !p.companion);
    p_ = p;
    p_.usb_before = before;
    dirty_ = true;
    changed_ = now;
    rev_++;
}

void PrefStore::fit(const Prefs& p)
{
    if (p == p_)
        return;
    if (disk_ != Disk::Ours) {
        p_ = base_ = p;
        rev_++;
        return;
    }
    FileText s = fit_text(text_, p_, p);
    p_ = p;
    rev_++;
    if (s.s == text_.s)
        return;
    text_ = s;
    if (persist_)
        persist_->write(path(), std::vector<uint8_t>(s.s.begin(), s.s.end()), "", board::kDataMode);
}

bool PrefStore::tick(int64_t now)
{
    if (!dirty_ || now - changed_ < delay())
        return false;
    flush();
    return true;
}

FileText PrefStore::less_gone(const FileText& file) const
{
    std::set<std::string> gone;
    if (owed_) {
        std::lock_guard<std::mutex> l(owed_->mu);
        gone = owed_->gone;
    }
    if (gone.empty())
        return file;
    const std::string& text = file.s;
    std::map<std::string, std::string> plain = ini_map(prefs_file_text(Prefs{}).s), now = ini_map(text);
    std::string out;
    for (size_t at = 0; at < text.size();) {
        size_t nl = text.find('\n', at), end = nl == std::string::npos ? text.size() : nl + 1;
        std::string key = text.substr(at, text.find('=', at) - at);
        if (!gone.count(key) || now[key] != plain[key])
            out.append(text, at, end - at);
        at = end;
    }
    return {out};
}

uint64_t PrefStore::flush()
{
    bool owed = disk_ == Disk::Unread && !(p_ == base_);
    if (!dirty_ && !owed)
        return 0;
    dirty_ = false;
    if (!persist_)
        return 0;
    FileText s;
    if (disk_ == Disk::Ours)
        s = text_ = less_gone(prefs_file_text(p_));
    else if (!under_text(s))
        return 0;
    return persist_->write(path(), std::vector<uint8_t>(s.s.begin(), s.s.end()), "", board::kDataMode);
}

bool PrefStore::first_start()
{
    if (disk_ != Disk::Ours || !persist_)
        return false;
    struct statvfs v;
    if (statvfs(dir_.c_str(), &v) != 0 || (v.f_flag & ST_RDONLY)) {
        log_event("funeos: setup not asked, the data dir is not there or read only\n");
        return false;
    }
    std::string mark = dir_ + "/" + kIdentDir + "/setup";
    Prefs p = p_;
    bool done = false;
    if (text_.s.empty()) {
        p.setup_done = false;
        set(p, 0);
        dirty_ = true;
        flush();
    } else if (!read_.setup) {
        done = p.setup_done = true;
        persist_->write(mark, {}, "", 0600);
        fit(p);
    } else {
        done = p.setup_done = p_.setup_done && ::access(mark.c_str(), F_OK) == 0;
        fit(p);
    }
    log_event("funeos: setup %s\n", done ? "done" : "open");
    return !done;
}

void PrefStore::end_setup(int64_t now)
{
    if (persist_)
        persist_->write(dir_ + "/" + kIdentDir + "/setup", {}, "", 0600);
    Prefs p = p_;
    p.setup_done = true;
    set(p, now);
    flush();
}

}
