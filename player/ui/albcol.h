#pragma once
#include <memory>
#include <vector>

#include "detail.h"
#include "hub.h"

namespace fd {

class AlbumColRows : public ListModel {
public:
    const Hub* hub = nullptr;
    int count() const override;
    void fill(int row, Row& out) const override;
    uint64_t key(int row, int col) const override;
    bool find(uint64_t key, int& row, int& col) const override;
    int section(int row) const;
    int row_of(int section) const;
    bool has(int section) const { return src() && src()->has(section); }
    uint32_t album(int row) const;

private:
    const SectionModel* src() const { return hub && hub->pivot() == kAlbumPivot ? hub->model() : nullptr; }
    int cols() const;
};

class AlbumColPage : public DetailPage {
public:
    static constexpr bool kRestFrame = true;
    AlbumColPage(Fonts& f, TileCache& t, GlyphCache& g) : DetailPage(f, t, g) {}
    void start();
    void open(std::shared_ptr<const Snapshot> s, const Hub* hub, int section, int64_t now);
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now) override;
    void release(int64_t now) override;
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false) override;
    Act event(const Event& e, int64_t now) override;
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const override;
    ListView& pane() override { return list_; }
    const ListView& pane() const override { return list_; }
    bool still(int64_t now) const override
    {
        return !list_.moving() && !list_.press_stale(now) && !list_.glow_live(now) && !list_.focus_moving(now);
    }
    bool rest_busy(int64_t now) const
    {
        (void)now;
        return list_.scroll().moving() || list_.dragging();
    }
    bool cell_glow(int row, int col, bool focused, fx level, GlowRec& g) override;
    void glow_holes(std::vector<Rect>& out) override;
    RingAt ring_at(int row, bool focused);
    Rect focus_box(int row);
    void jump(int section, int64_t now);
    void place(int row, int64_t now);
    void sections(bool avail[kSectionCount]) const;
    int focus_section() const;
    int section_of(int row) const;
    bool row_target(Kind& k, uint32_t& index) const;
    bool art_rect(uint32_t album, Rect& r) const;
    uint32_t album_at(int row) const { return rows_.album(row); }
    void move_key(const AlbumMoves& moves);
    void leave_tiles() { tiles_.leave(&list_); }
    void ring_spot(int& x, int& y, int& r) const;
    HeaderBox header_box() const { return album_header_box(fonts_, word()); }
    bool header_hit(fx x, fx y) const { return header_box().hit(x, y); }
#if FD_DEVCTL
    bool header_at(fx x, fx y) const { return y < list_.top() && header_hit(x, y); }
    bool header_pressed() const { return touch_down_ && !touch_list_ && header_hit(touch_x_, touch_y_); }
#endif
    bool books() const { return books_; }
    const char* word() const { return books_ ? "books" : "albums"; }
    void hide_album(uint32_t album) { hidden_ = album; }
    void list_live(int64_t now) override;
    void warm_rows(int r0, int r1, std::vector<WarmText>& out) const;

protected:
    void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered) override;
    Rect content_rect() const override;

private:
    Act activate(int row);
    int row_top(int row) const;
    void draw_letter(Canvas& c, const Cell& cell, int top, bool focused, fx frame);
    std::vector<GlowRec> glows_;
    std::vector<Rect> glow_holes_;
    void draw_entry(Canvas& c, const Cell& cell, int top, int row, int64_t now, bool focused, int rank);
    void tile_tail(const AskRows& asks, int64_t now);

    AlbumColRows rows_;
    ListView list_;
    uint64_t top_key_ = 0;
    int top_section_ = -1;
    uint32_t hidden_ = kNone;
    bool books_ = false;
};

}
