#include "saver.h"

#include <algorithm>

#include "nowplaying.h"
#include "roles.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms(fx t) { return t >> kFxBits; }

const Role& layer_role(Saver::Layer l)
{
    return l == Saver::Word    ? role::saverWord
           : l == Saver::Title ? role::saverTitle
           : l == Saver::Label ? role::saverLabel
                               : role::saverFourth;
}

fx layer_speed(Saver::Layer l)
{
    return l == Saver::Word    ? tok::motion_saverWordSpeed
           : l == Saver::Title ? tok::motion_saverTitleSpeed
           : l == Saver::Label ? tok::motion_saverLabelSpeed
                               : tok::motion_saverFourthSpeed;
}

int layer_delay(Saver::Layer l)
{
    return ms(l == Saver::Word    ? tok::motion_saverWordDelay
              : l == Saver::Title ? tok::motion_saverTitleDelay
              : l == Saver::Label ? tok::motion_saverLabelDelay
                                  : tok::motion_saverFourthDelay);
}

bool leftward(Saver::Layer l) { return l == Saver::Word || l == Saver::Fourth; }

const Role& lyric_role() { return role::npNext; }

}

void Saver::show(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (shown_)
        return;
    shown_ = true;
    for (int64_t& at : pan_at_)
        at = now;
    lyric_at_ = -1000000;
    fade_.run(now, fade_.at(now), kOne, ms(tok::motion_saver), Curve::Decel);
    old_.reset();
    fade_at_ = -1;
    ground_ = shaded(src_.lock(), std::move(ground_));
    full_ = true;
    mark_++;
    for (int l = 0; l < kLayers; l++)
        want((Layer)l, pen((Layer)l, now));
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
    release();
}

void Saver::release()
{
    if (!ground_ && !old_ && window_.empty())
        return;
    ground_.reset();
    old_.reset();
    fade_at_ = -1;
    for (const Held& h : window_)
        if (!h.ready)
            fonts_.drop_direct(h.face, h.px, (int)h.gid);
    std::vector<Held>().swap(window_);
    for (Text& t : text_)
        t.drawn = kNoPen;
    full_ = true;
}

void Saver::set_track(const std::string& title, const std::string& artist, bool bluetooth, int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (title == text_[Title].s && artist == text_[Word].s && bluetooth == bluetooth_)
        return;
    bluetooth_ = bluetooth;
    for (int l = 0; l < kLayers; l++) {
        const std::string& s = l == Word || l == Label ? artist : title;
        if (s == text_[l].s)
            continue;
        lay((Layer)l, s);
        pan_at_[l] = now;
    }
    full_ = true;
}

void Saver::lay(Layer l, const std::string& s)
{
    Text& t = text_[l];
    t = Text{};
    t.s = s;
    t.st = layer_role(l).style();
    if (s.empty())
        return;
    GlyphRun run = fonts_.run(t.st, s, Dir::Auto);
    bool any = false;
    for (const GlyphRun::G& rg : run.g) {
        G g{rg.face, rg.gid, (rg.x64 + rg.dx64 + 32) >> 6, rg.dy64 >> 6, {}};
        if (!fonts_.glyph_box(g.face, t.st.px, (int)g.gid, g.box))
            g.box = {};
        if (!g.box.empty()) {
            int x0 = g.ox + g.box.x0, x1 = g.ox + g.box.x1, y0 = g.oy + g.box.y0, y1 = g.oy + g.box.y1;
            t.ink0 = any ? std::min(t.ink0, x0) : x0;
            t.ink1 = any ? std::max(t.ink1, x1) : x1;
            t.top = any ? std::min(t.top, y0) : y0;
            t.bottom = any ? std::max(t.bottom, y1) : y1;
            any = true;
        }
        t.g.push_back(g);
    }
    if (!any)
        t.g.clear();
}

void Saver::set_ground(const std::shared_ptr<const Backdrop>& b, int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (src_set_ && !src_.owner_before(b) && !b.owner_before(src_))
        return;
    src_ = b;
    src_set_ = true;
    if (!shown_ || (!b && !ground_ && !old_))
        return;
    if constexpr (board::kSaverGroundCut) {
        ground_ = shaded(b, std::move(ground_));
        full_ = true;
        return;
    }
    if (fade_at_ >= 0) {
        int a = alpha256((fx)std::min<int64_t>((now - fade_at_) * kOne / ms(tok::motion_backdropFade), kOne));
        if (!old_ && ground_) {
            old_ = screen_frame();
            Canvas(Surface{old_->mem.data()}).fill(kScreen, tok::color_bg);
        }
        if (old_) {
            Canvas oc(Surface{old_->mem.data()});
            if (ground_)
                oc.blit(*ground_, 0, 0, a);
            else
                oc.blend(kScreen, tok::color_bg, a);
        }
    } else {
        old_ = std::move(ground_);
    }
    ground_ = shaded(b, std::move(ground_));
    fade_at_ = now;
}

std::unique_ptr<Image> Saver::shaded(const std::shared_ptr<const Backdrop>& b, std::unique_ptr<Image> reuse)
{
    if (!b)
        return nullptr;
    std::unique_ptr<Image> img = reuse ? std::move(reuse) : screen_frame();
    Canvas gc(Surface{img->mem.data()});
    gc.fill(kScreen, tok::color_bg);
    NowPlaying::shade(gc, *b);
    builds_++;
    return img;
}

void Saver::set_clock(const std::string& c)
{
    Scope scope(Fit::Kept, "saver");
    clock_ = c;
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
        lyric_dirty_ = true;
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

int Saver::baseline(Layer l) const
{
    return px(l == Word    ? tok::saverWordBaseline
              : l == Title ? tok::saverTitleBaseline
              : l == Label ? tok::saverLabelBaseline
                           : tok::saverFourthBaseline);
}

int64_t Saver::travel(Layer l, int64_t e) const
{
    if (e <= 0)
        return 0;
    int64_t d = e * to_px(layer_speed(l)) / 1000;
    if (l == Word) {
        fx u = (fx)std::min<int64_t>(e * kOne / ms(tok::motion_saverWordEntry), kOne);
        d += (int64_t)to_px(tok::motion_saverWordEntryShift) * curve(Curve::PowOut17, u) >> kFxBits;
    }
    return d;
}

int Saver::pen(Layer l, int64_t now) const
{
    Scope scope(Fit::Kept, "saver");
    const Text& t = text_[l];
    if (!drift_on_)
        return px(tok::edge);
    int span = kPortraitW + t.ink1 - t.ink0;
    int d = (int)((travel(l, now - pan_at_[l] - layer_delay(l)) >> kFxBits) % span);
    return leftward(l) ? kPortraitW - t.ink0 - d : d - t.ink1;
}

int64_t Saver::step_at(Layer l, int64_t now) const
{
    int64_t base = pan_at_[l] + layer_delay(l), v = to_px(layer_speed(l));
    if (v <= 0)
        return -1;
    int64_t e = std::max<int64_t>(now - base, 0), p = travel(l, e) >> kFxBits;
    int64_t entry = l == Word ? ms(tok::motion_saverWordEntry) : 0;
    if (e < entry && travel(l, entry) >> kFxBits > p) {
        int64_t lo = e, hi = entry;
        while (hi - lo > 1) {
            int64_t mid = (lo + hi) / 2;
            (travel(l, mid) >> kFxBits > p ? hi : lo) = mid;
        }
        return base + hi;
    }
    int64_t shift = l == Word ? travel(l, entry) - entry * v / 1000 : 0;
    int64_t k = ((p + 1) << kFxBits) - shift;
    return base + std::max(e + 1, (1000 * k + v - 1) / v);
}

int Saver::alpha(Layer l, int64_t now) const
{
    fx a = layer_role(l).alpha;
    int64_t e = now - pan_at_[l] - layer_delay(l), in = ms(tok::motion_saverWordFadeIn);
    if (l == Word && drift_on_ && e < in)
        a = fx_mul(a, (fx)(std::max<int64_t>(e, 0) * kOne / in));
    return alpha256(a);
}

Rect Saver::band(Layer l) const
{
    Scope scope(Fit::Kept, "saver");
    const Text& t = text_[l];
    if (t.g.empty())
        return {};
    int base = baseline(l);
    return Rect{0, base + t.top, kPortraitW, base + t.bottom}.intersect(kScreen);
}

Rect Saver::lyric_band() const
{
    int base = px(tok::saverLyricBaseline), p = lyric_role().style().px;
    return Rect{0, base - 2 * p, kPortraitW, base + p}.intersect(kScreen);
}

Rect Saver::clock_band() const
{
    int base = px(tok::saverClockBaseline), p = role::saverClock.style().px;
    return Rect{0, base - 2 * p, kPortraitW, base + p / 2}.intersect(kScreen);
}

bool Saver::stale(int64_t now, bool pan) const
{
    Scope scope(Fit::Kept, "saver");
    if (full_ || retry_ || fade_at_ >= 0 || lyric_dirty_ || clock_ != clock_drawn_ ||
        (lyric_on_ && alpha256(lyric_alpha(now)) != drawn_lyric_))
        return true;
    if (!pan)
        return false;
    for (int l = 0; l < kLayers; l++)
        if (!text_[l].g.empty() && pen((Layer)l, now) != text_[l].drawn)
            return true;
    return false;
}

Rect Saver::damage(int64_t now) const
{
    Scope scope(Fit::Kept, "saver");
    if (full_ || fade_at_ >= 0)
        return kScreen;
    Rect d;
    for (int l = 0; l < kLayers; l++)
        if (!text_[l].g.empty() && pen((Layer)l, now) != text_[l].drawn)
            d = d.unite(band((Layer)l));
    if (lyric_dirty_ || (lyric_on_ && alpha256(lyric_alpha(now)) != drawn_lyric_) || retry_)
        d = d.unite(lyric_band());
    if (clock_ != clock_drawn_ || retry_)
        d = d.unite(clock_band());
    return d.empty() ? Rect{} : Rect{0, d.y0, kPortraitW, d.y1};
}

int64_t Saver::wake_at(int64_t now) const
{
    Scope scope(Fit::Kept, "saver");
    int64_t w = -1;
    auto take = [&](int64_t t) {
        if (t >= 0 && (w < 0 || t < w))
            w = t;
    };
    for (int l = 0; drift_on_ && l < kLayers; l++)
        if (!text_[l].g.empty())
            take(step_at((Layer)l, now));
    return w;
}

const GlyphRaster* Saver::hold(const Text& t, const G& g, bool sync)
{
    auto it = std::find_if(window_.begin(), window_.end(),
                           [&](const Held& h) { return h.face == g.face && h.gid == g.gid && h.px == t.st.px; });
    if (it == window_.end()) {
        window_.push_back({g.face, g.gid, t.st.px, {}, false, mark_});
        it = window_.end() - 1;
    }
    it->mark = mark_;
    if (!it->ready && fonts_.take_direct(g.face, t.st.px, (int)g.gid, it->r))
        it->ready = true;
    if (!it->ready && sync) {
        fonts_.drop_direct(g.face, t.st.px, (int)g.gid);
        it->r = fonts_.direct(g.face, t.st.px, (int)g.gid);
        it->ready = true;
        sync_rasters_++;
    } else if (!it->ready) {
        fonts_.ask_direct(g.face, t.st.px, (int)g.gid);
    }
    return it->ready ? &it->r : nullptr;
}

void Saver::want(Layer l, int pen_x)
{
    const Text& t = text_[l];
    const int w = kPortraitW;
    const G* ahead = nullptr;
    int best = 0;
    auto look = [&](int p) {
        for (const G& g : t.g) {
            if (g.box.empty())
                continue;
            int x0 = p + g.ox + g.box.x0, x1 = p + g.ox + g.box.x1;
            if (p == pen_x && x1 > 0 && x0 < w) {
                hold(t, g, false);
                continue;
            }
            bool next = leftward(l) ? x0 >= w && (!ahead || x0 < best) : x1 <= 0 && (!ahead || x1 > best);
            if (drift_on_ && next) {
                ahead = &g;
                best = leftward(l) ? x0 : x1;
            }
        }
    };
    look(pen_x);
    if (!ahead && drift_on_)
        look(leftward(l) ? w - t.ink0 : -t.ink1);
    if (ahead)
        hold(t, *ahead, false);
}

void Saver::prune()
{
    window_.erase(std::remove_if(window_.begin(), window_.end(),
                                 [&](const Held& h) {
                                     if (h.mark == mark_)
                                         return false;
                                     if (!h.ready)
                                         fonts_.drop_direct(h.face, h.px, (int)h.gid);
                                     return true;
                                 }),
                  window_.end());
}

size_t Saver::window_bytes() const
{
    size_t n = 0;
    for (const Held& h : window_)
        n += h.r.cov.size();
    return n;
}

void Saver::draw_ground(Canvas& c, Rect r, int64_t now)
{
    auto paint = [&](const std::unique_ptr<Image>& img) {
        if (img)
            c.blit(*img, 0, 0);
        else
            c.fill(r, tok::color_bg);
    };
    if (fade_at_ < 0) {
        paint(ground_);
        return;
    }
    int a = alpha256((fx)std::min<int64_t>((now - fade_at_) * kOne / ms(tok::motion_backdropFade), kOne));
    paint(old_);
    if (ground_)
        c.blit(*ground_, 0, 0, a);
    else
        c.blend(r, tok::color_bg, a);
}

bool Saver::draw_layer(Canvas& c, Layer l, int pen_x, Rect r, int64_t now)
{
    const Text& t = text_[l];
    int base = baseline(l), a = alpha(l, now);
    auto in_r = [&](const G& g) {
        return !g.box.empty() && pen_x + g.ox + g.box.x1 > r.x0 && pen_x + g.ox + g.box.x0 < r.x1 &&
               base + g.oy + g.box.y1 > r.y0 && base + g.oy + g.box.y0 < r.y1;
    };
    bool sync = drift_on_ || !fonts_.worker();
    if (!sync)
        for (const G& g : t.g)
            if (in_r(g) && !hold(t, g, false))
                return false;
    for (const G& g : t.g) {
        if (!in_r(g))
            continue;
        const GlyphRaster* gr = hold(t, g, true);
        if (gr && gr->w > 0)
            c.coverage(gr->cov.data(), gr->w, gr->h, pen_x + g.ox + gr->xoff, base + g.oy + gr->yoff, kWhite, a);
    }
    return true;
}

void Saver::warm_lyric(const std::string& line, Dir level, std::vector<WarmText>& out)
{
    Scope scope(Fit::Kept, "saver");
    warm_add(out, lyric_role().style(), line, level);
}

void Saver::render(Canvas& c, int64_t now, Rect r)
{
    Scope scope(Fit::Kept, "saver");
    r = r.intersect(kScreen);
    if (r.empty())
        return;
    if (fade_at_ >= 0 && now - fade_at_ >= ms(tok::motion_backdropFade)) {
        old_.reset();
        fade_at_ = -1;
    }
    auto inside = [&](Rect b) { return b.empty() || (b.y0 >= r.y0 && b.y1 <= r.y1); };
    Rect keep = c.clip();
    c.set_clip(r);
    draw_ground(c, r, now);
    mark_++;
    for (int l = 0; l < kLayers; l++) {
        Layer ly = (Layer)l;
        int p = pen(ly, now);
        want(ly, p);
        Rect b = band(ly);
        bool drawn = b.intersect(r).empty() || draw_layer(c, ly, p, r, now);
        if (inside(b))
            text_[l].drawn = drawn ? p : kNoPen;
    }
    prune();
    bool lyric_in = inside(lyric_band()), clock_in = inside(clock_band());
    if (lyric_in && clock_in)
        retry_ = false;
    bool ok = true;
    Line& line = now - lyric_at_ < ms(tok::motion_valueChange) ? lyric_old_ : lyric_;
    if (lyric_on_ && !line.s.empty() && !lyric_band().intersect(r).empty()) {
        lay(line);
        const GlyphRun& run = line.run;
        int right64 = to64(tok::canvasW - tok::edge);
        int x1 = std::min(kPortraitW, px(tok::canvasW - tok::edge) + ((run.ink_right64 + 63) >> 6));
        c.set_clip(Rect{px(tok::edge), 0, x1, kPortraitH}.intersect(r));
        ok = fonts_.draw(c, run, line.right ? right64 - run.width64 : to64(tok::edge), px(tok::saverLyricBaseline), kWhite,
                         alpha256(fx_mul(lyric_role().alpha, lyric_alpha(now)))) &&
             line.laid;
        c.set_clip(r);
    }
    if (lyric_in) {
        drawn_lyric_ = alpha256(lyric_alpha(now));
        lyric_dirty_ = false;
    }
    if (!clock_.empty() && !clock_band().intersect(r).empty()) {
        TextStyle cs = role::saverClock.style();
        int right64 = to64(tok::canvasW - tok::edge);
        ok = fonts_.draw(c, cs, clock_.c_str(), right64 - fonts_.width64(cs, clock_.c_str()),
                         px(tok::saverClockBaseline), kWhite, alpha256(role::saverClock.alpha)) &&
             ok;
    }
    if (clock_in)
        clock_drawn_ = clock_;
    if (!ok)
        retry_ = true;
    c.set_clip(keep);
    if (r.y0 == 0 && r.y1 == kPortraitH)
        full_ = false;
}

}
