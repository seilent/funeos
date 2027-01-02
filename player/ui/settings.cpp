#include "settings.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <utility>

#include "../audio/src/tube.h"
#include "../audio/src/xfeed.h"
#include "../board/board.h"
#include "../gfx/wrap.h"
#include "../lib/listenlog.h"
#include "../lib/thumbs.h"
#include "../lib/util.h"
#include "../sys/wall.h"
#include "accent.h"
#include "keyboard.h"
#include "roles.h"
#include "rowdesc.h"
#include "size.h"
#include "syncmodel.h"
#include "webmodel.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms_of(fx t) { return t >> kFxBits; }
constexpr int kAccentOff = -1;

const char* kPivotNames[] = {"general", "output", "effects", "library", "display",
                             "style",   "screens", "power", "connect", "system"};
static_assert(std::size(kPivotNames) == (size_t)SettingsPage::Pivot::Count);
const char* kCardWords[] = {"", "no card", "format not finished", "unreadable"};
static_assert(std::size(kCardWords) == (size_t)CardWhy::Error + 1);
static_assert((int)SettingsPage::Key::LedCharging - (int)SettingsPage::Key::LedIdle + 1 == kLedSlots);
static_assert((int)SettingsPage::Key::LedChargingLevel - (int)SettingsPage::Key::LedIdleLevel + 1 == kLedSlots);
constexpr int kDropped = board::kHosted ? (int)SettingsPage::Pivot::Connect : -1;

int shown_of(int p) { return kDropped >= 0 && p > kDropped ? p - 1 : p; }

int pivot_at(int shown) { return kDropped >= 0 && shown >= kDropped ? shown + 1 : shown; }
const char* kUsbNames[] = {"storage", "charge", "audio", "mtp", "ask", "web ui"};
static_assert(std::size(kUsbNames) == (size_t)UsbMode::Web + 1);

uint8_t hold_bits(SettingsPage::Key k) { return kHoldClasses[(int)k - (int)SettingsPage::Key::HoldScreen].bits; }

const char* key_sub(SettingsPage::Key k)
{
    using K = SettingsPage::Key;
    switch (k) {
    case K::OutputPriority: return "jack or Bluetooth when both are connected";
    case K::JackDetect:
        return board::kPcmNeedsJack ? "play only with headphones in" : "pause when headphones are unplugged";
    case K::UsbHost: return "play to a USB DAC";
    case K::Gain: return "jack level: high 2 V, mid 1 V, low 0.5 V";
    case K::DsdOutput: return "EQ and sound effects are off with DoP";
    case K::JackOutput:
        return board::kOutputPortCoax >= 0 ? "line out for an amp, coax for a digital input" : "line out for an amp";
    case K::EarEq: return "headphone correction before EQ";
    case K::Bass: return "stronger bass, everything else softer";
    case K::Crossfeed: return "blend left and right on the jack";
    case K::Tube: return "add tube harmonics on the jack";
    case K::Dsee: return "more treble in MP3 and AAC, shorter battery life";
    case K::DcPhase: return "bass closer to an analog amp";
    case K::Vinyl: return "add the hum and crackle of a record player";
    case K::Width: return "widen or narrow the stereo on the jack";
    case K::Replaygain: return "even out volume with ReplayGain tags";
    case K::Normalization: return "even out songs with no ReplayGain tags";
    case K::Format: return "erase everything on the card";
    case K::Artists: return "who shows on the artists page";
    case K::PlayThrough: return "what plays when the queue ends";
    case K::Resume: return "pick up where you left off";
    case K::StatusVolume: return "show the volume next to the clock";
    case K::Stats: return "your listening time and most played songs";
    case K::Saver: return "CHARGE: only while plugged in";
    case K::SaverLyricsScene: return "show lyrics on the saver";
    case K::SaverBlur: return "blur the photo behind the saver";
    case K::SaverFps: return "longer battery life at 30 fps";
    case K::NpWhenIdle: {
        static const std::string note =
            "open it " + std::to_string(tok::settings_npReturn >> kFxBits) + " s after the last touch or key";
        return note.c_str();
    }
    case K::NpButtons: return "next to the cover or under it";
    case K::NpHide: return "on now playing, 5 s after the last touch or key";
    case K::LyricsStyle: return "how lyrics show on now playing";
    case K::NoSynced: return "for songs without synced lyrics";
    case K::MvStyle: return "the look of static mv";
    case K::Quickplay: return "pins and history, left of home";
    case K::ArtistPhoto: return "show it behind now playing";
    case K::NavButton: return "the extra button on the nav bar";
    case K::WhenIdle: return "sleep or power off when not in use";
    case K::SleepPause:
        return board::kNextWakes ? "play and volume keys are off during sleep, wake it with power or next"
                                 : "play, skip and volume are off during sleep, wake it with power";
    case K::ChargeSpeed: return "how fast it charges while it is on";
    case K::LockKnob: return "no volume changes with the screen off";
    case K::PowerMenu: return "OFF: hold power to turn off";
    case K::OffKeys: return "keys that work while the screen is off";
    case K::Hold: return "pick what to lock or turn on";
    case K::UsbMode: return "what to do when you plug in USB";
    case K::BtAudio: {
        if (board::kRadioRestMs < 0)
            return nullptr;
        static const std::string note =
            (board::kRadioRestMs ? "off after " + std::to_string(board::kRadioRestMs / 60000) + " min " : "off ") +
            std::string("with the screen off and music on the jack");
        return note.c_str();
    }
    case K::BtHybrid: return board::kLpaLong ? "shorter battery life with a phone connected" : nullptr;
    case K::UsbDebug:
        return board::kAdbAtStart ? "adb shell over USB, from the next start" : "adb shell over the USB cable";
    case K::Companion: return "let funeCOMP connect over Bluetooth";
    case K::Scrobble: return "send what you play to scrobble services";
#ifdef FD_BOARD_A105
    case K::RestoreAndroid: return "erase fune data and music, start Android";
#endif
    default: return nullptr;
    }
}
std::string scrob_word(const ScrobRowView& v)
{
    switch (v.row) {
    case ScrobRow::SignedOut: return "signed out";
    case ScrobRow::SigningIn: return "signing in";
    case ScrobRow::User:
    case ScrobRow::PhoneUser: return v.user.empty() ? "signed in" : v.user;
    case ScrobRow::Again: return "refused";
    case ScrobRow::Paused: return "paused";
    case ScrobRow::PhoneInUse: return "on phone";
    case ScrobRow::Waiting: return "waiting";
    case ScrobRow::Hidden: break;
    }
    return "";
}
const char* kOffKeyNames[] = {"all", "play only", "none"};
const char* kBootLogoNames[] = {"fune", "picture", "original"};
const char* kFourthKeyNames[] = {"play/pause", "previous"};
const char* kClockNames[] = {"24h", "12h", "off"};
const char* kBackgroundNames[] = {"gray", "black", "kasumi"};
constexpr int kKasumi = 2;
const char* kStyleNames[] = {"fune", "rail (wip)", "flood", "strip"};
const char* kSchemeNames[] = {"teal", "red"};
const char* kReplayGainNames[] = {"off", "track", "album"};
const char* kNormalizationNames[] = {"off", "normal", "quiet"};
const char* kCrossfeedNames[] = {"off", "light", "medium", "strong"};
const char* kBassNames[] = {"off", "fbass", "fbass+"};
const char* kTubeNames[] = {"off", "low", "mid", "high"};
const char* kDcPhaseNames[] = {"off", "a low", "a standard", "a high", "b low", "b standard", "b high"};
const char* kVinylNames[] = {"off", "standard", "arm resonance", "turntable", "surface noise"};
static_assert(board::kFilterStage || sizeof board::kFilters / sizeof *board::kFilters ==
                                          (size_t)(tok::settings_filterCount >> kFxBits),
              "the board filter list and settings.filterCount differ");

std::string off_or(int v, const char* unit) { return v <= 0 ? "off" : std::to_string(v) + " " + unit; }

std::string scale_text()
{
    int c = (int)(((int64_t)tok::u * 100 + kHalf) >> kFxBits);
    return std::to_string(c / 100) + "." + std::to_string(c % 100 / 10) + (c % 10 ? std::to_string(c % 10) : "");
}

std::string two(int v)
{
    char b[16];
    snprintf(b, sizeof b, "%02d", v);
    return b;
}

}

Rect settings_swatch_box(int y, int h)
{
    int s = px(tok::settingsSwatch);
    int sx = (to64(canvas_w() - tok::hubEdge) >> 6) - s, sy = y + (h - s) / 2;
    return Rect{sx, sy, sx + s, sy + s};
}

const char* SettingsPage::pivot_name(int p) { return kPivotNames[p]; }

bool SettingsPage::pivot_shown(int p) { return p >= 0 && p < (int)Pivot::Count && p != kDropped; }

const char* SettingsPage::sub_of(Key k) { return key_sub(k); }

int SettingsPage::pivot_named(const std::string& name)
{
    for (int i = 0; i < (int)Pivot::Count; i++)
        if (name == kPivotNames[i])
            return i;
    return -1;
}

uint32_t SettingsPage::held_bit(Key k)
{
    PKey p = k == Key::Brightness     ? PKey::Brightness
             : k == Key::ScreenOff    ? PKey::ScreenOff
             : k == Key::Saver        ? PKey::SaverMode
             : k == Key::ArtistPhoto  ? PKey::ArtistPhoto
             : k == Key::OnlineLyrics ? PKey::FetchLyrics
             : k == Key::OnlinePhotos ? PKey::FetchArt
                                      : PKey::Count;
    return p == PKey::Count ? 0 : 1u << unsigned(p);
}

void SettingsPage::start()
{
    std::vector<const char*> names;
    for (int i = 0; i < (int)Pivot::Count; i++)
        if (i != kDropped)
            names.push_back(kPivotNames[i]);
    chrome_.measure(fonts_, "settings", names);
    chrome_.set_header_look(tok::page_settingsHeaderX, tok::page_settingsHeaderAlpha);
}

pos64 SettingsPage::view() const { return (pos64)content_bottom() - tok::page_contentTop; }

Rect SettingsPage::content_rect() const { return {0, px(tok::page_contentTop), canvas_px(), px(content_bottom())}; }

int SettingsPage::row_of(Key k, const std::string& svc) const
{
    for (size_t i = 0; i < rows_.size(); i++)
        if (matches(rows_[i], k, svc))
            return (int)i;
    return -1;
}

const std::string& SettingsPage::title_of(Key k, const std::string& svc) const
{
    static const std::string kEmpty;
    static const std::vector<std::string> kLedTitles = [] {
        std::vector<std::string> v;
        for (int i = 0; i < kLedSlots; i++)
            v.push_back(led_slot_title((LedSlot)i));
        return v;
    }();
    if (led_state_key(k))
        return kLedTitles[(size_t)led_slot_of(k)];
    for (const SRow& r : all_)
        if (matches(r, k, svc))
            return r.title;
    return kEmpty;
}

const std::string& SettingsPage::value_of(Key k, const std::string& svc) const
{
    static const std::string kEmpty;
    for (const SRow& r : all_)
        if (matches(r, k, svc))
            return r.value;
    return kEmpty;
}

void SettingsPage::open(const Prefs& p, const SettingsInfo& info, int64_t now)
{
    prefs_ = base_ = p;
    info_ = info;
    editing_ = false;
    edit_key_ = Key::None;
    motion_.end();
    pivot_ = 0;
    chrome_.set_active(0);
    for (Spot& s : spots_)
        s = Spot{};
    rows_.clear();
    build(now);
    scroll_.set(0);
    focus_ = nearest(0, 1);
    prev_focus_ = -1;
    alpha_in_.set(kOne);
    alpha_out_.set(0);
    cancel_touch();
    whole_due();
}

void SettingsPage::set_info(const SettingsInfo& info, int64_t now)
{
    if (layouts_ > 0 && info == info_)
        return;
    bool still = !editing_ && !rest_busy(now);
    RowKind r = editing_ ? row_kind(edit_key_) : RowKind::None;
    bool pick = r == RowKind::Live || r == RowKind::Draft;
    std::vector<std::string> was = pick ? values(edit_key_).words : std::vector<std::string>();
    info_ = info;
    info_rev_++;
    if (pick && values(edit_key_).words != was)
        end_pick(true, now);
    scope_ = still;
    build(now);
    scope_ = false;
}

void SettingsPage::set_prefs(const Prefs& p, int64_t now)
{
    Prefs q = p;
    if (q.usb_mode == UsbMode::Audio)
        q.usb_mode = prefs_.usb_mode;
    base_ = q;
    if (q == prefs_)
        return;
    prefs_ = q;
    build(now);
}

void SettingsPage::rebase(const Prefs& p, const Overlay& keys)
{
    if (editing_)
        original_ = overlay_view(original_, p, keys);
}

Prefs SettingsPage::merge(const Prefs& to)
{
    if (prefs_ == base_)
        return to;
    std::map<std::string, std::string> was = ini_map(prefs_text(base_).s), is = ini_map(prefs_text(prefs_).s);
    auto moved = [&](const std::string& k) {
        auto a = was.find(k), b = is.find(k);
        return (a == was.end()) != (b == is.end()) || (a != was.end() && a->second != b->second);
    };
    std::string text;
    auto take = [&](const std::string& lines, bool mine) {
        for (size_t at = 0, nl = 0; at < lines.size(); at = nl + 1) {
            nl = std::min(lines.find('\n', at), lines.size());
            std::string line = lines.substr(at, nl - at);
            if (moved(line.substr(0, line.find('='))) == mine)
                text += line + "\n";
        }
    };
    take(prefs_text(to).s, false);
    take(prefs_text(prefs_).s, true);
    Prefs out = parse_prefs(WireText{text});
    out.power_on_level = (prefs_.power_on_level != base_.power_on_level ? prefs_ : to).power_on_level;
    out.power_on_volume = (out.power_on_level == prefs_.power_on_level ? prefs_ : to).power_on_volume;
    base_ = prefs_;
    return out;
}

bool SettingsPage::editable(const SRow& r) const
{
    if (r.read_only)
        return false;
    switch (r.key) {
    case Key::OutputPriority:
    case Key::VolumeStep:
    case Key::MaxVolume:
    case Key::PowerOnVolume:
    case Key::Balance:
    case Key::Filter:
    case Key::Gain:
    case Key::DsdOutput:
    case Key::JackOutput:
    case Key::Replaygain:
    case Key::Normalization:
    case Key::Crossfade:
    case Key::Crossfeed:
    case Key::Tube:
    case Key::Bass:
    case Key::Dsee:
    case Key::DcPhase:
    case Key::Vinyl:
    case Key::Width:
    case Key::BtCodec:
    case Key::Brightness:
    case Key::UiStyle:
    case Key::ColorScheme:
    case Key::DynamicColor:
    case Key::Background:
    case Key::Accent:
    case Key::Saver:
    case Key::ScreenOff:
    case Key::Sleep:
    case Key::Idle:
    case Key::WhenIdle:
    case Key::ChargeLimit:
    case Key::ChargeSpeed:
    case Key::SleepPause:
    case Key::LockKnob:
    case Key::PowerMenu:
    case Key::OffKeys:
    case Key::BootLogo:
    case Key::SwapKeys:
    case Key::FourthKey:
    case Key::Remote:
    case Key::ClockFormat:
    case Key::BatteryPercent:
    case Key::StatusVolume:
    case Key::ScreenLock:
    case Key::SaverLyricsScene:
    case Key::SaverBlur:
    case Key::SaverFps:
    case Key::NpWhenIdle:
    case Key::NpButtons:
    case Key::NpHide:
    case Key::LyricsStyle:
    case Key::NoSynced:
    case Key::MvStyle:
    case Key::Quickplay:
    case Key::JackDetect:
    case Key::ArtistPhoto:
    case Key::NavBar:
    case Key::NavOrder:
    case Key::NavButton:
    case Key::Gestures:
    case Key::KanaKeys:
    case Key::AccentKeys:
    case Key::Artists:
    case Key::PlayThrough:
    case Key::Resume:
    case Key::Books:
    case Key::Playlists:
    case Key::History:
    case Key::Radio:
    case Key::UsbMode:
    case Key::UsbDebug:
    case Key::UsbHost:
    case Key::Companion:
    case Key::Apps:
    case Key::Streaming:
    case Key::Scrobble:
    case Key::OnlineLyrics:
    case Key::OnlinePhotos:
        return true;
    default:
        return false;
    }
}

std::string SettingsPage::usb_live() const
{
    UsbMode um = info_.usb_dac ? UsbMode::Audio : prefs_.usb_mode;
    if (um == UsbMode::Prompt && info_.usb_failed)
        um = info_.usb_web ? UsbMode::Web : info_.usb_failed_mode;
    return std::string(kUsbNames[(int)um]) + (info_.usb_failed ? " (failed)" : "");
}

std::string zone_word(int32_t zone_s)
{
    int32_t a = zone_s < 0 ? -zone_s : zone_s;
    return std::string(zone_s < 0 ? "-" : "+") + two(a / 3600) + ":" + two(a / 60 % 60);
}

std::string SettingsPage::clock_value(Key k) const
{
    if (k == Key::Zone) {
        if (!info_.zone_known)
            return "not set";
        return info_.zone_place.empty() ? zone_word(info_.zone_s) : info_.zone_place;
    }
    std::tm t = wall_tm(info_.wall);
    char b[32];
    if (k == Key::SelectDate) {
        snprintf(b, sizeof b, "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    } else if (prefs_.clock == ClockMode::H12) {
        char half[8];
        strftime(half, sizeof half, "%p", &t);
        snprintf(b, sizeof b, "%d:%02d %s", (t.tm_hour + 11) % 12 + 1, t.tm_min, half);
    } else {
        snprintf(b, sizeof b, "%02d:%02d", t.tm_hour, t.tm_min);
    }
    return b;
}

std::vector<SettingsPage::SRow> SettingsPage::listed_rows(bool phone) const
{
    std::vector<SRow> out;
    Pivot pv = Pivot::General;
    auto row = [&](Key k, const char* t, std::string v, bool ro) { out.push_back({pv, k, t, std::move(v), ro}); };
    auto held = [this](Key k) { return (info_.held & held_bit(k)) != 0; };

    constexpr bool host = board::kHosted;
    bool base = !board::kStyleUi || !info_.styled;
    if (!host)
        row(Key::DateTime, "date/time", clock_value(Key::SelectDate) + " " + clock_value(Key::SelectTime), true);
    row(Key::ClockFormat, "clock", kClockNames[(int)prefs_.clock], false);
    bool kana = prefs_.kana_keys, accents = kAccentKeys && prefs_.accent_keys;
    row(Key::Keyboard, "keyboard", kana && accents ? "kana, accents" : kana ? "kana" : accents ? "accents" : "none",
        true);
    if (board::kSwapKeys)
        row(Key::SwapKeys, "swap prev/next", prefs_.swap_keys ? "on" : "off", false);
    if (board::kFourthKey)
        row(Key::FourthKey, "fourth key", kFourthKeyNames[(int)prefs_.fourth_key], false);
    if (board::inline_remote())
        row(Key::Remote, "in-line remote", prefs_.remote ? "on" : "off", false);
    pv = Pivot::Output;
    if (!host)
        row(Key::OutputPriority, "priority", priority_shown(priority_used(prefs_.output_priority, info_.jack_detect)),
            false);
    if (!host && info_.jack_reads)
        row(Key::JackDetect, "headphone detect", prefs_.jack_detect ? "on" : "off", false);
    if (!host && board::kUsbHost)
        row(Key::UsbHost, "usb output",
            (editing_ && edit_key_ == Key::UsbHost ? host_draft_ : info_.usb_host) ? "on" : "off", false);
    row(Key::VolumeStep, "volume step", std::to_string(prefs_.volume_step) + "%", false);
    row(Key::MaxVolume, "max volume", std::to_string(prefs_.max_volume), false);
    if (!host) {
        row(Key::PowerOnVolume, "power on volume",
            prefs_.power_on_volume > 0 ? std::to_string(prefs_.power_on_volume) : "last", false);
        row(Key::Balance, "balance", balance_text(prefs_.balance), false);
    }
    if (board::kHasFullScale && info_.full_scale)
        row(Key::Gain, "gain", gain_word(editing_ && edit_key_ == Key::Gain ? gain_draft_ : prefs_.output_gain), false);
    if (!host && board::kFilterRow)
        row(Key::Filter, "digital filter", board::kFilters[prefs_.filter], false);
    if (board::kDop)
        row(Key::DsdOutput, "dsd output", prefs_.dsd_output == DsdOutput::Pcm ? "pcm" : "dop", false);
    if (kJackOutputRow)
        row(Key::JackOutput, "jack output", jack_output_shown(prefs_.jack_output), false);
    row(Key::SampleRate, "sample rate",
        info_.no_output ? "no audio output"
        : info_.pcm_rate
            ? "auto " + std::to_string(info_.pcm_rate) + (info_.pcm_format == "DOP" ? " DOP" : "")
            : "auto",
        true);
    pv = Pivot::Effects;
    row(Key::EarEq, "correction eq", info_.ear_eq.empty() ? "off" : info_.ear_eq, true);
    row(Key::Eq, "eq", info_.eq.empty() ? "off" : info_.eq, true);
    row(Key::Bass, "fbass", kBassNames[(int)prefs_.bass], false);
    row(Key::Crossfeed, "crossfeed", kCrossfeedNames[(int)prefs_.crossfeed], false);
    row(Key::Tube, "tube", kTubeNames[(int)prefs_.tube], false);
    row(Key::Width, "stereo width", prefs_.width == kWidths[0] ? "off" : std::to_string(prefs_.width) + "%", false);
    if (!host && board::kFxId > 0 && info_.fx) {
        auto fx = [&](Key k, const char* title, bool on, const char* value) {
            row(k, title, on && info_.fx_failed ? "stopped" : value, false);
        };
        fx(Key::Dsee, "dsee hx", prefs_.dsee, prefs_.dsee ? "on" : "off");
        fx(Key::DcPhase, "dc phase linearizer", prefs_.dc_phase != DcPhase::Off, kDcPhaseNames[(int)prefs_.dc_phase]);
        if (info_.fx_vinyl)
            fx(Key::Vinyl, "vinyl processor", prefs_.vinyl != Vinyl::Off, kVinylNames[(int)prefs_.vinyl]);
    }
    row(Key::Replaygain, "replaygain", kReplayGainNames[(int)prefs_.replaygain], false);
    row(Key::Normalization, "normalization", kNormalizationNames[(int)prefs_.normalization], false);
    row(Key::Crossfade, "crossfade", off_or(prefs_.crossfade_s, "s"), false);
    pv = Pivot::Library;
    row(Key::Folders, "library folders", "", true);
    std::string unread = std::to_string(info_.not_read) + " unreadable";
    row(Key::Rescan, "rescan library",
        info_.scanning      ? "scanning"
        : info_.scan_failed ? "scan failed"
        : info_.not_read    ? unread
                            : std::to_string(info_.songs) + (info_.songs == 1 ? " song" : " songs"),
        true);
    if (info_.history > 0)
        row(Key::ClearHistory, "clear history", "", true);
    if constexpr (kListenStats)
        row(Key::Stats, "statistics", "", true);
    if (!host && (info_.card_checkable || info_.card_checking))
        row(Key::CheckCard, "check card", info_.card_checking ? "checking" : "", true);
    if (!host && (info_.card_ejectable || info_.card_ejecting || info_.card_ejected))
        row(Key::EjectCard, info_.card_ejected ? "read card" : "eject card", info_.card_ejecting ? "ejecting" : "",
            true);
    if (!host && info_.formattable)
        row(Key::Format, "format card", "", true);
    row(Key::Artists, "artists", artists_shown(prefs_.artists), false);
    row(Key::PlayThrough, "play through", play_through_word(prefs_.play_through), false);
    row(Key::Resume, "resume", resume_word(prefs_.resume), false);
    row(Key::Books, "books", prefs_.books ? "on" : "off", false);
    row(Key::Playlists, "playlists", prefs_.playlists ? "on" : "off", false);
    row(Key::History, "history", prefs_.history ? "on" : "off", false);
    if (board::kHasWifi)
        row(Key::Radio, "radio", prefs_.radio_on(info_.stations) ? "on" : "off", false);
    pv = Pivot::Display;
    if (!host)
        row(Key::Brightness, "brightness", std::to_string(prefs_.brightness) + "%", held(Key::Brightness));
    if (!host && *board::kPanelGamma)
        row(Key::Wb, "wb", wb_word(prefs_.wb), false);
    if (!host && *board::kLed && info_.led)
        row(Key::Led, "led", led_word(prefs_.led), false);
    if (board::kBackgroundRow)
        row(Key::Background, "background", kBackgroundNames[get(Key::Background, prefs_)], false);
    if (!host && (board::kBootLogo || (board::kBootLogoOwn && info_.boot_own)))
        row(Key::BootLogo, "boot logo", info_.boot_busy ? "converting" : kBootLogoNames[prefs_.boot_logo], false);
    if (board::kScaleRow)
        row(Key::Scale, "scale", scale_text(), true);
    row(Key::BatteryPercent, "battery percent", prefs_.battery_percent ? "on" : "off", false);
    pv = Pivot::Style;
    if (board::kStyleListed && info_.style_faces) {
        row(Key::UiStyle, "style", kStyleNames[(int)prefs_.ui_style], false);
        if (!base) {
            row(Key::ColorScheme, "color scheme", kSchemeNames[(int)prefs_.color_scheme], false);
            row(Key::DynamicColor, "dynamic color", prefs_.dynamic_color ? "on" : "off", false);
            row(Key::NothingPlaying, "nothing playing", "", true);
        }
    }
    LyricsStyle lyrics = editing_ && edit_key_ == Key::LyricsStyle ? original_.lyrics_style : prefs_.lyrics_style;
    if (base || phone) {
        row(Key::Accent, "accent", "", false);
        out.back().swatch = true;
        if (kNpForms)
            row(Key::NpButtons, "now playing buttons", np_buttons_shown(prefs_.np_buttons), false);
        row(Key::NpHide, "hide buttons", prefs_.np_hide ? "on" : "off", false);
        row(Key::LyricsStyle, "lyrics style", lyrics_style_shown(prefs_.lyrics_style), false);
        if (lyrics == LyricsStyle::MV)
            row(Key::NoSynced, "no synced lyrics", no_synced_shown(prefs_.no_synced), false);
    }
    if ((base || phone || mv_listed_) && lyrics == LyricsStyle::MV)
        row(Key::MvStyle, "mv style", prefs_.mv_random ? kMvRandomShown : mv_style_shown(prefs_.mv_style), false);
    if (base || phone) {
        row(Key::StatusVolume, "status volume", prefs_.status_volume ? "on" : "off", false);
        row(Key::Quickplay, "quickplay", prefs_.quickplay ? "on" : "off", false);
        row(Key::NavBar, "nav bar", prefs_.nav_bar ? "on" : "off", false);
        if (editing_ && edit_key_ == Key::NavBar ? original_.nav_bar : prefs_.nav_bar) {
            row(Key::NavOrder, "nav order", nav_order_shown(prefs_.nav_order), false);
            row(Key::NavButton, "nav button", nav_button_shown(prefs_.nav_button), false);
        }
        row(Key::Gestures, "gestures", prefs_.gestures ? "on" : "off", false);
    }
    pv = Pivot::Screens;
    if (base || phone)
        row(Key::Saver, "saver", saver_mode_word(prefs_.saver_mode), held(Key::Saver));
    if (!host)
        row(Key::ScreenLock, "lock screen", prefs_.screen_lock ? "on" : "off", false);
    if (base || phone) {
        row(Key::SaverLyricsScene, "saver lyrics", prefs_.saver_lyrics_scene ? "on" : "off", false);
        row(Key::SaverBlur, "saver blur", prefs_.saver_blur ? "on" : "off", false);
        row(Key::SaverFps, "saver fps", prefs_.saver_half ? "30 fps" : "60 fps", false);
    }
    row(Key::NpWhenIdle, "now playing when idle", prefs_.np_when_idle ? "on" : "off", false);
    if (!host)
        row(Key::ArtistPhoto, "artist photo", prefs_.artist_photo ? "on" : "off", held(Key::ArtistPhoto));
    pv = Pivot::Power;
    if (!host && board::kSleep && info_.sleep_lost)
        row(Key::SleepLost, "sleep", "did not wake", true);
    if (!host && info_.battery >= 0)
        row(Key::Battery, "battery", std::to_string(info_.battery) + "%", true);
    if (!host)
        row(Key::ScreenOff, "screen off after", row_minutes(prefs_.screen_off_s), held(Key::ScreenOff));
    if (phone || !base) {
        std::string sv = info_.sleep_end         ? "end of track"
                         : info_.sleep_left > 0 ? std::to_string(info_.sleep_left) + " min left"
                                                : "off";
        std::string sd = sleep_draft_ == kSleepEnd ? "end of track" : off_or(sleep_draft_, "min");
        row(Key::Sleep, "bedtime timer", editing_ && edit_key_ == Key::Sleep ? sd : sv, false);
    }
    if (!host)
        row(Key::Idle, "idle shutdown", off_or(prefs_.idle_min, "min"), false);
    if (!host && board::kSleep && info_.sleep)
        row(Key::WhenIdle, "idle behavior", prefs_.when_idle == WhenIdle::Sleep ? "sleep" : "power off", false);
    if (!host && board::kSleep && !board::kPlayWakes && info_.sleep &&
        (editing_ && edit_key_ == Key::WhenIdle ? original_ : prefs_).when_idle == WhenIdle::Sleep)
        row(Key::SleepPause, "sleep after pause",
            prefs_.sleep_pause ? std::to_string(prefs_.sleep_pause) + " min" : std::string("right away"), false);
    if (!host && board::kChargeLimit && info_.charge)
        row(Key::ChargeLimit, "charge limit", prefs_.charge_limit ? board::kChargeLimitWord : "off", false);
    if (!host && board::kChargeSpeedRow && info_.speed)
        row(Key::ChargeSpeed, "charge speed", std::to_string(prefs_.charge_speed) + " ma", false);
    if (!host)
        row(Key::LockKnob, "lock volume", prefs_.lock_knob ? "on" : "off", false);
    if (!host && !board::kHasHold)
        row(Key::OffKeys, "screen off keys", kOffKeyNames[(int)prefs_.off_keys], false);
    if (board::kHasHold)
        row(Key::Hold, "hold", hold_set_shown(prefs_.hold_set), true);
    if (!host)
        row(Key::PowerMenu, "power menu", prefs_.power_menu ? "on" : "off", false);
    if (!host && !(editing_ && edit_key_ == Key::PowerMenu ? original_.power_menu : prefs_.power_menu)) {
        if (info_.suspend)
            row(Key::PowerSuspend, "sleep", "", true);
        if (info_.rescue)
            row(Key::PowerRecovery, "recovery", "", true);
#ifdef FD_BOARD_A105
        if (info_.reboot)
            row(Key::PowerReboot, "reboot", "", true);
#endif
    }
    pv = Pivot::Connect;
    bool usb_edit = editing_ && edit_key_ == Key::UsbMode;
    bool charge_only = !board::kUsbCleared || info_.charge_file;
    if (!host)
        row(Key::UsbMode, "usb mode",
            charge_only ? "charge" : usb_edit ? std::string(kUsbNames[(int)usb_draft_]) : usb_live(), charge_only);
    if (!host && info_.usb_offered)
        row(Key::UsbStorage, "usb storage", "", true);
    bool debug = editing_ && edit_key_ == Key::UsbDebug ? debug_draft_ : info_.usb_debug_held || prefs_.usb_debug;
    if (!host && (board::kAdbToggle || board::kAdbAtStart))
        row(Key::UsbDebug, "usb debugging", debug ? "on" : "off", false);
    if (board::kHasWifi && info_.wifi_saved >= 0 && prefs_.wifi_radio)
        row(Key::Wifi, "wi-fi", info_.wifi_saved > 0 ? std::to_string(info_.wifi_saved) + " saved" : "", true);
    if (kWebUi && info_.web && (prefs_.wifi_radio || info_.usb_web))
        row(Key::WebUi, "web ui", "", true);
    if (kSyncUi && info_.sync && prefs_.wifi_radio)
        row(Key::DeviceSync, "device sync", "", true);
    if (board::kHasWifi && board::kSvcBoard != 0)
        row(Key::Apps, "apps", prefs_.apps ? "on" : "off", false);
    bool apps = editing_ && edit_key_ == Key::Apps ? original_.apps : prefs_.apps;
    if (board::kHasWifi && info_.streaming && apps)
        row(Key::Streaming, "streaming", prefs_.streaming ? "on" : "off", false);
    for (size_t i = 0; apps && prefs_.streaming && i < info_.services.size(); i++) {
        out.push_back({pv, Key::Service, info_.services[i].name, info_.services[i].value, true});
        out.back().svc = info_.services[i].id;
    }
    const char* full = info_.fetch_area ? "internal storage full" : "card full";
    auto online = [this, full](bool on) { return !on ? "off" : info_.fetch_full ? full : "on"; };
    if (board::kHasWifi && prefs_.wifi_radio) {
        row(Key::OnlineLyrics, "online lyrics", online(prefs_.fetch_lyrics), held(Key::OnlineLyrics));
        row(Key::OnlinePhotos, "online photos", online(prefs_.fetch_art), held(Key::OnlinePhotos));
    }
    pv = Pivot::System;
    if (!host && info_.card_why != CardWhy::None)
        row(Key::CardState, "card",
            info_.card_why == CardWhy::Out && info_.card_left ? "off"
            : info_.card_why != CardWhy::Error                ? kCardWords[(int)info_.card_why]
            : info_.card_ejected                              ? "ejected"
            : info_.card_foreign                              ? "not supported"
                                                              : kCardWords[(int)CardWhy::Error],
            true);
    if (!host && info_.card)
        row(Key::ExportSettings, "export settings", "", true);
    if (!host && info_.card && info_.backups)
        row(Key::ImportSettings, "import settings", "", true);
    if (!host && info_.logs) {
        row(Key::CopyLogs, "copy logs",
            !info_.logs_busy   ? ""
            : info_.logs_s > 0 ? "copying " + std::to_string(info_.logs_s) + " s"
                               : "copying",
            true);
    }
    if (board::kCompanionCleared && prefs_.bt_radio)
        row(Key::Companion, "phone app", prefs_.companion ? "on" : "off", false);
    if (board::kCompanionCleared && prefs_.companion && prefs_.bt_radio)
        row(Key::CompanionPair, "pair phone app", "", true);
    row(Key::Scrobble, "scrobble",
        scrobble_shown(prefs_.scrobble, info_.scrob_parked && !(editing_ && edit_key_ == Key::Scrobble)), false);
    for (int s = 0; board::kHasWifi && s < kScrobRowSvcs; s++) {
        bool lfm = s == kScrobRowLastFm;
        if (info_.scrob[s].row != ScrobRow::Hidden)
            row(lfm ? Key::LastFm : Key::ListenBrainz, lfm ? "last.fm" : "listenbrainz", scrob_word(info_.scrob[s]),
                true);
    }
    if (info_.kbd_test)
        row(Key::KeyboardTest, "keyboard test", "", true);
#ifdef FD_BOARD_A105
    if (info_.restorable)
        row(Key::RestoreAndroid, "restore android storage", "", true);
#endif
    row(Key::About, "about", info_.version, true);
    return out;
}

std::vector<SettingsPage::Shown> SettingsPage::listed(const Prefs& p, const SettingsInfo& info)
{
    prefs_ = p;
    info_ = info;
    std::vector<Shown> out;
    for (const SRow& r : listed_rows(true))
        out.push_back({r.pivot, r.key, r.title, r.value, r.read_only});
    return out;
}

void SettingsPage::row_words(SRow& r) const
{
    r.lines = {r.title};
    r.sub = key_sub(r.key);
    if (!kUsbWebKept && r.key == Key::UsbMode &&
        (editing_ && edit_key_ == Key::UsbMode ? usb_draft_ : prefs_.usb_mode) == UsbMode::Web)
        r.sub = "only until the next restart";
    if (r.key == Key::Bass && prefs_.bass != Bass::Off && info_.bass_quiet)
        r.sub = "quieter on this output";
    if (r.key == Key::Rescan && info_.scan_room && !info_.scanning)
        r.sub = kNoRoom;
    if (fx_key(r.key) && get(r.key, prefs_) && (info_.fx_failed || !info_.fx_jack))
        r.sub = info_.fx_failed ? "turn it off and on again" : "off on Bluetooth headphones";
    if ((r.key == Key::CardState && info_.card_why == CardWhy::Out && info_.card_left) ||
        (r.key == Key::SampleRate && info_.output_refused))
        r.sub = "restart to try again";
    r.cut = scrob_named(r.key);
    if (r.swatch || r.cut)
        return;
    r.words = values(r.key).words;
    if (r.key == Key::CheckCard)
        r.words.push_back("checking");
    else if (r.key == Key::EjectCard)
        r.words.push_back("ejecting");
    else if (fx_key(r.key))
        r.words.push_back("stopped");
    else if (r.key == Key::CopyLogs)
        r.words.push_back("copying 888 s");
    else if (r.key == Key::CardState) {
        r.words.assign(std::begin(kCardWords) + 1, std::end(kCardWords));
        r.words.push_back("ejected");
        r.words.push_back("not supported");
    } else if (r.key == Key::Rescan) {
        r.words.push_back("scanning");
        r.words.push_back("scan failed");
    } else if (r.key == Key::Scrobble && info_.scrob_parked)
        r.words.push_back(scrobble_shown(prefs_.scrobble, true));
    else if (r.key == Key::UsbMode && !r.read_only) {
        r.words.push_back(usb_live());
        r.words.push_back(kUsbNames[(int)prefs_.usb_mode]);
    }
    if (r.key == Key::Rescan && info_.not_read)
        r.words.push_back(std::to_string(info_.not_read) + " unreadable");
}

void SettingsPage::row_fit(SRow& r) const
{
    std::vector<std::string> cands;
    if (!r.swatch && !r.cut) {
        cands = r.words;
        cands.push_back(r.value);
        r.lines = settings_title_lines(fonts_, role::pageRowTitle, r.title, cands, editable(r));
    }
    measure(r, cands);
}

bool SettingsPage::fit_ahead(const Prefs& p, const std::function<SettingsInfo()>& info,
                             const std::function<bool()>& room)
{
    if (layouts_ > 0)
        return true;
    if (!room())
        return false;
    if (all_.empty() || fit_bold_ != accent_off()) {
        all_.clear();
        prefs_ = base_ = p;
        info_ = info();
        fit_bold_ = accent_off();
    }
    std::vector<SRow> out = listed_rows();
    for (size_t i = all_.size(); i < out.size(); i++) {
        if (!room())
            return false;
        row_words(out[i]);
        row_fit(out[i]);
        all_.push_back(std::move(out[i]));
    }
    return room();
}

void SettingsPage::build(int64_t now, Key keep, const std::string& keep_svc)
{
    std::vector<SRow> was_rows = scope_ ? rows_ : std::vector<SRow>();
    std::vector<fx> was_tops = scope_ ? tops_ : std::vector<fx>();
    int was_row = focus_;
    Key held = Key::None;
    std::string held_svc;
    pos64 held_top = 0;
    if (!rows_.empty()) {
        pos64 at = scroll_.target();
        size_t f = (size_t)std::clamp(focus_, 0, (int)rows_.size() - 1);
        if (tops_[f] + heights_[f] <= at || tops_[f] >= at + view())
            f = (size_t)std::max(0, row_at(at));
        held = rows_[f].key;
        held_svc = rows_[f].svc;
        held_top = tops_[f];
    }
    was_focus_ = -1;
    layouts_++;
    size_t from = 0;
    auto fitted = [&](SRow& r) {
        for (size_t i = from; fit_bold_ == accent_off() && i < all_.size(); i++) {
            SRow& o = all_[i];
            if (o.key != r.key || o.svc != r.svc)
                continue;
            from = i + 1;
            if (o.title != r.title || o.value != r.value || o.words != r.words || o.sub != r.sub ||
                o.read_only != r.read_only || o.swatch != r.swatch || o.cut != r.cut)
                return false;
            r = std::move(o);
            return true;
        }
        return false;
    };
    std::vector<SRow> out = listed_rows();
    for (SRow& r : out) {
        row_words(r);
        if (!fitted(r))
            row_fit(r);
    }
    all_ = std::move(out);
    fit_bold_ = accent_off();
    rows_.clear();
    for (const SRow& r : all_)
        if ((int)r.pivot == pivot_)
            rows_.push_back(r);
    tops_.assign(rows_.size(), 0);
    heights_.assign(rows_.size(), 0);
    stamps_.assign(rows_.size(), 0);
    fx y = 0;
    shape_ = rows_.size();
    for (size_t i = 0; i < rows_.size(); i++) {
        const SRow& r = rows_[i];
        tops_[i] = y;
        heights_[i] = rows_[i].height;
        y += rows_[i].height;
        shape_ = stamp_mix({shape_, (uint64_t)rows_[i].key, hash64(rows_[i].svc),
                            (uint64_t)(uint32_t)rows_[i].height});
        stamps_[i] = stamp_mix({hash64(r.value), r.sub ? hash64(r.sub) : 0, (uint64_t)r.swatch, (uint64_t)editable(r),
                                (uint64_t)(uint32_t)r.pad, (uint64_t)(uint32_t)r.band, (uint64_t)(uint32_t)r.sub_y,
                                (uint64_t)r.cut});
        for (const std::string& l : r.lines)
            stamps_[i] = stamp_mix({stamps_[i], hash64(l)});
        for (const std::string& l : r.sub_lines)
            stamps_[i] = stamp_mix({stamps_[i], hash64(l)});
    }
    content_h_ = y;
    if (motion_.switching(now) && (tops_ != in_tops_ || heights_ != in_heights_))
        motion_.restage();
    if (int h = held == Key::None ? -1 : row_of(held, held_svc); h >= 0 && tops_[(size_t)h] != held_top) {
        pos64 by = tops_[(size_t)h] - held_top, to = scroll_.target(), aim = std::max<pos64>(to + by, 0) - to;
        scroll_.carry(by, aim, aim);
    }
    scroll_.set_limit(overflow());
    int k = keep == Key::None ? -1 : row_of(keep, keep_svc);
    if (k >= 0 && k != focus_) {
        focus_ = k;
        prev_focus_ = -1;
    } else if (k < 0 && !focusable(focus_)) {
        int f = nearest(std::min(focus_, (int)rows_.size() - 1), 1);
        focus_ = f < 0 ? nearest((int)rows_.size() - 1, -1) : f;
        prev_focus_ = -1;
    }
    if (editing_ && !keyed_ && (focus_key() != edit_key_ || rows_[(size_t)focus_].read_only)) {
        if (row_kind(edit_key_) == RowKind::Live)
            end_pick(true, now);
        else
            end_edit(false, now);
    }
    auto same = [](const SRow& a, const SRow& b) {
        return a.key == b.key && a.title == b.title && a.value == b.value && a.read_only == b.read_only &&
               a.swatch == b.swatch && a.cut == b.cut && a.words == b.words && a.lines == b.lines && a.svc == b.svc &&
               a.sub == b.sub && a.sub_lines == b.sub_lines && a.value_lines == b.value_lines &&
               a.pad == b.pad && a.band == b.band && a.sub_y == b.sub_y && a.height == b.height;
    };
    if (!scope_ || rows_.size() != was_rows.size() || tops_ != was_tops) {
        whole_due();
        return;
    }
    if (!same_rect(thumb_of(scroll_, tok::page_contentTop, content_bottom()).r, thumb_.r))
        under_dirty_ = true;
    Rect body = content_rect();
    for (size_t i = 0; i < rows_.size(); i++)
        if (!same(rows_[i], was_rows[i]) || (focus_ != was_row && ((int)i == focus_ || (int)i == was_row))) {
            Rect q = band_rect((int)i);
            if (q.y0 < body.y0 || q.y1 > body.y1) {
                whole_due();
                return;
            }
            row_due(q);
        }
}

pos64 SettingsPage::overflow() const
{
    pos64 over = (pos64)content_h_ - view();
    return px64(over) <= 1 ? 0 : over;
}

bool SettingsPage::scrob_named(Key k) const
{
    int s = k == Key::LastFm ? kScrobRowLastFm : k == Key::ListenBrainz ? kScrobRowListenBrainz : -1;
    if (s < 0)
        return false;
    const ScrobRowView& v = info_.scrob[s];
    return (v.row == ScrobRow::User || v.row == ScrobRow::PhoneUser) && !v.user.empty();
}

void SettingsPage::measure(SRow& r, const std::vector<std::string>& cands) const
{
    int pitch = px(sz().settingsPitch);
    r.pad = 0;
    r.band = pitch;
    r.sub_y = 0;
    r.height = sz().settingsPitch;
    r.sub_lines.clear();
    if (r.cut && !r.sub) {
        r.value_lines = {r.value};
        return;
    }
    TextStyle ts = role::pageRowTitle.style(), vs = sz().settingsValue.style();
    int title = fonts_.ascent(ts.px) + fonts_.descent(ts.px), value = fonts_.ascent(vs.px) + fonts_.descent(vs.px);
    int two_title = title + px(sz().settingsTitlePitch);
    int two_value = 2 * value;
    const std::string& wide = settings_wide_line(fonts_, role::pageRowTitle, r.lines);
    size_t most = (size_t)(tok::textLines >> kFxBits), n = 1;
    bool under = settings_under(r.lines), split = r.lines.size() > 1 && !under;
    for (const std::string& v : cands)
        n = std::max(n, settings_value_shown(fonts_, role::pageRowTitle, wide, v, editable(r), false, most, split)
                            .size());
    r.value_lines = settings_value_shown(fonts_, role::pageRowTitle, wide, r.value, editable(r), false, most, split);
    int drawn = settings_drawn_h(fonts_, role::pageRowTitle, r.lines.size(), n);
    if (!r.sub) {
        int h = settings_rows_h(fonts_, under ? n + 1 : n);
        if (h > pitch) {
            r.band = h;
            r.height = fx_div(fx_int(h), ppu());
        }
        return;
    }
    int block = r.key == Key::EarEq ? std::max({two_title, two_value, drawn}) : drawn;
    int h = settings_sub_lay(fonts_, role::pageRowTitle, r.sub, drawn, block, most, r.sub_lines, r.pad, r.sub_y);
    r.band = drawn;
    r.height = fx_div(fx_int(h), ppu());
}

int SettingsPage::nearest(int from, int dir) const
{
    for (int i = from; i >= 0 && i < (int)rows_.size(); i += dir >= 0 ? 1 : -1)
        if (focusable(i))
            return i;
    return -1;
}

void SettingsPage::set_focus(int i, int64_t now, bool animate)
{
    was_focus_ = -1;
    if (i < 0 || i == focus_)
        return;
    int a = ms_of(tok::motion_focusAlpha);
    fx was = alpha_in_.at(now);
    prev_focus_ = focus_;
    alpha_out_.run(now, was, 0, animate ? a : 0, Curve::Linear);
    alpha_in_.run(now, 0, kOne, animate ? a : 0, Curve::Linear);
    focus_ = i;
    if (key_glow_ && glow_.key() >= 0 && glow_.key() != i) {
        std::swap(glow_, back_glow_);
        back_glow_.fade(now);
        glow_.down(i, now);
        lit_.down(i, now);
    }
}

void SettingsPage::unpress_focus(int64_t now)
{
    if (was_focus_ < 0)
        return;
    set_focus(was_focus_, now, false);
    alpha_in_.set(kOne);
    alpha_out_.set(0);
}

void SettingsPage::show_pivot(int p, int64_t now)
{
    spots_[pivot_] = {focus_key(), focus_, scroll_.target(), focus_svc()};
    pivot_ = p;
    lit_.reset();
    dirty_ = glow_.off() || dirty_;
    Spot s = spots_[p];
    scroll_.stop();
    focus_ = s.row;
    build(now, s.key, s.svc);
    pos64 top = focus_ < 0 ? 0 : tops_[(size_t)focus_];
    pos64 h = focus_ < 0 ? sz().settingsPitch : heights_[(size_t)focus_];
    scroll_.set(std::clamp<pos64>(std::clamp<pos64>(s.off, top + h - view(), top), 0, scroll_.limit()));
    prev_focus_ = -1;
    alpha_in_.set(kOne);
    alpha_out_.set(0);
    fade_.show(now);
    whole_due();
}

void SettingsPage::land(bool kept)
{
    motion_.end();
    chrome_.land();
    if (!kept)
        whole_due();
}

void SettingsPage::to_top(int64_t now)
{
    if (rows_.empty() || (focus_ == 0 && scroll_.pos() == 0 && !scroll_.moving()))
        return;
    set_focus(0, now, false);
    if (scroll_.pos() > tok::motion_jumpScrollCut)
        scroll_.set(tok::motion_jumpScrollCut);
    scroll_.animate(now, 0, ms_of(tok::motion_scroll), Curve::EaseIn);
    whole_due();
}

void SettingsPage::switch_pivot(int p, int64_t now, int dir)
{
    p = std::clamp(p, 0, (int)Pivot::Count - 1);
    if (p == kDropped)
        p = std::clamp(p + (dir != 0 ? dir : (p > pivot_ ? 1 : -1)), 0, (int)Pivot::Count - 1);
    if (p == pivot_)
        return;
    bool ready = scratch_.px && motion_.prepared(pane_stamp());
    cancel_touch();
    if (!scratch_.px) {
        motion_.end();
        show_pivot(p, now);
        chrome_.set_active(shown_of(p));
        return;
    }
    land();
    if (!ready)
        leave(now);
    else
        from_thumb_ = thumb(now);
    if (dir == 0)
        dir = loop_dir(shown_of(pivot_), shown_of(p), chrome_.pivots());
    show_pivot(p, now);
    chrome_.switch_to(shown_of(p), now, dir);
    motion_.begin(now, dir);
}

void SettingsPage::leave(int64_t now)
{
    Canvas sc(motion_.out());
    sc.set_clip(content_rect());
    fonts_.begin_frame(-1);
    draw_content(sc, now);
    fonts_.begin_frame(kGlyphCap);
    keep_leave(now);
}

void SettingsPage::keep_leave(int64_t now)
{
    from_off_ = scroll_.pos();
    from_tops_ = tops_;
    from_heights_ = heights_;
    from_thumb_ = thumb(now);
    motion_.prepare(pane_stamp());
}

void SettingsPage::pivot_prepare(int64_t now)
{
    if (scratch_.px && !motion_.active(now) && !motion_.prepared(pane_stamp()))
        leave(now);
}

uint64_t SettingsPage::pane_stamp() const
{
    return stamp_mix({info_rev_, (uint64_t)pivot_, (uint64_t)focus_, (uint64_t)scroll_.pos(), (uint64_t)scheme_gen()});
}

bool SettingsPage::focus_on(Key k, int64_t now, const std::string& svc)
{
    for (const SRow& r : all_)
        if (matches(r, k, svc) && (int)r.pivot != pivot_) {
            int p = (int)r.pivot;
            end_edit(true, now);
            motion_.end();
            show_pivot(p, now);
            chrome_.set_active(shown_of(pivot_));
            break;
        }
    int i = row_of(k, svc);
    if (!focusable(i))
        return false;
    set_focus(i, now, false);
    ensure_visible(now);
    whole_due();
    return true;
}

fx SettingsPage::sub_alpha(int row, int64_t now) const
{
    return fx_lerp(tok::type_settingsSub_alphaDim, tok::type_settingsSub_alpha, focus_mix(row, now));
}

fx SettingsPage::focus_mix(int row, int64_t now) const
{
    if (rest_ && rest_fade_ < 0)
        return row == step_row_ ? (step_up_ ? kOne : 0) : row == rest_row_ ? kOne : 0;
    now = rest_ ? rest_fade_ : now;
    if (row == focus_)
        return alpha_in_.at(now);
    if (row == prev_focus_)
        return alpha_out_.at(now);
    return 0;
}

void SettingsPage::move(int delta, int64_t now)
{
    int t = nearest(focus_ + delta, delta);
    if (t >= 0)
        set_focus(t, now, true);
    ensure_visible(now);
}

void SettingsPage::ensure_visible(int64_t now)
{
    if (rows_.empty() || focus_ < 0)
        return;
    pos64 top = tops_[(size_t)focus_], h = heights_[(size_t)focus_];
    pos64 off = scroll_.target(), want = off;
    if (top < off)
        want = top;
    else if (top + h > off + view())
        want = top + h - view();
    want = std::clamp<pos64>(want, 0, scroll_.limit());
    if (want != off)
        scroll_.animate(now, want, ms_of(tok::motion_scroll), Curve::EaseIn);
}

bool SettingsPage::lift_fits(const SRow& r, int room, int& by) const
{
    if (r.lines.empty() || r.value_lines.empty())
        return false;
    TextStyle ts = role::pageRowTitle.style(), vs = sz().settingsValue.style(), ss = sz().settingsSub.style();
    auto ink = [&](const TextStyle& s, const std::string& t) {
        Rect box;
        return fonts_.line_box(s, t.c_str(), 0, 0, box) ? box
                                                        : Rect{0, -fonts_.ascent(s.px), 0, fonts_.descent(s.px)};
    };
    bool under = settings_under(r.lines), tall = !under && r.value_lines.size() > 1;
    int drawn = settings_drawn_h(fonts_, role::pageRowTitle, r.lines.size(), r.value_lines.size());
    int pad = r.pad + std::max(0, (r.band - drawn) / 2);
    int tail = under ? ink(vs, r.value_lines.back()).y1 : ink(ts, r.lines.back()).y1;
    if (r.lines.size() == 1)
        tail = std::max(tail, ink(vs, r.value_lines[0]).y1);
    int below = tall ? 0 : std::max(0, fonts_.descent(ts.px) - tail);
    int above = tall ? 0 : std::max(0, fonts_.ascent(ts.px) + ink(ts, r.lines[0]).y0);
    int least = pad + drawn - below - room, most = pad + above;
    if (least > most)
        return false;
    by = std::max(least, 0);
    if (!r.sub)
        return true;
    int desc = fonts_.descent(ss.px), line = fonts_.ascent(ss.px) + desc, n = (int)r.sub_lines.size();
    while (n > 0 && r.sub_y + n * line - room > most)
        n--;
    int hang = n > 0 ? std::max(0, ink(ss, r.sub_lines[(size_t)n - 1]).y1 - desc) : 0;
    by = std::min(r.sub_y + n * line + hang - room, most);
    return true;
}

bool SettingsPage::lift_focus(fx y, int64_t now)
{
    if (rows_.empty())
        return false;
    const SRow& r = rows_[(size_t)focus_];
    fx room = y + tok::gutter - tok::page_contentTop;
    pos64 top = tops_[(size_t)focus_], off = scroll_.target(), to = off;
    if (heights_[(size_t)focus_] > room) {
        int down = 0;
        if (!lift_fits(r, px(room), down))
            return false;
        to = top + fx_div(fx_int(down), ppu());
    } else {
        pos64 by = std::min((pos64)tok::page_contentTop + top + heights_[(size_t)focus_] - off - y, top - off);
        if (by > 0)
            to = *std::lower_bound(tops_.begin(), tops_.end(), (fx)(off + by));
    }
    if (to <= off)
        return false;
    scroll_.lift(now, to - off, ms_of(tok::motion_scroll), Curve::EaseIn, focus_ == nearest(0, 1));
    return true;
}

int SettingsPage::row_at(pos64 y) const
{
    int idx = -1;
    for (size_t i = 0; i < tops_.size(); i++)
        if (tops_[i] <= y)
            idx = (int)i;
    return y < content_h_ ? idx : -1;
}

void SettingsPage::clamp_focus_to_view(int64_t now)
{
    if (rows_.empty())
        return;
    pos64 top = scroll_.aim(), bottom = top + view();
    pos64 rt = tops_[(size_t)focus_];
    if (rt >= top && rt + heights_[(size_t)focus_] <= bottom)
        return;
    int t = -1;
    if (rt < top) {
        int i = std::max(0, row_at(top));
        if (tops_[(size_t)i] < top)
            i++;
        t = nearest(i, 1);
    } else {
        int i = row_at(bottom);
        if (i < 0)
            i = (int)rows_.size() - 1;
        if ((pos64)tops_[(size_t)i] + heights_[(size_t)i] > bottom)
            i--;
        t = nearest(i, -1);
    }
    if (t >= 0)
        set_focus(t, now, false);
}

void SettingsPage::begin_edit(int64_t now, Key k)
{
    original_ = prefs_;
    usb_draft_ = prefs_.usb_mode;
    debug_draft_ = info_.usb_debug_held || prefs_.usb_debug;
    host_draft_ = info_.usb_host;
    codec_draft_ = active_codec();
    gain_draft_ = prefs_.output_gain;
    sleep_draft_ = info_.sleep_end ? kSleepEnd : step_in(row_steps(Key::Sleep), info_.sleep_left, 0);
    edit_key_ = k == Key::None ? focus_key() : k;
    editing_ = true;
    build(now);
}

void SettingsPage::end_edit(bool revert, int64_t now)
{
    if (!editing_)
        return;
    editing_ = false;
    keyed_ = false;
    if (revert) {
        Prefs keep = prefs_;
        prefs_ = original_;
        prefs_.bt_role = keep.bt_role;
        prefs_.bt_codec = keep.bt_codec;
        prefs_.bt_codec_headphones = keep.bt_codec_headphones;
        prefs_.bt_last_phone = keep.bt_last_phone;
        prefs_.bt_last_phone_name = keep.bt_last_phone_name;
        prefs_.bt_last_headset = keep.bt_last_headset;
        prefs_.bt_last_headset_adapter = keep.bt_last_headset_adapter;
        prefs_.bt_phones_a2dp = keep.bt_phones_a2dp;
        prefs_.bt_pick = keep.bt_pick;
        prefs_.companion = keep.companion;
        prefs_.bt_audio = keep.bt_audio;
        prefs_.bt_hybrid = keep.bt_hybrid;
        prefs_.bt_radio = keep.bt_radio;
        prefs_.bt_receiver = keep.bt_receiver;
        prefs_.wifi_radio = keep.wifi_radio;
        prefs_.companion_phone = keep.companion_phone;
        prefs_.dev_name = keep.dev_name;
        prefs_.lyrics_mode = keep.lyrics_mode;
        std::copy(std::begin(keep.eq), std::end(keep.eq), prefs_.eq);
        std::copy(std::begin(keep.eq_graphic), std::end(keep.eq_graphic), prefs_.eq_graphic);
        std::copy(std::begin(keep.eq_preset), std::end(keep.eq_preset), prefs_.eq_preset);
        std::copy(std::begin(keep.eq_on), std::end(keep.eq_on), prefs_.eq_on);
    }
    edit_key_ = Key::None;
    build(now);
}

void SettingsPage::fit_bottom()
{
    if (rows_.empty()) {
        scroll_.set_limit(overflow());
        return;
    }
    pos64 top = tops_[(size_t)focus_];
    scroll_.fit(overflow(), top + heights_[(size_t)focus_] - view(), top);
    whole_due();
}

void SettingsPage::confirm(int64_t now)
{
    cancel_touch();
    end_edit(false, now);
}

bool SettingsPage::cancel(int64_t now)
{
    if (!editing_)
        return false;
    cancel_touch();
    end_edit(true, now);
    return true;
}

SettingsPage::RowKind SettingsPage::row_kind(Key k) const
{
    switch (k) {
    case Key::VolumeStep:
    case Key::PowerOnVolume:
    case Key::Filter:
    case Key::Crossfade:
    case Key::Resume:
    case Key::Brightness:
    case Key::Saver:
    case Key::ClockFormat:
    case Key::ScreenOff:
    case Key::Idle:
    case Key::OffKeys:
    case Key::StatusVolume:
    case Key::Accent:
    case Key::ScreenLock:
    case Key::SaverLyricsScene:
    case Key::SaverBlur:
    case Key::SaverFps:
    case Key::NpWhenIdle:
    case Key::NpButtons:
    case Key::NpHide:
    case Key::LyricsStyle:
    case Key::NoSynced:
    case Key::MvStyle:
    case Key::BatteryPercent:
    case Key::Quickplay:
    case Key::JackDetect:
    case Key::ArtistPhoto:
    case Key::NavBar:
    case Key::NavOrder:
    case Key::NavButton:
    case Key::Gestures:
    case Key::KanaKeys:
    case Key::AccentKeys:
    case Key::LockKnob:
    case Key::PowerMenu:
    case Key::Remote:
    case Key::WhenIdle:
    case Key::LedIdle:
    case Key::LedUpTo48k:
    case Key::LedUpTo192k:
    case Key::LedHigher:
    case Key::LedDsd:
    case Key::LedSbc:
    case Key::LedAac:
    case Key::LedLdac:
    case Key::LedPhone:
    case Key::LedUsb:
    case Key::LedCharging:
    case Key::LedIdleLevel:
    case Key::LedUpTo48kLevel:
    case Key::LedUpTo192kLevel:
    case Key::LedHigherLevel:
    case Key::LedDsdLevel:
    case Key::LedSbcLevel:
    case Key::LedAacLevel:
    case Key::LedLdacLevel:
    case Key::LedPhoneLevel:
    case Key::LedUsbLevel:
    case Key::LedChargingLevel:
    case Key::OnlineLyrics:
    case Key::OnlinePhotos:
        return RowKind::Live;
    case Key::MaxVolume:
    case Key::Replaygain:
    case Key::Normalization:
    case Key::Crossfeed:
    case Key::Tube:
    case Key::Bass:
    case Key::Dsee:
    case Key::DcPhase:
    case Key::Vinyl:
    case Key::Width:
    case Key::UsbMode:
    case Key::BtCodec:
    case Key::BtAudio:
    case Key::BtHybrid:
    case Key::Gain:
    case Key::DsdOutput:
    case Key::JackOutput:
    case Key::LedLevel:
    case Key::Sleep:
    case Key::Companion:
    case Key::Apps:
    case Key::Streaming:
    case Key::Books:
    case Key::Playlists:
    case Key::History:
    case Key::Radio:
    case Key::UsbFeedback:
    case Key::UsbOutput:
    case Key::OutputPriority:
    case Key::Scrobble:
    case Key::ChargeLimit:
    case Key::ChargeSpeed:
    case Key::SleepPause:
    case Key::BootLogo:
    case Key::UiStyle:
    case Key::ColorScheme:
    case Key::DynamicColor:
    case Key::Background:
    case Key::Artists:
    case Key::PlayThrough:
    case Key::SwapKeys:
    case Key::FourthKey:
    case Key::UsbDebug:
    case Key::UsbHost:
    case Key::HoldScreen:
    case Key::HoldVolume:
    case Key::HoldPlay:
    case Key::HoldSkip:
    case Key::HoldPower:
    case Key::HoldAirplane:
    case Key::HoldLowPower:
    case Key::MinorUpdates:
        return RowKind::Draft;
    case Key::Balance:
        return RowKind::Step;
    default:
        return RowKind::None;
    }
}

std::vector<int> SettingsPage::codes(Key k) const
{
    std::vector<int> c = row_steps(k);
    if (k == Key::Sleep && info_.end_track)
        c.insert(c.begin(), kSleepEnd);
    if (!c.empty())
        return c;
    int n = 0;
    switch (k) {
    case Key::UsbOutput:
        n = info_.headset ? 2 : 1;
        break;
    case Key::Filter:
        n = (int)(sizeof board::kFilters / sizeof *board::kFilters);
        if (!info_.nos && board::kNosFilter == n - 1)
            n--;
        break;
    case Key::Crossfeed:
        n = fa::kXfeedPresets + 1;
        break;
    case Key::Tube:
        n = fa::kTubeDrives + 1;
        break;
    case Key::DcPhase:
        n = (int)DcPhase::BHigh + 1;
        break;
    case Key::Vinyl:
        n = (int)Vinyl::Surface + 1;
        break;
    case Key::OutputPriority:
        if (!info_.jack_detect)
            return {(int)OutputPriority::Headphones, (int)OutputPriority::Bluetooth};
        n = 3;
        break;
    case Key::Bass:
    case Key::Replaygain:
    case Key::Normalization:
    case Key::Resume:
    case Key::Saver:
    case Key::ClockFormat:
    case Key::OffKeys:
        n = 3;
        break;
    case Key::PlayThrough:
        n = 5;
        break;
    case Key::UsbMode:
        for (UsbMode m : usb_picks())
            c.push_back((int)m);
        return c;
    case Key::MvStyle:
        n = (int)MvStyle::Count + 1;
        break;
    case Key::UsbDebug:
        if (info_.usb_debug_held)
            return {1};
        n = 2;
        break;
    case Key::UsbHost:
        n = 2;
        break;
    case Key::Companion:
    case Key::Apps:
    case Key::Streaming:
    case Key::Books:
    case Key::Playlists:
    case Key::History:
    case Key::Radio:
    case Key::Scrobble:
    case Key::UsbFeedback:
    case Key::DsdOutput:
    case Key::Dsee:
    case Key::StatusVolume:
    case Key::BtAudio:
    case Key::BtHybrid:
    case Key::ScreenLock:
    case Key::OnlineLyrics:
    case Key::OnlinePhotos:
    case Key::SaverLyricsScene:
    case Key::SaverBlur:
    case Key::SaverFps:
    case Key::NpWhenIdle:
    case Key::NpButtons:
    case Key::NpHide:
    case Key::LyricsStyle:
    case Key::NoSynced:
    case Key::Artists:
    case Key::BatteryPercent:
    case Key::Quickplay:
    case Key::JackDetect:
    case Key::ArtistPhoto:
    case Key::NavBar:
    case Key::NavOrder:
    case Key::Gestures:
    case Key::KanaKeys:
    case Key::AccentKeys:
    case Key::LockKnob:
    case Key::PowerMenu:
    case Key::Remote:
    case Key::ChargeLimit:
    case Key::SwapKeys:
    case Key::FourthKey:
    case Key::ColorScheme:
    case Key::DynamicColor:
    case Key::HoldScreen:
    case Key::HoldVolume:
    case Key::HoldPlay:
    case Key::HoldSkip:
    case Key::HoldPower:
    case Key::HoldAirplane:
    case Key::HoldLowPower:
    case Key::MinorUpdates:
        n = 2;
        break;
    case Key::Background:
        n = kasumi_row() ? kKasumi + 1 : 2;
        break;
    case Key::UiStyle:
        for (style::UiStyle s : {style::UiStyle::Base, style::UiStyle::Rail, style::UiStyle::Flood, style::UiStyle::Strip})
            if (ui_style_listed(s))
                c.push_back((int)s);
        return c;
    case Key::NavButton:
        for (int b = 0; b < kNavButtons; b++)
            if (nav_button_listed((NavButton)b))
                c.push_back(b);
        return c;
    case Key::JackOutput:
        for (JackOutput o : {JackOutput::Headphones, JackOutput::Line, JackOutput::Coax})
            if (jack_output_listed(o))
                c.push_back((int)o);
        return c;
    case Key::WhenIdle:
        return {1, 0};
    case Key::Accent:
        c.push_back(kAccentOff);
        for (int i = 0; i < (int)(tok::accent_hueCount >> kFxBits); i++)
            c.push_back(i * (int)(tok::accent_hueStep >> kFxBits));
        return c;
    case Key::BtCodec:
        for (BtCodec b : codec_steps(info_.bt_role))
            c.push_back((int)b);
        return c;
    case Key::Gain:
        return {(int)OutputGain::High, (int)OutputGain::Mid, (int)OutputGain::Low};
    case Key::SleepPause:
        return {std::begin(kSleepPauseMin), std::end(kSleepPauseMin)};
    case Key::ChargeSpeed:
        return {board::kChargeFastMa, board::kChargeSlowMa};
    case Key::BootLogo:
        return {kBootFune, board::kBootLogoOwn ? kBootOriginal : kBootPicture};
    case Key::Width:
        return std::vector<int>(std::begin(kWidths), std::end(kWidths));
    case Key::Led:
    case Key::LedLevel:
        n = 4;
        break;
    default:
        if (led_state_key(k)) {
            for (int8_t i : led_picks(led_slot_of(k)))
                c.push_back(i);
            return c;
        }
        if (led_level_key(k))
            return {(int)LedLevel::Low, (int)LedLevel::Mid, (int)LedLevel::High};
        break;
    }
    for (int i = 0; i < n; i++)
        c.push_back(i);
    return c;
}

int SettingsPage::get(Key k, const Prefs& p) const
{
    switch (k) {
    case Key::VolumeStep:
        return p.volume_step;
    case Key::MaxVolume:
        return p.max_volume;
    case Key::PowerOnVolume:
        return p.power_on_volume;
    case Key::Filter:
        return p.filter;
    case Key::Replaygain:
        return (int)p.replaygain;
    case Key::Normalization:
        return (int)p.normalization;
    case Key::Crossfade:
        return p.crossfade_s;
    case Key::Crossfeed:
        return (int)p.crossfeed;
    case Key::Tube:
        return (int)p.tube;
    case Key::Bass:
        return (int)p.bass;
    case Key::Dsee:
        return p.dsee;
    case Key::DcPhase:
        return (int)p.dc_phase;
    case Key::Vinyl:
        return (int)p.vinyl;
    case Key::Width:
        return p.width;
    case Key::Artists:
        return (int)p.artists;
    case Key::PlayThrough:
        return (int)p.play_through;
    case Key::Resume:
        return (int)p.resume;
    case Key::Brightness:
        return p.brightness;
    case Key::Saver:
        return (int)p.saver_mode;
    case Key::ClockFormat:
        return (int)p.clock;
    case Key::ScreenOff:
        return p.screen_off_s;
    case Key::Idle:
        return p.idle_min;
    case Key::OffKeys:
        return (int)p.off_keys;
    case Key::BootLogo:
        return p.boot_logo;
    case Key::UiStyle:
        return (int)p.ui_style;
    case Key::ColorScheme:
        return (int)p.color_scheme;
    case Key::DynamicColor:
        return p.dynamic_color;
    case Key::Background:
        return kasumi_row() && p.kasumi && p.background == Background::Black ? kKasumi : (int)p.background;
    case Key::UsbMode:
        return (int)p.usb_mode;
    case Key::UsbDebug:
        return info_.usb_debug_held || p.usb_debug;
    case Key::UsbHost:
        return info_.usb_host;
    case Key::HoldScreen:
    case Key::HoldVolume:
    case Key::HoldPlay:
    case Key::HoldSkip:
    case Key::HoldPower:
    case Key::HoldAirplane:
    case Key::HoldLowPower:
        return (p.hold_set & hold_bits(k)) != 0;
    case Key::MinorUpdates:
        return p.minor_updates;
    case Key::BtCodec:
        return (int)(info_.bt_role == BtRole::Receiver ? p.bt_codec : p.bt_codec_headphones);
    case Key::Gain:
        return (int)p.output_gain;
    case Key::Led:
    case Key::LedLevel:
        return (int)p.led;
    case Key::DsdOutput:
        return (int)p.dsd_output;
    case Key::JackOutput:
        return (int)p.jack_output;
    case Key::Sleep:
        return info_.sleep_end ? kSleepEnd : info_.sleep_left;
    case Key::Companion:
        return p.companion;
    case Key::Streaming:
        return p.streaming;
    case Key::Apps:
        return p.apps;
    case Key::Books:
        return p.books;
    case Key::Playlists:
        return p.playlists;
    case Key::History:
        return p.history;
    case Key::Radio:
        return p.radio_on(info_.stations);
    case Key::OnlineLyrics:
        return p.fetch_lyrics;
    case Key::OnlinePhotos:
        return p.fetch_art;
    case Key::UsbFeedback:
        return p.usb_feedback;
    case Key::UsbOutput:
        return (int)p.usb_output;
    case Key::OutputPriority:
        return (int)priority_used(p.output_priority, info_.jack_detect);
    case Key::Scrobble:
        return (int)p.scrobble;
    case Key::BtAudio:
        return p.bt_audio;
    case Key::BtHybrid:
        return p.bt_hybrid;
    case Key::ScreenLock:
        return p.screen_lock;
    case Key::SaverLyricsScene:
        return p.saver_lyrics_scene;
    case Key::SaverBlur:
        return p.saver_blur;
    case Key::SaverFps:
        return !p.saver_half;
    case Key::NpWhenIdle:
        return p.np_when_idle;
    case Key::NpButtons:
        return (int)p.np_buttons;
    case Key::NpHide:
        return p.np_hide;
    case Key::LyricsStyle:
        return (int)p.lyrics_style;
    case Key::NoSynced:
        return (int)p.no_synced;
    case Key::MvStyle:
        return p.mv_random ? (int)MvStyle::Count : (int)p.mv_style;
    case Key::BatteryPercent:
        return p.battery_percent;
    case Key::StatusVolume:
        return p.status_volume;
    case Key::Quickplay:
        return p.quickplay;
    case Key::JackDetect:
        return p.jack_detect;
    case Key::ArtistPhoto:
        return p.artist_photo;
    case Key::NavBar:
        return p.nav_bar;
    case Key::NavOrder:
        return (int)p.nav_order;
    case Key::NavButton:
        return (int)p.nav_button;
    case Key::Gestures:
        return p.gestures;
    case Key::KanaKeys:
        return p.kana_keys;
    case Key::AccentKeys:
        return p.accent_keys;
    case Key::LockKnob:
        return p.lock_knob;
    case Key::PowerMenu:
        return p.power_menu;
    case Key::Remote:
        return p.remote;
    case Key::WhenIdle:
        return p.when_idle == WhenIdle::Sleep;
    case Key::ChargeLimit:
        return p.charge_limit;
    case Key::SleepPause:
        return p.sleep_pause;
    case Key::ChargeSpeed:
        return p.charge_speed;
    case Key::SwapKeys:
        return p.swap_keys;
    case Key::FourthKey:
        return (int)p.fourth_key;
    case Key::Accent:
        return p.accent_off ? kAccentOff : p.accent_hue;
    default:
        if (led_state_key(k)) {
            size_t i = (size_t)led_slot_of(k);
            int v = p.led_map[i];
            return v >= 0 && v < (int)board::kLedPicks.size() ? v : board::kLedDefaults[i];
        }
        if (led_level_key(k))
            return (int)p.led_levels[(size_t)led_level_slot_of(k)];
        return 0;
    }
}

void SettingsPage::put(Key k, Prefs& p, int v) const
{
    switch (k) {
    case Key::VolumeStep:
        p.volume_step = v;
        break;
    case Key::MaxVolume:
        p.max_volume = v;
        break;
    case Key::PowerOnVolume:
        power_on_pick(p, v);
        break;
    case Key::Filter:
        p.filter = v;
        break;
    case Key::Replaygain:
        p.replaygain = (ReplayGain)v;
        break;
    case Key::Normalization:
        p.normalization = (Normalization)v;
        break;
    case Key::Crossfade:
        p.crossfade_s = v;
        break;
    case Key::Crossfeed:
        p.crossfeed = (Crossfeed)v;
        break;
    case Key::Tube:
        p.tube = (Tube)v;
        break;
    case Key::Bass:
        p.bass = (Bass)v;
        break;
    case Key::Dsee:
        p.dsee = v != 0;
        break;
    case Key::DcPhase:
        p.dc_phase = (DcPhase)v;
        break;
    case Key::Vinyl:
        p.vinyl = (Vinyl)v;
        break;
    case Key::Width:
        p.width = v;
        break;
    case Key::Artists:
        p.artists = (ArtistsBy)v;
        break;
    case Key::PlayThrough:
        p.play_through = (PlayThrough)v;
        break;
    case Key::Resume:
        p.resume = (Resume)v;
        break;
    case Key::LedLevel:
        p.led = (LedLevel)v;
        break;
    case Key::Brightness:
        p.brightness = v;
        break;
    case Key::Saver:
        p.saver_mode = (SaverMode)v;
        break;
    case Key::ClockFormat:
        p.clock = (ClockMode)v;
        break;
    case Key::ScreenOff:
        p.screen_off_s = v;
        break;
    case Key::Idle:
        p.idle_min = v;
        break;
    case Key::OffKeys:
        p.off_keys = (OffKeys)v;
        break;
    case Key::BootLogo:
        p.boot_logo = v;
        break;
    case Key::UiStyle:
        p.ui_style = (style::UiStyle)v;
        break;
    case Key::ColorScheme:
        p.color_scheme = (style::ColorScheme)v;
        break;
    case Key::DynamicColor:
        p.dynamic_color = v != 0;
        break;
    case Key::Background:
        p.background = v ? Background::Black : Background::Gray;
        if (kasumi_row())
            p.kasumi = v == kKasumi;
        break;
    case Key::Companion:
        p.companion = v != 0;
        break;
    case Key::Streaming:
        p.streaming = v != 0;
        break;
    case Key::Apps:
        p.apps = v != 0;
        break;
    case Key::Books:
        p.books = v != 0;
        break;
    case Key::Playlists:
        p.playlists = v != 0;
        break;
    case Key::History:
        p.history = v != 0;
        break;
    case Key::Radio:
        p.radio = v != 0 ? RadioShown::On : RadioShown::Off;
        break;
    case Key::OnlineLyrics:
        p.fetch_lyrics = v != 0;
        break;
    case Key::OnlinePhotos:
        p.fetch_art = v != 0;
        break;
    case Key::BtAudio:
        p.bt_audio = v != 0;
        break;
    case Key::BtHybrid:
        p.bt_hybrid = v != 0;
        break;
    case Key::UsbFeedback:
        p.usb_feedback = v != 0;
        break;
    case Key::UsbOutput:
        p.usb_output = (UsbOutput)v;
        break;
    case Key::OutputPriority:
        p.output_priority = (OutputPriority)v;
        break;
    case Key::Scrobble:
        p.scrobble = (Scrobble)v;
        break;
    case Key::DsdOutput:
        p.dsd_output = (DsdOutput)v;
        break;
    case Key::JackOutput:
        p.jack_output = (JackOutput)v;
        break;
    case Key::ScreenLock:
        p.screen_lock = v != 0;
        break;
    case Key::SaverLyricsScene:
        p.saver_lyrics_scene = v != 0;
        break;
    case Key::SaverBlur:
        p.saver_blur = v != 0;
        break;
    case Key::SaverFps:
        p.saver_half = v == 0;
        break;
    case Key::NpWhenIdle:
        p.np_when_idle = v != 0;
        break;
    case Key::NpButtons:
        p.np_buttons = (NpButtons)v;
        break;
    case Key::NpHide:
        p.np_hide = v != 0;
        break;
    case Key::LyricsStyle:
        p.lyrics_style = (LyricsStyle)v;
        break;
    case Key::NoSynced:
        p.no_synced = (NoSynced)v;
        break;
    case Key::MvStyle:
        p.mv_random = v == (int)MvStyle::Count;
        p.mv_style = p.mv_random ? MvStyle::Classic : (MvStyle)v;
        break;
    case Key::BatteryPercent:
        p.battery_percent = v != 0;
        break;
    case Key::StatusVolume:
        p.status_volume = v != 0;
        break;
    case Key::Quickplay:
        p.quickplay = v != 0;
        break;
    case Key::JackDetect:
        p.jack_detect = v != 0;
        break;
    case Key::ArtistPhoto:
        p.artist_photo = v != 0;
        break;
    case Key::NavBar:
        p.nav_bar = v != 0;
        break;
    case Key::NavOrder:
        p.nav_order = (NavOrder)v;
        break;
    case Key::NavButton:
        p.nav_button = (NavButton)v;
        break;
    case Key::Gestures:
        p.gestures = v != 0;
        break;
    case Key::KanaKeys:
        p.kana_keys = v != 0;
        break;
    case Key::AccentKeys:
        p.accent_keys = v != 0;
        break;
    case Key::LockKnob:
        p.lock_knob = v != 0;
        break;
    case Key::PowerMenu:
        p.power_menu = v != 0;
        break;
    case Key::Remote:
        p.remote = v != 0;
        break;
    case Key::UsbDebug:
        p.usb_debug = v != 0;
        break;
    case Key::UsbHost:
        break;
    case Key::HoldScreen:
    case Key::HoldVolume:
    case Key::HoldPlay:
    case Key::HoldSkip:
    case Key::HoldPower:
    case Key::HoldAirplane:
    case Key::HoldLowPower:
        p.hold_set = uint8_t(v ? p.hold_set | hold_bits(k) : p.hold_set & ~hold_bits(k));
        break;
    case Key::MinorUpdates:
        p.minor_updates = v != 0;
        break;
    case Key::WhenIdle:
        p.when_idle = v ? WhenIdle::Sleep : WhenIdle::PowerOff;
        break;
    case Key::ChargeLimit:
        p.charge_limit = v != 0;
        break;
    case Key::SleepPause:
        p.sleep_pause = v;
        break;
    case Key::ChargeSpeed:
        p.charge_speed = v == board::kChargeSlowMa ? board::kChargeSlowMa : board::kChargeFastMa;
        break;
    case Key::SwapKeys:
        p.swap_keys = v != 0;
        break;
    case Key::FourthKey:
        p.fourth_key = v ? FourthKey::Previous : FourthKey::Play;
        break;
    case Key::Accent:
        p.accent_off = v == kAccentOff;
        if (!p.accent_off)
            p.accent_hue = v;
        else if (editing_ && edit_key_ == Key::Accent)
            p.accent_hue = original_.accent_hue;
        break;
    default:
        if (led_state_key(k)) {
            size_t i = (size_t)led_slot_of(k);
            p.led_map[i] = v == board::kLedDefaults[i] ? -1 : (int8_t)v;
        }
        if (led_level_key(k) && v >= (int)LedLevel::Low && v <= (int)LedLevel::High)
            p.led_levels[(size_t)led_level_slot_of(k)] = (LedLevel)v;
        break;
    }
}

SettingsPage::Values SettingsPage::values(Key k) const
{
    Values out;
    std::vector<int> c = codes(k);
    std::vector<std::string> w = row_desc(k == Key::LedLevel ? Key::Led : k, info_.bt_role).words;
    if (k == Key::Sleep && info_.end_track)
        w.insert(w.begin(), "END OF TRACK");
    if (k == Key::Background && kasumi_row())
        w.push_back(row_upper(kBackgroundNames[kKasumi]));
    if (k == Key::Accent)
        for (int h : c)
            w.push_back(h == kAccentOff ? "off" : std::to_string(h));
    if (led_state_key(k))
        for (int i : c)
            w.push_back(row_upper(led_pick_word(led_slot_of(k), (int8_t)i)));
    if (led_level_key(k))
        for (int i : c)
            w.push_back(row_upper(led_word((LedLevel)i)));
    if (c.empty() || w.size() < c.size())
        return out;
    if (k == Key::OutputPriority || k == Key::UsbDebug || k == Key::NavButton || k == Key::JackOutput ||
        k == Key::UiStyle) {
        std::vector<std::string> by;
        for (int x : c)
            by.push_back(w[(size_t)x]);
        w = std::move(by);
    } else {
        w.resize(c.size());
    }
    int cur = get(k, prefs_);
    int at = (int)(std::find(c.begin(), c.end(), cur) - c.begin());
    bool steps = !row_steps(k).empty(), listed = at < (int)c.size();
    if (!listed)
        at = steps ? (int)(std::find(c.begin(), c.end(), step_in(c, cur, 0)) - c.begin()) : 0;
    if (steps) {
        std::reverse(w.begin(), w.end());
        at = (int)c.size() - 1 - at;
    }
    out.words = std::move(w);
    out.focus = at;
    out.mark = listed ? at : -1;
    out.wrap = k != Key::MaxVolume && k != Key::PowerOnVolume && k != Key::Brightness && !led_level_key(k);
    return out;
}

void SettingsPage::set_index(Key k, int i)
{
    std::vector<int> c = codes(k);
    if (i < 0 || i >= (int)c.size())
        return;
    int v = c[(size_t)(row_steps(k).empty() ? i : (int)c.size() - 1 - i)];
    switch (k) {
    case Key::UsbMode:
        usb_draft_ = (UsbMode)v;
        break;
    case Key::UsbDebug:
        debug_draft_ = v != 0;
        break;
    case Key::UsbHost:
        host_draft_ = v != 0;
        break;
    case Key::BtCodec:
        codec_draft_ = (BtCodec)v;
        break;
    case Key::Gain:
        gain_draft_ = (OutputGain)v;
        break;
    case Key::Sleep:
        sleep_draft_ = v;
        break;
    case Key::BootLogo:
        boot_draft_ = v;
        if (v != kBootPicture)
            put(k, prefs_, v);
        break;
    case Key::PlayThrough:
        through_draft_ = v;
        if (v != (int)PlayThrough::Playlist)
            put(k, prefs_, v);
        break;
    default:
        put(k, prefs_, v);
        break;
    }
}

bool SettingsPage::lifts(int i) const
{
    if (!focusable(i) || !editable(rows_[(size_t)i]))
        return false;
    RowKind r = row_kind(rows_[(size_t)i].key);
    return r == RowKind::Live || r == RowKind::Draft;
}

bool SettingsPage::begin_pick(int64_t now)
{
    if (editing_ || !lifts(focus_))
        return false;
    begin_edit(now);
    return true;
}

bool SettingsPage::begin_key_pick(Key k, int64_t now)
{
    RowKind r = row_kind(k);
    if (editing_ || (r != RowKind::Draft && r != RowKind::Live))
        return false;
    keyed_ = true;
    begin_edit(now, k);
    return true;
}

bool SettingsPage::pick_step(int i, int64_t now)
{
    if (!editing_ || row_kind(edit_key_) != RowKind::Live || edit_key_ == Key::Accent)
        return false;
    Prefs was = prefs_;
    set_index(edit_key_, i);
    if (prefs_ == was)
        return false;
    build(now);
    return true;
}

SettingsPage::Act SettingsPage::pick(int i, int64_t now)
{
    if (!editing_)
        return Act::None;
    Key k = edit_key_;
    set_index(k, i);
    if (k == Key::MaxVolume)
        power_on_keep(prefs_, original_);
    bool codec = k == Key::BtCodec && codec_draft_ != active_codec();
    bool gain = k == Key::Gain && gain_draft_ != prefs_.output_gain;
    bool sleep = k == Key::Sleep && (sleep_draft_ != 0 || info_.sleep_left > 0 || info_.sleep_end);
    bool picture = k == Key::BootLogo && boot_draft_ == kBootPicture;
    bool playlist = k == Key::PlayThrough && through_draft_ == (int)PlayThrough::Playlist;
    bool jack = k == Key::OutputPriority && !info_.jack_detect && prefs_.output_priority == OutputPriority::Headphones;
    end_edit(false, now);
    if (picture)
        return Act::BootPicture;
    if (playlist)
        return Act::ThroughPick;
    if (k == Key::UsbMode)
        return Act::UsbMode;
    if (k == Key::UsbDebug)
        return Act::UsbDebug;
    if (k == Key::UsbHost)
        return Act::UsbHost;
    if (codec)
        return Act::Codec;
    if (gain)
        return Act::FullScale;
    if (jack)
        return Act::Jack;
    return sleep ? Act::Sleep : Act::None;
}

void SettingsPage::end_pick(bool revert, int64_t now)
{
    if (!editing_)
        return;
    if (revert && row_kind(edit_key_) == RowKind::Live)
        put(edit_key_, prefs_, get(edit_key_, original_));
    if (revert && edit_key_ == Key::PowerOnVolume)
        prefs_.power_on_level = original_.power_on_level;
    end_edit(false, now);
}

std::vector<SettingsPage::Shown> SettingsPage::shown() const
{
    std::vector<Shown> out;
    for (const SRow& r : all_) {
        bool step = false;
        Act a = act_of(r, step);
        out.push_back(
            {r.pivot, r.key, r.title, r.value, r.read_only, r.svc, step || a != Act::None, scrob_named(r.key)});
    }
    return out;
}

void SettingsPage::warm_first(const Prefs& p, const SettingsInfo& info, std::vector<WarmText>& out)
{
    Prefs was = std::exchange(prefs_, p);
    SettingsInfo had = std::exchange(info_, info);
    pos64 y = 0;
    for (const SRow& r : listed_rows()) {
        if (r.pivot != Pivot::General)
            continue;
        if (y >= view())
            break;
        warm_add(out, role::pageRowTitle.style(), r.title);
        warm_add(out, sz().settingsValue.style(), r.value);
        if (r.key == Key::DateTime)
            warm_add(out, sz().settingsValue.style(), "0123456789");
        if (const char* s = key_sub(r.key))
            warm_add(out, sz().settingsSub.style(), s);
        y += sz().settingsPitch;
    }
    prefs_ = std::move(was);
    info_ = std::move(had);
}

bool SettingsPage::step_value(int d, int64_t now) { return set_balance(prefs_.balance + d, now); }

bool SettingsPage::set_balance(int b, int64_t now)
{
    if (!editing_ || edit_key_ != Key::Balance)
        return false;
    Prefs p = prefs_;
    p.balance = std::clamp(b, -balance_limit(), balance_limit());
    if (p == prefs_)
        return false;
    prefs_ = p;
    scope_ = true;
    build(now);
    scope_ = false;
    return true;
}

std::string balance_text(int b)
{
    if (b == 0)
        return "center";
    int n = b < 0 ? -b : b;
    return std::string(b < 0 ? "l " : "r ") + std::to_string(n / 2) + (n % 2 ? ".5" : "") + " db";
}

std::string card_size_word(uint64_t mib)
{
    uint64_t b = mib * 1048576, mb = (b + 500000) / 1000000;
    if (mb < 1000)
        return std::to_string(mb) + " mb";
    uint64_t tenths = (b + 50000000) / 100000000;
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " gb";
}

std::vector<SettingsPage::Item> SettingsPage::about_items(const SettingsInfo& info, Fonts& fonts)
{
    std::vector<Item> out;
    out.push_back({Key::Version, "fune " + info.version, "", true, true});
    out.push_back({Key::Credit, "seilent", "", true, true});
    if (info.package)
        out.push_back({Key::Firmware, "firmware", info.firmware, true});
    out.push_back({Key::Binary, info.binary, "", true, true});
    if (info.card && info.card_free >= 0 && info.card_total > 0) {
        std::string left = card_size_word((uint64_t)info.card_free);
        std::string v = left + " free of " + card_size_word((uint64_t)info.card_total);
        if (to64(tok::edge) + fonts.width64(sz().dialogItem.style(), "card") + to64(tok::gutter) +
                fonts.width64(sz().settingsValue.style(), v.c_str()) >
            to64(canvas_w() - tok::edge))
            v = left + " free";
        out.push_back({Key::CardSpace, "card", v, true});
    }
    if (info.pcm_rate && !info.pcm_format.empty())
        out.push_back({Key::Pcm, "output", std::to_string(info.pcm_rate) + " " + info.pcm_format, true});
#ifdef FD_GL
    if constexpr (board::kGlLoss != board::GlLoss::End)
        if (info.gpu_off)
            out.push_back({Key::Gpu, "gpu", "off", true});
#endif
    if (info.adb_off)
        out.push_back({Key::Adb, "adb", "off", true});
    if (info.kfix_off)
        out.push_back({Key::KernelFix, "kernel fix", "off", true});
    if (info.unit_low)
        out.push_back({Key::UnitStorage, "internal storage", "low", true});
    if (!info.go_back && !info.go_why.empty())
        out.push_back({Key::GoBack, "previous version", info.go_why, true});
    if (info.news)
        out.push_back({Key::WhatsNew, "what's new", ""});
    if (info.sys && (!board::no_image_install(board::kUpdateKind) || board::card_image(board::kUpdateKind) ||
                     board::kPlayerPkg)) {
        std::string v = info.updating ? "" : info.upd_line;
        const char* name = info.updating ? "checking" : "update firmware";
        bool fits = to64(tok::edge) + fonts.width64(sz().dialogItem.style(), name) + to64(tok::gutter) +
                        fonts.width64(sz().settingsValue.style(), v.c_str()) <=
                    to64(canvas_w() - tok::edge);
        out.push_back({Key::Update, fits ? name : v, fits ? v : ""});
    }
    if (info.go_back)
        out.push_back({Key::GoBack, info.go_checking ? "checking" : "previous version", ""});
    if (info.package)
        out.push_back({Key::BuiltIn, "built in player", ""});
    return out;
}

std::vector<SettingsPage::Item> SettingsPage::battery_items(const SettingsInfo& info)
{
    static constexpr const char* kNames[] = {"screen on", "static mv", "saver", "music, screen off", "idle",
                                             "sleep"};
    static_assert(std::size(kNames) == (size_t)kBatteryUses);
    constexpr int64_t kShare = 2 * kUsePercent, kRateLost = (board::kBatteryGauge ? 2 : 5) * kUsePercent,
                      kRateMs = board::kBatteryGauge ? kUseHourMs / 3 : kUseHourMs;
    auto percent = [](int64_t v) { return std::to_string((v + kUsePercent / 2) / kUsePercent) + "%"; };
    auto span = [](int64_t ms) {
        int64_t m = ms / 60000, t = (m * 10 + 30) / 60;
        if (m < 60)
            return std::to_string(m) + " min";
        return t < 100 && t % 10 ? std::to_string(t / 10) + "." + std::to_string(t % 10) + " h"
                                 : std::to_string((m + 30) / 60) + " h";
    };
    auto best = [](const BatteryTally& t) { return *std::max_element(t.lost, std::end(t.lost)); };
    bool last = best(info.used) >= kShare && (!info.used_over || info.used.total_lost() >= kUseKept);
    bool before = last ? info.used_over : best(info.used_before) >= kShare;
    const BatteryTally& t = last ? info.used : info.used_before;
    std::vector<Item> out;
    auto line = [&](const char* s, bool head) { out.push_back({Key::None, s, "", true, true, head}); };
    auto fact = [&](const char* s, std::string v) {
        out.push_back({Key::BatteryUsed, s, std::move(v), true, false, false, true});
    };
    auto list = [&](const char* head, const int64_t (&by)[kBatteryUses], auto value) {
        std::vector<int> order;
        for (int i = 0; i < kBatteryUses; i++)
            if (by[i] > 0)
                order.push_back(i);
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return by[a] > by[b]; });
        if (!order.empty())
            line(head, true);
        for (int i : order)
            fact(kNames[i], value(i));
    };
    if (best(t) < kShare) {
        line("not enough use yet", false);
        return out;
    }
    int64_t all = t.total_ms(), lost = t.total_lost();
    if (!before && info.used_level > 0 && all >= kUseHourMs && lost >= 5 * kUsePercent) {
        int64_t left = info.used_level * kUsePercent * all / lost;
        fact("time left", left < kUseHourMs ? "under 1 h"
                                            : "about " + std::to_string((left + kUseHourMs / 2) / kUseHourMs) + " h");
    }
    int64_t share[kBatteryUses], rate[kBatteryUses];
    for (int i = 0; i < kBatteryUses; i++) {
        share[i] = t.lost[i] >= kShare ? t.lost[i] : 0;
        rate[i] = t.lost[i] >= kRateLost && t.ms[i] >= kRateMs ? t.lost[i] * kUseHourMs / t.ms[i] : 0;
    }
    list(before ? "before the last charge" : "since the last charge", share,
         [&](int i) { return percent(t.lost[i]) + " " + span(t.ms[i]); });
    list("battery use per hour", rate, [&](int i) { return rate[i] < kUsePercent ? "under 1%" : percent(rate[i]); });
    if (std::max(t.bt_ms, t.wifi_ms) >= 60000)
        line("time on", true);
    if (t.bt_ms >= 60000)
        fact("bluetooth", span(t.bt_ms));
    if (t.wifi_ms >= 60000)
        fact("wi-fi", span(t.wifi_ms));
    return out;
}

std::vector<SettingsPage::Item> SettingsPage::group(Key opener) const
{
    std::vector<Item> out;
    switch (opener) {
    case Key::Folders:
        out.push_back({Key::Folder, info_.card_out ? info_.root + " (no card)" : info_.root, "", true, true});
        out.push_back({Key::None, "folders starting with . are left out", "", true, true});
        break;
    case Key::About:
        out = about_items(info_, fonts_);
        break;
    case Key::Battery:
        out = battery_items(info_);
        break;
    case Key::NothingPlaying:
        out.push_back({Key::NothingPicture, "picture",
                       prefs_.nothing_picture.empty() ? std::string("none") : prefs_.nothing_picture});
        out.push_back({Key::NothingText, "text", prefs_.nothing_text});
        out.push_back({Key::NothingSubtext, "subtext", prefs_.nothing_subtext});
        break;
    case Key::DateTime:
        out.push_back({Key::SelectDate, "select date", clock_value(Key::SelectDate)});
        out.push_back({Key::SelectTime, "select time", clock_value(Key::SelectTime)});
        out.insert(info_.zone_first ? out.begin() : out.end(), {Key::Zone, "time zone", clock_value(Key::Zone)});
        break;
    case Key::Keyboard:
        out.push_back({Key::KanaKeys, "kana keys", prefs_.kana_keys ? "on" : "off"});
        if (kAccentKeys)
            out.push_back({Key::AccentKeys, "accent keys", prefs_.accent_keys ? "on" : "off"});
        break;
    case Key::Hold:
        out.push_back({Key::None, sub_of(opener), "", true, true});
        for (size_t i = 0; i < std::size(kHoldClasses); i++)
            out.push_back({(Key)((int)Key::HoldScreen + (int)i), kHoldClasses[i].title,
                           prefs_.hold_set & kHoldClasses[i].bits ? "on" : "off"});
        break;
    default:
        if (led_state_key(opener)) {
            LedSlot s = led_slot_of(opener);
            int8_t pick = prefs_.led_map[(size_t)s];
            out.push_back({opener, "color", led_pick_word(s, pick)});
            if (led_dims(s, pick))
                out.push_back({led_level_key_of(s), "brightness", led_word(prefs_.led_levels[(size_t)s])});
        }
        break;
    }
    return out;
}

SettingsPage::Act SettingsPage::activate(int64_t now)
{
    if (!focusable(focus_))
        return Act::None;
    const SRow& r = rows_[(size_t)focus_];
    bool step = false;
    Act a = act_of(r, step);
    if (step)
        begin_edit(now);
    if (a == Act::Service)
        service_ = r.svc;
    if (a == Act::Scrob)
        scrob_ = r.key == Key::LastFm ? kScrobRowLastFm : kScrobRowListenBrainz;
    return a;
}

SettingsPage::Act SettingsPage::press_key(Key k, const std::string& svc, int64_t now)
{
    if (!focus_on(k, now, svc))
        return Act::None;
    return act_on(focus_, now);
}

SettingsPage::Act SettingsPage::act_of(const SRow& r, bool& step) const
{
    if (editable(r)) {
        RowKind k = row_kind(r.key);
        if (k != RowKind::Step)
            return Act::ValueSheet;
        step = true;
        return Act::None;
    }
    if (r.key == Key::Folders || r.key == Key::About || r.key == Key::DateTime || r.key == Key::Hold ||
        r.key == Key::Keyboard || r.key == Key::NothingPlaying || r.key == Key::Battery)
        return Act::RowSheet;
    if (r.key == Key::Eq)
        return Act::Eq;
    if (r.key == Key::EarEq)
        return Act::EarEq;
    if (r.key == Key::Rescan)
        return Act::Rescan;
    if (r.key == Key::ClearHistory)
        return Act::ClearHistory;
    if (r.key == Key::Stats)
        return Act::Stats;
    if (r.key == Key::UsbStorage)
        return Act::UsbStorage;
    if (r.key == Key::PowerSuspend)
        return Act::PowerSuspend;
    if (r.key == Key::PowerRecovery)
        return Act::PowerRecovery;
    if (r.key == Key::ExportSettings)
        return Act::ExportSettings;
    if (r.key == Key::ImportSettings)
        return Act::ImportSettings;
    if (r.key == Key::CopyLogs)
        return info_.logs_busy ? Act::None : Act::CopyLogs;
    if (r.key == Key::Format)
        return Act::Format;
#ifdef FD_BOARD_A105
    if (r.key == Key::RestoreAndroid)
        return Act::RestoreAndroid;
    if (r.key == Key::PowerReboot)
        return Act::PowerReboot;
#endif
    if (r.key == Key::CheckCard)
        return info_.card_checking ? Act::None : Act::CheckCard;
    if (r.key == Key::EjectCard)
        return info_.card_ejecting ? Act::None : Act::EjectCard;
    if (r.key == Key::CompanionPair)
        return Act::CompanionPair;
    if (r.key == Key::KeyboardTest)
        return Act::KeyboardTest;
    if (r.key == Key::Wifi)
        return Act::Wifi;
    if (r.key == Key::Led)
        return Act::Led;
    if (r.key == Key::Wb)
        return Act::Wb;
    if (r.key == Key::WebUi)
        return Act::WebUi;
    if (r.key == Key::DeviceSync)
        return Act::DeviceSync;
    if (r.key == Key::Service)
        return Act::Service;
    if (r.key == Key::LastFm || r.key == Key::ListenBrainz)
        return Act::Scrob;
    return Act::None;
}

void SettingsPage::key_down(int64_t now)
{
    if (editing_ || !focusable(focus_))
        return;
    lit_.down(focus_, now);
    glow_.down(focus_, now);
    key_glow_ = true;
    press_dirty_ = true;
}

void SettingsPage::key_up()
{
    key_glow_ = false;
    lit_.up();
    press_dirty_ = glow_.off() || press_dirty_;
}

void SettingsPage::cancel_touch()
{
    down_ = drag_ = touch_header_ = false;
    down_row_ = -1;
    edge_.drop();
    lit_.up();
    press_dirty_ = glow_.off() || press_dirty_;
    press_dirty_ = back_glow_.off() || press_dirty_;
    key_glow_ = false;
    scroll_.end_drag();
}

SettingsPage::Act SettingsPage::event(const Event& e, int64_t now)
{
    if (motion_.lands(e, now))
        land(motion_.kept());
    if (motion_.active(now)) {
        cancel_touch();
        return Act::None;
    }
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw: {
        move(e.kind == Ev::KnobCw ? 1 : -1, now);
        return Act::None;
    }
    case Ev::KnobSelect:
        return act_on(focus_, now);
    case Ev::TouchDown: {
        bool caught = scroll_.grab(e.ms);
        down_ = true;
        drag_ = false;
        down_x_ = e.x;
        down_y_ = e.y;
        vel_.clear();
        vel_.add(e.ms, e.y);
        edge_.press(e.x, e.y, editing_ ? ThumbMap{} : edge_map(), scroll_.pos(), fade_.at(now) > 0);
        start_.press(e.x, e.y, e.ms, caught && e.y >= tok::page_contentTop && !editing_ && !edge_.near());
        touch_header_ = chrome_.header_hit(e.x, e.y);
        down_row_ = e.y >= tok::page_contentTop && !caught && !edge_.on_thumb()
                        ? row_at((pos64)(e.y - tok::page_contentTop) + scroll_.pos())
                        : -1;
        lit_.up();
        press_dirty_ = glow_.off() || press_dirty_;
        was_focus_ = -1;
        if (!editing_ && focusable(down_row_)) {
            int was = focus_;
            set_focus(down_row_, now, true);
            was_focus_ = was;
            lit_.down(down_row_, alpha_in_.end());
            glow_.down(down_row_, now);
        }
        return Act::None;
    }
    case Ev::TouchMove: {
        if (!down_)
            return Act::None;
        vel_.add(e.ms, e.y);
        if (drag_ && edge_.on() && !edge_.follow(scroll_, edge_map(), e.x)) {
            down_ = drag_ = false;
            edge_.drop();
            scroll_.end_drag();
            return Act::None;
        }
        DragStart::Step step = start_.move(e.x, e.y, e.ms, drag_);
        if (step == DragStart::Step::Wait)
            return Act::None;
        if (step != DragStart::Step::Follow) {
            lit_.up();
            press_dirty_ = glow_.off() || press_dirty_;
            if (editing_ || step == DragStart::Step::Aside) {
                down_ = drag_ = false;
                scroll_.end_drag();
                return Act::None;
            }
            drag_ = true;
            was_focus_ = -1;
            if (step == DragStart::Step::Start) {
                if (!edge_.begin(scroll_, edge_map(), e.x, e.y, e.ms))
                    scroll_.begin(e.y, e.ms);
                return Act::None;
            }
            scroll_.begin(start_.y(), start_.ms());
        }
        scroll_.drag(e.y, e.ms);
        clamp_focus_to_view(now);
        return Act::None;
    }
    case Ev::TouchUp: {
        if (!down_)
            return Act::None;
        down_ = false;
        bool lost = edge_.lost(scroll_);
        edge_.drop();
        lit_.up();
        if (touch_tap(down_x_, down_y_, e.x, e.y))
            glow_.idle_up(now);
        else
            press_dirty_ = glow_.off() || press_dirty_;
        vel_.add(e.ms, e.y);
        if (drag_) {
            drag_ = false;
            if (lost || start_.stops())
                scroll_.end_drag();
            else
                scroll_.release(now, vel_);
            return Act::None;
        }
        scroll_.end_drag();
        if (!touch_tap(down_x_, down_y_, e.x, e.y))
            return Act::None;
        was_focus_ = -1;
        int pv = chrome_.pivot_hit(down_x_, down_y_);
        if (pv >= 0)
            pv = pivot_at(pv);
        if (touch_header_ && pv < 0 && !editing_)
            return Act::Back;
        if (touch_header_ || pv >= 0) {
            bool live = editing_;
            end_edit(true, now);
            if (pv == pivot_ && !live)
                to_top(now);
            else if (pv >= 0)
                switch_pivot(pv, now, 1);
            return live ? Act::Changed : Act::None;
        }
        if (!focusable(down_row_))
            return Act::None;
        ensure_visible(now);
        return act_on(down_row_, now);
    }
    default:
        return Act::None;
    }
}

bool SettingsPage::step(int64_t now)
{
    bool fl = scroll_.flinging() || scroll_.following();
    bool moved = scroll_.step(now);
    if (fl)
        clamp_focus_to_view(now);
    return moved;
}

bool SettingsPage::animating(int64_t now) const
{
    if (dirty_ || press_dirty_ || retry_ || scroll_.moving() || drag_ || motion_.active(now) || chrome_.moving(now) ||
        glow_.moving(now) || back_glow_.moving(now))
        return true;
    if (!alpha_in_.done(now) || !alpha_out_.done(now))
        return true;
    return false;
}

bool SettingsPage::idle(int64_t now) const { return !scroll_.moving() && !down_ && !animating(now); }

bool SettingsPage::in_motion(int64_t now) const
{
    return scroll_.moving() || drag_ || motion_.active(now) || chrome_.moving(now) || glow_.moving(now) ||
           back_glow_.moving(now) || !alpha_in_.done(now) || !alpha_out_.done(now);
}

bool SettingsPage::still(int64_t now) const
{
    return !scroll_.moving() && !animating(now) && !glow_.live(now) && !back_glow_.live(now);
}

void SettingsPage::row_parts(int i, int top, SettingsParts& p, const LineBox& box) const
{
    const SRow& r = rows_[(size_t)i];
    int h = r.band, y = top + r.pad;
    int right64 = to64(canvas_w() - tok::hubEdge);
    int clip_x = right64 >> 6;
    p = SettingsParts{};
    int row_h = px64((pos64)tops_[(size_t)i] + heights_[(size_t)i]) - px64(tops_[(size_t)i]);
    p.band = Rect{0, top, canvas_px(), top + row_h};
    if (r.swatch) {
        Rect s = settings_swatch_box(y, h);
        p.swatch = s.intersect(p.band);
        clip_x = s.x0 - px(tok::gutter);
    } else if (!r.value.empty()) {
        std::vector<GlowText> vt;
        const std::string& wide = settings_wide_line(fonts_, role::pageRowTitle, r.lines);
        clip_x = settings_value_text(fonts_, role::pageRowTitle, wide, r.value, y, vt, true, h,
                                     edited(r), editable(r), settings_title_form(r.lines), false,
                                     (size_t)(tok::textLines >> kFxBits), &r.value_lines, r.cut);
        p.value = settings_value_box(fonts_, vt, p.band, box);
    }
    if (r.sub)
        p.sub = settings_sub_box(fonts_, r.sub_lines, top, r.sub_y,
                                 Rect{0, top, right64 >> 6, top + px(r.height)}.intersect(p.band), box);
    settings_glow_text(fonts_, role::pageRowTitle, r.lines, y, clip_x, h, to64(tok::hubEdge), p.glow, p.glow_clip);
    p.title = settings_text_box(fonts_, p.glow, p.glow_clip, box);
}

Rect SettingsPage::row_rect(int i, int pad) const
{
    if (!focusable(i))
        return {};
    Rect b = band_rect(i);
    return Rect{b.x0, b.y0 - pad, b.x1, b.y1 + pad};
}

Rect SettingsPage::band_rect(int i) const
{
    if (i < 0 || i >= (int)rows_.size())
        return {};
    int top = row_px(i), h = px64((pos64)tops_[(size_t)i] + heights_[(size_t)i]) - px64(tops_[(size_t)i]);
    return Rect{0, top, canvas_px(), top + h};
}

void SettingsPage::whole_due() { dirty_ = under_dirty_ = true; }

void SettingsPage::row_due(Rect r)
{
    held_add(rows_due_, r);
    if (!under_dirty_)
        held_add(under_due_, r);
}

void SettingsPage::under_done()
{
    under_dirty_ = false;
    under_due_.clear();
}

Rect SettingsPage::content_dirt() const { return dirt_of(dirty_, rows_due_); }

Rect SettingsPage::under_dirt() const { return dirt_of(under_dirty_, under_due_); }

Rect SettingsPage::dirt_of(bool all, const HeldRows& due) const
{
    if (all)
        return kScreen;
    Rect body = content_rect(), r = retry_ ? body : Rect{};
    for (Rect q : due)
        if (!(q = q.intersect(body)).empty())
            r = r.empty() ? q : r.unite(q);
    return r;
}

SettingsPage::Act SettingsPage::act_on(int row, int64_t now)
{
    bool was = editing_;
    scope_ = true;
    Act a = activate(now);
    scope_ = false;
    if (a != Act::None || editing_ != was)
        row_due(band_rect(row));
    return a;
}

uint64_t SettingsPage::row_stamp(int i) const
{
    const SRow& r = rows_[(size_t)i];
    return stamp_mix({hash64(r.title), hash64(r.value), r.sub ? hash64(r.sub) : 0, (uint64_t)r.sub_lines.size(),
                      (uint64_t)r.swatch,
                      (uint64_t)edited(r), (uint64_t)layouts_});
}

uint64_t SettingsPage::lift_stamp(int i) const
{
    return stamp_mix({stamps_[(size_t)i], (uint64_t)edited(rows_[(size_t)i])});
}

void SettingsPage::touch_rows(HeldRows& out, int64_t now) const
{
    int pad = std::max(glow_.reach(), back_glow_.reach());
    for (int r : {focus_, focus_fading(now) ? prev_focus_ : -1, down_ ? down_row_ : -1, glow_.key(), back_glow_.key(),
                  lit_.on(lit_.row, now) ? lit_.row : -1})
        held_add(out, row_rect(r, pad));
}

void SettingsPage::rows_rest(int64_t now)
{
    press_dirty_ = false;
    if (glow_.key() >= 0 && !lit_.on(glow_.key(), now) && !glow_.live(now))
        glow_.clear();
    if (back_glow_.key() >= 0 && !back_glow_.live(now))
        back_glow_.clear();
    glow_.mark_end(now);
    back_glow_.mark_end(now);
    rows_drawn_.clear();
    touch_rows(rows_drawn_, now);
}

void SettingsPage::press_rows(int64_t now, HeldRows& out) const
{
    HeldRows drawn;
    touch_rows(drawn, now);
    held_owe(rows_drawn_, drawn, content_rect(), out);
}

bool SettingsPage::draw_row(Canvas& c, int i, int top, int64_t now)
{
    if (i == hide_whole)
        return true;
    const SRow& r = rows_[(size_t)i];
    int h = r.band, y = top + r.pad;
    fx mix = focus_mix(i, now);
    bool lit = rest_ ? i == step_row_ && step_lit_ : lift_ ? lit_.up_on(i, now) : lit_.on(i, now);
    fx ta = lit ? tok::alpha_full : fx_lerp(tok::type_settingsItem_alphaDim, tok::type_settingsItem_alpha, mix);
    fx va = fx_lerp(tok::settingsValueDim, tok::settingsValueFocused, mix);
    int right64 = to64(canvas_w() - tok::hubEdge);
    int clip_x = right64 >> 6;
    bool ok = true;
    if (r.swatch) {
        Rect s = settings_swatch_box(y, h);
        PageInk ink(c, InkRole::Plane, kPgTrail, y);
        c.blend(s, accent(ui_scheme()), alpha256(fx_div(va, tok::settingsValueFocused)));
        clip_x = s.x0 - px(tok::gutter);
    } else {
        const std::string& v = r.value;
        if (!v.empty()) {
            bool edit = edited(r);
            fx a = edit ? kOne : va;
            const std::string& wide = settings_wide_line(fonts_, role::pageRowTitle, r.lines);
            ok = draw_settings_value(c, fonts_, role::pageRowTitle, wide, v, y, edit ? accent(ui_scheme()) : kWhite,
                                     alpha256(a), clip_x, true, h, edit, editable(r), settings_title_form(r.lines), false,
                                     (size_t)(tok::textLines >> kFxBits), &r.value_lines, r.cut) &&
                 ok;
        }
    }
    if (r.sub)
        ok = draw_settings_sub(c, fonts_, r.sub_lines, top, r.sub_y, Rect{0, top, right64 >> 6, top + px(r.height)},
                               alpha256(sub_alpha(i, now))) &&
             ok;
    bool bare = rest_ || lift_;
    if (!bare && glow_.key() == i && !lit && !glow_.live(now))
        glow_.clear();
    if (!bare && back_glow_.key() == i && !back_glow_.live(now))
        back_glow_.clear();
    PressGlow* glow = bare ? nullptr : glow_.key() == i ? &glow_ : back_glow_.key() == i ? &back_glow_ : nullptr;
    return (i == hide_row ||
            draw_settings_title(c, fonts_, role::pageRowTitle, r.lines, y, alpha256(ta), clip_x, h, glow, now)) &&
           ok;
}

bool SettingsPage::row_word(int i, std::string& text, TextStyle& st, fx& x, fx& base, fx& look) const
{
    if (i < 0 || i >= (int)rows_.size() || editing_)
        return false;
    const SRow& r = rows_[(size_t)i];
    pos64 y = (pos64)tops_[(size_t)i] - scroll_.pos();
    bool under = settings_under(r.lines);
    if ((r.lines.size() != 1 && !under) || r.swatch || y < 0 || y + heights_[(size_t)i] > view())
        return false;
    st = role::pageRowTitle.style();
    int top = row_px(i) + r.pad, h = r.band < 0 ? px(sz().settingsPitch) : r.band;
    int x64 = to64(tok::hubEdge), at = 0, pitch = 0;
    int right64 = to64(canvas_w() - tok::hubEdge), clip_x = right64 >> 6;
    if (!r.value.empty() && !under) {
        TextStyle vs = sz().settingsValue.style();
        int left64 = right64;
        for (const std::string& l : r.value_lines)
            left64 = std::min(left64, std::max(to64(tok::hubEdge), right64 - fonts_.width64(vs, l.c_str())));
        clip_x = (left64 >> 6) - px(tok::gutter);
    }
    if (x64 + fonts_.width64(st, r.lines[0].c_str()) > clip_x * 64)
        return false;
    text = r.lines[0];
    x = (fx)((int64_t)x64 * 1024);
    settings_title_at(fonts_, role::pageRowTitle, r.lines.size(), top, clip_x, h, at, pitch);
    base = fx_int(at);
    look = tok::type_settingsItem_alpha;
    return true;
}

int SettingsPage::bands(int* y, int max) const
{
    int n = 0;
    pos64 off = scroll_.pos();
    y[n++] = px(tok::page_contentTop);
    for (size_t i = 0; i < tops_.size() && n < max; i++) {
        pos64 t = (pos64)tops_[i] - off;
        if (t <= 0 || t >= view())
            continue;
        int p = row_px((int)i);
        if (p > y[n - 1])
            y[n++] = p;
    }
    y[n] = std::max(px(content_bottom()), y[n - 1] + 1);
    return n;
}

int SettingsPage::touch_row(fx y) const
{
    if (y < tok::page_contentTop || y >= content_bottom())
        return -1;
    return row_at((pos64)(y - tok::page_contentTop) + scroll_.pos());
}

void SettingsPage::draw_content(Canvas& c, int64_t now)
{
    page_ground(c, content_rect(), ui_scheme());
    if (rows_.empty())
        return;
    pos64 off = paint_ ? paint_lo_ : scroll_.pos(), end = paint_ ? paint_hi_ - off : view();
    for (int i = 0; i < (int)rows_.size(); i++) {
        pos64 y = (pos64)tops_[(size_t)i] - off;
        if (y + heights_[(size_t)i] <= 0 || y >= end)
            continue;
        if (!draw_row(c, i, row_px(i), now))
            retry_ = true;
    }
}

Thumb SettingsPage::thumb(int64_t now)
{
    Thumb t = thumb_of(scroll_, tok::page_contentTop, content_bottom());
    fade_.track(t, scroll_.moving() || drag_, now);
    return motion_.thumb(from_thumb_, t.faded(fade_.at(now)), now);
}

void SettingsPage::pivot_band(int64_t now)
{
    Rect area = content_rect();
    Rect band = motion_.in_band(area, now, pane_stamp());
    if (!band.empty()) {
        Canvas sc(motion_.in());
        sc.set_clip(band);
        bool keep = retry_;
        retry_ = false;
        uint32_t owed = fonts_.owed_epoch();
        fonts_.begin_frame(-1);
        draw_content(sc, now);
        fonts_.begin_frame(kGlyphCap);
        in_tops_ = tops_;
        in_heights_ = heights_;
        motion_.band_done(band, area, !retry_ && fonts_.owed_epoch() == owed);
        retry_ = keep || retry_;
    }
}

void SettingsPage::draw_motion(Canvas& c, int64_t now)
{
    pivot_band(now);
    Rect area = content_rect();
    Rect keep = c.clip();
    c.set_clip(area.intersect(keep));
    page_ground(c, area, ui_scheme());
    Rect rs[PivotMotion::kRows];
    int n = pivot_rows(now, rs, PivotMotion::kRows);
    motion_.compose(c, area, rs, n, now, pivot_ground());
    c.set_clip(keep);
}

int SettingsPage::pivot_rows(int64_t now, Rect* out, int cap) const
{
    int k = 0;
    auto put = [&](Rect r) {
        if (k < cap)
            out[k++] = r;
    };
    bool in = motion_.entering(now);
    pos64 off = in ? scroll_.pos() : from_off_;
    const std::vector<fx>& tops = in ? in_tops_ : from_tops_;
    const std::vector<fx>& heights = in ? in_heights_ : from_heights_;
    int n = (int)tops.size(), first = 0, last = n - 1;
    while (first < n && (pos64)tops[(size_t)first] + heights[(size_t)first] <= off)
        first++;
    while (last > first && (pos64)tops[(size_t)last] >= off + view())
        last--;
    if (first < n)
        motion_.rows(content_rect(), tok::page_contentTop, tops, heights, off, first, last, put);
    return k;
}

Thumb SettingsPage::pivot_tick(int64_t now)
{
    retry_ = false;
    pivot_band(now);
    thumb_ = thumb(now);
    drawn_off_ = scroll_.pos();
    drawn_at_ = now;
    dirty_ = (!motion_.take_serve() && dirty_) || retry_;
    return thumb_;
}

void SettingsPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus)
{
    (void)hide_focus;
    bool was = retry_;
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    bool moving = motion_.active(now) || chrome_.repaints(now);
    c.set_clip(content_rect());
    if (motion_.active(now) && !rest_)
        draw_motion(c, now);
    else
        draw_content(c, now);
    if (twin_) {
        retry_ = was;
        c.set_clip(kScreen);
        return;
    }
    thumb_ = thumb(now);
    PageInk ink(c, InkRole::Plane, kPgScroll);
    draw_thumb(c, thumb_);
    drawn_off_ = scroll_.pos();
    c.set_clip(kScreen);
    drawn_at_ = now;
    dirty_ = retry_ || moving;
    press_dirty_ = false;
    rows_drawn_.clear();
    touch_rows(rows_drawn_, now);
}

Rect SettingsPage::update(Canvas& c, int64_t now)
{
    if (dirty_ || press_dirty_) {
        rows_due_.clear();
        render(c, now, 0, false);
        return kScreen;
    }
    bool content = animating(now) || animating(drawn_at_) || scroll_.pos() != drawn_off_;
    Thumb t = thumb(now);
    if (!content && t == thumb_ && rows_due_.empty())
        return {};
    retry_ = false;
    Rect area = content ? content_rect() : t != thumb_ ? thumb_column(t, thumb_).intersect(content_rect()) : Rect{};
    for (const Rect& q : rows_due_)
        if (Rect r = q.intersect(content_rect()); !r.empty())
            area = area.empty() ? r : area.unite(r);
    rows_due_.clear();
    Rect keep = c.clip();
    c.set_clip(area);
    draw_content(c, now);
    draw_thumb(c, t);
    c.set_clip(keep);
    thumb_ = t;
    drawn_at_ = now;
    drawn_off_ = scroll_.pos();
    return area;
}

}
