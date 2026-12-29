#include "lock.h"

#include <algorithm>

#include "../core/gesture.h"
#include "nowplaying.h"
#include "roles.h"
#include "size.h"

namespace fd {

static_assert(tok::lockArt == tok::saverArt, "the lock asks the track art at the saver art size");

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms(fx t) { return t >> kFxBits; }

const Role& lyric_role() { return sz().npLyricNext; }

}

void LockPage::show(int64_t, bool whole)
{
    lyric_at_ = -1000000;
    full_ = full_ || whole;
    drawn_off_ = 0;
    drawn_a_ = 256;
    rest();
}

void LockPage::set_track(uint32_t track, const std::string& title, const std::string& artist,
                         const std::string& album_title, bool bluetooth, bool tile)
{
    if (track == track_ && title == title_ && artist == artist_ && album_title == album_title_ &&
        bluetooth == bluetooth_ && tile == tile_)
        return;
    tile_ = tile;
    track_ = track;
    title_ = title;
    artist_ = artist;
    album_title_ = album_title;
    bluetooth_ = bluetooth;
    text_dirty_ = true;
    text_gen_++;
}

void LockPage::set_ground(const std::shared_ptr<const BdImage>& b)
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
    const Line& cur = line_[cur_];
    if (line == cur.s && (line.empty() || (level == cur.level && right == cur.right)))
        return;
    cur_ ^= 1;
    line_[cur_] = Line{line, level, right};
    line_ver_[cur_]++;
    lyric_at_ = now;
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

Rect LockPage::clock_band()
{
    Scope scope(Fit::Kept, "lock");
    int base = px(tok::saverClockBaseline), p = role::saverClock.style().px;
    return Rect{0, base - 2 * p, kPortraitW, base + p / 2}.intersect(kScreen);
}

Rect LockPage::power_band()
{
    Scope scope(Fit::Kept, "lock");
    int top = px(tok::saverClockBaseline + kNpStatus.gap);
    return Rect{0, top, kPortraitW, top + px(kNpStatus.height) + 1}.intersect(kScreen);
}

Rect LockPage::band() const
{
    Scope scope(Fit::Kept, "lock");
    int lp = lyric_role().style().px, tp = role::lockTitle.style().px, ap = role::lockAlbum.style().px;
    fx title = tok::lockArtY + tok::lockTitleDrop, album = title + tok::lockArtistPitch + tok::lockAlbumPitch;
    int top = std::min({px(tok::lockLyricBaseline) - 2 * lp, px(tok::lockArtY), px(title) - tp});
    int bottom = std::max(px(tok::lockArtY) + std_px(tok::lockArt), px(album) + ap);
    return Rect{0, top, kPortraitW, bottom}.intersect(kScreen);
}

Rect LockPage::lyric_rect() const
{
    Scope scope(Fit::Kept, "lock");
    int base = px(tok::lockLyricBaseline), lp = lyric_role().style().px;
    return Rect{0, base - 2 * lp, kPortraitW, base + lp}.intersect(kScreen);
}

int LockPage::lyric_slot(int64_t now) const { return now - lyric_at_ < ms(tok::motion_valueChange) ? cur_ ^ 1 : cur_; }

int LockPage::lyric_a(int64_t now) const
{
    Scope scope(Fit::Kept, "lock");
    return alpha256(fx_mul(lyric_role().alpha, lyric_alpha(now)));
}

bool LockPage::lyric_fading(int64_t now) const
{
    return now - lyric_at_ < 2 * ms(tok::motion_valueChange) && (lyric_on(0) || lyric_on(1));
}

bool LockPage::lyric_paint(Canvas& c, int slot, int ox, int oy, int a)
{
    Scope scope(Fit::Kept, "lock");
    Line& line = line_[slot];
    if (line.s.empty())
        return true;
    lay(line);
    const GlyphRun& run = line.run;
    int right64 = to64(tok::canvasW - tok::edge);
    int x1 = std::min(kPortraitW, px(tok::canvasW - tok::edge) + ((run.ink_right64 + 63) >> 6));
    Rect keep = c.clip();
    c.set_clip(Rect{px(tok::edge) + ox, oy, x1 + ox, kPortraitH + oy}.intersect(keep));
    bool ok = fonts_.draw(c, run, (line.right ? right64 - run.width64 : to64(tok::edge)) + 64 * ox,
                          px(tok::lockLyricBaseline) + oy, kWhite, a);
    c.set_clip(keep);
    return ok && line.laid;
}

Rect LockPage::damage() const
{
    if (full_ || (src_held_ && src_.expired()))
        return kScreen;
    Rect d;
    if (text_dirty_ || art_dirty_ || retry_)
        d = band();
    if (clock_ != clock_drawn_ || retry_)
        d = d.unite(clock_band());
    if (power_ != power_drawn_)
        d = d.unite(power_band());
    return d.empty() ? Rect{} : Rect{0, d.y0, kPortraitW, d.y1};
}

void LockPage::ground(Canvas& c, Rect r)
{
    std::shared_ptr<const BdImage> b = src_.lock();
    const Image* g = b ? b->plain.get() : nullptr;
    if (g)
        c.blit(*g, 0, 0);
    else
        c.fill(r, palette(dark_scheme()).bg);
}

void LockPage::render(Canvas& c, int64_t now, Rect r, bool sheet)
{
    Scope scope(Fit::Kept, "lock");
    r = r.intersect(kScreen);
    if (r.empty())
        return;
    auto inside = [&](Rect b) { return b.empty() || (b.y0 >= r.y0 && b.y1 <= r.y1); };
    Rect keep = c.clip();
    c.set_clip(r);
    ground(c, r);
    bool ok = true;
    TextStyle cs = role::saverClock.style();
    int right64 = to64(tok::canvasW - tok::edge);
    if (!clock_.empty() && !clock_band().intersect(r).empty())
        ok = fonts_.draw(c, cs, clock_.c_str(), right64 - fonts_.width64(cs, clock_.c_str()),
                         px(tok::saverClockBaseline), kWhite, alpha256(role::saverClock.alpha));
    if (!power_band().intersect(r).empty())
        draw_power(c, glyphs_, power_, px(kNpStatus.height), px(tok::canvasW - tok::edge),
                   power_band().y0 + px(kNpStatus.height) / 2, 256, kWhite);
    Rect content = band();
    bool owed = false;
    if (!content.intersect(r).empty()) {
        int side = std_px(tok::lockArt), ax = px(tok::edge), ay = px(tok::lockArtY);
        if (bluetooth_) {
            if (art_ && phone_ && art_->matches(*phone_) && art_->saver.w == side)
                c.blit(art_->saver, ax, ay);
            else
                draw_centered(c, glyphs_.glyph("bluetooth", px(tok::lockBtGlyph)), ax + side / 2, ay + side / 2, kWhite,
                              256);
        } else {
            const Image* img = track_ != 0xFFFFFFFFu ? tiles_.track(track_, side) : nullptr;
            std::shared_ptr<const Image> soft = img ? nullptr : tiles_.stand(track_, side);
            if (img) {
                c.blit(*img, ax, ay);
            } else if (soft) {
                c.blit(*soft, ax, ay);
                owed = true;
            } else if (tile_) {
                c.fill({ax, ay, ax + side, ay + side}, tok::color_tile);
                owed = track_ != 0xFFFFFFFFu;
            }
        }
        const Rect names{px(tok::lockTextX), 0, px(tok::canvasW - tok::edge), kPortraitH};
        c.set_clip(names.intersect(r));
        int x64 = to64(tok::lockTextX), room64 = to64(tok::canvasW - tok::edge) - x64;
        constexpr fx title = tok::lockArtY + tok::lockTitleDrop, artist = title + tok::lockArtistPitch;
        int base[3] = {px(title), px(artist), px(artist + tok::lockAlbumPitch)};
        const TextStyle st[3] = {role::lockTitle.style(), role::lockArtist.style(), role::lockAlbum.style()};
        const std::string* s[3] = {&title_, &artist_, &album_title_};
        const int al[3] = {alpha256(role::lockTitle.alpha), alpha256(role::lockArtist.alpha),
                           alpha256(role::lockAlbum.alpha)};
        for (int i = 0; i < 3; i++)
            fonts_.run_into(runs_[i], st[i], one_line(fonts_, st[i], *s[i], room64), Dir::Auto);
        for (int i = 1; i >= 0; i--) {
            int gap = kPortraitH;
            if (runs_[i].complete && runs_[i + 1].complete)
                ok = fonts_.ink_gap(runs_[i], x64, base[i], runs_[i + 1], x64, base[i + 1], names.x0, names.x1, gap) &&
                     ok;
            for (int k = 0; k <= i; k++)
                base[k] -= std::max(0, fx_round(tok::markClearPx) - gap);
        }
        int top = 0, bottom = 0;
        if (runs_[0].complete && fonts_.ink_rows(runs_[0], x64, names.x0, names.x1, top, bottom)) {
            int foot = px(tok::lockLyricBaseline) + fonts_.descent(lyric_role().style().px),
                low = std::max(0, foot + fx_round(tok::markClearPx) - base[0] - top);
            for (int& b : base)
                b += low;
        }
        for (int i = 0; i < 3; i++)
            ok = fonts_.draw(c, runs_[i], x64, base[i], kWhite, al[i]) && ok;
        if (!sheet) {
            c.set_clip(r);
            ok = lyric_paint(c, lyric_slot(now), 0, 0, lyric_a(now)) && ok;
        }
    }
    c.set_clip(keep);
    if (!sheet)
        return;
    bool content_in = inside(content), clock_in = inside(clock_band());
    if (content_in) {
        text_dirty_ = art_dirty_ = false;
        art_owed_ = owed;
    }
    if (clock_in)
        clock_drawn_ = clock_;
    if (inside(power_band()))
        power_drawn_ = power_;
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
    commit_at_ = now;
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

int LockPage::sheet_alpha(int64_t now) const
{
    int64_t e = now - commit_at_ - ms(tok::motion_lockSliverDelay), d = ms(tok::motion_lockSliver);
    if (drag_ || !commit_ || e <= 0)
        return 256;
    fx a = e >= d ? tok::motion_lockSliverAlpha : fx_lerp(kOne, tok::motion_lockSliverAlpha, (fx)(e * kOne / d));
    return alpha256(a);
}

bool LockPage::moving(int64_t now) const { return drag_ || fx_round(ease_.at(now)) != fx_round(ease_.to); }

}
