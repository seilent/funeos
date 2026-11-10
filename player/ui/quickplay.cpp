#include "quickplay.h"

#include <algorithm>
#include <cstdlib>
#include <type_traits>
#include <unordered_map>

#include "../gfx/compose.h"
#include "qppan.h"
#include "roles.h"
#include "rows.h"
#include "size.h"
#include "tilt.h"

namespace fd {

namespace {

constexpr int ms(fx t) { return t >> kFxBits; }
int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr size_t kTiles = (size_t)(tok::quickplay_tiles >> kFxBits);
constexpr const char* kHint = "press and hold a media item to pin it to quickplay.";
constexpr const char* kPlaying = "Playing";
const char* kHeaders[3] = {"Pins", "History", "New"};

int px64(pos64 u) { return (int)((((u * ppu()) >> kFxBits) + kHalf) >> kFxBits); }

fx hint_base() { return size_large() ? tok::qpHintBaseLarge : tok::qpHintBase; }

fx hint_step() { return size_large() ? tok::qpHintStepLarge : tok::qpHintStep; }

constexpr HomeLay kHome = home_lay();
static_assert(kQpTile == kHome.qp_tile, "the Quickplay thumbnail is the drawn tile");
constexpr fx kPlayingArt = 2 * kHome.qp_tile + tok::qpGutter;
constexpr fx kPlayingSpan = tok::qpPlayTop + kPlayingArt + tok::qpPlayGap;

int playing_thumb(int side)
{
    int best = kThumbSizes[0];
    for (int s : kThumbSizes)
        if (std::abs(s - side) < std::abs(best - side))
            best = s;
    return best;
}

}

void Quickplay::build(std::shared_ptr<const Snapshot> s, const Marks* m, const std::vector<uint32_t>& newest,
                      const SvcRecent& svc, const QpNow& now)
{
    Scope scope(Fit::Kept, "qp");
    auto key = [this](const QpTile& t) { return t.svc ? t.svc : snap_ ? mark_key(*snap_, t.kind, t.index) : 0; };
    const QpTile* was = m && m->rev() == rev_ && s == snap_ && svc.rev != svc_rev_ ? focused() : nullptr;
    QpTile keep = was ? *was : QpTile();
    uint64_t keep_key = was ? key(keep) : 0;
    int from = focus_;
    bool had = playing_;
    int prev = count();
    pos64 off = scroll_.pos_in();
    snap_ = std::move(s);
    rev_ = m ? m->rev() : 0;
    svc_rev_ = svc.rev;
    playing_ = now.on;
    now_key_ = now.on ? now.key : 0;
    tiles_v_.clear();
    std::fill(counts_, counts_ + 3, 0);
    unresolved_.clear();
    if (playing_) {
        QpTile t;
        t.section = kPlayingSection;
        t.title = now.title;
        t.service = now.service;
        t.art = now.art;
        if (snap_ && now.track < snap_->tracks()) {
            t.index = now.track;
            t.album = snap_->track(now.track).album;
            if (t.album >= snap_->albums())
                t.album = kNone;
        }
        tiles_v_.push_back(t);
    }
    if (had != playing_ && prev > 0)
        focus_ += playing_ ? 1 : -1;
    if (snap_ && m) {
        std::unordered_map<uint64_t, uint32_t> songs, albums, artists;
        for (const Pin& p : m->pins())
            (p.kind == Kind::Song ? songs : p.kind == Kind::Album ? albums : artists).emplace(p.key, kNone);
        for (uint64_t id : m->history())
            songs.emplace(id, kNone);
        for (uint32_t i = 0; i < snap_->tracks(); i++) {
            auto it = songs.find(snap_->track(i).id);
            if (it != songs.end())
                it->second = i;
        }
        for (uint32_t i = 0; !albums.empty() && i < snap_->albums(); i++) {
            auto it = albums.find(album_key(*snap_, i));
            if (it != albums.end())
                it->second = i;
        }
        for (uint32_t i = 0; !artists.empty() && i < snap_->artists(); i++) {
            auto it = artists.find(artist_key(*snap_, i));
            if (it != artists.end())
                it->second = i;
        }
        auto add = [&](Kind k, uint32_t index, int section) {
            QpTile t;
            t.kind = k;
            t.index = index;
            t.section = section;
            if (k == Kind::Song) {
                t.album = snap_->track(index).album;
                t.title = snap_->str(snap_->track(index).title);
            } else if (k == Kind::Album) {
                t.album = index;
                t.title = snap_->str(snap_->album(index).title);
            } else {
                const LibArtist& a = snap_->artist(index);
                t.album = a.count ? snap_->track(snap_->artist_track(a.first)).album : kNone;
                t.title = snap_->str(a.name);
            }
            if (t.album >= snap_->albums())
                t.album = kNone;
            tiles_v_.push_back(t);
            counts_[section]++;
        };
        for (const Pin& p : m->pins()) {
            uint32_t i = (p.kind == Kind::Song ? songs : p.kind == Kind::Album ? albums : artists)[p.key];
            if (i != kNone)
                add(p.kind, i, 0);
            else
                unresolved_.push_back(p);
        }
        size_t at = 0;
        for (uint64_t id : m->history()) {
            if ((size_t)counts_[1] >= kTiles)
                break;
            bool near = at++ < kSvcHistoryIds;
            uint32_t i = songs[id];
            if (i != kNone) {
                add(Kind::Song, i, 1);
                continue;
            }
            const TrackView* v = near && svc.view ? svc.view(id) : nullptr;
            if (!v)
                continue;
            QpTile t;
            t.section = 1;
            t.title = v->title;
            t.svc = id;
            t.service = v->service;
            t.art = v->art;
            tiles_v_.push_back(t);
            counts_[1]++;
        }
        for (uint32_t a : newest) {
            if ((size_t)counts_[2] >= kTiles)
                break;
            if (a < snap_->albums())
                add(Kind::Album, a, 2);
        }
    }
    for (int i = 0; keep_key && i < count(); i++)
        if (tiles_v_[i].section == keep.section && tiles_v_[i].kind == keep.kind && key(tiles_v_[i]) == keep_key) {
            focus_ = i;
            break;
        }
    focus_ = std::clamp(focus_, 0, std::max(0, count() - 1));
    refocus_ = refocus_ || (keep_key && focus_ != from);
    down_ = drag_ = tilt_ = tilt_touch_ = false;
    tilt_back_ = -1;
    down_tile_ = -1;
    press_.reset();
    wrap_hint();
    layout();
    if (had != playing_ && off > 0)
        scroll_.set(std::max<pos64>(0, off + (playing_ ? kPlayingSpan : -kPlayingSpan)));
}

void Quickplay::wrap_hint()
{
    hint_.clear();
    TextStyle st = kept_text(role::qpHint).style();
    int limit = to64(tok::qpHintW);
    std::string line, word;
    std::string text = status_.empty() ? kHint : status_;
    for (size_t i = 0; i <= text.size(); i++) {
        if (i < text.size() && text[i] != ' ') {
            word += text[i];
            continue;
        }
        std::string next = line.empty() ? word : line + " " + word;
        if (!line.empty() && fonts_.width64(st, next.c_str()) > limit) {
            hint_.push_back(line);
            line = word;
        } else {
            line = next;
        }
        word.clear();
    }
    if (!line.empty())
        hint_.push_back(line);
}

void Quickplay::set_status(const std::string& s)
{
    Scope scope(Fit::Kept, "qp");
    if (s == status_)
        return;
    status_ = s;
    wrap_hint();
    layout();
}

fx Quickplay::section_height(int s) const
{
    if (s == 0 && counts_[0] == 0)
        return hint_base() + hint_step() * std::max(0, (int)hint_.size() - 1);
    int rows = (counts_[s] + 1) / 2;
    return tok::qpTileTop + (rows ? rows * kHome.qp_tile + (rows - 1) * tok::qpGutter : 0);
}

fx Quickplay::section_gap(int s) const { return s == 0 && counts_[0] == 0 ? tok::qpHintGap : tok::qpSectionGap; }

fx Quickplay::section_top(int s) const
{
    fx top = tok::qpBaseline;
    if (s == kPlayingSection)
        return top;
    if (playing_)
        top += kPlayingSpan;
    for (int k = 0; k < s; k++)
        top += section_height(k) + section_gap(k);
    return top;
}

int Quickplay::first_section() const { return playing_ ? kPlayingSection : counts_[0] ? 0 : 1; }

int Quickplay::local(int i) const
{
    int s = tiles_v_[i].section;
    if (s == kPlayingSection)
        return 0;
    int first = playing_ ? 1 : 0;
    for (int k = 0; k < s; k++)
        first += counts_[k];
    return i - first;
}

fx Quickplay::tile_top(int i) const
{
    Scope scope(Fit::Kept, "qp");
    if (tiles_v_[i].section == kPlayingSection)
        return section_top(kPlayingSection) + tok::qpPlayTop;
    return section_top(tiles_v_[i].section) + tok::qpTileTop + (local(i) / 2) * (kHome.qp_tile + tok::qpGutter);
}

fx Quickplay::tile_x(int i) const { return kHome.qp_edge + (local(i) % 2) * (kHome.qp_tile + tok::qpGutter); }

fx Quickplay::tile_side(int i) const { return tiles_v_[i].section == kPlayingSection ? kPlayingArt : kHome.qp_tile; }

pos64 Quickplay::content_limit() const
{
    fx content = section_top(2) + section_height(2) + tok::qpEndPad;
    return (pos64)content - tok::canvasH;
}

void Quickplay::layout()
{
    scroll_.set_limit(content_limit());
    scroll_.set(scroll_.pos());
}

Rect Quickplay::tile_rect(int i, pos64 off) const
{
    Scope scope(Fit::Kept, "qp");
    int x = px(tile_x(i)), y = px64((pos64)tile_top(i) - off), side = std_px(tile_side(i));
    return {x, y, x + side, y + side};
}

Rect Quickplay::panel() const { return {0, 0, std_px(kHome.qp_w), kPortraitH}; }

void Quickplay::render_at(Canvas& c, int64_t now, bool active, bool hide_focus, pos64 off, bool presses)
{
    Scope scope(Fit::Kept, "qp");
    if (tilt_ && tilt_back_ >= 0 && now >= tilt_back_ + ms(tok::qpTiltReturn)) {
        tilt_ = false;
        tilt_back_ = -1;
    }
    Rect keep = c.clip();
    c.set_clip(Rect{0, 0, kPortraitW, kPortraitH}.intersect(keep));
    TextStyle hs = role::quickplayHeader.style();
    int ha = alpha256(role::quickplayHeader.alpha);
    if (playing_)
        fonts_.draw(c, hs, kPlaying, to64(kHome.qp_text_x), px64((pos64)section_top(kPlayingSection) - off), kWhite,
                    ha);
    for (int s = 0; s < 3; s++)
        fonts_.draw(c, hs, kHeaders[s], to64(kHome.qp_text_x), px64((pos64)section_top(s) - off), kWhite, ha);
    if (counts_[0] == 0 && !waiting_) {
        TextStyle ts = kept_text(role::qpHint).style();
        for (size_t i = 0; i < hint_.size(); i++)
            fonts_.draw(c, ts, hint_[i].c_str(), to64(kHome.qp_text_x),
                        px64((pos64)section_top(0) + hint_base() + (fx)i * hint_step() - off), kWhite,
                        alpha256(role::qpHint.alpha));
    }
    int b = px(tok::focus_border);
    bool tilted = tilt_shown_, ok = true;
    art_near_ = false;
    if (presses)
        tilt_shown_ = tilt_near_ = false;
    for (int i = 0; !waiting_ && i < count(); i++) {
        int side = std_px(tile_side(i)), x = px(tile_x(i)), y = px64((pos64)tile_top(i) - off);
        if (y >= kPortraitH || y + side + b <= 0)
            continue;
        const QpTile& t = tiles_v_[i];
        Rect r{x, y, x + side, y + side};
        int border = active && !hide_focus && i == focus_ ? b : 0;
        CoverTile cover = CoverTile::Wait;
        const Image* img = nullptr;
        uint64_t key = 0;
        if (t.section == kPlayingSection) {
            int th = playing_thumb(side);
            if (!t.service.empty())
                img = tiles_.service(t.service, t.art, th, SvcArtPrio::Tile, &cover);
            else if (t.index != kNone && th == std_px(kNpArt))
                cover = tiles_.cover(t.index, th, true, img, key);
            else if (t.album != kNone)
                img = tiles_.get(t.album, th, &cover);
            else
                cover = CoverTile::None;
            bool art = img && img->w == th;
            fx k = presses ? tilt_k(now) : 0;
            if (presses)
                tilt_art_ = k > 0 && art;
            if (k > 0 && art && draw_tilt(c, *img, i, r, tilted, k))
                continue;
            if (presses && tilt_) {
                tilt_shown_ = true;
                tilt_dx_ = tilt_x_;
                tilt_dy_ = tilt_y_;
            }
            fx look = presses ? press_.look(i, now) : 0;
            fx frame = presses && press_.framed(i, now) ? std::max<fx>(1, look) : 0;
            if (art) {
                draw_art_tile(c, nullptr, r, border, tile_zoom(r, kOne));
                draw_scaled(c, *img, r, board::kPanNearMove && scrolling());
                if (frame)
                    draw_press_frame(c, r, frame);
            } else {
                if (!draw_art_tile(c, fonts_, nullptr, cover == CoverTile::None, t.title, r, border, frame,
                                   kept_text(role::boxCaption), tok::boxLinesPlaying >> kFxBits))
                    ok = false;
            }
            continue;
        }
        if (t.svc)
            img = tiles_.service(t.service, t.art, side, SvcArtPrio::Tile, &cover);
        else if (t.kind == Kind::Song)
            cover = tiles_.cover(t.index, side, true, img, key);
        else if (t.album != kNone)
            img = tiles_.get(t.album, side, &cover);
        else
            cover = CoverTile::None;
        fx look = presses ? press_.look(i, now) : 0;
        fx framed = presses && press_.framed(i, now) ? std::max<fx>(1, look) : 0;
        if (!draw_art_tile(c, fonts_, img, cover == CoverTile::None, t.title, r, border, framed,
                           kept_text(role::boxCaption)))
            ok = false;
    }
    retry_ = !ok;
    c.set_clip(keep);
}

void Quickplay::draw_scaled(Canvas& c, const Image& img, Rect r, bool nearest)
{
    if constexpr (!std::is_same_v<LiveL, Rot>) {
        if (nearest) {
            double k = (double)(r.x1 - r.x0) / img.w;
            const double fit[9] = {k, 0, (double)r.x0, 0, k, (double)r.y0, 0, 0, 1};
            image_homography(img, Rect{0, 0, img.w, img.h}, c.surface(), c.clip().intersect(r), fit, true);
            art_near_ = true;
            return;
        }
    }
    c.blit_bilinear(img, Rect64{r.x0 * 64, r.y0 * 64, r.x1 * 64, r.y1 * 64}, 256);
}

bool Quickplay::draw_tilt(Canvas& c, const Image& img, int i, Rect r, bool tilted, fx q)
{
    if constexpr (std::is_same_v<LiveL, Rot>) {
        return false;
    } else {
        int side = r.x1 - r.x0;
        if (!tok::qpTiltAngle || side <= 0 || img.w <= 0)
            return false;
        double nx = (double)(tilt_x_ - tile_x(i)) / tile_side(i);
        double ny = (double)(tilt_y_ - (pos64)tile_top(i)) / tile_side(i);
        TiltPose pose = tilt_pose(nx, ny, tok::qpTiltAngle / 65536.0, to_px(tok::qpTiltDepth) / 65536.0);
        double t[9], h[9], k = (double)side / img.w;
        tilt_matrix(pose, q / 65536.0, r.x0 + side / 2.0, r.y0 + side / 2.0, to_px(tok::motion_perspective) / 65536.0,
                    t);
        const double fit[9] = {k, 0, (double)r.x0, 0, k, (double)r.y0, 0, 0, 1};
        mat3_mul(t, fit, h);
        bool moved = !tilted || tilt_x_ != tilt_dx_ || tilt_y_ != tilt_dy_;
        bool near = board::kTiltNearMove && moved;
        c.fill(r, tok::color_bg);
        image_homography(img, Rect{0, 0, img.w, img.h}, c.surface(), c.clip().intersect(r), h, near);
        tilt_shown_ = true;
        tilt_near_ = near;
        tilt_dx_ = tilt_x_;
        tilt_dy_ = tilt_y_;
        tilt_dk_ = q;
        return true;
    }
}

fx Quickplay::tilt_k(int64_t now) const
{
    if (!tilt_)
        return 0;
    if (tilt_back_ < 0 || now <= tilt_back_)
        return kOne;
    int ret = ms(tok::qpTiltReturn);
    return ret > 0 && now < tilt_back_ + ret ? kOne - (fx)((now - tilt_back_) * kOne / ret) : 0;
}

void Quickplay::tilt_follow(fx x, fx y, int64_t now)
{
    if (!tilt_touch_ || down_tile_ < 0 || down_tile_ >= count())
        return;
    pos64 cy = (pos64)y + scroll_.pos(), ty = tile_top(down_tile_);
    fx tx = tile_x(down_tile_), side = tile_side(down_tile_);
    if (x >= tx && x < tx + side && cy >= ty && cy < ty + side) {
        tilt_ = true;
        tilt_back_ = -1;
        tilt_x_ = x;
        tilt_y_ = cy;
    } else if (tilt_ && tilt_back_ < 0) {
        tilt_back_ = now + ms(tok::qpTiltHold);
    }
}

bool Quickplay::focus_span(pos64& top, pos64& bottom) const
{
    if (focus_ < 0 || focus_ >= count())
        return false;
    const QpTile& t = tiles_v_[focus_];
    fx side = fx_div(fx_int(std_px(tile_side(focus_))), tok::u);
    fx b = fx_div(fx_int(std_px(tok::focus_border)), tok::u);
    top = tile_top(focus_) - b;
    bottom = top + side + 2 * b;
    if (local(focus_) < 2) {
        if (t.section == first_section()) {
            top = 0;
        } else {
            int asc = fonts_.ascent(role::quickplayHeader.style().px);
            top = section_top(t.section) - fx_div(fx_int(asc), tok::u);
        }
    }
    return true;
}

pos64 Quickplay::visible_pos() const
{
    Scope scope(Fit::Kept, "qp");
    pos64 top = 0, bottom = 0;
    pos64 y = scroll_.target();
    if (!focus_span(top, bottom))
        return y;
    pos64 view = tok::canvasH;
    if (bottom > y + view)
        y = bottom - view;
    if (top < y)
        y = top;
    return std::clamp<pos64>(y, 0, std::max<pos64>(0, scroll_.limit()));
}

void Quickplay::ensure_visible(int64_t now, int dur)
{
    Scope scope(Fit::Kept, "qp");
    pos64 top = 0, bottom = 0;
    if (!focus_span(top, bottom))
        return;
    pos64 y = visible_pos();
    if (y == scroll_.pos())
        return;
    if (dur <= 0)
        scroll_.set(y);
    else
        scroll_.animate(now, y, dur, Curve::EaseIn);
}

void Quickplay::move(int delta, int64_t now)
{
    Scope scope(Fit::Kept, "qp");
    int to = std::clamp(focus_ + delta, 0, std::max(0, count() - 1));
    if (to == focus_)
        return;
    focus_ = to;
    press_.focus(to, true, now);
    ensure_visible(now, ms(tok::motion_scroll));
}

bool Quickplay::pad(PadKey k, int64_t now)
{
    int n = count();
    if (n == 0)
        return k != PadKey::Right;
    int i = std::clamp(focus_, 0, n - 1), s = tiles_v_[i].section, at = local(i);
    bool one = s == kPlayingSection;
    int cnt = one ? 1 : counts_[s], start = i - at, col = one ? 0 : at % 2;
    if (k == PadKey::Left) {
        if (col == 1)
            move(-1, now);
        return true;
    }
    if (k == PadKey::Right) {
        if (col == 1 || one || at + 1 >= cnt)
            return false;
        move(1, now);
        return true;
    }
    if (k != PadKey::Up && k != PadKey::Down)
        return true;
    int d = k == PadKey::Down ? 1 : -1, row = at / 2 + d;
    if (!one && row >= 0 && row < (cnt + 1) / 2) {
        move(start + std::min(cnt - 1, row * 2 + col) - i, now);
        return true;
    }
    int j = d > 0 ? start + cnt : start - 1;
    if (j < 0 || j >= n)
        return true;
    int s2 = tiles_v_[j].section, c2 = s2 == kPlayingSection ? 1 : counts_[s2], st2 = j - local(j);
    int last = d > 0 ? 0 : (c2 + 1) / 2 - 1;
    move(st2 + std::min(c2 - 1, last * 2 + col) - i, now);
    return true;
}

int Quickplay::hit(fx x, fx y) const
{
    pos64 cy = (pos64)y + scroll_.pos();
    for (int i = 0; i < count(); i++) {
        fx tx = tile_x(i), side = tile_side(i);
        pos64 ty = tile_top(i);
        if (x >= tx && x < tx + side && cy >= ty && cy < ty + side)
            return i;
    }
    return -1;
}

void Quickplay::clamp_focus_to_view()
{
    if (focus_ < 0 || focus_ >= count())
        return;
    pos64 off = scroll_.pos_in(), top = tile_top(focus_);
    if (top >= off && top + tile_side(focus_) <= off + tok::canvasH)
        return;
    int best = -1;
    pos64 dist = 0;
    for (int pass = 0; pass < 2 && best < 0; pass++)
        for (int i = 0; i < count(); i++) {
            pos64 ty = tile_top(i);
            if ((pass == 0 && local(i) % 2 != local(focus_) % 2) || ty < off || ty + tile_side(i) > off + tok::canvasH)
                continue;
            pos64 d = ty > top ? ty - top : top - ty;
            if (best < 0 || d < dist) {
                best = i;
                dist = d;
            }
        }
    if (best >= 0)
        focus_ = best;
}

bool Quickplay::step(int64_t now)
{
    Scope scope(Fit::Kept, "qp");
    if (refocus_) {
        refocus_ = false;
        ensure_visible(now, ms(tok::motion_scroll));
    }
    bool fl = scroll_.flinging();
    bool moved = scroll_.step(now);
    if (fl)
        clamp_focus_to_view();
    if (tilt_ && tilt_back_ >= 0 && now >= tilt_back_ + ms(tok::qpTiltReturn)) {
        tilt_ = false;
        tilt_back_ = -1;
        moved = true;
    }
    return moved;
}

bool Quickplay::others_moving(int64_t now) const
{
    return scroll_.moving() || drag_ || retry_ || art_near_ || tilt_ != tilt_shown_ ||
           ((press_.on.item > 0 || press_.back.item > 0) && press_.stale(now));
}

bool Quickplay::tile_moving(int64_t now) const
{
    return press_.stale(now) || tilt_near_ ||
           (tilt_ && (tilt_x_ != tilt_dx_ || tilt_y_ != tilt_dy_ || (tilt_art_ && tilt_k(now) != tilt_dk_))) ||
           (tilt_ && tilt_back_ >= 0 && now >= tilt_back_ + (tilt_art_ ? 0 : ms(tok::qpTiltReturn)));
}

bool Quickplay::animating(int64_t now) const { return others_moving(now) || tile_moving(now); }

Rect Quickplay::tilt_damage(int64_t now) const
{
    if (!tilt_ || !tilt_art_ || !playing_ || others_moving(now))
        return {};
    return tile_rect(0, scroll_.pos()).grow(1);
}

Quickplay::Act Quickplay::event(const Event& in, int64_t now)
{
    Scope scope(Fit::Kept, "qp");
    Event e = scoped(in);
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        move(e.kind == Ev::KnobCw ? 1 : -1, now);
        return Act::None;
    case Ev::KnobSelect:
        return focused() ? Act::Play : Act::None;
    case Ev::TouchDown: {
        bool caught = scroll_.grab(e.ms);
        down_ = true;
        drag_ = false;
        down_x_ = e.x;
        down_y_ = e.y;
        vel_.clear();
        vel_.add(e.ms, e.y);
        down_tile_ = caught ? -1 : hit(e.x, e.y);
        if (down_tile_ >= 0) {
            focus_ = down_tile_;
            press_.down(down_tile_, now);
        }
        tilt_touch_ = down_tile_ >= 0 && tiles_v_[down_tile_].section == kPlayingSection && tok::qpTiltAngle;
        if (tilt_touch_)
            tilt_follow(e.x, e.y, now);
        else if (tilt_ && tilt_back_ < 0)
            tilt_ = false;
        return Act::None;
    }
    case Ev::TouchMove: {
        if (!down_)
            return Act::None;
        vel_.add(e.ms, e.y);
        if (drag_) {
            scroll_.drag(e.y);
            clamp_focus_to_view();
            tilt_follow(e.x, e.y, now);
            return Act::None;
        }
        int64_t dx = (int64_t)e.x - down_x_, dy = (int64_t)e.y - down_y_;
        int64_t slop = std_u(tok::touchSlop);
        if (dx * dx + dy * dy <= slop * slop) {
            tilt_follow(e.x, e.y, now);
            return Act::None;
        }
        press_.cancel(now);
        if (axis_of(dx, dy) == Axis::Horizontal) {
            down_ = tilt_touch_ = false;
            if (tilt_ && (tilt_back_ < 0 || tilt_back_ > now))
                tilt_back_ = now;
            return Act::None;
        }
        drag_ = true;
        scroll_.begin(e.y);
        tilt_follow(e.x, e.y, now);
        return Act::None;
    }
    case Ev::TouchUp: {
        if (!down_)
            return Act::None;
        down_ = tilt_touch_ = false;
        if (tilt_ && tilt_back_ < 0)
            tilt_back_ = now + ms(tok::qpTiltHold);
        vel_.add(e.ms, e.y);
        if (drag_) {
            drag_ = false;
            scroll_.release(now, vel_.per_s());
            clamp_focus_to_view();
            return Act::None;
        }
        int64_t dx = (int64_t)e.x - down_x_, dy = (int64_t)e.y - down_y_;
        int64_t slop = std_u(tok::touchSlop);
        if (dx * dx + dy * dy > slop * slop || down_tile_ < 0) {
            press_.cancel(now);
            return Act::None;
        }
        press_.tap(now);
        ensure_visible(now, ms(tok::motion_scroll));
        return Act::Play;
    }
    default:
        return Act::None;
    }
}

bool Quickplay::shows_art(const std::string& id, const std::string& ref) const
{
    Scope scope(Fit::Kept, "qp");
    for (const QpTile& t : tiles_v_)
        if ((t.svc || t.section == kPlayingSection) && t.service == id && t.art == ref && !ref.empty())
            return true;
    return false;
}

bool Quickplay::tracks(const QpTile& t, std::vector<uint32_t>& out) const
{
    Scope scope(Fit::Kept, "qp");
    out.clear();
    if (!snap_ || t.svc)
        return false;
    if (t.kind == Kind::Song) {
        out.push_back(t.index);
    } else if (t.kind == Kind::Album) {
        const LibAlbum& a = snap_->album(t.index);
        for (uint32_t k = 0; k < a.count; k++)
            out.push_back(snap_->album_track(a.first + k));
    } else {
        const LibArtist& a = snap_->artist(t.index);
        for (uint32_t k = 0; k < a.count; k++)
            out.push_back(snap_->artist_track(a.first + k));
    }
    return !out.empty();
}

}
