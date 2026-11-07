#include "lock.h"

#include <algorithm>

#include "../core/gesture.h"
#include "nowplaying.h"
#include "roles.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms(fx t) { return t >> kFxBits; }

const Role& lyric_role() { return sz().npLyricNext; }

}

void LockPage::show(int64_t now)
{
    shown_at_ = now;
    lyric_at_ = -1000000;
    full_ = true;
    drawn_off_ = 0;
    rest();
}

void LockPage::set_track(uint32_t track, const std::string& title, const std::string& artist,
                         const std::string& album_title, bool bluetooth)
{
    if (track == track_ && title == title_ && artist == artist_ && album_title == album_title_ &&
        bluetooth == bluetooth_)
        return;
    track_ = track;
    title_ = title;
    artist_ = artist;
    if (album_title != album_title_ || album_ink_ < 0) {
        Scope scope(Fit::Kept, "lock");
        album_ink_ = fonts_.ink_descent(role::lockAlbum.style(), album_title.c_str());
    }
    album_title_ = album_title;
    bluetooth_ = bluetooth;
    text_dirty_ = true;
    text_gen_++;
}

void LockPage::set_ground(const std::shared_ptr<const Backdrop>& b)
{
    if (src_set_ && !src_.owner_before(b) && !b.owner_before(src_))
        return;
    src_ = b;
    src_set_ = true;
    src_held_ = b != nullptr;
    full_ = true;
}

void LockPage::set_clock(const std::string& c) { clock_ = c; }

void LockPage::set_lyric(const std::string& line, Dir level, bool right, int64_t now)
{
    if (line == lyric_.s && (line.empty() || (level == lyric_.level && right == lyric_.right)))
        return;
    lyric_old_ = std::move(lyric_);
    lyric_ = Line{line, level, right};
    lyric_at_ = now;
    if (lyric_on_)
        lyric_dirty_ = true;
}

void LockPage::set_lyric_on(bool on)
{
    if (on == lyric_on_)
        return;
    lyric_on_ = on;
    full_ = true;
}

void LockPage::set_drift_on(bool on)
{
    if (on == drift_on_)
        return;
    drift_on_ = on;
    full_ = true;
}

void LockPage::lay(Line& l)
{
    if (l.laid)
        return;
    TextStyle st = lyric_role().style();
    if (bidi_plain(l.s, l.level)) {
        l.run = GlyphRun();
        l.run.st = st;
        l.run.is_plain = true;
        l.run.plain = l.s;
        l.run.width64 = fonts_.width64(st, l.s.c_str());
    } else {
        l.run = fonts_.run(st, l.s, l.level);
    }
    l.laid = l.run.complete;
}

fx LockPage::lyric_alpha(int64_t now) const
{
    int d = ms(tok::motion_valueChange);
    int64_t e = now - lyric_at_;
    if (e < d)
        return fx_lerp(kOne, tok::motion_valueDip, (fx)(e * kOne / d));
    if (e < 2 * d)
        return fx_lerp(tok::motion_valueDip, kOne, (fx)((e - d) * kOne / d));
    return kOne;
}

int LockPage::drift_cap() const
{
    Scope scope(Fit::Kept, "lock");
    fx album = tok::lockArtY + tok::lockTitleDrop + tok::lockArtistPitch + tok::lockAlbumPitch;
    TextStyle st = role::lockAlbum.style();
    int down = album_ink_ >= 0 ? album_ink_ : fonts_.ink_descent(st.weight, st.px);
    int ink = std::max(px(album) + down, px(tok::lockArtY) + std_px(tok::lockArt));
    return bar_rect().y0 - px(fx_int(1)) - ink;
}

int LockPage::drift(int64_t now) const
{
    Scope scope(Fit::Kept, "lock");
    int cap = drift_cap();
    if (!drift_on_)
        return std::min(0, cap);
    int half = ms(tok::motion_lockDrift);
    int64_t t = (now - shown_at_) % (2 * (int64_t)half);
    if (t < 0)
        t += 2 * (int64_t)half;
    if (t >= half)
        t = 2 * (int64_t)half - t;
    int from = std::min(px(tok::motion_lockDriftFrom), cap);
    return fx_round(fx_lerp(fx_int(from), fx_int(px(tok::motion_lockDriftTo)), (fx)(t * kOne / half)));
}

Rect LockPage::bar_rect()
{
    Scope scope(Fit::Kept, "lock");
    return Rect{0, kPortraitH - px(tok::lock_bar) - px(tok::lock_line), kPortraitW, kPortraitH};
}

Rect LockPage::clock_band()
{
    Scope scope(Fit::Kept, "lock");
    int base = px(tok::saverClockBaseline), p = role::saverClock.style().px;
    return Rect{0, base - 2 * p, kPortraitW, base + p / 2}.intersect(kScreen);
}

Rect LockPage::band(int d) const
{
    Scope scope(Fit::Kept, "lock");
    int lp = lyric_role().style().px, tp = role::lockTitle.style().px, ap = role::lockAlbum.style().px;
    fx title = tok::lockArtY + tok::lockTitleDrop, album = title + tok::lockArtistPitch + tok::lockAlbumPitch;
    int top = std::min({px(tok::lockLyricBaseline) - 2 * lp, px(tok::lockArtY), px(title) - tp});
    int bottom = std::max(px(tok::lockArtY) + std_px(tok::lockArt), px(album) + ap);
    return Rect{0, top + d, kPortraitW, bottom + d}.intersect({0, 0, kPortraitW, bar_rect().y0});
}

Rect LockPage::damage(int64_t now) const
{
    if (full_ || (src_held_ && src_.expired()))
        return kScreen;
    Rect d;
    int dr = drift(now);
    if (dr != drawn_drift_ || text_dirty_ || art_dirty_ || lyric_dirty_ || retry_ ||
        (lyric_on_ && alpha256(lyric_alpha(now)) != drawn_lyric_))
        d = band(drawn_drift_).unite(band(dr));
    if (clock_ != clock_drawn_ || retry_)
        d = d.unite(clock_band());
    return d.empty() ? Rect{} : Rect{0, d.y0, kPortraitW, d.y1};
}

int64_t LockPage::wake_at(int64_t now) const
{
    if (!drift_on_)
        return -1;
    int64_t half = ms(tok::motion_lockDrift), e = now - shown_at_;
    int64_t end = shown_at_ + ((e >= 0 ? e : e - half + 1) / half + 1) * half;
    int v = drift(now);
    for (int i = 0; i < 2; i++, end += half) {
        if (drift(end) == v) {
            now = end;
            continue;
        }
        int64_t lo = now, hi = end;
        while (hi - lo > 1) {
            int64_t mid = lo + (hi - lo) / 2;
            (drift(mid) == v ? lo : hi) = mid;
        }
        return hi;
    }
    return -1;
}

void LockPage::ground(Canvas& c, Rect r)
{
    std::shared_ptr<const Backdrop> b = src_.lock();
    if (b && b->w == kPortraitW && b->h == kPortraitH)
        NowPlaying::shade(c, *b, r);
    else
        c.fill(r, tok::color_bg);
}

void LockPage::render(Canvas& c, int64_t now, Rect r)
{
    Scope scope(Fit::Kept, "lock");
    r = r.intersect(kScreen);
    if (r.empty())
        return;
    auto inside = [&](Rect b) { return b.empty() || (b.y0 >= r.y0 && b.y1 <= r.y1); };
    Rect keep = c.clip(), bar = bar_rect(), above{0, 0, kPortraitW, bar.y0};
    c.set_clip(r);
    ground(c, r);
    bool ok = true;
    TextStyle cs = role::saverClock.style();
    int right64 = to64(tok::canvasW - tok::edge);
    if (!clock_.empty() && !clock_band().intersect(r).empty())
        ok = fonts_.draw(c, cs, clock_.c_str(), right64 - fonts_.width64(cs, clock_.c_str()),
                         px(tok::saverClockBaseline), kWhite, alpha256(role::saverClock.alpha));
    int d = drift(now);
    Rect content = band(d);
    bool owed = false;
    if (!content.intersect(r).empty()) {
        c.set_clip(r.intersect(above));
        int side = std_px(tok::lockArt), ax = px(tok::edge), ay = px(tok::lockArtY) + d;
        if (bluetooth_) {
            if (art_ && phone_ && art_->matches(*phone_) && art_->saver.w == side)
                c.blit(art_->saver, ax, ay);
            else
                draw_centered(c, glyphs_.glyph("bluetooth", px(tok::lockBtGlyph)), ax + side / 2, ay + side / 2, kWhite,
                              256);
        } else {
            const Image* img = track_ != 0xFFFFFFFFu ? tiles_.track(track_, side) : nullptr;
            if (img && img->w == side) {
                c.blit(*img, ax, ay);
            } else {
                c.fill({ax, ay, ax + side, ay + side}, tok::color_tile);
                owed = track_ != 0xFFFFFFFFu;
            }
        }
        c.set_clip(Rect{px(tok::lockTextX), 0, px(tok::canvasW - tok::edge), kPortraitH}.intersect(r).intersect(above));
        int x64 = to64(tok::lockTextX);
        fx title = tok::lockArtY + tok::lockTitleDrop;
        fx artist = title + tok::lockArtistPitch, album = artist + tok::lockAlbumPitch;
        ok = fonts_.draw(c, role::lockTitle.style(), title_.c_str(), x64, px(title) + d, kWhite,
                         alpha256(role::lockTitle.alpha)) &&
             ok;
        ok = fonts_.draw(c, role::lockArtist.style(), artist_.c_str(), x64, px(artist) + d, kWhite,
                         alpha256(role::lockArtist.alpha)) &&
             ok;
        ok = fonts_.draw(c, role::lockAlbum.style(), album_title_.c_str(), x64, px(album) + d, kWhite,
                         alpha256(role::lockAlbum.alpha)) &&
             ok;
        Line& line = now - lyric_at_ < ms(tok::motion_valueChange) ? lyric_old_ : lyric_;
        if (lyric_on_ && !line.s.empty()) {
            lay(line);
            const GlyphRun& run = line.run;
            int x1 = std::min(kPortraitW, px(tok::canvasW - tok::edge) + ((run.ink_right64 + 63) >> 6));
            c.set_clip(Rect{px(tok::edge), 0, x1, kPortraitH}.intersect(r).intersect(above));
            ok = fonts_.draw(c, run, line.right ? right64 - run.width64 : to64(tok::edge),
                             px(tok::lockLyricBaseline) + d, kWhite,
                             alpha256(fx_mul(lyric_role().alpha, lyric_alpha(now)))) &&
                 line.laid && ok;
        }
    }
    c.set_clip(r);
    int line_h = px(tok::lock_line);
    c.fill({0, bar.y0, kPortraitW, bar.y0 + line_h}, tok::color_black);
    c.fill({0, bar.y0 + line_h, kPortraitW, kPortraitH}, kWhite);
    c.set_clip(keep);
    bool content_in = inside(content), clock_in = inside(clock_band());
    if (content_in) {
        drawn_drift_ = d;
        drawn_lyric_ = alpha256(lyric_alpha(now));
        text_dirty_ = lyric_dirty_ = art_dirty_ = false;
        art_owed_ = owed;
    }
    if (clock_in)
        clock_drawn_ = clock_;
    if (content_in && clock_in)
        retry_ = !ok;
    else if (!ok)
        retry_ = true;
    if (r.y0 == 0 && r.y1 == kPortraitH)
        full_ = false;
}

void LockPage::warm(const std::string& title, const std::string& artist, const std::string& album,
                    std::vector<WarmText>& out)
{
    Scope scope(Fit::Kept, "lock");
    warm_add(out, role::lockTitle.style(), title);
    warm_add(out, role::lockArtist.style(), artist);
    warm_add(out, role::lockAlbum.style(), album);
}

void LockPage::warm_lyric(const std::string& line, Dir level, std::vector<WarmText>& out)
{
    Scope scope(Fit::Kept, "lock");
    warm_add(out, lyric_role().style(), line, level);
}

void LockPage::down(fx py, fx x, fx y, int64_t ms_at, int64_t now)
{
    base_ = drag_ ? off_ : ease_.at(now);
    off_ = base_;
    ease_.set(base_);
    py0_ = py;
    x0_ = x;
    y0_ = y;
    drag_ = true;
    commit_ = false;
    vel_.clear();
    vel_.add(ms_at, y);
}

void LockPage::move(fx py, fx y, int64_t ms_at)
{
    if (!drag_)
        return;
    off_ = std::clamp<fx>(base_ + py0_ - py, 0, fx_int(kPortraitH));
    vel_.add(ms_at, y);
}

void LockPage::up(fx py, fx x, fx y, int64_t ms_at, int64_t now)
{
    if (!drag_)
        return;
    move(py, y, ms_at);
    bool swipe = false;
    {
        Scope scope(Fit::Kept, "lock");
        swipe = swipe_up_of((int64_t)x - x0_, (int64_t)y - y0_) == Swipe::Up &&
                vel_.per_s() <= -(int64_t)std_u(tok::flingMin);
    }
    commit_ = (int64_t)off_ * 2 >= (int64_t)fx_int(kPortraitH) || swipe;
    ease_.run(now, off_, commit_ ? fx_int(kPortraitH) : 0, ms(tok::motion_lockCommit), Curve::ExpOut6);
    drag_ = false;
}

void LockPage::rest()
{
    drag_ = commit_ = false;
    off_ = base_ = 0;
    ease_.set(0);
    vel_.clear();
}

int LockPage::offset(int64_t now) const { return fx_round(drag_ ? off_ : ease_.at(now)); }

bool LockPage::moving(int64_t now) const { return drag_ || fx_round(ease_.at(now)) != fx_round(ease_.to); }

}
