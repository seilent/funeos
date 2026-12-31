#include "player.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <unistd.h>

#include "../audio/src/decoder.h"
#include "../audio/src/dsdrate.h"
#include "../audio/src/state.h"
#include "../board/board.h"
#include "../core/clock.h"
#include "../core/fx.h"
#include "../core/ifaces.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/plat.h"
#include "../lib/cards.h"
#include "../lib/fileframe.h"
#include "../lib/m3u.h"
#include "../lib/persist.h"
#include "../lib/playlists.h"
#include "../lib/scan.h"
#include "../lib/tags.h"
#include "../lib/util.h"
#include "marks.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr uint32_t kUnresolved = 0xFFFFFFFEu;
constexpr int64_t kRestartMs = 3000;
constexpr int64_t kSaveEveryMs = 10000;
constexpr int64_t kTouchSaveMs = 500;
constexpr size_t kEdgesKept = 16;
constexpr int kBuildNice = 10;
constexpr int64_t kEqRowMs = 300;
constexpr uint32_t kHeadMin = 512;
constexpr int64_t kArtDrainMs = 100;
constexpr int64_t kStartCapMs = 1500;
constexpr int64_t kArtKeepMs = 1000;
constexpr int64_t kTailWaitMs = 1000;
constexpr size_t kIdxKept = 17;
constexpr int64_t kStepBackMs = 5000;
constexpr int64_t kStepAfterMs = 600000;
constexpr int kGainCap = 1200;
constexpr int64_t kLoudSaveMs = 60000;
constexpr int64_t kJackWaitMs = 2000;
constexpr int kHeadsetStartPercent = 30;
std::vector<uint8_t> bytes(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }

bool book_state(const fa::PlayState& st)
{
    return books_on() && st.index < st.entry_origin.size() && st.entry_origin[st.index] < st.origins.size() &&
           is_book_origin(st.origins[st.entry_origin[st.index]]);
}

}

bool wall_year_ok(int64_t wall)
{
    std::tm w{};
    time_t ws = (time_t)wall;
    gmtime_r(&ws, &w);
    return w.tm_year + 1900 >= (tok::settings_clockYearMin >> kFxBits);
}

namespace {

int64_t thread_ns() { return fa::Engine::clock_ns(CLOCK_THREAD_CPUTIME_ID); }

void thread_use(int64_t& sys_us, int64_t& minflt)
{
    rusage u{};
    getrusage(RUSAGE_THREAD, &u);
    sys_us = (int64_t)u.ru_stime.tv_sec * 1000000 + u.ru_stime.tv_usec;
    minflt = u.ru_minflt;
}

fa::PlayState card_part(const fa::PlayState& st, const std::string& area)
{
    fa::PlayState out;
    size_t n = st.rows.size();
    std::vector<uint32_t> at(n, kNone);
    out.rows.share(st.rows);
    for (size_t i = 0; i < n; i++) {
        if (in_dir(area, st.rows.path(i)))
            continue;
        at[i] = (uint32_t)out.rows.size();
        out.rows.take(st.rows, i);
        if (st.entry_origin.size() == n)
            out.entry_origin.push_back(st.entry_origin[i]);
    }
    for (uint32_t o : st.order)
        if (o < n && at[o] != kNone)
            out.order.push_back(at[o]);
    out.origins = st.origins;
    out.rev = st.rev;
    for (size_t i = st.index; i < n; i++)
        if (at[i] != kNone) {
            out.index = at[i];
            break;
        }
    return out;
}

bool songs_gone(const fa::PlayState& st)
{
    if (st.rows.empty() || access(board::kUserArea, F_OK) != 0)
        return false;
    bool any = false;
    for (size_t i = 0; i < st.rows.size(); i++) {
        std::string p(st.rows.path(i));
        if (p.empty() || p[0] != '/' || m3u_is_lost(p))
            return false;
        if (!in_dir(board::kUserArea, p))
            continue;
        any = true;
        if (access(p.c_str(), F_OK) == 0 || (errno != ENOENT && errno != ENOTDIR))
            return false;
    }
    if (!any)
        return false;
    log_event("funeos: queue: none of the %zu songs of the internal storage's queue is there, not restored\n",
              st.rows.size());
    return true;
}

std::string crc_line(uint32_t c) { return std::to_string(c) + "\n"; }

std::string tail_crc(const std::vector<uint8_t>& b)
{
    uint32_t c = 0;
    if (b.size() >= 4)
        memcpy(&c, b.data() + b.size() - 4, 4);
    return crc_line(c);
}

void boot_secs(int64_t us, char* b, size_t n)
{
    if (us < 0)
        snprintf(b, n, "-1");
    else
        snprintf(b, n, "%lld.%04lld", (long long)(us / 1000000), (long long)(us / 100 % 10000));
}


template <class Remote>
bool fill_paths(const Snapshot& snap, const std::string& root, const std::vector<uint32_t>& tracks, Remote remote,
                std::vector<std::string>& paths, std::vector<fa::Span>& spans, std::vector<uint32_t>& rows)
{
    std::vector<uint8_t> ok;
    if (!snap.paths(tracks, paths, ok, nullptr, root + "/", board::kUserArea))
        return false;
    spans.reserve(tracks.size());
    for (size_t i = 0; i < tracks.size(); i++) {
        uint32_t t = tracks[i];
        if (const TrackView* v = remote(t)) {
            paths[i] = v->path;
            spans.push_back(fa::Span{});
            rows.push_back(t);
            continue;
        }
        spans.push_back(ok[i] ? fa::Span{snap.track(t).begin_ms, snap.track(t).end_ms} : fa::Span{});
        rows.push_back(ok[i] ? t : kNone);
    }
    return true;
}

bool read_songs(const Snapshot& snap, const std::string& root, const std::vector<uint32_t>& tracks, fa::Rows& songs,
                std::vector<uint8_t>& ok, const std::atomic<bool>* cancel)
{
    if (!snap.paths(
            tracks, [&songs](const std::vector<uint32_t>& lens) { songs.make(lens); },
            [&songs](uint32_t i, size_t len) { return songs.room(i, len); }, ok, cancel, root + "/",
            board::kUserArea))
        return false;
    for (size_t i = 0; i < tracks.size(); i++)
        if (ok[i])
            songs.set_span(i, fa::Span{snap.track(tracks[i]).begin_ms, snap.track(tracks[i]).end_ms});
        else
            songs.fail(i);
    return true;
}

template <class Remote>
bool fill_songs(const Snapshot& snap, const std::string& root, const std::vector<uint32_t>& tracks, Remote remote,
                fa::Rows& songs, std::vector<uint32_t>& rows, const std::atomic<bool>* cancel)
{
    std::vector<uint8_t> ok;
    if (!read_songs(snap, root, tracks, songs, ok, cancel))
        return false;
    rows.reserve(tracks.size());
    for (size_t i = 0; i < tracks.size(); i++) {
        const TrackView* v = remote(tracks[i]);
        if (v)
            songs.set(i, v->path, fa::Span{});
        rows.push_back(v || ok[i] ? tracks[i] : kNone);
    }
    return true;
}

fa::Repeat next_repeat(fa::Repeat r)
{
    return r == fa::Repeat::Off ? fa::Repeat::All : r == fa::Repeat::All ? fa::Repeat::One : fa::Repeat::Off;
}

int tube_steps(double ref, int applied)
{
    return (int)std::max(-4.0, std::min(4.0, std::round((ref - applied) / (2000.0 * std::log10(2.0)))));
}

bool loud_below(const LoudRec& r, uint64_t id) { return r.id < id; }

bool rg_tagged(const LibTrack& t) { return t.track_gain != kNoGain || t.album_gain != kNoGain; }

int32_t rec_gain(const LoudRec& r, int32_t target)
{
    if (r.lufs == fa::kLoudSilent)
        return 0;
    int lim = (int)std::floor(-2000.0 * std::log10((double)(r.peak ? r.peak : kPeakOne) / kPeakOne));
    return std::min({target - r.lufs, lim, kGainCap});
}

void log_loud(const std::string& path, int16_t lufs, uint16_t peak, uint32_t ms)
{
    if (lufs == fa::kLoudSilent)
        log_info("funeos: loudness %s: silent, %u ms\n", bt_masked(path).c_str(), ms);
    else
        log_info("funeos: loudness %s: %.2f LUFS, peak %.4f, %u ms\n", bt_masked(path).c_str(), lufs / 100.0,
                 (double)peak / kPeakOne, ms);
}

}

void keep_rows(PlayReq& r, const std::vector<uint8_t>& keep)
{
    std::vector<uint32_t> at(r.tracks.size(), kNone), tracks, order;
    std::vector<uint16_t> eo;
    uint32_t start = 0;
    for (uint32_t i = 0; i < r.tracks.size(); i++) {
        if (i == r.start)
            start = (uint32_t)tracks.size();
        if (i < keep.size() && !keep[i])
            continue;
        at[i] = (uint32_t)tracks.size();
        tracks.push_back(r.tracks[i]);
        if (i < r.entry_origin.size())
            eo.push_back(r.entry_origin[i]);
    }
    for (uint32_t o : r.order)
        if (o < at.size() && at[o] != kNone)
            order.push_back(at[o]);
    if (r.start >= at.size() || at[r.start] == kNone)
        r.start_ms = 0;
    r.tracks.swap(tracks);
    r.start = r.tracks.empty() ? 0 : std::min<uint32_t>(start, (uint32_t)r.tracks.size() - 1);
    r.order.swap(order);
    if (!r.entry_origin.empty())
        r.entry_origin.swap(eo);
}

int snap_volume(int n, int dir)
{
    n = std::clamp(n, 0, fa::kMaxVolume);
    if constexpr (board::kVolumeCurve) {
        int s = volume_percent(n);
        if (kVolumeSteps[(size_t)s] == n)
            return n;
        return kVolumeSteps[(size_t)(dir > 0 || (dir == 0 && s == 0) ? s + 1 : s)];
    }
    return n;
}

int volume_step(int control, int detents, int pct)
{
    if constexpr (board::kVolumeCurve) {
        int v = snap_volume(control, detents);
        if (detents != 0 && v != std::clamp(control, 0, fa::kMaxVolume))
            return v;
    }
    int p = std::clamp(volume_percent(control) + detents * pct, 0, 100);
    int v = percent_volume(p);
    if (detents > 0 && v <= control)
        v = control + 1;
    if (detents < 0 && v >= control)
        v = control - 1;
    return std::clamp(v, 0, fa::kMaxVolume);
}

int scale_p(int n, int top)
{
    if constexpr (board::kVolumeCurve) {
        if (n <= 0)
            return 0;
        int p = 100;
        while (p > 1 && scale_n(p, top) > n)
            p--;
        int level = scale_n(p, top);
        while (p > 1 && scale_n(p - 1, top) == level)
            p--;
        return p;
    }
    return volume_percent(n);
}

int full_scale_n(int value)
{
    return value >= fa::kFullScaleHigh ? 0 : value == (int)OutputGain::Mid ? -12 : -24;
}

int under_gain(int n, int raise) { return n > 0 ? std::max(1, n - raise) : n; }

int replay_gain(const LibTrack& t, ReplayGain mode)
{
    if (mode == ReplayGain::Off || t.depth == 1)
        return 0;
    bool album = mode == ReplayGain::Album ? t.album_gain != kNoGain : t.track_gain == kNoGain;
    int g = album ? t.album_gain : t.track_gain;
    int peak = album ? t.album_peak : t.track_peak;
    if (g == kNoGain)
        return 0;
    int lim = (int)std::floor(-2000.0 * std::log10((double)(peak ? peak : kPeakOne) / kPeakOne));
    return std::min({g, lim, kGainCap});
}

int replay_gain(const TrackView& t, ReplayGain mode)
{
    if (mode == ReplayGain::Off || t.dsd)
        return 0;
    bool album = mode == ReplayGain::Album ? t.album_gain != kNoViewGain : t.track_gain == kNoViewGain;
    int32_t g = album ? t.album_gain : t.track_gain;
    uint32_t peak = album ? t.album_peak : t.track_peak;
    if (g == kNoViewGain)
        return 0;
    int lim = peak ? (int)std::floor(-2000.0 * std::log10((double)peak / kViewPeakOne)) : 0;
    return std::min<int>({g, lim, kGainCap});
}

int tube_offset(const LibTrack& t, ReplayGain mode)
{
    bool album = mode == ReplayGain::Album ? t.album_gain != kNoGain : t.track_gain == kNoGain;
    int g = album ? t.album_gain : t.track_gain;
    return g == kNoGain ? fa::kTubeUntagged : tube_steps(g, replay_gain(t, mode));
}

int tube_offset(const TrackView& t, ReplayGain mode)
{
    bool album = mode == ReplayGain::Album ? t.album_gain != kNoViewGain : t.track_gain == kNoViewGain;
    int32_t g = album ? t.album_gain : t.track_gain;
    return g == kNoViewGain ? fa::kTubeUntagged : tube_steps(g, replay_gain(t, mode));
}

namespace {

fa::PcmFormat output_format(const LibTrack& t)
{
    fa::PcmFormat f;
    f.rate = t.rate;
    f.channels = t.codec == (uint8_t)Codec::Opus ? 2 : t.channels;
    switch ((Codec)t.codec) {
    case Codec::Mp3:
        f.bytes = fa::kMp3Bytes;
        break;
    case Codec::Aac:
    case Codec::Vorbis:
    case Codec::Opus:
        f.bytes = fa::kLossyBytes;
        break;
    default:
        if (t.depth > 1)
            f.bytes = t.codec == (uint8_t)Codec::Ape ? fa::ape_bytes(t.depth) : fa::pcm_bytes(t.depth);
        break;
    }
    return f;
}

}

bool album_continues(const LibTrack& a, const LibTrack& b, const char* title)
{
    return a.album == b.album && title && *title && strcmp(title, kUnknownAlbum) && a.disc_no == b.disc_no &&
           a.track_no && b.track_no == a.track_no + 1;
}

Player::Player(fa::Engine* eng, uint32_t seed) : eng_(eng), q_(seed), session_(eng, &q_), rng_(seed | 1)
{
    session_.set_gain([this](uint32_t row) { return gain_of(row); });
    session_.set_tube([this](uint32_t row) { return tube_of(row); });
    session_.set_gapless([this](uint32_t prev, uint32_t row) { return continues(prev, row); });
    session_.set_speed([this](uint32_t row) { return speed_of(row); });
    session_.set_resolve([this](uint32_t row) {
        resolve_owed(row);
        if (feed_ask_)
            feed_ask_(q_.path(row));
    });
    session_.set_index([this](uint32_t row) { return seek_index(row); });
    session_.set_exact([this](uint32_t row) {
        uint32_t a;
        return books_on() && chapter_of(track_of_row(row), a);
    });
    session_.set_loud([this](uint32_t row) { return loud_wanted(row); });
    session_.set_start_hook([this] {
        start_failed_ = start_lost_ = false;
        if (start_hook_)
            start_hook_();
    });
    session_.set_hold([this](uint32_t row) { return hold_row(row); });
    session_.set_cut([this](uint32_t row) { return station() || station_row(row) || (cut_ && is_phone(row)); });
    session_.set_rest([this](uint32_t row) { return station_row(row); });
    session_.set_jack([this](uint32_t row, bool paused) { return jack_row(row, paused); });
    remote_.set_held([this](RemoteHeld& h) { remote_held(h); });
    if (eng_)
        build_fd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
}

Player::~Player()
{
    {
        std::lock_guard<std::mutex> l(eq_mu_);
        eq_quit_ = true;
    }
    eq_cv_.notify_all();
    if (eq_th_.joinable())
        eq_th_.join();
    for (fa::EqSet* r : eq_ready_)
        delete r;
    if (build_)
        build_->cancel = true;
    if (append_)
        append_->cancel = true;
    if (paths_)
        paths_->cancel = true;
    {
        std::lock_guard<std::mutex> l(build_mu_);
        build_quit_ = true;
        job_.reset();
        append_job_.reset();
        paths_job_.reset();
    }
    build_cv_.notify_all();
    if (build_th_.joinable())
        build_th_.join();
    if (build_fd_ >= 0)
        close(build_fd_);
}

void Player::set_eq(int out, const EqProfileI* p, const EqProfileI* correction, bool peaks)
{
    if (out < 0 || out >= fa::kEqOuts)
        return;
    if (!eng_) {
        fa::EqProfile user, corr, both, alone;
        if (p)
            user = eq_to(*p);
        if (correction)
            corr = eq_to(*correction);
        fa::EqStages s = fa::combine_eq(correction ? &corr : nullptr, p ? &user : nullptr, both, &eq_cache_[out]);
        if (p && correction)
            fa::combine_eq(&corr, nullptr, alone);
        std::unique_lock<std::mutex> l(eq_mu_);
        eq_mark(out, both, s, p && correction && peaks ? &alone : nullptr, peaks);
        while (eq_scan(l)) {
        }
        return;
    }
    {
        std::lock_guard<std::mutex> l(eq_mu_);
        eq_on_[out] = p != nullptr;
        if (p)
            eq_next_[out] = *p;
        eq_corr_on_[out] = correction != nullptr;
        if (correction)
            eq_corr_[out] = *correction;
        eq_peaks_[out] = peaks;
        eq_want_[out] = true;
    }
    eq_busy_ = true;
    if (!eq_th_.joinable()) {
        eq_th_ = std::thread([this] { eq_run(); });
        pthread_setname_np(eq_th_.native_handle(), "fd-eq");
    }
    eq_cv_.notify_all();
}

bool Player::eq_peaks(int out, uint32_t& gen, fa::EqPeaks& set, fa::EqPeaks& alone)
{
    if (out < 0 || out >= fa::kEqOuts || eq_gen_[out].load() == gen)
        return false;
    std::lock_guard<std::mutex> l(eq_mu_);
    gen = eq_gen_[out].load();
    set = eq_pub_[out];
    alone = eq_pub_alone_[out];
    return true;
}

bool Player::eq_pending(int out)
{
    if (!eng_ || out < 0 || out >= fa::kEqOuts)
        return false;
    std::lock_guard<std::mutex> l(eq_mu_);
    return eq_unlisted_[out] || eq_want_[out] || (eq_building_ && eq_last_ == out) || eq_ready_[out];
}

bool Player::eq_ready_for(int out, const std::string& owner)
{
    if (out < 0 || out >= fa::kEqOuts)
        return true;
    return !eq_pending(out) && (!eq_owned_ || eq_owner_[out] == owner);
}

void Player::set_eq_owner(int out, const std::string& owner)
{
    if (out < 0 || out >= fa::kEqOuts)
        return;
    eq_owned_ = true;
    if (eq_owner_[out] == owner)
        return;
    eq_owner_[out] = owner;
    std::lock_guard<std::mutex> l(eq_mu_);
    eq_moved_[out] = true;
}

void Player::set_eq_link(uint32_t rate)
{
    constexpr int o = int(fa::EqOut::Pipe);
    std::lock_guard<std::mutex> l(eq_mu_);
    if (rate == eq_link_)
        return;
    eq_link_ = rate;
    if (!eq_on_[o] && !eq_corr_on_[o])
        return;
    eq_moved_[o] = true;
    eq_want_[o] = true;
    eq_busy_ = true;
    eq_cv_.notify_all();
}

void Player::set_eq_unlisted(int out, bool on)
{
    if (out < 0 || out >= fa::kEqOuts)
        return;
    eq_unlisted_[out] = on;
}

void Player::wait_dac_eq(bool on)
{
    if (eng_)
        eng_->gate_dac_eq(on);
}

bool Player::dac_playing() const
{
    if (!eng_)
        return playing();
    return (playing() || eng_->live_owner() != 0) && eng_->next_dac() && !eng_->output_held();
}

int Player::snap(int n, bool dac) const
{
    if (!board::kVolumeCurve || (headset() && !dac))
        return snap_volume(n, 0);
    n = std::clamp(n, 0, fa::kMaxVolume);
    int at = n ? scale_n(scale_p(n, max_), max_) : 0;
    return kVolumeHalves ? std::min(at, n) : at;
}

int Player::number_of(int n, int num) const
{
    return num >= 0 && num <= 100 && scale_n(num, max_) == n ? num : scale_p(n, max_);
}

void Player::lower_volume_now(int v, int64_t now)
{
    v = snap(v);
    if (mix_scope())
        lower_phone(v, v, now);
    if (v >= vol_)
        return;
    vol_ = v;
    clamped_ = false;
    touched_ = now;
    back_moved();
    if (!headset())
        keep_number();
    if (!eng_)
        return;
    if (lane_follows_)
        push_volume();
    eng_->lower_volume_now(vol_);
}

void Player::eq_run()
{
    pid_t tid = self_tid();
    int64_t ends[fa::kEqOuts] = {};
    int nice = 0;
    std::unique_lock<std::mutex> l(eq_mu_);
    for (;;) {
        if (eq_quit_)
            return;
        if (!eq_want_[0] && !eq_want_[1]) {
            if (!eq_scan(l))
                eq_cv_.wait(l, [this] { return eq_quit_ || eq_want_[0] || eq_want_[1]; });
            continue;
        }
        int o = eq_want_[1 - eq_last_] ? 1 - eq_last_ : eq_last_;
        eq_last_ = o;
        eq_want_[o] = false;
        eq_building_ = true;
        bool on = eq_on_[o], con = eq_corr_on_[o], peaks = eq_peaks_[o], moved = eq_moved_[o];
        eq_moved_[o] = false;
        EqProfileI p = eq_next_[o], c = eq_corr_[o];
        uint32_t link = o == int(fa::EqOut::Pipe) ? eq_link_ : 0;
        l.unlock();
        bool row = !moved && clock_ms(CLOCK_MONOTONIC) - ends[o] < kEqRowMs && !eng_->dac_eq_gated();
        if (nice != (row ? kBuildNice : 0)) {
            nice = row ? kBuildNice : 0;
            setpriority(PRIO_PROCESS, (id_t)tid, nice);
        }
        if (eq_hook_)
            eq_hook_();
        fa::EqProfile user = eq_to(p), corr = eq_to(c), both, alone;
        fa::EqStages s = fa::combine_eq(con ? &corr : nullptr, on ? &user : nullptr, both, &eq_cache_[o]);
        if (con && on)
            fa::combine_eq(&corr, nullptr, alone);
        fa::EqSet* set = fa::build_eq_set(on || con ? &both : nullptr, con && on ? &alone : nullptr, link,
                                          eng_->eq_splits());
        l.lock();
        eq_building_ = false;
        ends[o] = clock_ms(CLOCK_MONOTONIC);
        std::swap(set, eq_ready_[o]);
        eq_mark(o, both, s, con && on && peaks ? &alone : nullptr, peaks);
        l.unlock();
        uint64_t one = 1;
        ssize_t w = write(build_fd_, &one, sizeof one);
        (void)w;
        delete set;
        l.lock();
    }
}

void Player::eq_mark(int o, const fa::EqProfile& set, const fa::EqStages& s, const fa::EqProfile* alone, bool peaks)
{
    eq_stale_[o] = eq_alone_stale_[o] = false;
    if (s.two() || peaks) {
        if (eq_cache_[o].fits(set, s.two())) {
            eq_publish(o, eq_cache_[o], false);
        } else {
            eq_scan_set_[o] = set;
            eq_stale_[o] = true;
        }
    }
    if (!alone)
        return;
    if (eq_alone_cache_[o].fits(*alone, false)) {
        eq_publish(o, eq_alone_cache_[o], true);
    } else {
        eq_scan_alone_[o] = *alone;
        eq_alone_stale_[o] = true;
    }
}

void Player::eq_publish(int o, const fa::EqPeaks& p, bool alone)
{
    fa::EqPeaks& to = alone ? eq_pub_alone_[o] : eq_pub_[o];
    if (to == p)
        return;
    to = p;
    eq_gen_[o]++;
}

bool Player::eq_scan(std::unique_lock<std::mutex>& l)
{
    int o = 0;
    while (o < fa::kEqOuts && !eq_stale_[o] && !eq_alone_stale_[o])
        o++;
    if (o == fa::kEqOuts)
        return false;
    bool alone = !eq_stale_[o];
    (alone ? eq_alone_stale_ : eq_stale_)[o] = false;
    fa::EqProfile set = alone ? eq_scan_alone_[o] : eq_scan_set_[o];
    eq_scanning_ = true;
    l.unlock();
    if (eq_scan_hook_)
        eq_scan_hook_();
    fa::EqPeaks p;
    fa::eq_scan_peaks(set, false, p);
    l.lock();
    eq_scanning_ = false;
    (alone ? eq_alone_cache_ : eq_cache_)[o] = p;
    eq_publish(o, p, alone);
    return true;
}

void Player::attach(Persist* persist, const std::string& data_dir, const std::string& root)
{
    persist_ = persist;
    dir_ = data_dir;
    root_ = root;
}

namespace {

int old_snap(int n, int top)
{
    if (!board::kVolumeCurve || n <= 0)
        return std::max(0, n);
    int p = 100;
    while (p > 1 && old_scale_n(p, top) > n)
        p--;
    return old_scale_n(p, top);
}

}

void Player::start_volume(bool headphones, int power_level, int power_number, int max_pct, int gain)
{
    max_ = percent_volume(max_pct);
    if (host_) {
        max_pct_ = max_pct;
        vol_ = scale_n(num_, max_);
        return;
    }
    int v = -1, at = -1, num = -1, jack = -1;
    bool kept = false;
    bool saved = fa::load_volume(dir_, v, at, &num, &headset_vol_, &kept, &jack, &usb_vol_);
    if (headset_vol_ >= fa::kMaxVolume && !kept) {
        headset_vol_ = percent_volume(kHeadsetStartPercent);
        if (v >= fa::kMaxVolume) {
            v = headset_vol_;
            num = -1;
        }
        log_event("funeos: headphone volume saved at 100 %% by an older version, starts at %d %%\n",
                  kHeadsetStartPercent);
    }
    if (jack < 0 && saved && (v == headset_vol_ || v == old_snap(std::min(headset_vol_, max_), max_)))
        jack = fa::kSafeVolume;
    if (jack >= 0)
        v = std::min(v, jack);
    levels_ = fa::load_levels(dir_);
    levels_wrote_ = fa::encode_levels(levels_);
    if (!levels_.empty() && headset_vol_ >= 0)
        levels_[0].volume = std::min(levels_[0].volume, headset_vol_);
    bool fixed = power_level > 0;
    if (fixed) {
        v = power_level;
        level_top_ = std::max(v, percent_volume(1));
        num = power_number;
    } else if (!saved) {
        v = fa::kSafeVolume;
    }
    int eff = has_full_scale() ? gain : fa::kFullScaleHigh;
    int ref = fixed ? gain : at < 0 ? fa::kFullScaleHigh : at;
    int lower = full_scale_n(eff) - full_scale_n(ref);
    if (board::kHasFullScale && (saved || fixed) && lower > 0) {
        v = under_gain(snap(v), lower);
        touched_ = now_;
        fprintf(stderr, "funeos: volume lowered %d for gain %s (set at %s)\n", lower, gain_word((OutputGain)eff),
                gain_word((OutputGain)ref));
    }
    bool known = (saved || fixed) && headphones;
    saved_vol_ = snap(std::min(v, max_));
    saved_num_ = number_of(saved_vol_, num);
    vol_ = snap(std::min(known ? v : std::min(v, fa::kSafeVolume), max_));
    num_ = number_of(vol_, vol_ == saved_vol_ ? saved_num_ : -1);
    clamped_ = vol_ < saved_vol_;
    fs_ = eff;
    if constexpr (board::kHybrid) {
        int pv = -1, pg = -1;
        if (saved && fa::load_phone(dir_, pv, pg)) {
            phone_wrote_ = pv;
            phone_fs_ = pg;
            int step = full_scale_n(eff) - full_scale_n(pg >= 0 ? pg : at < 0 ? fa::kFullScaleHigh : at);
            if (board::kHasFullScale && step > 0)
                pv = under_gain(snap(pv), step);
            if (fixed)
                pv = std::min(pv, v);
            int full = snap(std::min(pv, max_));
            phone_vol_ = snap(std::min(known ? pv : std::min(pv, fa::kSafeVolume), max_));
            phone_num_ = number_of(phone_vol_, -1);
            saved_phone_ = phone_vol_ < full ? full : -1;
        }
    }
    if (eng_) {
        eng_->set_dac_cap(max_);
        eng_->set_volume(vol_, true);
        eng_->set_full_scale(fs_);
    }
    const char* from = fixed ? "fixed" : saved ? "saved" : "stock";
    if (known)
        log_event("funeos: volume %d (%s, max %d)\n", vol_, from, max_);
    else
        log_event("funeos: volume %d (%s, clamped to %d, max %d)\n", vol_, from, snap(fa::kSafeVolume), max_);
}

void Player::start_jack_in()
{
    if (saved_phone_ >= 0)
        set_phone_to(saved_phone_, -1);
    if (!clamped_)
        return;
    vol_ = saved_vol_;
    num_ = saved_num_;
    clamped_ = false;
    push_volume();
    log_event("funeos: volume %d (jack in after the start)\n", vol_);
}

void Player::audio_up()
{
    if (!has_full_scale() && fs_ != fa::kFullScaleHigh)
        set_full_scale(fa::kFullScaleHigh);
}

void Player::set_max_volume(int pct)
{
    max_pct_ = pct;
    if (host_)
        return;
    int was = max_;
    max_ = percent_volume(pct);
    if (eng_)
        eng_->set_dac_cap(max_);
    if (clamped_) {
        saved_vol_ = std::min(saved_vol_, volume_cap());
        saved_num_ = number_of(saved_vol_, saved_num_);
    }
    if (vol_ > volume_cap())
        set_volume(max_, now_);
    if (max_ != was && !headset())
        keep_number();
    own_vol_ = std::min(own_vol_, volume_cap());
    own_num_ = own_vol_ < 0 ? 0 : number_of(own_vol_, own_num_);
    own_back_ = own_back_ < 0 ? -1 : std::min(own_back_, volume_cap());
    phone_back_ = phone_back_ < 0 ? -1 : std::min(phone_back_, volume_cap());
    if (saved_phone_ > volume_cap())
        saved_phone_ = volume_cap();
    if (phone_vol_ > volume_cap()) {
        int kept = saved_phone_;
        set_phone_to(volume_cap(), phone_num_);
        saved_phone_ = kept;
        touched_ = now_;
    } else if (max_ != was && phone_vol_ >= 0) {
        phone_num_ = number_of(phone_vol_, phone_num_);
    }
}

void Player::set_full_range(bool on, bool keep)
{
    bool was = headset();
    if (!was && (on || keep)) {
        jack_vol_ = jack_level();
        if (usb_ && !clamped_)
            usb_vol_ = vol_;
    }
    full_ = on;
    keep_ = keep;
    if (clamped_ && !keep) {
        saved_vol_ = std::min(saved_vol_, volume_cap());
        saved_num_ = number_of(saved_vol_, saved_num_);
    }
    if (!keep && vol_ > volume_cap())
        set_volume(max_, now_);
    if (was && !headset()) {
        keep_number();
        if (usb_ && usb_vol_ >= 0)
            set_volume(std::min(vol_, usb_vol_), now_, true);
    }
}

void Player::set_filter(int value)
{
    if (eng_)
        eng_->set_filter(value);
}

void Player::set_full_scale(int value)
{
    if (!has_full_scale())
        value = fa::kFullScaleHigh;
    if (value == fs_)
        return;
    int raise = full_scale_n(value) - full_scale_n(fs_);
    if (raise > 0) {
        bool held = clamped_;
        set_volume(under_gain(vol_, raise), now_);
        if (held) {
            saved_vol_ = under_gain(saved_vol_, raise);
            saved_num_ = number_of(saved_vol_, saved_num_);
            clamped_ = true;
        }
        own_vol_ = under_gain(own_vol_, raise);
        jack_vol_ = under_gain(jack_vol_, raise);
        back_moved();
        if (phone_vol_ >= 0) {
            int kept = saved_phone_ >= 0 ? snap(under_gain(saved_phone_, raise)) : -1;
            set_phone_to(snap(under_gain(phone_vol_, raise)), phone_num_);
            saved_phone_ = kept;
        }
    }
    fs_ = value;
    touched_ = now_;
    if (eng_)
        eng_->set_full_scale(fs_);
}

void Player::set_balance(int half_db)
{
    if (eng_)
        eng_->set_balance(half_db);
}

static_assert((int)Crossfeed::Strong == fa::kXfeedPresets, "the CROSSFEED values and the engine presets differ");
static_assert(kEqOutputs == fa::kEqOuts, "the EQ outputs and the engine EQ outputs differ");

void Player::set_crossfeed(Crossfeed c)
{
    if (eng_)
        eng_->set_crossfeed((int)c);
}

static_assert((int)Tube::High == fa::kTubeDrives, "the TUBE values and the engine drives differ");

void Player::set_tube(Tube t)
{
    bool was = tube_ != Tube::Off;
    tube_ = t;
    if (!eng_)
        return;
    eng_->set_tube((int)t);
    if ((rg_ == ReplayGain::Off || !loud_.empty()) && was != (t != Tube::Off))
        session_.regain();
}

static_assert((int)Bass::Plus == fa::kBassModes, "the FBASS values and the engine modes differ");

void Player::set_bass(Bass b)
{
    if (b == bass_ || !eng_)
        return;
    bass_ = b;
    eng_->set_bass((int)b);
    log_event("funeos: fbass %s\n", b == Bass::Off ? "off" : b == Bass::On ? "on" : "plus");
}

bool Player::bass_quiet(bool headset_volume) const
{
    return host_ || (!usb_ && (eng_ && !eng_->next_dac() ? headset_volume : fixed_));
}

void Player::set_effects(bool dsee, DcPhase dc, Vinyl vinyl)
{
    if ((dsee == dsee_ && dc == dc_phase_ && vinyl == vinyl_) || !has_fx())
        return;
    dsee_ = dsee;
    dc_phase_ = dc;
    vinyl_ = vinyl;
    eng_->set_fx({dsee, (uint8_t)dc, (uint8_t)vinyl});
    log_event("funeos: dsee hx %s, dc phase %d, vinyl %d\n", dsee ? "on" : "off", (int)dc, (int)vinyl);
}

bool Player::take_fx_failed()
{
    bool was = std::exchange(fx_told_, fx_failed());
    return fx_told_ && !was;
}

static_assert(kWidths[0] == fa::kWidthOff, "STEREO WIDTH OFF and the engine bypass differ");

void Player::set_width(int percent)
{
    if (eng_)
        eng_->set_width(percent);
}

void Player::set_replaygain(ReplayGain mode)
{
    if (mode == rg_)
        return;
    rg_ = mode;
    if (eng_)
        session_.regain();
}

void Player::set_level(Normalization level)
{
    if (level == level_)
        return;
    level_ = level;
    if (eng_)
        session_.regain();
}

int32_t Player::level_gain(const LibTrack& t) const
{
    if (level_ == Normalization::Off || rg_tagged(t) || t.depth == 1)
        return 0;
    int l = (int)level_ - 1;
    const LoudRec* r = find_loud(t.id);
    return r && r->dur_ms == t.dur_ms ? rec_gain(*r, kLevelTarget[l]) : set_gain_[l];
}

int32_t Player::gain_of(uint32_t row) const
{
    if (rg_ == ReplayGain::Off && level_ == Normalization::Off)
        return 0;
    uint32_t t = track_of_row(row);
    if (const TrackView* v = remote_.get(t))
        return rg_ == ReplayGain::Off ? 0 : replay_gain(*v, rg_);
    if (t == kNone || !snap_ || t >= snap_->tracks())
        return 0;
    const LibTrack& tr = snap_->track(t);
    return rg_tagged(tr) || tr.depth == 1 ? replay_gain(tr, rg_) : level_gain(tr);
}

int32_t Player::tube_ref(const LibTrack& t) const
{
    const LoudRec* r = find_loud(t.id);
    return r && r->dur_ms == t.dur_ms && r->lufs != fa::kLoudSilent ? -1800 - r->lufs : kTubeQuietRef;
}

int8_t Player::tube_of(uint32_t row) const
{
    if (rg_ == ReplayGain::Off && tube_ == Tube::Off)
        return fa::kTubeUntagged;
    uint32_t t = track_of_row(row);
    if (const TrackView* v = remote_.get(t))
        return int8_t(tube_offset(*v, rg_));
    if (t == kNone || !snap_ || t >= snap_->tracks())
        return fa::kTubeUntagged;
    const LibTrack& tr = snap_->track(t);
    if (tube_ == Tube::Off || rg_tagged(tr) || tr.depth == 1)
        return int8_t(tube_offset(tr, rg_));
    return int8_t(tube_steps(tube_ref(tr), level_gain(tr)));
}

bool Player::loud_wanted(uint32_t row) const
{
    if (level_ == Normalization::Off)
        return false;
    uint32_t t = track_of_row(row);
    if (t == kNone || remote_track(t) || !snap_ || t >= snap_->tracks())
        return false;
    const LibTrack& tr = snap_->track(t);
    const LoudRec* r = find_loud(tr.id);
    return !rg_tagged(tr) && tr.depth != 1 && (!tr.dur_ms || tr.dur_ms >= 400) && !(r && r->dur_ms == tr.dur_ms);
}

void Player::set_crossfade(int seconds)
{
    seconds = std::max(0, seconds);
    if (seconds == xfade_s_)
        return;
    bool was = xfade_s_ > 0;
    xfade_s_ = seconds;
    if (!eng_)
        return;
    eng_->set_crossfade((uint32_t)seconds * 1000);
    if (was != (seconds > 0))
        requeue();
}

bool Player::dop_wanted() const
{
    return board::kDop && dop_route_ && dsd_output_ == DsdOutput::Dop && !mix_scope_ && !usb_;
}

bool Player::set_dop(bool on)
{
    dop_route_ = on;
    return apply_dop();
}

bool Player::set_mix_scope(bool on, bool stays)
{
    if constexpr (!board::kHybrid) {
        (void)on;
        (void)stays;
        return false;
    } else {
        if (on == mix_scope_)
            return false;
        uint64_t at = eng_ ? session_.position() : 0;
        uint32_t rate = eng_ ? session_.position_rate() : 0;
        uint32_t was = file_rate();
        if (!rate)
            rate = was;
        mix_scope_ = on;
        if (!eng_)
            return false;
        eng_->set_mix_scope(on);
        if (on && !host_) {
            if (phone_vol_ < 0) {
                phone_vol_ = vol_;
                phone_num_ = percent();
                saved_phone_ = clamped_ ? saved_vol_ : -1;
            } else if (eng_->live_owner()) {
                phone_from_music(false, now_);
            }
            lane_follows_ = false;
            push_phone();
            log_event("funeos: two levels on, music N %d, phone N %d\n", vol_, phone_vol_);
        } else if (!on && !host_) {
            lane_follows_ = stays && eng_->live_owner() && !eng_->sole_owner();
            if (lane_follows_)
                push_volume();
            else
                eng_->set_phone_level(-1);
            log_event("funeos: two levels off, N %d\n", vol_);
        }
        if (!on) {
            bool d = dop_wanted();
            if (d != dop_) {
                dop_ = d;
                eng_->set_dop(d);
            }
            if (std::exchange(lane_mute_, false)) {
                push_live_gain();
                if (!line_muted_)
                    eng_->mute_line(true);
                line_muted_ = true;
            }
            if (!q_.empty())
                requeue();
            return false;
        }
        if (apply_dop())
            return true;
        fa::Session::Status st = session_.status();
        if (st == fa::Session::Status::Stopped || session_.yielded() || q_.empty())
            return false;
        uint32_t now = file_rate();
        if (now == was && now <= board::kMixRateMax && (!now || now >= 44100)) {
            requeue();
            return false;
        }
        start_drop("new");
        session_.play_slot(q_.current_slot(), at, st == fa::Session::Status::Paused, rate);
        rate_key_ = 0;
        return true;
    }
}

void Player::push_volume()
{
    if (!eng_)
        return;
    if constexpr (board::kHybrid)
        if (lane_follows_)
            eng_->set_phone_level(vol_);
    eng_->set_volume(vol_, true);
}

void Player::push_phone()
{
    if constexpr (board::kHybrid)
        if (eng_ && mix_scope_)
            eng_->set_phone_level(phone_vol_);
}

void Player::lower_phone(int n, int saved, int64_t now)
{
    if (phone_vol_ < 0 || (phone_vol_ <= n && saved_phone_ <= saved))
        return;
    int kept = std::min(saved_phone_, saved);
    set_phone_to(std::min(phone_vol_, n), phone_num_);
    saved_phone_ = kept > phone_vol_ ? kept : -1;
    touched_ = now;
}

void Player::phone_from_music(bool heard, int64_t now)
{
    if (phone_vol_ < 0)
        return;
    if (heard && phone_vol_ != vol_) {
        int kept = saved_phone_;
        set_phone_to(vol_, percent());
        saved_phone_ = kept;
        touched_ = now;
    }
    lower_phone(vol_, clamped_ ? saved_vol_ : vol_, now);
}

void Player::set_phone_to(int n, int num)
{
    phone_vol_ = n;
    phone_num_ = number_of(n, num);
    saved_phone_ = -1;
    push_phone();
}

void Player::music_from_phone(int64_t now)
{
    if (phone_vol_ < 0 || host_ || headset())
        return;
    bool held = clamped_;
    if (vol_ > phone_vol_)
        set_volume(phone_vol_, now);
    back_moved();
    if (!held)
        return;
    saved_vol_ = std::min(saved_vol_, std::max(phone_vol_, saved_phone_));
    saved_num_ = number_of(saved_vol_, saved_num_);
    clamped_ = saved_vol_ > vol_;
    touched_ = now;
}

void Player::own_start(int64_t now)
{
    own_back_ = phone_back_ = -1;
    if (own_vol_ < 0 || own_vol_ >= vol_ || volume_fixed())
        return;
    set_volume(own_vol_, now);
    num_ = number_of(vol_, own_num_);
}

void Player::mix_left(bool music, int64_t now)
{
    if (!music && phone_vol_ >= 0 && phone_vol_ != vol_)
        set_number(phone_number(), now);
    (music ? phone_back_ : own_back_) = vol_;
    touched_ = now;
}

void Player::own_edge(bool music, bool phone, int64_t now)
{
    if (own_back_ != vol_)
        own_back_ = -1;
    if (phone_back_ != vol_)
        phone_back_ = -1;
    if (own_back_ >= 0 && music)
        own_start(now);
    if (phone_back_ >= 0 && phone) {
        phone_back_ = -1;
        music_from_phone(now);
    }
    if (own_vol_ < 0 || playing()) {
        own_vol_ = vol_;
        own_num_ = num_;
    }
}

void Player::lane_left()
{
    if constexpr (board::kHybrid) {
        if (!lane_follows_ || (eng_->live_owner() && !eng_->sole_owner()))
            return;
        lane_follows_ = false;
        eng_->set_phone_level(-1);
    }
}

void Player::push_live_gain()
{
    if constexpr (board::kHybrid)
        if (eng_)
            eng_->set_lane_gain(fa::MixLaneId::Live, lane_mute_ ? 0 : fa::kUnityGain);
}

bool Player::set_dsd_output(DsdOutput o)
{
    dsd_output_ = o;
    return apply_dop();
}

void Player::set_jack_output(JackOutput o)
{
    if (board::kOutputPortLine < 0 && board::kOutputPortCoax < 0)
        return;
    bool coax = o == JackOutput::Coax && board::kOutputPortCoax >= 0;
    bool line = o == JackOutput::Line && board::kOutputPortLine >= 0;
    bool to_line = line && !line_;
    fixed_ = coax || line;
    line_ = line;
    jack_port_ = coax ? board::kOutputPortCoax : line ? board::kOutputPortLine : board::kOutputPortPcm;
    int port = usb_ ? board::kOutputPortUsb : jack_port_;
    if (!eng_)
        return;
    if (line)
        line_dry();
    if (port != port_sent_) {
        if (to_line)
            line_pause();
        port_sent_ = port;
        eng_->set_port(port);
    }
    if (line)
        return;
    bool muted = line_muted();
    line_ask_ = line_live_ask_ = line_play_ = line_pass_ = line_muted_ = line_plug_ = line_dry_ = false;
    if (muted)
        eng_->mute_line(false);
    if (std::exchange(lane_mute_, false))
        push_live_gain();
}

void Player::set_usb_out(bool in, int64_t now)
{
    if (board::kOutputPortUsb < 0 || usb_ == in)
        return;
    if (in) {
        wired_vol_ = headset() ? jack_vol_ : vol_;
        wired_own_ = own_vol_;
        wired_fs_ = fs_;
        if (usb_vol_ >= 0 && !headset())
            set_volume(std::min(vol_, usb_vol_), now, true);
    } else {
        if (!headset() && !clamped_)
            usb_vol_ = vol_;
        int raise = std::max(0, full_scale_n(fs_) - full_scale_n(wired_fs_));
        wired_own_ = under_gain(wired_own_, raise);
        wired_vol_ = under_gain(wired_vol_, raise);
        own_vol_ = std::min(own_vol_, wired_own_);
        own_num_ = own_vol_ < 0 ? 0 : number_of(own_vol_, own_num_);
    }
    usb_ = in;
    if (in)
        apply_dop();
    else if (wired_vol_ >= 0 && (!headset() || (eng_ && eng_->next_dac())))
        set_volume(std::min(vol_, wired_vol_), now, true);
    int port = in ? board::kOutputPortUsb : jack_port_;
    if (eng_ && port != port_sent_) {
        port_sent_ = port;
        eng_->set_port(port);
        if (!in && line_)
            line_pause();
    }
    if (!in)
        apply_dop();
}

bool Player::line_hold()
{
    bool hold = line_jack() && !playing() && !std::exchange(line_pass_, false);
    line_play_ = hold;
    line_ask_ = hold || (line_ask_ && line_live_ask_);
    if (board::kHybrid && !hold && mix_scope_ && line_muted_ && eng_) {
        line_muted_ = false;
        if (!line_plug_)
            line_unmute();
        lane_mute_ = true;
        push_live_gain();
    }
    return hold;
}

void Player::line_pause()
{
    if (!line_jack() || !eng_)
        return;
    if (playing() || will_play()) {
        pause();
        line_ask_ = line_play_ = true;
    } else if (eng_->live_owner()) {
        line_live();
    }
}

void Player::set_line_jack(bool in)
{
    line_in_ = in;
    if (eng_)
        line_dry();
}

void Player::set_line_watched(bool on)
{
    line_watched_ = on;
    if (eng_)
        line_dry();
}

bool Player::line_sounds(bool bridge) const
{
    return eng_ && line_jack() && line_in_ && !line_plug_ &&
           (playing() || will_play() || (eng_->live_owner() && !line_muted_) || bridge);
}

void Player::line_cut()
{
    if (!eng_)
        return;
    eng_->line_cut_seen();
    eng_->mute_line(line_muted());
}

void Player::line_dry()
{
    bool dry = board::kLineNeedsJack && line_ && (!line_in_ || !line_watched_);
    if (dry == line_dry_)
        return;
    line_dry_ = dry;
    if (dry)
        eng_->mute_line(true);
    else if (!line_muted_ && !line_plug_)
        eng_->mute_line(false);
}

void Player::line_plug(bool held)
{
    if (line_jack() && eng_ && (playing() || will_play() || held)) {
        line_plug_ = true;
        eng_->mute_line(true);
    }
    line_pause();
}

void Player::line_live()
{
    if (!line_jack() || !eng_)
        return;
    if (board::kHybrid && mix_scope_ && (playing() || will_play())) {
        lane_mute_ = true;
        push_live_gain();
    } else {
        if (!line_muted_)
            eng_->mute_line(true);
        line_muted_ = true;
    }
    if (!line_live_ask_)
        line_ask_ = line_live_ask_ = true;
}

void Player::line_phone_rest()
{
    if (!line_jack() || !eng_ || !eng_->live_owner())
        return;
    if (board::kHybrid && mix_scope_ && (playing() || will_play())) {
        lane_mute_ = true;
        push_live_gain();
    } else if (!line_muted_) {
        eng_->mute_line(true);
        line_muted_ = true;
    }
}

bool Player::line_stopped(bool next)
{
    if ((!line_jack() && !hot_) || !stopped() || session_.yielded())
        return false;
    int s = next ? q_.next_slot() : q_.prev_slot();
    if (s < 0 || !start_holds())
        return false;
    push_start((uint32_t)s, true, -1, false);
    return true;
}

void Player::line_free()
{
    if (eng_ && std::exchange(line_plug_, false) && !line_muted_)
        line_unmute();
}

void Player::line_keep()
{
    bool live = std::exchange(line_live_ask_, false) && std::exchange(line_muted_, false);
    if ((std::exchange(line_plug_, false) || live) && !line_muted_)
        line_unmute();
    if (std::exchange(lane_mute_, false))
        push_live_gain();
    if (!std::exchange(line_play_, false))
        return;
    if (build_) {
        Held h{Held::Resume};
        h.on = true;
        hold(std::move(h));
        return;
    }
    line_pass_ = true;
    resume();
    line_pass_ = false;
}

bool Player::apply_dop()
{
    bool on = dop_wanted();
    if (on == dop_)
        return false;
    uint64_t at = eng_ ? session_.position() : 0;
    uint32_t rate = eng_ ? session_.position_rate() : 0;
    if (!rate)
        rate = file_rate();
    dop_ = on;
    if (!eng_)
        return false;
    eng_->set_dop(on);
    fa::Session::Status st = session_.status();
    if (st == fa::Session::Status::Stopped || session_.yielded() || q_.empty())
        return false;
    if (!fa::dop_file(path())) {
        requeue();
        return false;
    }
    start_drop("new");
    session_.play_slot(q_.current_slot(), at, st == fa::Session::Status::Paused, rate);
    rate_key_ = 0;
    return true;
}

bool Player::continues(uint32_t prev, uint32_t row) const
{
    if (!xfade_s_)
        return false;
    if (prev == row)
        return true;
    uint32_t a = track_of_row(prev), b = track_of_row(row);
    if (remote_track(a) || remote_track(b)) {
        const TrackView* x = remote_.get(a);
        const TrackView* y = remote_.get(b);
        return x && y && !x->album.empty() && x->album != kUnknownAlbum && x->album == y->album &&
               x->album_artist == y->album_artist && x->disc_no == y->disc_no && x->track_no &&
               y->track_no == x->track_no + 1;
    }
    if (a == kNone || b == kNone || !snap_ || a >= snap_->tracks() || b >= snap_->tracks())
        return false;
    return follows(*snap_, a, b);
}

bool Player::follows(const Snapshot& s, uint32_t a, uint32_t b) const
{
    const LibTrack& x = s.track(a);
    const LibTrack& y = s.track(b);
    if (books_on() && x.kind && x.album == y.album)
        return true;
    return x.album < s.albums() && album_continues(x, y, s.str(s.album(x.album).title));
}

uint32_t Player::fade_ms(uint32_t slot, uint32_t next) const
{
    uint32_t ms = (uint32_t)xfade_s_ * 1000, a = track_at(slot), b = track_at(next);
    if (!eng_ || !ms || repeat() == fa::Repeat::One || !snap_ || a >= snap_->tracks() || b >= snap_->tracks() ||
        continues(row_at(slot), row_at(next)))
        return 0;
    const LibTrack& x = snap_->track(a);
    const LibTrack& y = snap_->track(b);
    fa::PcmFormat f = output_format(x), g = output_format(y);
    bool known = f.rate && f.channels && f.bytes;
    bool range = x.end_ms && x.path == y.path && x.end_ms == y.begin_ms;
    bool ape = x.codec == (uint8_t)Codec::Ape && y.codec == (uint8_t)Codec::Ape;
    bool stretched = fa::Stretch::fits(f, speed_of(row_at(slot))) || fa::Stretch::fits(g, speed_of(row_at(next)));
    return known && !range && !ape && !stretched && fa::joinable(f, g) && fa::fade_fits(x.dur_ms, ms) &&
                   fa::fade_fits(y.dur_ms, ms)
               ? ms
               : 0;
}

bool Player::restore(Resume mode)
{
    fa::PlayState st;
    frozen_.save = 0;
    if (cards_) {
        resume_ = mode;
        restore_open_ = eng_ && mode != Resume::Off;
        if (card_.empty())
            area_tried_ = false;
        std::vector<uint8_t> b;
        uint32_t rev = 0;
        if (eng_ && read_file(dir_ + "/state.json", b, 4096) &&
            fa::decode_state(std::string(b.begin(), b.end()), st, rev)) {
            q_.set_repeat(st.repeat);
            st.rev = rev;
            save_ = std::max(save_, st.save);
            legacy_ = std::move(st);
            legacy_on_ = access((dir_ + "/queue.bin").c_str(), F_OK) == 0;
        }
        return false;
    }
    if (!eng_)
        return false;
    art_restore(true);
    if (!fa::load_state(dir_, st)) {
        art_restore(false);
        return false;
    }
    if (mode == Resume::Off) {
        q_.set_repeat(st.repeat);
        q_.set_shuffle(st.shuffle);
        art_restore(false);
        return false;
    }
    if (mode == Resume::Track)
        st.position = 0;
    if (!st.rate && st.position && st.index < st.rows.size())
        st.rate = fa::dsd_pcm_file_rate(std::string(st.rows.path(st.index)));
    drop_paths();
    retire(kHeadMin);
    rows_.assign(st.rows.size(), kUnresolved);
    missing_.clear();
    bool playing = st.playing;
    uint32_t saved = st.save;
    save_ = std::max({save_, saved, marks_ ? marks_->books_save() : 0u});
    if (book_state(st)) {
        if (music_ < 0 && marks_)
            music_ = marks_->kept_repeat();
        st.repeat = fa::Repeat::Off;
    }
    start_drop("new");
    start_wait_ = true;
    session_.restore(std::move(st), true);
    queue_gone_ = false;
    if (mode == Resume::Position && !restore_book(saved)) {
        art_restore(false);
        return false;
    }
    link_rev_up();
    saved_rev_ = q_.rev();
    queue_saved_ = true;
    frozen_.index = q_.current_row();
    frozen_.position = session_.position();
    frozen_.rate = session_.position_rate();
    frozen_.shuffle = q_.shuffle();
    frozen_.repeat = book_queue() ? music() : q_.repeat();
    frozen_.playing = playing;
    frozen_.rev = q_.rev();
    last_key_ = current_key();
    idle_key_ = books_on() && spot_ahead() ? current_key() : 0;
    log_event("funeos: restored %u tracks at %u, %llu frames, paused\n", q_.count(), q_.current_row(),
            (unsigned long long)frozen_.position);
    note_lost();
    art_restore(false);
    return true;
}

void Player::files_ahead(const std::string& data, const std::string& card)
{
    auto queue = [](const std::string& dir) {
        file_ahead(dir + "/" + kSpotFile);
        file_ahead(dir + "/queue.bin");
    };
    if (!card.empty())
        queue(card);
    if (*board::kUserArea) {
        if (!card.empty()) {
            std::string join = data + "/" + kJoinDir + "/" + base_of(card);
            file_ahead(join + "/" + kQueueSrcFile);
            queue(join);
        }
        queue(data + "/" + kAreaDir);
        file_ahead(data + "/" + kAreaDir + "/" + kLoudFile);
    }
    if (!card.empty())
        file_ahead(card + "/" + kLoudFile);
}

void Player::attach_card(const std::string& dir, bool adopted)
{
    if (!cards_ || (dir == card_ && !(adopted && q_.empty() && !stashed_)))
        return;
    if (dir == card_ && build_) {
        adopt_ = true;
        return;
    }
    adopt_ = false;
    bool keep = false, rest = false;
    if (dir != card_) {
        frozen_.save = 0;
        veto(building());
        cancel_append();
        if (!card_.empty())
            first_ = false;
        if (paths_)
            own_paths();
        keep = !resting() && keep_area_queue();
        rest = !keep && dir.empty() && home() != Home::Card;
        keep = keep || rest;
        rest_ = false;
        bool fresh = !q_.empty() && area_row(q_.current_row()) && !keep;
        if (!q_.empty() && !fresh && (!card_.empty() || home() == Home::Area)) {
            save_queue();
            save_state();
        }
        drop_paths();
        stashed_ = false;
        stash_ = fa::PlayState();
        if (keep) {
            drop_card_rows(dir.empty());
        } else if (!q_.empty()) {
            bool from_book = book_queue();
            retire(kHeadMin);
            q_.set(fa::Rows(), 0, false);
            end_clear();
            if (from_book)
                q_.set_repeat(music());
            rows_.clear();
            missing_.clear();
            link_rev_up();
            if (eng_)
                requeue();
            else
                shown_ = fa::Session::Status::Stopped;
        }
        if (!idx_new_.empty() && persist_ && (!card_.empty() || *board::kUserArea))
            write_indexes(card_);
        pass_stop("card");
        save_loud();
        idx_.clear();
        idx_new_.clear();
        idx_used_.clear();
        idx_miss_.clear();
        card_ = dir;
        load_loud(loud_home());
        set_gains();
        queue_saved_ = false;
        queue_gone_ = false;
        area_tried_ = true;
        if (marks_)
            save_ = std::max(save_, marks_->books_save());
    }
    if (keep) {
        restore_open_ = false;
        if (rest) {
            rest_ = true;
            rest_rev_ = q_.rev();
            rest_pos_ = session_.position();
            rest_key_ = current_key();
        }
        save_queue();
        save_state();
        return;
    }
    fa::PlayState st;
    art_restore(true);
    if (card_.empty() && q_.empty()) {
        art_restore(false);
        restore_open_ = false;
        load_area();
        if (q_.empty())
            save_state();
        return;
    }
    if (card_.empty() || !eng_ || !load_saved(st)) {
        restore_open_ = false;
        art_restore(false);
        save_state();
        return;
    }
    if (card_ready_) {
        restore_spot(std::move(st));
    } else {
        stash_ = std::move(st);
        stashed_ = true;
    }
    art_restore(false);
}

void Player::set_card_ready(bool on)
{
    card_ready_ = on;
    art_keep_ = false;
    if (on && stashed_)
        restore_spot(std::move(stash_));
}

void Player::restore_spot(fa::PlayState st)
{
    frozen_.save = 0;
    art_restore(true);
    cancel_append();
    stashed_ = false;
    Resume mode = first_ ? resume_ : Resume::Position;
    first_ = false;
    st.repeat = q_.repeat();
    if (book_state(st) && mode != Resume::Off) {
        keep_music(st.repeat);
        st.repeat = fa::Repeat::Off;
    }
    if (mode == Resume::Off) {
        restore_open_ = false;
        q_.set_shuffle(st.shuffle);
        art_restore(false);
        return;
    }
    if (mode == Resume::Track)
        st.position = 0;
    st.playing = false;
    if (!st.rate && st.position && st.index < st.rows.size())
        st.rate = fa::dsd_pcm_file_rate(std::string(st.rows.path(st.index)));
    drop_paths();
    retire(kHeadMin);
    rows_.assign(st.rows.size(), kUnresolved);
    missing_.clear();
    bool playing = st.playing;
    uint32_t saved = st.save;
    save_ = std::max({save_, saved, marks_ ? marks_->books_save() : 0u});
    start_drop("new");
    start_wait_ = true;
    session_.restore(std::move(st), true);
    queue_gone_ = false;
    home_rev_ = ~0u;
    saved_home_ = home();
    home_due_ = saved_home_ != Home::Card;
    if (mode == Resume::Position && !restore_book(saved)) {
        restore_open_ = false;
        art_restore(false);
        return;
    }
    link_rev_up();
    saved_rev_ = q_.rev();
    queue_saved_ = true;
    frozen_.index = q_.current_row();
    frozen_.position = session_.position();
    frozen_.rate = session_.position_rate();
    frozen_.shuffle = q_.shuffle();
    frozen_.repeat = book_queue() ? music() : q_.repeat();
    frozen_.playing = playing;
    frozen_.rev = q_.rev();
    last_key_ = current_key();
    idle_key_ = books_on() && spot_ahead() ? current_key() : 0;
    restores_++;
    area_rev_ = q_.rev();
    area_pos_ = session_.position();
    area_key_ = current_key();
    log_event("funeos: restored %u tracks at %u, %llu frames, paused, %s\n", q_.count(), q_.current_row(),
              (unsigned long long)frozen_.position, card_.c_str());
    note_lost();
    restore_open_ = false;
    art_restore(false);
}

void Player::note_lost()
{
    lost_key_ = !station() && m3u_is_lost(q_.path(q_.current_row())) ? current_key() : 0;
    lost_frame_ = frozen_.position;
    lost_rate_ = frozen_.rate;
    lost_stamp_ = 0;
    find_lost();
}

void Player::find_lost()
{
    if (!eng_ || !snap_ || !snap_->tracks() || !card_in())
        return;
    std::unordered_map<std::string, std::vector<uint32_t>> want;
    std::string rel;
    for (uint32_t r = 0; r < q_.count(); r++)
        if (!owed(r) && m3u_is_lost(q_.path(r)) && media_rel(root_, board::kUserArea, q_.path(r), rel))
            want[rel].push_back(r);
    uint64_t stamp = snap_->head().paths_stamp;
    int fd = want.empty() || stamp == lost_stamp_ ? -1 : fcntl(snap_->paths_fd(), F_DUPFD_CLOEXEC, 0);
    if (fd < 0)
        return;
    PathsReader in;
    if (!in.open(fd, stamp))
        return;
    std::unordered_map<std::string, std::string> hit;
    PathRec rec;
    uint32_t off;
    while (in.next(rec, off)) {
        rec.path.insert(0, snap_->prefix());
        if (m3u_is_lost(rec.path))
            want.erase(rec.path);
        if (!m3u_can_lose(rec.path))
            continue;
        std::string was = m3u_lost(rec.path);
        if (want.find(was) == want.end())
            continue;
        auto h = hit.emplace(std::move(was), rec.path);
        if (!h.second)
            h.first->second.clear();
    }
    if (!in.verified())
        return;
    lost_stamp_ = stamp;
    if (hit.empty())
        return;
    std::vector<std::string> unread = lost_set(not_read_);
    uint32_t cur = current_key(), rate = session_.position_rate(), back = kNone, n = 0;
    uint64_t at = session_.position();
    for (const auto& h : hit) {
        auto w = want.find(h.first);
        if (w == want.end() || h.second.empty() || not_read_has(unread, m3u_fold(h.first)))
            continue;
        std::string path = media_path(root_, board::kUserArea, h.second);
        for (uint32_t r : w->second) {
            if (lost_key_ && q_.key(r) == lost_key_)
                back = r;
            q_.set_path(r, path);
            if (r < rows_.size())
                rows_[r] = kUnresolved;
            n++;
        }
    }
    if (!n)
        return;
    rows_rev_++;
    if (back != kNone && !playing() && !session_.postponed()) {
        if (idle_key_ == lost_key_)
            idle_key_ = q_.key(back);
        session_.play_slot(q_.slot_of(back), lost_frame_, true, lost_rate_);
        last_key_ = current_key();
        restores_++;
    } else if (current_key() != cur && !stopped() && !session_.postponed()) {
        session_.play_slot(q_.current_slot(), at, !playing(), rate);
        last_key_ = current_key();
    } else {
        requeue();
    }
    if (back != kNone)
        lost_key_ = 0;
    log_event("funeos: queue, %u songs found by their full names\n", n);
    save_queue();
    save_state();
}

struct Player::Follow {
    Follow(const IdMoves& moves, const Snapshot& s, const std::string& r)
        : snap(s), root(r), ids(moves.begin(), moves.end())
    {
        for (const auto& m : ids)
            at.emplace(m.second, kNone);
        for (uint32_t t = 0; t < snap.tracks(); t++)
            if (auto it = at.find(snap.track(t).id); it != at.end())
                it->second = t;
    }
    uint32_t track(uint64_t id) const
    {
        auto m = ids.find(id);
        return m == ids.end() ? kNone : at.find(m->second)->second;
    }
    uint32_t cue_track(uint64_t file)
    {
        auto [it, fresh] = cues.try_emplace(file, kNone);
        for (int n = 1; fresh && it->second == kNone && n <= 99; n++)
            it->second = track(hash64(rel + "#" + std::to_string(n)));
        return it->second;
    }
    bool path(std::string_view p, bool cue)
    {
        if (!media_rel(root, board::kUserArea, p, rel))
            return false;
        uint64_t file = hash64(rel);
        uint32_t t = track(file);
        if (t == kNone)
            t = cue ? cue_track(file) : track(hash64(rel + "#1"));
        if (t == kNone || !snap.path(t, rec) || rec.path == rel)
            return false;
        to = media_path(root, board::kUserArea, rec.path);
        return true;
    }
    const Snapshot& snap;
    const std::string& root;
    std::unordered_map<uint64_t, uint64_t> ids;
    std::unordered_map<uint64_t, uint32_t> at, cues;
    std::string rel, to;
    PathRec rec;
};

void Player::set_library(std::shared_ptr<const Snapshot> s, std::vector<std::string> not_read,
                         std::shared_ptr<const KeyTable> keys)
{
    if (!lib_taken_) {
        lib_taken_ = true;
        lib_key_ = current_key();
        lib_gain_ = q_.empty() ? 0 : gain_of(q_.current_row());
        lib_tube_ = q_.empty() ? 0 : tube_of(q_.current_row());
    }
    snap_ = std::move(s);
    not_read_ = std::move(not_read);
    std::fill(rows_.begin(), rows_.end(), kUnresolved);
    keys_ = keys && keys->of(snap_) ? std::move(keys) : nullptr;
    std::vector<uint32_t>().swap(by_id_);
    pass_failed_.clear();
    if (std::string d = loud_home(); d != loud_dir_) {
        load_loud(d);
        set_gains();
    }
    if (cards_ && !area_tried_ && card_.empty() && q_.empty() && snap_ && area_rel(snap_->prefix()))
        load_area();
}

void Player::follow_moves(const IdMoves& moves)
{
    bool late = build_ || append_ || paths_ || !adds_.empty();
    if (late)
        join_moves(moves_, moves);
    else
        moves_.clear();
    if (!moves.empty() && eng_ && snap_) {
        follow_saved(moves);
        Follow f(moves, *snap_, root_);
        for (size_t i = 0; stashed_ && i < stash_.rows.size(); i++)
            if (f.path(stash_.rows.path(i), stash_.rows.spanned(i)))
                stash_.rows.set_path(i, f.to);
        if (follow_rows(f, 0, UINT32_MAX)) {
            requeue();
            save_queue();
            save_state();
        }
    }
    if (!std::exchange(lib_taken_, false) || q_.empty())
        return;
    bool same = current_key() == lib_key_;
    uint32_t row = q_.current_row();
    loud_changed(same ? lib_gain_ : gain_of(row), same ? lib_tube_ : tube_of(row));
}

uint32_t Player::follow_late(uint32_t k0, uint32_t n)
{
    if (moves_.empty() || !snap_)
        return 0;
    Follow f(moves_, *snap_, root_);
    return follow_rows(f, k0, n);
}

uint32_t Player::follow_rows(Follow& f, uint32_t k0, uint32_t count)
{
    uint32_t n = 0, was = q_.rev();
    for (uint32_t r = 0; r < q_.count(); r++) {
        fa::Span sp = q_.span(r);
        if (q_.key(r) - k0 >= count || owed(r) || !f.path(q_.path(r), sp.begin_ms || sp.end_ms))
            continue;
        q_.move_path(r, f.to);
        if (r < rows_.size())
            rows_[r] = kUnresolved;
        n++;
    }
    if (!n)
        return 0;
    for (uint32_t* v : {&area_rev_, &rest_rev_, &frozen_.rev})
        if (*v == was)
            *v = q_.rev();
    rows_rev_++;
    log_event("funeos: queue, %u songs followed to their new names\n", n);
    return n;
}

void Player::follow_saved(const IdMoves& moves)
{
    if (!persist_ || !cards_)
        return;
    std::string live, area = area_dir(), joins = *board::kUserArea ? dir_ + "/" + kJoinDir : std::string();
    if (!q_.empty() && !rest_ && !paths_)
        live = home() == Home::Area ? area : card_;
    follow_seq_ = persist_->call([moves, snap = snap_, root = root_, card = card_, live, area, joins] {
        Follow f(moves, *snap, root);
        uint32_t was = 0;
        auto follow = [&](const std::string& file, bool mine, std::vector<uint8_t>& out) {
            fa::PlayState st;
            if (!fa::decode_queue(fa::read_block(file), st))
                return false;
            was = st.crc;
            bool any = false;
            for (size_t i = 0; i < st.rows.size(); i++) {
                if ((!mine && !in_dir(board::kUserArea, st.rows.path(i))) ||
                    !f.path(st.rows.path(i), st.rows.spanned(i)))
                    continue;
                st.rows.set_path(i, f.to);
                any = true;
            }
            if (any)
                out = fa::encode_queue(st);
            return any;
        };
        auto put = [](const std::string& file, const std::vector<uint8_t>& b) {
            if (!write_atomic(file, b.data(), b.size(), "", board::kDataMode))
                fprintf(stderr, "funeos: %s not saved with the new names: %s\n", file.c_str(), strerror(errno));
        };
        std::vector<uint8_t> b, src;
        if (!area.empty() && area != live && follow(area + "/queue.bin", false, b))
            put(area + "/queue.bin", b);
        std::string own = joins.empty() || card.empty() ? "" : joins + "/" + base_of(card);
        if (!card.empty() && card != live && follow(card + "/queue.bin", true, b)) {
            bool pair = !own.empty() && read_file(own + "/" + kQueueSrcFile, src, 32) &&
                        std::string(src.begin(), src.end()) == crc_line(was);
            put(card + "/queue.bin", b);
            std::string crc = tail_crc(b);
            if (pair)
                put(own + "/" + kQueueSrcFile, std::vector<uint8_t>(crc.begin(), crc.end()));
        }
        DIR* d = joins.empty() ? nullptr : opendir(joins.c_str());
        while (dirent* e = d ? readdir(d) : nullptr) {
            std::string dir = joins + "/" + e->d_name;
            if (e->d_name[0] != '.' && (dir != own || card != live) && follow(dir + "/queue.bin", dir == own, b))
                put(dir + "/queue.bin", b);
        }
        if (d)
            closedir(d);
    });
}

void Player::follow_wait()
{
    if (uint64_t seq = std::exchange(follow_seq_, 0))
        persist_->wait_done(seq);
}

void Player::set_play_through(PlayThrough m)
{
    if (m != through_) {
        through_key_ = 0;
        cancel_append();
    }
    through_ = m;
    art_hold();
}

void Player::through_changed()
{
    through_key_ = 0;
    cancel_append();
    art_hold();
}

ThroughEnd through_tracks(const Snapshot& snap, const Folders* folders, const ThroughFrom& f,
                          std::vector<uint32_t>& more, std::string& origin)
{
    uint32_t t = f.books ? f.track() : kNone;
    PathRec rec;
    if (t < snap.tracks() && snap.track(t).kind)
        return ThroughEnd::Mark;
    if (f.mode == PlayThrough::Playlist) {
        ThroughList l = f.list ? f.list() : ThroughList{};
        if (l.state == ThroughList::Wait)
            return ThroughEnd::Wait;
        if (l.state == ThroughList::Gone || l.state == ThroughList::Unreadable) {
            origin = std::move(l.source);
            return l.state == ThroughList::Gone ? ThroughEnd::Gone : ThroughEnd::Unreadable;
        }
        if (l.state != ThroughList::Ready || l.tracks.empty() || m3u_fold(std::string(f.origin)) == m3u_fold(l.source))
            return ThroughEnd::Mark;
        more = std::move(l.tracks);
        origin = std::move(l.source);
    } else if (f.mode == PlayThrough::Library) {
        if (f.library && f.library())
            return ThroughEnd::Mark;
        more.resize(snap.music_tracks());
        for (uint32_t i = 0; i < snap.music_tracks(); i++)
            more[i] = snap.song_order(i);
        origin = kLibraryOrigin;
    } else if (f.origin == kLibraryOrigin) {
        return ThroughEnd::Mark;
    } else {
        t = f.track();
        if (remote_track(t))
            return ThroughEnd::Mark;
        if (t >= snap.tracks() ||
            (f.mode == PlayThrough::Folders &&
             (!folders || folders->stamp() != snap.head().paths_stamp || !snap.path(t, rec))))
            return ThroughEnd::Wait;
    }
    if (f.mode == PlayThrough::Albums) {
        uint32_t i = 0;
        while (i < snap.music_albums() && snap.album_order(i) != snap.track(t).album)
            i++;
        while (++i < snap.music_albums() && more.empty()) {
            const LibAlbum& a = snap.album(snap.album_order(i));
            for (uint32_t k = 0; k < a.count; k++)
                more.push_back(snap.album_track(a.first + k));
        }
    } else if (f.mode == PlayThrough::Folders) {
        size_t slash = rec.path.rfind('/');
        uint32_t d = folders->find(slash == std::string::npos ? "" : rec.path.substr(0, slash));
        uint32_t n = d == kNone ? kNone : folders->next(d);
        for (uint32_t k = 0; n != kNone && k < folders->dir(n).own; k++)
            more.push_back(folders->own_track(n, k));
    }
    return more.empty() ? ThroughEnd::Mark : ThroughEnd::Ready;
}

void Player::play_through()
{
    if (build_ || append_ || paths_ || through_ == PlayThrough::Off || !snap_ || !card_ready() || q_.empty() ||
        q_.repeat() != fa::Repeat::Off || q_.next_slot() >= 0 || !playing() || current_key() == through_key_ ||
        station())
        return;
    uint32_t tail = current_key(), last = q_.count() - 1;
    ThroughFrom f;
    f.mode = through_;
    f.origin = q_.origin(last);
    f.books = books_on();
    f.track = [this, last] { return track_of_row(last); };
    f.library = [this] {
        uint16_t token = fa::kNoOrigin;
        for (size_t i = 0; i < q_.origins().size(); i++)
            if (q_.origins()[i] == kLibraryOrigin)
                token = (uint16_t)i;
        bool held = false;
        for (uint32_t r = 0; token != fa::kNoOrigin && r < q_.count() && !held; r++)
            held = q_.origin_index(r) == token;
        return held;
    };
    if (through_list_)
        f.list = std::cref(through_list_);
    std::vector<uint32_t> more;
    std::string origin;
    ThroughEnd e = through_tracks(*snap_, folders_.get(), f, more, origin);
    if (e == ThroughEnd::Wait)
        return;
    if (e == ThroughEnd::Gone) {
        fprintf(stderr, "funeos: play through: playlist %s not found\n", origin.c_str());
        through_gone_ = true;
    } else if (e == ThroughEnd::Unreadable) {
        fprintf(stderr, "funeos: play through: playlist %s unreadable\n", origin.c_str());
        through_unread_ = origin;
    }
    if (e != ThroughEnd::Ready) {
        through_key_ = tail;
        return;
    }
    auto a = std::make_shared<Append>();
    a->mode = through_;
    a->tail = tail;
    a->anchor = q_.key(last);
    a->origin = std::move(origin);
    a->tracks = std::move(more);
    a->root = root_;
    a->snap = snap_;
    for (uint32_t k : a->tracks)
        if (remote_track(k))
            if (const TrackView* v = remote_.get(k))
                a->remote.emplace(k, *v);
    if (!eng_) {
        build_append(*a);
        through_add(*a);
        return;
    }
    if (!build_th_.joinable()) {
        build_th_ = std::thread([this] { queue_run(); });
        pthread_setname_np(build_th_.native_handle(), "fd-queue");
    }
    append_ = a;
    {
        std::lock_guard<std::mutex> l(build_mu_);
        append_job_ = a;
    }
    build_cv_.notify_all();
    art_hold();
}

void Player::build_append(Append& a)
{
    auto remote = [&a](uint32_t t) -> const TrackView* {
        if (!remote_track(t))
            return nullptr;
        auto it = a.remote.find(t);
        return it == a.remote.end() ? nullptr : &it->second;
    };
    a.built = fill_songs(*a.snap, a.root, a.tracks, remote, a.songs, a.rows, &a.cancel);
}

void Player::cancel_append()
{
    if (!append_)
        return;
    append_->cancel = true;
    {
        std::lock_guard<std::mutex> l(build_mu_);
        if (append_job_ == append_)
            append_job_.reset();
    }
    append_.reset();
}

void Player::set_append_hook(std::function<void(const std::atomic<bool>& cancel)> f)
{
    std::lock_guard<std::mutex> l(build_mu_);
    append_hook_ = std::move(f);
}

void Player::land_append()
{
    std::shared_ptr<Append> a = std::move(append_);
    if (a->cancel || !a->built || a->mode != through_ || q_.empty() || q_.repeat() != fa::Repeat::Off ||
        !card_ready() || q_.key(q_.row_at(q_.count() - 1)) != a->tail || q_.key(q_.count() - 1) != a->anchor) {
        art_hold();
        return;
    }
    through_add(*a);
    art_hold();
}

void Player::through_add(Append& a)
{
    size_t n = 0;
    for (size_t i = 0; i < a.songs.size(); i++) {
        std::string_view p = a.songs.path(i);
        if (p.empty() || std::find(a.drops.begin(), a.drops.end(), p) != a.drops.end())
            continue;
        if (n != i) {
            a.songs.shift(n, i);
            a.rows[n] = a.rows[i];
        }
        n++;
    }
    a.songs.cut(n);
    a.rows.resize(n);
    through_key_ = a.tail;
    if (!n)
        return;
    uint32_t old = q_.count();
    uint32_t first = q_.append_block(std::move(a.songs), a.origin);
    rows_.resize(old, kUnresolved);
    if (a.snap == snap_)
        rows_.insert(rows_.end(), a.rows.begin(), a.rows.end());
    else
        rows_.resize(old + n, kUnresolved);
    if (a.snap != snap_)
        follow_late(q_.key(old), (uint32_t)n);
    std::vector<uint32_t>().swap(a.rows);
    std::vector<uint32_t>().swap(a.tracks);
    std::unordered_map<uint32_t, TrackView>().swap(a.remote);
    log_event("funeos: play through adds %zu tracks\n", n);
    if (eng_ && session_.status() != fa::Session::Status::Stopped) {
        requeue();
    } else if (eng_ && session_.ended() && session_.current_key() == a.tail) {
        if (!session_.yielded() && !eng_->sole_owner() && !eng_->output_held() && !(start_hold_ && start_hold_())) {
            start_drop("new");
            session_.play_slot(first, 0, start_holds());
        } else {
            q_.select_slot(first);
        }
    }
    uint64_t seq = save_queue();
    if (a.origin == kLibraryOrigin && seq)
        art_seq_ = seq;
    save_state();
}

void Player::paths_of(const std::vector<uint32_t>& tracks, std::vector<std::string>& paths,
                      std::vector<fa::Span>& spans, std::vector<uint32_t>& rows) const
{
    fill_paths(*snap_, root_, tracks, [this](uint32_t t) { return remote_.get(t); }, paths, spans, rows);
}

bool Player::play_source(const std::vector<uint32_t>& tracks, PlayIntent intent, const std::string& origin)
{
    if (tracks.empty() || !card_ready())
        return false;
    uint32_t start = 0;
    if (intent == PlayIntent::Shuffle) {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 17;
        rng_ ^= rng_ << 5;
        start = rng_ % (uint32_t)tracks.size();
    }
    return play(tracks, start, intent, origin);
}

int Player::add(const std::vector<uint32_t>& tracks, bool next, const std::string& origin)
{
    if (!snap_ || tracks.empty() || !card_ready())
        return 0;
    if (!card_in() && tracks.front() >= snap_->tracks()) {
        post_refused_ = true;
        return 0;
    }
    Held a{Held::Add};
    a.on = next;
    a.origin = origin;
    a.snap = snap_;
    paths_of(tracks, a.paths, a.spans, a.rows);
    if (build_)
        build_->held.push_back(std::move(a));
    else
        insert(a);
    return (int)tracks.size();
}

void Player::insert(const Held& a)
{
    if (!card_ready())
        return;
    std::vector<uint32_t> rows = a.snap == snap_ ? a.rows : std::vector<uint32_t>(a.rows.size(), kUnresolved);
    bool stopped = (eng_ ? session_.status() : shown_) == fa::Session::Status::Stopped;
    if (q_.empty() || stopped) {
        drop_paths();
        rows_ = std::move(rows);
        bool from_book = book_queue(), to_book = books_on() && is_book_origin(a.origin);
        fa::Repeat was = q_.repeat();
        q_.set(a.paths, 0, q_.shuffle(), a.spans, a.origin);
        if (to_book) {
            if (!from_book)
                keep_music(was);
            q_.set_repeat(fa::Repeat::Off);
        } else if (from_book) {
            q_.set_repeat(music());
        }
        end_clear();
        if (a.snap != snap_ && !q_.empty())
            follow_late(q_.key(0), q_.count());
        if (eng_) {
            start_drop("new");
            start_wait_ = false;
            session_.play_slot(q_.current_slot(), 0, true);
        } else {
            shown_ = fa::Session::Status::Paused;
        }
    } else {
        uint32_t at = a.on ? q_.current_row() + 1 : q_.count();
        if (rows_.size() < q_.count())
            rows_.resize(q_.count(), kUnresolved);
        rows_.insert(rows_.begin() + at, rows.begin(), rows.end());
        if (a.on)
            q_.play_next(a.paths, a.spans, a.origin);
        else
            q_.enqueue(a.paths, a.spans, a.origin);
        if (a.snap != snap_ && at < q_.count())
            follow_late(q_.key(at), (uint32_t)a.paths.size());
        if (eng_)
            requeue();
    }
    save_queue();
    save_state();
}

bool Player::play(const std::vector<uint32_t>& tracks, uint32_t start, PlayIntent intent, const std::string& origin)
{
    if (!snap_ || tracks.empty() || start >= tracks.size() || !card_ready()) {
        start_up_us_ = -1;
        return false;
    }
    if (!card_in() && tracks[start] >= snap_->tracks()) {
        post_refused_ = true;
        start_up_us_ = -1;
        return false;
    }
    cancel_append();
    bool book = books_on() && is_book_origin(origin), from_book = book_queue();
    std::vector<uint32_t> chapters;
    uint32_t ms = 0;
    if (book) {
        chapters = tracks;
        if (!book_start(chapters, start, ms)) {
            start_up_us_ = -1;
            return false;
        }
    }
    const std::vector<uint32_t>& list = book ? chapters : tracks;
    fa::Repeat was = q_.repeat();
    write_spot(-1, true);
    std::vector<std::string> paths;
    std::vector<fa::Span> spans;
    drop_paths();
    retire(kHeadMin);
    rows_.clear();
    missing_.clear();
    paths_of(list, paths, spans, rows_);
    q_.set(paths, (int)start, !book && intent == PlayIntent::Shuffle, spans, origin);
    restores_seen_ = restores_;
    std::vector<std::string>().swap(paths);
    end_clear();
    if (book) {
        if (!from_book)
            keep_music(was);
        q_.set_repeat(fa::Repeat::Off);
    } else if (from_book) {
        q_.set_repeat(music());
    }
    if (eng_) {
        bool post = start_up_us_ >= 0 && start_post_;
        start_key_ = current_key();
        start_allow_ = std::max(board::kNpStartMs, start_max());
        press_word_ = eng_->loss_word();
        push_start(q_.current_slot(), false, std::exchange(start_up_us_, -1), post, nullptr, ms);
        session_.take_stop();
    } else {
        shown_ = fa::Session::Status::Playing;
    }
    rate_key_ = 0;
    save_queue();
    save_state();
    return true;
}

bool Player::station_row(uint32_t row) const { return row < q_.count() && !owed(row) && station_path(q_.path(row)); }

void Player::rest_station()
{
    session_.rest();
    if (station_rest_)
        station_rest_();
}

void Player::output_back()
{
    if (!eng_)
        return;
    bool was = eng_->paused();
    if (station() && playing() && !session_.yielded() && !session_.postponed() && !eng_->sole_owner()) {
        session_.play_slot(q_.current_slot(), 0, false, 1000);
        if (was && !eng_->paused())
            return;
    }
    eng_->resume();
}

bool Player::station_sounds() const
{
    return eng_ && station() && playing() && session_.pos_valid() && !session_.yielded() && !buffering_;
}

bool Player::play_station(uint32_t t, bool paused)
{
    const TrackView* v = remote_.get(t);
    if (!v || v->kind != RemoteKind::Station) {
        start_up_us_ = -1;
        return false;
    }
    cancel_append();
    bool from_book = book_queue();
    std::vector<std::string> paths{v->path};
    write_spot(-1, true);
    drop_paths();
    retire(kHeadMin);
    rows_.assign(1, t);
    missing_.clear();
    q_.set(paths, 0, q_.shuffle());
    restores_seen_ = restores_;
    end_clear();
    if (from_book)
        q_.set_repeat(music());
    if (eng_) {
        bool post = start_up_us_ >= 0 && start_post_;
        start_key_ = current_key();
        start_allow_ = std::max(board::kNpStartMs, start_max());
        press_word_ = eng_->loss_word();
        push_start(q_.current_slot(), paused, std::exchange(start_up_us_, -1), post);
        session_.take_stop();
        if (!playing() && station_rest_)
            station_rest_();
    } else {
        shown_ = paused ? fa::Session::Status::Paused : fa::Session::Status::Playing;
    }
    rate_key_ = 0;
    save_queue();
    save_state();
    return true;
}

uint32_t Player::request(PlayReq r)
{
    art_keep_ = false;
    start_up_us_ = -1;
    cancel_append();
    if (paths_ && paths_posted_)
        paths_->cancel = true;
    std::shared_ptr<Build> was = take_build();
    adds_.clear();
    auto b = std::make_shared<Build>();
    b->req_us = fa::Engine::clock_ns(CLOCK_MONOTONIC) / 1000;
    if (!++gen_)
        gen_++;
    b->gen = gen_;
    b->arm_gen = arm_gen_;
    bool on = was ? was->shuffle : q_.shuffle();
    fa::Repeat rep = was ? was->repeat : q_.repeat();
    if (was) {
        b->carry = std::move(was->carry);
        for (Held& h : was->held) {
            if (h.kind == Held::Shuffle)
                on = !on;
            else if (h.kind == Held::ShuffleTo)
                on = h.on;
            else if (h.kind == Held::Cycle)
                rep = next_repeat(rep);
            else if (h.kind == Held::RepeatTo)
                rep = h.repeat;
            if (h.mode())
                b->carry.push_back(std::move(h));
            else if (h.edit())
                b->held.push_back(std::move(h));
        }
    }
    b->hold_art = r.hold_art;
    bool ok = !r.tracks.empty() && card_ready();
    bool book = books_on() && is_book_origin(r.origin);
    if (is_book_origin(r.origin)) {
        r.intent = PlayIntent::InOrder;
        on = r.whole = false;
    }
    if (ok && book && snap_)
        ok = book_start(r.tracks, r.start, r.start_ms, r.from_start);
    bool shuffled = r.intent == PlayIntent::Shuffle || (on && r.keep_shuffle);
    if (ok && r.whole) {
        r.start = 0;
        if (shuffled) {
            rng_ ^= rng_ << 13;
            rng_ ^= rng_ >> 17;
            rng_ ^= rng_ << 5;
            r.start = rng_ % (uint32_t)r.tracks.size();
        }
    }
    b->valid = ok && snap_ && r.start < r.tracks.size();
    b->shuffle = b->valid ? shuffled : on;
    int kept = was ? was->kept : -1;
    bool from_book = books_on() && (was ? is_book_origin(was->origin) : book_queue());
    if (b->valid && book) {
        b->kept = from_book ? kept : (int)rep;
        rep = fa::Repeat::Off;
    } else if (b->valid && from_book) {
        rep = kept >= 0 ? (fa::Repeat)kept : music();
    }
    b->repeat = rep;
    build_ = b;
    if (!b->valid) {
        b->ready = !hold_builds_;
        art_hold();
        return b->gen;
    }
    b->track = r.tracks[r.start];
    b->tracks = std::move(r.tracks);
    b->start = r.start;
    b->start_ms = r.start_ms;
    b->paused = r.paused;
    if (b->shuffle)
        b->order = std::move(r.order);
    b->origins = std::move(r.origins);
    b->entry_origin = std::move(r.entry_origin);
    b->origin = std::move(r.origin);
    b->root = root_;
    b->snap = snap_;
    bool local = true;
    for (uint32_t t : b->tracks)
        if (remote_track(t)) {
            local = false;
            if (const TrackView* v = remote_.get(t))
                b->remote.emplace(t, *v);
        }
    b->skeleton = eng_ && head_ && local && b->tracks.size() >= kHeadMin;
    b->q = q_.blank();
    b->q.set_repeat(rep);
    if (!eng_) {
        build(*b);
        b->ready = !hold_builds_;
        art_hold();
        return b->gen;
    }
    if (!build_th_.joinable()) {
        build_th_ = std::thread([this] { queue_run(); });
        pthread_setname_np(build_th_.native_handle(), "fd-queue");
    }
    {
        std::lock_guard<std::mutex> l(build_mu_);
        job_ = b;
    }
    build_cv_.notify_all();
    art_hold();
    return b->gen;
}

void Player::build(Build& b)
{
    auto remote = [&b](uint32_t t) -> const TrackView* {
        if (!remote_track(t))
            return nullptr;
        auto it = b.remote.find(t);
        return it == b.remote.end() ? nullptr : &it->second;
    };
    if (b.skeleton) {
        build_skeleton(b);
        return;
    }
    int64_t c0 = thread_ns();
    fa::Rows songs;
    if (!fill_songs(*b.snap, b.root, b.tracks, remote, songs, b.rows, &b.cancel))
        return;
    b.paths_ns = thread_ns() - c0;
    b.q.set(std::move(songs), (int)b.start, b.shuffle, b.origin);
    arrange(b);
    b.rev = b.q.rev();
}

void Player::arrange(Build& b)
{
    if (!b.order.empty())
        b.q.set_order(b.order);
    if (!b.entry_origin.empty())
        b.q.set_origins(b.origins, b.entry_origin);
}

void Player::build_skeleton(Build& b)
{
    const Snapshot& snap = *b.snap;
    uint32_t n = (uint32_t)b.tracks.size();
    b.rows.resize(n);
    for (uint32_t i = 0; i < n; i++)
        b.rows[i] = b.tracks[i] < snap.tracks() ? b.tracks[i] : kNone;
    if (b.cancel)
        return;
    uint32_t k0 = b.q.set_blank(n, (int)b.start, b.shuffle, b.origin);
    arrange(b);
    uint32_t cur = b.q.current_slot();
    std::vector<uint32_t> win{cur};
    int prev = b.q.prev_slot();
    if (prev >= 0)
        win.push_back((uint32_t)prev);
    for (uint32_t s : b.q.upcoming(32))
        win.push_back(s);
    for (uint32_t s : b.q.follow(cur, fa::kFeedAhead + 1))
        win.push_back(s);
    PathRec pr;
    for (uint32_t s : win) {
        uint32_t r = b.q.row_at(s);
        if (!b.q.path(r).empty() || b.rows[r] == kNone)
            continue;
        if (snap.path(b.rows[r], pr))
            b.q.fill_row(r, media_path(b.root, board::kUserArea, pr.path),
                         fa::Span{snap.track(b.rows[r]).begin_ms, snap.track(b.rows[r]).end_ms});
        else
            b.rows[r] = kNone;
        b.window++;
    }
    auto in = std::make_shared<PathsIn>();
    in->tracks = std::move(b.tracks);
    in->root = b.root;
    in->snap = b.snap;
    in->k0 = k0;
    in->n = n;
    in->library = b.origin == kLibraryOrigin;
    b.paths_in = std::move(in);
}

void Player::run_paths(PathsJob& j)
{
    const PathsIn& in = *j.in;
    int64_t c0 = thread_ns();
    if (!read_songs(*in.snap, in.root, in.tracks, j.songs, j.ok, &j.cancel))
        return;
    j.paths_ns = thread_ns() - c0;
    j.complete = !j.cancel;
}

void Player::queue_run()
{
    pid_t tid = self_tid();
    build_tid_ = tid;
    std::unique_lock<std::mutex> l(build_mu_);
    for (;;) {
        build_cv_.wait(l, [this] {
            return build_quit_ || job_ || !garbage_.empty() || (paths_job_ && !hold_builds_) || append_job_;
        });
        if (build_quit_)
            return;
        uint64_t one = 1;
        if (!job_ && !garbage_.empty()) {
            std::vector<Garbage> g;
            g.swap(garbage_);
            l.unlock();
            setpriority(PRIO_PROCESS, (id_t)tid, kBuildNice);
            uint32_t n = (uint32_t)g.size();
            std::vector<Garbage>().swap(g);
            freed_ += n;
            l.lock();
            continue;
        }
        if (!job_ && paths_job_ && !hold_builds_) {
            std::shared_ptr<PathsJob> j = std::move(paths_job_);
            l.unlock();
            setpriority(PRIO_PROCESS, (id_t)tid, j->boost ? 0 : kBuildNice);
            int64_t c0 = thread_ns(), s0, f0, s1, f1;
            thread_use(s0, f0);
            if (!j->cancel)
                run_paths(*j);
            thread_use(s1, f1);
            j->cpu_ns = thread_ns() - c0;
            j->sys_us = s1 - s0;
            j->minflt = f1 - f0;
            j->ready = true;
            ssize_t w = write(build_fd_, &one, sizeof one);
            (void)w;
            j.reset();
            l.lock();
            continue;
        }
        if (!job_) {
            std::shared_ptr<Append> a = std::move(append_job_);
            std::function<void(const std::atomic<bool>&)> hook = append_hook_;
            l.unlock();
            setpriority(PRIO_PROCESS, (id_t)tid, kBuildNice);
            if (hook)
                hook(a->cancel);
            if (!a->cancel)
                build_append(*a);
            a->ready = true;
            ssize_t w = write(build_fd_, &one, sizeof one);
            (void)w;
            a.reset();
            l.lock();
            continue;
        }
        std::shared_ptr<Build> b = std::move(job_);
        std::function<void()> hook = build_hook_;
        build_cv_.wait(l, [this, &b] { return build_quit_ || !hold_builds_ || b->cancel; });
        if (build_quit_)
            return;
        l.unlock();
        setpriority(PRIO_PROCESS, (id_t)tid, kBuildNice);
        if (b->boost || b->skeleton)
            setpriority(PRIO_PROCESS, (id_t)tid, 0);
        if (hook)
            hook();
        int64_t c0 = fa::Engine::clock_ns(CLOCK_THREAD_CPUTIME_ID), s0, f0, s1, f1;
        thread_use(s0, f0);
        if (!b->cancel)
            build(*b);
        thread_use(s1, f1);
        b->sys_us = s1 - s0;
        b->minflt = f1 - f0;
        b->cpu_ns = fa::Engine::clock_ns(CLOCK_THREAD_CPUTIME_ID) - c0;
        b->ready_us = fa::Engine::clock_ns(CLOCK_MONOTONIC) / 1000;
        b->ready = true;
        ssize_t w = write(build_fd_, &one, sizeof one);
        (void)w;
        b.reset();
        l.lock();
    }
}

void Player::retire(uint32_t min)
{
    if (q_.empty() || q_.count() < min || !build_th_.joinable())
        return;
    Garbage g{q_.blank(), {}};
    std::swap(g.q, q_);
    g.rows.swap(rows_);
    {
        std::lock_guard<std::mutex> l(build_mu_);
        garbage_.push_back(std::move(g));
    }
    build_cv_.notify_all();
}

std::shared_ptr<Player::Build> Player::take_build()
{
    std::shared_ptr<Build> b = std::move(build_);
    want_ = false;
    if (!b)
        return b;
    b->cancel = true;
    {
        std::lock_guard<std::mutex> l(build_mu_);
        if (job_ == b)
            job_.reset();
    }
    build_cv_.notify_all();
    return b;
}

void Player::set_build_hook(std::function<void()> f)
{
    std::lock_guard<std::mutex> l(build_mu_);
    build_hook_ = std::move(f);
}

void Player::hold_builds(bool on)
{
    {
        std::lock_guard<std::mutex> l(build_mu_);
        hold_builds_ = on;
    }
    build_cv_.notify_all();
    if (!on && build_ && !build_->ready && (!eng_ || !build_->valid))
        build_->ready = true;
}

std::vector<Player::Held> Player::drop_build()
{
    std::shared_ptr<Build> b = take_build();
    if (!b)
        return {};
    std::vector<Held> keep = std::move(b->carry);
    for (Held& h : b->held)
        if (h.mode())
            keep.push_back(std::move(h));
    return keep;
}

std::vector<Player::Held> Player::unheld(Build& b)
{
    std::vector<Held> list = std::move(b.carry);
    for (Held& h : b.held)
        list.push_back(std::move(h));
    return list;
}

bool Player::build_clock(clockid_t& id)
{
    return build_th_.joinable() && pthread_getcpuclockid(build_th_.native_handle(), &id) == 0;
}

Commit Player::commit(uint32_t gen)
{
    if (!build_ || build_->gen != gen) {
        start_up_us_ = -1;
        return Commit::Dropped;
    }
    if (eng_)
        press_word_ = eng_->loss_word();
    if (!build_->ready) {
        want_ = true;
        build_->boost = true;
        if (build_->boost_at < 0)
            build_->boost_at = fa::Engine::clock_ns(CLOCK_BOOTTIME) / 1000;
        if (pid_t tid = build_tid_.load())
            setpriority(PRIO_PROCESS, (id_t)tid, 0);
        return Commit::Wanted;
    }
    return finish();
}

Commit Player::outcome(uint32_t gen) const
{
    if (build_ && build_->gen == gen)
        return Commit::Wanted;
    return gen && gen == done_gen_ ? done_ : Commit::Dropped;
}

void Player::veto(uint32_t gen)
{
    start_up_us_ = -1;
    if (!build_ || build_->gen != gen)
        return;
    run_held(unheld(*take_build()));
    readopt();
    if (paths_ && paths_let_ && !paths_posted_)
        post_paths();
    art_hold();
}

void Player::supersede()
{
    std::shared_ptr<Build> b = take_build();
    if (!b)
        return;
    std::vector<Held> keep = std::move(b->carry);
    for (Held& h : b->held)
        if (h.mode())
            keep.push_back(std::move(h));
        else if (h.kind == Held::Add)
            adds_.push_back(std::move(h));
    run_held(std::move(keep));
    readopt();
    if (paths_ && paths_let_ && !paths_posted_)
        post_paths();
    art_hold();
}

void Player::readopt()
{
    if (!adopt_ || build_)
        return;
    adopt_ = false;
    if (q_.empty())
        attach_card(card_, true);
}

bool Player::runs(const std::vector<Held>& list, bool run)
{
    for (const Held& h : list)
        if (h.kind == Held::Resume)
            run = true;
        else if (h.transport())
            run = false;
    return run;
}

bool Player::will_play() const
{
    return build_ && build_->valid ? runs(build_->held, !build_->paused) : playing();
}

Commit Player::finish()
{
    std::shared_ptr<Build> b = take_build();
    done_gen_ = b->gen;
    done_ = !b->valid ? Commit::None : !card_ready() ? Commit::Card : Commit::Done;
    if (done_ != Commit::Done) {
        start_up_us_ = -1;
        run_held(unheld(*b));
        readopt();
        art_hold();
        return done_;
    }
    bool hit = eng_ && session_.take_stop();
    if (b->arm_gen == arm_gen_)
        end_clear();
    uint32_t rev = std::max(b->rev, q_.rev() + 1);
    bool cut = std::exchange(cut_end_, false);
    if (!cut && (hit || session_.ended()) && stopped() && last_status_ == fa::Session::Status::Playing) {
        int row = q_.row_of_key(last_key_);
        book_end(session_.ended() && !q_.empty() ? (int)q_.current_row() : row);
    } else if (!cut) {
        write_spot(-1, true);
    }
    if (b->kept >= 0)
        keep_music((fa::Repeat)b->kept);
    drop_paths();
    retire(0);
    q_ = std::move(b->q);
    restores_seen_ = restores_;
    q_.set_rev(rev);
    rows_ = std::move(b->rows);
    if (b->paths_in) {
        paths_ = std::make_shared<PathsJob>();
        paths_->in = b->paths_in;
        paths_->in->hold_art = b->hold_art;
        paths_posted_ = paths_let_ = false;
        paths_bind_ = now_;
        paths_bind_us_ = fa::Engine::clock_ns(CLOCK_MONOTONIC) / 1000;
    }
    if (snap_ != b->snap) {
        std::fill(rows_.begin(), rows_.end(), kUnresolved);
        if (!q_.empty())
            follow_late(q_.key(0), q_.count());
    }
    missing_.clear();
    bool run = runs(b->held, !b->paused);
    art_keep_ = b->hold_art;
    art_keep_at_ = now_;
    if (eng_) {
        bool post = start_up_us_ >= 0 && start_post_;
        start_key_ = current_key();
        start_allow_ = std::max(board::kNpStartMs, start_max());
        bool pass = false;
        for (const Held& h : b->held)
            pass = kJackOutputRow && (h.kind == Held::Resume ? h.on : !h.transport() && pass);
        line_pass_ = run && pass;
        push_start(q_.current_slot(), !run, std::exchange(start_up_us_, -1), post, b.get(), b->start_ms);
        line_pass_ = false;
        if (hit && b->arm_gen != arm_gen_)
            session_.stop_after(current_key());
    } else {
        shown_ = run ? fa::Session::Status::Playing : fa::Session::Status::Paused;
    }
    rate_key_ = 0;
    batch_ = true;
    run_held(std::move(b->held), true);
    batch_ = false;
    if (paths_ && paths_->in == b->paths_in) {
        log_info("funeos: queue skeleton %u, window %d, cpu %d, sys %d, minflt %lld, ready %d\n", q_.count(), b->window,
                 (int)(b->cpu_ns / 1000000), (int)(b->sys_us / 1000), (long long)b->minflt,
                 b->ready_us >= 0 ? (int)((b->ready_us - b->req_us) / 1000) : -1);
        save_state();
        readopt();
        art_hold();
        return Commit::Done;
    }
    if (q_.count() >= kHeadMin)
        log_info("funeos: queue build %u, cpu %d (paths %d), sys %d, minflt %lld, boosted %d\n", q_.count(),
                 (int)(b->cpu_ns / 1000000), (int)(b->paths_ns / 1000000), (int)(b->sys_us / 1000),
                 (long long)b->minflt, b->boost ? 1 : 0);
    uint64_t seq = save_queue();
    if (b->origin == kLibraryOrigin && seq)
        art_seq_ = seq;
    save_state();
    readopt();
    art_hold();
    return Commit::Done;
}

bool Player::hold(Held h)
{
    if (!build_)
        return false;
    h.hit = eng_ && session_.stop_hit();
    build_->held.push_back(std::move(h));
    return true;
}

void Player::run_held(std::vector<Held> list, bool swap)
{
    if (list.empty())
        return;
    bool was = batch_, early = false, late = false;
    batch_ = true;
    for (const Held& h : list) {
        if (swap ? h.transport() : h.edit())
            continue;
        if (h.kind == Held::Resume || h.kind == Held::Next || h.kind == Held::Prev) {
            early = early || !h.hit;
            late = late || h.hit;
        }
        switch (h.kind) {
        case Held::Pause:
            pause();
            break;
        case Held::Resume:
            resume();
            break;
        case Held::Yield:
            break;
        case Held::Next:
            next();
            break;
        case Held::Prev:
            prev(h.prev);
            break;
        case Held::Add:
            insert(h);
            break;
        case Held::Shuffle:
            toggle_shuffle();
            break;
        case Held::ShuffleTo:
            set_shuffle(h.on);
            break;
        case Held::Cycle:
            cycle_repeat();
            break;
        case Held::RepeatTo:
            set_repeat(h.repeat);
            break;
        case Held::Drop:
            if (paths_)
                drops_.insert(drops_.end(), h.paths.begin(), h.paths.end());
            for (uint32_t s = q_.count(); s-- > 0;)
                if (std::find(h.paths.begin(), h.paths.end(), q_.path(q_.row_at(s))) != h.paths.end())
                    remove_at(s);
            break;
        case Held::Unorigin:
            clear_origin(h.origin);
            break;
        case Held::Reorigin:
            rename_origin(h.origin, h.to);
            break;
        }
    }
    batch_ = was;
    if (eng_ && playing() && session_.take_stop() && early && !late)
        session_.stop_after(current_key());
    if (!was) {
        save_queue();
        save_state();
    }
}

bool Player::play_file(const std::string& path)
{
    if (!eng_ || path.empty() || !card_ready() || (cards_ && card_.empty()))
        return false;
    std::vector<std::string> files;
    for (size_t at = 0; at < path.size();) {
        size_t end = std::min(path.find(':', at), path.size());
        if (end > at)
            files.push_back(path.substr(at, end - at));
        at = end + 1;
    }
    if (files.empty())
        return false;
    cancel_append();
    take_build();
    adds_.clear();
    auto b = std::make_shared<Build>();
    if (!++gen_)
        gen_++;
    b->gen = gen_;
    b->arm_gen = arm_gen_;
    b->valid = true;
    b->snap = snap_;
    b->rows.assign(files.size(), kUnresolved);
    b->q = q_.blank();
    b->q.set(files, 0, false);
    b->q.set_repeat(files.size() > 1 ? fa::Repeat::All : fa::Repeat::One);
    b->rev = b->q.rev();
    b->ready = true;
    build_ = b;
    return finish() == Commit::Done;
}

const std::string& Player::origin() const
{
    static const std::string none;
    return q_.empty() ? none : q_.origin(q_.current_row());
}

bool Player::clear_origin(const std::string& source)
{
    Held h{Held::Unorigin};
    h.origin = source;
    hold(std::move(h));
    std::string want = m3u_fold(source);
    std::vector<std::string> hit;
    for (const std::string& o : q_.origins())
        if (!o.empty() && m3u_fold(o) == want)
            hit.push_back(o);
    for (const std::string& o : hit)
        q_.clear_origin(o);
    if (append_ && !append_->origin.empty() && m3u_fold(append_->origin) == want)
        cancel_append();
    if (hit.empty())
        return false;
    save_queue();
    save_state();
    return true;
}

bool Player::rename_origin(const std::string& from, const std::string& to)
{
    Held h{Held::Reorigin};
    h.origin = from;
    h.to = to;
    hold(std::move(h));
    std::string want = m3u_fold(from);
    if (append_ && !append_->origin.empty() && m3u_fold(append_->origin) == want)
        append_->origin = to;
    std::vector<std::string> table = q_.origins();
    bool hit = false;
    for (std::string& o : table)
        if (!o.empty() && m3u_fold(o) == want) {
            o = to;
            hit = true;
        }
    std::vector<uint16_t> rows(q_.count());
    for (uint32_t r = 0; r < q_.count(); r++)
        rows[r] = q_.origin_index(r);
    if (!hit || !q_.set_origins(table, rows))
        return false;
    q_.set_rev(q_.rev() + 1);
    save_queue();
    save_state();
    return true;
}

bool Player::playing() const
{
    return (eng_ ? session_.status() : shown_) == fa::Session::Status::Playing;
}

bool Player::stopped() const { return (eng_ ? session_.status() : shown_) == fa::Session::Status::Stopped; }

void Player::toggle()
{
    if (eng_)
        press_word_ = eng_->loss_word();
    if (build_) {
        if (will_play())
            pause("key");
        else
            resume();
        return;
    }
    if (q_.empty() || (!playing() && (hot_ || (!card_ready() && !area_act(Act::Play)))))
        return;
    if (eng_ && !playing() && headset_ && sending_ && now_ - jack_at_ < kJackWaitMs && is_phone(q_.current_row())) {
        jack_play_ = !jack_play_;
        return;
    }
    if (eng_ && !playing()) {
        if (line_hold())
            return;
        fail_reset();
        if (at_end()) {
            line_pass_ = true;
            play_entry(key_at(0));
            line_pass_ = false;
            return;
        }
        step_back();
    }
    if (playing())
        paused_by_ = "key";
    if (eng_ && playing() && station())
        rest_station();
    else if (eng_)
        session_.toggle();
    else
        shown_ = playing() ? fa::Session::Status::Paused : fa::Session::Status::Playing;
    save_state();
}

void Player::set_hot(bool on)
{
    hot_ = on;
    if (on)
        pause("heat");
}

void Player::yield_to_live()
{
    if (!eng_)
        return;
    end_clear();
    hold({Held::Yield});
    start_drop("yield");
    if (playing())
        paused_by_ = "yield";
    session_.yield();
    if (station() && station_rest_)
        station_rest_();
    save_state();
}

void Player::pause(const char* by)
{
    hold({Held::Pause});
    if (!playing())
        return;
    paused_by_ = by;
    if (eng_ && station())
        rest_station();
    else if (eng_)
        session_.pause();
    else
        shown_ = fa::Session::Status::Paused;
    save_state();
}

void Player::lost_pause(const char* why)
{
    fprintf(stderr, "funeos: output lost (%s), paused at %lld ms\n", why, (long long)position_ms());
    pause(why);
}

void Player::resume()
{
    if (hold({Held::Resume}))
        return;
    if (!playing())
        toggle();
}

Skip Player::next()
{
    if (hold({Held::Next}))
        return Skip::Deferred;
    if (station_alone())
        return station_step_ && station_step_(1) ? Skip::Moved : Skip::Refused;
    if (q_.empty() || !(card_ready() || area_act(Act::Next)))
        return Skip::Refused;
    if (eng_) {
        press_word_ = eng_->loss_word();
        fail_reset();
        if (q_.next_slot() >= 0) {
            start_drop("new");
            start_wait_ = false;
        }
        if (line_stopped(true))
            return Skip::Moved;
        touched_ = now_;
        return session_.next() ? Skip::Moved : Skip::Refused;
    }
    int s = q_.next_slot();
    if (s < 0)
        return Skip::Refused;
    q_.select_slot((uint32_t)s);
    if (shot_now_) {
        idle_pos_ = 0;
        idle_at_ = shot_now_();
        edge(PlayEdge::Started, current_key(), 0, 0, true);
    }
    return Skip::Moved;
}

void Player::edge(PlayEdge::Kind k, uint32_t key, int64_t pos, uint32_t stream, bool fresh, int64_t back)
{
    start_wait_ = false;
    if (edges_.size() >= kEdgesKept)
        edges_.erase(edges_.begin());
    edge_at_ = std::max((boot_ ? boot_() : clock_ms(CLOCK_BOOTTIME)) - back, edge_at_);
    edges_.push_back({k, key, pos, edge_at_, stream, fresh});
    if (k == PlayEdge::Started)
        fail_reset();
}

void Player::fail_reset()
{
    fail_edge_ = true;
    fail_keys_.clear();
}

void Player::stream_stop(const char* why)
{
    fprintf(stderr, "funeos: stream %s, paused at %lld ms\n", why, (long long)position_ms());
    if (!playing())
        return;
    paused_by_ = "stream stall";
    if (station())
        rest_station();
    else
        session_.pause();
    save_state();
    if (int row = q_.current_row(); row >= 0 && !is_phone((uint32_t)row))
        count_fail((uint32_t)row);
}

void Player::count_fail(uint32_t row)
{
    uint32_t key = q_.key(row);
    if (std::find(fail_keys_.begin(), fail_keys_.end(), key) != fail_keys_.end())
        return;
    fail_keys_.push_back(key);
    std::string p(q_.path(row));
    bool local = in_root(p), card = local && !(*board::kUserArea && in_dir(board::kUserArea, p));
    uint32_t t = track_of_row(row);
    TrackView v = t == kNone ? TrackView() : info(t);
    if (v.kind == RemoteKind::Station && !v.album.empty())
        v.title = v.album;
    std::string name = p.substr(p.rfind('/') + 1);
    size_t dot = name.rfind('.');
    if (dot != std::string::npos && dot > 0)
        name.resize(dot);
    fails_.title = v.valid ? v.title : local ? name : "";
    fails_.card = card;
    fails_.seq++;
    fails_.card_seq += card;
    if (std::exchange(fail_edge_, false)) {
        fails_.run++;
        fails_.run_n = 0;
    }
    fails_.run_n++;
}

void Player::prev(PrevTo to)
{
    Held h{Held::Prev};
    h.prev = to;
    if (hold(std::move(h)) || q_.empty())
        return;
    if (station_alone()) {
        if (station_step_)
            station_step_(-1);
        return;
    }
    if (!(card_ready() || area_act(Act::Prev, to)) || (station() && q_.prev_slot() < 0))
        return;
    if (station())
        to = PrevTo::Song;
    if (eng_) {
        press_word_ = eng_->loss_word();
        fail_reset();
        edge(PlayEdge::Seek, current_key(), position_ms());
        touched_ = now_;
        if (to == PrevTo::ByTime ? prev_restarts() : to == PrevTo::Restart) {
            session_.seek(0);
            return;
        }
        if (q_.prev_slot() >= 0)
            start_drop("new");
        if (!line_stopped(false))
            session_.prev();
        return;
    }
    int s = q_.prev_slot();
    if (s >= 0)
        q_.select_slot((uint32_t)s);
}

void Player::toggle_shuffle()
{
    if (hold({Held::Shuffle}) || q_.empty() || book_queue())
        return;
    q_.set_shuffle(!q_.shuffle());
    if (eng_)
        requeue();
    save_queue();
    save_state();
}

void Player::set_shuffle(bool on)
{
    Held h{Held::ShuffleTo};
    h.on = on;
    if (!hold(std::move(h)) && on != q_.shuffle())
        toggle_shuffle();
}

void Player::cycle_repeat()
{
    if (!hold({Held::Cycle}))
        set_repeat(next_repeat(q_.repeat()));
}

void Player::set_repeat(fa::Repeat r)
{
    Held h{Held::RepeatTo};
    h.repeat = r;
    if (hold(std::move(h)) || r == q_.repeat() || book_queue())
        return;
    q_.set_repeat(r);
    if (eng_ && !q_.empty())
        requeue();
    save_state();
}

void Player::host_step(int n, bool up, int64_t now)
{
    if (up && num_ >= max_pct_)
        return;
    n = std::clamp(n, 0, up ? max_pct_ : 100);
    if (n == num_ || over_limit(scale_n(n, max_), vol_) || !host_(n))
        return;
    num_ = n;
    vol_ = scale_n(n, max_);
    clamped_ = false;
    touched_ = now;
}

void Player::host_volume(int n)
{
    num_ = std::clamp(n, 0, 100);
    vol_ = scale_n(num_, max_);
}

void Player::step_volume(int detents, int64_t now)
{
    if (volume_fixed())
        return;
    if (host_) {
        if (detents)
            host_step(num_ + detents * step_pct_, detents > 0, now);
        return;
    }
    if (!board::kVolumeCurve || headset()) {
        int v = std::min(volume_step(vol_, detents, step_pct_), std::max(vol_, volume_cap()));
        if (v == vol_ || over_limit(v, vol_))
            return;
        vol_ = v;
        clamped_ = false;
        push_volume();
        touched_ = now;
        return;
    }
    if (!detents)
        return;
    int p = curve_target(num_, vol_, detents);
    int v = scale_n(p, max_);
    if ((detents > 0 && v < vol_) || (detents < 0 && v > vol_) || (v == vol_ && p == num_))
        return;
    if (over_limit(v, vol_))
        return;
    num_ = p;
    clamped_ = false;
    touched_ = now;
    if (v == vol_)
        return;
    vol_ = v;
    push_volume();
}

int Player::curve_target(int num, int vol, int detents) const
{
    int p = num;
    if (scale_n(p, max_) != vol) {
        p = detents > 0 ? 0 : 100;
        while (detents > 0 ? p < 100 && scale_n(p, max_) <= vol : p > 0 && scale_n(p, max_) >= vol)
            p += detents > 0 ? 1 : -1;
        while (p > 0 && scale_n(p - 1, max_) == scale_n(p, max_))
            p--;
    } else {
        do
            p = std::clamp(p + detents * step_pct_, 0, 100);
        while (!fa::kDspFineGain && p > 0 && p < 100 && scale_n(p, max_) == vol);
    }
    return p;
}

int Player::percent_after(int detents, bool phone) const
{
    if (!detents || (!phone && volume_fixed()))
        return phone ? phone_number() : shown_percent();
    int dir = detents > 0 ? 1 : -1, num = phone ? phone_number() : num_, vol = phone ? phone_level() : vol_;
    bool curve = board::kVolumeCurve && !headset();
    for (int i = 0; i < std::abs(detents); i++) {
        if (host_) {
            if (dir > 0 && num >= max_pct_)
                break;
            num = std::clamp(num + dir * step_pct_, 0, dir > 0 ? max_pct_ : 100);
            vol = scale_n(num, max_);
        } else if (!curve) {
            vol = std::min(volume_step(vol, dir, step_pct_), std::max(vol, volume_cap()));
        } else {
            int p = curve_target(num, vol, dir), v = scale_n(p, max_);
            if ((dir > 0 && v < vol) || (dir < 0 && v > vol) || (v == vol && p == num))
                break;
            num = p;
            vol = v;
        }
    }
    return curve ? num : volume_percent(vol);
}

void Player::set_volume(int v, int64_t now, bool dac)
{
    if (host_) {
        int p = volume_percent(v);
        host_step(p, p > num_, now);
        return;
    }
    v = snap(std::min(v, std::max(vol_, volume_cap())), dac);
    if (over_limit(v, vol_))
        return;
    if (v == vol_) {
        if (dac) {
            keep_number();
            back_moved();
        }
        return;
    }
    vol_ = v;
    clamped_ = false;
    if (!headset() || dac)
        keep_number();
    if (dac)
        back_moved();
    push_volume();
    touched_ = now;
}

#if FD_DEVCTL
void Player::hush(bool on)
{
    if (!on && !host_ && vol_ > 0) {
        vol_ = 0;
        clamped_ = false;
        if (!headset())
            keep_number();
        push_volume();
        touched_ = now_;
    }
    hush_ = on;
    save_state();
}

bool Player::over_limit(int to, int from)
{
    bool over = limit_ >= 0 && to > std::max(from, limit_);
    blocked_ = blocked_ || over;
    return over;
}
#endif

void Player::set_number(int p, int64_t now)
{
    if (volume_fixed())
        return;
    if (host_) {
        host_step(p, p > num_, now);
        return;
    }
    p = std::clamp(p, 0, 100);
    bool scaled = board::kVolumeCurve && !headset();
    int v = std::min(scale_n(p, scaled ? max_ : fa::kMaxVolume), volume_cap());
    if (scaled && p == num_)
        v = std::min(v, vol_);
    if (over_limit(v, vol_))
        return;
    if (scaled)
        num_ = p;
    clamped_ = false;
    touched_ = now;
    if (v == vol_)
        return;
    vol_ = v;
    push_volume();
}

void Player::set_phone_number(int p, int64_t now)
{
    if constexpr (board::kHybrid) {
        p = std::clamp(p, 0, 100);
        int v = std::min(scale_n(p, board::kVolumeCurve ? max_ : fa::kMaxVolume), volume_cap());
        if (over_limit(v, phone_level()))
            return;
        phone_num_ = board::kVolumeCurve ? p : volume_percent(v);
        touched_ = now;
        if (v == phone_vol_)
            return;
        saved_phone_ = -1;
        phone_vol_ = v;
        push_phone();
    } else {
        (void)p;
        (void)now;
    }
}

void Player::step_phone(int detents, int64_t now)
{
    if constexpr (board::kHybrid) {
        if (!detents)
            return;
        int vol = phone_level();
        if (!board::kVolumeCurve) {
            set_phone_volume(volume_step(vol, detents, step_pct_), now);
            return;
        }
        int num = phone_number(), p = curve_target(num, vol, detents), v = scale_n(p, max_);
        if ((detents > 0 ? v >= vol : v <= vol) && (v != vol || p != num))
            set_phone_number(p, now);
    } else {
        (void)detents;
        (void)now;
    }
}

void Player::set_phone_volume(int n, int64_t now)
{
    if constexpr (board::kHybrid) {
        int v = snap(std::min(n, volume_cap()));
        if (over_limit(v, phone_level()))
            return;
        touched_ = now;
        if (v != phone_vol_)
            set_phone_to(v, -1);
    } else {
        (void)n;
        (void)now;
    }
}

int Player::headset_level(const std::string& address) const
{
    for (const fa::HeadsetLevel& l : levels_)
        if (l.address == address)
            return l.moved ? l.volume : std::min(l.volume, level_top_);
    return -1;
}

int Player::jack_level() const
{
    if (headset())
        return jack_vol_;
    if (clamped_)
        return saved_vol_;
    if (!usb_ || wired_vol_ < 0)
        return vol_;
    return under_gain(wired_vol_, std::max(0, full_scale_n(fs_) - full_scale_n(wired_fs_)));
}

int Player::headset_start(const std::string& address) const
{
    int own = headset_level(address);
    return own >= 0 ? own : std::min(percent_volume(kHeadsetStartPercent), level_top_);
}

void Player::set_headset_volume(int n, const std::string& address)
{
    bool first = address.empty() || (!levels_.empty() && levels_[0].address == address && levels_[0].volume == n);
    if (!address.empty() && first)
        levels_[0].moved = true;
    if (n == headset_vol_ && first)
        return;
    headset_vol_ = n;
    touched_ = now_;
    if (first)
        return;
    forget_headset(address);
    levels_.insert(levels_.begin(), {address, n, true});
    if (levels_.size() > fa::kHeadsetLevels)
        levels_.pop_back();
}

void Player::own_headset(const std::string& address)
{
    if (headset_vol_ < 0 || address.empty())
        return;
    for (fa::HeadsetLevel& l : levels_)
        if (l.address == address) {
            l.volume = std::min(l.volume, headset_vol_);
            return;
        }
    if (levels_.empty())
        levels_.push_back({address, headset_vol_, false});
}

void Player::keep_headset(int n, const std::string& address)
{
    if (address.empty())
        return;
    auto l = std::find_if(levels_.begin(), levels_.end(),
                          [&](const fa::HeadsetLevel& x) { return x.address == address; });
    if (l != levels_.end()) {
        *l = {address, n, true};
    } else {
        if (levels_.size() >= fa::kHeadsetLevels)
            levels_.pop_back();
        levels_.push_back({address, n, true});
    }
    touched_ = now_;
}

void Player::forget_headset(const std::string& address)
{
    auto l = std::find_if(levels_.begin(), levels_.end(),
                          [&](const fa::HeadsetLevel& x) { return x.address == address; });
    if (l == levels_.end())
        return;
    levels_.erase(l);
    touched_ = now_;
}

int Player::slot_of_key(uint32_t key) const
{
    int row = q_.row_of_key(key);
    return row < 0 ? -1 : (int)q_.slot_of((uint32_t)row);
}

void Player::play_at(uint32_t slot)
{
    play_entry(key_at(slot));
}

bool Player::play_entry(uint32_t key, uint32_t ms, bool paused)
{
    supersede();
    bool post = start_up_us_ >= 0 && start_post_;
    int64_t up = std::exchange(start_up_us_, -1);
    int s = slot_of_key(key);
    bool ok = s >= 0 && (card_ready() || area_row(q_.row_at((uint32_t)s)) || station_row(q_.row_at((uint32_t)s)));
    if (ok) {
        if (eng_) {
            press_word_ = eng_->loss_word();
            start_key_ = key;
            push_start((uint32_t)s, paused, up, post, nullptr, ms);
            session_.take_stop();
        } else {
            q_.select_slot((uint32_t)s);
            shown_ = paused ? fa::Session::Status::Paused : fa::Session::Status::Playing;
        }
        save_state();
    }
    std::vector<Held> adds;
    adds.swap(adds_);
    run_held(std::move(adds));
    return ok;
}

void Player::removed(bool tail)
{
    bool end = tail && !q_.empty() && q_.repeat() != fa::Repeat::All;
    if (q_.empty())
        queue_gone_ = true;
    else if (tail && !end)
        q_.select_slot(0);
    if (eng_ && end) {
        start_drop("end");
        session_.end_here();
        cut_end_ = true;
    } else if (eng_) {
        requeue();
    } else if (end || q_.empty()) {
        shown_ = fa::Session::Status::Stopped;
    }
    save_queue();
    save_state();
}

bool Player::remove_at(uint32_t slot)
{
    if (slot >= q_.count())
        return false;
    uint32_t row = q_.row_at(slot);
    bool tail = !stopped() && slot == q_.current_slot() && slot + 1 == q_.count();
    if (tail)
        write_spot(-1, true);
    if (!q_.remove_slot(slot))
        return false;
    if (row < rows_.size())
        rows_.erase(rows_.begin() + row);
    removed(tail);
    return true;
}

void Player::drop_track(uint32_t track, const std::string& path)
{
    if (append_)
        append_->drops.push_back(path);
    if (paths_)
        drops_.push_back(path);
    if (build_) {
        Held h{Held::Drop};
        h.paths = {path};
        hold(std::move(h));
    }
    for (uint32_t s = q_.count(); s-- > 0;)
        if (track_at(s) == track)
            remove_at(s);
}

void Player::drop_tracks(const std::vector<uint32_t>& tracks, const std::vector<std::string>& paths)
{
    if (append_)
        append_->drops.insert(append_->drops.end(), paths.begin(), paths.end());
    if (paths_)
        drops_.insert(drops_.end(), paths.begin(), paths.end());
    if (build_) {
        Held h{Held::Drop};
        h.paths = paths;
        hold(std::move(h));
    }
    bool tail = !stopped() && !q_.empty();
    for (uint32_t s = q_.current_slot(); tail && s < q_.count(); s++)
        tail = std::find(tracks.begin(), tracks.end(), track_at(s)) != tracks.end();
    if (tail)
        write_spot(-1, true);
    bool gone = false;
    for (uint32_t s = q_.count(); s-- > 0;) {
        if (std::find(tracks.begin(), tracks.end(), track_at(s)) == tracks.end())
            continue;
        uint32_t row = q_.row_at(s);
        if (!q_.remove_slot(s))
            continue;
        if (row < rows_.size())
            rows_.erase(rows_.begin() + row);
        gone = true;
    }
    if (!gone)
        return;
    removed(tail);
}

void Player::clear(bool area)
{
    adopt_ = false;
    adds_.clear();
    cancel_append();
    std::vector<Held> keep = drop_build();
    write_spot(-1, true);
    drop_paths();
    bool from_book = book_queue();
    q_.set(fa::Rows(), 0, false);
    if (from_book)
        q_.set_repeat(music());
    end_clear();
    rows_.clear();
    missing_.clear();
    if (eng_)
        requeue();
    else
        shown_ = fa::Session::Status::Stopped;
    forget_queue(area, true);
    save_state();
    run_held(std::move(keep));
}

void Player::forget_queue(bool area, bool card)
{
    queue_gone_ = false;
    if (!persist_ || !eng_)
        return;
    std::string ad = area && cards_ ? area_dir() : std::string();
    std::string qd = !card ? std::string() : cards_ ? card_ : dir_, jd = card ? join_dir() : std::string();
    if (!ad.empty())
        persist_->remove(ad + "/queue.bin", ad);
    if (!qd.empty())
        persist_->remove(qd + "/queue.bin", qd);
    if (!jd.empty())
        persist_->remove(jd + "/" + kQueueSrcFile, jd);
    if (queue_hook_ && (!ad.empty() || !qd.empty()))
        queue_hook_(queue_card(), {});
}

bool Player::move_one(uint32_t slot, int dir)
{
    bool list = !q_.shuffle();
    uint32_t to = (uint32_t)((int64_t)slot + dir);
    if (!q_.move_slot(slot, dir))
        return false;
    if (list && slot < rows_.size() && to < rows_.size())
        std::swap(rows_[slot], rows_[to]);
    return true;
}

bool Player::move_at(uint32_t slot, int dir)
{
    if (!move_one(slot, dir))
        return false;
    if (eng_)
        requeue();
    save_queue();
    save_state();
    return true;
}

bool Player::move_to(uint32_t slot, uint32_t to)
{
    if (slot >= q_.count() || to >= q_.count())
        return false;
    if (slot == to)
        return true;
    int dir = to > slot ? 1 : -1;
    bool ok = true;
    for (uint32_t s = slot; ok && s != to; s += dir)
        ok = move_one(s, dir);
    if (eng_)
        requeue();
    save_queue();
    save_state();
    return ok;
}

bool Player::play_next_at(uint32_t slot)
{
    uint32_t cur = q_.current_slot();
    if (slot >= q_.count() || slot == cur || slot == cur + 1)
        return false;
    uint32_t to = slot < cur ? cur : cur + 1;
    int dir = to > slot ? 1 : -1;
    for (uint32_t s = slot; s != to; s += dir)
        move_one(s, dir);
    if (eng_)
        requeue();
    save_queue();
    save_state();
    return true;
}

int64_t Player::duration_ms() const
{
    if (!shot_durs_.empty())
        return q_.empty() ? 0 : shot_durs_[slot() % shot_durs_.size()];
    uint32_t t = track();
    if (const TrackView* v = remote_.get(t))
        return v->dur_ms;
    return snap_ && t < snap_->tracks() ? snap_->track(t).dur_ms : 0;
}

void Player::seek_ms(int64_t ms, bool follow)
{
    if (station())
        return;
    if (!eng_ && !q_.empty()) {
        idle_pos_ = std::max<int64_t>(0, ms);
        idle_at_ = shot_now_ ? shot_now_() : 0;
    }
    if (at_end() && (card_ready() || area_act(Act::Here))) {
        if (uint32_t rate = file_rate()) {
            edge(PlayEdge::Seek, current_key(), position_ms());
            start_drop("new");
            session_.play_slot(q_.current_slot(), (uint64_t)std::max<int64_t>(0, ms) * rate / 1000, true, rate);
            if (!follow)
                write_spot(std::max<int64_t>(0, ms), false);
            save_state();
        }
        return;
    }
    if (!eng_ || q_.empty() || session_.status() == fa::Session::Status::Stopped)
        return;
    uint32_t rate = session_.position_rate();
    if (!rate)
        rate = file_rate();
    if (!rate)
        return;
    edge(PlayEdge::Seek, current_key(), position_ms());
    session_.seek((uint64_t)std::max<int64_t>(0, ms) * rate / 1000, rate);
    touched_ = now_;
    if (!follow)
        write_spot(std::max<int64_t>(0, ms), false);
}

bool Player::chapter_of(uint32_t t, uint32_t& album) const
{
    if (!snap_ || t >= snap_->tracks() || !snap_->track(t).kind || snap_->track(t).album >= snap_->albums())
        return false;
    album = snap_->track(t).album;
    return true;
}

bool Player::book() const
{
    uint32_t a;
    return books_on() && chapter_of(track(), a);
}

bool Player::book_queue() const
{
    return books_on() && !q_.empty() && is_book_origin(q_.origin(q_.current_row()));
}

bool Player::stretches() const
{
    uint32_t t = track();
    if (!snap_ || t >= snap_->tracks())
        return false;
    const LibTrack& tr = snap_->track(t);
    return tr.depth != 1 && tr.rate >= fa::kStretchRateMin && tr.rate <= fa::kStretchRateMax &&
           (tr.channels == 1 || tr.channels == 2);
}

uint32_t Player::book_speed() const
{
    uint32_t a;
    const BookSpot* b =
        books_on() && marks_ && chapter_of(track(), a) ? marks_->book(album_key(*snap_, a)) : nullptr;
    return b ? b->speed : fa::kStretchUnity;
}

uint32_t Player::speed_of(uint32_t row) const
{
    uint32_t a;
    bool chapter = books_on() && chapter_of(track_of_row(row), a);
    const BookSpot* b = marks_ && chapter ? marks_->book(album_key(*snap_, a)) : nullptr;
    return b ? b->speed : fa::kStretchUnity;
}

uint32_t Player::applied_speed() const { return eng_ ? session_.speed() : book_speed(); }

bool Player::set_book_speed(uint32_t pct)
{
    BookSpot b;
    if (pct < fa::kStretchMin || pct > fa::kStretchMax || q_.empty() || !spot_of(track(), position_ms(), b))
        return false;
    const BookSpot* was = marks_->book(b.key);
    if (was && (stopped() || idle_restore() || (!book_queue() && spot_stays(b.key, track(), b.file_ms))))
        b = *was;
    b.speed = (uint16_t)pct;
    marks_->set_book(b, ++save_);
    if (!book_queue())
        save_state();
    if (eng_)
        session_.respeed();
    return true;
}

bool Player::spot_of(uint32_t t, int64_t pos_ms, BookSpot& out) const
{
    uint32_t album;
    PathRec pr;
    if (!marks_ || !chapter_of(t, album))
        return false;
    if (!snap_->path(t, pr)) {
        fprintf(stderr, "funeos: book spot not written, a chapter's path record could not be read\n");
        return false;
    }
    uint64_t key = album_key(*snap_, album);
    const BookSpot* was = marks_->book(key);
    out = was ? *was : BookSpot();
    out.key = key;
    out.name = book_name(*snap_, album);
    out.path = hash64(pr.path);
    out.size = (uint64_t)pr.size;
    out.mtime = pr.mtime;
    out.base = hash64(base_of(pr.path));
    const LibTrack& tr = snap_->track(t);
    uint32_t pos = (uint32_t)std::clamp<int64_t>(pos_ms, 0, tr.dur_ms ? (int64_t)tr.dur_ms : (int64_t)INT32_MAX);
    out.file_ms = tr.begin_ms + pos;
    if (!book_open(album)) {
        uint64_t before = 0;
        const LibAlbum& al = snap_->album(album);
        for (uint32_t j = 0; j < al.count && snap_->album_track(al.first + j) != t; j++)
            before += snap_->track(snap_->album_track(al.first + j)).dur_ms;
        out.book_ms = (uint32_t)std::min<uint64_t>(before + pos, UINT32_MAX);
    }
    out.flags &= (uint8_t)~kBookFinished;
    return true;
}

bool Player::book_open(uint32_t album) const
{
    const char* scope = snap_->str(snap_->album(album).scope);
    return !not_read_.empty() && scope[0] == '/' && not_read_scope(not_read_, scope + 1);
}

bool Player::spot_stays(uint64_t key, uint32_t t, uint32_t file_ms) const
{
    uint32_t album, index = 0, ms = 0;
    const BookSpot* b = marks_->book(key);
    if (!b || !b->path || !chapter_of(t, album))
        return false;
    if (b->flags & kBookFinished)
        return true;
    const LibAlbum& al = snap_->album(album);
    std::vector<uint32_t> all(al.count);
    for (uint32_t j = 0; j < al.count; j++)
        all[j] = snap_->album_track(al.first + j);
    bool unread = false;
    if (!locate(all, *b, index, ms, &unread))
        return unread;
    if (all[index] != t)
        return index + 1 >= al.count || all[index + 1] != t;
    return file_ms < snap_->track(t).begin_ms + ms;
}

void Player::write_spot(int64_t pos_ms, bool leave)
{
    BookSpot b;
    if (!books_on() || q_.empty() ||
        (pos_ms < 0 && ((stopped() && last_status_ != fa::Session::Status::Playing) || idle_restore())) ||
        !spot_of(track(), pos_ms < 0 ? position_ms() : pos_ms, b) ||
        (!book_queue() && spot_stays(b.key, track(), b.file_ms)))
        return;
    if (leave && (playing() || last_status_ == fa::Session::Status::Playing)) {
        int64_t w = wall();
        b.paused = wall_year_ok(w) ? w : 0;
        paused_at_[b.key] = boot_ms();
    }
    marks_->set_book(b, ++save_);
}

bool Player::locate(const std::vector<uint32_t>& all, const BookSpot& b, uint32_t& index, uint32_t& ms,
                    bool* unread) const
{
    PathRec pr;
    uint32_t last = kNone, file = kNone;
    bool same = false, bad = false;
    if (unread)
        *unread = false;
    for (int pass = 0; pass < 2 && file == kNone && !bad; pass++) {
        last = kNone;
        for (uint32_t j = 0; j < all.size() && file == kNone; j++) {
            const LibTrack& tr = snap_->track(all[j]);
            if (tr.path == last)
                continue;
            last = tr.path;
            if (!snap_->path(all[j], pr)) {
                bad = true;
                continue;
            }
            bool size = (uint64_t)pr.size == b.size && pr.mtime == b.mtime;
            if (pass == 0 ? hash64(pr.path) == b.path : size && hash64(base_of(pr.path)) == b.base) {
                file = tr.path;
                same = size;
            }
        }
    }
    if (bad && file == kNone) {
        if (unread)
            *unread = true;
        return false;
    }
    if (file != kNone && same) {
        uint32_t hit = kNone;
        for (uint32_t j = 0; j < all.size(); j++) {
            const LibTrack& tr = snap_->track(all[j]);
            bool later = hit == kNone || tr.begin_ms >= snap_->track(all[hit]).begin_ms;
            if (tr.path == file && tr.begin_ms <= b.file_ms && later)
                hit = j;
        }
        if (hit != kNone) {
            const LibTrack& tr = snap_->track(all[hit]);
            index = hit;
            ms = std::min(b.file_ms - tr.begin_ms, tr.dur_ms);
            return true;
        }
    }
    uint64_t at = 0;
    for (uint32_t j = 0; j < all.size(); j++) {
        uint32_t d = snap_->track(all[j]).dur_ms;
        if (b.book_ms < at + d) {
            index = j;
            ms = (uint32_t)(b.book_ms - at);
            return true;
        }
        at += d;
    }
    return false;
}

int64_t Player::boot_ms() const { return boot_ ? boot_() : clock_ms(CLOCK_BOOTTIME); }

uint32_t Player::stepped(const BookSpot& b, uint32_t ms) const
{
    bool far = true;
    auto it = paused_at_.find(b.key);
    int64_t w = wall();
    if (b.paused && wall_year_ok(b.paused) && wall_year_ok(w) && w >= b.paused)
        far = w - b.paused >= kStepAfterMs / 1000;
    else if (it != paused_at_.end())
        far = boot_ms() - it->second >= kStepAfterMs;
    return far ? (uint32_t)std::max<int64_t>(0, (int64_t)ms - kStepBackMs) : ms;
}

bool Player::book_spot(uint32_t album, uint32_t& chapter, uint32_t& ms) const
{
    if (!books_on() || !marks_ || !snap_ || album >= snap_->albums() || !snap_->book_album(album))
        return false;
    const BookSpot* b = marks_->book(album_key(*snap_, album));
    if (!b || !b->path || (b->flags & kBookFinished))
        return false;
    const LibAlbum& al = snap_->album(album);
    std::vector<uint32_t> all(al.count);
    for (uint32_t j = 0; j < al.count; j++)
        all[j] = snap_->album_track(al.first + j);
    return locate(all, *b, chapter, ms);
}

bool Player::spot_ahead() const
{
    uint32_t album;
    if (!marks_ || !chapter_of(track(), album))
        return false;
    const BookSpot* b = marks_->book(album_key(*snap_, album));
    if (!b)
        return false;
    if (b->flags & kBookFinished)
        return true;
    const LibAlbum& al = snap_->album(album);
    int64_t at = std::max<int64_t>(0, position_ms());
    for (uint32_t j = 0; j < al.count; j++) {
        uint32_t t = snap_->album_track(al.first + j);
        if (t == track())
            break;
        at += snap_->track(t).dur_ms;
    }
    return (int64_t)b->book_ms > at;
}

void Player::keep_music(fa::Repeat r)
{
    music_ = (int)r;
    if (marks_)
        marks_->set_kept_repeat((uint8_t)r, ++save_);
}

fa::Repeat Player::music() const
{
    return music_ >= 0 ? (fa::Repeat)music_ : marks_ ? (fa::Repeat)marks_->kept_repeat() : fa::Repeat::Off;
}

void Player::step_back()
{
    BookSpot b;
    int64_t pos = position_ms();
    if (!books_on() || session_.status() != fa::Session::Status::Paused ||
        last_status_ == fa::Session::Status::Playing || !spot_of(track(), pos, b) ||
        (!book_queue() && spot_stays(b.key, track(), b.file_ms)))
        return;
    uint32_t ms = stepped(b, (uint32_t)std::max<int64_t>(0, pos));
    if (ms != pos)
        seek_ms(ms);
}

bool Player::book_start(std::vector<uint32_t>& tracks, uint32_t& start, uint32_t& ms, bool from_start)
{
    uint32_t album, given = ms;
    ms = 0;
    if (tracks.empty() || start >= tracks.size() || !chapter_of(tracks[start], album))
        return true;
    if (ahead_)
        ahead_();
    const LibAlbum& al = snap_->album(album);
    std::vector<uint32_t> all(al.count);
    for (uint32_t j = 0; j < al.count; j++)
        all[j] = snap_->album_track(al.first + j);
    std::vector<uint32_t> named = tracks, chapters = all;
    std::sort(named.begin(), named.end());
    std::sort(chapters.begin(), chapters.end());
    uint32_t from = tracks[start];
    start = 0;
    if (from_start) {
        start = (uint32_t)(std::find(all.begin(), all.end(), from) - all.begin());
        if (start >= all.size())
            start = 0;
        ms = given;
    } else if (named == chapters) {
        bool live = book_live(album);
        if (!live && marks_ && marks_->books_unread(album_key(*snap_, album))) {
            fprintf(stderr, "funeos: book play failed, books.bin could not be read\n");
            return false;
        }
        if (live && playing())
            write_spot(-1, false);
        if (!book_pick(all, album, false, start, ms)) {
            fprintf(stderr, "funeos: book play failed, a chapter's path record could not be read\n");
            return false;
        }
    } else {
        start = (uint32_t)(std::find(all.begin(), all.end(), from) - all.begin());
        if (start >= all.size())
            start = 0;
    }
    tracks = std::move(all);
    return true;
}

bool Player::book_live(uint32_t album) const
{
    uint32_t a;
    if (stopped() || idle_restore() || !chapter_of(track(), a) || a != album)
        return false;
    if (!marks_ || book_queue())
        return true;
    uint32_t at = snap_->track(track()).begin_ms + (uint32_t)std::max<int64_t>(0, position_ms());
    return !spot_stays(album_key(*snap_, album), track(), at);
}

bool Player::book_pick(const std::vector<uint32_t>& all, uint32_t album, bool kept, uint32_t& start,
                       uint32_t& ms) const
{
    bool live = book_live(album);
    const BookSpot* b = marks_ ? marks_->book(album_key(*snap_, album)) : nullptr;
    uint32_t index = 0, at = 0;
    bool done = b && (b->flags & kBookFinished) && !(kept && live && playing()), unread = false;
    start = ms = 0;
    if (!done && live) {
        start = (uint32_t)(std::find(all.begin(), all.end(), track()) - all.begin());
        at = (uint32_t)std::max<int64_t>(0, position_ms());
        ms = playing() || !b ? at : stepped(*b, at);
        if (start >= all.size())
            start = ms = 0;
    } else if (!done && b && locate(all, *b, index, at, &unread)) {
        start = index;
        ms = stepped(*b, at);
    } else if (unread) {
        return false;
    }
    return true;
}

bool Player::book_resume(uint32_t album, uint32_t& chapter) const
{
    chapter = 0;
    if (!books_on() || !snap_ || album >= snap_->albums() || !snap_->book_album(album))
        return false;
    if (!book_live(album) && marks_ && marks_->books_unread(album_key(*snap_, album)))
        return false;
    const LibAlbum& al = snap_->album(album);
    std::vector<uint32_t> all(al.count);
    for (uint32_t j = 0; j < al.count; j++)
        all[j] = snap_->album_track(al.first + j);
    uint32_t ms = 0;
    return book_pick(all, album, true, chapter, ms);
}

bool Player::restore_book(uint32_t saved)
{
    if (!books_on() || !eng_ || !marks_ || !saved)
        return true;
    uint32_t album;
    if (!chapter_of(track(), album))
        return true;
    auto fail = [&](const char* why) {
        fprintf(stderr, "funeos: book restore failed, %s\n", why);
        frozen_.index = q_.current_row();
        frozen_.position = session_.position();
        frozen_.rate = session_.position_rate();
        frozen_.shuffle = q_.shuffle();
        frozen_.repeat = book_queue() ? music() : q_.repeat();
        frozen_.playing = false;
        frozen_.rev = q_.rev();
        frozen_.save = saved;
        bool from_book = book_queue();
        q_.set(fa::Rows(), 0, false);
        if (from_book)
            q_.set_repeat(music());
        rows_.clear();
        missing_.clear();
        requeue();
        link_rev_up();
        kept_rev_ = q_.rev();
        return false;
    };
    if (marks_->books_unread(album_key(*snap_, album)))
        return fail("books.bin could not be read");
    const BookSpot* b = marks_->book(album_key(*snap_, album));
    if (!b || b->seq <= saved || (b->flags & kBookFinished))
        return true;
    const LibAlbum& al = snap_->album(album);
    std::vector<uint32_t> all(al.count);
    for (uint32_t j = 0; j < al.count; j++)
        all[j] = snap_->album_track(al.first + j);
    uint32_t index, at, slot = kNone;
    bool unread = false;
    if (!locate(all, *b, index, at, &unread))
        return unread ? fail("a chapter's path record could not be read") : true;
    for (uint32_t s = 0; s < q_.count() && slot == kNone; s++)
        if (track_at(s) == all[index])
            slot = s;
    if (slot != kNone)
        session_.play_slot(slot, at, true, 1000);
    return true;
}

bool Player::end_spot(uint32_t t, uint32_t& to, BookSpot& b) const
{
    uint32_t album, j = 0;
    if (!chapter_of(t, album))
        return false;
    const LibAlbum& al = snap_->album(album);
    while (j < al.count && snap_->album_track(al.first + j) != t)
        j++;
    bool last = j + 1 >= al.count, open = last && book_open(album);
    to = open ? t : snap_->album_track(al.first + (last ? 0 : j + 1));
    if (!spot_of(to, open ? snap_->track(t).dur_ms : 0, b))
        return false;
    if (last && !open)
        b.flags |= kBookFinished;
    return true;
}

void Player::book_end(int row)
{
    if (!books_on() || row < 0)
        return;
    uint32_t to, t = track_at(q_.slot_of((uint32_t)row));
    BookSpot b;
    if (!end_spot(t, to, b))
        return;
    if (!is_book_origin(q_.origin((uint32_t)row)) &&
        spot_stays(b.key, t, snap_->track(t).begin_ms + snap_->track(t).dur_ms))
        return;
    int64_t w = wall();
    b.paused = wall_year_ok(w) ? w : 0;
    paused_at_[b.key] = boot_ms();
    marks_->set_book(b, ++save_);
}

bool Player::book_from(uint32_t t, bool live, uint32_t& ms) const
{
    uint32_t album, chapter = 0, at = 0;
    if (!books_on() || !chapter_of(t, album) ||
        (!book_live(album) && marks_ && marks_->books_unread(album_key(*snap_, album))))
        return false;
    if (live && book_live(album)) {
        ms = (uint32_t)std::max<int64_t>(0, position_ms());
        return track() == t;
    }
    const LibAlbum& al = snap_->album(album);
    std::vector<uint32_t> all(al.count);
    for (uint32_t j = 0; j < al.count; j++)
        all[j] = snap_->album_track(al.first + j);
    if (!book_pick(all, album, false, chapter, at) || all[chapter] != t)
        return false;
    ms = at;
    return true;
}

void Player::web_spot(uint32_t t, int64_t ms, bool end, bool whole)
{
    uint32_t album, cur = kNone, to = t;
    if (!books_on() || !marks_ || !chapter_of(t, album) || marks_->books_unread(album_key(*snap_, album)))
        return;
    bool here = book_queue() && chapter_of(track(), cur) && cur == album;
    if (here && playing())
        return;
    BookSpot b;
    if (end ? !end_spot(t, to, b) : !spot_of(t, ms, b))
        return;
    const LibTrack& tr = snap_->track(t);
    if (!whole && spot_stays(b.key, t, tr.begin_ms + (end ? tr.dur_ms : (uint32_t)std::max<int64_t>(0, ms))))
        return;
    int64_t w = wall();
    b.paused = wall_year_ok(w) ? w : 0;
    paused_at_[b.key] = boot_ms();
    marks_->set_book(b, ++save_);
    if (!here || !eng_)
        return;
    uint32_t slot = kNone, at = b.file_ms - snap_->track(to).begin_ms;
    for (uint32_t s = 0; s < q_.count() && slot == kNone; s++)
        if (track_at(s) == to)
            slot = s;
    if (slot == kNone)
        return;
    session_.play_slot(slot, at, true, 1000);
    last_key_ = idle_key_ = current_key();
    restores_++;
}

uint64_t Player::book_loaded() const
{
    uint32_t album;
    bool here = books_on() && marks_ && eng_ && book_queue() && !playing() && chapter_of(track(), album);
    return here ? album_key(*snap_, album) : 0;
}

void Player::book_moved()
{
    uint32_t album, chapter = 0, at = 0, slot = kNone;
    if (!book_loaded() || !chapter_of(track(), album) || !book_spot(album, chapter, at))
        return;
    uint32_t to = snap_->album_track(snap_->album(album).first + chapter);
    for (uint32_t s = 0; s < q_.count() && slot == kNone; s++)
        if (track_at(s) == to)
            slot = s;
    if (slot == kNone)
        return;
    paused_at_.erase(album_key(*snap_, album));
    save_ = std::max(save_, marks_->books_save());
    session_.play_slot(slot, at, true, 1000);
    last_key_ = idle_key_ = current_key();
    restores_++;
}

void Player::skip_to(uint32_t slot, int64_t ms)
{
    if (slot == q_.current_slot() && session_.status() != fa::Session::Status::Stopped) {
        seek_ms(ms);
        return;
    }
    fail_reset();
    edge(PlayEdge::Seek, current_key(), position_ms());
    start_drop("new");
    session_.play_slot(slot, (uint64_t)std::max<int64_t>(0, ms), session_.status() != fa::Session::Status::Playing,
                       1000);
    write_spot(ms, false);
}

bool Player::skip_ms(int64_t ms)
{
    uint32_t album, a;
    if (!eng_ || q_.empty() || !card_ready() || !chapter_of(track(), album))
        return false;
    int64_t to = position_ms() + ms, dur = snap_->track(track()).dur_ms;
    if (!book_queue()) {
        if (dur && to >= dur) {
            if (q_.next_slot() < 0)
                return false;
            write_spot(dur, false);
            next();
        } else {
            skip_to(q_.current_slot(), std::max<int64_t>(0, to));
        }
        return true;
    }
    uint32_t s = q_.current_slot();
    auto ours = [&](uint32_t slot) { return slot < q_.count() && chapter_of(track_at(slot), a) && a == album; };
    auto len = [&](uint32_t slot) { return (int64_t)snap_->track(track_at(slot)).dur_ms; };
    while (to < 0 && s > 0 && ours(s - 1) && len(s - 1)) {
        s--;
        to += len(s);
    }
    to = std::max<int64_t>(0, to);
    while (len(s) && to >= len(s) && ours(s + 1)) {
        to -= len(s);
        s++;
    }
    skip_to(s, len(s) ? std::min(to, len(s)) : to);
    return true;
}

void Player::arm_end(bool on)
{
    if (eng_ && !on)
        session_.take_stop();
    if (!eng_ || (!on && !session_.stop_key()))
        return;
    if (on) {
        drain();
        arm_gen_++;
    }
    session_.stop_after(on ? current_key() : 0);
}

void Player::end_clear()
{
    if (eng_ && session_.stop_key())
        session_.stop_after(0);
}

bool Player::output(uint32_t& rate, fa::OutFormat& format, bool& dop) const
{
    if (!rate_ || rate_key_ != current_key())
        return false;
    rate = rate_;
    format = out_format_;
    dop = out_dop_;
    return true;
}

uint32_t Player::current_key() const { return q_.empty() ? 0 : q_.key(q_.current_row()); }

uint32_t Player::track_rate() const
{
    uint32_t t = track();
    if (const TrackView* v = remote_.get(t))
        return v->rate;
    return snap_ && t < snap_->tracks() ? snap_->track(t).rate : 0;
}

std::string Player::missing_name(uint32_t slot) const
{
    if (!snap_ || slot >= q_.count())
        return {};
    uint32_t t = track_at(slot);
    std::string p(q_.path(q_.row_at(slot)));
    if (remote_track(t) || t < snap_->tracks() || !in_root(p))
        return {};
    size_t s = p.find_last_of('/');
    std::string n = s == std::string::npos ? p : p.substr(s + 1);
    size_t d = n.find_last_of('.');
    return d == std::string::npos || d == 0 ? n : n.substr(0, d);
}

TrackView Player::info(uint32_t t) const
{
    if (remote_track(t)) {
        const TrackView* v = remote_.get(t);
        return v ? *v : TrackView();
    }
    TrackView v;
    if (!snap_ || t >= snap_->tracks())
        return v;
    const LibTrack& tr = snap_->track(t);
    v.valid = true;
    v.id = tr.id;
    v.title = snap_->str(tr.title);
    v.artist = snap_->str(tr.artist);
    if (tr.album < snap_->albums()) {
        v.album = snap_->str(snap_->album(tr.album).title);
        v.album_artist = snap_->str(snap_->album(tr.album).artist);
    }
    v.track_no = tr.track_no;
    v.disc_no = tr.disc_no;
    v.dur_ms = tr.dur_ms;
    v.rate = tr.rate;
    v.dsd = tr.depth == 1;
    return v;
}

bool Player::dsd_source() const
{
    uint32_t t = track();
    return t != kNone && snap_ && t < snap_->tracks() && snap_->track(t).depth == 1;
}

uint32_t Player::file_rate() const { return rate_of(track()); }

uint32_t Player::rate_of(uint32_t t) const
{
    if (remote_track(t)) {
        const TrackView* v = remote_.get(t);
        return v ? v->rate : 0;
    }
    if (t == kNone || !snap_ || t >= snap_->tracks())
        return 0;
    const LibTrack& lt = snap_->track(t);
    if (lt.depth != 1)
        return lt.rate;
    return dop_ && fa::dop_rate(lt.rate) ? fa::dop_rate(lt.rate)
                                         : fa::dsd_pcm_rate(lt.rate, mix_scope_ ? fa::DsdPcm::Mix : fa::DsdPcm::Full);
}

void Player::drain()
{
    auto fail_gen = [](const fa::EngineEvent& e) { return e.type == fa::EngineEvent::OpenFailed ? e.gen : e.token; };
    fa::EngineEvent ev;
    while (eng_->poll(ev)) {
        if (ev.type == fa::EngineEvent::LiveDelay) {
            live_tok_ = ev.token;
            live_frames_ = ev.delay;
            continue;
        }
        if (ev.type == fa::EngineEvent::LiveEnded)
            live_ended_ = ev.token;
        if (ev.type == fa::EngineEvent::LaneEnded) {
            lane_ended_ = ev.token;
            if (ev.delay == fa::LaneOpen)
                fprintf(stderr, "funeos: open failed: live\n");
        }
        if (ev.type == fa::EngineEvent::Opened && start_push_us_ >= 0 && start_open_us_ < 0 &&
            ev.at_us >= start_push_us_ && ev.track == start_key_)
            start_open_us_ = ev.at_us;
        bool going = session_.status() != fa::Session::Status::Stopped;
        bool refused = ev.type == fa::EngineEvent::OpenFailed && ev.token == 1 && ev.gen;
        bool failure = ev.type == fa::EngineEvent::DecodeFailed || ev.type == fa::EngineEvent::ReadFailed || refused;
        if (asking_ && (session_.status() == fa::Session::Status::Stopped || current_key() != start_asked_))
            asking_ = false;
        bool failed = failure && !eng_->stale(fail_gen(ev));
        if (failed && asking_ && ev.track != start_asked_) {
            held_fails_.push_back(ev);
            failed = false;
        }
        if (asking_ && ev.track == start_asked_ &&
            (failure || ev.type == fa::EngineEvent::Opened || ev.type == fa::EngineEvent::Started ||
             ev.type == fa::EngineEvent::OpenFailed || ev.type == fa::EngineEvent::Parked))
            asking_ = false;
        bool rested = session_.yielded(), took = session_.handle(ev);
        if (!rested && station() && failed && ev.track == current_key()) {
            asking_ = false;
            buffering_ = false;
            paused_by_ = "station";
            rest_station();
            save_state();
        } else if (!rested && station() && going && ev.type == fa::EngineEvent::Ended && eng_->final_end(ev.gen)) {
            session_.play_slot(q_.current_slot(), 0, false, 1000);
        }
        if (ev.type == fa::EngineEvent::Ended && going && session_.status() == fa::Session::Status::Stopped)
            edge(PlayEdge::Ended, current_key(), duration_ms());
        std::vector<uint32_t> cut;
        if (ev.type == fa::EngineEvent::Ended && !station() && session_.status() == fa::Session::Status::Playing &&
            eng_->final_end(ev.gen) && !session_.holding() && !session_.postponed() &&
            session_.last_slot() < q_.count())
            cut = q_.follow(session_.last_slot(), 1);
        if (!cut.empty() && station_row(q_.row_at(cut[0]))) {
            edge(PlayEdge::Ended, current_key(), duration_ms());
            session_.play_slot(cut[0], 0, false, 1000);
            save_state();
        } else if (!cut.empty() && cut_ && is_phone(q_.row_at(cut[0]))) {
            edge(PlayEdge::Ended, current_key(), duration_ms());
            cut_ = false;
            jack_key_ = q_.key(q_.row_at(cut[0]));
            jack_hits_++;
            session_.play_slot(cut[0], 0, true, 1000);
            save_state();
        }
        int dec = -1;
        if (ev.type == fa::EngineEvent::Decoding && tag_ask_ && !eng_->stale(ev.token))
            dec = q_.row_of_key(ev.track);
        std::vector<uint32_t> nx = dec >= 0 ? q_.follow(q_.slot_of((uint32_t)dec), 1) : std::vector<uint32_t>();
        if (!nx.empty() && !owed(q_.row_at(nx[0]))) {
            const TrackView* v = remote_.get(track_of_row(q_.row_at(nx[0])));
            if (v && v->kind == RemoteKind::Phone && !v->tagged)
                tag_ask_(v->path, false);
        }
        if (ev.type == fa::EngineEvent::Started) {
            if (current_key() == ev.track && (ev.fresh || took) && !session_.stale_started()) {
                int64_t start = ev.fmt.rate ? int64_t(ev.frame * 1000 / ev.fmt.rate) : position_ms();
                int64_t back = took ? std::max<int64_t>(0, position_ms() - start) : 0;
                edge(PlayEdge::Started, ev.track, start, ev.stream, ev.fresh, back);
                starts_ += ev.fresh;
            }
            rate_ = ev.fmt.rate;
            rate_key_ = ev.track;
            out_format_ = ev.sink.format;
            out_dop_ = (ev.fmt.pad & fa::kDopFlag) != 0;
            log_event("funeos: engine started %u at %u Hz, out %d bit %u ch%s\n", ev.track, ev.fmt.rate,
                      ev.sink.format == fa::OutFormat::S16 ? 16 : ev.sink.format == fa::OutFormat::S24 ? 24 : 32,
                      ev.sink.channels, out_dop_ ? " dop" : "");
            if (start_push_us_ >= 0 && ev.fresh && ev.at_us >= start_push_us_ && ev.track == start_key_) {
                int open = start_open_us_ >= 0 ? (int)((start_open_us_ - start_push_us_) / 1000) : -1;
                int sample = (int)((ev.at_us - start_push_us_) / 1000);
                int64_t up = start_pushed_up_us_;
                int up_commit = up >= 0 ? (int)((start_bind_us_ - up) / 1000) : -1;
                int held = (int)((start_push_us_ - start_bind_us_) / 1000);
                int up_sample = up >= 0 ? (int)((ev.at_us - up) / 1000) : -1;
                int ks = slot_of_key(ev.track);
                bool opened = start_open_us_ >= 0, remote = ks >= 0 && !owed(q_.row_at((uint32_t)ks)) &&
                                                             !in_root(q_.path(q_.row_at((uint32_t)ks)));
                if (!opened && !remote)
                    start_ms_[start_n_++ % 8] = sample;
                start_opened_ = opened;
                start_lines_++;
                start_up_[0] = up_commit;
                start_up_[1] = up_sample;
                start_up_[2] = held;
                start_push_us_ = start_pushed_up_us_ = -1;
                if (log_info_on()) {
                    char bind[24], boost[24];
                    boot_secs(start_stamp_.at, bind, sizeof bind);
                    boot_secs(start_stamp_.boost, boost, sizeof boost);
                    log_info("funeos: track start %u up_commit %d open %d sample %d up_sample %d allow %d "
                             "opened %d rate %u held %d bind_at %s boost_at %s ready %d build_cpu %d\n",
                             ev.track, up_commit, open, sample, up_sample, start_allow_, opened, ev.fmt.rate, held,
                             bind, boost, start_stamp_.ready, start_stamp_.cpu);
                }
            }
        } else if (ev.type == fa::EngineEvent::SinkLost) {
            log_event("funeos: engine sink lost, %s\n", fa::lost_why_name(ev.token));
        } else if (char line[64]; fa::output_line(ev, line, sizeof line)) {
            log_event("%s\n", line);
        } else if (char trace[320]; fa::lpa_trace_line(ev, trace, sizeof trace)) {
            if (fa::lpa_trace_error(ev))
                fprintf(stderr, "%s\n", trace);
            else
                log_info("%s\n", trace);
        } else if (ev.type == fa::EngineEvent::LpaWake && ev.fresh) {
            log_info("funeos: lpa idle wait overslept %u ms, %u queued\n", ev.token, ev.track);
        } else if (ev.type == fa::EngineEvent::LpaWake) {
            log_info("funeos: lpa wake after %u ms asleep, first step %u ms later, hw +%llu, %u queued\n", ev.token,
                     ev.delay, (unsigned long long)ev.frame, ev.track);
        } else if (ev.type == fa::EngineEvent::LpaGuard) {
            log_info("funeos: lpa guard window, %u rebases, closed by %s after %u ms, lead %lld ms, main %u ms\n",
                     ev.token, ev.fresh ? "hw" : "time", ev.ms, (long long)int64_t(ev.frame), ev.delay);
        } else if (ev.type == fa::EngineEvent::DecodeFailed || ev.type == fa::EngineEvent::ReadFailed) {
            if (ev.track == current_key() && !eng_->stale(ev.token))
                start_lost_ = true;
            int row = q_.row_of_key(ev.track);
            fprintf(stderr, "funeos: %s failed: %s\n", ev.type == fa::EngineEvent::ReadFailed ? "read" : "decode",
                    row < 0 ? "?" : bt_masked(q_.path((uint32_t)row)).c_str());
            if (row >= 0 && failed &&
                !(q_.path((uint32_t)row)[0] == '/' && fa::stream_gone(std::string(q_.path((uint32_t)row)))))
                count_fail((uint32_t)row);
        } else if (ev.type == fa::EngineEvent::Buffering) {
            buffering_ = true;
        } else if (ev.type == fa::EngineEvent::BufferingEnd) {
            buffering_ = false;
        } else if (ev.type == fa::EngineEvent::StallTimeout) {
            if (session_.postponed()) {
                fprintf(stderr, "funeos: stream stalled inside a start postpone, the start released\n");
                post_due_ = true;
            } else {
                stream_stop("stalled");
            }
        } else if (ev.type == fa::EngineEvent::Parked) {
            if (station() && (session_.yielded() || eng_->stale(ev.token)))
                continue;
            buffering_ = false;
            int row = q_.row_of_key(ev.track);
            fprintf(stderr, "funeos: stream failed twice, parked at %s\n",
                    row < 0 ? "?" : bt_masked(q_.path((uint32_t)row)).c_str());
            if (session_.postponed()) {
                post_due_ = true;
            } else {
                paused_by_ = "park";
                session_.park(ev.track);
                save_state();
            }
        } else if (ev.type == fa::EngineEvent::OpenFailed) {
            if (!ev.gen || !eng_->stale(ev.gen))
                start_failed_ = true;
            int row = ev.gen ? q_.row_of_key(ev.track) : -1;
            fprintf(stderr, "funeos: open failed%s: %s\n", ev.fmt.pad & fa::kDopFlag ? " (dop)" : "",
                    ev.track == fa::kLiveTrack ? "live" : row < 0 ? "?" : bt_masked(q_.path((uint32_t)row)).c_str());
            if (row >= 0 && failed)
                count_fail((uint32_t)row);
        }
        if (!asking_ && !held_fails_.empty())
            for (const fa::EngineEvent& h : std::exchange(held_fails_, {})) {
                int row = q_.row_of_key(h.track);
                if (row >= 0 && !eng_->stale(fail_gen(h)))
                    count_fail((uint32_t)row);
            }
    }
}

bool Player::tick(int64_t now)
{
    now_ = now;
    if (lost_key_ && playing())
        lost_key_ = 0;
    if (art_keep_ && now - art_keep_at_ >= kArtKeepMs)
        art_keep_ = false;
    art_hold();
    if (!respan_.empty()) {
        bool moved = false;
        for (const auto& r : respan_) {
            int row = q_.row_of_key(r.first);
            if (row >= 0 && q_.span((uint32_t)row) == fa::Span{}) {
                q_.set_span((uint32_t)row, r.second);
                moved = true;
            }
        }
        respan_.clear();
        if (moved && eng_)
            session_.regain();
        if (moved) {
            save_queue();
            save_state();
        }
    }
    if (eng_) {
        lane_left();
        if (kJackOutputRow && line_muted_ && !eng_->live_owner()) {
            line_muted_ = false;
            if (!line_plug_)
                line_unmute();
        }
        fa::EqSet* sets[fa::kEqOuts] = {};
        {
            std::lock_guard<std::mutex> l(eq_mu_);
            std::swap(sets, eq_ready_);
            if (!eq_want_[0] && !eq_want_[1] && !eq_building_ && !eq_scanning_ && !eq_stale_[0] && !eq_stale_[1] &&
                !eq_alone_stale_[0] && !eq_alone_stale_[1])
                eq_busy_ = false;
        }
        for (int o = 0; o < fa::kEqOuts; o++)
            if (sets[o]) {
                eng_->set_eq(sets[o], fa::EqOut(o));
                eq_applied_++;
            }
        drain();
        if (session_.holding()) {
            int row = q_.row_of_key(session_.current_key());
            const TrackView* v = row < 0 ? nullptr : remote_.get(track_of_row((uint32_t)row));
            if (!v || v->kind != RemoteKind::Phone || v->tagged) {
                session_.unhold();
            } else if (now - hold_at_ >= kPhoneTagWaitMs) {
                hold_gone_ = hold_key_;
                log_event("funeos: phone %s fed without tags, no stream gain\n", bt_masked(v->path).c_str());
                session_.unhold();
            } else if (tag_ask_) {
                tag_ask_(v->path, true);
            }
        }
        if (session_.stop_hit())
            cancel_append();
        take_indexes();
        take_louds();
        pass_take();
        if (loud_dirty_ && now - loud_saved_ >= kLoudSaveMs)
            save_loud();
        uint32_t w = eng_->loss_word(), first = eng_->first_word();
        if (w != lost_done_) {
            lost_done_ = w;
            session_.lost(w);
            bool pressed = w == press_word_;
            bool stale = pressed || fa::seq_after(eng_->reopen_word(), w >> 8);
            bool pauses = (w & 0xff) != fa::LostPipe && (w & 0xff) != fa::LostWait;
            if (pauses && playing() && !stale) {
                uint32_t why = w & 0xff;
                jack_out_ = jack_out_ || (board::kPcmNeedsJack && !usb_ &&
                                          (why == fa::LostJackOut || why == fa::LostJackUnknown));
                lost_pause(fa::lost_why_name(why));
            } else if (pauses && pressed && playing() && eng_->paused() && !want_) {
                if (lost_hook_)
                    lost_hook_();
                if (eng_->loss_word() == w)
                    eng_->resume();
            }
        }
        take_words(w, first);
        if (eng_->down() && playing())
            pause();
    }
    if (want_ && build_->ready)
        finish();
    if (paths_)
        paths_tick();
    if (paths_)
        resolve_owed(q_.current_row());
    if (eng_ && session_.guards() != guards_seen_) {
        guards_seen_ = session_.guards();
        post_why_ = "guard";
        log_info("funeos: start postpone %lld ms, guard\n",
                 (long long)((fa::Engine::clock_ns(CLOCK_MONOTONIC) / 1000 - post_bind_us_) / 1000));
    }
    if (postponed() && (post_due_ || session_.release_due() || now >= post_cap_)) {
        bool turn = post_due_ || session_.release_due();
        if (start_release(turn ? "turn" : "cap") == Commit::Card)
            post_refused_ = true;
    }
    if (append_ && append_->ready)
        land_append();
    play_through();
    bool restored = restores_ != restores_seen_, moved = track_moved();
    restores_seen_ = restores_;
    restore_only_ = restored && !moved;
    bool changed = moved || restored;
    uint32_t left_key = last_key_;
    last_key_ = current_key();
    if (changed) {
        idle_pos_ = 0;
        idle_at_ = shot_now_ ? shot_now_() : 0;
    }
    if (moved && !eng_)
        starts_++;
    if (eng_) {
        int out = eng_->sink_open() | eng_->dac_route() << 1 | eng_->paused() << 2 | eng_->output_held() << 3;
        if (out != out_seen_) {
            out_seen_ = out;
            log_event("funeos: engine sink %s on the %s (eq %s), engine %s, output %s\n", out & 1 ? "open" : "closed",
                      out & 2 ? "dac" : "pipe", out & 2 ? "headphones" : "bluetooth", out & 4 ? "paused" : "running",
                      out & 8 ? "held" : "free");
        }
        uint32_t rr = eng_->rerenders();
        if (rr != rerenders_seen_) {
            rerenders_seen_ = rr;
            log_event("funeos: engine resume on the other output rendered %u frames again\n", eng_->rerendered());
        }
        bool fading = eng_->fading();
        if (fading && !fading_seen_) {
            fades_++;
            log_event("funeos: crossfade %u started\n", fades_);
        }
        fading_seen_ = fading;
        fa::FadeProbe fp;
        if (uint32_t fs = eng_->fade_probe(fp); fs != fade_in_seen_) {
            fade_in_seen_ = fs;
            if (fp.started)
                log_info("funeos: output fade in %u Hz, %u written, start %u frames, %u ms after the pcm start\n",
                         fp.rate, fp.written, fp.start, fp.ms);
            else
                log_info("funeos: output fade in %u Hz, %u written, start %u frames, before the pcm start\n", fp.rate,
                         fp.written, fp.start);
        }
    }
    fa::Session::Status st = eng_ ? session_.status() : shown_;
    if (changed && !q_.empty())
        log_event("funeos: track %u of %u: %s\n", q_.current_slot() + 1, q_.count(), bt_masked(path()).c_str());
    if (st != last_status_)
        log_event("funeos: %s\n", st == fa::Session::Status::Playing ? "playing" : st == fa::Session::Status::Paused ? "paused" : "stopped");
    bool hit = eng_ && !restored && st == fa::Session::Status::Stopped &&
               last_status_ == fa::Session::Status::Playing && !session_.ended() && session_.stop_hit();
    bool cut = std::exchange(cut_end_, false);
    if (!restored && (st == fa::Session::Status::Playing || moved))
        idle_key_ = 0;
    if (eng_ && moved && !restored && !hit && !cut)
        write_spot(-1, false);
    if (eng_ && !restored && !cut && st != last_status_ && last_status_ == fa::Session::Status::Playing) {
        int row = q_.row_of_key(left_key);
        if (st == fa::Session::Status::Stopped && session_.ended())
            book_end(q_.empty() ? -1 : (int)q_.current_row());
        else if (hit)
            book_end(row);
        else
            write_spot(-1, true);
    }
    if (changed || st != last_status_) {
        last_status_ = st;
        save_state();
    } else if (st == fa::Session::Status::Playing && now - last_save_ >= kSaveEveryMs) {
        if (paths_) {
            paths_->boost = true;
            if (pid_t tid = build_tid_.load())
                setpriority(PRIO_PROCESS, (id_t)tid, 0);
        }
        save_state(true);
        last_save_ = now_;
    } else if (touched_ >= 0 && now - touched_ >= kTouchSaveMs) {
        save_state();
    }
    return changed;
}

int64_t Player::due() const
{
    int64_t at = playing() ? last_save_ + kSaveEveryMs : -1;
    if (touched_ >= 0)
        at = at < 0 ? touched_ + kTouchSaveMs : std::min(at, touched_ + kTouchSaveMs);
    if (art_seq_)
        at = at < 0 ? now_ + kArtDrainMs : std::min(at, now_ + kArtDrainMs);
    if (postponed())
        at = at < 0 ? post_cap_ : std::min(at, post_cap_);
    if (paths_ && !paths_posted_)
        at = at < 0 ? paths_bind_ + kTailWaitMs : std::min(at, paths_bind_ + kTailWaitMs);
    if (eng_ && session_.holding())
        at = at < 0 ? hold_at_ + kPhoneTagWaitMs : std::min(at, hold_at_ + kPhoneTagWaitMs);
    return at;
}

void Player::requeue()
{
    if (q_.empty())
        start_drop("empty");
    session_.requeue();
}

void Player::push_start(uint32_t slot, bool paused, int64_t up, bool post, const Build* b, uint32_t ms)
{
    int64_t us = fa::Engine::clock_ns(CLOCK_MONOTONIC) / 1000;
    start_asked_ = key_at(slot);
    lost_key_ = 0;
    start_wait_ = false;
    asking_ = true;
    cut_end_ = false;
    held_fails_.clear();
    fail_reset();
    paused = paused || start_holds();
    BindStamp st;
    st.at = fa::Engine::clock_ns(CLOCK_BOOTTIME) / 1000;
    if (b && b->ready_us >= 0) {
        st.boost = b->boost_at;
        st.ready = (int)((b->ready_us - b->req_us) / 1000);
        st.cpu = (int)(b->cpu_ns / 1000000);
    }
    start_drop("new");
    session_.play_slot(slot, ms, paused, 1000, post);
    if (session_.postponed()) {
        post_up_us_ = up;
        post_bind_us_ = us;
        post_stamp_ = st;
        post_cap_ = now_ + kStartCapMs;
        start_push_us_ = start_pushed_up_us_ = -1;
        return;
    }
    start_push_us_ = start_bind_us_ = us;
    start_stamp_ = st;
    start_open_us_ = -1;
    start_pushed_up_us_ = up;
}

Commit Player::start_release(const char* why)
{
    if (!postponed())
        return Commit::None;
    post_due_ = false;
    if (!card_ready() && !area_act(Act::Here)) {
        start_drop("card", true);
        return Commit::Card;
    }
    int64_t us = fa::Engine::clock_ns(CLOCK_MONOTONIC) / 1000;
    post_why_ = why;
    log_info("funeos: start postpone %lld ms, %s\n", (long long)((us - post_bind_us_) / 1000), why);
    if (!session_.release())
        return Commit::None;
    start_push_us_ = us;
    start_open_us_ = -1;
    start_bind_us_ = post_bind_us_;
    start_stamp_ = post_stamp_;
    start_pushed_up_us_ = post_up_us_;
    start_key_ = current_key();
    start_allow_ = std::max(board::kNpStartMs, start_max());
    save_state();
    return Commit::Done;
}

void Player::start_drop(const char* why, bool stop)
{
    if (!postponed())
        return;
    post_due_ = false;
    post_why_ = why;
    log_info("funeos: start postpone %lld ms, %s\n",
             (long long)((fa::Engine::clock_ns(CLOCK_MONOTONIC) / 1000 - post_bind_us_) / 1000), why);
    session_.drop(stop);
}

bool Player::state_dirty() const
{
    bool queue = eng_ && (q_.empty() ? queue_gone_ : (!queue_saved_ || q_.rev() != saved_rev_));
    int64_t at = due();
    return queue || touched_ >= 0 || (at >= 0 && now_ >= at);
}

void Player::save_now(bool wait)
{
    pass_stop("save");
    save_loud();
    if (wait)
        write_spot(-1, true);
    if (paths_) {
        own_paths();
        return;
    }
    save_queue();
    save_state();
}

void Player::let_tail()
{
    if (!paths_ || paths_posted_)
        return;
    paths_let_ = true;
    post_paths();
}

void Player::post_paths()
{
    paths_posted_ = true;
    paths_->post_us = fa::Engine::clock_ns(CLOCK_MONOTONIC) / 1000;
    {
        std::lock_guard<std::mutex> l(build_mu_);
        paths_job_ = paths_;
    }
    build_cv_.notify_all();
    art_hold();
}

void Player::discard(std::shared_ptr<PathsJob> j)
{
    if (!j)
        return;
    if (!build_th_.joinable())
        return;
    {
        std::lock_guard<std::mutex> l(build_mu_);
        if (paths_job_ == j)
            paths_job_.reset();
        garbage_.push_back(Garbage{fa::PlayQueue(), {}, std::move(j)});
    }
    build_cv_.notify_all();
}

void Player::drop_paths()
{
    if (!paths_)
        return;
    std::shared_ptr<PathsJob> j = std::move(paths_);
    j->cancel = true;
    paths_posted_ = paths_let_ = false;
    drops_.clear();
    discard(std::move(j));
    art_hold();
}

void Player::paths_tick()
{
    if (paths_->ready.load()) {
        if (paths_->complete) {
            land_paths();
            return;
        }
        auto j = std::make_shared<PathsJob>();
        j->in = paths_->in;
        discard(std::exchange(paths_, j));
        paths_posted_ = false;
        art_hold();
    }
    if (!paths_posted_ && (paths_let_ || now_ >= paths_bind_ + kTailWaitMs))
        post_paths();
}

void Player::own_paths()
{
    if (!paths_->ready.load() || !paths_->complete) {
        auto j = std::make_shared<PathsJob>();
        j->in = paths_->in;
        j->post_us = fa::Engine::clock_ns(CLOCK_MONOTONIC) / 1000;
        int64_t c0 = thread_ns();
        run_paths(*j);
        j->cpu_ns = thread_ns() - c0;
        paths_->cancel = true;
        discard(std::exchange(paths_, j));
    }
    land_paths();
}

void Player::land_paths()
{
    int64_t t0 = fa::Engine::clock_ns(CLOCK_MONOTONIC);
    std::shared_ptr<PathsJob> j = std::move(paths_);
    paths_posted_ = paths_let_ = false;
    const PathsIn& in = *j->in;
    bool fresh = snap_ == in.snap, gone_rows = false;
    for (uint32_t r = 0; r < q_.count() && r < rows_.size(); r++) {
        uint32_t i = q_.key(r) - in.k0;
        if (i >= in.n || !q_.path(r).empty())
            continue;
        if (!j->ok[i]) {
            gone_rows = gone_rows || rows_[r] != kNone;
            rows_[r] = kNone;
        } else if (!fresh) {
            rows_[r] = kUnresolved;
        }
    }
    if (!fresh || gone_rows)
        rows_rev_++;
    q_.fill_rows(in.k0, std::move(j->songs));
    bool gone = false;
    if (!fresh && follow_late(in.k0, in.n) && eng_)
        requeue();
    if (!drops_.empty()) {
        for (uint32_t s = q_.count(); s-- > 0;) {
            uint32_t row = q_.row_at(s);
            if (q_.key(row) - in.k0 >= in.n || std::find(drops_.begin(), drops_.end(), q_.path(row)) == drops_.end())
                continue;
            if (!q_.remove_slot(s))
                continue;
            if (row < rows_.size())
                rows_.erase(rows_.begin() + row);
            gone = true;
        }
        drops_.clear();
        if (gone && q_.empty())
            queue_gone_ = true;
        if (gone && eng_)
            requeue();
    }
    uint64_t seq = save_queue();
    if (in.library && seq)
        art_seq_ = seq;
    save_state();
    link_rev_up();
    int64_t us = fa::Engine::clock_ns(CLOCK_MONOTONIC) / 1000;
    log_info("funeos: queue paths %u land %lld after the bind, waited %lld, cpu %d (paths %d), sys %d, "
             "minflt %lld, ui %.1f\n",
             in.n, (long long)((us - paths_bind_us_) / 1000), (long long)((j->post_us - paths_bind_us_) / 1000),
             (int)(j->cpu_ns / 1000000), (int)(j->paths_ns / 1000000), (int)(j->sys_us / 1000), (long long)j->minflt,
             (double)(us * 1000 - t0) / 1e6);
    discard(std::move(j));
    art_hold();
}

bool Player::area_row(uint32_t row) const
{
    return *board::kUserArea && row < q_.count() && !owed(row) && in_dir(board::kUserArea, q_.path(row));
}

bool Player::area_act(Act a, PrevTo to) const
{
    if (build_ || q_.empty())
        return false;
    if (station_alone())
        return true;
    bool here = a == Act::Here || (a == Act::Play && !at_end()) ||
                (a == Act::Prev && (to == PrevTo::ByTime ? prev_restarts() : to == PrevTo::Restart));
    int s = here ? -1 : a == Act::Play ? 0 : a == Act::Next ? q_.next_slot() : q_.prev_slot();
    uint32_t row = s < 0 ? q_.current_row() : q_.row_at((uint32_t)s);
    return area_row(row) || station_row(row);
}

bool Player::resting() const
{
    return rest_ && q_.rev() == rest_rev_ && session_.status() != fa::Session::Status::Playing &&
           session_.position() == rest_pos_ && current_key() == rest_key_;
}

bool Player::area_alone() const
{
    return *board::kUserArea && card_.empty() && snap_ && snap_->tracks() && area_rel(snap_->prefix());
}

Player::Home Player::home() const
{
    if (!*board::kUserArea || !cards_)
        return Home::Card;
    if (home_rev_ != q_.rev() || home_n_ != q_.count()) {
        home_area_ = home_other_ = home_station_ = false;
        for (uint32_t r = 0; r < q_.count() && !(home_area_ && home_other_); r++) {
            home_station_ = home_station_ || station_row(r);
            (area_row(r) ? home_area_ : home_other_) = true;
        }
        home_rev_ = paths_ ? ~0u : q_.rev();
        home_n_ = q_.count();
    }
    if (!home_area_)
        return home_station_ && card_.empty() ? Home::Area : Home::Card;
    return home_other_ && !card_.empty() ? Home::Mixed : Home::Area;
}

std::string Player::area_dir() const { return *board::kUserArea ? dir_ + "/" + kAreaDir : std::string(); }

std::string Player::join_dir() const
{
    return *board::kUserArea && !card_.empty() ? dir_ + "/" + kJoinDir + "/" + base_of(card_) : std::string();
}

bool Player::load_saved(fa::PlayState& st)
{
    follow_wait();
    fa::PlayState c, a;
    bool hc = !card_.empty() && fa::load_state(card_, c, kSpotFile);
    std::string jd = join_dir(), ad = area_dir();
    std::vector<uint8_t> src;
    fa::PlayState j;
    if (hc && !jd.empty() && read_file(jd + "/" + kQueueSrcFile, src, 32) &&
        std::string(src.begin(), src.end()) == crc_line(c.crc) &&
        fa::load_state(jd, j, kSpotFile)) {
        if (j.save != c.save) {
            uint32_t k = 0, row = kNone;
            for (uint32_t r = 0; r < j.rows.size() && row == kNone; r++)
                if (!in_dir(board::kUserArea, j.rows.path(r)) && k++ == c.index)
                    row = r;
            j.index = row == kNone ? 0 : row;
            j.position = c.position;
            j.rate = c.rate;
            j.shuffle = c.shuffle;
            j.repeat = c.repeat;
            j.playing = c.playing;
            j.save = c.save;
        }
        c = std::move(j);
    }
    if (!ad.empty() && fa::load_state(ad, a, kSpotFile) && (!hc || a.save > c.save)) {
        if (!songs_gone(a)) {
            st = std::move(a);
            return true;
        }
        save_ = std::max(save_, a.save);
    }
    if (!hc)
        return false;
    st = std::move(c);
    return true;
}

bool Player::keep_area_queue() const
{
    if (q_.empty() || !(area_row(q_.current_row()) || (card_.empty() && station())))
        return false;
    return q_.rev() != area_rev_ || session_.status() == fa::Session::Status::Playing ||
           session_.position() != area_pos_ || current_key() != area_key_;
}

void Player::drop_card_rows(bool all)
{
    bool gone = false;
    for (uint32_t s = q_.count(); s-- > 0;) {
        uint32_t row = q_.row_at(s);
        if (owed(row) || area_row(row) || !(all || in_dir(root_, q_.path(row))) || !q_.remove_slot(s))
            continue;
        if (row < rows_.size())
            rows_.erase(rows_.begin() + row);
        gone = true;
    }
    if (!gone)
        return;
    missing_.clear();
    link_rev_up();
    if (eng_)
        requeue();
}

void Player::load_area()
{
    if (!eng_)
        return;
    area_tried_ = true;
    follow_wait();
    fa::PlayState st;
    std::string ad = area_dir();
    if (ad.empty() || !q_.empty() || !fa::load_state(ad, st, kSpotFile))
        return;
    if (songs_gone(st)) {
        save_ = std::max(save_, st.save);
        return;
    }
    bool first = first_;
    restore_spot(std::move(st));
    first_ = first;
}

uint64_t Player::save_queue()
{
    if (batch_ || paths_ || !persist_ || !eng_)
        return 0;
    if (q_.empty()) {
        if (queue_gone_)
            forget_queue(true, !stashed_);
        return 0;
    }
    Home h = home();
    std::string qd = h == Home::Area ? area_dir() : cards_ ? card_ : dir_;
    if (qd.empty())
        return 0;
    if (rest_) {
        rest_ = queue_saved_ = resting();
        saved_rev_ = q_.rev();
        saved_home_ = h;
        home_due_ = false;
    }
    if (queue_saved_ && q_.rev() == saved_rev_ && h == saved_home_ && !home_due_)
        return 0;
    q_.tidy();
    std::shared_ptr<fa::QueueImage> m = fa::image_queue(q_);
    uint64_t seq;
    if (h == Home::Mixed) {
        seq = persist_->call([m = std::move(m), qd, jd = join_dir(), area = std::string(board::kUserArea)] {
            fa::PlayState st;
            std::shared_ptr<fa::RowBlock> b = m->seal() ? fa::flatten(*m) : nullptr;
            if (!fa::decode_queue(b, st)) {
                fprintf(stderr, "funeos: queue for %s not saved, its data does not add up, the old one stays\n",
                        jd.c_str());
                return;
            }
            std::vector<uint8_t> sub = fa::encode_queue(card_part(st, area));
            std::string src = tail_crc(sub);
            if (!write_atomic(qd + "/queue.bin", sub.data(), sub.size(), "", board::kDataMode) ||
                !write_atomic(jd + "/queue.bin", b->mem.get(), b->used, "", board::kDataMode) ||
                !write_atomic(jd + "/" + kQueueSrcFile, src.data(), src.size(), "", board::kDataMode))
                fprintf(stderr, "funeos: queue for %s not saved: %s\n", jd.c_str(), strerror(errno));
        });
    } else {
        std::vector<Segment> segs = m->segs<Segment>();
        seq = persist_->write(qd + "/queue.bin", m, std::move(segs), board::kDataMode, WriteForm::Replace,
                              [m] { return m->seal(); });
    }
    saved_home_ = h;
    home_due_ = false;
    saved_rev_ = q_.rev();
    queue_saved_ = true;
    queue_gone_ = false;
    if (queue_hook_)
        queue_hook_(queue_card(), phone_paths());
    return seq;
}

void Player::art_restore(bool on)
{
    art_restoring_ += on ? 1 : -1;
    art_hold();
}

void Player::release_art(bool build)
{
    art_keep_ = false;
    if (build && build_)
        build_->hold_art = false;
    if (build && paths_)
        paths_->in->hold_art = false;
    art_hold();
}

int Player::start_max() const
{
    int m = 0;
    for (int i = 0; i < std::min(start_n_, 8); i++)
        m = std::max(m, start_ms_[i]);
    return m;
}

void Player::art_hold()
{
    if (art_seq_ && (!persist_ || persist_->done_below() > art_seq_))
        art_seq_ = 0;
    bool on = art_restoring_ > 0 || art_seq_ || art_keep_ ||
              (build_ && build_->valid && (build_->hold_art || build_->origin == kLibraryOrigin)) ||
              (append_ && append_->origin == kLibraryOrigin) ||
              (paths_ && paths_posted_ && (paths_->in->hold_art || paths_->in->library));
    if (on == art_on_)
        return;
    art_on_ = on;
    if (art_hold_fn_)
        art_hold_fn_(on);
}

void Player::save_state(bool timed)
{
    if (batch_)
        return;
    if (save_hook_)
        save_hook_();
    last_save_ = now_ - kSaveEveryMs / 4;
    touched_ = -1;
    if (!persist_ || !eng_ || paths_)
        return;
    if (rest_ && !resting())
        save_queue();
    fa::PlayState st;
    bool kept = frozen_.save && q_.rev() == kept_rev_;
    if (kept) {
        st.index = frozen_.index;
        st.position = frozen_.position;
        st.rate = frozen_.rate;
        st.shuffle = frozen_.shuffle;
        st.repeat = frozen_.repeat;
        st.playing = frozen_.playing;
        st.rev = frozen_.rev;
    } else {
        st.index = q_.empty() ? 0 : q_.current_row();
        st.position = session_.status() == fa::Session::Status::Stopped ? 0 : session_.position();
        st.rate = session_.status() == fa::Session::Status::Stopped ? 0 : session_.position_rate();
        st.shuffle = q_.shuffle();
        st.repeat = book_queue() ? music() : q_.repeat();
        st.playing = session_.status() == fa::Session::Status::Playing;
        st.rev = q_.rev();
        frozen_.index = st.index;
        frozen_.position = st.position;
        frozen_.rate = st.rate;
        frozen_.shuffle = st.shuffle;
        frozen_.repeat = st.repeat;
        frozen_.playing = st.playing;
        frozen_.rev = st.rev;
        frozen_.save = 0;
    }
    st.save = kept ? frozen_.save : ++save_;
    Home h = home();
    WriteForm form = timed ? WriteForm::OneSync : WriteForm::Replace;
    if (h == Home::Area && !stashed_) {
        if (!rest_)
            persist_->write(area_dir() + "/" + kSpotFile, bytes(fa::encode_state(st)), "", board::kDataMode, form);
    } else if (h == Home::Mixed && !stashed_) {
        persist_->write(join_dir() + "/" + kSpotFile, bytes(fa::encode_state(st)), "", board::kDataMode, form);
        fa::PlayState cs;
        cs.position = st.position;
        cs.rate = st.rate;
        cs.shuffle = st.shuffle;
        cs.repeat = st.repeat;
        cs.playing = st.playing;
        cs.rev = st.rev;
        cs.save = st.save;
        uint32_t cur = q_.current_row(), k = 0;
        for (uint32_t r = 0; r < q_.count(); r++) {
            if (area_row(r))
                continue;
            if (r >= cur) {
                cs.index = k;
                break;
            }
            k++;
        }
        if (area_row(cur)) {
            cs.position = 0;
            cs.rate = 0;
        }
        persist_->write(card_ + "/" + kSpotFile, bytes(fa::encode_state(cs)), "", board::kDataMode, form);
    } else if (cards_ && !card_.empty() && !stashed_) {
        persist_->write(card_ + "/" + kSpotFile, bytes(fa::encode_state(st)), "", board::kDataMode, form);
    }
    legacy_on_ = legacy_on_ && access((dir_ + "/queue.bin").c_str(), F_OK) == 0;
    if (cards_ && legacy_on_) {
        st.index = legacy_.index;
        st.position = legacy_.position;
        st.rate = legacy_.rate;
        st.shuffle = legacy_.shuffle;
        st.playing = false;
        st.rev = legacy_.rev;
    } else if (cards_ && card_.empty()) {
        st.rev = 0;
    }
    bool usb = usb_ && !headset() && !clamped_;
    st.jack_volume = jack_level();
    st.volume = !headset() ? st.jack_volume : clamped_ ? saved_vol_ : vol_;
    st.headset_volume = headset_vol_;
    st.usb_volume = usb ? vol_ : usb_vol_;
    if (board::kVolumeCurve)
        st.number = clamped_ ? saved_num_ : usb ? number_of(st.volume, -1) : num_;
    if (!usb && own_back_ == vol_ && own_vol_ >= 0 && own_vol_ < vol_) {
        st.volume = own_vol_;
        if (board::kVolumeCurve)
            st.number = own_num_;
    }
#if FD_DEVCTL
    if (hush_) {
        st.volume = 0;
        st.number = board::kVolumeCurve ? 0 : -1;
    }
#endif
    if (board::kHasFullScale)
        st.gain = fs_;
    std::string text = fa::encode_state(st);
    st.index = st.rate = st.rev = st.save = 0;
    st.position = 0;
    std::string rest_text = fa::encode_state(st);
    bool place_only = timed && cards_ && rest_text == state_rest_ && persist_->take_failed({state_seq_}).empty();
    if (!place_only)
        state_seq_ = persist_->write(dir_ + "/state.json", bytes(text), "", board::kDataMode);
    state_rest_ = std::move(rest_text);
    std::string levels = fa::encode_levels(levels_);
    if (levels != levels_wrote_) {
        persist_->write(dir_ + "/bt.levels", bytes(levels), "", board::kDataMode);
        levels_wrote_ = std::move(levels);
    }
    if constexpr (board::kHybrid) {
        int v = saved_phone_ >= 0 ? saved_phone_ : phone_vol_, g = board::kHasFullScale ? fs_ : -1;
        if (v >= 0 && (v != phone_wrote_ || g != phone_fs_)) {
            persist_->write(dir_ + "/phone.json", bytes(fa::encode_phone(v, g)), "", board::kDataMode);
            phone_wrote_ = v;
            phone_fs_ = g;
        }
    }
}

uint32_t Player::resolve(uint32_t row) const
{
    if (owed(row))
        return kUnresolved;
    std::string p(q_.path(row));
    if (!in_root(p)) {
        uint32_t r = remote_.find(hash64(p));
        TrackView v;
        bool phone = p.compare(0, 6, "phone:") == 0, air = station_path(p);
        const std::function<bool(const std::string&, TrackView&)>& look = phone ? phone_lookup_
                                                                          : air ? station_lookup_
                                                                                : lookup_;
        if (r == kNone && look && look(p, v)) {
            v.path = p;
            r = remote_.add(phone ? RemoteKind::Phone : air ? RemoteKind::Station : RemoteKind::Service, std::move(v));
        }
        if (r == kNone)
            missing_.insert(hash64(p));
        return r;
    }
    if (!snap_)
        return kNone;
    std::string rel;
    media_rel(root_, board::kUserArea, p, rel);
    resolves_++;
    if (!keys_ && by_id_.size() != snap_->tracks()) {
        by_id_.resize(snap_->tracks());
        for (uint32_t i = 0; i < by_id_.size(); i++)
            by_id_[i] = i;
        std::sort(by_id_.begin(), by_id_.end(),
                  [this](uint32_t a, uint32_t b) { return snap_->track(a).id < snap_->track(b).id; });
    }
    const std::vector<uint32_t>& ids = keys_ ? keys_->ids : by_id_;
    auto id_at = [&](size_t i) { return keys_ ? keys_->keys[i] : snap_->track(ids[i]).id; };
    fa::Span sp = q_.span(row);
    PathRec rec;
    auto find = [&](const std::string& name, uint32_t sub, bool begin) {
        for (uint64_t s = 0; s < 4; s++) {
            uint64_t h = hash64(name, s);
            size_t i = 0;
            for (size_t end = ids.size(); i < end;) {
                size_t mid = i + (end - i) / 2;
                if (id_at(mid) < h)
                    i = mid + 1;
                else
                    end = mid;
            }
            for (; i < ids.size() && id_at(i) == h; i++) {
                const LibTrack& t = snap_->track(ids[i]);
                if (track_sub(t) == sub && (!begin || t.begin_ms == sp.begin_ms) && snap_->path(ids[i], rec) &&
                    rec.path == rel)
                    return ids[i];
            }
        }
        return kNone;
    };
    bool whole = !sp.begin_ms && !sp.end_ms;
    uint32_t hit = whole ? find(rel, 0, true) : kNone;
    uint32_t first = hit == kNone ? find(rel + "#1", 1, false) : kNone;
    while (first != kNone && first && snap_->track(first - 1).path == snap_->track(first).path)
        first--;
    for (uint32_t t = first; hit == kNone && t < snap_->tracks() && snap_->track(t).path == snap_->track(first).path;
         t++)
        if (snap_->track(t).begin_ms == sp.begin_ms)
            hit = t;
    for (uint32_t nn = 2; hit == kNone && first == kNone && nn <= 99; nn++)
        hit = find(rel + "#" + std::to_string(nn), nn, true);
    if (whole && hit != kNone && track_sub(snap_->track(hit)))
        respan_.push_back({q_.key(row), fa::Span{snap_->track(hit).begin_ms, snap_->track(hit).end_ms}});
    return hit;
}

bool Player::hold_row(uint32_t row)
{
    const TrackView* v = remote_.get(track_of_row(row));
    if (!v || v->kind != RemoteKind::Phone || v->tagged || q_.key(row) == hold_gone_)
        return false;
    if (hold_key_ != q_.key(row)) {
        hold_key_ = q_.key(row);
        hold_at_ = now_;
    }
    if (tag_ask_)
        tag_ask_(v->path, true);
    return true;
}

bool Player::is_phone(uint32_t row) const
{
    const TrackView* v = row < q_.count() ? remote_.get(track_of_row(row)) : nullptr;
    return v && v->kind == RemoteKind::Phone;
}

bool Player::jack_row(uint32_t row, bool paused)
{
    if (!headset_ || !sending_ || !is_phone(row))
        return false;
    if (q_.key(row) != jack_key_) {
        jack_key_ = q_.key(row);
        jack_hits_++;
    }
    if (!paused) {
        jack_play_ = true;
        jack_at_ = now_;
    }
    return true;
}

void Player::set_jack(bool head, bool sending)
{
    headset_ = head;
    sending_ = sending;
    bool cut = head && !q_.empty() && !is_phone(q_.current_row());
    if (cut != cut_) {
        cut_ = cut;
        bool phone = false;
        for (uint32_t s : q_.empty() ? std::vector<uint32_t>() : q_.follow(q_.current_slot(), fa::kFeedAhead))
            phone = phone || is_phone(q_.row_at(s));
        if (eng_ && phone)
            requeue();
    }
    if (jack_play_ && (!sending || now_ - jack_at_ >= kJackWaitMs)) {
        jack_play_ = false;
        if (!sending && eng_ && !playing())
            resume();
    }
}

std::string Player::queue_card() const { return cards_ ? base_of(card_) : std::string(); }

std::vector<std::string> Player::phone_paths() const
{
    std::vector<std::string> out;
    for (uint32_t r = 0; r < q_.count(); r++)
        if (!owed(r) && q_.path(r).compare(0, 6, "phone:") == 0)
            out.emplace_back(q_.path(r));
    return out;
}

std::vector<std::string> Player::phone_window() const
{
    std::vector<std::string> out;
    if (q_.empty())
        return out;
    uint32_t cur = q_.current_slot();
    std::vector<uint32_t> slots = q_.follow(cur, fa::kFeedAhead);
    slots.insert(slots.begin(), cur);
    for (uint32_t k : session_.fed_keys()) {
        int row = q_.row_of_key(k);
        if (row >= 0)
            slots.push_back(q_.slot_of((uint32_t)row));
    }
    for (uint32_t s : slots) {
        uint32_t r = q_.row_at(s);
        if (!owed(r) && q_.path(r).compare(0, 6, "phone:") == 0 &&
            std::find(out.begin(), out.end(), q_.path(r)) == out.end())
            out.emplace_back(q_.path(r));
    }
    return out;
}

void Player::remote_changed()
{
    remote_rev_++;
    for (uint64_t k : missing_)
        if (remote_.find(k) != kNone) {
            missing_.clear();
            link_off_++;
            break;
        }
    for (uint32_t r = 0; r < rows_.size() && r < q_.count(); r++)
        if (!owed(r) && !in_root(q_.path(r)))
            rows_[r] = kUnresolved;
    if (eng_ && session_.fed_changed())
        requeue();
}

uint32_t Player::link_queue_rev() const
{
    uint32_t r = q_.rev() + link_off_;
    link_high_ = std::max<int64_t>(link_high_, r);
    return r;
}

void Player::link_rev_up()
{
    if ((int64_t)(q_.rev() + link_off_) <= link_high_)
        link_off_ = (uint32_t)(link_high_ + 1) - q_.rev();
}

uint64_t Player::remote_key_at(uint32_t slot) const
{
    return slot < q_.count() && !owed(q_.row_at(slot)) ? hash64(q_.path(q_.row_at(slot))) : 0;
}

void Player::remote_held(RemoteHeld& h) const
{
    if (!q_.empty()) {
        uint32_t cur = q_.current_slot();
        h.keys.insert(remote_key_at(cur));
        int prev = q_.prev_slot();
        if (prev >= 0)
            h.keys.insert(remote_key_at((uint32_t)prev));
        for (uint32_t s : q_.follow(cur, fa::kFeedAhead))
            h.keys.insert(remote_key_at(s));
        for (uint32_t k : session_.fed_keys()) {
            int row = q_.row_of_key(k);
            if (row >= 0 && !owed((uint32_t)row))
                h.keys.insert(hash64(q_.path((uint32_t)row)));
        }
    }
    if (holder_)
        holder_(h);
}

std::vector<std::string> Player::remote_paths() const
{
    std::vector<std::string> out;
    for (uint32_t r = 0; r < q_.count(); r++)
        if (!owed(r) && !in_root(q_.path(r)))
            out.emplace_back(q_.path(r));
    return out;
}

std::shared_ptr<const fa::Mp3Index> Player::seek_index(uint32_t row)
{
    std::string p(q_.path(row));
    std::string rp;
    if (!media_rel(root_, board::kUserArea, p, rp))
        return nullptr;
    std::string qd = area_rel(rp) ? dir_ + "/" + kAreaDir : cards_ ? card_ : dir_;
    fa::FileKey k;
    if (qd.empty() || format_of(p.c_str()) != Format::Mp3 || !fa::file_key(p, k))
        return nullptr;
    for (size_t i = 0; i < idx_.size(); i++)
        if (idx_[i]->key == k) {
            std::shared_ptr<const fa::Mp3Index> x = idx_[i];
            idx_.erase(idx_.begin() + long(i));
            idx_.push_back(x);
            return x;
        }
    if (std::find(idx_miss_.begin(), idx_miss_.end(), k) != idx_miss_.end())
        return nullptr;
    fa::FileKey rel = k;
    rel.path = std::move(rp);
    fa::Mp3Index got;
    if (!fa::seekidx_get(qd + "/" + fa::kSeekIdxFile, rel, got)) {
        idx_miss_.push_back(k);
        return nullptr;
    }
    got.key = k;
    auto x = std::make_shared<const fa::Mp3Index>(std::move(got));
    keep_index(x);
    idx_used_.push_back(rel);
    return x;
}

void Player::keep_index(std::shared_ptr<const fa::Mp3Index> x)
{
    idx_.erase(std::remove_if(idx_.begin(), idx_.end(), [&](const auto& y) { return y->key.path == x->key.path; }),
               idx_.end());
    idx_.push_back(std::move(x));
    if (idx_.size() > kIdxKept)
        idx_.erase(idx_.begin(), idx_.begin() + long(idx_.size() - kIdxKept));
}

void Player::write_indexes(const std::string& qd)
{
    std::array<std::vector<fa::Mp3Index>, 2> add;
    std::array<std::vector<fa::FileKey>, 2> used;
    for (fa::Mp3Index& x : idx_new_)
        add[area_rel(x.key.path) ? 1 : 0].push_back(std::move(x));
    for (fa::FileKey& k : idx_used_)
        used[area_rel(k.path) ? 1 : 0].push_back(std::move(k));
    std::array<std::string, 2> path{qd.empty() ? std::string() : qd + "/" + fa::kSeekIdxFile,
                                    *board::kUserArea ? dir_ + "/" + kAreaDir + "/" + fa::kSeekIdxFile : std::string()};
    idx_job_ = persist_->call([path = std::move(path), add = std::move(add), used = std::move(used)] {
        for (size_t i = 0; i < path.size(); i++)
            if (!path[i].empty() && (!add[i].empty() || !used[i].empty()))
                fa::seekidx_put(path[i], add[i], used[i], fa::kSeekIdxMax, board::kDataMode);
    });
    idx_new_.clear();
    idx_used_.clear();
}

void Player::take_indexes()
{
    while (fa::Mp3Index* raw = eng_->take_index()) {
        std::unique_ptr<fa::Mp3Index> x(raw);
        idx_miss_.erase(std::remove(idx_miss_.begin(), idx_miss_.end(), x->key), idx_miss_.end());
        std::string rp;
        if (media_rel(root_, board::kUserArea, x->key.path, rp)) {
            fa::Mp3Index rel = *x;
            rel.key.path = std::move(rp);
            idx_new_.push_back(std::move(rel));
        }
        keep_index(std::make_shared<const fa::Mp3Index>(std::move(*x)));
    }
    if (idx_job_ && persist_ && persist_->done_below() > idx_job_)
        idx_job_ = 0;
    const std::string& qd = cards_ ? card_ : dir_;
    if (!idx_job_ && !idx_new_.empty() && persist_ && (!qd.empty() || *board::kUserArea))
        write_indexes(qd);
}

void Player::load_loud(const std::string& dir)
{
    loud_.clear();
    loud_dirty_ = false;
    pass_none_ = 0;
    loud_dir_ = dir;
    std::vector<uint8_t> b;
    uint32_t n;
    const uint8_t* body;
    if (dir.empty() || !read_file(dir + "/" + kLoudFile, b, 16 + kLoudMax * sizeof(LoudRec)))
        return;
    bool ok = unframe(b, kLoudMagic, sizeof(LoudRec), n, body);
    if (ok) {
        loud_.resize(n);
        memcpy(loud_.data(), body, (size_t)n * sizeof(LoudRec));
        for (size_t i = 1; ok && i < loud_.size(); i++)
            ok = loud_[i].id > loud_[i - 1].id;
    }
    if (!ok) {
        loud_.clear();
        fprintf(stderr, "funeos: %s/%s of %zu bytes is damaged, its loudness measures are dropped\n", dir.c_str(),
                kLoudFile, b.size());
    }
}

std::string Player::loud_home() const { return !cards_ ? dir_ : card_.empty() ? area_dir() : card_; }

void Player::save_loud()
{
    if (!loud_dirty_ || !persist_ || loud_dir_.empty())
        return;
    std::vector<uint8_t> body(loud_.size() * sizeof(LoudRec));
    if (!body.empty())
        memcpy(body.data(), loud_.data(), body.size());
    persist_->write(loud_dir_ + "/" + kLoudFile, frame(kLoudMagic, (uint32_t)loud_.size(), body), "",
                    board::kDataMode);
    loud_dirty_ = false;
    loud_saved_ = now_;
}

const LoudRec* Player::find_loud(uint64_t id) const
{
    auto it = std::lower_bound(loud_.begin(), loud_.end(), id, loud_below);
    return it != loud_.end() && it->id == id ? &*it : nullptr;
}

bool Player::put_loud(const LoudRec& r)
{
    auto it = std::lower_bound(loud_.begin(), loud_.end(), r.id, loud_below);
    if (it != loud_.end() && it->id == r.id) {
        if (memcmp(&*it, &r, sizeof r)) {
            *it = r;
            loud_dirty_ = true;
        }
        return true;
    }
    if (loud_.size() >= kLoudMax && snap_) {
        std::vector<uint64_t> ids(snap_->tracks());
        for (uint32_t i = 0; i < snap_->tracks(); i++)
            ids[i] = snap_->track(i).id;
        std::sort(ids.begin(), ids.end());
        auto gone = [&](const LoudRec& x) { return !std::binary_search(ids.begin(), ids.end(), x.id); };
        loud_.erase(std::remove_if(loud_.begin(), loud_.end(), gone), loud_.end());
        it = std::lower_bound(loud_.begin(), loud_.end(), r.id, loud_below);
    }
    if (loud_.size() >= kLoudMax)
        return false;
    loud_.insert(it, r);
    loud_dirty_ = true;
    return true;
}

void Player::move_loud(const std::vector<std::pair<uint64_t, uint64_t>>& moves)
{
    if (moves.empty() || loud_.empty())
        return;
    std::unordered_map<uint64_t, uint64_t> moved(moves.begin(), moves.end());
    bool any = false;
    for (LoudRec& r : loud_) {
        auto it = moved.find(r.id);
        if (it != moved.end()) {
            r.id = it->second;
            any = true;
        }
    }
    if (!any)
        return;
    auto by_id = [](const LoudRec& a, const LoudRec& b) { return a.id < b.id; };
    std::stable_sort(loud_.begin(), loud_.end(), by_id);
    loud_.erase(std::unique(loud_.begin(), loud_.end(), [](const LoudRec& a, const LoudRec& b) { return a.id == b.id; }),
                loud_.end());
    loud_dirty_ = true;
}

bool Player::set_gains()
{
    bool moved = false;
    for (int l = 0; l < 2; l++) {
        int32_t g = kLevelStart[l];
        if (loud_.size() >= kLevelFloor) {
            std::vector<int32_t> gs;
            gs.reserve(loud_.size());
            for (const LoudRec& r : loud_)
                gs.push_back(rec_gain(r, kLevelTarget[l]));
            auto mid = gs.begin() + (long)(gs.size() - 1) / 2;
            std::nth_element(gs.begin(), mid, gs.end());
            g = std::min(*mid, -1);
        }
        moved = moved || g != set_gain_[l];
        set_gain_[l] = g;
    }
    return moved;
}

void Player::take_louds()
{
    bool any = false;
    fa::LoudDone d;
    while (eng_->take_loud(d)) {
        int row = q_.row_of_key(d.key);
        uint32_t t = row < 0 ? kNone : track_of_row((uint32_t)row);
        if (t == kNone || remote_track(t) || !snap_ || t >= snap_->tracks())
            continue;
        const LibTrack& tr = snap_->track(t);
        fa::Span sp = q_.span((uint32_t)row);
        if (sp.begin_ms != d.begin_ms || sp.end_ms != d.end_ms || rg_tagged(tr) || tr.depth == 1)
            continue;
        put_loud(LoudRec{tr.id, tr.dur_ms, d.lufs, d.peak});
        any = true;
        if (log_info_on())
            log_loud(std::string(q_.path((uint32_t)row)), d.lufs, d.peak, tr.dur_ms);
    }
    if (any && session_.fed_changed())
        requeue();
}

void Player::loud_changed(int32_t gain_was, int8_t tube_was)
{
    if (!eng_ || q_.empty())
        return;
    uint32_t row = q_.current_row();
    if (session_.status() == fa::Session::Status::Paused && (gain_of(row) != gain_was || tube_of(row) != tube_was))
        session_.regain();
    else if (session_.fed_changed())
        requeue();
}

LoudPass::~LoudPass()
{
    if (wake >= 0)
        close(wake);
}

namespace {

constexpr uint32_t kPassBytes = 32 * 1024;
constexpr int64_t kPassStopMs = 10000;

bool pass_live(const LoudPass& p, uint32_t gen) { return !p.stop.load() && p.hold.load() == gen; }

void pass_wake(const LoudPass& p)
{
    if (p.wake >= 0)
        plat::wake_signal(p.wake);
}

bool pass_file(LoudPass& p, uint32_t gen, const Snapshot& snap, const std::string& root, const uint32_t* t, size_t n,
               fa::LoudMeter& m, std::vector<uint8_t>& buf, std::vector<int32_t>& work)
{
    if (!pass_live(p, gen))
        return false;
    p.busy = true;
    if (!pass_live(p, gen)) {
        p.busy = false;
        return false;
    }
    std::vector<LoudRec> got;
    PathRec rec;
    std::string path = snap.path(t[0], rec) ? media_path(root, board::kUserArea, rec.path) : std::string();
    bool live = true, failed = path.empty();
    std::string why = "no path";
    if (!failed) {
        fa::FileSource src(path);
        std::string err;
        std::unique_ptr<fa::Decoder> d;
        if (src.ok())
            d = fa::make_decoder(&src, err, false, nullptr, false, fa::DsdPcm::Full, false);
        failed = !d || d->dsd();
        why = d ? "dsd" : err.empty() ? "not opened" : err;
        uint64_t pos = 0;
        for (size_t k = 0; k < n && !failed && live; k++) {
            const fa::PcmFormat& f = d->format();
            const LibTrack& tr = snap.track(t[k]);
            bool sub = track_sub(tr) != 0;
            bool last = t[k] + 1 >= snap.tracks() || snap.track(t[k] + 1).path != tr.path;
            uint64_t from = sub ? uint64_t(tr.begin_ms) * f.rate / 1000 : 0;
            uint64_t to = sub && !last ? (uint64_t(tr.begin_ms) + tr.dur_ms) * f.rate / 1000 : 0;
            why = from != pos && !d->seek(from)                    ? "seek failed"
                : to && to <= from                                 ? "empty"
                : !m.start(f.rate, f.channels, to ? to - from : 0) ? "rate not measured"
                                                                   : "";
            if (!why.empty()) {
                failed = true;
                break;
            }
            pos = from;
            uint32_t chunk = kPassBytes / fa::frame_bytes(f);
            for (;;) {
                if (!pass_live(p, gen)) {
                    live = false;
                    break;
                }
                uint32_t want = to ? uint32_t(std::min<uint64_t>(chunk, to - pos)) : chunk;
                if (!want)
                    break;
                int64_t r = d->read(buf.data(), want);
                if (r == fa::kReadAgain)
                    continue;
                uint64_t len = d->length();
                if (r < 0 || (!r && (to || (len && pos < len && len - pos > d->end_slack())))) {
                    failed = true;
                    why = (d->error().empty() ? "read failed" : d->error()) + " at frame " + std::to_string(pos);
                    break;
                }
                if (!r)
                    break;
                m.feed(buf.data(), f.bytes, uint32_t(r), work.data());
                pos += uint64_t(r);
            }
            if (failed || !live)
                break;
            if (!m.counted()) {
                failed = true;
                why = "too short";
                break;
            }
            LoudRec lr{tr.id, tr.dur_ms, 0, 0};
            m.result(lr.lufs, lr.peak);
            got.push_back(lr);
            if (log_info_on())
                log_loud(path, lr.lufs, lr.peak, tr.dur_ms);
        }
    }
    p.busy = false;
    if (failed && live)
        fprintf(stderr, "funeos: loudness %s: %s\n",
                path.empty() ? std::to_string(t[0]).c_str() : bt_masked(path).c_str(), why.c_str());
    {
        std::lock_guard<std::mutex> l(p.mu);
        p.done.insert(p.done.end(), got.begin(), got.end());
        for (size_t k = got.size(); failed && live && k < n; k++)
            p.failed.push_back(snap.track(t[k]).id);
    }
    pass_wake(p);
    return live;
}

void pass_run(std::shared_ptr<LoudPass> p, std::shared_ptr<const Snapshot> snap, std::string root,
              std::vector<uint32_t> tracks)
{
    plat::enter_thread("fd-loud", plat::Role::Worker);
    p->tid = self_tid();
    lower_priority(19, true);
    uint32_t gen = p->hold.load();
    std::unique_ptr<fa::LoudMeter> m(new fa::LoudMeter());
    std::vector<uint8_t> buf(kPassBytes);
    std::vector<int32_t> work(fa::kLoudChunk * fa::kEqMaxChannels);
    for (size_t i = 0; i < tracks.size();) {
        size_t j = i + 1;
        while (j < tracks.size() && snap->track(tracks[j]).path == snap->track(tracks[i]).path)
            j++;
        if (!pass_file(*p, gen, *snap, root, tracks.data() + i, j - i, *m, buf, work))
            break;
        i = j;
    }
    p->acked = p->hold.load();
    p->running = false;
    pass_wake(*p);
}

}

std::vector<uint32_t> Player::pass_work() const
{
    std::vector<uint32_t> w;
    for (int books = 0; books < 2; books++)
        for (uint32_t t = 0; t < snap_->tracks(); t++) {
            const LibTrack& tr = snap_->track(t);
            if ((tr.kind != 0) != (books != 0) || rg_tagged(tr) || tr.depth == 1 || tr.codec == (uint8_t)Codec::Ape ||
                tr.codec == (uint8_t)Codec::WavPack || (tr.dur_ms && tr.dur_ms < 400) || pass_failed_.count(tr.id))
                continue;
            const LoudRec* r = find_loud(tr.id);
            if (!r || r->dur_ms != tr.dur_ms)
                w.push_back(t);
        }
    return w;
}

void Player::pass_start()
{
    std::vector<uint32_t> work = pass_work();
    if (work.empty()) {
        pass_none_ = snap_->gen();
        return;
    }
    auto p = std::make_shared<LoudPass>();
    p->wake = build_fd_ >= 0 ? fcntl(build_fd_, F_DUPFD_CLOEXEC, 0) : -1;
    p->area = area_alone();
    pass_ = p;
    pass_dir_ = loud_dir_;
    pass_on_ = true;
    pass_late_ = false;
    pass_done_ = pass_fails_ = 0;
    pass_from_ = clock_ms(CLOCK_MONOTONIC);
    log_event("funeos: loudness pass on, %zu untagged without a measure of %u tracks\n", work.size(), snap_->tracks());
    std::thread th(pass_run, std::move(p), snap_, root_, std::move(work));
    pthread_setname_np(th.native_handle(), "fd-loud");
    th.detach();
}

void Player::pass_take()
{
    if (!pass_)
        return;
    std::vector<LoudRec> done;
    std::vector<uint64_t> failed;
    {
        std::lock_guard<std::mutex> l(pass_->mu);
        done.swap(pass_->done);
        failed.swap(pass_->failed);
    }
    pass_fails_ += (uint32_t)failed.size();
    pass_failed_.insert(failed.begin(), failed.end());
    if (done.empty() || pass_dir_ != loud_dir_)
        return;
    uint32_t row = q_.current_row();
    int32_t g = q_.empty() ? 0 : gain_of(row);
    int8_t tb = q_.empty() ? 0 : tube_of(row);
    for (const LoudRec& r : done)
        if (!put_loud(r))
            pass_failed_.insert(r.id);
    pass_done_ += (uint32_t)done.size();
    loud_changed(g, tb);
}

void Player::pass_stop(const char* why)
{
    if (!pass_on_)
        return;
    pass_on_ = false;
    pass_->stop = true;
    pass_stop_ms_ = clock_ms(CLOCK_MONOTONIC);
    pass_take();
    uint32_t row = q_.current_row();
    int32_t g = q_.empty() ? 0 : gain_of(row);
    int8_t tb = q_.empty() ? 0 : tube_of(row);
    if (set_gains())
        loud_changed(g, tb);
    save_loud();
    log_event("funeos: loudness pass off: %s, %u measured, %u failed in %lld s, set gain normal %.2f dB quiet %.2f dB\n",
              why, pass_done_, pass_fails_, (long long)((clock_ms(CLOCK_MONOTONIC) - pass_from_) / 1000),
              set_gain_[0] / 100.0, set_gain_[1] / 100.0);
}

bool Player::pass_stuck() const
{
    return pass_ && !pass_on_ && pass_->busy.load() && clock_ms(CLOCK_MONOTONIC) - pass_stop_ms_ >= kPassStopMs;
}

void Player::loud_gate(const char* closed)
{
    if (!pass_late_ && pass_stuck()) {
        pass_late_ = true;
        fprintf(stderr, "funeos: loudness pass: stop not acknowledged in 10 s\n");
    }
    if (pass_on_ && !pass_->running.load())
        pass_stop("done");
    if (pass_on_ && closed)
        pass_stop(closed);
    if (pass_on_ || closed || (pass_held_ && !area_alone()) || (pass_ && pass_->running.load()) || !snap_ ||
        snap_->gen() == pass_none_)
        return;
    pass_start();
}

bool Player::loud_hold() const { return pass_ && pass_->busy.load() && !pass_stuck(); }

void Player::card_hold()
{
    pass_held_ = true;
    if (pass_ && pass_->area)
        return;
    if (pass_)
        pass_->hold++;
    pass_stop("card");
}

bool Player::card_held()
{
    return !pass_ || pass_->area || !pass_->running.load() || pass_->acked.load() == pass_->hold.load();
}

pid_t Player::card_holder() { return pass_ && pass_->running.load() ? pass_->tid.load() : 0; }

void Player::card_resume()
{
    pass_held_ = false;
    pass_failed_.clear();
    pass_none_ = 0;
}

void Player::take_words(uint32_t loss, uint32_t first)
{
    const uint32_t raw[2] = {loss, first}, q[2] = {loss >> 8, first & 0xffffff};
    bool fresh[2] = {};
    for (int i : {0, 1}) {
        fresh[i] = raw[i] != word_raw_[i] && fa::seq_after(q[i], word_seq_);
        word_raw_[i] = raw[i];
    }
    int a = fresh[0] && fresh[1] && fa::seq_after(q[0], q[1]) ? 1 : 0;
    for (int i : {a, 1 - a}) {
        if (!fresh[i])
            continue;
        word_seq_ = q[i];
        uint32_t why = loss & 0xff;
        if (i) {
            no_output_ = wait_out_ = false;
        } else {
            no_output_ = no_output_ || why == fa::LostOpen || why == fa::LostStuck || why == fa::LostWait;
            wait_out_ = why == fa::LostWait;
        }
    }
}

bool Player::in_root(std::string_view p) const
{
    return in_dir(root_, p) || (*board::kUserArea && in_dir(board::kUserArea, p));
}

uint32_t Player::track_of_row(uint32_t row) const
{
    if (row >= rows_.size())
        return kNone;
    if (rows_[row] == kUnresolved || (remote_track(rows_[row]) && !remote_.get(rows_[row])))
        rows_[row] = resolve(row);
    return rows_[row] == kUnresolved ? kNone : rows_[row];
}

void Player::resolve_owed(uint32_t row)
{
    if (!owed(row))
        return;
    const PathsIn& in = *paths_->in;
    uint32_t t = in.tracks[q_.key(row) - in.k0];
    PathRec pr;
    if (t < in.snap->tracks() && in.snap->path(t, pr))
        q_.fill_row(row, media_path(in.root, board::kUserArea, pr.path),
                    fa::Span{in.snap->track(t).begin_ms, in.snap->track(t).end_ms});
    else if (row < rows_.size())
        rows_[row] = kNone;
}

uint32_t Player::track() const { return q_.empty() ? kNone : track_of_row(q_.current_row()); }

std::string Player::path() const
{
    if (q_.empty())
        return std::string();
    uint32_t row = q_.current_row();
    if (!owed(row))
        return std::string(q_.path(row));
    const PathsIn& in = *paths_->in;
    uint32_t t = in.tracks[q_.key(row) - in.k0];
    PathRec pr;
    return t < in.snap->tracks() && in.snap->path(t, pr) ? media_path(in.root, board::kUserArea, pr.path)
                                                         : std::string();
}

uint32_t Player::next_track() const
{
    if (q_.empty() || station_alone())
        return kNone;
    std::vector<uint32_t> up = q_.upcoming(1);
    return up.empty() ? kNone : track_of_row(q_.row_at(up[0]));
}

std::vector<uint32_t> Player::next_tracks(uint32_t n) const
{
    std::vector<uint32_t> out;
    if (!q_.empty() && !station_alone())
        for (uint32_t s : q_.upcoming(n))
            out.push_back(track_of_row(q_.row_at(s)));
    return out;
}

uint32_t Player::prev_track() const
{
    int s = q_.empty() || station_alone() ? -1 : q_.prev_slot();
    return s < 0 ? kNone : track_of_row(q_.row_at((uint32_t)s));
}

bool Player::prev_restarts() const
{
    return eng_ && !station() && session_.status() != fa::Session::Status::Stopped && position_ms() >= kRestartMs;
}

uint32_t Player::prev_target() const
{
    uint32_t cur = track(), pv = prev_track();
    if (prev_restarts())
        return cur;
    return pv == kNone ? cur : pv;
}

uint32_t Player::upcoming_track(uint32_t n) const
{
    if (q_.empty() || n == 0 || station_alone())
        return kNone;
    std::vector<uint32_t> up = q_.upcoming(n);
    return up.size() < n ? kNone : track_of_row(q_.row_at(up[n - 1]));
}

int64_t Player::position_ms() const
{
    if (!eng_ || q_.empty()) {
        if (q_.empty())
            return 0;
        if (shot_now_ && playing())
            return std::min<int64_t>(idle_pos_ + shot_now_() - idle_at_, duration_ms());
        return idle_pos_;
    }
    uint32_t rate = session_.position_rate();
    if (!rate)
        rate = file_rate();
    return rate ? (int64_t)(session_.position() * 1000 / rate) : 0;
}

bool Player::position_held() const
{
    return held_shot_ || (eng_ && playing() && !session_.pos_valid());
}

int64_t Player::file_ms() const
{
    uint32_t t = track();
    return position_ms() + (t != kNone && snap_ && t < snap_->tracks() ? snap_->track(t).begin_ms : 0);
}

}
