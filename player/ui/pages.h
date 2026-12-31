#pragma once
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../lib/playlists.h"
#include "detail.h"
#include "favorites.h"

namespace fd {

constexpr const char* kListUnreadable = "unreadable";

std::string songs_label(size_t n);

class PlaylistRows : public ListModel {
public:
    const Player* player = nullptr;
    const Favorites* favs = nullptr;
    int count() const override { return new_row() + 1 + (int)order_.size(); }
    int new_row() const { return favs ? 2 : 1; }
    size_t listed() const { return order_.size(); }
    const Playlist* list(int row) const;
    const UnreadList* unread(int row) const;
    void take(std::shared_ptr<const PlaylistSet> p);
    void fill(int row, Row& out) const override;
    uint64_t key(int row, int) const override;
    bool find(uint64_t key, int& row, int& col) const override;
    void replace(ListView& v, const ListModel* m, std::shared_ptr<const PlaylistSet> p, int64_t now);
    void forget() { held_ = gap_ = 0; }
    void follow(const std::string& from, const std::string& to);
    void made(const std::string& source);

private:
    long slot(int row) const;

    std::shared_ptr<const PlaylistSet> set_;
    std::vector<int32_t> order_;
    uint64_t held_ = 0, gap_ = 0, from_ = 0, to_ = 0;
};

class PlaylistsPage : public DetailPage {
public:
    static constexpr bool kRestFrame = true;
    const Chrome& chrome() const { return chrome_; }
    PlaylistsPage(Fonts& f, TileCache& t, GlyphCache& g) : DetailPage(f, t, g) {}
    bool rows_local() const override { return true; }
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    void start();
    void open(std::shared_ptr<const Snapshot> s, std::shared_ptr<const PlaylistSet> p, const Player* pl, int64_t now);
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now) override;
    void set_playlists(std::shared_ptr<const PlaylistSet> p, int64_t now);
    void follow(const std::string& from, const std::string& to) { rows_.follow(from, to); }
    void made(const std::string& source) { rows_.made(source); }
    void set_favorites(const Favorites* f) { rows_.favs = f; }
    void sync(int64_t now);
    bool stale() const
    {
        return (rows_.player && (rows_.player->slots() != slots_ || rows_.player->origin() != origin_)) ||
               (rows_.favs && rows_.favs->rev() != fav_rev_);
    }
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false) override;
    Act event(const Event& e, int64_t now) override;
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const override;
    ListView& pane() override { return list_; }
    const ListView& pane() const override { return list_; }
    bool page_moving(int64_t now) const override { return chrome_.moving(now); }
    bool on_now_playing() const { return list_.focus_row() == 0; }
    bool new_list_row(int row) const { return row == rows_.new_row(); }
    bool on_new_list() const { return new_list_row(list_.focus_row()); }
    const std::string& shown_count() const { return shown_count_; }
    const Playlist* focused() const;
    const UnreadList* focused_unread() const { return rows_.unread(list_.focus_row()); }

protected:
    void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered) override;
    Rect content_rect() const override;

private:
    std::string count_text() const;
    void draw_count(Canvas& c);

    Chrome chrome_;
    PlaylistRows rows_;
    ListView list_;
    uint32_t slots_ = 0, fav_rev_ = 0;
    std::string origin_;
    std::string shown_count_;
};

class ListPage : public DetailPage {
public:
    static constexpr bool kRestFrame = true;
    const Chrome& chrome() const { return chrome_; }
    ListPage(Fonts& f, TileCache& t, GlyphCache& g) : DetailPage(f, t, g) {}
    bool rows_local() const override { return true; }
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    void start();
    void open(std::shared_ptr<const Snapshot> s, const Playlist& p, bool counted, int64_t now);
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now) override;
    void refresh(const Playlist* p, bool counted, int64_t now, bool unreadable = false, bool keep = false);
    void rename(const std::string& source, const std::string& name);
    const std::string& source() const { return source_; }
    const std::string& name() const { return name_; }
    bool writable() const { return writable_; }
    int rows() const { return rows_.count(); }
    void set_player(const Player* p) { rows_.player = p; }
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false) override;
    Act event(const Event& e, int64_t now) override;
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const override;
    ListView& pane() override { return list_; }
    const ListView& pane() const override { return list_; }
    bool page_moving(int64_t now) const override { return chrome_.moving(now); }
    bool row_target(uint32_t& row, uint32_t& track) const;
    const std::string& shown_count() const { return shown_count_; }

protected:
    void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered) override;
    Rect content_rect() const override;

private:
    void draw_count(Canvas& c);

    Chrome chrome_;
    std::string name_, source_;
    bool writable_ = false, unreadable_ = false;
    uint64_t held_ = 0;
    int held_row_ = -1;
    TrackRows rows_;
    ListView list_;
    std::string count_text() const;

    std::string shown_count_, tail_;
};

struct HistorySvc {
    uint64_t id = 0;
    std::string title, artist;
};

class HistoryRows : public ListModel {
public:
    std::shared_ptr<const Snapshot> s;
    std::vector<uint32_t> items;
    std::vector<HistorySvc> svc;
    std::vector<uint8_t> book;
    bool albums = false;
    bool album_at(int row) const { return albums || (row >= 0 && row < (int)book.size() && book[(size_t)row]); }
    const Player* player = nullptr;
    const Playing* lit = nullptr;
    int count() const override { return (int)items.size(); }
    void fill(int row, Row& out) const override;
    uint64_t key(int row, int) const override;
    bool find(uint64_t key, int& row, int& col) const override;
};

class HistoryPage : public DetailPage {
public:
    static constexpr bool kRestFrame = true;
    HistoryPage(Fonts& f, TileCache& t, GlyphCache& g) : DetailPage(f, t, g) {}
    bool rows_local() const override { return true; }
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    const Chrome& chrome() const { return chrome_; }
    void start();
    void open(std::shared_ptr<const Snapshot> s, const Marks* m, const std::vector<uint32_t>& newest, int64_t now,
              const SvcRecent& svc = {});
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now) override;
    void set_keys(std::shared_ptr<const KeyTable> k) { keys_ = std::move(k); }
    void refresh(const Marks* m, const std::vector<uint32_t>& newest, int64_t now, const SvcRecent& svc = {});
    bool stale(const Marks* m, uint64_t svc = 0) const { return m && (m->rev() != rev_ || svc != svc_rev_); }
    void set_player(const Player* p)
    {
        rows_[0].player = p;
        lit_.update(p, snap_, nullptr);
    }
    void playing_changed() override
    {
        lit_.update(rows_[0].player, snap_, nullptr);
        panes_[0].invalidate();
        panes_[1].invalidate();
        dirty_ = true;
    }
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false) override;
    Act event(const Event& e, int64_t now) override;
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const override;
    void set_bottom(fx b) override
    {
        for (ListView& p : panes_)
            p.set_bottom(b);
        dirty_ = true;
    }
    ListView& pane() override { return panes_[pivot_]; }
    const ListView& pane() const override { return panes_[pivot_]; }
    void cancel_touch() override
    {
        DetailPage::cancel_touch();
        for (ListView& p : panes_)
            for (int k = 0; k < 2; k++)
                p.glow_at(k).clear();
    }
    bool page_moving(int64_t now) const override { return motion_.active(now) || chrome_.moving(now); }
    bool pane_moving(int64_t now) const override { return motion_.active(now); }
    bool idle(int64_t now) const override { return DetailPage::idle(now) && !motion_.active(now) && !chrome_.moving(now); }
    bool still(int64_t now) const override
    {
        return DetailPage::still(now) && !motion_.active(now) && !chrome_.moving(now);
    }
    bool held(int64_t now, HeldRows* out) const override
    {
        return DetailPage::held(now, out) && !motion_.active(now) && !chrome_.moving(now);
    }
    int pivot() const { return pivot_; }
    void set_pivot(int p);
    void switch_pivot(int p, int64_t now, int dir = 0);
    void land(bool kept = false);
    void set_scratch(Surface s, Surface leave = {})
    {
        scratch_ = s;
        motion_.set_panes(s, leave);
    }
    void pivot_prepare(int64_t now);
    void keep_leave(int64_t now);
    void pivot_drop() { land(); }
    void unpress_focus(int64_t now) { pane().unpress_focus(now); }
    void drop_unpress()
    {
        for (ListView& p : panes_)
            p.drop_unpress();
    }
    uint64_t pane_stamp() const;
    uint64_t pane_version() const;
    bool pane_live(int64_t now) const
    {
        (void)now;
        return false;
    }
    int pivot_rows(int64_t now, Rect* out, int cap) const;
    Thumb pivot_tick(int64_t now);
    PaneGround pivot_ground() const { return PaneGround::page(ui_scheme()); }
    PivotMotion& pivot_motion() { return motion_; }
    Rect pane_area() const { return content_rect(); }
    bool row_target(Kind& k, uint32_t& index) const;
    bool svc_target(uint64_t& id) const;
#if FD_DEVCTL
    bool remote_row(int row, uint64_t& id) const;
#endif
    void reset_presses() override
    {
        panes_[0].reset_presses();
        panes_[1].reset_presses();
    }
    bool presses_rest(int64_t now) const override
    {
        return panes_[0].presses().rest(now) && panes_[1].presses().rest(now);
    }

protected:
    void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered) override;
    Rect content_rect() const override;
    Thumb thumb(int64_t now) override { return motion_.thumb(from_thumb_, DetailPage::thumb(now), now); }

private:
    void load(const Marks* m, const std::vector<uint32_t>& newest, const SvcRecent& svc);
    void draw_motion(Canvas& c, int64_t now);
    void pivot_band(int64_t now);
    void leave(int64_t now);

    Chrome chrome_;
    PivotMotion motion_;
    Surface scratch_;
    Playing lit_{false};
    HistoryRows rows_[2];
    ListView panes_[2];
    int pivot_ = 0, from_pivot_ = 0;
    uint32_t rev_ = 0, ids_gen_ = 0;
    uint64_t svc_rev_ = 0;
    std::vector<uint32_t> newest_;
    std::shared_ptr<const KeyTable> keys_;
    std::vector<std::pair<uint64_t, uint32_t>> ids_;
};

}
