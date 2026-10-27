#pragma once
#include <memory>
#include <vector>

#include "detail.h"

namespace fd {

class ServiceRows : public ListModel {
public:
    int count() const override { return 1; }
    void fill(int row, Row& out) const override;
    uint64_t key(int row, int) const override { return (uint64_t)row + 1; }
    bool find(uint64_t key, int& row, int& col) const override;
};

class StreamPage : public DetailPage {
public:
    StreamPage(Fonts& f, TileCache& t, GlyphCache& g) : DetailPage(f, t, g) {}
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    void start();
    void open(int64_t now);
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now) override;
    void render(Canvas& c, int64_t now, fx fly, bool hide_focus) override;
    Act event(const Event& e, int64_t now) override;
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const override;
    ListView& pane() override { return list_; }
    const ListView& pane() const override { return list_; }

protected:
    void draw_content(Canvas& c, int64_t now, bool hide_focus) override;
    Rect content_rect() const override;

private:
    Chrome chrome_;
    ServiceRows rows_;
    ListView list_;
};

}
