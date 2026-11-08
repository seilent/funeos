#include "quickplay.h"

#include <algorithm>
#include <unordered_map>

#include "roles.h"
#include "rows.h"
#include "size.h"

namespace fd {

namespace {

constexpr int ms(fx t) { return t >> kFxBits; }
int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr size_t kTiles = (size_t)(tok::quickplay_tiles >> kFxBits);
constexpr const char* kHint = "press and hold an item to pin it to quickplay.";
const char* kHeaders[3] = {"Pins", "History", "New"};

int px64(pos64 u) { return (int)((((u * ppu()) >> kFxBits) + kHalf) >> kFxBits); }

}

void Quickplay::build(std::shared_ptr<const Snapshot> s, const Marks* m, const std::vector<uint32_t>& newest,
                      const SvcRecent& svc)
{
    Scope scope(Fit::Kept, "qp");
    auto key = [this](const QpTile& t) { return t.svc ? t.svc : snap_ ? mark_key(*snap_, t.kind, t.index) : 0; };
    const QpTile* was = m && m->rev() == rev_ && s == snap_ && svc.rev != svc_rev_ ? focused() : nullptr;
    QpTile keep = was ? *was : QpTile();
    uint64_t keep_key = was ? key(keep) : 0;
    int from = focus_;
    snap_ = std::move(s);
    rev_ = m ? m->rev() : 0;
    svc_rev_ = svc.rev;
    tiles_v_.clear();
    std::fill(counts_, counts_ + 3, 0);
    unresolved_.clear();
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
    down_ = drag_ = false;
    down_tile_ = -1;
    press_.reset();
    wrap_hint();
    layout();
}

void Quickplay::wrap_hint()
{
    hint_.clear();
    TextStyle st = role::quickplayHint.style();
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
        return tok::qpHintDrop + tok::qpHintPitch * std::max(0, (int)hint_.size() - 1);
    int rows = (counts_[s] + 1) / 2;
    return tok::qpContentDrop + (rows ? rows * tok::qpTile + (rows - 1) * tok::qpGutter : 0);
}

fx Quickplay::section_top(int s) const
{
    fx top = tok::qpFirstBaseline;
    for (int k = 0; k < s; k++)
        top += section_height(k) + tok::qpSectionGap;
    return top;
}

int Quickplay::local(int i) const
{
    int s = tiles_v_[i].section;
    int first = 0;
    for (int k = 0; k < s; k++)
        first += counts_[k];
    return i - first;
}

fx Quickplay::tile_top(int i) const
{
    Scope scope(Fit::Kept, "qp");
    return section_top(tiles_v_[i].section) + tok::qpContentDrop + (local(i) / 2) * (tok::qpTile + tok::qpGutter);
}

fx Quickplay::tile_x(int i) const { return tok::qpEdge + (local(i) % 2) * (tok::qpTile + tok::qpGutter); }

pos64 Quickplay::content_limit() const
{
    fx content = section_top(2) + section_height(2) + tok::hubEdge;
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
    int x = px(tile_x(i)), y = px64((pos64)tile_top(i) - off), side = std_px(tok::qpTile);
    return {x, y, x + side, y + side};
}

Rect Quickplay::panel() const { return {0, 0, std_px(tok::qpW), kPortraitH}; }

void Quickplay::render_at(Canvas& c, int64_t now, bool active, bool hide_focus, pos64 off, bool presses)
{
    Scope scope(Fit::Kept, "qp");
    Rect keep = c.clip();
    c.set_clip(Rect{0, 0, kPortraitW, kPortraitH}.intersect(keep));
    TextStyle hs = role::quickplayHeader.style();
    int ha = alpha256(role::quickplayHeader.alpha);
    for (int s = 0; s < 3; s++)
        fonts_.draw(c, hs, kHeaders[s], to64(tok::qpEdge), px64((pos64)section_top(s) - off), kWhite, ha);
    if (counts_[0] == 0 && !waiting_) {
        TextStyle ts = role::quickplayHint.style();
        for (size_t i = 0; i < hint_.size(); i++)
            fonts_.draw(c, ts, hint_[i].c_str(), to64(tok::qpEdge),
                        px64((pos64)tok::qpFirstBaseline + tok::qpHintDrop + (fx)i * tok::qpHintPitch - off), kWhite,
                        alpha256(role::quickplayHint.alpha));
    }
    int side = std_px(tok::qpTile), b = px(tok::focus_border);
    for (int i = 0; !waiting_ && i < count(); i++) {
        int x = px(tile_x(i)), y = px64((pos64)tile_top(i) - off);
        if (y >= kPortraitH || y + side + b <= 0)
            continue;
        const QpTile& t = tiles_v_[i];
        const Image* img = t.svc                  ? tiles_.service(t.service, t.art, side, SvcArtPrio::Tile)
                           : t.kind == Kind::Song ? tiles_.track(t.index, side)
                           : t.album != kNone     ? tiles_.get(t.album, side)
                                                  : nullptr;
        Rect r{x, y, x + side, y + side};
        draw_art_tile(c, img, r, active && !hide_focus && i == focus_ ? b : 0,
                      tile_zoom(r, presses ? press_.draw(i, now) : kOne));
    }
    c.set_clip(keep);
}

bool Quickplay::focus_span(pos64& top, pos64& bottom) const
{
    if (focus_ < 0 || focus_ >= count())
        return false;
    const QpTile& t = tiles_v_[focus_];
    fx side = fx_div(fx_int(std_px(tok::qpTile)), tok::u);
    top = tile_top(focus_) - tok::focus_border;
    bottom = top + side + 2 * tok::focus_border;
    if (local(focus_) < 2) {
        if (t.section == 0 || (counts_[0] == 0 && t.section == 1)) {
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

int Quickplay::hit(fx x, fx y) const
{
    pos64 cy = (pos64)y + scroll_.pos();
    for (int i = 0; i < count(); i++) {
        fx tx = tile_x(i);
        pos64 ty = tile_top(i);
        if (x >= tx && x < tx + tok::qpTile && cy >= ty && cy < ty + tok::qpTile)
            return i;
    }
    return -1;
}

void Quickplay::clamp_focus_to_view()
{
    if (focus_ < 0 || focus_ >= count())
        return;
    pos64 off = scroll_.pos_in(), top = tile_top(focus_);
    if (top >= off && top + tok::qpTile <= off + tok::canvasH)
        return;
    int best = -1;
    pos64 dist = 0;
    for (int pass = 0; pass < 2 && best < 0; pass++)
        for (int i = 0; i < count(); i++) {
            pos64 ty = tile_top(i);
            if ((pass == 0 && local(i) % 2 != local(focus_) % 2) || ty < off || ty + tok::qpTile > off + tok::canvasH)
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
    return moved;
}

bool Quickplay::animating(int64_t now) const { return scroll_.moving() || drag_ || press_.stale(now); }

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
        return Act::None;
    }
    case Ev::TouchMove: {
        if (!down_)
            return Act::None;
        vel_.add(e.ms, e.y);
        if (drag_) {
            scroll_.drag(e.y);
            clamp_focus_to_view();
            return Act::None;
        }
        int64_t dx = (int64_t)e.x - down_x_, dy = (int64_t)e.y - down_y_;
        int64_t slop = std_u(tok::touchSlop);
        if (dx * dx + dy * dy <= slop * slop)
            return Act::None;
        press_.cancel(now);
        if (axis_of(dx, dy) == Axis::Horizontal) {
            down_ = false;
            return Act::None;
        }
        drag_ = true;
        scroll_.begin(e.y);
        return Act::None;
    }
    case Ev::TouchUp: {
        if (!down_)
            return Act::None;
        down_ = false;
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
        if (t.svc && t.service == id && t.art == ref && !ref.empty())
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
