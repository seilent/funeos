#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "detail.h"
#include "streammodel.h"

namespace fd {

std::vector<std::string> stream_split(const std::string& text, int max64,
                                      const std::function<int(const std::string&)>& width64);
std::vector<std::string> stream_split_clip(const std::string& text, int max64,
                                           const std::function<int(const std::string&)>& width64);

class ServiceRows : public ListModel {
public:
    std::vector<StreamRow> v;
    int count() const override { return (int)v.size(); }
    void fill(int row, Row& out) const override;
    uint64_t key(int row, int) const override;
    bool find(uint64_t key, int& row, int& col) const override;
};

class StreamPage : public DetailPage {
public:
    static constexpr bool kRestFrame = true;
    const Chrome& chrome() const { return chrome_; }
    StreamPage(Fonts& f, TileCache& t, GlyphCache& g) : DetailPage(f, t, g) {}
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    void start();
    void open(int64_t now);
    void set_rows(const std::vector<StreamRow>& rows, int64_t now);
    const std::vector<StreamRow>& rows() const { return rows_.v; }
    const StreamRow* focused() const;
    const StreamRow* picked() const;
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now) override;
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false) override;
    Act event(const Event& e, int64_t now) override;
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const override;
    ListView& pane() override { return list_; }
    const ListView& pane() const override { return list_; }
    bool in_motion(int64_t now) const override { return DetailPage::in_motion(now) || chrome_.moving(now); }
    bool rest_busy(int64_t now) const
    {
        return animating(now) || !presses_rest(now) || list_.glow_live(now);
    }

protected:
    void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered) override;
    Rect content_rect() const override;

private:
    Chrome chrome_;
    ServiceRows rows_;
    ListView list_;
    int pick_ = -1;
};

}
