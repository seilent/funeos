#include "pages.h"

#include <algorithm>
#include <utility>

#include "../lib/util.h"
#include "accent.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr size_t kRows = (size_t)(tok::history_rows >> kFxBits);
constexpr uint64_t kNewRow = 8;

}

std::string songs_label(size_t n) { return std::to_string(n) + (n == 1 ? " song" : " songs"); }

void PlaylistRows::fill(int row, Row& out) const
{
    out.kind = Row::Item;
    out.bold = true;
    out.collection = true;
    if (row == 0) {
        out.primary = "now playing";
        out.secondary = songs_label(player ? player->slots() : 0);
        return;
    }
    if (row == new_row()) {
        out.primary = "new playlist";
        out.secondary = "hold a song to add it";
        return;
    }
    const Playlist* p = list(row);
    const UnreadList* u = p ? nullptr : unread(row);
    const std::string* src = p ? &p->source : u ? &u->source : nullptr;
    bool bad = u || (favs && row == 1 && favs->unreadable());
    out.primary = p ? p->name : u ? u->name : "";
    bool bare = favs && row == 1 && favs->ready() && p->tracks.empty() && !p->skipped;
    out.secondary = bad    ? kListUnreadable
                    : bare ? "tap the heart on now playing"
                    : p    ? songs_label(p->tracks.size()) + list_tail(*p, set_ && set_->counted)
                           : songs_label(0);
    if (src && !bad && set_ && list_twin(*set_, *src, out.primary))
        out.secondary += ", internal storage";
    out.accent = src && player && !player->empty() && !player->origin().empty() &&
                 m3u_fold(*src) == m3u_fold(player->origin());
}

long PlaylistRows::slot(int row) const
{
    if (row <= new_row())
        return -1;
    size_t i = (size_t)(row - new_row() - 1);
    return set_ && i < order_.size() ? (long)i : -1;
}

const Playlist* PlaylistRows::list(int row) const
{
    if (favs && row == 1)
        return &favs->list();
    long i = slot(row);
    return i >= 0 && order_[(size_t)i] >= 0 ? &set_->lists[(size_t)order_[(size_t)i]] : nullptr;
}

const UnreadList* PlaylistRows::unread(int row) const
{
    long i = slot(row);
    return i >= 0 && order_[(size_t)i] < 0 ? &set_->unread[(size_t)(-order_[(size_t)i] - 1)] : nullptr;
}

void PlaylistRows::take(std::shared_ptr<const PlaylistSet> p)
{
    set_ = std::move(p);
    order_.clear();
    if (!set_)
        return;
    const std::vector<Playlist>& l = set_->lists;
    const std::vector<UnreadList>& u = set_->unread;
    order_.reserve(l.size() + u.size());
    size_t i = 0, k = 0;
    while (i < l.size() || k < u.size())
        if (k == u.size() || (i < l.size() && list_before(l[i], u[k])))
            order_.push_back((int32_t)i++);
        else
            order_.push_back(-(int32_t)++k);
}

void PlaylistRows::replace(ListView& v, const ListModel* m, std::shared_ptr<const PlaylistSet> p, int64_t now)
{
    uint64_t key = v.focus_key();
    if (p && held_ && key == gap_)
        key = held_;
    if (from_ && key == from_)
        key = to_;
    from_ = to_ = 0;
    held_ = p ? 0 : set_ ? key : held_;
    take(std::move(p));
    v.reset_model(m, now, key);
    gap_ = v.focus_key();
}

void PlaylistRows::follow(const std::string& from, const std::string& to)
{
    from_ = hash64(from) | 2;
    to_ = hash64(to) | 2;
}

void PlaylistRows::made(const std::string& source)
{
    from_ = kNewRow;
    to_ = hash64(source) | 2;
}

uint64_t PlaylistRows::key(int row, int) const
{
    if (row == 0)
        return 1;
    if (favs && row == 1)
        return 4;
    if (row == new_row())
        return kNewRow;
    const Playlist* p = list(row);
    const UnreadList* u = p ? nullptr : unread(row);
    return p ? hash64(p->source) | 2 : u ? hash64(u->source) | 2 : 0;
}

bool PlaylistRows::find(uint64_t k, int& row, int& col) const
{
    for (int r = 0; r < count(); r++)
        if (key(r, 0) == k) {
            row = r;
            col = 0;
            return true;
        }
    return false;
}

void PlaylistsPage::start()
{
    chrome_.measure(fonts_, "playlists", {});
    list_.set_fonts(&fonts_);
    list_.attach(&rows_, tok::rowCollection, tok::queueRowsTop, content_bottom());
    list_.press_rows = true;
}

std::string PlaylistsPage::count_text() const
{
    size_t n = rows_.listed();
    return std::to_string(n) + (n == 1 ? " playlist" : " playlists");
}

void PlaylistsPage::open(std::shared_ptr<const Snapshot> s, std::shared_ptr<const PlaylistSet> p, const Player* pl,
                         int64_t now)
{
    snap_ = std::move(s);
    rows_.take(std::move(p));
    rows_.forget();
    rows_.player = pl;
    slots_ = pl ? pl->slots() : 0;
    origin_ = pl ? pl->origin() : std::string();
    fav_rev_ = rows_.favs ? rows_.favs->rev() : 0;
    list_.reset_model(&rows_, now, 0);
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    shown_count_ = count_text();
    dirty_ = true;
}

void PlaylistsPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    snap_ = std::move(s);
    list_.reset_model(&rows_, now);
    dirty_ = true;
}

void PlaylistsPage::set_playlists(std::shared_ptr<const PlaylistSet> p, int64_t now)
{
    rows_.replace(list_, &rows_, std::move(p), now);
    shown_count_ = count_text();
    dirty_ = true;
}

void PlaylistsPage::sync(int64_t now)
{
    if (!stale())
        return;
    slots_ = rows_.player ? rows_.player->slots() : 0;
    origin_ = rows_.player ? rows_.player->origin() : std::string();
    fav_rev_ = rows_.favs ? rows_.favs->rev() : 0;
    list_.reset_model(&rows_, now);
    dirty_ = true;
}

const Playlist* PlaylistsPage::focused() const
{
    return rows_.list(list_.focus_row());
}

Rect PlaylistsPage::content_rect() const { return {0, px(tok::queueRowsTop), kPortraitW, px(content_bottom())}; }

void PlaylistsPage::draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered)
{
    page_ground(c, content_rect(), ui_scheme());
    if (!status_.empty()) {
        draw_card_status(c, list_);
        return;
    }
    list_.settle_view();
    for (int r = list_.first_visible(); r <= list_.last_visible(); r++) {
        int top = list_.row_px(r);
        Row& row = list_.slot(r);
        fx a = list_.row_alpha(r, now, tok::type_listPlaylist_alpha, tok::type_listPlaylist_alphaDim);
        if (!draw_list_row(c, fonts_, &glyphs_, row, top, a, !hide_focus && r == list_.focus_row(),
                           list_.glow(r, now), now, !hide_focus && !covered))
            retry_ = true;
    }
}

void PlaylistsPage::draw_count(Canvas& c)
{
    if (!status_.empty())
        return;
    PageInk ink(c, InkRole::Sub, kPgNumber);
    if (!fonts_.draw(c, role::listCount.style(), shown_count_.c_str(), to64(tok::hubEdge), px(tok::page_countBaseline),
                     kWhite, alpha256(role::listCount.alpha)))
        retry_ = true;
}

void PlaylistsPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered)
{
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    draw_count(c);
    c.set_clip(content_rect());
    draw_content(c, now, hide_focus, covered);
    paint_thumb(c, now);
    c.set_clip(kScreen);
    drawn_off_ = list_.offset();
    c.set_clip(kScreen);
    drawn_at_ = now;
    dirty_ = retry_;
}

bool PlaylistsPage::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    const Playlist* p = focused();
    tracks = p ? p->tracks : std::vector<uint32_t>{};
    start = 0;
    return !tracks.empty();
}

DetailPage::Act PlaylistsPage::event(const Event& e, int64_t now)
{
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        list_.move(e.kind == Ev::KnobCw ? 1 : -1, now);
        return Act::None;
    case Ev::KnobSelect:
        return Act::Play;
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = e.y >= tok::queueRowsTop;
        if (touch_list_) {
            int row;
            list_touch(e, now, row);
        }
        return Act::None;
    case Ev::TouchMove:
        if (touch_list_) {
            int row;
            list_touch(e, now, row);
        }
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        if (touch_list_) {
            touch_list_ = false;
            int row;
            list_touch(e, now, row);
            return row >= 0 ? Act::Play : Act::None;
        }
        if (touch_tap(touch_x_, touch_y_, e.x, e.y) && chrome_.header_hit(touch_x_, touch_y_))
            return Act::Back;
        return Act::None;
    }
    default:
        return Act::None;
    }
}

void ListPage::start()
{
    list_.set_fonts(&fonts_);
    list_.attach(&rows_, sz().rowHeight, tok::queueRowsTop, content_bottom());
    list_.press_rows = true;
}

void ListPage::open(std::shared_ptr<const Snapshot> s, const Playlist& p, bool counted, int64_t now)
{
    snap_ = s;
    rows_.s = std::move(s);
    rows_.tracks = p.tracks;
    name_ = p.name;
    source_ = p.source;
    writable_ = writable_list(p.source) || m3u_fold(p.source) == m3u_fold(kFavoritesFile);
    held_ = 0;
    unreadable_ = false;
    chrome_.measure(fonts_, name_.c_str(), {});
    list_.reset_model(&rows_, now, 0);
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    tail_ = list_tail(p, counted);
    shown_count_ = count_text();
    dirty_ = true;
}

std::string ListPage::count_text() const
{
    return unreadable_ ? kListUnreadable : songs_label(rows_.tracks.size()) + (rows_.tracks.empty() ? "" : tail_);
}

void ListPage::rename(const std::string& source, const std::string& name)
{
    source_ = source;
    name_ = name;
    chrome_.measure(fonts_, name_.c_str(), {});
    text_changed();
}

void ListPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    if (!held_ || held_row_ != list_.focus_row())
        held_ = list_.focus_key();
    snap_ = s;
    rows_.s = std::move(s);
    uint32_t n = snap_ ? snap_->tracks() : 0;
    rows_.tracks.erase(std::remove_if(rows_.tracks.begin(), rows_.tracks.end(), [n](uint32_t t) { return t >= n; }),
                       rows_.tracks.end());
    shown_count_ = count_text();
    list_.reset_model(&rows_, now);
    held_row_ = list_.focus_row();
    dirty_ = true;
}

void ListPage::refresh(const Playlist* p, bool counted, int64_t now, bool unreadable, bool keep)
{
    std::vector<uint32_t> next = p && !unreadable ? p->tracks : std::vector<uint32_t>{};
    uint64_t held = std::exchange(held_, 0);
    std::string tail = p ? list_tail(*p, counted) : std::string();
    if (std::exchange(tail_, tail) != tail && next == rows_.tracks && unreadable == unreadable_) {
        shown_count_ = count_text();
        dirty_ = true;
    }
    if (next == rows_.tracks && unreadable == unreadable_)
        return;
    unreadable_ = unreadable;
    int focus = list_.focus_row();
    uint64_t key = !keep ? 0 : !held ? list_.focus_key() : held_row_ == focus ? held : 0;
    rows_.tracks = std::move(next);
    list_.reset_model(&rows_, now, key);
    if (!key || list_.focus_key() != key) {
        if (rows_.count())
            list_.set_focus(std::clamp(focus, 0, rows_.count() - 1), 0, now, false);
        list_.ensure_visible(now);
    }
    shown_count_ = count_text();
    dirty_ = true;
}

bool ListPage::row_target(uint32_t& row, uint32_t& track) const
{
    int r = list_.focus_row();
    if (r < 0 || r >= rows_.count())
        return false;
    row = (uint32_t)r;
    track = rows_.tracks[(size_t)r];
    return true;
}

Rect ListPage::content_rect() const { return {0, px(tok::queueRowsTop), kPortraitW, px(content_bottom())}; }

void ListPage::draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered)
{
    page_ground(c, content_rect(), ui_scheme());
    if (rows_.count() == 0) {
        if (ready_ && !unreadable_)
            draw_line(c, list_.top(), "nothing here", list_.paint_dy());
        return;
    }
    list_.settle_view();
    for (int r = list_.first_visible(); r <= list_.last_visible(); r++) {
        int top = list_.row_px(r);
        Row& row = list_.slot(r);
        fx a = list_.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim);
        if (!draw_list_row(c, fonts_, &glyphs_, row, top, a, false, list_.glow(r, now), now,
                           !hide_focus && !covered))
            retry_ = true;
    }
}

void ListPage::draw_count(Canvas& c)
{
    if (ready_ && rows_.count() == 0 && !unreadable_)
        return;
    PageInk ink(c, InkRole::Sub, kPgNumber);
    if (!fonts_.draw(c, role::listCount.style(), shown_count_.c_str(), to64(tok::hubEdge), px(tok::page_countBaseline),
                     kWhite, alpha256(role::listCount.alpha)))
        retry_ = true;
}

void ListPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered)
{
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    draw_count(c);
    c.set_clip(content_rect());
    draw_content(c, now, hide_focus, covered);
    paint_thumb(c, now);
    c.set_clip(kScreen);
    drawn_off_ = list_.offset();
    c.set_clip(kScreen);
    drawn_at_ = now;
    dirty_ = retry_;
}

bool ListPage::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    tracks = rows_.tracks;
    start = (uint32_t)std::max(0, list_.focus_row());
    return !tracks.empty() && start < tracks.size();
}

DetailPage::Act ListPage::event(const Event& e, int64_t now)
{
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        list_.move(e.kind == Ev::KnobCw ? 1 : -1, now);
        return Act::None;
    case Ev::KnobSelect:
        return rows_.count() ? Act::Play : Act::None;
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = e.y >= tok::queueRowsTop;
        if (touch_list_) {
            int row;
            list_touch(e, now, row);
        }
        return Act::None;
    case Ev::TouchMove:
        if (touch_list_) {
            int row;
            list_touch(e, now, row);
        }
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        if (touch_list_) {
            touch_list_ = false;
            int row;
            list_touch(e, now, row);
            return row >= 0 ? Act::Play : Act::None;
        }
        if (touch_tap(touch_x_, touch_y_, e.x, e.y) && chrome_.header_hit(touch_x_, touch_y_))
            return Act::Back;
        return Act::None;
    }
    default:
        return Act::None;
    }
}

void HistoryRows::fill(int row, Row& out) const
{
    if (row < 0 || row >= count())
        return;
    out.kind = Row::Item;
    uint32_t i = items[(size_t)row];
    if (remote_track(i)) {
        const HistorySvc& v = svc[i - kRemoteBase];
        const TrackView* now = player ? player->remote().get(player->track()) : nullptr;
        uint64_t key = 0;
        out.primary = v.title;
        out.secondary = v.artist;
        out.accent = now && ((now->kind == RemoteKind::Service && svc_path_key(now->service, now->path, key) &&
                              svc_history_id(svc_track_path(now->service, key)) == v.id) ||
                             (now->kind == RemoteKind::Phone && svc_history_id(now->path) == v.id));
        return;
    }
    if (!s)
        return;
    if (album_at(row)) {
        out.primary = s->str(s->album(i).title);
        out.secondary = s->str(s->album(i).artist);
        out.accent = lit && lit->album(i);
    } else {
        out.primary = s->str(s->track(i).title);
        out.secondary = s->str(s->track(i).artist);
        out.accent = player && player->track() == i;
    }
}

uint64_t HistoryRows::key(int row, int) const
{
    uint32_t i = items[(size_t)row];
    if (remote_track(i))
        return svc[i - kRemoteBase].id >> 1;
    return (album_at(row) ? album_key(*s, i) : s->track(i).id) >> 1;
}

bool HistoryRows::find(uint64_t k, int& row, int& col) const
{
    for (int r = 0; r < count(); r++)
        if (key(r, 0) == k) {
            row = r;
            col = 0;
            return true;
        }
    return false;
}

void HistoryPage::start()
{
    chrome_.measure(fonts_, "history", {"recent", "new"});
    rows_[1].albums = true;
    rows_[0].lit = rows_[1].lit = &lit_;
    for (int i = 0; i < 2; i++) {
        panes_[i].set_fonts(&fonts_);
        panes_[i].attach(&rows_[i], sz().rowHeight, tok::page_contentTop, content_bottom());
        panes_[i].press_rows = true;
    }
}

void HistoryPage::load(const Marks* m, const std::vector<uint32_t>& newest, const SvcRecent& svc)
{
    newest_ = newest;
    rev_ = m ? m->rev() : 0;
    svc_rev_ = svc.rev;
    for (HistoryRows& r : rows_) {
        r.s = snap_;
        r.items.clear();
        r.svc.clear();
        r.book.clear();
    }
    if (!snap_)
        return;
    if (m && !m->history().empty()) {
        const KeyTable* keys = keys_ && keys_->of(snap_) ? keys_.get() : nullptr;
        if (!keys && ids_gen_ != snap_->gen()) {
            ids_.resize(snap_->tracks());
            for (uint32_t i = 0; i < snap_->tracks(); i++)
                ids_[i] = {snap_->track(i).id, i};
            std::sort(ids_.begin(), ids_.end());
            ids_gen_ = snap_->gen();
        }
        auto find = [&](uint64_t id) {
            if (keys)
                return keys->track(id);
            auto it = std::lower_bound(ids_.begin(), ids_.end(), std::make_pair(id, 0u));
            return it != ids_.end() && it->first == id ? it->second : kNone;
        };
        size_t at = 0;
        std::vector<uint32_t> books;
        for (uint64_t id : m->history()) {
            if (rows_[0].items.size() >= kRows)
                break;
            bool near = at++ < kSvcHistoryIds;
            uint32_t i = find(id);
            if (i != kNone) {
                const LibTrack& t = snap_->track(i);
                bool book = lib_book(snap_.get(), t.album);
                if (book && std::find(books.begin(), books.end(), t.album) != books.end())
                    continue;
                if (book)
                    books.push_back(t.album);
                rows_[0].items.push_back(book ? t.album : i);
                rows_[0].book.push_back(book);
                continue;
            }
            const TrackView* v = near && svc.view ? svc.view(id) : nullptr;
            if (v) {
                rows_[0].items.push_back(kRemoteBase + (uint32_t)rows_[0].svc.size());
                rows_[0].svc.push_back({id, v->title, v->artist});
                rows_[0].book.push_back(0);
            }
        }
    }
    for (uint32_t a : newest)
        if (a < snap_->albums() && rows_[1].items.size() < kRows)
            rows_[1].items.push_back(a);
}

void HistoryPage::open(std::shared_ptr<const Snapshot> s, const Marks* m, const std::vector<uint32_t>& newest,
                       int64_t now, const SvcRecent& svc)
{
    snap_ = std::move(s);
    load(m, newest, svc);
    lit_.update(rows_[0].player, snap_, nullptr);
    for (int i = 0; i < 2; i++) {
        panes_[i].reset_model(&rows_[i], now, 0);
        panes_[i].set_focus(0, 0, now, false);
        panes_[i].scroll().set(0);
    }
    pivot_ = 0;
    motion_.end();
    chrome_.set_active(0);
    touch_down_ = touch_list_ = false;
    dirty_ = true;
}

void HistoryPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    snap_ = std::move(s);
    std::vector<std::pair<uint64_t, uint32_t>>().swap(ids_);
    ids_gen_ = 0;
    lit_.update(rows_[0].player, snap_, nullptr);
    for (int i = 0; i < 2; i++) {
        rows_[i].s = snap_;
        rows_[i].items.clear();
        rows_[i].svc.clear();
        rows_[i].book.clear();
        panes_[i].reset_model(&rows_[i], now);
    }
    rev_ = 0;
    dirty_ = true;
}

void HistoryPage::refresh(const Marks* m, const std::vector<uint32_t>& newest, int64_t now, const SvcRecent& svc)
{
    uint64_t keys[2] = {panes_[0].focus_key(), panes_[1].focus_key()};
    load(m, newest, svc);
    for (int i = 0; i < 2; i++)
        panes_[i].reset_model(&rows_[i], now, keys[i]);
    dirty_ = true;
}

void HistoryPage::switch_pivot(int p, int64_t now, int dir)
{
    p = std::clamp(p, 0, 1);
    if (p == pivot_)
        return;
    if (!scratch_.px) {
        set_pivot(p);
        fade_.show(now);
        return;
    }
    bool ready = motion_.prepared(pane_stamp());
    land();
    pane().reset_presses();
    if (!ready)
        leave(now);
    else
        from_thumb_ = thumb(now);
    if (dir == 0)
        dir = loop_dir(pivot_, p, 2);
    panes_[pivot_].scroll().land();
    pivot_ = p;
    fade_.show(now);
    chrome_.switch_to(p, now, dir);
    motion_.begin(now, dir);
    dirty_ = true;
}

void HistoryPage::leave(int64_t now)
{
    Canvas sc(motion_.out());
    sc.set_clip(content_rect());
    fonts_.begin_frame(-1);
    draw_content(sc, now, false, false);
    fonts_.begin_frame(kGlyphCap);
    keep_leave(now);
}

void HistoryPage::keep_leave(int64_t now)
{
    from_pivot_ = pivot_;
    from_thumb_ = thumb(now);
    motion_.prepare(pane_stamp());
}

void HistoryPage::pivot_prepare(int64_t now)
{
    if (scratch_.px && !motion_.active(now) && !motion_.prepared(pane_stamp()))
        leave(now);
}

uint64_t HistoryPage::pane_stamp() const
{
    const ListView& p = panes_[pivot_];
    return stamp_mix({p.gen(), (uint64_t)pivot_, (uint64_t)p.offset(), (uint64_t)scheme_gen()});
}

void HistoryPage::land(bool kept)
{
    motion_.end();
    chrome_.land();
    dirty_ = dirty_ || !kept;
}

void HistoryPage::set_pivot(int p)
{
    p = std::clamp(p, 0, 1);
    if (p == pivot_)
        return;
    motion_.end();
    panes_[pivot_].scroll().land();
    pivot_ = p;
    chrome_.set_active(p);
    dirty_ = true;
}

void HistoryPage::pivot_band(int64_t now)
{
    Rect area = content_rect();
    Rect band = motion_.in_band(area, now, pane_stamp());
    if (!band.empty()) {
        Canvas sc(motion_.in());
        sc.set_clip(band);
        bool keep = retry_;
        retry_ = false;
        uint32_t owed = fonts_.owed_epoch();
        fonts_.begin_frame(-1);
        draw_content(sc, now, false, false);
        fonts_.begin_frame(kGlyphCap);
        motion_.band_done(band, area, !retry_ && fonts_.owed_epoch() == owed);
        retry_ = keep || retry_;
    }
}

void HistoryPage::draw_motion(Canvas& c, int64_t now)
{
    pivot_band(now);
    Rect area = content_rect();
    Rect keep = c.clip();
    c.set_clip(area.intersect(keep));
    page_ground(c, area, ui_scheme());
    Rect rs[PivotMotion::kRows];
    int n = pivot_rows(now, rs, PivotMotion::kRows);
    motion_.compose(c, area, rs, n, now, pivot_ground());
    c.set_clip(keep);
}

int HistoryPage::pivot_rows(int64_t now, Rect* out, int cap) const
{
    int n = 0;
    auto put = [&](Rect r) {
        if (n < cap)
            out[n++] = r;
    };
    Rect area = content_rect();
    const ListView& p = panes_[motion_.entering(now) ? pivot_ : from_pivot_];
    if (p.model() && p.model()->count())
        motion_.rows(area, p.top(), p, p.offset(), p.first_visible(), p.last_visible(), put);
    else if (!status_.empty() || ready_)
        motion_.rows(area, p.top(), p, 0, 0, 0, put);
    return n;
}

Thumb HistoryPage::pivot_tick(int64_t now)
{
    retry_ = false;
    pivot_band(now);
    thumb_ = thumb(now);
    drawn_off_ = pane().offset();
    drawn_at_ = now;
    dirty_ = (!motion_.take_serve() && dirty_) || retry_;
    return thumb_;
}

uint64_t HistoryPage::pane_version() const
{
    uint64_t h = stamp_mix({pane_stamp(), (uint64_t)(int64_t)pane().focus_row(), (uint64_t)ready_});
    return stamp_text(h, status_);
}

Rect HistoryPage::content_rect() const { return {0, px(tok::page_contentTop), kPortraitW, px(content_bottom())}; }

void HistoryPage::draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered)
{
    page_ground(c, content_rect(), ui_scheme());
    ListView& p = pane();
    int n = p.model() ? p.model()->count() : 0;
    if (!status_.empty()) {
        draw_card_status(c, p);
        return;
    }
    if (n == 0) {
        if (ready_)
            draw_line(c, p.top(), pivot_ == 0 ? "nothing played yet" : "nothing here", p.paint_dy());
        return;
    }
    p.settle_view();
    for (int r = p.first_visible(); r <= p.last_visible(); r++) {
        int top = p.row_px(r);
        Row& row = p.slot(r);
        fx a = p.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim);
        if (!draw_list_row(c, fonts_, &glyphs_, row, top, a, false, p.glow(r, now), now,
                           !hide_focus && !covered))
            retry_ = true;
    }
}

void HistoryPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered)
{
    bool was = retry_;
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    c.set_clip(kScreen);
    bool moving = motion_.active(now) || chrome_.repaints(now);
    Rect area = content_rect();
    c.set_clip(area);
    if (motion_.active(now) && !rest_)
        draw_motion(c, now);
    else
        draw_content(c, now, hide_focus, covered);
    if (twin_) {
        retry_ = was;
        c.set_clip(kScreen);
        return;
    }
    paint_thumb(c, now);
    c.set_clip(kScreen);
    drawn_off_ = pane().offset();
    drawn_at_ = now;
    dirty_ = retry_ || moving;
}

bool HistoryPage::row_target(Kind& k, uint32_t& index) const
{
    const ListView& p = panes_[pivot_];
    if (p.model()->count() == 0)
        return false;
    k = rows_[pivot_].album_at(p.focus_row()) ? Kind::Album : Kind::Song;
    index = rows_[pivot_].items[(size_t)p.focus_row()];
    return !remote_track(index);
}

bool HistoryPage::svc_target(uint64_t& id) const
{
    const ListView& p = panes_[pivot_];
    if (p.model()->count() == 0)
        return false;
    uint32_t i = rows_[pivot_].items[(size_t)p.focus_row()];
    if (!remote_track(i))
        return false;
    id = rows_[pivot_].svc[i - kRemoteBase].id;
    return true;
}

#if FD_DEVCTL
bool HistoryPage::remote_row(int row, uint64_t& id) const
{
    const HistoryRows& h = rows_[pivot_];
    if (row < 0 || row >= h.count())
        return false;
    uint32_t i = h.items[(size_t)row];
    if (!remote_track(i))
        return false;
    id = h.svc[i - kRemoteBase].id;
    return true;
}
#endif

bool HistoryPage::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    tracks.clear();
    start = 0;
    Kind k;
    uint32_t i;
    if (!snap_ || !row_target(k, i))
        return false;
    if (k == Kind::Song) {
        tracks.push_back(i);
    } else {
        const LibAlbum& a = snap_->album(i);
        for (uint32_t t = 0; t < a.count; t++)
            tracks.push_back(snap_->album_track(a.first + t));
    }
    return !tracks.empty();
}

DetailPage::Act HistoryPage::event(const Event& e, int64_t now)
{
    if (motion_.lands(e, now))
        land(motion_.kept());
    if (motion_.active(now)) {
        touch_list_ = touch_down_ = false;
        return Act::None;
    }
    ListView& p = pane();
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        p.move(e.kind == Ev::KnobCw ? 1 : -1, now);
        return Act::None;
    case Ev::KnobSelect:
        return p.model()->count() ? Act::Play : Act::None;
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = e.y >= tok::page_contentTop;
        if (touch_list_) {
            int row;
            list_touch(e, now, row);
        }
        return Act::None;
    case Ev::TouchMove:
        if (touch_list_) {
            int row;
            list_touch(e, now, row);
        }
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        if (touch_list_) {
            touch_list_ = false;
            int row;
            list_touch(e, now, row);
            return row >= 0 ? Act::Play : Act::None;
        }
        if (!touch_tap(touch_x_, touch_y_, e.x, e.y))
            return Act::None;
        int pv = chrome_.pivot_hit(touch_x_, touch_y_);
        if (pv >= 0) {
            if (pv == pivot_)
                to_top(now);
            else
                switch_pivot(pv, now, 1);
            return Act::None;
        }
        return chrome_.header_hit(touch_x_, touch_y_) ? Act::Back : Act::None;
    }
    default:
        return Act::None;
    }
}

}
