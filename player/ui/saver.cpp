#include "saver.h"

#include "roles.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms(fx t) { return t >> kFxBits; }

const Role& title_role() { return role::saverTitle; }

const Role& artist_role() { return role::saverArtist; }

const Role& album_role() { return role::saverAlbum; }

const Role& lyric_role() { return role::npNext; }

}

void Saver::show(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (shown_)
        return;
    shown_ = true;
    shown_at_ = now;
    lyric_at_ = -1000000;
    fade_.run(now, fade_.at(now), kOne, ms(tok::motion_saver), Curve::Decel);
    invalidate();
}

void Saver::hide(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (!shown_)
        return;
    shown_ = false;
    fade_.run(now, fade_.at(now), 0, ms(tok::motion_saver), Curve::Decel);
}

void Saver::land()
{
    Scope scope(Fit::Kept, "saver");
    shown_ = false;
    fade_.set(0);
}

void Saver::set_track(uint32_t track, const std::string& title, const std::string& artist, const std::string& album_title,
                      bool bluetooth)
{
    Scope scope(Fit::Kept, "saver");
    if (track == track_ && title == title_ && artist == artist_ && album_title == album_title_ && bluetooth == bluetooth_)
        return;
    bluetooth_ = bluetooth;
    track_ = track;
    title_ = title;
    artist_ = artist;
    album_title_ = album_title;
    text_dirty_ = true;
}

void Saver::set_clock(const std::string& c)
{
    Scope scope(Fit::Kept, "saver");
    if (c == clock_)
        return;
    clock_ = c;
    text_dirty_ = true;
}

void Saver::set_lyric(const std::string& line, Dir level, bool right, int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (line == lyric_.s && (line.empty() || (level == lyric_.level && right == lyric_.right)))
        return;
    lyric_old_ = std::move(lyric_);
    lyric_ = Line{line, level, right};
    lyric_at_ = now;
    if (lyric_on_)
        text_dirty_ = true;
}

void Saver::lay(Line& l)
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

fx Saver::lyric_alpha(int64_t now) const
{
    int d = ms(tok::motion_valueChange);
    int64_t e = now - lyric_at_;
    if (e < d)
        return fx_lerp(kOne, tok::motion_valueDip, (fx)(e * kOne / d));
    if (e < 2 * d)
        return fx_lerp(tok::motion_valueDip, kOne, (fx)((e - d) * kOne / d));
    return kOne;
}

fx Saver::drift(int64_t now) const
{
    if (!drift_on_)
        return 0;
    int half = ms(tok::motion_saverDrift);
    int64_t t = (now - shown_at_) % (2 * (int64_t)half);
    if (t < 0)
        t += 2 * (int64_t)half;
    if (t >= half)
        t = 2 * (int64_t)half - t;
    return fx_lerp(tok::motion_saverDriftFrom, tok::motion_saverDriftTo, (fx)(t * kOne / half));
}

int64_t Saver::dim_start() const
{
    return shown_at_ + ms(tok::motion_saver) + ms(tok::motion_dimDelay);
}

fx Saver::dim(int64_t now) const
{
    int d = ms(tok::motion_dim);
    int64_t e = now - dim_start();
    if (e <= 0)
        return 0;
    if (e >= d)
        return tok::motion_dimAlpha;
    return fx_mul(tok::motion_dimAlpha, curve(Curve::Decel, (fx)(e * kOne / d)));
}

bool Saver::stale(int64_t now) const
{
    Scope scope(Fit::Kept, "saver");
    int64_t start = dim_start();
    return text_dirty_ || retry_ || (lyric_on_ && now - lyric_at_ < 2 * ms(tok::motion_valueChange)) ||
           (now >= start && now < start + ms(tok::motion_dim)) || px(drift(now)) != drawn_drift_ ||
           alpha256(dim(now)) != drawn_dim_ || (lyric_on_ && alpha256(lyric_alpha(now)) != drawn_lyric_);
}

int64_t Saver::wake_at(int64_t now) const
{
    Scope scope(Fit::Kept, "saver");
    int span = px(tok::motion_saverDriftFrom) - px(tok::motion_saverDriftTo);
    int64_t step = span > 0 ? ms(tok::motion_saverDrift) / (2 * span) : 1000;
    int64_t w = now + (step > 0 ? step : 1);
    int64_t start = dim_start();
    if (now < start)
        return drift_on_ && w < start ? w : start;
    if (drift_on_ || now < start + ms(tok::motion_dim))
        return w;
    return -1;
}

void Saver::warm(const std::string& title, const std::string& artist, const std::string& album,
                 std::vector<WarmText>& out)
{
    Scope scope(Fit::Kept, "saver");
    warm_add(out, title_role().style(), title);
    warm_add(out, artist_role().style(), artist);
    warm_add(out, album_role().style(), album);
}

void Saver::warm_lyric(const std::string& line, Dir level, std::vector<WarmText>& out)
{
    Scope scope(Fit::Kept, "saver");
    warm_add(out, lyric_role().style(), line, level);
}

void Saver::render(Canvas& c, int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    retry_ = false;
    c.set_clip(kScreen);
    c.fill(kScreen, tok::color_bg);
    TextStyle cs = role::saverClock.style();
    int right64 = to64(tok::canvasW - tok::edge);
    if (!clock_.empty() &&
        !fonts_.draw(c, cs, clock_.c_str(), right64 - fonts_.width64(cs, clock_.c_str()), px(tok::saverClockBaseline),
                     kWhite, alpha256(role::saverClock.alpha)))
        retry_ = true;
    int d = px(drift(now));
    int side = std_px(tok::saverArt), ax = px(tok::edge), ay = px(tok::saverArtY) + d;
    const Image* img = track_ != 0xFFFFFFFFu && !bluetooth_ ? tiles_.track(track_, side) : nullptr;
    if (bluetooth_ && art_ && phone_ && art_->matches(*phone_) && art_->saver.w == side)
        c.blit(art_->saver, ax, ay);
    else if (bluetooth_)
        draw_centered(c, glyphs_.glyph("bluetooth", (int)((int64_t)side * tok::npBtGlyph / tok::npArt)), ax + side / 2,
                      ay + side / 2, kWhite, 256);
    else if (img && img->w == side)
        c.blit(*img, ax, ay);
    else
        c.fill({ax, ay, ax + side, ay + side}, tok::color_tile);
    Rect clip{px(tok::saverTextX), 0, px(tok::canvasW - tok::edge), kPortraitH};
    Rect keep = c.clip();
    c.set_clip(clip);
    int x64 = to64(tok::saverTextX);
    fx title = tok::saverArtY + tok::saverTitleDrop;
    fx artist = title + tok::saverArtistPitch, album = artist + tok::saverAlbumPitch;
    bool ok = fonts_.draw(c, title_role().style(), title_.c_str(), x64, px(title) + d, kWhite,
                          alpha256(title_role().alpha));
    ok = fonts_.draw(c, artist_role().style(), artist_.c_str(), x64, px(artist) + d, kWhite,
                     alpha256(artist_role().alpha)) && ok;
    ok = fonts_.draw(c, album_role().style(), album_title_.c_str(), x64, px(album) + d, kWhite,
                     alpha256(album_role().alpha)) && ok;
    Line& line = now - lyric_at_ < ms(tok::motion_valueChange) ? lyric_old_ : lyric_;
    if (lyric_on_ && !line.s.empty()) {
        lay(line);
        const GlyphRun& r = line.run;
        int x1 = std::min(kPortraitW, px(tok::canvasW - tok::edge) + ((r.ink_right64 + 63) >> 6));
        c.set_clip({px(tok::edge), 0, x1, kPortraitH});
        ok = fonts_.draw(c, r, line.right ? right64 - r.width64 : to64(tok::edge), px(tok::saverLyricBaseline) + d, kWhite,
                         alpha256(fx_mul(lyric_role().alpha, lyric_alpha(now)))) && line.laid && ok;
    }
    c.set_clip(keep);
    if (!ok)
        retry_ = true;
    int da = alpha256(dim(now));
    if (da > 0)
        c.blend(kScreen, tok::color_black, da);
    drawn_drift_ = d;
    drawn_dim_ = da;
    drawn_lyric_ = alpha256(lyric_alpha(now));
    text_dirty_ = false;
}

}
