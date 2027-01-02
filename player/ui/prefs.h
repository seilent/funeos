#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "../board/board.h"
#include "../bt/core.h"
#include "../core/input.h"
#include "../core/fx.h"
#include "../lib/bootlogo.h"
#include "../lib/folders.h"
#include "../lib/logseam.h"
#include "../sys/ledstate.h"
#include "../sys/usb.h"
#include "mvlook.h"
#include "navkind.h"
#include "palette.h"
#include "pulltile.h"
#include "steps.h"
#include "tokens.h"

namespace fd {

class Persist;

enum class OutputWord : int8_t { None = -1, Auto, Headphones, Bluetooth };
enum class OffKeys : uint8_t { All, PlayOnly, None };
enum class FourthKey : uint8_t { Play, Previous };
enum class ClockMode : uint8_t { H24, H12, Off };
enum class Background : uint8_t { Gray, Black };
enum class ReplayGain : uint8_t { Off, Track, Album };
enum class Normalization : uint8_t { Off, Normal, Quiet };
enum class Crossfeed : uint8_t { Off, Light, Medium, Strong };
enum class Tube : uint8_t { Off, Low, Mid, High };
enum class Bass : uint8_t { Off, On, Plus };
enum class DcPhase : uint8_t { Off, ALow, AStandard, AHigh, BLow, BStandard, BHigh };
enum class Vinyl : uint8_t { Off, Standard, Arm, Turntable, Surface };
enum class LyricsStyle : uint8_t { Text, MV };
enum class ArtistsBy : uint8_t { Album, Track };
enum class NoSynced : uint8_t { Saver, Text };
enum class NpButtons : uint8_t { Side, Bottom };
constexpr NpButtons kNpButtonsFirst =
    tok::npRingColumn != 0 && tok::npArtRow == tok::npArt ? NpButtons::Bottom : NpButtons::Side;
enum class Resume : uint8_t { Off, Track, Position };
enum class WhenIdle : uint8_t { PowerOff, Sleep };
constexpr int kSleepPauseMin[] = {0, 5, 15};
enum class SaverMode : uint8_t { Off, On, Charge };
enum class OutputGain : uint8_t { Low = 0, Mid = 1, High = 3 };
enum class DsdOutput : uint8_t { Dop, Pcm };
enum class JackOutput : uint8_t { Headphones, Line, Coax };
constexpr const char* kFilterKey = board::kFilterStage ? "filterStage" : "digitalFilter";
constexpr bool kJackOutputRow = board::kOutputPortLine >= 0 || board::kOutputPortCoax >= 0;
constexpr bool jack_output_listed(JackOutput o)
{
    return o == JackOutput::Headphones || (o == JackOutput::Line && board::kOutputPortLine >= 0) ||
           (o == JackOutput::Coax && board::kOutputPortCoax >= 0);
}
enum class UsbOutput : uint8_t { Headphones, Bluetooth };
inline bool usb_bt_output() { return board::usb_bt_output() && board::kBtCleared; }
constexpr bool nav_button_listed(NavButton b) { return board::kBtCleared || b != NavButton::Bluetooth; }
constexpr bool ui_style_listed(style::UiStyle s)
{
    return s == style::UiStyle::Base || (board::kStyleListed && s == style::UiStyle::Rail);
}
constexpr size_t kNothingTextMax = 64;
bool card_picture_name(const std::string& v);
enum class OutputPriority : uint8_t { Newest, Headphones, Bluetooth };
constexpr OutputPriority priority_used(OutputPriority v, bool detect)
{
    return !detect && v == OutputPriority::Newest ? OutputPriority::Bluetooth : v;
}
enum class Scrobble : uint8_t { Off, On };
constexpr uint8_t kHoldAirplane = 64, kHoldLowPower = 128;
constexpr uint8_t kHoldActs = kHoldAirplane | kHoldLowPower;
static_assert(!(kHoldActs & kLockAll));
struct HoldClass {
    uint8_t bits;
    const char* word;
    const char* title;
};
constexpr HoldClass kHoldClasses[] = {{kLockTouch, "screen", "screen"},
                                      {kLockVolume, "volume", "volume keys"},
                                      {kLockPlay, "play", "play/pause"},
                                      {kLockSkip | kLockOther, "prev/next", "prev/next"},
                                      {kLockPower, "power", "power key"},
                                      {kHoldAirplane, "airplane", "airplane mode"},
                                      {kHoldLowPower, "low power", "low power mode"}};
constexpr bool pull_tile_listed(PullFn f)
{
    switch (pull_tile(f).need) {
    case PullNeed::Bluetooth:
        return board::kBtCleared;
    case PullNeed::Wifi:
        return board::kHasWifi;
    case PullNeed::Radios:
        return board::kHasWifi && board::kBtCleared;
    case PullNeed::Gain:
        return board::kHasFullScale;
    case PullNeed::Unit:
        return !board::kHosted;
    case PullNeed::UsbDac:
        return board::kUsbDac;
    case PullNeed::None:
        break;
    }
    return true;
}
constexpr int kWidths[] = {100, 50, 75, 125, 150, 200};
constexpr int kWbSteps = 10;
constexpr int kWbFloor = 600;
inline std::string wb_word(int step) { return step <= 0 ? "neutral" : std::to_string(step); }
bool usb_debug_default();
void set_usb_debug_marker(const std::string& path);
enum class RadioShown : uint8_t { Auto, Off, On };
constexpr const char* kRetiredKeys[] = {"autoNowPlaying", "scrobbleCard", "size"};
constexpr const char* kSyncKeys[] = {"volumeStep", "fbass", "crossfeed", "tube", "stereoWidth", "replaygain", "crossfade",
                                     "playThrough", "resume", "accentHue", "accentOff", "clock", "batteryPercent",
                                     "statusVolume", "saverMode", "screenLock", "saverLyricsScene", "saverBlur",
                                     "saverFps", "quickplay", "artistPhoto", "navBar", "navOrder", "navButton",
                                     "screenOffSeconds", "idleShutdownMinutes", "screenOffKeys", "lockKnob",
                                     "inlineRemote", "kanaKeys", "accentKeys", "normalization", "balance",
                                     "dseeHx", "dcPhase", "vinyl", "artists", "books", "playlists", "history", "apps", "streaming",
                                     "background", "nowPlayingWhenIdle", "npButtons", "lyricsStyle", "noSyncedLyrics",
                                     "mvStyle", "gestures", "whenIdle", "powerMenu", "hold", "led", "btHybrid"};
constexpr const char* kSyncExtra[] = {"eqModeHeadphones", "eqModeBluetooth", "eqOnHeadphones", "eqOnBluetooth",
                                      "eqHeadphones", "eqBluetooth", "eqGraphicHeadphones", "eqGraphicBluetooth",
                                      "onlineLyrics", "onlinePhotos", "uiStyle", "colorScheme", "dynamicColor",
                                      "nothingText", "nothingSubtext", "pullTiles", "pullIcons", "holdSet", "holdModes",
                                      "ledIdle", "ledUpTo48k", "ledUpTo192k", "ledHigher", "ledDsd", "ledSbc",
                                      "ledAacAptx", "ledLdac", "ledPhone", "ledUsbAudio", "ledCharging",
                                      "ledIdleLevel", "ledUpTo48kLevel", "ledUpTo192kLevel", "ledHigherLevel",
                                      "ledDsdLevel", "ledSbcLevel", "ledAacAptxLevel", "ledLdacLevel",
                                      "ledPhoneLevel", "ledUsbAudioLevel", "ledChargingLevel"};

class ChgLog;

bool sync_setting(const std::string& key);
std::string sync_value(const std::string& key, const std::string& value, const std::string& data_dir);
std::map<std::string, std::string> sync_settings(const std::string& text);
bool sync_value_ok(const std::string& key, const std::string& value);
struct SettingsOwed {
    std::mutex mu;
    std::map<std::string, std::string> values;
    std::map<std::string, std::string> back;
    std::set<std::string> gone;
    std::atomic<bool> given{false};
};

std::set<std::string> settings_gone(const std::string& text);

void settings_enter(ChgLog& log, const std::map<std::string, std::string>& values, LogBy by, SettingsOwed* owed);
void settings_finds(ChgLog& log, const std::string& path, SettingsOwed* owed = nullptr);

constexpr const char* kNoRoom = "not enough room on the player";

struct Prefs {
    OutputPriority output_priority = OutputPriority::Headphones;
    int volume_step = (int)(tok::volume_stepDefault >> kFxBits);
    int accent_hue = (int)(tok::accent_hueDefault >> kFxBits);
    bool accent_off = kAccentOffDefault;
    Background background = board::kBackgroundRow ? Background::Black : Background::Gray;
    style::UiStyle ui_style = style::UiStyle::Base;
    style::ColorScheme color_scheme = board::kStyleScheme;
    bool dynamic_color = board::kStyleDynamic;
    bool kasumi = false;
    std::string nothing_picture, nothing_text, nothing_subtext;
    int brightness = (int)(tok::settings_brightnessDefault >> kFxBits);
    int wb = 0;
    SaverMode saver_mode = SaverMode::On;
    int screen_off_s = (int)(tok::settings_screenOffDefault >> kFxBits);
    int idle_min = (int)(tok::settings_idleDefault >> kFxBits);
    int sleep_pause = kSleepPauseMin[1];
    WhenIdle when_idle = board::kIdleSleep ? WhenIdle::Sleep : WhenIdle::PowerOff;
    bool charge_limit = false;
    int charge_speed = board::kChargeFastMa;
    bool lock_knob = false;
    bool power_menu = true;
    OffKeys off_keys = OffKeys::All;
    int boot_logo = kBootFune;
    uint8_t hold_set = kLockTouch;
    bool swap_keys = false;
    FourthKey fourth_key = FourthKey::Play;
    bool remote = true;
    ClockMode clock = ClockMode::H24;
    bool battery_percent = false;
    bool status_volume = false;
    bool screen_lock = false;
    bool saver_lyrics_scene = false;
    bool saver_blur = false, saver_half = false;
    bool np_when_idle = true;
    NpButtons np_buttons = kNpButtonsFirst;
    bool np_hide = false;
    bool quickplay = true;
    bool jack_detect = true;
    bool artist_photo = true;
    LyricsStyle lyrics_style = LyricsStyle::Text;
    NoSynced no_synced = NoSynced::Saver;
    MvStyle mv_style = MvStyle::Classic;
    bool mv_random = false;
    bool nav_bar = false;
    NavOrder nav_order = NavOrder::BackLeft;
    NavButton nav_button = NavButton::Play;
    bool gestures = false;
    PullTiles pull;
    bool kana_keys = false;
    bool accent_keys = true;
    ArtistsBy artists = ArtistsBy::Album;
    PlayThrough play_through = PlayThrough::Off;
    UsbMode usb_mode = UsbMode::Prompt;
    UsbMode usb_before = UsbMode::Prompt;
    bool usb_feedback = true;
    bool usb_debug = usb_debug_default();
    UsbOutput usb_output = UsbOutput::Headphones;
    std::string eq[2] = {"off", "off"};
    bool eq_graphic[2] = {false, false};
    std::string eq_preset[2] = {"off", "off"};
    bool eq_on[2] = {true, true};
    BtRole bt_role = BtRole::Receiver;
    BtCodec bt_codec = BtCodec::Auto, bt_codec_headphones = BtCodec::Auto;
    std::string bt_last_phone, bt_last_headset, bt_last_phone_name, bt_last_headset_adapter;
    std::vector<std::string> bt_phones_a2dp;
    bool bt_pick = false;
    int filter = 0;
    OutputGain output_gain = OutputGain(board::kGainDefault);
    LedLevel led = LedLevel::High;
    LedMap led_map = kLedDefaultMap;
    LedLevels led_levels = kLedFullLevels;
    DsdOutput dsd_output = DsdOutput::Dop;
    JackOutput jack_output = JackOutput::Headphones;
    int balance = 0;
    int max_volume = (int)(tok::settings_maxVolumeDefault >> kFxBits);
    int power_on_volume = 0;
    int power_on_level = 0;
    ReplayGain replaygain = ReplayGain::Off;
    Normalization normalization = Normalization::Off;
    int crossfade_s = (int)(tok::settings_crossfadeDefault >> kFxBits);
    Crossfeed crossfeed = Crossfeed::Off;
    Tube tube = Tube::Off;
    Bass bass = Bass::Off;
    bool dsee = false;
    DcPhase dc_phase = DcPhase::Off;
    Vinyl vinyl = Vinyl::Off;
    int width = kWidths[0];
    Resume resume = Resume::Position;
    bool companion = false;
    bool bt_audio = true;
    bool bt_hybrid = false;
    bool bt_radio = true;
    bool bt_receiver = false;
    bool wifi_radio = board::kHasWifi;
    bool airplane = false;
    std::string companion_phone, dev_name;
    Scrobble scrobble = Scrobble::On;
    bool streaming = false;
    bool books = true, playlists = true, history = true, apps = true, listen_stats = true;
    RadioShown radio = RadioShown::Auto;
    bool fetch_lyrics = true, fetch_art = true;
    bool lyrics_mode = false;
    bool minor_updates = false;
    bool auto_notice = false;
    bool setup_done = true;

    bool services_on() const { return apps && streaming; }
    bool radio_on(bool stations) const
    {
        return board::kHasWifi && (radio == RadioShown::Auto ? stations : radio == RadioShown::On);
    }
    bool operator==(const Prefs& o) const
    {
        return output_priority == o.output_priority && volume_step == o.volume_step && accent_hue == o.accent_hue && accent_off == o.accent_off && background == o.background && ui_style == o.ui_style && color_scheme == o.color_scheme && dynamic_color == o.dynamic_color && kasumi == o.kasumi && brightness == o.brightness && wb == o.wb &&
               nothing_picture == o.nothing_picture && nothing_text == o.nothing_text &&
               nothing_subtext == o.nothing_subtext &&
               saver_mode == o.saver_mode && screen_off_s == o.screen_off_s && idle_min == o.idle_min && when_idle == o.when_idle && sleep_pause == o.sleep_pause && charge_limit == o.charge_limit && charge_speed == o.charge_speed &&
               lock_knob == o.lock_knob && power_menu == o.power_menu && off_keys == o.off_keys && hold_set == o.hold_set && swap_keys == o.swap_keys && fourth_key == o.fourth_key && boot_logo == o.boot_logo && remote == o.remote && artists == o.artists && play_through == o.play_through &&
               clock == o.clock && battery_percent == o.battery_percent && status_volume == o.status_volume && screen_lock == o.screen_lock && saver_lyrics_scene == o.saver_lyrics_scene && saver_blur == o.saver_blur && saver_half == o.saver_half && np_when_idle == o.np_when_idle && np_buttons == o.np_buttons && np_hide == o.np_hide && quickplay == o.quickplay &&
               jack_detect == o.jack_detect && artist_photo == o.artist_photo && lyrics_style == o.lyrics_style && no_synced == o.no_synced && mv_style == o.mv_style && mv_random == o.mv_random && nav_bar == o.nav_bar && nav_order == o.nav_order && nav_button == o.nav_button && gestures == o.gestures && pull == o.pull && kana_keys == o.kana_keys && accent_keys == o.accent_keys && usb_mode == o.usb_mode && usb_feedback == o.usb_feedback && usb_debug == o.usb_debug && usb_output == o.usb_output && eq[0] == o.eq[0] && eq[1] == o.eq[1] && eq_graphic[0] == o.eq_graphic[0] &&
               eq_graphic[1] == o.eq_graphic[1] && eq_preset[0] == o.eq_preset[0] && eq_preset[1] == o.eq_preset[1] &&
               eq_on[0] == o.eq_on[0] && eq_on[1] == o.eq_on[1] &&
               bt_role == o.bt_role && bt_codec == o.bt_codec &&
               bt_codec_headphones == o.bt_codec_headphones && bt_last_phone == o.bt_last_phone &&
               bt_last_headset == o.bt_last_headset && bt_last_phone_name == o.bt_last_phone_name &&
               bt_last_headset_adapter == o.bt_last_headset_adapter &&
               bt_phones_a2dp == o.bt_phones_a2dp && bt_pick == o.bt_pick && filter == o.filter &&
               output_gain == o.output_gain && led == o.led && led_map == o.led_map && led_levels == o.led_levels &&
               dsd_output == o.dsd_output && jack_output == o.jack_output && balance == o.balance &&
               max_volume == o.max_volume && power_on_volume == o.power_on_volume && power_on_level == o.power_on_level && replaygain == o.replaygain && normalization == o.normalization && crossfade_s == o.crossfade_s &&
               crossfeed == o.crossfeed && tube == o.tube && bass == o.bass && dsee == o.dsee && dc_phase == o.dc_phase && vinyl == o.vinyl && width == o.width && resume == o.resume &&
               companion == o.companion && companion_phone == o.companion_phone && dev_name == o.dev_name &&
               bt_audio == o.bt_audio && bt_hybrid == o.bt_hybrid && bt_radio == o.bt_radio &&
               bt_receiver == o.bt_receiver &&
               wifi_radio == o.wifi_radio && airplane == o.airplane && scrobble == o.scrobble &&
               streaming == o.streaming && books == o.books && playlists == o.playlists && history == o.history &&
               radio == o.radio &&
               listen_stats == o.listen_stats && apps == o.apps && fetch_lyrics == o.fetch_lyrics && fetch_art == o.fetch_art &&
               lyrics_mode == o.lyrics_mode && minor_updates == o.minor_updates &&
               auto_notice == o.auto_notice && setup_done == o.setup_done;
    }
    bool operator!=(const Prefs& o) const { return !(*this == o); }
};

enum class PKey : uint8_t {
    WifiRadio,
    BtRadio,
    ScreenOff,
    Brightness,
    SaverMode,
    FetchLyrics,
    FetchArt,
    ArtistPhoto,
    Count
};

struct Overlay {
    uint32_t mask = 0;
    Prefs vals;

    bool any() const { return mask != 0; }
    bool has(PKey k) const { return (mask >> unsigned(k)) & 1u; }
    void put(PKey k, const Prefs& from);
};

Prefs overlay_effective(const Prefs& base, const Overlay& o);
Prefs overlay_view(const Prefs& in, const Prefs& eff, const Overlay& o);
Prefs overlay_base(const Prefs& in, const Prefs& base, const Overlay& o);
uint32_t overlay_key(const Overlay& o, const std::string& key);

int balance_limit();
struct FileText {
    std::string s;
};
struct WireText {
    std::string s;
};

WireText prefs_text(const Prefs& p);
FileText prefs_file_text(const Prefs& p);
FileText prefs_backup_text(const Prefs& p);
std::map<std::string, std::string> ini_map(const std::string& text);
std::vector<std::string> ini_words(const std::string& value);
bool hold_set_of(const std::string& value, uint8_t& out, uint8_t of = kLockAll);
std::string hold_set_shown(uint8_t set);
const char* hold_acts_shown(uint8_t set);
std::string hold_lines(uint8_t set);
std::string pull_tiles_text(const PullTiles& t);
std::string pull_icons_text(const PullTiles& t);
int hold_near(uint8_t set);
uint8_t hold_near_set(int near);
const char* codec_word(BtCodec c);
const char* play_through_word(PlayThrough m);
const char* resume_word(Resume m);
const char* gain_word(OutputGain g);
const char* jack_output_word(JackOutput o);
const char* jack_output_shown(JackOutput o);
const char* usb_output_word(const Prefs& p, bool headset);
const char* priority_word(OutputPriority v);
const char* priority_shown(OutputPriority v);
const char* scrobble_word(Scrobble v);
const char* scrobble_shown(Scrobble v);
std::string scrobble_shown(Scrobble v, bool parked);
const char* nav_order_shown(NavOrder v);
const char* lyrics_style_shown(LyricsStyle v);
const char* artists_shown(ArtistsBy v);
const char* no_synced_shown(NoSynced v);
const char* np_buttons_shown(NpButtons v);
const char* nav_button_shown(NavButton v);
bool output_bt(const Prefs& p, bool jack_in);
bool pick_stands(const Prefs& p, bool detect);
bool boot_output_bt(const Prefs& p, bool jack_in, bool detect);
const char* led_word(LedLevel l);
const char* led_slot_key(LedSlot s);
const char* led_slot_level_key(LedSlot s);
const char* led_slot_title(LedSlot s);
bool led_pick_of(LedSlot s, const std::string& word, int8_t& out);
const char* led_pick_key(LedSlot s, int8_t pick);
bool led_level_of(const std::string& word, LedLevel& out);
const char* led_pick_word(LedSlot s, int8_t pick);
std::vector<int8_t> led_picks(LedSlot s);
const char* saver_mode_word(SaverMode m);
void power_on_pick(Prefs& p, int number);
void gain_raise(Prefs& p, const Prefs& before);
void power_on_keep(Prefs& p, const Prefs& before);
Prefs import_volume(const Prefs& cur, const Prefs& back);
std::vector<BtCodec> codec_steps(BtRole r);
struct PrefsRead {
    OutputWord output = OutputWord::None;
    bool bt_audio = false;
    bool priority = false;
    bool saver_mode = false;
    bool lyrics_form = false;
    bool background_default = false;
    bool setup = false;
    bool strip_black = false;
    bool companion = false;
};

Prefs parse_prefs(const FileText& text, PrefsRead* read = nullptr);
Prefs parse_prefs(const WireText& text, PrefsRead* read = nullptr);
bool fit_audio(Prefs& p, const PrefsRead& read);
bool fit_priority(Prefs& p, const PrefsRead& read, bool detect);
bool fit_background(Prefs& p, const PrefsRead& read);
bool fit_style(Prefs& p, bool faces, const PrefsRead& read);

class PrefStore {
public:
    void attach(Persist* p, const std::string& dir);
    void load();
    const Prefs& get() const { return p_; }
    const PrefsRead& read() const { return read_; }
    const std::string& text() const { return text_.s; }
    void set_owed(std::shared_ptr<SettingsOwed> o) { owed_ = std::move(o); }
    void touch() { dirty_ = true; }
    uint32_t rev() const { return rev_; }
    void set(const Prefs& p, int64_t now);
    void fit(const Prefs& p);
    bool tick(int64_t now);
    uint64_t flush();
    bool first_start();
    void end_setup(int64_t now);
    bool unread() const { return disk_ == Disk::Unread; }
    int64_t due() const { return dirty_ ? changed_ + delay() : -1; }
    std::string path() const { return dir_ + "/settings.ini"; }

private:
    enum class Disk : uint8_t { Ours, Unread, Under };
    enum class Got : uint8_t { Text, None, Failed };

    static int64_t delay();
    FileText less_gone(const FileText& file) const;
    Got take_text(bool tell);
    Got count_read(Got got);
    bool under_text(FileText& out);

    Persist* persist_ = nullptr;
    std::string dir_;
    Prefs p_;
    Prefs base_;
    PrefsRead read_;
    FileText text_;
    Disk disk_ = Disk::Ours;
    std::shared_ptr<SettingsOwed> owed_;
    bool told_ = false;
    bool dirty_ = false;
    int64_t changed_ = 0;
    uint32_t rev_ = 0;
};

}
