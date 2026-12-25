#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "appsmodel.h"
#include "detail.h"

namespace fd {

class AppRows : public ListModel {
public:
    std::vector<AppsRow> v;
    int count() const override { return (int)v.size(); }
    void fill(int row, Row& out) const override;
    uint64_t key(int row, int) const override;
    bool find(uint64_t key, int& row, int& col) const override;
};

class AppsPage : public DetailPage {
public:
    static constexpr bool kRestFrame = true;
    const Chrome& chrome() const { return chrome_; }
    AppsPage(Fonts& f, TileCache& t, GlyphCache& g) : DetailPage(f, t, g) {}
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    void start();
    void open(int64_t now);
    void set_rows(const std::vector<AppsRow>& rows, int64_t now);
    const std::vector<AppsRow>& rows() const { return rows_.v; }
    const AppsRow* focused() const;
    const AppsRow* picked() const;
    std::vector<std::string> empty_lines() const;
    bool has_icon(const std::string& id) const;
    void prepare();
    void drop_icons();
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now) override;
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false) override;
    Act event(const Event& e, int64_t now) override;
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const override;
    ListView& pane() override { return list_; }
    const ListView& pane() const override { return list_; }
    bool page_moving(int64_t now) const override { return chrome_.moving(now); }
    uint64_t row_art(int row) override;
    bool tile_rows() const override { return true; }
    bool tile_text(int row, int top, int64_t now, TileText& t) override;
    bool cell_glow(int row, int col, bool focused, fx level, GlowRec& g) override;
    void glow_holes(std::vector<Rect>& out) override;

protected:
    void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered) override;
    Rect content_rect() const override;

private:
    struct Icon {
        std::shared_ptr<const std::string> png;
        Image img;
        bool ok = false;
    };
    void draw_row(Canvas& c, const AppsRow& r, int top, int row, int64_t now);
    std::vector<GlowRec> glows_;
    std::vector<Rect> glow_holes_;
    const Image* icon(const AppsRow& r) const;
    bool row_text(const AppsRow& r, int top, TileText& t);

    Chrome chrome_;
    AppRows rows_;
    ListView list_;
    int pick_ = -1;
    std::map<std::string, Icon> icons_;
    uint32_t icon_ids_ = 1u << 31;
};

}
