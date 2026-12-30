#include "radiopage.h"

#include <utility>

#include "../core/gesture.h"
#include "../lib/util.h"
#include "accent.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr uint64_t kAddRow = 8;

}

std::string stations_label(size_t n) { return std::to_string(n) + (n == 1 ? " station" : " stations"); }

const StationRow* RadioRows::station(int row) const
{
    int i = row - head();
    return i >= 0 && i < (int)v.size() ? &v[(size_t)i] : nullptr;
}

void RadioRows::fill(int row, Row& out) const
{
    out.kind = Row::Item;
    out.bold = true;
    out.collection = true;
    if (row == add_row()) {
        out.primary = "add station";
        return;
    }
    const StationRow* s = station(row);
    if (!s)
        return;
    out.primary = s->name;
    out.accent = !on.empty() && s->url == on;
    if (out.accent)
        out.secondary = line;
}

uint64_t RadioRows::key(int row, int) const
{
    const StationRow* s = station(row);
    return s ? hash64(s->url) | 16 : row == add_row() ? kAddRow : 0;
}

bool RadioRows::find(uint64_t k, int& row, int& col) const
{
    for (int r = 0; r < count(); r++)
        if (key(r, 0) == k) {
            row = r;
            col = 0;
            return true;
        }
    return false;
}

void RadioPage::start()
{
    chrome_.measure(fonts_, "radio", {});
    list_.set_fonts(&fonts_);
    list_.attach(&rows_, tok::rowCollection, tok::queueRowsTop, content_bottom());
    list_.press_rows = true;
    shown_count_ = stations_label(rows_.v.size());
}

void RadioPage::open(int64_t now)
{
    list_.reset_model(&rows_, now, 0);
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    dirty_ = true;
}

void RadioPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    (void)now;
    snap_ = std::move(s);
}

void RadioPage::set_rows(const std::vector<StationRow>& rows, int64_t now)
{
    if (rows == rows_.v)
        return;
    uint64_t key = list_.model() ? list_.focus_key() : 0;
    rows_.v = rows;
    shown_count_ = stations_label(rows_.v.size());
    if (list_.model())
        list_.reset_model(&rows_, now, key);
    list_.invalidate();
    dirty_ = true;
}

void RadioPage::show(const std::string& url, int64_t now)
{
    for (int r = 0; r < rows_.add_row(); r++)
        if (const StationRow* s = rows_.station(r); s && s->url == url) {
            list_.set_focus(r, 0, now, false);
            list_.ensure_visible(now);
            dirty_ = true;
            return;
        }
}

void RadioPage::set_line(const std::string& url, const std::string& line)
{
    if (url == rows_.on && line == rows_.line)
        return;
    rows_.on = url;
    rows_.line = line;
    list_.invalidate();
    dirty_ = true;
}

Rect RadioPage::content_rect() const { return {0, px(tok::queueRowsTop), kPortraitW, px(content_bottom())}; }

void RadioPage::draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered)
{
    page_ground(c, content_rect(), ui_scheme());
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

void RadioPage::draw_count(Canvas& c)
{
    PageInk ink(c, InkRole::Sub, kPgNumber);
    if (!fonts_.draw(c, role::listCount.style(), shown_count_.c_str(), to64(tok::hubEdge), px(tok::page_countBaseline),
                     kWhite, alpha256(role::listCount.alpha)))
        retry_ = true;
}

void RadioPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered)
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
    drawn_at_ = now;
    dirty_ = retry_;
}

bool RadioPage::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    tracks.clear();
    start = 0;
    return false;
}

DetailPage::Act RadioPage::event(const Event& e, int64_t now)
{
    int row = -1;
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
        if (touch_list_)
            list_touch(e, now, row);
        return Act::None;
    case Ev::TouchMove:
        if (touch_list_)
            list_touch(e, now, row);
        return Act::None;
    case Ev::TouchUp:
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        if (touch_list_) {
            touch_list_ = false;
            list_touch(e, now, row);
            return row >= 0 ? Act::Play : Act::None;
        }
        if (touch_tap(touch_x_, touch_y_, e.x, e.y) && chrome_.header_hit(touch_x_, touch_y_))
            return Act::Back;
        return Act::None;
    default:
        return Act::None;
    }
}

}
