#include "quickplay.h"

#include <algorithm>
#include <unordered_map>

#include "roles.h"

namespace fd {

namespace {

constexpr int ms(fx t) { return t >> kFxBits; }
constexpr int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr size_t kTiles = (size_t)(tok::quickplay_tiles >> kFxBits);
constexpr const char* kHint = "press and hold an item to pin it to quickplay.";
const char* kHeaders[3] = {"Pins", "History", "New"};

int px64(pos64 u) { return (int)((((u * tok::u) >> kFxBits) + kHalf) >> kFxBits); }

}

void Quickplay::build(std::shared_ptr<const Snapshot> s, const Marks* m, const std::vector<uint32_t>& newest)
{
    snap_ = std::move(s);
    rev_ = m ? m->rev() : 0;
    tiles_v_.clear();
    std::fill(counts_, counts_ + 3, 0);
    unresolved_.clear();
    if (!phone_.empty()) {
        QpTile t;
        t.phone = true;
        t.title = phone_;
        tiles_v_.push_back(t);
        counts_[0]++;
    }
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
        for (uint64_t id : m->history()) {
            if ((size_t)counts_[1] >= kTiles)
                break;
            uint32_t i = songs[id];
            if (i != kNone)
                add(Kind::Song, i, 1);
        }
        for (uint32_t a : newest) {
            if ((size_t)counts_[2] >= kTiles)
                break;
            if (a < snap_->albums())
                add(Kind::Album, a, 2);
        }
    }
    focus_ = std::clamp(focus_, 0, std::max(0, count() - 1));
    down_ = drag_ = false;
    down_tile_ = -1;
    wrap_hint();
    layout();
}

void Quickplay::wrap_hint()
{
    hint_.clear();
    TextStyle st = role::quickplayHint.style();
    int limit = to64(tok::qpHintW);
    std::string line, word;
    std::string text = kHint;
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
    return section_top(tiles_v_[i].section) + tok::qpContentDrop + (local(i) / 2) * (tok::qpTile + tok::qpGutter);
}

fx Quickplay::tile_x(int i) const { return tok::qpEdge + (local(i) % 2) * (tok::qpTile + tok::qpGutter); }

void Quickplay::layout()
{
    fx content = section_top(2) + section_height(2) + tok::hubEdge;
    scroll_.set_limit((pos64)content - tok::canvasH);
    scroll_.set(scroll_.pos());
}

Rect Quickplay::panel() const { return {0, 0, px(tok::qpW), kPortraitH}; }

void Quickplay::render(Canvas& c, int64_t now, bool active, bool hide_focus)
{
    (void)now;
    Rect keep = c.clip();
    c.set_clip(Rect{0, 0, kPortraitW, kPortraitH}.intersect(keep));
    pos64 off = scroll_.pos();
    TextStyle hs = role::quickplayHeader.style();
    int ha = alpha256(role::quickplayHeader.alpha);
    for (int s = 0; s < 3; s++)
        fonts_.draw(c, hs, kHeaders[s], to64(tok::qpEdge), px64((pos64)section_top(s) - off), kWhite, ha);
    if (counts_[0] == 0) {
        TextStyle ts = role::quickplayHint.style();
        for (size_t i = 0; i < hint_.size(); i++)
            fonts_.draw(c, ts, hint_[i].c_str(), to64(tok::qpEdge),
                        px64((pos64)tok::qpFirstBaseline + tok::qpHintDrop + (fx)i * tok::qpHintPitch - off), kWhite,
                        alpha256(role::quickplayHint.alpha));
    }
    int side = px(tok::qpTile), b = px(tok::focus_border);
    for (int i = 0; i < count(); i++) {
        int x = px(tile_x(i)), y = px64((pos64)tile_top(i) - off);
        if (y >= kPortraitH || y + side + b <= 0)
            continue;
        const QpTile& t = tiles_v_[i];
        const Image* img = t.album != kNone ? tiles_.get(t.album, side) : nullptr;
        if (img && img->w == side)
            c.blit(*img, x, y);
        else
            c.fill({x, y, x + side, y + side}, tok::color_tile);
        if (t.phone)
            draw_phone(c, t, x, y, active && i == focus_);
        if (active && !hide_focus && i == focus_) {
            c.fill({x - b, y - b, x + side + b, y}, kWhite);
            c.fill({x - b, y + side, x + side + b, y + side + b}, kWhite);
            c.fill({x - b, y, x, y + side}, kWhite);
            c.fill({x + side, y, x + side + b, y + side}, kWhite);
        }
    }
    c.set_clip(keep);
}

void Quickplay::ensure_visible(int64_t now, int dur)
{
    if (focus_ < 0 || focus_ >= count())
        return;
    const QpTile& t = tiles_v_[focus_];
    pos64 top = tile_top(focus_), bottom = top + tok::qpTile;
    if (local(focus_) < 2) {
        if (t.section == 0 || (counts_[0] == 0 && t.section == 1)) {
            top = 0;
        } else {
            int asc = fonts_.ascent(role::quickplayHeader.style().px);
            top = section_top(t.section) - fx_div(fx_int(asc), tok::u);
        }
    }
    pos64 view = tok::canvasH;
    pos64 y = scroll_.target();
    if (bottom > y + view)
        y = bottom - view;
    if (top < y)
        y = top;
    y = std::clamp<pos64>(y, 0, std::max<pos64>(0, scroll_.limit()));
    if (y == scroll_.pos())
        return;
    if (dur <= 0)
        scroll_.set(y);
    else
        scroll_.animate(now, y, dur, Curve::EaseIn);
}

void Quickplay::move(int delta, int64_t now)
{
    int to = std::clamp(focus_ + delta, 0, std::max(0, count() - 1));
    if (to == focus_)
        return;
    focus_ = to;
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
    pos64 off = scroll_.pos(), top = tile_top(focus_);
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
    bool fl = scroll_.flinging();
    bool moved = scroll_.step(now);
    if (fl)
        clamp_focus_to_view();
    return moved;
}

bool Quickplay::animating(int64_t now) const
{
    (void)now;
    return scroll_.moving() || drag_;
}

Quickplay::Act Quickplay::event(const Event& e, int64_t now)
{
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        move(e.kind == Ev::KnobCw ? 1 : -1, now);
        return Act::None;
    case Ev::KnobSelect:
        return focused() ? Act::Play : Act::None;
    case Ev::TouchDown:
        scroll_.stop();
        down_ = true;
        drag_ = false;
        down_x_ = e.x;
        down_y_ = e.y;
        vel_.clear();
        vel_.add(now, e.y);
        down_tile_ = hit(e.x, e.y);
        if (down_tile_ >= 0)
            focus_ = down_tile_;
        return Act::None;
    case Ev::TouchMove: {
        if (!down_)
            return Act::None;
        vel_.add(now, e.y);
        if (drag_) {
            scroll_.drag(e.y);
            clamp_focus_to_view();
            return Act::None;
        }
        int64_t dx = (int64_t)e.x - down_x_, dy = (int64_t)e.y - down_y_;
        int64_t slop = tok::touchSlop;
        if (dx * dx + dy * dy <= slop * slop)
            return Act::None;
        if ((dy < 0 ? -dy : dy) < (dx < 0 ? -dx : dx)) {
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
        vel_.add(now, e.y);
        if (drag_) {
            drag_ = false;
            scroll_.release(now, vel_.per_s());
            clamp_focus_to_view();
            return Act::None;
        }
        int64_t dx = (int64_t)e.x - down_x_, dy = (int64_t)e.y - down_y_;
        int64_t slop = tok::touchSlop;
        if (dx * dx + dy * dy > slop * slop || down_tile_ < 0)
            return Act::None;
        ensure_visible(now, ms(tok::motion_scroll));
        return Act::Play;
    }
    default:
        return Act::None;
    }
}

void Quickplay::draw_phone(Canvas& c, const QpTile& t, int x, int y, bool focused)
{
    int side = px(tok::qpTile), pad = px(tok::qpTilePad);
    Rect tile{x, y, x + side, y + side};
    Rect keep = c.clip();
    c.set_clip(tile.intersect(keep));
    TextStyle ls = role::sectionLabel.style();
    fonts_.draw(c, ls, "phone", (x + pad) * 64, y + pad + fonts_.ascent(ls.px), kWhite, alpha256(role::sectionLabel.alpha));
    TextStyle ns = role::listPlaylist.style();
    int limit = (side - 2 * pad) * 64;
    std::vector<std::string> lines;
    std::string line, word;
    for (size_t i = 0; i <= t.title.size(); i++) {
        if (i < t.title.size() && t.title[i] != ' ') {
            word += t.title[i];
            continue;
        }
        std::string next = line.empty() ? word : line + " " + word;
        if (!line.empty() && fonts_.width64(ns, next.c_str()) > limit) {
            lines.push_back(line);
            line = word;
        } else {
            line = next;
        }
        word.clear();
    }
    if (!line.empty())
        lines.push_back(line);
    if (lines.size() > 3)
        lines.resize(3);
    int asc = fonts_.ascent(ns.px), desc = fonts_.descent(ns.px), pitch = asc + desc;
    int base = y + side - pad - desc - (int)(lines.size() - 1) * pitch;
    fx a = focused ? role::listPlaylist.alpha : tok::type_listPlaylist_alphaDim;
    c.set_clip(Rect{x + pad, y, x + side - pad, y + side}.intersect(keep));
    for (size_t i = 0; i < lines.size(); i++)
        fonts_.draw(c, ns, lines[i].c_str(), (x + pad) * 64, base + (int)i * pitch, kWhite, alpha256(a));
    c.set_clip(keep);
}

bool Quickplay::tracks(const QpTile& t, std::vector<uint32_t>& out) const
{
    out.clear();
    if (!snap_ || t.phone)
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
