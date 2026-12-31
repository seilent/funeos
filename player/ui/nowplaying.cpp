#include "nowplaying.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>

#include "../core/curves.h"
#include "../core/log.h"
#include "../core/prof.h"
#include "../gfx/backdrop.h"
#include "accent.h"
#include "backend.h"
#include "detail.h"
#include "luma.h"
#include "roles.h"
#include "scrollbar.h"
#include "size.h"
#include "steps.h"

namespace fd {

namespace {

constexpr int ms(fx t) { return t >> kFxBits; }
int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int kTickMs = ms(tok::motion_progress);
constexpr int kMixBandCount = 4;
constexpr int64_t kHourMs = 3600000;

int64_t fill_step(int64_t dur, int64_t w) { return dur > 0 ? std::max<int64_t>(1, (w * kTickMs + dur - 1) / dur) : 1; }

Role from_role() { return role::sectionLabel; }

constexpr int kInkThumb = -1;

const Role& artist_role() { return NowPlaying::kArtistRole; }

const Role& album_role() { return NowPlaying::kAlbumRole; }

const Role& title_role() { return NowPlaying::kTitleRole; }

Role next_role(bool variant) { return variant ? role::npCount : NowPlaying::kNextRole; }

Role time_role() { return NowPlaying::kTimeRole; }

static_assert(kNpArt == kNpForm[0].art && (!kNpThumbs || tok::npArtRow == kNpForm[1].art),
              "the now playing thumbnail is the drawn art");
static_assert(!kQuadDim || (std_to_px(tok::npNextPitch) % kOne == 0 && std_to_px(kNpForm[0].lyric_top) % kOne == 0),
              "a lyric form rests on a whole pixel, so its rows keep one spacing in the layout and in a sheet");

fx time_base() { return np_lay().time_y; }

const Role& lyric_role(bool big) { return big ? sz().npLyric : sz().npLyricNext; }

fx progress(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }

constexpr std::pair<uint32_t, uint32_t> kJoined[] = {{0x0600, 0x07FF}, {0x0840, 0x097F}, {0x0980, 0x09FF},
                                                     {0x0A00, 0x0A7F}, {0x1800, 0x18AF}, {0xFB50, 0xFDFF},
                                                     {0xFE70, 0xFEFE}};

bool joins_letters(uint32_t c)
{
    return std::any_of(std::begin(kJoined), std::end(kJoined),
                       [c](const auto& r) { return c >= r.first && c <= r.second; });
}

void white_ink(Canvas& c, const uint8_t* m, int w, int h, int x, int y, int a)
{
    c.coverage(m, w, h, x, y, kWhite, a);
}

void mix_rows(uint8_t* o, const uint8_t* lower, const uint8_t* upper, int n, uint32_t part)
{
    constexpr uint32_t kEven = 0x00FF00FF;
    uint32_t rest = 256 - part;
    auto mix = [&](int x, size_t bytes) {
        uint32_t a = 0, b = 0;
        if (lower)
            memcpy(&a, lower + x, bytes);
        if (upper)
            memcpy(&b, upper + x, bytes);
        uint32_t v = 0;
        if (a | b)
            v = (((a & kEven) * rest + (b & kEven) * part) >> 8 & kEven) |
                (((a >> 8 & kEven) * rest + (b >> 8 & kEven) * part) & ~kEven);
        memcpy(o + x, &v, bytes);
    };
    int x = 0;
    for (; x + 4 <= n; x += 4)
        mix(x, 4);
    for (; x < n; x++)
        mix(x, 1);
}

void mark_center(int ax, int ay, int side, int slot, int& cx, int& cy)
{
    int ring = px(tok::npRing);
    cx = np_lay().column ? px(np_lay().ring_x[2]) : ax + side + px(tok::tileLGutter) + ring / 2;
    cy = np_lay().column ? slot : ay + side - (ring + 1) / 2;
}

Rect row_clip(Rect r, bool cut)
{
    if (cut)
        r.x1 = std::min(r.x1, px(np_lay().mark_clip));
    return r;
}

fx title_cap() { return np_lay().title_y - fx_mul(tok::capHeight, tok::type_npViewTitle_size); }
static_assert(kNpNextMost >= 1 && kNpForm[0].next_nav_count <= kNpNextMost &&
                  kNpForm[1].next_nav_count <= kNpNextMost, "next lines fit Shown::later");
static_assert(tok::npNextNavCount >= 0 && tok::npNextNavCount <= tok::npNextCount, "NAV BAR ON next lines");

struct Shade {
    int a[kPortraitH];
    explicit Shade(int k = 0)
    {
        for (int y = 0; y < kPortraitH; y++) {
            fx t = (fx)(((int64_t)2 * y + 1) * kOne / (2 * kPortraitH));
            bool top = t <= tok::backdrop_stop1_pos;
            fx p0 = top ? tok::backdrop_stop0_pos : tok::backdrop_stop1_pos;
            fx p1 = top ? tok::backdrop_stop1_pos : tok::backdrop_stop2_pos;
            fx a0 = top ? tok::backdrop_stop0_alpha : tok::backdrop_stop1_alpha;
            fx a1 = top ? tok::backdrop_stop1_alpha : tok::backdrop_stop2_alpha;
            a[y] = alpha256(fx_lerp(a0, a1, p1 > p0 ? fx_div(t - p0, p1 - p0) : 0));
            if (k > 0)
                a[y] += ((256 - a[y]) * k + 128) >> 8;
        }
    }
};

constexpr double kStripContrast = 3;

uint32_t strip_ink(bool dark)
{
    const Palette& p = palette(dark_scheme());
    return dark ? p.black : p.ink;
}

int rest_dim() { return alpha256(fx_mul(kOne, tok::scrim_sheet_alpha)); }

const Shade kShade;
const Shade kFolded(rest_dim());

const std::string kNoText;

std::string credit_words(const LrcCredit& c)
{
    if (c.service == LrcService::Lrcred)
        return "lyrics from lrc.red";
    return c.name.empty() ? "lyrics from unison" : "lyrics from unison, " + c.name;
}

std::string_view lyric_words(std::string_view s)
{
    for (;;) {
        size_t i = s.find_first_not_of(" \t");
        if (i == std::string_view::npos)
            return {};
        s.remove_prefix(i);
        size_t e = s[0] == '[' ? s.find(']') : std::string_view::npos;
        if (e == std::string_view::npos)
            return s;
        s.remove_prefix(e + 1);
    }
}

template <class I> void backdrop_layer(Canvas& c, const I& img, Rect clip, const int* shade = kShade.a)
{
    shade_backdrop(img, c.surface(), c.mask(), clip, shade, palette(dark_scheme()).bg);
}

template <class I> void backdrop_layer(Canvas& c, const I& img, Rect clip, int a)
{
    shade_backdrop(img, c.surface(), clip, kShade.a, palette(dark_scheme()).bg, a);
}

}

std::unique_ptr<Image> screen_frame()
{
    auto f = std::make_unique<Image>();
    f->w = kPortraitW;
    f->h = kPortraitH;
    f->mem.resize((size_t)kPortraitW * kPortraitH);
    return f;
}

std::string format_time(int64_t t)
{
    int64_t total = std::max<int64_t>(0, t / 1000);
    char buf[32];
    snprintf(buf, sizeof buf, "%lld:%02d", (long long)(total / 60), (int)(total % 60));
    return buf;
}

const char* const kSpeedFace[kSpeedSteps] = {"0.75", "1", "1.25", "1.5", "1.75", "2"};

const char* speed_face(uint32_t pct)
{
    auto gap = [pct](int i) { return kSpeedPct[i] > pct ? kSpeedPct[i] - pct : pct - kSpeedPct[i]; };
    int best = 0;
    for (int i = 1; i < kSpeedSteps; i++)
        if (gap(i) < gap(best))
            best = i;
    return kSpeedFace[best];
}

bool speed_step(uint64_t pct)
{
    return std::any_of(kSpeedPct, kSpeedPct + kSpeedSteps, [pct](uint64_t s) { return s == pct; });
}

namespace {

void put(std::string& to, std::string_view head, std::string_view tail = {})
{
    size_t n = head.size();
    if (to.size() != n + tail.size() || to.compare(0, n, head) != 0 || to.compare(n, tail.size(), tail) != 0)
        to.assign(head).append(tail);
}

std::string_view title_of(const Player* player, const Snapshot* lib, uint32_t t)
{
    if (remote_track(t)) {
        const TrackView* v = player->remote().get(t);
        return v ? std::string_view(v->title) : std::string_view();
    }
    return lib && t < lib->tracks() ? lib->str(lib->track(t).title) : "";
}

}

void now_source(NowPlaying::Shown& s, const WebNow* web, const BtPhone* phone, const std::string* browser,
                const Player* player, bool ahead, int lines)
{
    std::shared_ptr<const Snapshot> lib = player ? player->library() : nullptr;
    uint32_t track = kNone, album = kNone, dur = 0, key = 0;
    std::string_view artist, album_title, title, next, from, from_tail, img, path, service, art, later[kNpNextMost];
    bool book = false, stretch = false, alone = false, queue = false;
    char count[32] = "";
    if (web) {
        from = web->in_browser_head();
        from_tail = web->label;
        uint32_t t = web->index;
        if (lib && t < lib->tracks() && lib->track(t).id == web->track) {
            const LibTrack& tr = lib->track(t);
            track = t;
            album = tr.album < lib->albums() ? tr.album : kNone;
            dur = tr.dur_ms;
            artist = lib->str(tr.artist);
            album_title = album != kNone ? lib->str(lib->album(album).title) : "";
            title = lib->str(tr.title);
        }
    } else if (phone) {
        uint32_t h = 2166136261u;
        for (const std::string* t : {&phone->title, &phone->artist, &phone->album}) {
            for (unsigned char ch : *t)
                h = (h ^ ch) * 16777619u;
            h = (h ^ (unsigned char)'\n') * 16777619u;
        }
        track = h & 0x7FFFFFFFu;
        dur = phone->duration;
        artist = phone->artist;
        album_title = phone->album;
        title = phone->title;
        if (phone->track > 0 && phone->tracks > 0) {
            snprintf(count, sizeof count, "%u of %u", (unsigned)phone->track, (unsigned)phone->tracks);
            next = count;
        }
        from = "from ";
        from_tail = phone->name;
        img = phone->img;
    } else {
        if (browser)
            from_tail = *browser;
        uint32_t t = !player ? kNone : ahead ? player->next_track() : player->track();
        key = player ? player->key() : 0;
        alone = player && player->station_alone();
        if (player && remote_track(t)) {
            const TrackView* v = player->remote().get(t);
            if (v && v->valid) {
                track = t;
                dur = v->dur_ms;
                artist = v->artist;
                album_title = v->album;
                title = v->title;
                path = v->path;
                service = v->service;
                art = v->art;
                queue = true;
            }
        } else if (lib && t != kNone && t < lib->tracks()) {
            const LibTrack& tr = lib->track(t);
            track = t;
            album = tr.album < lib->albums() ? tr.album : kNone;
            dur = ahead ? tr.dur_ms : player->duration_ms();
            book = player->book();
            stretch = book && player->stretches();
            artist = lib->str(tr.artist);
            album_title = album != kNone ? lib->str(lib->album(album).title) : "";
            title = lib->str(tr.title);
            queue = true;
        }
    }
    if (queue) {
        uint32_t on = ahead ? 1 : 0;
        next = title_of(player, lib.get(), ahead ? player->upcoming_track(2) : player->next_track());
        for (int i = 1; i < std::min(lines, kNpNextMost); i++)
            later[i - 1] = title_of(player, lib.get(), player->upcoming_track((uint32_t)i + 1 + on));
    }
    s.track = track;
    s.album = album;
    s.dur = dur;
    s.key = key;
    put(s.artist, artist);
    put(s.album_title, album_title);
    put(s.title, title);
    put(s.next, next);
    put(s.from, from, from_tail);
    put(s.img, img);
    put(s.path, path);
    put(s.service, service);
    put(s.art, art);
    for (size_t i = 0; i < s.later.size(); i++)
        put(s.later[i], later[i]);
    s.book = book;
    s.stretch = stretch;
    s.alone = alone;
}

NowPlaying::Shown NowPlaying::current(bool ahead) const
{
    Shown s;
    now_source(s, web_shown() ? web_ : nullptr, phone_shown() ? phone_ : nullptr, browser_, player_, ahead,
               source_lines());
    if (s.path.compare(0, 6, "phone:") == 0 && phone_from_ && !phone_from_->empty())
        s.from = *phone_from_;
    return s;
}

void NowPlaying::note_next()
{
    if (!player_)
        return;
    next_rev_ = player_->queue_rev();
    next_remote_ = player_->remote_rev();
    next_repeat_ = (int)player_->repeat();
}

bool NowPlaying::next_moved()
{
    Scope scope(Fit::Kept, "np");
    if (!player_ || variant_ ||
        (player_->queue_rev() == next_rev_ && player_->remote_rev() == next_remote_ &&
         (int)player_->repeat() == next_repeat_))
        return false;
    note_next();
    Shown n = current();
    return n.next != shown_.next || n.later != shown_.later || n.alone != shown_.alone;
}

void NowPlaying::next_changed()
{
    Scope scope(Fit::Kept, "np");
    Shown n = current();
    shown_.next = n.next;
    shown_.later = n.later;
    shown_.alone = n.alone;
    mark(kSiteNextChanged);
}

void NowPlaying::show(Shown n)
{
    shown_ = std::move(n);
    if (!lyr_live_)
        return;
    lyrics_ = std::exchange(lyr_live_, nullptr);
    lyr_dir_ = live_dir_;
    lyr_hidden_ = live_hidden_;
    lyr_kept_ = Lyrics();
    lyrics_changed();
}

void NowPlaying::keep_lyrics(Lyrics& l)
{
    if (lyr_live_ || lyrics_ != &l || !lyrics_shown() || l.track == kNone || l.track != shown_.track ||
        (line_track_ != shown_.track && !l.pending) || !player_ || player_->key() == shown_.key)
        return;
    lyr_kept_ = std::move(l);
    lyr_live_ = std::exchange(lyrics_, &lyr_kept_);
    live_dir_ = lyr_dir_;
    live_hidden_ = lyr_hidden_;
}

void NowPlaying::sync(int64_t now)
{
    Scope scope(Fit::Kept, "np");
    note_next();
    show(current());
    drop_held_ = false;
    fit_ring();
    mark_ = has_lyrics();
    if (drag_.target != kNone && shown_.track == drag_.target && drag_.shown_at < 0)
        drag_.shown_at = now;
    else if (drag_.target != kNone && shown_.track != drag_.target && shown_.track != drag_.start)
        drag_ = Slide{};
    line_track_ = kNone;
    mark(kSiteSync);
    next_tick_ = now;
}

void NowPlaying::track_changed(int64_t now)
{
    Scope scope(Fit::Kept, "np");
    note_next();
    Shown n = current();
    drop_held_ = false;
    if (drag_.target != kNone && n.track == drag_.target) {
        show(std::move(n));
        fit_ring();
        mark_ = has_lyrics();
        if (drag_.shown_at < 0)
            drag_.shown_at = now;
        mark(kSiteTrackChanged);
        return;
    }
    if (drag_.target != kNone)
        drag_ = Slide{};
    if (drag_.armed && n.track != drag_.start) {
        if (drag_.live || drag_.d != 0) {
            drag_.up = true;
            drag_.up_at = drag_.land_at = now;
            drag_.from = drag_.d;
        }
        drag_.armed = drag_.live = false;
        drag_.start = drag_.next = drag_.prev = kNone;
    }
    show(std::move(n));
    fit_ring();
    mark_ = has_lyrics();
    mark(kSiteTrackLyrics);
}

void NowPlaying::rows_changed()
{
    Scope scope(Fit::Kept, "np");
    if (variant_)
        return;
    Shown n = current();
    if (n.key == shown_.key && !(n == shown_)) {
        show(std::move(n));
        fit_ring();
        mark_ = has_lyrics();
        mark(kSiteRowsChanged);
    }
}

void NowPlaying::from_changed()
{
    Scope scope(Fit::Kept, "np");
    if (variant_)
        return;
    bool phone = shown_.path.compare(0, 6, "phone:") == 0 && phone_from_ && !phone_from_->empty();
    shown_.from = phone ? *phone_from_ : browser_ ? *browser_ : std::string();
    mark(kSiteRowsChanged);
}

void NowPlaying::slide_aim()
{
    drag_.next = player_->next_track();
    drag_.prev = player_->prev_target();
    drag_.prev_to = player_->prev_restarts() ? PrevTo::Restart : PrevTo::Song;
}

void NowPlaying::slide_lock()
{
    drop_fade();
    drag_.live = drag_.locked = true;
    slide_aim();
    int side = std_px(np_lay().art);
    if (drag_.next != kNone)
        tiles_.track(drag_.next, side, SvcArtPrio::Queue);
    if (drag_.prev != kNone && drag_.prev != drag_.start)
        tiles_.track(drag_.prev, side, SvcArtPrio::Queue);
    clear_title_focus();
}

bool NowPlaying::slide_commit(int dir, int64_t cap)
{
    Scope scope(Fit::Kept, "np");
    if (!drag_.up || drag_.target != kNone || drag_.land_at >= 0 || !player_)
        return false;
    if (!drag_.locked)
        slide_aim();
    uint32_t to = dir > 0 ? drag_.next : drag_.prev;
    if (to == kNone)
        return false;
    drop_fade();
    drag_.target = to;
    drag_.dir = dir > 0 ? 1 : -1;
    drag_.from = drag_.d + (dir > 0 ? tok::canvasW : -tok::canvasW);
    drag_.land_at = drag_.up_at;
    drag_.landed_at = -1;
    drag_.cap = cap;
    drag_.shown_at = shown_.track == to ? drag_.up_at : -1;
    held_ = shown_;
    held_mark_ = mark_shown();
    held_pos_ = player_->position_ms();
    held_buf_ = buffering_shown();
    held_nout_ = nout_shown();
    mark(kSiteSlideCommit);
    return true;
}

fx NowPlaying::slide_offset(int64_t now) const
{
    if (drag_.land_at >= 0)
        return drag_.landed_at >= 0
                   ? 0
                   : fx_mul(drag_.from,
                            kOne - curve(Curve::ExpOut6, progress(now - drag_.land_at, ms(tok::motion_npSlideLand))));
    return drag_.armed || drag_.up ? drag_.d : 0;
}

bool NowPlaying::slide_held(int64_t now) const
{
    return drag_.target != kNone && !drag_.cut &&
           (drag_.shown_at < 0 || shown_.track != drag_.target ||
            now < std::max(drag_.up_at + ms(tok::motion_npSlideTextDelay), drag_.shown_at));
}

void NowPlaying::slide_step(int64_t now)
{
    slide_now_ = now;
    if (drag_.up && drag_.target == kNone && drag_.land_at < 0) {
        drag_.land_at = drag_.up_at;
        drag_.from = drag_.d;
    }
    if (drag_.land_at >= 0 && drag_.landed_at < 0 && std::abs(slide_offset(now)) < kOne)
        drag_.landed_at = now;
    if (drag_.landed_at < 0)
        return;
    if (drag_.target != kNone) {
        if (shown_.track == drag_.target && drag_.shown_at >= 0) {
            if (!slide_held(now))
                drag_ = Slide{};
            return;
        }
        if (now >= drag_.landed_at + drag_.cap) {
            int dir = drag_.dir;
            uint32_t out = drag_.target;
            drag_ = Slide{};
            drag_.up = true;
            drag_.up_at = drag_.land_at = now;
            drag_.from = dir > 0 ? -tok::canvasW : tok::canvasW;
            (dir > 0 ? drag_.next : drag_.prev) = out;
        }
        return;
    }
    bool touch = touch_down_ && drag_.touch;
    uint32_t start = drag_.start;
    drag_ = Slide{};
    if (touch) {
        drag_.touch = true;
        drag_.start = start;
    }
}

int NowPlaying::art_in(int64_t now)
{
    if (art_track_ != shown_.track || variant_)
        art_track_ = kNone;
    if (art_track_ == kNone)
        return 256;
    if (art_wait_)
        return 0;
    if (art_from_ < 0)
        art_from_ = now;
    int d = ms(tok::motion_t7Fade);
    if (now - art_from_ >= d) {
        art_track_ = kNone;
        return 256;
    }
    mark(kSiteArtIn);
    return alpha256(curve(Curve::EaseOut, progress(now - art_from_, d)));
}

void NowPlaying::hold_fade()
{
    art_from_ = -1;
    art_wait_ = true;
}

void NowPlaying::land_fade(bool touched)
{
    if (art_wait_ && art_track_ != kNone && !(touched && lyrics_shown()))
        mark(kSiteArtIn);
    art_wait_ = art_wait_ && touched;
}

void NowPlaying::drop_fade()
{
    art_track_ = kNone;
    art_wait_ = false;
}

void NowPlaying::skip_fade()
{
    Scope scope(Fit::Kept, "np");
    if (art_track_ != kNone && tiles_.track(shown_.track, np_art_px()))
        art_track_ = kNone;
}

Rect NowPlaying::art_rect() const
{
    Scope scope(Fit::Kept, "np");
    int side = art_side(), ax = px(tok::npArtX), ay = px(tok::npArtTop) + art_dy();
    return {ax, ay, ax + side, ay + side};
}

int NowPlaying::art_row_y() const
{
    Scope scope(Fit::Kept, "np");
    return held_view_.on && held_view_.land ? held_view_.rest.art_y : px(tok::npArtTop) + art_dy();
}

void NowPlaying::draw_cover(Canvas& c, uint32_t track, int x, int y, int side, int a, bool shown)
{
    const Image* img = nullptr;
    uint64_t key = 0;
    int tile = np_art_px();
    if (shown)
        img = tiles_.track(track, tile);
    else
        tiles_.cover(track, tile, false, img, key);
    std::shared_ptr<const Image> soft = shown && !img ? tiles_.stand(track, tile) : nullptr;
    if (soft)
        img = soft.get();
    if (img && img->w != side) {
        const Cover* k = std::find_if(cover_, cover_ + kCovers,
                                      [&](const Cover& o) { return o.tile == img && o.img && o.img->w == side; });
        if (k != cover_ + kCovers)
            img = k->img;
    }
    if (img && img->w != side)
        c.blit_bilinear(*img, Rect64{x * 64, y * 64, (x + side) * 64, (y + side) * 64}, a);
    else if (img)
        c.blit(*img, x, y, a);
    else
        c.blend({x, y, x + side, y + side}, tok::color_tile, a);
}

Dir lyric_dir(const Lyrics& l, uint32_t* first)
{
    bool src = !l.src.empty();
    size_t n = src ? l.src.size() : l.plain.size();
    auto text = [&](size_t i) -> const std::string& { return src ? l.src[i].text : l.plain[i]; };
    Dir dir = Dir::Ltr;
    size_t i = 0;
    for (; i < n; i++) {
        Dir d;
        bidi_first_strong(lyric_words(text(i)), d);
        if (d != Dir::Auto) {
            dir = d;
            break;
        }
    }
    if (first) {
        *first = 0;
        for (; dir == Dir::Rtl && i < n && !*first; i++)
            *first = bidi_first_rtl(text(i));
    }
    return dir;
}

Dir lyric_line_dir(std::string_view line, Dir lyric)
{
    Dir d;
    bidi_first_strong(lyric_words(line), d);
    return d == Dir::Auto ? lyric : d;
}

void NowPlaying::draw_text(Canvas& c, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip)
{
    prof::Scope pn(prof::NpText);
    Rect keep = c.clip();
    c.set_clip(clip.intersect(keep));
    if (!c.clip().empty() && !fonts_.draw(c, st, s.c_str(), x64, base, kWhite, a * parts_.content >> 8))
        mark(kSiteDrawText);
    c.set_clip(keep);
}

void NowPlaying::draw_lines(Canvas& c, const TextStyle& st, const std::string& s, const TextBlock& b, int x64, int base,
                            int gap, int a, Rect clip, bool cull)
{
    thread_local std::string line;
    for (size_t i = 0; i < b.lines.size(); i++) {
        int y = base + (int)i * gap;
        Rect k = c.clip();
        if (cull && (y + st.px <= k.y0 || y - 2 * st.px >= k.y1))
            continue;
        line.assign(s, b.lines[i].first, b.lines[i].second - b.lines[i].first);
        draw_text(c, st, line, x64, y, a, clip);
    }
}

size_t NowPlaying::title_glow_text(const Shown& t, const Drop& d, int dy)
{
    int line = std::max(0, title_glow_.key()), h = glow_head(line);
    const std::string& s = line == kLineArtist ? t.artist : line == kLineAlbum ? t.album_title : t.title;
    const TextBlock& b = d.head[h];
    size_t n = std::max<size_t>(1, b.lines.size());
    glow_text_room(title_text_, n);
    for (size_t i = 0; i < n; i++) {
        GlowText& g = title_text_[i];
        g.st = glow_role(line).style();
        if (!b.lines.empty())
            g.s.assign(s, b.lines[i].first, b.lines[i].second - b.lines[i].first);
        else
            g.s.assign(s);
        g.x64 = to64(tok::npTextX);
        g.base = d.base[h] + (int)i * d.gap[h] + dy;
    }
    return n;
}

bool NowPlaying::glow_cut(const Drop& d) const
{
    int line = std::max(0, title_glow_.key());
    return line == kLineTitle ? d.cut & 1 : line == kLineAlbum && d.album_cut;
}

const Image* NowPlaying::fit_art(int slot, const Image* src, int side, uint64_t gen)
{
    if (!src || src->w == side)
        return src;
    uint64_t key = ((uint64_t)(uintptr_t)src * 1000003u ^ gen) * 1000003u ^ (uint64_t)side;
    if (slot >= kCovers) {
        for (int i : {fit_shown_, fit_shown_ ^ 1})
            if (fit_key_[kCovers + i] == key) {
                fit_shown_ = i;
                return &fit_[kCovers + i];
            }
        fit_shown_ ^= 1;
        slot = kCovers + fit_shown_;
    } else if (fit_key_[slot] == key) {
        return &fit_[slot];
    }
    Image& f = fit_[slot];
    f.w = f.h = side;
    f.mem.assign((size_t)side * side, {});
    Canvas c(frame_view(&f));
    c.blit_bilinear(*src, Rect64{0, 0, side * 64, side * 64}, 256);
    fit_key_[slot] = key;
    return &f;
}

void NowPlaying::draw_row(Canvas& c, int line, const GlyphRun& r, int x64, int base, int a, Rect clip, int cap, int y0,
                          int y1)
{
    clip.x1 = std::max(clip.x1, std::min(cap, clip.x1 + ((r.ink_right64 + 63) >> 6)));
    row_draws_.push_back({line, x64, r.width64, base, clip, r.is_plain, r.st.px, (r.ink_top64 + 63) >> 6,
                          (r.ink_bottom64 + 63) >> 6, y0, y1});
    if (y1 + (y1 - y0) <= c.clip().y0 || y0 - (y1 - y0) >= c.clip().y1)
        return;
    if (!row_ink(c, r, x64, base, a, clip))
        mark(kSiteDrawRow);
}

fx NowPlaying::rest_alpha() const
{
    return lyrics_ && lyrics_->level ? kWordRest : sz().npLyricNext.alpha;
}

void NowPlaying::row_spans(const Form& f, size_t row, const GlyphRun& r, Rect clip, std::vector<WordSpan>& out) const
{
    int form = wrap_form(f.big, f.role);
    int x64 = lyr_dir_ == Dir::Rtl ? to64(tok::canvasW - tok::edge) - r.width64 : to64(tok::edge);
    int64_t t = words_pos_ - lyrics_->lines[(size_t)f.line].ms;
    WordSpan s{clip.x0, clip.x0, alpha256(fx_mul(f.alpha, rest_alpha())), fx_int(word_rise(form))};
    bool first = true;
    out.clear();
    for (const WordSeg& g : segs_[form][(size_t)(f.line + 1)].segs) {
        if (g.row != row)
            continue;
        fx up = curve(Curve::Sine, progress(t - g.at, g.each));
        int a = alpha256(fx_mul(f.alpha, fx_lerp(rest_alpha(), kOne, up)));
        fx dy = word_dy(t, g.rise_at, g.move, form);
        int at = std::min(clip.x1, (x64 + g.x0 + 32) >> 6);
        if (!first && (s.a != a || s.dy != dy) && at > s.x0) {
            s.x1 = at;
            out.push_back(s);
            s.x0 = at;
        }
        first = false;
        s.a = a;
        s.dy = dy;
    }
    s.x1 = clip.x1;
    if (s.x1 > s.x0 || out.empty())
        out.push_back(s);
}

int NowPlaying::word_rise(int form) { return px(form > 1 ? kWordRise / 2 : kWordRise); }

fx NowPlaying::word_dy(int64_t t, int64_t at, int32_t move, int form)
{
    fx rise = fx_int(word_rise(form));
    return rise - fx_mul(rise, curve(Curve::CubicOut, progress(t - at, move)));
}

std::pair<int64_t, int64_t> NowPlaying::seg_span(const WordSeg& s)
{
    int64_t from = std::min(s.at, s.rise_at), to = std::max<int64_t>(s.at + s.each, s.rise_at + s.move);
    return {from, to - from};
}

fx NowPlaying::glow_level(const WordGlow& g, int64_t t)
{
    fx up = curve(Curve::Sine, progress(t - g.at, g.each));
    fx left = kOne - curve(Curve::Sine, progress(t - g.out, (int)kGlowOutMs));
    return fx_mul(fx_mul(g.top, up), left);
}

int NowPlaying::glow_grow(int form, int cut) { return px((form > 1 ? kGlowGrow / 2 : kGlowGrow) / cut); }

int NowPlaying::glow_reach(int form, int cut)
{
    fx blur = to_px(form > 1 ? kOne * 17 / 10 : kOne * 24 / 10) / cut;
    int64_t want = 12 * (int64_t)fx_mul(blur, blur);
    for (int reach = 1;; reach++) {
        int64_t sum = 0;
        for (int k = 0; k < 3; k++) {
            int n = 2 * ((reach + 2 - k) / 3) + 1;
            sum += n * n - 1;
        }
        if (sum * kOne >= want)
            return reach;
    }
}

NowPlaying::WordInk& NowPlaying::word_ink(int line, int form)
{
    size_t rows = wrap_[form][(size_t)(line + 1)].size(), glows = segs_[form][(size_t)(line + 1)].glows.size();
    auto it = std::find_if(inks_.begin(), inks_.end(),
                           [&](const WordInk& w) { return w.line == line && w.form == form; });
    if (it == inks_.end()) {
        inks_.emplace_back();
        it = std::prev(inks_.end());
        it->line = line;
        it->form = form;
    }
    if (it->rows.size() != rows || it->glows.size() != glows) {
        it->rows.assign(rows, {});
        it->glows.assign(glows, {});
    }
    return *it;
}

bool NowPlaying::cover_row(RowInk& m, const GlyphRun& r)
{
    int x0 = px(tok::edge), right = px(tok::canvasW - tok::edge);
    int x64 = lyr_dir_ == Dir::Rtl ? to64(tok::canvasW - tok::edge) - r.width64 : to64(tok::edge);
    std::pair<int, int> ink = run_ink(r);
    m.x = x0;
    m.w = std::max(right, std::min(px(tok::scrollbar_x), right + ((r.ink_right64 + 63) >> 6))) - x0;
    m.up = ink.first;
    m.h = ink.first + ink.second;
    m.m.assign((size_t)m.w * (size_t)m.h, 0);
    AlphaRows o{m.m.data(), m.w, Rect{0, 0, m.w, m.h}};
    uint32_t misses = fonts_.fallback_misses();
    m.whole = fonts_.cover(o, r, x64 - 64 * x0, m.up) && r.complete && fonts_.fallback_misses() == misses;
    return m.whole;
}

const NowPlaying::RowInk& NowPlaying::row_mask(WordInk& w, size_t row, const GlyphRun& r)
{
    RowInk& m = w.rows[row];
    if (!m.whole)
        cover_row(m, r);
    return m;
}

std::pair<int, int> NowPlaying::glow_span(const GlyphRun& r, const WordGlow& g) const
{
    int x64 = lyr_dir_ == Dir::Rtl ? to64(tok::canvasW - tok::edge) - r.width64 : to64(tok::edge);
    int right = px(tok::canvasW - tok::edge);
    right = std::max(right, std::min(px(tok::scrollbar_x), right + ((r.ink_right64 + 63) >> 6)));
    return {std::max(px(tok::edge), (x64 + g.x0 + 32) >> 6), std::min(right, (x64 + g.x1 + 32) >> 6)};
}

void NowPlaying::blur_ink(Coverage& out, const RowInk& m, int x0, int x1, int form, int cut)
{
    int grow = glow_grow(form, cut), reach = glow_reach(form, cut), area = cut * cut;
    Coverage src, wide;
    src.w = (x1 - x0 + cut - 1) / cut + 2 * grow;
    src.h = (m.h + cut - 1) / cut + 2 * grow;
    src.rot.assign((size_t)src.w * (size_t)src.h, 0);
    for (int y = grow; y < src.h - grow; y++)
        for (int x = grow; x < src.w - grow; x++) {
            int sum = 0;
            for (int i = 0; i < area; i++) {
                int sx = x0 + (x - grow) * cut + i % cut, sy = (y - grow) * cut + i / cut;
                if (sx < x1 && sy < m.h)
                    sum += m.m[(size_t)sy * (size_t)m.w + (size_t)(sx - m.x)];
            }
            src.rot[src.index(x, y)] = (uint8_t)(sum / area);
        }
    dilate_coverage(src, grow, wide);
    glow_coverage(wide, reach, out, 0, reach);
}

const NowPlaying::GlowInk& NowPlaying::glow_mask(WordInk& w, size_t i)
{
    GlowInk& g = w.glows[i];
    const WordGlow& s = segs_[w.form][(size_t)(w.line + 1)].glows[i];
    const std::vector<GlyphRun>& runs = wrap_[w.form][(size_t)(w.line + 1)];
    if (g.made || s.row >= runs.size())
        return g;
    const RowInk& m = row_mask(w, s.row, runs[s.row]);
    if (!m.whole)
        return g;
    g.made = true;
    auto [x0, x1] = glow_span(runs[s.row], s);
    if (x1 <= x0)
        return g;
    int pad = glow_grow(w.form, 1) + glow_reach(w.form, 1);
    blur_ink(g.m, m, x0, x1, w.form, 1);
    g.x = x0 - pad;
    g.y = -m.up - pad;
    return g;
}

void NowPlaying::ink_span(Canvas& c, const RowInk& m, const WordSpan& s, int base)
{
    Rect cut = c.clip();
    int a = s.a * parts_.content >> 8, part = (s.dy & (kOne - 1)) >> (kFxBits - 8), y = base - m.up + (s.dy >> kFxBits);
    if (!part) {
        white_ink(c, m.m.data(), m.w, m.h, m.x, y, a);
        return;
    }
    int x0 = std::max({s.x0, m.x, cut.x0}), n = std::min({s.x1, m.x + m.w, cut.x1}) - x0;
    if (n <= 0)
        return;
    int from = std::max(0, cut.y0 - y), rows = std::min(m.h + 1, cut.y1 - y) - from;
    if (rows <= 0)
        return;
    mix_ink_.resize((size_t)n * (size_t)rows);
    for (int i = from; i < from + rows; i++) {
        const uint8_t* lower = i < m.h ? m.m.data() + (size_t)i * (size_t)m.w + (x0 - m.x) : nullptr;
        const uint8_t* upper = i > 0 ? m.m.data() + (size_t)(i - 1) * (size_t)m.w + (x0 - m.x) : nullptr;
        uint8_t* o = mix_ink_.data() + (size_t)(i - from) * (size_t)n;
        mix_rows(o, lower, upper, n, (uint32_t)part);
    }
    white_ink(c, mix_ink_.data(), n, rows, x0, y + from, a);
}

void NowPlaying::draw_words(Canvas& c, const Form& f, size_t row, const GlyphRun& r, int x64, int base, Rect clip,
                            int cap, int y0, int y1)
{
    clip.x1 = std::max(clip.x1, std::min(cap, clip.x1 + ((r.ink_right64 + 63) >> 6)));
    row_draws_.push_back({f.line, x64, r.width64, base, clip, r.is_plain, r.st.px, (r.ink_top64 + 63) >> 6,
                          (r.ink_bottom64 + 63) >> 6, y0, y1});
    row_spans(f, row, r, clip, spans_);
    const RowInk& m = row_mask(word_ink(f.line, wrap_form(f.big, f.role)), row, r);
    Rect keep = c.clip();
    bool ok = true;
    for (const WordSpan& s : spans_) {
        Rect box = Rect{s.x0, clip.y0, s.x1, clip.y1}.intersect(keep);
        if (!m.whole) {
            ok = row_ink(c, r, x64, base + fx_round(s.dy), s.a, box) && ok;
            continue;
        }
        c.set_clip(box);
        if (!box.empty())
            ink_span(c, m, s, base);
        c.set_clip(keep);
    }
    if (!ok)
        mark(kSiteDrawRow);
}

void NowPlaying::draw_glows(Canvas& c)
{
    for (const Form& f : forms_) {
        int form = wrap_form(f.big, f.role);
        const WordPlan* plan = word_plan(f.line, form);
        if (!plan || plan->glows.empty())
            continue;
        int64_t t = words_pos_ - lyrics_->lines[(size_t)f.line].ms;
        Ink ink(c, f.big ? InkRole::Plane : InkRole::Sub, kPartTitle, f.line);
        for (size_t i = 0; i < plan->glows.size(); i++) {
            const WordGlow& g = plan->glows[i];
            int a = alpha256(fx_mul(f.alpha, glow_level(g, t))) * parts_.content >> 8;
            if (a <= 0 || g.row >= f.rows)
                continue;
            const GlowInk& m = glow_mask(word_ink(f.line, form), i);
            if (m.m.rot.empty())
                continue;
            int base = form_pen(f.rest, f.top, (fx)g.row * f.pitch + form_mid(f.pitch, f.big));
            int y = base + m.y + fx_round(word_dy(t, g.rise_at, g.move, form));
            white_ink(c, m.m.rot.data(), m.m.w, m.m.h, m.x, y, a);
        }
    }
}

void NowPlaying::words_ahead()
{
    if (line_shown_ < 0 || !lyrics_)
        return;
    int count = (int)lyrics_->lines.size(), next = line_shown_ + 1;
    while (next < count && lyrics_->lines[(size_t)next].text.empty())
        next++;
    bool back = slide_at_ >= 0 || back_rides(line_shown_);
    inks_.erase(std::remove_if(inks_.begin(), inks_.end(),
                               [&](const WordInk& w) {
                                   return w.line < line_shown_ - back || w.line > next;
                               }),
                inks_.end());
    if (!player_ || !player_->playing())
        return;
    for (int form = 1; next < count && form < kWraps; form++) {
        if (!form_words(next, form))
            continue;
        if (!wrap_done_[form][(size_t)(next + 1)]) {
            wrapped(next, form);
            return;
        }
        const std::vector<GlyphRun>& runs = wrapped(next, form);
        WordInk& w = word_ink(next, form);
        for (size_t i = 0; i < w.rows.size(); i++)
            if (!w.rows[i].whole) {
                row_mask(w, i, runs[i]);
                return;
            }
        for (size_t i = 0; i < w.glows.size(); i++)
            if (!w.glows[i].made) {
                glow_mask(w, i);
                return;
            }
    }
}

bool NowPlaying::row_ink(Canvas& c, const GlyphRun& r, int x64, int base, int a, Rect clip)
{
    bool ok = true;
    Rect keep = c.clip();
    c.set_clip(clip.intersect(keep));
    if (!c.clip().empty() && !fonts_.draw(c, r, x64, base, kWhite, a * parts_.content >> 8))
        ok = false;
    c.set_clip(keep);
    return ok;
}

int64_t NowPlaying::seen_ahead() const
{
    return seen_ms_ * (int64_t)player_->applied_speed() / fa::kStretchUnity;
}

int64_t NowPlaying::sung_ms() const
{
    return song_track_ == player_->track() ? sung_ms_ : player_->position_ms();
}

int NowPlaying::lyric_index() const
{
    if (shot_line_ != kNoLyrics && !variant_ && lyrics_ && !lyr_hidden_ && lyrics_->track == shown_.track)
        return shot_line_;
    if (lyr_live_)
        return shown_.track == line_track_ ? line_shown_ : kNoLyrics;
    if (variant_ || !player_ || !lyrics_ || lyr_hidden_ || shown_.track == kNone || lyrics_->track != shown_.track ||
        player_->track() != shown_.track)
        return kNoLyrics;
    if (lyrics_->pending)
        return -1;
    return lyrics_->lines.empty() ? kNoLyrics : lrc_at(lyrics_->lines, sung_ms());
}

NowPlaying::PageMoving NowPlaying::page_moving(int64_t t) const
{
    PageMoving m;
    bool lines = lyrics_shown();
    if (!(held_view_.on && held_view_.land) || lyrics_shown())
        for (int i = 0; i < 3; i++)
            m.ring[i] = press_[i].moving(t);
    m.idle = idle_moving(t);
    m.look = press_[kMarkPress].moving(t) || press_[kBackPress].moving(t) || title_glow_.moving(t) ||
             (backdrop_runs(t) && bd_now(t) >= bd_fade_at_) || dim_moving(t);
    m.line = lines && !apart_ && lyr_moving(t);
    m.art = !lines && art_ramping(t);
    return m;
}

NowPlaying::PageKey NowPlaying::page_key(int64_t t, const PageKey* at_key) const
{
    PageKey k;
    k.track = shown_.track;
    k.view = variant_ ? 2 : !lyrics_shown() ? 0 : apart_ ? PageKey::kApart : 1;
    std::hash<std::string_view> h;
    auto mix = [](uint64_t a, uint64_t b) { return (a ^ b) * 1099511628211ull; };
    auto at = [t](bool moving) { return moving ? (uint64_t)t : 0; };
    PageMoving m = page_moving(t);
    const HeldView* hv = held_view_.on && held_view_.land ? &held_view_ : nullptr;
    const Drop* d = hv ? &hv->drop : kept_.text >= 0 ? &kept_.drop : nullptr;
    bool held = slide_held(t), sliding = drag_.live || drag_.d != 0 || slide_busy();
    auto view_key = [&](const Shown& s, const Drop& dr) {
        uint64_t v = mix(mix(mix(0, h(s.artist)), h(s.album_title)), h(s.title));
        for (int i = 0; i < laid_lines(); i++)
            v = mix(v, h(i ? s.later[(size_t)i - 1] : s.next));
        v = mix(mix(mix(v, (uint32_t)px(np_lay().title_y)), h(s.from)), variant_);
        drop_each(dr, [&](int n) { v = mix(v, (uint32_t)n); });
        return v;
    };
    k.strip_apart = strip_apart_;
    uint64_t idle = strip_apart_ ? 0 : (uint32_t)alpha256(idle_alpha(t));
    bool on[3] = {}, text[3] = {};
    const char* names[3] = {};
    ring_states(on, names, text);
    k.ring = mix(mix((uint32_t)(knob_shown(t) && !title_focus_ ? ring_ : -1), (uint64_t)svc_heart()),
                 (uint32_t)alpha256(hide_alpha(t)));
    for (int i = 0; i < 3; i++)
        k.ring = mix(mix(k.ring, h(names[i] ? names[i] : "")),
                     (ring_shown(i) ? 8 : 0) + (on[i] ? 4 : 0) + (text[i] ? 2 : 0) + at(m.ring[i]));
    if (k.view == 2)
        k.ring = mix(k.ring, phone_ && phone_->playing());
    k.status = mix((uint64_t)status_play(), idle);
    k.status = mix(k.status, battery_ ? battery_->key() : ~0u);
    k.status = mix(k.status, (bt_glyph_ && *bt_glyph_ ? 1 : 0) + (link_glyph_ && *link_glyph_ ? 2 : 0) +
                                 (percent_ && *percent_ ? 4 : 0) + (strip_dark(t) ? 8 : 0));
    k.status = mix(mix(k.status, wifi_glyph_ ? (uint32_t)*wifi_glyph_ : ~0u), volume_ ? (uint32_t)*volume_ : ~0u);
    k.status = mix(k.status, h(clock_ ? std::string_view(*clock_) : std::string_view()));
    if (hv && !lyrics_shown()) {
        k.ring = mix((uint32_t)hv->rest.ring_y, (uint32_t)alpha256(hide_alpha(t)));
        for (const RingLook& r : hv->rest.ring)
            k.ring = mix(mix(mix(k.ring, h(r.name ? r.name : "")), (uint64_t)(uint32_t)r.ra << 32 | (uint32_t)r.look),
                         (r.shown ? 8 : 0) + (r.focus ? 4 : 0) + (r.lit ? 2 : 0) + (r.text ? 1 : 0));
        const StatusSeen& st = hv->status;
        k.status = mix(mix(mix((uint64_t)st.play, idle), st.battery.key()), h(st.clock));
        k.status = mix(mix(mix(k.status, (uint32_t)st.wifi), (uint32_t)st.volume),
                       (st.bt ? 1 : 0) + (st.link ? 2 : 0) + (st.percent ? 4 : 0) + (st.dark ? 8 : 0));
    }
    if (strip_apart_)
        k.status = 0;
    const Shown& said = d ? (hv ? hv->shown : kept_.shown) : held ? held_ : shown_;
    k.look = mix(mix(view_key(said, d ? *d : drop_ref(said)),
                     (hv ? hv->rest.mark_on : held ? held_mark_ : mark_shown()) ? 1 : 0),
                 (uint64_t)title_glow_.key());
    if (d)
        k.look = mix(k.look, (uint32_t)(hv ? hv->rest.art_y : px(tok::npArtTop) + art_dy()));
    k.look = mix(mix(k.look, at(m.look)), bd_gen_);
    if (k.view == PageKey::kApart)
        return k;
    if (k.view == 1) {
        k.line = mix((uint64_t)(uint32_t)lyric_index() << 32 | (m.line ? (uint64_t)(uint32_t)t : 0), lyrics_rev_);
        k.words_pos = at_key ? at_key->words_pos : lyr_live_ ? words_pos_ : sung_ms_;
        k.words = words_seen(k.words_pos).key;
        if (at_key) {
            k.rows = at_key->rows;
            k.thumb = at_key->thumb;
        } else if (plain_cpu()) {
            k.rows = plain_reach();
            k.thumb = alpha256(fx_mul(tok::scrollbar_alpha, plain_fade_.at(t)));
        }
        return k;
    }
    if (at_key) {
        k.ticks = at_key->ticks;
    } else {
        Ticks s = hv ? hv->ticks : ticks_at(t);
        int64_t pos = 0, dur = 0;
        ticks_clock(t, pos, dur);
        Rect bar = bar_rect();
        int64_t q = fill_step(dur, std::max(1, bar.x1 - bar.x0));
        k.ticks = mix(mix(h(s.left), h(s.rem)), (uint64_t)(s.fill / q));
        k.ticks = mix(k.ticks, (uint64_t)(uint32_t)s.y * 4 + (s.on ? 2 : 0) + (s.wide ? 1 : 0));
    }
    k.art = mix(mix(tiles_.rev(), k.view == 2 ? art_gen_ : 0), at(m.art));
    k.art = mix(k.art, hv && hv->rest.glyph);
    k.art = mix(k.art, art_blank());
    k.slide = at(sliding);
    return k;
}

bool NowPlaying::words_laid() const
{
    return lyrics_ && line_track_ == shown_.track && wrap_track_ == lyrics_->track && wrap_shown_ == shown_.track &&
           slide_at_ < 0 && forms_line_ == line_shown_ && line_shown_ == lyric_index();
}

bool NowPlaying::words_whole() const
{
    if (!words_laid() || line_shown_ < 0)
        return false;
    size_t k = (size_t)line_shown_ + 1;
    for (int f = 1; f < kWraps; f++)
        if (form_words(line_shown_, f) && !wrap_done_[f][k])
            return false;
    return !back_rides(line_shown_) || wrap_done_[wrap_form(false, role_of(LrcRoleKind::Background))][k - 1];
}

Rect NowPlaying::mark_box() const
{
    Rect ar = art_rect();
    int s = std::max(2, px(tok::npRing)), cx = 0, cy = 0;
    mark_center(px(tok::npArtX), ar.y0, ar.x1 - ar.x0, px(slot_y(3)), cx, cy);
    return Rect{cx - s / 2 - 2, cy - s / 2 - 2, cx + s / 2 + 2, cy + s / 2 + 2}.intersect(kScreen);
}

int NowPlaying::page_band(const PageKey& a, const PageKey& b, Rect (&out)[3])
{
    out[0] = kScreen;
    if (a.track != b.track || a.view != b.view || a.look != b.look)
        return 1;
    Rect p[kParts];
    part_rects(p);
    Rect r;
    if (a.ticks != b.ticks)
        r = r.unite(ticks_rect());
    if (a.ring != b.ring && more_songs())
        r = r.unite(more_box(screen_drop()));
    if (a.ring != b.ring)
        r = r.unite(p[kPartShuffle]).unite(p[kPartRings]);
    Rect mark = a.ring != b.ring && hide_ && mark_on_ && !np_lay().column ? mark_box() : Rect{};
    Rect strip = a.status != b.status || a.strip_apart != b.strip_apart ? status_rect() : Rect{};
    if (a.art != b.art || a.slide != b.slide) {
        Scope scope(Fit::Kept, "np");
        int ax = px(tok::npArtX), ay = art_row_y(), side = art_row_side();
        r = r.unite(a.slide != b.slide ? Rect{0, ay, kPortraitW, ay + side} : Rect{ax, ay, ax + side, ay + side});
    }
    if (a.thumb != b.thumb)
        r = r.unite(plain_bar_.r).unite(plain_thumb_.r);
    if (a.line != b.line || a.rows != b.rows) {
        r = r.unite(lyric_band());
    } else if (a.words != b.words) {
        Rect band = lyric_band();
        Rect w = words_laid() ? words_rect(a.words_pos, b.words_pos).intersect(kScreen) : band;
        r = r.unite(w.empty() ? Rect{band.x0, band.y0, band.x0 + 1, band.y0 + 1} : w);
    }
    bool one = kQuadDim || a.line != b.line || a.art != b.art || a.slide != b.slide || (b.view == 1 && !words_whole());
    if (one) {
        r = r.unite(strip).unite(mark);
        strip = mark = {};
    }
    int n = 0;
    for (const Rect& u : {strip, r, mark})
        if (!u.empty())
            out[n++] = u;
    return std::max(n, 1);
}

int64_t NowPlaying::line_due(int64_t pos, int64_t seen_at, int64_t now) const
{
    if (!lyrics_shown() || lyr_live_ || !player_ || !player_->playing() || player_->position_held() ||
        lyric_index() == kNoLyrics)
        return -1;
    return lrc_due(lyrics_->lines, pos + seen_ahead(), seen_at, now);
}

const LrcRole* NowPlaying::lyric_role_at(int i, uint8_t role) const
{
    if (i < 0 || !role || !lyrics_ || i >= (int)lyrics_->lines.size())
        return nullptr;
    for (const LrcRole& r : lyrics_->lines[(size_t)i].roles)
        if (role_of(r.kind) == role && !r.text.empty())
            return &r;
    return nullptr;
}

const std::vector<LrcWord>* NowPlaying::form_words(int i, int form) const
{
    if (i < 0 || !form || !lyrics_ || i >= (int)lyrics_->lines.size() ||
        form == wrap_form(false, role_of(LrcRoleKind::Translation)))
        return nullptr;
    const LrcRole* r = form > 1 ? lyric_role_at(i, (uint8_t)(form - 1)) : nullptr;
    const std::vector<LrcWord>* w = r ? &r->words : form == 1 ? &lyrics_->lines[(size_t)i].words : nullptr;
    return w && !w->empty() ? w : nullptr;
}

int64_t NowPlaying::words_end(const std::vector<LrcWord>& words)
{
    int64_t e = 0;
    for (const LrcWord& w : words)
        e = std::max<int64_t>(e, std::max(w.ms, w.end));
    return e;
}

NowPlaying::WordTime NowPlaying::word_time(int line, int form, size_t i, int letters) const
{
    const std::vector<LrcWord>& w = *form_words(line, form);
    const LrcLine& l = lyrics_->lines[(size_t)line];
    bool back = form == wrap_form(false, role_of(LrcRoleKind::Background));
    int64_t next = (size_t)line + 1 < lyrics_->lines.size() ? lyrics_->lines[(size_t)line + 1].ms - l.ms : INT32_MAX;
    int64_t ms = w[i].ms, end = lrc_word_end(l, w, i, next, form > 1), n = std::max(1, letters);
    int64_t limit = i + 2 < w.size() ? w[i + 2].ms - ms : back ? INT32_MAX : next - ms;
    limit = std::max<int64_t>(1, limit);
    int64_t len = std::max(kWordLeastMs, end - ms);
    WordTime t;
    t.at = ms - kWordLeadMs;
    t.run = std::min({len, kWordSpreadMs, limit});
    int64_t each = std::clamp(t.run * 8 / (5 * n), kLetterLeastMs, kLetterMostMs);
    each = std::min(each, std::max<int64_t>(1, (limit + kWordLeadMs - t.run * (n - 1) / n) * 4 / 5));
    t.each = (int32_t)each;
    t.move = (int32_t)(each * 5 / 4);
    t.out = (int32_t)(end - kGlowLeadMs);
    t.held = (fx)std::clamp<int64_t>((len - kHeldFromMs) * kOne / kHeldFullMs, 0, kOne);
    return t;
}

const NowPlaying::WordPlan* NowPlaying::word_plan(int line, int form) const
{
    return form_words(line, form) && (size_t)(line + 1) < segs_[form].size() ? &segs_[form][(size_t)(line + 1)]
                                                                            : nullptr;
}

bool NowPlaying::back_rides(int line) const
{
    const std::vector<LrcWord>* w = form_words(line - 1, wrap_form(false, role_of(LrcRoleKind::Background)));
    return w && line < (int)lyrics_->lines.size() &&
           lyrics_->lines[(size_t)line - 1].ms + words_end(*w) > lyrics_->lines[(size_t)line].ms;
}

fx NowPlaying::back_alpha(int line) const
{
    const std::vector<LrcWord>* w = form_words(line, wrap_form(false, role_of(LrcRoleKind::Background)));
    if (!w || line >= line_shown_ || !back_rides(line + 1))
        return kOne;
    int64_t past = words_pos_ - lyrics_->lines[(size_t)line].ms - words_end(*w);
    return kOne - curve(Curve::Sine, progress(past, (int)kBackOutMs));
}

NowPlaying::WordsSeen NowPlaying::words_seen(int64_t pos) const
{
    WordsSeen s;
    if (!lyrics_shown() || line_shown_ < 0 || !lyrics_ || lyrics_->track != line_track_ ||
        line_shown_ >= (int)lyrics_->lines.size())
        return s;
    uint64_t begun = 0, done = 0;
    auto span = [&](int64_t from, int64_t len, bool letters) {
        if (pos < from) {
            s.next = std::min(s.next, from);
            if (letters)
                s.next_letter = std::min(s.next_letter, from);
        } else if (pos < from + len) {
            s.moving = true;
            s.letters = s.letters || letters;
        }
        begun += pos >= from;
        done += pos >= from + len;
    };
    auto rises = [&](int line, int form) {
        const WordPlan* p = word_plan(line, form);
        int64_t ms = p ? lyrics_->lines[(size_t)line].ms : 0;
        for (size_t i = 0; p && i < p->segs.size(); i++) {
            const WordSeg& g = p->segs[i];
            auto [at, len] = seg_span(g);
            span(ms + at, len, true);
        }
        for (size_t i = 0; p && i < p->glows.size(); i++)
            span(ms + p->glows[i].out, kGlowOutMs, false);
    };
    for (int f = 1; f < kWraps; f++)
        rises(line_shown_, f);
    if (back_rides(line_shown_)) {
        int form = wrap_form(false, role_of(LrcRoleKind::Background));
        rises(line_shown_ - 1, form);
        span(lyrics_->lines[(size_t)line_shown_ - 1].ms + words_end(*form_words(line_shown_ - 1, form)), kBackOutMs,
             true);
    }
    s.key = ((uint64_t)(uint32_t)line_shown_ << 32 | begun << 16 | done) + 1;
    if (s.moving)
        s.key = (s.key ^ (uint64_t)pos) * 1099511628211ull;
    return s;
}

void NowPlaying::follow_song(int64_t now)
{
    if (!player_)
        return;
    int64_t pos = player_->position_ms(), dt = now - song_at_, off = song_ms_ - pos;
    uint32_t track = player_->track();
    bool same = track == song_track_, on = player_->playing() && !player_->position_held();
    if (on && song_runs_ && same && dt >= 0 && dt <= kSongJumpMs && off <= kSongJumpMs && off >= -kSongJumpMs) {
        song_part_ += dt * (int64_t)player_->applied_speed();
        int64_t step = song_part_ / fa::kStretchUnity, ease = std::min(song_lead_, step / 8);
        song_part_ %= fa::kStretchUnity;
        song_lead_ -= ease;
        song_ms_ = std::max(song_ms_, std::clamp(song_ms_ + step - ease, pos, pos + kSongAheadMs));
        if (pos != song_pos_)
            song_least_ = std::min(song_least_, song_ms_ - pos);
        if (now >= song_turn_) {
            song_lead_ = song_least_;
            song_least_ = kSongAheadMs;
            song_turn_ = now + kSongTurnMs;
        }
    } else {
        if (!same || off < 0 || off > kSongAheadMs)
            song_ms_ = pos;
        if (!same || off < -kSongAheadMs || off > kSongAheadMs)
            sung_ms_ = pos;
        song_part_ = song_lead_ = 0;
        song_least_ = kSongAheadMs;
        song_turn_ = now + kSongTurnMs;
    }
    sung_ms_ = std::max(sung_ms_, song_ms_ + (on ? seen_ahead() : 0));
    song_runs_ = on;
    song_track_ = track;
    song_pos_ = pos;
    song_at_ = now;
}

bool NowPlaying::words_moving(int64_t ahead, bool letters) const
{
    if (!lyrics_shown() || lines_still() || !player_ || !player_->playing() || player_->position_held())
        return false;
    WordsSeen s = words_seen(sung_ms_);
    return letters ? s.letters || s.next_letter - sung_ms_ < ahead : s.moving || s.next - sung_ms_ < ahead;
}

bool NowPlaying::words_moved() const
{
    return lyrics_shown() && shown_.track == line_track_ && !lines_still() && player_ &&
           words_seen(sung_ms_).key != words_key_;
}

Rect NowPlaying::words_rect(int64_t from, int64_t to)
{
    if (from > to)
        std::swap(from, to);
    int x64 = to64(tok::edge), right64 = to64(tok::canvasW - tok::edge), cap = px(tok::scrollbar_x);
    Rect out;
    for (const Form& f : forms_) {
        int form = wrap_form(f.big, f.role), rise = word_rise(form);
        const WordPlan* plan = word_plan(f.line, form);
        if (!plan)
            continue;
        int64_t ms = lyrics_->lines[(size_t)f.line].ms, end = ms + words_end(*form_words(f.line, form));
        bool out_all = f.role && f.line < line_shown_ && to > end && from < end + kBackOutMs;
        auto moved = [&](int64_t at, int64_t len) { return out_all || (to > ms + at && from < ms + at + len); };
        const std::vector<GlyphRun>& runs = wrapped(f.line, form);
        const std::vector<WordSeg>& segs = plan->segs;
        auto base_of = [&](size_t row) {
            return form_pen(f.rest, f.top, (fx)row * f.pitch + form_mid(f.pitch, f.big));
        };
        auto kept = std::find_if(inks_.begin(), inks_.end(),
                                 [&](const WordInk& w) { return w.line == f.line && w.form == form; });
        size_t inked = SIZE_MAX;
        std::pair<int, int> ink;
        auto ink_of = [&](size_t row) {
            if (inked == row)
                return;
            const RowInk* m = kept != inks_.end() && row < kept->rows.size() ? &kept->rows[row] : nullptr;
            ink = m && m->whole ? std::pair{m->up, m->h - m->up} : run_ink(runs[row]);
            inked = row;
        };
        for (size_t i = 0; i < segs.size(); i++) {
            const WordSeg& s = segs[i];
            auto [at, len] = seg_span(s);
            if (s.row >= f.rows || s.row >= runs.size() || !moved(at, len))
                continue;
            const GlyphRun& r = runs[s.row];
            ink_of(s.row);
            int x = lyr_dir_ == Dir::Rtl ? right64 - r.width64 : x64, base = base_of(s.row);
            Rect k{(x + s.x0 + 32) >> 6, base - ink.first, (x + s.x1 + 32) >> 6, base + ink.second + rise};
            if (!i || segs[i - 1].row != s.row)
                k.x0 = f.clip.x0;
            if (i + 1 == segs.size() || segs[i + 1].row != s.row)
                k.x1 = std::max(f.clip.x1, std::min(cap, f.clip.x1 + ((r.ink_right64 + 63) >> 6)));
            out = out.unite(k.intersect(Rect{k.x0, f.clip.y0, k.x1, f.clip.y1}));
        }
        int reach = glow_grow(form, 1) + glow_reach(form, 1);
        for (const WordGlow& g : plan->glows) {
            if (g.row >= f.rows || g.row >= runs.size() || (!moved(g.at, g.each) && !moved(g.out, kGlowOutMs)))
                continue;
            const GlyphRun& r = runs[g.row];
            ink_of(g.row);
            int x = lyr_dir_ == Dir::Rtl ? right64 - r.width64 : x64, base = base_of(g.row);
            out = out.unite(Rect{((x + g.x0 + 32) >> 6) - reach, base - ink.first - reach,
                                 ((x + g.x1 + 32) >> 6) + reach, base + ink.second + rise + reach});
        }
    }
    return out;
}

int64_t NowPlaying::lyric_due(int64_t pos, int64_t seen_at, int64_t now) const
{
    int64_t due = line_due(pos, seen_at, now);
    if (!lyrics_shown() || lyr_live_ || !player_ || !player_->playing() || player_->position_held())
        return due;
    pos += seen_ahead();
    int64_t next = words_seen(pos).next;
    if (next == INT64_MAX || words_moving())
        return due;
    int64_t at = seen_at + std::max<int64_t>(1, next - pos);
    if (at <= now)
        at = at + kLrcWakeSlackMs > now ? at + kLrcWakeSlackMs : -1;
    return at < 0 ? due : due < 0 ? at : std::min(due, at);
}

int64_t NowPlaying::slide_due(int64_t pos, int64_t seen_at, int64_t now) const
{
    int64_t due = line_due(pos, seen_at, now);
    if (due < 0 || lyrics_->pending || shown_.track != line_track_ || lyrics_->track != slide_track_ ||
        lyrics_->crc_full != slide_crc_)
        return -1;
    int line = lrc_at(lyrics_->lines, pos + seen_ahead()) + 1;
    return line == line_shown_ + 1 && slide_len(line) >= ms(tok::motion_scroll) ? due : -1;
}

int64_t NowPlaying::slide_len(int line) const
{
    const std::vector<LrcLine>& v = lyrics_->lines;
    int64_t d = ms(tok::motion_lyricSlide);
    if (line + 1 < (int)v.size())
        d = std::min<int64_t>(d, v[(size_t)line + 1].ms - v[(size_t)line].ms);
    return d;
}

void NowPlaying::hold_lines(bool on, int64_t now)
{
    Scope scope(Fit::Kept, "np");
    lines_held_ = false;
    if (on) {
        step_lyrics(now);
        if (!plain_scroll_.moving())
            plain_.edge.fade.set(0);
    }
    lines_held_ = on;
}

void NowPlaying::step_lyrics(int64_t now)
{
    if (slide_at_ >= 0 && now - slide_at_ >= slide_d_)
        slide_at_ = -1;
    if (lines_still())
        return;
    bool fresh = shown_.track != line_track_;
    int line = lyric_index();
    if (!fresh && line == line_shown_)
        return;
    slide_at_ = -1;
    bool drawn = !fresh && lyrics_ && !lyrics_->pending && lyrics_->track == slide_track_ &&
                 lyrics_->crc_full == slide_crc_;
    if (drawn && line >= 0 && line == line_shown_ + 1) {
        const std::vector<LrcLine>& v = lyrics_->lines;
        int64_t stamp = v[(size_t)line].ms, late = std::max<int64_t>(0, sung_ms() - stamp);
        int64_t d = slide_len(line);
        if (d - late >= ms(tok::motion_scroll)) {
            slide_from_ = line_shown_;
            slide_at_ = now - late;
            slide_d_ = (int)d;
        }
    }
    line_track_ = shown_.track;
    line_shown_ = line;
}

const std::string& NowPlaying::lyric_text() const
{
    Scope scope(Fit::Kept, "np");
    if (!lyrics_shown() || line_shown_ < 0 || !lyrics_ || lyrics_->track != line_track_ || line_shown_ >= (int)lyrics_->lines.size())
        return kNoText;
    return lyrics_->lines[(size_t)line_shown_].text;
}

void NowPlaying::draw_mark(Canvas& c, int cx, int cy, fx press, fx level)
{
    int a = alpha256(fx_mul(tok::npOffAlpha, level)) * parts_.content >> 8;
    if (a <= 0)
        return;
    Ink ink(c, np_lay().column ? InkRole::Row : InkRole::Plane, np_lay().column ? kPartRings : kPartArt);
    int s = std::max(2, px(tok::npRing));
    draw_centered(c, glyphs_.ring(s, std::max(1, px(tok::npRingStroke)), press), cx, cy, kWhite, a);
    draw_mic(c, glyphs_, s / 2, cx, cy, a, press);
}

bool NowPlaying::mark_hit(fx x, fx y, int64_t now) const
{
    if (!mark_live_ || !(slide_held(now) ? held_mark_ : mark_shown()))
        return false;
    if (np_lay().column)
        return x >= np_lay().slot_x0 && x < tok::canvasW && y >= slot_edge(3) && y < slot_edge(4);
    fx half = tok::npMarkHit / 2, mx = 0, my = 0, cut = np_lay().mark_art * cut_du();
    mark_tap(mx, my);
    return x >= std::max(mx - half, np_lay().art_x + np_lay().art - cut) && x < std::min(mx + half, tok::canvasW) &&
           y >= my - half && y < my + half;
}

bool NowPlaying::art_hit(fx x, fx y) const
{
    fx top = np_lay().art_top + art_du(), side = np_lay().art - cut_du();
    return x >= np_lay().art_x && x < np_lay().art_x + side && y >= top && y < top + side;
}

void NowPlaying::mark_tap(fx& x, fx& y) const
{
    fx cut = np_lay().mark_art * cut_du();
    x = np_lay().mark_x - cut;
    y = slot_y(3) + np_lay().mark_art * art_du() - cut;
}

void NowPlaying::art_tap(fx& x, fx& y) const
{
    fx half = (np_lay().art - cut_du()) / 2;
    x = np_lay().art_x + half;
    y = np_lay().art_top + art_du() + half;
}

void NowPlaying::set_lyrics_mode(bool on)
{
    Scope scope(Fit::Kept, "np");
    if (on == lyrics_mode_)
        return;
    lyrics_mode_ = on;
    settle_presses();
    line_track_ = kNone;
    slide_at_ = -1;
    title_focus_ = false;
    if (kQuadDim)
        land_kept(true, false);
    lyric_reset();
    mark(kSiteLyricsMode);
}

void NowPlaying::lyric_reset()
{
    if (!kQuadDim)
        return;
    lyr_draws_.clear();
    sheet_marks();
    plain_.live = lyr_short_ = false;
    plain_.cold = true;
    plain_scroll_.stop();
    plain_.edge.fade.set(0);
    plain_.edge.cut = false;
    lyr_gate_ = LyrGate::Ask;
    lyr_wait_at_ = -1;
    lyric_in_end();
}

bool NowPlaying::has_lyrics() const
{
    return lyrics_ && !lyr_hidden_ && lyrics_->track == shown_.track && !lyrics_->pending &&
           (!lyrics_->lines.empty() || !lyrics_->plain.empty());
}

fx NowPlaying::lyrics_bottom(fx pitch) const
{
    fx room = lyric_end() - np_lay().lyric_top;
    return np_lay().lyric_top + room / pitch * pitch;
}

void NowPlaying::draw_lyrics(Canvas& c, int64_t now)
{
    LyrView v = lyric_layout(now);
    lyr_raster_ = lyr_raster_ || !twin_;
    if (v == LyrView::Column) {
        paint_column(c);
        if (kQuadDim)
            inks_.clear();
        else
            words_ahead();
    } else if (v == LyrView::Plain) {
        paint_plain(c);
    }
}

NowPlaying::LyrView NowPlaying::lyric_layout(int64_t now)
{
    step_lyrics(now);
    row_draws_.clear();
    return lyric_view(now);
}

NowPlaying::LyrView NowPlaying::lyric_view(int64_t now)
{
    slide_track_ = kNone;
    forms_.clear();
    forms_line_ = kNoLyrics;
    forms_key_ = FormKey();
    plain_rows_.clear();
    if (!lines_still() && player_) {
        words_pos_ = sung_ms_;
        words_key_ = words_seen(words_pos_).key;
    }
    if (lyrics_ && lyrics_->track == shown_.track && lyrics_->pending)
        return LyrView::None;
    if (line_shown_ == kNoLyrics && has_lyrics()) {
        plain_layout(now);
        return LyrView::Plain;
    }
    int line = line_shown_;
    if (line != kNoLyrics && (!lyrics_ || lyrics_->track != shown_.track || line >= (int)lyrics_->lines.size()))
        return LyrView::None;
    if (line != kNoLyrics) {
        slide_track_ = lyrics_->track;
        slide_crc_ = lyrics_->crc_full;
    }
    bool slide = slide_at_ >= 0 && line >= 0;
    fx p = slide ? curve(Curve::ExpOut6, progress(now - slide_at_, slide_d_)) : kOne;
    int wraps = wraps_;
    column_layout(slide ? slide_from_ : line, line, p);
    if (!lines_held_ && player_)
        words_key_ = words_seen(words_pos_).key;
    forms_line_ = slide ? kNoLyrics : line;
    if (!slide && line >= 0 && wraps == wraps_ && !back_rides(line))
        forms_key_ = form_key();
    return LyrView::Column;
}

NowPlaying::FormKey NowPlaying::form_key() const
{
    FormKey k;
    k.lyrics = lyrics_;
    k.size = &sz();
    k.lay = &np_lay();
    k.track = shown_.track;
    k.rev = lyrics_rev_;
    k.line = line_shown_;
    k.wraps = wraps_;
    k.end = lyric_end();
    k.room = lyric_room();
    k.dir = lyr_dir_;
    return k;
}

bool NowPlaying::forms_kept() const
{
    return forms_key_.lyrics && forms_key_ == form_key() && slide_at_ < 0 && lyr_text_ == sheet_gen_ &&
           lyr_line_ == line_shown_ && lyr_track_ == shown_.track && !plain_.live && !lyrics_->pending &&
           !back_rides(line_shown_);
}

void NowPlaying::words_lay(int64_t now)
{
    words_pos_ = sung_ms_;
    words_key_ = words_seen(words_pos_).key;
    lyric_draws(now);
}

void NowPlaying::word_segs(int line, int form, const std::string& text, WordPlan& out)
{
    struct Part : LetterSpan {
        int i;
        uint16_t word;
    };
    out.segs.clear();
    out.glows.clear();
    const std::vector<LrcWord>& words = *form_words(line, form);
    const std::vector<GlyphRun>& runs = wrap_[form][(size_t)(line + 1)];
    std::vector<std::pair<uint32_t, uint16_t>> at(words.size());
    for (size_t i = 0; i < words.size(); i++)
        at[i] = {words[i].byte, (uint16_t)i};
    std::sort(at.begin(), at.end());
    auto word = [&](size_t b) {
        auto it = std::upper_bound(at.begin(), at.end(), b, [](size_t v, const auto& x) { return v < x.first; });
        return it == at.begin() ? it->second : std::prev(it)->second;
    };
    std::vector<std::vector<Part>> rows(runs.size());
    std::vector<std::vector<uint32_t>> bytes(words.size());
    std::vector<uint8_t> joined(words.size());
    std::vector<LetterSpan> spans;
    for (size_t i = 0; i < runs.size(); i++) {
        const GlyphRun& r = runs[i];
        std::vector<Part>& v = rows[i];
        row_letters(fonts_, r, letters_, spans);
        for (const LetterSpan& s : spans)
            v.push_back({s, 0, word(s.byte)});
        for (size_t k = 0; k < v.size(); k++) {
            if (v[k].right <= v[k].left)
                continue;
            bytes[v[k].word].push_back(v[k].byte);
            if (v[k].byte < text.size()) {
                const char* s = text.data() + v[k].byte;
                joined[v[k].word] |= joins_letters(utf8_next(s, text.data() + text.size()));
            }
        }
    }
    std::vector<WordTime> times(words.size());
    std::vector<int> group(words.size(), INT_MAX), count(words.size(), 1), lead(words.size());
    for (size_t i = 0; i < words.size(); i++) {
        std::vector<uint32_t>& b = bytes[i];
        std::sort(b.begin(), b.end());
        b.erase(std::unique(b.begin(), b.end()), b.end());
        count[i] = joined[i] ? 1 : std::max(1, (int)b.size());
        times[i] = word_time(line, form, i, count[i]);
        int64_t step = (form > 1 ? kSmallStepMs : kLetterStepMs) * count[i];
        if (!joined[i])
            group[i] = (int)((step + times[i].run - 1) / times[i].run);
        lead[i] = joined[i] && i > 0 && joined[i - 1] && words[i - 1].joins ? lead[i - 1] : (int)i;
    }
    std::vector<int> from;
    for (size_t i = 0; i < runs.size(); i++) {
        int last = 0, right = 0;
        for (Part& p : rows[i]) {
            const std::vector<uint32_t>& b = bytes[p.word];
            const WordTime& t = times[p.word];
            bool blank = p.right <= p.left;
            p.i = blank || joined[p.word] ? 0 : (int)(std::lower_bound(b.begin(), b.end(), p.byte) - b.begin());
            int g = p.i / group[p.word];
            bool next = !out.segs.empty() && out.segs.back().row == i, same = next && out.segs.back().word == p.word;
            bool meets = next && !blank && right - p.left > kInkOver64;
            if (same && (blank || g == last || meets)) {
                out.segs.back().x1 = p.x1;
                from.back() = std::max(from.back(), blank ? -1 : 0);
                right = std::max(right, p.right);
                continue;
            }
            int k = g * std::min(group[p.word], count[p.word]);
            const WordTime& up = times[(size_t)lead[p.word]];
            WordSeg s;
            s.row = (uint16_t)i;
            s.word = p.word;
            s.x0 = p.x0;
            s.x1 = p.x1;
            if (next && !blank)
                s.x0 = out.segs.back().x1 = std::max(out.segs.back().x0, (right + p.left) / 2);
            s.at = (int32_t)(t.at + t.run * k / count[p.word]);
            s.each = t.each;
            s.rise_at = joined[p.word] ? (int32_t)up.at : s.at;
            s.move = joined[p.word] ? up.move : t.move;
            if (meets) {
                s.rise_at = out.segs.back().rise_at;
                s.move = out.segs.back().move;
            }
            out.segs.push_back(s);
            from.push_back(blank ? -1 : k);
            last = g;
            right = p.right;
        }
    }
    int cell = -1;
    uint16_t row = 0, of = 0;
    for (size_t i = 0; i < out.segs.size(); i++) {
        const WordSeg& s = out.segs[i];
        const WordTime& t = times[s.word];
        if (t.held <= 0 || from[i] < 0) {
            cell = -1;
            continue;
        }
        int cells = form > 1 ? 1 : std::min(kGlowCells, count[s.word]), k = from[i] * cells / count[s.word];
        if (cell == k && row == s.row && of == s.word) {
            WordGlow& g = out.glows.back();
            int32_t end = std::max(g.at + g.each, s.at + s.each);
            g.at = std::min(g.at, s.at);
            g.each = end - g.at;
            g.x1 = s.x1;
            continue;
        }
        cell = k;
        row = s.row;
        of = s.word;
        WordGlow g;
        g.row = s.row;
        g.x0 = s.x0;
        g.x1 = s.x1;
        g.at = s.at;
        g.each = s.each;
        g.rise_at = s.rise_at;
        g.move = s.move;
        g.out = t.out;
        g.top = fx_mul(fx_mul(kGlowTop, t.held), form > 1 ? kGlowSmall : kOne);
        out.glows.push_back(g);
    }
}

std::vector<GlyphRun> NowPlaying::credit_runs()
{
    TextStyle st = lyric_role(false).style();
    int w64 = to64(tok::canvasW - tok::edge - np_lay().lyric_x);
    std::string s = credit_words(lyrics_->credit);
    std::vector<GlyphRun> out = wrap_runs(fonts_, st, s, Dir::Ltr, w64, kCreditRows + 1);
    if (out.size() <= kCreditRows)
        return out;
    const GlyphRun& last = out[kCreditRows - 1];
    size_t from = last.is_plain ? last.at : s.size();
    for (const GlyphRun::G& g : last.g)
        from = std::min<size_t>(from, last.at + g.byte);
    std::string cut = ellipsis_cut(fonts_, st, *fonts_.layout(st, s, Dir::Ltr), s, from, w64);
    out.resize(kCreditRows - 1);
    for (GlyphRun& r : wrap_runs(fonts_, st, cut, Dir::Ltr, INT_MAX, 1))
        out.push_back(std::move(r));
    return out;
}

const std::vector<GlyphRun>& NowPlaying::wrapped(int i, int form)
{
    bool big = form == 1;
    const SizeTable& s = sz();
    uint32_t track = lyrics_ ? lyrics_->track : kNone;
    if (wrap_track_ != track || wrap_size_ != &s || wrap_shown_ != shown_.track) {
        size_t n = lyrics_ ? (size_t)lyric_count(false) + 1 : 1;
        for (auto& v : wrap_)
            v.assign(n, {});
        for (auto& v : wrap_done_)
            v.assign(n, 0);
        for (auto& v : segs_)
            v.assign(n, {});
        wrap_track_ = track;
        wrap_size_ = &s;
        inks_.clear();
        wrap_shown_ = shown_.track;
    }
    if (i < 0 && !big && wrap_next_ != shown_.next) {
        wrap_next_ = shown_.next;
        wrap_done_[0][0] = 0;
    }
    if (i < 0 && big && wrap_title_ != shown_.title) {
        wrap_title_ = shown_.title;
        wrap_done_[1][0] = 0;
    }
    size_t k = (size_t)(i + 1);
    std::vector<GlyphRun>& out = wrap_[form][k];
    if (!wrap_done_[form][k]) {
        const LrcRole* role = form > 1 ? lyric_role_at(i, (uint8_t)(form - 1)) : nullptr;
        bool credit = credit_at(i);
        const std::string& t = i < 0      ? (big ? shown_.title : shown_.next)
                               : credit   ? kNoText
                               : form < 2 ? lyrics_->lines[(size_t)i].text
                               : role     ? role->text
                                          : kNoText;
        TextStyle st = lyric_role(big).style();
        bool sung = i >= 0 && !credit &&
                    (form < 2 ? !lyrics_->lines[(size_t)i].words.empty() : role && !role->words.empty());
        if (credit) {
            out = credit_runs();
        } else if (i < 0) {
            out = wrap_runs(fonts_, st,
                            one_line(fonts_, st, t, to64(np_lay().text_right - np_lay().lyric_x)), Dir::Auto,
                            INT_MAX, 1);
            for (GlyphRun& r : out)
                r.ink_right64 = 0;
        } else {
            bool told = role && (role->line || role->kind == LrcRoleKind::Translation);
            out = wrap_runs(fonts_, st, t, lyric_line_dir(t, lyr_dir_),
                            to64(tok::canvasW - tok::edge - np_lay().lyric_x),
                            form < 2 ? SIZE_MAX
                            : told   ? kTellRows
                                     : kRoleRows,
                            sung ? kRowTurns : INT_MAX);
        }
        wrap_done_[form][k] = std::all_of(out.begin(), out.end(), [](const GlyphRun& r) { return r.complete; });
        if (!out.empty())
            top_ink(out[0]);
        if (form_words(i, form)) {
            word_segs(i, form, t, segs_[form][k]);
            inks_.erase(std::remove_if(inks_.begin(), inks_.end(),
                                       [&](const WordInk& w) { return w.line == i && w.form == form; }),
                        inks_.end());
        }
        wraps_++;
    }
    return out;
}

fx NowPlaying::lyric_blocks(int line, std::vector<LyricBlock>& out)
{
    out.clear();
    const SizeTable& s = sz();
    fx cp = s.npLyricPitch, np = s.npNextPitch;
    bool none = line == kNoLyrics || !lyrics_, blank = !none && line < 0;
    size_t cur_n = blank ? 1 : std::max<size_t>(wrapped(none ? -1 : line, true).size(), 1);
    auto next_index = [&](int& i) -> int {
        if (none)
            return i++ == 0 && !shown_.next.empty() ? -1 : -2;
        while (i < (int)lyrics_->lines.size()) {
            int k = i++;
            if (!lyrics_->lines[(size_t)k].text.empty())
                return k;
        }
        return -2;
    };
    fx top = np_lay().lyric_top, bottom = lyric_end(), room = bottom - top;
    cur_n = std::min(cur_n, (size_t)(room / cp));
    fx used = (fx)cur_n * cp;
    int under[kLyrRoles] = {}, ride = 0;
    constexpr LrcRoleKind kUnder[kLyrRoles] = {LrcRoleKind::Translit, LrcRoleKind::Background,
                                               LrcRoleKind::Translation};
    if (!none && !blank) {
        for (int k = 0; k < kLyrRoles; k++)
            if (lyric_role_at(line, role_of(kUnder[k])))
                under[k] = (int)wrapped(line, wrap_form(false, role_of(kUnder[k]))).size();
        if (back_rides(line))
            ride = (int)wrapped(line - 1, wrap_form(false, role_of(LrcRoleKind::Background))).size();
        for (int least : {(int)kRoleRows, 0})
            for (int* n : {&under[2], &ride, &under[1], &under[0]})
                if (used + (fx)(under[0] + under[1] + under[2] + ride) * np > room)
                    *n = std::min(*n, least);
        used += (fx)(under[0] + under[1] + under[2] + ride) * np;
    }
    int prev_n = !none && line >= 1 ? (int)wrapped(line - 1, false).size() : 0;
    int after = none ? 0 : line + 1, probe = after;
    bool more = next_index(probe) != -2;
    fx slot = top;
    if (prev_n && used + (fx)prev_n * np + (more ? np : 0) <= room) {
        out.push_back({line - 1, false, slot, prev_n, np, std::min<fx>(tok::alpha_low, rest_alpha())});
        slot += (fx)prev_n * np;
    }
    if (ride) {
        out.push_back({line - 1, false, slot, ride, np, kOne, false, role_of(LrcRoleKind::Background)});
        slot += (fx)ride * np;
    }
    if (cur_n) {
        out.push_back({none ? -1 : line, true, slot, (int)cur_n, cp, blank ? 0 : s.npLyric.alpha, blank});
        slot += (fx)cur_n * cp;
    }
    for (int k = 0; k < kLyrRoles; k++)
        if (under[k]) {
            uint8_t role = role_of(kUnder[k]);
            bool sung = form_words(line, wrap_form(false, role)) != nullptr;
            out.push_back({line, false, slot, under[k], np, sung ? kOne : s.npPlainAlbum.alpha, false, role});
            slot += (fx)under[k] * np;
        }
    int i = after;
    while (slot + np <= bottom) {
        int k = next_index(i);
        if (k == -2)
            break;
        LyricBlock b{k, false, slot, (int)wrapped(k, false).size(), np, rest_alpha()};
        out.push_back(b);
        int fit = std::min(b.rows, (int)((bottom - slot) / np));
        if (fit < b.rows)
            return slot + (fx)fit * np;
        slot += (fx)b.rows * np;
    }
    if (!none && lyrics_->credit.on() && slot + 2 * np <= bottom) {
        int k = (int)lyrics_->lines.size(), n = (int)wrapped(k, false).size();
        if (n && slot + (fx)(n + 1) * np <= bottom) {
            out.push_back({k, false, slot + np, n, np, tok::alpha_low});
            slot += (fx)(n + 1) * np;
        }
    }
    return slot;
}

void NowPlaying::pair_blocks(std::vector<LyricBlock>& a, const std::vector<LyricBlock>& b)
{
    const SizeTable& s = sz();
    int most = (int)((np_lay().lyric_bottom - np_lay().lyric_top) / s.npNextPitch);
    auto off = [&](int line) {
        return LyricBlock{line, false, 0, std::min((int)wrapped(line, false).size(), most), s.npNextPitch, 0};
    };
    auto in = [](const std::vector<LyricBlock>& v, int line) {
        for (const LyricBlock& x : v)
            if (x.line == line && !x.role)
                return true;
        return false;
    };
    auto gap = [&](int line) { return credit_at(line) ? s.npNextPitch : 0; };
    if (a.empty())
        return;
    auto lead = std::find_if(a.begin(), a.end(), [](const LyricBlock& x) { return !x.role; });
    if (lead == a.end())
        return;
    int first = lead->line, last = a.back().line;
    for (int i = (int)b.size() - 1; i >= 0; i--)
        if (!b[(size_t)i].blank && !b[(size_t)i].role && b[(size_t)i].line < first && !in(a, b[(size_t)i].line)) {
            LyricBlock v = off(b[(size_t)i].line);
            v.top = a.front().top - (fx)v.rows * v.pitch;
            a.insert(a.begin(), v);
        }
    for (const LyricBlock& x : b)
        if (!x.role && x.line > last && !in(a, x.line)) {
            LyricBlock v = off(x.line);
            v.top = a.back().top + (fx)a.back().rows * a.back().pitch + gap(x.line);
            a.push_back(v);
        }
    for (const LyricBlock& x : b)
        if (!x.role && x.line > first && x.line < last && !in(a, x.line) && wrapped(x.line, false).empty()) {
            auto at = std::find_if(a.begin(), a.end(), [&](const LyricBlock& y) { return y.line > x.line; });
            LyricBlock v = off(x.line);
            v.top = at->top - gap(at->line);
            a.insert(at, v);
        }
}

void NowPlaying::column_layout(int from, int to, fx p)
{
    std::vector<LyricBlock>& a = col_a_;
    std::vector<LyricBlock>& b = col_b_;
    fx vis_b = lyric_blocks(to, b), vis_a = vis_b;
    if (from != to) {
        vis_a = lyric_blocks(from, a);
        pair_blocks(a, b);
        pair_blocks(b, a);
    }
    auto same = [](const LyricBlock& x, const LyricBlock& y) { return x.line == y.line && x.role == y.role; };
    auto find = [&](const std::vector<LyricBlock>& v, const LyricBlock& k) -> const LyricBlock* {
        for (const LyricBlock& x : v)
            if (same(x, k))
                return &x;
        return nullptr;
    };
    auto edge = [](fx u) { return (int)((to_px(u) + kOne - 1) >> kFxBits); };
    col_rows_.clear();
    forms_.clear();
    std::vector<ColumnDraw>& ds = col_draws_;
    ds.clear();
    auto drawn = [&](const LyricBlock& k) -> const ColumnDraw* {
        for (const ColumnDraw& d : ds)
            if ((d.fa && same(*d.fa, k)) || (d.fb && same(*d.fb, k)))
                return &d;
        return nullptr;
    };
    auto height = [](const LyricBlock& x) { return (fx)x.rows * x.pitch; };
    fx half = kOne / 2;
    if (from == to) {
        for (const LyricBlock& x : b)
            ds.push_back({&x, &x, x.top, height(x)});
    } else {
        for (const LyricBlock& x : a)
            if (const LyricBlock* y = find(b, x))
                ds.push_back({&x, y, fx_lerp(x.top, y->top, p), fx_lerp(height(x), height(*y), p)});
        ColumnDraw *in = nullptr, *nx = nullptr;
        fx in_top = 0, lim = lyric_end();
        for (ColumnDraw& d : ds)
            if (d.fa && d.fb && d.fb->line == to && !d.fb->role)
                in = &d;
            else if (d.fa && d.fb && d.fb->line > to && !nx)
                nx = &d;
        if (in) {
            in->cut = true;
            if (nx && nx->fb->top > nx->fa->top) {
                fx rise = fx_lerp(in->fa->top, in->fb->top, half) - in->fb->top;
                for (ColumnDraw& d : ds)
                    if (d.fa && d.fb && d.fb->line > to) {
                        const LyricBlock& k = p < half ? *d.fa : *d.fb;
                        d.side = p < half ? 1 : 2;
                        d.h = height(k);
                        d.top = k.top + in->top - (p < half ? in->fa->top : in->fb->top);
                        d.cut = p < half ? edge(k.top + d.h) > edge(vis_a) : edge(k.top + rise + d.h) > edge(vis_b);
                    }
            }
            lim = nx ? nx->top : lyric_end();
            in->h = std::min(in->top + height(p < half ? *in->fa : *in->fb), lim) - in->top;
            in_top = in->top - in->fb->top;
        }
        bool led = in != nullptr;
        for (int i = (int)a.size() - 1; i >= 0; i--) {
            const LyricBlock& x = a[(size_t)i];
            if (find(b, x))
                continue;
            fx h = fx_mul(height(x), kOne - p), top = x.top;
            if (i + 1 < (int)a.size())
                top = drawn(a[(size_t)i + 1])->top - h;
            ds.push_back({&x, nullptr, top, h});
        }
        for (size_t i = 0; i < b.size(); i++) {
            const LyricBlock& y = b[i];
            if (find(a, y))
                continue;
            if (y.role && y.line == to && led) {
                fx top = y.top + in_top, h = std::max<fx>(0, std::min(top + height(y), lim) - top);
                ds.push_back({nullptr, &y, top, h, 0, h < height(y)});
                continue;
            }
            fx top = y.top;
            if (i > 0) {
                const ColumnDraw* r = drawn(b[i - 1]);
                top = r->top + r->h + (y.top - (b[i - 1].top + height(b[i - 1])));
            }
            ds.push_back({nullptr, &y, top, fx_mul(height(y), p)});
        }
    }
    col_bottom_ = std::max(vis_a, vis_b);
    int col_y0 = edge(tok::npTextTop), col_y1 = edge(col_bottom_), room_y1 = edge(lyric_room());
    int room_y0 = std::min(col_y0, lyric_band().y0);
    auto rows = [&](const LyricBlock& k, int least = 0) {
        const std::vector<GlyphRun>& w = wrapped(k.line, wrap_form(k.big, k.role));
        return k.big || k.role ? std::min(w.size(), (size_t)std::max(k.rows, least)) : w.size();
    };
    auto form = [&](const LyricBlock& k, fx top, fx alpha, Rect clip, int least = 0) {
        if (k.role == role_of(LrcRoleKind::Background))
            alpha = fx_mul(alpha, back_alpha(k.line));
        int as = wrap_form(k.big, k.role);
        if (form_words(k.line, as))
            clip.y1 = std::min(room_y1, clip.y1 + word_rise(as));
        forms_.push_back({k.line, k.big, k.top, top, (int)rows(k, least), k.pitch, alpha, clip, k.role});
    };
    auto grow = [&](const LyricBlock& k, const ColumnDraw& d, int& y0, int& y1) {
        const std::vector<GlyphRun>& w = wrapped(k.line, wrap_form(k.big, k.role));
        size_t n = rows(k);
        if (!n)
            return;
        fx m = form_mid(k.pitch, k.big);
        if ((edge(d.top) >= col_y0 || edge(d.top + d.h) > col_y0) && edge(d.top) < col_y1)
            y0 = std::max(room_y0, std::min(y0, form_pen(k.top, std::max<fx>(d.top, tok::npTextTop), m) -
                                                    ((w[0].ink_top64 + 63) >> 6)));
        if (!d.cut && d.h == height(k) && edge(d.top + d.h) <= col_y1 && (!d.fa || d.fa->alpha > 0)) {
            int tail = form_pen(k.top, d.top, (fx)(n - 1) * k.pitch + m) + ((w[n - 1].ink_bottom64 + 63) >> 6);
            y1 = std::max(y1, std::min(room_y1, tail));
        }
    };
    auto shown = [&](fx alpha) { return alpha256(alpha) > 0; };
    for (const ColumnDraw& d : ds) {
        bool change = d.fa && d.fb && d.fa->big != d.fb->big, swap = change || d.side;
        int line = (d.fb ? d.fb : d.fa)->line;
        fx ao = 0, an = 0;
        const LyricBlock* fo = nullptr;
        const LyricBlock* fn = nullptr;
        int side = 2;
        if (d.fa && d.fb && !swap) {
            an = fx_lerp(d.fa->alpha, d.fb->alpha, p);
            fn = d.fb;
            side = 0;
        } else if (swap) {
            ao = p < half ? fx_mul(d.fa->alpha, kOne - 2 * p) : 0;
            an = p < half ? 0 : fx_mul(d.fb->alpha, 2 * p - kOne);
            fo = d.fa;
            fn = d.fb;
        } else if (d.fa) {
            ao = fx_mul(d.fa->alpha, d.fa->role ? std::max<fx>(0, kOne - 2 * p) : kOne - p);
            fo = d.fa;
        } else {
            bool with = d.fb->role && d.fb->line == to;
            fx up = p;
            if (with)
                up = std::clamp<fx>(kOne - (height(*d.fb) - d.h) / kRoleClearDu, 0, std::max<fx>(0, 2 * p - kOne));
            an = fx_mul(d.fb->alpha, up);
            fn = d.fb;
        }
        int y0 = std::max(col_y0, edge(d.top)), y1 = std::max(y0, std::min(col_y1, edge(d.top + d.h)));
        if (fo && shown(ao))
            grow(*fo, d, y0, y1);
        if (fn && shown(an))
            grow(*fn, d, y0, y1);
        Rect clip{px(tok::edge), y0, px(line < 0 ? np_lay().text_right : tok::canvasW - tok::edge), y1};
        if (fo && shown(ao)) {
            form(*fo, d.top, ao, clip);
            col_rows_.push_back({line, y0, y1, d.top, d.h, ao, an, change, 1});
        }
        if (fn && shown(an)) {
            form(*fn, d.top, an, clip, side ? 0 : d.fa->rows);
            col_rows_.push_back({line, y0, y1, d.top, d.h, ao, an, change, side});
        }
    }
}

int NowPlaying::form_pen(fx rest, fx top, fx y) { return px(top - rest) + px(rest + y); }

fx NowPlaying::form_mid(fx pitch, bool big) { return (pitch + fx_mul(tok::capHeight, lyric_role(big).size)) / 2; }

const NowPlaying::Sheet* NowPlaying::sheet_at(uint16_t id) const
{
    static_assert(kNpLyrs == 2 * kSheets + 1, "a layer id for every sheet and the plain text");
    int k = (int)id - kNpLyr0;
    if (k < 0 || k >= 2 * kSheets)
        return nullptr;
    const Sheet& s = sheets_[k / kSheets][k % kSheets];
    return s.ver ? &s : nullptr;
}

int NowPlaying::sheet_of(int line, bool big, int* entry) const
{
    int at = -1;
    for (int i = 0; i < kSheets; i++) {
        const Sheet& s = sheets_[big][i];
        if (!s.ver || s.text != sheet_gen_)
            continue;
        for (size_t k = 0; k < s.entries.size(); k++) {
            const SheetEntry& e = s.entries[k];
            if (e.line != line || e.kind || (at >= 0 && !e.whole))
                continue;
            at = i;
            if (entry)
                *entry = (int)k;
            if (e.whole)
                return at;
        }
    }
    return at;
}

bool NowPlaying::timed() const
{
    return lyrics_ && lyrics_->track == shown_.track && !lyrics_->pending && !lyr_hidden_ && !lyrics_->lines.empty();
}

void NowPlaying::sheet_text()
{
    SheetText t;
    t.track = shown_.track;
    t.dir = lyr_dir_;
    t.size = &sz();
    if (timed()) {
        t.lyrics = lyrics_->track;
        t.rev = lyrics_rev_;
    } else {
        t.title = shown_.title;
        t.next = shown_.next;
    }
    if (t == sheet_text_)
        return;
    sheet_text_ = std::move(t);
    sheet_gen_++;
    sheet_ask_at_[0] = sheet_ask_at_[1] = -1;
}

std::pair<int, int> NowPlaying::run_ink(const GlyphRun& r)
{
    if (!r.is_plain)
        return {std::max(r.up, (r.ink_top64 + 63) >> 6), std::max(r.down, (r.ink_bottom64 + 63) >> 6)};
    int top = 0, bottom = 0, p = r.st.px;
    fonts_.ink_rows(r.st, r.plain.c_str(), top, bottom);
    bool face = top == -fonts_.ascent(p) && bottom == fonts_.descent(p);
    return {(face ? fonts_.ink_ascent(p) : -top) + 1, (face ? fonts_.ink_descent(p) : bottom) + 1};
}

std::pair<int, int> NowPlaying::tight_ink(const GlyphRun& r)
{
    int top = 0, bottom = 0;
    if (!r.is_plain)
        return fonts_.ink_rows(r, top, bottom) ? std::pair{-top, bottom} : run_ink(r);
    fonts_.ink_rows(r.st, r.plain.c_str(), top, bottom);
    bool face = top == -fonts_.ascent(r.st.px) && bottom == fonts_.descent(r.st.px);
    return face ? run_ink(r) : std::pair{-top, bottom};
}

bool NowPlaying::sheet_add(Sheet& s, int line, uint8_t kind, const std::vector<GlyphRun>& runs, size_t n, fx pitch,
                           fx mid, bool rtl)
{
    auto drop = [&](size_t i) { return px((fx)i * pitch + mid) - px(mid); };
    int edge = px(tok::edge), right = px(line < 0 ? np_lay().text_right : tok::canvasW - tok::edge);
    int cap = px(tok::scrollbar_x);
    int left64 = to64(tok::edge) - 64 * edge, right64 = to64(tok::canvasW - tok::edge) - 64 * edge;
    std::vector<std::pair<int, int>> ink(n);
    for (size_t i = 0; i < n; i++)
        ink[i] = run_ink(runs[i]);
    int base = s.h, end = s.h;
    for (size_t i = 0; i < n; i++)
        base = std::max(base, s.h + ink[i].first - drop(i));
    for (size_t i = 0; i < n; i++)
        end = std::max(end, base + drop(i) + ink[i].second);
    if (end > kPortraitH)
        return false;
    SheetEntry e;
    e.line = line;
    e.kind = kind;
    e.row = (int)s.rows.size();
    e.rows = (int)n;
    e.base = base;
    e.y0 = s.h;
    e.y1 = end;
    s.w = std::max(s.w, right - edge);
    bool meet = false;
    int x0 = kPortraitW, x1 = 0;
    for (size_t i = 0; i < n; i++) {
        const GlyphRun& r = runs[i];
        SheetRow o;
        o.run = r;
        o.x64 = rtl ? right64 - r.width64 : left64;
        o.base = base + drop(i);
        o.x1 = std::max(right, std::min(cap, right + ((r.ink_right64 + 63) >> 6))) - edge;
        Rect b{rtl ? std::max(0, (o.x64 >> 6) - r.st.px) : 0, o.base - ink[i].first,
               rtl ? o.x1 : std::min(o.x1, ((o.x64 + r.width64 + 63) >> 6) + r.st.px), o.base + ink[i].second};
        if (i > 0) {
            Rect& a = s.rects.back();
            if (b.y0 < a.y1) {
                meet = true;
                a.y1 = std::max(a.y0 + 1, b.y0);
                b.y0 = a.y1;
            }
        }
        x0 = std::min(x0, b.x0);
        x1 = std::max(x1, b.x1);
        s.w = std::max(s.w, o.x1);
        s.rects.push_back(b);
        s.rows.push_back(std::move(o));
    }
    if (meet)
        for (size_t i = s.rects.size() - n; i < s.rects.size(); i++) {
            s.rects[i].x0 = x0;
            s.rects[i].x1 = x1;
        }
    s.h = end;
    s.entries.push_back(e);
    return true;
}

bool NowPlaying::sheet_roles(Sheet& s, int line, int& rows)
{
    fx pitch = sz().npNextPitch;
    for (LrcRoleKind k : {LrcRoleKind::Translit, LrcRoleKind::Background, LrcRoleKind::Translation}) {
        uint8_t role = role_of(k);
        if (!lyric_role_at(line, role))
            continue;
        const std::vector<GlyphRun>& runs = wrapped(line, wrap_form(false, role));
        if (runs.empty())
            continue;
        if (!sheet_add(s, line, role, runs, runs.size(), pitch, form_mid(pitch, false), lyr_dir_ == Dir::Rtl))
            return false;
        s.entries.back().whole = line_done(line, true);
        rows += (int)runs.size();
    }
    return true;
}

void NowPlaying::sheet_glows(Sheet& s, int line)
{
    int wide = px(tok::canvasW - tok::edge) - px(tok::edge), x = 0, y = s.h, end = s.h;
    for (int form = 1; form < kWraps; form++) {
        const WordPlan* plan = word_plan(line, form);
        const std::vector<GlyphRun>& runs = wrap_[form][(size_t)(line + 1)];
        int pad = glow_grow(form, kGlowCut) + glow_reach(form, kGlowCut);
        for (size_t i = 0; plan && i < plan->glows.size(); i++) {
            const WordGlow& g = plan->glows[i];
            if (g.row >= runs.size())
                continue;
            const GlyphRun& r = runs[g.row];
            auto [x0, x1] = glow_span(r, g);
            if (x1 <= x0)
                continue;
            std::pair<int, int> ink = run_ink(r);
            int w = (x1 - x0 + kGlowCut - 1) / kGlowCut + 2 * pad;
            int h = (ink.first + ink.second + kGlowCut - 1) / kGlowCut + 2 * pad;
            if (x + w + 2 > wide) {
                x = 0;
                y = end;
            }
            if (w + 2 > wide || y + h + 2 > kPortraitH)
                return;
            GlowCell c;
            c.line = line;
            c.form = form;
            c.at = i;
            c.row = g.row;
            c.x0 = x0;
            c.x1 = x1;
            c.x = x0 - pad * kGlowCut;
            c.y = -ink.first - pad * kGlowCut;
            c.box = Rect{x + 1, y + 1, x + 1 + w, y + 1 + h};
            c.run = r;
            s.cells.push_back(std::move(c));
            s.rects.push_back(Rect{x, y, x + w + 2, y + h + 2});
            x += w + 2;
            end = std::max(end, y + h + 2);
            s.h = end;
        }
    }
}

bool NowPlaying::line_done(int line, bool big) const
{
    size_t k = (size_t)(line + 1);
    if (!wrap_done_[big][k])
        return false;
    for (uint8_t r = 1; big && r <= kLyrRoles; r++)
        if (lyric_role_at(line, r) && !wrap_done_[wrap_form(false, r)][k])
            return false;
    return true;
}

bool NowPlaying::sheet_ready(int line, bool big, int64_t now)
{
    wrapped(line, big);
    for (uint8_t r = 1; big && r <= kLyrRoles; r++)
        if (lyric_role_at(line, r))
            wrapped(line, wrap_form(false, r));
    if (line_done(line, big))
        return true;
    if (sheet_ask_at_[big] < 0)
        sheet_ask_at_[big] = now;
    return now - sheet_ask_at_[big] >= kSheetHoldMs;
}

void NowPlaying::sheet_marks()
{
    sheet_used_[0] = sheet_used_[1] = 0;
    auto use = [&](int k) { sheet_used_[k / kSheets] |= (uint8_t)(1u << k % kSheets); };
    for (const LyrDraw& d : lyr_draws_)
        use(d.layer - kNpLyr0);
    for (const Op& o : held_view_.ops)
        if (o.kind == OpKind::Quad && o.layer >= kNpLyr0 && o.layer < kPlainLayer)
            use(o.layer - kNpLyr0);
    if (int i = line_shown_ >= 0 ? sheet_on(line_shown_, true) : -1; i >= 0)
        use(kSheets + i);
}

int NowPlaying::sheet_on(int line, bool big, int* entry) const
{
    int at = -1, best = -1;
    for (int i = 0; i < kSheets; i++) {
        const Sheet& s = sheets_[big][i];
        if (!s.ver || s.text != sheet_gen_)
            continue;
        for (size_t k = 0; k < s.entries.size(); k++) {
            const SheetEntry& e = s.entries[k];
            int rank = 2 * (lyr_whole_[(big ? kSheets : 0) + i] == s.ver) + e.whole;
            if (e.line != line || e.kind || rank <= best)
                continue;
            best = rank;
            at = i;
            if (entry)
                *entry = (int)k;
        }
    }
    return at;
}

int NowPlaying::sheet_slot(bool big, int lo, int hi) const
{
    int slot = -1;
    for (int i = 0; i < kSheets; i++) {
        const Sheet& s = sheets_[big][i];
        if (!s.ver)
            return i;
        if (sheet_used_[big] >> i & 1)
            continue;
        bool live = s.text == sheet_gen_;
        if (live && std::any_of(s.entries.begin(), s.entries.end(), [&](const SheetEntry& e) {
                return e.line >= lo && e.line <= hi && sheet_of(e.line, big) == i;
            }))
            continue;
        if (slot >= 0) {
            const Sheet& o = sheets_[big][slot];
            bool olive = o.text == sheet_gen_;
            if (live != olive ? live : s.ver > o.ver)
                continue;
        }
        slot = i;
    }
    return slot;
}

bool NowPlaying::sheet_build(bool big, int from, int lo, int hi, bool cut, bool force, int64_t now)
{
    int slot = sheet_slot(big, lo, hi);
    sheet_full_ = sheet_full_ || (slot < 0 && from <= sheet_hi_[big]);
    if (slot < 0)
        return false;
    const SizeTable& z = sz();
    bool lines = timed();
    int count = lines ? lyric_count(big) : 0, rows = 0, shaped = 0, i = from;
    fx pitch = big ? z.npLyricPitch : z.npNextPitch;
    size_t most = (size_t)((np_lay().lyric_bottom - np_lay().lyric_top) / pitch);
    bool late = sheet_ask_at_[big] >= 0 && now - sheet_ask_at_[big] >= kSheetHoldMs;
    Sheet t;
    for (;; i++) {
        if (i >= count) {
            t.last = true;
            break;
        }
        if (lines && lyric_blank(i))
            continue;
        if (cut && !t.entries.empty() && (big ? rows >= kSheetCutRows : i > hi))
            break;
        int k = 0, at = t.entries.empty() ? -1 : sheet_of(i, big, &k);
        if (at >= 0 && sheets_[big][at].entries[(size_t)k].whole)
            break;
        bool past = i > hi && from <= std::min(hi, sheet_hi_[big]) && !t.entries.empty(), need = force && i <= hi;
        int texts = 1 + (big && lines ? (int)lyrics_->lines[(size_t)i].roles.size() : 0);
        if (!cut && !need && !late && !line_done(i, big) && (shaped += texts) > kSheetWraps) {
            sheet_more_ = true;
            if (!past)
                return false;
            break;
        }
        if (!sheet_ready(i, big, now) && !need) {
            if (!past)
                return false;
            break;
        }
        const std::vector<GlyphRun>& runs = wrapped(i, big);
        size_t n = std::min(runs.size(), most);
        if (!n)
            continue;
        size_t had = t.entries.size(), rows_had = t.rows.size(), rects_had = t.rects.size();
        int w = t.w, h = t.h;
        if (!sheet_add(t, i, 0, runs, n, pitch, form_mid(pitch, big), lines && lyr_dir_ == Dir::Rtl))
            break;
        t.entries.back().whole = line_done(i, big);
        rows += (int)n;
        if (big && lines && !sheet_roles(t, i, rows) && had) {
            t.entries.resize(had);
            t.rows.resize(rows_had);
            t.rects.resize(rects_had);
            t.w = w;
            t.h = h;
            break;
        }
        if (big && lines)
            sheet_glows(t, i);
    }
    if (t.entries.empty())
        return false;
    if (std::all_of(t.entries.begin(), t.entries.end(), [](const SheetEntry& e) { return e.whole; }))
        sheet_ask_at_[big] = -1;
    t.next = i;
    t.ver = ++sheet_ver_;
    t.text = sheet_gen_;
    log_info("lyrics: sheet %d v %u, lines %d to %d, %zu rows, %d px\n", kNpLyr0 + (big ? kSheets : 0) + slot, t.ver,
             t.entries.front().line, t.entries.back().line, t.rows.size(), t.h);
    sheets_[big][slot] = std::move(t);
    sheet_laid_at_ = sheet_turn_;
    return true;
}

bool NowPlaying::sheets_want(bool big, int lo, int hi, bool ahead, bool force, int64_t now)
{
    if (lyrics_ && lyrics_->track == shown_.track && lyrics_->pending)
        return false;
    bool lines = timed();
    int count = lines ? lyric_count(big) : 0;
    lo = lines ? std::max(lo, 0) : -1;
    hi = std::min(hi, count - 1);
    if (lo > hi)
        return false;
    wrapped(lo, big);
    int miss = kNoLyrics, tail = -1;
    auto blank = [&](int i) { return i >= 0 && lyric_blank(i); };
    for (int i = lo; i <= hi; i++) {
        if (blank(i))
            continue;
        int k = 0, at = sheet_of(i, big, &k);
        tail = at >= 0 ? at : tail;
        if (miss == kNoLyrics &&
            (at < 0 || (!sheets_[big][at].entries[(size_t)k].whole && line_done(i, big))))
            miss = i;
    }
    if (miss != kNoLyrics)
        return sheet_build(big, miss, lo, hi, tail < 0, force, now);
    if (!ahead || tail < 0 || sheets_[big][tail].last)
        return false;
    int next = sheets_[big][tail].next;
    while (next < count && blank(next))
        next++;
    return next < count && sheet_of(next, big) < 0 && sheet_build(big, next, lo, hi, false, false, now);
}

bool NowPlaying::sheet_rects(uint16_t id, const Rect*& out, int& n) const
{
    const Sheet* s = sheet_at(id);
    if (!s)
        return false;
    out = s->rects.data();
    n = (int)s->rects.size();
    return true;
}

bool NowPlaying::sheet_extent(uint16_t id, PaintedExt& e) const
{
    const Sheet* s = sheet_at(id);
    if (!s)
        return false;
    e.r = Rect{0, 0, s->w, s->h};
    e.version = s->ver;
    e.bind = PaintedBind::Band;
    e.nowindow = true;
    return true;
}

template <class F> Painted NowPlaying::ink_layer(F&& rows)
{
    NpParts keep = parts_;
    parts_ = {};
    uint32_t owe = fonts_.owed_epoch(), misses = fonts_.fallback_misses(), deferred = fonts_.deferrals();
    bool ok = rows();
    parts_ = keep;
    return ok && fonts_.owed_epoch() == owe && fonts_.fallback_misses() == misses && fonts_.deferrals() == deferred
               ? Painted::Done
               : Painted::Owed;
}

Painted NowPlaying::sheet_content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a)
{
    const Sheet* s = sheet_at(id);
    if (!s || s->ver != v)
        return Painted::Gone;
    return ink_layer([&] {
        Rect cl = c.clip();
        bool ok = true;
        for (const SheetEntry& e : s->entries) {
            if (e.y1 + oy <= cl.y0 || e.y0 + oy >= cl.y1)
                continue;
            for (int i = e.row; i < e.row + e.rows; i++) {
                const SheetRow& r = s->rows[(size_t)i];
                ok = row_ink(c, r.run, r.x64 + 64 * ox, r.base + oy, std::clamp(a, 0, 256),
                             Rect{ox, e.y0 + oy, ox + r.x1, e.y1 + oy}) &&
                     ok;
            }
        }
        RowInk m;
        const GlowCell* was = nullptr;
        for (GlowCell& g : sheets_[(id - kNpLyr0) / kSheets][(id - kNpLyr0) % kSheets].cells) {
            if (g.box.y1 + oy <= cl.y0 || g.box.y0 + oy >= cl.y1)
                continue;
            if (g.ink.rot.empty()) {
                bool same = was && was->line == g.line && was->form == g.form && was->row == g.row;
                if (!same && !cover_row(m, g.run)) {
                    was = nullptr;
                    ok = false;
                    continue;
                }
                was = &g;
                blur_ink(g.ink, m, g.x0, g.x1, g.form, kGlowCut);
            }
            white_ink(c, g.ink.rot.data(), g.ink.w, g.ink.h, g.box.x0 + ox, g.box.y0 + oy, std::clamp(a, 0, 256));
        }
        return ok;
    });
}

bool NowPlaying::plain_extent(PaintedExt& e) const
{
    if (!plain_on())
        return false;
    Scope scope(Fit::Kept, "np");
    int end = px64(plain_top(plain_lines_.size())) + plain_.head, h = kPortraitH;
    end = std::max(end, plain_.src.y1);
    e.r = Rect{px(tok::edge), 0, std::max(px(tok::canvasW - tok::edge), px(tok::scrollbar_x)), end};
    if ((plain_.cold || !plain_.live) && !plain_held_) {
        e.r.y0 = plain_.src.y0;
        e.r.y1 = plain_.src.y1;
        if (e.r.empty())
            return false;
    } else if (end > 3 * h) {
        e.r.y0 = std::clamp((plain_.src.y0 + plain_.src.y1) / 2 - h, 0, end - 2 * h);
        e.r.y1 = e.r.y0 + 2 * h;
    }
    e.version = plain_ver();
    e.gen = plain_.gen;
    e.bind = PaintedBind::Band;
    e.nowindow = true;
    e.pieces = true;
    return true;
}

Rect NowPlaying::plain_damage(uint32_t v0, uint32_t v1) const
{
    Scope scope(Fit::Kept, "np");
    int up = px64(sz().npAlbumPitch), head = plain_.head;
    return Rect{0, px64(plain_top(v0 - 1)) + head - up, kPortraitW, px64(plain_top(v1 - 1)) + head + up};
}

Painted NowPlaying::plain_content(uint32_t v, Canvas& c, int ox, int oy, int a)
{
    if (!plain_on() || v < 1 || v > plain_ver())
        return Painted::Gone;
    return ink_layer([&] {
        int x64 = to64(tok::edge), right64 = to64(tok::canvasW - tok::edge), edge = px(tok::edge);
        int up = px64(sz().npAlbumPitch), full = plain_alpha(0);
        bool rtl = lyr_dir_ == Dir::Rtl, ok = true;
        Rect cl = c.clip();
        oy += plain_.head;
        for (size_t i = (size_t)std::max(0, (cl.y0 - oy) / std::max(up, 1) - 2); i + 1 < v; i++) {
            pos64 doc = plain_top(i);
            if (px64(doc) - up + oy >= cl.y1)
                break;
            const GlyphRun& w = plain_lines_[i];
            if (!w.is_plain && w.g.empty())
                continue;
            int ink = i < plain_from_ ? a : (a * plain_alpha(i) + full / 2) / full;
            ok = row_ink(c, w, (rtl ? right64 - w.width64 : x64) + 64 * ox, px64(doc + plain_mid(i)) + oy,
                         std::clamp(ink, 0, 256), Rect{edge + ox, cl.y0, plain_right(w) + ox, cl.y1}) &&
                 ok;
        }
        return ok;
    });
}

bool NowPlaying::lyric_ready(int from, int to, int64_t now)
{
    lyric_blocks(to, col_b_);
    col_a_.clear();
    if (from != to) {
        lyric_blocks(from, col_a_);
        pair_blocks(col_a_, col_b_);
        pair_blocks(col_b_, col_a_);
    }
    auto each = [&](auto&& fn) {
        for (const std::vector<LyricBlock>* v : {&col_a_, &col_b_})
            for (const LyricBlock& x : *v)
                if (!x.blank && !wrapped(x.line, wrap_form(x.big, x.role)).empty())
                    fn(x);
    };
    for (int b = 0; b < 2; b++) {
        sheet_lo_[b] = INT_MAX;
        sheet_hi_[b] = kNoLyrics;
    }
    each([&](const LyricBlock& x) {
        bool big = x.big || x.role;
        sheet_lo_[big] = std::min(sheet_lo_[big], x.line);
        sheet_hi_[big] = std::max(sheet_hi_[big], x.line);
    });
    if (to != kNoLyrics && sheet_hi_[1] == kNoLyrics) {
        sheet_lo_[1] = to + 1;
        sheet_hi_[1] = to;
    }
    sheet_full_ = false;
    bool slow = lyr_wait_at_ >= 0 && now - lyr_wait_at_ >= kSheetHoldMs / 2;
    for (int b : {1, 0})
        for (int k = 0; k < kSheets && sheet_hi_[b] != kNoLyrics && (slow || !sheet_laid(sheet_turn_)); k++)
            if (!sheets_want(b, sheet_lo_[b], sheet_hi_[b], false, false, now))
                break;
    sheet_more_ = sheet_more_ || sheet_laid(sheet_turn_);
    bool ok = true;
    each([&](const LyricBlock& x) {
        ok = ok && sheet_whole(x.line, x.big || x.role);
    });
    return ok || sheet_full_;
}

bool NowPlaying::sheet_whole(int line, bool big) const
{
    int i = sheet_on(line, big);
    return i >= 0 && lyr_whole_[(big ? kSheets : 0) + i] == sheets_[big][i].ver;
}

bool NowPlaying::sheets_spare(int64_t now, int64_t tick) const
{
    if (sheet_full_ || lyr_wait_at_ >= 0 || !timed())
        return false;
    int64_t due = line_due(player_ ? player_->position_ms() : 0, now, now);
    if (due < 0 || due - now > std::max(kSheetRushMs, sheet_lead(tick) + kSheetLayFrames * kFrameNs / 1000000))
        return true;
    for (int b = 0; b < 2; b++)
        if (int i = sheet_hi_[b] + 1;
            sheet_hi_[b] != kNoLyrics && i >= 0 && i < lyric_count(b) && !lyric_blank(i) && !sheet_whole(i, b))
            return false;
    return true;
}

int64_t NowPlaying::sheet_lead(int64_t tick) const
{
    int64_t bytes = 0;
    for (int b = 0; b < 2; b++) {
        int line = sheet_hi_[b] + 1;
        if (sheet_hi_[b] == kNoLyrics || line >= lyric_count(b) || lyric_blank(line) || sheet_whole(line, b))
            continue;
        int i = sheet_on(line, b), w = i < 0 ? kPortraitW : sheets_[b][i].w, h = i < 0 ? kPortraitH : sheets_[b][i].h;
        bytes += (int64_t)(w + 2) * (h + 2) * (int64_t)sizeof(uint32_t);
    }
    return (bytes / std::max<int64_t>(tick, 1) + 1 + kSheetLeadFrames) * kFrameNs / 1000000;
}

void NowPlaying::lyric_draws(int64_t now)
{
    ops_gen_++;
    lyr_draws_.clear();
    sheet_marks();
    lyr_short_ = false;
    int lo[2] = {INT_MAX, INT_MAX}, hi[2] = {kNoLyrics, kNoLyrics};
    for (const Form& f : forms_)
        if (f.rows > 0) {
            bool big = f.big || f.role;
            lo[big] = std::min(lo[big], f.line);
            hi[big] = std::max(hi[big], f.line);
        }
    bool force = lyr_gate_ == LyrGate::Wait || lyr_gate_ == LyrGate::Force;
    for (int b = 0; b < 2; b++)
        for (int k = 0; k < kSheets && hi[b] != kNoLyrics; k++)
            if (!sheets_want(b, lo[b], hi[b], false, force, now))
                break;
    int x = px(tok::edge);
    for (const Form& f : forms_) {
        bool big = f.big || f.role;
        int k = 0, i = f.rows > 0 ? sheet_on(f.line, big, &k) : -1;
        lyr_short_ = lyr_short_ || (f.rows > 0 && i < 0);
        if (i < 0)
            continue;
        const Sheet& s = sheets_[big][i];
        while (f.role && k < (int)s.entries.size() && s.entries[(size_t)k].line == f.line &&
               s.entries[(size_t)k].kind != f.role)
            k++;
        if (f.role && (k >= (int)s.entries.size() || s.entries[(size_t)k].line != f.line))
            continue;
        const SheetEntry& e = s.entries[(size_t)k];
        LyrDraw d;
        d.layer = (uint16_t)(kNpLyr0 + (big ? kSheets : 0) + i);
        d.ver = s.ver;
        d.line = f.line;
        d.big = big;
        d.x = x;
        d.y = form_pen(f.rest, f.top, form_mid(f.pitch, f.big)) - e.base;
        d.src = Rect{0, e.y0, s.w, e.y1};
        Rect clip = f.clip;
        for (int r = e.row; r < e.row + e.rows; r++)
            clip.x1 = std::max(clip.x1, x + s.rows[(size_t)r].x1);
        int y = d.y;
        auto put = [&](Rect r, int alpha, fx dy) {
            int down = dy >> kFxBits, part = dy & (kOne - 1), more = down + (part > 0);
            r = Rect{r.x0, r.y0 + down, r.x1, r.y1 + more}.intersect(clip);
            if (alpha <= 0 || r.intersect(Rect{x, y + e.y0 + down, x + s.w, y + e.y1 + more}).empty() ||
                (int)lyr_draws_.size() >= kLyrQuads)
                return;
            d.y = y + down;
            d.part = part;
            d.clip = r;
            d.a = alpha;
            lyr_draws_.push_back(d);
        };
        if (!form_words(f.line, wrap_form(f.big, f.role))) {
            put(clip, alpha256(f.alpha), 0);
            continue;
        }
        Rect rest = clip;
        int a = -1;
        fx dy = 0;
        int n = std::min(e.rows, f.rows);
        for (int r = 0; r < n; r++) {
            row_spans(f, (size_t)r, s.rows[(size_t)(e.row + r)].run, clip, spans_);
            int y0 = r ? form_pen(f.rest, f.top, (fx)r * f.pitch) : clip.y0,
                y1 = r + 1 < n ? form_pen(f.rest, f.top, (fx)(r + 1) * f.pitch) : clip.y1;
            bool whole = spans_.size() == 1;
            if (a >= 0 && (!whole || spans_[0].a != a || spans_[0].dy != dy)) {
                put(Rect{rest.x0, rest.y0, rest.x1, std::min(y0, clip.y1)}, a, dy);
                a = -1;
            }
            if (whole && a < 0) {
                a = spans_[0].a;
                dy = spans_[0].dy;
                rest.y0 = std::max(y0, clip.y0);
            }
            d.lit = whole ? 1 : 2;
            for (size_t j = 0; !whole && j < spans_.size(); j++)
                put(Rect{spans_[j].x0, std::max(y0, clip.y0), spans_[j].x1, std::min(y1, clip.y1)}, spans_[j].a,
                    spans_[j].dy);
        }
        if (a >= 0)
            put(rest, a, dy);
    }
    for (const Form& f : forms_) {
        int form = wrap_form(f.big, f.role), i = f.rows > 0 && form ? sheet_on(f.line, true) : -1;
        const WordPlan* plan = i < 0 ? nullptr : word_plan(f.line, form);
        if (!plan || plan->glows.empty())
            continue;
        const Sheet& s = sheets_[1][i];
        int64_t t = words_pos_ - lyrics_->lines[(size_t)f.line].ms;
        for (const GlowCell& c : s.cells) {
            if (c.line != f.line || c.form != form || c.at >= plan->glows.size() || c.row >= f.rows ||
                (int)lyr_draws_.size() >= kLyrQuads)
                continue;
            const WordGlow& g = plan->glows[c.at];
            fx dy = word_dy(t, g.rise_at, g.move, form);
            LyrDraw d;
            d.a = alpha256(fx_mul(f.alpha, glow_level(g, t)));
            if (d.a <= 0)
                continue;
            int gy = form_pen(f.rest, f.top, (fx)c.row * f.pitch + form_mid(f.pitch, f.big)) + c.y + (dy >> kFxBits);
            d.layer = (uint16_t)(kNpLyr0 + kSheets + i);
            d.ver = s.ver;
            d.line = f.line;
            d.big = true;
            d.lit = 2;
            d.src = c.box;
            d.scale = kGlowCut;
            d.part = dy & (kOne - 1);
            d.x = c.x - c.box.x0 * kGlowCut;
            d.y = gy - c.box.y0 * kGlowCut;
            d.clip = Rect{c.x, gy, c.x + (c.box.x1 - c.box.x0) * kGlowCut,
                          gy + (c.box.y1 - c.box.y0) * kGlowCut + 1}.intersect(kScreen);
            if (!d.clip.empty())
                lyr_draws_.push_back(d);
        }
    }
    if (lyr_in_ == LyrIn::Hold)
        std::stable_partition(lyr_draws_.begin(), lyr_draws_.end(), [](const LyrDraw& d) { return d.big; });
    edge_draws();
    sheet_marks();
}

void NowPlaying::lyric_lay(int64_t now)
{
    if (lyr_text_ != sheet_gen_ && lyr_in_ != LyrIn::Hold)
        lyric_in_end();
    lyr_text_ = sheet_gen_;
    lyr_line_ = line_shown_;
    lyr_track_ = shown_.track;
    plain_.live = plain_.live && plain_shown() && plain_text();
    if (plain_shown()) {
        slide_track_ = kNone;
        forms_.clear();
        forms_key_ = FormKey();
    } else {
        lyric_view(now);
    }
    lyric_draws(now);
}

void NowPlaying::plain_step(bool waits, int64_t now)
{
    plain_layout(now);
    bool late = lyr_wait_at_ >= 0 && now - lyr_wait_at_ >= kSheetHoldMs;
    if (waits && !plain_.live && !late && !(plain_.full && plain_whole_ == plain_.gen && edge_ready())) {
        if (lyr_wait_at_ < 0) {
            lyr_wait_at_ = now;
            lyr_wait_old_ = true;
        }
        slide_at_ = -1;
        return;
    }
    if (lyr_wait_at_ >= 0 && now > lyr_wait_at_)
        log_info("funeos: lyrics wait plain %lld ms, %zu rows\n", (long long)(now - lyr_wait_at_),
                 plain_lines_.size());
    lyr_wait_at_ = -1;
    plain_.live = true;
    step_lyrics(now);
    lyric_lay(now);
}

void NowPlaying::lyric_step(int64_t now)
{
    sheet_text();
    bool pending = lyrics_ && lyrics_->track == shown_.track && lyrics_->pending;
    bool fresh = shown_.track != line_track_, old = lyr_text_ != sheet_gen_;
    int line = lyric_index();
    bool gated = (lyr_gate_ == LyrGate::Wait || lyr_gate_ == LyrGate::Pose) && !lines_still();
    bool waits = gated && !pending;
    bool raster = std::exchange(lyr_raster_, false);
    if (pending && gated && !raster && (plain_.live || !lyr_draws_.empty())) {
        if (lyr_wait_at_ < 0)
            lyr_wait_at_ = now;
        lyr_wait_old_ = true;
        slide_at_ = -1;
        if (now - lyr_wait_at_ < kSheetHoldMs)
            return;
        log_info("funeos: lyrics wait out %lld ms\n", (long long)(now - lyr_wait_at_));
        lyr_wait_at_ = -1;
        ops_gen_++;
        plain_.live = false;
        lyr_draws_.clear();
        sheet_marks();
    }
    if (plain_text()) {
        plain_step(waits && !raster, now);
        return;
    }
    if (raster && waits) {
        lyr_wait_at_ = -1;
        if (fresh)
            step_lyrics(now);
        lyric_lay(now);
        return;
    }
    waits = waits && (fresh || old || line != line_shown_);
    bool slides = !fresh && !old && line > 0 && line == line_shown_ + 1;
    if (waits && !lyric_ready(slides ? line_shown_ : line, line, now)) {
        if (lyr_wait_at_ < 0) {
            lyr_wait_at_ = now;
            lyr_wait_old_ = old;
        }
        if (fresh || old) {
            slide_at_ = -1;
            if (old && now - lyr_wait_at_ >= kSheetHoldMs) {
                ops_gen_++;
                plain_.live = false;
                lyr_draws_.clear();
                sheet_marks();
            }
            return;
        }
        if (slide_at_ >= 0 && now - slide_at_ >= slide_d_)
            slide_at_ = -1;
        lyric_lay(now);
        return;
    }
    if (lyr_wait_at_ >= 0 && now > lyr_wait_at_)
        log_info("funeos: lyrics wait %s %lld ms, line %d\n", lyr_wait_old_ ? "cut" : "line",
                 (long long)(now - lyr_wait_at_), line);
    lyr_wait_at_ = -1;
    step_lyrics(now);
    lyric_lay(now);
}

void NowPlaying::lyric_behind(int64_t now)
{
    if (!lyrics_shown() || !by_ops())
        return;
    ops_gen_++;
    Scope scope(Fit::Kept, "np");
    lyric_step(now);
}

void NowPlaying::lyric_in_end()
{
    lyr_in_ = LyrIn::None;
    lyr_in_a_ = 256;
    lyr_in_at_ = -1;
}

void NowPlaying::lyric_wake()
{
    lyric_in_end();
    if (kQuadDim && lyrics_shown())
        lyr_in_ = LyrIn::Hold;
}

void NowPlaying::lyric_in(bool on, bool unseen, bool cuts, bool lit, int64_t now)
{
    if (lyr_in_ == LyrIn::None)
        return;
    if (!on) {
        if (lyr_in_ != LyrIn::Hold)
            mark(kSiteLyricsSheet);
        lyric_in_end();
        return;
    }
    if (lyr_in_ == LyrIn::Hold) {
        if (unseen || shown_.track != line_track_)
            return;
        bool line = false, late = false;
        for (const LyrDraw& d : lyr_draws_) {
            line = line || (d.big && d.line >= 0);
            late = late || (!d.big && lyr_whole_[d.layer - kNpLyr0] != d.ver);
        }
        if (!line || !late) {
            lyric_in_end();
            return;
        }
        lyr_in_ = LyrIn::Out;
        lyr_in_a_ = 0;
        lyr_in_at_ = now;
        mark(kSiteLyricsSheet);
    } else if (lyr_in_ == LyrIn::Out && cuts && lyric_whole()) {
        log_info("funeos: lyrics wake, the other lines cut in %lld ms after the last start\n",
                 (long long)(now - lyr_in_at_));
        lyric_in_end();
        mark(kSiteLyricsSheet);
    } else if (lyr_in_ == LyrIn::Out && ((lit && lyric_whole()) || now - lyr_in_at_ >= kSheetHoldMs)) {
        log_info("funeos: lyrics wake, the other lines fade in from %lld ms after the last start\n",
                 (long long)(now - lyr_in_at_));
        lyr_in_ = LyrIn::Fade;
        lyr_in_at_ = now;
    }
}

void NowPlaying::lyric_fades(int64_t now)
{
    if (lyr_in_ != LyrIn::Fade)
        return;
    lyr_in_a_ = (int)std::clamp<int64_t>((now - lyr_in_at_) * 256 / ms(tok::motion_saverFade), 0, 256);
    if (lyr_in_a_ == 256)
        lyric_in_end();
}

bool NowPlaying::lines_step(int64_t now)
{
    if (!apart_ || !lyrics_shown() || !by_ops())
        return false;
    {
        Scope scope(Fit::Kept, "np");
        sheet_text();
    }
    if (shown_.track == line_track_ && lyr_text_ == sheet_gen_ && lyr_line_ == line_shown_ && !words_moving() &&
        !words_moved() && !line_moved() && slide_at_ < 0 && lyr_wait_at_ < 0 && !lyr_short_ && !lyric_stale())
        return false;
    std::vector<LyrDraw> was = lyr_draws_;
    if (lyr_track_ != shown_.track) {
        lyr_draws_.clear();
        sheet_marks();
    }
    lyric_behind(now);
    if (words_moving() || slide_at_ >= 0 || lyr_wait_at_ >= 0)
        return true;
    return !std::equal(was.begin(), was.end(), lyr_draws_.begin(), lyr_draws_.end(),
                       [](const LyrDraw& a, const LyrDraw& b) {
                           return a.layer == b.layer && a.ver == b.ver && a.x == b.x && a.y == b.y && a.a == b.a &&
                                  a.part == b.part && a.scale == b.scale && same_rect(a.src, b.src) &&
                                  same_rect(a.clip, b.clip);
                       });
}

bool NowPlaying::lyric_stale() const
{
    if (lyr_text_ != sheet_gen_)
        return false;
    return std::any_of(lyr_draws_.begin(), lyr_draws_.end(), [&](const LyrDraw& d) {
        int i = sheet_on(d.line, d.big);
        return i >= 0 && (d.layer != kNpLyr0 + (d.big ? kSheets : 0) + i || d.ver != sheets_[d.big][i].ver);
    });
}

void NowPlaying::lyric_tick(LyrGate gate, uint32_t whole, bool warm, bool ahead, bool owed, int64_t tick,
                            int64_t now)
{
    lyr_gate_ = gate;
    sheet_more_ = lyr_spare_ = lyr_due_ = false;
    sheet_turn_ = now;
    for (int i = 0; i < kLyrSheets; i++)
        lyr_whole_[i] = whole >> i & 1 ? sheets_[i / kSheets][i % kSheets].ver : 0;
    plain_whole_ = whole >> kLyrSheets & 1 ? plain_.gen : 0;
    plain_.cold = plain_.cold && plain_whole_ != plain_.gen && (gate == LyrGate::Ask || gate == LyrGate::Pose);
    bool shown = lyrics_shown() && by_ops();
    if (!warm || !shown)
        lyr_wait_at_ = -1;
    bool asks = gate == LyrGate::Ask || lines_held_;
    if (!warm)
        return;
    Scope scope(Fit::Kept, "np");
    if (lyrics_ && lyrics_->track == shown_.track && lyrics_->pending) {
        bool over = lyr_wait_at_ >= 0 && now - lyr_wait_at_ >= kSheetHoldMs;
        bool drawn = shown && (plain_.live || !lyr_draws_.empty());
        if (asks && over)
            lyr_wait_at_ = -1;
        else if (!asks && (over || (lyr_wait_at_ < 0 && drawn)))
            mark(kSiteLyricsSheet);
        return;
    }
    sheet_text();
    bool same = shown && shown_.track == line_track_;
    int line = lyric_index(), from = line;
    if (same && (asks || line == line_shown_)) {
        line = line_shown_;
        from = slide_at_ >= 0 && line > 0 && lyr_text_ == sheet_gen_ ? slide_from_ : line;
    } else if (same && lyr_text_ == sheet_gen_ && line > 0 && line == line_shown_ + 1) {
        from = line_shown_;
    }
    if (shown && plain_text()) {
        if (asks && same && plain_shown() && !(plain_.live && plain_.full) && !lyric_late()) {
            plain_step(false, now);
            ops_gen_++;
        } else if (!asks && !plain_.live && lyr_wait_at_ >= 0 &&
                   ((plain_.full && plain_whole_ == plain_.gen && edge_ready()) ||
                    now - lyr_wait_at_ >= kSheetHoldMs)) {
            mark(kSiteLyricsSheet);
        }
        return;
    }
    bool none = line == kNoLyrics;
    if (none ? !shown || has_lyrics() : !timed() || line >= (int)lyrics_->lines.size())
        return;
    bool ready = lyric_ready(from, line, now);
    lyr_spare_ = ready && sheets_spare(now, tick);
    if (ready && !lyr_spare_) {
        int64_t due = line_due(player_ ? player_->position_ms() : 0, now, now);
        lyr_due_ = due >= 0 && due - now <= sheet_lead(tick);
    }
    if ((owed && lyr_spare_) || (ready && ahead && !asks && lyr_wait_at_ >= 0))
        sheet_more_ = true;
    else if (ready && ahead && slide_at_ < 0 && !sheet_laid(sheet_turn_))
        for (int b = 0; b < 2; b++)
            if (sheet_hi_[b] != kNoLyrics &&
                sheets_want(b, sheet_lo_[b], sheet_hi_[b] + (owed ? 1 : kSheetLines), !owed, false, now)) {
                sheet_more_ = true;
                break;
            }
    if (!shown)
        return;
    if (asks) {
        if (same && (lyr_short_ || lyr_line_ != line_shown_ || lyr_text_ != sheet_gen_ || lyric_stale()))
            lyric_lay(now);
        return;
    }
    bool late = lyr_wait_at_ >= 0 && lyr_wait_old_ && (plain_.live || !lyr_draws_.empty()) &&
                now - lyr_wait_at_ >= kSheetHoldMs;
    if (late || (lyr_short_ && gate == LyrGate::Force) || (ready && (lyr_wait_at_ >= 0 || lyr_short_)) ||
        lyric_stale())
        mark(kSiteLyricsSheet);
}

int NowPlaying::lyric_sheets(uint16_t* id, int cap) const
{
    int n = 0;
    auto add = [&](uint16_t i) {
        if (n < cap && std::find(id, id + n, i) == id + n)
            id[n++] = i;
    };
    for (const LyrDraw& d : lyr_draws_)
        add(d.layer);
    if (plain_on())
        add(kPlainLayer);
    if (plain_on() && plain_.edge.on() && edge_held())
        add((uint16_t)(kNpLyr0 + plain_.edge.slot));
    for (int i = 0; i < kLyrSheets; i++) {
        const Sheet& s = sheets_[i / kSheets][i % kSheets];
        int lo = sheet_lo_[i / kSheets], hi = sheet_hi_[i / kSheets];
        if (s.ver && s.text == sheet_gen_ &&
            std::any_of(s.entries.begin(), s.entries.end(),
                        [&](const SheetEntry& e) { return !e.kind && e.line >= lo && e.line <= hi; }))
            add((uint16_t)(kNpLyr0 + i));
    }
    for (uint32_t from = 0;;) {
        int at = -1;
        for (int i = 0; i < kLyrSheets; i++) {
            const Sheet& s = sheets_[i / kSheets][i % kSheets];
            if (s.ver > from && s.text == sheet_gen_ && (at < 0 || s.ver < sheets_[at / kSheets][at % kSheets].ver))
                at = i;
        }
        if (at < 0)
            return n;
        const Sheet& s = sheets_[at / kSheets][at % kSheets];
        from = s.ver;
        int lo = std::min(sheet_lo_[0], sheet_lo_[1]);
        if (s.entries.back().kind != kEdgeRow && (lo == INT_MAX || s.entries.back().line >= lo))
            add((uint16_t)(kNpLyr0 + at));
    }
}

int NowPlaying::lyric_owed(uint16_t* id, int cap) const
{
    uint16_t all[kLyrSheets];
    int n = 0;
    auto waits = [&](uint16_t layer, const Sheet& s) {
        int b = (layer - kNpLyr0) / kSheets, lo = sheet_lo_[b], hi = sheet_hi_[b] + lyr_due_;
        return s.text != sheet_gen_ || !timed() || sheet_hi_[b] == kNoLyrics ||
               std::any_of(s.entries.begin(), s.entries.end(),
                           [&](const SheetEntry& e) { return e.line >= lo && e.line <= hi; }) ||
               std::any_of(lyr_draws_.begin(), lyr_draws_.end(), [&](const LyrDraw& d) { return d.layer == layer; });
    };
    for (int i = 0, k = lyrics_shown() ? lyric_sheets(all, kLyrSheets) : 0; i < k && n < cap; i++)
        if (const Sheet* s = sheet_at(all[i]); (!s || waits(all[i], *s)) &&
            (s ? lyr_whole_[all[i] - kNpLyr0] != s->ver : all[i] == kPlainLayer && plain_whole_ != plain_.gen))
            id[n++] = all[i];
    return n;
}

int NowPlaying::lyric_keys(uint16_t* id, uint32_t* ver, int cap) const
{
    int n = 0;
    if (!lyrics_shown() || !by_ops())
        return 0;
    for (const LyrDraw& d : lyr_draws_)
        if (n < cap && std::find(id, id + n, d.layer) == id + n) {
            id[n] = d.layer;
            ver[n++] = d.ver;
        }
    if (plain_on() && plain_shown() && n < cap) {
        id[n] = kPlainLayer;
        ver[n++] = plain_ver();
        if (!plain_.edge.cut && plain_.edge.on() && plain_.edge.a < 256 && edge_held() && n < cap) {
            id[n] = (uint16_t)(kNpLyr0 + plain_.edge.slot);
            ver[n++] = plain_.edge.ver;
        }
    }
    return n;
}

bool NowPlaying::lyric_whole() const
{
    if (plain_on() && plain_.live && !plain_scroll_.moving() && !plain_drag_ && plain_whole_ != plain_.gen)
        return false;
    return std::all_of(lyr_draws_.begin(), lyr_draws_.end(),
                       [&](const LyrDraw& d) { return lyr_whole_[d.layer - kNpLyr0] == d.ver; });
}

void NowPlaying::lyric_leave(int64_t now)
{
    if (!kQuadDim || !lyrics_shown() || !by_ops())
        return;
    Scope scope(Fit::Kept, "np");
    sheet_text();
    lyr_gate_ = LyrGate::Force;
    lyr_wait_at_ = -1;
    lyr_late_ = false;
    lyric_in_end();
    if (shown_.track != line_track_ || lyr_text_ != sheet_gen_)
        step_lyrics(now);
    lines_held_ = true;
    if (plain_shown() && plain_text()) {
        plain_scroll_.stop();
        plain_step(false, now);
    }
    lyric_lay(now);
}

void NowPlaying::lyric_trim(uint32_t whole)
{
    if (plain_on() && plain_.live && !(whole >> kLyrSheets & 1)) {
        plain_.live = false;
        ops_gen_++;
        log_info("funeos: lyrics close, the plain text left out\n");
    }
    plain_.edge.cut = plain_.edge.cut && (whole >> plain_.edge.slot & 1);
    size_t was = lyr_draws_.size();
    lyr_draws_.erase(std::remove_if(lyr_draws_.begin(), lyr_draws_.end(),
                                    [&](const LyrDraw& d) { return !(whole >> (d.layer - kNpLyr0) & 1); }),
                     lyr_draws_.end());
    if (lyr_draws_.size() == was)
        return;
    sheet_marks();
    ops_gen_++;
    log_info("funeos: lyrics close, %zu of %zu lines left out\n", was - lyr_draws_.size(), was);
}

#ifndef FD_ALSA
int NowPlaying::shot_sheets()
{
    int bad = 0;
    for (int i = 0; i < kLyrSheets; i++) {
        uint16_t id = (uint16_t)(kNpLyr0 + i);
        const Sheet* s = sheet_at(id);
        if (!s)
            continue;
        Layer l(s->w, s->h);
        Canvas c(l);
        c.ground(c.surface().rect(), tok::key_layer);
        bad += np_content(id, s->ver, c, 0, 0, 256) != Painted::Done;
        for (size_t a = 0; a < s->rects.size(); a++)
            for (size_t b = a + 1; b < s->rects.size(); b++)
                bad += !s->rects[a].intersect(s->rects[b]).empty();
        for (int y = 0; y < s->h; y++)
            for (int x = 0; x < s->w; x++)
                bad += l.mask[l.surface().index(x, y)] &&
                       std::none_of(s->rects.begin(), s->rects.end(), [&](const Rect& r) {
                           return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1;
                       });
    }
    return bad;
}
#endif

void NowPlaying::paint_column(Canvas& c)
{
    int x64 = to64(tok::edge), right64 = to64(tok::canvasW - tok::edge);
    int cap = px(tok::scrollbar_x);
    bool rtl = lyr_dir_ == Dir::Rtl;
    for (const Form& f : forms_) {
        const std::vector<GlyphRun>& w = wrapped(f.line, wrap_form(f.big, f.role));
        bool sung = form_words(f.line, wrap_form(f.big, f.role)) != nullptr;
        int a8 = alpha256(f.alpha);
        fx m = form_mid(f.pitch, f.big);
        Ink ink(c, f.big ? InkRole::Plane : InkRole::Sub, kPartTitle, f.line);
        for (size_t i = 0; i < (size_t)f.rows && i < w.size(); i++) {
            fx y = (fx)i * f.pitch;
            const GlyphRun& r = w[i];
            int x = rtl && f.line >= 0 ? right64 - r.width64 : x64;
            int base = form_pen(f.rest, f.top, y + m), y0 = form_pen(f.rest, f.top, y),
                y1 = form_pen(f.rest, f.top, y + f.pitch);
            if (sung)
                draw_words(c, f, i, r, x, base, f.clip, cap, y0, y1);
            else
                draw_row(c, f.line, r, x, base, a8, f.clip, cap, y0, y1);
        }
    }
    draw_glows(c);
}

pos64 NowPlaying::plain_top(size_t row) const
{
    size_t text = std::min(row, plain_from_);
    return (pos64)text * sz().npAlbumPitch + (pos64)(row - text) * sz().npNextPitch;
}

fx NowPlaying::plain_mid(size_t row) const
{
    return row < plain_from_ ? (sz().npAlbumPitch + fx_mul(tok::capHeight, sz().npPlainAlbum.size)) / 2
                             : form_mid(sz().npNextPitch, false);
}

int NowPlaying::plain_alpha(size_t row) const
{
    return alpha256(row < plain_from_ ? sz().npPlainAlbum.alpha : lyric_role(false).alpha);
}

pos64 NowPlaying::plain_limit() const
{
    fx pitch = sz().npAlbumPitch;
    pos64 past = plain_top(plain_lines_.size()) - (lyrics_bottom(pitch) - np_lay().lyric_top);
    return past <= 0 ? 0 : (past + pitch - 1) / pitch * pitch;
}

size_t NowPlaying::plain_reach() const
{
    Scope scope(Fit::Kept, "np");
    fx pitch = sz().npAlbumPitch;
    pos64 low = plain_scroll_.pos_in() + lyrics_bottom(pitch) - np_lay().lyric_top;
    return plain_wrapped() ? plain_lines_.size() : std::min(plain_lines_.size(), (size_t)(low / pitch) + 2);
}

void NowPlaying::wrap_plain()
{
    const SizeTable& s = sz();
    if (!lyrics_ || lyrics_->pending)
        return;
    bool fresh = plain_track_ != lyrics_->track || plain_size_ != &s;
    size_t count = plain_count();
    if (!fresh && (plain_next_ >= count || (kQuadDim && lines_held_ && plain_.full)))
        return;
    if (fresh) {
        plain_lines_.clear();
        plain_next_ = 0;
        plain_from_ = SIZE_MAX;
        plain_ns_ = 0;
        plain_track_ = lyrics_->track;
        plain_size_ = &s;
        if (std::exchange(plain_held_, false))
            held_view_.ops.erase(std::remove_if(held_view_.ops.begin(), held_view_.ops.end(),
                                                [](const Op& o) { return o.layer == kPlainLayer; }),
                                 held_view_.ops.end());
        plain_.gen++;
        plain_.x1 = px(tok::canvasW - tok::edge);
        if (plain_.live) {
            ops_gen_++;
            lyr_draws_.clear();
            sheet_marks();
        }
        plain_.live = plain_.full = false;
        plain_.cold = true;
        plain_.head = 0;
        plain_.edge = PlainEdge{};
        wraps_++;
    }
    bool still = plain_cpu() && plain_.full && !plain_down_ && !plain_drag_ && !plain_scroll_.moving();
    int64_t pass = still ? kStillPassNs : kWarmPassNs;
    TextStyle st = s.npPlainAlbum.style();
    int w64 = to64(tok::canvasW - tok::edge - np_lay().lyric_x);
    auto clock = [this] { return wrap_clock_ ? wrap_clock_() : prof::mono_ns(); };
    int64_t t0 = clock(), t1 = t0;
    while (plain_next_ < count) {
        bool credit = plain_next_ == lyrics_->plain.size();
        const std::string& t = credit ? kNoText : lyrics_->plain[plain_next_];
        std::vector<GlyphRun> rows;
        if (credit)
            rows = credit_runs();
        else if (!t.empty())
            rows = wrap_runs(fonts_, st, t, lyric_line_dir(t, lyr_dir_), w64, SIZE_MAX);
        bool whole = std::all_of(rows.begin(), rows.end(), [](const GlyphRun& r) { return r.complete; });
        if (whole) {
            plain_next_++;
            if (t.empty())
                plain_lines_.emplace_back();
            if (credit)
                plain_from_ = plain_lines_.size();
            for (GlyphRun& w : rows) {
                if (plain_lines_.empty()) {
                    top_ink(w);
                    plain_.head = std::clamp(((w.ink_top64 + 63) >> 6) - px64(plain_mid(0)), 0,
                                             std::max(0, px(np_lay().lyric_top) - lyric_band().y0));
                }
                plain_.x1 = std::max(plain_.x1, plain_right(w));
                plain_lines_.push_back(std::move(w));
            }
        }
        t1 = clock();
        if (!whole || t1 - t0 >= pass)
            break;
    }
    plain_ns_ += t1 - t0;
    if (plain_next_ < count)
        mark(kSiteWrapPlain);
    else if (!lyrics_->plain.empty())
        log_info("lyrics: %s, %zu lines, %zu rows, %.1f ms\n", lyr_dir_ == Dir::Rtl ? "rtl" : "ltr",
                 lyrics_->plain.size(), plain_lines_.size(), (double)plain_ns_ / 1e6);
    if (fresh)
        plain_scroll_.stop();
    plain_scroll_.set_limit(plain_limit());
    if (fresh)
        plain_scroll_.set(0);
}

void NowPlaying::rows_ahead()
{
    Scope scope(Fit::Kept, "np");
    if (rows_left())
        wrap_plain();
}

void NowPlaying::lyrics_changed()
{
    if (lyr_live_)
        return;
    Scope scope(Fit::Kept, "np");
    plain_track_ = kNone;
    plain_down_ = plain_drag_ = plain_caught_ = false;
    wrap_track_ = kNone;
    lyrics_rev_++;
    forms_.clear();
    plain_rows_.clear();
    slide_at_ = -1;
    if (lyrics_ && lyrics_->track == shown_.track)
        mark_ = has_lyrics();
    mark(kSiteLyricsChanged);
}

void NowPlaying::lyrics_retimed()
{
    if (lyr_live_)
        return;
    Scope scope(Fit::Kept, "np");
    line_track_ = kNone;
    slide_at_ = -1;
    mark(kSiteLyricsRetimed);
}

void NowPlaying::top_ink(GlyphRun& r)
{
    constexpr uint8_t kLatinMarks = 0xC3, kLatinMore = 0xE1;
    auto marked = [](char c) { return (uint8_t)c >= kLatinMarks && (uint8_t)c <= kLatinMore; };
    if (!r.is_plain || std::none_of(r.plain.begin(), r.plain.end(), marked))
        return;
    int top = 0, bottom = 0;
    fonts_.ink_rows(r.st, r.plain.c_str(), top, bottom);
    r.ink_top64 = std::max(0, -top) * 64;
}

void NowPlaying::plain_layout(int64_t now)
{
    wrap_plain();
    if (pos64 l = plain_limit(); plain_wrapped() && l != plain_scroll_.base())
        plain_scroll_.set_limit(l);
    if (plain_scroll_.step(now))
        mark(kSiteDrawPlain);
    fx pitch = sz().npAlbumPitch, top = np_lay().lyric_top, bottom = lyrics_bottom(pitch);
    pos64 off = plain_scroll_.pos();
    Rect clip{px(tok::edge), px(top), px(tok::canvasW - tok::edge), px(bottom)};
    int room_y1 = px(lyric_room());
    bool end = plain_wrapped() && off >= plain_scroll_.limit();
    int view = px64((pos64)top - off), y = view - plain_.head;
    int y0 = clip.y0 - (view >= clip.y0 ? plain_.head : 0);
    plain_rows_.clear();
    PlainEdge& edge = plain_.edge;
    edge.at[0] = edge.at[1] = EdgeRow{};
    size_t first = (size_t)(plain_scroll_.pos_in() / pitch);
    bool under = false;
    for (size_t i = first > 0 ? first - 1 : 0; i < plain_lines_.size() && !under; i++) {
        pos64 doc = plain_top(i);
        under = top + doc - off >= bottom;
        const GlyphRun& w = plain_lines_[i];
        if (!w.is_plain && w.g.empty())
            continue;
        int base = px64(doc + plain_mid(i)) + view;
        Rect rc = clip;
        if (i < first || under) {
            auto [up, down] = tight_ink(w);
            if (std::max(clip.y0, base - up) >= std::min(clip.y1, base + down))
                continue;
            int e0 = std::max(clip.y0, base - up - 1), e1 = std::min(clip.y1, base + down + 1);
            edge.at[under] = {(int)i, Rect{clip.x0, e0 - y, plain_.x1, e1 - y}};
        } else if (end && i + 1 == plain_lines_.size()) {
            rc.y1 = std::max(rc.y1, std::min(room_y1, base + ((w.ink_bottom64 + 63) >> 6)));
        }
        if (i == 0)
            rc.y0 = y0;
        plain_rows_.push_back({(int)i, base, px64(doc) + view, px64(plain_top(i + 1)) + view, rc, i < first || under});
    }
    plain_.y = y;
    edge_step(now);
    int rows_y1 = px64(plain_top(plain_lines_.size())) + view;
    plain_.full = plain_wrapped() || under;
    plain_.clip = Rect{clip.x0, y0, plain_.x1, clip.y1};
    if (!plain_rows_.empty() && plain_rows_.back().line + 1 == (int)plain_lines_.size())
        rows_y1 = std::max(rows_y1, plain_rows_.back().base + ((plain_lines_.back().ink_bottom64 + 63) >> 6));
    plain_.src = Rect{clip.x0, std::max(0, y0 - y), plain_.x1, std::min(rows_y1, clip.y1) - y};
    if (!plain_rows_.empty() && plain_rows_.back().clip.y1 > clip.y1) {
        plain_.clip.y1 = plain_rows_.back().clip.y1;
        plain_.src.y1 = plain_.clip.y1 - y;
    }
    plain_bar_ = rows_left() ? Thumb{} : thumb_of(plain_scroll_, top, bottom);
    plain_fade_.track(plain_bar_, plain_scroll_.moving() || plain_drag_, now);
    plain_thumb_ = plain_bar_.faded(plain_fade_.at(now));
}

bool NowPlaying::edge_step(int64_t now)
{
    PlainEdge& e = plain_.edge;
    bool moves = plain_scroll_.moving() || plain_drag_;
    if (kQuadDim && e.on() && !moves && (!lines_held_ || e.a < 256))
        edge_sheet(now);
    if (lines_held_) {
        e.fade.start += now - e.seen;
    } else if (moves) {
        e.fade.set(kOne);
    } else if (!e.on()) {
        e.fade.set(0);
    } else {
        if (e.cut && !edge_whole())
            e.fade.set(kOne);
        if (e.fade.to != 0 && (!kQuadDim || edge_whole()))
            e.fade.run(now, kOne, 0, ms(tok::motion_focusAlpha), Curve::Linear);
    }
    e.seen = now;
    int a = std::exchange(e.a, alpha256(e.fade.at(now)));
    return e.on() && (a != e.a || (kQuadDim && plain_.live && e.cut != (e.a < 256 && edge_whole())));
}

bool NowPlaying::edge_held() const
{
    const PlainEdge& e = plain_.edge;
    return e.slot >= 0 && e.ver && sheets_[0][e.slot].ver == e.ver && e.gen == plain_.gen && e.key[0] == e.at[0] &&
           e.key[1] == e.at[1];
}

void NowPlaying::edge_sheet(int64_t now)
{
    PlainEdge& e = plain_.edge;
    int slot = edge_held() ? -1 : sheet_slot(false, 1, 0);
    if (slot < 0)
        return;
    Sheet t;
    for (const PlainRow& k : plain_rows_) {
        const GlyphRun& w = plain_lines_[(size_t)k.line];
        auto [up, down] = run_ink(w);
        int y0 = k.base - up - plain_.y, y1 = k.base + down - plain_.y;
        if (std::any_of(e.at, e.at + 2, [&](const EdgeRow& r) { return r.line >= 0 && y0 < r.r.y1 && y1 > r.r.y0; }) &&
            !sheet_add(t, k.line, kEdgeRow, {w}, 1, sz().npAlbumPitch, 0, lyr_dir_ == Dir::Rtl))
            return;
    }
    if (t.entries.empty())
        return;
    t.last = true;
    t.ver = ++sheet_ver_;
    t.text = sheet_gen_;
    e.slot = slot;
    e.ver = t.ver;
    e.gen = plain_.gen;
    e.key[0] = e.at[0];
    e.key[1] = e.at[1];
    e.ask_at = now;
    sheets_[0][slot] = std::move(t);
}

void NowPlaying::edge_draws()
{
    PlainEdge& e = plain_.edge;
    e.cut = plain_.live && plain_shown() && e.on() && e.a < 256 && edge_whole();
    if (!e.cut)
        return;
    const Sheet& s = sheets_[0][e.slot];
    int x = px(tok::edge);
    for (const EdgeRow& r : e.at)
        for (const PlainRow& k : plain_rows_) {
            auto n = std::find_if(s.entries.begin(), s.entries.end(),
                                  [&](const SheetEntry& o) { return o.line == k.line; });
            int full = plain_alpha((size_t)k.line), a = k.edge ? full * e.a >> 8 : full;
            if (r.line < 0 || n == s.entries.end() || a <= 0 || (int)lyr_draws_.size() >= kLyrLines)
                continue;
            LyrDraw d;
            d.layer = (uint16_t)(kNpLyr0 + e.slot);
            d.ver = s.ver;
            d.line = k.line;
            d.x = x;
            d.y = k.base - n->base;
            d.a = a;
            d.src = Rect{0, n->y0, s.w, n->y1};
            d.clip = Rect{r.r.x0, r.r.y0 + plain_.y, r.r.x1, r.r.y1 + plain_.y};
            if (!d.clip.intersect(Rect{x, d.y + n->y0, x + s.w, d.y + n->y1}).empty())
                lyr_draws_.push_back(d);
        }
}

bool NowPlaying::edge_owed(int64_t now) const
{
    const PlainEdge& e = plain_.edge;
    if (!e.on() || lines_held_ || !plain_shown() || plain_scroll_.moving() || plain_drag_)
        return false;
    if (kQuadDim && !edge_whole())
        return edge_held() && now - e.ask_at < kSheetHoldMs;
    return e.a > 0 || (kQuadDim && plain_.live && !e.cut);
}

void NowPlaying::paint_plain(Canvas& c, const Rect* part)
{
    int x64 = to64(tok::edge), right64 = to64(tok::canvasW - tok::edge);
    int cap = px(tok::scrollbar_x), pitch = px(sz().npAlbumPitch);
    bool rtl = lyr_dir_ == Dir::Rtl;
    for (const PlainRow& k : plain_rows_) {
        int full = plain_alpha((size_t)k.line), a = k.edge ? full * plain_.edge.a >> 8 : full;
        if (a <= 0 || (part && (k.y0 - pitch >= part->y1 || k.y1 + pitch <= part->y0)))
            continue;
        const GlyphRun& w = plain_lines_[(size_t)k.line];
        int x = rtl ? right64 - w.width64 : x64;
        Ink ink(c, InkRole::Plane, kPartTitle, k.line);
        if (!part) {
            draw_row(c, k.line, w, x, k.base, a, k.clip, cap, k.y0, k.y1);
        } else if (!row_ink(c, w, x, k.base, a, Rect{k.clip.x0, k.clip.y0, plain_right(w), k.clip.y1})) {
            mark(kSiteDrawRow);
        }
    }
    if (part)
        return;
    Ink ink(c, InkRole::Plane, kPartTitle, kInkThumb);
    draw_thumb(c, plain_thumb_);
}

NowPlaying::Backdrop NowPlaying::backdrop(int64_t at) const
{
    int64_t now = bd_now(at);
    Backdrop b;
    int fade = ms(tok::motion_backdropFade);
    int64_t e = bd_fade_at_ >= 0 ? now - bd_fade_at_ : bd_ms_;
    fx f = progress(e, bd_ms_);
    if (bd_)
        b.a = alpha256(f);
    if ((mix_ || bd_prev_ || (handed_ && bd_)) && e < bd_ms_)
        b.old_a = alpha256(kOne - f);
    int out = handed_out_ >= 0 ? alpha256(kOne - progress(now - handed_out_, fade)) : 256;
    if (handed_ && (!bd_ || handed_from_ >= 0 || handed_out_ >= 0))
        b.hand = ((handed_from_ >= 0 ? alpha256(progress(now - handed_from_, fade)) : 256) * out + 128) >> 8;
    if (next_ && handed_ && !bd_)
        b.a = (alpha256(progress(now - next_at_, fade)) * (next_out_ ? out : 256) + 128) >> 8;
    if (b.a > 0 || b.old_a > 0 || b.hand > 0)
        b.dim = alpha256(fx_mul(dim_at(at), tok::scrim_sheet_alpha));
    return b;
}

bool NowPlaying::backdrop_stale(int64_t now) const { return !(backdrop(now) == bd_drawn_); }

uint32_t NowPlaying::strip_avg(const Image& img) const
{
    int y0 = px(kNpStatus.top), y1 = std::min(img.h, y0 + px(kNpStatus.height));
    int x0 = strip_x0_ < 0 ? img.w / 2 : strip_x0_, x1 = std::min(img.w, px(canvas_w() - kNpStatus.right));
    uint32_t r = 0, g = 0, b = 0, n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x += 2, n++) {
            uint32_t p = LiveF::unpack(img.at(x, y));
            r += p >> 16 & 255;
            g += p >> 8 & 255;
            b += p & 255;
        }
    return n ? r / n << 16 | g / n << 8 | b / n : palette(dark_scheme()).bg;
}

uint32_t NowPlaying::strip_mean(const std::shared_ptr<const Image>& img) const
{
    for (const StripMean& m : strip_means_)
        if (m.of.lock() == img)
            return m.rgb;
    StripMean& m = strip_means_[strip_mean_at_];
    strip_mean_at_ = (strip_mean_at_ + 1) % (int)std::size(strip_means_);
    m.of = img;
    m.rgb = strip_avg(*img);
    return m.rgb;
}

uint32_t NowPlaying::strip_under_mean(const Image* img, uint32_t gen) const
{
    if (!img)
        return palette(dark_scheme()).bg;
    if (strip_under_rgb_.of != img || strip_under_rgb_.gen != gen)
        strip_under_rgb_ = {img, gen, strip_avg(*img)};
    return strip_under_rgb_.rgb;
}

uint32_t NowPlaying::strip_own(int64_t at) const
{
    if (backdrop_waits())
        return palette(dark_scheme()).bg;
    Backdrop b = backdrop(at);
    if (b.a >= 128 && bd_ && bd_->plain)
        return strip_mean(bd_->plain);
    if (b.a >= 128 && !bd_ && next_)
        return strip_mean(next_);
    if (b.old_a >= 128 && mix_)
        return mix_strip_;
    if (b.old_a >= 128 && bd_prev_)
        return strip_mean(bd_prev_);
    if (handed_ && std::max(b.hand, b.old_a) >= 128)
        return strip_mean(handed_);
    return palette(dark_scheme()).bg;
}

bool NowPlaying::strip_dark(int64_t now) const
{
    const Image* under = nullptr;
    uint32_t gen = 0;
    bool saver = strip_under_ && strip_under_(now, under, gen);
    uint32_t bg = palette(dark_scheme()).bg, rgb = saver ? strip_under_mean(under, gen) : strip_own(now);
    if (rgb == bg)
        return false;
    if (!saver && backdrop(now).dim * 2 >= rest_dim())
        rgb = blend_px(rgb, bg, rest_dim());
    if (!saver && scrimmed_)
        rgb = blend_px(rgb, palette(dark_scheme()).black, alpha256(tok::scrim_overlay_alpha));
    if (rgb != strip_for_) {
        strip_for_ = rgb;
        strip_dark_ = contrast_of(luma_of(palette(dark_scheme()).ink), luma_of(rgb)) < kStripContrast;
    }
    return strip_dark_;
}

bool NowPlaying::fold_cross(const Backdrop& b, const Image* was) const
{
    return kPix16 && b.old_a > 0 && was && b.dim > 0 && b.dim == rest_dim() && bd_prev_fold_ && bd_ && bd_->folded;
}

BackdropProgram NowPlaying::backdrop_program(const Backdrop& b) const
{
    BackdropProgram p;
    p.fill = p.dim = palette(dark_scheme()).bg;
    int k = b.dim;
    const Image* was = mix_ ? mix_.get() : bd_prev_.get();
    const Image* cur = bd_ ? bd_->plain.get() : nullptr;
    if (next_ && handed_ && !bd_) {
        p.src[0] = frame_view(handed_.get());
        p.a[0] = b.hand;
        p.src[1] = frame_view(next_.get());
        p.a[1] = b.a;
        p.k = k;
    } else if (b.a < 256 && cur && b.old_a > 0 && !was && handed_) {
        p.src[0] = frame_view(handed_.get());
        p.a[0] = handed_from_ >= 0 || handed_out_ >= 0 ? b.hand : 256;
        p.src[1] = frame_view(cur);
        p.a[1] = b.a;
        p.k = k;
    } else if (b.a >= 256 && cur) {
        if (k > 0 && bd_->folded && k == rest_dim()) {
            p.copy = frame_view(bd_->folded.get());
        } else {
            p.copy = frame_view(cur);
            p.k = k;
        }
    } else if (b.a > 0 && cur) {
        if (fold_cross(b, was)) {
            p.copy = frame_view(bd_prev_fold_.get());
            p.src[0] = frame_view(bd_->folded.get());
            p.a[0] = b.a;
        } else if (b.old_a > 0 && was) {
            p.copy = frame_view(was);
            p.src[0] = frame_view(cur);
            p.a[0] = b.a;
            p.k = k;
        } else {
            p.src[0] = frame_view(cur);
            p.a[0] = (b.a * (256 - k) + 128) >> 8;
        }
    } else if (b.old_a > 0 && was && fold_cross(b, was)) {
        p.copy = frame_view(bd_prev_fold_.get());
    } else if (b.old_a > 0 && was) {
        p.src[0] = frame_view(was);
        p.a[0] = (b.old_a * (256 - k) + 128) >> 8;
    } else if (b.hand > 0 && handed_) {
        p.src[0] = frame_view(handed_.get());
        p.a[0] = (b.hand * (256 - k) + 128) >> 8;
    }
    return p;
}

void NowPlaying::paint_backdrop(Canvas& c, const Backdrop& b, Rect r)
{
    prof::Scope ps(prof::Backdrop);
    Rect clip = r.intersect(c.clip());
    if (clip.empty())
        return;
    int k = b.dim;
    if (x888_shade(b)) {
        int shade[kPortraitH];
        for (int y = 0; y < kPortraitH; y++)
            shade[y] = kShade.a[y] + (((256 - kShade.a[y]) * k + 128) >> 8);
        backdrop_layer(c, *bd_->x888, clip, shade);
        log_form("shade");
        return;
    }
    BackdropProgram p = backdrop_program(b);
    int n = 0;
    bool base = p.copy.px != nullptr;
    for (int j = 0; j < 2; j++) {
        n += p.src[j].px && p.a[j] > 0 && p.a[j] < 256;
        base = base || (p.src[j].px && p.a[j] >= 256);
    }
    static const char* const kForms[3][2][2] = {{{"fill", "fill dim"}, {"copy", "copy dim"}},
                                                {{"fade", "fade dim"}, {"cross", "cross dim"}},
                                                {{"hand+next", "hand+next dim"}, {"cross+next", "cross+next dim"}}};
    bool folded = bd_prev_fold_ && p.copy.px == bd_prev_fold_->mem.data();
    log_form(folded ? "cross folded" : kForms[n][base][p.k > 0]);
    backdrop_mix(c, {clip}, p);
}

void NowPlaying::log_form(const char* form)
{
    if (form == bd_form_)
        return;
    bd_form_ = form;
    log_info("funeos: np backdrop %s\n", form);
}

bool NowPlaying::x888_shade(const Backdrop& b) const
{
    return b.a >= 256 && bd_ && bd_->plain && bd_->x888 && b.dim > 0 && !(bd_->folded && b.dim == rest_dim());
}

void NowPlaying::shade(Canvas& c, const fd::Backdrop& b, Rect clip) { backdrop_layer(c, b, clip); }

SideSlots NowPlaying::side_slots() const
{
    const NpLay& l = np_lay();
    SideSlots s;
    for (int i = 0; i < 4; i++) {
        s.x[i] = px(l.column ? l.ring_x[2] : l.mark_x);
        s.y[i] = px(slot_y(l.column ? i : 3));
    }
    s.d = px(tok::npRing);
    s.stroke = px(tok::npRingStroke);
    s.side = l.column;
    Scope scope(Fit::Kept, "np");
    s.text = Rect{px(l.text_x), px(l.artist_y) - px(fx_mul(tok::capHeight, artist_role().size)), px(l.text_right),
                  px(l.album_y) + fonts_.descent(album_role().style().px)};
    return s;
}

const int* NowPlaying::backdrop_shade() { return kShade.a; }

const int* NowPlaying::backdrop_folded() { return kFolded.a; }

std::shared_ptr<BdImage> NowPlaying::test_image(std::shared_ptr<const fd::Backdrop> x, uint64_t key, bool fold)
{
    if (!x || x->w != kPortraitW || x->h != kPortraitH)
        return nullptr;
    auto frame = [&x](const int* shade) {
        std::shared_ptr<Image> f = screen_frame();
        Canvas c(Surface{f->mem.data()});
        backdrop_layer(c, *x, kScreen, shade);
        return f;
    };
    auto b = std::make_shared<BdImage>();
    b->key = key;
    b->plain = frame(kShade.a);
    if (fold)
        b->folded = frame(kFolded.a);
    if (!board::kBackdropRows)
        b->x888 = std::move(x);
    return b;
}

NowPlaying::Backdrop NowPlaying::backdrop_step(int64_t now)
{
    Backdrop b = backdrop(now);
    bd_seen_ = bd_seen_ || bd_;
    if ((mix_ || bd_prev_) && b.old_a == 0) {
        mix_.reset();
        bd_prev_.reset();
        bd_prev_fold_.reset();
        if (!bd_ || b.a >= 256)
            bd_fade_at_ = -1;
        if (freed_)
            freed_();
    }
    if (handed_ && bd_ && b.old_a == 0)
        handed_.reset();
    if (bd_prev_fold_ && b.dim != rest_dim())
        bd_prev_fold_.reset();
    return b;
}

void NowPlaying::draw_backdrop(Canvas& c, int64_t now, Rect r, Rect skip)
{
    ops_gen_++;
    Scope scope(Fit::Kept, "np");
    Backdrop b = backdrop_step(now);
    Rect k = skip.intersect(r);
    if (k.empty()) {
        paint_backdrop(c, b, r);
    } else {
        paint_backdrop(c, b, {r.x0, r.y0, r.x1, k.y0});
        paint_backdrop(c, b, {r.x0, k.y0, k.x0, k.y1});
        paint_backdrop(c, b, {k.x1, k.y0, r.x1, k.y1});
        paint_backdrop(c, b, {r.x0, k.y1, r.x1, r.y1});
    }
    bd_drawn_ = b;
}

void NowPlaying::set_backdrop(std::shared_ptr<BdImage> img, int64_t now, bool cut, int64_t at, bool late)
{
    ops_gen_++;
    Scope scope(Fit::Kept, "np");
    if (band_.f && img == band_.img)
        return;
    if (band_.f && !cut && !land_next_) {
        band_.img = std::move(img);
        band_.at = at >= 0 ? at - (now - band_.t1) : -1;
        return;
    }
    mix_flush(now);
    if (img == bd_)
        return;
    if (std::exchange(land_next_, false) || cut) {
        bool leg = !bd_ && handed_ && handed_from_ >= 0 && now - handed_from_ < ms(tok::motion_backdropFade);
        int64_t from = leg ? handed_from_ : -1;
        bool held = bd_ || mix_ || bd_prev_ || bd_prev_fold_ || handed_;
        bd_ = std::move(img);
        bd_gen_++;
        mix_.reset();
        bd_prev_.reset();
        bd_prev_fold_.reset();
        handed_.reset();
        next_.reset();
        bd_fade_at_ = bd_ ? from : -1;
        bd_ms_ = ms(tok::motion_backdropFade);
        bd_deferred_ = false;
        bd_seen_ = true;
        mark(kSiteBackdropSet);
        if (held && freed_)
            freed_();
        return;
    }
    Backdrop cur = backdrop(now);
    uint32_t strip = strip_own(now);
    int dim = cur.dim;
    cur.dim = 0;
    if (cur.a >= 256 && bd_) {
        mix_.reset();
        bd_prev_fold_.reset();
        if (kPix16 && bd_->folded && dim > 0 && dim == rest_dim() && fold_room_ && fold_room_())
            bd_prev_fold_ = bd_->folded;
        if (bd_->folded) {
            bd_->folded.reset();
            bd_->gen++;
        }
        bd_prev_ = bd_->plain;
        handed_.reset();
    } else if (cur.a > 0 || cur.old_a > 0) {
        bool own = !mix_ || !(cur.a > 0 && bd_) || (kQuadDim && mix_bands_);
        std::unique_ptr<Image> f = own ? screen_frame() : nullptr;
        std::unique_ptr<Image> g =
            kPix16 && dim > 0 && dim == rest_dim() && fold_room_ && fold_room_() ? screen_frame() : nullptr;
        if (f && mix_bands_) {
            band_.f = std::move(f);
            band_.g = std::move(g);
            band_.img = std::move(img);
            band_.cur = cur;
            band_.dim = dim;
            band_.t1 = band_.now = now;
            band_.at = at;
            band_.row = 0;
            return;
        }
        mix_record(cur);
        if (g) {
            Backdrop k = cur;
            k.dim = dim;
            Canvas gc(Surface{g->mem.data()});
            paint_backdrop(gc, k, kScreen);
        }
        Canvas fc(Surface{(f ? f : mix_)->mem.data()});
        paint_backdrop(fc, cur, kScreen);
        mix_gen_++;
        mix_strip_ = strip;
        if (f)
            mix_ = std::move(f);
        bd_prev_.reset();
        bd_prev_fold_ = std::move(g);
        handed_.reset();
    } else {
        mix_.reset();
        bd_prev_.reset();
        bd_prev_fold_.reset();
    }
    bd_ = std::move(img);
    bd_gen_++;
    bd_ms_ = ms(late && bd_ && !mix_ && !bd_prev_ ? tok::motion_saverFade : tok::motion_backdropFade);
    bd_fade_at_ = bd_ || mix_ || bd_prev_ ? (at >= 0 ? at : now) : -1;
    bd_deferred_ = at >= 0 && bd_fade_at_ >= 0;
    bd_seen_ = !bd_;
    mark(kSiteBackdropNone);
}

void NowPlaying::mix_band(int64_t now)
{
    if (!band_.f)
        return;
    if (bd_hold_ < 0 && trim_due(now)) {
        mix_flush(now);
        return;
    }
    Scope scope(Fit::Kept, "np");
    band_.now = std::max(band_.now, now);
    if (band_.row >= kPortraitH) {
        mix_take(band_.now);
        return;
    }
    int rows = (kPortraitH + kMixBandCount - 1) / kMixBandCount, y1 = std::min(kPortraitH, band_.row + rows);
    paint_band(y1);
    band_.row = y1;
}

void NowPlaying::mix_flush(int64_t now)
{
    if (!band_.f)
        return;
    Scope scope(Fit::Kept, "np");
    paint_band(kPortraitH);
    band_.row = kPortraitH;
    mix_take(std::max(band_.now, now));
}

void NowPlaying::paint_band(int y1)
{
    if (band_.row >= y1)
        return;
    Rect r{0, band_.row, kPortraitW, y1};
    if (band_.g) {
        Backdrop k = band_.cur;
        k.dim = band_.dim;
        Canvas gc(Surface{band_.g->mem.data()});
        paint_backdrop(gc, k, r);
    }
    Canvas fc(Surface{band_.f->mem.data()});
    paint_backdrop(fc, band_.cur, r);
}

void NowPlaying::mix_take(int64_t now)
{
    ops_gen_++;
    mix_strip_ = strip_own(now);
    mix_record(band_.cur);
    MixBand b = std::move(band_);
    band_ = MixBand{};
    mix_ = std::move(b.f);
    mix_gen_++;
    bd_prev_.reset();
    bd_prev_fold_ = std::move(b.g);
    handed_.reset();
    int64_t pause = bd_hold_ >= 0 ? 0 : now - b.t1;
    bd_ = std::move(b.img);
    bd_gen_++;
    bd_ms_ = ms(tok::motion_backdropFade);
    bd_fade_at_ = bd_ || mix_ || bd_prev_ ? (b.at >= 0 ? b.at + pause : now) : -1;
    bd_deferred_ = b.at >= 0 && bd_fade_at_ >= 0;
    bd_seen_ = !bd_;
    mark(kSiteMixTake);
}

void NowPlaying::set_variant(bool v, int64_t now)
{
    Scope scope(Fit::Kept, "np");
    if (v == variant_ && (!v || web_src_ == web_track_))
        return;
    variant_ = v;
    plain_down_ = plain_drag_ = plain_caught_ = false;
    plain_scroll_.end_drag();
    if (v) {
        lyrics_mode_ = false;
        web_src_ = web_track_;
    }
    lyric_reset();
    settle_presses();
    sync(now);
}

void NowPlaying::ticks_clock(int64_t now, int64_t& pos, int64_t& dur) const
{
    pos = phone_shown()   ? phone_->position_ms(now)
          : seeking_      ? seek_target()
          : key_seeking() ? key_seek_->pos
          : web_shown()   ? web_->position_ms(now)
          : player_       ? player_->position_ms()
                          : 0;
    dur = key_seeking() && !seeking_ ? key_seek_->dur : shown_.dur;
}

NowPlaying::Ticks NowPlaying::ticks_at(int64_t now) const
{
    Ticks k;
    int64_t pos = 0, dur = 0;
    ticks_clock(now, pos, dur);
    bool held = held_times(now, pos, dur);
    Nout nout = held ? held_nout_ : nout_shown();
    if (variant_ && dur <= 0 && nout == Nout::None)
        return k;
    return ticks_of(pos, dur, nout == Nout::None && (held ? held_buf_ : buffering_shown()), nout);
}

int64_t NowPlaying::ticks_due(int64_t now) const
{
    if (!ticking())
        return -1;
    int64_t pos = 0, dur = 0;
    ticks_clock(now, pos, dur);
    pos = std::max<int64_t>(pos, 0);
    bool own = player_ && !phone_shown() && !web_shown();
    if (seeking_ || key_seeking() || buffering_shown() || nout_shown() != Nout::None || (own && player_->position_held()) ||
        (phone_shown() && phone_->position_at <= 0) || (dur > 0 && pos >= dur))
        return now + kTickMs;
    int64_t d = 1000 - pos % 1000;
    if (dur > 0) {
        Rect bar = bar_rect();
        int64_t w = std::max(1, bar.x1 - bar.x0), fill = pos * w / dur;
        d = std::min(d, (dur - pos) % 1000 + 1);
        int64_t q = fill_step(dur, w), next = ((fill / q + 1) * q * dur + w - 1) / w;
        int64_t line = std::max<int64_t>(next - pos, kTickMs);
        if (line + kTickMs < d)
            d = line;
    }
    uint32_t sp = own ? player_->applied_speed() : 100;
    if (sp && sp != 100)
        d = (d * 100 + sp - 1) / sp;
    return now + std::max<int64_t>(d, 1);
}

int64_t NowPlaying::tick_after(int64_t now)
{
    int64_t due = ticks_due(now), pos = 0, dur = 0;
    ticks_clock(now, pos, dur);
    if (due < 0 || pos != tick_pos_ || now > next_tick_ + kTickMs) {
        tick_pos_ = pos;
        tick_pos_at_ = now;
    }
    int64_t least = std::clamp<int64_t>(now - tick_pos_at_, 16, kTickMs);
    return due < 0 ? now + kTickMs : std::clamp<int64_t>(due + 8, now + least, now + 2 * kTickMs);
}

NowPlaying::Ticks NowPlaying::ticks_of(int64_t pos, int64_t dur, bool buffering, Nout nout) const
{
    Ticks k;
    Rect bar = bar_rect();
    int w = bar.x1 - bar.x0;
    k.on = true;
    k.y = bar.y0;
    k.w = w;
    k.fill = dur > 0 ? (int)(std::clamp<int64_t>(pos, 0, dur) * w / dur) : 0;
    k.left = nout == Nout::Output ? "NO AUDIO OUTPUT"
             : nout == Nout::Plug ? "NOTHING PLUGGED IN"
             : air_shown()        ? row_upper(*air_)
             : buffering          ? "BUFFERING"
                                  : format_time(pos);
    if (dur > 0 && !buffering && nout == Nout::None)
        k.rem = "-" + format_time(dur - std::min(pos, dur));
    k.wide = !np_lay().narrow && dur >= kHourMs;
    return k;
}

void NowPlaying::paint_ticks(Canvas& c, const Ticks& k, int oy)
{
    if (!k.on)
        return;
    Rect bar = bar_rect();
    int dy = k.y - bar.y0 - oy;
    bar.y0 += dy;
    bar.y1 += dy;
    {
        Ink ink(c, InkRole::Sub, kPartBar);
        c.blend(bar, kWhite, alpha256(tok::npBarTrack) * parts_.content >> 8);
        c.blend({bar.x0, bar.y0, bar.x0 + k.fill, bar.y1}, accent(Scheme::Dark), parts_.content);
    }
    TextStyle ts = time_role().style();
    int a = alpha256(NowPlaying::kTimeRole.alpha);
    int base = px(np_lay().progress_y + time_base()) + under_dy() + dy;
    int sx = to64(tok::npArtX);
    {
        Ink ink(c, InkRole::Sub, kPartTimeL);
        draw_text(c, ts, k.left, sx, base, a, kScreen);
    }
    if (!k.rem.empty()) {
        Ink ink(c, InkRole::Sub, kPartTimeR);
        draw_text(c, ts, k.rem, rem_x64(k), base, a, kScreen);
    }
}

int NowPlaying::rem_x64(const Ticks& k)
{
    TextStyle ts = time_role().style();
    int pair = fonts_.width64(ts, k.left.c_str()) + to64(tok::npTimePairGap) + fonts_.width64(ts, k.rem.c_str());
    int cut = art_cut() << 6;
    bool wide = k.wide || pair > to64(np_lay().art) - cut;
    int right = wide ? to64(np_lay().time_right) : to64(tok::npArtX + np_lay().art) - cut;
    return (right - fonts_.width64(ts, k.rem.c_str()) + 32) & ~63;
}

int NowPlaying::ticks_damage(const Ticks& a, const Ticks& b, Rect* out)
{
    Scope scope(Fit::Kept, "np");
    if (a.on != b.on || a.y != b.y || a.w != b.w)
        return -1;
    int n = 0;
    Rect bar = bar_rect();
    if (a.fill != b.fill)
        out[n++] = Rect{bar.x0 + std::min(a.fill, b.fill), bar.y0, bar.x0 + std::max(a.fill, b.fill), bar.y1};
    TextStyle ts = time_role().style();
    int base = px(np_lay().progress_y + time_base()) + under_dy();
    auto run = [&](const std::string& s0, int x0, const std::string& s1, int x1) {
        if (s0 == s1 && x0 == x1)
            return true;
        int from = 0;
        while (x0 == x1 && from < (int)std::min(s0.size(), s1.size()) && s0[(size_t)from] == s1[(size_t)from])
            from++;
        Rect r0, r1;
        if (!fonts_.raster_box(ts, s0.c_str(), x0, base, from, r0) ||
            !fonts_.raster_box(ts, s1.c_str(), x1, base, from, r1))
            return false;
        if (Rect r = r0.unite(r1); !r.empty())
            out[n++] = r;
        return true;
    };
    int x = to64(tok::npArtX);
    return run(a.left, x, b.left, x) && run(a.rem, rem_x64(a), b.rem, rem_x64(b)) ? n : -1;
}

void NowPlaying::ticks_slots(const Ticks& k)
{
    Scope scope(Fit::Kept, "np");
    TextStyle ts = time_role().style();
    int base = px(np_lay().progress_y + time_base()) + under_dy();
    Rect r;
    if (fonts_.raster_box(ts, k.left.c_str(), to64(tok::npArtX), base, 0, r))
        ticks_slot_[0] = ticks_slot_[0].unite(r);
    if (fonts_.raster_box(ts, k.rem.c_str(), rem_x64(k), base, 0, r))
        ticks_slot_[1] = ticks_slot_[1].unite(r);
}

void NowPlaying::draw_times(Canvas& c, int64_t now, int oy)
{
    prof::Scope pn(prof::NpTimes);
    paint_ticks(c, ticks_at(now), oy);
    times_drawn(now);
}

void NowPlaying::times_drawn(int64_t now)
{
    nout_drawn_ = nout_at(now);
    next_tick_ = tick_after(now);
}

bool NowPlaying::held_times(int64_t now, int64_t& pos, int64_t& dur) const
{
    if (!slide_held(now))
        return false;
    pos = held_pos_;
    dur = held_.dur;
    return true;
}

Rect NowPlaying::bar_rect() const
{
    int side = art_side(), x0 = px(tok::npArtX), y0 = px(tok::npArtTop) + art_dy() + side + px(tok::npBarGap);
    return {x0, y0, x0 + side, y0 + px(tok::npBarHeight)};
}

void NowPlaying::ring_states(bool* on, const char** names, bool* text) const
{
    text[0] = text[1] = text[2] = false;
    if (book_rings()) {
        on[0] = on[1] = on[2] = false;
        names[0] = "-30";
        names[1] = speed_face(player_ ? player_->applied_speed() : kSpeedPct[1]);
        names[2] = "+30";
        text[0] = text[1] = text[2] = true;
        return;
    }
    on[0] = player_ && player_->shuffle();
    on[1] = player_ && player_->repeat() != fa::Repeat::Off;
    Heart h = heart();
    on[2] = h != Heart::None;
    names[0] = "shuffle";
    names[1] = player_ && player_->repeat() == fa::Repeat::One ? "repeatOne" : "repeat";
    names[2] = h == Heart::Disliked ? "heartBroken" : "heart";
    if (phone_shown()) {
        on[0] = false;
        on[1] = phone_->shuffle != "off";
        on[2] = phone_->repeat != "off";
        names[0] = phone_->playing() ? "pause" : "play";
        names[1] = "shuffle";
        names[2] = phone_->repeat == "singletrack" ? "repeatOne" : "repeat";
    } else if (web_shown()) {
        on[0] = web_->shuffle;
        on[1] = web_->repeat;
        names[1] = "repeat";
    }
}

void NowPlaying::ring_center(int i, fx& x, fx& y) const
{
    x = np_lay().ring_x[std::clamp(i, 0, 2)];
    y = slot_y(std::clamp(i, 0, 2));
}

void NowPlaying::draw_rings(Canvas& c, int64_t now, bool hide_focus, const RestLook* rest)
{
    prof::Scope pn(prof::NpRings);
    int size = px(tok::npRing);
    bool on[3] = {}, text[3] = {};
    const char* names[3] = {};
    if (!rest) {
        heart_drawn_ = svc_heart();
        ring_states(on, names, text);
    }
    focus_drawn_ = -1;
    for (int i = 0; i < 3; i++) {
        const RingLook* look = rest ? &rest->ring[i] : nullptr;
        if (look ? !look->shown : !ring_shown(i))
            continue;
        Ink ink(c, InkRole::Row, i ? kPartRings : kPartShuffle);
        bool focused = look ? look->focus : !hide_focus && knob_shown(now) && !title_focus_ && ring_ == i;
        if (focused)
            focus_drawn_ = i;
        bool lit = look ? look->lit : variant_ && !web_src_ && i == 0 ? focused : on[i];
        if (look) {
            text[i] = look->text;
            names[i] = look->name;
        }
        fx ra = fx_mul(look ? look->ra : hide_alpha(now), parts_.rings << 8);
        fx ga = fx_mul(lit ? tok::alpha_full : tok::npOffAlpha, ra);
        int cx = px(np_lay().ring_x[i]), cy = rest ? rest->slot[i] : px(slot_y(i));
        if (!c.recs() && c.clip().intersect(Rect{cx - size, cy - size, cx + size, cy + size}).empty())
            continue;
        int stroke = px(focused ? tok::ringStrokeFocused : tok::npRingStroke);
        draw_ring_press(c, glyphs_, size, stroke, cx, cy, look ? look->look : press_[i].look(now),
                        alpha256(ra));
        bool one = !text[i] && !strcmp(names[i], "repeatOne");
        draw_centered(c,
                      one ? glyphs_.arc(size, stroke, tok::ringArcStart >> kFxBits, tok::npRepeatOneSweep >> kFxBits)
                          : glyphs_.ring(size, stroke),
                      cx, cy, kWhite, alpha256(ra));
        if (one) {
            double a = tok::npRepeatOneAt / 65536.0 * 3.14159265358979323846 / 180,
                   r = to_px(tok::npRepeatOneR) / 65536.0;
            draw_centered(c, glyphs_.glyph("one", px(tok::npRepeatOne)), cx + (int)std::lround(r * std::sin(a)),
                          cy - (int)std::lround(r * std::cos(a)), kWhite, alpha256(ga));
        }
        if (text[i])
            draw_face(c, names[i], cx, cy, alpha256(ra));
        else
            draw_centered(c, glyphs_.glyph(one ? "repeat" : names[i], size / 2), cx, cy, kWhite, alpha256(ga));
    }
}

void NowPlaying::draw_face(Canvas& c, const char* text, int cx, int cy, int a)
{
    TextStyle st = role::npRingText.style();
    int l = 0, r = 0, top = 0, bottom = 0;
    fonts_.ink64(st, text, l, r);
    fonts_.ink_rows(st, text, top, bottom);
    if (!fonts_.draw(c, st, text, cx * 64 - (l + r) / 2, cy - (top + bottom) / 2, kWhite, a))
        mark(kSiteDrawText);
}

void NowPlaying::icons(std::vector<Icon>& out)
{
    Scope scope(Fit::Kept, "np");
    int size = px(tok::npRing);
    out.push_back({nullptr, size, px(tok::ringStrokeFocused)});
    out.push_back({nullptr, size, px(tok::npRingStroke)});
    for (const char* n : {"shuffle", "repeat", "heart", "heartBroken", "play", "pause"})
        out.push_back({n, size / 2});
    out.push_back({"one", px(tok::npRepeatOne)});
    mic_icons(out, size / 2);
    out.push_back({"bluetooth", px(tok::npBtGlyph)});
    back_ring_icons(out, kNpBackRing);
    status_icons(out, kNpStatus);
}

void NowPlaying::warm(const std::string& artist, const std::string& album, const std::string& title,
                      const std::vector<std::string>& next, std::vector<WarmText>& out) const
{
    Scope scope(Fit::Kept, "np");
    if (lyrics_shown()) {
        warm_add(out, lyric_role(true).style(), title, Dir::Auto);
        warm_add(out, lyric_role(false).style(), next.empty() ? kNoText : next[0], Dir::Auto);
        return;
    }
    warm_add(out, artist_role().style(), artist);
    warm_add(out, album_role().style(), album);
    warm_add(out, title_role().style(), title);
    for (const std::string& n : next)
        warm_add(out, next_role(variant_).style(), n);
}

void NowPlaying::warm_shown(std::vector<WarmText>& out) const
{
    Scope scope(Fit::Kept, "np");
    Shown s = current();
    if (variant_ || !s.from.empty())
        warm_add(out, from_role().style(), s.from);
    std::vector<std::string> next{s.next};
    for (int i = 1; i < laid_lines(); i++)
        next.push_back(s.later[(size_t)i - 1]);
    warm(s.artist, s.album_title, s.title, next, out);
    if (s.book && !variant_) {
        for (const char* face : {"-30", "+30"})
            warm_add(out, role::npRingText.style(), face);
        for (const char* face : kSpeedFace)
            warm_add(out, role::npRingText.style(), face);
    }
}

void NowPlaying::warm_lyrics(const Lyrics& l, Dir d, int line, bool shown, std::vector<WarmText>& out)
{
    Scope scope(Fit::Kept, "np");
    const TextStyle small = lyric_role(false).style();
    size_t at = (size_t)std::max(line, 0), from = out.size();
    int room = (int)((np_lay().lyric_bottom - np_lay().lyric_top) / sz().npNextPitch);
    for (size_t k = at; k < l.lines.size() && room > 0; k++) {
        const LrcLine& x = l.lines[k];
        Dir level = lyric_line_dir(x.text, d);
        if (shown && k < at + 3)
            warm_add(out, lyric_role(true).style(), x.text, level);
        warm_add(out, small, x.text, level);
        room -= !x.text.empty();
        for (const LrcRole& r : x.roles) {
            if (k >= at + 3)
                break;
            warm_add(out, small, r.text, lyric_line_dir(r.text, d));
        }
    }
    if (at > 0 && at <= l.lines.size()) {
        const LrcLine& x = l.lines[at - 1];
        warm_add(out, small, x.text, lyric_line_dir(x.text, d));
        for (const LrcRole& r : x.roles)
            if (r.kind == LrcRoleKind::Background)
                warm_add(out, small, r.text, lyric_line_dir(r.text, d));
    }
    size_t rows = (size_t)((np_lay().lyric_bottom - np_lay().lyric_top) / sz().npAlbumPitch) + 1;
    for (size_t k = 0; l.lines.empty() && k < std::min(rows, l.plain.size()); k++)
        warm_add(out, sz().npPlainAlbum.style(), l.plain[k], lyric_line_dir(l.plain[k], d));
    if (l.credit.on() && (l.lines.empty() ? l.plain.size() < rows : room > 0))
        warm_add(out, small, credit_words(l.credit), Dir::Ltr);
    for (; from < out.size(); from++)
        out[from].spare = true;
}

void NowPlaying::note_by(const char* site, bool full)
{
    int at = 0;
    while (at < by_n_ && !(by_full_[at] == full && !strcmp(by_[at], site)))
        at++;
    if (at == by_n_ && by_n_ == 4)
        at = 0;
    else if (at == by_n_)
        by_n_++;
    for (int i = at; i + 1 < by_n_; i++) {
        by_[i] = by_[i + 1];
        by_full_[i] = by_full_[i + 1];
    }
    by_[by_n_ - 1] = site;
    by_full_[by_n_ - 1] = full;
}

std::string NowPlaying::sites_line() const
{
    std::string l;
    for (int s = 0; s < kSites; s++)
        if (sites_[s >> 6] >> (s & 63) & 1)
            l += std::string(l.empty() ? "" : " ") + kSiteName[s];
    for (int i = 0; i < by_n_; i++)
        l += std::string(by_full_[i] ? " full_redraw:" : " invalidate:") + by_[i];
    return l;
}

void NowPlaying::take_sites()
{
    if (!twin_ && (log_info_on() || sites_shot_)) {
        compares_++;
        std::string l = sites_line();
        sites_taken_ = l;
        if (log_info_on() && l != sites_logged_) {
            log_info("funeos: np sites %s\n", l.empty() ? "none" : l.c_str());
            sites_logged_ = l;
        }
    }
    unmark();
}

void NowPlaying::fade_line(int64_t now)
{
    const int64_t at[4] = {bd_fade_at_, handed_from_, handed_out_, next_at_};
    if (std::equal(at, at + 4, fade_logged_))
        return;
    std::copy(at, at + 4, fade_logged_);
    auto age = [&](int64_t t) { return t < 0 ? std::string("off") : std::to_string(now - t); };
    std::string l = sites_line();
    log_info("funeos: np fade at %lld bd %s from %s out %s next %s, sites %s\n", (long long)now, age(at[0]).c_str(),
             age(at[1]).c_str(), age(at[2]).c_str(), age(at[3]).c_str(), l.empty() ? "none" : l.c_str());
}

void NowPlaying::render(Canvas& c, int64_t now, bool hide_focus, bool backdrop, uint32_t under, NpParts parts, Rect band)
{
    ops_gen_++;
    Scope scope(Fit::Kept, "np");
    parts_ = parts;
    rest_owed_ = true;
    ground_ = backdrop ? -1 : (int64_t)under;
    slide_step(now);
    bool sliding = drag_.live || drag_.d != 0 || slide_busy(), held = slide_held(now);
    const HeldView* hv = held_view_.on && held_view_.land ? &held_view_ : nullptr;
    const Shown& t = hv ? hv->shown : kept_.text >= 0 ? kept_.shown : held ? held_ : shown_;
    take_sites();
    seek_dirty_ = false;
    art_drawn_ = nullptr;
    art_a_ = 256;
    if (!plain_shown())
        plain_fade_.track(false, false, now);
    c.set_bound(band.intersect(c.bound()));
    c.set_clip(band);
    if (InkRecs* r = c.recs())
        r->clear(c.clip());
    const bool cull = !c.recs();
    auto seen = [&](Rect r) { return !cull || !r.intersect(c.clip()).empty(); };
    int tile = np_art_px(), side = art_row_side(), ax = px(tok::npArtX), ay = art_row_y();
    const Image* phone_art =
        phone_shown() && art_ && art_->matches(phone_->address, shown_.img) && art_->cover().w == tile
            ? &art_->cover()
            : nullptr;
    bool art_cover =
        !lyrics_shown() && !sliding && parts.content >= 256 && (!phone_shown() || phone_art) && !art_blank();
    if (backdrop)
        draw_backdrop(c, now, band, art_cover ? Rect{ax, ay, ax + side, ay + side} : Rect{});
    else
        c.ground(band, under);
    if (parts.ground_a > 0 && parts.ground)
        c.blit(*parts.ground, 0, 0, parts.ground_a);
    else if (parts.ground_a > 0)
        c.blend(band, palette(dark_scheme()).bg, parts.ground_a);
    parts_.ground = nullptr;
    {
        Ink ink(c, InkRole::Own, 0);
        draw_back_ring(c, glyphs_, hide_focus, press_[kBackPress].look(now), kNpBackRing, parts.back);
    }
    fx mark_press = press_[kMarkPress].draw(now);
    Rect text_clip{px(np_lay().text_x), 0, px(np_lay().text_right), kPortraitH};
    int top_dy = fx_round(to_px(parts.top_dy));
    const Drop* d = hv ? &hv->drop : kept_.text >= 0 ? &kept_.drop : nullptr;
    const Drop& dr = d ? *d : drop_ref(t);
    if (variant_ || (!t.from.empty() && !lyrics_shown())) {
        Ink ink(c, InkRole::Sub, kPartArtist);
        draw_lines(c, from_role().style(), t.from, dr.head[0], to64(np_lay().text_x), dr.base[0] + top_dy, dr.gap[0],
                   alpha256(from_role().alpha) * parts.top >> 8, text_clip, cull);
    }
    if (lyrics_shown()) {
        if (!skip_lines_)
            draw_lyrics(c, now);
        draw_rings(c, now, hide_focus);
        if (!skip_strip_ && seen(Rect{0, 0, kPortraitW, strip_low() + 1}))
            draw_status_bar(c, now);
        if (idle_moving(now))
            mark(kSiteLyricsIdle);
        if (slide_at_ >= 0)
            mark(kSiteLyricsSlide);
        if (backdrop && backdrop_runs(now))
            mark(kSiteLyricsBackdrop);
        if (pressing(now))
            mark(kSiteLyricsPress);
        return;
    }
    {
        Ink ink(c, InkRole::Plane, kPartArtist);
        draw_lines(c, artist_role().style(), t.artist, dr.head[1], to64(tok::npTextX), dr.base[1] + top_dy, dr.gap[1],
                   alpha256(artist_role().alpha) * parts.top >> 8, text_clip, cull);
    }
    {
        Ink ink(c, InkRole::Plane, kPartAlbum);
        draw_lines(c, album_role().style(), t.album_title, dr.head[2], to64(tok::npTextX), dr.base[2] + top_dy,
                   dr.gap[2], alpha256(album_role().alpha) * parts.top >> 8, row_clip(text_clip, dr.album_cut), cull);
    }
    if (art_hole_ && art_cover)
        c.ground({ax, ay, ax + side, ay + side}, under);
    int aa = parts.content;
    {
        Ink art(c, InkRole::Tile, kPartArt);
        if ((hv ? hv->rest.glyph : phone_shown() && !phone_art) && aa > 0) {
            draw_centered(c, glyphs_.glyph("bluetooth", bt_glyph_px(side)), ax + side / 2, ay + side / 2, kWhite, aa);
        } else if (aa > 0 && hv && hv->seen) {
            const Cover* k = hv->cover >= 0 ? &cover_[hv->cover] : nullptr;
            const Image* img = k && (k->art ? art_ && art_->gen == k->art : k->tile == tiles_.kept_tile()) ? k->tile
                                                                                                            : nullptr;
            if (const Image* fit = fit_art(kCovers, img, side, k && k->art ? (uint64_t)k->art : tiles_.rev()))
                c.blit(*fit, ax, ay, aa);
            else if (!hv->blank)
                c.blend({ax, ay, ax + side, ay + side}, tok::color_tile, aa);
        } else if (aa > 0 && sliding) {
            int o = fx_round(to_px(slide_offset(now))), w = px(tok::canvasW);
            if (drag_.target != kNone) {
                draw_cover(c, drag_.target, ax + o, ay, side, aa, shown_.track == drag_.target);
            } else {
                draw_cover(c, shown_.track, ax + o, ay, side, aa, true);
                if (drag_.next != kNone)
                    draw_cover(c, drag_.next, ax + o + w, ay, side, aa, false);
                if (drag_.prev != kNone)
                    draw_cover(c, drag_.prev, ax + o - w, ay, side, aa, false);
            }
        } else if (aa > 0 && !art_blank()) {
            const Image* img = phone_shown() ? phone_art : tiles_.track(shown_.track, tile);
            std::shared_ptr<const Image> soft = img || phone_shown() ? nullptr : tiles_.stand(shown_.track, tile);
            if (soft)
                img = soft.get();
            img = fit_art(kCovers, img, side, phone_art ? (uint64_t)art_->gen : tiles_.rev());
            if (img) {
                art_drawn_ = img;
                art_a_ = art_in(now);
                if (art_a_ < 256)
                    c.blend({ax, ay, ax + side, ay + side}, tok::color_tile, aa);
                if (art_a_ > 0) {
                    prof::Scope pn(prof::NpArt);
                    c.blit(*img, ax, ay, aa * art_a_ >> 8);
                }
            } else {
                c.blend({ax, ay, ax + side, ay + side}, tok::color_tile, aa);
            }
        }
    }
    if (hv ? hv->rest.mark_on : held ? held_mark_ : mark_shown()) {
        int mx = 0, my = 0;
        mark_center(ax, ay, side, hv ? hv->rest.slot[3] : px(slot_y(3)), mx, my);
        draw_mark(c, mx, my, mark_press, hide_alpha(now));
    }
    if (hv) {
        paint_ticks(c, hv->ticks, 0);
        nout_drawn_ = nout_at(now);
        next_tick_ = tick_after(now);
    } else if (seen(ticks_rect())) {
        draw_times(c, now);
    } else {
        times_drawn(now);
    }
    TextStyle ts = title_role().style();
    {
        int line = title_glow_.key();
        Ink ink(c, InkRole::Plane, line == kLineArtist ? kPartArtist : line == kLineAlbum ? kPartAlbum : kPartTitle);
        if (line >= 0) {
            size_t n = title_glow_text(t, dr, 0);
            if (!title_glow_.draw(c, fonts_, title_text_, n, row_clip(text_clip, glow_cut(dr)), {}, now))
                mark(kSiteGlowDraw);
        }
    }
    {
        Ink ink(c, InkRole::Plane, kPartTitle);
        draw_lines(c, ts, t.title, dr.head[3], to64(tok::npTextX), dr.base[3], dr.gap[3],
                   alpha256(title_role().alpha) * parts.title >> 8, row_clip(text_clip, dr.cut & 1), cull);
    }
    const Role& nr = next_role(variant_);
    int next_x64 = to64(tok::npTextX + tok::npNextIndent), next_a = alpha256(nr.alpha) * parts.title >> 8;
    {
        Ink ink(c, InkRole::Sub, kPartNext);
        int more_a = next_a * alpha256(more_alpha(now)) >> 8;
        for (int i = 0; i < dr.next_n; i++)
            if (int a = i < dr.more_at ? next_a : more_a; a > 0 || i < dr.more_at)
                draw_lines(c, nr.style(), i ? t.later[(size_t)i - 1] : t.next, dr.next_b[i], next_x64, dr.next_y[i],
                           dr.next_gap, a, row_clip(text_clip, (dr.cut >> (i + 1)) & 1), cull);
    }
    RestLook rest = hv ? hv->rest : RestLook{};
    for (RingLook& r : rest.ring)
        r.ra = hide_alpha(now);
    draw_rings(c, now, hide_focus, hv ? &rest : nullptr);
    if (!skip_strip_ && seen(Rect{0, 0, kPortraitW, strip_low() + 1}))
        draw_status_bar(c, now, hv ? &hv->status : nullptr);
    if (idle_moving(now))
        mark(kSiteEndIdle);
    if (backdrop && backdrop_runs(now))
        mark(kSiteEndBackdrop);
    if (pressing(now))
        mark(kSiteEndPress);
    if (title_glow_.moving(now))
        mark(kSiteEndGlow);
    if (slide_busy())
        mark(kSiteEndSlide);
}

int NowPlaying::column_top() const { return np_lay().column ? px(slot_y(0)) - px(tok::npRing) / 2 : kPortraitH; }

void NowPlaying::wake_bands(Rect* out) const
{
    int down = cover_shown() ? 0 : drop_ref(shown_).down, art = art_dy();
    int e[kWakeBands + 1] = {0,
                             px(tok::npBackRingY + tok::npBackRing),
                             std::min(px(tok::npArtTop) + art + down, column_top()),
                             bar_rect().y1,
                             title_split(np_lay().progress_y + tok::npTimeBaseline),
                             next_split(),
                             np_lay().column ? kPortraitH : px(ring_y() - tok::npRing / 2 - tok::npRingStroke),
                             kPortraitH};
    for (int i = 1; i <= kWakeBands; i++)
        e[i] = std::min(std::max(e[i], e[i - 1]), kPortraitH);
    for (int i = 0; i < kWakeBands; i++)
        out[i] = {0, e[i], kPortraitW, e[i + 1]};
    if (!np_lay().column || lyrics_shown())
        return;
    const Drop& d = drop_ref(shown_);
    int cx = px(np_lay().mark_clip), cb = (d.cut & 1) ? kWakeNext : kWakeTitle;
    if (cb == kWakeNext && (d.cut >> 1 || d.next_n == 0))
        cb = kWakeRings;
    if (!np_lay().narrow)
        cb = kWakeTimes;
    for (int i = kWakeArt; i < cb; i++)
        out[i].x1 = cx;
    out[kWakeRings] = {cx, e[kWakeArt], kPortraitW, e[cb]};
}

bool NowPlaying::cover_shown() const
{
    return !variant_ ||
           (art_ && phone_ && art_->matches(phone_->address, shown_.img) && art_->cover().w == np_art_px());
}

const NowPlaying::Drop& NowPlaying::drop_ref(const Shown& t) const
{
    auto same = [&](const Drop& m) {
        return m.artist == t.artist && m.album == t.album_title && m.title == t.title && m.from == t.from &&
               m.next == t.next && m.later == t.later;
    };
    if (drop_held_ && same(drop_hold_))
        return drop_hold_;
    int flags = (int)variant_ | (int)(!kQuadDim && lyrics_shown()) << 1 | (int)cover_shown() << 2 | (int)nav_ << 3 |
                slots_on(t) << 4 | (int)np_lay().column << 8 | (int)more_songs() << 9;
    int k = &t == &held_;
    Drop& m = drops_[k];
    if (m.flags == flags && same(m) && (m.drop >= 0 || m.laid == fonts_.frame()))
        return m;
    if (const Drop& o = drops_[k ^ 1]; o.drop >= 0 && o.flags == flags && same(o)) {
        m = o;
        return m;
    }
    Scope scope(Fit::Kept, "np");
    m.artist = t.artist;
    m.album = t.album_title;
    m.title = t.title;
    m.from = t.from;
    m.next = t.next;
    m.later = t.later;
    m.flags = flags;
    m.lift = m.down = 0;
    m.laid = fonts_.frame();
    m.drop = drop_of(t, m);
    return m;
}

const NowPlaying::Drop& NowPlaying::screen_drop() const
{
    return kept_.text >= 0 ? kept_.drop : drop_ref(screen_text());
}

bool NowPlaying::shot_album_cut() const { return screen_drop().album_cut; }

int NowPlaying::slots_on(const Shown& t) const
{
    if (!np_lay().column)
        return 0;
    int on = (&t == &held_ ? held_mark_ : mark_shown()) ? 8 : 0;
    for (int i = 0; i < 3; i++)
        on |= ring_shown(i) ? 1 << i : 0;
    return on;
}

int NowPlaying::drop_of(const Shown& t, Drop& d) const
{
    Rect clip{px(np_lay().text_x), 0, px(np_lay().text_right), kPortraitH};
    int x64 = to64(tok::npTextX), fx64 = to64(np_lay().text_x), clear = fx_round(tok::markClearPx), drop = 0, got = 0;
    bool lyr = !kQuadDim && lyrics_shown();
    size_t most = 1;
    TextStyle fs = from_role().style(), as = artist_role().style(), ls = album_role().style(),
              ts = title_role().style(), ns = next_role(variant_).style();
    auto wrap = [&](const TextStyle& st, const std::string& s, int at64, size_t n, TextBlock& b) {
        wrap_block(fonts_, st, s, (clip.x1 << 6) - at64, {1, n, Break::Greedy, 0, false, false, false, true}, b);
    };
    auto more = [](const TextBlock& b) { return std::max(0, (int)b.lines.size() - 1); };
    auto text = [](const std::string& s, const TextBlock& b, bool last) {
        if (b.lines.empty())
            return s;
        std::pair<size_t, size_t> r = last ? b.lines.back() : b.lines.front();
        return s.substr(r.first, r.second - r.first);
    };
    auto run = [&](const TextStyle& st, const std::string& s, const TextBlock& b, bool last) {
        return fonts_.run(st, text(s, b, last), Dir::Auto);
    };
    const TextStyle* styles[4] = {&fs, &as, &ls, &ts};
    const std::string* texts[4] = {&t.from, &t.artist, &t.album_title, &t.title};
    int add[4] = {};
    for (int i = 0; i < 4; i++) {
        wrap(*styles[i], *texts[i], i ? x64 : fx64, most, d.head[i]);
        d.gap[i] = fonts_.ascent(styles[i]->px) + fonts_.descent(styles[i]->px);
        add[i] = more(d.head[i]) * d.gap[i];
    }
    int side = np_art_px(), give = side - std_px(fx_mul(np_lay().art, tok::npArtMin));
    int ty = px(np_lay().title_y), nl = next_lines();
    int floor = nl > 0 ? std::max(ty, px(next_base(nl - 1))) : ty;
    auto owed = [&] { return std::max(0, ty + add[0] + add[1] + add[2] + add[3] - floor); };
    int push = add[0] + add[1] + add[2], cut = std::min(owed(), give);
    d.side = side - cut;
    d.title_dy = push - cut;
    d.art = push;
    d.next_gap = fonts_.ascent(ns.px) + fonts_.descent(ns.px);
    d.next_n = d.split = d.next_split = d.next_dy = d.more_cut = d.more_gap = d.more_top = 0;
    d.more_at = kNpNextMost;
    d.over = false;
    int nx64 = to64(tok::npTextX + tok::npNextIndent), next_dy = d.title_dy, tt = 0, tb = 0, ht = 0, hb = 0;
    bool inked = (t.title.empty() || fonts_.ink_rows(run(ts, t.title, d.head[3], false), tt, tb)) &&
                 fonts_.ho_band(time_role().style(), ht, hb);
    int room = ty + tt - px(np_lay().progress_y + time_base()) - hb - clear;
    if (inked && room < 0 && !np_lay().land) {
        fx rings = np_lay().column ? ring_y() + tok::npRing / 2 : ring_y() - tok::npRing / 2 - tok::npRingStroke;
        int low = px(rings) - clear, want = -room;
        int end = nl > 0 ? floor + fonts_.descent(ns.px) : ty + std::max(tb, fonts_.descent(ts.px));
        int nudge = std::clamp(low - end, 0, want), shove = nudge, nt = 0, nb = 0;
        if (nudge < want && nl > 0) {
            wrap(ns, t.next, nx64, most, d.next_b[0]);
            inked = fonts_.ink_rows(run(ns, t.next, d.next_b[0], false), nt, nb);
            int top = px(next_base(0)) + nudge + nt;
            if (inked)
                shove = std::clamp((nt < nb ? top - clear : low) - ty - tb, nudge, want);
            if (inked && nt < nb)
                d.next_split = top + d.title_dy;
        }
        d.title_dy += shove;
        next_dy += nudge;
        d.next_dy = nudge;
        floor += nudge;
        room += shove;
        d.split = shove ? ty + d.title_dy + tt - std::min(room, 0) : 0;
        d.over = room < 0;
    }
    bool whole = inked || lyr;
    for (int k = 0, extra = 0; k < nl; k++) {
        TextBlock& b = d.next_b[k];
        const std::string& nt = k ? t.later[(size_t)k - 1] : t.next;
        int first = px(next_base(k)) + next_dy + add[3] + extra;
        wrap(ns, nt, nx64, most, b);
        whole = whole && b.complete;
        if (first + more(b) * d.next_gap > floor)
            break;
        d.next_y[k] = first;
        d.next_n = k + 1;
        extra += more(b) * d.next_gap;
    }
    if (laid_lines() > nl && d.next_n == nl) {
        int last = px(ring_y() + tok::npRing / 2), it = 0, ib = 0;
        for (int k = nl; k < laid_lines(); k++) {
            const std::string& nt = k ? t.later[(size_t)k - 1] : t.next;
            int first = px(next_base(k)) + next_dy;
            if (first > last)
                break;
            wrap(ns, nt, nx64, most, d.next_b[k]);
            whole = whole && d.next_b[k].complete;
            d.next_y[k] = first;
            d.next_n = k + 1;
        }
        if (d.next_n > nl) {
            d.more_at = nl;
            d.more_cut = ty + d.title_dy + tb;
            if (nl > 0 && fonts_.ink_rows(run(ns, nl > 1 ? t.later[(size_t)nl - 2] : t.next, d.next_b[nl - 1], false),
                                          it, ib))
                d.more_cut = it < ib ? std::max(d.more_cut, d.next_y[nl - 1] + ib) : d.more_cut;
            else if (nl > 0)
                whole = false;
            d.more_top = d.next_y[nl];
            if (fonts_.ink_rows(run(ns, nl ? t.later[(size_t)nl - 1] : t.next, d.next_b[nl], false), it, ib))
                d.more_top += it < ib ? it : 0;
            else
                whole = false;
            d.more_gap = std::max(0, d.more_cut - d.more_top);
        }
    }
    int fy = px(np_lay().from_y), ay0 = px(tok::npArtistY) + add[0], ly0 = px(tok::npAlbumY) + add[0] + add[1];
    d.base[0] = fy;
    d.base[1] = ay0;
    d.base[2] = ly0;
    d.base[3] = ty + d.title_dy;
    d.cut = 0;
    d.album_cut = false;
    if (int on = slots_on(t)) {
        auto meets = [&](const Role& r, int base) {
            int top = base - px(fx_mul(tok::capHeight, r.size)), low = base + fonts_.descent(r.style().px);
            for (int i = 0; i < 4; i++)
                if (((on >> i) & 1) && top < px(slot_y(i) + tok::npRing / 2) && low > px(slot_y(i) - tok::npRing / 2))
                    return true;
            return false;
        };
        d.cut = meets(title_role(), d.base[3]) ? 1 : 0;
        for (int k = 0; k < d.next_n; k++)
            d.cut |= meets(next_role(variant_), d.next_y[k]) ? 2 << k : 0;
    }
    for (const TextBlock& b : d.head)
        whole = whole && b.complete;
    if (!whole)
        return -1;
    if (lyr)
        return 0;
    if (int on = slots_on(t); on && !(d.cut & 1) && !t.title.empty()) {
        int size = px(tok::npRing), left = px(np_lay().ring_x[0]) - size / 2, it = 0, ib = 0;
        if (!fonts_.ink_rows(run(ts, t.title, d.head[3], false), x64, left, std::min(left + size, clip.x1), it, ib))
            return -1;
        for (int i = 0; i < 4 && it < ib; i++)
            if (int y = px(slot_y(i)) - size / 2;
                ((on >> i) & 1) && d.base[3] + it < y + size + clear && d.base[3] + ib + clear > y)
                d.cut |= 1;
    }
    GlyphRun from_top, from_low;
    int ft = 0, fb = 0;
    if (!t.from.empty()) {
        from_top = run(fs, t.from, d.head[0], false);
        from_low = d.head[0].lines.size() > 1 ? run(fs, t.from, d.head[0], true) : from_top;
        if (!fonts_.ink_rows(from_low, fx64, clip.x0, clip.x1, ft, fb))
            return -1;
        drop = got = mark_drop(fonts_, as, text(t.artist, d.head[1], false), x64, clip, ay0, fy + add[0] + fb);
        if (drop < 0)
            return -1;
    }
    if (t.album_title.empty()) {
        d.base[1] = ay0 + drop;
        return drop;
    }
    GlyphRun lr = run(ls, t.album_title, d.head[2], false);
    GlyphRun low_run = d.head[2].lines.size() > 1 ? run(ls, t.album_title, d.head[2], true) : lr;
    GlyphRun ar = run(as, t.artist, d.head[1], true);
    int ab0 = ay0 + add[1], at = 0, ab = 0, lt0 = 0, lb0 = 0;
    bool named = !t.artist.empty();
    if (named &&
        (!fonts_.ink_rows(ar, x64, clip.x0, clip.x1, at, ab) || !fonts_.ink_rows(lr, x64, clip.x0, clip.x1, lt0, lb0)))
        return -1;
    if (named && ab0 + ab + drop + clear > ly0 + lt0) {
        int gap = drop + clear;
        if (!fonts_.ink_gap(ar, x64, ab0, lr, x64, ly0, clip.x0, clip.x1, gap))
            return -1;
        got = gap - clear;
    }
    int ax = px(tok::npArtX), ay = px(tok::npArtTop) + push, lt = 0, lb = 0, up = 0, dy = 0, own = 0;
    int under = cover_shown() ? ay : ay + d.side / 2 - bt_glyph_px(d.side) / 2, ll = ly0 + add[2];
    if (!fonts_.ink_rows(low_run, x64, ax, ax + d.side, lt, lb))
        return -1;
    if (got < drop) {
        int ring = 0, rx0 = 0, rx1 = 0, rt = 0, rb = 0;
        {
            Scope scope(Fit::Std, "backring");
            ring = px(tok::npBackRingY + tok::npBackRing) + 1;
            rx0 = px(tok::npBackRingX);
            rx1 = px(tok::npBackRingX + tok::npBackRing);
        }
        bool from = !t.from.empty();
        if (!fonts_.ink_rows(from ? from_top : ar, from ? fx64 : x64, rx0, rx1, rt, rb))
            return -1;
        int first = from ? fy : ay0, room_up = rt < rb || from ? first + rt - ring - clear : INT_MAX;
        own = std::clamp(from ? ab0 + at - fy - add[0] - fb - clear : room_up, 0, std::max(0, -got));
        up = from ? std::clamp(room_up, 0, drop - got - own) : 0;
        dy = std::clamp(under - ll - lb - clear, 0, drop - got - own - up);
    }
    int low = ll + lb + dy, rest = drop - got - own - up - dy, mv = 0;
    if (low + rest + clear > under) {
        mv = std::max(0, std::min(low + rest + clear - under, room));
        dy += std::clamp(under + mv - clear - low, 0, rest);
    }
    if (slots_on(t) & 1) {
        int size = px(tok::npRing), left = px(np_lay().ring_x[0]) - size / 2, it = 0, ib = 0;
        if (!fonts_.ink_rows(low_run, x64, left, std::min(left + size, clip.x1), it, ib))
            return -1;
        d.album_cut = it < ib && ll + dy + ib + clear > px(slot_y(0)) - size / 2;
    }
    d.lift = up;
    d.down = dy;
    d.art = push + mv;
    d.base[0] = fy - up;
    d.base[1] = ay0 + got + dy;
    d.base[2] = ly0 + dy;
    return std::max(0, got + dy);
}

int NowPlaying::art_dy() const { return kept_.text >= 0 ? kept_.drop.art : text_art(); }

int NowPlaying::text_art() const { return drop_ref(screen_text()).art; }

fx NowPlaying::art_du() const
{
    Scope scope(Fit::Kept, "np");
    return fx_div(fx_int(art_dy()), ppu());
}

int NowPlaying::art_side() const { return screen_drop().side; }

int NowPlaying::art_row_side() const
{
    return held_view_.on && held_view_.land ? held_view_.rest.side : art_side();
}

int NowPlaying::title_dy() const { return screen_drop().title_dy; }

int NowPlaying::title_add() const
{
    const Drop& d = screen_drop();
    return std::max(0, (int)d.head[3].lines.size() - 1) * d.gap[3];
}

int NowPlaying::title_split(fx times) const
{
    int at = screen_drop().split;
    return at ? at : px((times + title_cap()) / 2) + (under_dy() + title_dy()) / 2;
}

Rect NowPlaying::more_box(const Drop& d) const
{
    if (d.next_n <= d.more_at)
        return {};
    int low = d.next_y[d.next_n - 1] + fonts_.ink_descent(next_role(variant_).style().px) + 1;
    return Rect{0, std::min(d.more_top, d.next_y[d.more_at] - fonts_.ink_ascent(next_role(variant_).style().px) - 1),
                kPortraitW, low}
        .intersect(kScreen);
}

int NowPlaying::next_split() const
{
    int at = screen_drop().next_split;
    return at ? at : px(np_lay().title_y + tok::npNextDrop / 3) + title_dy() + title_add();
}

fx NowPlaying::title_bottom() const
{
    Scope scope(Fit::Kept, "np");
    return next_base(std::max(next_lines() - 1, 0)) + fx_div(fx_int(screen_drop().next_dy), ppu());
}

fx NowPlaying::cut_du() const
{
    Scope scope(Fit::Kept, "np");
    return fx_div(fx_int(art_cut()), ppu());
}

fx NowPlaying::title_du() const
{
    Scope scope(Fit::Kept, "np");
    return fx_div(fx_int(title_dy()), ppu());
}

const NowPlaying::Drop& NowPlaying::drop_rec(const Shown& t) const
{
    Scope scope(Fit::Kept, "np");
    return drop_ref(t);
}

bool NowPlaying::hold_drop()
{
    drop_held_ = false;
    drop_hold_ = drop_rec(screen_text());
    drop_held_ = true;
    return drop_hold_.drop >= 0;
}

bool NowPlaying::unhold_drop()
{
    if (!std::exchange(drop_held_, false))
        return false;
    Scope scope(Fit::Kept, "np");
    const Drop& n = drop_ref(screen_text());
    const Drop& h = drop_hold_;
    return n.drop != h.drop || drop_word(n) != drop_word(h);
}

void NowPlaying::part_rects(Rect* out) const
{
    Scope scope(Fit::Kept, "np");
    int ap = artist_role().style().px, lp = album_role().style().px;
    int lift = 0, down = 0, low = 0, album = 0, rise = 0, cb = 6;
    {
        const Drop& d = drop_ref(shown_);
        lift = d.lift;
        down = d.down;
        rise = d.base[1];
        low = d.base[1] + std::max(0, (int)d.head[1].lines.size() - 1) * d.gap[1];
        album = d.base[2];
        cb = (d.cut & 1) ? 7 : 6;
        if (cb == 7 && (d.cut >> 1 || d.next_n == 0))
            cb = 8;
        if (np_lay().column && !np_lay().narrow)
            cb = 5;
    }
    int art = art_dy();
    int top = std::min(px(tok::npArtistY), rise) - fonts_.ascent(ap);
    if (variant_ || (!shown_.from.empty() && !lyrics_shown()))
        top = std::min(top, px(tok::npFromBaseline) - lift - fonts_.ascent(from_role().style().px));
    int mid = (low + fonts_.descent(ap) + album - fonts_.ascent(lp) + 1) / 2;
    Rect bar = bar_rect();
    int e[] = {0,
               top,
               mid,
               std::min(px(tok::npArtTop) + art + (cover_shown() ? 0 : down), column_top()),
               bar.y0,
               bar.y1,
               title_split(np_lay().progress_y + time_base()),
               next_split(),
               np_lay().column ? kPortraitH : px(ring_y() - tok::npRing / 2 - tok::npRingStroke),
               kPortraitH};
    constexpr int n = (int)(sizeof e / sizeof e[0]);
    for (int i = 1; i < n; i++)
        e[i] = std::min(std::max(e[i], e[i - 1]), kPortraitH);
    int cx = np_lay().column ? px(np_lay().mark_clip) : kPortraitW;
    auto row = [&](int i) { return Rect{0, e[i], i >= 3 && i < cb ? cx : kPortraitW, e[i + 1]}; };
    int tx = px(tok::npArtX) + art_side() / 2, rx = px((np_lay().ring_x[0] + np_lay().ring_x[1]) / 2);
    for (int i = 0; i < kParts; i++)
        out[i] = {};
    out[kPartStatus] = {0, 0, kPortraitW, std::min(strip_low(), e[1])};
    if (np_lay().column && !lyrics_shown()) {
        int m = std::clamp(px((slot_y(0) + slot_y(1)) / 2), e[3], e[cb]);
        out[kPartShuffle] = {cx, e[3], kPortraitW, m};
        out[kPartRings] = {cx, m, kPortraitW, e[cb]};
    } else {
        out[kPartShuffle] = {0, e[8], rx, e[9]};
        out[kPartRings] = {rx, e[8], kPortraitW, e[9]};
    }
    if (lyrics_shown()) {
        out[kPartTitle] = {0, e[1], kPortraitW, e[8]};
        return;
    }
    out[kPartArtist] = row(1);
    out[kPartAlbum] = row(2);
    out[kPartArt] = row(3);
    out[kPartBar] = row(4);
    out[kPartTimeL] = {0, e[5], tx, e[6]};
    out[kPartTimeR] = {tx, e[5], row(5).x1, e[6]};
    out[kPartTitle] = row(6);
    out[kPartNext] = row(7);
}

int NowPlaying::strip_low() const
{
    int st = px(tok::npStatusTop), sh = px(tok::npStatusHeight), tp = text_px(tok::npStatusText);
    int sb = st + (sh - fonts_.ascent(tp) - fonts_.descent(tp)) / 2 + fonts_.ascent(tp);
    return std::max(st + sh, sb + fonts_.descent(tp));
}

void NowPlaying::cut_rows(std::vector<Rect>& out) const
{
    Scope scope(Fit::Kept, "np");
    Rect p[kParts];
    part_rects(p);
    out.clear();
    bool lyr = lyrics_shown();
    for (int i = 0; i < kParts; i++)
        if (!p[i].empty() && !(lyr && i == kPartTitle))
            out.push_back(p[i]);
    const Rect& t = p[kPartTitle];
    if (!lyr || t.empty())
        return;
    int top = std::clamp(px(tok::npTextTop), t.y0, t.y1), bottom = std::clamp(px(lyric_room()), top, t.y1);
    for (const RowDraw& d : row_draws_)
        top = std::clamp(std::max(d.clip.y0, d.base - d.up), t.y0, top);
    for (Rect r : {Rect{t.x0, t.y0, t.x1, top}, Rect{t.x0, bottom, t.x1, t.y1}})
        if (!r.empty())
            out.push_back(r);
    for (const RowDraw& d : row_draws_) {
        Rect r{t.x0, std::max(top, std::min(d.y0, d.base - d.up)), t.x1,
               std::min(bottom, std::max(d.y1, d.base + d.down))};
        if (!r.empty())
            out.push_back(r);
    }
}

void NowPlaying::lay_lyrics(Canvas& c, int64_t now)
{
    Scope scope(Fit::Kept, "np");
    if (!lyrics_shown())
        return;
    Rect keep = c.clip();
    c.set_clip({});
    draw_lyrics(c, now);
    c.set_clip(keep);
}

void NowPlaying::render_ticks(Canvas& c, int64_t now, int oy)
{
    Scope scope(Fit::Kept, "np");
    parts_ = {};
    c.ground(c.bound(), tok::key_layer);
    draw_times(c, now, oy);
}

void NowPlaying::render_status(Canvas& c, int64_t now)
{
    Scope scope(Fit::Kept, "np");
    parts_ = {};
    parts_.bare = true;
    c.ground(c.bound(), tok::key_layer);
    draw_status_bar(c, now);
}

StatusLook NowPlaying::status_look() const
{
    StatusLook l;
    l.battery = battery_ ? *battery_ : BatteryLook{-1};
    l.wifi = wifi_glyph_ ? *wifi_glyph_ : -1;
    l.volume = volume_ ? *volume_ : -1;
    l.bt = bt_glyph_ && *bt_glyph_;
    l.link = link_glyph_ && *link_glyph_;
    l.percent = percent_ && *percent_;
    l.clock = clock_ ? *clock_ : std::string();
    l.play = status_play();
    l.accent = accent_hue();
    l.accent_off = accent_off();
    return l;
}

NowPlaying::StatusSeen NowPlaying::status_live(int64_t now) const
{
    StatusSeen l;
    static_cast<StatusLook&>(l) = status_look();
    l.heart = svc_heart_ ? svc_heart() : -1;
    l.dark = strip_dark(now);
    return l;
}

PlayState NowPlaying::status_play() const
{
    if (phone_shown())
        return phone_->playing() ? PlayState::Playing : phone_->status == "paused" ? PlayState::Paused : PlayState::None;
    if (key_seeking())
        return key_seek_->dir > 0 ? PlayState::SeekForward : PlayState::SeekBack;
    if (web_shown())
        return web_->playing ? PlayState::Playing : PlayState::Paused;
    return !player_ || player_->empty() ? PlayState::None : player_->playing() ? PlayState::Playing : PlayState::Paused;
}

void NowPlaying::draw_status_bar(Canvas& c, int64_t now, const StatusSeen* st)
{
    prof::Scope pn(prof::NpStatus);
    StatusSeen l = st ? *st : status_live(now);
    l.dark = l.dark && !parts_.bare;
    PlayState ps = l.play;
    BatteryLook bat = l.battery;
    bool bt = l.bt;
    bool link = l.link;
    int wifi = l.wifi;
    clock_drawn_ = l.clock;
    percent_drawn_ = l.percent;
    volume_drawn_ = l.volume;
    int sa = (alpha256(idle_alpha(now)) * parts_.content >> 8) * parts_.status >> 8;
    int x0 = 0;
    Ink ink(c, InkRole::Plane, kPartStatus);
    if (!draw_status(c, fonts_, glyphs_, bat, ps, sa, bt, clock_drawn_, percent_drawn_, wifi, volume_drawn_, kNpStatus,
                     link, strip_ink(l.dark), &x0))
        mark(kSiteDrawStatus);
    if (!st)
        strip_from(x0);
    dark_drawn_ = l.dark;
    play_drawn_ = ps;
    battery_drawn_ = bat;
    bt_drawn_ = bt;
    link_drawn_ = link;
    wifi_drawn_ = wifi;
}

bool NowPlaying::stale(int64_t now)
{
    Scope scope(Fit::Kept, "np");
    if (!idle_ && now - input_at_ >= ms(tok::motion_idle)) {
        idle_ = true;
        idle_fade_.run(now, idle_alpha(now), tok::motion_idleAlpha, ms(tok::motion_idleFade), Curve::Decel);
        if (hide_)
            log_info("funeos: np buttons hide %s\n", np_lay().column ? "side" : "bottom");
        mark(kSiteStaleIdle);
    }
    if (bool on = knob_shown(now); on != knob_on_) {
        knob_on_ = on;
        mark(kSiteStaleIdle);
    }
    if (ring_owed(now))
        mark(kSiteStaleIdle);
    if (status_stale(now) || backdrop_stale(now))
        mark(kSiteStaleStatus);
    if (!dirty_ && line_moved())
        mark(kSiteStaleLyric);
    return dirty_ || pressing(now) || slide_busy();
}

bool NowPlaying::thumb_step(int64_t now, Rect& r)
{
    bool plain = plain_shown();
    plain_fade_.track(plain && plain_bar_.on(), plain && (plain_scroll_.moving() || plain_drag_), now);
    Thumb t = plain_bar_.faded(plain_fade_.at(now));
    if (!plain || t == plain_thumb_)
        return false;
    r = t.r.unite(plain_thumb_.r);
    plain_thumb_ = t;
    return true;
}

bool NowPlaying::slides_alone(int64_t now) const
{
    if (kQuadDim)
        return false;
    Scope scope(Fit::Kept, "np");
    std::array<uint64_t, 2> own{};
    for (Site s : {kSiteStaleLyric, kSiteLyricsSlide})
        own[s >> 6] |= 1ull << (s & 63);
    return (sites_[0] | sites_[1]) && !(sites_[0] & ~own[0]) && !(sites_[1] & ~own[1]) && !forms_.empty() &&
           has_lyrics() && !plain_shown() && !lines_still() && !variant_ && !twin_ && !held_view_.on &&
           !status_stale(now) && !backdrop_stale(now) && !backdrop_runs(now) && !pressing(now) && !focus_stale(now) &&
           !slide_busy() && !drag_.live && drag_.d == 0 && idle_fade_.done(now);
}

Rect NowPlaying::update(Canvas& c, int64_t now)
{
    Scope scope(Fit::Kept, "np");
    if (stale(now)) {
        if (slides_alone(now)) {
            Rect r = lyric_band(), bound = c.bound();
            render(c, now, false, true, 0, NpParts{}, r);
            c.set_bound(bound);
            c.set_clip(kScreen);
            return r;
        }
        render(c, now, false);
        return kScreen;
    }
    if (!by_ops() && words_moved()) {
        Rect r = words_rect(words_pos_, sung_ms_).intersect(kScreen);
        if (!r.empty()) {
            Rect bound = c.bound();
            render(c, now, false, true, 0, NpParts{}, r);
            c.set_bound(bound);
            c.set_clip(kScreen);
            return r;
        }
        words_pos_ = sung_ms_;
        words_key_ = words_seen(sung_ms_).key;
    }
    Rect thumb, drew;
    if (thumb_step(now, thumb)) {
        c.set_clip(thumb);
        paint_backdrop(c, bd_drawn_, thumb);
        draw_thumb(c, plain_thumb_);
        drew = thumb;
    }
    if (plain_shown() && edge_step(now))
        for (const EdgeRow& k : plain_.edge.at) {
            Rect r{k.r.x0, k.r.y0 + plain_.y, k.r.x1, k.r.y1 + plain_.y};
            if (k.line < 0)
                continue;
            c.set_clip(r);
            paint_backdrop(c, bd_drawn_, r);
            paint_plain(c, &r);
            drew = drew.unite(r);
        }
    c.set_clip(kScreen);
    if (!drew.empty())
        return drew;
    if (!ticks_owed(now))
        return {};
    seek_dirty_ = false;
    Rect band = ticks_band();
    if (screen_drop().over) {
        Rect bound = c.bound();
        render(c, now, false, true, 0, NpParts{}, band);
        c.set_bound(bound);
        c.set_clip(kScreen);
        return band;
    }
    c.set_clip(band);
    paint_backdrop(c, bd_drawn_, band);
    draw_times(c, now);
    c.set_clip(kScreen);
    return band;
}

Rect NowPlaying::ticks_band() const
{
    TextStyle ts = time_role().style();
    Rect band{0, bar_rect().y0, kPortraitW,
              px(np_lay().progress_y + time_base()) + under_dy() + fonts_.descent(ts.px) + 1};
    if (int at = screen_drop().split)
        band.y1 = std::min(band.y1, at);
    return band;
}

bool NowPlaying::ticks_owed(int64_t now) const
{
    return !lyrics_shown() && !(held_view_.on && held_view_.land) &&
           (seek_dirty_ || nout_at(now) != nout_drawn_ || tick_due(now));
}

int NowPlaying::due_bands(int64_t now, Rect* out) const
{
    Scope scope(Fit::Kept, "np");
    if (lyrics_shown() || (held_view_.on && held_view_.land) || page_moved(now, false))
        return 0;
    int n = 0;
    if (ticks_owed(now))
        out[n++] = ticks_band();
    if (strip_stale(now))
        out[n++] = {0, 0, kPortraitW, strip_low() + 1};
    return n;
}

void NowPlaying::update_band(Canvas& c, int64_t now, uint32_t under, NpParts parts, Rect band)
{
    Scope scope(Fit::Kept, "np");
    int64_t tick = next_tick_;
    render(c, now, false, false, under, parts, band);
    if (band.intersect(ticks_band()).empty())
        next_tick_ = tick;
}

uint64_t NowPlaying::content_key(bool lines) const
{
    Scope scope(Fit::Kept, "np");
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    auto text = [&](const std::string& s) {
        for (unsigned char ch : s)
            mix(ch);
        mix(0x100);
    };
    const Shown& s = shown_;
    for (uint32_t v : {s.track, s.album, s.dur, s.key})
        mix(v);
    for (const std::string* t : {&s.artist, &s.album_title, &s.title, &s.next, &s.from, &s.img, &s.path, &s.service,
                                 &s.art})
        text(*t);
    for (const std::string& t : s.later)
        text(t);
    mix(variant_);
    mix((uint64_t)(uintptr_t)art_drawn_);
    mix((uint64_t)art_a_);
    mix(mark_shown());
    for (bool on : {player_ && player_->shuffle(), player_ && player_->repeat() != fa::Repeat::Off,
                    player_ && player_->repeat() == fa::Repeat::One,
                    heart_shown()})
        mix(on);
    mix((uint64_t)heart());
    if (phone_shown()) {
        text(phone_->shuffle);
        text(phone_->repeat);
        mix(phone_->playing());
        mix(phone_->has_shuffle);
        mix(phone_->has_repeat);
    }
    if (web_shown()) {
        mix(web_->shuffle);
        mix(web_->repeat);
        mix(web_->playing);
    }
    mix((uint64_t)(int64_t)ring_);
    mix(book_rings());
    mix(air_alone());
    mix(shown_.stretch);
    mix(book_rings() && player_ ? player_->applied_speed() : 0);
    mix(title_focus_);
    mix(nav_);
    mix(lyrics_shown());
    if (lyrics_shown()) {
        mix(lyrics_ ? lyrics_->crc_full : 0);
        if (lines) {
            mix((uint64_t)(int64_t)lyric_index());
            mix((uint64_t)plain_offset());
        }
    }
    return h;
}

bool NowPlaying::render_awake(Canvas& c, int64_t now, Rect band)
{
    twin_begin();
    bool whole = twin_band(c, now, band);
    twin_end();
    return whole;
}

void NowPlaying::twin_begin()
{
    ops_gen_++;
    twin_ = std::make_unique<TwinKeep>();
    TwinKeep& k = *twin_;
    auto keep = [](auto& saved, auto& live) {
        saved = std::move(live);
        live = saved;
    };
    k.fade = idle_fade_;
    k.parts = parts_;
    k.dirty = dirty_;
    k.rest_owed = rest_owed_;
    k.sites = sites_;
    std::copy(by_, by_ + 4, k.by);
    std::copy(by_full_, by_full_ + 4, k.by_full);
    k.by_n = by_n_;
    k.seek = seek_dirty_;
    k.bt = bt_drawn_;
    k.link = link_drawn_;
    k.percent = percent_drawn_;
    k.tick = next_tick_;
    k.battery = battery_drawn_;
    k.wifi = wifi_drawn_;
    k.volume = volume_drawn_;
    k.heart = heart_drawn_;
    k.clock = clock_drawn_;
    k.play = play_drawn_;
    k.dark = dark_drawn_;
    k.art = art_drawn_;
    k.art_a = art_a_;
    k.art_track = art_track_;
    k.art_from = art_from_;
    k.plain_fade = plain_fade_;
    k.drag = drag_;
    k.lyr = lyrics_shown();
    idle_fade_.set(kOne);
    if (!k.lyr)
        return;
    k.line_shown = line_shown_;
    k.line_track = line_track_;
    k.slide_at = slide_at_;
    k.slide_from = slide_from_;
    k.slide_d = slide_d_;
    k.slide_track = slide_track_;
    k.slide_crc = slide_crc_;
    keep(k.rows, row_draws_);
    keep(k.col_a, col_a_);
    keep(k.col_b, col_b_);
    keep(k.col_draws, col_draws_);
    keep(k.col_rows, col_rows_);
    keep(k.forms, forms_);
    keep(k.plain_rows, plain_rows_);
    k.plain = plain_;
    k.col_bottom = col_bottom_;
    for (int b = 0; b < kWraps; b++) {
        keep(k.wrap[b], wrap_[b]);
        keep(k.wrap_done[b], wrap_done_[b]);
        keep(k.segs[b], segs_[b]);
    }
    k.words_pos = words_pos_;
    k.words_key = words_key_;
    k.forms_line = forms_line_;
    k.wrap_track = wrap_track_;
    k.wrap_shown = wrap_shown_;
    k.wrap_size = wrap_size_;
    k.wraps = wraps_;
    k.wrap_next = wrap_next_;
    k.wrap_title = wrap_title_;
    keep(k.plain_lines, plain_lines_);
    k.plain_next = plain_next_;
    k.plain_from = plain_from_;
    k.plain_ns = plain_ns_;
    k.plain_track = plain_track_;
    k.plain_size = plain_size_;
    k.plain_scroll = plain_scroll_;
    k.plain_bar = plain_bar_;
    k.plain_thumb = plain_thumb_;
}

bool NowPlaying::twin_band(Canvas& c, int64_t now, Rect band)
{
    render(c, now, false, false, palette(dark_scheme()).bg, NpParts{}, band);
    return !dirty_;
}

void NowPlaying::twin_end()
{
    ops_gen_++;
    if (!twin_)
        return;
    TwinKeep& k = *twin_;
    inks_.clear();
    idle_fade_ = k.fade;
    parts_ = k.parts;
    if (k.dirty) {
        sites_ = k.sites;
        std::copy(k.by, k.by + 4, by_);
        std::copy(k.by_full, k.by_full + 4, by_full_);
        by_n_ = k.by_n;
        mark(kSiteTwinEnd);
    } else {
        unmark();
    }
    rest_owed_ = k.rest_owed;
    seek_dirty_ = k.seek;
    bt_drawn_ = k.bt;
    link_drawn_ = k.link;
    percent_drawn_ = k.percent;
    next_tick_ = k.tick;
    battery_drawn_ = k.battery;
    wifi_drawn_ = k.wifi;
    volume_drawn_ = k.volume;
    heart_drawn_ = k.heart;
    clock_drawn_ = k.clock;
    play_drawn_ = k.play;
    dark_drawn_ = k.dark;
    art_drawn_ = k.art;
    art_a_ = k.art_a;
    art_track_ = k.art_track;
    art_from_ = k.art_from;
    plain_fade_ = k.plain_fade;
    drag_ = k.drag;
    if (!k.lyr) {
        twin_.reset();
        return;
    }
    line_shown_ = k.line_shown;
    line_track_ = k.line_track;
    slide_at_ = k.slide_at;
    slide_from_ = k.slide_from;
    slide_d_ = k.slide_d;
    slide_track_ = k.slide_track;
    slide_crc_ = k.slide_crc;
    row_draws_ = std::move(k.rows);
    col_a_ = std::move(k.col_a);
    col_b_ = std::move(k.col_b);
    col_draws_ = std::move(k.col_draws);
    col_rows_ = std::move(k.col_rows);
    forms_ = std::move(k.forms);
    forms_key_ = FormKey();
    plain_rows_ = std::move(k.plain_rows);
    plain_ = k.plain;
    col_bottom_ = k.col_bottom;
    for (int b = 0; b < kWraps; b++) {
        wrap_[b] = std::move(k.wrap[b]);
        wrap_done_[b] = std::move(k.wrap_done[b]);
        segs_[b] = std::move(k.segs[b]);
    }
    words_pos_ = k.words_pos;
    words_key_ = k.words_key;
    forms_line_ = k.forms_line;
    wrap_track_ = k.wrap_track;
    wrap_shown_ = k.wrap_shown;
    wrap_size_ = k.wrap_size;
    wraps_ = k.wraps;
    wrap_next_ = k.wrap_next;
    wrap_title_ = k.wrap_title;
    plain_lines_ = std::move(k.plain_lines);
    plain_next_ = k.plain_next;
    plain_from_ = k.plain_from;
    plain_ns_ = k.plain_ns;
    plain_track_ = k.plain_track;
    plain_size_ = k.plain_size;
    plain_scroll_ = k.plain_scroll;
    plain_bar_ = k.plain_bar;
    plain_thumb_ = k.plain_thumb;
    twin_.reset();
}

Rect NowPlaying::lyric_band() const
{
    Scope scope(Fit::Kept, "np");
    int pitch = px(sz().npLyricPitch);
    return Rect{0, px(tok::npTextTop) - pitch, kPortraitW, px(lyric_room()) + pitch}.intersect(kScreen);
}

void NowPlaying::land(int64_t now)
{
    ops_gen_++;
    Scope scope(Fit::Kept, "np");
    if (slide_at_ >= 0) {
        slide_at_ = -1;
        mark(kSiteLandSlide);
    }
    if (slide_busy() && !touch_down_ && !drag_.live &&
        (drag_.target == kNone || (shown_.track == drag_.target && drag_.shown_at >= 0))) {
        drag_ = Slide{};
        mark(kSiteLandDrag);
    }
}

bool NowPlaying::ticking() const
{
    Scope scope(Fit::Kept, "np");
    if (web_shown())
        return web_->playing && web_->dur_ms > 0;
    if (variant_)
        return phone_ && phone_->playing() && phone_->duration > 0;
    return player_ && player_->playing() && !lyrics_shown();
}

bool NowPlaying::animating(int64_t now, bool backdrop) const
{
    return (ticking() && now >= next_tick_) || moving(now, backdrop);
}

bool NowPlaying::in_motion(int64_t now) const
{
    Scope scope(Fit::Kept, "np");
    return idle_moving(now) || backdrop_runs(now) || press_running(now) || title_glow_.moving(now) ||
           (slide_at_ >= 0 && now - slide_at_ < slide_d_) || lyr_in_ == LyrIn::Fade;
}

int64_t NowPlaying::motion_end(int64_t now) const
{
    Scope scope(Fit::Kept, "np");
    if (!in_motion(now))
        return -1;
    int64_t e = now + 1;
    if (!idle_fade_.done(now))
        e = std::max(e, idle_fade_.start + idle_fade_.delay + idle_fade_.dur);
    if (title_glow_.moving(now))
        e = std::max(e, title_glow_.at() + ms(tok::motion_pressGlow));
    if (backdrop_runs(now))
        e = std::max(e, bd_fade_at_ + bd_ms_);
    if (slide_at_ >= 0)
        e = std::max(e, slide_at_ + slide_d_);
    if (lyr_in_ == LyrIn::Fade)
        e = std::max(e, lyr_in_at_ + ms(tok::motion_saverFade));
    return std::max(e, press_due(now));
}

bool NowPlaying::moving(int64_t now, bool backdrop) const
{
    Scope scope(Fit::Kept, "np");
    return seek_dirty_ || (!lyrics_shown() && nout_at(now) != nout_drawn_) || moved(now, backdrop);
}

bool NowPlaying::idle_fades_alone(int64_t now) const
{
    Scope scope(Fit::Kept, "np");
    std::array<uint64_t, 2> idle{};
    idle[kSiteStepEndIdle >> 6] = 1ull << (kSiteStepEndIdle & 63);
    return idle_moving(now) && dirty_ && sites_ == idle && !by_n_ && !(ticking() && now >= next_tick_) &&
           !seek_dirty_ && (lyrics_shown() || nout_at(now) == nout_drawn_) && !page_runs(now, true) &&
           !strip_stale(now);
}

bool NowPlaying::page_moved(int64_t now, bool backdrop) const { return dirty_ || page_runs(now, backdrop); }

bool NowPlaying::page_runs(int64_t now, bool backdrop) const
{
    return line_moved() || (!idle_ && now - input_at_ >= ms(tok::motion_idle)) || rings_stale() ||
           (backdrop && (backdrop_stale(now) || backdrop_runs(now))) || (plain_shown() && plain_scroll_.moving()) ||
           edge_owed(now) || pressing(now) || slide_busy() || words_moving() || words_moved() ||
           lyr_in_ == LyrIn::Fade || ring_owed(now);
}

bool NowPlaying::pressing(int64_t now) const
{
    for (const Press& p : press_)
        if (p.stale(now))
            return true;
    return false;
}

bool NowPlaying::press_running(int64_t now) const
{
    for (const Press& p : press_)
        if (p.moving(now) || p.due(now) >= 0)
            return true;
    return false;
}

int64_t NowPlaying::press_due(int64_t now) const
{
    Scope scope(Fit::Kept, "np");
    int64_t w = -1;
    for (const Press& p : press_) {
        int64_t d = p.due(now);
        if (d >= 0 && (w < 0 || d < w))
            w = d;
    }
    return w;
}

int NowPlaying::ring_hit(fx x, fx y) const
{
    if (np_lay().column) {
        if (x < np_lay().slot_x0 || x >= tok::canvasW)
            return -1;
        for (int i = 0; i < 3; i++)
            if (y >= slot_edge(i) && y < slot_edge(i + 1))
                return ring_shown(i) ? i : -1;
        return -1;
    }
    const fx* rx = np_lay().ring_x;
    fx lo = rx[0] - (rx[1] - rx[0]) / 2, hi = rx[2] + (rx[2] - rx[1]) / 2;
    fx top = title_bottom(), bottom = 2 * ring_y() - next_base(std::max(next_lines() - 1, 0));
    if (bottom_band_)
        bottom = std::min(bottom, tok::canvasH - tok::gesture_bottom);
    if (x < lo || x >= hi || y < top || y >= bottom)
        return -1;
    int i = x < (rx[0] + rx[1]) / 2 ? 0 : x < (rx[1] + rx[2]) / 2 ? 1 : 2;
    return ring_shown(i) ? i : -1;
}

void NowPlaying::press_down(fx x, fx y, int64_t now)
{
    mark_down_ = mark_hit(x, y, now);
    reveal_ = hidden(now) && !back_ring_hit(x, y, kNpBackRing) && (mark_down_ || ring_hit(x, y) >= 0);
    if (reveal_) {
        log_info("funeos: np buttons touch only shows, %s %d\n", mark_down_ ? "lyrics" : "ring", ring_hit(x, y));
        return;
    }
    if (back_ring_hit(x, y, kNpBackRing)) {
        press_[kBackPress].down(now);
        return;
    }
    if (mark_down_) {
        press_[kMarkPress].down(now);
        return;
    }
    int i = ring_hit(x, y);
    if (i < 0)
        return;
    press_[i].down(now);
    ring_ = i;
    title_focus_ = false;
    mark(kSitePressDown);
}

void NowPlaying::release_presses(bool tap, int64_t now)
{
    ops_gen_++;
    for (Press& p : press_)
        if (tap)
            p.tap(now);
        else
            p.slop_cancel(now);
    if (title_glow_.off())
        mark(kSiteReleasePresses);
}

int64_t NowPlaying::knob_end() const
{
    return knob_at_ < 0 ? -1 : knob_at_ + ms(tok::motion_idle) + (hide_ ? ms(tok::motion_idleFade) : 0);
}

bool NowPlaying::knob_shown(int64_t now) const { return knob_at_ >= 0 && now < knob_end(); }

int64_t NowPlaying::wake_at(int64_t pos, int64_t seen_at, int64_t now) const
{
    Scope scope(Fit::Kept, "np");
    int64_t idle = idle_ ? -1 : input_at_ + ms(tok::motion_idle);
    if (knob_shown(now))
        idle = idle < 0 ? knob_end() : std::min(idle, knob_end());
    int64_t tick = ticking() ? next_tick_ : -1;
    int64_t due = lyric_due(pos, seen_at, now);
    if (due >= 0)
        tick = tick < 0 ? due : std::min(tick, due);
    if (lyrics_shown())
        for (int64_t from : {lyr_wait_at_, sheet_ask_at_[0], sheet_ask_at_[1]})
            if (int64_t at = from + kSheetHoldMs; from >= 0 && at > now)
                tick = tick < 0 ? at : std::min(tick, at);
    if (lyrics_shown() && (lyr_wait_at_ >= 0 || lyr_in_ == LyrIn::Out || (sheet_more_ && by_ops())))
        tick = tick < 0 ? now + 16 : std::min(tick, now + 16);
    return tick < 0 ? idle : idle < 0 ? tick : std::min(tick, idle);
}

void NowPlaying::touched(int64_t now)
{
    Scope scope(Fit::Kept, "np");
    input_at_ = now;
    if (idle_) {
        idle_ = false;
        if (hide_)
            log_info("funeos: np buttons show from %d\n", alpha256(hide_alpha(now)));
        idle_fade_.run(now, idle_alpha(now), kOne, ms(tok::motion_idleFade), Curve::Decel);
        mark(kSiteTouched);
    }
}

void NowPlaying::set_hide(bool on, int64_t now)
{
    if (on == hide_)
        return;
    hide_ = on;
    unidle(now);
    if (kNpForms && !np_lay().column)
        next_changed();
}

void NowPlaying::hide_hold(bool on, int64_t now)
{
    if (hide_ && !idle_ && (on || touch_down_ || seeking_ || key_seeking()))
        input_at_ = now;
}

void NowPlaying::unidle(int64_t now)
{
    input_at_ = now;
    idle_ = false;
    idle_fade_.set(kOne);
    mark(kSiteUnidle);
}

void NowPlaying::clear_title_focus()
{
    Scope scope(Fit::Kept, "np");
    if (!title_focus_)
        return;
    title_focus_ = false;
    mark(kSiteClearTitleFocus);
}

void NowPlaying::reset_focus(int64_t now)
{
    Scope scope(Fit::Kept, "np");
    ring_ = 0;
    title_focus_ = false;
    knob_at_ = -1;
    idle_ = false;
    idle_fade_.set(kOne);
    input_at_ = now;
    mark(kSiteResetFocus);
}

void NowPlaying::web_send(WebCmd cmd, uint32_t seek_ms, bool on, int64_t now)
{
    if (!web_send_ || !web_track_)
        return;
    WebRemote r;
    r.cmd = cmd;
    r.seek_ms = seek_ms;
    r.on = on;
    web_send_->remote(r, now);
}

void NowPlaying::toggle_ring(int i, int64_t now)
{
    if (web_shown()) {
        if (i == 2 || !ring_shown(i))
            return;
        web_send(i == 0 ? WebCmd::Shuffle : WebCmd::Repeat, 0, i == 0 ? !web_->shuffle : !web_->repeat, now);
        mark(kSiteToggleRing);
        return;
    }
    if (phone_shown()) {
        if (!send_ || switching_ || !ring_shown(i))
            return;
        if (i == 0) {
            BtCommand c;
            c.type = BtCommand::Player;
            c.path = phone_->path;
            c.value = phone_->playing() ? "Pause" : "Play";
            send_->post(c);
        } else {
            const std::string& v = i == 1 ? phone_->shuffle : phone_->repeat;
            bt_phone_set(*send_, i == 1 ? "Shuffle" : "Repeat",
                         v == "off" ? "alltracks" : i == 2 && v == "alltracks" ? "singletrack" : "off", phone_->path);
        }
        mark(kSiteToggleRing);
        return;
    }
    if (!player_ || air_alone())
        return;
    if (i == 0)
        player_->toggle_shuffle();
    else
        player_->cycle_repeat();
    Shown n = current();
    shown_.next = n.next;
    shown_.later = n.later;
    mark(kSiteToggleRingNext);
}

ThumbMap NowPlaying::plain_map() const
{
    return thumb_map(plain_scroll_, np_lay().lyric_top, lyrics_bottom(sz().npAlbumPitch));
}

NowPlaying::Act NowPlaying::lyrics_event(const Event& e, int64_t now)
{
    bool plain = plain_shown();
    switch (e.kind) {
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        press_down(e.x, e.y, now);
        plain_down_ = plain && !plain_held_ && e.y >= np_lay().lyric_top && e.y < lyrics_bottom(sz().npAlbumPitch);
        plain_drag_ = false;
        plain_caught_ = plain_down_ && plain_scroll_.grab(e.ms);
        if (plain_down_) {
            plain_edge_.press(e.x, e.y, plain_map(), plain_scroll_.pos(), plain_fade_.at(now) > 0);
            plain_start_.press(e.x, e.y, e.ms, plain_caught_ && !plain_edge_.near());
            plain_caught_ = plain_caught_ || plain_edge_.on_thumb();
            plain_vel_.clear();
            plain_vel_.add(e.ms, e.y);
        }
        return Act::None;
    case Ev::TouchMove: {
        if (touch_down_ && !touch_tap(touch_x_, touch_y_, e.x, e.y))
            release_presses(false, now);
        if (!plain_down_)
            return Act::None;
        plain_vel_.add(e.ms, e.y);
        DragStart::Step step = plain_start_.move(e.x, e.y, e.ms, plain_drag_);
        if (step == DragStart::Step::Wait)
            return Act::None;
        if (step == DragStart::Step::Aside) {
            plain_down_ = false;
            if (std::exchange(plain_drag_, false)) {
                plain_scroll_.end_drag();
                mark(kSiteLyricsUp);
            }
            return Act::None;
        }
        if (step == DragStart::Step::Start) {
            plain_edge_.press(touch_x_, touch_y_, plain_map(), plain_scroll_.pos(), false);
            if (!plain_edge_.begin(plain_scroll_, plain_map(), e.x, e.y, e.ms))
                plain_scroll_.begin(e.y, e.ms);
        } else if (step == DragStart::Step::Catch) {
            plain_scroll_.begin(plain_start_.y(), plain_start_.ms());
        }
        plain_drag_ = true;
        if (plain_edge_.on() && !plain_edge_.follow(plain_scroll_, plain_map(), e.x)) {
            plain_down_ = plain_drag_ = false;
            plain_edge_.drop();
            plain_scroll_.end_drag();
            mark(kSiteLyricsUp);
            return Act::None;
        }
        plain_scroll_.drag(e.y, e.ms);
        mark(kSiteLyricsDrag);
        return Act::None;
    }
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        release_presses(touch_tap(touch_x_, touch_y_, e.x, e.y), now);
        if (plain_drag_) {
            plain_vel_.add(e.ms, e.y);
            if (plain_edge_.lost(plain_scroll_) || plain_start_.stops())
                plain_scroll_.end_drag();
            else
                plain_scroll_.release(now, plain_vel_);
            plain_edge_.drop();
            plain_down_ = plain_drag_ = false;
            mark(kSiteLyricsUp);
            return Act::None;
        }
        plain_down_ = false;
        int64_t dx = e.x - touch_x_, dy = e.y - touch_y_;
        int64_t slop = std_u(tok::touchSlop);
        if (dx * dx + dy * dy > slop * slop || plain_caught_)
            return Act::None;
        fx x = touch_x_, y = touch_y_;
        if (back_ring_hit(x, y, kNpBackRing))
            return Act::Back;
        int i = ring_hit(x, y);
        if (i < 0)
            return Act::LyricsSheet;
        if (reveal_)
            return Act::None;
        ring_ = i;
        if (book_rings()) {
            mark(kSiteLyricsTap);
            return i == 1 ? Act::Speed : i == 0 ? Act::SkipBack : Act::SkipAhead;
        }
        if (i == 2) {
            mark(kSiteLyricsTap);
            return Act::Favorite;
        }
        toggle_ring(i, now);
        return Act::None;
    }
    default:
        return Act::None;
    }
}

int64_t NowPlaying::seek_target() const
{
    Scope scope(Fit::Kept, "np");
    fx side = np_lay().art - cut_du(), x = std::clamp(seek_x_, np_lay().art_x, np_lay().art_x + side);
    return (int64_t)shown_.dur * (x - np_lay().art_x) / side;
}

bool NowPlaying::seek_band_hit(const Event& in) const
{
    Scope scope(Fit::Kept, "np");
    Event e = scoped(in);
    return !lyrics_shown() && (!variant_ || web_src_) && player_ && shown_.track != kNone && shown_.dur > 0 &&
           e.x >= np_lay().seek_x0 && e.x < np_lay().seek_x1 - cut_du() &&
           e.y >= np_lay().progress_y + art_du() - cut_du() &&
           e.y < np_lay().seek_bottom + title_du();
}

bool NowPlaying::title_pressed() const
{
    Scope scope(Fit::Kept, "np");
    return touch_down_ && !mark_down_ && !variant_ && !lyrics_mode_ && shown_.track != kNone &&
           touch_x_ >= np_lay().text_x && touch_x_ < tok::canvasW - tok::edge && touch_y_ >= title_cap() + title_du() &&
           touch_y_ < title_bottom() && !slot_took(touch_x_, touch_y_);
}

bool NowPlaying::line_area(int line, fx& x0, fx& y0, fx& x1, fx& y1) const
{
    Scope scope(Fit::Kept, "np");
    if (variant_ || lyrics_shown() || shown_.track == kNone)
        return false;
    Rect p[kParts];
    part_rects(p);
    const Rect& r = p[line == kLineArtist ? kPartArtist : kPartAlbum];
    x0 = tok::npTextX;
    x1 = tok::npTextRight;
    y0 = fx_div(fx_int(r.y0), ppu());
    y1 = fx_div(fx_int(r.y1), ppu());
    return y1 > y0;
}

int NowPlaying::line_at(fx x, fx y) const
{
    fx x0, y0, x1, y1;
    for (int line : {kLineArtist, kLineAlbum})
        if (lines_[line - kLineArtist] && line_area(line, x0, y0, x1, y1) && x >= x0 && x < x1 && y >= y0 && y < y1)
            return line;
    return kLineTitle;
}

bool NowPlaying::backdrop_pressed() const
{
    Scope scope(Fit::Kept, "np");
    if (!touch_down_ || seeking_ || line_)
        return false;
    fx x = touch_x_, y = touch_y_;
    if (back_ring_hit(x, y, kNpBackRing))
        return false;
    if (x >= np_lay().seek_x0 && x < np_lay().seek_x1 - cut_du() && y >= np_lay().progress_y + art_du() - cut_du() &&
        y < np_lay().seek_bottom + title_du())
        return false;
    if (mark_down_)
        return !reveal_;
    if (ring_hit(x, y) >= 0)
        return false;
    if (!lyrics_shown() && x >= np_lay().text_x && x < tok::canvasW - tok::edge && y >= title_cap() + title_du() &&
        y < title_bottom())
        return false;
    return !lyrics_shown() || y < np_lay().lyric_top || y >= lyrics_bottom(sz().npAlbumPitch);
}

void NowPlaying::shuffle_key(int64_t now)
{
    Scope scope(Fit::Kept, "np");
    touched(now);
    toggle_ring(variant_ && !web_src_ ? 1 : 0, now);
}

const char* NowPlaying::repeat_word() const
{
    if (web_shown())
        return web_->repeat ? "all" : "off";
    if (phone_shown())
        return phone_->repeat == "off" ? "off" : phone_->repeat == "singletrack" ? "one" : "all";
    fa::Repeat r = player_ ? player_->repeat() : fa::Repeat::Off;
    return r == fa::Repeat::All ? "all" : r == fa::Repeat::One ? "one" : "off";
}

const char* NowPlaying::shuffle_word() const
{
    if (web_shown())
        return web_->shuffle ? "on" : "off";
    if (phone_shown())
        return phone_->shuffle == "off" ? "off" : "on";
    return player_ && player_->shuffle() ? "on" : "off";
}

const char* NowPlaying::fav_verb() const
{
    if ((variant_ && !web_src_) || !heart_shown())
        return nullptr;
    Heart h = heart();
    if (h == Heart::None)
        return "add to favorites";
    if (h == Heart::Disliked)
        return "remove dislike";
    return remote_track(shown_.track) ? "remove from favorites" : "dislike";
}

void NowPlaying::repeat_key(int64_t now)
{
    Scope scope(Fit::Kept, "np");
    touched(now);
    toggle_ring(variant_ && !web_src_ ? 2 : 1, now);
}

NowPlaying::Act NowPlaying::pad(PadKey k, int64_t now)
{
    Scope scope(Fit::Kept, "np");
    touched(now);
    int last = heart_shown() ? 2 : 1;
    while (last > 0 && !ring_shown(last))
        last--;
    ring_ = std::min(ring_, last);
    fit_ring();
    switch (k) {
    case PadKey::Up:
    case PadKey::Down:
        if (plain_shown()) {
            if (!plain_down_) {
                pos64 by = k == PadKey::Down ? sz().npAlbumPitch : -sz().npAlbumPitch;
                plain_scroll_.animate(now, plain_scroll_.target() + by, ms(tok::motion_scroll), Curve::EaseIn);
                mark(kSitePadPlain);
            }
            return Act::None;
        }
        if (np_lay().column && !title_focus_ && knob_shown(now)) {
            int d = k == PadKey::Down ? 1 : -1, r = ring_ + d;
            while (r >= 0 && r <= last && !ring_shown(r))
                r += d;
            if (r >= 0 && r <= last) {
                ring_ = r;
                knob_at_ = now;
                mark(kSitePadRing);
                return Act::None;
            }
        }
        if (k == PadKey::Down) {
            if (np_lay().column && title_focus_)
                ring_ = 0;
            clear_title_focus();
            if (!knob_shown(now))
                mark(kSitePadRing);
            knob_at_ = now;
        } else if (!lyrics_shown() && !title_focus_) {
            title_focus_ = true;
            mark(kSitePadTitle);
        }
        return Act::None;
    case PadKey::Left:
    case PadKey::Right:
        if (!np_lay().column && !title_focus_) {
            int d = k == PadKey::Right ? 1 : -1, r = std::clamp(ring_ + d, 0, last);
            ring_ = ring_shown(r) ? r : std::clamp(r + d, 0, last);
            knob_at_ = now;
            mark(kSitePadRing);
        }
        return Act::None;
    case PadKey::Accept:
        if (title_focus_)
            return Act::Queue;
        if (!knob_shown(now)) {
            knob_at_ = now;
            mark(kSitePadRing);
            return Act::None;
        }
        if (!ring_shown(ring_))
            return Act::None;
        knob_at_ = now;
        if (book_rings())
            return ring_ == 1 ? Act::Speed : ring_ == 0 ? Act::SkipBack : Act::SkipAhead;
        if (ring_ == 2 && (!variant_ || web_src_))
            return Act::Favorite;
        toggle_ring(ring_, now);
        return Act::None;
    default:
        return Act::None;
    }
}

NowPlaying::Act NowPlaying::event(const Event& in, int64_t now)
{
    ops_gen_++;
    Scope scope(Fit::Kept, "np");
    Event e = scoped(in);
    if (e.kind != Ev::TouchMove && e.kind != Ev::TouchUp)
        if (e.kind != Ev::TouchDown || !hidden(now) || !back_ring_hit(e.x, e.y, kNpBackRing))
            touched(now);
    if (hide_ && idle_ && touch_down_ && !touch_tap(touch_x_, touch_y_, e.x, e.y))
        touched(now);
    if (e.kind == Ev::TouchDown) {
        reveal_ = false;
        knob_at_ = -1;
        line_ = kLineTitle;
    }
    if (seeking_ && (e.kind == Ev::TouchMove || e.kind == Ev::TouchUp)) {
        seek_x_ = e.x;
        seek_dirty_ = true;
        if (e.kind == Ev::TouchUp) {
            seeking_ = false;
            if (web_shown() && shown_.track == seek_track_)
                web_send(WebCmd::Seek, (uint32_t)seek_target(), false, now);
            else if (!web_shown() && player_ && player_->track() == seek_track_)
                player_->seek_ms(seek_target());
        }
        return Act::None;
    }
    bool pending = drag_.target != kNone;
    if (e.kind == Ev::TouchDown) {
        if (pending) {
            if (drag_.landed_at < 0)
                drag_.landed_at = now;
            drag_.touch = drag_.armed = drag_.live = drag_.locked = false;
            mark(kSiteEventUp);
        } else {
            if (drag_.live || drag_.d != 0 || slide_busy())
                mark(kSiteEventSlide);
            drag_ = Slide{};
        }
    }
    if (lyrics_shown())
        return lyrics_event(e, now);
    switch (e.kind) {
    case Ev::TouchDown: {
        if (seek_band_hit(e)) {
            seeking_ = seek_dirty_ = true;
            seek_x_ = e.x;
            seek_track_ = shown_.track;
            return Act::None;
        }
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        drag_.touch = drag_.armed = !pending && slide_ok_ && !variant_ && player_ && shown_.track != kNone &&
                                    (!bottom_band_ || e.y < canvas_h() - std_u(tok::gesture_bottom));
        if (!pending)
            drag_.start = drag_.armed ? shown_.track : kNone;
        if (drag_.armed)
            slide_aim();
        press_down(e.x, e.y, now);
        line_ = mark_down_ || back_ring_hit(e.x, e.y, kNpBackRing) || ring_hit(e.x, e.y) >= 0 ? kLineTitle
                                                                                              : line_at(e.x, e.y);
        press_track_ = shown_.track;
        if (line_ || title_pressed()) {
            title_glow_.down(line_, now);
            mark(kSiteEventGlow);
        }
        if (e.x >= tok::npTextX && e.x < tok::canvasW - tok::edge && e.y >= title_cap() + title_du() &&
            e.y < title_bottom() && !title_focus_ && !slot_took(e.x, e.y)) {
            title_focus_ = true;
            mark(kSiteEventFocus);
        }
        return Act::None;
    }
    case Ev::TouchMove:
        if (touch_down_ && !touch_tap(touch_x_, touch_y_, e.x, e.y))
            release_presses(false, now);
        if (drag_.armed) {
            fx d = std::clamp<fx>(e.x - touch_x_, -tok::canvasW, tok::canvasW);
            if (d != drag_.d)
                mark(kSiteEventDrag);
            drag_.d = d;
        }
        if (drag_.armed && !drag_.live) {
            int64_t dx = e.x - touch_x_, dy = e.y - touch_y_, slop = std_u(tok::touchSlop);
            if (dx * dx + dy * dy > slop * slop) {
                if (axis_of(dx, dy) == Axis::Horizontal) {
                    slide_lock();
                } else {
                    drag_.armed = false;
                    if (drag_.d != 0) {
                        drag_.up = true;
                        drag_.up_at = now;
                    }
                }
            }
        }
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        bool tap = touch_tap(touch_x_, touch_y_, e.x, e.y), slid = drag_.locked;
        if (drag_.armed && (drag_.live || !tap || drag_.d != 0)) {
            drag_.up = true;
            drag_.up_at = now;
        }
        drag_.armed = drag_.live = false;
        release_presses(tap, now);
        if (!tap) {
            clear_title_focus();
            return Act::None;
        }
        fx x = touch_x_, y = touch_y_;
        if (back_ring_hit(x, y, kNpBackRing))
            return Act::Back;
        if (reveal_)
            return Act::None;
        if (mark_down_ && mark_hit(x, y, now)) {
            if (slide_held(now)) {
                drag_.cut = true;
                mark(kSiteEventCut);
            }
            return Act::Lyrics;
        }
        int i = ring_hit(x, y);
        if (i >= 0) {
            ring_ = i;
            title_focus_ = false;
            if (book_rings()) {
                mark(kSiteEventTap);
                return i == 1 ? Act::Speed : i == 0 ? Act::SkipBack : Act::SkipAhead;
            }
            if (i == 2 && (!variant_ || web_src_)) {
                mark(kSiteEventTap);
                return Act::Favorite;
            }
            toggle_ring(i, now);
            return Act::None;
        }
        if (x >= np_lay().text_x && x < tok::canvasW - tok::edge && y >= title_cap() + title_du() && y < title_bottom())
            return Act::Queue;
        if (slid)
            return Act::None;
        if (int line = std::exchange(line_, kLineTitle))
            return press_track_ != shown_.track ? Act::None : line == kLineArtist ? Act::Artist : Act::Album;
        if (art_hit(x, y))
            return Act::Controls;
        return Act::None;
    }
    default:
        return Act::None;
    }
}


const Image* NowPlaying::bd_frame(int i) const
{
    switch (i) {
    case 0:
        return bd_ ? bd_->plain.get() : nullptr;
    case 1:
        return bd_ ? bd_->folded.get() : nullptr;
    case 2:
        return handed_.get();
    case 3:
        return next_.get();
    case 4:
        return bd_prev_.get();
    case 5:
        return bd_prev_fold_.get();
    default:
        return mix_.get();
    }
}

uint16_t NowPlaying::bd_layer(int i)
{
    static_assert(kBdFrames == kNpBds + 1, "the backdrop frames are the ring and the mix");
    return (uint16_t)(i < kNpBds ? kNpBd0 + i : kNpMix);
}

void NowPlaying::mix_record(const Backdrop& cur)
{
    MixRec r;
    BackdropProgram p = backdrop_program(cur);
    auto add = [&](const void* px, int a) {
        int i = bd_index(px);
        if (i < 0 || r.n >= 3)
            return false;
        int ring = i == kBdFrames - 1 ? -1 : ring_of(bd_ptr(i));
        if (i == kBdFrames - 1 ? mix_gen_ != mix_seen_ : ring < 0)
            return false;
        r.layer[r.n] = (uint16_t)(ring < 0 ? kNpMix : kNpBd0 + ring);
        r.ver[r.n] = ring < 0 ? bd_ver_[i] : bd_ring_ver_[ring];
        r.a[r.n++] = std::min(a, 256);
        return true;
    };
    bool ok = !x888_shade(cur) && p.k == 0;
    if (ok && p.copy.px)
        ok = add(p.copy.px, 256);
    r.fill = p.copy.px ? 0 : p.fill & 0xFFFFFF;
    for (int j = 0; ok && j < 2; j++)
        if (p.src[j].px && p.a[j] > 0)
            ok = add(p.src[j].px, p.a[j]);
    r.pending = true;
    if (!ok)
        r.n = 0;
    mix_rec_ = r;
}

int NowPlaying::np_refused(const Op& o) const
{
    return o.kind == OpKind::Quad && o.layer == kTailNpShade && x888_shade(bd_drawn_) ? 1 : 0;
}

bool NowPlaying::np_retained(const Op& o, RetainedOps& out) const
{
    if (o.kind != OpKind::Quad || o.layer != kTailNpShade || !x888_shade(bd_drawn_))
        return false;
    std::shared_ptr<const Image> rest = rest_bd();
    if (!rest || !bd_ || rest != bd_->plain || rest.get() != rest_bd_px_)
        return false;
    int r = rest_ok() ? -1 : ring_of(rest);
    Op* c = out.add(OpKind::Quad);
    Op* f = c ? out.add(OpKind::Fill) : nullptr;
    if (!f)
        return false;
    c->layer = r >= 0 ? (uint16_t)(kNpBd0 + r) : kTailNpBdRest;
    c->version = r >= 0 ? bd_ring_ver_[r] : rest_bd_ver_;
    c->src = kScreen;
    c->clip = o.clip;
    c->a = std::clamp(o.a, 0, 256);
    c->blend = c->a < 256 ? Blend::Over : Blend::Copy;
    f->rgb = palette(dark_scheme()).bg;
    f->a = std::min(bd_drawn_.dim, 256) * c->a >> 8;
    f->src = kScreen;
    f->clip = o.clip;
    return true;
}

Rect NowPlaying::text_box(const Shown& s) const { return text_box(s, drop_ref(s)); }

Rect NowPlaying::text_ink_box(const Shown& s) const { return text_ink_box(s, drop_ref(s)); }

Rect NowPlaying::text_box(const Shown& s, const Drop& d) const
{
    Rect r = text_ink_box(s, d);
    r.y1 = std::min(r.y1, r.y0 + kTextBoxH);
    return r;
}

Rect NowPlaying::text_ink_box(const Shown& s, const Drop& d) const
{
    int y0 = kPortraitH, y1 = 0;
    auto line = [&](const Role& r, int base) {
        int p = r.style().px;
        y0 = std::min(y0, base - fonts_.ink_ascent(p) - 1);
        y1 = std::max(y1, base + fonts_.ink_descent(p) + 1);
    };
    auto lines = [&](const Role& r, int base, const TextBlock& b, int gap) {
        line(r, base);
        line(r, base + std::max(0, (int)b.lines.size() - 1) * gap);
    };
    if (!s.from.empty())
        lines(from_role(), d.base[0], d.head[0], d.gap[0]);
    lines(artist_role(), d.base[1], d.head[1], d.gap[1]);
    lines(album_role(), d.base[2], d.head[2], d.gap[2]);
    lines(title_role(), d.base[3], d.head[3], d.gap[3]);
    for (int i = 0; i < d.next_n; i++)
        lines(next_role(variant_), d.next_y[i] + (i < d.more_at ? 0 : d.more_gap), d.next_b[i], d.next_gap);
    y0 = std::clamp(y0, 0, kPortraitH);
    return Rect{0, y0, kPortraitW, std::clamp(std::max(y1, y0 + 1), y0, kPortraitH)};
}

int NowPlaying::press_boxes(Rect* out, int64_t now) const
{
    Scope scope(Fit::Kept, "np");
    int n = 0, d = px(tok::npRing), reach = d / 2 + ring_halo(d) + 2;
    for (int i = 0; i < 3; i++)
        if (ring_shown(i) && (press_[i].held() || press_[i].moving(now))) {
            int x = px(np_lay().ring_x[i]), y = px(slot_y(i));
            out[n++] = {x - reach, y - reach, x + reach + 1, y + reach + 1};
        }
    if (title_glow_.live(now))
        out[n++] = glow_box();
    return n;
}

Rect NowPlaying::glow_box() const
{
    Rect r = glow_ink_box();
    r.y1 = std::min(r.y1, r.y0 + kGlowBoxH);
    return r;
}

Rect NowPlaying::glow_ink_box() const
{
    Scope scope(Fit::Kept, "np");
    const Drop& d = kept_.text >= 0 ? kept_.drop : drop_ref(text_held_ ? held_ : shown_);
    int line = std::max(0, title_glow_.key()), h = glow_head(line);
    int p = glow_role(line).style().px, base = d.base[h];
    int last = base + std::max(0, (int)d.head[h].lines.size() - 1) * d.gap[h];
    int y0 = std::clamp(base - fonts_.ink_ascent(p) - kGlowPad, 0, kPortraitH);
    return Rect{0, y0, kPortraitW, std::min(kPortraitH, last + fonts_.ink_descent(p) + kGlowPad)};
}

std::shared_ptr<const Image> NowPlaying::rest_bd() const
{
    if (!bd_)
        return nullptr;
    return bd_->folded && !lyrics_mode_ ? bd_->folded : bd_->plain;
}

bool NowPlaying::rest_key(uint16_t& layer, uint32_t& ver) const
{
    std::shared_ptr<const Image> g = rest_bd();
    int r = g && !rest_ok() ? ring_of(g) : -1;
    layer = r >= 0 ? (uint16_t)(kNpBd0 + r) : kTailNpBdRest;
    ver = r >= 0 ? bd_ring_ver_[r] : rest_bd_ver_;
    return g != nullptr;
}

std::shared_ptr<const Image> NowPlaying::bd_ptr(int i) const
{
    switch (i) {
    case 0:
        return bd_ ? bd_->plain : nullptr;
    case 1:
        return bd_ ? bd_->folded : nullptr;
    case 2:
        return handed_;
    case 3:
        return next_;
    case 4:
        return bd_prev_;
    case 5:
        return bd_prev_fold_;
    default:
        return nullptr;
    }
}

int NowPlaying::ring_of(const std::shared_ptr<const Image>& g) const
{
    if (!g)
        return -1;
    auto same = [](const std::weak_ptr<const Image>& w, const std::shared_ptr<const Image>& s) {
        return !w.owner_before(s) && !s.owner_before(w);
    };
    auto held = [&](int r) {
        for (int j = 0; j < kNpBds; j++)
            if (std::shared_ptr<const Image> s = bd_ptr(j); s && same(bd_ring_[r], s))
                return true;
        for (const std::shared_ptr<const Image>& s : stage_)
            if (s && same(bd_ring_[r], s))
                return true;
        return band_.img && band_.img->plain && same(bd_ring_[r], band_.img->plain);
    };
    int free = -1;
    for (int r = 0; r < kNpBds; r++) {
        if (!bd_ring_[r].expired() && same(bd_ring_[r], g))
            return r;
        bool gone = bd_ring_[r].expired();
        if (gone ? free < 0 || !bd_ring_[free].expired() : free < 0 && !held(r))
            free = r;
    }
    if (free < 0)
        return -1;
    bd_ring_[free] = g;
    bd_ring_ver_[free]++;
    return free;
}

int NowPlaying::bd_index(const void* px) const
{
    for (int i = 0; px && i < kBdFrames; i++)
        if (const Image* g = bd_frame(i); g && g->mem.data() == px)
            return i;
    return -1;
}

Rect NowPlaying::ticks_rect() const
{
    Scope scope(Fit::Kept, "np");
    TextStyle ts = time_role().style();
    int base = px(np_lay().progress_y + time_base()) + under_dy();
    Rect bar = bar_rect();
    return {0, std::min(bar.y0, base - fonts_.ascent(ts.px) - 1), kPortraitW,
            std::max(bar.y1, base + fonts_.descent(ts.px) + 1)};
}

Rect NowPlaying::status_rect() const
{
    Rect p[kParts];
    part_rects(p);
    return p[kPartStatus];
}

Rect NowPlaying::back_rect() const
{
    Scope scope(Fit::Kept, "np");
    return back_ring_clip(kNpBackRing).intersect(kScreen);
}

const Image* NowPlaying::ground_shown() const
{
    const Backdrop& b = bd_drawn_;
    return bd_ && b.a >= 256 && b.old_a <= 0 && b.dim <= 0 ? bd_->plain.get() : nullptr;
}

bool NowPlaying::ground_plain(uint16_t& layer, uint32_t& ver) const
{
    if (!bd_ || !bd_->plain)
        return false;
    if (rest_bd() == bd_->plain && bd_->plain.get() == rest_bd_px_ && rest_ok()) {
        layer = kTailNpBdRest;
        ver = rest_bd_ver_;
        return true;
    }
    int r = ring_of(bd_->plain);
    layer = (uint16_t)(kNpBd0 + std::max(r, 0));
    ver = r >= 0 ? bd_ring_ver_[r] : 0;
    return r >= 0;
}

bool NowPlaying::ground_half(uint16_t& layer, uint32_t& ver) const
{
    int r = ground_shown() ? ring_of(bd_->plain) : -1;
    if (r < 0)
        return false;
    layer = (uint16_t)(kNpBd0 + r);
    ver = bd_ring_ver_[r];
    return true;
}

int NowPlaying::cover_on() const
{
    for (int j = 0; j < kCovers; j++)
        if (cover_[j].drawn && cover_[j].shown)
            return cover_img(j) ? j : -1;
    return -1;
}

Rect NowPlaying::status_box() const
{
    Scope scope(Fit::Kept, "np");
    Rect r = status_rect();
    r.x0 = std::min(std_px(kNpStatus.left) + px(kNpStatus.gap), r.x1);
    return r;
}

std::string NowPlaying::text_key() const
{
    if (!text_held_)
        return shown_key();
    std::string k = held_.artist + '\x1f' + held_.album_title + '\x1f' + held_.title;
    for (int i = 0; i < laid_lines(); i++)
        k += '\x1f' + (i ? held_.later[(size_t)i - 1] : held_.next);
    return k + '\x1f' + std::to_string(px(np_lay().title_y)) + '\x1f' + held_.from + '\x1f' + drop_key(held_) + '\x1f' +
           (variant_ ? '1' : '0');
}

void NowPlaying::status_step(int64_t now, bool first)
{
    int sa = alpha256(idle_alpha(now));
    StatusSeen live = status_live(now);
    bool seen = first || !(live == status_seen_);
    if (seen && keep_ && !first && !kept_.status && !held_view_.on) {
        kept_.status = true;
        kept_.status_ver = status_ver_;
        kept_.seen = status_seen_;
    }
    if (seen)
        status_ver_++;
    if (seen || sa != status_a_)
        ops_gen_++;
    status_a_ = sa;
    status_seen_ = std::move(live);
}

bool NowPlaying::strip_turned(int64_t now) const { return !(status_live(now) == status_seen_); }

void NowPlaying::strip_op(Frame& f, uint16_t id, Rect in, int alpha) const
{
    Rect box = status_box(), clip = box.intersect(in);
    int a = status_a_ * alpha >> 8;
    if (Op* o = clip.empty() || a <= 0 ? nullptr : f.add(OpKind::Quad, id)) {
        o->layer = kTailNpStatus;
        o->version = status_ver();
        o->src = box;
        o->clip = clip;
        o->a = a;
    }
}

void NowPlaying::covers(int64_t now)
{
    Scope scope(Fit::Kept, "np");
    int side = np_art_px(), ax = px(tok::npArtX), w = px(tok::canvasW), fit_side = art_side();
    bool sliding = drag_.live || drag_.d != 0 || slide_busy();
    struct Want {
        uint32_t track;
        int x;
        bool shown, drawn;
    } want[kCovers];
    const int had = kept_art();
    if (keep_cover_ && !sliding && !held_view_.on && !seen_view_.on)
        for (int j = 0; j < kCovers; j++) {
            const Cover& c = cover_[j];
            if (had < 0 && kept_art() < 0 && c.drawn && c.shown && cover_img(j) && c.track != shown_.track) {
                art_keep_ = j;
                art_keep_ver_ = cover_ver_[j];
                tiles_.keep_tile(c.art ? nullptr : c.tile);
            } else if (j == had && c.track == shown_.track) {
                land_cover();
            }
        }
    int keep = sliding ? held_view_.cover : kept_cover() >= 0 ? kept_cover() : kept_art();
    int n = 0, cap = keep >= 0 ? kCovers - 1 : kCovers;
    near_on_ = false;
    auto add = [&](uint32_t track, int x, bool shown, bool drawn) {
        if (keep >= 0 && !drawn && track == cover_[keep].track)
            return;
        if (track != kNone && n < cap)
            want[n++] = {track, x, shown, drawn};
        else if (track != kNone)
            near_on_ = false;
    };
    if (sliding) {
        int o = fx_round(to_px(slide_offset(now)));
        if (drag_.target != kNone) {
            add(drag_.target, ax + o, shown_.track == drag_.target, true);
        } else {
            add(shown_.track, ax + o, true, true);
            add(drag_.next, ax + o + w, false, true);
            add(drag_.prev, ax + o - w, false, true);
        }
    } else {
        add(shown_.track, ax, true, true);
        if (near_ahead()) {
            near_[0] = player_->next_track();
            near_[1] = player_->prev_target();
            near_on_ = true;
            add(near_[0], ax + w, false, false);
            add(near_[1], ax - w, false, false);
        }
    }
    Cover was[kCovers];
    std::copy(cover_, cover_ + kCovers, was);
    int slot[kCovers];
    bool taken[kCovers] = {};
    if (keep >= 0)
        taken[keep] = true;
    for (int i = 0; i < n; i++) {
        slot[i] = -1;
        for (int j = 0; j < kCovers && slot[i] < 0; j++)
            if (!taken[j] && was[j].track == want[i].track)
                slot[i] = j;
        if (slot[i] >= 0)
            taken[slot[i]] = true;
    }
    for (int i = 0; i < n; i++)
        for (int j = 0; j < kCovers && slot[i] < 0; j++)
            if (!taken[j]) {
                slot[i] = j;
                taken[j] = true;
            }
    for (int j = 0; j < kCovers; j++)
        if (!taken[j] && covers_ahead_ && sliding)
            cover_[j].ask = false;
        else if (!taken[j])
            cover_[j] = Cover{};
    for (Cover& c : cover_)
        c.drawn = c.shown = false;
    for (int i = 0; i < n; i++) {
        Cover& c = cover_[slot[i]];
        if (c.track != want[i].track) {
            c.ask = !want[i].drawn;
            c.wait = false;
        }
        c.track = want[i].track;
        c.x = want[i].x;
        c.drawn = want[i].drawn;
        c.shown = want[i].shown;
    }
    art_drawn_ = nullptr;
    art_a_ = 256;
    const Image* phone_art =
        phone_shown() && art_ && art_->matches(phone_->address, shown_.img) && art_->cover().w == side
            ? &art_->cover()
            : nullptr;
    for (int j = 0; j < kCovers; j++) {
        if (j == keep)
            continue;
        Cover& c = cover_[j];
        const Image* img = c.tile;
        uint64_t key = 0;
        c.art = 0;
        if (c.track == kNone) {
            img = nullptr;
        } else if (c.shown && phone_shown()) {
            img = phone_art;
            c.art = phone_art ? art_->gen : 0;
        } else if (c.shown) {
            img = tiles_.track(c.track, side);
            if (!img) {
                c.soft = tiles_.stand(c.track, side);
                img = c.soft.get();
            }
        } else if (c.drawn) {
            tiles_.cover(c.track, side, false, img, key);
        } else if (c.ask) {
            SvcArtState st = SvcArtState::Ready;
            img = tiles_.track(c.track, side, SvcArtPrio::Queue, &st);
            c.ask = false;
            c.wait = st != SvcArtState::Ready;
        } else if (cover_due(c)) {
            c.ask = tiles_.cover(c.track, side, false, img, key) == CoverTile::None && !img;
        }
        c.rev = tiles_.rev();
        c.queued = tiles_.waiting();
        c.tile = img;
        uint64_t fit = fit_key_[j];
        c.img = kQuadDim ? img : fit_art(j, img, fit_side, c.art ? (uint64_t)c.art : tiles_.rev());
        c.w = c.img ? c.img->w : 0;
        c.wait = c.wait && !c.img;
        if (c.soft.get() != img)
            c.soft.reset();
        if (c.img != was[j].img || c.tile != was[j].tile || fit_key_[j] != fit || c.track != was[j].track ||
            c.art != was[j].art) {
            cover_ver_[j]++;
            ops_gen_ += c.drawn;
        }
        if (c.drawn && c.shown && c.img) {
            art_drawn_ = sliding ? art_drawn_ : c.img;
            art_a_ = art_in(now);
        }
    }
}

void NowPlaying::covers_seen()
{
    Scope scope(Fit::Kept, "np");
    for (const Cover& c : cover_)
        if (c.track != kNone)
            tiles_.track(c.track, std_px(tok::npArt));
}

void NowPlaying::cover_ahead(int64_t now, bool entering)
{
    bool due = covers_ahead_ || (entering && std::any_of(std::begin(cover_), std::end(cover_), [&](const Cover& c) {
        return c.shown && (cover_due(c) || (!c.img && phone_shown()));
    }));
    if (due && by_ops() && !drag_.live && drag_.d == 0 && !slide_busy())
        covers(now);
}

bool NowPlaying::near_ahead() const
{
    return covers_ahead_ && player_ && !variant_ && !held_view_.on && shown_.track != kNone;
}

bool NowPlaying::near_stale() const
{
    return near_ahead() && (!near_on_ || player_->next_track() != near_[0] || player_->prev_target() != near_[1]);
}

bool NowPlaying::cover_due(const Cover& c) const
{
    return !c.wait && (c.rev != tiles_.rev() || (!c.img && c.queued != tiles_.waiting()));
}

const Image* NowPlaying::cover_img(int j) const
{
    const Cover& c = cover_[j];
    if (c.art)
        return art_ && art_->gen == c.art ? c.img : nullptr;
    bool pinned = j == art_keep_ && c.tile && c.tile == tiles_.kept_tile();
    return c.shown || pinned || c.rev == tiles_.rev() ? c.img : nullptr;
}

bool NowPlaying::cover_owed() const
{
    if (!by_ops() || drag_.live || drag_.d != 0 || slide_busy())
        return false;
    int keep = kept_cover();
    for (int j = 0; j < kCovers; j++)
        if (j != keep && cover_[j].track != kNone && !cover_[j].drawn &&
            (cover_[j].ask || cover_due(cover_[j])))
            return true;
    return false;
}

void NowPlaying::cover_ready(const std::string& id, const std::string& ref)
{
    for (Cover& c : cover_)
        if (c.wait && player_) {
            TrackView v = player_->info(c.track);
            if (v.service == id && v.art == ref) {
                c.wait = false;
                c.ask = true;
            }
        }
}

void NowPlaying::covers_drop()
{
    for (int j = 0; j < kCovers; j++) {
        Cover& c = cover_[j];
        if (c.art || (!c.img && !c.tile))
            continue;
        c.img = c.tile = nullptr;
        c.soft.reset();
        c.w = 0;
        cover_ver_[j]++;
        ops_gen_++;
    }
}

int NowPlaying::art_slots(uint16_t* layer, uint32_t* ver, int cap) const
{
    int n = 0;
    for (int j = 0; j < kCovers && n < cap; j++)
        if (cover_img(j)) {
            layer[n] = (uint16_t)(kNpArt0 + j);
            ver[n++] = cover_ver_[j];
        }
    return n;
}

void NowPlaying::set_rest_whole(bool whole)
{
    rest_gated_ = true;
    uint32_t ver = whole ? rest_bd_ver_ : rest_whole_ver_ == rest_bd_ver_ ? 0 : rest_whole_ver_;
    if (ver == rest_whole_ver_)
        return;
    rest_whole_ver_ = ver;
    if (whole)
        mark(kSiteRestWhole);
}

bool NowPlaying::stage_layer(int i, uint16_t& layer, uint32_t& ver) const
{
    int r = ring_of(stage_[i]);
    if (r < 0)
        return false;
    layer = (uint16_t)(kNpBd0 + r);
    ver = bd_ring_ver_[r];
    return true;
}

void NowPlaying::step(int64_t now)
{
    ops_gen_++;
    Scope scope(Fit::Kept, "np");
    parts_ = {};
    slide_step(now);
    lyric_fades(now);
    bool full = stale(now) || rest_owed_;
    Backdrop b = backdrop_step(now);
    if (!(b == bd_drawn_)) {
        mark(kSiteStepBackdrop);
        full = true;
    }
    bd_drawn_ = b;
    if (!twin_ && log_info_on())
        fade_line(now);
    for (int i = 0; i < kBdFrames; i++)
        if (const Image* g = bd_frame(i); g != bd_px_[i] || (i == kBdFrames - 1 && mix_gen_ != mix_seen_)) {
            bd_px_[i] = g;
            bd_ver_[i]++;
            if (i == kBdFrames - 1) {
                mix_rec_.at = mix_rec_.pending && g ? bd_ver_[i] : 0;
                mix_rec_.pending = false;
            }
        }
    for (int i = 0; i < kNpBds; i++)
        ring_of(bd_ptr(i));
    for (const std::shared_ptr<const Image>& s : stage_)
        ring_of(s);
    if (band_.img)
        ring_of(band_.img->plain);
    if (const Image* g = rest_bd().get(); g != rest_bd_px_) {
        rest_bd_px_ = g;
        rest_bd_ver_++;
    }
    mix_seen_ = mix_gen_;
    if (x888_shade(b) &&
        (b.dim != shade_k_ || bd_ver_[0] != shade_bd_ || rest_bd_ver_ != shade_rest_ || rest_ok() != shade_ok_)) {
        shade_k_ = b.dim;
        shade_bd_ = bd_ver_[0];
        shade_rest_ = rest_bd_ver_;
        shade_ok_ = rest_ok();
        shade_ver_++;
    }
    bool late = lyric_late();
    if (Rect r; by_ops() && lyrics_shown() && !late) {
        thumb_step(now, r);
        if (plain_shown() && !plain_rows_.empty() && edge_step(now) && plain_.live)
            lyric_draws(now);
        if (!full && (lyr_wait_at_ < 0 || !lyr_wait_old_) && !plain_shown() && words_moved()) {
            if (forms_kept())
                words_lay(now);
            else
                lyric_lay(now);
        }
    }
    if (!by_ops() && !(kQuadDim && full && !looked_))
        return;
    seek_dirty_ = seek_dirty_ && !lyrics_shown();
    if (!lyrics_shown() &&
        (full || seek_dirty_ || nout_at(now) != nout_drawn_ || (ticking() && now >= next_tick_))) {
        Ticks k = ticks_at(now);
        nout_drawn_ = nout_at(now);
        next_tick_ = tick_after(now);
        seek_dirty_ = false;
        if (!(k == ticks_)) {
            Rect parts[DamageLog::kParts];
            int n = ticks_damage(ticks_, k, parts);
            if (n < 0) {
                parts[0] = ticks_rect();
                n = 1;
                ticks_mark_ = ticks_ver_ + 1;
                ticks_slot_[0] = ticks_slot_[1] = Rect{};
            }
            ticks_log_.add(ticks_ver_, ticks_ver_ + 1, parts, n);
            ticks_ = k;
            ticks_ver_++;
            ticks_slots(k);
        }
    }
    if (!full)
        return;
    take_sites();
    if (!plain_shown())
        plain_fade_.track(false, false, now);
    if (lyrics_shown() && by_ops() && !late)
        lyric_step(now);
    covers(now);
    bool first = !looked_;
    looked_ = true;
    text_held_ = slide_held(now);
    mark_on_ = text_held_ ? held_mark_ : mark_shown();
    std::string k = text_key();
    if (k != text_key_) {
        text_key_ = k;
        if (keep_ && !first && kept_.text < 0 && !held_view_.on && !lyrics_shown()) {
            kept_.text = text_slot_;
            kept_.shown = slot_text_;
            kept_.drop = slot_drop_;
            kept_.box = slot_box_;
        }
        int hold = held_view_.on ? held_view_.text_slot : kept_.text;
        if (hold < 0 || text_slot_ == hold)
            text_slot_ ^= 1;
        slot_text_ = text_held_ ? held_ : shown_;
        slot_drop_ = drop_rec(text_held_ ? held_ : shown_);
        if (slot_key_[text_slot_] != k)
            text_bump(text_slot_, k, text_box(text_held_ ? held_ : shown_), slot_drop_);
        if (text_ahead_.text == text_slot_)
            text_ahead_.text = -1;
    }
    slot_box_ = text_box(text_held_ ? held_ : shown_);
    ahead_ = false;
    if (text_held_ && !held_view_.on && kept_.text < 0) {
        std::string in = shown_key();
        int o = text_slot_ ^ 1;
        ahead_ = in != k;
        if (ahead_)
            text_ahead_.text = -1;
        if (ahead_ && slot_key_[o] != in) {
            slot_key_[o] = in;
            text_ver_[o] = ++text_next_[o];
        }
    }
    rest_at_ = now;
    bool glow = title_glow_.key() >= 0 && (title_glow_.moving(now) || glow_moved_);
    glow_moved_ = title_glow_.key() >= 0 && title_glow_.moving(now);
    if (first || glow || title_glow_.key() != glow_key_)
        glow_ver_++;
    glow_key_ = title_glow_.key();
    status_step(now, first);
    if (by_ops()) {
        status_seen_drawn();
        heart_drawn_ = status_seen_.heart;
    }
    RestLook l = rest_look(now);
    Rect parts[DamageLog::kParts];
    int n = first ? 1 : rest_damage(rest_look_, l, parts);
    if (first)
        parts[0] = kScreen;
    rest_look_ = l;
    rest_add(parts, n);
    if (pend_on_)
        pend_step(now);
    seek_dirty_ = rest_owed_ = false;
    if (idle_moving(now))
        mark(kSiteStepEndIdle);
    if (backdrop_runs(now))
        mark(kSiteStepEndBackdrop);
    if (pressing(now))
        mark(kSiteStepEndPress);
    if (title_glow_.moving(now))
        mark(kSiteStepEndGlow);
    if (slide_busy())
        mark(kSiteStepEndSlide);
    if (lyrics_shown() && slide_at_ >= 0)
        mark(kSiteLyricsSlide);
}

NowPlaying::RestLook NowPlaying::rest_look(int64_t now)
{
    RestLook l;
    l.back = press_[kBackPress].look(now);
    l.mark = press_[kMarkPress].draw(now);
    l.mark_on = mark_on_;
    fx level = hide_alpha(now);
    bool quads = quad_dim_ && l.mark == 0 &&
                 std::none_of(press_, press_ + 3, [now](Press& p) { return p.look(now) != 0; });
    l.mark_a = quads ? kOne : level;
    l.mark_q = quads ? alpha256(level) : 256;
    l.more_q = alpha256(more_alpha(now));
    l.glyph = phone_shown() && !art_drawn_;
    l.size = px(tok::npRing);
    l.ring_y = px(ring_y());
    l.column = np_lay().column;
    for (int i = 0; i < 4; i++)
        l.slot[i] = px(slot_y(i));
    Rect ar = art_rect();
    l.art_y = ar.y0;
    l.side = ar.x1 - ar.x0;
    bool on[3], text[3];
    const char* names[3];
    ring_states(on, names, text);
    l.n = book_rings() || heart_shown() ? 3 : 2;
    for (int i = 0; i < l.n; i++) {
        RingLook& r = l.ring[i];
        r.look = press_[i].look(now);
        r.focus = knob_shown(now) && !title_focus_ && ring_ == i;
        r.lit = variant_ && !web_src_ && i == 0 ? r.focus : on[i];
        r.one = !text[i] && !strcmp(names[i], "repeatOne");
        r.name = names[i];
        r.shown = ring_shown(i);
        r.ra = l.mark_a;
        r.text = text[i];
    }
    return l;
}

int NowPlaying::rest_damage(const RestLook& a, const RestLook& b, Rect* out) const
{
    Scope scope(Fit::Kept, "np");
    if (a.size != b.size || a.ring_y != b.ring_y || a.column != b.column) {
        out[0] = kScreen;
        return 1;
    }
    int ring = px(tok::npRing), n = 0;
    auto put = [&](Rect r) {
        Rect c = r.intersect(kScreen);
        if (c.empty())
            return;
        if (n < DamageLog::kParts)
            out[n++] = c;
        else
            out[n - 1] = out[n - 1].unite(c);
    };
    if (a.back != b.back)
        put(back_ring_clip(kNpBackRing));
    int ax = px(tok::npArtX);
    auto art_at = [&](const RestLook& l) { return Rect{ax, l.art_y, ax + l.side, l.art_y + l.side}; };
    auto mark_at = [&](const RestLook& l) {
        int s = std::max(2, ring), cx = 0, my = 0;
        mark_center(ax, l.art_y, l.side, px(slot_y(3)), cx, my);
        return Rect{cx - s / 2 - 2, my - s / 2 - 2, cx + s / 2 + 2, my + s / 2 + 2};
    };
    bool moved = a.art_y != b.art_y || a.side != b.side;
    if (a.glyph != b.glyph || (moved && (a.glyph || b.glyph))) {
        put(art_at(a));
        if (moved)
            put(art_at(b));
    }
    if (a.mark != b.mark || a.mark_on != b.mark_on || (a.mark_a != b.mark_a && b.mark_on) || (moved && (a.mark_on || b.mark_on))) {
        put(mark_at(a));
        if (moved)
            put(mark_at(b));
    }
    for (int i = 0; i < std::max(a.n, b.n); i++) {
        const RingLook& x = a.ring[i];
        const RingLook& y = b.ring[i];
        if (x.look != y.look || x.focus != y.focus || x.lit != y.lit || x.one != y.one || x.name != y.name ||
            x.ra != y.ra || x.shown != y.shown || x.text != y.text) {
            int cx = px(np_lay().ring_x[i]), cy = px(slot_y(i));
            int h = ring / 2 + 2 + (x.look > 0 || y.look > 0 ? ring_halo(ring) : 0);
            Rect r{cx - h, cy - h, cx + h, cy + h};
            if (x.one || y.one) {
                double at = tok::npRepeatOneAt / 65536.0 * 3.14159265358979323846 / 180,
                       rad = to_px(tok::npRepeatOneR) / 65536.0;
                int gx = cx + (int)std::lround(rad * std::sin(at)), gy = cy - (int)std::lround(rad * std::cos(at)),
                    g = px(tok::npRepeatOne) / 2 + 2;
                r = r.unite(Rect{gx - g, gy - g, gx + g, gy + g});
            }
            put(r);
        }
    }
    return n;
}

bool NowPlaying::np_damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const
{
    if (id == kPlainLayer)
        return np_bands(id, v0, v1, &r, 1) == 1;
    if (id == kNpText0 || id == kNpText0 + 1)
        return text_log_[id - kNpText0].span(v0, v1, r);
    return (id == rest_layer() && rest_log_.span(v0, v1, r)) || (id == kTailNpTicks && ticks_log_.span(v0, v1, r));
}

void NowPlaying::rest_add(const Rect* parts, int n)
{
    if (n <= 0)
        return;
    Rect d;
    for (int i = 0; i < n; i++)
        d = d.unite(parts[i]);
    uint32_t v = ++rest_next_;
    rest_log_.add(rest_ver_, v, parts, n);
    rest_ver_ = v;
    if (d.x0 <= 0 && d.y0 <= 0 && d.x1 >= kPortraitW && d.y1 >= kPortraitH)
        rest_mark_ = v;
}

void NowPlaying::pend_swap()
{
    std::swap(nav_, pend_.nav);
    std::swap(rest_slot_, pend_.slot);
    std::swap(rest_look_, pend_.rest);
    std::swap(rest_log_, pend_.log);
    std::swap(rest_ver_, pend_.ver);
    std::swap(rest_mark_, pend_.mark);
    std::swap(text_key_, pend_.text_key);
    std::swap(slot_key_[0], pend_.slot_key[0]);
    std::swap(slot_key_[1], pend_.slot_key[1]);
    std::swap(text_slot_, pend_.text_slot);
    std::swap(text_ver_[0], pend_.text_ver[0]);
    std::swap(text_ver_[1], pend_.text_ver[1]);
}

void NowPlaying::set_keep(bool on)
{
    keep_ = on;
    if (!on)
        land_kept(true, true);
}

void NowPlaying::text_bump(int slot, const std::string& k, const Rect& box, const Drop& d)
{
    int up = std::max(px(tok::npArtTop) + d.art, d.base[2] + std::max(0, (int)d.head[2].lines.size() - 1) * d.gap[2] +
                                                     fonts_.ink_descent(album_role().style().px) + 1),
        down = std::min(px(tok::npArtTop) + d.art + d.side, d.base[3] - fonts_.ink_ascent(title_role().style().px) - 1);
    TextAt& w = text_at_[slot];
    uint32_t v = ++text_next_[slot];
    if (w.v && w.v == text_ver_[slot] && w.box.y0 == box.y0 && w.box.y1 == box.y1 && w.up == up && w.down == down &&
        !np_lay().land && box.y0 < up && up < down && down < box.y1) {
        const Rect parts[2] = {Rect{box.x0, box.y0, box.x1, up}, Rect{box.x0, down, box.x1, box.y1}};
        text_log_[slot].add(w.v, v, parts, 2);
    }
    w = TextAt{v, up, down, box};
    slot_key_[slot] = k;
    text_ver_[slot] = v;
}

void NowPlaying::next_ahead(bool on)
{
    Scope scope(Fit::Kept, "np");
    if (!on || !player_ || variant_ || web_shown() || lyrics_shown() || !by_ops() || !looked_ ||
        held_view_.on || kept_.text >= 0 || ahead_ || text_held_ || pend_on_ || drag_.live || drag_.d != 0 ||
        slide_busy() || player_->next_track() == kNone) {
        text_ahead_.text = -1;
        return;
    }
    if (dirty_)
        return;
    const uint64_t at[] = {player_->queue_rev(), player_->remote_rev(), (uint64_t)player_->repeat(), player_->track(),
                           player_->next_track(), (uint64_t)text_slot_};
    if (text_ahead_.text >= 0 && std::equal(std::begin(at), std::end(at), text_ahead_.at))
        return;
    text_ahead_.text = -1;
    Shown s = current(true);
    if (s.track == kNone)
        return;
    Drop d;
    d.drop = drop_of(s, d);
    if (d.drop < 0)
        return;
    std::string k = s.artist + '\x1f' + s.album_title + '\x1f' + s.title;
    for (int i = 0; i < laid_lines(); i++)
        k += '\x1f' + (i ? s.later[(size_t)i - 1] : s.next);
    k += '\x1f' + std::to_string(px(np_lay().title_y)) + '\x1f' + s.from + '\x1f' + drop_word(d) + '\x1f' + '0';
    int o = text_slot_ ^ 1;
    text_ahead_.box = text_box(s, d);
    if (slot_key_[o] != k)
        text_bump(o, k, text_ahead_.box, d);
    text_ahead_.shown = std::move(s);
    text_ahead_.drop = std::move(d);
    text_ahead_.text = o;
    std::copy(std::begin(at), std::end(at), text_ahead_.at);
}

void NowPlaying::set_keep_cover(bool on)
{
    keep_cover_ = on;
    if (!on)
        land_cover();
}

void NowPlaying::land_cover()
{
    if (art_keep_ < 0)
        return;
    art_keep_ = -1;
    if (!held_view_.on && !seen_view_.on)
        tiles_.keep_tile(nullptr);
    ops_gen_++;
    mark(kSiteLandKept);
}

void NowPlaying::land_kept(bool text, bool status)
{
    if ((!text || kept_.text < 0) && (!status || !kept_.status))
        return;
    if (text && kept_.text >= 0)
        glow_ver_++;
    if (text)
        kept_.text = -1;
    if (status)
        kept_.status = false;
    ops_gen_++;
    mark(kSiteLandKept);
}

void NowPlaying::set_nav_pend(bool on, int64_t now)
{
    land_kept(true, true);
    pend_.nav = on;
    pend_.slot = !rest_slot_;
    pend_.rest = rest_look_;
    pend_.log = rest_log_;
    pend_.ver = rest_ver_;
    pend_.mark = rest_mark_;
    pend_.text_key = text_key_;
    pend_.text_slot = text_slot_;
    for (int i = 0; i < 2; i++) {
        pend_.slot_key[i] = slot_key_[i];
        pend_.text_ver[i] = text_ver_[i];
    }
    pend_on_ = true;
    pend_step(now);
}

void NowPlaying::drop_pend() { pend_on_ = false; }

uint16_t NowPlaying::rest_layer() const { return rest_slot_ ? kTailNpRest1 : kNpRest; }

void NowPlaying::nav_land()
{
    if (!pend_on_)
        return;
    pend_swap();
    pend_on_ = false;
    slot_text_ = text_held_ ? held_ : shown_;
    slot_drop_ = drop_rec(slot_text_);
    slot_box_ = text_box(slot_text_, slot_drop_);
    mark(kSiteSetNav);
}

void NowPlaying::pend_step(int64_t now)
{
    pend_swap();
    std::string k = text_key();
    if (k != text_key_) {
        text_key_ = k;
        text_slot_ ^= 1;
        if (slot_key_[text_slot_] != k) {
            slot_key_[text_slot_] = k;
            text_ver_[text_slot_] = ++text_next_[text_slot_];
        }
    }
    RestLook l = rest_look(now);
    Rect parts[DamageLog::kParts];
    int n = rest_damage(rest_look_, l, parts);
    rest_look_ = l;
    rest_add(parts, n);
    pend_swap();
}

int NowPlaying::np_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const
{
    if (id == rest_layer())
        return rest_log_.bands(v0, v1, out, cap, true);
    if (id == kTailNpTicks)
        return ticks_log_.bands(v0, v1, out, cap, true);
    if (id == kNpText0 || id == kNpText0 + 1)
        return text_log_[id - kNpText0].bands(v0, v1, out, cap, true);
    if (id != kPlainLayer || v0 < 1 || v0 > v1 || v1 > plain_ver() || cap < 1)
        return -1;
    out[0] = plain_damage(v0, v1);
    return 1;
}

int NowPlaying::np_gap_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const
{
    if (cap < DamageLog::kParts)
        return -1;
    if (id == rest_layer() && rest_mark_ && v0 >= rest_mark_ && v0 <= v1 && v1 == rest_ver_)
        return rest_boxes(out);
    if (id == kTailNpTicks && ticks_mark_ && v0 >= ticks_mark_ && v0 <= v1 && v1 == ticks_ver_) {
        out[0] = bar_rect();
        out[1] = ticks_slot_[0];
        out[2] = ticks_slot_[1];
        return 3;
    }
    return -1;
}

bool NowPlaying::np_gap(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const
{
    Rect parts[DamageLog::kParts];
    int n = np_gap_bands(id, v0, v1, parts, DamageLog::kParts);
    r = {};
    for (int i = 0; i < n; i++)
        r = r.unite(parts[i]);
    return n >= 0;
}

int NowPlaying::rest_boxes(Rect* out) const
{
    RestLook a, b;
    a.size = b.size = rest_look_.size;
    a.ring_y = b.ring_y = rest_look_.ring_y;
    a.art_y = b.art_y = rest_look_.art_y;
    a.side = b.side = rest_look_.side;
    a.n = b.n = 3;
    b.back = b.mark = kOne;
    b.mark_on = b.glyph = true;
    for (RingLook& g : b.ring) {
        g.look = kOne;
        g.one = true;
    }
    return rest_damage(a, b, out);
}

std::string NowPlaying::shown_key() const
{
    std::string k = shown_.artist + '\x1f' + shown_.album_title + '\x1f' + shown_.title;
    for (int i = 0; i < laid_lines(); i++)
        k += '\x1f' + (i ? shown_.later[(size_t)i - 1] : shown_.next);
    return k + '\x1f' + std::to_string(px(np_lay().title_y)) + '\x1f' + shown_.from + '\x1f' + drop_key(shown_) +
           '\x1f' +
           (variant_ ? '1' : '0');
}

std::string NowPlaying::drop_key(const Shown& t) const
{
    Scope scope(Fit::Kept, "np");
    return drop_word(drop_ref(t));
}

template <class F> void NowPlaying::drop_each(const Drop& d, F put)
{
    for (int v : {std::max(0, d.drop), d.base[1], d.lift, d.down, d.art, d.side, d.title_dy, d.next_n,
                  d.next_n ? d.next_y[0] : 0, d.cut, (int)d.album_cut})
        put(v);
    if (d.next_n > d.more_at) {
        put(d.more_cut);
        put(d.more_gap);
    }
    auto block = [&](const TextBlock& b) {
        put((int)b.lines.size() * 2 + b.complete);
        for (const std::pair<size_t, size_t>& l : b.lines)
            put((int)l.second);
    };
    for (const TextBlock& b : d.head)
        block(b);
    for (int i = 0; i < d.next_n; i++)
        block(d.next_b[i]);
}

std::string NowPlaying::drop_word(const Drop& d)
{
    std::string w;
    drop_each(d, [&](int v) { w += std::to_string(v) + ','; });
    return w;
}

bool NowPlaying::interacting(int64_t now) const
{
    return pressing(now) || title_glow_.moving(now) || slide_busy() || drag_.live || drag_.d != 0 || slide_held(now);
}

void NowPlaying::lyric_ops(Frame& f, uint16_t first, Rect in, int alpha) const
{
    uint16_t still = (uint16_t)(first + kLyrQuadAt), lit = (uint16_t)(still + kLyrQuads);
    uint16_t rows = (uint16_t)(still + std::count_if(lyr_draws_.begin(), lyr_draws_.end(),
                                                     [](const LyrDraw& d) { return !d.lit; }));
    for (const LyrDraw& d : lyr_draws_) {
        uint16_t at = d.lit == 2 ? --lit : d.lit ? rows++ : still++;
        Rect clip = d.clip.intersect(in);
        int a = (d.big ? d.a : d.a * lyr_in_a_ >> 8) * alpha >> 8;
        if (Op* o = clip.empty() || a <= 0 ? nullptr : f.add(OpKind::Quad, at)) {
            o->layer = d.layer;
            o->version = d.ver;
            o->src = d.src;
            o->xf = Xform::at(fx_int(d.x), fx_int(d.y) + d.part);
            o->xf.scale = d.scale * kOne;
            o->clip = clip;
            o->a = a;
            if (d.part || d.scale > 1)
                o->sample = Sample::Linear;
        }
    }
}

void NowPlaying::ops(Frame& f, OpsMode m, uint16_t first, int alpha, bool glow, bool lines, bool strip) const
{
    Scope scope(Fit::Kept, "np");
    uint16_t id = first;
    auto quad = [&](uint16_t layer, uint32_t version, Rect src) {
        Op* o = f.add(OpKind::Quad, id++);
        if (o) {
            o->layer = layer;
            o->version = version;
            o->src = src;
        }
        return o;
    };
    auto fill = [&](uint32_t rgb, int a, Rect src) {
        if (Op* o = f.add(OpKind::Fill, id++)) {
            o->rgb = rgb;
            o->a = a;
            o->src = src;
        }
    };
    if (m == OpsMode::Bare || m == OpsMode::Held) {
        id += 4;
    } else if (x888_shade(bd_drawn_)) {
        quad(kTailNpShade, shade_ver_, kScreen);
        id += 3;
    } else {
        BackdropProgram p = backdrop_program(bd_drawn_);
        auto frame = [&](const void* px, uint32_t& ver) -> int {
            int i = bd_index(px);
            if (i == kBdFrames - 1) {
                ver = bd_ver_[i];
                return kNpMix;
            }
            int r = i >= 0 ? ring_of(bd_ptr(i)) : -1;
            ver = r >= 0 ? bd_ring_ver_[r] : 0;
            return r >= 0 ? kNpBd0 + r : -1;
        };
        uint32_t ver = 0;
        int c = frame(p.copy.px, ver);
        bool lone = !(p.src[0].px && p.a[0] > 0) && !(p.src[1].px && p.a[1] > 0);
        std::shared_ptr<const Image> rest = rest_bd();
        if (c >= 0 && lone && rest && rest_ok() && p.copy.px == rest->mem.data() && rest.get() == rest_bd_px_) {
            c = kTailNpBdRest;
            ver = rest_bd_ver_;
        }
        if (c >= 0) {
            if (Op* o = quad((uint16_t)c, ver, kScreen))
                o->blend = Blend::Copy;
        } else {
            fill(p.fill, 256, kScreen);
        }
        for (int j = 0; j < 2; j++) {
            int i = frame(p.src[j].px, ver);
            if (i >= 0 && p.a[j] > 0) {
                if (Op* o = quad((uint16_t)i, ver, kScreen))
                    o->a = std::min(p.a[j], 256);
            } else {
                id++;
            }
        }
        if (p.k > 0)
            fill(p.dim, std::min(p.k, 256), kScreen);
        else
            id++;
    }
    if (m == OpsMode::Ground)
        return;
    int from = f.n;
    auto leg = [&] {
        for (int i = from; i < f.n && alpha < 256; i++) {
            f.ops[i].a = f.ops[i].a * alpha >> 8;
            if (f.ops[i].blend == Blend::Copy)
                f.ops[i].blend = Blend::Over;
        }
    };
    if (m == OpsMode::Held) {
        for (const Op& h : held_view_.ops) {
            int art = h.layer - kNpArt0;
            if (h.kind == OpKind::Quad && ((art >= 0 && art < kCovers && !cover_img(art)) ||
                                           (h.layer == kNpGlow && title_glow_.key() != held_view_.glow_key)))
                continue;
            if (Op* o = f.add(h.kind, (uint16_t)(first + h.id))) {
                *o = h;
                o->id = (uint16_t)(first + h.id);
                o->version = h.layer == kPlainLayer ? plain_ver() : h.version;
                if (size_t i = (size_t)(&h - held_view_.ops.data()); i < held_view_.faded.size() && held_view_.faded[i])
                    o->a = alpha256(held_view_.faded[i] == 2 ? more_alpha(rest_at_) : hide_alpha(rest_at_));
            }
        }
        leg();
        return;
    }
    Rect ar = art_rect();
    int cx = np_lay().column ? px(np_lay().mark_clip) : kPortraitW;
    int rt = np_lay().column ? kPortraitH
                         : std::clamp(px(ring_y() - tok::npRing / 2 - tok::npRingStroke), ar.y1, kPortraitH);
    int slot = kept_.text >= 0 ? kept_.text : text_slot_;
    uint16_t text = (uint16_t)(kNpText0 + slot), rest = rest_layer();
    Rect boxes[DamageLog::kParts];
    int nb = rest_boxes(boxes);
    auto cover = [&](Rect band) {
        Rect u;
        for (int k = 0; k < nb; k++)
            if (!boxes[k].intersect(band).empty())
                u = u.unite(boxes[k]);
        return u.intersect(band);
    };
    auto put = [&](uint16_t layer, uint32_t version, Rect src) -> Op* {
        if (!src.empty())
            return quad(layer, version, src);
        id++;
        return nullptr;
    };
    auto low = [&] {
        int x0 = np_lay().column ? cx : 0, y0 = np_lay().column ? 0 : rt;
        for (int i = 0; i < 3; i++) {
            int x1 = !np_lay().column && i < 2 ? px((np_lay().ring_x[i] + np_lay().ring_x[i + 1]) / 2) : kPortraitW;
            int y1 = np_lay().column && i < 2 ? std::max(y0, px((slot_y(i) + slot_y(i + 1)) / 2)) : kPortraitH;
            if (Op* o = put(rest, rest_ver_, cover(Rect{x0, y0, x1, y1})))
                o->a = rest_look_.mark_q;
            (np_lay().column ? y0 : x0) = np_lay().column ? y1 : x1;
        }
        if (Op* o = strip ? quad(kTailNpStatus, status_ver(), status_box()) : nullptr)
            o->a = status_a_;
        leg();
    };
    Rect top{0, 0, cx, ar.y0}, st = status_box().intersect(top), back = cover(top);
    if (status_a_ < 256 && !st.empty()) {
        const Rect parts[4] = {Rect{0, 0, kPortraitW, st.y0}, Rect{0, st.y0, st.x0, st.y1},
                               Rect{st.x1, st.y0, kPortraitW, st.y1}, Rect{0, st.y1, kPortraitW, ar.y0}};
        for (Rect r : parts)
            put(rest, rest_ver_, r.intersect(back));
    } else {
        put(rest, rest_ver_, back);
        id += 3;
    }
    if (lyrics_shown()) {
        uint16_t end = (uint16_t)(id + 2);
        if (lines)
            lyric_ops(f, first);
        id = (uint16_t)(end - 2);
        if (plain_on() && plain_.live && !plain_.src.empty()) {
            if (Op* o = quad(kPlainLayer, plain_ver(), plain_.src)) {
                const EdgeRow* cut = plain_.edge.at;
                o->xf = Xform::at(0, fx_int(plain_.y));
                o->clip = plain_.clip;
                if (plain_.edge.cut && cut[0].line >= 0)
                    o->clip.y0 = cut[0].r.y1 + plain_.y;
                if (plain_.edge.cut && cut[1].line >= 0)
                    o->clip.y1 = cut[1].r.y0 + plain_.y;
                o->a = alpha256(sz().npPlainAlbum.alpha);
            }
            if (plain_thumb_.on())
                fill(thumb_rgb(), alpha256(plain_thumb_.a), plain_thumb_.r);
        }
        id = end;
        low();
        return;
    }
    Rect cols{px(tok::npTextX), 0, px(tok::npTextRight), kPortraitH};
    Rect tb = (kept_.text >= 0 ? kept_.box : text_box(text_held_ ? held_ : shown_)).intersect(cols);
    Rect text_up = Rect{0, 0, kPortraitW, ar.y1}.intersect(tb),
         text_down = Rect{0, ar.y1, kPortraitW, kPortraitH}.intersect(tb);
    if (text_up.empty())
        id++;
    else
        quad(text, text_ver_[slot], text_up);
    for (int i = 0; i < kCovers; i++) {
        Rect r = cover_[i].drawn ? Rect{cover_[i].x, ar.y0, cover_[i].x + (ar.x1 - ar.x0), ar.y1}.intersect(kScreen)
                                 : Rect{};
        int j = kept_art() >= 0 && cover_[i].drawn && cover_[i].shown ? kept_art() : i;
        bool img = cover_[j].img && !r.empty();
        if (!r.empty() && (phone_shown() ? img && art_a_ < 256 : !img || art_a_ < 256))
            fill(palette(dark_scheme()).tile, 256, r);
        else
            id++;
        if (img && art_a_ > 0) {
            if (Op* o = quad((uint16_t)(kNpArt0 + j), cover_ver_[j], r)) {
                if (art_a_ >= 256)
                    o->blend = Blend::Copy;
                else
                    o->a = art_a_;
                int t = cover_[j].w, x = cover_[i].x, s = ar.x1 - ar.x0;
                if (t != s) {
                    fx k = fx_div(fx_int(s), fx_int(t));
                    o->src = {x, ar.y0, x + t, ar.y0 + t};
                    o->xf = Xform::at(fx_int(x) - x * k, fx_int(ar.y0) - ar.y0 * k);
                    o->xf.scale = k;
                    o->clip = r;
                    o->sample = Sample::Linear;
                }
            }
        } else {
            id++;
        }
    }
    if (Op* o = put(rest, rest_ver_, cover(Rect{0, ar.y0, cx, rt})); o && rest_look_.mark_on)
        o->a = rest_look_.mark_q;
    quad(kTailNpTicks, ticks_ver_, ticks_rect());
    if (title_glow_.key() >= 0 && glow)
        quad(kNpGlow, glow_ver_, glow_box());
    else
        id++;
    const Drop& laid = kept_.text >= 0 ? kept_.drop : slot_drop_;
    bool more = laid.next_n > laid.more_at;
    Rect text_more = more ? Rect{0, laid.more_cut, kPortraitW, kPortraitH}.intersect(text_down) : Rect{};
    if (more)
        text_down.y1 = std::min(text_down.y1, laid.more_cut);
    if (text_down.empty())
        id++;
    else
        quad(text, text_ver_[slot], text_down);
    if (Op* o = rest_look_.more_q > 0 ? put(text, text_ver_[slot], text_more) : nullptr) {
        o->a = rest_look_.more_q;
        if (laid.more_gap > 0)
            o->xf = Xform::at(0, fx_int(-laid.more_gap));
    } else {
        id += rest_look_.more_q > 0 ? 0 : 1;
    }
    low();
}

bool NowPlaying::np_layer(uint16_t id, LayerRef& r) const
{
    Scope scope(Fit::Kept, "np");
    const Image* g = nullptr;
    uint32_t gen = 0;
    bool cover = id >= kNpArt0 && id < kNpArt0 + kCovers;
    if (id >= kNpBd0 && id < kNpBd0 + kNpBds) {
        g = bd_ring_[id - kNpBd0].lock().get();
        gen = bd_ring_ver_[id - kNpBd0];
    } else if (id == kTailNpBdRest) {
        g = rest_bd().get();
        if (g != rest_bd_px_)
            return false;
        gen = rest_bd_ver_;
    } else if (id == kNpMix) {
        if (mix_gen_ != mix_seen_)
            return false;
        g = bd_frame(kBdFrames - 1);
        gen = bd_ver_[kBdFrames - 1];
    } else if (cover) {
        g = cover_img(id - kNpArt0);
        gen = cover_ver_[id - kNpArt0];
    }
    if (!g)
        return false;
    r.s = frame_view(g);
    r.keyed = false;
    r.gen = gen;
    if (cover) {
        r.ox = cover_[id - kNpArt0].x;
        int j = id - kNpArt0;
        const HeldView* v = held_view_.on ? (held_view_.land && j == held_view_.cover ? &held_view_ : nullptr)
                            : j == kept_cover() ? &seen_view_
                                                : nullptr;
        r.oy = v ? v->rest.art_y : art_rect().y0;
        r.fmt = LayerFmt::Opaque;
    } else {
        r.fmt = LayerFmt::Solid;
    }
    return r.s.w > 0 && r.s.h > 0;
}

bool NowPlaying::np_extent(uint16_t id, PaintedExt& e) const
{
    if (id >= kNpLyr0 && id < kNpLyr0 + kNpLyrs)
        return id == kPlainLayer ? plain_extent(e) : sheet_extent(id, e);
    Scope scope(Fit::Kept, "np");
    switch (id) {
    case kTailNpTicks:
        e.r = ticks_rect();
        e.version = ticks_ver_;
        break;
    case kTailNpStatus:
        e.r = status_rect();
        e.version = status_ver_;
        e.copy = true;
        e.ground_moves = (bd_drawn_.a & 255) || bd_drawn_.old_a > 0 || (bd_drawn_.hand & 255);
        e.epoch = fonts_.owed_epoch();
        break;
    case kTailNpShade:
        if (!x888_shade(bd_drawn_))
            return false;
        e.r = kScreen;
        e.version = shade_ver_;
        break;
    case kNpRest:
    case kTailNpRest1:
        if (id != rest_layer())
            return false;
        e.r = kScreen;
        e.version = rest_ver_;
        break;
    case kNpGlow:
        if (title_glow_.key() < 0)
            return false;
        e.r = glow_box();
        e.version = glow_ver_;
        break;
    case kNpText0:
    case kNpText0 + 1:
        if (id != kNpText0 + text_slot_ && id - kNpText0 != kept_.text && id - kNpText0 != text_ahead_.text && !ahead_)
            return false;
        e.r = id - kNpText0 == kept_.text   ? kept_.box
              : id - kNpText0 == text_ahead_.text ? text_ahead_.box
                                            : text_box(text_held_ && id == kNpText0 + text_slot_ ? held_ : shown_);
        e.version = text_ver_[id - kNpText0];
        break;
    default:
        return false;
    }
    bool boxed = id == kNpGlow || id == kNpText0 || id == kNpText0 + 1;
    e.gen = boxed ? (uint32_t)((e.r.y0 & 0xFF) << 8 | (e.r.y1 & 0xFF)) : 0;
    return true;
}

bool NowPlaying::np_extent_at(uint16_t id, uint32_t v, PaintedExt& e) const
{
    for (int i = 0; held_view_.on && i < held_view_.n; i++)
        if (held_view_.id[i] == id && held_view_.ext[i].version == v) {
            e = held_view_.ext[i];
            return true;
        }
    if (!np_extent(id, e))
        return false;
    if (id == kTailNpStatus && kept_.status && v == kept_.status_ver)
        e.version = v;
    return true;
}

const NowPlaying::HeldView* NowPlaying::held_at(uint16_t id, uint32_t v) const
{
    for (int i = 0; held_view_.on && i < held_view_.n; i++)
        if (held_view_.id[i] == id && held_view_.ext[i].version == v)
            return &held_view_;
    return nullptr;
}

int NowPlaying::fade_keys(uint16_t* id, uint32_t* ver, int cap) const
{
    int n = 0;
    auto add = [&](uint16_t i, uint32_t v) {
        if (n < cap) {
            id[n] = i;
            ver[n++] = v;
        }
    };
    if (lyrics_shown() && by_ops()) {
        n = lyric_keys(id, ver, cap);
        add(rest_layer(), rest_ver_);
        add(kTailNpStatus, status_ver_);
        return n;
    }
    add(rest_layer(), rest_ver_);
    add((uint16_t)(kNpText0 + text_slot_), text_ver_[text_slot_]);
    add(kTailNpTicks, ticks_ver_);
    add(kTailNpStatus, status_ver_);
    for (int j = 0; j < kCovers; j++)
        if (cover_[j].drawn && cover_[j].shown && cover_img(j))
            add((uint16_t)(kNpArt0 + j), cover_ver_[j]);
    return n;
}

void NowPlaying::fill_view(HeldView& h, bool glow) const
{
    Scope scope(Fit::Kept, "np");
    h.on = true;
    h.variant = variant_;
    h.cover = -1;
    h.n = 0;
    int slot = kept_.text >= 0 ? kept_.text : text_slot_;
    h.text_slot = slot;
    h.glow_key = glow ? title_glow_.key() : -1;
    h.at = rest_at_;
    h.shown = kept_.text >= 0 ? kept_.shown : text_held_ ? held_ : shown_;
    h.drop = kept_.text >= 0 ? kept_.drop : drop_rec(text_held_ ? held_ : shown_);
    h.ticks = ticks_;
    h.status = kept_.status ? kept_.seen : status_seen_;
    h.rest = rest_look_;
    bool lyr = lyrics_shown();
    for (int j = 0; j < kCovers; j++)
        if (cover_[j].drawn && cover_[j].shown && !lyr)
            h.cover = j;
    const Cover* k = h.cover >= 0 ? &cover_[h.cover] : nullptr;
    h.cover_x = k ? k->x : 0;
    h.cover_ver = k ? cover_ver_[h.cover] : 0;
    h.cover_track = k ? k->track : kNone;
    h.blank = art_blank();
    for (uint16_t id : {rest_layer(), (uint16_t)(kNpText0 + slot), kTailNpTicks, kTailNpStatus, kNpGlow})
        if (PaintedExt e; h.n < kHeldLayers && (id != kNpGlow || glow) &&
                          (!lyr || id == rest_layer() || id == kTailNpStatus) && np_extent(id, e)) {
            e.version = id == kTailNpStatus ? status_ver() : e.version;
            h.id[h.n] = id;
            h.ext[h.n++] = e;
        }
    Frame f;
    ops(f, OpsMode::Bare, 0, 256, glow);
    h.ops.assign(f.ops, f.ops + f.n);
    h.faded.clear();
    if (!hide_)
        return;
    for (const Op& o : h.ops) {
        bool on = false;
        for (int i = 0; i < 4 && o.layer == rest_layer() && h.rest.mark_a == kOne; i++) {
            int x = 0, y = h.rest.slot[i];
            if (i < 3)
                x = px(np_lay().ring_x[i]);
            else
                mark_center(px(tok::npArtX), h.rest.art_y, h.rest.side, y, x, y);
            on = on || ((i < 3 || h.rest.mark_on) && !o.src.intersect(Rect{x, y, x + 1, y + 1}).empty());
        }
        bool song = o.kind == OpKind::Quad && o.layer == kNpText0 + h.text_slot && h.drop.next_n > h.drop.more_at &&
                    o.src.y0 >= h.drop.more_cut;
        h.faded.push_back(song ? 2 : on ? 1 : 0);
    }
}

void NowPlaying::hold_view(bool glow, bool land)
{
    HeldView h;
    fill_view(h, glow);
    h.land = land;
    const Cover* k = land && h.cover >= 0 ? &cover_[h.cover] : nullptr;
    bool tile = k && !k->art && (k->tile == tiles_.kept_tile() || k->rev == tiles_.rev());
    if (h.cover >= 0 && !cover_[h.cover].art && cover_[h.cover].img)
        cover_[h.cover].rev = tiles_.rev();
    seen_view_ = HeldView{};
    tiles_.keep_tile(tile ? k->tile : nullptr);
    held_view_ = std::move(h);
    plain_held_ = std::any_of(held_view_.ops.begin(), held_view_.ops.end(),
                              [](const Op& o) { return o.kind == OpKind::Quad && o.layer == kPlainLayer; });
    sheet_marks();
    land_kept(true, true);
}

void NowPlaying::drop_view()
{
    if (held_view_.on)
        mark(kSiteDropView);
    held_view_ = HeldView{};
    plain_held_ = lyr_late_ = false;
    sheet_marks();
    tiles_.keep_tile(nullptr);
}

void NowPlaying::see_view()
{
    if (held_view_.on)
        return;
    if (lyrics_shown() || drag_.live || drag_.d != 0 || slide_busy() || text_held_) {
        forget_view();
        return;
    }
    HeldView& h = seen_view_;
    fill_view(h, true);
    h.land = h.seen = true;
    if (h.cover >= 0 && !cover_[h.cover].img)
        h.cover = -1;
    const Cover* c = h.cover >= 0 ? &cover_[h.cover] : nullptr;
    bool tile = c && !c->art;
    if (tile && c->tile != tiles_.kept_tile() && c->rev != tiles_.rev()) {
        forget_view();
        return;
    }
    tiles_.keep_tile(tile ? c->tile : nullptr);
}

void NowPlaying::see_held()
{
    HeldView& h = held_view_;
    if (!h.on || !h.land || h.seen)
        return;
    if (h.cover >= 0 && !cover_[h.cover].img && cover_ver_[h.cover] == h.cover_ver)
        h.cover = -1;
    h.seen = true;
    seen_view_ = std::move(h);
    h = HeldView{};
    mark(kSiteDropView);
}

int NowPlaying::kept_cover() const
{
    if (held_view_.cover >= 0)
        return held_view_.cover;
    const HeldView& h = seen_view_;
    if (!h.on || h.cover < 0 || h.cover_track == shown_.track)
        return -1;
    const Cover& c = cover_[h.cover];
    return c.track == h.cover_track && c.tile && c.tile == tiles_.kept_tile() ? h.cover : -1;
}

bool NowPlaying::take_view()
{
    HeldView& h = seen_view_;
    if (!h.on || held_view_.on || lyrics_shown())
        return false;
    if (h.cover >= 0) {
        Cover& c = cover_[h.cover];
        if (cover_ver_[h.cover] != h.cover_ver || c.track != h.cover_track ||
            (c.art ? !art_ || art_->gen != c.art : c.tile != tiles_.kept_tile()))
            return false;
        c.x = h.cover_x;
        c.rev = tiles_.rev();
        for (Cover& o : cover_)
            o.drawn = o.shown = &o == &c;
    }
    held_view_ = std::move(h);
    h = HeldView{};
    return true;
}

void NowPlaying::forget_view()
{
    if (!seen_view_.on)
        return;
    seen_view_ = HeldView{};
    if (!held_view_.on)
        tiles_.keep_tile(nullptr);
}

int NowPlaying::seen_layers(uint16_t* layer, PaintedExt* ext, int cap) const
{
    int n = seen_view_.on ? std::min(seen_view_.n, cap) : 0;
    std::copy_n(seen_view_.id, n, layer);
    std::copy_n(seen_view_.ext, n, ext);
    return n;
}

int NowPlaying::held_layers(uint16_t* layer, uint32_t* ver, int cap) const
{
    int n = 0;
    for (int i = 0; held_view_.on && i < held_view_.n && n < cap; i++) {
        layer[n] = held_view_.id[i];
        ver[n++] = held_view_.ext[i].version;
    }
    return n;
}

bool NowPlaying::held_other(uint16_t layer, uint32_t ver) const
{
    for (const Op& o : held_view_.ops)
        if (o.layer == layer && o.version != ver)
            return true;
    return false;
}

void NowPlaying::np_kept(uint16_t id, uint32_t v)
{
    if (id == kTailNpStatus && v == status_ver_)
        status_seen_drawn();
}

void NowPlaying::status_seen_drawn()
{
    battery_drawn_ = status_seen_.battery;
    bt_drawn_ = status_seen_.bt;
    link_drawn_ = status_seen_.link;
    wifi_drawn_ = status_seen_.wifi;
    clock_drawn_ = status_seen_.clock;
    percent_drawn_ = status_seen_.percent;
    volume_drawn_ = status_seen_.volume;
    play_drawn_ = status_seen_.play;
    dark_drawn_ = status_seen_.dark;
}

Painted NowPlaying::np_content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a)
{
    Scope scope(Fit::Kept, "np");
    if (id >= kNpLyr0 && id < kNpLyr0 + kNpLyrs)
        return id == kPlainLayer ? plain_content(v, c, ox, oy, a) : sheet_content(id, v, c, ox, oy, a);
    PaintedExt e;
    bool boxed = id == kTailNpTicks || id == kNpGlow || id == kNpText0 || id == kNpText0 + 1;
    if (!np_extent_at(id, v, e) || e.version != v || ox || (oy && !boxed))
        return Painted::Gone;
    const HeldView* h = held_at(id, v);
    bool old_bar = !h && id == kTailNpStatus && kept_.status && v == kept_.status_ver;
    NpParts keep = parts_;
    parts_ = {};
    parts_.content = parts_.back = parts_.rings = parts_.status = parts_.title = parts_.top = std::clamp(a, 0, 256);
    MarkKeep was = hold_marks();
    uint32_t owe = fonts_.owed_epoch(), misses = fonts_.fallback_misses(), deferred = fonts_.deferrals();
    int ax = px(tok::npArtX);
    Rect text_clip{px(tok::npTextX), oy, px(tok::npTextRight), kPortraitH + oy};
    switch (id) {
    case kTailNpTicks:
        paint_ticks(c, h ? h->ticks : ticks_, -oy);
        break;
    case kTailNpStatus: {
        parts_ = {};
        parts_.status = std::clamp(a, 0, 256);
        const StatusSeen& st = h ? h->status : old_bar ? kept_.seen : status_seen_;
        prof::Scope pn(prof::NpStatus);
        int x0 = 0;
        Ink ink(c, InkRole::Plane, kPartStatus);
        if (!draw_status(c, fonts_, glyphs_, st.battery, st.play, parts_.status, st.bt, st.clock, st.percent, st.wifi,
                         st.volume, kNpStatus, st.link, strip_ink(st.dark), &x0))
            mark(kSiteDrawStatus);
        if (!h && !old_bar)
            strip_from(x0);
        break;
    }
    case kTailNpShade: {
        int shade[kPortraitH];
        for (int y = 0; y < kPortraitH; y++)
            shade[y] = kShade.a[y] + (((256 - kShade.a[y]) * shade_k_ + 128) >> 8);
        backdrop_layer(c, *bd_->x888, c.clip(), shade);
        break;
    }
    case kNpRest:
    case kTailNpRest1: {
        const RestLook& l = h ? h->rest : rest_look_;
        draw_back_ring(c, glyphs_, false, l.back, kNpBackRing, parts_.back);
        if (l.glyph)
            draw_centered(c, glyphs_.glyph("bluetooth", bt_glyph_px(l.side)), ax + l.side / 2, l.art_y + l.side / 2,
                          kWhite, parts_.content);
        if (l.mark_on) {
            int mx = 0, my = 0;
            mark_center(ax, l.art_y, l.side, l.slot[3], mx, my);
            draw_mark(c, mx, my, l.mark, l.mark_a);
        }
        draw_rings(c, rest_at_, false, &l);
        break;
    }
    case kNpGlow: {
        const Shown& t = h ? h->shown : kept_.text >= 0 ? kept_.shown : text_held_ ? held_ : shown_;
        const Drop& d = h ? h->drop : kept_.text >= 0 ? kept_.drop : drop_ref(t);
        size_t n = title_glow_text(t, d, oy);
        if (!title_glow_.draw(c, fonts_, title_text_, n, row_clip(text_clip, glow_cut(d)), {}, h ? h->at : rest_at_,
                              parts_.content))
            mark(kSiteContentGlow);
        break;
    }
    default: {
        const Shown& t = h                                              ? h->shown
                       : kept_.text >= 0 && id - kNpText0 == kept_.text ? kept_.shown
                       : id - kNpText0 == text_ahead_.text                    ? text_ahead_.shown
                       : text_held_ && id == kNpText0 + text_slot_      ? held_
                                                                        : shown_;
        const Drop* k = h                                                ? &h->drop
                        : kept_.text >= 0 && id - kNpText0 == kept_.text ? &kept_.drop
                        : id - kNpText0 == text_ahead_.text                    ? &text_ahead_.drop
                                                                         : nullptr;
        const Drop& d = k ? *k : drop_ref(t);
        auto lines = [&](const Role& r, const std::string& s, int i, int x64) {
            draw_lines(c, r.style(), s, d.head[i], x64, d.base[i] + oy, d.gap[i], alpha256(r.alpha),
                       row_clip(text_clip, i == 3 ? d.cut & 1 : i == 2 && d.album_cut), true);
        };
        if (!t.from.empty())
            lines(from_role(), t.from, 0, to64(np_lay().text_x));
        lines(artist_role(), t.artist, 1, to64(tok::npTextX));
        lines(album_role(), t.album_title, 2, to64(tok::npTextX));
        lines(title_role(), t.title, 3, to64(tok::npTextX));
        const Role& nr = next_role(h ? h->variant : variant_);
        int next_x64 = to64(tok::npTextX + tok::npNextIndent), next_a = alpha256(nr.alpha);
        for (int i = 0; i < d.next_n; i++)
            draw_lines(c, nr.style(), i ? t.later[(size_t)i - 1] : t.next, d.next_b[i], next_x64,
                       d.next_y[i] + (i < d.more_at ? 0 : d.more_gap) + oy, d.next_gap, next_a,
                       row_clip(text_clip, (d.cut >> (i + 1)) & 1), true);
        break;
    }
    }
    bool owed = dirty_ || fonts_.owed_epoch() != owe || fonts_.fallback_misses() != misses ||
                fonts_.deferrals() != deferred;
    put_marks(was);
    parts_ = keep;
    return owed ? Painted::Owed : Painted::Done;
}

}
