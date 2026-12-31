#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <ctime>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../audio/src/engine.h"
#include "../audio/src/queue.h"
#include "../audio/src/seekidx.h"
#include "../audio/src/session.h"
#include "../board/board.h"
#include "../core/fx.h"
#include "../lib/folders.h"
#include "../lib/hold.h"
#include "../lib/index.h"
#include "../lib/listenlog.h"
#include "../lib/playlog.h"
#include "../lib/remote.h"
#include "../lib/scan.h"
#include "eqstore.h"
#include "prefs.h"
#include "tokens.h"

namespace fd {

class Persist;
class Marks;
struct BookSpot;
struct KeyTable;

constexpr int kVolumeSpan = -board::kVolumeFloorDb2;
static_assert(!board::kVolumeCurve || (99 <= kVolumeSpan && kVolumeSpan <= 198), "step 1 sits from -49.5 to -99 dB");

constexpr std::array<uint8_t, 101> volume_table()
{
    std::array<uint8_t, 101> t{};
    if (!board::kVolumeCurve)
        return t;
    int n = fa::kMaxVolume - kVolumeSpan;
    for (int s = 1; s <= 100; s++) {
        t[(size_t)s] = (uint8_t)n;
        n += s <= kVolumeSpan - 99 ? 2 : 1;
    }
    return t;
}

inline constexpr std::array<uint8_t, 101> kVolumeSteps = volume_table();

constexpr int volume_percent(int control)
{
    if constexpr (board::kVolumeCurve) {
        int s = 100;
        while (s > 0 && kVolumeSteps[(size_t)s] > control)
            s--;
        return s;
    }
    return (std::clamp(control, 0, fa::kMaxVolume) * 100 + fa::kMaxVolume / 2) / fa::kMaxVolume;
}

constexpr int percent_volume(int pct)
{
    if constexpr (board::kVolumeCurve)
        return kVolumeSteps[(size_t)std::clamp(pct, 0, 100)];
    return (std::clamp(pct, 0, 100) * fa::kMaxVolume + 50) / 100;
}

inline constexpr bool kVolumeHalves = board::kVolumeCurve && !board::kHosted &&
                                      (board::kVolumeLaw != board::VolumeLaw::Index || fa::kDspFineGain ||
                                       fa::kCodecHalves);

constexpr int old_level(int p, int m)
{
    int at = 99 + (p - 1) * (m - 1), s = at / 99, r = at % 99;
    int n = kVolumeSteps[(size_t)s];
    return r ? n + r * (kVolumeSteps[(size_t)s + 1] - n) / 99 : n;
}

constexpr int scale_level(int p, int m)
{
    int top = kVolumeSteps[(size_t)m], k = kVolumeSpan - 98;
    if (p >= k)
        return top - (100 - p);
    int knee = top - (100 - k), low = std::min(knee - (k - 1), (int)kVolumeSteps[1]);
    return low + (knee - low) * (p - 1) / (k - 1);
}

constexpr bool scale_holds()
{
    constexpr int row = std::size(board::kVolumeIndexDb2) > 1 ? 1 : 0;
    constexpr int silent = fa::kCodecHalves ? fa::kMaxVolume + board::kVolumeIndexDb2[row] - 2 : 0;
    for (const char* s = tok::settings_maxVolumeSteps; *s; s += *s == ',') {
        int m = 0;
        while (*s >= '0' && *s <= '9')
            m = m * 10 + (*s++ - '0');
        int most = m <= (kVolumeSpan > 132 ? 55 : 65) ? 1 : 2, last = silent;
        for (int p = 1; p <= 100; p++) {
            int n = scale_level(p, m);
            if (n <= last || (p > 1 && n - last > most) || n > old_level(p, m) ||
                (m == 100 && n != kVolumeSteps[(size_t)p]))
                return false;
            last = n;
        }
    }
    return true;
}

static_assert(!board::kVolumeCurve || scale_holds(),
              "every limit has 100 levels, none over the old one, 0.5 dB apart up to 65 or 55, 1 dB at most");

constexpr int old_scale_n(int p, int top)
{
    p = std::clamp(p, 0, 100);
    if constexpr (board::kVolumeCurve) {
        if (!p)
            return 0;
        int n = old_level(p, std::max(1, volume_percent(top)));
        if constexpr (fa::kCodecHalves)
            n -= n < fa::kMaxVolume - 96 && n % 2;
        return n;
    }
    return percent_volume(p);
}

constexpr int scale_n(int p, int top)
{
    p = std::clamp(p, 0, 100);
    if constexpr (kVolumeHalves)
        return p ? scale_level(p, std::max(1, volume_percent(top))) : 0;
    return old_scale_n(p, top);
}

int volume_step(int control, int detents, int pct);
int snap_volume(int n, int dir);
int scale_p(int n, int top);
int full_scale_n(int value);
int under_gain(int n, int raise);
int replay_gain(const LibTrack& t, ReplayGain mode);
int replay_gain(const TrackView& t, ReplayGain mode);
int tube_offset(const LibTrack& t, ReplayGain mode);
int tube_offset(const TrackView& t, ReplayGain mode);
bool album_continues(const LibTrack& a, const LibTrack& b, const char* title);

bool wall_year_ok(int64_t wall);

enum class PlayIntent : uint8_t { InOrder, Shuffle };

struct PlayReq {
    std::vector<uint32_t> tracks;
    uint32_t start = 0;
    PlayIntent intent;
    bool whole = false;
    std::string origin;
    bool hold_art = false;
    uint32_t start_ms = 0;
    bool from_start = false;
    bool paused = false, keep_shuffle = false;
    std::vector<uint32_t> order;
    std::vector<std::string> origins;
    std::vector<uint16_t> entry_origin;
};

void keep_rows(PlayReq& r, const std::vector<uint8_t>& keep);

enum class Commit : uint8_t { Done, Wanted, Card, None, Dropped };
enum class Skip : uint8_t { Moved, Deferred, Refused };
enum class PrevTo : uint8_t { ByTime, Restart, Song };

struct ThroughList {
    enum State : uint8_t { None, Wait, Gone, Unreadable, Ready } state = None;
    std::string source;
    std::vector<uint32_t> tracks;
};

enum class ThroughEnd : uint8_t { Mark, Wait, Gone, Unreadable, Ready };

struct ThroughFrom {
    PlayThrough mode = PlayThrough::Off;
    std::string_view origin;
    bool books = false;
    std::function<uint32_t()> track;
    std::function<bool()> library;
    std::function<ThroughList()> list;
};

ThroughEnd through_tracks(const Snapshot& snap, const Folders* folders, const ThroughFrom& f,
                          std::vector<uint32_t>& more, std::string& origin);

inline constexpr char kLoudFile[] = "loudness.bin";
constexpr size_t kLoudMax = 65535;
constexpr int32_t kLevelTarget[2] = {-1800, -2300};
constexpr int32_t kLevelStart[2] = {-500, -1000};
constexpr int32_t kTubeQuietRef = -1200;
constexpr size_t kLevelFloor = 16;

struct LoudRec {
    uint64_t id;
    uint32_t dur_ms;
    int16_t lufs;
    uint16_t peak;
};
static_assert(sizeof(LoudRec) == 16, "a loudness.bin record is 16 bytes");

struct LoudPass {
    std::atomic<bool> stop{false}, busy{false}, running{true};
    std::atomic<uint32_t> hold{0}, acked{0};
    std::atomic<pid_t> tid{0};
    std::mutex mu;
    std::vector<LoudRec> done;
    std::vector<uint64_t> failed;
    int wake = -1;
    bool area = false;
    ~LoudPass();
};

class Player : private CardUser {
public:
    explicit Player(fa::Engine* eng, uint32_t seed = (uint32_t)time(nullptr));
    ~Player();
    void attach(Persist* persist, const std::string& data_dir, const std::string& root);
    void set_marks(Marks* m) { marks_ = m; }
    void set_wall(std::function<int64_t()> f) { wall_ = std::move(f); }
    void use_cards() { cards_ = true; }
    void attach_card(const std::string& dir, bool adopted);
    static void files_ahead(const std::string& data, const std::string& card);
    void set_card_ready(bool on);
    bool card_in() const { return !cards_ || card_ready_; }
    bool card_ready() const { return card_in() || area_alone(); }
    bool area_alone() const;
    bool area_playing() const { return !build_ && playing() && area_row(q_.current_row()); }
    enum class Act : uint8_t { Here, Play, Next, Prev };
    bool area_act(Act a, PrevTo to = PrevTo::ByTime) const;
    bool restore_open() const { return restore_open_; }
    void restore_close() { restore_open_ = false; }
    void start_volume(bool headphones, int power_level = 0, int power_number = 0, int max_pct = 100,
                      int gain = fa::kFullScaleHigh);
    void start_jack_in();
    void audio_up();
    bool restore(Resume mode = Resume::Position);
    void set_library(std::shared_ptr<const Snapshot> s, std::vector<std::string> not_read = {},
                     std::shared_ptr<const KeyTable> keys = nullptr);
    void move_loud(const std::vector<std::pair<uint64_t, uint64_t>>& moves);
    void find_lost();
    void follow_moves(const IdMoves& moves);
    CardUser* loud_card() { return this; }
    void loud_gate(const char* closed);
    bool loud_hold() const;
    void set_folders(std::shared_ptr<const Folders> f) { folders_ = std::move(f); }
    void set_play_through(PlayThrough m);
    void set_through_list(std::function<ThroughList()> f) { through_list_ = std::move(f); }
    void through_changed();

    bool play(const std::vector<uint32_t>& tracks, uint32_t start, PlayIntent intent, const std::string& origin = {});
    bool play_source(const std::vector<uint32_t>& tracks, PlayIntent intent, const std::string& origin = {});
    bool play_file(const std::string& path);
    uint32_t request(PlayReq r);
    Commit commit(uint32_t gen);
    Commit outcome(uint32_t gen) const;
    void veto(uint32_t gen);
    void supersede();
    bool will_play() const;
    uint32_t building() const { return build_ ? build_->gen : 0; }
    bool build_ready() const { return build_ && build_->ready; }
    bool has_next() const { return build_ || (!q_.empty() && q_.next_slot() >= 0); }
    uint32_t build_track() const { return build_ ? build_->track : kNone; }
    int build_fd() const { return build_fd_; }
    uint32_t garbage_freed() const { return freed_.load(); }
    bool build_clock(clockid_t& id);
    void set_build_hook(std::function<void()> f);
    void hold_builds(bool on);
    void set_append_hook(std::function<void(const std::atomic<bool>& cancel)> f);
    void set_start_hook(std::function<void()> f) { start_hook_ = std::move(f); }
    void set_art_hold(std::function<void(bool)> f) { art_hold_fn_ = std::move(f); }
    bool art_held() const { return art_on_; }
    void release_art(bool build = false);
    int start_max() const;
    int start_up_commit() const { return start_up_[0]; }
    int start_up_sample() const { return start_up_[1]; }
    int start_held() const { return start_up_[2]; }
    bool starting() const { return session_.starting() && !start_failed_; }
    bool start_waits() const { return start_wait_ && !playing(); }
    void stream_stop(const char* why);
    bool start_busy() const
    {
        return !start_lost_ && (starting() || (playing() && !start_failed_ && !session_.postponed() &&
                                               !session_.yielded() && eng_ && !eng_->output_held() &&
                                               !eng_->start_filled()));
    }
    void start_from(int64_t up_us, bool postpone = false)
    {
        start_up_us_ = up_us;
        start_post_ = postpone;
    }
    bool postponed() const { return eng_ && session_.postponed(); }
    Commit start_release(const char* why);
    void start_drop(const char* why, bool stop = false);
    bool take_refused() { return std::exchange(post_refused_, false); }
    bool take_through_gone() { return std::exchange(through_gone_, false); }
    std::string take_through_unread() { return std::exchange(through_unread_, std::string()); }
    bool take_jack_out() { return std::exchange(jack_out_, false); }
    void say_jack_out() { jack_out_ = true; }
    bool loss_clear() const { return !eng_ || session_.loss_clear(); }
    const char* start_why() const { return post_why_; }
#ifndef FD_ALSA
    void note_start(int ms) { start_ms_[start_n_++ % 8] = ms; }
    int start_allow() const { return start_allow_; }
    bool start_opened() const { return start_opened_; }
    int start_lines() const { return start_lines_; }
#endif
    bool sink_open() const { return eng_ && eng_->sink_open(); }
    void set_start_hold(std::function<bool()> f) { start_hold_ = std::move(f); }
    bool appending() const { return append_ != nullptr; }
    int add(const std::vector<uint32_t>& tracks, bool next, const std::string& origin = {});
    const std::string& origin() const;
    bool clear_origin(const std::string& source);
    bool rename_origin(const std::string& from, const std::string& to);
    void toggle();
    void pause(const char* by = "app");
    const char* paused_by() const { return playing() ? "playing" : stopped() ? "stopped" : paused_by_; }
    void resume();
    void set_hot(bool on);
    void yield_to_live();
    Skip next();
    void prev(PrevTo to = PrevTo::ByTime);
    void toggle_shuffle();
    void set_shuffle(bool on);
    void cycle_repeat();
    void set_repeat(fa::Repeat r);
    void set_host(std::function<bool(int)> write) { host_ = std::move(write); }
    void host_volume(int n);
    bool hosted_volume() const { return host_ != nullptr; }
    void step_volume(int detents, int64_t now);
    int percent_after(int detents, bool phone = false) const;
    void set_volume(int v, int64_t now, bool dac = false);
    void set_number(int p, int64_t now);
    void set_phone_number(int p, int64_t now);
    void step_phone(int detents, int64_t now);
    void set_phone_volume(int n, int64_t now);
    void set_headset_volume(int n, const std::string& address);
    void own_headset(const std::string& address);
    void keep_headset(int n, const std::string& address);
    void forget_headset(const std::string& address);
    void set_volume_step(int pct) { step_pct_ = pct; }
    void set_max_volume(int pct);
    void set_full_range(bool on, bool keep = false);
    void set_filter(int value);
    void set_full_scale(int value);
    int full_scale() const { return fs_; }
    bool has_full_scale() const { return eng_ ? eng_->has_full_scale() : fs_present_; }
    void set_full_scale_present(bool on) { fs_present_ = on; }
    bool has_nos() const { return eng_ ? eng_->has_nos() : board::kNosFilter >= 0; }
    void set_balance(int half_db);
    void set_replaygain(ReplayGain mode);
    void set_level(Normalization level);
    int32_t level_gain(const LibTrack& t) const;
    int32_t tube_ref(const LibTrack& t) const;
    void set_crossfade(int seconds);
    void set_crossfeed(Crossfeed c);
    void set_tube(Tube t);
    void set_bass(Bass b);
    bool bass_quiet(bool headset_volume) const;
    void set_effects(bool dsee, DcPhase dc, Vinyl vinyl);
    bool has_vinyl() const { return eng_ && eng_->has_vinyl(); }
    bool has_fx() const { return eng_ && eng_->has_fx(); }
    bool fx_failed() const { return eng_ && eng_->fx_failed(); }
    bool take_fx_failed();
    bool fx_jack() const { return !eng_ || eng_->next_dac(); }
#if FD_DEVCTL
    bool on_jack() const { return eng_ && eng_->next_dac() && !usb_ && !host_ && !mix_scope() && !volume_fixed(); }
    void hush(bool on);
    void limit(int n)
    {
        limit_ = n;
        blocked_ = false;
    }
    bool take_blocked() { return std::exchange(blocked_, false); }
#endif
    void set_width(int percent);
    void set_screen_off(bool off)
    {
        if (!eng_)
            return;
        if (off && start_release("off") == Commit::Card)
            post_refused_ = true;
        eng_->set_refill_batch(off);
        eng_->set_long_buffer(off);
        if (off)
            eng_->set_beat_tap(false);
    }
    void set_beat_tap(bool on)
    {
        if (eng_)
            eng_->set_beat_tap(on);
    }
    bool take_beat(fa::BeatHop& h) { return eng_ && eng_->take_beat(h); }
    void hold_fill(int64_t ms)
    {
        int64_t until = ms > 0 ? fa::mono_ns() + ms * 1000000 : 0;
#ifndef FD_ALSA
        fill_hold_ = until;
#endif
        if (eng_)
            eng_->hold_fill(until);
    }
#ifndef FD_ALSA
    int64_t fill_hold() const { return fill_hold_; }
#endif
    bool set_dop(bool on);
    bool set_mix_scope(bool on, bool stays);
    bool mix_scope() const { return board::kHybrid && mix_scope_; }
    bool phone_sole() const { return board::kHybrid && eng_ && eng_->sole_owner() != 0; }
    bool set_dsd_output(DsdOutput o);
    void set_jack_output(JackOutput o);
    void set_usb_out(bool in, int64_t now);
    bool jack_second() const { return board::kOutputPortPcm2 >= 0 && jack_port_ == board::kOutputPortPcm2; }
    void set_jack_second(bool on)
    {
        if (board::kOutputPortPcm2 < 0 || on == jack_second())
            return;
        jack_port_ = on ? board::kOutputPortPcm2 : board::kOutputPortPcm;
        if (!eng_ || usb_)
            return;
        port_sent_ = jack_port_;
        eng_->set_port(jack_port_);
    }
    bool usb_out() const { return usb_; }
    bool usb_wired() const { return usb_ && eng_ && eng_->next_dac(); }
    bool volume_fixed() const { return kJackOutputRow && fixed_ && !usb_ && (!eng_ || eng_->next_dac()); }
    PlayOut out() const
    {
        if (eng_ && !eng_->next_dac())
            return PlayOut::Bluetooth;
        return usb_ ? PlayOut::Usb : volume_fixed() ? PlayOut::Line : PlayOut::Jack;
    }
    int shown_percent() const { return volume_fixed() ? 100 : percent(); }
    bool line_asked() const { return line_ask_ && line_jack() && !playing() && (line_play_ || line_muted_); }
    bool take_line_ask() { return std::exchange(line_ask_, false); }
    bool phone_muted() const { return lane_mute_ || line_muted(); }
    bool line_muted() const { return line_muted_ || line_plug_ || line_dry_; }
    bool take_line_live()
    {
        line_play_ = false;
        return std::exchange(line_live_ask_, false);
    }
    void line_keep();
    void line_free();
    bool line_open() const { return line_dry_ && !line_in_ && line_jack(); }
    void line_live();
    void line_pause();
    void line_plug(bool held = false);
    void set_line_jack(bool in);
    void set_line_watched(bool on);
    bool line_sounds(bool bridge) const;
    bool line_on() const { return line_jack(); }
    void line_cut();
    void line_phone()
    {
        if (line_muted_ || (eng_ && eng_->live_owner()))
            line_live();
    }
    void line_phone_rest();
    void shot_line_ask() { line_ask_ = line_play_ = true; }
    void shot_line_open()
    {
        line_ = line_dry_ = true;
        line_in_ = false;
    }
    bool dop_wanted() const;
    bool dop() const { return dop_; }
    bool continues(uint32_t prev, uint32_t row) const;
    bool follows(const Snapshot& s, uint32_t a, uint32_t b) const;
    uint32_t fade_ms(uint32_t slot, uint32_t next) const;
    void set_eq(int out, const EqProfileI* p, const EqProfileI* correction = nullptr, bool peaks = false);
    bool eq_peaks(int out, uint32_t& gen, fa::EqPeaks& set, fa::EqPeaks& alone);
    void wait_dac_eq(bool on);
    bool dac_eq_waiting() const { return eng_ && eng_->dac_eq_gated(); }
    uint32_t eq_capped() const { return shot_eq_cap_ ? shot_eq_cap_ : eng_ ? eng_->eq_capped() : 0; }
    int eq_trim() const { return shot_eq_trim_ ? shot_eq_trim_ : eng_ ? eng_->eq_trim() : 0; }
    bool dac_playing() const;
    void lower_volume_now(int v, int64_t now);
    void phone_from_music(bool heard, int64_t now);
    void music_from_phone(int64_t now);
    void own_start(int64_t now);
    void mix_left(bool music, int64_t now);
    void own_edge(bool music, bool phone, int64_t now);
    uint32_t eq_applied() const { return eq_applied_; }
    bool eq_busy() const { return eq_busy_.load(); }
    bool eq_pending(int out);
    bool eq_ready_for(int out, const std::string& owner);
    void set_eq_owner(int out, const std::string& owner);
    void set_eq_link(uint32_t rate);
    void set_eq_unlisted(int out, bool on);
    const std::string& eq_owner(int out) const { return eq_owner_[out]; }
    void set_eq_hook(std::function<void()> f) { eq_hook_ = std::move(f); }
    void set_eq_scan_hook(std::function<void()> f) { eq_scan_hook_ = std::move(f); }
    void set_lost_hook(std::function<void()> f) { lost_hook_ = std::move(f); }
    void seek_ms(int64_t ms, bool follow = false);
    bool skip_ms(int64_t ms);
    bool book() const;
    bool book_queue() const;
    bool stretches() const;
    bool book_spot(uint32_t album, uint32_t& chapter, uint32_t& ms) const;
    bool book_from(uint32_t t, bool live, uint32_t& ms) const;
    void set_book_ahead(std::function<void()> f) { ahead_ = std::move(f); }
    uint64_t book_loaded() const;
    void book_moved();
    void web_spot(uint32_t t, int64_t ms, bool end, bool whole);
    bool book_resume(uint32_t album, uint32_t& chapter) const;
    uint32_t book_speed() const;
    uint32_t applied_speed() const;
    bool set_book_speed(uint32_t pct);
    void save_spot() { write_spot(-1, true); }
    void arm_end(bool on);
    bool end_armed() const { return eng_ && (session_.stop_key() != 0 || session_.stop_hit()); }
    uint32_t end_key() const { return eng_ ? session_.stop_key() : 0; }
    bool take_end() { return eng_ && !(build_ && want_) && session_.take_stop(); }
    int64_t duration_ms() const;
    bool output(uint32_t& rate, fa::OutFormat& format, bool& dop) const;
    void shot_output(uint32_t rate, fa::OutFormat format, bool dop = false)
    {
        rate_ = rate;
        out_format_ = format;
        out_dop_ = dop;
        rate_key_ = current_key();
    }
    void shot_buffering(bool on) { buffering_ = on; }
    void shot_pos(int64_t ms) { idle_pos_ = ms; }
    void shot_no_output(bool on) { no_output_ = on; }
    void shot_words(uint32_t loss, uint32_t first) { take_words(loss, first); }
    void shot_held(bool on) { held_shot_ = on; }
    void shot_edge(PlayEdge::Kind k, bool fresh) { edge(k, current_key(), position_ms(), 0, fresh); }
    void shot_fail(uint32_t slot) { count_fail(q_.row_at(slot)); }
    void shot_eq_cap(uint32_t cap) { shot_eq_cap_ = cap; }
    void shot_eq_trim(int trim) { shot_eq_trim_ = trim; }
    void shot_clock(std::function<int64_t()> now, std::vector<int64_t> durs)
    {
        shot_now_ = std::move(now);
        shot_durs_ = std::move(durs);
        idle_at_ = shot_now_ ? shot_now_() : 0;
    }

    bool tick(int64_t now);
    int64_t due() const;
    std::vector<PlayEdge> take_edges() { return std::exchange(edges_, {}); }
    uint32_t starts() const { return starts_; }
    struct Fails {
        uint32_t seq = 0, card_seq = 0, run = 0, run_n = 0;
        std::string title;
        bool card = false;
    };
    const Fails& fails() const { return fails_; }
    void set_boot_clock(std::function<int64_t()> f)
    {
        boot_ = std::move(f);
        edge_at_ = 0;
    }
    uint32_t key() const { return current_key(); }
    bool ended() const { return eng_ && session_.ended(); }
    bool at_end() const { return ended() && session_.current_key() == current_key(); }
    bool track_moved() const { return current_key() != last_key_; }
    bool event_wakes() const { return eng_ && eng_->event_fd() >= 0; }
    void save_now(bool wait = false);
    bool state_dirty() const;
    void let_tail();
    bool paths_owed() const { return paths_ != nullptr; }
    bool paths_posted() const { return paths_ && paths_posted_; }
    bool owed(uint32_t row) const
    {
        return paths_ && row < q_.count() && q_.path(row).empty() && q_.key(row) - paths_->in->k0 < paths_->in->n;
    }
    void set_head(bool on) { head_ = on; }
    bool head() const { return head_; }

    bool empty() const { return q_.empty(); }
    uint32_t slots() const { return q_.count(); }
    uint32_t slot() const { return q_.current_slot(); }
    uint32_t track_at(uint32_t slot) const { return slot < q_.count() ? track_of_row(q_.row_at(slot)) : kNone; }
    uint32_t key_at(uint32_t slot) const { return slot < q_.count() ? q_.key(q_.row_at(slot)) : 0; }
    uint32_t row_at(uint32_t slot) const { return slot < q_.count() ? q_.row_at(slot) : 0; }
    bool local_at(uint32_t slot) const
    {
        return slot < q_.count() && !owed(q_.row_at(slot)) && in_root(q_.path(q_.row_at(slot)));
    }
    std::string origin_at(uint32_t slot) const
    {
        return slot < q_.count() ? q_.origin(q_.row_at(slot)) : std::string();
    }
    int slot_of_key(uint32_t key) const;
    uint32_t queue_rev() const { return q_.rev(); }
    uint32_t queue_sets() const { return q_.sets(); }
    const fa::PlayQueue& queue() const { return q_; }
    uint32_t link_queue_rev() const;
    void play_at(uint32_t slot);
    bool play_entry(uint32_t key, uint32_t ms = 0, bool paused = false);
    bool remove_at(uint32_t slot);
    void drop_track(uint32_t track, const std::string& path);
    void drop_tracks(const std::vector<uint32_t>& tracks, const std::vector<std::string>& paths);
    void clear(bool area = true);
    bool move_at(uint32_t slot, int dir);
    bool move_to(uint32_t slot, uint32_t to);
    bool play_next_at(uint32_t slot);
    bool playing() const;
    bool stopped() const;
    bool shuffle() const { return q_.shuffle(); }
    fa::Repeat repeat() const { return q_.repeat(); }
    uint32_t crossfades() const { return fades_; }
    int volume() const { return vol_; }
    int phone_level() const { return phone_vol_ >= 0 ? phone_vol_ : vol_; }
    int phone_number() const
    {
        return phone_vol_ < 0 ? shown_percent() : board::kVolumeCurve ? phone_num_ : volume_percent(phone_vol_);
    }
    int headset_level(const std::string& address) const;
    int headset_start(const std::string& address) const;
    int jack_level() const;
    const std::vector<fa::HeadsetLevel>& headset_levels() const { return levels_; }
    int volume_cap() const { return full_ ? fa::kMaxVolume : max_; }
    int percent() const { return board::kVolumeCurve && !headset() ? num_ : volume_percent(vol_); }
    int volume_step_pct() const { return step_pct_; }
    uint32_t track() const;
    uint32_t next_track() const;
    std::vector<uint32_t> next_tracks(uint32_t n) const;
    uint32_t prev_track() const;
    bool prev_restarts() const;
    uint32_t prev_target() const;
    uint32_t upcoming_track(uint32_t n) const;
    int64_t position_ms() const;
    bool position_held() const;
    int64_t file_ms() const;
    std::string path() const;
    std::string missing_name(uint32_t slot) const;
    std::shared_ptr<const Snapshot> library() const { return snap_; }
    uint32_t resolves() const { return resolves_; }
    uint32_t track_rate() const;
    TrackView info(uint32_t track) const;
    RemoteRows& remote() { return remote_; }
    const RemoteRows& remote() const { return remote_; }
    void set_remote_lookup(std::function<bool(const std::string& path, TrackView& out)> fn) { lookup_ = std::move(fn); }
    void set_phone_lookup(std::function<bool(const std::string& path, TrackView& out)> fn)
    {
        phone_lookup_ = std::move(fn);
    }
    void set_station_lookup(std::function<bool(const std::string& path, TrackView& out)> fn)
    {
        station_lookup_ = std::move(fn);
    }
    void set_station_step(std::function<bool(int dir)> fn) { station_step_ = std::move(fn); }
    void set_station_rest(std::function<void()> fn) { station_rest_ = std::move(fn); }
    bool play_station(uint32_t track, bool paused);
    bool station() const { return !q_.empty() && station_row(q_.current_row()); }
    bool station_sounds() const;
    void output_back();
    bool station_alone() const { return q_.count() == 1 && station(); }
    bool station_steps() const { return station_alone() && station_step_ && station_step_(0); }
    void set_feed_ask(std::function<void(std::string_view path)> fn) { feed_ask_ = std::move(fn); }
    void set_tag_ask(std::function<void(const std::string& path, bool current)> fn) { tag_ask_ = std::move(fn); }
    void set_queue_hook(std::function<void(const std::string& card, const std::vector<std::string>& phone)> fn)
    {
        queue_hook_ = std::move(fn);
    }
    void set_save_hook(std::function<void()> fn) { save_hook_ = std::move(fn); }
    std::vector<std::string> phone_paths() const;
    std::string queue_card() const;
    std::vector<std::string> phone_window() const;
    uint32_t ring_ms() const { return eng_ ? eng_->ring_ms() : 0; }
    void set_jack(bool head, bool sending);
    uint32_t jack_hits() const { return jack_hits_; }
    void set_remote_holder(std::function<void(RemoteHeld&)> fn) { holder_ = std::move(fn); }
    uint64_t remote_key_at(uint32_t slot) const;
    void remote_changed();
    uint32_t remote_rev() const { return remote_rev_; }
    uint32_t rows_rev() const { return rows_rev_; }
    bool restore_only() const { return restore_only_; }
    std::vector<std::string> remote_paths() const;
    bool buffering() const { return buffering_ || (eng_ && session_.holding()); }
    bool no_output() const { return no_output_ || (eng_ && eng_->down()); }
    void set_output_refused(bool on) { refused_ = on; }
    bool output_refused() const { return refused_ && no_output(); }
    bool output_waits() const { return wait_out_; }
    bool dsd_source() const;
    uint32_t live_delay(uint32_t token) const { return token && token == live_tok_ ? live_frames_ : UINT32_MAX; }
    void clear_live_delay() { live_tok_ = 0; }
    bool live_ended(uint32_t token) const { return token && token == live_ended_; }
    bool lane_ended(uint32_t token) const { return token && token == lane_ended_; }
    bool live_taken(uint32_t token) const { return token && token == session_.took_live(); }
    uint32_t feeds() const { return session_.feeds(); }
    size_t fed_size() const { return session_.fed_size(); }
    uint32_t decoding_key() const { return session_.decoding_key(); }

private:
    void host_step(int n, bool up, int64_t now);
    int curve_target(int num, int vol, int detents) const;
    struct Held {
        enum Kind : uint8_t {
            Pause, Resume, Yield, Next, Prev, Add, Shuffle, ShuffleTo, Cycle, RepeatTo, Drop, Unorigin, Reorigin
        } kind;
        bool on = false, hit = false;
        PrevTo prev = PrevTo::ByTime;
        fa::Repeat repeat = fa::Repeat::Off;
        std::vector<std::string> paths;
        std::vector<fa::Span> spans;
        std::vector<uint32_t> rows;
        std::shared_ptr<const Snapshot> snap;
        std::string origin, to;
        bool mode() const { return kind == Shuffle || kind == ShuffleTo || kind == Cycle || kind == RepeatTo; }
        bool transport() const { return kind == Pause || kind == Resume || kind == Yield; }
        bool edit() const { return kind == Drop || kind == Unorigin || kind == Reorigin; }
    };
    struct PathsIn {
        std::vector<uint32_t> tracks;
        std::string root;
        std::shared_ptr<const Snapshot> snap;
        uint32_t k0 = 0, n = 0;
        bool library = false, hold_art = false;
    };
    struct Build {
        uint32_t gen = 0, arm_gen = 0;
        bool valid = false, shuffle = false, hold_art = false, paused = false;
        fa::Repeat repeat = fa::Repeat::Off;
        int kept = -1;
        std::vector<uint32_t> tracks, order;
        uint32_t start = 0, track = kNone, start_ms = 0;
        std::string origin, root;
        std::vector<std::string> origins;
        std::vector<uint16_t> entry_origin;
        std::shared_ptr<const Snapshot> snap;
        std::unordered_map<uint32_t, TrackView> remote;
        fa::PlayQueue q;
        std::vector<uint32_t> rows;
        uint32_t rev = 0;
        std::vector<Held> held, carry;
        int64_t req_us = -1, ready_us = -1, cpu_ns = -1, boost_at = -1, paths_ns = -1;
        int64_t sys_us = -1, minflt = -1;
        bool skeleton = false;
        int window = 0;
        std::shared_ptr<PathsIn> paths_in;
        std::atomic<bool> cancel{false}, boost{false}, ready{false};
    };
    struct PathsJob {
        std::shared_ptr<PathsIn> in;
        fa::Rows songs;
        std::vector<uint8_t> ok;
        bool complete = false;
        int64_t post_us = -1, cpu_ns = -1, paths_ns = -1, sys_us = -1, minflt = -1;
        std::atomic<bool> cancel{false}, boost{false}, ready{false};
    };
    struct BindStamp {
        int64_t at = -1, boost = -1;
        int ready = -1, cpu = -1;
    };
    struct Garbage {
        fa::PlayQueue q;
        std::vector<uint32_t> rows;
        std::shared_ptr<PathsJob> job;
    };
    struct Append {
        PlayThrough mode = PlayThrough::Off;
        uint32_t tail = 0, anchor = 0;
        std::vector<uint32_t> tracks;
        std::string origin, root;
        std::shared_ptr<const Snapshot> snap;
        std::unordered_map<uint32_t, TrackView> remote;
        std::vector<std::string> drops;
        fa::Rows songs;
        std::vector<uint32_t> rows;
        bool built = false;
        std::atomic<bool> cancel{false}, ready{false};
    };

    bool hold(Held h);
    void run_held(std::vector<Held> list, bool swap = false);
    std::shared_ptr<Build> take_build();
    std::vector<Held> drop_build();
    std::vector<Held> unheld(Build& b);
    static bool runs(const std::vector<Held>& list, bool run = true);
    void push_start(uint32_t slot, bool paused, int64_t up, bool post, const Build* b = nullptr, uint32_t ms = 0);
    void requeue();
    struct Follow;
    uint32_t follow_rows(Follow& f, uint32_t k0, uint32_t count);
    uint32_t follow_late(uint32_t k0, uint32_t n);
    void follow_saved(const IdMoves& moves);
    void follow_wait();
    void removed(bool tail);
    void readopt();
    static void build(Build& b);
    static void arrange(Build& b);
    static void build_skeleton(Build& b);
    static void run_paths(PathsJob& j);
    void drop_paths();
    void post_paths();
    void paths_tick();
    void own_paths();
    void land_paths();
    void resolve_owed(uint32_t row);
    void discard(std::shared_ptr<PathsJob> j);
    static void build_append(Append& a);
    void cancel_append();
    void land_append();
    void queue_run();
    void retire(uint32_t min);
    Commit finish();
    void insert(const Held& a);
    bool apply_dop();
    void push_volume();
    void push_phone();
    void set_phone_to(int n, int num);
    void lower_phone(int n, int saved, int64_t now);
    void lane_left();
    void push_live_gain();
    bool line_jack() const { return kJackOutputRow && line_ && !usb_ && (!eng_ || eng_->next_dac()); }
    bool line_hold();
    bool start_holds() { return hot_ || line_hold(); }
    void line_dry();
    void line_unmute()
    {
        if (!line_dry_)
            eng_->mute_line(false);
    }
    bool line_stopped(bool next);
    bool headset() const { return full_ || keep_; }
    int snap(int n, bool dac = false) const;
    int number_of(int n, int num) const;
    void keep_number() { num_ = number_of(vol_, num_); }
    void back_moved()
    {
        own_back_ = own_back_ < 0 ? -1 : vol_;
        phone_back_ = phone_back_ < 0 ? -1 : vol_;
    }
    uint32_t track_of_row(uint32_t row) const;
    bool in_root(std::string_view p) const;
    int32_t gain_of(uint32_t row) const;
    int8_t tube_of(uint32_t row) const;
    bool loud_wanted(uint32_t row) const;
    void paths_of(const std::vector<uint32_t>& tracks, std::vector<std::string>& paths, std::vector<fa::Span>& spans,
                  std::vector<uint32_t>& rows) const;
    bool move_one(uint32_t slot, int dir);
    uint32_t resolve(uint32_t row) const;
    bool hold_row(uint32_t row);
    bool is_phone(uint32_t row) const;
    bool station_row(uint32_t row) const;
    void rest_station();
    bool jack_row(uint32_t row, bool paused);
    void remote_held(RemoteHeld& h) const;
    void link_rev_up();
    uint32_t current_key() const;
    uint32_t file_rate() const;
    uint32_t rate_of(uint32_t t) const;
    int64_t wall() const { return wall_ ? wall_() : (int64_t)time(nullptr); }
    uint32_t speed_of(uint32_t row) const;
    bool chapter_of(uint32_t t, uint32_t& album) const;
    bool book_open(uint32_t album) const;
    bool spot_of(uint32_t t, int64_t pos_ms, BookSpot& out) const;
    void write_spot(int64_t pos_ms, bool leave);
    bool book_start(std::vector<uint32_t>& tracks, uint32_t& start, uint32_t& ms, bool from_start = false);
    bool book_live(uint32_t album) const;
    bool book_pick(const std::vector<uint32_t>& all, uint32_t album, bool kept, uint32_t& start, uint32_t& ms) const;
    bool locate(const std::vector<uint32_t>& all, const BookSpot& b, uint32_t& index, uint32_t& ms,
                bool* unread = nullptr) const;
    uint32_t stepped(const BookSpot& b, uint32_t ms) const;
    int64_t boot_ms() const;
    void step_back();
    bool restore_book(uint32_t saved);
    void keep_music(fa::Repeat r);
    fa::Repeat music() const;
    bool end_spot(uint32_t t, uint32_t& to, BookSpot& b) const;
    void book_end(int row);
    bool spot_stays(uint64_t key, uint32_t t, uint32_t file_ms) const;
    bool idle_restore() const { return idle_key_ && idle_key_ == current_key(); }
    bool spot_ahead() const;
    void skip_to(uint32_t slot, int64_t ms);
    void drain();
    void end_clear();
    void save_state(bool timed = false);
    uint64_t save_queue();
    void forget_queue(bool area, bool card);
    void restore_spot(fa::PlayState st);
    void note_lost();
    enum class Home : uint8_t { Card, Mixed, Area };
    Home home() const;
    bool area_row(uint32_t row) const;
    std::string area_dir() const;
    std::string join_dir() const;
    bool load_saved(fa::PlayState& st);
    bool keep_area_queue() const;
    bool resting() const;
    void drop_card_rows(bool all);
    void load_area();
    void art_hold();
    void lost_pause(const char* why);
    void art_restore(bool on);
    void eq_run();
    void eq_mark(int o, const fa::EqProfile& set, const fa::EqStages& s, const fa::EqProfile* alone, bool peaks);
    void eq_publish(int o, const fa::EqPeaks& p, bool alone);
    bool eq_scan(std::unique_lock<std::mutex>& l);
    void play_through();
    void through_add(Append& a);
    void edge(PlayEdge::Kind k, uint32_t key, int64_t pos, uint32_t stream = 0, bool fresh = false, int64_t back = 0);
    void fail_reset();
    void count_fail(uint32_t row);
    std::shared_ptr<const fa::Mp3Index> seek_index(uint32_t row);
    void keep_index(std::shared_ptr<const fa::Mp3Index> x);
    void take_indexes();
    void take_words(uint32_t loss, uint32_t first);
    void write_indexes(const std::string& qd);
    void load_loud(const std::string& dir);
    void save_loud();
    const LoudRec* find_loud(uint64_t id) const;
    bool put_loud(const LoudRec& r);
    std::string loud_home() const;
    bool pass_stuck() const;
    bool set_gains();
    void take_louds();
    void loud_changed(int32_t gain_was, int8_t tube_was);
    std::vector<uint32_t> pass_work() const;
    void pass_start();
    void pass_take();
    void pass_stop(const char* why);
    void card_hold() override;
    bool card_held() override;
    pid_t card_holder() override;
    void card_resume() override;
    void card_dir(const std::string& path) override { (void)path; }
    void card_writable(bool on) override { (void)on; }
    void card_masked(bool on) override { (void)on; }
    void card_key(uint64_t key) override { (void)key; }

    fa::Engine* eng_ = nullptr;
    Persist* persist_ = nullptr;
    Marks* marks_ = nullptr;
    std::function<int64_t()> wall_;
    uint32_t save_ = 0;
    int music_ = -1;
    uint32_t idle_key_ = 0;
    std::unordered_map<uint64_t, int64_t> paused_at_;
    std::string dir_, root_, card_;
    fa::PlayQueue q_;
    fa::Session session_;
    std::shared_ptr<const Snapshot> snap_;
    std::vector<std::string> not_read_;
    std::shared_ptr<const Folders> folders_;
    mutable RemoteRows remote_;
    std::function<bool(const std::string&, TrackView&)> lookup_, phone_lookup_, station_lookup_;
    std::function<bool(int)> station_step_;
    std::function<void()> station_rest_;
    std::function<void(std::string_view)> feed_ask_;
    std::function<void(const std::string&, bool)> tag_ask_;
    std::function<void(const std::string&, const std::vector<std::string>&)> queue_hook_;
    std::function<void()> save_hook_;
    uint32_t hold_key_ = 0, hold_gone_ = 0, jack_key_ = 0, jack_hits_ = 0;
    int64_t hold_at_ = 0, jack_at_ = 0;
    bool headset_ = false, sending_ = false, cut_ = false, jack_play_ = false;
    std::function<void(RemoteHeld&)> holder_;
    uint32_t remote_rev_ = 0, restores_ = 0, restores_seen_ = 0;
    bool restore_only_ = false;
    uint32_t link_off_ = 0;
    mutable int64_t link_high_ = -1;
    mutable std::unordered_set<uint64_t> missing_;
    bool buffering_ = false, no_output_ = false, wait_out_ = false, refused_ = false;
    PlayThrough through_ = PlayThrough::Off;
    uint32_t through_key_ = 0;
    mutable std::vector<uint32_t> rows_;
    std::shared_ptr<const KeyTable> keys_;
    mutable std::vector<uint32_t> by_id_;
    IdMoves moves_;
    uint64_t follow_seq_ = 0;
    bool lib_taken_ = false;
    int32_t lib_gain_ = 0;
    uint32_t lib_key_ = 0;
    int8_t lib_tube_ = 0;
    mutable uint32_t resolves_ = 0;
    mutable std::vector<std::pair<uint32_t, fa::Span>> respan_;
    fa::Session::Status shown_ = fa::Session::Status::Stopped;
    int vol_ = fa::kSafeVolume;
    int max_pct_ = 100;
    std::function<bool(int)> host_;
    int saved_vol_ = fa::kSafeVolume;
    int num_ = 0, saved_num_ = 0;
    int headset_vol_ = -1, level_top_ = fa::kMaxVolume;
    std::vector<fa::HeadsetLevel> levels_;
    std::string levels_wrote_;
    int phone_vol_ = -1, phone_num_ = 0, phone_wrote_ = -1, phone_fs_ = -1, saved_phone_ = -1;
    int own_vol_ = -1, own_num_ = 0, own_back_ = -1, phone_back_ = -1, wired_own_ = -1;
    int jack_vol_ = -1;
    bool lane_follows_ = false;
    bool clamped_ = false;
    int step_pct_ = (int)(tok::volume_stepDefault >> kFxBits);
    int max_ = fa::kMaxVolume;
    bool full_ = false, keep_ = false;
    int fs_ = fa::kFullScaleHigh;
    bool fs_present_ = false;
#ifndef FD_ALSA
    int64_t fill_hold_ = 0;
#endif
    ReplayGain rg_ = ReplayGain::Off;
    Normalization level_ = Normalization::Off;
    int32_t set_gain_[2] = {kLevelStart[0], kLevelStart[1]};
    Tube tube_ = Tube::Off;
    Bass bass_ = Bass::Off;
    bool dsee_ = false, fx_told_ = false;
#if FD_DEVCTL
    bool hush_ = false, blocked_ = false;
    int limit_ = -1;
    bool over_limit(int to, int from);
#else
    bool over_limit(int, int) const { return false; }
#endif
    DcPhase dc_phase_ = DcPhase::Off;
    Vinyl vinyl_ = Vinyl::Off;
    int xfade_s_ = 0;
    std::thread eq_th_;
    std::mutex eq_mu_;
    std::condition_variable eq_cv_;
    bool eq_want_[fa::kEqOuts] = {}, eq_on_[fa::kEqOuts] = {}, eq_moved_[fa::kEqOuts] = {};
    bool eq_quit_ = false, eq_building_ = false;
    int eq_last_ = 1;
    uint32_t eq_link_ = 0;
    EqProfileI eq_next_[fa::kEqOuts], eq_corr_[fa::kEqOuts];
    bool eq_corr_on_[fa::kEqOuts] = {}, eq_peaks_[fa::kEqOuts] = {};
    fa::EqSet* eq_ready_[fa::kEqOuts] = {};
    fa::EqPeaks eq_cache_[fa::kEqOuts], eq_alone_cache_[fa::kEqOuts], eq_pub_[fa::kEqOuts], eq_pub_alone_[fa::kEqOuts];
    fa::EqProfile eq_scan_set_[fa::kEqOuts], eq_scan_alone_[fa::kEqOuts];
    bool eq_stale_[fa::kEqOuts] = {}, eq_alone_stale_[fa::kEqOuts] = {}, eq_scanning_ = false;
    std::atomic<uint32_t> eq_gen_[fa::kEqOuts] = {};
    uint32_t eq_applied_ = 0;
    uint32_t shot_eq_cap_ = 0;
    int shot_eq_trim_ = 0;
    bool held_shot_ = false;
    std::atomic<bool> eq_busy_{false};
    uint32_t rate_ = 0, rate_key_ = 0, last_key_ = 0;
    uint32_t lost_key_ = 0, lost_rate_ = 0;
    uint64_t lost_frame_ = 0, lost_stamp_ = 0;
    uint32_t live_tok_ = 0, live_frames_ = 0, live_ended_ = 0, lane_ended_ = 0;
    int out_seen_ = -1;
    uint32_t rerenders_seen_ = 0, fades_ = 0, fade_in_seen_ = 0;
    bool fading_seen_ = false;
    fa::OutFormat out_format_ = fa::OutFormat::S16;
    bool out_dop_ = false;
    bool dop_ = false, dop_route_ = false, mix_scope_ = false;
    DsdOutput dsd_output_ = DsdOutput::Dop;
    int port_sent_ = -1, jack_port_ = board::kOutputPortPcm;
    bool usb_ = false;
    int wired_vol_ = -1, wired_fs_ = fa::kFullScaleHigh, usb_vol_ = -1;
    bool fixed_ = false, line_ = false, line_ask_ = false, line_pass_ = false, line_muted_ = false,
         line_live_ask_ = false, line_play_ = false, line_plug_ = false, lane_mute_ = false,
         line_in_ = true, line_dry_ = false, line_watched_ = false, hot_ = false;
    uint32_t rng_ = 1;
    uint32_t saved_rev_ = 0;
    bool queue_saved_ = false, queue_gone_ = false, cut_end_ = false;
    mutable uint32_t home_rev_ = ~0u, home_n_ = 0;
    mutable bool home_area_ = false, home_other_ = false, home_station_ = false;
    Home saved_home_ = Home::Card;
    bool home_due_ = false;
    uint32_t area_rev_ = ~0u, rest_rev_ = 0, area_key_ = 0, rest_key_ = 0;
    uint64_t area_pos_ = 0, rest_pos_ = 0;
    bool area_tried_ = true, rest_ = false;
    std::shared_ptr<Build> build_, job_;
    std::shared_ptr<Append> append_, append_job_;
    std::vector<Garbage> garbage_;
    std::atomic<uint32_t> freed_{0};
    std::shared_ptr<PathsJob> paths_, paths_job_;
    std::vector<std::string> drops_;
    bool paths_posted_ = false, paths_let_ = false, head_ = true;
    uint32_t rows_rev_ = 0;
    int64_t paths_bind_ = -1, paths_bind_us_ = -1;
    fa::PlayState frozen_;
    uint32_t kept_rev_ = 0;
    std::vector<Held> adds_;
    uint32_t gen_ = 0, done_gen_ = 0, arm_gen_ = 0;
    Commit done_ = Commit::Dropped;
    bool want_ = false, batch_ = false, adopt_ = false;
    int build_fd_ = -1;
    std::thread build_th_;
    std::mutex build_mu_;
    std::condition_variable build_cv_;
    bool build_quit_ = false, hold_builds_ = false;
    std::atomic<pid_t> build_tid_{0};
    std::function<void()> build_hook_;
    std::function<void(const std::atomic<bool>&)> append_hook_;
    std::function<void()> start_hook_;
    std::function<void(bool)> art_hold_fn_;
    uint64_t art_seq_ = 0;
    int art_restoring_ = 0;
    bool art_on_ = false, art_keep_ = false;
    int64_t art_keep_at_ = -1, start_push_us_ = -1, start_open_us_ = -1, start_up_us_ = -1, start_pushed_up_us_ = -1;
    uint32_t start_asked_ = 0;
    bool asking_ = false;
    std::vector<fa::EngineEvent> held_fails_;
    int64_t start_bind_us_ = -1, post_up_us_ = -1, post_bind_us_ = -1, post_cap_ = -1;
    BindStamp start_stamp_, post_stamp_;
    bool start_post_ = false, post_due_ = false, post_refused_ = false, jack_out_ = false, through_gone_ = false;
    std::string through_unread_;
    uint32_t guards_seen_ = 0;
    const char* post_why_ = "";
    int start_ms_[8] = {}, start_n_ = 0;
    uint32_t start_key_ = 0;
    int start_allow_ = 0;
    bool start_opened_ = false, start_failed_ = false, start_lost_ = false, start_wait_ = false;
    int start_lines_ = 0;
    int start_up_[3] = {-1, -1, -1};
    std::function<bool()> start_hold_;
    std::function<ThroughList()> through_list_;
    bool cards_ = false, card_ready_ = false, first_ = true, stashed_ = false, legacy_on_ = false;
    bool restore_open_ = false;
    Resume resume_ = Resume::Position;
    fa::PlayState stash_, legacy_;
    uint64_t state_seq_ = 0;
    std::string state_rest_;
    int64_t now_ = 0, last_save_ = 0, touched_ = -1, idle_pos_ = 0, idle_at_ = 0;
    uint32_t lost_done_ = 0, press_word_ = 0, word_seq_ = 0;
    const char* paused_by_ = "start";
    uint32_t word_raw_[2] = {};
    std::function<int64_t()> shot_now_;
    std::vector<int64_t> shot_durs_;
    fa::Session::Status last_status_ = fa::Session::Status::Stopped;
    std::vector<PlayEdge> edges_;
    uint32_t starts_ = 0;
    Fails fails_;
    std::vector<uint32_t> fail_keys_;
    bool fail_edge_ = true;
    std::function<int64_t()> boot_;
    std::function<void()> ahead_;
    int64_t edge_at_ = 0;
    std::function<void()> eq_hook_, eq_scan_hook_, lost_hook_;
    std::string eq_owner_[fa::kEqOuts];
    bool eq_owned_ = false;
    bool eq_unlisted_[fa::kEqOuts] = {};
    std::vector<std::shared_ptr<const fa::Mp3Index>> idx_;
    std::vector<fa::Mp3Index> idx_new_;
    std::vector<fa::FileKey> idx_miss_, idx_used_;
    uint64_t idx_job_ = 0;
    std::vector<LoudRec> loud_;
    std::string loud_dir_;
    bool loud_dirty_ = false;
    int64_t loud_saved_ = 0;
    std::shared_ptr<LoudPass> pass_;
    std::string pass_dir_;
    std::unordered_set<uint64_t> pass_failed_;
    bool pass_on_ = false, pass_held_ = false, pass_late_ = false;
    uint32_t pass_none_ = 0, pass_done_ = 0, pass_fails_ = 0;
    int64_t pass_from_ = 0, pass_stop_ms_ = 0;
};

}
