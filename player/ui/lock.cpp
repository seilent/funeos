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

bool LockPage::dirty() const
{
    return full_ || text_dirty_ || art_dirty_ || clock_ != look_.clock || power_ != look_.power;
}

int LockPage::take(Rect* out)
{
    if (!owed())
        return 0;
    Scope scope(Fit::Kept, "lock");
    const bool all = full_ || retry_, clock = all || clock_ != look_.clock || power_ != look_.power,
               text = all || text_dirty_, art = text || art_dirty_;
    const bool on[kInks] = {clock, art, text};
    Rect was[kInks];
    std::copy(look_.box, look_.box + kInks, was);
    full_ = text_dirty_ = art_dirty_ = retry_ = false;
    if (clock)
        lay_clock(look_);
    if (art) {
        lay_art(look_);
        art_owed_ = false;
    }
    if (text)
        retry_ = !lay_names(look_);
    int n = 0;
    for (int k = 0; k < kInks; k++)
        if (Rect r = was[k].unite(look_.box[k]); on[k] && !r.empty())
            out[n++] = r;
    return n;
}

int LockPage::inks(Rect* out) const
{
    int n = 0;
    for (Rect b : look_.box) {
        for (int i = 0; i < n && !b.empty();) {
            if (b.intersect(out[i]).empty()) {
                i++;
                continue;
            }
            b = b.unite(out[i]);
            out[i] = out[--n];
            i = 0;
        }
        if (!b.empty())
            out[n++] = b;
    }
    return n;
}

void LockPage::lay_clock(Look& l)
{
    l.clock = clock_;
    l.power = power_;
    l.box[kInkClock] = {};
    if (!l.clock.empty()) {
        TextStyle st = role::saverClock.style();
        l.clock_x64 = to64(tok::canvasW - tok::edge) - fonts_.width64(st, l.clock.c_str());
        Rect ink;
        l.box[kInkClock] = fonts_.line_box(st, l.clock.c_str(), l.clock_x64, px(tok::saverClockBaseline), ink)
                               ? (ink.empty() ? ink : ink.grow(1).intersect(kScreen))
                               : clock_band();
    }
    if (l.power != PowerSign::None) {
        int size = px(kNpStatus.height), right = px(tok::canvasW - tok::edge), half = size / 2 + 2,
            cy = power_band().y0 + size / 2;
        l.box[kInkClock] = l.box[kInkClock].unite(
            Rect{right - size - 2, cy - half, right + half, cy + half}.intersect(kScreen));
    }
}

void LockPage::lay_art(Look& l) const
{
    int side = std_px(tok::lockArt), ax = px(tok::edge), ay = px(tok::lockArtY);
    bool on = bluetooth_ || tile_ || track_ != 0xFFFFFFFFu;
    l.box[kInkArt] = on ? Rect{ax, ay, ax + side, ay + side}.intersect(kScreen) : Rect{};
}

bool LockPage::lay_names(Look& l)
{
    int x64 = to64(tok::lockTextX), room64 = to64(tok::canvasW - tok::edge) - x64;
    const Rect names{px(tok::lockTextX), 0, px(tok::canvasW - tok::edge), kPortraitH};
    constexpr fx title = tok::lockArtY + tok::lockTitleDrop, artist = title + tok::lockArtistPitch;
    const TextStyle st[3] = {role::lockTitle.style(), role::lockArtist.style(), role::lockAlbum.style()};
    const std::string* s[3] = {&title_, &artist_, &album_title_};
    int* base = l.base;
    base[0] = px(title);
    base[1] = px(artist);
    base[2] = px(artist + tok::lockAlbumPitch);
    bool ok = true;
    for (int i = 0; i < 3; i++)
        fonts_.run_into(l.runs[i], st[i], one_line(fonts_, st[i], *s[i], room64), Dir::Auto);
    for (int i = 1; i >= 0; i--) {
        int gap = kPortraitH;
        if (l.runs[i].complete && l.runs[i + 1].complete)
            ok = fonts_.ink_gap(l.runs[i], x64, base[i], l.runs[i + 1], x64, base[i + 1], names.x0, names.x1, gap) &&
                 ok;
        for (int k = 0; k <= i; k++)
            base[k] -= std::max(0, fx_round(tok::markClearPx) - gap);
    }
    int top = 0, bottom = 0;
    if (l.runs[0].complete && fonts_.ink_rows(l.runs[0], x64, names.x0, names.x1, top, bottom)) {
        int foot = px(tok::lockLyricBaseline) + fonts_.descent(lyric_role().style().px),
            low = std::max(0, foot + fx_round(tok::markClearPx) - base[0] - top);
        for (int k = 0; k < 3; k++)
            base[k] += low;
    }
    Rect box;
    for (int i = 0; i < 3; i++) {
        if (s[i]->empty())
            continue;
        Rect ink;
        int p = l.runs[i].st.px;
        if (!l.runs[i].complete || !fonts_.line_box(l.runs[i], x64, base[i], ink))
            box = box.unite(Rect{names.x0, base[i] - 2 * p, names.x1, base[i] + p});
        else if (!ink.empty())
            box = box.unite(ink.grow(1));
    }
    l.box[kInkText] = box.intersect(names).intersect(kScreen);
    return ok;
}

void LockPage::draw_art(Canvas& c, int ox, int oy, int a)
{
    int side = std_px(tok::lockArt), ax = px(tok::edge) + ox, ay = px(tok::lockArtY) + oy;
    if (bluetooth_) {
        if (art_ && phone_ && art_->matches(*phone_) && art_->saver.w == side)
            c.blit(art_->saver, ax, ay, a);
        else
            draw_centered(c, glyphs_.glyph("bluetooth", px(tok::lockBtGlyph)), ax + side / 2, ay + side / 2, kWhite, a);
        return;
    }
    const Image* img = track_ != 0xFFFFFFFFu ? tiles_.track(track_, side) : nullptr;
    std::shared_ptr<const Image> soft = img ? nullptr : tiles_.stand(track_, side);
    if (img) {
        c.blit(*img, ax, ay, a);
    } else if (soft) {
        c.blit(*soft, ax, ay, a);
        art_owed_ = true;
    } else if (tile_) {
        Rect r{ax, ay, ax + side, ay + side};
        if (a >= 256)
            c.fill(r, tok::color_tile);
        else
            c.blend(r, tok::color_tile, a);
        art_owed_ = art_owed_ || track_ != 0xFFFFFFFFu;
    }
}

bool LockPage::draw(Canvas& c, const Look& l, int ox, int oy, int a)
{
    const Rect keep = c.clip();
    auto seen = [&](Part k) {
        const Rect& b = l.box[k];
        return !b.empty() && !Rect{b.x0 + ox, b.y0 + oy, b.x1 + ox, b.y1 + oy}.intersect(keep).empty();
    };
    bool ok = true;
    if (seen(kInkClock)) {
        if (!l.clock.empty())
            ok = fonts_.draw(c, role::saverClock.style(), l.clock.c_str(), l.clock_x64 + 64 * ox,
                             px(tok::saverClockBaseline) + oy, kWhite, alpha256(role::saverClock.alpha) * a / 256);
        draw_power(c, glyphs_, l.power, px(kNpStatus.height), px(tok::canvasW - tok::edge) + ox,
                   power_band().y0 + px(kNpStatus.height) / 2 + oy, a, kWhite);
    }
    if (seen(kInkArt))
        draw_art(c, ox, oy, a);
    if (seen(kInkText)) {
        const int al[3] = {alpha256(role::lockTitle.alpha), alpha256(role::lockArtist.alpha),
                           alpha256(role::lockAlbum.alpha)};
        const Rect names{px(tok::lockTextX) + ox, oy, px(tok::canvasW - tok::edge) + ox, kPortraitH + oy};
        c.set_clip(names.intersect(keep));
        for (int i = 0; i < 3; i++)
            ok = fonts_.draw(c, l.runs[i], to64(tok::lockTextX) + 64 * ox, l.base[i] + oy, kWhite, al[i] * a / 256) &&
                 ok;
        c.set_clip(keep);
    }
    return ok;
}

void LockPage::paint(Canvas& c, int ox, int oy, int a)
{
    Scope scope(Fit::Kept, "lock");
    int cap = fonts_.budget(), press = fonts_.press_budget();
    fonts_.begin_frame(-1);
    if (!draw(c, look_, ox, oy, a))
        retry_ = true;
    fonts_.set_budget(cap, press);
}

void LockPage::render(Canvas& c, int64_t now)
{
    Scope scope(Fit::Kept, "lock");
    if (std::shared_ptr<const Image> g = src_.lock())
        c.blit(*g, 0, 0);
    else
        c.fill(kScreen, palette(dark_scheme()).bg);
    Look l;
    lay_clock(l);
    lay_art(l);
    lay_names(l);
    draw(c, l, 0, 0, 256);
    lyric_paint(c, lyric_slot(now), 0, 0, lyric_a(now));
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
