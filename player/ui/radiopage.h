#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../lib/stations.h"
#include "detail.h"

namespace fd {

std::string stations_label(size_t n);

class RadioRows : public ListModel {
public:
    std::vector<StationRow> v;
    std::string on, line;
    int count() const override { return add_row() + 1; }
    int add_row() const { return head() + (int)v.size(); }
    const StationRow* station(int row) const;
    void fill(int row, Row& out) const override;
    uint64_t key(int row, int) const override;
    bool find(uint64_t key, int& row, int& col) const override;

private:
    static constexpr int head() { return 0; }
};

class RadioPage : public DetailPage {
public:
    static constexpr bool kRestFrame = true;
    const Chrome& chrome() const { return chrome_; }
    RadioPage(Fonts& f, TileCache& t, GlyphCache& g) : DetailPage(f, t, g) {}
    bool rows_local() const override { return true; }
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    void start();
    void open(int64_t now);
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now) override;
    void set_rows(const std::vector<StationRow>& rows, int64_t now);
    void show(const std::string& url, int64_t now);
    void set_line(const std::string& url, const std::string& line);
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false) override;
    Act event(const Event& e, int64_t now) override;
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const override;
    ListView& pane() override { return list_; }
    const ListView& pane() const override { return list_; }
    bool page_moving(int64_t now) const override { return chrome_.moving(now); }
    bool add_at(int row) const { return row == rows_.add_row(); }
    bool on_add() const { return add_at(list_.focus_row()); }
    const StationRow* focused() const { return rows_.station(list_.focus_row()); }
    const std::string& shown_count() const { return shown_count_; }

protected:
    void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered) override;
    Rect content_rect() const override;

private:
    void draw_count(Canvas& c);

    Chrome chrome_;
    RadioRows rows_;
    ListView list_;
    std::string shown_count_;
};

}
