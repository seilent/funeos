#pragma once
#include <cstdint>
#include <ctime>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../board/board.h"
#include "../core/gesture.h"
#include "../core/input.h"
#include "../core/scroll.h"
#include "../core/tween.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../sys/battuse.h"
#include "prefs.h"
#include "rows.h"
#include "scrobrow.h"
#include "size.h"

namespace fd {

struct SettingsService {
    std::string id, name, value;
    bool operator==(const SettingsService& o) const { return id == o.id && name == o.name && value == o.value; }
};

constexpr int kSleepEnd = -1;

enum class CardWhy : uint8_t { None, Out, Unfinished, Error };

struct SettingsInfo {
    bool usb_offered = false, charge_file = false, card_out = false, updating = false, sys = false;
    bool jack_detect = board::kJackKind != board::JackKind::None;
    bool jack_reads = board::kJackKind != board::JackKind::None;
    bool formattable = false, kbd_test = false, card_checkable = false, card_checking = false, usb_dac = false;
    bool card_ejectable = false, card_ejecting = false, card_ejected = false, card_foreign = false, card_left = false;
    bool scan_failed = false, scan_room = false;
    int songs = 0, not_read = 0, wifi_saved = -1, history = 0;
    bool stations = false;
    bool scanning = false, usb_failed = false, usb_web = false;
    UsbMode usb_failed_mode = UsbMode::Prompt;
    uint32_t pcm_rate = 0;
    std::string pcm_format, version, binary, root, eq, ear_eq;
    int64_t wall = 0;
    bool zone_known = false, zone_first = false;
    int32_t zone_s = 0;
    std::string zone_place;
    BtRole bt_role = BtRole::Receiver;
    bool headset = false, full_scale = false, led = false, nos = board::kNosFilter >= 0;
    bool no_output = false, output_refused = false, bass_quiet = false;
    bool fx = false, fx_vinyl = false, fx_failed = false, fx_jack = true;
    int sleep_left = 0;
    bool sleep_end = false, end_track = false;
    int64_t card_free = -1, card_total = -1;
    bool sleep = false, card = false, backups = false, charge = false, speed = false, boot_busy = false, streaming = false;
    bool boot_own = false;
    bool fetch_full = false, fetch_area = false, style_faces = false, styled = false;
    bool suspend = false, rescue = false, reboot = false, sleep_lost = false;
    bool usb_debug_held = false, usb_host = false, web = false, sync = false, adb_off = false, kfix_off = false;
    bool scrob_parked = false, package = false, unit_low = false;
    bool news = false, logs = false, go_back = false, go_checking = false;
    std::string go_why, upd_line;
    bool logs_busy = false;
    int logs_s = 0;
    uint32_t held = 0;
    CardWhy card_why = CardWhy::None;
    int battery = -1, used_level = -1;
    bool used_over = false;
    BatteryTally used, used_before;
    std::string firmware;
    std::vector<SettingsService> services;
    ScrobRowView scrob[kScrobRowSvcs];
#ifdef FD_BOARD_A105
    bool restorable = false;
#endif
#ifdef FD_GL
    bool gpu_off = false;
#endif

    bool operator==(const SettingsInfo& o) const
    {
        return usb_offered == o.usb_offered && charge_file == o.charge_file && card_out == o.card_out &&
               jack_detect == o.jack_detect && jack_reads == o.jack_reads && updating == o.updating && sys == o.sys &&
               formattable == o.formattable &&
               card_checkable == o.card_checkable && card_checking == o.card_checking && usb_dac == o.usb_dac &&
               card_ejectable == o.card_ejectable && card_ejecting == o.card_ejecting &&
               card_ejected == o.card_ejected && card_foreign == o.card_foreign && card_left == o.card_left &&
               kbd_test == o.kbd_test && upd_line == o.upd_line && songs == o.songs &&
               not_read == o.not_read && wifi_saved == o.wifi_saved &&
               history == o.history && stations == o.stations && scanning == o.scanning &&
               usb_failed == o.usb_failed && usb_web == o.usb_web &&
               usb_failed_mode == o.usb_failed_mode &&
               scan_failed == o.scan_failed && scan_room == o.scan_room &&
               pcm_rate == o.pcm_rate && pcm_format == o.pcm_format &&
               version == o.version && binary == o.binary && root == o.root && eq == o.eq && ear_eq == o.ear_eq && wall / 60 == o.wall / 60 &&
               zone_known == o.zone_known && zone_first == o.zone_first && zone_s == o.zone_s &&
               zone_place == o.zone_place &&
               bt_role == o.bt_role && headset == o.headset &&
               nos == o.nos && bass_quiet == o.bass_quiet && fx == o.fx && fx_vinyl == o.fx_vinyl && fx_failed == o.fx_failed && fx_jack == o.fx_jack &&
               full_scale == o.full_scale && led == o.led && sleep_left == o.sleep_left && sleep_end == o.sleep_end &&
               no_output == o.no_output && output_refused == o.output_refused && end_track == o.end_track && sleep == o.sleep && suspend == o.suspend &&
               rescue == o.rescue && reboot == o.reboot && sleep_lost == o.sleep_lost &&
               card == o.card && backups == o.backups && charge == o.charge && speed == o.speed &&
               boot_busy == o.boot_busy && boot_own == o.boot_own &&
               card_free == o.card_free && card_total == o.card_total &&
               streaming == o.streaming && style_faces == o.style_faces && styled == o.styled &&
               fetch_full == o.fetch_full && fetch_area == o.fetch_area && usb_debug_held == o.usb_debug_held &&
               usb_host == o.usb_host && web == o.web && sync == o.sync && adb_off == o.adb_off && kfix_off == o.kfix_off &&
               scrob_parked == o.scrob_parked && package == o.package && unit_low == o.unit_low && news == o.news &&
               logs == o.logs && logs_busy == o.logs_busy && logs_s == o.logs_s && held == o.held &&
               firmware == o.firmware && card_why == o.card_why && battery == o.battery && used == o.used &&
               used_before == o.used_before && used_level == o.used_level && used_over == o.used_over &&
               services == o.services && scrob[0] == o.scrob[0] && scrob[1] == o.scrob[1] &&
               go_back == o.go_back && go_checking == o.go_checking && go_why == o.go_why
#ifdef FD_BOARD_A105
               && restorable == o.restorable
#endif
#ifdef FD_GL
               && gpu_off == o.gpu_off
#endif
            ;
    }
    bool operator!=(const SettingsInfo& o) const { return !(*this == o); }
};

std::string card_size_word(uint64_t mib);
std::string zone_word(int32_t zone_s);
Rect settings_swatch_box(int y, int h);

std::string balance_text(int b);

class SettingsPage {
public:
    static constexpr bool kRestFrame = true;
    enum class Act {
        None, Back, Changed, Rescan, UsbStorage, UsbMode, Update, Eq, EarEq, Codec, Sleep, Format, CompanionPair,
        KeyboardTest, Wifi, Led, ValueSheet, FullScale, RowSheet, CheckCard, ExportSettings, ImportSettings,
        BootPicture, Service, ThroughPick, Jack, UsbDebug, UsbHost, WebUi, PowerSuspend, PowerRecovery, Wb, CopyLogs, EjectCard,
        ClearHistory, Stats, Scrob,
        DeviceSync,
#ifdef FD_BOARD_A105
        RestoreAndroid, PowerReboot,
#endif
    };
    enum class Key : uint8_t {
        None,
        VolumeStep,
        BtCodec,
        BtAudio,
        BtHybrid,
        SampleRate,
        Replaygain,
        Normalization,
        Crossfade,
        Eq,
        Folders,
        Folder,
        Rescan,
        Background,
        Accent,
        Scale,
        Saver,
        ScreenOff,
        Idle,
        UsbMode,
        UsbStorage,
        DateTime,
        SelectDate,
        SelectTime,
        Zone,
        About,
        Version,
        Credit,
        Binary,
        Pcm,
        Update,
        Sleep,
        LockKnob,
        PowerMenu,
        PowerSuspend,
        PowerRecovery,
        OffKeys,
        BootLogo,
        Remote,
        MaxVolume,
        PowerOnVolume,
        Balance,
        Filter,
        Gain,
        ScreenLock,
        SaverLyricsScene,
        SaverBlur,
        SaverFps,
        NpWhenIdle,
        NpButtons,
        NpHide,
        LyricsStyle,
        NoSynced,
        MvStyle,
        ClockFormat,
        BatteryPercent,
        StatusVolume,
        Quickplay,
        ArtistPhoto,
        PlayThrough,
        Resume,
        Format,
        Companion,
        CompanionPair,
        KeyboardTest,
        Wifi,
        Streaming,
        WhenIdle,
        SleepPause,
        Crossfeed,
        Brightness,
        Led,
        DsdOutput,
        Width,
        CheckCard,
        UsbFeedback,
        UsbOutput,
        OutputPriority,
        Scrobble,
        ExportSettings,
        ImportSettings,
        ChargeLimit,
        Tube,
        Bass,
        Dsee,
        DcPhase,
        Vinyl,
        NavBar,
        NavOrder,
        NavButton,
        Gestures,
        KanaKeys,
        EarEq,
        Service,
        ChargeSpeed,
        Hold,
        SwapKeys,
        FourthKey,
        AccentOff,
        UsbDebug,
        LedLevel,
        LedIdle,
        LedUpTo48k,
        LedUpTo192k,
        LedHigher,
        LedDsd,
        LedSbc,
        LedAac,
        LedLdac,
        LedPhone,
        LedUsb,
        LedCharging,
        LedIdleLevel,
        LedUpTo48kLevel,
        LedUpTo192kLevel,
        LedHigherLevel,
        LedDsdLevel,
        LedSbcLevel,
        LedAacLevel,
        LedLdacLevel,
        LedPhoneLevel,
        LedUsbLevel,
        LedChargingLevel,
        WebUi,
        WebAddress,
        WebPair,
        WebAccount,
        WebBrowsers,
        WebConnected,
        WebChanges,
        WebTrash,
        DeviceSync,
        SyncNow,
        SyncDiffer,
        SyncAdd,
        SyncPlayers,
        SyncMode,
        SyncRemoves,
        SyncCard,
        SyncWhat,
        SyncBack,
        SyncDate,
        SyncLeave,
        SetupStart,
        SetupSkip,
        SetupNext,
        SetupDone,
        CardSpace,
        ClearHistory,
#ifdef FD_BOARD_A105
        RestoreAndroid,
        PowerReboot,
#endif
#ifdef FD_GL
        Gpu,
#endif
        Adb,
        KernelFix,
        Artists,
        Firmware,
        UnitStorage,
        BuiltIn,
        GoBack,
        WhatsNew,
        MinorUpdates,
        Wb,
        JackOutput,
        SleepLost,
        CopyLogs,
        OnlineLyrics,
        OnlinePhotos,
        UiStyle,
        ColorScheme,
        DynamicColor,
        NothingPlaying,
        NothingPicture,
        NothingText,
        NothingSubtext,
        Books,
        Playlists,
        History,
        Radio,
        Apps,
        CardState,
        JackDetect,
        UsbHost,
        EjectCard,
        LastFm,
        ListenBrainz,
        HoldScreen,
        HoldVolume,
        HoldPlay,
        HoldSkip,
        HoldPower,
        HoldAirplane,
        HoldLowPower,
        Keyboard,
        AccentKeys,
        Battery,
        BatteryUsed,
        Stats,
        StatsSpan,
        StatsTop,
        StatsTime,
        StatsPlays,
        ListenStats,
        ClearStats,
        StatsRow,
        StatsRowLast = StatsRow + 9,
        Count
    };
    enum class Pivot : uint8_t {
        General,
        Output,
        Effects,
        Library,
        Display,
        Style,
        Screens,
        Power,
        Connect,
        System,
        Count
    };
    enum class RowKind : uint8_t { None, Live, Draft, Step };
    struct Values {
        std::vector<std::string> words;
        int focus = 0, mark = -1;
        bool wrap = true;
    };
    struct Item {
        Key key = Key::None;
        std::string title, value;
        bool line = false, mixed = false, head = false, fact = false;
        bool operator==(const Item& o) const
        {
            return key == o.key && title == o.title && value == o.value && line == o.line && mixed == o.mixed &&
                   head == o.head && fact == o.fact;
        }
    };
    struct Shown {
        Pivot pivot = Pivot::Output;
        Key key = Key::None;
        std::string title, value;
        bool read_only = false;
        std::string svc;
        bool acts = false, named = false;
    };

    explicit SettingsPage(Fonts& f) : fonts_(f) {}
    void start();
    void open(const Prefs& p, const SettingsInfo& info, int64_t now);
    bool fit_ahead(const Prefs& p, const std::function<SettingsInfo()>& info, const std::function<bool()>& room);
    void set_info(const SettingsInfo& info, int64_t now);
    const SettingsInfo& info() const { return info_; }
    void set_prefs(const Prefs& p, int64_t now);
    void rebase(const Prefs& p, const Overlay& keys);
    void set_scratch(Surface s, Surface leave = {})
    {
        scratch_ = s;
        motion_.set_panes(s, leave);
    }
    void pivot_prepare(int64_t now);
    void keep_leave(int64_t now);
    void pivot_drop() { land(); }
    void unpress_focus(int64_t now);
    void drop_unpress() { was_focus_ = -1; }
    bool focus_fading(int64_t now) const { return !alpha_in_.done(now) || !alpha_out_.done(now); }
    uint64_t pane_stamp() const;
    uint64_t pane_version() const { return pane_stamp(); }
    bool pane_live(int64_t now) const
    {
        (void)now;
        return false;
    }
    int pivot_rows(int64_t now, Rect* out, int cap) const;
    Thumb pivot_tick(int64_t now);
    PaneGround pivot_ground() const { return PaneGround::page(ui_scheme()); }
    void set_twin(bool on) { twin_ = on; }
    void set_rest(bool on) { rest_ = on; }
    void set_lift(bool on) { lift_ = on; }
    int rest_row() const { return rest_row_; }
    void set_rest_row(int row) { rest_row_ = row; }
    void set_rest_fade(int64_t at) { rest_fade_ = at; }
    void set_rest_step(int row, bool up, bool lit)
    {
        step_row_ = row;
        step_up_ = up;
        step_lit_ = lit;
    }
    void set_paint(int view, pos64 lo, pos64 hi)
    {
        paint_ = true;
        paint_view_ = view;
        paint_lo_ = lo;
        paint_hi_ = hi;
    }
    void end_paint() { paint_ = false; }
    void list_paint(Canvas& c, int64_t now) { draw_content(c, now); }
    Rect list_clip() const { return content_rect(); }
    bool dragging() const { return drag_; }
    bool edge_dragging() const { return edge_.on(); }
    bool edge_near() const { return down_ && edge_.near(); }
    PivotMotion& pivot_motion() { return motion_; }
    Rect pane_area() const { return content_rect(); }
    int pivot() const { return pivot_; }
    static int pivot_named(const std::string& name);
    static bool fx_key(Key k) { return k == Key::Dsee || k == Key::DcPhase || k == Key::Vinyl; }
    static const char* pivot_name(int p);
    static bool pivot_shown(int p);
    static uint32_t held_bit(Key k);
    void switch_pivot(int p, int64_t now, int dir = 0);
    void to_top(int64_t now);
    void land(bool kept = false);
    const Prefs& prefs() const { return prefs_; }
    Prefs merge(const Prefs& to);
    const Prefs& original() const { return original_; }
    UsbMode usb_draft() const { return usb_draft_; }
    bool debug_draft() const { return debug_draft_; }
    bool host_draft() const { return host_draft_; }
    BtCodec codec_draft() const { return codec_draft_; }
    OutputGain gain_draft() const { return gain_draft_; }
    int sleep_draft() const { return sleep_draft_; }
    void confirm(int64_t now);
    void fit_bottom();
    bool cancel(int64_t now);
    bool step_value(int delta, int64_t now);
    bool set_balance(int b, int64_t now);
    RowKind row_kind(Key k) const;
    Values values(Key k) const;
    void set_index(Key k, int i);
    bool begin_pick(int64_t now);
    bool begin_key_pick(Key k, int64_t now);
    bool pick_step(int i, int64_t now);
    Act pick(int i, int64_t now);
    void end_pick(bool revert, int64_t now);
    Key edit_key() const { return edit_key_; }
    std::vector<Item> group(Key opener) const;
    static std::vector<Item> about_items(const SettingsInfo& info, Fonts& fonts);
    static std::vector<Item> battery_items(const SettingsInfo& info);
    static constexpr int32_t kZoneMinS = -12 * 3600, kZoneMaxS = 14 * 3600, kZoneStepS = 15 * 60;
    std::vector<Shown> shown() const;
    std::string clock_value(Key k) const;
    std::vector<Shown> listed(const Prefs& p, const SettingsInfo& info);
    void warm_first(const Prefs& p, const SettingsInfo& info, std::vector<WarmText>& out);
    uint32_t layouts() const { return layouts_; }
    void list_mv(bool on) { mv_listed_ = on; }
    Act event(const Event& e, int64_t now);
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus);
    Rect update(Canvas& c, int64_t now);
    bool step(int64_t now);
    bool animating(int64_t now) const;
    bool stale(int64_t now) const { return animating(now) || animating(drawn_at_); }
    bool press_stale(int64_t now) const
    {
        return press_dirty_ || glow_.moving(now) || back_glow_.moving(now) ||
               lit_.on(lit_.row, now) != lit_.on(lit_.row, drawn_at_);
    }
    bool rest_busy(int64_t now) const
    {
        return scroll_.moving() || drag_ || motion_.active(now);
    }
    bool content_due(int64_t now) const
    {
        (void)now;
        return dirty_ || retry_ || !rows_due_.empty();
    }
    Rect content_dirt() const;
    Rect under_dirt() const;
    void under_done();
    const HeldRows& rows_due() const { return rows_due_; }
    void rows_done() { rows_due_.clear(); }
    bool idle(int64_t now) const;
    bool in_motion(int64_t now) const;
    bool still(int64_t now) const;
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    const Chrome& chrome() const { return chrome_; }
    bool pressed_item() const { return down_ && !drag_ && down_row_ >= 0; }
    int pressed_row() const { return pressed_item() ? down_row_ : -1; }
    uint32_t info_rev() const { return info_rev_; }
    void cancel_touch();
    void key_down(int64_t now);
    void key_up();
    int64_t press_due(int64_t now) const { return glow_.due(now); }
    void invalidate() { whole_due(); }
    bool editing() const { return editing_; }
    int focus_row() const { return focus_; }
    bool focus_moving(int64_t now) const { return focus_fading(now); }
    int focus_col() const { return 0; }
    int prev_row() const { return prev_focus_; }
    PressGlow& glow_at(int k) { return k ? back_glow_ : glow_; }
    bool lit_on(int row, int64_t now) const { return lit_.on(row, now); }
    int lit_row(int64_t now) const { return lit_.on(lit_.row, now) ? lit_.row : -1; }
    fx row_alpha(int row, int64_t now, fx focused, fx other) const
    {
        return fx_lerp(other, focused, focus_mix(row, now));
    }
    Rect row_rect(int i, int pad) const;
    Rect band_rect(int i) const;
    Rect body() const { return content_rect(); }
    uint32_t gen() const { return layouts_; }
    uint64_t row_stamp(int i) const;
    uint64_t shape() const { return shape_; }
    uint64_t lift_stamp(int i) const;
    bool lifts(int i) const;
    void rows_rest(int64_t now);
    void press_rows(int64_t now, HeldRows& out) const;
    Key key_at(int i) const { return i >= 0 && i < (int)rows_.size() ? rows_[(size_t)i].key : Key::None; }
    Key focus_key() const { return focusable(focus_) ? rows_[(size_t)focus_].key : Key::None; }
    bool focus_on(Key k, int64_t now, const std::string& svc = std::string());
    Act press_key(Key k, const std::string& svc, int64_t now);
    bool lift_focus(fx y, int64_t now);
    Scroll& scroll() { return scroll_; }
    int row_count() const { return (int)rows_.size(); }
    int row_of(Key k, const std::string& svc = std::string()) const;
    fx row_top(int i) const { return tops_[(size_t)i]; }
    fx row_height(int i) const { return heights_[(size_t)i]; }
    static const char* sub_of(Key k);
    static LedSlot led_slot_of(Key k) { return (LedSlot)((int)k - (int)Key::LedIdle); }
    static Key led_key_of(LedSlot s) { return (Key)((int)Key::LedIdle + (int)s); }
    static bool led_state_key(Key k) { return k >= Key::LedIdle && k <= Key::LedCharging; }
    static bool led_level_key(Key k) { return k >= Key::LedIdleLevel && k <= Key::LedChargingLevel; }
    static bool hold_key(Key k) { return k >= Key::HoldScreen && k <= Key::HoldLowPower; }
    static LedSlot led_level_slot_of(Key k) { return (LedSlot)((int)k - (int)Key::LedIdleLevel); }
    static Key led_level_key_of(LedSlot s) { return (Key)((int)Key::LedIdleLevel + (int)s); }
    fx sub_alpha(int row, int64_t now) const;
    const std::string& title_of(Key k, const std::string& svc = std::string()) const;
    const std::string& value_of(Key k, const std::string& svc = std::string()) const;
    const std::string& service() const { return service_; }
    int scrob() const { return scrob_; }
    pos64 offset() const { return scroll_.pos(); }
    int view_px() const { return paint_ ? paint_view_ : px64((pos64)tok::page_contentTop - scroll_.pos()); }
    int row_px(int i) const { return px64(tops_[(size_t)i]) + view_px(); }
    ThumbFade& thumb_fade() { return fade_; }
    const ThumbFade& thumb_fade() const { return fade_; }
    Thumb rest_thumb(int64_t now) { return thumb(now); }
    bool row_word(int i, std::string& text, TextStyle& st, fx& x, fx& base, fx& look) const;
    void row_parts(int i, int top, SettingsParts& p, const LineBox& box = {}) const;
    const PressGlow& glow() const { return glow_; }
    int bands(int* y, int max) const;
    int touch_row(fx y) const;
#if FD_DEVCTL
    int hit_row(fx y) const
    {
        return y >= tok::page_contentTop ? row_at((pos64)(y - tok::page_contentTop) + scroll_.pos()) : -1;
    }
    bool rect_of(int i, pos64& y0, pos64& y1) const
    {
        if (i < 0 || i >= (int)rows_.size())
            return false;
        pos64 at = (pos64)tok::page_contentTop - scroll_.pos();
        y0 = at + tops_[(size_t)i];
        y1 = at + ((size_t)i + 1 < tops_.size() ? tops_[(size_t)i + 1] : content_h_);
        return true;
    }
    const std::string& row_title(int i) const { return rows_[(size_t)i].title; }
    const std::string& row_svc(int i) const { return rows_[(size_t)i].svc; }
#endif
    int hide_row = -1, hide_whole = -1;
    DrawMark draw_mark() const { return {thumb_, fade_, drawn_at_, 0, drawn_off_, -1, dirty_, retry_}; }
    void set_draw_mark(const DrawMark& m)
    {
        thumb_ = m.thumb;
        fade_ = m.fade;
        drawn_at_ = m.at;
        drawn_off_ = m.off;
        dirty_ = m.dirty;
        retry_ = m.retry;
    }

private:
    struct SRow {
        Pivot pivot = Pivot::Output;
        Key key = Key::None;
        std::string title, value;
        bool read_only = false;
        bool swatch = false;
        bool cut = false;
        std::vector<std::string> words, lines, sub_lines, value_lines;
        std::string svc;
        const char* sub = nullptr;
        int pad = 0, band = 0, sub_y = 0;
        fx height = 0;
    };
    struct Spot {
        Key key = Key::None;
        int row = 0;
        pos64 off = 0;
        std::string svc;
    };

    static bool matches(const SRow& r, Key k, const std::string& svc)
    {
        return r.key == k && (svc.empty() || r.svc == svc);
    }
    std::string focus_svc() const { return focusable(focus_) ? rows_[(size_t)focus_].svc : std::string(); }
    void build(int64_t now) { build(now, focus_key(), focus_svc()); }
    std::vector<SRow> listed_rows(bool phone = false) const;
    void build(int64_t now, Key keep, const std::string& keep_svc = std::string());
    void row_words(SRow& r) const;
    void row_fit(SRow& r) const;
    void measure(SRow& r, const std::vector<std::string>& cands) const;
    bool lift_fits(const SRow& r, int room, int& by) const;
    bool scrob_named(Key k) const;
    pos64 overflow() const;
    void show_pivot(int p, int64_t now);
    void draw_motion(Canvas& c, int64_t now);
    void pivot_band(int64_t now);
    void leave(int64_t now);
    void begin_edit(int64_t now, Key k = Key::None);
    void end_edit(bool revert, int64_t now);
    Act act_of(const SRow& r, bool& step) const;
    Act activate(int64_t now);
    Act act_on(int row, int64_t now);
    std::vector<int> codes(Key k) const;
    bool kasumi_row() const { return board::kStyleUi && info_.styled; }
    int get(Key k, const Prefs& p) const;
    void put(Key k, Prefs& p, int v) const;
    bool editable(const SRow& r) const;
    bool edited(const SRow& r) const { return editing_ && r.key == edit_key_ && row_kind(r.key) == RowKind::Step; }
    std::string usb_live() const;
    bool focusable(int i) const { return i >= 0 && i < (int)rows_.size(); }
    int nearest(int from, int dir) const;
    void set_focus(int i, int64_t now, bool animate);
    void move(int delta, int64_t now);
    void ensure_visible(int64_t now);
    void clamp_focus_to_view(int64_t now);
    int row_at(pos64 y) const;
    fx focus_mix(int row, int64_t now) const;
    void touch_rows(HeldRows& out, int64_t now) const;
    void draw_content(Canvas& c, int64_t now);
    Thumb thumb(int64_t now);
    bool draw_row(Canvas& c, int i, int top, int64_t now);
    BtCodec active_codec() const
    {
        return info_.bt_role == BtRole::Receiver ? prefs_.bt_codec : prefs_.bt_codec_headphones;
    }
    Rect content_rect() const;
    pos64 view() const;

    Fonts& fonts_;
    Chrome chrome_;
    PivotMotion motion_;
    Surface scratch_;
    int pivot_ = 0;
    Spot spots_[(int)Pivot::Count];
    bool mv_listed_ = false;
    pos64 from_off_ = 0;
    std::vector<fx> from_tops_, from_heights_, in_tops_, in_heights_;
    Prefs prefs_, original_, base_;
    SettingsInfo info_;
    uint32_t info_rev_ = 0, layouts_ = 0;
    uint64_t shape_ = 0;
    std::vector<SRow> all_, rows_;
    std::vector<fx> tops_, heights_;
    std::vector<uint64_t> stamps_;
    fx content_h_ = 0;
    bool editing_ = false, keyed_ = false;
    Key edit_key_ = Key::None;
    UsbMode usb_draft_ = UsbMode::Storage;
    bool debug_draft_ = true, host_draft_ = false;
    BtCodec codec_draft_ = BtCodec::Auto;
    OutputGain gain_draft_ = OutputGain::High;
    int sleep_draft_ = 0;
    int boot_draft_ = 0, through_draft_ = 0;
    ThumbMap edge_map() const { return thumb_map(scroll_, tok::page_contentTop, content_bottom()); }
    Scroll scroll_{ScrollKind::List};
    Velocity vel_;
    int focus_ = 0, prev_focus_ = -1;
    int was_focus_ = -1;
    std::string service_;
    int scrob_ = 0;
    Tween alpha_in_, alpha_out_;
    bool down_ = false, drag_ = false, touch_header_ = false;
    DragStart start_;
    EdgeDrag edge_;
    fx down_x_ = 0, down_y_ = 0;
    int down_row_ = -1;
    LitRow lit_;
    PressGlow glow_, back_glow_;
    bool key_glow_ = false;
    bool dirty_ = true, under_dirty_ = true, retry_ = false, twin_ = false, rest_ = false, lift_ = false,
         press_dirty_ = false, paint_ = false;
    bool step_up_ = false, step_lit_ = false, scope_ = false, fit_bold_ = false;
    int rest_row_ = -1, step_row_ = -1;
    int64_t rest_fade_ = -1;
    HeldRows rows_drawn_, rows_due_, under_due_;
    void whole_due();
    void row_due(Rect r);
    Rect dirt_of(bool all, const HeldRows& due) const;
    int64_t drawn_at_ = -1;
    pos64 drawn_off_ = 0, paint_lo_ = 0, paint_hi_ = 0;
    int paint_view_ = 0;
    Thumb thumb_, from_thumb_;
    ThumbFade fade_;
};

}
