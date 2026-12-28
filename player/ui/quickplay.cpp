#include "quickplay.h"

#include <algorithm>
#include <type_traits>

#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/prof.h"
#include "../gfx/compose.h"
#include "qppan.h"
#include "roles.h"
#include "rows.h"
#include "size.h"

namespace fd {

namespace {

constexpr int ms(fx t) { return t >> kFxBits; }
int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr size_t kTiles = (size_t)(tok::quickplay_tiles >> kFxBits);
constexpr const char* kHint = "press and hold a media item to pin it to quickplay.";
constexpr const char* kPlaying = "Playing";
constexpr const char* kPaused = "Paused";
const char* kHeaders[3] = {"Pins", "History", "New"};

fx hint_base() { return tok::qpHintBase; }

fx hint_step() { return tok::qpHintStep; }

constexpr HomeLay kHome = home_lay();
static_assert(kQpTile == kHome.qp_tile, "the Quickplay thumbnail is the drawn tile");
constexpr fx kPlayingSpan = tok::qpPlayTop + kPlayingArt + tok::qpPlayGap;

bool before(const QpPlace& a, uint64_t key) { return a.key < key; }

QpPlace place(const Snapshot& s, Kind k, uint64_t key, uint32_t index, const KeyTable* keys = nullptr)
{
    bool book = k == Kind::Song && index < s.tracks() && (keys ? keys->book(index) : s.track(index).kind != 0) &&
                s.track(index).album < s.albums();
    return {key, index, book ? s.track(index).album : kNone};
}

void walk(const Snapshot& s, Kind k, bool various, std::vector<QpPlace>& v, const KeyTable* keys)
{
    if (k == Kind::Song && keys) {
        for (QpPlace& p : v)
            if (auto r = keys->tracks(p.key); r.first != r.second)
                p = place(s, k, p.key, r.second[-1], keys);
        return;
    }
    auto set = [&](uint64_t key, uint32_t index, bool over) {
        auto it = std::lower_bound(v.begin(), v.end(), key, before);
        if (it != v.end() && it->key == key && (over || it->index == kNone))
            *it = place(s, k, key, index);
    };
    uint32_t n = k == Kind::Song ? s.tracks() : k == Kind::Album ? s.albums() : s.artists();
    for (uint32_t i = 0; i < n; i++)
        set(k == Kind::Album && keys ? keys->albums[i] : mark_key(s, k, i), i, true);
    if (k == Kind::Artist && various)
        set(artist_key(s, kVariousRow), kVariousRow, false);
}

}

const QpPlace* QpResolved::find(Kind k, uint64_t key) const
{
    const std::vector<QpPlace>& v = places[(size_t)k];
    auto it = std::lower_bound(v.begin(), v.end(), key, before);
    return it != v.end() && it->key == key ? &*it : nullptr;
}

uint32_t QpResolved::index(Kind k, uint64_t key) const
{
    const QpPlace* p = find(k, key);
    return p ? p->index : kNone;
}

void QpResolved::found(const Snapshot* s, Kind k, uint64_t key, uint32_t index)
{
    if (!s || s->gen() != gen)
        return;
    std::vector<QpPlace>& v = places[(size_t)k];
    auto it = std::lower_bound(v.begin(), v.end(), key, before);
    if (it == v.end() || it->key != key)
        v.insert(it, place(*s, k, key, index));
}

int qp_resolve(const Snapshot* s, const Marks* m, QpResolved& out, const AlbumArtistList* list, const KeyTable* keys)
{
    uint32_t gen = s ? s->gen() : 0;
    bool various = list && list->various != kNone;
    if (out.gen != gen || out.various != various) {
        out = {};
        out.gen = gen;
        out.various = various;
    }
    std::vector<QpPlace> want[3];
    size_t n[3] = {};
    if (s && m) {
        for (const Pin& p : m->pins())
            n[(size_t)p.kind]++;
        n[(size_t)Kind::Song] += m->history().size();
        for (size_t k = 0; k < 3; k++)
            want[k].reserve(n[k]);
        for (const Pin& p : m->pins())
            want[(size_t)p.kind].push_back({p.key});
        for (uint64_t id : m->history())
            want[(size_t)Kind::Song].push_back({id});
    }
    int walked = 0;
    for (size_t k = 0; k < 3; k++) {
        std::vector<QpPlace>& v = want[k];
        std::sort(v.begin(), v.end(), [](const QpPlace& a, const QpPlace& b) { return a.key < b.key; });
        auto same = [](const QpPlace& a, const QpPlace& b) { return a.key == b.key; };
        v.erase(std::unique(v.begin(), v.end(), same), v.end());
        bool owed = false;
        for (QpPlace& p : v) {
            const QpPlace* was = out.find((Kind)k, p.key);
            if (was)
                p = *was;
            else
                owed = true;
        }
        if (owed) {
            walk(*s, (Kind)k, various, v, keys);
            walked |= 1 << k;
        }
        out.places[k] = std::move(v);
    }
    return walked;
}

void qp_fill(std::shared_ptr<const Snapshot> s, const Marks* m, const QpResolved& r,
             const std::vector<uint32_t>& newest, const SvcRecent& svc, QpLists& out, size_t rows, bool history)
{
    const size_t n = rows ? rows : kTiles;
    out.snap = std::move(s);
    out.pins.clear();
    out.history.clear();
    out.local.clear();
    out.fresh.clear();
    out.unresolved.clear();
    if (!out.snap || !m)
        return;
    const Snapshot& snap = *out.snap;
    for (const Pin& p : m->pins()) {
        QpEntry e;
        e.kind = p.kind;
        e.index = r.index(p.kind, p.key);
        if (e.index == kNone)
            out.unresolved.push_back(p);
        else
            out.pins.push_back(e);
    }
    const std::vector<uint64_t>& ids = m->history();
    std::vector<uint32_t> books;
    for (size_t at = 0; history && at < ids.size(); at++) {
        if (out.history.size() >= n && out.local.size() >= n)
            break;
        const QpPlace* p = r.find(Kind::Song, ids[at]);
        QpEntry e;
        e.index = p ? p->index : kNone;
        if (p && p->book != kNone && books_on()) {
            if (std::find(books.begin(), books.end(), p->book) != books.end())
                continue;
            books.push_back(p->book);
            e.kind = Kind::Album;
            e.index = p->book;
        }
        if (e.index != kNone) {
            if (out.history.size() < n)
                out.history.push_back(e);
            if (out.local.size() < n)
                out.local.push_back(e);
            continue;
        }
        bool near = out.history.size() < n && at < kSvcHistoryIds;
        const TrackView* v = near && svc.view ? svc.view(ids[at]) : nullptr;
        if (!v)
            continue;
        e.svc = ids[at];
        e.title = v->title;
        e.artist = v->artist;
        e.service = v->service;
        e.art = v->art;
        e.keyed = svc_path_key(v->service, v->path, e.svc_key);
        out.history.push_back(std::move(e));
    }
    for (uint32_t a : newest) {
        if (out.fresh.size() >= n)
            break;
        if (a >= snap.albums())
            continue;
        QpEntry e;
        e.kind = Kind::Album;
        e.index = a;
        out.fresh.push_back(e);
    }
}

void Quickplay::build(std::shared_ptr<const Snapshot> s, const Marks* m, const std::vector<uint32_t>& newest,
                      const SvcRecent& svc, const QpNow& now)
{
    QpResolved r;
    qp_resolve(s.get(), m, r);
    QpLists l;
    qp_fill(std::move(s), m, r, newest, svc, l);
    l.keys.rev = m ? m->rev() : 0;
    l.keys.svc = svc.rev;
    build(l, now);
}

void Quickplay::build(const QpLists& l, const QpNow& now)
{
    Scope scope(Fit::Kept, "qp");
    const QpTile* was = l.snap == snap_ ? focused() : nullptr;
    QpTile keep = was ? *was : QpTile();
    bool same = l.snap == snap_ && l.artists == artists_;
    bool seen = focused() && visible_pos() == scroll_.target();
    bool had = playing_;
    int prev = count();
    pos64 off = scroll_.pos_in();
    layout_gen_++;
    snap_ = l.snap;
    artists_ = l.artists;
    built_ = l.keys;
    playing_ = now.on;
    paused_ = now.on && now.paused;
    if (!playing_) {
        free_art("section");
        art_asked_ = 0;
    }
    now_key_ = now.on ? now.key : 0;
    std::vector<QpTile> old;
    if (same)
        old.swap(tiles_v_);
    size_t at = 0;
    auto held = [&](Kind k, uint32_t index) -> const QpTile* {
        for (size_t n = old.size(); n; n--) {
            const QpTile& t = old[at];
            at = at + 1 < old.size() ? at + 1 : 0;
            if (t.kind == k && t.index == index && t.section != kPlayingSection)
                return &t;
        }
        return nullptr;
    };
    tiles_v_.clear();
    std::fill(counts_, counts_ + 3, 0);
    unresolved_ = l.unresolved;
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
    if (snap_) {
        auto add = [&](Kind k, uint32_t index, int section) {
            counts_[section]++;
            if (const QpTile* t = held(k, index)) {
                tiles_v_.push_back(*t);
                tiles_v_.back().section = section;
                return;
            }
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
                std::vector<uint32_t> al = artist_albums(*snap_, artists_.get(), index);
                t.album = al.empty() ? kNone : al[0];
                t.title = artist_name(*snap_, index);
            }
            if (t.album >= snap_->albums())
                t.album = kNone;
            tiles_v_.push_back(t);
        };
        for (const QpEntry& e : l.pins)
            add(e.kind, e.index, 0);
        for (const QpEntry& e : l.history) {
            if (!e.svc) {
                add(e.kind, e.index, 1);
                continue;
            }
            QpTile t;
            t.section = 1;
            t.title = e.title;
            t.svc = e.svc;
            t.service = e.service;
            t.art = e.art;
            tiles_v_.push_back(t);
            counts_[1]++;
        }
        for (const QpEntry& e : l.fresh)
            add(Kind::Album, e.index, 2);
    }
    for (int i = 0; (keep.svc || keep.index != kNone) && i < count(); i++)
        if (tiles_v_[i].section == keep.section && tiles_v_[i].kind == keep.kind && tiles_v_[i].svc == keep.svc &&
            tiles_v_[i].index == keep.index) {
            focus_ = i;
            break;
        }
    focus_ = std::clamp(focus_, 0, std::max(0, count() - 1));
    down_ = drag_ = false;
    down_tile_ = -1;
    press_.reset();
    wrap_hint();
    layout();
    if (had != playing_ && off > 0)
        scroll_.set(std::max<pos64>(0, off + (playing_ ? kPlayingSpan : -kPlayingSpan)));
    if (seen && visible_pos() != scroll_.target()) {
        if (hidden_)
            ensure_visible(0, 0);
        else
            refocus_ = true;
    }
}

void Quickplay::wrap_hint()
{
    hint_.clear();
    TextStyle st = role::qpHint.style();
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
    layout_gen_++;
    status_ = s;
    wrap_hint();
    layout();
}

pos64 Quickplay::section_height(int s) const
{
    if (s == 1 && !built_.history)
        return 0;
    if (s == 0 && counts_[0] == 0)
        return hint_base() + hint_step() * std::max(0, (int)hint_.size() - 1);
    int rows = (counts_[s] + 1) / 2;
    pos64 tiles = rows ? (pos64)rows * kHome.qp_tile + (pos64)(rows - 1) * tok::qpGutter : 0;
    return tok::qpTileTop + tiles;
}

fx Quickplay::section_gap(int s) const
{
    if (s == 1 && !built_.history)
        return 0;
    return s == 0 && counts_[0] == 0 ? tok::qpHintGap : tok::qpSectionGap;
}

pos64 Quickplay::section_top(int s) const
{
    pos64 top = tok::qpBaseline;
    if (s == kPlayingSection)
        return top;
    if (playing_)
        top += kPlayingSpan;
    for (int k = 0; k < s; k++)
        top += section_height(k) + section_gap(k);
    return top;
}

int Quickplay::first_section() const { return playing_ ? kPlayingSection : counts_[0] ? 0 : built_.history ? 1 : 2; }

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

pos64 Quickplay::tile_top(int i) const
{
    Scope scope(Fit::Kept, "qp");
    if (tiles_v_[i].section == kPlayingSection)
        return section_top(kPlayingSection) + tok::qpPlayTop;
    return section_top(tiles_v_[i].section) + tok::qpTileTop +
           (pos64)(local(i) / 2) * (kHome.qp_tile + tok::qpGutter);
}

fx Quickplay::tile_x(int i) const { return kHome.qp_edge + (local(i) % 2) * (kHome.qp_tile + tok::qpGutter); }

int Quickplay::tile_left(int i) const
{
    Scope scope(Fit::Kept, "qp");
    return local(i) % 2 ? std_px(kHome.qp_w) - std_px(kHome.qp_tile) : px(tile_x(i));
}

fx Quickplay::tile_side(int i) const { return tiles_v_[i].section == kPlayingSection ? kPlayingArt : kHome.qp_tile; }

int Quickplay::tile_px(int i) const
{
    return tiles_v_[i].section == kPlayingSection ? kPlayingPx : std_px(kHome.qp_tile);
}

bool Quickplay::art_tile(int i) const { return i >= 0 && i < (int)recs_.size() && recs_[(size_t)i].img != nullptr; }

GlowRec Quickplay::glow_of(int i, fx level) const
{
    if (i < 0 || i >= (int)recs_.size())
        return {};
    const QpRec& q = recs_[(size_t)i];
    return art_tile(i) ? GlowRec{q.r, 0, 0, level} : tile_glow(nullptr, q.cover == CoverTile::None, q.r, level);
}

void Quickplay::glow_shapes(std::vector<GlowRec>& out) const
{
    if (waiting_ || recs_.size() != (size_t)count())
        return;
    for (int i = 0; i < count(); i++)
        if (recs_[(size_t)i].shown)
            out.push_back(glow_of(i, kOne));
}

GlowRec Quickplay::glow_at_rest(int item, std::vector<Rect>& holes) const
{
    if (waiting_ || recs_.size() != (size_t)count() || item < 0 || item >= count() || !recs_[(size_t)item].shown)
        return {};
    for (int i = 0; i < (int)recs_.size(); i++)
        if (i != item && recs_[(size_t)i].shown && art_tile(i))
            holes.push_back(recs_[(size_t)i].r);
    return glow_of(item, kOne);
}

GlowRec Quickplay::glow_rec(int item, int64_t now, std::vector<Rect>& holes) const
{
    if (item < 0 || item >= count() || press_.ring(item, now) <= 0)
        return {};
    GlowRec g = glow_at_rest(item, holes);
    g.level = press_.lit_shown(item);
    return g;
}

pos64 Quickplay::content_limit() const
{
    return section_top(2) + section_height(2) + tok::qpEndPad - tok::canvasH;
}

void Quickplay::layout()
{
    scroll_.set_limit(content_limit());
    scroll_.set(scroll_.pos());
}

Rect Quickplay::tile_rect(int i, pos64 off) const
{
    Scope scope(Fit::Kept, "qp");
    int view = px64(-off);
    int x = tile_left(i), y = px64(tile_top(i)) + view, side = tile_px(i);
    return {x, y, x + side, y + side};
}

void Quickplay::cut_rows(std::vector<Rect>& out) const
{
    Scope scope(Fit::Kept, "qp");
    pos64 off = scroll_.pos();
    int view = px64(-off);
    auto line = [&](const TextStyle& st, pos64 base) {
        int b = px64(base) + view;
        out.push_back({0, b - fonts_.ink_ascent(st.px), kPortraitW, b + fonts_.ink_descent(st.px)});
    };
    TextStyle hs = role::quickplayHeader.style();
    if (playing_)
        line(hs, (pos64)section_top(kPlayingSection));
    for (int s = 0; s < 3; s++)
        if (s != 1 || built_.history)
            line(hs, (pos64)section_top(s));
    if (counts_[0] == 0 && !waiting_) {
        TextStyle ts = role::qpHint.style();
        for (size_t i = 0; i < hint_.size(); i++)
            line(ts, (pos64)section_top(0) + hint_base() + (fx)i * hint_step());
    }
    for (int i = 0; !waiting_ && i < count(); i++)
        out.push_back(tile_rect(i, off));
}

[[gnu::section(".saverstart.qp_panel")]]
Rect Quickplay::panel() const { return {0, 0, std_px(tok::qpW), kPortraitH}; }

int Quickplay::border_reach() const
{
    Scope scope(Fit::Kept, "qp");
    return key_focus_ ? px(tok::focus_border) : 0;
}

bool Quickplay::holds(int64_t now, bool active, bool hide_focus, pos64 off, int rows) const
{
    const Held& h = held_;
    return h.on && h.now == now && h.off == off && h.rows == rows && h.active == active && h.hide == hide_focus &&
           h.rev == tiles_.rev() && h.gen == tiles_.gen() && recs_.size() == (size_t)count();
}

void Quickplay::look_up(bool active, bool hide_focus, pos64 off, int rows)
{
    Scope scope(Fit::Kept, "qp");
    recs_.assign((size_t)count(), QpRec{});
    int b = px(tok::focus_border), view = px64(-off);
    for (int i = 0; !waiting_ && i < count(); i++) {
        int side = tile_px(i), x = tile_left(i), y = px64(tile_top(i)) + view;
        if (y >= rows || y + side + b <= 0)
            continue;
        const QpTile& t = tiles_v_[i];
        QpRec& q = recs_[(size_t)i];
        q.shown = true;
        q.r = {x, y, x + side, y + side};
        q.border = active && !hide_focus && key_focus_ && i == focus_ ? b : 0;
        uint64_t key = 0;
        q.cover = art_of(t, side, q.img, key);
        if (q.img) {
            const Image* seen = nullptr;
            tiles_.probe_begin();
            art_of(t, side, seen, key);
            q.gen = tiles_.probe_end();
            if (seen != q.img)
                q.gen = 0;
        }
    }
}

const std::vector<QpRec>& Quickplay::look_ahead(int64_t now, bool active, bool hide_focus)
{
    pos64 off = scroll_.pos();
    if (!holds(now, active, hide_focus, off, kPortraitH))
        look_up(active, hide_focus, off, kPortraitH);
    held_ = {now, off, tiles_.rev(), tiles_.gen(), active, hide_focus, true, kPortraitH};
    return recs_;
}

[[gnu::section(".saverstart.render_at")]]
void Quickplay::render_at(Canvas& c, int64_t now, bool active, bool hide_focus, pos64 off, bool presses, int rows)
{
    Scope scope(Fit::Kept, "qp");
    bool held = presses && holds(now, active, hide_focus, off, rows);
    held_.on = false;
    Rect keep = c.clip();
    c.set_clip(Rect{0, 0, kPortraitW, rows}.intersect(keep));
    draw_heads(c, px64(-off));
    if (!held) {
        prof::Scope pl(prof::QpLook);
        look_up(active, hide_focus, off, rows);
    }
    bool ok = true;
    glows_.clear();
    glow_holes_.clear();
    for (int i = 0; !waiting_ && i < count(); i++) {
        QpRec& q = recs_[(size_t)i];
        if (!q.shown)
            continue;
        const QpTile& t = tiles_v_[i];
        Rect r = q.r;
        fx look = presses ? press_.look(i, now) : 0, ring_a = presses ? press_.ring(i, now) : 0;
        fx level = ring_a > 0 ? look : 0;
        if (art_tile(i))
            glow_holes_.push_back(r);
        if (level > 0) {
            GlowRec g = glow_of(i, level);
            g.clip = c.clip();
            glows_.push_back(g);
        }
        if (t.section != kPlayingSection) {
            prof::Scope ps(prof::QpTiles);
            q.ok = draw_art_tile(c, fonts_, q.img, q.cover == CoverTile::None, t.title, r, q.border,
                                 role::boxCaption, tok::boxLines >> kFxBits);
        } else if (q.img) {
            {
                prof::Scope ps(prof::PlayBase);
                draw_art_tile(c, nullptr, r, q.border, tile_zoom(r, kOne));
            }
            {
                prof::Scope ps(prof::PlayArt);
                draw_scaled(c, *q.img, r, q.gen, level);
            }
        } else {
            prof::Scope ps(prof::PlayBase);
            free_art("thumb");
            q.ok = draw_art_tile(c, fonts_, nullptr, q.cover == CoverTile::None, t.title, r, q.border,
                                 role::boxCaption, tok::boxLinesPlaying >> kFxBits);
        }
        ok = ok && q.ok;
    }
    {
        prof::Scope ps(prof::PlayPress);
        draw_press_glows(c, glows_, glow_holes_);
    }
    retry_ = !ok;
    c.set_clip(keep);
}

CoverTile Quickplay::art_of(const QpTile& t, int side, const Image*& img, uint64_t& key) const
{
    CoverTile cover = CoverTile::Wait;
    img = nullptr;
    key = 0;
    if (t.section == kPlayingSection) {
        int th = nearest_thumb(side);
        if (!t.service.empty())
            img = tiles_.service(t.service, t.art, th, SvcArtPrio::Tile, &cover);
        else if (t.index != kNone)
            cover = tiles_.cover(t.index, th, true, img, key);
        else
            cover = CoverTile::None;
        return cover;
    }
    if (t.svc && t.service.empty())
        cover = CoverTile::None;
    else if (t.svc)
        img = tiles_.service(t.service, t.art, side, SvcArtPrio::Tile, &cover);
    else if (t.kind == Kind::Song)
        cover = tiles_.cover(t.index, side, true, img, key);
    else if (t.album != kNone)
        img = tiles_.get(t.album, side, &cover);
    else
        cover = CoverTile::None;
    return cover;
}

void Quickplay::draw_heads(Canvas& c, int view)
{
    prof::Scope pt(prof::QpText);
    TextStyle hs = role::quickplayHeader.style();
    int ha = alpha256(role::quickplayHeader.alpha);
    if (playing_)
        fonts_.draw(c, hs, paused_ ? kPaused : kPlaying, to64(tok::qpTextX),
                    px64((pos64)section_top(kPlayingSection)) + view, kWhite, ha);
    for (int s = 0; s < 3; s++)
        if (s != 1 || built_.history)
            fonts_.draw(c, hs, kHeaders[s], to64(tok::qpTextX), px64((pos64)section_top(s)) + view, kWhite, ha);
    if (counts_[0] == 0 && !waiting_) {
        TextStyle ts = role::qpHint.style();
        for (size_t i = 0; i < hint_.size(); i++)
            fonts_.draw(c, ts, hint_[i].c_str(), to64(tok::qpTextX),
                        px64((pos64)section_top(0) + hint_base() + (fx)i * hint_step()) + view, kWhite,
                        alpha256(role::qpHint.alpha));
    }
}

QpArt Quickplay::art_rec(int i, int y, int side, int r0, int r1, const Image* img, CoverTile cover, uint32_t gen) const
{
    const QpTile& t = tiles_v_[i];
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    for (uint64_t v : {(uint64_t)t.kind, (uint64_t)t.index, (uint64_t)t.album, (uint64_t)t.section, t.svc,
                       (uint64_t)tile_left(i), (uint64_t)(int64_t)y, (uint64_t)side})
        mix(v);
    for (unsigned char ch : t.service)
        mix(ch);
    mix(0x100);
    for (unsigned char ch : t.art)
        mix(ch);
    return {i, r0, r1, img ? gen : cover == CoverTile::None ? UINT32_MAX : 0, h};
}

void Quickplay::looks_note(int top, int rows)
{
    Scope scope(Fit::Kept, "qp");
    looks_.assign((size_t)count(), Look::New);
    for (int i = 0; !waiting_ && i < count(); i++) {
        int side = tile_px(i), y = px64(tile_top(i)) - top;
        if (y >= rows || y + side <= 0)
            continue;
        const Image* img = nullptr;
        uint64_t key = 0;
        tiles_.probe_begin();
        CoverTile cover = art_of(tiles_v_[i], side, img, key);
        tiles_.probe_end();
        looks_[(size_t)i] = img || cover == CoverTile::None ? Look::Art : Look::Plain;
    }
}

bool Quickplay::render_page(Canvas& c, int top, std::vector<QpArt>* arts, bool noted, Rect own)
{
    Scope scope(Fit::Kept, "qp");
    int view = -top;
    Rect band = c.clip();
    int a0 = own.empty() ? band.y0 : std::max(band.y0, own.y0);
    int a1 = own.empty() ? band.y1 : std::min(band.y1, own.y1);
    draw_heads(c, view);
    bool ok = true;
    if (arts)
        arts->clear();
    for (int i = 0; !waiting_ && i < count(); i++) {
        int side = tile_px(i), x = tile_left(i), y = px64(tile_top(i)) + view;
        if (y >= band.y1 || y + side <= band.y0)
            continue;
        const QpTile& t = tiles_v_[i];
        Rect r{x, y, x + side, y + side};
        const Image* img = nullptr;
        uint64_t key = 0;
        tiles_.probe_begin();
        CoverTile cover = art_of(t, side, img, key);
        uint32_t gen = tiles_.probe_end();
        if (noted && looks_.size() == (size_t)count()) {
            Look& l = looks_[(size_t)i];
            if (l == Look::New)
                l = img || cover == CoverTile::None ? Look::Art : Look::Plain;
            if (l == Look::Plain && (img || cover == CoverTile::None)) {
                img = nullptr;
                cover = CoverTile::Wait;
            }
        }
        bool mine = y < a1 && y + side > a0, was = ok;
        if (arts && mine)
            arts->push_back(art_rec(i, y - view, side, std::max(a0 - y, 0), std::min(a1 - y, side), img, cover, gen));
        ok = ok && (img || cover == CoverTile::None);
        if (t.section != kPlayingSection) {
            prof::Scope ps(prof::QpTiles);
            ok = draw_art_tile(c, fonts_, img, cover == CoverTile::None, t.title, r, 0, role::boxCaption,
                               tok::boxLines >> kFxBits) &&
                 ok;
        } else if (img) {
            {
                prof::Scope ps(prof::PlayBase);
                draw_art_tile(c, nullptr, r, 0, tile_zoom(r, kOne));
            }
            prof::Scope ps(prof::PlayArt);
            page_art(c, *img, r, gen);
        } else {
            prof::Scope ps(prof::PlayBase);
            ok = draw_art_tile(c, fonts_, nullptr, cover == CoverTile::None, t.title, r, 0, role::boxCaption,
                               tok::boxLinesPlaying >> kFxBits) &&
                 ok;
        }
        ok = mine ? ok : was;
    }
    return ok;
}

void Quickplay::page_art(Canvas& c, const Image& img, Rect r, uint32_t gen)
{
    uint32_t key = art_on_ && art_fill_ ? gen : 0;
    if (key && page_keep_.key != key && page_keep_.pend != key && art_room_ &&
        !art_room_((size_t)(r.x1 - r.x0) * (r.y1 - r.y0) * (sizeof(Canvas::T) + 1)))
        key = 0;
    if (!key && (page_keep_.key || page_keep_.pend))
        page_keep_ = ArtKeep<Canvas::T>();
    page_keep_.rows = true;
    c.blit_bilinear(img, Rect64{r.x0 * 64, r.y0 * 64, r.x1 * 64, r.y1 * 64}, 256, &page_keep_, key);
}

int Quickplay::content_rows() const
{
    Scope scope(Fit::Kept, "qp");
    return px64(content_limit() + tok::canvasH);
}

uint64_t Quickplay::page_stamp(int top, int rows) const
{
    Scope scope(Fit::Kept, "qp");
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    mix(layout_gen_);
    for (int i = 0; !waiting_ && i < count(); i++) {
        int side = tile_px(i), y = px64((pos64)tile_top(i)) - top;
        if (y >= rows || y + side <= 0)
            continue;
        const QpTile& t = tiles_v_[i];
        const Image* img = nullptr;
        uint64_t key = 0;
        tiles_.probe_begin();
        art_of(t, side, img, key);
        tiles_.probe_end();
        mix((uint64_t)i);
        mix(key);
        if (!key && !t.service.empty() && (t.svc || t.section == kPlayingSection)) {
            for (unsigned char ch : t.service)
                mix(ch);
            mix(0x100);
            for (unsigned char ch : t.art)
                mix(ch);
        } else if (!key && t.album != kNone) {
            mix(tiles_.art_key(t.album));
        }
    }
    if (playing_ && top < px64((pos64)(section_top(kPlayingSection) + kPlayingSpan))) {
        mix(playing_);
        mix(paused_);
    }
    return h ? h : 1;
}

void Quickplay::page_arts(int top, int rows, std::vector<QpArt>& out) const
{
    Scope scope(Fit::Kept, "qp");
    out.clear();
    for (int i = 0; !waiting_ && i < count(); i++) {
        int side = tile_px(i), y = px64((pos64)tile_top(i)) - top;
        if (y >= rows || y + side <= 0)
            continue;
        const Image* img = nullptr;
        uint64_t key = 0;
        tiles_.probe_begin();
        CoverTile cover = art_of(tiles_v_[i], side, img, key);
        uint32_t gen = tiles_.probe_end();
        out.push_back(art_rec(i, y + top, side, std::max(-y, 0), std::min(rows - y, side), img, cover, gen));
    }
}

void Quickplay::page_ask(int top, int rows)
{
    Scope scope(Fit::Kept, "qp");
    tiles_.quiet_begin();
    for (int i = 0; !waiting_ && i < count(); i++) {
        int side = tile_px(i), y = px64((pos64)tile_top(i)) - top;
        if (y >= rows || y + side <= 0)
            continue;
        const Image* img = nullptr;
        uint64_t key = 0;
        art_of(tiles_v_[i], side, img, key);
    }
    tiles_.quiet_end();
}

bool Quickplay::read_ahead(int top, int rows)
{
    Scope scope(Fit::Kept, "qp");
    for (int i = 0; !waiting_ && i < count(); i++) {
        const QpTile& t = tiles_v_[i];
        int side = tile_px(i), y = px64((pos64)tile_top(i)) - top;
        if (y >= rows || y + side <= 0 || t.svc || !t.service.empty())
            continue;
        bool song = t.section == kPlayingSection || t.kind == Kind::Song;
        if (tiles_.read_ahead(song ? t.index : kNone, song ? kNone : t.album))
            return true;
    }
    return false;
}

bool Quickplay::page_owes(int top, int rows)
{
    Scope scope(Fit::Kept, "qp");
    for (int i = 0; !waiting_ && i < count(); i++) {
        int side = tile_px(i), y = px64((pos64)tile_top(i)) - top;
        if (y >= rows || y + side <= 0)
            continue;
        const Image* img = nullptr;
        uint64_t key = 0;
        tiles_.probe_begin();
        CoverTile cover = art_of(tiles_v_[i], side, img, key);
        tiles_.probe_end();
        if (!img && cover != CoverTile::None)
            return true;
    }
    return false;
}

uint64_t Quickplay::stamp(int64_t now, pos64 off, bool presses, int rows)
{
    Scope scope(Fit::Kept, "qp");
    return stamp_at(now, px64(-off), presses, rows, off);
}

uint64_t Quickplay::stamp_at(int64_t now, int view, bool presses, int rows, pos64 off)
{
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    auto text = [&](const std::string& s) {
        for (unsigned char ch : s)
            mix(ch);
        mix(0x100);
    };
    mix(playing_);
    mix(paused_);
    mix(waiting_);
    for (int n : counts_)
        mix((uint64_t)n);
    mix((uint64_t)count());
    mix(hint_.size());
    for (const std::string& s : hint_)
        text(s);
    mix((uint64_t)off);
    int b = px(tok::focus_border);
    for (int i = 0; !waiting_ && i < count(); i++) {
        int side = tile_px(i), x = tile_left(i), y = px64(tile_top(i)) + view;
        if (y >= rows || y + side + b <= 0)
            continue;
        if (presses && (press_.look(i, now) != 0 || press_.ring(i, now) != 0))
            return 0;
        const QpTile& t = tiles_v_[i];
        for (int v : {i, x, y, side, t.section, (int)t.kind})
            mix((uint64_t)(int64_t)v);
        mix(t.index);
        mix(t.album);
        mix(t.svc);
        text(t.title);
        text(t.service);
        text(t.art);
        const Image* img = nullptr;
        uint64_t key = 0;
        tiles_.probe_begin();
        CoverTile cover = art_of(t, side, img, key);
        uint32_t gen = tiles_.probe_end();
        if (tiles_.probe_svc())
            return 0;
        mix((uint64_t)cover);
        mix((uint64_t)(uintptr_t)img);
        mix(img ? gen : 0);
        mix(key);
    }
    return h ? h : 1;
}

void Quickplay::draw_scaled(Canvas& c, const Image& img, Rect r, uint32_t gen, fx level)
{
    uint32_t key = 0;
    bool press = level > 0;
    if (art_on_ && art_fill_) {
        if (gen && gen != art_asked_) {
            art_asked_ = gen;
            art_need_ = (size_t)(r.x1 - r.x0) * (r.y1 - r.y0) * (sizeof(Canvas::T) + 1);
            art_ok_ = !art_room_ || art_room_(art_need_);
        }
        key = art_ok_ ? gen : 0;
        if (!key)
            free_art("key");
        if (key && press && art_pressed_ != key) {
            art_pressed_ = key;
            if (art_keep_.key == key)
                log_info("funeos: qp art press %u whole\n", key);
            else if (art_keep_.pend == key)
                log_info("funeos: qp art press %u rows %d of %zu\n", key, art_keep_.marked, art_keep_.marks.size());
            else
                log_info("funeos: qp art press %u empty\n", key);
        }
    }
    bool was = art_keep_.key == key;
    c.blit_bilinear(img, Rect64{r.x0 * 64, r.y0 * 64, r.x1 * 64, r.y1 * 64}, 256, &art_keep_, key);
    if (key && !was && art_keep_.key == key)
        log_info("funeos: qp art fill %u %s %d\n", key, art_keep_.writes ? "rows" : press ? "press" : "rest",
                 art_keep_.writes);
}

size_t Quickplay::drop_stale_art()
{
    size_t n = page_drop(page_keep_.rgb.data(), page_keep_.rgb.capacity() * sizeof(Canvas::T)) +
               page_drop(page_keep_.cov.data(), page_keep_.cov.capacity());
    page_keep_.key = page_keep_.pend = 0;
    if (waiting_ || (!art_keep_.key && !art_keep_.pend))
        return n;
    for (int i = 0; i < count(); i++) {
        const QpTile& t = tiles_v_[i];
        if (t.section != kPlayingSection)
            continue;
        const Image* img = nullptr;
        uint64_t key = 0;
        tiles_.probe_begin();
        art_of(t, tile_px(i), img, key);
        uint32_t gen = tiles_.probe_end();
        if (img && gen && (gen == art_keep_.key || gen == art_keep_.pend))
            return n;
        break;
    }
    n += page_drop(art_keep_.rgb.data(), art_keep_.rgb.capacity() * sizeof(Canvas::T)) +
         page_drop(art_keep_.cov.data(), art_keep_.cov.capacity());
    art_keep_.key = art_keep_.pend = 0;
    return n;
}

void Quickplay::free_art(const char* why)
{
    if (art_keep_.key || art_keep_.pend)
        log_event("funeos: qp art free %s\n", why);
    art_keep_ = ArtKeep<Canvas::T>();
}

bool Quickplay::focus_span(pos64& top, pos64& bottom) const
{
    if (focus_ < 0 || focus_ >= count())
        return false;
    const QpTile& t = tiles_v_[focus_];
    fx side = fx_div(fx_int(tile_px(focus_)), tok::u);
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
    if (!key_focus_ || !focus_span(top, bottom))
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
    if (!key_focus_) {
        clamp_focus_to_view();
        return;
    }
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
    key_focus_ = true;
    if (to == focus_) {
        if (visible_pos() != scroll_.target())
            ensure_visible(now, ms(tok::motion_scroll));
        return;
    }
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
    pos64 off = scroll_.aim(), top = tile_top(focus_);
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
        if (key_focus_)
            ensure_visible(now, ms(tok::motion_scroll));
    }
    bool fl = scroll_.flinging() || scroll_.following();
    bool moved = scroll_.step(now);
    if (fl)
        clamp_focus_to_view();
    return moved;
}

bool Quickplay::others_moving() const { return scroll_.moving() || drag_ || retry_; }

bool Quickplay::tile_moving(int64_t now) const { return press_.stale(now); }

bool Quickplay::animating(int64_t now) const { return others_moving() || tile_moving(now); }

Rect Quickplay::press_damage() const
{
    Rect d;
    if (others_moving())
        return d;
    int out = 1 + frame_reach();
    for (int item : {press_.on.item, press_.back.item})
        if (item >= 0 && item < count())
            d = d.unite(tile_rect(item, scroll_.pos()).grow(out));
    if (unmark_ >= 0 && unmark_ < count()) {
        Scope scope(Fit::Kept, "qp");
        d = d.unite(tile_rect(unmark_, scroll_.pos()).grow(std::max(out, 1 + px(tok::focus_border))));
    }
    return d;
}

int Quickplay::frame_reach() const
{
    Scope scope(Fit::Kept, "qp");
    return tile_glow_reach();
}

Quickplay::Act Quickplay::event(const Event& in, int64_t now)
{
    Scope scope(Fit::Kept, "qp");
    Event e = scoped(in);
    slop_quiet_ = false;
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        move(e.kind == Ev::KnobCw ? 1 : -1, now);
        return Act::None;
    case Ev::KnobSelect:
        key_focus_ = true;
        return focused() ? Act::Play : Act::None;
    case Ev::TouchDown: {
        drop_key_focus();
        bool caught = scroll_.grab(e.ms);
        down_ = true;
        drag_ = false;
        down_x_ = e.x;
        down_y_ = e.y;
        vel_.clear();
        vel_.add(e.ms, e.y);
        start_.press(e.x, e.y, e.ms, caught);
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
        DragStart::Step step = start_.move(e.x, e.y, e.ms, drag_);
        if (step == DragStart::Step::Wait) {
            slop_quiet_ = down_tile_ >= 0;
            return Act::None;
        }
        if (step != DragStart::Step::Follow) {
            press_.slop_cancel(now);
            if (step == DragStart::Step::Aside) {
                if (drag_)
                    scroll_.end_drag();
                down_ = drag_ = false;
                return Act::None;
            }
            drag_ = true;
            scroll_.begin(start_.y(), start_.ms());
            if (step == DragStart::Step::Start)
                return Act::None;
        }
        scroll_.drag(e.y, e.ms);
        clamp_focus_to_view();
        return Act::None;
    }
    case Ev::TouchUp: {
        if (!down_)
            return Act::None;
        down_ = false;
        vel_.add(e.ms, e.y);
        if (drag_) {
            drag_ = false;
            if (start_.stops())
                scroll_.end_drag();
            else
                scroll_.release(now, vel_);
            clamp_focus_to_view();
            return Act::None;
        }
        int64_t dx = (int64_t)e.x - down_x_, dy = (int64_t)e.y - down_y_;
        int64_t slop = std_u(tok::touchSlop);
        if (dx * dx + dy * dy > slop * slop || down_tile_ < 0) {
            press_.slop_cancel(now);
            return Act::None;
        }
        press_.tap(now);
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

bool Quickplay::tile_lands(int i, const TileCache::LandedList& l) const
{
    const QpTile& t = tiles_v_[i];
    int side = tile_px(i);
    if (t.section == kPlayingSection) {
        int th = nearest_thumb(side);
        if (!t.service.empty())
            return tiles_.lands_service(l, t.service, t.art, th);
        return t.index != kNone && tiles_.lands_track(l, t.index, th);
    }
    if (t.svc)
        return tiles_.lands_service(l, t.service, t.art, side);
    if (t.kind == Kind::Song)
        return tiles_.lands_track(l, t.index, side);
    return t.album != kNone && tiles_.lands_album(l, t.album, side);
}

bool Quickplay::shows_landed(const TileCache::LandedList& l) const
{
    Scope scope(Fit::Kept, "qp");
    if (waiting_)
        return false;
    if (l.all)
        return true;
    if (!l.n)
        return false;
    for (int i = 0; i < count(); i++)
        if (tile_lands(i, l))
            return true;
    return false;
}

bool Quickplay::page_lands(int top, int rows, const TileCache::LandedList& l) const
{
    Scope scope(Fit::Kept, "qp");
    for (int i = 0; !waiting_ && i < count(); i++) {
        int side = tile_px(i), y = px64((pos64)tile_top(i)) - top;
        if (y < rows && y + side > 0 && tile_lands(i, l))
            return true;
    }
    return false;
}

bool Quickplay::page_shows_art(int top, int rows, const std::string& id, const std::string& ref) const
{
    Scope scope(Fit::Kept, "qp");
    for (int i = 0; !waiting_ && !ref.empty() && i < count(); i++) {
        const QpTile& t = tiles_v_[i];
        int side = tile_px(i), y = px64((pos64)tile_top(i)) - top;
        if (y < rows && y + side > 0 && (t.svc || t.section == kPlayingSection) && t.service == id && t.art == ref)
            return true;
    }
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
        out = artist_songs(*snap_, artists_.get(), t.index);
    }
    return !out.empty();
}

}
