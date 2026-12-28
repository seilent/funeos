#pragma once
#include <cstdint>
#include <climits>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "detail.h"
#include "svcmodel.h"

namespace fd {

class SvcFeed {
public:
    static constexpr size_t kKeep = 3;
    static constexpr uint32_t kAllMax = 1000;

    void reset(const std::string& node, bool search, bool all = false, bool local = false);
    void reload();
    void want_all();
    bool fresh(uint32_t i) const;
    const std::string& node() const { return node_; }
    bool search() const { return search_; }
    bool local() const { return local_; }
    bool known() const { return known_; }
    uint32_t total() const { return total_; }
    SvcPageErr err() const { return err_; }
    bool loading() const { return !known_ && err_ == SvcPageErr::None && !node_.empty(); }
    const SvcRow* row(uint32_t i) const;
    std::vector<uint32_t> wants(uint32_t first, uint32_t last);
    void asked(uint32_t offset, uint32_t ask);
    bool answer(const SvcPageReply& r);
    bool waiting(uint32_t ask) const { return asks_.count(ask) != 0; }
    const std::map<uint32_t, std::vector<SvcRow>>& windows() const { return wins_; }
    bool all_of(SvcRowKind k) const;
    bool headed() const { return headed_; }
    bool mixed() const { return mixed_; }

private:
    bool covered(const std::set<uint32_t>& offs, uint32_t i, uint32_t& next) const;

    std::string node_;
    bool search_ = false, all_ = false, local_ = false, known_ = false, headed_ = false, mixed_ = false;
    uint32_t total_ = 0;
    SvcPageErr err_ = SvcPageErr::None;
    std::map<uint32_t, std::vector<SvcRow>> wins_;
    std::map<uint32_t, uint32_t> asks_;
    std::set<uint32_t> out_, failed_, old_;
    uint32_t seen_first_ = UINT32_MAX, seen_last_ = UINT32_MAX;
};

std::string svc_state_word(const SvcFeed& f, bool unfinished);

class SvcRows : public ListModel {
public:
    const SvcFeed* feed = nullptr;
    Fonts* fonts = nullptr;
    bool grid = false, query_row = false, filtered = false, album = false, unfinished = false;
    std::string query, path;
    std::vector<uint32_t> pick;
    int lead() const { return query_row || !path.empty() ? 1 : 0; }
    bool label(int row) const { return row == 0 && !query_row && !path.empty(); }
    int count() const override;
    int cells(int row) const override;
    void fill(int row, Row& out) const override;
    uint64_t key(int row, int col) const override;
    bool find(uint64_t key, int& row, int& col) const override;
    int item(int row, int col) const;
    bool place(uint32_t i, int& row, int& col) const;
    int items() const;
    std::string status() const;
};

class SvcPage : public DetailPage {
public:
    enum class Mode : uint8_t { Hub, Artist, Album };
    enum class Want : uint8_t { None, Search, Artist, Album, Play, Shuffle, Add };
    static constexpr int kPivotsMax = 8;
    static constexpr bool kRestFrame = true;

    SvcPage(Fonts& f, TileCache& t, GlyphCache& g, Mode m) : DetailPage(f, t, g), mode_(m) {}
    HeaderBox header_box() const { return album_header_box(fonts_); }
    bool header_hit(fx x, fx y) const
    {
        return mode_ == Mode::Album ? header_box().hit(x, y) : chrome_.header_hit(x, y);
    }
#if FD_DEVCTL
    bool header_at(fx x, fx y) const { return shown() && mode_ == Mode::Album && y < rows_top() && header_hit(x, y); }
    bool header_pressed() const
    {
        return touch_down_ && !touch_list_ && mode_ == Mode::Album && header_hit(touch_x_, touch_y_);
    }
    int ring_at(fx x, fx y) const
    {
        return shown() && mode_ == Mode::Artist && y < rows_top() ? rings_.hit(x, y) : -1;
    }
    int ring_pressed() const { return touch_down_ && !touch_list_ ? rings_.touch : -1; }
    const RingRow& ring_row() const { return rings_; }
#endif
    const Chrome& chrome() const { return chrome_; }
    void start();
    void set_send(SvcSend* s) { send_ = s; }
    void open_hub(const SvcView& v, int64_t now, bool radio = false);
    void open_detail(const SvcView& v, const SvcRow& r, int64_t now);
    void close();
    const std::string& id() const { return id_; }
    bool shown() const { return !id_.empty(); }
    bool wants_net() const { return shown() && !levels_.empty() && !feed().local(); }
    void retry_net();
    void set_unfinished(bool on)
    {
        unfinished_ = on;
        for (SvcRows& r : rows_)
            r.unfinished = on;
        invalidate();
    }
    Mode mode() const { return mode_; }
    void tick(int64_t now, bool on_top = true);
    bool answer(const SvcPageReply& r, int64_t now);
    void changed(const std::string& id, const std::vector<std::string>& nodes);
    bool up(int64_t now);
    void search(const std::string& query, int64_t now);
    const std::string& query() const { return query_; }
    Want want() const { return want_; }
    const SvcRow* open_row(int row, int col, Want& w);
    const SvcRow& picked() const { return picked_; }
    bool tracks(std::vector<SvcRow>& out, uint32_t& start) const;
    bool tracks_from(int item, std::vector<SvcRow>& out, uint32_t& start) const;
    bool whole(int item) const;
    int play_item() const { return want_ == Want::Play ? picked_item_ : -1; }
    const SvcRow& play_row() const { return picked_; }
    std::string list_name() const;
    bool sheet_row(SvcRow& out, int& item) const;
    int pivot() const { return pivot_; }
    int pivots() const { return chrome_.pivots(); }
    void switch_pivot(int p, int64_t now, int dir = 0);
    void land(bool kept = false)
    {
        motion_.end();
        chrome_.land();
        dirty_ = dirty_ || !kept;
    }
    void set_scratch(Surface s, Surface leave = {})
    {
        scratch_ = s;
        motion_.set_panes(s, leave);
    }
    void pivot_prepare(int64_t now);
    void keep_leave(int64_t now);
    void pivot_drop() { land(); }
    void unpress_focus(int64_t now)
    {
        if (was_ring_ >= 0) {
            rings_.on = was_on_;
            rings_.ring = was_ring_;
            was_ring_ = -1;
            dirty_ = true;
        }
        pane().unpress_focus(now);
    }
    void drop_unpress()
    {
        was_ring_ = -1;
        for (ListView& p : panes_)
            p.drop_unpress();
    }
    void untap(int64_t now)
    {
        rings_.untap(now);
        pane().untap(now);
    }
    bool pane_covers() const;
    uint64_t cells_art(int row);
    uint64_t pane_art();
    uint64_t pane_base() const;
    uint64_t pane_stamp();
    uint64_t pane_version();
    bool pane_live(int64_t now) const
    {
        (void)now;
        return false;
    }
    int pivot_rows(int64_t now, Rect* out, int cap) const;
    Thumb pivot_tick(int64_t now);
    PaneGround pivot_ground() const
    {
        return mode_ == Mode::Hub ? PaneGround::page(ui_scheme()) : PaneGround::flat(palette(ui_scheme()).bg);
    }
    PivotMotion& pivot_motion() { return motion_; }
    Rect pane_area() const { return content_rect(); }
    const SvcFeed& feed() const;
    const SvcRows& rows() const { return rows_[pivot_]; }
    const std::string& header() const { return header_; }
    const std::string& title() const { return title_; }
    Rect name_band() const;
    void name_prev(Rect r) { name_prev_ = r; }
    bool shows_art(const std::string& id, const std::string& ref) const;
    bool on_rings() const { return rings_.on; }
    int ring() const { return rings_.ring; }
    bool rings_rest(int64_t now) const { return rings_.rest(now); }
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now) override;
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false) override;
    bool draw_name(Canvas& c, int dy, int dx = 0);
    int name_dy(int* top = nullptr) const;
    std::string name_line() const;
    std::string album_line(const Role& r, const std::string& s) const;
    int block_bands(Rect* out, int cap) const;
    Rect name_prev_{};
    Rect ring_band() const;
    Rect ring_area() const override;
    bool block_draw(Canvas& c, bool focused);
    uint64_t block_version() const;
    uint64_t focus_version() const { return stamp_mix({block_version(), (uint64_t)rings_.ring}); }
    bool block_focus_moves() const { return pivots() > 1 && rows_[1 - pivot_].count() == 0; }
    void leave_bands(std::vector<Rect>& r, std::vector<Part>& p) const override;
    Rect act_press(Canvas& c, int64_t now) override;
    Act event(const Event& e, int64_t now) override;
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const override;
    void cancel_touch() override
    {
        rings_.drop();
        DetailPage::cancel_touch();
        for (ListView& p : panes_)
            for (int k = 0; k < 2; k++)
                p.glow_at(k).clear();
    }
    bool pressing(int64_t now) const override { return rings_.pressing(now); }
    void hold_presses(int64_t now) override
    {
        rings_.hold(now);
        DetailPage::hold_presses(now);
    }
    bool presses_rest(int64_t now) const override { return rings_.rest(now) && DetailPage::presses_rest(now); }
    uint64_t row_art(int row) override;
    bool tile_rows() const override { return mode_ == Mode::Artist && pivot_ == 0; }
    bool row_steps() const override { return mode_ != Mode::Artist || !rings_.on; }
    bool tile_text(int row, int top, int64_t now, TileText& t) override;
    bool cell_glow(int row, int col, bool focused, fx level, GlowRec& g) override;
    void glow_holes(std::vector<Rect>& out) override;
    bool search_row(int row) const override { return rows_[pivot_].query_row && row == 0; }
    int ring_press(int64_t now, int focus, RingAt* at, fx* lit, int cap) override;
    bool focus_ring(int row, RingAt& at) override;
    bool ring_presses_rest(int64_t now) const override { return rings_.rest(now); }
    int ring_focus() const override { return mode_ == Mode::Artist && rings_.on ? rings_.ring : -1; }
    void rings_shown(int64_t now) override { rings_.shown(now); }
    Rect focus_box(int row, int col);
    void reset_presses() override
    {
        rings_.reset();
        for (ListView& p : panes_)
            p.reset_presses();
        key_held_ = false;
    }
    int64_t press_due(int64_t now) const override { return rings_.due(now, DetailPage::press_due(now)); }
    void key_down(int64_t now) override;
    void key_up(int64_t now) override;
    void set_bottom(fx b) override;
    ListView& pane() override { return panes_[pivot_]; }
    const ListView& pane() const override { return panes_[pivot_]; }
    bool page_moving(int64_t now) const override { return motion_.active(now) || chrome_.moving(now); }
    bool pane_moving(int64_t now) const override { return motion_.active(now); }
    bool idle(int64_t now) const override
    {
        return DetailPage::idle(now) && !motion_.active(now) && !chrome_.moving(now);
    }
    void list_live(int64_t now) override;

protected:
    void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered) override;
    Rect content_rect() const override;
    Rect draw_press(Canvas& c, int64_t now) override;
    fx rows_top() const;
    void art_head();

private:
    struct Level {
        SvcFeed feed;
        uint64_t back_key = 0;
        std::string title;
        bool stale = false;
        uint32_t refocus = UINT32_MAX;
        uint64_t refocus_key = 0;
    };
    static constexpr size_t kLevelsMax = 8;

    SvcFeed& cur();
    Level& top_level() { return levels_[mode_ == Mode::Artist ? 0 : (size_t)pivot_].back(); }
    void refresh();
    void refocus(Level& l, int p, int64_t now);
    void bind(int p, int64_t now, uint64_t key);
    void fresh_pane(int p);
    void layout(int p);
    void refilter();
    void retry();
    void skip_label(int64_t now);
    Act pick(int row, int col, int64_t now);
    void draw_grid_row(Canvas& c, const Row& r, int top, int row, bool hide_focus, int64_t now);
    void draw_album_row(Canvas& c, const SvcRow* r, int top, int row, int64_t now, bool focused, fx frame);
    bool album_text(const SvcRow& r, int top, TileText& t);
    bool tile_at(int row, int col, Rect& t, int& side, const SvcRow*& sr);
    std::vector<GlowRec> glows_;
    std::vector<Rect> glow_holes_;
    void draw_rings(Canvas& c, int64_t now, bool hide_focus);
    void block_rings(Canvas& c, int dy, bool focused);
    void draw_rows(Canvas& c, int64_t now, bool hide_focus);
    void draw_motion(Canvas& c, int64_t now);
    void pivot_band(int64_t now);
    void leave(int64_t now);

    Mode mode_;
    SvcSend* send_ = nullptr;
    std::string id_, header_, title_, subtitle_, query_, art_;
    std::vector<std::string> labels_;
    std::vector<std::string> nodes_;
    Chrome chrome_;
    PivotMotion motion_;
    Surface scratch_;
    std::vector<std::vector<Level>> levels_;
    SvcRows rows_[kPivotsMax];
    LineEdges name_edge_;
    ListView panes_[kPivotsMax];
    int pivot_ = 0, search_pivot_ = -1;
    RingRow rings_{kArtistRingGlyphs, kArtistRingX, 3, true, false};
    bool was_on_ = true, key_held_ = false, unfinished_ = false;
    int was_ring_ = -1;
    Want want_ = Want::None;
    SvcRow picked_;
    int picked_item_ = -1;
    fx bottom_ = 0;
};

}
